#!/bin/bash
# SPDX-License-Identifier: APSL-2.0
# Build the world-switch test against the host's kernel and run it in a throwaway QEMU/KVM guest of that same kernel, so
# a bug in the switch costs nothing. Needs qemu-system-x86_64, busybox-static, gdisk and hfsprogs. Root is asked for (SUDO,
# default sudo) only where the user has no access: /dev/kvm, and the host's kernel image, which Ubuntu makes root-only
# (VMLINUZ=<a readable copy of /boot/vmlinuz-$(uname -r)> does without). Usage: bash run-vm.sh [workdir] [x86_64-kernel]   (workdir default: a fresh directory
# under $TMPDIR). The kernel is a kernel collection (kc-x86.bin, scripts/x86-kc-build.sh), which XNU boots through
# kernel_bootstrap_thread and bsd_init, to the mounted root (a GUID-partitioned HFS+ disk the script makes, XnuDisk's, the
# root XNU takes by rd=disk0s1), and from there into Ring 3: the disk's /sbin/launchd is a static x86_64 Mach-O (mini-init.py,
# there is no Darwin userland for x86 yet) that opens /dev/console, writes one line through XNU's write(2) and exits 0, so
# XNU panics "initproc failed to start" and the run ends. A lone kernel.development stops where XNU first wants the
# corecrypto kext; the image's Mach-O file type (MH_FILESET or not) says which end is checked. With either
# (docs/x86_64-port.md) the guest also loads the real
# xnu.ko, maps the kernel at its link address in the top window (mode=3), has XNU's own strlen and crc32 run there, and
# runs its x86 LINUX64 entry through the world switch: XNU's per-CPU accessors read the boot CPU's data found by CPU number
# (not %gs), then the end of the run (the abort exit).
set -euo pipefail
D=$(cd "$(dirname "$0")" && pwd)
R=$(cd "$D/../../.." && pwd)
W=${1:-$(mktemp -d)}
XK=${2:-}
K=$(uname -r)
B=/lib/modules/$K/build
# guest size and the module arguments: for a run whose DRAM comes from above 4 GiB, GUEST_MB=6144 KARGS=mem=3072M
# FKI_ARGS="carve_base=0x100000000 carve_mb=2048" XNU_RAM_MB=1024
GUEST_MB=${GUEST_MB:-2048}
KARGS=${KARGS:-}
FKI_ARGS=${FKI_ARGS:-}
XNU_RAM_MB=${XNU_RAM_MB:-64}
# NET=1: the guest gives its end of the XNU link, the Linux netdev xnu0, 192.168.77.1/24, and says hello-from-linux to whoever
# connects to port 8000 (XNU's en0 is configured from the
# console: CONSOLE_INPUT='ifcfg en0 192.168.77.2 255.255.255.0\nping -c 3 192.168.77.1\n', with ifcfg.c on the disk) and the
# run ends with that netdev's counts.
# NET=out: xnu0 is bridged with a network card of QEMU's (user mode: DHCP, DNS and a way out as the user who runs it), so the
# hosted system configures itself and reaches the Internet.
# FB=1: XNU gets a boot framebuffer (FB_W x FB_H, default 800x600), its video console draws into it, and the guest writes
# it to $W/fb.raw ten times a second (a virtio disk of the guest's); the run ends with it as $W/screen.png. While it runs,
# tools/hosted/xnu-viewer.py --fb $W/fb.raw --input $W/input.sock --screen 800x600 is its screen, keyboard and mouse.
# INPUT_CMDS, INPUT_CMDS2: keyboard and pointer input (tools/hosted/xnu-input.py's commands, e.g. INPUT_CMDS='click 100 50
# type "ls"') appended to xnu.ko's input_in INPUT_AT seconds in (default 20) and INPUT_GAP seconds later (default 6).
# QEMU_CPU: the CPU model the guest sees (default host), e.g. an AMD one on an Intel machine:
# QEMU_CPU=EPYC-Milan,vendor=AuthenticAMD (without the vendor KVM reports the host's).
# QEMU_ACCEL=tcg emulates the CPU: many times slower, but an instruction the model lacks faults, which under KVM the host's
# CPU may run all the same (RDPID).
# XNU_CPUS: how many Linux CPUs XNU runs on (xnu.ko cpus=); the guest has one more, which Linux keeps for itself
XNU_CPUS=${XNU_CPUS:-1}
QEMU_CPU=${QEMU_CPU:-host}
QEMU_ACCEL=${QEMU_ACCEL:-kvm}
AS_KVM=; [ -r /dev/kvm ] && [ -w /dev/kvm ] || AS_KVM=${SUDO:-sudo}	# what QEMU is started with
NET=${NET:-}; FB=${FB:-}; FB_W=${FB_W:-800}; FB_H=${FB_H:-600}
# QEMU_MON: a path for QEMU's monitor socket (root-owned), to read the guest CPUs' registers of a run that hangs
# (`echo "info registers -a" | sudo socat - UNIX-CONNECT:$QEMU_MON`): the hosted system masks interrupts, so nothing in the
# guest can say where it is stuck.
QEMU_MON=${QEMU_MON:-}
# CONSOLE_INPUT: text (printf escapes) typed into XNU's console CONSOLE_DELAY seconds after the guest starts it, through
# fki's /dev/xnu-chan0, as a host process would
CONSOLE_INPUT=${CONSOLE_INPUT:-}
CONSOLE_DELAY=${CONSOLE_DELAY:-8}
# INTERACTIVE=1: your terminal is the console. QEMU's serial port is a unix socket and serial-bridge.py (run as you, so the terminal
# stays yours; QEMU under sudo cannot own it: job control stops it silently) bridges it to the terminal; Ctrl-] leaves. The guest
# copies what arrives on its serial port to XNU's console. Set RUN_SECONDS high; the run ends at the timeout. There is no
# guest.log and no pass/fail check in this mode.
INTERACTIVE=${INTERACTIVE:-}
# DISK: a system disk of your own (a GPT image with an HFS+ partition, e.g. scripts/mk-puredarwin-disk.sh's) instead of
# the 48 MiB one the script makes with its stub init. What the run then does in Ring 3 is whatever that disk's /sbin/launchd
# does; the stub's checks below do not apply to it.
# DISK_KEEP=1: what the run writes to it stays (else it is dropped); DISK may then be a .vmdk that names raw files.
DISK=${DISK:-}
# A real system never returns from insmod, so a run with DISK is stopped by the timeout and judged by what it did --
# RUN_SECONDS bounds it.
RUN_SECONDS=${RUN_SECONDS:-180}
# fki.ko and the test, built in a scratch copy where the headers sit at the same relative places as in the repository:
# nothing is built in place, so a signed fki.ko or xnu.ko in the tree is never replaced
S=$W/src
rm -rf "$S"; mkdir -p "$S/xnu-ko/test/x86world" "$S/fki-ko"
git -C "$R" ls-files -z --cached --others --exclude-standard fki-ko | grep -zv '/test/' | (cd "$R" && xargs -0 cp --parents -t "$S")
make -C "$B" M="$S/fki-ko" modules >/dev/null
cp "$R/xnu-ko/world.h" "$S/xnu-ko/"
cp "$D/main.c" "$D/Makefile" "$R/xnu-ko/world_x86_64.S" "$S/xnu-ko/test/x86world/"
make -C "$B" M="$S/xnu-ko/test/x86world" KBUILD_EXTRA_SYMBOLS="$S/fki-ko/Module.symvers" modules >/dev/null
if [ -n "$XK" ]; then
	mkdir -p "$S/xnu-patches"
	git -C "$R" ls-files -z --cached --others --exclude-standard xnu-ko xnu-patches/include | grep -zv -E '/test/|\.ko$|\.o$' | (cd "$R" && xargs -0 cp --parents -t "$S")
	make -C "$B" M="$S/xnu-ko" KBUILD_EXTRA_SYMBOLS="$S/fki-ko/Module.symvers" modules >/dev/null
