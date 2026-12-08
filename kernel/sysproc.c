#include "types.h"
#include "riscv.h"
#include "defs.h"
#include "param.h"
#include "memlayout.h"
#include "spinlock.h"
#include "sleeplock.h"
#include "proc.h"
#include "vm.h"
#include "pstat.h"

extern struct proc proc[NPROC];
extern struct proc *initproc;
extern struct spinlock alert_lock;
extern struct sleeplock alert_read_lock;
extern struct spinlock wait_lock;
extern struct spinlock edr_global_lock;
extern struct alert_entry alerts[];
extern uint64 alert_head_seq;
extern uint64 alert_tail_seq;
extern uint64 alerts_dropped;
extern int edr_policy_mode;

uint64
sys_exit(void)
{
  int n;
  argint(0, &n);
  kexit(n);
  return 0;  // not reached
}

uint64
sys_getpid(void)
{
  return myproc()->pid;
}

uint64
sys_fork(void)
{
  int npid;
  struct proc *p = myproc();

  acquire(&p->lock);
  int sandboxed = p->is_sandboxed;
  int wl = p->is_whitelisted;
  int trusted = p->edr_trusted;
  int root_pid = p->edr_root_pid;
  release(&p->lock);

  if(sandboxed == 2)
    return -1;

  uint cur_tick = __atomic_load_n(&ticks, __ATOMIC_RELAXED);

  // Tier-3: Global PID-pressure limiter against distributed fork-bomb evasion.
  if(!wl && !trusted){
    int live = count_live_processes();
    if(live >= EDR_GLOBAL_PRESSURE_CRITICAL){
      if(root_pid > 0){
        edr_quarantine_lineage(root_pid, EDR_REASON_GLOBAL_PRESSURE, cur_tick);
      } else {
        int pid, ppid;
        char name[16];
        acquire(&wait_lock);
        acquire(&p->lock);
        int emit = (p->is_sandboxed != 2);
        p->is_sandboxed = 2;
        p->sandbox_reason = EDR_REASON_GLOBAL_PRESSURE;
        p->quarantine_tick = cur_tick;
        pid = p->pid;
        ppid = p->parent ? p->parent->pid : 0;
        safestrcpy(name, p->name, sizeof(name));
        release(&p->lock);
        release(&wait_lock);
        if(emit)
          edr_push_alert(pid, ppid, EDR_REASON_GLOBAL_PRESSURE, 2, cur_tick, name);
      }
      return -1;
    } else if(live >= EDR_GLOBAL_PRESSURE_THRESHOLD){
      int emit = 0, pid = 0, ppid = 0;
      char name[16];
      acquire(&wait_lock);
      acquire(&p->lock);
      if(p->is_sandboxed == 0){
        p->is_sandboxed = 1; // Stage 1 WARN: deny fork, stay runnable, single alert
        p->sandbox_reason = EDR_REASON_GLOBAL_PRESSURE;
        p->quarantine_tick = cur_tick;
        pid = p->pid;
        ppid = p->parent ? p->parent->pid : 0;
        safestrcpy(name, p->name, sizeof(name));
        emit = 1;
      }
      release(&p->lock);
      release(&wait_lock);
      if(emit)
        edr_push_alert(pid, ppid, EDR_REASON_GLOBAL_PRESSURE, 1, cur_tick, name);
      return -1;
    }

    // Tier-2 pre-fork lineage check.
    if(root_pid > 0 && count_lineage_processes(root_pid) >= EDR_TREE_VOLUME_THRESHOLD){
      edr_quarantine_lineage(root_pid, EDR_REASON_TREE_VOLUME, cur_tick);
      return -1;
    }
  }

  npid = kfork();
  if(npid > 0){
    cur_tick = __atomic_load_n(&ticks, __ATOMIC_RELAXED);

    if(wl != 0){
      // Only whitelisted forks advance the baseline EMA so attackers cannot poison it.
      edr_record_system_fork();
    } else if(!trusted){
      int trigger_warn = 0;
      int trigger_quarantine = 0;
      int my_pid = 0, my_ppid = 0;
      char my_name[16];

      acquire(&wait_lock);
      acquire(&p->lock);
      root_pid = p->edr_root_pid;
      // Store cur_tick + 1 so 0 remains unambiguous as an empty slot even at tick 0.
      uint64 stamp = (uint64)cur_tick + 1;
      p->fork_times[p->fork_times_idx] = stamp;
      p->fork_times_idx = (p->fork_times_idx + 1) % EDR_FORK_SAMPLE;
      uint64 oldest = p->fork_times[p->fork_times_idx];
      if(oldest != 0 && stamp >= oldest && (stamp - oldest) <= edr_fork_window()){
        p->fork_rate_strikes++;
        for(int k = 0; k < EDR_FORK_SAMPLE; k++)
          p->fork_times[k] = 0;
        p->fork_times_idx = 0;
        if(p->fork_rate_strikes >= EDR_FORK_RATE_KILL_STRIKES){
          trigger_quarantine = 1;
        } else if(p->is_sandboxed == 0){
          p->is_sandboxed = 1;
          p->sandbox_reason = EDR_REASON_FORK_RATE;
          p->quarantine_tick = cur_tick;
          trigger_warn = 1;
        }
        my_pid = p->pid;
        my_ppid = p->parent ? p->parent->pid : 0;
        safestrcpy(my_name, p->name, sizeof(my_name));
      }
      release(&p->lock);
      release(&wait_lock);

      if(trigger_quarantine){
        if(root_pid > 0){
          edr_quarantine_lineage(root_pid, EDR_REASON_FORK_RATE, cur_tick);
        } else {
          acquire(&p->lock);
          p->is_sandboxed = 2;
          p->sandbox_reason = EDR_REASON_FORK_RATE;
          p->quarantine_tick = cur_tick;
          release(&p->lock);
          edr_push_alert(my_pid, my_ppid, EDR_REASON_FORK_RATE, 2, cur_tick, my_name);
        }
      } else if(trigger_warn){
        edr_push_alert(my_pid, my_ppid, EDR_REASON_FORK_RATE, 1, cur_tick, my_name);
      }

      // Tier-2 post-fork lineage check: immediately contain the tree on the fork
      // that reaches EDR_TREE_VOLUME_THRESHOLD (stops binary-tree and orphan bombs).
      if(root_pid > 0 && count_lineage_processes(root_pid) >= EDR_TREE_VOLUME_THRESHOLD){
        edr_quarantine_lineage(root_pid, EDR_REASON_TREE_VOLUME, cur_tick);
      }
    }
  }
  return npid;
}

