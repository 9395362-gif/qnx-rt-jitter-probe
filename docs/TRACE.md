# QNX Neutrino Kernel Trace Verification (`tracelogger` + `traceprinter`)

> **Honest TCG Caveat:** This kernel trace was captured on **QNX Neutrino 8.0.0** running under **QEMU 8.2.2 TCG software emulation (no KVM)**. Cycle deltas below illustrate relative scheduling order and QNX kernel priority-inheritance mechanics on this guest, not absolute bare-metal real-time bounds.

---

## 1. What Was Captured

To directly verify QNX Neutrino's priority inheritance inside the instrumented microkernel (`procnto-smp-instr`), we captured a live kernel event trace using QNX's native **`tracelogger`** during a 50-iteration `--mode pi` (`PTHREAD_PRIO_INHERIT`) probe run and decoded it on the Linux host with QNX SDP 8.0 **`traceprinter`**:

| Item | Value |
|---|---|
| Trace file (saved) | [`host/trace_pi.kev`](../host/trace_pi.kev) (`388,213` bytes, 25 kernel buffers) |
| Decoded size (`traceprinter`) | `25,047` text lines |
| Kernel | `/proc/boot/procnto-smp-instr` (`QNX noname 8.0.0 2026/10/30-09:10:05EDT x86pc`, kernel `2.8.0`) |
| Clock rate (`TRACE_CYCLES_PER_SEC`) | `1,493,805,287 Hz` |
| Traced workload | `/tmp/jitter_probe --mode pi --iterations 50 --period 10000 --deadline 1000` (`pid:1306646`) |
| Traced run summary | `50` messages, `0` misses (`0.00%`), `p50=407.66 us`, `p99=613.64 us`, `max=640.26 us` |
| Traced thread IDs (`PROCTHREAD_NAME`) | `tid:2` = `jitter_high` (`SCHED_FIFO 30`), `tid:3` = `jitter_med` (`SCHED_FIFO 20`), `tid:4` = `jitter_low` (`SCHED_FIFO 10`), pinned to `CPU:00` |

---

## 2. What the Kernel Trace Proves

Inside `pid:1306646`, `traceprinter` records all 50 iterations cleanly (`50` `THMUTEX`, `50` `THNANOSLEEP`, `50` `SYSTEM:TIMER`, `51` `COMM:SND_MESSAGE` / `REC_MESSAGE`, `51` `THSEM`).

Below is an unmodified excerpt from one iteration on `CPU:00` decoded by `traceprinter -f host/trace_pi.kev`:

```text
t:0xa8d4d2cc4c CPU:00 THREAD          :THRUNNING          pid:1306646 tid:2
t:0xa8d4d34992 CPU:00 COMM            :REC_MESSAGE        rcvid:0x00030001 pid:1306646
t:0xa8d4d35f13 CPU:00 KER_EXIT        :MSG_RECEIVEV/14    rcvid:0x00030001 rmsg[0]:"" (0x00000001)
t:0xa8d4d47745 CPU:00 KER_CALL        :SYNC_SEM_POST/84   sync_p:0x0000005ba60b79c8
t:0xa8d4d4e8f1 CPU:00 THREAD          :THREADY            pid:1306646 tid:3
t:0xa8d4d51c09 CPU:00 KER_EXIT        :SYNC_SEM_POST/84   ret_val:0x00000000 empty:0x00000000
t:0xa8d4d5cdc0 CPU:00 KER_CALL        :MSG_REPLYV/15      rcvid:0x00030001 status:0x00000000
t:0xa8d4d5fc64 CPU:00 COMM            :REPLY_MESSAGE      tid:4 pid:1306646
t:0xa8d4d605d3 CPU:00 THREAD          :THREADY            pid:1306646 tid:4
t:0xa8d4d610c8 CPU:00 KER_EXIT        :MSG_REPLYV/15      ret_val:0 empty:0x00000000
t:0xa8d4d7141e CPU:00 KER_CALL        :SYNC_MUTEX_LOCK/80 sync_p:0x0000005ba60b79b0
t:0xa8d4d829cb CPU:00 THREAD          :THREADY            pid:1306646 tid:4
t:0xa8d4d86616 CPU:00 THREAD          :THMUTEX            pid:1306646 tid:2
t:0xa8d4d87a98 CPU:00 THREAD          :THRUNNING          pid:1306646 tid:4
t:0xa8d4d8a4c8 CPU:00 KER_EXIT        :MSG_SENDV/11
                    status:0
                   rmsg[0]:"" (0x00000000 0x00000000 0x00000000)
t:0xa8d4de9cbb CPU:00 KER_CALL        :SYNC_MUTEX_UNLOCK/81 sync_p:0x0000005ba60b79b0
t:0xa8d4def12a CPU:00 THREAD          :THREADY            pid:1306646 tid:2
t:0xa8d4df11cd CPU:00 THREAD          :THRUNNING          pid:1306646 tid:4
t:0xa8d4df24ba CPU:00 KER_EXIT        :SYNC_MUTEX_UNLOCK/81 ret_val:0 empty:0x00000000
t:0xa8d4df446d CPU:00 THREAD          :THREADY            pid:1306646 tid:4
t:0xa8d4df575a CPU:00 THREAD          :THRUNNING          pid:1306646 tid:2
t:0xa8d4df7d61 CPU:00 KER_EXIT        :SYNC_MUTEX_LOCK/80 ret_val:0 empty:0x00000000
...
t:0xa8d4e30fbc CPU:00 KER_CALL        :MSG_RECEIVEV/14
                      chid:0x00000001
                    rparts:1
t:0xa8d4e339a1 CPU:00 THREAD          :THRECEIVE          pid:1306646 tid:2
t:0xa8d4e34310 CPU:00 THREAD          :THRUNNING          pid:1306646 tid:3
t:0xa8d4e35d50 CPU:00 KER_EXIT        :SYNC_SEM_WAIT/85   ret_val:0 empty:0x00000000
t:0xa8d528c971 CPU:00 KER_CALL        :SYNC_SEM_WAIT/85   sync_p:0x0000005ba60b79c8
t:0xa8d528fc4d CPU:00 THREAD          :THSEM              pid:1306646 tid:3
```

