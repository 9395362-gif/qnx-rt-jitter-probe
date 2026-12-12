/*
 * QNX Real-Time Jitter Probe (jitter_probe.c)
 *
 * Measures scheduling + IPC latency and priority-inversion jitter on QNX 8.0
 * using native QNX Neutrino APIs:
 *   - ChannelCreate(_NTO_CHF_FIXED_PRIORITY) / ConnectAttach / MsgSend / MsgReceive / MsgReply
 *   - ClockCycles() + SYSPAGE_ENTRY(qtime)->cycles_per_sec
 *   - ThreadCtl(_NTO_TCTL_RUNMASK_GET_AND_SET, ...) for single-core contention
 *   - SCHED_FIFO thread priorities (HIGH > MEDIUM > LOW)
 *   - pthread_mutexattr_setprotocol():
 *       --mode plain : PTHREAD_PRIO_NONE    (exposes unbounded priority inversion)
 *       --mode pi    : PTHREAD_PRIO_INHERIT (QNX kernel boosts LOW to HIGH's priority)
 *
 * Build (after `source /home/hatch/qnx800/qnxsdp-env.sh`):
 *   qcc -Vgcc_ntox86_64 -Wall -Wextra -O2 -o jitter_probe jitter_probe.c
 */

#include <errno.h>
#include <getopt.h>
#include <inttypes.h>
#include <limits.h>
#include <pthread.h>
#include <sched.h>
#include <semaphore.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/neutrino.h>
#include <sys/syspage.h>
#include <time.h>
#include <unistd.h>

#define DEFAULT_ITERATIONS   1000
#define DEFAULT_PERIOD_US    10000
#define DEFAULT_DEADLINE_US  1000
#define DEFAULT_BURN_US      3000
#define DEFAULT_WORK_US      200
#define DEFAULT_CPU          0
#define DEFAULT_PRIO_HIGH    30
#define DEFAULT_PRIO_MED     20
#define DEFAULT_PRIO_LOW     10
#define DEFAULT_OUT_PATH     "jitter_results.csv"

#define MSG_TYPE_SAMPLE      1
#define MSG_TYPE_STOP        2

typedef enum {
    MODE_PLAIN = 0,
    MODE_PI    = 1
} probe_mode_t;

typedef struct {
    probe_mode_t mode;
    int          iterations;
    long         period_us;
    long         deadline_us;
    long         burn_us;
    long         work_us;
    int          cpu;
    int          prio_high;
    int          prio_med;
    int          prio_low;
    const char  *out_path;
} probe_config_t;

typedef struct {
    int      type;
    uint32_t seq;
    uint64_t send_cycles;
} probe_msg_t;

typedef struct {
    int      status;
    uint32_t seq;
} probe_reply_t;

typedef struct {
    uint32_t seq;
    uint64_t latency_cycles;
    double   latency_us;
} sample_t;

typedef struct {
    probe_config_t   cfg;
    uint64_t         cycles_per_sec;
    uint64_t         burn_cycles;
    uint64_t         work_cycles;

    int              chid;
    int              coid;

    pthread_mutex_t  shared_mtx;
    uint64_t         shared_checksum;

    sem_t            ready_sem;
    sem_t            burn_sem;
    volatile int     stop_burner;

    sample_t        *samples;
    int              samples_recorded;
    int              deadline_misses;
    int              receiver_err;
    int              sender_err;
    int              burner_err;
} probe_ctx_t;

/* Volatile sink prevents -O2 from optimizing away deterministic CPU work. */
static volatile uint64_t g_work_sink = 0;

static void busy_spin_cycles(uint64_t target_cycles, uint64_t seed) {
    if (target_cycles == 0) {
        return;
    }
    uint64_t start = ClockCycles();
    uint64_t acc = seed ^ start;
    while ((ClockCycles() - start) < target_cycles) {
        acc = acc * 6364136223846793005ULL + 1442695040888963407ULL;
    }
    g_work_sink = acc;
}

static int pin_to_cpu(int cpu) {
    if (cpu < 0) {
        return 0;
    }
    if (cpu >= (int)(sizeof(unsigned) * CHAR_BIT)) {
        fprintf(stderr, "Error: --cpu %d out of range for runmask\n", cpu);
        return -1;
    }
    unsigned runmask = 1u << (unsigned)cpu;
    if (ThreadCtl(_NTO_TCTL_RUNMASK_GET_AND_SET, &runmask) == -1) {
        fprintf(stderr, "Warning: ThreadCtl(_NTO_TCTL_RUNMASK_GET_AND_SET, cpu=%d) failed: %s\n",
                cpu, strerror(errno));
        return -1;
    }
    return 0;
}

