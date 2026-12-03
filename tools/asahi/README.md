# xnulinux on an Asahi Linux host (Apple Silicon), in a KVM guest

What was set on one machine: a MacBook Pro (14-inch, M1 Pro, 16 GB) with Fedora Asahi Remix 44, Linux
`7.2.12-402.asahi.fc44.aarch64+16k`, QEMU 10.2.2 and edk2 20260812. The addresses, sizes and CPU numbers are that
machine's.

## Why a guest

The host itself cannot run `fki.ko`: Asahi's kernel has 16K pages, where the hosted XNU's tables are 4K ones plugged
into Linux's own (`docs/m2.md`), and it runs at EL2 (VHE), which `fki.ko` refuses. A KVM guest has neither problem: it
is at EL1, its kernel is a stock 4K one, and KVM gives it pointer authentication (`pauth` with `-cpu host`; the guest
reports `Address authentication (IMP DEF algorithm)`).

## The guest

`guest/run-vm.sh` starts it with the host's own QEMU and firmware, as the user: `/dev/kvm` and user-mode networking
need no root. It expects in `~/xnuvm`:

- `disk.img`: Ubuntu 24.04's arm64 cloud image (`noble-server-cloudimg-arm64.img`) converted to raw and grown
  (`qemu-img convert -O raw`, `qemu-img resize -f raw disk.img 80G`; 18 GB of it are used after a build of XNU).
- `seed.iso`: cloud-init's NoCloud seed (`genisoimage -volid cidata -joliet -rock user-data meta-data`) with the user
  `admin`, sudo without a password and the public half of `vmkey`. Ubuntu has a group named `admin`, and cloud-init
  does not create the user beside it (`Failed to create user admin`, then no login at all) unless the user says
  `primary_group: admin`.
- `vars.fd`: `qemu-img convert -O raw /usr/share/edk2/aarch64/vars-template-pflash.qcow2 vars.fd`.
- `vmkey`: the ssh key (`tools/dgx-spark/guest/vm.sh` runs commands in the guest with it, on 127.0.0.1:2222).

In the guest:

- `linux-generic-hwe-24.04` (here `7.0.0-44-generic`), the kernel the modules are built against in CI, and a reboot.
- `CPUSET=2-7`: the six Firestorm cores. The guest then has six CPUs of one kind.
- Memory: the Mac has 16 GB, so the guest has 10 GB (RAM from `0x40000000` to `0x2c0000000`) and not the 16 GB
  `scripts/vm-install-fki-service.sh` is written for:
  `LINUX_MEM=3G CARVE_BASE=0x100000000 CARVE_MB=6108 scripts/vm-install-fki-service.sh`, which leaves 1 GB above the
  carve-out for the firmware's regions and the kernel image. `fki.ko` then reports
  `6108 MiB at 0x100000000 for the foreign kernel's DRAM`. The largest `RAM_MB` that fits has not been tried (2048 has).
- The balloon device reports the guest's free pages to the host. Without it the guest's page cache stayed the host's
  memory: after a build of XNU the host had 0.9 GB available and 3 GB in swap.

## What ran

- `fki-ko/test/iface/run.sh`, `fki-ko/test/hostcall/run.sh`, `fki-ko/test/chan/run.sh` and `xnu-ko/test/run.sh`: all
  pass in the guest.
- `scripts/vm-xnu-build.sh`: 12.5 minutes with 6 CPUs and 8 GB.
- The kernel collection with macOS 27.2's kexts (`scripts/vm-xnu-rebuild.sh`), started by `scripts/xnulinux-boot.sh`
  with `CPUS=2 RAM_MB=2048 GPU=off TRUSTCACHE=` on a blank 1 GB disk: both CPUs online, APFS loaded, `XnuDisk`,
  `XnuDisplay` (1280x800) and `XnuEthernet` started, then XNU waits for its root volume (`Waiting on ... IOMedia`),
  idle and without a panic until `xnulinux-boot.sh stop`.

## A macOS 15 disk on the 27.2 collection

Tried with a macOS 15.6.1 (`24G90`) disk from `scripts/mk-macvm-disk.sh` and the collection linked with
`AMFI_PLATFORM=15`. It is not a build the collection is made for. It comes up to a console, not to a desktop:

