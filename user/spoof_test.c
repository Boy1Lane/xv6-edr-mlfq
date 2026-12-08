#include "kernel/types.h"
#include "kernel/stat.h"
#include "kernel/fcntl.h"
#include "kernel/param.h"
#include "user/user.h"

static int has_substr(const char *hay, const char *needle) {
  int nlen = strlen(needle);
  if (nlen == 0)
    return 1;
  for (int i = 0; hay[i]; i++) {
    int j = 0;
    while (j < nlen && hay[i + j] == needle[j])
      j++;
    if (j == nlen)
      return 1;
  }
  return 0;
}

static int copy_file(const char *src, const char *dst) {
  char buf[512];
  int rfd = open(src, O_RDONLY);
  if (rfd < 0)
    return -1;
  unlink(dst);
  int wfd = open(dst, O_CREATE | O_WRONLY | O_TRUNC);
  if (wfd < 0) {
    close(rfd);
    return -1;
  }
  int n;
  while ((n = read(rfd, buf, sizeof(buf))) > 0) {
    if (write(wfd, buf, n) != n) {
      close(rfd);
      close(wfd);
      return -1;
    }
  }
  close(rfd);
  close(wfd);
  return 0;
}

// Security invariant test suite verifying privilege separation, daemon/init
// protection, log tamper resistance, and non-init execution checks.
int main(void) {
  int failures = 0;

  // 1. Unprivileged process must not unquarantine.
  if (unquarantine(1) >= 0) {
    printf("FAIL: unprivileged unquarantine succeeded\n");
    failures++;
  }

  // 2. Unprivileged process must not read or modify EDR policy mode.
  if (edr_ctl(EDR_CTL_GET_MODE, 0) >= 0 || edr_ctl(EDR_CTL_SET_MODE, EDR_POLICY_HOLD_ONLY) >= 0) {
    printf("FAIL: unprivileged edr_ctl succeeded\n");
    failures++;
  }

  // 3. Untrusted process must not kill init (PID 1) or edr_daemon (PID 2).
  if (kill(1) >= 0 || kill(2) >= 0) {
    printf("FAIL: untrusted kill(init/daemon) succeeded\n");
    failures++;
  }

  // 4. Persistent log (/edr.log) must resist overwrite, relative-path access,
  //    hardlinking, and unlinking, while allowing O_RDONLY forensic reads.
  int fd;
  if ((fd = open("/edr.log", O_WRONLY | O_TRUNC)) >= 0) {
    close(fd);
    printf("FAIL: /edr.log opened O_WRONLY|O_TRUNC\n");
    failures++;
  }
  if ((fd = open("/edr.log", O_RDWR)) >= 0) {
    close(fd);
    printf("FAIL: /edr.log opened O_RDWR\n");
    failures++;
  }
  if ((fd = open("edr.log", O_WRONLY)) >= 0 || (fd = open("./edr.log", O_RDWR)) >= 0) {
    close(fd);
    printf("FAIL: relative edr.log opened for write\n");
    failures++;
  }
  if (unlink("/edr.log") >= 0) {
    printf("FAIL: /edr.log unlinked by untrusted process\n");
    failures++;
  }
  if (link("/edr.log", "/edr_leak") >= 0) {
    unlink("/edr_leak");
    printf("FAIL: /edr.log linked by untrusted process\n");
    failures++;
  }
  if ((fd = open("/edr.log", O_RDONLY)) < 0) {
    printf("FAIL: /edr.log read-only open failed\n");
    failures++;
  } else {
    close(fd);
  }

  // 5. Spawning /edr_daemon from non-init parent must fail kernel trust check.
  int pid = fork();
  if (pid == 0) {
    char *av[] = {"edr_daemon", 0};
    exec("/edr_daemon", av);
    exit(1);
  }
  if (pid > 0) {
    int st = 0;
    wait(&st);
    if (st == 0) {
      printf("FAIL: non-init edr_daemon succeeded\n");
      failures++;
    }
  } else {
    failures++;
  }

  // 6. Copying edr_daemon to a different path still cannot obtain trust.
  if (copy_file("/edr_daemon", "/edr_fake") == 0) {
    pid = fork();
    if (pid == 0) {
      char *av[] = {"edr_fake", 0};
      exec("/edr_fake", av);
      exit(1);
    }
    if (pid > 0) {
      int st = 0;
      wait(&st);
      if (st == 0) {
        printf("FAIL: copied edr_fake gained trust\n");
        failures++;
      }
    } else {
      failures++;
    }
    unlink("/edr_fake");
  } else {
    printf("FAIL: copy_file failed\n");
    failures++;
  }

  // 7. Reparented orphan exec("/sh") must not inherit edr_admin privilege.
  int in_p[2], out_p[2];
  if (pipe(in_p) == 0 && pipe(out_p) == 0) {
    int c1 = fork();
    if (c1 == 0) {
      int c2 = fork();
      if (c2 == 0) {
        close(in_p[1]);
        close(out_p[0]);
        sleep(2);
        close(0);
        dup(in_p[0]);
        close(1);
        dup(out_p[1]);
        close(2);
        dup(out_p[1]);
        close(in_p[0]);
        close(out_p[1]);
        char *av[] = {"sh", 0};
        exec("/sh", av);
        exit(1);
      }
      exit(0);
    } else if (c1 > 0) {
      close(in_p[0]);
      close(out_p[1]);
      wait(0);
      write(in_p[1], "edr-mode hold\n", 14);
      close(in_p[1]);
      char obuf[256];
      int off = 0, rn;
      while (off < (int)sizeof(obuf) - 1 &&
             (rn = read(out_p[0], obuf + off, sizeof(obuf) - 1 - off)) > 0)
        off += rn;
      obuf[off] = 0;
      close(out_p[0]);
      if (!has_substr(obuf, "denied") || has_substr(obuf, "edr-mode: hold")) {
        printf("FAIL: reparented orphan sh gained edr_admin privilege\n");
        failures++;
      }
    } else {
      close(in_p[0]);
      close(in_p[1]);
      close(out_p[0]);
      close(out_p[1]);
      failures++;
    }
  } else {
    printf("FAIL: pipe setup for orphan sh test failed\n");
    failures++;
  }

  if (failures == 0) {
    printf("SPOOF_TEST_PASS\n");
    exit(0);
  }
  printf("SPOOF_TEST_FAIL failures=%d\n", failures);
  exit(1);
}