fi
# initramfs: busybox, the two modules, an init that loads them and powers off
I=$W/initramfs
rm -rf "$I"; mkdir -p "$I"/{bin,dev,proc,sys,mod,lib/firmware}
cp "$(command -v busybox)" "$I/bin/busybox"
for c in sh mount insmod rmmod dmesg poweroff sleep ifconfig nc brctl; do ln -s busybox "$I/bin/$c"; done
cp "$S/fki-ko/fki.ko" "$S/xnu-ko/test/x86world/x86world.ko" "$I/mod/"
COLLECTION=0; [ -z "$XK" ] || [ "$(od -An -tu4 -j12 -N4 "$XK" | tr -d ' ')" != 12 ] || COLLECTION=1
if [ -n "$XK" ]; then
	cp "$S/xnu-ko/xnu.ko" "$I/mod/"
	cp "$XK" "$I/lib/firmware/xnu86.macho"
fi
DRIVE=()	# the system disk: a virtio disk of the guest's (/dev/vda: the PCI address orders them), whose writes are dropped with the run unless DISK_KEEP
if [ $COLLECTION = 1 ] && [ -n "$DISK" ]; then
	DISK_OPTS=format=raw; [ "${DISK%.vmdk}" = "$DISK" ] || DISK_OPTS=format=vmdk
	[ -n "${DISK_KEEP:-}" ] || DISK_OPTS=$DISK_OPTS,snapshot=on
	DRIVE=(-drive "file=$DISK,$DISK_OPTS,if=none,id=sys" -device virtio-blk-pci,drive=sys,addr=0x4)
