# Methodology — QNX Real-Time Jitter Probe

## 1. What Is Measured

`src/jitter_probe.c` measures **end-to-end wakeup + shared-resource latency** of a
high-priority `SCHED_FIFO` receiver thread on QNX Neutrino 8.0 under deterministic
CPU contention from a medium-priority thread.

For each message `seq` (`0 .. iterations - 1`, default `1000`, period `10 ms`):

1. The **LOW** sender acquires `shared_mtx`, stamps `send_cycles = ClockCycles()`,
   and sends a message to the **HIGH** receiver via QNX native IPC (`MsgSend`).
2. The **HIGH** receiver — blocked on `MsgReceive` with zero busy-wait — wakes up,
   releases one deterministic CPU-burn burst to the **MEDIUM** burner (`sem_post`),
   unblocks LOW via `MsgReply`, and attempts to lock `shared_mtx`.
3. Because LOW still holds `shared_mtx` while executing its short critical section
   (`--work`, default `200 us`), HIGH blocks on `shared_mtx`.
4. Once LOW finishes its critical section and unlocks `shared_mtx`, HIGH acquires
   the mutex, immediately records `recv_cycles = ClockCycles()`, and computes:

   ```text
   latency_cycles = recv_cycles - send_cycles
   latency_us     = latency_cycles * 1e6 / SYSPAGE_ENTRY(qtime)->cycles_per_sec
   ```

Every sample is written to CSV (`seq,latency_cycles,latency_us`), and a single-line
JSON summary is emitted to `stdout` alongside a human-readable summary on `stderr`.

---

## 2. Thread Layout, Priorities, and QNX-Specific Primitives

All three worker threads run under `SCHED_FIFO` (`PTHREAD_EXPLICIT_SCHED`) and are
pinned to the same CPU core (CPU `0` by default via
`ThreadCtl(_NTO_TCTL_RUNMASK_GET_AND_SET, ...)`) so contention is deterministic
even on multi-vCPU QEMU guests:

| Thread | Name (`pthread_setname_np`) | Policy | Default Priority | Role |
|---|---|---|---|---|
| **HIGH** | `jitter_high` | `SCHED_FIFO` | `30` | Blocks on `MsgReceive`; acquires `shared_mtx`; records latency |
| **MEDIUM** | `jitter_med` | `SCHED_FIFO` | `20` | Burns CPU for `--burn` us (default `3000 us`) per burst |
| **LOW** | `jitter_low` | `SCHED_FIFO` | `10` | Periodic sender (`--period`, default `10000 us`); holds `shared_mtx` for `--work` us (`200 us`) |

**Key QNX Neutrino details:**

- **Fixed-priority channel (`ChannelCreate(_NTO_CHF_FIXED_PRIORITY)`):**
  By default in QNX, a receiving thread inherits the sender's priority during
  `MsgReceive`. Passing `_NTO_CHF_FIXED_PRIORITY` keeps the HIGH receiver at
  priority `30` when receiving from the LOW sender (`10`), isolating the shared
  mutex as the sole priority-inversion point.
- **Explicit mutex protocol in both modes:**
  In QNX SDP 8.0, `PTHREAD_PRIO_INHERIT` is `0` (the default) and
  `PTHREAD_PRIO_NONE` is `1`. The probe calls `pthread_mutexattr_setprotocol()`
  explicitly in both modes so neither behavior relies on implicit defaults.
- **High-resolution monotonic timestamping:**
  Uses `ClockCycles()` converted with `SYSPAGE_ENTRY(qtime)->cycles_per_sec`,
  with all sample buffers pre-allocated before the measurement loop (no dynamic
  allocation or file I/O on the critical path).

---

## 3. The Two Modes (`plain` vs `pi`)

The workload, thread priorities, IPC path, critical section (`--work`), and burner
load (`--burn`) are identical in both modes. The **only** change is the mutex
protocol on `shared_mtx`:

- **`--mode plain` (`PTHREAD_PRIO_NONE` — priority inversion exposed):**
  When HIGH (`30`) blocks on `shared_mtx` held by LOW (`10`), LOW remains at
  priority `10`. Because MEDIUM (`20`) > LOW (`10`), QNX schedules MEDIUM to run
  its full CPU burn (`3000 us`) before LOW can finish its critical section and
  release the mutex. HIGH waits behind MEDIUM and misses its `1000 us` deadline.
- **`--mode pi` (`PTHREAD_PRIO_INHERIT` — priority inheritance fix):**
  The instant HIGH (`30`) blocks on `shared_mtx`, the QNX kernel boosts LOW's
  effective priority from `10` to `30`. Because `30` > MEDIUM (`20`), MEDIUM cannot
  preempt LOW. LOW finishes its `200 us` critical section immediately, unlocks
  `shared_mtx`, drops back to `10`, and HIGH wakes well inside the `1000 us`
  deadline. MEDIUM runs its burn harmlessly afterward.

---

## 4. Reading the Metrics

- **`p50` (median):** Typical latency — 50% of messages finish faster than this.
- **`p95` / `p99`:** Tail latency — 95% / 99% of messages finish faster than this.
  In real-time systems, tail percentiles reveal preemption spikes that `mean` hides.
- **`max`:** Worst-case observed latency across all messages in the run.
- **`mean`:** Arithmetic average latency across all messages.
- **`deadline_misses` / `miss_rate_pct`:** Number (and percentage) of messages
  whose `latency_us` strictly exceeded `--deadline` (default `1000 us`).

All percentiles use linear interpolation (`idx = (p / 100) * (n - 1)`) identically
in `src/jitter_probe.c`, `host/run_probe.py`, and `host/plot.py`.

---

## 5. Important Honest Caveat — QEMU TCG Emulation (No KVM)

This development environment has **no `/dev/kvm`** hardware virtualization.
QEMU runs in **TCG (Tiny Code Generator) software emulation** mode on top of a
shared Linux host VM.

**What this means in plain language:**

- **Absolute timings under TCG are NOT real-time measurements.** Software CPU
  emulation, host OS scheduling, and emulated timer ticks add overhead and
  variance that do not exist on bare-metal QNX hardware.
- **Do NOT claim absolute real-time guarantees** (e.g., "QNX achieves X us hard
  real-time bound") from TCG numbers.
- **Only RELATIVE comparisons on the same setup are meaningful:** running the
  exact same workload, binary, priorities, and VM configuration back-to-back in
  `--mode plain` vs `--mode pi` directly demonstrates QNX kernel priority
  inheritance eliminating priority-inversion stalls and deadline misses.

---

## 6. Reproducing the Host Pipeline

```bash
# 1. Cross-compile QNX 8.0 x86-64 binary on host
source /home/hatch/qnx800/qnxsdp-env.sh
make -C src
make -C src check

# 2. On the QNX 8.0 guest (Round 2):
./jitter_probe --mode plain --iterations 1000 --period 10000 --deadline 1000 --out plain.csv
./jitter_probe --mode pi    --iterations 1000 --period 10000 --deadline 1000 --out pi.csv

# 3. On the Linux host — validate, compare, and plot:
python3 host/run_probe.py plain.csv pi.csv --deadline 1000
python3 host/plot.py --plain plain.csv --pi pi.csv --deadline 1000
```

*(Note: `host/testdata/SYNTHETIC_plain.csv` and `host/testdata/SYNTHETIC_pi.csv`
are synthetic test fixtures used strictly to verify the host analysis and plotting
scripts before Round 2 guest runs; they are clearly labelled `SYNTHETIC`.)*
