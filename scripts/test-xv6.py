#!/usr/bin/env python3

#
# Automated test & benchmark harness for xv6-edr-mlfq.
#

import argparse
import inspect
import os
import queue
import re
import signal
import statistics
import subprocess
import sys
import threading
import time
from subprocess import run

parser = argparse.ArgumentParser()
parser.add_argument("testrex", help="test name or regular expression")
parser.add_argument("-q", action="store_true", help="usertests quick")
args = parser.parse_args()

BENCH_RUNS = 5
BENCH_CSV = "benchmark_results.csv"
BENCH_PNG = "benchmark_plot.png"


class QEMU(object):
    def __init__(self, reset=False, make_target="qemu"):
        self.make_target = make_target
        if reset:
            self.build_xv6(make_target)
            self.reset_fs()

        q = ["make", make_target]
        kwargs = dict(
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
        )
        if os.name == "nt":
            kwargs["creationflags"] = subprocess.CREATE_NEW_PROCESS_GROUP
        else:
            kwargs["start_new_session"] = True

        self.proc = subprocess.Popen(q, **kwargs)
        self.output = ""
        self.outbytes = bytearray()
        self._queue = queue.Queue()
        self._reader_thread = threading.Thread(target=self._reader, daemon=True)
        self._reader_thread.start()
        self.wait_boot()

    def _reader(self):
        try:
            fd = self.proc.stdout.fileno()
            while True:
                chunk = os.read(fd, 4096)
                if not chunk:
                    break
                self._queue.put(chunk)
        except OSError:
            pass

    def wait_boot(self):
        deadline = time.time() + 60
        while time.time() < deadline:
            if self.proc.poll() is not None:
                time.sleep(0.1)
                self.read()
                print(
                    f"ERROR: QEMU process terminated early with exit code {self.proc.returncode}:\n{self.output}"
                )
                self.error()
            time.sleep(0.3)
            self.read()
            if "$ " in self.output or self.output.rstrip().endswith("$"):
                return True
        print(f"ERROR: QEMU boot timeout after 60s:\n{self.output}")
        self.error()

    def reset_fs(self):
        try:
            if os.path.exists("fs.img"):
                os.remove("fs.img")
            run(["make", "fs.img"], check=True)
        except (OSError, subprocess.CalledProcessError) as e:
            print(f"FAIL: reset_fs failed: {e}")
            sys.exit(1)

    def build_xv6(self, make_target="qemu"):
        sched_arg = "SCHED_MODE=1" if make_target == "qemu-rr" else "SCHED_MODE=0"
        try:
            run(["make", "kernel/kernel", sched_arg], check=True)
        except subprocess.CalledProcessError as e:
            print(f"FAIL: build_xv6 failed with exit code {e.returncode}")
            sys.exit(1)

    def save_output(self):
        try:
            with open("test-xv6.out", "w", encoding="utf-8", errors="replace") as f:
                f.write(self.output)
        except OSError as e:
            print("Provided a bad results path. Error:", e)

    def cmd(self, c):
        if isinstance(c, str):
            c = c.encode("utf-8")
        self.proc.stdin.write(c)
        self.proc.stdin.flush()

    def crash(self):
        if os.name == "nt":
            self.stop()
            return
        ps = run(
            ["ps", "-opid", "--no-headers", "--ppid", str(self.proc.pid)],
            stdout=subprocess.PIPE,
            encoding="utf8",
        )
        kids = [int(line) for line in ps.stdout.splitlines() if line.strip()]
        if not kids:
            print("no qemu child found; terminating process group")
            self.stop()
            return
        print("kill", kids[0])
        os.kill(kids[0], signal.SIGKILL)

    def stop(self):
        if self.proc.poll() is None:
            if os.name == "nt":
                run(
                    ["taskkill", "/PID", str(self.proc.pid), "/T", "/F"],
                    stdout=subprocess.DEVNULL,
                    stderr=subprocess.DEVNULL,
                )
            else:
                try:
                    os.killpg(self.proc.pid, signal.SIGTERM)
                except ProcessLookupError:
                    pass
                try:
                    self.proc.wait(timeout=2)
                except subprocess.TimeoutExpired:
                    try:
                        os.killpg(self.proc.pid, signal.SIGKILL)
                    except ProcessLookupError:
                        pass
        try:
            self.proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            self.proc.kill()
            self.proc.wait()

    def read(self):
        updated = False
        while True:
            try:
                chunk = self._queue.get_nowait()
                self.outbytes.extend(chunk)
                updated = True
            except queue.Empty:
                break
        if updated:
            self.output = (
                self.outbytes.decode("utf-8", "replace")
                .replace("\r\n", "\n")
                .replace("\r", "")
            )

    def lines(self):
        return self.output.splitlines()

    def error(self, *regexps):
        if regexps:
            print("FAIL: match failed", regexps)
        else:
            print("FAIL: timeout or test failed")
        self.save_output()
        self.stop()
        sys.exit(1)

    def match(self, *regexps, exit=True):
        lines = self.lines()
        last = -1
        for i, line in enumerate(lines):
            if any(re.match(r, line) for r in regexps):
                print(line)
                last = i
        if last == -1 and exit:
            self.error(*regexps)
        l = lines[last] if last >= 0 else ""
        return last >= 0, l

    def monitor(self, *regexps, progress="", timeout=60):
        deadline = time.time() + timeout
        seen_lines = 0
        while True:
            time.sleep(1)
            if time.time() > deadline:
                self.error(*regexps)
            self.read()
            lines = self.lines()
            new_lines = lines[seen_lines:]
            seen_lines = len(lines)
            for line in new_lines:
                if any(re.match(r, line) for r in regexps):
                    print(line)
                    return
                if progress and re.match(progress, line):
                    print(line)

    def clear_output(self):
        self.read()
        self.output = ""
        self.outbytes = bytearray()

    def wait_daemon(self, timeout=25):
        deadline = time.time() + timeout
        while time.time() < deadline:
            self.read()
            if re.search(r"edr_daemon: started successfully", self.output):
                return True
            time.sleep(0.3)
        print("FAIL: EDR daemon failed to start within timeout")
        self.save_output()
        self.stop()
        sys.exit(1)

    def run_prog(self, cmdline, pattern, timeout):
        self.clear_output()
        self.cmd(cmdline + "\n")
        deadline = time.time() + timeout
        while time.time() < deadline:
            time.sleep(0.3)
            self.read()
            m = re.search(pattern, self.output, re.MULTILINE)
            if m:
                return m
        return None

    def run_prog_checked(self, cmdline, pattern, timeout):
        m = self.run_prog(cmdline, pattern, timeout)
        if m is None:
            print(f"  retrying '{cmdline}' (no response)")
            self.cmd("\n")
            time.sleep(1)
            m = self.run_prog(cmdline, pattern, timeout)
        return m


