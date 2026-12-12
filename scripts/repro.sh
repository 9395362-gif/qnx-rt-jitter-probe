#!/usr/bin/env bash
# End-to-end reproducibility script for QNX Real-Time Jitter Probe.
#
# In one command, this script:
#   1. Checks whether the QEMU image (vm/output/ifs.bin) needs rebuilding.
#      Skip logic: skips mkqnximage when vm/output/ifs.bin and vm/output/disk-qemu.vmdk
#      both exist AND no source file in src/ (*.c, *.h, Makefile — excluding the compiled
#      binary src/jitter_probe) is newer than vm/output/ifs.bin. Pass --rebuild-image
#      to force a full QEMU image rebuild via mkqnximage.
#   2. Cross-compiles and verifies src/jitter_probe (make -C src clean all check).
#   3. Rebuilds vm/output/ifs.bin via mkqnximage if needed (or forced).
#   4. Reuses the running QNX 8.0 guest (tmux session 'qnxvm' / SSH port 2222) if alive;
#      otherwise boots it via vm/run.sh inside tmux session 'qnxvm' and brings up sshd.
#   5. Deploys src/jitter_probe and runs BOTH modes (--mode plain and --mode pi) inside
#      the guest (default: --iterations 1000 --period 10000 --deadline 1000).
#   6. Copies CSVs back to host/real_plain.csv and host/real_pi.csv
#      (never touches host/testdata/SYNTHETIC_*.csv).
#   7. Regenerates the comparison table (host/run_probe.py) and PNG plots
#      (host/plot.py --prefix real --out-dir docs).
#
# Note: On hosts without /dev/kvm, QEMU runs under TCG software emulation.
# Only relative plain-vs-PI comparisons on the same setup are meaningful;
# no absolute real-time guarantees are claimed.

set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SDP_ENV="${QNX_SDP_ENV:-/home/hatch/qnx800/qnxsdp-env.sh}"
SSH_KEY="${QNX_SSH_KEY:-$HOME/.ssh/id_ed25519}"
SSH_PUB="${QNX_SSH_PUB:-$HOME/.ssh/id_ed25519.pub}"
SSH_PORT="${QNX_SSH_PORT:-2222}"
TMUX_SESSION="${QNX_TMUX_SESSION:-qnxvm}"

ITERATIONS=1000
PERIOD_US=10000
DEADLINE_US=1000
REBUILD_IMAGE=0
DRY_RUN_IMAGE=0

usage() {
  cat <<'EOF'
Usage: scripts/repro.sh [options]

Options:
  --rebuild-image     Force full QEMU image rebuild via mkqnximage
  --dry-run-image     Check/show image rebuild plan up to mkqnximage invocation and exit
  --iterations N      Probe iterations per mode [default: 1000]
  --period US         Message period in microseconds [default: 10000]
  --deadline US       Latency deadline in microseconds [default: 1000]
  -h, --help          Show this help message
EOF
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --rebuild-image)
      REBUILD_IMAGE=1
      shift
      ;;
    --dry-run-image)
      DRY_RUN_IMAGE=1
      shift
      ;;
    --iterations)
      ITERATIONS="$2"
      shift 2
      ;;
    --period)
      PERIOD_US="$2"
      shift 2
      ;;
    --deadline)
      DEADLINE_US="$2"
      shift 2
      ;;
    -h|--help)
      usage
      exit 0
      ;;
    *)
      echo "[ERROR] Unknown option: $1" >&2
      usage >&2
      exit 2
      ;;
  esac
done

SSH_OPTS=(
  -i "$SSH_KEY"
  -o BatchMode=yes
  -o ConnectTimeout=5
  -o StrictHostKeyChecking=accept-new
)

ssh_guest() {
  ssh "${SSH_OPTS[@]}" -p "$SSH_PORT" root@localhost "$@"
}

scp_to_guest() {
  scp "${SSH_OPTS[@]}" -P "$SSH_PORT" "$1" "root@localhost:$2"
}

scp_from_guest() {
  scp "${SSH_OPTS[@]}" -P "$SSH_PORT" "root@localhost:$1" "$2"
}

echo "========================================================================"
echo "QNX Real-Time Jitter Probe — End-to-End Repro"
echo "Workspace : $ROOT_DIR"
echo "Config    : iterations=$ITERATIONS period=${PERIOD_US}us deadline=${DEADLINE_US}us"
echo "Caveat    : QEMU TCG (no KVM) — relative plain-vs-PI comparison only."
echo "========================================================================"

# ------------------------------------------------------------------------
# 0. Activate QNX SDP 8.0 environment if qcc / mkqnximage not already in PATH
# ------------------------------------------------------------------------
if ! command -v qcc >/dev/null 2>&1 || ! command -v mkqnximage >/dev/null 2>&1; then
  if [[ -f "$SDP_ENV" ]]; then
    echo "[STEP 0] Sourcing QNX SDP 8.0 environment: $SDP_ENV"
    # shellcheck source=/dev/null
    source "$SDP_ENV"
  else
    echo "[ERROR] qcc/mkqnximage not on PATH and $SDP_ENV not found." >&2
    exit 1
  fi
