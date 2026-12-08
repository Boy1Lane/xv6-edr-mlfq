#include "kernel/types.h"
#include "kernel/fcntl.h"
#include "user/user.h"

// Legitimate paced workload: spawns 10 well-paced workers (each performing
// short disk I/O and exiting) to verify zero EDR false positives under real
// multi-process activity.
int main(void) {
  char buf[256];
  memset(buf, 'L', sizeof(buf));

  for (int i = 0; i < 10; i++) {
    int pid = fork();
    if (pid < 0) {
      printf("LEGIT_LOAD_FAIL fork\n");
      exit(1);
    }
    if (pid == 0) {
      char path[] = "legit_0";
      path[6] = '0' + i;
      int fd = open(path, O_CREATE | O_RDWR | O_TRUNC);
      if (fd >= 0) {
        write(fd, buf, sizeof(buf));
        close(fd);
      }
      unlink(path);
      exit(0);
    }
    wait(0);
    sleep(2);
  }

  printf("LEGIT_LOAD_DONE\n");
  exit(0);
}