- `launchd` first dies with `Library not loaded: /usr/lib/libSystem.B.dylib ... (no such file, no dyld cache)`. macOS
  15's dyld takes the OS cryptex's shared cache only from a successful ignition; a hosted boot has none, and dyld then
  opens `/System/Library/dyld` alone (dyld-1241, `DyldProcessConfig.cpp`, `CacheFinder`), which `mk-macvm-disk.sh`
  leaves out of its merge of the OS cryptex. With `Preboot/Cryptexes/OS/System/Library/dyld` copied there (14 GB: the
  arm64e, x86_64 and Rosetta caches) `launchd` runs its boot tasks and `apfs_boot_util` mounts the other volumes.
- Then `applekeystored` ends with `sandbox_init failed Invalid argument` and the kernel panics on its exit: 27.2's
  Sandbox kext refuses the profile macOS 15's sandbox library compiled. With `xnu-patches/0022` and the boot-arg
  `linux64_sandbox_lax=1` (in `BOOTARGS`) such a program runs without a profile.
- With both, `CPUS=4 RAM_MB=4096 GPU=off`: `sw_vers` in the console shell says 15.6.1, 143 processes run (`launchd`,
  `configd`, `opendirectoryd`, `securityd`, `loginwindow`), `en0` has its address from the guest's dnsmasq, and the
  system stops cleanly. `WindowServer` aborts and is started again every few seconds, and the screen stays one colour.
- With `gpu/xnu-cpu-metal`'s bundle (built on macOS 15.7.7 with Xcode 26.3 and `MACOSX_DEPLOYMENT_TARGET=15.0`, then
  unpacked into `/Library/GPUBundles` from the hosted console) `WindowServer` loads the plugin and its Vulkan
  libraries. macOS 15's Metal takes a device's limits from a table by its `featureProfile` and has none for the 0 the
  plugin answered (`failed assertion _limits.maxColorAttachments > 0 ... in -[_MTLDevice initLimits]`): on macOS 15
  the plugin now answers 10002 and puts its own limits over the table's (`xcmDev_initLimits`). `WindowServer` then
  stays up, and `Dock`, `Finder`, `SystemUIServer` and `ControlCenter` run (about 330 processes).
- No frame reaches the screen, which stays one colour. First `WindowServer` set IOMobileFramebuffer block 50 without
  end (`isSetBlockEnumAllowed: client cannot execute this enum 50 client type: 1 index: 1`, 16000 times a minute):
  27.2's family allows a type 1 client a fixed list of blocks. Its own boot-arg `iomfb_set_block_debug=1` allows them
  all. With that, CoreAnimation logs `Failed to set ICC matrix` / `ICC curve` (`0xE00002C7`, unsupported) and, 65
  times a second, `display 1 swap_end returned error e00002c2` (bad argument): the swap WindowServer submits
  (IOMobileFramebufferUserClient selector 5) is 1300 bytes in macOS 15.6.1 and 1760 in 27.2.
- With `xnu-patches/0023` and `linux64_uc_pad=1` the shorter structure is handed over padded with zeros. The family
  takes the swaps (`XnuDisplay: 2296 swaps submitted, 175 shown` after four minutes) and the desktop is on the
  screen: the menu bar, the Dock and its icons, and TextEdit and Calculator opened from the console
  (`launchctl asuser 501 /usr/bin/open -a Calculator`).

What is wrong on that desktop, as far as it was looked at: the desktop picture is a plain yellow, the ICC blocks are
refused, `SafariWidgetExtension` and some other programs end at once (a crash dialog comes up), every program runs
without its sandbox, and IOSurfaceRootUserClient's selector 27 (144 bytes where 160 are taken) answers `0xe00002c2`
padded or not. Rendering is on the CPU.

Boot-args beside the usual ones for this disk: `linux64_sandbox_lax=1 iomfb_set_block_debug=1 linux64_uc_pad=1`.

A tart disk is 50000000000 bytes, which is not a whole number of this Mac's 4096-byte sectors: `guest/run-vm.sh`
attaches `mac.img` through the host's page cache for that reason.

## Open

- No macOS 27 system disk has been booted here: with the build the collection is made for, nothing past the wait for
  the root volume is tested.
- The GPU bridge is untested: the guest has no virtio-gpu device (`GPU=off`).
- `insmod xnu.ko mode=2` (a bare kernel image, not what `xnulinux-boot.sh` runs) panics in `arm_vm_init`
  (`phystokv: illegal PA`). Not looked into, and not compared with another host.
- The system disk is made on macOS (`scripts/mk-macvm-disk.sh`, with `OUT_DIR=` for a directory to carry over), and
  the Mac runs one of the two systems at a time.