// Administratively release a quarantined process and its entire lineage.
// Restricted to the singleton EDR daemon or the root interactive console shell.
uint64
sys_unquarantine(void)
{
  int pid;
  struct proc *root = 0;
  struct proc *pp;
  int target_root_pid = 0;

  argint(0, &pid);

  struct proc *p = myproc();
  acquire(&p->lock);
  int allowed = (p->edr_trusted || p->edr_admin);
  release(&p->lock);
  if(!allowed)
    return -1;
  if(pid <= 0)
    return -1;

  acquire(&wait_lock);
  for(pp = proc; pp < &proc[NPROC]; pp++){
    acquire(&pp->lock);
    int match = (pp->pid == pid && pp->state != UNUSED && pp->state != ZOMBIE);
    int rpid = pp->edr_root_pid;
    release(&pp->lock);
    if(match){
      root = pp;
      target_root_pid = rpid;
      break;
    }
  }
  if(root == 0){
    release(&wait_lock);
    return -1;
  }

  for(pp = proc; pp < &proc[NPROC]; pp++){
    acquire(&pp->lock);
    int alive = (pp->state != UNUSED && pp->state != ZOMBIE);
    int in_tree = (pp == root) ||
                  (target_root_pid > 0 && pp->edr_root_pid == target_root_pid) ||
                  is_descendant(pp, root);
    if(alive && in_tree){
      if(pp->is_sandboxed != 0){
        pp->is_sandboxed = 0;
        pp->sandbox_reason = EDR_REASON_NONE;
        pp->quarantine_tick = 0;
        pp->priority = 0;
        pp->ticks_used = 0;
        pp->run_cycles = 0;
      }
      pp->fork_rate_strikes = 0;
      pp->fork_times_idx = 0;
      for(int k = 0; k < EDR_FORK_SAMPLE; k++)
        pp->fork_times[k] = 0;
    }
    release(&pp->lock);
  }
  release(&wait_lock);
  return 0;
}

// Control EDR runtime enforcement policy (enforce vs hold-only).
// Restricted to the EDR daemon and the root console shell.
uint64
sys_edr_ctl(void)
{
  int cmd, arg;
  struct proc *p = myproc();

  argint(0, &cmd);
  argint(1, &arg);

  acquire(&p->lock);
  int allowed = (p->edr_trusted || p->edr_admin);
  release(&p->lock);
  if(!allowed)
    return -1;

  if(cmd == EDR_CTL_GET_MODE){
    acquire(&edr_global_lock);
    int mode = edr_policy_mode;
    release(&edr_global_lock);
    return mode;
  }
  if(cmd == EDR_CTL_SET_MODE){
    if(arg != EDR_POLICY_ENFORCE && arg != EDR_POLICY_HOLD_ONLY)
      return -1;
    acquire(&edr_global_lock);
    edr_policy_mode = arg;
    release(&edr_global_lock);
    return 0;
  }
  return -1;
}

uint64
sys_wait(void)
{
  uint64 p;
  argaddr(0, &p);
  return kwait(p);
}

