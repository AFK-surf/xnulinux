# xnulinux on an Asahi Linux host (Apple Silicon), in a KVM guest

What was set on one machine: a MacBook Pro (14-inch, M1 Pro, 16 GB) with Fedora Asahi Remix 44, Linux
`7.2.12-402.asahi.fc44.aarch64+16k`, QEMU 10.2.2 and edk2 20260812. The addresses, sizes and CPU numbers are that
machine's.

## Why a guest

Asahi's kernel has 16K pages and runs at EL2 (VHE), and `fki.ko` refused both when this began. The guest came
first; the port to 16K pages and to EL2 was made in it and on an emulated CPU ("16K pages", "Linux at EL2"), and the
hosted system then ran on the host itself ("On the host"). A KVM guest is at EL1, its kernel is a stock
4K one or the host's own 16K one, and KVM gives it pointer authentication (`pauth` with `-cpu host`; the guest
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

- The pointer: the 27.2 IOHIDFamily writes a pointer event's position as doubles, the macOS 15 WindowServer reads
  16.16 fixed-point numbers there. It took the top half of Y for the button mask and kept the pointer in the lower left
  corner whatever was sent (keys, which have no axis, worked). With `xnuinput_fixed_axes=1` XnuInput makes the tablet's
  pointer events itself and writes their axes the old way (`kexts/XnuInput/XnuInput.cpp`); it checks each event's
  layout first and stops the pointer, saying so, rather than send a guess. A scroll event is the same in both.

Boot-args beside the usual ones for this disk: `linux64_sandbox_lax=1 iomfb_set_block_debug=1 linux64_uc_pad=1
xnuinput_fixed_axes=1`.

On the host's desktop the hosted system is a window: `tools/hosted/xnu-view.py` shows xnu.ko's `fb_dump` file (in
`/dev/shm`, with `fb_dump_ms=33`) and sends the keyboard and pointer to `input_in`. On a workspace of its own, the
desktop's shortcut for switching workspaces goes between the two systems. The hosted cursor is not in that picture
(it is a layer of its own), so the window keeps the desktop's.

A tart disk is 50000000000 bytes, which is not a whole number of this Mac's 4096-byte sectors: `guest/run-vm.sh`
attaches `mac.img` through the host's page cache for that reason.

## 16K pages

The hosted kernel's tables hang under Linux's top table (`docs/m2.md`), so they have Linux's page size. For a Linux
with 16K pages the kernel is built with XNU's own 16K tables, the ones it has on a Mac (`xnu-patches/16k`,
`XNU_PAGE` in `scripts/vm-xnu-rebuild.sh`), `xnu.ko` takes the table geometry from `fki_page_shift()`, and
`fki_window_l1()` finds Linux's L1 table for either size.

Run in this machine's guest on the host's own kernel, `7.2.12-402.asahi.fc44.aarch64+16k`:
`KERNEL=/boot/vmlinuz-$(uname -r) APPEND="root=PARTUUID=... ro mem=3G nokaslr log_buf_len=128M console=ttyAMA0"`
for `guest/run-vm.sh`, with the host's `/lib/modules/$(uname -r)` copied into the guest and `nofail` on the guest's
`/boot/efi` (its vfat mount fails under this kernel, and the boot stops in emergency mode without it). The modules are
built on the host, with its compiler, against `kernel-16k-devel` of the same build unpacked in a directory
(`make -C .../usr/src/kernels/$(uname -r) M=...`), and copied in: the guest's Ubuntu has neither that compiler nor
those headers.

- The collection links as before, 64 GiB lower (`base 0xffffffe007004000`), with Apple's kexts of macOS 27.2.
- The macOS 15.6.1 disk above, `CPUS=2 RAM_MB=3072 GPU=off`: the desktop comes up as with 4K pages (the menu bar, the
  Dock, TextEdit, the same `SafariWidgetExtension` dialog), 15.9 million exceptions from user space and 369,000
  kernel faults in five minutes, no panic, and it stops cleanly.

What it took beside the tables:

- The kernel's link address is given to make by macOS-DroidVM's `k27/x12377/build-kernel.sh`, over
  `makedefs/MakeInc.def`: with the old one left there, `arm_init` read the collection's header at the 4K address, the
  first fault. `vm-xnu-rebuild.sh` sets it there, and drops the objects of the other page size, which make keeps.
