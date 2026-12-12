# QNX Real-Time Jitter Probe — Real Guest Results (QNX 8.0 on QEMU TCG)

> **Important Honest Caveat — QEMU TCG Software Emulation (No KVM):**
> These measurements were captured inside a **QNX Neutrino 8.0.0 x86_64** guest running under **QEMU 8.2.2 in TCG software emulation mode** (no `/dev/kvm` hardware virtualization on the host VM).
> Under TCG, **absolute timings are NOT real-time measurements** — software CPU emulation, host OS scheduling, and emulated timers introduce overhead and occasional multi-millisecond spikes that do not occur on bare-metal QNX hardware.
> **No absolute real-time guarantees are claimed here.** Only the **relative comparison** between `--mode plain` (`PTHREAD_PRIO_NONE`) and `--mode pi` (`PTHREAD_PRIO_INHERIT`) on the exact same setup, binary, and workload is meaningful.

---

## 1. Test Setup

| Parameter | Value |
|---|---|
| Guest OS | `QNX noname 8.0.0 2026/10/30-09:10:05EDT x86pc x86_64` (built via QNX SDP 8.0 `mkqnximage --type=qemu --arch=x86_64`) |
| Hypervisor / Mode | QEMU 8.2.2 (`qemu-system-x86_64 -smp 2 --cpu max -m 1G`), **TCG software emulation (no KVM)** |
| Probe Binary | `src/jitter_probe` (`qcc -Vgcc_ntox86_64 -Wall -Wextra -O2`, ELF64 PIE, BuildID `18a9b6043ca64ee72a85748b6c33f428`) |
| Guest `ClockCycles` Rate | `1,493,805,287 Hz` (`SYSPAGE_ENTRY(qtime)->cycles_per_sec`) |
| Thread Priorities (`SCHED_FIFO`) | `HIGH=30` (`jitter_high`), `MED=20` (`jitter_med`), `LOW=10` (`jitter_low`), all pinned to CPU `0` |
| Workload Parameters | `--iterations 1000 --period 10000 --deadline 1000 --burn 3000 --work 200` |
| Raw Guest CSVs | [`host/real_plain.csv`](../host/real_plain.csv) and [`host/real_pi.csv`](../host/real_pi.csv) |

---

## 2. Plain vs. Priority Inheritance (PI) Comparison

Both runs executed back-to-back on the same live QNX 8.0.0 guest (`~12 s` wall time per run). The **only** difference between the two runs is the mutex protocol explicitly set via `pthread_mutexattr_setprotocol()`: `PTHREAD_PRIO_NONE` (`plain`) vs. `PTHREAD_PRIO_INHERIT` (`pi`).

Validated via `python3 host/run_probe.py host/real_plain.csv host/real_pi.csv --deadline 1000`:

| Metric | Plain (`PTHREAD_PRIO_NONE`) | PI (`PTHREAD_PRIO_INHERIT`) | Delta (`PI - Plain`) |
|---|---:|---:|---:|
| **Total Messages** | 1,000 | 1,000 | +0 |
| **Deadline (us)** | 1,000.00 | 1,000.00 | — |
| **Deadline Misses (> 1000 us)** | **1,000** | **1** | **-999** |
| **Miss Rate (%)** | **100.00%** | **0.10%** | **-99.90 pp** |
| **Min Latency (us)** | 3,262.43 | 254.38 | -3,008.05 us (12.82x lower) |
| **Mean Latency (us)** | 3,438.36 | 356.21 | -3,082.15 us (9.65x lower) |
| **p50 Latency (us)** | 3,377.14 | 340.05 | -3,037.09 us (9.93x lower) |
| **p95 Latency (us)** | 3,629.88 | 466.30 | -3,163.58 us (7.78x lower) |
| **p99 Latency (us)** | 4,442.50 | 587.64 | -3,854.87 us (7.56x lower) |
| **Max Latency (us)** | 16,840.42 | 2,126.51 | -14,713.91 us (7.92x lower) |

---

## 3. Interpretation & Sanity Check

