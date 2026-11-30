#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# In the VM, after scripts/vm-xnu-rebuild.sh: a kernel collection with none of Apple's kexts. The hosted kernel and xnulinux's
# own kexts (XnuCPU, XnuDisk, XnuDrm, XnuChan, XnuEthernet), plus the kexts a Darwin userland needs, built from open-source
# Apple / PureDarwin sources as arm64e with this kernel's own compile flags and headers (scripts/free-kc/kcc.py): a permissive
# AMFI, pthread, IOStorageFamily, HFSEncodings, hfs, IONetworkingFamily, triggers and nfs; and xnulinux's own corecrypto kext
# (kexts/free/corecrypto: Mbed TLS behind the kernel's corecrypto interface). It boots PureDarwin's userland from an HFS+ disk
# (scripts/mk-puredarwin-disk.sh, which prints its pd.conf):
#   MAC_CONF=pd.conf DISK=pd.img IMAGE=xnu/kc-free.bin TRUSTCACHE= GPU=off scripts/xnulinux-boot.sh
# Sources are fetched at pinned revisions (Mbed TLS: kexts/free/corecrypto/mbedtls.rev).
#
# Nothing of Apple's is read: the collection is linked into an empty one that mk-template.py makes from layout numbers
# (layout.json) and XNU's own pseudo-extensions.
set -euo pipefail
POC=$(cd "$(dirname "$0")/../.." && pwd)
DVM=${DVM:-$HOME/w/dvm}; W=${FREE_KC_WORK:-$HOME/w/free-kc}; OUT=${OUT:-/lib/firmware/xnu/kc-free.bin}
mkdir -p $W; W=$(cd $W && pwd); DVM=$(cd $DVM && pwd)	# every step below runs in another directory: no relative names
PD_URL=https://github.com/AFK-surf/PureDarwin PD_REV=b3b4b2812fdd1c5c251dc3089b5a1a9e00d29970
IONET_URL=https://github.com/apple-oss-distributions/IONetworkingFamily IONET_REV=bb910e2b458939f6b1f53c0fa6907f258b431ea4
AUTOFS_URL=https://github.com/apple-oss-distributions/autofs AUTOFS_REV=0e7cc99bb7bf0550e3030881958d8e3ccd75d7b4
NFS_URL=https://github.com/apple-oss-distributions/nfs NFS_REV=93733ffccece4daee73bf6306b291d1ae69130c0
MBEDTLS_URL=https://github.com/Mbed-TLS/mbedtls MBEDTLS_REV=$(sed -n 's/^MBEDTLS_REV=//p' $POC/kexts/free/corecrypto/mbedtls.rev)
export DVM NETINC=${NETINC:-$POC/build/netinc}
K="python3 $POC/scripts/free-kc/kcc.py --macos"; O=$W/obj; S=$W/src; F=$POC/kexts/free
mkdir -p $S $O