static void timespec_add_us(struct timespec *ts, long us) {
    long add_sec = us / 1000000L;
    long add_nsec = (us % 1000000L) * 1000L;
    ts->tv_sec += add_sec;
    ts->tv_nsec += add_nsec;
    if (ts->tv_nsec >= 1000000000L) {
        ts->tv_sec += 1;
        ts->tv_nsec -= 1000000000L;
    }
}

static bool timespec_is_after(const struct timespec *a, const struct timespec *b) {
    if (a->tv_sec != b->tv_sec) {
        return a->tv_sec > b->tv_sec;
    }
    return a->tv_nsec > b->tv_nsec;
}

/*
 * HIGH-priority SCHED_FIFO receiver thread.
 *
 * Blocks on MsgReceive (no busy-wait) on a fixed-priority QNX channel.
 * Upon receiving a message from the LOW-priority sender:
 *   1. Posts burn_sem so the MEDIUM-priority CPU-burner becomes READY.
 *   2. Calls MsgReply so the LOW-priority sender becomes READY to finish its
 *      critical section and unlock shared_mtx.
 *   3. Calls pthread_mutex_lock(&shared_mtx), blocking on the LOW-priority
 *      holder:
 *        - In 'plain' mode (PTHREAD_PRIO_NONE): MEDIUM preempts LOW -> priority inversion.
 *        - In 'pi' mode (PTHREAD_PRIO_INHERIT): QNX boosts LOW to HIGH's priority -> no inversion.
 *   4. Records ClockCycles() immediately on acquiring shared_mtx and computes
 *      end-to-end wakeup + critical-section latency from send_cycles.
 */
static void *high_receiver_thread(void *arg) {
    probe_ctx_t *ctx = (probe_ctx_t *)arg;

    (void)pthread_setname_np(pthread_self(), "jitter_high");
    (void)pin_to_cpu(ctx->cfg.cpu);

    if (sem_post(&ctx->ready_sem) != 0) {
        ctx->receiver_err = errno;
        return NULL;
    }

    for (;;) {
        probe_msg_t msg;
        probe_reply_t reply;

        rcvid_t rcvid = MsgReceive(ctx->chid, &msg, sizeof(msg), NULL);
        if (rcvid == -1) {
            if (errno == EINTR) {
                continue;
            }
            ctx->receiver_err = errno;
            return NULL;
        }

        reply.status = 0;
        reply.seq = msg.seq;

        if (msg.type == MSG_TYPE_STOP) {
            (void)MsgReply(rcvid, 0, &reply, sizeof(reply));
            break;
        }

        if (msg.type != MSG_TYPE_SAMPLE) {
            (void)MsgReply(rcvid, -1, &reply, sizeof(reply));
            continue;
        }

        /* Make the MEDIUM-priority CPU burner READY before replying to LOW. */
        if (sem_post(&ctx->burn_sem) != 0) {
            ctx->receiver_err = errno;
            (void)MsgReply(rcvid, -1, &reply, sizeof(reply));
            return NULL;
        }

        /* Unblock LOW so it becomes READY while still holding shared_mtx. */
        if (MsgReply(rcvid, 0, &reply, sizeof(reply)) == -1) {
            ctx->receiver_err = errno;
            return NULL;
        }

        /*
         * Acquire shared_mtx (currently held by LOW).
         * HIGH blocks here; QNX schedules either MEDIUM (plain) or boosted LOW (pi).
         */
        int rc = pthread_mutex_lock(&ctx->shared_mtx);
        if (rc != 0) {
            ctx->receiver_err = rc;
            return NULL;
        }

        uint64_t recv_cycles = ClockCycles();
        uint64_t checksum = ctx->shared_checksum;
        g_work_sink ^= checksum;

        rc = pthread_mutex_unlock(&ctx->shared_mtx);
        if (rc != 0) {
            ctx->receiver_err = rc;
            return NULL;
        }

        uint64_t delta_cycles = (recv_cycles >= msg.send_cycles)
                                    ? (recv_cycles - msg.send_cycles)
                                    : 0ULL;
        double latency_us = ((double)delta_cycles * 1e6) / (double)ctx->cycles_per_sec;

        if (ctx->samples_recorded < ctx->cfg.iterations) {
            sample_t *s = &ctx->samples[ctx->samples_recorded++];
            s->seq = msg.seq;
            s->latency_cycles = delta_cycles;
            s->latency_us = latency_us;
            if (latency_us > (double)ctx->cfg.deadline_us) {
                ctx->deadline_misses++;
            }
        }
    }

    return NULL;
}

/*
 * MEDIUM-priority SCHED_FIFO CPU-burner thread.
 *
 * Waits on burn_sem and burns a deterministic number of CPU cycles per burst.
 * Competes with the LOW-priority sender for CPU time while HIGH is blocked
 * waiting for shared_mtx.
 */