fi

# ------------------------------------------------------------------------
# 1. Decide whether QEMU image (vm/output/ifs.bin) needs rebuilding
#    Evaluated BEFORE 'make -C src clean all' so rebuilding the binary alone
#    does not trigger an unnecessary image rebuild.
# ------------------------------------------------------------------------
VM_DIR="$ROOT_DIR/vm"
VM_IFS="$VM_DIR/output/ifs.bin"
VM_DISK="$VM_DIR/output/disk-qemu.vmdk"

NEED_IMAGE_REBUILD=0
IMAGE_REASON=""

if [[ "$REBUILD_IMAGE" -eq 1 ]]; then
  NEED_IMAGE_REBUILD=1
  IMAGE_REASON="--rebuild-image flag set"
elif [[ ! -f "$VM_IFS" || ! -f "$VM_DISK" ]]; then
  NEED_IMAGE_REBUILD=1
  IMAGE_REASON="vm/output/ifs.bin or vm/output/disk-qemu.vmdk missing"
else
  # Check source files in src/ (exclude the compiled binary src/jitter_probe)
  while IFS= read -r -d '' src_file; do
    if [[ "$src_file" -nt "$VM_IFS" ]]; then
      NEED_IMAGE_REBUILD=1
      IMAGE_REASON="source file changed since ifs.bin: ${src_file#$ROOT_DIR/}"
      break
    fi
  done < <(find "$ROOT_DIR/src" -maxdepth 1 -type f \( -name '*.c' -o -name '*.h' -o -name 'Makefile' \) -print0)
fi

if [[ "$NEED_IMAGE_REBUILD" -eq 1 ]]; then
  echo "[STEP 1] QEMU image rebuild REQUIRED ($IMAGE_REASON)"
else
  echo "[STEP 1] Skipping QEMU image rebuild (vm/output/ifs.bin exists and no src/ source files changed; pass --rebuild-image to force)"
fi

# ------------------------------------------------------------------------
# 2. Cross-compile & verify QNX 8.0 x86-64 probe binary
# ------------------------------------------------------------------------
echo "[STEP 2] Building and verifying src/jitter_probe..."
make -C "$ROOT_DIR/src" clean all check

# ------------------------------------------------------------------------
# 3. Rebuild QEMU image via mkqnximage (only when required)
# ------------------------------------------------------------------------
if [[ "$NEED_IMAGE_REBUILD" -eq 1 ]]; then
  if [[ -f "$VM_DIR/local/options" ]]; then
    MKQNX_CMD=(mkqnximage --build)
  else
    MKQNX_CMD=(mkqnximage --type=qemu --arch=x86_64 --ssh-ident="$SSH_PUB" --build)
  fi

  if [[ "$DRY_RUN_IMAGE" -eq 1 ]]; then
    echo "[STEP 3] --dry-run-image set: would stop tmux '$TMUX_SESSION' (if running) and run in $VM_DIR:"
    echo "         ${MKQNX_CMD[*]}"
    exit 0
  fi

  if tmux has-session -t "$TMUX_SESSION" 2>/dev/null; then
    echo "[STEP 3] Stopping running QEMU guest in tmux '$TMUX_SESSION' before image rebuild..."
    tmux send-keys -t "$TMUX_SESSION" C-a x
    for _ in $(seq 1 20); do
      if ! tmux has-session -t "$TMUX_SESSION" 2>/dev/null; then
        break
      fi
      sleep 0.5
    done
  fi

  echo "[STEP 3] Rebuilding QEMU image in $VM_DIR: ${MKQNX_CMD[*]}"
  mkdir -p "$VM_DIR"
  (
    cd "$VM_DIR"
    "${MKQNX_CMD[@]}"
  )
  ls -lh "$VM_IFS" "$VM_DISK"
elif [[ "$DRY_RUN_IMAGE" -eq 1 ]]; then
  echo "[STEP 3] --dry-run-image set: no image rebuild required."
  exit 0
fi

# ------------------------------------------------------------------------
# 4. Ensure QNX 8.0 QEMU guest is running and SSH port 2222 is alive
# ------------------------------------------------------------------------
if ssh_guest 'true' 2>/dev/null; then
  echo "[STEP 4] Reusing running QNX 8.0 guest (SSH localhost:$SSH_PORT alive; tmux '$TMUX_SESSION')"
