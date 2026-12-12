# Demo Video Script — QNX Real-Time Jitter Probe

- **Target runtime:** ~2 min 45 sec – 2 min 55 sec (**hard Devpost limit: ≤ 3:00**)
- **Format:** Screen recording (1080p, 16:9) of Linux host terminal + live QNX 8.0 QEMU guest SSH session + generated plots/table. Voiceover in clear, steady cadence (~135–145 words/min; total spoken script ~405 words).
- **Pre-recording prep (before hitting Record):**
  1. Ensure QNX 8.0 guest is booted (`tmux new-session -d -s qnxvm ./vm/run.sh`, ~12 s, and `sshd` up on port 2222) or run `make repro` once beforehand.
  2. Open terminal at `/home/hatch/workspace/qnx` with large readable monospace font (16–18 pt).
  3. Have `docs/real_timeseries.png`, `docs/real_cdf.png`, `docs/real_summary.png`, and `docs/RESULTS.md` ready in tabs or an image viewer.
  4. Keep the honest TCG caveat visible on screen whenever numbers are shown — never claim absolute bare-metal real-time guarantees.

---

## Shot List & Word-for-Word Narration

### Shot 1 — Hook (0:00–0:15)
- **Visual:** Split-screen or full-screen `docs/real_summary.png` showing the red Plain bars (`3,377 us` p50, `1,000/1,000` misses) next to the blue PI bars (`340 us` p50, `1/1,000` misses).
- **On-screen text (lower third):**
  `QNX Real-Time Jitter Probe`
  `Plain: 1,000 / 1,000 misses  ->  PI: 1 / 1,000 misses`
- **Narration (~34 words):**
  > "One thousand out of one thousand deadlines missed — versus one out of one thousand. Same QNX 8.0 guest, same binary, same workload. The only change? Turning on QNX Neutrino's priority inheritance."

---

### Shot 2 — What It Is (0:15–0:45)
- **Visual:** Briefly show `README.md` thread diagram / `src/jitter_probe.c` highlighting `ChannelCreate(_NTO_CHF_FIXED_PRIORITY)`, `MsgSend`/`MsgReceive`, `ClockCycles()`, `ThreadCtl(_NTO_TCTL_RUNMASK_GET_AND_SET)`, and `pthread_mutexattr_setprotocol()`.
- **On-screen text:**
  `3 SCHED_FIFO threads pinned to CPU 0:`
  `HIGH (30) -> MsgReceive + shared_mtx`
  `MED  (20) -> 3,000 us CPU burn`
  `LOW  (10) -> MsgSend + 200 us critical section`
- **Narration (~72 words):**
  > "QNX Real-Time Jitter Probe is a QNX-native C microbenchmark that measures priority inversion directly inside QNX Neutrino 8.0. Three SCHED_FIFO threads are pinned to CPU zero: a high-priority receiver at priority thirty, a medium-priority CPU burner at twenty, and a low-priority sender at ten. LOW holds a shared mutex and messages HIGH via QNX MsgSend and MsgReceive on a fixed-priority channel. Using ClockCycles, we measure wakeup latency with PTHREAD_PRIO_NONE versus PTHREAD_PRIO_INHERIT."

---

### Shot 3 — Live Run in the QNX 8.0 Guest (0:45–1:30)
- **Visual:** Terminal connected via SSH (`port 2222`) into the live QNX 8.0.0 QEMU guest (`uname -a` visible at top). Run `--mode plain` (show human summary + JSON output; speed up or trim dead wait to ~6 s if needed, or run `--iterations 1000` live at 2x during the 12 s loop), then run `--mode pi` immediately after and highlight the live `Deadline misses` and `p50` lines.
- **Commands shown in terminal:**
  ```bash
  ssh -i ~/.ssh/id_ed25519 -p 2222 root@localhost \
    '/tmp/jitter_probe --mode plain --iterations 1000 --period 10000 --deadline 1000 --out /tmp/real_plain.csv'
  ssh -i ~/.ssh/id_ed25519 -p 2222 root@localhost \
    '/tmp/jitter_probe --mode pi --iterations 1000 --period 10000 --deadline 1000 --out /tmp/real_pi.csv'
  ```
- **On-screen text:**
  `Live on QNX Neutrino 8.0.0 x86_64 (QEMU TCG)`
  `Mode 1: plain (PTHREAD_PRIO_NONE) -> 100% misses`
  `Mode 2: pi (PTHREAD_PRIO_INHERIT) -> ~9.9x lower p50`
