#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# scripts/vm-xnu-rebuild.sh on a new host: nothing has made /lib/firmware/xnu yet, and there is no Apple kernelcache
# (out/kc/kc27.bin), which is all the PureDarwin collection (scripts/free-kc/build.sh) is documented to need. The script
# runs as it is on stand-ins: ~/w/dvm is a made-up macOS-DroidVM tree (a git tree for XNU, a build-kernel27.sh that
# writes a "kernel", a build-native-kext.py that writes a kext's objects.json), xnu-patches holds one small patch, and
# sudo runs its command with /lib/firmware inside the sandbox.
. "$(dirname "$0")/lib.sh"
sandbox_repo kexts
P=$T/repo; D=$HOME/w/dvm; X=$D/out/k27/xnu
LINKS=$T/link-addresses; export LINKS	# the link address of each kernel-slots.py run
rm -rf "$P/scripts/kclink"; mkdir -p "$P/scripts/kclink"	# the linker and the AMFI patch: stand-ins that write the collection
cat > "$P/scripts/kclink/kclink.py" <<'EOF'
import sys
a = sys.argv
open(a[3], 'w').write('collection: ' + ' '.join(a[a.index('--native') + 1:a.index('--rebind')]) + '\n'
                      + 'keep: ' + ' '.join(a[a.index('--keep') + 1:a.index('--native')]) + '\n')
print('wrote', a[3])
EOF
echo 'pass' > "$P/scripts/kc-amfi-platform.py"
# the open-source NFS kexts (scripts/free-kc/lib.sh's nfs_kexts, which fetches and compiles them; free-kc/build.sh's test
# runs it): a stand-in that writes their descriptions where the real one does
cat > "$P/scripts/free-kc/lib.sh" <<'EOF'
O=$HOME/w/free-kc/obj
nfs_kexts() { mkdir -p "$O/specs"; for k in triggers nfs; do echo "{\"name\": \"$k\"}" > "$O/specs/$k.json"; done; echo "nfs kexts: built"; }
EOF
# the kernel's slots from layout numbers (scripts/free-kc/kernel-slots.py): a stand-in that says which kernelcache it was
# given, and stops unless the kernel it measures was linked with no slots (SLOTS_EMPTY=1: it writes none)
SLOTS=$P/scripts/free-kc/kernel-slots.py; mkdir -p "$P/scripts/free-kc"
cat > "$SLOTS" <<'EOF'
import os, sys
a = sys.argv
assert a[1].endswith('scripts/free-kc/layout.json') and a[2] == 'out/k27/kernel-measure.macho', a
measured = open(a[2]).read()
if measured != 'kernel linked with: \n':
    sys.exit('measured a kernel linked at fixed slots: ' + measured)
open(os.environ['LINKS'], 'a').write(a[a.index('--link-address') + 1] + '\n')
open(a[a.index('--write') + 1], 'w').write('' if os.environ.get('SLOTS_EMPTY') else 'slots from the layout numbers\n')
print('kernel slots: written' + (', checked against ' + a[a.index('--kernelcache') + 1] if '--kernelcache' in a else ''))
EOF
mkdir -p "$P/xnu-patches/include" "$P/xnu-patches/corecrypto/include/corecrypto" "$P/xnu-patches/corecrypto/kernel" \
  "$P/build/IONetworkingFamily-188" "$X/bsd" "$D/k27" "$D/scripts" "$D/out/kc" "$VM/lib/firmware"