static void *med_burner_thread(void *arg) {
    probe_ctx_t *ctx = (probe_ctx_t *)arg;

    (void)pthread_setname_np(pthread_self(), "jitter_med");
    (void)pin_to_cpu(ctx->cfg.cpu);

    if (sem_post(&ctx->ready_sem) != 0) {
        ctx->burner_err = errno;
        return NULL;
    }

    uint64_t burst_idx = 0;
    for (;;) {
        if (sem_wait(&ctx->burn_sem) != 0) {
            if (errno == EINTR) {
                continue;
            }
            ctx->burner_err = errno;
            return NULL;
        }
        if (ctx->stop_burner) {
            break;
        }
        busy_spin_cycles(ctx->burn_cycles, 0x9E3779B97F4A7C15ULL + burst_idx++);
    }

    return NULL;
}

/*
 * LOW-priority SCHED_FIFO sender thread.
 *
 * Periodically acquires shared_mtx, stamps ClockCycles() into a message,
 * calls MsgSend to wake HIGH while still holding shared_mtx, performs a
 * short deterministic critical section after MsgReply, releases shared_mtx,
 * and sleeps until the next period.
 */
static void *low_sender_thread(void *arg) {
    probe_ctx_t *ctx = (probe_ctx_t *)arg;

    (void)pthread_setname_np(pthread_self(), "jitter_low");
    (void)pin_to_cpu(ctx->cfg.cpu);

    struct timespec next_ts;
    if (clock_gettime(CLOCK_MONOTONIC, &next_ts) != 0) {
        ctx->sender_err = errno;
        return NULL;
    }

    for (int i = 0; i < ctx->cfg.iterations; i++) {
        int rc = pthread_mutex_lock(&ctx->shared_mtx);
        if (rc != 0) {
            ctx->sender_err = rc;
            return NULL;
        }

        probe_msg_t msg;
        probe_reply_t reply;
        msg.type = MSG_TYPE_SAMPLE;
        msg.seq = (uint32_t)i;
        msg.send_cycles = ClockCycles();

        if (MsgSend(ctx->coid, &msg, sizeof(msg), &reply, sizeof(reply)) == -1) {
            ctx->sender_err = errno;
            (void)pthread_mutex_unlock(&ctx->shared_mtx);
            return NULL;
        }

        /* Deterministic critical-section work while holding shared_mtx. */
        busy_spin_cycles(ctx->work_cycles, (uint64_t)i + 1ULL);
        ctx->shared_checksum = g_work_sink ^ (uint64_t)i;

        rc = pthread_mutex_unlock(&ctx->shared_mtx);
        if (rc != 0) {
            ctx->sender_err = rc;
            return NULL;
        }

        if (i + 1 < ctx->cfg.iterations) {
            timespec_add_us(&next_ts, ctx->cfg.period_us);
            struct timespec now_ts;
            if (clock_gettime(CLOCK_MONOTONIC, &now_ts) == 0 &&
                timespec_is_after(&now_ts, &next_ts)) {
                /* Do not burst-catch-up if emulation fell behind period. */
                next_ts = now_ts;
            } else {
                int sret;
                do {
                    sret = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next_ts, NULL);
                } while (sret == EINTR);
            }
        }
    }

    /* Signal receiver to stop cleanly. */
    probe_msg_t stop_msg;
    probe_reply_t stop_reply;
    stop_msg.type = MSG_TYPE_STOP;
    stop_msg.seq = (uint32_t)ctx->cfg.iterations;
    stop_msg.send_cycles = ClockCycles();
    if (MsgSend(ctx->coid, &stop_msg, sizeof(stop_msg), &stop_reply, sizeof(stop_reply)) == -1) {
        ctx->sender_err = errno;
    }

    return NULL;
}

static int create_fifo_thread(pthread_t *tid, int prio, void *(*fn)(void *), void *arg) {
    pthread_attr_t attr;
    int rc = pthread_attr_init(&attr);
    if (rc != 0) {
        return rc;
    }

    rc = pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED);
    if (rc != 0) {
        pthread_attr_destroy(&attr);
        return rc;
    }

    rc = pthread_attr_setschedpolicy(&attr, SCHED_FIFO);
    if (rc != 0) {
        pthread_attr_destroy(&attr);
        return rc;
    }

    struct sched_param sp;
    memset(&sp, 0, sizeof(sp));
    sp.sched_priority = prio;
    rc = pthread_attr_setschedparam(&attr, &sp);
    if (rc != 0) {
        pthread_attr_destroy(&attr);
        return rc;
    }

    rc = pthread_create(tid, &attr, fn, arg);
    pthread_attr_destroy(&attr);
    return rc;
}