def crash_log():
    q = QEMU(True)
    q.cmd("logstress f0 f1 f2 f3 f4 f5\n")
    time.sleep(2)
    q.crash()
    q.stop()


def recover_log():
    q = QEMU()
    time.sleep(2)
    q.read()
    ok, _ = q.match("^recovering", exit=False)
    if ok:
        q.cmd("ls\n")
        time.sleep(2)
        q.read()
        q.match("f5")
    q.stop()
    return ok


def forphan():
    q = QEMU(True)
    q.cmd("forphan\n")
    time.sleep(5)
    q.read()
    q.match("wait")
    q.crash()
    q.stop()


def dorphan():
    q = QEMU(True)
    q.cmd("dorphan\n")
    time.sleep(5)
    q.read()
    q.match("wait")
    q.crash()
    q.stop()


def recover_orphan():
    q = QEMU()
    time.sleep(2)
    q.read()
    q.match("^ireclaim")
    q.stop()


def test_log():
    print("Test recovery of log")
    for i in range(5):
        crash_log()
        ok = recover_log()
        if ok:
            print("OK")
            return
        print("log attempt ", i + 1)
    print("FAIL")
    sys.exit(1)


def test_forphan():
    print("Test recovery of an orphaned file")
    forphan()
    recover_orphan()
    print("OK")


def test_dorphan():
    print("Test recovery of an orphaned directory")
    dorphan()
    recover_orphan()
    print("OK")


def test_crash():
    test_log()
    test_forphan()
    test_dorphan()


