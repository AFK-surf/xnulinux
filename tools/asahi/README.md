# xnulinux on an Asahi Linux host (Apple Silicon)

What was set on one machine: a MacBook Pro (14-inch, M1 Pro, 16 GB) with Fedora Asahi Remix 44, Linux
`7.2.12-402.asahi.fc44.aarch64+16k`, QEMU 10.2.2 and edk2 20260812. The addresses, sizes and CPU numbers are that
machine's.

## Running it on the host: Fedora Asahi Remix 44

How the pieces are put in place and used on that machine, with the hosted system on Fedora itself (no guest at run
time). The sections after this one are the record of how it got there. Three things need root (`sudo`): the boot
entry, the start and the stop. Nothing is installed into the system: no module in `/lib/modules`, no service, and
the default boot entry stays as it is.

### First: a hosted XNU with no Apple binary

Before a macOS disk, `host/smoke.sh` boots XNU from the collection without Apple's kexts (16K: the `kc-free-16k`
artifact of `.github/workflows/qemu-smoke.yml`) and a small HFS+ disk whose only program is a static `launchd`, which
reaches EL0, forks and halts. It needs no boot entry and no reboot. The build half runs where the compilers are (on an
image-based host, a container), the run half on the host as root:

    bash tools/asahi/host/smoke.sh build "$K" kc-free.bin ~/xnusmoke     # make, clang, lld, gdisk, hfsplus-tools
    # a kernel without hfsplus (RHEL's): HFSPLUS_SRC=<fs/hfsplus of its version> builds one for the run
    sudo bash tools/asahi/host/smoke.sh run ~/xnusmoke                   # CPUS, CPU_LIST (8,9), RAM_MB (2048)

### What it takes

- The Mac's own Fedora with the 16K kernel, and `kernel-16k-devel` of the same version (unpacked from its RPM is
  enough: `rpm2cpio kernel-16k-devel-*.rpm | cpio -idm`, which gives `usr/src/kernels/$(uname -r)`).
- A macOS system disk, `mac.img`, with the UUIDs of its volumes in `mac.conf` (`ROOT_UUID`, `BOOT_UUID`): made on
  macOS by `scripts/mk-macvm-disk.sh` and carried over. The Mac runs one of the two systems at a time, so the disk is
  made before Fedora is booted.
