#include "kernel/types.h"
#include "kernel/stat.h"
#include "user/user.h"
#include "kernel/pstat.h"

int main(int argc, char *argv[]) {
  struct p_info info;
  int once = (argc > 1 && strcmp(argv[1], "once") == 0);

  static const char *state_names[] = {"UNUSED", "USED", "SLEEP", "RUN", "RUNNING", "ZOMBIE"};

  printf("PID\tQ\tTICKS\tTOTAL\tSTATE\t STATUS\n");
  printf("---\t-\t-----\t-----\t-----\t ------\n");

  while (1) {
    if (proc_info(&info) < 0) {
      printf("Error: cannot get proc info\n");
      exit(1);
    }

    int dropped = info.alerts_dropped;
    for (int i = 0; i < NPROC; i++) {
      if (info.state[i] != 0) {
        const char *state_str = (info.state[i] < 6) ? state_names[info.state[i]] : "?";

        if (info.is_sandboxed[i] == 2) {
          printf("\x1b[31m%d\t%d\t%d\t%d\t%s\t[QUARANTINE]\x1b[0m\n", info.pid[i], info.priority[i],
                 info.ticks_used[i], info.total_runtime[i], state_str);
        } else if (info.is_sandboxed[i] == 1) {
          printf("\x1b[33m%d\t%d\t%d\t%d\t%s\t[WARN]\x1b[0m\n", info.pid[i], info.priority[i],
                 info.ticks_used[i], info.total_runtime[i], state_str);
        } else {
          printf("%d\t%d\t%d\t%d\t%s\n", info.pid[i], info.priority[i], info.ticks_used[i],
                 info.total_runtime[i], state_str);
        }
      }
    }

    if (dropped > 0)
      printf("\x1b[33m[EDR] %d alerts dropped (buffer overflow)\x1b[0m\n", dropped);

    if (once)
      break;

    sleep(10);
  }
  exit(0);
}
