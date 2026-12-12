# Devpost Packaging Draft — QNX Real-Time Jitter Probe

> **Status:** Local draft only — **NOT submitted to Devpost yet**. GitHub repo created 2026-12-12 (push pending William authorizing Muse's GitHub app for the new repo); YouTube demo uploaded public 2026-12-12. Confirm team details before submitting prior to **Dec 16, 2026 03:00 Beijing (Dec 15, 14:00 ET)**.

---

## (a) Submission-Ready Project Description Draft

*(Target length: 150–250 words. Category: **Low-level Software** + **Best Use of QNX-specific Technologies** bonus.)*

**QNX Real-Time Jitter Probe** is a lightweight, QNX-native C microbenchmark and host-side analysis toolkit built for **QNX Neutrino 8.0** that makes priority inversion — and QNX's kernel priority-inheritance fix — directly measurable and reproducible.

In real-time systems, unbounded priority inversion occurs when a medium-priority task preempts a low-priority mutex holder while a high-priority task waits. Our probe pins three `SCHED_FIFO` threads to CPU 0 (`ThreadCtl(_NTO_TCTL_RUNMASK_GET_AND_SET)`): `jitter_high` (priority 30), `jitter_med` (priority 20, 3,000 us CPU burn), and `jitter_low` (priority 10, 200 us critical section). Using QNX synchronous IPC (`ChannelCreate(_NTO_CHF_FIXED_PRIORITY)`, `MsgSend`, `MsgReceive`, `MsgReply`) and cycle-accurate `ClockCycles()` timestamps, the probe runs 1,000 messages back-to-back with identical parameters, toggling only `pthread_mutexattr_setprotocol()` between `PTHREAD_PRIO_NONE` (`plain`) and `PTHREAD_PRIO_INHERIT` (`pi`).

On our QNX 8.0.0 x86_64 guest (`1,000` iterations, `10 ms` period, `1,000 us` deadline), enabling priority inheritance cuts deadline misses from **1,000/1,000 (100.00%)** to **1/1,000 (0.10%)**, reduces median (`p50`) latency **9.93x** (`3,377.14 us` to `340.05 us`), `p95` **7.78x** (`3,629.88 us` to `466.30 us`), `p99` **7.56x** (`4,442.50 us` to `587.64 us`), and `max` **7.92x** (`16,840.42 us` to `2,126.51 us`). We also captured a live QNX `tracelogger` kernel trace (`procnto-smp-instr`) and verified priority inheritance event-by-event with `traceprinter`.

**Honest environment caveat:** Measurements ran under QEMU 8.2.2 TCG software emulation (no KVM); absolute timings include emulation/host overhead and carry no absolute bare-metal real-time guarantees. Only the relative `plain`-vs-`pi` comparison on the identical setup is meaningful.

---

## (b) Devpost Pre-Submit Checklist

### Project Metadata
- [ ] **NOT DONE** — **Project Title:** `QNX Real-Time Jitter Probe`
- [ ] **NOT DONE** — **Tagline / One-liner (≤ 60–100 chars):** `Measuring priority inversion & kernel PI on QNX 8.0 via native IPC + tracelogger.`
- [ ] **NOT DONE** — **Primary Track / Category:** `Low-level Software`
- [ ] **NOT DONE** — **Bonus Prize Selection:** `Best Use of QNX-specific Technologies` (highlight: `ChannelCreate(_NTO_CHF_FIXED_PRIORITY)`, `MsgSend`/`MsgReceive`/`MsgReply`, `ClockCycles()` + `SYSPAGE_ENTRY(qtime)`, `ThreadCtl` runmask, `PTHREAD_PRIO_INHERIT`, and `tracelogger` + `traceprinter` kernel trace)
- [ ] **NOT DONE** — **Built With tags:** `qnx`, `qnx-sdp-8.0`, `c`, `qemu`, `python`, `matplotlib`, `posix`, `tracelogger`

### Required Links & Media
- [ ] **REPO CREATED 2026-12-12, PUSH PENDING** — **Public GitHub Repository URL:** https://github.com/9395362-gif/qnx-rt-jitter-probe (public, still empty at last check). Push is blocked until William authorizes Muse's GitHub app for this new repository; then push the screened text files plus the chart PNGs and `host/trace_pi.kev` via web upload, and verify the repo renders before pasting the URL into Devpost.
- [x] **DONE 2026-12-12** — **Public Demo Video URL:** https://youtu.be/NmGsw5aX_Q4 (2:54, Public, channel "William" @user-uq9mi1zy8b). Paste URL into Devpost.
- [ ] **NOT DONE** — **Gallery Screenshots (READY locally — upload to Devpost):**
  1. `docs/real_timeseries.png` — Per-message wakeup latency across 1,000 iterations (`1,000/1,000` vs `1/1,000` misses, TCG footnote included)
  2. `docs/real_summary.png` — Grouped bar chart of `p50`, `p95`, `p99`, and `max` latency (TCG footnote included)
  3. `docs/real_cdf.png` — Latency histogram + empirical CDF showing separation across the `1,000 us` deadline (TCG footnote included)
  *(Optional 4th screenshot: terminal capture of `host/run_probe.py` table or `traceprinter` PI excerpt from `docs/TRACE.md`.)*

### Team & Submission Details
- [ ] **NOT DONE** — **Team Information:** Confirm solo entrant or add teammates' Devpost accounts and roles.
- [ ] **NOT DONE** — **Verify Devpost Rules & Eligibility:** Confirm non-commercial QNX Everywhere SDP 8.0 licence compliance, public repo accessibility in an incognito window, and working video playback.
- [ ] **NOT DONE** — **Final Submit on Devpost (`https://qnx.devpost.com`):** Click Submit before **Dec 16, 2026 03:00 Beijing (Dec 15, 14:00 ET)**.
