# QNX Real-Time Jitter Probe

**QNX Global Developer Hackathon Entry**
Category: **Low-level Software** (+ **Best Use of QNX-specific Technologies** bonus)

> **Important Honest Caveat — QEMU TCG Software Emulation (No KVM):**
> All measurements in this repository were captured inside a **QNX Neutrino 8.0.0 x86_64** guest running under **QEMU 8.2.2 in TCG software emulation mode** (no `/dev/kvm` hardware virtualization on the host VM).
> Under TCG, **absolute timings are NOT real-time measurements** and **no absolute real-time guarantees are claimed**. Software CPU emulation and host OS scheduling introduce overhead and occasional multi-millisecond spikes that do not occur on bare-metal QNX hardware. Only the **relative comparison** between `--mode plain` (`PTHREAD_PRIO_NONE`) and `--mode pi` (`PTHREAD_PRIO_INHERIT`) on the exact same setup, binary, and workload is meaningful.

---

## What It Is

**QNX Real-Time Jitter Probe** (`src/jitter_probe.c`) is a self-contained, QNX-native C microbenchmark and host-side analysis toolkit that **measures priority inversion directly inside QNX Neutrino 8.0** — and proves the kernel's priority-inheritance fix with cycle-accurate timestamps and a live kernel event trace.

Three `SCHED_FIFO` threads pinned to CPU `0` (`ThreadCtl(_NTO_TCTL_RUNMASK_GET_AND_SET, ...)`) contend deterministically on every message (`1,000` iterations, `10 ms` period, `1,000 us` deadline):

- **`jitter_high` (`SCHED_FIFO 30`):** Blocks on QNX native IPC (`ChannelCreate(_NTO_CHF_FIXED_PRIORITY)` + `MsgReceive`), triggers the medium-priority CPU burner (`sem_post`), replies via `MsgReply`, and acquires `shared_mtx`.
- **`jitter_med` (`SCHED_FIFO 20`):** Burns CPU for `3,000 us` per burst.
- **`jitter_low` (`SCHED_FIFO 10`):** Holds `shared_mtx`, timestamps `ClockCycles()` (`SYSPAGE_ENTRY(qtime)->cycles_per_sec`), sends via `MsgSend`, and performs a `200 us` critical section before unlocking.

The **only** difference between the two runs is the mutex protocol set explicitly via `pthread_mutexattr_setprotocol()`:
- `--mode plain` (`PTHREAD_PRIO_NONE`) — exposes classic unbounded priority inversion: `jitter_med` preempts `jitter_low` while `jitter_high` waits on `shared_mtx`.
- `--mode pi` (`PTHREAD_PRIO_INHERIT`) — QNX Neutrino immediately boosts `jitter_low` to priority `30` so `jitter_med` cannot preempt it, cutting latency and eliminating inversion-induced deadline misses.

---

## Real QNX 8.0 Guest Results (Plain vs. PI)

Measured back-to-back on `QNX noname 8.0.0 2026/10/30-09:10:05EDT x86pc x86_64` under QEMU 8.2.2 TCG (`--iterations 1000 --period 10000 --deadline 1000 --burn 3000 --work 200`). Exact numbers from [`docs/RESULTS.md`](docs/RESULTS.md), validated from [`host/real_plain.csv`](host/real_plain.csv) and [`host/real_pi.csv`](host/real_pi.csv):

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

Enabling `PTHREAD_PRIO_INHERIT` cuts `p50`/`p95`/`p99`/`max` by **7.56x–9.93x** and drops deadline misses from **1,000/1,000 (100.00%)** to **1/1,000 (0.10%)** (the single PI miss at `seq=855`, `2,126.51 us`, is a host/TCG scheduling stall reported unmodified).

![Per-message wakeup latency in plain vs PI mode on QNX 8.0 under QEMU TCG](docs/real_timeseries.png)
![Percentile and worst-case latency summary on QNX 8.0 under QEMU TCG](docs/real_summary.png)

*(Full distribution/CDF plot and detailed analysis: [`docs/RESULTS.md`](docs/RESULTS.md) and [`docs/METHODOLOGY.md`](docs/METHODOLOGY.md).)*

---

## Best Use of QNX-Specific Technologies

Beyond standard POSIX threads, the project exercises and verifies core QNX Neutrino 8.0 primitives end-to-end:

- **Native synchronous IPC:** `ChannelCreate(_NTO_CHF_FIXED_PRIORITY)`, `ConnectAttach`, `MsgSend`, `MsgReceive`, and `MsgReply` — using `_NTO_CHF_FIXED_PRIORITY` explicitly so the receiver does not silently inherit sender priority during `MsgReceive`, isolating the mutex as the sole inversion point.
- **QNX Neutrino kernel priority inheritance:** explicit `pthread_mutexattr_setprotocol()` toggling between `PTHREAD_PRIO_NONE` and `PTHREAD_PRIO_INHERIT`.
- **Cycle-accurate kernel timing & CPU pinning:** `ClockCycles()` scaled by `SYSPAGE_ENTRY(qtime)->cycles_per_sec` (`1,493,805,287 Hz` on guest) and `ThreadCtl(_NTO_TCTL_RUNMASK_GET_AND_SET, ...)`.
- **Instrumented kernel trace (`tracelogger` + `traceprinter`):** We captured a live kernel event trace ([`host/trace_pi.kev`](host/trace_pi.kev), `388 KB`, `25,047` decoded lines) from `/proc/boot/procnto-smp-instr` during a `--mode pi` run and verified with QNX SDP 8.0 `traceprinter` that `jitter_low` (`tid:4`) is immediately dispatched ahead of ready `jitter_med` (`tid:3`) when `jitter_high` (`tid:2`) enters `THMUTEX`. See [`docs/TRACE.md`](docs/TRACE.md).