elif [ $COLLECTION = 1 ]; then
	# the system disk, in user space only (nothing is mounted or attached on the host): a GUID partition table over one
	# HFS+ partition, the file system made as a file of its own and copied into the partition's place. It is XnuDisk's disk (xnu.ko's disk=), the root XNU is told to mount.
	rm -f "$W/hfs.img" "$W/disk.img"
	truncate -s 48M "$W/hfs.img"; mkfs.hfsplus -v xnulinux "$W/hfs.img" >/dev/null
	# /sbin/launchd: a static x86_64 Mach-O that writes a line and exits. /dev must exist before bsd_init mounts devfs on it
	# (devfs_kernel_mount looks the mount point up in the root); /cores is where a coredump goes
	python3 "$D/mini-init.py" "$W/launchd"
	bash "$D/hfs-put.sh" "$W/hfs.img" "$W/launchd:/sbin/launchd" /dev/ /cores/ /tmp/
	truncate -s 50M "$W/disk.img"
	sgdisk -o -n 1:2048:0 -t 1:AF00 -c 1:xnulinux "$W/disk.img" >/dev/null
	dd if="$W/hfs.img" of="$W/disk.img" bs=512 seek=2048 conv=notrunc status=none
	DRIVE=(-drive "file=$W/disk.img,format=raw,if=none,id=sys,snapshot=on" -device virtio-blk-pci,drive=sys,addr=0x4)
fi
# the root XNU is told to mount: the disk's one partition (BSD name disk0s1) for a collection, a memory disk that is not
# there for a lone kernel
XNU_ARGS=boot_args=rd=md0; [ $COLLECTION = 0 ] || XNU_ARGS="disk=/dev/vda boot_args=${ROOT_ARG:-rd=disk0s1}"
XNU_ARGS="$XNU_ARGS input_in=/input.bin"
[ -z "$FB" ] || XNU_ARGS="$XNU_ARGS fb_width=$FB_W fb_height=$FB_H fb_dump=/fb.raw fb_dump_ms=100"
if [ -n "${INPUT_CMDS:-}${INPUT_CMDS2:-}" ]; then	# keyboard and pointer for the hosted system (xnu-input.py's commands), see INPUT_CMDS above
	for n in "" 2; do
		eval "c=\${INPUT_CMDS$n:-}"
		[ -z "$c" ] || eval "python3 -I \"$D/../../../tools/hosted/xnu-input.py\" --file \"$I/input-events$n\" --screen ${FB_W}x${FB_H} $c"
	done