- **Narration (~92 words):**
  > "Let's run it live on our QNX 8.0 guest. First, plain mode with PTHREAD_PRIO_NONE, one thousand messages at a ten-millisecond period and a one-millisecond deadline. When HIGH blocks on the mutex, MEDIUM preempts LOW and burns three milliseconds first — every single message misses its deadline, with median latency around three point four milliseconds. Now the exact same binary in PI mode with PTHREAD_PRIO_INHERIT. The kernel immediately boosts LOW to priority thirty while HIGH waits, so MEDIUM cannot cut in. Median latency drops nearly tenfold, straight under the one-millisecond line."

---

### Shot 4 — Plots, Results Table & Kernel Trace (1:30–2:15)
- **Visual:**
  1. (1:30–1:42) Terminal output of `python3 host/run_probe.py host/real_plain.csv host/real_pi.csv --deadline 1000` showing the side-by-side comparison table.
  2. (1:42–1:55) `docs/real_timeseries.png` (red band ~3,377 us vs blue band ~340 us across 1,000 samples, pointing out the single `seq=855` outlier).
  3. (1:55–2:05) `docs/real_cdf.png` (histogram + empirical CDF separating `p99=4,442.5 us` plain vs `p99=587.6 us` PI across the `1,000 us` deadline).
  4. (2:05–2:15) Quick cut to `docs/TRACE.md` excerpt decoded by QNX SDP 8.0 `traceprinter` from `host/trace_pi.kev` (`THMUTEX tid:2` -> immediate `THRUNNING tid:4`, while ready `tid:3` waits).
- **On-screen text:**
  `p50: 3,377.14 us -> 340.05 us (9.93x lower)`
  `p99: 4,442.50 us -> 587.64 us (7.56x lower)`
  `Verified in procnto-smp-instr via tracelogger + traceprinter`
- **Narration (~95 words):**
  > "Our host Python pipeline validates the raw CSVs and renders the full comparison. Across one thousand messages, priority inheritance cuts median latency nine-point-nine-x from three-thousand-three-hundred-seventy-seven microseconds down to three-hundred-forty, and p99 seven-point-six-x from four-thousand-four-hundred-forty-three down to five-hundred-eighty-eight microseconds. In the time-series and CDF plots, the two distributions separate cleanly across the one-millisecond deadline. We even captured a live QNX tracelogger kernel trace and decoded it with traceprinter, confirming that the moment HIGH enters THMUTEX, the microkernel dispatches LOW ahead of ready MEDIUM."

---

### Shot 5 — Honest TCG Caveat & What This Proves (2:15–2:45)
- **Visual:** Zoom briefly on the bottom footnote of `docs/real_timeseries.png` (`QNX 8.0 on QEMU 8.2.2 TCG (no KVM) — relative plain-vs-PI comparison only; no absolute real-time guarantees.`) and `docs/METHODOLOGY.md` section 5.
- **On-screen text:**
  `Honest Engineering Note:`
  `QEMU 8.2.2 TCG (no KVM) = software emulation`
  `Relative plain-vs-PI proof — NOT bare-metal RT bounds`
- **Narration (~66 words):**
  > "One important engineering caveat: this environment has no KVM, so QEMU runs in TCG software emulation mode. Absolute microsecond numbers under TCG include host scheduling jitter — that's why PI mode still has one outlier miss at sequence eight-fifty-five — and we make zero absolute real-time claims. What the controlled back-to-back comparison genuinely proves is QNX Neutrino's priority-inheritance mechanism eliminating priority-inversion stalls under identical load."

---

### Shot 6 — Close & Reproducibility (2:45–3:00)
- **Visual:** Show `make repro` command in `README.md` + final title card with repository placeholder.
- **On-screen text:**
  `Reproduce in one command: make repro`
  `GitHub: https://github.com/<YOUR-HANDLE>/qnx-rt-jitter-probe`
  `QNX Global Developer Hackathon — Low-level Software`
- **Narration (~34 words):**
  > "Everything — cross-compilation, guest execution, CSV validation, and plot generation — reproduces in one command with make repro. Check out the full source code, raw data, and kernel trace at the GitHub link below. Thanks for watching."

---

## Timing & Compliance Check
- **Total spoken words:** ~393 words (~2 min 45 sec at 140 wpm; leaves 15 s buffer below the 3:00 Devpost cap).
- **Numbers verified against `docs/RESULTS.md`:** `1,000/1,000` vs `1/1,000`, `p50` `3,377.14 us` vs `340.05 us` (`9.93x`), `p99` `4,442.50 us` vs `587.64 us` (`7.56x`), `seq=855` outlier.
- **Honesty check:** Explicit QEMU TCG (no KVM) caveat spoken in Shot 5 and visible in all plot footnotes; zero absolute real-time claims.