fetch() {	# repo rev dir [paths...]: a shallow checkout of one revision, only the paths given
	local url=$1 rev=$2 dir=$3; shift 3
	[ "$(git -C $dir rev-parse HEAD 2>/dev/null)" = "$rev" ] && return
	rm -rf $dir; git init -q $dir
	[ $# -gt 0 ] && { git -C $dir sparse-checkout init --no-cone; printf '%s\n' "$@" | git -C $dir sparse-checkout set --stdin; }
	git -C $dir fetch -q --depth 1 $url $rev && git -C $dir checkout -q FETCH_HEAD
}
E=src/Kernel/Extensions
fetch $PD_URL $PD_REV $S/pd /$E/IOStorageFamily/ /$E/HFSEncodings/ /$E/hfs/ /$E/pthread/ /$E/amfi/ /src/Kernel/xnu/EXTERNAL_HEADERS/ \
	/src/Libraries/libSystem/pthread/include/ /src/Libraries/libSystem/pthread/private/
fetch $IONET_URL $IONET_REV $S/IONetworkingFamily '/*.cpp' '/*.h' '/Info.plist'
fetch $AUTOFS_URL $AUTOFS_REV $S/autofs /triggers/ /headers/ /mig/
fetch $NFS_URL $NFS_REV $S/nfs /kext/
fetch $MBEDTLS_URL $MBEDTLS_REV $S/mbedtls /include/ /library/
E=$S/pd/src/Kernel/Extensions

# this kernel's Kernel.framework (xnu installhdrs into objects of its own, k27h-*), what --kext-view builds against
KF=${KERNEL_FRAMEWORK:-$DVM/out/x12377/build/xnu/k27h-dst/System/Library/Frameworks/Kernel.framework/Versions/A}
if [ ! -d $KF/PrivateHeaders ]; then
	HO=$DVM/out/x12377/build/xnu/k27h-obj; mkdir -p $HO
	( cd $DVM/k27/iig && find DEVELOPMENT_ARM64_BCM2837 -type f ) | while read -r f; do	# DriverKit headers come from iig's output
		mkdir -p $HO/$(dirname $f); [ -e $HO/$f ] || cp $DVM/k27/iig/$f $HO/$f; done
	( cd $DVM/out/x12377 && . $DVM/k27/x12377/env.sh && XNU_ARCH=arm64e XNU_ARM_DT_PLATFORM=1 XNU_ARMCPU=1 XNU_TREE=../k27/xnu KDK=kdk \
		XNU_OBJ=k27h XNU_BUILD_TARGET=installhdrs XNU_DEPLOYMENT_TARGET_FLAGS="-miphoneos-version-min=26.0 -DXNU_TARGET_OS_OSX" \
		bash $DVM/k27/x12377/build-kernel.sh > $W/installhdrs.log 2>&1 ) || { tail -20 $W/installhdrs.log; exit 1; }
fi

# the kexts (each step stops the build when a source fails)
# corecrypto: the kernel's own view of its headers (it registers with libkern's and osfmk's interfaces), not the macOS target
C=$F/corecrypto
( cd $C && python3 $POC/scripts/free-kc/kcc.py $O/corecrypto -I $C -I $S/mbedtls/include -I $S/mbedtls/library --after $C/compat \
	-D 'MBEDTLS_CONFIG_FILE="mbedtls_config_xnulinux.h"' cc_kext.c cc_digest.c cc_aes.c cc_des.c cc_chachapoly.c cc_rsa.c \
	cc_platform.c cc_selftest.c $(for f in $(sed -n 's/^MBEDTLS_SOURCES=//p' $C/mbedtls.rev); do echo $S/mbedtls/library/$f; done) )
# PureDarwin's AMFI stub, with PureDarwin's CoreEntitlements headers (it declares their coreentitlements_t itself) and
# TrustCache headers (after this kernel's own)
mkdir -p $W/ce-inc; ln -sfn $S/pd/src/Kernel/xnu/EXTERNAL_HEADERS/CoreEntitlements $W/ce-inc/CoreEntitlements
( cd $E/amfi && $K $O/amfi --kext-view -I $F/compat/include -I $W/ce-inc \
	--after $S/pd/src/Kernel/xnu/EXTERNAL_HEADERS -D XNU_KERNEL_PRIVATE -D MACH_KERNEL_PRIVATE -D PRIVATE=1 \
	--cflag=-Wno-int-conversion --cflag=-Wno-implicit-function-declaration amfi_kext_main.c amfi_entitlements.cpp )
( cd $E/pthread && $K $O/pthread --kext-view -I $E/pthread/compat -I $E/pthread -I $S/pd/src/Libraries/libSystem/pthread/include \
	-I $S/pd/src/Libraries/libSystem/pthread/private -D __PTHREAD_EXPOSE_INTERNALS__ -D PRIVATE=1 -D XNU_KERNEL_PRIVATE \
	-D MACH_KERNEL_PRIVATE -D PD_FORCE_LOCAL_STDATOMIC --cflag=-Wno-int-conversion --cflag=-Wno-implicit-function-declaration \
	--cflag=-Wno-incompatible-library-redeclaration --cflag=-include$S/pd/src/Kernel/xnu/EXTERNAL_HEADERS/stdatomic.h \
	--cflag=-include$S/pd/src/Kernel/xnu/EXTERNAL_HEADERS/pd_pthread_sched.h kern_init.c kern_support.c kern_synch.c )
( cd $E/IOStorageFamily && $K $O/IOStorageFamily -I $E/IOStorageFamily/include --after $NETINC \
	--cflag=-include$DVM/out/k27/xnu/libkern/libkern/OSMalloc.h --cflag=-include$F/compat/devfs-ready.h *.cpp )
( cd $E/HFSEncodings && $K $O/HFSEncodings -I $E/HFSEncodings -I $E/hfs/core --after $NETINC *.c *.cpp )
# hfs's kext-config.h: its two compatibility declarations clash with this kernel's own headers, and the iOS target the
# kernel builds for would select HFS's iOS configuration (content protection) where the kexts are macOS's
sed -e '/^extern int tsleep(void \*chan/d; /^extern int proc_is_forcing_hfs_case_sensitivity/d' \
	-e 's|^#if (TARGET_OS_IPHONE && !TARGET_OS_SIMULATOR) // iOS (real hardware)|#if 0 // xnulinux: macOS settings|' \
	$E/hfs/core/kext-config.h > $W/hfs-kext-config.h
( cd $E/hfs && $K $O/hfs --kext-view --drop-def CONFIG_PROTECT -I $E/hfs/shim -I $E/hfs/core -I $E/hfs/hfs_encodings \
	-I $E/IOStorageFamily/include -I $NETINC --cflag=-include$W/hfs-kext-config.h core/*.c core/*.cpp )
# IONetworkingFamily-188 (open-source APSL): built with __PRIVATE_SPI__ so IOEthernetController's vtable matches XnuEthernet
mkdir -p $W/ionet-inc/IOKit; ln -sfn $S/IONetworkingFamily $W/ionet-inc/IOKit/network
( cd $S/IONetworkingFamily && $K $O/IONetworkingFamily --kext-view --drop-def IOKITSTATS \
	-I $S/IONetworkingFamily -I $W/ionet-inc -D __PRIVATE_SPI__ \
	IOEthernetController.cpp IOEthernetInterface.cpp IOKernelDebugger.cpp IOMbufMemoryCursor.cpp \
	IONetworkController.cpp IONetworkData.cpp IONetworkInterface.cpp IONetworkMedium.cpp \
	IONetworkStack.cpp IONetworkUserClient.cpp IOOutputQueue.cpp IOPacketQueue.cpp )
# com.apple.kext.triggers (open-source autofs-322): dependency of com.apple.filesystems.nfs
mkdir -p $W/autofs-mig
CC_BIN=$(python3 -c 'import json, sys; print(json.JSONDecoder().raw_decode(open(sys.argv[1]).read())[0]["arguments"][0])' \
	"$DVM/out/x12377/build/xnu/k27-obj/DEVELOPMENT_ARM64_BCM2837/bsd/DEVELOPMENT/bsd_init.o.json")
"$CC_BIN" -E -x c -target arm64-apple-macos26.0 \
	-I $S/autofs/headers -I $S/autofs/mig -I $KF/PrivateHeaders -I $KF/Headers \
	-DKERNEL -DMACH_KERNEL_PRIVATE $S/autofs/mig/autofs_prot.defs \
	| "$DVM/toolchains/linux/toolchain/bin/migcom" \
		-user $W/autofs-mig/autofs_protUser.c -header $W/autofs-mig/autofs_protUser.h \
		-server /dev/null -sheader /dev/null
( cd $S/autofs/triggers && $K $O/triggers --kext-view -I $S/autofs/headers -I $S/autofs/mig -I $W/autofs-mig \
	triggers.c $W/autofs-mig/autofs_protUser.c )
# com.apple.filesystems.nfs (open-source NFS-343.100.5): NFSv2/v3/v4.0 client VFS
mkdir -p $W/nfs-inc; ln -sfn $S/nfs/kext $W/nfs-inc/nfs
( cd $S/nfs/kext && $K $O/nfs --kext-view -I $S/nfs/kext -I $W/nfs-inc -I $S/nfs/kext/gss -I $S/nfs/kext/iokit \
	-I $S/autofs/headers -D 'CC_ARRAY_LEN(x)=(sizeof(x)/sizeof((x)[0]))' \
	--after $DVM/out/k27/xnu/bsd \
	kext.c nfs4_subs.c nfs4_vnops.c nfs_bio.c nfs_gss.c nfs_kdebug.c nfs_lock.c \
	nfs_node.c nfs_socket.c nfs_subs.c nfs_syscalls.c nfs_vfsops.c nfs_vnops.c \
	gss/gss_krb5_mech.c iokit/iokit.cpp )
for c in kmod-start osmalloc loadtag kalloc-type; do ( cd $F/compat && $K $O/compat/$c --kext-view $c.c ); done
python3 $POC/scripts/free-kc/genspec.py $S $O $O/specs \
	corecrypto amfi pthread IOStorageFamily HFSEncodings hfs IONetworkingFamily triggers nfs
# XnuEthernet's spec patches IOTimeSyncFamily (absent in kc-free.bin); keep its vtable check against native IONetworkingFamily
python3 -c 'import json, sys; d = json.load(open(sys.argv[1])); d.pop("patch_personalities", None); json.dump(d, open(sys.argv[2], "w"), indent=1)' \
	"$POC/kexts/XnuEthernet/XnuEthernet.json" "$O/specs/XnuEthernet.json"

N="$O/specs/corecrypto.json $O/specs/amfi.json $O/specs/pthread.json $O/specs/IOStorageFamily.json $O/specs/HFSEncodings.json $O/specs/hfs.json"
N="$N $O/specs/IONetworkingFamily.json $O/specs/triggers.json $O/specs/nfs.json"
for k in XnuCPU XnuDisk XnuDrm XnuChan; do N="$N $POC/kexts/$k/$k.json"; done
N="$N $O/specs/XnuEthernet.json"
# the collection is linked into an empty one made from layout numbers and XNU's own pseudo-extensions (mk-template.py):
# nothing of Apple's kernelcache is read
python3 $POC/scripts/free-kc/mk-template.py $POC/scripts/free-kc/layout.json $DVM/out/k27/xnu \
	$(strings $DVM/out/k27/kernel-k27.macho | sed -n 's/^Darwin Kernel Version \([0-9.]*\):.*/\1/p' | head -1) $W/kc-template.bin
# the link (scripts/kclink, as vm-xnu-rebuild.sh links; the specs' object lists of xnulinux's kexts are relative to $DVM)
( cd $DVM && python3 $POC/scripts/kclink/kclink.py $W/kc-template.bin out/k27/kernel-k27.macho $W/kc-free.bin --native $N \
	> $W/kclink.log 2>&1 ) || { tail -5 $W/kclink.log; exit 1; }
grep -E "^wrote" $W/kclink.log
sudo cp $W/kc-free.bin $OUT && echo "kernel collection without Apple's kexts: $OUT"