def test_usertests(test=""):
    timeout = 900
    opt = ""
    if args.q:
        opt = " -q"
        timeout = 600
    elif test != "":
        opt += " " + test
    q = QEMU(True)
    q.wait_daemon()
    q.cmd("usertests" + opt + "\n")
    q.monitor("^ALL TESTS PASSED", progress="^test ", timeout=timeout)
    q.stop()


def test_edr():
    print("Test EDR Security System (Fork Bomb Detection & Quarantine)")
    q = QEMU(True)
    q.wait_daemon()

    q.clear_output()
    q.cmd("multitest\n")

    deadline = time.time() + 15
    detected = False
    while time.time() < deadline:
        time.sleep(0.5)
        q.read()
        ok, _ = q.match(r".*\[EDR ALERT\].*quarantined.*", exit=False)
        if ok:
            detected = True
            break

    q.stop()
    if detected:
        print("OK")
    else:
        print("FAIL: EDR failed to detect fork bomb")
        print(q.output[-1500:])
        sys.exit(1)


def test_edr_evasion():
    print("Test EDR Evasion Containment (Binary-Tree & Orphan Bombs)")
    for prog in ("bomb_tree", "bomb_orphan"):
        q = QEMU(True)
        q.wait_daemon()
        q.clear_output()
        q.cmd(prog + "\n")
        deadline = time.time() + 20
        detected = False
        pattern = rf".*\[EDR ALERT\].*{prog}.*Process Tree Volume Exceeded.*"
        while time.time() < deadline:
            time.sleep(0.5)
            q.read()
            ok, _ = q.match(pattern, exit=False)
            if ok:
                detected = True
                break
        q.stop()
        if not detected:
            print(f"FAIL: {prog} evaded EDR lineage containment")
            print(q.output[-1500:])
            sys.exit(1)
        print(f"  {prog}: contained by lineage detector")

    print("OK")


def test_security():
    print("Test Security Invariants (HMAC Boot, Privilege, Daemon, Log Integrity)")
    q = QEMU(True)
    q.wait_daemon()

    if not re.search(r"whitelist:\s+5 entries verified \(HMAC-SHA256\)", q.output):
        print("FAIL: boot banner missing HMAC-SHA256 whitelist verification")
        print(q.output[:1500])
        q.stop()
        sys.exit(1)

    m = q.run_prog_checked("spoof_test", r"(SPOOF_TEST_PASS|SPOOF_TEST_FAIL)", timeout=30)
    if m is None or "SPOOF_TEST_PASS" not in m.group(0):
        print("FAIL: security invariant test failed")
        print(q.output[-2000:])
        q.stop()
        sys.exit(1)

    q.stop()
    print("OK")


def test_mlfq():
    print("Test MLFQ Scheduler (Demotion, Cycle-Accurate Anti-Gaming, Aging)")
    q = QEMU(True)
    q.wait_daemon()

    # 1. Verify CPU-bound workload demotion via ps_monitor.
    q.clear_output()
    q.cmd("ps_monitor &\n")
    time.sleep(1)
    q.read()
    ok, _ = q.match(r".*PID.*Q.*TICKS.*STATE.*", exit=False)
    if not ok:
        print("FAIL: ps_monitor failed to start or output header")
        q.stop()
        sys.exit(1)

    q.cmd("cpuload &\n")
    time.sleep(4)
    q.read()
    ok, _ = q.match(r"^\s*\d+\s+[12]\s+\d+\s+\d+.*", exit=False)
    q.stop()
    if not ok:
        print("FAIL: MLFQ priority demotion not observed")
        sys.exit(1)
    print("  cpuload demotion: OK")

    # 2. Verify cycle-accurate anti-gaming & anti-starvation aging on a clean VM.
    q = QEMU(True)
    q.wait_daemon()

    m = q.run_prog_checked(
        "mlfq_gamer", r"(MLFQ_GAMER_DEMOTED priority=2|MLFQ_GAMER_FAIL.*)", timeout=45
    )
    if m is None or "MLFQ_GAMER_DEMOTED priority=2" not in m.group(0):
        print("FAIL: MLFQ anti-gaming did not demote gamer to Q2")
        print(q.output[-1500:])
        q.stop()
        sys.exit(1)
    print("  anti-gaming (sub-tick bursts -> Q2): OK")

    # Wait for shell prompt before launching next foreground command.
    deadline = time.time() + 5
    while time.time() < deadline and "$ " not in q.output.split("MLFQ_GAMER_DEMOTED")[-1]:
        time.sleep(0.2)
        q.read()

    m = q.run_prog_checked(
        "mlfq_aging", r"(MLFQ_AGING_PROMOTED.*|MLFQ_AGING_FAIL.*)", timeout=45
    )
    if m is None or "MLFQ_AGING_PROMOTED" not in m.group(0):
        print("FAIL: MLFQ aging did not boost Q2 task back to Q0")
        print(q.output[-1500:])
        q.stop()
        sys.exit(1)
    print("  aging (Q2 -> Q0): OK")

    q.stop()
    print("OK")