static int cmp_double(const void *a, const void *b) {
    double da = *(const double *)a;
    double db = *(const double *)b;
    if (da < db) {
        return -1;
    }
    if (da > db) {
        return 1;
    }
    return 0;
}

/* Linear-interpolation percentile matching standard host Python / numpy default. */
static double percentile_sorted(const double *sorted, int n, double p) {
    if (n <= 0) {
        return 0.0;
    }
    if (n == 1) {
        return sorted[0];
    }
    double idx = (p / 100.0) * (double)(n - 1);
    int lo = (int)idx;
    int hi = (lo + 1 < n) ? (lo + 1) : (n - 1);
    double frac = idx - (double)lo;
    return sorted[lo] + frac * (sorted[hi] - sorted[lo]);
}

static void print_json_escaped(FILE *fp, const char *s) {
    fputc('"', fp);
    for (const unsigned char *p = (const unsigned char *)s; *p != '\0'; p++) {
        switch (*p) {
            case '"':  fputs("\\\"", fp); break;
            case '\\': fputs("\\\\", fp); break;
            case '\n': fputs("\\n", fp);  break;
            case '\r': fputs("\\r", fp);  break;
            case '\t': fputs("\\t", fp);  break;
            default:
                if (*p < 0x20) {
                    fprintf(fp, "\\u%04x", (unsigned)*p);
                } else {
                    fputc((int)*p, fp);
                }
                break;
        }
    }
    fputc('"', fp);
}

static int write_csv(const char *path, const sample_t *samples, int n) {
    FILE *fp = fopen(path, "w");
    if (fp == NULL) {
        fprintf(stderr, "Error: failed to open CSV output '%s': %s\n", path, strerror(errno));
        return -1;
    }
    if (fprintf(fp, "seq,latency_cycles,latency_us\n") < 0) {
        fprintf(stderr, "Error: failed writing CSV header to '%s'\n", path);
        fclose(fp);
        return -1;
    }
    for (int i = 0; i < n; i++) {
        if (fprintf(fp, "%" PRIu32 ",%" PRIu64 ",%.3f\n",
                    samples[i].seq,
                    samples[i].latency_cycles,
                    samples[i].latency_us) < 0) {
            fprintf(stderr, "Error: failed writing CSV row %d to '%s'\n", i, path);
            fclose(fp);
            return -1;
        }
    }
    if (fclose(fp) != 0) {
        fprintf(stderr, "Error: failed closing CSV '%s': %s\n", path, strerror(errno));
        return -1;
    }
    return 0;
}

static bool parse_long_arg(const char *s, long min_val, long max_val, long *out) {
    if (s == NULL || *s == '\0') {
        return false;
    }
    errno = 0;
    char *end = NULL;
    long v = strtol(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0' || v < min_val || v > max_val) {
        return false;
    }
    *out = v;
    return true;
}

static void print_usage(const char *prog) {
    fprintf(stderr,
        "Usage: %s [options]\n"
        "\n"
        "QNX Real-Time Jitter Probe — measures scheduling + IPC latency under priority inversion.\n"
        "\n"
        "Options:\n"
        "  -m, --mode <plain|pi>     Mutex protocol: plain (PTHREAD_PRIO_NONE) or pi (PTHREAD_PRIO_INHERIT)\n"
        "                            [default: plain]\n"
        "  -n, --iterations <N>      Number of messages to send [default: %d]\n"
        "  -p, --period <US>         Sender period in microseconds [default: %d]\n"
        "  -d, --deadline <US>       Latency deadline in microseconds [default: %d]\n"
        "  -b, --burn <US>           Medium-priority burner spin per burst in us [default: %d]\n"
        "  -w, --work <US>           Low-priority sender critical section work in us [default: %d]\n"
        "  -o, --out <PATH>          Output CSV path [default: %s]\n"
        "  -c, --cpu <ID>            Pin worker threads to CPU ID (-1 disables pinning) [default: %d]\n"
        "      --prio-high <P>       SCHED_FIFO priority of receiver thread [default: %d]\n"
        "      --prio-med <P>        SCHED_FIFO priority of burner thread [default: %d]\n"
        "      --prio-low <P>        SCHED_FIFO priority of sender thread [default: %d]\n"
        "  -h, --help                Show this help text\n",
        prog,
        DEFAULT_ITERATIONS,
        DEFAULT_PERIOD_US,
        DEFAULT_DEADLINE_US,
        DEFAULT_BURN_US,
        DEFAULT_WORK_US,
        DEFAULT_OUT_PATH,
        DEFAULT_CPU,
        DEFAULT_PRIO_HIGH,
        DEFAULT_PRIO_MED,
        DEFAULT_PRIO_LOW);
}

