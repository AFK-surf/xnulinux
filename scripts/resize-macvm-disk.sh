#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Losslessly expand a raw Apple Silicon macOS VM disk image (GPT + APFS) on Linux.
#
# Standard macOS VM disks created by Apple's installer / scripts/mk-macvm-disk.sh place
# RecoveryOSContainer (GPT type AF0C, ~5 GiB) immediately after the main APFS Container
# (GPT type AF0A), blocking contiguous APFS growth into space appended at the end of the image.
#
# This script:
#   1. Verifies the image is not currently open, refuses shrinking, and checks host free space.
#   2. Sparse-extends the raw image file to <target_gib> GiB.
#   3. Relocates the trailing RecoveryOSContainer partition (AF0C) to the new 8-sector-aligned
#      tail via a temporary staging file with full SHA-256 verification.
#   4. Extends the main APFS Container partition (AF0A) contiguously up to the relocated tail,
#      preserving all partition type GUIDs, unique GUIDs, and names.
#   5. Verifies the resulting GPT with `sgdisk -v`.
#
# Inside hosted macOS, run `tools/hosted/apfs-grow` (`apfs-grow disk3 0`) after booting to grow
# the APFS container into the newly extended GPT partition without triggering the SEP-dependent
# `fsck_apfs` keybag pre-check (-69716).
#
# Usage:
#   scripts/resize-macvm-disk.sh [--dry-run] [--min-free-gib N] <disk.img> <target_gib>
set -euo pipefail

DRY_RUN=0
MIN_FREE_GIB="${MIN_FREE_GIB:-5}"

while [ $# -gt 0 ]; do
  case "$1" in
    --dry-run)
      DRY_RUN=1
      shift
      ;;
    --min-free-gib)
      MIN_FREE_GIB="${2:?missing value for --min-free-gib}"
      shift 2
      ;;
    -h|--help)
      sed -n '2,25p' "$0"
      exit 0
      ;;
    --)
      shift
      break
      ;;
    -*)
      echo "ERROR: unknown option: $1" >&2
      exit 2
      ;;
    *)
      break
      ;;
  esac
done

IMG="${1:-}"
TARGET_GIB="${2:-}"

if [ -z "$IMG" ] || [ -z "$TARGET_GIB" ]; then
  echo "Usage: $0 [--dry-run] [--min-free-gib N] <disk.img> <target_gib>" >&2
  exit 2
fi

for bin in sgdisk truncate python3 dd df stat; do
  if ! command -v "$bin" >/dev/null 2>&1; then
    echo "ERROR: required command not found: $bin" >&2
    exit 1
  fi
done

if [ ! -f "$IMG" ]; then
  echo "ERROR: disk image not found: $IMG" >&2
  exit 1
fi
IMG_REAL=$(readlink -f "$IMG" 2>/dev/null || printf '%s' "$IMG")

if ! [[ "$TARGET_GIB" =~ ^[0-9]+$ ]] || [ "$TARGET_GIB" -lt 20 ] || [ "$TARGET_GIB" -gt 4096 ]; then
  echo "ERROR: target_gib must be an integer between 20 and 4096 (got: $TARGET_GIB)" >&2
  exit 2
fi
if ! [[ "$MIN_FREE_GIB" =~ ^[0-9]+$ ]]; then
  echo "ERROR: --min-free-gib must be a non-negative integer (got: $MIN_FREE_GIB)" >&2
  exit 2
fi

# Guard 1: refuse if any running process holds this image open (Linux /proc/*/fd)
if [ -d /proc ]; then
  if ! python3 - "$IMG_REAL" <<'PYFD'
import os, sys
target = sys.argv[1]
self_pid = str(os.getpid())
for pid in os.listdir("/proc"):
    if not pid.isdigit() or pid == self_pid:
        continue
    fd_dir = f"/proc/{pid}/fd"
    try:
        fds = os.listdir(fd_dir)
    except OSError:
        continue
    for fd in fds:
        try:
            if os.readlink(f"{fd_dir}/{fd}") == target:
                sys.stderr.write(f"ERROR: {target} is currently held open by pid {pid}; stop the VM first\n")
                sys.exit(1)
        except OSError:
            pass
PYFD
  then
    exit 1
  fi
fi

# Guard 2: refuse shrinking (grow-only, data-loss protection)
CUR_BYTES=$(stat -c %s "$IMG_REAL")
TARGET_BYTES=$((TARGET_GIB * 1024 * 1024 * 1024))
if [ "$TARGET_BYTES" -le "$CUR_BYTES" ]; then
  echo "ERROR: target size (${TARGET_GIB} GiB) must be strictly larger than current size ($((CUR_BYTES / 1073741824)) GiB)" >&2
  exit 2