fi
NIC=()
if [ "${NET:-}" = out ]; then
	NIC=(-nic user,model=virtio-net-pci,mac=52:54:00:58:4e:55)
	for m in 802/stp llc/llc bridge/bridge; do
		f=/lib/modules/$K/kernel/net/$m.ko; [ -e "$f" ] && cp "$f" "$I/mod/" || zstd -qdc "$f.zst" > "$I/mod/${m#*/}.ko"
	done
fi
XNU_ARGS="$XNU_ARGS ${XNU_MODARGS:-}"	# more xnu.ko parameters, e.g. XNU_MODARGS=monitor_cpu=-1
[ -z "$CONSOLE_INPUT" ] || printf "$CONSOLE_INPUT" > "$I/console-input"
cat > "$I/init" <<INIT
#!/bin/sh
mount -t proc none /proc; mount -t sysfs none /sys; mount -t devtmpfs none /dev
echo "== guest: \$(uname -r) =="
insmod /mod/fki.ko $FKI_ARGS && insmod /mod/x86world.ko
$([ "$NET" != out ] || echo 'for m in llc stp bridge; do insmod /mod/$m.ko; done
brctl addbr br0; brctl addif br0 xnu0; brctl addif br0 eth0; for i in xnu0 eth0 br0; do ifconfig $i 0.0.0.0 up; done')
$([ -z "$NET" ] || [ "$NET" = out ] || echo 'ifconfig xnu0 192.168.77.1 netmask 255.255.255.0 up; ( echo hello-from-linux | nc -l -p 8000 ) &')
: > /input.bin
$([ -z "${INPUT_CMDS:-}" ] || echo "( sleep ${INPUT_AT:-20}; cat /input-events >> /input.bin ) &")
$([ -z "${INPUT_CMDS2:-}" ] || echo "( sleep $((${INPUT_AT:-20} + ${INPUT_GAP:-6})); cat /input-events2 >> /input.bin ) &")
[ ! -e /dev/ttyS1 ] || [ -z "$FB" ] || { stty raw -echo < /dev/ttyS1; cat /dev/ttyS1 >> /input.bin & }
[ -z "$FB" ] || { : > /fb.raw
	for b in /sys/block/vd*; do [ "\$(cat \$b/serial)" != fb ] || FBD=/dev/\${b##*/}; done
	( while usleep 100000; do dd if=/fb.raw of=\$FBD bs=1M conv=fsync; done ) 2>/dev/null & }
[ ! -f /console-input ] || ( sleep $CONSOLE_DELAY; cat /console-input > /dev/xnu-chan0 ) &
$([ -z "$INTERACTIVE" ] || echo 'stty raw -echo < /dev/ttyS0; ( cat /dev/ttyS0 > /dev/xnu-chan0 ) &')
dmesg | grep -E 'x86world|fki:'
$([ -n "$XK" ] && echo 'insmod /mod/xnu.ko image=xnu86.macho mode=3 cpus='"$XNU_CPUS"' ram_mb='"$XNU_RAM_MB"' '"$XNU_ARGS"'; echo "xnu insmod rc=$?"'"$([ -z "$NET" ] || echo '
ifconfig xnu0 | grep -E "packets|errors"')"'
dmesg | grep -E "fki:|Darwin Kernel|linux64:"
rmmod xnu; echo "xnu rmmod rc=$?"')
echo "== guest done =="
poweroff -f
INIT
chmod +x "$I/init"
(cd "$I" && find . | cpio -o -H newc --quiet | gzip) > "$W/initramfs.gz"
rm -f "$W/vmlinuz"
if [ -r "${VMLINUZ:=/boot/vmlinuz-$K}" ]; then
	cp "$VMLINUZ" "$W/vmlinuz"
else
	${SUDO:-sudo} cat "$VMLINUZ" > "$W/vmlinuz"
fi
# stdin from /dev/null: the guest needs no input, and with -nographic on a terminal QEMU puts that terminal in raw
# mode, a write job control answers with SIGTTOU when the run is not its foreground job -- the guest then sits stopped
# without writing a line. Off the terminal, the serial log is all there is, which is all the run reads.
FBSER=()
if [ -n "$FB" ]; then
	rm -f "$W/fb.raw"; truncate -s $(((FB_W * FB_H * 4 + 16 + 511) / 512 * 512)) "$W/fb.raw"
	DRIVE+=(-drive "file=$W/fb.raw,format=raw,if=none,id=fb" -device virtio-blk-pci,drive=fb,serial=fb,addr=0x5)
	rm -f "$W/input.sock"; FBSER=(-serial "unix:$W/input.sock,server,nowait")
fi
if [ -n "$INTERACTIVE" ]; then
	rm -f "$W/ser.sock"
	MON=none; [ -z "$QEMU_MON" ] || MON=unix:$QEMU_MON,server,nowait
	[ -z "$AS_KVM" ] || $AS_KVM -v	# the credential is asked for here, in the foreground: a background sudo would wait for it unseen
	( until [ -S "$W/ser.sock" ]; do sleep 0.2; done
	  # setsid, run by sudo (not in front of it: sudo's credential is the terminal's, and a sudo with no terminal would ask
	  # again, unseen): QEMU gets no controlling terminal, so it cannot take the terminal's modes from the bridge
	  exec $AS_KVM setsid timeout "$RUN_SECONDS" qemu-system-x86_64 -accel "$QEMU_ACCEL" -cpu "$QEMU_CPU" -smp $((XNU_CPUS + 1)) -m "$GUEST_MB" -display none \
		-monitor "$MON" -no-reboot -serial unix:"$W/ser.sock" "${FBSER[@]}" "${NIC[@]}" "${DRIVE[@]}" -kernel "$W/vmlinuz" -initrd "$W/initramfs.gz" \
		-append "console=ttyS0 panic=-1 loglevel=7 $KARGS" </dev/null >/dev/null 2>&1 ) &
	QP=$!
	python3 -I "$D/serial-bridge.py" "$W/ser.sock"	# Ctrl-] and the guest's end both return
	# stop QEMU as whoever started it, by its own socket (1 = it had already ended at the timeout)
	rc=0; $AS_KVM pkill -f "qemu-system-x86_64.*$W/ser.sock" || rc=$?
	[ "$rc" -le 1 ] || { echo "run-vm.sh: could not stop QEMU (pkill status $rc)" >&2; exit 1; }
	wait "$QP" || [ $? -ge 128 ]	# killed by the signal that stopped it, or the timeout's 124
	exit 0
fi
exec 4</dev/null
if ! $AS_KVM timeout "$RUN_SECONDS" qemu-system-x86_64 -accel "$QEMU_ACCEL" -cpu "$QEMU_CPU" -smp $((XNU_CPUS + 1)) -m "$GUEST_MB" -display none -serial stdio "${FBSER[@]}" -no-reboot ${QEMU_MON:+-monitor unix:$QEMU_MON,server,nowait} \
	"${NIC[@]}" "${DRIVE[@]}" -kernel "$W/vmlinuz" -initrd "$W/initramfs.gz" -append "console=ttyS0 panic=-1 loglevel=7 $KARGS" \
	<&4 | tee "$W/guest.log"; then
	# with DISK the timeout is how the run ends: the hosted system does not return from insmod
	[ -n "$DISK" ] || exit 1
fi
if [ -n "$FB" ]; then
	truncate -s $((FB_W * FB_H * 4 + 16)) "$W/fb.raw"	# a dump ends with its tail: the disk's last sector is cut
	python3 -I "$R/tools/hosted/fb2png.py" "$W/fb.raw" "$W/screen.png"
fi
grep -q 'x86world: all ok' "$W/guest.log"
if [ -n "$DISK" ]; then
	# a system disk of its own: the kernel reaches its own userland, and that userland starts
	grep -q 'hfs: mounted .* on device' "$W/guest.log" && grep -q 'XNU enters user space (Ring 3)' "$W/guest.log" && \
		grep -q 'com.apple.launchd.*has started up' "$W/guest.log" && ! grep -q 'XNU panic' "$W/guest.log"
elif [ -n "$XK" ]; then { grep -q 'xnu insmod rc=0' "$W/guest.log" && grep -q 'XNU code ran inside Linux' "$W/guest.log" && grep -q 'linux64: XNU x86_64 entered by xnu.ko' "$W/guest.log" && grep -q 'per-CPU data without %gs: cpu number 0x0000000000000000' "$W/guest.log" && grep -q 'cpu_this is this CPU.s data 0x0000000000000001' "$W/guest.log" && grep -q 'preemption level, disabled 0x0000000000000001' "$W/guest.log" && grep -q 'preemption level, enabled again 0x0000000000000000' "$W/guest.log" && grep -q 'current_thread() after setting it 0x0000000001234000' "$W/guest.log" && grep -q 'device tree accepted: /chosen found (kSuccess = 1) 0x0000000000000001' "$W/guest.log" && grep -q "kprintf: XNU's own, 42 ok 0x1122334455667788" "$W/guest.log" && grep -q "cpu_data_alloc(TRUE) returned the boot CPU's data 0x0000000000000001" "$W/guest.log" && grep -q 'mach_absolute_time counts up (1 = yes) 0x0000000000000001' "$W/guest.log" && grep -q 'kernel_startup_bootstrap returned' "$W/guest.log" && grep -q 'XNU PDPT entries installed 0x0000000000000005' "$W/guest.log" && grep -q "the same word, through the physical map 0x0123456789abcdef" "$W/guest.log" && grep -q 'written through the physical map, read through the wi.* 0xfedcba9876543210' "$W/guest.log" && grep -q 'Kernel virtual space from 0xffffff8000000000 to 0xffffffbffffff000' "$W/guest.log" && grep -q 'linux64: i386_vm_init returned' "$W/guest.log" && grep -q 'kprintf initialized: PE_kputc is' "$W/guest.log" && grep -q 'xnu\] version = Darwin Kernel Version' "$W/guest.log"  && grep -q 'linux64: processor_bootstrap returned' "$W/guest.log" && grep -q 'Scheduler: Default of dualq' "$W/guest.log" && grep -q 'IPC_PTHREAD_PRIORITY subsystem is initialized' "$W/guest.log" && grep -q 'Reallocated master cpu data' "$W/guest.log" && grep -q 'xnu\] CPU identification:' "$W/guest.log" && grep -q 'xnu\] fpu_state: AVX' "$W/guest.log" && grep -q 'xnu\] Kernel boot args:' "$W/guest.log" && if [ "$(od -An -tu4 -j12 -N4 "$XK" | tr -d ' ')" = 12 ]; then grep -q "kernel collection's chained fixups applied" "$W/guest.log" && grep -q "corecrypto: xnulinux's (Mbed TLS), self tests passed" "$W/guest.log" && grep -q 'ulock_initialize>thread_max' "$W/guest.log" && { [ -n "$DISK" ] || grep -q 'XnuDisk: 102400 blocks of 512 bytes' "$W/guest.log"; } && grep -q 'IOMediaBSDClient: media=.* -> disk0s1' "$W/guest.log" && grep -q 'BSD root: disk0s1' "$W/guest.log" && 		grep -q 'hfs: mounted .* on device' "$W/guest.log" && grep -q 'XNU enters user space (Ring 3)' "$W/guest.log" && { [ -n "$DISK" ] || { grep -q 'linux64: ring 3 ran /sbin/launchd and made a system call' "$W/guest.log" && grep -q 'initproc failed to start' "$W/guest.log"; }; } && ! grep -q 'Spurious APIC interrupt' "$W/guest.log"; else grep -q 'a kernel of its own (MH_EXECUTE)' "$W/guest.log" && grep -q 'no crypto provider by EARLY_BOOT' "$W/guest.log"; fi && grep -q 'run ended by stage hook, r = 0x0000000000000001' "$W/guest.log" && grep -q 'xnu rmmod rc=0' "$W/guest.log"; }; fi