int main(int argc, char *argv[]) {
    probe_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.cfg.mode        = MODE_PLAIN;
    ctx.cfg.iterations  = DEFAULT_ITERATIONS;
    ctx.cfg.period_us   = DEFAULT_PERIOD_US;
    ctx.cfg.deadline_us = DEFAULT_DEADLINE_US;
    ctx.cfg.burn_us     = DEFAULT_BURN_US;
    ctx.cfg.work_us     = DEFAULT_WORK_US;
    ctx.cfg.cpu         = DEFAULT_CPU;
    ctx.cfg.prio_high   = DEFAULT_PRIO_HIGH;
    ctx.cfg.prio_med    = DEFAULT_PRIO_MED;
    ctx.cfg.prio_low    = DEFAULT_PRIO_LOW;
    ctx.cfg.out_path    = DEFAULT_OUT_PATH;
    ctx.chid            = -1;
    ctx.coid            = -1;

    enum {
        OPT_PRIO_HIGH = 256,
        OPT_PRIO_MED,
        OPT_PRIO_LOW
    };

    static const struct option long_opts[] = {
        {"mode",       required_argument, NULL, 'm'},
        {"iterations", required_argument, NULL, 'n'},
        {"period",     required_argument, NULL, 'p'},
        {"deadline",   required_argument, NULL, 'd'},
        {"burn",       required_argument, NULL, 'b'},
        {"work",       required_argument, NULL, 'w'},
        {"out",        required_argument, NULL, 'o'},
        {"cpu",        required_argument, NULL, 'c'},
        {"prio-high",  required_argument, NULL, OPT_PRIO_HIGH},
        {"prio-med",   required_argument, NULL, OPT_PRIO_MED},
        {"prio-low",   required_argument, NULL, OPT_PRIO_LOW},
        {"help",       no_argument,       NULL, 'h'},
        {NULL,         0,                 NULL, 0}
    };

    int opt;
    long val;
    while ((opt = getopt_long(argc, argv, "m:n:p:d:b:w:o:c:h", long_opts, NULL)) != -1) {
        switch (opt) {
            case 'm':
                if (strcmp(optarg, "plain") == 0) {
                    ctx.cfg.mode = MODE_PLAIN;
                } else if (strcmp(optarg, "pi") == 0) {
                    ctx.cfg.mode = MODE_PI;
                } else {
                    fprintf(stderr, "Error: invalid --mode '%s' (expected 'plain' or 'pi')\n", optarg);
                    return EXIT_FAILURE;
                }
                break;
            case 'n':
                if (!parse_long_arg(optarg, 1, 10000000L, &val)) {
                    fprintf(stderr, "Error: invalid --iterations '%s'\n", optarg);
                    return EXIT_FAILURE;
                }
                ctx.cfg.iterations = (int)val;
                break;
            case 'p':
                if (!parse_long_arg(optarg, 100, 10000000L, &val)) {
                    fprintf(stderr, "Error: invalid --period '%s' (us, 100..10000000)\n", optarg);
                    return EXIT_FAILURE;
                }
                ctx.cfg.period_us = val;
                break;
            case 'd':
                if (!parse_long_arg(optarg, 1, 10000000L, &val)) {
                    fprintf(stderr, "Error: invalid --deadline '%s' (us, 1..10000000)\n", optarg);
                    return EXIT_FAILURE;
                }
                ctx.cfg.deadline_us = val;
                break;
            case 'b':
                if (!parse_long_arg(optarg, 0, 10000000L, &val)) {
                    fprintf(stderr, "Error: invalid --burn '%s' (us, 0..10000000)\n", optarg);
                    return EXIT_FAILURE;
                }
                ctx.cfg.burn_us = val;
                break;
            case 'w':
                if (!parse_long_arg(optarg, 0, 10000000L, &val)) {
                    fprintf(stderr, "Error: invalid --work '%s' (us, 0..10000000)\n", optarg);
                    return EXIT_FAILURE;
                }
                ctx.cfg.work_us = val;
                break;
            case 'o':
                if (optarg == NULL || *optarg == '\0') {
                    fprintf(stderr, "Error: empty --out path\n");
                    return EXIT_FAILURE;
                }
                ctx.cfg.out_path = optarg;
                break;
            case 'c':
                if (!parse_long_arg(optarg, -1, 31, &val)) {
                    fprintf(stderr, "Error: invalid --cpu '%s' (-1..31)\n", optarg);
                    return EXIT_FAILURE;
                }
                ctx.cfg.cpu = (int)val;
                break;
            case OPT_PRIO_HIGH:
                if (!parse_long_arg(optarg, 1, 255, &val)) {
                    fprintf(stderr, "Error: invalid --prio-high '%s'\n", optarg);
                    return EXIT_FAILURE;
                }
                ctx.cfg.prio_high = (int)val;
                break;
            case OPT_PRIO_MED:
                if (!parse_long_arg(optarg, 1, 255, &val)) {
                    fprintf(stderr, "Error: invalid --prio-med '%s'\n", optarg);
                    return EXIT_FAILURE;
                }
                ctx.cfg.prio_med = (int)val;
                break;
            case OPT_PRIO_LOW:
                if (!parse_long_arg(optarg, 1, 255, &val)) {
                    fprintf(stderr, "Error: invalid --prio-low '%s'\n", optarg);
                    return EXIT_FAILURE;
                }
                ctx.cfg.prio_low = (int)val;
                break;
            case 'h':
                print_usage(argv[0]);
                return EXIT_SUCCESS;
            default:
                print_usage(argv[0]);
                return EXIT_FAILURE;
        }
    }

    if (optind < argc) {
        fprintf(stderr, "Error: unexpected positional argument '%s'\n", argv[optind]);
        print_usage(argv[0]);
        return EXIT_FAILURE;
    }

    /* Validate FIFO priority bounds and strict ordering HIGH > MED > LOW. */
    int fifo_min = sched_get_priority_min(SCHED_FIFO);
    int fifo_max = sched_get_priority_max(SCHED_FIFO);
    if (fifo_min == -1 || fifo_max == -1) {
        perror("sched_get_priority_min/max");
        return EXIT_FAILURE;
    }
    if (ctx.cfg.prio_low < fifo_min || ctx.cfg.prio_high > fifo_max ||
        !(ctx.cfg.prio_high > ctx.cfg.prio_med && ctx.cfg.prio_med > ctx.cfg.prio_low)) {
        fprintf(stderr,
                "Error: priorities must satisfy %d <= low (%d) < med (%d) < high (%d) <= %d\n",
                fifo_min, ctx.cfg.prio_low, ctx.cfg.prio_med, ctx.cfg.prio_high, fifo_max);
        return EXIT_FAILURE;
    }

    ctx.cycles_per_sec = SYSPAGE_ENTRY(qtime)->cycles_per_sec;
    if (ctx.cycles_per_sec == 0) {
        fprintf(stderr, "Error: SYSPAGE_ENTRY(qtime)->cycles_per_sec is 0\n");
        return EXIT_FAILURE;
    }

    /* Convert deterministic burn/work durations from microseconds to ClockCycles ticks. */
    ctx.burn_cycles = (uint64_t)(((double)ctx.cfg.burn_us * (double)ctx.cycles_per_sec) / 1e6);
    ctx.work_cycles = (uint64_t)(((double)ctx.cfg.work_us * (double)ctx.cycles_per_sec) / 1e6);

    ctx.samples = (sample_t *)calloc((size_t)ctx.cfg.iterations, sizeof(sample_t));
    if (ctx.samples == NULL) {
        fprintf(stderr, "Error: out of memory allocating %d samples\n", ctx.cfg.iterations);
        return EXIT_FAILURE;
    }

    /*
     * Configure shared mutex protocol explicitly in BOTH modes.
     * Note: on QNX Neutrino, PTHREAD_PRIO_INHERIT is 0 (the default) and
     * PTHREAD_PRIO_NONE is 1, so plain mode MUST explicitly set PTHREAD_PRIO_NONE.
     */
    pthread_mutexattr_t mattr;
    int rc = pthread_mutexattr_init(&mattr);
    if (rc != 0) {
        fprintf(stderr, "Error: pthread_mutexattr_init: %s\n", strerror(rc));
        free(ctx.samples);
        return EXIT_FAILURE;
    }
    int protocol = (ctx.cfg.mode == MODE_PI) ? PTHREAD_PRIO_INHERIT : PTHREAD_PRIO_NONE;
    rc = pthread_mutexattr_setprotocol(&mattr, protocol);
    if (rc != 0) {
        fprintf(stderr, "Error: pthread_mutexattr_setprotocol: %s\n", strerror(rc));
        pthread_mutexattr_destroy(&mattr);
        free(ctx.samples);
        return EXIT_FAILURE;
    }
    rc = pthread_mutex_init(&ctx.shared_mtx, &mattr);
    pthread_mutexattr_destroy(&mattr);
    if (rc != 0) {
        fprintf(stderr, "Error: pthread_mutex_init: %s\n", strerror(rc));
        free(ctx.samples);
        return EXIT_FAILURE;
    }

    if (sem_init(&ctx.ready_sem, 0, 0) != 0 || sem_init(&ctx.burn_sem, 0, 0) != 0) {
        perror("sem_init");
        pthread_mutex_destroy(&ctx.shared_mtx);
        free(ctx.samples);
        return EXIT_FAILURE;
    }

    /*
     * _NTO_CHF_FIXED_PRIORITY disables QNX's default channel priority floating so
     * the HIGH receiver stays at prio_high when receiving from the LOW sender.
     */
    ctx.chid = ChannelCreate(_NTO_CHF_FIXED_PRIORITY);
    if (ctx.chid == -1) {
        perror("ChannelCreate");
        sem_destroy(&ctx.burn_sem);
        sem_destroy(&ctx.ready_sem);
        pthread_mutex_destroy(&ctx.shared_mtx);
        free(ctx.samples);
        return EXIT_FAILURE;
    }

    ctx.coid = ConnectAttach(0, 0, ctx.chid, _NTO_SIDE_CHANNEL, 0);
    if (ctx.coid == -1) {
        perror("ConnectAttach");
        ChannelDestroy(ctx.chid);
        sem_destroy(&ctx.burn_sem);
        sem_destroy(&ctx.ready_sem);
        pthread_mutex_destroy(&ctx.shared_mtx);
        free(ctx.samples);
        return EXIT_FAILURE;
    }

    pthread_t thr_high, thr_med, thr_low;
    int exit_code = EXIT_SUCCESS;

    rc = create_fifo_thread(&thr_high, ctx.cfg.prio_high, high_receiver_thread, &ctx);
    if (rc != 0) {
        fprintf(stderr, "Error: failed to create high receiver thread (prio %d): %s\n",
                ctx.cfg.prio_high, strerror(rc));
        exit_code = EXIT_FAILURE;
        goto cleanup_ipc;
    }

    rc = create_fifo_thread(&thr_med, ctx.cfg.prio_med, med_burner_thread, &ctx);
    if (rc != 0) {
        fprintf(stderr, "Error: failed to create medium burner thread (prio %d): %s\n",
                ctx.cfg.prio_med, strerror(rc));
        /* Stop receiver cleanly. */
        probe_msg_t stop_msg = {MSG_TYPE_STOP, 0, 0};
        probe_reply_t stop_reply;
        (void)MsgSend(ctx.coid, &stop_msg, sizeof(stop_msg), &stop_reply, sizeof(stop_reply));
        (void)pthread_join(thr_high, NULL);
        exit_code = EXIT_FAILURE;
        goto cleanup_ipc;
    }

    /* Wait until both receiver and burner have initialized and entered their wait loops. */
    for (int i = 0; i < 2; i++) {
        while (sem_wait(&ctx.ready_sem) != 0 && errno == EINTR) {
        }
    }
    struct timespec settle_ts = {0, 5000000L}; /* 5 ms settle time */
    (void)nanosleep(&settle_ts, NULL);

    rc = create_fifo_thread(&thr_low, ctx.cfg.prio_low, low_sender_thread, &ctx);
    if (rc != 0) {
        fprintf(stderr, "Error: failed to create low sender thread (prio %d): %s\n",
                ctx.cfg.prio_low, strerror(rc));
        probe_msg_t stop_msg = {MSG_TYPE_STOP, 0, 0};
        probe_reply_t stop_reply;
        (void)MsgSend(ctx.coid, &stop_msg, sizeof(stop_msg), &stop_reply, sizeof(stop_reply));
        ctx.stop_burner = 1;
        (void)sem_post(&ctx.burn_sem);
        (void)pthread_join(thr_high, NULL);
        (void)pthread_join(thr_med, NULL);
        exit_code = EXIT_FAILURE;
        goto cleanup_ipc;
    }

    (void)pthread_join(thr_low, NULL);
    (void)pthread_join(thr_high, NULL);

    ctx.stop_burner = 1;
    (void)sem_post(&ctx.burn_sem);
    (void)pthread_join(thr_med, NULL);

    if (ctx.receiver_err != 0 || ctx.sender_err != 0 || ctx.burner_err != 0) {
        fprintf(stderr, "Error: worker thread failure (receiver=%d, sender=%d, burner=%d)\n",
                ctx.receiver_err, ctx.sender_err, ctx.burner_err);
        exit_code = EXIT_FAILURE;
        goto cleanup_ipc;
    }

    if (ctx.samples_recorded <= 0) {
        fprintf(stderr, "Error: no samples recorded\n");
        exit_code = EXIT_FAILURE;
        goto cleanup_ipc;
    }

    /* Write per-sample CSV. */
    if (write_csv(ctx.cfg.out_path, ctx.samples, ctx.samples_recorded) != 0) {
        exit_code = EXIT_FAILURE;
        goto cleanup_ipc;
    }

    /* Compute summary statistics. */
    double *sorted = (double *)malloc((size_t)ctx.samples_recorded * sizeof(double));
    if (sorted == NULL) {
        fprintf(stderr, "Error: out of memory computing statistics\n");
        exit_code = EXIT_FAILURE;
        goto cleanup_ipc;
    }

    double sum = 0.0;
    for (int i = 0; i < ctx.samples_recorded; i++) {
        sorted[i] = ctx.samples[i].latency_us;
        sum += sorted[i];
    }
    qsort(sorted, (size_t)ctx.samples_recorded, sizeof(double), cmp_double);

    double min_us  = sorted[0];
    double max_us  = sorted[ctx.samples_recorded - 1];
    double mean_us = sum / (double)ctx.samples_recorded;
    double p50_us  = percentile_sorted(sorted, ctx.samples_recorded, 50.0);
    double p95_us  = percentile_sorted(sorted, ctx.samples_recorded, 95.0);
    double p99_us  = percentile_sorted(sorted, ctx.samples_recorded, 99.0);
    double miss_pct = (100.0 * (double)ctx.deadline_misses) / (double)ctx.samples_recorded;
    free(sorted);

    const char *mode_str = (ctx.cfg.mode == MODE_PI) ? "pi" : "plain";
    const char *proto_str = (ctx.cfg.mode == MODE_PI)
                                ? "PTHREAD_PRIO_INHERIT"
                                : "PTHREAD_PRIO_NONE";

    /* Human-readable summary to stderr (keeps stdout pure single-line JSON). */
    fprintf(stderr,
            "=== QNX Real-Time Jitter Probe ===\n"
            "Mode           : %s (%s)\n"
            "Threads (FIFO) : HIGH=%d, MED=%d, LOW=%d (CPU %d)\n"
            "Config         : iterations=%d period=%ldus deadline=%ldus burn=%ldus work=%ldus\n"
            "ClockCycles    : %" PRIu64 " Hz\n"
            "Messages       : %d | Deadline misses: %d (%.2f%%)\n"
            "Latency (us)   : min=%.2f  mean=%.2f  p50=%.2f  p95=%.2f  p99=%.2f  max=%.2f\n"
            "CSV written    : %s\n",
            mode_str, proto_str,
            ctx.cfg.prio_high, ctx.cfg.prio_med, ctx.cfg.prio_low, ctx.cfg.cpu,
            ctx.cfg.iterations, ctx.cfg.period_us, ctx.cfg.deadline_us,
            ctx.cfg.burn_us, ctx.cfg.work_us,
            ctx.cycles_per_sec,
            ctx.samples_recorded, ctx.deadline_misses, miss_pct,
            min_us, mean_us, p50_us, p95_us, p99_us, max_us,
            ctx.cfg.out_path);

    /* Machine-readable single-line JSON summary to stdout. */
    printf("{\"mode\":\"%s\",\"protocol\":\"%s\",\"iterations\":%d,"
           "\"period_us\":%ld,\"deadline_us\":%ld,\"burn_us\":%ld,\"work_us\":%ld,"
           "\"cpu\":%d,\"prio_high\":%d,\"prio_med\":%d,\"prio_low\":%d,"
           "\"cycles_per_sec\":%" PRIu64 ",\"total_messages\":%d,"
           "\"deadline_misses\":%d,\"miss_rate_pct\":%.3f,"
           "\"min_us\":%.3f,\"mean_us\":%.3f,\"p50_us\":%.3f,"
           "\"p95_us\":%.3f,\"p99_us\":%.3f,\"max_us\":%.3f,\"csv_path\":",
           mode_str, proto_str, ctx.cfg.iterations,
           ctx.cfg.period_us, ctx.cfg.deadline_us, ctx.cfg.burn_us, ctx.cfg.work_us,
           ctx.cfg.cpu, ctx.cfg.prio_high, ctx.cfg.prio_med, ctx.cfg.prio_low,
           ctx.cycles_per_sec, ctx.samples_recorded,
           ctx.deadline_misses, miss_pct,
           min_us, mean_us, p50_us, p95_us, p99_us, max_us);
    print_json_escaped(stdout, ctx.cfg.out_path);
    printf("}\n");
    fflush(stdout);

cleanup_ipc:
    if (ctx.coid != -1) {
        (void)ConnectDetach(ctx.coid);
    }
    if (ctx.chid != -1) {
        (void)ChannelDestroy(ctx.chid);
    }
    (void)sem_destroy(&ctx.burn_sem);
    (void)sem_destroy(&ctx.ready_sem);
    (void)pthread_mutex_destroy(&ctx.shared_mtx);
    free(ctx.samples);
    return exit_code;
}