**Step-by-step reading of the kernel event sequence:**

1. `tid:2` (`jitter_high`, prio `30`) completes `MSG_RECEIVEV/14`, posts the semaphore (`SYNC_SEM_POST/84`) so **`tid:3` (`jitter_med`, prio `20`) becomes `THREADY`** (`0xa8d4d4e8f1`), and replies (`MSG_REPLYV/15`) so `tid:4` (`jitter_low`, prio `10`, holding `shared_mtx`) becomes `THREADY` (`0xa8d4d605d3`).
2. `tid:2` calls `SYNC_MUTEX_LOCK/80` on `shared_mtx` (`0x0000005ba60b79b0`) and blocks in **`THMUTEX`** (`0xa8d4d86616`).
3. **Priority inheritance in action:** Even though `tid:3` (`jitter_med`, prio `20`) is already `THREADY`, QNX Neutrino immediately dispatches **`THRUNNING pid:1306646 tid:4`** (`0xa8d4d87a98`) because `PTHREAD_PRIO_INHERIT` boosted `tid:4` from priority `10` to `30`.
4. `tid:4` completes its critical section (`401,955` cycles ≈ `269.08 us`) and calls `SYNC_MUTEX_UNLOCK/81` (`0xa8d4de9cbb`). QNX immediately drops `tid:4`'s inherited boost and dispatches `tid:2` (`THRUNNING` at `0xa8d4df575a`; total mutex wait `541,500` cycles ≈ `362.50 us`).
5. **Only after `tid:2` finishes recording latency and blocks again on `THRECEIVE` (`0xa8d4e339a1`)** does `tid:3` (`jitter_med`) finally enter `THRUNNING` (`0xa8d4e34310`) and run its `3,000 us` burn (`4,556,385` cycles ≈ `3,050.19 us`).

---

## 3. How to Reproduce

```bash
# 1. Capture a kernel trace inside the running QNX 8.0 QEMU guest (SSH port 2222)
ssh -i ~/.ssh/id_ed25519 -p 2222 root@localhost '
  tracelogger -f /tmp/trace_pi.kev -n 0 -s 3 -v &
  TLPID=$!
  sleep 0.2
  /tmp/jitter_probe --mode pi --iterations 50 --period 10000 --deadline 1000 --out /tmp/trace_pi.csv
  kill -INT $TLPID 2>/dev/null || true
  wait $TLPID 2>/dev/null || true
'

# 2. Copy the binary kernel trace back to the Linux host
scp -i ~/.ssh/id_ed25519 -P 2222 root@localhost:/tmp/trace_pi.kev host/trace_pi.kev

# 3. Decode on the host using QNX SDP 8.0 traceprinter
source /home/hatch/qnx800/qnxsdp-env.sh
traceprinter -f host/trace_pi.kev | head -n 60
```
