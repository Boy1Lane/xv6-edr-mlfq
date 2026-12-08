#include "kernel/types.h"
#include "kernel/stat.h"
#include "user/user.h"

int main() {
  int i = 0;
  printf("CPULOAD: Running infinite CPU-bound loop...\n");

  // Burn CPU continuously so the scheduler demotes priority through MLFQ levels
  while (1) {
    i++;
    if (i == 100000000) {
      i = 0;
    }
  }
  exit(0);
}