- **Expected direction confirmed across every metric:** Enabling QNX kernel priority inheritance (`PTHREAD_PRIO_INHERIT`) on the contended mutex cut deadline misses from **1,000 / 1,000 (100.00%)** to **1 / 1,000 (0.10%)**, reduced median (`p50`) latency by **9.93x** (`3,377.14 us` -> `340.05 us`), `p95` by **7.78x** (`3,629.88 us` -> `466.30 us`), `p99` by **7.56x** (`4,442.50 us` -> `587.64 us`), and worst-case `max` by **7.92x** (`16,840.42 us` -> `2,126.51 us`).
- **Matches the underlying priority-inversion mechanism:**
  - In **`plain`** mode, `HIGH` (`30`) blocks on `shared_mtx` held by `LOW` (`10`), allowing `MEDIUM` (`20`) to preempt `LOW` and run its full `3,000 us` burn before `LOW` finishes its `200 us` critical section — yielding a median latency of `3,377.14 us` (~`3,000 us` burn + `200 us` critical section + IPC/scheduling/TCG overhead).
  - In **`pi`** mode, QNX Neutrino immediately boosts `LOW`'s effective priority to `30` while `HIGH` waits on `shared_mtx`, preventing `MEDIUM` (`20`) from preempting `LOW`. `LOW` completes its `200 us` critical section and releases the mutex immediately — yielding a median latency of `340.05 us` (~`200 us` critical section + IPC/mutex/TCG overhead), with `p99` at `587.64 us` well inside the `1,000 us` deadline.
- **Honest note on TCG outliers:** The single deadline miss in `pi` mode (`seq=855`, `2,126.51 us`) and the `16,840.42 us` maximum spike in `plain` mode (`seq=881`) reflect host/TCG scheduling stalls inherent to running QEMU without KVM on a shared Linux VM. They are reported unmodified.

---

## 4. Real Guest Plots

*(All plots below are generated directly from real QNX 8.0.0 guest CSVs — no synthetic data. Relative plain-vs-pi comparison under QEMU TCG; not absolute bare-metal real-time bounds.)*

### Per-Message Wakeup Latency (Time-Series)
![Per-message wakeup latency in plain vs PI mode on QNX 8.0 under QEMU TCG](real_timeseries.png)
*Figure 1 (`docs/real_timeseries.png`): Per-message latency across 1,000 iterations on QNX 8.0 (QEMU TCG). Plain mode (`PTHREAD_PRIO_NONE`, red) consistently stalls above ~3,300 us due to priority inversion; PI mode (`PTHREAD_PRIO_INHERIT`, blue) stays well below the 1,000 us deadline except for a single TCG outlier (`seq=855`). Relative comparison only.*

### Latency Distribution & Empirical CDF
![Histogram and Empirical CDF comparing plain vs PI latency on QNX 8.0 under QEMU TCG](real_cdf.png)
*Figure 2 (`docs/real_cdf.png`): Histogram and empirical CDF showing complete separation of the bulk distributions (`p99 = 4,442.5 us` plain vs. `p99 = 587.6 us` PI) across the 1,000 us deadline on QNX 8.0 (QEMU TCG). Relative comparison only.*

### Percentile & Worst-Case Summary
![Grouped bar chart of p50, p95, p99, and max latency for plain vs PI on QNX 8.0 under QEMU TCG](real_summary.png)
*Figure 3 (`docs/real_summary.png`): `p50`, `p95`, `p99`, and `max` latency comparison (`1,000/1,000` misses plain vs. `1/1,000` misses PI) on QNX 8.0 (QEMU TCG). Relative comparison only.*

---

## 5. Reproduction Commands

```bash
# 1. Cross-compile QNX 8.0 x86-64 binary on host
source /home/hatch/qnx800/qnxsdp-env.sh
make -C src clean all check

# 2. Copy binary into running QNX 8.0 QEMU guest (port 2222) and run both modes
scp -i ~/.ssh/id_ed25519 -P 2222 src/jitter_probe root@localhost:/tmp/
ssh -i ~/.ssh/id_ed25519 -p 2222 root@localhost \
  '/tmp/jitter_probe --mode plain --iterations 1000 --period 10000 --deadline 1000 --out /tmp/real_plain.csv'
ssh -i ~/.ssh/id_ed25519 -p 2222 root@localhost \
  '/tmp/jitter_probe --mode pi --iterations 1000 --period 10000 --deadline 1000 --out /tmp/real_pi.csv'

# 3. Copy guest CSVs back to host (preserving host/testdata/SYNTHETIC_*.csv untouched)
scp -i ~/.ssh/id_ed25519 -P 2222 root@localhost:/tmp/real_plain.csv host/real_plain.csv
scp -i ~/.ssh/id_ed25519 -P 2222 root@localhost:/tmp/real_pi.csv host/real_pi.csv

# 4. Validate, tabulate, and plot on host
python3 host/run_probe.py host/real_plain.csv host/real_pi.csv --deadline 1000
python3 host/plot.py --plain host/real_plain.csv --pi host/real_pi.csv --deadline 1000 --out-dir docs --prefix real
```
