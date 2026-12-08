#include "kernel/types.h"
#include "kernel/stat.h"
#include "kernel/fcntl.h"
#include "user/user.h"

// Multi-lineage distributed PID-pressure test:
//   `pressure worker`: spawns 11 children in paced batches (4 + 4 + 3 with
//   sleep(10) between batches) so a single lineage stays under both Tier-1
//   fork-rate (6 in 8 ticks) and Tier-2 lineage volume (16).
//   `pressure` (default probe): attempts a single fork and asserts denial by
//   the Tier-3 global PID-pressure limiter when >= 48 processes are live.
static void run_worker(void) {
  int pids[11];
  int count = 0;

  for (int i = 0; i < 11; i++) {
    if (i > 0 && (i % 4) == 0)
      sleep(10);
    int pid = fork();
    if (pid < 0)
      break;
    if (pid == 0) {
      sleep(80);
      exit(0);
    }
    pids[count++] = pid;
  }

  sleep(80);
  for (int i = 0; i < count; i++)
    kill(pids[i]);
  for (int i = 0; i < count; i++)
    wait(0);
  exit(0);
}

int main(int argc, char *argv[]) {
  if (argc >= 2 && strcmp(argv[1], "worker") == 0) {
    run_worker();
  }

  int pid = fork();
  if (pid < 0) {
    int fd = open("pressure_limited", O_CREATE | O_WRONLY);
    if (fd >= 0) {
      write(fd, "PASS\n", 5);
      close(fd);
    }
    printf("GLOBAL_PRESSURE_PASS\n");
    exit(0);
  }

  if (pid == 0) {
    sleep(5);
    exit(0);
  }
  wait(0);
  printf("GLOBAL_PRESSURE_FAIL\n");
  exit(1);
}
