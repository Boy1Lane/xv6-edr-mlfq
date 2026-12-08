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

// Aging test: burn CPU across multiple ticks until demoted to Q2, then sleep
// in short intervals across AGING_INTERVAL (100 ticks) and confirm
// promote_all() boosts the process back to Q0.
int main(void) {
  int mypid = getpid();
  volatile uint64 acc = 0;
  int t0 = uptime();
  int reached_q2 = 0;

  while (uptime() - t0 < 30) {
    for (int k = 0; k < 200000; k++)
      acc += k;
    if (get_priority(mypid) == 2) {
      reached_q2 = 1;
      break;
    }
  }

  if (!reached_q2) {
    printf("MLFQ_AGING_FAIL not_demoted priority=%d elapsed=%d\n", get_priority(mypid),
           uptime() - t0);
    exit(1);
  }
  printf("mlfq_aging: demoted to Q2 at tick %d\n", uptime());

  int boosted = 0;
  for (int i = 0; i < 65; i++) {
    sleep(2);
    if (get_priority(mypid) == 0) {
      boosted = 1;
      break;
    }
  }

  if (boosted) {
    printf("MLFQ_AGING_PROMOTED tick=%d\n", uptime());
    exit(0);
  }

  printf("MLFQ_AGING_FAIL not_promoted priority=%d\n", get_priority(mypid));
  exit(1);
}
