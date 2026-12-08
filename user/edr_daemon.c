#include "kernel/types.h"
#include "kernel/stat.h"
#include "kernel/fcntl.h"
#include "kernel/param.h"
#include "user/user.h"

#define ALERT_BATCH 16

static int log_fd = -1;

static int open_log(void) {
  return open(EDR_LOG_PATH, O_CREATE | O_RDWR | O_APPEND);
}

// Persist an alert to /edr.log and rotate to /edr.log.1 once size exceeds
// EDR_LOG_MAX so historical evidence survives rotation.
static void persist_alert(struct alert_entry *a) {
  if (log_fd < 0) {
    log_fd = open_log();
    if (log_fd < 0)
      return;
  }

  struct stat st;
  if (fstat(log_fd, &st) == 0 && st.size > EDR_LOG_MAX) {
    close(log_fd);
    unlink(EDR_LOG_PREV_PATH);
    link(EDR_LOG_PATH, EDR_LOG_PREV_PATH);
    unlink(EDR_LOG_PATH);
    log_fd = open_log();
    if (log_fd < 0)
      return;
  }

  const char *tag = (a->severity == 2) ? "quarantined" : "warned";
  fprintf(log_fd, "%lu %s pid=%d ppid=%d reason=%d %s name=%s\n", a->tick, tag, a->pid,
          a->parent_pid, a->reason, a->reason_str, a->name);
}

int main(int argc, char *argv[]) {
  struct alert_entry batch[ALERT_BATCH];

  if (edr_ctl(EDR_CTL_GET_MODE, 0) < 0) {
    printf("edr_daemon: authentication failed! Exiting.\n");
    exit(1);
  }

  // Create/register the protected forensic log inode at boot before
  // unprivileged workloads execute.
  log_fd = open_log();

  printf("edr_daemon: started successfully in background.\n");

  while (1) {
    // Blocks in kernel until at least one alert is pushed to the ring buffer.
    int res = get_security_alerts(batch, ALERT_BATCH);
    if (res < 0) {
      printf("edr_daemon: authentication failed! Exiting.\n");
      if (log_fd >= 0)
        close(log_fd);
      exit(1);
    }

    int mode = edr_ctl(EDR_CTL_GET_MODE, 0);
    for (int i = 0; i < res; i++) {
      if (batch[i].severity == 2) {
        printf("\x1b[31m[EDR ALERT] PID %d (PPID: %d, %s) quarantined! "
               "Reason: %s at tick %lu\x1b[0m\n",
               batch[i].pid, batch[i].parent_pid, batch[i].name, batch[i].reason_str,
               batch[i].tick);
        persist_alert(&batch[i]);
        if (mode == EDR_POLICY_ENFORCE)
          kill(batch[i].pid);
      } else {
        printf("\x1b[33m[EDR WARN] PID %d (PPID: %d, %s) warned! "
               "Reason: %s at tick %lu\x1b[0m\n",
               batch[i].pid, batch[i].parent_pid, batch[i].name, batch[i].reason_str,
               batch[i].tick);
        persist_alert(&batch[i]);
      }
    }
  }

  exit(0);
}