- This kernel's own stacks are 32K, not 16K. Linux's vectors take a stack pointer with bit `THREAD_SHIFT` set for an
  overflow, and XNU's kernel stacks were on 32K boundaries: the first fault on one was
  `Insufficient stack space to handle exception!` and a host panic. The boundary comes from the host now
  (`fki_stack_align()`, `xnu-patches/0024`).
- An XNU user pmap's hardware root is an L0 table of the hosted layer's whatever the page size, so the user half's
  TCR stays Linux's. With XNU's own T0SZ of 17 for it every user address faulted again after `vm_fault`.
- The user address space is 47 bits, as with 4K pages: with the 39 bits of XNU's 16K configuration by itself, nano
  malloc could not reserve its zone (`nano zone abandoned due to inability to reserve vm space`).

Not run with 16K pages: `fki-ko/test` and `xnu-ko/test` (the first needs its test modules built on the host as
well), more than two CPUs, the GPU bridge, a macOS 27 disk, the collection without Apple's kexts (refused:
`scripts/free-kc` is laid out for 4K pages), and an EL0 host.

## Linux at EL2

`fki.ko` used to refuse a kernel at EL2. With VHE the EL1 registers that XNU, `xnu.ko`'s world switch and the hosted
entry to user space name are EL2's, as they are for Linux itself, and XNU makes its kernel threads at the level it
reads from `CurrentEL`. Tried in this machine's guest on QEMU's own CPU instead of KVM
(`-accel tcg,thread=multi -machine virt,gic-version=3,virtualization=on -cpu neoverse-v1,pauth-impdef=on,sve=off`),
where Linux reports `CPU: All CPU(s) started at EL2` and `VHE mode initialized successfully`:

- `fki-ko/test/iface`, `hostcall` and `chan` pass. The first had one check that took the PSTATE of a fault inside
  `fki_enter()` to be EL1's; it now takes Linux's own level.
- The macOS 15.6.1 disk above, with `CPUS=2 RAM_MB=3072 GPU=off`: `launchd` runs its boot tasks, 1.5 million
  exceptions from user space are taken, and `WindowServer` presents frames (`XnuDisplay: 24 swaps submitted, 23 shown,
  0 dropped`), without a panic. It was stopped there with the screen still black: the desktop was not waited for.
- `-cpu max` does not get that far, at any level: it has FEAT_S1PIE, Linux 7.0 turns it on, and the bootstrap block
  `xnu.ko` writes (as XNU's own tables) carries the direct permission bits, which then mean read-only
  (`Unable to handle kernel write to read-only memory at virtual address fffffff007004000`, a level 2 permission fault
  in `macho_copy`).

With the host's 16K kernel in place of Ubuntu's (`-kernel`, the same emulated CPU) the two are together: `launchd`
runs its boot tasks, 267,000 exceptions from user space, no panic.

## On the host

macOS 15.6.1 on the Mac's own Fedora, no guest: XNU in the 16K kernel at EL2, two Firestorm cores (`cpu_list=6,7`),
6816 MiB. The desktop comes up as in the guest (the menu bar, the Dock, TextEdit and Calculator), 11 million
exceptions from user space in three and a half minutes, no panic, and Fedora goes on beside it.

- Linux's timer and its IPIs are FIQs with Apple's interrupt controller. User code ran with FIQ masked and the hosted
  vectors sent one down the synchronous path: `xnu-patches/0025` unmasks it and gives it the IRQ's vector.
- The modules are built on the host against `kernel-16k-devel` (unpacked, not installed) and loaded from a directory;
  the collection is read through the kernel's firmware path (`/sys/module/firmware_class/parameters/path`), set for
  the run.
- Memory. Linux asked for 2 GiB in one piece has none on a desktop that has run for a while
  (`contiguous allocation failed`), so the hosted system's memory is left out at boot with `mem=` and given as fki's
  carve-out. This Mac's RAM is two stretches, `0x10007b44000..0x1033dbfffff` and `0x1033ddc8000..0x103d6807fff`; the
  boot loader puts Linux's kernel, initrd and device tree in the top 210 MiB of the first (the device tree 55 MiB
  below the kernel image), and the kernel's own early allocations are at the top of the second. `mem=` counts from
  the bottom, every region of the firmware's map included: `mem=6G nokaslr` ends Linux at `0x10181278000` and leaves
  `0x10182000000` up to 128 MiB below the kernel image, 6816 MiB. The device tree is then no memory of Linux's, and
  nothing but that margin keeps the carve-out off it.
