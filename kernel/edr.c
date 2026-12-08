// kernel/edr.c
// EDR (Endpoint Detection and Response) kernel subsystem.
//
// Locking order:
//   alert_read_lock -> wait_lock -> alert_lock -> tickslock -> p->lock -> edr_global_lock

#include "types.h"
#include "param.h"
#include "riscv.h"
#include "spinlock.h"
#include "proc.h"
#include "defs.h"

extern struct proc proc[NPROC];
extern struct proc *initproc;
extern uint ticks;

extern struct alert_entry alerts[];
extern struct spinlock alert_lock;
extern struct spinlock wait_lock;
extern struct spinlock tickslock;
extern struct spinlock edr_global_lock;
extern uint64 alert_head_seq;
extern uint64 alert_tail_seq;
extern uint64 alerts_dropped;

// Adaptive fork-rate state (protected by edr_global_lock + atomics).
uint edr_forks_in_window = 0;
uint edr_fork_ema_x100 = 0;
uint edr_last_window = 0;

// Protected persistent log inode registry (protected by edr_global_lock).
static uint edr_log_dev = 0;
static uint edr_log_inum = 0;
static uint edr_log_prev_inum = 0;

struct edr_hit {
  int pid;
  int ppid;
  char name[16];
};

static const char *strip_leading_rel(const char *path) {
  while (path[0] == '/' || (path[0] == '.' && path[1] == '/')) {
    if (path[0] == '/')
      path++;
    else
      path += 2;
  }
  return path;
}

int edr_is_protected_path(const char *path) {
  const char *p = strip_leading_rel(path);
  if (strncmp(p, "edr.log", 8) == 0)
    return 1;
  if (strncmp(p, "edr.log.1", 10) == 0)
    return 2;
  return 0;
}

int edr_is_protected_inode(uint dev, uint inum) {
  int hit = 0;
  if (inum == 0)
    return 0;
  acquire(&edr_global_lock);
  if (dev == edr_log_dev && ((edr_log_inum != 0 && inum == edr_log_inum) ||
                             (edr_log_prev_inum != 0 && inum == edr_log_prev_inum)))
    hit = 1;
  release(&edr_global_lock);
  return hit;
}

void edr_register_log_inode(const char *path, uint dev, uint inum) {
  int kind = edr_is_protected_path(path);
  if (kind == 0)
    return;
  acquire(&edr_global_lock);
  edr_log_dev = dev;
  if (kind == 1)
    edr_log_inum = inum;
  else if (kind == 2)
    edr_log_prev_inum = inum;
  release(&edr_global_lock);
}

// Record a legitimate (whitelisted) fork into the current window counter.
void edr_record_system_fork(void) {
  __sync_fetch_and_add(&edr_forks_in_window, 1);
}

// Window rollover: fold observed legitimate fork rate into fixed-point EMA.
void edr_ema_update(void) {
  acquire(&edr_global_lock);
  uint cur_forks = __atomic_exchange_n(&edr_forks_in_window, 0, __ATOMIC_RELAXED);
  int obs = (int)cur_forks * 100;
  int ema = (int)edr_fork_ema_x100;
  ema += (obs - ema) * EDR_EMA_ALPHA_PCT / 100;
  if (ema < 0)
    ema = 0;
  __atomic_store_n(&edr_fork_ema_x100, (uint)ema, __ATOMIC_RELAXED);
  release(&edr_global_lock);
}

// Compute the active Tier-1 fork-rate detection window.
// When legitimate system fork activity is high, tighten the window toward
// EDR_MIN_FORK_WINDOW_TICKS so slower legitimate bursts do not trigger false
// positives while instantaneous fork bombs (<= min window) are still caught.
uint edr_fork_window(void) {
  uint ema = __atomic_load_n(&edr_fork_ema_x100, __ATOMIC_RELAXED);
  uint busy = ema / 100;
  uint tighten = busy * EDR_WINDOW_TIGHTEN_PER_BUSY;
  uint max_tighten = EDR_FORK_RATE_WINDOW_TICKS - EDR_MIN_FORK_WINDOW_TICKS;
  if (tighten > max_tighten)
    tighten = max_tighten;
  return EDR_FORK_RATE_WINDOW_TICKS - tighten;
}

// Last-resort quarantine watchdog: force-kill processes stranded in quarantine
// longer than EDR_QUARANTINE_TIMEOUT_TICKS if the userland daemon died/stalled.
void edr_quarantine_timeout_sweep(void) {
  struct proc *p;
  struct {
    int pid;
    char name[16];
  } killed_list[16];
  int nk = 0;
  uint cur_ticks = __atomic_load_n(&ticks, __ATOMIC_RELAXED);

  for (p = proc; p < &proc[NPROC]; p++) {
    acquire(&p->lock);
    if (p->state != UNUSED && p->state != ZOMBIE && p->is_sandboxed == 2 && p->killed == 0 &&
        cur_ticks >= p->quarantine_tick &&
        (cur_ticks - p->quarantine_tick) > EDR_QUARANTINE_TIMEOUT_TICKS) {
      p->killed = 1;
      if (p->state == SLEEPING)
        p->state = RUNNABLE;
      if (nk < 16) {
        killed_list[nk].pid = p->pid;
        safestrcpy(killed_list[nk].name, p->name, sizeof(killed_list[nk].name));
        nk++;
      }
    }
    release(&p->lock);
  }

  for (int i = 0; i < nk; i++) {
    printf("edr: pid %d (%s) force-killed after %d ticks in quarantine\n", killed_list[i].pid,
           killed_list[i].name, EDR_QUARANTINE_TIMEOUT_TICKS);
  }
}

