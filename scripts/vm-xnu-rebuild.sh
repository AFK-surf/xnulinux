#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# Inside the VM: apply xnulinux's XNU patches to the k27 tree, rebuild the kernel incrementally, build xnulinux's kexts,
# and (when the macOS 27.3 kernelcache is there) relink the kernel collection with Apple's kexts. The kernel's segment slots
# inside the collection (k27/segaddrs.sh) follow the kernel's size: a first link without them is measured, and only the
# second, at the slots scripts/free-kc/kernel-slots.py works out, is kept.
set -e -o pipefail	# a failed kernel build stops here: never repackage the previous kernel
POC=${POC:-$(cd "$(dirname "$0")/.." && pwd)}	# this repository: its patches, kexts and linker
cd ~/w/dvm
# A release kit uses a temporary kernelcache for slot placement and leaves the combined link to the user.
KC=${KERNELCACHE_FOR_KIT:-out/kc/kc27.bin}
if [ -n "${KERNELCACHE_FOR_KIT:-}" ] && [ ! -s "$KC" ]; then
  echo "$KC: missing kernelcache for kit slot placement" >&2
  exit 1
fi
export PATH=$PATH:/usr/lib/llvm-21/bin
T=out/k27/xnu
# back to the tree's own sources: every file the patches touched last time (.linux64-patched) or touch now, then the
# patches again. A file that comes out as it was keeps its old time, so the build recompiles only what changed (assert.h
# and cpu_data.h are included everywhere: touching them rebuilds the whole kernel)
P="$POC/xnu-patches"
PATCHES=("$P"/*.patch)
# XNU_ASSERTIONS=0: the kernel without assert(), read-write lock owner records and proc reference backtraces
# (xnu-patches/options/no-assertions.patch, after the series). It changes the kernel's configuration: the whole kernel
# is compiled again when the setting changes
case ${XNU_ASSERTIONS:-1} in
  1) ;;
  0) PATCHES+=("$P/options/no-assertions.patch") ;;
  *) echo "XNU_ASSERTIONS=$XNU_ASSERTIONS: 0 or 1" >&2; exit 1 ;;
esac
# the kernel is built for the page size of the Linux it runs on, this one's (XNU_PAGE: another's): with 16 KiB pages
# the patches of xnu-patches/16k go on top, and the kernel is linked 64 GiB lower (xnu-patches/16k/0001)
XNU_PAGE=${XNU_PAGE:-$(getconf PAGESIZE)}
if [ "$XNU_PAGE" != 4096 ] && [ ! -e "$KC" ]; then
  echo "no Apple kernelcache ($KC): the collection without Apple's kexts (scripts/free-kc) is laid out for 4 KiB pages, and these are of $XNU_PAGE bytes" >&2
  exit 1
fi
case $XNU_PAGE in
  4096) KB=0xfffffff007004000; PLK=0xfffffff004004000 ;;
  16384) PATCHES+=("$P"/16k/*.patch); KB=0xffffffe007004000; PLK=0xffffffe004004000 ;;
  *) echo "no hosted kernel for pages of $XNU_PAGE bytes" >&2; exit 1 ;;
esac
# the link address is in the kernel's build, which hands it to make (over makedefs/MakeInc.def); the segments' slots
# (k27/segaddrs.sh) are this script's output, worked out from it below
sed -i -E "s/ARM64_LINK_ADDR=0x[0-9a-f]+ ARM64_PLKSEG_ADDR=0x[0-9a-f]+/ARM64_LINK_ADDR=$KB ARM64_PLKSEG_ADDR=$PLK/" k27/x12377/build-kernel.sh
grep -q "ARM64_LINK_ADDR=$KB ARM64_PLKSEG_ADDR=$PLK" k27/x12377/build-kernel.sh ||
  { echo "k27/x12377/build-kernel.sh: no link address to set" >&2; exit 1; }
# objects compiled for another page size have its link address, which make was given on its command line and does not
# see change: none of them is kept
if [ "$(cat out/k27/.linux64-page 2>/dev/null || echo 4096)" != "$XNU_PAGE" ]; then
  rm -rf out/k27/obj/DEVELOPMENT_ARM64_BCM2837
fi
echo "$XNU_PAGE" > out/k27/.linux64-page
FILES=$(cat $T/.linux64-patched 2>/dev/null; grep -h '^+++ b/' "${PATCHES[@]}" | sed 's|^+++ b/||')
SNAP=$(mktemp -d)
for f in $FILES; do [ -e $T/$f ] && mkdir -p $SNAP/$(dirname $f) && cp -p $T/$f $SNAP/$f; done
for f in $FILES; do git -C $T checkout -q -- $f 2>/dev/null || rm -f $T/$f; done
for p in "${PATCHES[@]}"; do git -C $T apply "$p"; echo "applied $(basename "$p")"; done
for f in $FILES; do [ -e $SNAP/$f ] && cmp -s $SNAP/$f $T/$f && touch -r $SNAP/$f $T/$f; done
rm -rf $SNAP
grep -h '^+++ b/' "${PATCHES[@]}" | sed 's|^+++ b/||' > $T/.linux64-patched
# the machine layer's headers (shared with xnu.ko), where every component's sources find them
mkdir -p $T/EXTERNAL_HEADERS/linux64
for h in "$P"/include/*.h; do cmp -s "$h" $T/EXTERNAL_HEADERS/linux64/$(basename "$h") || cp "$h" $T/EXTERNAL_HEADERS/linux64/; done
# the corecrypto interface: xnulinux's own headers and kernel side (xnu-patches/corecrypto) in place of the tree's
# corecrypto, whose files are under Apple's corecrypto internal-use license (0008 drops them from the build). Files that
# come out the same keep their times.
mirror() {	# mirror SRC DST: DST holds exactly SRC's files
  mkdir -p "$2"
  for f in $(ls -A "$2"); do [ -e "$1/$f" ] || rm -rf "$2/$f"; done
  for f in $(ls -A "$1"); do cmp -s "$1/$f" "$2/$f" || cp "$1/$f" "$2/$f"; done
}
rm -rf $T/osfmk/corecrypto $T/osfmk/arm64/corecrypto
mirror "$P"/corecrypto/include/corecrypto $T/EXTERNAL_HEADERS/corecrypto
mirror "$P"/corecrypto/kernel $T/osfmk/xnulinux_crypto
# the measuring link, without slots (k27/segaddrs.sh is this script's output): slots left from an earlier kernel can be too
# small for this one, and ld stops on them. The measured kernel is moved aside, where nothing packages it
: > k27/segaddrs.sh
t=$SECONDS; JOBS=${JOBS:-12} bash k27/build-kernel27.sh 2>&1 | tail -15; echo "kernel: $((SECONDS - t)) s"
mv out/k27/kernel-k27.macho out/k27/kernel-measure.macho
sudo mkdir -p /lib/firmware/xnu	# where xnu.ko takes the kernel and the collection from: a new host has none
# the kernel's slots in the collection, from layout.json and the measured kernel's sizes; with the kernelcache the script
# also checks that layout.json is of that one's macOS build
SLOTS_OF=(); [ -e "$KC" ] && SLOTS_OF=(--kernelcache "$KC")
python3 "$POC"/scripts/free-kc/kernel-slots.py "$POC"/scripts/free-kc/layout.json out/k27/kernel-measure.macho --write k27/segaddrs.sh --link-address $KB \
  "${SLOTS_OF[@]}" | tail -1
rm out/k27/kernel-measure.macho
[ -s k27/segaddrs.sh ] || { echo "k27/segaddrs.sh: kernel-slots.py wrote no slots" >&2; exit 1; }
echo "linking the kernel at its slots"
JOBS=${JOBS:-12} bash k27/build-kernel27.sh 2>&1 | tail -3
# xnulinux's own kexts (kexts/*/NAME.json + NAME.cpp), built against the k27 kernel's objects. With or without Apple's
# kernelcache: the collection without Apple's kexts (scripts/free-kc/build.sh) links XnuCPU, XnuDisk, XnuDrm, XnuChan and
# XnuShm too, and compiles its kexts against build/netinc; with the kernelcache they are linked into the collection below
NATIVE=()
# IONetworkingFamily's kernel headers (IOKit/network/*.h) for XnuEthernet: Apple's open source IONetworkingFamily-188 (APSL,
# fetched here, not kept in the repository), whose __PRIVATE_SPI__ declarations name the reserved slots 2-5 the shipped family
# uses (the SDK's headers leave slot 5 a reserved stub the collection does not export)
NETINC="$POC/build/netinc"; NETSRC="$POC/build/IONetworkingFamily-188"; mkdir -p "$NETINC/IOKit"
[ -e "$NETSRC/IOEthernetController.h" ] || git clone -q --depth 1 --branch IONetworkingFamily-188 https://github.com/apple-oss-distributions/IONetworkingFamily.git "$NETSRC"
ln -sfn "$NETSRC" "$NETINC/IOKit/network"
# IOHIDFamily's kernel headers (IOKit/hid/*.h) for XnuInput and IOStorageFamily's (IOKit/storage/*.h) for XnuDisk: the SDK's
# Kernel.framework has them
for h in toolchains/sdks/*.sdk/System/Library/Frameworks/Kernel.framework/Headers/IOKit/hid; do
  [ -e $h/IOHIDDevice.h ] && { ln -sfn $PWD/$h "$NETINC/IOKit/hid"; ln -sfn $PWD/$h/../hidsystem "$NETINC/IOKit/hidsystem"; ln -sfn $PWD/$h/../hidevent "$NETINC/IOKit/hidevent"; ln -sfn $PWD/$h/../graphics "$NETINC/IOKit/graphics"; ln -sfn $PWD/$h/../storage "$NETINC/IOKit/storage"
    ln -sfn $PWD/${h%%/System/*}/usr/include/TargetConditionals.h "$NETINC/TargetConditionals.h"
    ln -sfn $PWD/$h/../../HIDDriverKit "$NETINC/HIDDriverKit"; break; }	# IOHIDDevice.h includes HIDDriverKit/IOHIDDevice.h
done
for j in "$POC"/kexts/*/*.json; do
  [ -e "$j" ] || continue
  n=$(basename "$j" .json)
  # a kext that does not build is left out of the collection (reported), not the whole rebuild
  python3 scripts/build-native-kext.py $n "$(dirname "$j")/$n.cpp" -I "$NETINC" -I "$POC/kexts/include" --obj ${KEXT_OBJ:-k27-obj} || { echo "kext $n failed to build: left out"; continue; }
  NATIVE+=("$j")