else
  if ! tmux has-session -t "$TMUX_SESSION" 2>/dev/null; then
    echo "[STEP 4] Booting QNX 8.0 guest via vm/run.sh in tmux session '$TMUX_SESSION'..."
    tmux new-session -d -s "$TMUX_SESSION" -x 120 -y 40 "$VM_DIR/run.sh"
  else
    echo "[STEP 4] Found tmux session '$TMUX_SESSION' (SSH not up yet); checking serial console..."
  fi

  echo "[STEP 4] Waiting for QNX boot completion on serial console..."
  BOOTED=0
  for _ in $(seq 1 60); do
    if tmux capture-pane -pt "$TMUX_SESSION" 2>/dev/null | grep -qE "Startup complete|^# "; then
      BOOTED=1
      break
    fi
    sleep 1
  done
  if [[ "$BOOTED" -ne 1 ]]; then
    echo "[ERROR] QNX guest did not reach prompt within 60 s. Inspect: tmux capture-pane -pt $TMUX_SESSION" >&2
    exit 1
  fi

  echo "[STEP 4] Ensuring sshd is listening inside guest (nopam config)..."
  tmux send-keys -t "$TMUX_SESSION" "if [ ! -f /data/home/root/start_ssh.sh ]; then cat <<'EOC' > /data/home/root/sshd_nopam.conf
HostKey /data/var/ssh/ssh_host_ed25519_key
UsePAM no
PasswordAuthentication no
PidFile none
AuthorizedKeysFile .ssh/authorized_keys
Subsystem sftp /system/bin/sftp-server
SshdSessionPath /system/bin/sshd-session
PermitUserEnvironment yes
EOC
printf '/system/bin/sshd -D -e -f /data/home/root/sshd_nopam.conf > /tmp/sshd.log 2>&1 &\n' > /data/home/root/start_ssh.sh
chmod +x /data/home/root/start_ssh.sh
fi
sh /data/home/root/start_ssh.sh" Enter

  SSH_UP=0
  for _ in $(seq 1 30); do
    if ssh_guest 'true' 2>/dev/null; then
      SSH_UP=1
      break
    fi
    sleep 1
  done
  if [[ "$SSH_UP" -ne 1 ]]; then
    echo "[ERROR] Guest SSH on localhost:$SSH_PORT did not come up within 30 s." >&2
    exit 1
  fi
  echo "[STEP 4] Guest SSH is ready ($(ssh_guest 'uname -a'))."
fi

# ------------------------------------------------------------------------
# 5. Deploy binary and run BOTH modes in the QNX guest
# ------------------------------------------------------------------------
echo "[STEP 5] Deploying src/jitter_probe to guest:/tmp/jitter_probe..."
scp_to_guest "$ROOT_DIR/src/jitter_probe" "/tmp/jitter_probe"

echo "[STEP 5a] Running PLAIN mode (PTHREAD_PRIO_NONE) in QNX guest..."
ssh_guest "/tmp/jitter_probe --mode plain --iterations $ITERATIONS --period $PERIOD_US --deadline $DEADLINE_US --out /tmp/real_plain.csv"

echo "[STEP 5b] Running PI mode (PTHREAD_PRIO_INHERIT) in QNX guest..."
ssh_guest "/tmp/jitter_probe --mode pi --iterations $ITERATIONS --period $PERIOD_US --deadline $DEADLINE_US --out /tmp/real_pi.csv"

# ------------------------------------------------------------------------
# 6. Copy CSVs back to host (preserving host/testdata/SYNTHETIC_*.csv)
# ------------------------------------------------------------------------
echo "[STEP 6] Copying guest CSVs back to host/real_plain.csv and host/real_pi.csv..."
scp_from_guest "/tmp/real_plain.csv" "$ROOT_DIR/host/real_plain.csv"
scp_from_guest "/tmp/real_pi.csv" "$ROOT_DIR/host/real_pi.csv"
wc -l "$ROOT_DIR/host/real_plain.csv" "$ROOT_DIR/host/real_pi.csv"

# ------------------------------------------------------------------------
# 7. Regenerate comparison table and plots on host
# ------------------------------------------------------------------------
echo "[STEP 7a] Validating CSVs and generating plain-vs-PI comparison table..."
python3 "$ROOT_DIR/host/run_probe.py" \
  "$ROOT_DIR/host/real_plain.csv" \
  "$ROOT_DIR/host/real_pi.csv" \
  --deadline "$DEADLINE_US"

echo "[STEP 7b] Regenerating PNG plots under docs/..."
python3 "$ROOT_DIR/host/plot.py" \
  --plain "$ROOT_DIR/host/real_plain.csv" \
  --pi "$ROOT_DIR/host/real_pi.csv" \
  --deadline "$DEADLINE_US" \
  --out-dir "$ROOT_DIR/docs" \
  --prefix real

echo "========================================================================"
echo "[DONE] End-to-end reproduction completed."
echo "       CSVs  : host/real_plain.csv, host/real_pi.csv"
echo "       Plots : docs/real_timeseries.png, docs/real_cdf.png, docs/real_summary.png"
echo "       Note  : QNX 8.0 on QEMU 8.2.2 TCG (no KVM) — relative comparison only."
echo "========================================================================"