: > "$P/build/IONetworkingFamily-188/IOEthernetController.h"	# as fetched already: the test clones nothing
echo '#define LINUX64 1' > "$P/xnu-patches/include/linux64.h"
echo '/* cc */' > "$P/xnu-patches/corecrypto/include/corecrypto/cc.h"; echo '/* glue */' > "$P/xnu-patches/corecrypto/kernel/glue.c"
printf 'int a;\n' > "$X/bsd/a.c"
git -C "$X" init -q && git -C "$X" add . && git -C "$X" -c user.name=t -c user.email=t@t commit -qm xnu
cat > "$P/xnu-patches/0001-a.patch" <<'EOF'
--- a/bsd/a.c
+++ b/bsd/a.c
@@ -1 +1 @@
-int a;
+int a = 1;
EOF
# the kernel build: records the slots of each link (k27/builds) and writes them into the "kernel"; with k27/fail-at-slots
# a link at slots fails, as ld does
cat > "$D/k27/build-kernel27.sh" <<'EOF'
mkdir -p out/k27; s=$(cat k27/segaddrs.sh); echo "built with: $s" >> k27/builds
if [ -n "$s" ] && [ -e k27/fail-at-slots ]; then echo "ld: the link at the slots failed"; exit 1; fi
echo "kernel linked with: $s" > out/k27/kernel-k27.macho; echo "kernel built"
EOF
echo 'stale slots of an earlier kernel' > "$D/k27/segaddrs.sh"	# what an earlier build left: non-empty, too small now
# the kernel's build script, where the tree has the kernel's link address
KB4=0xfffffff007004000; KB16=0xffffffe007004000
mkdir -p "$D/k27/x12377"; echo "  ARM64_LINK_ADDR=$KB4 ARM64_PLKSEG_ADDR=0xfffffff004004000 \\" > "$D/k27/x12377/build-kernel.sh"
# the page size of the Linux the script runs on: the test's, not this machine's
echo 4096 > "$T/pagesize"
stub getconf <<'EOF'
[ "$*" = PAGESIZE ] && cat "$T/pagesize"
EOF
cat > "$D/scripts/build-native-kext.py" <<'EOF'
import os, sys
d = 'out/x12377/native-kexts/' + sys.argv[1]; os.makedirs(d, exist_ok=True)
open(d + '/objects.json', 'w').write('[]\n'); print('kext', sys.argv[1])
EOF
stub sudo <<'EOF'
a=(); for x in "$@"; do case $x in /lib/firmware/*) x=$VM$x;; esac; a[${#a[@]}]=$x; done
exec "${a[@]}"
EOF
kexts=$(cd "$P/kexts" && ls */*.json | sed 's|/.*||' | sort | tr '\n' ' ')
built() { (cd "$D/out/x12377/native-kexts" 2>/dev/null && ls */objects.json | sed 's|/.*||' | sort | tr '\n' ' '); }
F=$VM/lib/firmware/xnu

/bin/bash "$P/scripts/vm-xnu-rebuild.sh" > "$T/out" 2>&1; s=$?
check 'a host without /lib/firmware/xnu: the script ends well' [ $s = 0 ]
check '... with the kernel installed as /lib/firmware/xnu/kernel.macho' cmp -s "$D/out/k27/kernel-k27.macho" "$F/kernel.macho"
check "without Apple's kernelcache: xnulinux's kexts are built all the same ($kexts)" [ "$(built)" = "$kexts" ]
check '... against build/netinc, which is set up' [ -L "$P/build/netinc/IOKit/network" ]
check '... and no collection of Apple kexts is linked or installed' not test -e "$F/kc.bin" -o -e "$D/out/k27/natives.txt"
check '... nor the NFS kexts that go with them' not grep -q 'nfs kexts: built' "$T/out"
check '... the kernel gets its slots from the layout numbers, with no kernelcache to check them against' \
  eval "grep -qx 'slots from the layout numbers' '$D/k27/segaddrs.sh' && ! grep -q 'checked against' '$T/out'"
check '... the first link is without the stale slots, the second at the computed ones, and there are only two' \
  [ "$(cat "$D/k27/builds")" = "$(printf 'built with: \nbuilt with: slots from the layout numbers')" ]
check '... and the kernel installed is the second one' grep -qx 'kernel linked with: slots from the layout numbers' "$F/kernel.macho"
check '... and the measured kernel is gone' not test -e "$D/out/k27/kernel-measure.macho"
[ $FAILED = 0 ] || sed 's/^/    | /' "$T/out"

# the link at the slots fails: the script stops, and installs nothing (not the measured kernel)
rm -rf "$VM/lib/firmware/xnu" "$D/k27/builds" "$D/out/k27/kernel-k27.macho"; touch "$D/k27/fail-at-slots"
/bin/bash "$P/scripts/vm-xnu-rebuild.sh" > "$T/out" 2>&1; s=$?
check 'the link at the slots fails: the script fails, after the two links' [ $s != 0 -a "$(grep -c built "$D/k27/builds")" = 2 ]
check '... and installs no kernel, nor leaves the measured one where it would be packaged' \
  not test -e "$F/kernel.macho" -o -e "$D/out/k27/kernel-k27.macho"
[ $FAILED = 0 ] || sed 's/^/    | /' "$T/out"
rm -f "$D/k27/fail-at-slots"