fi

# Guard 3: host filesystem free-space watermark
IMG_DIR=$(dirname "$IMG_REAL")
AVAIL_GIB=$(df -BG --output=avail "$IMG_DIR" | tail -n 1 | tr -dc '0-9')
if [ "${AVAIL_GIB:-0}" -lt "$MIN_FREE_GIB" ]; then
  echo "ERROR: host free space in ${IMG_DIR} (${AVAIL_GIB} GiB) < watermark (${MIN_FREE_GIB} GiB)" >&2
  exit 3
fi

# Locate main APFS Container (AF0A) and optional trailing RecoveryOSContainer (AF0C)
GPT_TABLE=$(sgdisk -p "$IMG_REAL")
APFS_PART=$(echo "$GPT_TABLE" | awk '$6 == "AF0A" {print $1; exit}')
REC_PART=$(echo "$GPT_TABLE" | awk '$6 == "AF0C" {print $1; exit}')

if [ -z "$APFS_PART" ]; then
  echo "ERROR: no Apple APFS Container partition (code AF0A) found in $IMG_REAL" >&2
  exit 1
fi

parse_part() {
  local pnum="$1"
  local info
  info=$(sgdisk -i "$pnum" "$IMG_REAL")
  P_TYPE=$(echo "$info" | awk '/Partition GUID code:/ {print $4}')
  P_GUID=$(echo "$info" | awk '/Partition unique GUID:/ {print $4}')
  P_START=$(echo "$info" | awk '/First sector:/ {print $3}')
  P_END=$(echo "$info" | awk '/Last sector:/ {print $3}')
  P_NAME=$(echo "$info" | sed -n "s/^Partition name: '\(.*\)'/\1/p")
}

parse_part "$APFS_PART"
P2_TYPE="$P_TYPE"; P2_GUID="$P_GUID"; P2_START="$P_START"; P2_END="$P_END"; P2_NAME="${P_NAME:-Container}"

HAS_TRAILING_REC=0
if [ -n "$REC_PART" ]; then
  parse_part "$REC_PART"
  P3_TYPE="$P_TYPE"; P3_GUID="$P_GUID"; P3_START="$P_START"; P3_END="$P_END"; P3_NAME="${P_NAME:-RecoveryOSContainer}"
  P3_SECTORS=$((P3_END - P3_START + 1))
  if [ "$P3_START" -gt "$P2_END" ]; then
    HAS_TRAILING_REC=1
  fi
fi

echo "[resize-macvm-disk] image=$IMG_REAL current=$((CUR_BYTES/1073741824))GiB -> target=${TARGET_GIB}GiB"
echo "[resize-macvm-disk] apfs=part${APFS_PART} (${P2_START}..${P2_END}) trailing_recovery=${HAS_TRAILING_REC}${REC_PART:+ (part${REC_PART} ${P3_START}..${P3_END})}"

if [ "$DRY_RUN" -eq 1 ]; then
  echo "[resize-macvm-disk] --dry-run requested; no changes written."
  exit 0
fi

TMP_REC=""
cleanup() {
  if [ -n "$TMP_REC" ] && [ -f "$TMP_REC" ]; then
    rm -f "$TMP_REC"
  fi
}
trap cleanup EXIT

if [ "$HAS_TRAILING_REC" -eq 1 ]; then
  # Stage RecoveryOSContainer to a temp file so overlapping or small deltas are always safe
  TMP_REC=$(mktemp "${IMG_DIR}/.resize-rec.XXXXXX")
  python3 - "$IMG_REAL" "$TMP_REC" "$P3_START" "$P3_SECTORS" <<'PYCOPY'
import hashlib, sys
img, tmp, start_sec, count_sec = sys.argv[1], sys.argv[2], int(sys.argv[3]), int(sys.argv[4])
off, total = start_sec * 512, count_sec * 512
h = hashlib.sha256()
chunk_sz = 4 * 1024 * 1024
with open(img, "rb") as src, open(tmp, "wb") as dst:
    src.seek(off)
    rem = total
    while rem > 0:
        buf = src.read(min(chunk_sz, rem))
        if not buf:
            raise RuntimeError("unexpected EOF reading RecoveryOSContainer")
        h.update(buf)
        dst.write(buf)
        rem -= len(buf)
print("[resize-macvm-disk] recovery_src_sha256=" + h.hexdigest())
PYCOPY
fi

# Sparse-extend raw image and relocate backup GPT header to new end of disk
truncate -s "${TARGET_GIB}G" "$IMG_REAL"
sgdisk -e "$IMG_REAL" >/dev/null