- With `mem=13228M` and the second stretch (2432 MiB, `RAM_MB=2300`) the Dock came up and the menu bar never did:
  the hosted system has no swap (`Failed to open swap file 30`), and from the point where memory ran out its idle
  thread went round some 600,000 times a second without a call to the host, user space at a standstill. The same on
  the two Icestorm cores. Why idle spins there instead of sleeping is not found.

Not looked at on the host: more than two CPUs, the network (`scripts/vm-net-up.sh` was not run), `fki-ko/test`, and
`scripts/xnulinux-boot.sh`, which moves every interrupt's affinity and sets up NAT: the run was a few `insmod` lines.

### Memory without `mem=`, and the GPU

In the boots with `mem=` the Mac's own GPU driver has no render node (`asahi: UATPageTable::new_with_ttb: ttb at
0x103fff78000 is not mapped`, then its probe fails): its page tables are reserved memory at the top of RAM, which
`mem=` takes out of Linux's with everything else above the limit, and Fedora's desktop is drawn by llvmpipe.
`cma=6G@0x10180000000 nokaslr` instead leaves Linux all of its memory and makes 6 GiB of it an area for movable pages
only, which `fki.ko reserve_mb=5888` takes whole when it loads (after `drop_caches` and `compact_memory`, at the third
try: Linux has pages of its own there by then). `fki_contig_alloc` hands the reservation out from its first 32 MiB
boundary, which CMA does not align to. The GPU driver is up beside the hosted system, which has 5.7 GiB.

With that, `xnudrmd` on virglrenderer (1.3.0 built with `gpu/venus/virglrenderer-patches/0002`; Fedora's package is
without it) serves the Mac's GPU (Honeykrisp) to the hosted Venus driver, `GPU=auto`: WindowServer draws the login
window with its picture on `Virtio-GPU Venus (Apple M1 Pro (G13S C0))`. `xnudrmd` took the host's pages for 4 KiB
ones when it listed a mapping's physical ranges (fki answers one address a page of the host's): every client's first
mapping came out as 36 ranges of which 27 were not addresses, and the hosted driver's `vkCreateInstance` failed
(`Venus backend open failed (device open: OutOfMemory(Host))`, then lavapipe). 

WindowServer then ended a second after the login (and the system waited at the login window): its first pipeline of
a session blends into an extended-range attachment, which the Metal layer computes in the function over its own read
of the attachment and builds only where that read is ordered, by the pixel interlock or rasterization-order color
attachment access (`newRenderPSO failed ... Unsupported { feature: FramebufferFetch, needs: AnyOf(...)`, then Core
Animation's `Metal failed to build render pipeline`). Honeykrisp has neither, and has
`dynamicRenderingLocalRead`. `gpu/xnu-cpu-metal/patches/metal2vulkan/0009` takes such a device for one that orders
the read when `METAL2VULKAN_TILE_ORDERED_INPUTS=1`, which the plugin sets where the file
`/Library/GPUBundles/XnuCpuMetal.tile-ordered-inputs` exists. With it the login goes through and the desktop is drawn
on the GPU (17 clients of `xnudrmd`, a render process each). Whether the GPU orders the overlapping fragments of one
draw was not tested, nor how fast any of it is; the desktop picture is the plain yellow of the CPU renderer's runs.

## Open

- No macOS 27 system disk has been booted here: with the build the collection is made for, nothing past the wait for
  the root volume is tested.
- The GPU bridge is untested: the guest has no virtio-gpu device (`GPU=off`).
- `insmod xnu.ko mode=2` (a bare kernel image, not what `xnulinux-boot.sh` runs) panics in `arm_vm_init`
  (`phystokv: illegal PA`). Not looked into, and not compared with another host.
- The system disk is made on macOS (`scripts/mk-macvm-disk.sh`, with `OUT_DIR=` for a directory to carry over), and
  the Mac runs one of the two systems at a time.