# kernel-slots.py writes no slots: the script stops before linking again, and installs nothing
rm -rf "$VM/lib/firmware/xnu" "$D/k27/builds" "$D/out/k27/kernel-k27.macho"
SLOTS_EMPTY=1 /bin/bash "$P/scripts/vm-xnu-rebuild.sh" > "$T/out" 2>&1; s=$?
check 'no slots written: an error that says so, after the measuring link alone' \
  eval '[ "$s" != 0 ] && grep -q "kernel-slots.py wrote no slots" "$T/out" && [ "$(grep -c built "$D/k27/builds")" = 1 ]'
check '... and no kernel installed, nor the measured one left where it would be packaged' \
  not test -e "$F/kernel.macho" -o -e "$D/out/k27/kernel-k27.macho"
[ $FAILED = 0 ] || sed 's/^/    | /' "$T/out"

# XNU_ASSERTIONS=0: the option's patch after the series; without it again, the file it changed is the tree's own
mkdir -p "$P/xnu-patches/options"; printf 'int b;\n' > "$X/bsd/b.c"
git -C "$X" add bsd/b.c && git -C "$X" -c user.name=t -c user.email=t@t commit -qm b
cat > "$P/xnu-patches/options/no-assertions.patch" <<'EOF'
--- a/bsd/b.c
+++ b/bsd/b.c
@@ -1 +1 @@
-int b;
+int b = 2;
EOF
XNU_ASSERTIONS=0 /bin/bash "$P/scripts/vm-xnu-rebuild.sh" > "$T/out" 2>&1; s=$?
check 'XNU_ASSERTIONS=0: the script ends well, the series applied and the option after it' \
  eval '[ "$s" = 0 ] && [ "$(grep "^applied " "$T/out" | tr "\n" " ")" = "applied 0001-a.patch applied no-assertions.patch " ]'
check '... both in the tree' eval 'grep -qx "int a = 1;" "$X/bsd/a.c" && grep -qx "int b = 2;" "$X/bsd/b.c"'
/bin/bash "$P/scripts/vm-xnu-rebuild.sh" > "$T/out" 2>&1; s=$?
check "without it again: only the series is applied, and the file the option changed is as the tree has it" \
  eval '[ "$s" = 0 ] && [ "$(grep -c "^applied " "$T/out")" = 1 ] && grep -qx "int b;" "$X/bsd/b.c" && grep -qx "int a = 1;" "$X/bsd/a.c"'
XNU_ASSERTIONS=yes /bin/bash "$P/scripts/vm-xnu-rebuild.sh" > "$T/out" 2>&1; s=$?
check 'XNU_ASSERTIONS with another value is an error that names it' eval '[ "$s" != 0 ] && grep -q "XNU_ASSERTIONS=yes: 0 or 1" "$T/out"'
[ $FAILED = 0 ] || sed 's/^/    | /' "$T/out"

rm -rf "$D/out/x12377" "$VM/lib/firmware/xnu"; echo kernelcache > "$D/out/kc/kc27.bin"
/bin/bash "$P/scripts/vm-xnu-rebuild.sh" > "$T/out" 2>&1; s=$?
check "with the kernelcache: the script ends well, the kexts are built" [ $s = 0 -a "$(built)" = "$kexts" ]
nfs="$HOME/w/free-kc/obj/specs/triggers.json $HOME/w/free-kc/obj/specs/nfs.json"
check '... natives.txt lists them, and the open-source NFS kexts after them, for scripts/apple-kc/package.sh' \
  [ "$(grep -v free-kc/obj/specs "$D/out/k27/natives.txt" 2>/dev/null | sed 's|.*/||; s|\.json$||' | sort | tr '\n' ' ')" = "$kexts" \
    -a "$(grep free-kc/obj/specs "$D/out/k27/natives.txt" | tr '\n' ' ')" = "$nfs " ]
check '... and the collection linked with them is installed as kc.bin' grep -qs "^collection: .*XnuDisk.json .*$nfs\$" "$F/kc.bin"
check "... which keeps Apple's kexts of scripts/apple-kc/keep.txt, but not Apple's prelinked NFS client" \
  eval 'grep -q "^keep: .*com.apple.filesystems.apfs" "$F/kc.bin" && ! grep -q "^keep: .*com.apple.filesystems.nfs" "$F/kc.bin"'
[ $FAILED = 0 ] || sed 's/^/    | /' "$T/out"
rm -f "$D/out/kc/kc27.bin" "$F/kc.bin" "$D/out/k27/kc-k27.bin" "$D/out/k27/natives.txt"
echo kernelcache > "$T/temporary-kernelcache"
KERNELCACHE_FOR_KIT="$T/temporary-kernelcache" /bin/bash "$P/scripts/vm-xnu-rebuild.sh" > "$T/out" 2>&1; s=$?
check 'kit build: the layout numbers are checked against the supplied kernelcache' \
  eval '[ "$s" = 0 ] && grep -qx "kernel slots: written, checked against $T/temporary-kernelcache" "$T/out"'