// Check if `child` is a descendant of `root`. Caller must hold wait_lock.
int is_descendant(struct proc *child, struct proc *root) {
  struct proc *curr = child->parent;
  while (curr) {
    if (curr == root)
      return 1;
    curr = curr->parent;
  }
  return 0;
}

// Count active processes sharing an untrusted lineage root_pid (SMP-safe).
int count_lineage_processes(int root_pid) {
  int count = 0;
  struct proc *p;
  if (root_pid <= 0)
    return 0;
  for (p = proc; p < &proc[NPROC]; p++) {
    acquire(&p->lock);
    if (p->state != UNUSED && p->state != ZOMBIE && p->edr_root_pid == root_pid)
      count++;
    release(&p->lock);
  }
  return count;
}

// Count live processes across the entire system (SMP-safe).
int count_live_processes(void) {
  int n = 0;
  struct proc *p;
  for (p = proc; p < &proc[NPROC]; p++) {
    acquire(&p->lock);
    if (p->state != UNUSED)
      n++;
    release(&p->lock);
  }
  return n;
}

// Push a pre-snapshotted security alert into the monotonic ring buffer and
// wake any waiting EDR daemon consumer. Caller must NOT hold p->lock or alert_lock.
void edr_push_alert(int pid, int parent_pid, uint8 reason, uint8 severity, uint64 tick,
                    const char *name) {
  acquire(&alert_lock);
  if (alert_head_seq - alert_tail_seq >= EDR_MAX_ALERTS) {
    alert_tail_seq++;
    alerts_dropped++;
  }
  uint idx = (uint)(alert_head_seq % EDR_MAX_ALERTS);
  alerts[idx].pid = pid;
  alerts[idx].parent_pid = parent_pid;
  alerts[idx].reason = reason;
  alerts[idx].severity = severity;
  alerts[idx].tick = tick;

  if (reason == EDR_REASON_FORK_RATE)
    safestrcpy(alerts[idx].reason_str, "Fork Rate Limit Exceeded", sizeof(alerts[idx].reason_str));
  else if (reason == EDR_REASON_TREE_VOLUME)
    safestrcpy(alerts[idx].reason_str, "Process Tree Volume Exceeded",
               sizeof(alerts[idx].reason_str));
  else if (reason == EDR_REASON_GLOBAL_PRESSURE)
    safestrcpy(alerts[idx].reason_str, "Global PID Pressure", sizeof(alerts[idx].reason_str));
  else
    safestrcpy(alerts[idx].reason_str, "Unknown EDR Reason", sizeof(alerts[idx].reason_str));

  safestrcpy(alerts[idx].name, name ? name : "", sizeof(alerts[idx].name));
  alert_head_seq++;
  wakeup(&alert_head_seq);
  release(&alert_lock);
}

// Quarantine every live non-whitelisted process sharing `root_pid` and emit alerts.
void edr_quarantine_lineage(int root_pid, uint8 reason, uint64 cur_tick) {
  struct proc *p;
  struct edr_hit fallback[8];
  struct edr_hit *hits = (struct edr_hit *)kalloc();
  int cap = hits ? (PGSIZE / (int)sizeof(struct edr_hit)) : 8;
  int nhits = 0;
  struct edr_hit *buf = hits ? hits : fallback;

  if (root_pid <= 0) {
    if (hits)
      kfree(hits);
    return;
  }

  acquire(&wait_lock);
  for (p = proc; p < &proc[NPROC]; p++) {
    acquire(&p->lock);
    if (p->state != UNUSED && p->state != ZOMBIE && p->edr_root_pid == root_pid && p != initproc &&
        !p->is_whitelisted && !p->edr_trusted) {
      if (p->is_sandboxed != 2) {
        p->is_sandboxed = 2;
        p->sandbox_reason = reason;
        p->quarantine_tick = cur_tick;
        if (nhits < cap) {
          buf[nhits].pid = p->pid;
          buf[nhits].ppid = p->parent ? p->parent->pid : 0;
          safestrcpy(buf[nhits].name, p->name, sizeof(buf[nhits].name));
          nhits++;
        }
      }
    }
    release(&p->lock);
  }
  release(&wait_lock);

  for (int i = 0; i < nhits; i++) {
    edr_push_alert(buf[i].pid, buf[i].ppid, reason, 2, cur_tick, buf[i].name);
  }

  if (hits)
    kfree(hits);
}