---

## How to Reproduce

Requirements: Linux host with **QNX SDP 8.0** (`/home/hatch/qnx800/qnxsdp-env.sh`), **QEMU 8.2.2** (`qemu-system-x86_64`), **tmux**, **Python 3.12+**, and **matplotlib**.

### One-command end-to-end repro

```bash
# Fast path: rebuilds src/jitter_probe, skips mkqnximage if vm/output/ifs.bin is up to date,
# reuses running QEMU guest (tmux 'qnxvm' / SSH port 2222) or boots via vm/run.sh,
# runs both plain and pi modes (1000 iterations), copies CSVs back, and regenerates table + plots:
make repro
# (equivalent to: ./scripts/repro.sh)
```

**Image rebuild skip logic:** `scripts/repro.sh` skips `mkqnximage` when `vm/output/ifs.bin` and `vm/output/disk-qemu.vmdk` already exist AND no source file in `src/` (`*.c`, `*.h`, `Makefile`) is newer than `vm/output/ifs.bin`. To force a full QEMU image rebuild:

```bash
make repro-rebuild
# (equivalent to: ./scripts/repro.sh --rebuild-image)
```

### Host-only table & plot regeneration (from saved real CSVs)

```bash
make table   # python3 host/run_probe.py host/real_plain.csv host/real_pi.csv --deadline 1000
make plots   # python3 host/plot.py --plain host/real_plain.csv --pi host/real_pi.csv --deadline 1000 --out-dir docs --prefix real
```

To stop the QEMU guest cleanly after a run: `tmux send-keys -t qnxvm C-a x`.

---

## Project Layout

```text
.
├── Makefile                     # Top-level targets: build, check, clean, repro, repro-rebuild, table, plots
├── README.md                    # Project overview, real results, repro guide, TCG caveat
├── LICENSE                      # MIT license
├── LICENSE-STEP.md              # How the license was added
├── src/
│   ├── jitter_probe.c           # QNX-native C probe (MsgSend/MsgReceive, SCHED_FIFO, ClockCycles, PI mutex)
│   └── Makefile                 # Cross-compile with qcc -Vgcc_ntox86_64 -Wall -Wextra -O2
├── scripts/
│   └── repro.sh                 # Executable end-to-end build/boot/run/copy/plot script
├── host/
│   ├── run_probe.py             # CSV/JSON validator and plain-vs-PI summary table generator
│   ├── plot.py                  # Generates timeseries, histogram+CDF, and summary bar PNGs (with TCG footnote)
│   ├── real_plain.csv           # Real QNX 8.0 guest data: 1,000 samples (--mode plain)
│   ├── real_pi.csv              # Real QNX 8.0 guest data: 1,000 samples (--mode pi)
│   ├── trace_pi.kev             # Real QNX 8.0 tracelogger kernel trace (--mode pi, 50 iterations)
│   └── testdata/                # Clearly labelled SYNTHETIC fixtures for offline pipeline checks
│       ├── README.md
│       ├── SYNTHETIC_plain.csv
│       └── SYNTHETIC_pi.csv
├── vm/
│   └── run.sh                   # Launches QNX 8.0 QEMU x86_64 guest (TCG, SSH forwarded on localhost:2222)
└── docs/
    ├── METHODOLOGY.md           # Thread model, QNX primitives, metric definitions, TCG caveat
    ├── RESULTS.md               # Full real QNX 8.0 guest results table, interpretation, plots
    ├── TRACE.md                 # tracelogger + traceprinter kernel event verification
    ├── DEMO_SCRIPT.md           # <=3-min Devpost demo video script (shot list + narration)
    ├── DEVPOST.md               # Devpost submission copy draft and pre-submit checklist
    ├── real_timeseries.png      # Real guest latency time-series plot
    ├── real_cdf.png             # Real guest histogram + empirical CDF plot
    ├── real_summary.png         # Real guest p50/p95/p99/max bar chart
    ├── synthetic_test_timeseries.png  # Synthetic-fixture pipeline check plot (not real data)
    ├── synthetic_test_cdf.png         # Synthetic-fixture pipeline check plot (not real data)
    └── synthetic_test_summary.png     # Synthetic-fixture pipeline check plot (not real data)
```

Generated locally during reproduction and intentionally not in this repository: the compiled `src/jitter_probe` binary, the QNX image artifacts under `vm/output/` (`ifs.bin`, `disk-qemu.vmdk`), and machine-local mkqnximage/SSH configuration under `vm/local/`.