check 'kit build: writes native descriptions without linking or installing a mixed collection' \
  eval '[ -s "$D/out/k27/natives.txt" ] && [ ! -e "$F/kc.bin" ] && [ ! -e "$D/out/k27/kc-k27.bin" ]'
KERNELCACHE_FOR_KIT="$T/absent" /bin/bash "$P/scripts/vm-xnu-rebuild.sh" > "$T/out" 2>&1; s=$?
check 'kit build: a missing reference kernelcache is an error' eval '[ "$s" != 0 ] && grep -q "missing kernelcache" "$T/out"'
[ $FAILED = 0 ] || sed 's/^/    | /' "$T/out"

# a Linux with 16 KiB pages: its kernel has the patches of xnu-patches/16k on top and another link address, and no
# object of the 4 KiB kernel is kept (make does not see the address, a word of its command line, change)
addrs() { echo "$(grep -c "$1" "$D/k27/x12377/build-kernel.sh") $(tail -1 "$LINKS")"; }
mkdir -p "$P/xnu-patches/16k" "$D/out/k27/obj/DEVELOPMENT_ARM64_BCM2837"
cat > "$P/xnu-patches/16k/0001-b.patch" <<'EOF'
--- a/bsd/a.c
+++ b/bsd/a.c
@@ -1 +1 @@
-int a = 1;
+int a = 16;
EOF
echo kernelcache > "$D/out/kc/kc27.bin"
: > "$D/out/k27/obj/DEVELOPMENT_ARM64_BCM2837/of-4k.o"; echo 16384 > "$T/pagesize"
/bin/bash "$P/scripts/vm-xnu-rebuild.sh" > "$T/out" 2>&1; s=$?
check 'pages of 16 KiB: the script ends well, with the patches of xnu-patches/16k after the others' \
  eval '[ $s = 0 ] && grep -qx "int a = 16;" "$X/bsd/a.c" && [ "$(grep "^applied " "$T/out" | tail -1)" = "applied 0001-b.patch" ]'
check '... the link address 64 GiB lower in the kernel build and for its slots' [ "$(addrs $KB16)" = "1 $KB16" ]
check '... and the objects of the 4 KiB kernel gone' not test -e "$D/out/k27/obj/DEVELOPMENT_ARM64_BCM2837/of-4k.o"
[ $FAILED = 0 ] || sed 's/^/    | /' "$T/out"
mkdir -p "$D/out/k27/obj/DEVELOPMENT_ARM64_BCM2837"; : > "$D/out/k27/obj/DEVELOPMENT_ARM64_BCM2837/of-16k.o"
/bin/bash "$P/scripts/vm-xnu-rebuild.sh" > "$T/out" 2>&1; s=$?
check '... a second build of it keeps its objects' [ $s = 0 -a -e "$D/out/k27/obj/DEVELOPMENT_ARM64_BCM2837/of-16k.o" ]
rm -f "$D/out/kc/kc27.bin"
/bin/bash "$P/scripts/vm-xnu-rebuild.sh" > "$T/out" 2>&1; s=$?
check "... without Apple's kernelcache it is refused: the collection without Apple's kexts is laid out for 4 KiB pages" \
  eval '[ $s != 0 ] && grep -q "laid out for 4 KiB pages" "$T/out"'
echo kernelcache > "$D/out/kc/kc27.bin"; echo 4096 > "$T/pagesize"
/bin/bash "$P/scripts/vm-xnu-rebuild.sh" > "$T/out" 2>&1; s=$?
check 'pages of 4 KiB again: the patches of xnu-patches/16k are off, the link address is back, the 16 KiB objects gone' \
  eval '[ $s = 0 ] && grep -qx "int a = 1;" "$X/bsd/a.c" && [ "$(addrs $KB4)" = "1 $KB4" ] && [ ! -e "$D/out/k27/obj/DEVELOPMENT_ARM64_BCM2837/of-16k.o" ]'
[ $FAILED = 0 ] || sed 's/^/    | /' "$T/out"
echo 65536 > "$T/pagesize"
/bin/bash "$P/scripts/vm-xnu-rebuild.sh" > "$T/out" 2>&1; s=$?
check 'pages of 64 KiB: refused, with the size' eval '[ $s != 0 ] && grep -q "65536" "$T/out"'
finish