LAST_USABLE=$(sgdisk -p "$IMG_REAL" | awk '/last usable sector is/ {print $NF}')
ALIGNED_TAIL=$(( (LAST_USABLE / 8) * 8 - 1 ))

if [ "$HAS_TRAILING_REC" -eq 1 ]; then
  NEW_P3_END="$ALIGNED_TAIL"
  NEW_P3_START=$(( NEW_P3_END - P3_SECTORS + 1 ))
  REM=$(( NEW_P3_START % 8 ))
  if [ "$REM" -ne 0 ]; then
    NEW_P3_START=$(( NEW_P3_START - REM ))
    NEW_P3_END=$(( NEW_P3_START + P3_SECTORS - 1 ))
  fi
  NEW_P2_END=$(( NEW_P3_START - 1 ))

  if [ "$NEW_P3_START" -le "$P3_START" ]; then
    echo "ERROR: computed new Recovery start ($NEW_P3_START) <= old start ($P3_START)" >&2
    exit 1
  fi

  # Sparse-write RecoveryOSContainer to new tail and verify SHA-256
  python3 - "$TMP_REC" "$IMG_REAL" "$NEW_P3_START" "$P3_SECTORS" <<'PYWRITE'
import hashlib, os, sys
tmp, img, new_start_sec, count_sec = sys.argv[1], sys.argv[2], int(sys.argv[3]), int(sys.argv[4])
off, total = new_start_sec * 512, count_sec * 512
chunk_sz = 4 * 1024 * 1024
zero_chunk = b"\x00" * chunk_sz
written_nonzero = 0
with open(tmp, "rb") as src, open(img, "r+b") as dst:
    dst.seek(off)
    rem = total
    while rem > 0:
        n = min(chunk_sz, rem)
        buf = src.read(n)
        if buf == (zero_chunk if n == chunk_sz else b"\x00" * n):
            dst.seek(n, os.SEEK_CUR)
        else:
            dst.write(buf)
            written_nonzero += n
        rem -= n
    dst.flush()
    os.fsync(dst.fileno())

h_src = hashlib.sha256()
with open(tmp, "rb") as src:
    rem = total
    while rem > 0:
        h_src.update(src.read(min(chunk_sz, rem)))
        rem -= min(chunk_sz, rem)

h_dst = hashlib.sha256()
with open(img, "rb") as dst:
    dst.seek(off)
    rem = total
    while rem > 0:
        buf = dst.read(min(chunk_sz, rem))
        h_dst.update(buf)
        rem -= len(buf)

if h_src.hexdigest() != h_dst.hexdigest():
    raise RuntimeError(f"RecoveryOSContainer SHA-256 mismatch: {h_src.hexdigest()} != {h_dst.hexdigest()}")
print(f"[resize-macvm-disk] recovery_dst_sha256={h_dst.hexdigest()} verified=ok nonzero_mib={written_nonzero//1048576}")
PYWRITE

  # Wipe old RecoveryOSContainer first 1 MiB inside the newly claimed APFS gap so no stale superblock remains
  dd if=/dev/zero of="$IMG_REAL" bs=512 seek="$P3_START" count=2048 conv=notrunc status=none

  # Atomically rewrite GPT entries for both APFS Container and relocated RecoveryOSContainer
  sgdisk -a 8 -d "$REC_PART" -d "$APFS_PART" \
    -n "${APFS_PART}:${P2_START}:${NEW_P2_END}" \
    -t "${APFS_PART}:${P2_TYPE}" \
    -u "${APFS_PART}:${P2_GUID}" \
    -c "${APFS_PART}:${P2_NAME}" \
    -n "${REC_PART}:${NEW_P3_START}:${NEW_P3_END}" \
    -t "${REC_PART}:${P3_TYPE}" \
    -u "${REC_PART}:${P3_GUID}" \
    -c "${REC_PART}:${P3_NAME}" \
    "$IMG_REAL" >/dev/null
else
  NEW_P2_END="$ALIGNED_TAIL"
  sgdisk -a 8 -d "$APFS_PART" \
    -n "${APFS_PART}:${P2_START}:${NEW_P2_END}" \
    -t "${APFS_PART}:${P2_TYPE}" \
    -u "${APFS_PART}:${P2_GUID}" \
    -c "${APFS_PART}:${P2_NAME}" \
    "$IMG_REAL" >/dev/null
fi

sgdisk -v "$IMG_REAL"
sgdisk -p "$IMG_REAL" | grep -E "Disk |Total free space|Number|^   [0-9]"
echo "[resize-macvm-disk] OK: expanded $IMG_REAL to ${TARGET_GIB} GiB. Boot macOS and run apfs-grow to grow APFS."