- The kernel collection for 16K pages, `kc.bin`, and the disk's trust cache. The collection is built where the XNU
  toolchain is, which here is the Ubuntu guest of "The guest" below (`guest/run-vm.sh`):
  `XNU_PAGE=16384 AMFI_PLATFORM=15 JOBS=3 bash scripts/vm-xnu-rebuild.sh` leaves `out/k27/kc-k27.bin`
  (`AMFI_PLATFORM` is the disk's macOS: 15 for the 15.6.1 disk). The guest attaches `mac.img` and takes most of the
  Mac's memory: it is not run while the hosted system is.

### The run's directory

Everything of a run is in one directory, `~/xnuvm/host`, beside the disk (`~/xnuvm/mac.img`, `~/xnuvm/mac.conf`;
`DISK=` for a disk elsewhere: the run's directory needs a filesystem with symbolic links and owners, exFAT has neither).
The scripts of `host/` are linked into it, and find the rest by where they are:

    mkdir -p ~/xnuvm/host/fw/xnu
    ln -s "$PWD"/tools/asahi/host/*.sh ~/xnuvm/host/
    K=~/xnuvm/k16/usr/src/kernels/$(uname -r)                     # kernel-16k-devel, unpacked
    make -C "$K" M="$PWD/fki-ko" modules
    make -C "$K" M="$PWD/xnu-ko" KBUILD_EXTRA_SYMBOLS="$PWD/fki-ko/Module.symvers" modules
    cp fki-ko/fki.ko xnu-ko/xnu.ko ~/xnuvm/host/
    cp kc-k27.bin ~/xnuvm/host/fw/xnu/kc.bin                      # from the guest
    cp trustcache.bin ~/xnuvm/host/fw/xnu/trustcache-mac.bin      # the disk's

| in `~/xnuvm/host` | |
|---|---|
| `fki.ko`, `xnu.ko` | built for the running kernel (`run.sh` refuses another's) |
| `fw/xnu/kc.bin`, `fw/xnu/trustcache-mac.bin` | read through the kernel's firmware path, which `run.sh` sets and `stop.sh` gives back |
| `drm/xnudrmd` | the GPU bridge: where it and a render node are there, `run.sh` starts it (`GPU=auto`; `GPU=off` without) ("The Mac's GPU" below) |
| `run/` | the run's files: `input` (keys and pointer), `fb.raw` (a link to the screen in `/dev/shm`), the keystore, logs |

### Memory: one boot entry

The hosted system's memory is one piece of RAM that Linux gives up, and which piece decides whether the Mac's GPU is
there. `sudo bash ~/xnuvm/host/boot-once.sh` adds a boot entry beside the default one and makes it the next boot,
once; `boot-once.sh remove` takes it away. A reboot without it is the usual Fedora.

| the boot's command line | the hosted system gets | the Mac's GPU in Fedora |
|---|---|---|
| `cma=6G@0x10180000000 nokaslr` (the entry `boot-once.sh` makes; any size, e.g. `cma=16G@0x10180000000` on a 32 GB M2 Pro) | `RESERVE_MB`, the area less 256 MiB (5888 of 6 GiB) | works: Fedora's desktop on it, and `GPU=auto` |
| `mem=6G nokaslr` (`sudo ARGS="mem=6G nokaslr" bash boot-once.sh`) | 6816 MiB, always there | no render node: Fedora's desktop on llvmpipe, no `GPU=auto` |
| neither | 2 GiB if Linux has them in one piece | works, but a desktop that has run for a while has no such piece |

With `cma=` the area holds Linux's movable pages until `fki.ko` takes it. `run.sh` empties the page cache, compacts
and tries five times; a page that cannot be moved then leaves it short, and a smaller claim goes through
(`RESERVE_MB=4096`, what a desktop session of some hours gave here). Right after the boot the whole 5888 are free.
The addresses are this Mac's (16 GB): on another, `/proc/iomem` says where its RAM is.

### Video: which of the three

What draws the hosted system's windows is chosen by what is on its disk and by `GPU=`; what shows them on Fedora is
the same in each case (`view.sh`, below).

| | on the macOS disk | on the host | start |
|---|---|---|---|
| no Metal | nothing | nothing | `sudo bash ~/xnuvm/host/run.sh` |
| CPU rendering | `/Library/GPUBundles/XnuCpuMetal.bundle` | nothing | the same |
| the Mac's GPU | the bundle built with the Venus driver | a `cma=` boot, virglrenderer with the repository's patches, `drm/xnudrmd` | `sudo GPU=auto bash ~/xnuvm/host/run.sh` |

- **No Metal.** A disk without the bundle has no Metal device at all. Not run here: every disk had the bundle.
- **CPU rendering.** The bundle (`gpu/xnu-cpu-metal/README.md`, built on macOS; `scripts/mk-macvm-disk.sh` puts it
  on the disk when it is there) renders in each process with lavapipe, on the hosted system's CPUs. It is what the
  hosted system falls back to whenever the bridge is not there, with the GPU's bundle too.
- **The Mac's GPU.** The hosted Venus driver talks to `xnudrmd` on the host, which hands the commands to
  virglrenderer's render server on Honeykrisp ("Memory without `mem=`, and the GPU" below for what it needed).
  - virglrenderer, into a prefix of its own (Fedora's package is built without Venus's render server): the commit of its
    main branch and the Venus protocol that `tools/dgx-spark/gpu/build-virglrenderer.sh` names (`V`, `PROTO`), with every
    patch of `gpu/venus/virglrenderer-patches`. The release 1.3.0 is too old for the patches, and passes
    `VK_EXT_shader_tile_image` on to no guest (the point on Honeykrisp below). In a directory with the two unpacked, the
    protocol as `subprojects/venus-protocol-1.1.3`:

        sudo dnf install meson ninja-build libdrm-devel libepoxy-devel vulkan-headers vulkan-loader-devel python3-mako
        for p in /path/to/xnulinux/gpu/venus/virglrenderer-patches/*.patch; do patch -p1 < $p; done
        meson setup build --prefix ~/xnuvm/host/virgl/prefix --buildtype=release --wrap-mode=nodownload -Dvenus=true \
          -Drender-server-worker=process && ninja -C build install

  - `xnudrmd`, against that prefix and finding it at run time:

        mkdir -p ~/xnuvm/host/drm
        P=$HOME/xnuvm/host/virgl/prefix/lib64
        make -C gpu/xnu-drm PKG_CONFIG_PATH=$P/pkgconfig \
          LDLIBS="$(PKG_CONFIG_PATH=$P/pkgconfig pkg-config --libs virglrenderer) -Wl,-rpath,$P"
        cp gpu/xnu-drm/xnudrmd ~/xnuvm/host/drm/

  - On the disk: the bundle with `libvulkan_virtio.dylib` in it (`gpu/venus/build-darwin.sh`, then the bundle's own
    build), and nothing beside it.
  - Honeykrisp with `gpu/honeykrisp/patches` (Mesa 26.3.1), for `xnudrmd` alone. The desktop is drawn right without it;
    it is for speed. In a Fedora toolbox, `bash gpu/honeykrisp/build.sh` installs it into `~/xnuvm/host/mesa` and checks
    that the reads below compile to reads of the tile. `run.sh` points `xnudrmd` at it (`VK_DRIVER_FILES`) when it is
    there; the desktop's other Vulkan programs keep the system's. WindowServer blends in its shaders over their own
    read of the target (`[[color(n)]]`). On Fedora's Honeykrisp each such draw ends the render, which stores the target and
    loads it again: 92 times a frame while a window is dragged on an M2 Pro, 10 ms of the GPU's time where a frame at
    120 Hz has 8.3. The patch adds `VK_EXT_shader_tile_image`, with which the Metal layer reads the tile and the render
    goes on: under 6 ms.
  - Icons drawn while the rendering was wrong stay wrong after it is fixed: the Dock showed them across restarts of
    the system and of the Dock, and after the IconServices caches under `/private/var/folders` were removed. System
    Settings → Appearance → Icon & widget style, changed and changed back, draws every icon again.
  - `run.sh` starts `xnudrmd` before `xnu.ko`, on the cores the hosted system does not have, and says
    `xnudrmd: serving virglrenderer (Venus)`; its log is `run/xnudrmd.log`. In the hosted system
    `Virtio-GPU Venus (Apple M1 Pro (G13S C0))` is the device.

  Measured on one scene (a Core Animation layer tree, the same in both): 92 frames a second at most on the CPUs, 85
  on the GPU; WindowServer's share of a CPU 52% against under 0.4%. The GPU frees the two hosted CPUs more than it
  speeds the picture up. What the host pays for it was not measured.

To put a file on a running system's disk (a rebuilt bundle, say): `sudo bash ~/xnuvm/host/net.sh` gives the host
`192.168.77.1` on the hosted link, `python3 -m http.server 8099 --bind 192.168.77.1` in a directory serves it, and
in the hosted console `ifconfig en0 inet 192.168.77.2 netmask 255.255.255.0 up`, then `curl`.

### Start, look, stop

    sudo GPU=auto bash ~/xnuvm/host/run.sh       # or without GPU=auto; RESERVE_MB=4096 when the claim falls short
    ~/xnuvm/host/view.sh                         # the screen, keyboard and pointer: as the user, no root
    sudo bash ~/xnuvm/host/stop.sh               # sync in the hosted system, both modules out

`run.sh` takes `CPU_LIST` (every CPU, the fastest first; XNU's CPUs give theirs back to Linux while idle, and the
Blizzard ones are XNU's efficiency cores; `CPU_LIST=6,7` for two Firestorm cores only), `CPUS` (`CPU_LIST`'s count), `RAM_MB`, `BOOTARGS`, `FB_MS` (33: how often the
screen is written to `/dev/shm/xnu-fb.raw`) and `FB_MAX` (3840x2400: the largest mode that may be asked for). The desktop is there about a
minute after `started`. The screen is 1280x800 until another mode is asked for (`view.sh` does); with the notch, the
panel's from the start.

- **The window.** `view.sh` is `tools/hosted/xnu-view.py`: the hosted system's frames, scaled to the window, and the
  window's keys and pointer written to `run/input`. The frames come from `xnu-vt --serve run/frames`
  (`docs/display.md`), which `run.sh` starts as root: build `tools/hosted/xnu-vt` first. Full screen; F11 changes that,
  and `view.sh --window` starts it as a window. Full screen it asks macOS for the panel's resolution at twice the density
  (`native@2`); `view.sh --mode 1280x800` for another, which the window scales.
- **Beside Fedora.** Put the window on a workspace of its own (GNOME: Super+Shift+Page Down moves it). While it has
  the keyboard, GNOME's shortcuts go to the hosted system, and the Super key is its Command key; GNOME asks once
  whether the window may. Super+Alt+Left and Super+Alt+Right are not passed on: they give the shortcuts back, and
  are GNOME's own way to the next workspace, so the same keys go from Fedora to macOS and back.
- **The machine.** `run.sh` gives the hosted system this Mac's model identifier, chip and marketing name
  (`xnu.ko model= soc_name= product_name=`), which `identity.sh` takes from the device tree: `Mac14,9`, `Apple M2 Pro`
  and `MacBook Pro (14-inch, M2 Pro, 2023)` for the board `j414s`. `MODEL=`, `SOC_NAME=` and `PRODUCT_NAME=` say
  otherwise; `MODEL=VirtualMac2,1 SOC_NAME="Apple Virtual" PRODUCT_NAME=xnulinux NOTCH=0` is a virtual Mac. Only the
  names are the Mac's: the chip and board numbers Image4 reads stay those of Apple's virtual platform.
- **The notch.** Asahi's display driver leaves out the rows beside a MacBook's notch. With `appledrm.show_notch=1` on
  Linux's command line (`sudo grubby --update-kernel=ALL --args=appledrm.show_notch=1`, `--remove-args` for it back)
  the panel is shown whole (3024x1964 on a 14-inch MacBook Pro, the first line of
  `/sys/class/drm/card*-eDP-*/modes`). `identity.sh` takes that height where the device tree has a notch
  (`apple,notch-height`), and `run.sh` tells the hosted system (`xnu.ko notched_panel=`): `/product` has it as the
  number macOS knows the screen's shape by, which it is on the 14 and 16-inch MacBook Pros (1964, 2234; a MacBook
  Air's was not looked up), and XnuDisplay is the built-in display and no longer an external one. The hosted screen is
  then the panel's mode at twice the density from the boot on, and no other can be asked for (`docs/display.md`).
  Linux's desktop has the rows too then, and what it draws in the middle of them is behind the notch. `NOTCH=0` keeps
  the hosted screen a plain rectangle of any mode. On a 14-inch M2 Pro MacBook Pro macOS takes the display for the built-in one
  and makes its menu bar as high as the notch: 1512x982 points at twice the density, 32 of them the notch's
  (`NSScreen.safeAreaInsets`).
- **On a VT of its own.** `tools/hosted/xnu-vt` (`docs/display.md`) with `--output gpu` shows the hosted frames
  through Honeykrisp with no copy on the CPU, at the panel's refresh (120 Hz on an M2 Pro MacBook Pro), the pages
  imported as fki's dma-buf; `--mode native@2` gives macOS the panel's resolution at twice the density. Start it from
  the desktop (the touchpad is opened then) and switch with Fn+Ctrl+Option+F8. The output is the display subsystem's
  card, not the GPU's (`…406400000.gpu-card` has no KMS), and its number changes between boots:

      sudo xnu-vt --tty /dev/tty8 --card /dev/dri/by-path/platform-soc:display-subsystem-card --output gpu \
          --mode native@2 --input ~/xnuvm/host/run/input

  Coming back to `--output gpu`'s VT after another VT had the display (the desktop or a text console; the first
  time on the VT was always right) froze every VT, the kernel still logging: the VT switch waits for xnu-vt, and
  xnu-vt released the Vulkan display when it left and acquired it again when it came back. It now keeps the display
  and its swapchain and only drops master, and comes back from the desktop and from a text console alike.
  `--output kms` did not freeze.

- **The pointer** shown is Fedora's: the hosted cursor is a layer of its own that is not in the picture.
- **The console** is `/dev/xnu-chan0`, a root shell of the hosted system, the user's after `run.sh`:
  `printf 'sw_vers\n' >> /dev/xnu-chan0`, the answer in the kernel log (`journalctl -k -f`, lines
  `fki: darwin console:`). Never send it an end of file (Ctrl-D): the shell ends, and the console with it.
- **Without the window:** `tools/hosted/fb2png.py /dev/shm/xnu-fb.raw 1280 800 out.png` for a picture,
  `tools/hosted/xnu-input.py --file ~/xnuvm/host/run/input click 640 400 type hello` for input.
- A disk older than the collection (macOS 15 on the 27.2 collection) needs the boot arguments of "A macOS 15 disk on
  the 27.2 collection" below: `run.sh` adds them when `mac.conf`'s `MACOS` is older than 27, and leaves them out for
  a macOS 27 disk, whose frameworks a padded user-client structure (`linux64_uc_pad=1`) does not fit.

`fki.ko` brings up `xnu0`, the hosted system's link, which NetworkManager takes for a network of the host's and reports
as a failed connection. `run.sh` tells it to leave `xnu0` alone before loading `fki.ko`, until the next boot
(`/run/NetworkManager/conf.d`); for good, the same `[keyfile]` and `unmanaged-devices=interface-name:xnu0` in
`/etc/NetworkManager/conf.d/xnulinux.conf`.

Stop the hosted system before the Mac sleeps, reboots or the guest is started: nothing else ends it cleanly. A suspend
with it running froze the machine on resume, so `run.sh` blocks sleep (`systemd-inhibit`, the lid included) until
`xnu.ko` is unloaded.

### In a KVM guest instead

The same disk in the Ubuntu guest ("The guest" below for what it is made of): slower to reach, CPU rendering only
(the guest has no GPU device, `GPU=off`), and the way to run with 4K pages or without touching the host's boot. It
is also where the collection is built. Not while the hosted system runs on the host: both have `mac.img`.

    CPUSET=2-7 tools/asahi/guest/run-vm.sh           # as the user; MEM (10240 MiB), CPUS (6); console: ~/xnuvm/console.log
    tools/dgx-spark/guest/vm.sh 'uname -r'           # a command in the guest (ssh, admin@127.0.0.1:2222)
    tools/dgx-spark/guest/vm.sh -put FILE PATH       # a file into it; -get PATH FILE: out of it
    tools/dgx-spark/guest/vm.sh 'sudo poweroff'

In the guest, with this repository in `~/xnulinux`:

- Once: `LINUX_MEM=3G CARVE_BASE=0x100000000 CARVE_MB=6108 scripts/vm-install-fki-service.sh` and a reboot (the
  guest's Linux keeps 3 GiB, the rest is the hosted system's), then the kernel (`scripts/vm-xnu-build.sh`, 12
  minutes) and the collection: `AMFI_PLATFORM=15 scripts/vm-xnu-rebuild.sh`, which builds for the guest's own page
  size and installs `/lib/firmware/xnu/kc.bin`. The disk's `mac.conf` goes to `/var/tmp/mac.conf` and its trust
  cache to `/lib/firmware/xnu/trustcache-mac.bin`.
- Start and stop (the disk is the guest's `/dev/disk/by-id/virtio-macimg`):

      sudo DISK=/dev/disk/by-id/virtio-macimg CPUS=4 RAM_MB=4096 GPU=off \
        BOOTARGS="amfi_get_out_of_my_way=1 lp-sip0=2050 bt-transport-override=10 linux64_sandbox_lax=1 \
        iomfb_set_block_debug=1 linux64_uc_pad=1 xnuinput_fixed_axes=1" scripts/xnulinux-boot.sh
      sudo scripts/xnulinux-boot.sh stop

  `BOOTARGS` as given is for the macOS 15 disk; a disk of the collection's own macOS needs none of the last four.
- The screen is the guest's `/var/tmp/xnu-fb.raw` and input its `/var/tmp/xnu-input`, from the host:
  `vm.sh -get /var/tmp/xnu-fb.raw fb.raw`, then `tools/hosted/fb2png.py fb.raw 1280 800 out.png`, and
  `vm.sh 'python3 xnulinux/tools/hosted/xnu-input.py click 640 400'`. `xnu-view.py` reads local files: a window on
  the guest's run was not set up.
- With the host's 16K kernel instead of Ubuntu's ("16K pages" below): `KERNEL=/boot/vmlinuz-$(uname -r)` and
  `APPEND="root=PARTUUID=<the guest's root partition> ro mem=3G nokaslr console=ttyAMA0"` before `run-vm.sh`, the
  host's modules in the guest's `/lib/modules`, and the collection built with `XNU_PAGE=16384`.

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
  Sandbox kext refuses the profile macOS 15's sandbox library compiled. With `xnu-patches/0030` and the boot-arg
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
- With `xnu-patches/0031` and `linux64_uc_pad=1` the shorter structure is handed over padded with zeros. The family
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

On the host's desktop the hosted system is a window: `tools/hosted/xnu-view.py` shows the frames
`xnu-vt --serve` gives it and sends the keyboard and pointer to `input_in`. On a workspace of its own, the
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
  (`fki_stack_align()`, `xnu-patches/0028`).
- An XNU user pmap's hardware root is an L0 table of the hosted layer's whatever the page size, so the user half's
  TCR stays Linux's. With XNU's own T0SZ of 17 for it every user address faulted again after `vm_fault`.
- The user address space is 47 bits, as with 4K pages: with the 39 bits of XNU's 16K configuration by itself, nano
  malloc could not reserve its zone (`nano zone abandoned due to inability to reserve vm space`).

In QEMU (`tools/qemu-smoke`, run by `.github/workflows/qemu-smoke.yml`), with Linux at EL1 and at EL2 on 16K kernels
of 48 and of 47 bits: `fki-ko/test/iface` (enter, cpus, mem, window, fault, undef) passes, and a 16K kernel with the
collection without Apple's kexts (`scripts/free-kc`, made at the 16K kernel's link address) boots from an HFS+ disk and
runs a static `launchd` at EL0 that forks and reaps its child, on one CPU and two. `xnu-ko/test` has 16K cases.

On a second machine, a MacBook Pro with an M2 Pro (32 GB) under an Asahi kernel of an EL10 distribution
(`7.3.4-0.hs100.el10.aarch64+16k`, 16K pages, 48 bits, Linux at EL2): `fki-ko/test/iface` (enter, cpus, mem,
window, fault, undef) passes, and `host/smoke.sh` with the collection without Apple's kexts runs `launchd` at EL0 on
one CPU (Linux's CPU 8), to its fork, wait4 and halt.

On the same M2 Pro, a macOS 27.3 (`26C62`) disk from `scripts/mk-macvm-disk.sh` with the collection linked from
27.3's kernelcache, from `host/run.sh` with `DISK=` on a USB drive, `CPUS=2 CPU_LIST=8,9 RESERVE_MB=0 RAM_MB=3072` (no
`cma=` reservation: XNU's DRAM asked of Linux when `xnu.ko` loads): the desktop, rendered on the hosted CPUs, slowly.
watchdogd stops itself on a trap (`brk #1`, SIGTRAP) a few seconds in, every run, and launchd starts it to panic the
system when it exits: `run.sh` gives a macOS 27 disk `panic_on_crash_disabled=1`. Why watchdogd stops is open.

Then the same disk with a `cma=` reservation, every CPU of the M2 Pro and its GPU ("The Mac's GPU" above, with the
patched Honeykrisp), shown by `xnu-vt --output gpu --mode native@2` at 3024x1964 and 120 Hz: a large Safari window moved
evenly to and fro is at a new place in 489 of the 493 frames shown, and a frame takes the GPU under 6 ms.

Not run with 16K pages: a 47-bit 16K kernel on hardware, and an EL0 host.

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
  vectors sent one down the synchronous path: `xnu-patches/0029` unmasks it and gives it the IRQ's vector.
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

With that, `xnudrmd` on virglrenderer serves the Mac's GPU (Honeykrisp) to the hosted Venus driver, `GPU=auto`: WindowServer draws the login
window with its picture on `Virtio-GPU Venus (Apple M1 Pro (G13S C0))`. `xnudrmd` took the host's pages for 4 KiB
ones when it listed a mapping's physical ranges (fki answers one address a page of the host's): every client's first
mapping came out as 36 ranges of which 27 were not addresses, and the hosted driver's `vkCreateInstance` failed
(`Venus backend open failed (device open: OutOfMemory(Host))`, then lavapipe).

WindowServer blends in its shaders over their own read of the target, an extended-range one at its login. Honeykrisp has
neither the pixel interlock nor rasterization-order attachment access; metal2vulkan reads the target there through the
attachment feedback loop, with a barrier before each such draw, and with `gpu/honeykrisp/patches` from the tile. Icons
that an earlier stage without either had drawn broken were kept by the Dock until the icon style was changed and changed
back.

## Open

- No macOS 27 system disk has been booted here: with the build the collection is made for, nothing past the wait for
  the root volume is tested.
- The GPU bridge has run on the host only: the guest has no virtio-gpu device (`GPU=off`).
- `host/run.sh` and its neighbours are as they ran on this one Mac: the memory addresses in them are its own.
- `insmod xnu.ko mode=2` (a bare kernel image, not what `xnulinux-boot.sh` runs) panics in `arm_vm_init`
  (`phystokv: illegal PA`). Not looked into, and not compared with another host.
- The system disk is made on macOS (`scripts/mk-macvm-disk.sh`, with `OUT_DIR=` for a directory to carry over), and
  the Mac runs one of the two systems at a time.
