#include "kernel/types.h"
#include "user/user.h"

// Test/utility binary wrapping sys_unquarantine.
// Only processes authenticated as the singleton EDR daemon or the root
// console shell (edr-release built-in) are permitted to release processes;
// invoking this standalone binary from sh must be denied by the kernel.
int main(int argc, char *argv[]) {
  if (argc != 2) {
    fprintf(2, "usage: unquarantine <pid>\n");
    exit(1);
  }

  int pid = atoi(argv[1]);
  if (unquarantine(pid) == 0) {
    printf("unquarantine: pid %d released\n", pid);
    exit(0);
  }
  printf("unquarantine: pid %d denied or not found\n", pid);
  exit(1);
}