done
if [ -e "$KC" ]; then
  # the NFS client, com.apple.kext.triggers and com.apple.filesystems.nfs, from Apple's open sources as kc-free.bin has
  # them (scripts/free-kc/lib.sh), not from the kernelcache: Apple's prelinked nfs sits at a fixed address inside the
  # kernel's __TEXT_EXEC slot once the hosted kernel outgrows Apple's, and a kext kept from the kernelcache cannot move
  . "$POC"/scripts/free-kc/lib.sh
  nfs_kexts
  NATIVE+=("$O/specs/triggers.json" "$O/specs/nfs.json")
  printf '%s\n' "${NATIVE[@]}" > out/k27/natives.txt	# the kexts of ours in this collection, for scripts/apple-kc/package.sh
fi
if [ -e "$KC" ] && [ -z "${KERNELCACHE_FOR_KIT:-}" ]; then
  # the collection (scripts/kclink): the kernel, xnulinux's kexts, and the Apple kexts of scripts/apple-kc/keep.txt from
  # macOS 27.3's kernelcache
  t=$SECONDS
  python3 "$POC"/scripts/kclink/kclink.py "$KC" out/k27/kernel-k27.macho out/k27/kc-k27.bin \
    --keep $(grep -v '^#' "$POC"/scripts/apple-kc/keep.txt) --native "${NATIVE[@]}" \
    --rebind $(grep -v '^#' "$POC"/scripts/apple-kc/rebind.txt) > out/k27/kclink.log 2>&1 ||
    { tail -5 out/k27/kclink.log; echo "kclink failed: out/k27/kclink.log"; exit 1; }
  grep -E '^wrote|vtable check' out/k27/kclink.log; echo "collection: $((SECONDS - t)) s"
  # AMFI of the collection's macOS expects the code-signature platform version of that build; the system disk's binaries
  # carry their own (a macOS 27.0.1 disk's carry 26 where 27.3's AMFI expects 27: AMFI_PLATFORM=26; 27.3's own disk carries 27)
  python3 "$POC"/scripts/kc-amfi-platform.py out/k27/kc-k27.bin ${AMFI_PLATFORM:-27}
  sudo cp out/k27/kc-k27.bin /lib/firmware/xnu/kc.bin
fi
ls -la out/k27/kernel-k27.macho
sudo cp out/k27/kernel-k27.macho /lib/firmware/xnu/kernel.macho
sync	# the VM may be stopped from the host right after (tart/krunkit stop): unsynced pages of the collection would be lost