def test_false_positive():
    print("Test False Positives under Legitimate Workloads")
    q = QEMU(True)
    q.wait_daemon()

    q.clear_output()
    m = q.run_prog_checked("stressfs", r"stressfs starting", timeout=15)
    if m is None:
        print("FAIL: stressfs did not start")
        q.stop()
        sys.exit(1)
    time.sleep(5)
    q.read()
    if re.search(r"\[EDR (ALERT|WARN)\]", q.output):
        print("FAIL: EDR generated false positive during stressfs")
        print(q.output[-1500:])
        q.stop()
        sys.exit(1)

    m = q.run_prog_checked("legit_load", r"(LEGIT_LOAD_DONE|LEGIT_LOAD_FAIL)", timeout=30)
    if m is None or "LEGIT_LOAD_DONE" not in m.group(0):
        print("FAIL: legit_load did not complete cleanly")
        print(q.output[-1500:])
        q.stop()
        sys.exit(1)

    q.read()
    if re.search(r"\[EDR (ALERT|WARN)\]", q.output):
        print("FAIL: EDR generated false positive during legit_load")
        print(q.output[-1500:])
        q.stop()
        sys.exit(1)

    q.stop()
    print("OK: No false positives during legitimate workloads.")


def test_unquarantine():
    print("Test Administrative Unquarantine & Hold-Mode Flow")
    q = QEMU(True)
    q.wait_daemon()

    # 1. Negative: unprivileged binary cannot release processes.
    m = q.run_prog_checked("unquarantine 1", r"denied or not found", 10)
    if m is None:
        print("FAIL: unprivileged unquarantine was not denied")
        q.stop()
        sys.exit(1)
    print("  negative case (unprivileged denied): OK")

    # 2. Root shell enters hold mode so quarantined victims stay suspended until released.
    m = q.run_prog_checked("edr-mode hold", r"edr-mode: hold", 10)
    if m is None:
        print("FAIL: root shell could not enter edr-mode hold")
        q.stop()
        sys.exit(1)

    released_ok = False
    for attempt in (1, 2):
        q.run_prog("rm bomb_alive", r"\$ ", 5)
        q.clear_output()
        q.cmd("bomb &\n")
        time.sleep(3)

        pid = None
        deadline = time.time() + 12
        while time.time() < deadline and pid is None:
            q.cmd("ps_monitor once\n")
            time.sleep(2)
            q.read()
            pids = [
                int(x)
                for x in re.findall(
                    r"(\d+)\s+\d+\s+\d+\s+\d+\s+\S+\s+\[QUARANTINE\]", q.output
                )
            ]
            if pids:
                pid = min(pids)
        if pid is None:
            print(f"  attempt {attempt}: no QUARANTINE observed")
            time.sleep(12)
            continue
        print(f"  attempt {attempt}: quarantined root pid={pid}, releasing via edr-release...")

        m = q.run_prog_checked(f"edr-release {pid}", r"(released|denied)", 15)
        if m is None or "denied" in m.group(0):
            print(f"  attempt {attempt}: edr-release failed")
            time.sleep(12)
            continue

        deadline = time.time() + 25
        while time.time() < deadline:
            time.sleep(1)
            q.read()
            if "BOMB_ALIVE_AFTER_RELEASE" in q.output:
                released_ok = True
                break
            m2 = q.run_prog("cat bomb_alive", r"BOMB_ALIVE_AFTER_RELEASE", 5)
            if m2 is not None:
                released_ok = True
                break
        if released_ok:
            break
        time.sleep(12)

    q.run_prog_checked("edr-mode enforce", r"edr-mode: enforce", 10)
    q.stop()

    if released_ok:
        print("OK")
    else:
        print("FAIL: quarantined tree did not resume after release")
        print(q.output[-1500:])
        sys.exit(1)


