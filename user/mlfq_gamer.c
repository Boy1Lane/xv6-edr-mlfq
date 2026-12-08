#include "kernel/types.h"
#include "kernel/pstat.h"
#include "user/user.h"

static int get_priority(int pid) {
  struct p_info info;
  if (proc_info(&info) < 0)
    return -1;
  for (int i = 0; i < NPROC; i++) {
    if (info.state[i] != 0 && info.pid[i] == pid)
      return info.priority[i];
  }
  return -1;
}

// Anti-gaming test: calibrate ~0.25 ticks of CPU work in the parent, then
// spawn a child (starting fresh at Q0) that runs sub-tick CPU bursts followed
// by sleep(1) so ticks_used never hits QUANTUM_1 (4). Cycle-accurate sched()
// accounting must still demote it all the way to Q2 (priority == 2).
int main(void) {
  int start = uptime();
  volatile uint64 acc = 0;
  uint64 iters = 0;

  while (uptime() - start < 4) {
    for (uint64 k = 0; k < 50000; k++)
      acc += k;
    iters += 50000;
  }

  uint64 burst = iters / 16; // ~0.25 ticks per burst
  if (burst < 10000)
    burst = 10000;

  int pid = fork();
  if (pid < 0) {
    printf("MLFQ_GAMER_FAIL fork\n");
    exit(1);
  }
  if (pid == 0) {
    int mypid = getpid();
    int demoted_prio = 0;

    for (int round = 0; round < 60; round++) {
      for (uint64 k = 0; k < burst; k++)
        acc += k;
      sleep(1);
      int pri = get_priority(mypid);
      if (pri == 2) {
        demoted_prio = pri;
        break;
      }
    }

    if (demoted_prio == 2) {
      printf("MLFQ_GAMER_DEMOTED priority=%d\n", demoted_prio);
      exit(0);
    }
    printf("MLFQ_GAMER_FAIL priority=%d\n", get_priority(mypid));
    exit(1);
  }

  wait(0);
  exit(0);
}
