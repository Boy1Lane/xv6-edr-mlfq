#include "kernel/types.h"
#include "user/user.h"

// Binary-tree evasion bomb: each node spawns at most 2 children (well below
// Tier-1 EDR_FORK_SAMPLE=6), expanding to depth 5 (up to 31 live nodes).
// Tests that Tier-2 lineage tracking (edr_root_pid) catches tree growth even
// when no single process triggers Tier-1 fork-rate limits.
int main(void) {
  printf("bomb_tree: expanding binary fork tree...\n");

  for (int d = 0; d < 5; d++) {
    int c1 = fork();
    if (c1 == 0)
      continue;
    int c2 = fork();
    if (c2 == 0)
      continue;
    sleep(200);
    if (c1 > 0)
      wait(0);
    if (c2 > 0)
      wait(0);
    exit(0);
  }

  sleep(200);
  exit(0);
}