def test_global_pressure():
    print("Test Global PID-Pressure Limiter (Multi-Lineage Distributed Bomb)")
    q = QEMU(True)
    q.wait_daemon()

    q.run_prog("rm pressure_limited", r"\$ ", 5)

    # Launch 4 independent lineages of 12 processes each (= 48 + system procs >= 48),
    # each below Tier-1 (paced) and Tier-2 (12 < 16), exercising Tier-3 global limit.
    for _ in range(4):
        q.cmd("pressure worker &\n")
        time.sleep(0.3)

    # Wait for all 4 workers to finish their 2x sleep(10) paced batches (~3s).
    time.sleep(4.5)

    m = q.run_prog_checked(
        "pressure", r"^(GLOBAL_PRESSURE_PASS|GLOBAL_PRESSURE_FAIL)$", 30
    )
    ok = m is not None and m.group(0) == "GLOBAL_PRESSURE_PASS"
    if not ok:
        m2 = q.run_prog("cat pressure_limited", r"^PASS$", 5)
        if m2 is not None and "GLOBAL_PRESSURE_FAIL" not in q.output:
            ok = True

    q.stop()
    if ok:
        print("OK: global pressure limiter engaged")
    else:
        print("FAIL: global pressure limiter did not engage")
        print(q.output[-1500:])
        sys.exit(1)


def test_persistent_log():
    print("Test Persistent Alert Log (/edr.log) & Reboot Survival")
    q = QEMU(True)
    q.wait_daemon()

    q.clear_output()
    q.cmd("multitest\n")
    deadline = time.time() + 20
    alert_seen = False
    while time.time() < deadline:
        time.sleep(0.5)
        q.read()
        ok, _ = q.match(r".*\[EDR ALERT\].*quarantined.*", exit=False)
        if ok:
            alert_seen = True
            break
    if not alert_seen:
        print("FAIL: no EDR alert generated for persistent log test")
        q.stop()
        sys.exit(1)

    time.sleep(2)
    m = q.run_prog_checked("cat /edr.log", r"quarantined", 15)
    q.stop()
    if m is None:
        print("FAIL: persistent log missing alert before reboot")
        sys.exit(1)

    # Reboot QEMU WITHOUT resetting fs.img and verify /edr.log survives intact.
    q2 = QEMU(reset=False)
    q2.wait_daemon()
    m2 = q2.run_prog_checked("edr_log", r"quarantined", 15)
    q2.stop()
    if m2 is None:
        print("FAIL: persistent log lost alert across reboot")
        sys.exit(1)

    print("OK: persistent log recorded alert and survived reboot")


def test_all():
    test_edr()
    test_edr_evasion()
    test_security()
    test_mlfq()
    test_false_positive()
    test_unquarantine()
    test_global_pressure()
    test_persistent_log()
    print("ALL SUITE TESTS PASSED")


def _stats(values):
    return {
        "min": min(values),
        "median": statistics.median(values),
        "max": max(values),
        "stdev": statistics.stdev(values) if len(values) > 1 else 0.0,
    }


