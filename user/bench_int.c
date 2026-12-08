// user/bench_int.c
// Benchmark: measure interactive task wakeup response & dispatch latency
// under SMP CPU-bound contention (6 background workers across 3 harts).

#include "kernel/types.h"
#include "user/user.h"

#define ITERATIONS 15
#define LOAD_WORKERS 6
#define SLEEP_TICKS 2

static void load_worker(void) {
  volatile int x = 0;
  for (;;)
    x++;
}

int main(void) {
  int total_resp = 0;
  int total_lat = 0;
  int pids[LOAD_WORKERS];

  for (int i = 0; i < LOAD_WORKERS; i++) {
    int pid = fork();
    if (pid == 0)
      load_worker();
    pids[i] = pid;
  }

  // Let background workers start and settle into CPU contention.
  sleep(2);

  for (int i = 0; i < ITERATIONS; i++) {
    int t1 = uptime();
    sleep(SLEEP_TICKS);
    int t2 = uptime();
    int resp = t2 - t1;
    int lat = resp - SLEEP_TICKS;
    if (lat < 0)
      lat = 0;
    total_resp += resp;
    total_lat += lat;
  }

  for (int i = 0; i < LOAD_WORKERS; i++) {
    if (pids[i] > 0)
      kill(pids[i]);
  }
  for (int i = 0; i < LOAD_WORKERS; i++) {
    if (pids[i] > 0)
      wait(0);
  }

  printf("INTERACTIVE_DONE response_ticks=%d latency_ticks=%d avg_x10=%d\n", total_resp, total_lat,
         (total_resp * 10) / ITERATIONS);
  exit(0);
}
