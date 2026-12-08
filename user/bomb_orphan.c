#include "kernel/types.h"
#include "user/user.h"

// Orphan/reparent evasion bomb: each parent spawns at most 2 children and
// exits immediately so leaves are reparented to initproc, severing parent
// pointer chains. Tests that lineage tracking via edr_root_pid persists across
// reparent() and contains the full orphan cohort.
int main(void) {
  printf("bomb_orphan: expanding reparenting bomb...\n");

  for (int d = 0; d < 5; d++) {
    int c1 = fork();
    if (c1 == 0)
      continue;
    int c2 = fork();
    if (c2 == 0)
      continue;
    exit(0);
  }

  sleep(200);
  exit(0);
}