def test_benchmark():
    print(f"=== BENCHMARK: MLFQ vs RR ({BENCH_RUNS} runs/cell, SMP) ===")
    results = {}

    for mode_name, target in [("MLFQ", "qemu"), ("RR", "qemu-rr")]:
        print(f"\n--- {mode_name} ({target}) ---")
        q = QEMU(reset=True, make_target=target)
        q.wait_daemon()
        results[mode_name] = {}

        # 1. CPU-bound throughput
        cpu_samples = []
        for i in range(BENCH_RUNS):
            m = q.run_prog_checked("bench_rr", r"total_ticks=(\d+)", timeout=90)
            if m is None:
                print(f"FAIL: [cpu] run {i + 1} timed out for {mode_name}")
                q.stop()
                sys.exit(1)
            val = int(m.group(1))
            cpu_samples.append(val)
            print(f"  [cpu] run {i + 1}: {val} ticks")
        results[mode_name]["cpu"] = _stats(cpu_samples)

        # 2. Interactive responsiveness under oversubscribed CPU contention
        resp_samples = []
        lat_samples = []
        for i in range(BENCH_RUNS):
            m = q.run_prog_checked(
                "bench_int",
                r"INTERACTIVE_DONE response_ticks=(\d+) latency_ticks=(\d+) avg_x10=(\d+)",
                timeout=90,
            )
            if m is None:
                print(f"FAIL: [interactive] run {i + 1} timed out for {mode_name}")
                q.stop()
                sys.exit(1)
            resp_avg = int(m.group(3)) / 10.0
            lat_total = int(m.group(2))
            resp_samples.append(resp_avg)
            lat_samples.append(lat_total)
            print(
                f"  [interactive] run {i + 1}: avg_response={resp_avg:.1f} ticks (total_latency={lat_total} ticks)"
            )
        results[mode_name]["interactive"] = _stats(resp_samples)
        results[mode_name]["latency"] = _stats(lat_samples)
        q.stop()

    with open(BENCH_CSV, "w", encoding="utf-8") as f:
        f.write("mode,metric,runs,min,median,max,stdev\n")
        for mode in results:
            for key, st in results[mode].items():
                f.write(
                    f"{mode},{key},{BENCH_RUNS},{st['min']},"
                    f"{st['median']},{st['max']},{st['stdev']:.3f}\n"
                )
    print(f"\nWrote {BENCH_CSV}")

    try:
        import matplotlib

        matplotlib.use("Agg")
        import matplotlib.pyplot as plt

        metrics = ["cpu", "interactive"]
        x = list(range(len(metrics)))
        width = 0.35
        fig, ax = plt.subplots(figsize=(7, 4))
        for off, (mode, color) in zip(
            (-width / 2, width / 2), [("MLFQ", "#2a9d8f"), ("RR", "#e76f51")]
        ):
            vals = [results[mode][k]["median"] for k in metrics]
            errs = [results[mode][k]["stdev"] for k in metrics]
            ax.bar(
                [xi + off for xi in x],
                vals,
                width,
                yerr=errs,
                label=mode,
                color=color,
                capsize=4,
            )
        ax.set_xticks(x)
        ax.set_xticklabels(
            ["CPU-bound throughput (ticks)", "Interactive response (ticks/iter)"]
        )
        ax.set_ylabel("ticks (lower is better)")
        ax.set_title(
            f"MLFQ vs Round-Robin (median of {BENCH_RUNS} runs, error=stdev)"
        )
        ax.legend()
        fig.tight_layout()
        fig.savefig(BENCH_PNG, dpi=120)
        print(f"Wrote {BENCH_PNG}")
    except ImportError:
        print("(matplotlib not installed - skipped plot)")

    print("\n" + "=" * 68)
    print(f"  {'Metric':<40} {'MLFQ':>10} {'RR':>10}")
    print(f"  {'-' * 40} {'-' * 10} {'-' * 10}")
    for key, label in [
        ("cpu", "CPU-bound median [ticks]"),
        ("interactive", "Interactive resp/iter median [ticks]"),
        ("latency", "Interactive extra latency [ticks]"),
    ]:
        m = results["MLFQ"][key]["median"]
        r = results["RR"][key]["median"]
        print(f"  {label:<40} {m:>10} {r:>10}")
    print("=" * 68)
    print("OK")


def main():
    print(args)
    funcs = [
        (obj, name)
        for name, obj in inspect.getmembers(sys.modules[__name__])
        if inspect.isfunction(obj) and name.startswith("test_")
    ]

    exact_name = f"test_{args.testrex}"
    exact = [(f, n) for (f, n) in funcs if n == exact_name]
    if exact:
        exact[0][0]()
        return

    rex = r"%s" % args.testrex
    matched = [(f, n) for (f, n) in funcs if re.search(rex, n)]
    if matched:
        for f, _ in matched:
            f()
    else:
        test_usertests(test=args.testrex)


main()