uint64
sys_sbrk(void)
{
  uint64 addr;
  int t;
  int n;
  struct proc *pp = myproc();

  acquire(&pp->lock);
  int sb = pp->is_sandboxed;
  release(&pp->lock);
  if(sb == 2)
    return -1;

  argint(0, &n);
  argint(1, &t);
  addr = pp->sz;

  if(t == SBRK_EAGER || n < 0){
    if(growproc(n) < 0){
      return -1;
    }
  } else {
    if(addr + n < addr)
      return -1;
    if(addr + n > TRAPFRAME)
      return -1;
    pp->sz += n;
  }
  return addr;
}

uint64
sys_sleep(void)
{
  int n;
  uint ticks0;

  argint(0, &n);
  if(n < 0)
    n = 0;
  acquire(&tickslock);
  ticks0 = ticks;
  while(ticks - ticks0 < n){
    if(killed(myproc())){
      release(&tickslock);
      return -1;
    }
    sleep(&ticks, &tickslock);
  }
  release(&tickslock);
  return 0;
}

uint64
sys_kill(void)
{
  int pid;
  struct proc *caller = myproc();

  argint(0, &pid);

  acquire(&caller->lock);
  int caller_sb = caller->is_sandboxed;
  int caller_trusted = caller->edr_trusted;
  release(&caller->lock);
  if(caller_sb == 2)
    return -1;

  // Protect initproc unconditionally and protect the trusted EDR daemon from
  // termination by untrusted processes.
  for(struct proc *tp = proc; tp < &proc[NPROC]; tp++){
    acquire(&tp->lock);
    if(tp->pid == pid && tp->state != UNUSED){
      int deny = (tp == initproc) || (tp->edr_trusted && !caller_trusted);
      release(&tp->lock);
      if(deny)
        return -1;
      break;
    }
    release(&tp->lock);
  }

  return kkill(pid);
}

// return how many clock tick interrupts have occurred
// since start.
uint64
sys_uptime(void)
{
  uint xticks;

  acquire(&tickslock);
  xticks = ticks;
  release(&tickslock);
  return xticks;
}

uint64
sys_proc_info(void)
{
  uint64 addr;
  struct p_info *pinfo;
  struct proc *p;

  argaddr(0, &addr);

  pinfo = (struct p_info *)kalloc();
  if(pinfo == 0)
    return -1;
  memset(pinfo, 0, sizeof(*pinfo));

  int i = 0;
  for(p = proc; p < &proc[NPROC]; p++){
    acquire(&p->lock);
    pinfo->pid[i] = p->pid;
    pinfo->state[i] = p->state;
    pinfo->priority[i] = p->priority;
    pinfo->ticks_used[i] = p->ticks_used;
    pinfo->total_runtime[i] = p->total_runtime;
    pinfo->is_sandboxed[i] = p->is_sandboxed;
    release(&p->lock);
    i++;
  }

  acquire(&alert_lock);
  pinfo->alerts_dropped = (int)alerts_dropped;
  release(&alert_lock);

  int err = copyout(myproc()->pagetable, addr, (char *)pinfo, sizeof(*pinfo));
  kfree(pinfo);
  return (err < 0) ? -1 : 0;
}

// Drain pending alerts into caller buffer (blocking while ring buffer is empty).
// Only the authenticated singleton EDR daemon may invoke this system call.
uint64
sys_get_security_alerts(void)
{
  uint64 addr;
  int max;
  struct proc *p = myproc();

  argaddr(0, &addr);
  argint(1, &max);

  acquire(&p->lock);
  int trusted = p->edr_trusted;
  release(&p->lock);
  if(!trusted)
    return -1;
  if(max <= 0)
    return 0;

  int max_cap = PGSIZE / (int)sizeof(struct alert_entry);
  if(max > max_cap)
    max = max_cap;

  struct alert_entry *kbuf = (struct alert_entry *)kalloc();
  if(kbuf == 0)
    return -1;

  acquiresleep(&alert_read_lock);

  acquire(&alert_lock);
  while(alert_head_seq == alert_tail_seq){
    if(killed(p)){
      release(&alert_lock);
      releasesleep(&alert_read_lock);
      kfree(kbuf);
      return -1;
    }
    sleep(&alert_head_seq, &alert_lock);
  }

  uint64 start_seq = alert_tail_seq;
  uint64 avail = alert_head_seq - alert_tail_seq;
  int count = ((uint64)max < avail) ? max : (int)avail;
  for(int i = 0; i < count; i++){
    kbuf[i] = alerts[(uint)((start_seq + (uint64)i) % EDR_MAX_ALERTS)];
  }
  release(&alert_lock);

  int err = copyout(p->pagetable, addr, (char *)kbuf,
                    (uint64)count * sizeof(struct alert_entry));

  if(err == 0){
    acquire(&alert_lock);
    uint64 new_tail = start_seq + (uint64)count;
    if(new_tail > alert_tail_seq)
      alert_tail_seq = new_tail;
    release(&alert_lock);
  }

  releasesleep(&alert_read_lock);
  kfree(kbuf);
  return (err < 0) ? -1 : count;
}
