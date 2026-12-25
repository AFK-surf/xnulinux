# Hosting XNU on an x86_64 Linux host: where it stands

The arm64 host is the supported one (`README.md`). This page records what the x86_64 port has and what it lacks, so the
next piece of work starts from the facts. It is a status page: delete a line when the line stops being true.

## What exists

- `fki-ko/fki_x86_64.c`: FKI's x86_64 backend. No PAC; the counter is the TSC; a kernel fault in foreign code is
  resumed through a kprobe on `bad_area_nosemaphore` (`fki-ko/test/x86probe/`, run as root).
- Ring 3 user execution: `fki_x86_user_run()` (`fki-ko/fki_x86_user.S`) runs a register set in a user PML4 whose
  kernel half `fki_x86_user_pml4_sync()` copies from Linux's, under an FKI-owned IDT of 256 stubs, with STAR/LSTAR/SFMASK,
  FS base and `KERNEL_GS_BASE` swapped for the run and restored before it returns. Every stop comes back to the caller:
  `SYSCALL` (`fki_user_syscall`, rip/rflags as the syscall left them), a `#PF` with CR2, an exception with its vector
  and error code, or an external vector, which is forwarded to Linux's own `idt_table[vec]` first. The probe test covers
  a SYSCALL, a `%gs`-based `#PF` and `int3`. `LINUX64_CALL_X86_USER_PML4_SYNC` (240) and `LINUX64_CALL_X86_USER_RUN`
  (241) are the XNU side, which `xnu.ko` dispatches to FKI; `0017` is the machine layer that calls them.
- `xnu-ko/world_x86_64.S`: the world switch. XNU and Linux share one address space, one GS base and one task stack.
  `xnu-ko/test/x86world/run-vm.sh` tests it in a throwaway QEMU/KVM guest of the host's own kernel: normal return,
  an upcall that resumes, an upcall that ends the run.
- `xnu.ko` builds (objtool-clean under RETHUNK/RETPOLINE) and loads on x86_64. `mode=3` maps an x86_64 XNU kernel at its
  link address and runs its LINUX64 entry (below); the arm64 entry `enter_arm_init()` still refuses with `-EOPNOTSUPP`.
- `xnu-patches/x86_64/`: XNU's x86 LINUX64 machine layer so far, against pristine `xnu-12377.121.6` (separate from the arm64
  series, which is against DroidVM's tree). `0001` builds with upstream LLVM. `0002` is `osfmk/x86_64/linux64.c`: the
  symbols `xnu.ko` finds (`linux64_hook`, `linux64_abi_version`, ...) and the entry `linux64_x86_init`. `0003` finds XNU's
  per-CPU data without `%gs`: with `-DLINUX64=1` (the build script's flag; such a kernel cannot boot on hardware),
  `CPU_DATA()` in `osfmk/i386/cpu_data.h` is `cpu_data_ptr[RDPID & 63]` (Linux keeps its CPU number in `IA32_TSC_AUX`; XNU's
  CPU n runs on Linux CPU n). The VM test (`run-vm.sh`, below) has the entry read XNU's own accessors on the boot CPU's
  static data: cpu number, `cpu_this`, preemption levels 1 then 0, and a thread pointer set and read back.

## macOS Recovery (`scripts/x86-macos.sh`)

![Apple's browser in the hosted macOS Recovery](images/x86_64-recovery-browser.jpg)

From an `InstallAssistant.pkg` of the user's own (macOS 26; tested with 26.7.3, 25G342), after `scripts/x86-xnu-build.sh` and
`scripts/x86-kc-build.sh`:

    bash scripts/x86-macos.sh make InstallAssistant.pkg    # the disk and the kernel collection, about a minute
    bash scripts/x86-macos.sh run                          # a window with the screen; the console in the terminal, Ctrl-] ends

It runs in a throwaway QEMU/KVM guest of the host's kernel: nothing is loaded into the host's kernel, and what the system
writes is dropped at the end. It takes 9 GB of memory. The language window comes after one to two minutes.

- Seen working, on the Intel host's CPU: the language chooser, the Recovery menu, Terminal, the browser (Safari's and WebKit's own
  code; type a whole address, `https://` included), Disk Utility's window, Time Machine's restore window, `curl`; keyboard, pointer,
  DHCP and DNS by Apple's `configd` over QEMU's user-mode network. On an AMD CPU model: the Recovery
  menu and the browser with a web site.
- Not tried: "Reinstall macOS", writing to a disk, sound, Metal (WindowServer draws in software), running it on the host itself.

### The desktop

    bash scripts/x86-macos.sh desktop InstallAssistant.pkg   # after `make`; about 5 minutes, needs 22 GB free
    bash scripts/x86-macos.sh run-desktop                    # the desktop comes after two minutes the first time, later sooner

Apple's Finder, Dock, menu bar, Safari and the other applications, from the same package. macOS starts as on a Mac, with a read-only
system volume, a data volume and its own services; only the login is missing. The session is root's,
and its login keychain has an empty password: keep no real passwords in it.

![Safari and System Settings in the hosted macOS desktop](images/x86_64-desktop.jpg)

- The system volume is Recovery's files and the full system's over them, less what `scripts/x86-macos/system.py` leaves out
  (`SKIP`). Recovery's `/System/Library/BaseSystem` is not there either: with it every program takes the system for Recovery, and
  Safari ends. launchd mounts the volume for writing, and `session.sh` makes it read-only again.
- The data volume (`data.img` in the work directory's `macos/`, HFS+) starts as the system's own template and keeps its files between
  runs. Linux can mount it when the desktop does not run (`mount -t hfsplus -o loop,ro`). `scripts/x86-macos/boot.sh` mounts
  it and makes the firmlinks of `/usr/share/firmlinks`, by which `/private`, `/Library`, `/Users` and so on are folders of it. APFS
  does that by itself; for HFS+ it is a sysctl of this port (`0038`). With symbolic links there instead, `opendirectoryd` does not
  start: its sandbox allows `/private`, not `/System/Volumes/Data/private`.
- Recovery's `recoveryosd` makes the session, which `loginwindow` does on a Mac, and starts `scripts/x86-macos/session.sh`, which is in
  the place of the language chooser.
- Services for hardware that is not there, for updates and for iCloud do not start (`OFF` and `OFF_SESSION` in `system.py`, which become
  launchd's list of disabled services). `launchctl enable` brings one back.
- After the first start of a new data volume the first program takes up to a minute and a half to open.
- There is no orderly shutdown: Ctrl-] ends the VM, and the session writes its files out every 10 s, so wait that long after saving.

### What does not run

- Metal: there is no GPU driver, and the CPU draws everything (icons through OpenCL). Videos are not tried. No sound.
- The installed system does not come up to a login. Three of its x86_64 programs are encrypted (`loginwindow`,
  `SystemUIServer`, `mds`; the other 5028 are not), and only Apple's `Dont Steal Mac OS X.kext` decrypts them, on Apple's
  hardware. This port does not work around that. Recovery has no such program.

## What the loader does with an x86_64 image (checked in the VM, `mode=1`)

`macho.c` accepts an x86_64 Mach-O: its `LC_UNIXTHREAD` is an `x86_thread_state64` (184 bytes), not arm64's, and is read by
CPU type. A real `xnu-12377.121.6` x86_64 kernel (below) loads and, with `mode=3`, runs where it is linked:

- `fki_window_l1()` returns the PUD page under the top-level entry of `0xffffff8000000000` (read from CR3: `init_mm` is not
  exported). Linux leaves that range empty with 4-level paging; every address space shares the page below the top-level
  entry, so one new entry there is seen everywhere. `fki_window_set()` writes an entry and flushes every CPU's TLB.
- `run_m2b()` allocates contiguous RAM (`fki_contig_alloc()`), maps it with 2 MiB pages through one bootstrap PMD page
  installed in that slot, and copies the kernel to its link address. Nothing is rebased: the kernel is linked where it runs,
  so the PIE's relocations are not applied (slide 0) and the arm64e-only `macho_rebase()` is not called.
- XNU's own `strlen` and `crc32` then run on its own version string there (`probe_xnu_code()`), and the module unloads, in
  the VM (`xnu-ko/test/x86world/run-vm.sh <workdir> <kernel.development>`). Entering XNU takes the machine layer below:
  `enter_arm_init()` still refuses on x86_64.

Not checked: 5-level paging (`CONFIG_X86_5LEVEL` is set in the host's kernel, but its CPU runs 4-level), a host with
page-table isolation active (the VM's CPU does not need it), and the range being unused on kernels other than 6.8.0-90.
The window refuses if the slot is already in use (`-EBUSY`).

## The x86 LINUX64 machine layer: what the arm64 one does (`xnu-patches/0001`, ~12,000 lines) and x86 has to match

- Entry and boot data: `arm_init` takes a `boot_args_v2`; `osfmk/x86_64` boots from EFI boot args through `i386_init`.
- Per-CPU and per-thread pointers without Linux's GS (Linux's exception entry reads its per-CPU data through GS, so
  XNU's pointers cannot live there as TPIDR_EL1's do on arm64).
- Exceptions and faults (`sleh.c`, `locore.s`): XNU needs its own IDT, or Linux's vectors with a forwarding hook.
- Memory: XNU's kernel is mapped at its link address in Linux's address space (above). Still to do: its page tables
  (`pmap`) and physmap, which XNU builds itself from the boot data it is given, and the rest of its DRAM beyond the
  bootstrap window.
- Time, console, SMP start (`LINUX64_CALL_CPU_START`), copyin/out, context switch, TLB, commpage, thread state.
- The host contract is `xnu-patches/include/linux64_abi.h` (`LINUX64_CALL_*`); its arm64-only calls (the EL0 host's maps
  and address spaces, user PAC) have no x86 counterpart.

## Building XNU for x86_64 on an x86_64 Linux host (`scripts/x86-xnu-build.sh [workdir]`)

Pristine `xnu-12377.121.6`, XNU's own `make` with host LLVM 21 and the cctools-port linker (`ld64` supports x86_64), then
`xnu-patches/x86_64`. No Apple clang. The script does these, each of which stood in the way once:

- DroidVM's cross-tools (`scripts/setup-env.py toolchain`, minus its Darling block as `scripts/vm-xnu-build.sh` does) and
  its Linux-host hunks for XNU's makefiles (`GUNYAH_LINUX`: tools by path instead of `/usr/bin/xcrun`, `sw_vers`,
  `sysctl`), extracted from its patch series at build time, with a tool-selection `.mk` for the macOS SDK and x86_64.
- Stand-ins for Apple clang's `__builtin_xnu_type_signature/summary/types_compatible` (patch `0001`): every type is data and
  every pointer compatible. This loses typed-allocation isolation, not function. Also `__cxa_atexit` and the two
  `__llvm_profile_*_buffer_internal` symbols, which Apple's `libclang_rt.cc_kext` has.
- In the SDK copy: AvailabilityVersions' `availability.pl`, libplatform's and libdispatch's headers, and
  `libfirehose_kernel.a` built for x86_64; the KDK's CoreEntitlements, TrustCache and CodeSignature headers (disk image
  and extraction script pinned by SHA-256 in DroidVM's lock); DroidVM's pre-generated `iig` outputs (Apple's `iig` is not public).
- The macOS 26.1 SDK and the KDK are Apple's, fetched from third-party mirrors by DroidVM's lock file. Nothing from them
  is in this repository.

The kernel is `kernel.development`: x86_64 Mach-O `EXECUTE`, PIE, `__TEXT` at `0xffffff8000200000`, entry `_pstart` (a
32-bit boot path that is not used here), `_i386_init`, 68,000 symbols. Only its LINUX64 entry has run. What `xnu.ko` boots
is the kernel collection `scripts/x86-kc-build.sh [workdir]` makes from it (`<workdir>/out/kc-x86.bin`, `0014` below).

## Decisions the machine layer rests on

Settled by what the arm64 layer does (`xnu-patches/0001`: Linux's `TTBR1`, `TTBR0` and vectors stay Linux's, XNU's thread
pointer moved off `TPIDR_EL1`, the host installs XNU's kernel entries into Linux's top-level table), so x86 does the same:

- XNU's kernel threads run on Linux's CR3, GDT, IDT and `%gs`; its user threads run in their own PML4 under FKI's
  trampoline (`0017`), still with Linux's GDT selectors. Faults in XNU code reach XNU through FKI's fault hook. XNU's x86 code must
  stop using `%gs` for per-CPU data and stop loading its own CR3, GDT and IDT. The C side is done (patch `0003`: every
  `CPU_DATA()` access). The compiled kernel was checked, not only the source: `llvm-objdump -d` for `%gs:`, `swapgs` and
  `wrgsbase`/`rdgsbase` finds 29 functions, all assembly. A leftover `%gs:` access does not fault under Linux's `%gs`:
  it reads and writes Linux's per-CPU area at XNU's field offsets, so these must not be reached: the trap and interrupt
  paths (`idt64.s`: `ks_dispatch*`, `ret_to_user`, `hndl_*`, `return_from_trap`, `idt64_*`, `trap_from_kernel`,
  `ast_from_interrupt_user`), `rip_cacheline_read*`, and the sleep/EFI paths (`acpi_sleep_cpu`,
  `acpi_wake_prot_entry`). `0006` and `0012` took the lock fast paths and the context switch off `%gs` (they find the
  CPU's data with `RDPID`), and `0017` never returns through `idt64.s`: FKI's stubs catch user traps and
  `linux64_fault_tramp` handles faults in XNU's code, so the trap paths stay unreachable. `0004` is the tripwire for the C side: under
  `LINUX64` every helper in `proc_reg.h` that writes machine state Linux owns (CR0/3/4, GDT, IDT, TR, LDT, `swapgs`, the
  segment registers, every `wrmsr`) ends the run with its own name and argument instead of executing
  (`linux64: XNU reached set_cr3_raw, arg 0x...`, checked in the VM). Linux 6.8 keeps the CPU number in
  `IA32_TSC_AUX`'s low 12 bits (`VDSO_CPUNODE_*` in `asm/segment.h`), which is what `0003` reads.
- Corrected: an earlier version of this page said XNU's "physical" addresses could be offsets in the window, with no change
  to XNU's macros. That holds for the static image and boot data but not for XNU's pmap: a page-table entry XNU writes
  is read by the hardware as a real address, so for XNU's pmap to drive tables Linux's MMU walks, XNU's physical
  addresses must be real ones. The design from here: the memory map and `boot_args` give the real physical addresses of
  the region `xnu.ko` allocated; `ml_static_ptovirt`, `ID_MAP_VTOP` and `ml_static_vtop` (static image, boot data and
  `physfree` allocations) take one host-supplied offset (the region's real base, as arm64's `gPhysBase`); XNU keeps its
  own PML4 and PDPT pages in its memory (real addresses), whose entries for the kernel range are mirrored into Linux's
  shared PUD page by a host call (`fki_window_set`), since new top-level entries are not seen by existing address
  spaces but entries under the shared PUD page are. A hosted `Idle_PTs_init` builds those tables, the physmap among
  them, below the top 2 GiB (Linux's kernel text and modules) and above Linux's own ranges. Nothing of this exists yet.
- `0005`: `linux64_x86_init` takes a `struct linux64_x86_boot` (`linux64_abi.h`: image, memory and device tree, in XNU
  physical addresses, and a command line) that `xnu.ko` fills, makes XNU's own `boot_args` from it and calls
  `PE_init_platform(FALSE, ...)`, as `vstart` does. The tree is the arm64 writer's format, a root with `/chosen`;
  `SecureDTLookupEntry(NULL, "/chosen")` finds it (the VM test checks; `kSuccess` is 1). The struct is x86-only and did
  not change `LINUX64_ABI_VERSION`.
- `0006`: the lock fast paths (`hw_lock_byte_lock`/`unlock`, `preemption_underflow_panic` in `i386_lock.s`) find the CPU's
  data by `RDPID` into `%r10`, and under `LINUX64` `pal_serial_putc` and friends hand characters to the host a line at a
  time (`linux64_putc`; `PE_kputc` is `pal_serial_putc` as `PE_init_kprintf` would set it). XNU's own `kprintf`, with
  `%d`, `%s` and `%llx`, reaches Linux's log (the VM test checks the line). `LINUX64` reaches assembly files through
  `RC_NONARCH_CFLAGS` (the build script sets it); `CFLAGS_EXTRA` does not. The functions with `%gs` accesses in the binary
  are now 33.
- `xnu.ko`'s `macho_copy` zeroes the image span first: a segment's `vmsize` beyond its `filesize` is zero-fill, and the
  memory it is given is not zeroed.
- `0007`: `cpu_data_alloc(TRUE)` (the boot CPU's static data), then `pal_i386_init`, `tsc_init` and `rtclock_early_init` as
  `i386_init` runs them. A hosted `tsc_init` takes the counter's frequency from the host (`tsc_hz` in `linux64_x86_boot`,
  `fki_counter_frequency()`) where the hardware would tell XNU through CPUID leaf 0x15, MSRs or EFI data; counter and bus
  are one clock. `mach_absolute_time()` counts up from zero (the VM test checks).
- `0008`, `0009`: `kernel_startup_bootstrap` returns, then `timer_call_init`, `cpu_init` and
  `kernel_startup_initialize_upto(STARTUP_SUB_KPRINTF)` (XNU's own startup sets `PE_kputc` from the `debug=0x8` boot
  argument `xnu.ko` passes) and `PE_init_printf`; XNU prints its version string through its own `kprintf`. What the hosted
  CPU needed for that: no microcode-revision MSR write (`cpuid_set_info`), an unknown Intel family taken as the newest
  XNU knows (Comet Lake; XNU's table ends there), and no `IA32_DEBUGCTL` write for branch records. A `panic()` reports
  its message to the host and ends the run (`linux64_report_panic`; before this XNU's debugger trap took the host down
  with an `int3`). The boot data has an EFI-style memory map of the region.
- `0010`: XNU's own kernel page tables, under Linux's. This is the design written above, now running. `xnu.ko` gives the
  entry the image region's real base (`phys_base`; `0019` later makes XNU's memory a region of its own, which may lie
  above 4 GiB). `ID_MAP_VTOP` and `ml_static_ptovirt` use it. A hosted `Idle_PTs_init` (`linux64_idle_pts_init`) builds a PML4, a
  PDPT, four PDs and 500 page tables in the boot memory: the static range by 4K pages over the region, and a physical map
  from PDPT slot 256 in 2 MiB pages, for the GiBs the region touches. `LINUX64_CALL_KERNEL_TABLES` (the arm64 call, now
  also x86_64's) hands the PDPT to the host, which installs its entries below Linux's 510 and 511 into the PDPT Linux's
  address spaces share (`fki_window_set`, flushing only this CPU's TLB when called with interrupts off). CR3 stays
  Linux's; XNU's PML4 is never loaded. The VM test reads one word through the window and through the physical map (they
  agree, and a write through one shows in the other): the hardware is walking XNU's tables. XNU's kernel range is now
  `0xffffff8000000000`-`0xffffffbffffff000` with no basement below it (`vm_param.h`), PCID is off and `pmap_cpu_init` reads
  CR4 instead of writing it. `i386_vm_init` and `pmap_bootstrap` run to the end.
- `0011`: the hosted entry goes on into `machine_startup` and XNU's own `kernel_bootstrap`, which now runs through the
  startup phases (zones, kalloc, VM, IPC, the scheduler, ATM and BANK) and CPU identification. What this took, each found
  by the tripwire or a panic: the early random generator is seeded once before the page tables are built and the host
  gives `/chosen` a `random-seed` from Linux's generator; the kext basement is off (`kext_alloc.c`), as are the double map
  and every table XNU would load: `cpu_desc_init`, `cpu_desc_load` and `cpu_syscall_init` do nothing and `cpu_data_realloc`
  leaves the TSS and GS base alone (Linux's stay loaded); a new GiB in XNU's kernel PDPT (`pmap_expand_pdpt`) is
  handed to the host again with the same `KERNEL_TABLES` call (this closes one of the limits below); TLB flushes are CR3
  reloads or CR4.PGE toggles done by `linux64_flush_tlb` with the same values, since `set_cr3_raw` and `set_cr4` are
  forbidden; `PE_get_primary_kc_format` says `KCFormatStatic` for a lone kernel (a kernel collection, `0014`, is
  `KCFormatFileset` as on a Mac); `max_cpus_from_firmware` is 1;
  `efi_init` and `smp_init` (EFI tables and the local APIC are Linux's) are skipped. Because there is no Apple clang,
  every type summarizes as data (`0001`), so `kalloc_type` finds no typed views and builds no typed zones (guarded in
  `kalloc.c`); all of those allocations go to the data heap.
  The run stopped in `init_fpu` at `set_cr0`; `0012` answers that and goes on.
- `0012`: `kernel_bootstrap_thread` runs through every startup phase up to IOKit. The decisions in it:
  - The FPU: CR0, CR4 and XCR0 stay Linux's. `init_fpu` reads XCR0 (Linux's is 0x207, with PKRU) and takes AVX from it;
    `set_ts`/`clear_ts` do nothing, so XNU's lazy switching (TS set, `#NM` on first use) is off and the FPU is always
    available to XNU. FKI saves Linux's FPU state out of the registers when XNU runs (`fki_fpsimd_forget`), so XNU may use
    them. `fpu_switch_context` does not change XCR0. Saving and restoring XNU's own state across a thread switch is still
    `fpu_switch_context`'s, which now runs.
  - The PAT stays Linux's (`pat_init` is skipped): what XNU's PTEs ask for as write-combining is uncacheable-minus.
  - The timer: `rtc_timer_linux64` programs no hardware and only records the deadline (`setPop`); XNU polls it where it
    idles, as arm64 does with `LINUX64_CALL_IDLE`. The polling itself (`rtclock_intr` from the idle path) is not written
    yet, so no timer fires; nothing so far has waited on one.
  - `smp_init` runs (topology, cross calls) without registering local APIC vectors.
  - Thread switches: `Load_context`, `Switch_context`, `Shutdown_context` and `call_continuation` found the CPU's data
    through `%gs`, which is Linux's per-CPU base, so XNU was writing into Linux's per-CPU memory. They use
    `LOAD_CPU_DATA`/`PERCPU` now (moved to `asm.h`). `act_machine_switch_pcb` keeps only the saved-state pointer: segments,
    TSS stack, user GS base, LDT and the user address space come with user mode.
  - `ml_static_mfree` leaves pages the VM does not manage (the image and boot data lie below the one memory region) alone.
- `0013`: the rest of `kernel_bootstrap`, and a first kext wall.
  - XNU's platform expert needs no kext: as on arm64, `IOPanicPlatform::start` falls back to the generic `IOPlatformExpert`
    (and reports one CPU to `ml_set_max_cpus`, which AppleACPIPlatform does on a Mac).
  - Idle and timers: `rtc_timer_linux64` programs no hardware, so `machine_idle` becomes `linux64_idle`: it hands XNU's
    next deadline to the host (`LINUX64_CALL_IDLE`, at most 20 ms) and then runs `rtclock_intr` on a made-up kernel frame
    when the deadline has passed (`linux64_timer_poll`). Without it XNU executed `hlt` with no timer behind it.
  - Kernel page faults: the IDT is Linux's, so FKI hands a fault in XNU's text to `xnu.ko`, which leaves address, error
    code and rip in `linux64_fault_info` and moves only the pc to `linux64_fault_tramp`. That makes the return slot a trap
    entry would have, saves registers and FP state, runs `vm_fault` on the faulting thread's stack and returns to the
    faulting instruction. Nothing is written below the faulting `rsp` (that is Linux's live exception frame). User
    addresses and copyio recovery come with user mode.
  - The trust cache runtime is skipped while there is no image4/AMFI interface (as on arm64).
  - XNU ran the whole of `kernel_bootstrap` and stopped at `pthread kernel extension not loaded`: kexts were the next
    wall. `0014` answers it.
- `0014`: a kernel collection, and the kexts XNU needs to get through `kernel_bootstrap_thread`, all built from source.
  - x86 XNU has no kxld (`CONFIG_KXLD` is off), so its one kext path is the boot-time kernel collection: an `MH_FILESET`
    whose kexts' pointers are chained fixups. `scripts/kclink/kclink_x86.py` makes it: the kernel at its link addresses
    as `com.apple.kernel` (`MH_DYLIB_IN_CACHE`), the `com.apple.kpi.*` pseudo-extensions from XNU's
    `config/System.kext`, native kexts linked from x86_64 objects (`kextld.py`, which applies x86_64 relocations as ld64
    does), the prelink plist, and the fixups in pointer format 11 (`DYLD_CHAINED_PTR_X86_64_KERNEL_CACHE`) on 4K pages.
    XNU's own `i386_slide_and_rebase_image` applies them: the hosted entry calls it (`linux64_kc_init`) when its kernel
    is in a collection, as `vstart` does with the booter's collection, and panics if the chains cannot be applied.
    `pmap_lowmem_finalize` keeps the collection's header, which lies below `__HIB`. `xnu.ko` loads the collection as it
    loads a lone kernel (`image=`, `mode=3`).
  - `scripts/x86-kc-build.sh` builds it from `x86-xnu-build.sh`'s work directory (which now also installs the kernel's
    headers): xnulinux's corecrypto kext (`kexts/free/corecrypto`, Mbed TLS) and PureDarwin's pthread, compiled with
    `scripts/free-kc/kcc.py` from the x86 object tree's compile records (`KCC_TREE`, `KCC_XNU`). The corecrypto kext is
    built against xnulinux's corecrypto headers. With either set of headers, the 21 x86 kernel sources that call the
    provider compile to the same objects, and `struct cckprng_funcs` (what `prng_random.c`, which does not build with
    xnulinux's headers on x86, calls) has the same layout; so the interface's ABI is the x86 kernel's too. On x86 the kext
    takes the host's random numbers from the kernel's `linux64_random`, which the linker resolves among the kernel's
    symbols as it does `linux64_hook` on arm64. No SSE in its objects; no AES-NI.
  - Crypto: the stand-in provider `0012` registered is gone; the corecrypto kext is the one provider, as on a Mac.
    `PE_init_iokit` starts the kernel external components (corecrypto, then pthread) before `STARTUP_SUB_EARLY_BOOT`,
    which is where XNU first wants a provider (`vm_map_store_crypto_init`; `read_random` calls the PRNG's `refresh`
    unconditionally), and nothing asks for one earlier (checked: a panic in each path that would take random numbers
    without a provider never fired). A kernel without the kext (a lone `MH_EXECUTE`) panics at EARLY_BOOT saying so.
  - XNU's console output (`printf`, `IOLog`, OSKext's log) reaches the host now, not only `kprintf`: the entry selects
    the serial console as a `serial=` boot-arg would, and on x86 the console's `serial_putc` is the host's line output.
  - In the VM test (`run-vm.sh` with `kc-x86.bin`) the corecrypto kext's self tests pass, pthread starts, and XNU runs
    `bsd_init` through networking (loopback and the pseudo-interfaces attach) to the root: the collection also has
    IOStorageFamily, HFSEncodings, hfs and XnuDisk (and, since `0017`, PureDarwin's AMFI stub), and the test gives the
    guest a disk file it makes in user space (a
    GUID partition table over one HFS+ partition; nothing is attached or mounted on the host), which `xnu.ko` hands to
    XnuDisk (`disk=`). XNU is told `rd=disk0s1`: XnuDisk publishes the media, the GUID scheme the partition, and hfs mounts it
    as the root (`hfs: mounted xnulinux on device b(1, 1)`).
  - Before `0017` the run ended here: user space was not hosted, and XNU's first user thread crashed in
    `return_from_trap`, so a patch stopped it at `bsd_utaskbootstrap` with a panic that said so.
  - The ~200 `Spurious APIC interrupt (vector 0xFF)` lines Linux used to log between `ulock_initialize` and XNU's first
    idle were XNU's `int $255`: `T_PREEMPT` is vector `0xFF`, which is Linux's spurious vector. `0017`'s preemption-enable
    paths call `ast_taken_kernel` instead (`LINUX64_PREEMPT_ENABLE_TRAP`), and the test now asserts the lines are gone.
- `0017`: Ring 3 user threads, hosted. `thread_exception_return` (locore.s) drops the kernel frames to the top of the
  kernel stack and calls `linux64_user_return`, which builds a `linux64_x86_user_req` from the thread's saved state and
  its pmap's user PML4 (`pmap_create` fills the kernel half from Linux's, `fki_x86_user_pml4_sync`) and hands it to FKI's
  trampoline; the stop that comes back is dispatched as XNU's own code would dispatch it: SYSCALL to `unix_syscall64`,
  `mach_call_munger64` or `machdep_syscall64` (`i386_exception` for the unknown classes), a `#PF` or an exception to
  `user_trap`, an external vector back to the top of the loop after ASTs and XNU's timer poll. `copyio` walks the user
  pmap's own page tables through the physmap when the target is not the kernel map (`linux64_copyio_user`), because
  Linux's CR3 maps none of those addresses. The FPU state is loaded and saved around the run (`fp_load`/`fp_save`;
  CR0.TS is never set, so no `#NM` can fire at Ring 3), FS base and `cthread_self` are per-thread. `int $255`
  (`T_PREEMPT`) is Linux's vector, so preemption enabled at level 0 calls `ast_taken_kernel` directly.
  - In the VM the first user task execs a static x86_64 Mach-O at `/sbin/launchd` on the HFS+ disk: no dyld and no
    libSystem, just the test's `mini-init.py`, which opens `/dev/console`, writes a line and exits 0. It proves the path
    end to end (the line reaches Linux's log through XNU's console, and `exit` returns through `unix_syscall64`); XNU
    then panics `initproc failed to start`, which ends the run. devfs mounts now because the test disk has a `/dev`
    directory (`devfs_kernel_mount` looks the mount point up in the root). Without the AMFI stub the run died in
    `IOCurrentTaskHasEntitlement` on a NULL `amfi` as soon as user space started.
  - The disk has no real Darwin userland yet, and the hosted x86 system still has no way to reach one: that is what a
    launchd/dyld/libSystem build for x86_64 (PureDarwin's is arm64) would take.
- `0018`: the hosted clock, and the two resources `IOKitInitializeTime` waits for. Nothing publishes `IORTC` or
  `IONVRAM` (the second is x86 only), and nothing would on the host, so under `LINUX64` XNU publishes both itself before
  the waits instead of spending 30 s on each; `PEGetUTCTimeOfDay` takes UTC from the host's wall clock
  (`LINUX64_CALL_WALLCLOCK`, as the arm64 layer does) instead of the generic platform expert's 0. A boot reaches Ring 3
  in 0.8 s instead of 60.8 s. The guest's calendar value is not asserted by the test, only that the boot no longer
  stalls there.
- `0019`: XNU's memory apart from the image. `boot_args` names the image, the boot data and the memory map with 32-bit
  physical addresses, but the memory map's entries are 64-bit and the memory XNU manages need not be where its image is:
  `xnu.ko` allocates the image and boot data below 4 GiB (FKI's `fki_contig_alloc_max`, a region that must end below a
  limit) and the DRAM wherever it lands (`ram_mb`), and XNU's memory map, physical map and `copyio`'s usable-page test
  cover both. In the VM (`GUEST_MB=6144 KARGS=mem=3072M FKI_ARGS="carve_base=0x100000000 carve_mb=2048" XNU_RAM_MB=1024`,
  `run-vm.sh`) XNU boots with its memory at 4 GiB, wires pages there and runs its first user thread.
- Real userland: PureDarwin's x86_64 root. Its release target is x86_64, so `release.minimal`'s image
  (`puredarwin-minimal-<ver>-x86_64.img.zst`, hydra.lab004.dev) has a real Darwin userland: an x86_64 `/sbin/launchd`,
  `/usr/lib/dyld`, `libSystem` and a shell. `scripts/puredarwin-root.sh` reads the image's `Darwin ext4 Root` partition
  unchanged, `scripts/mk-puredarwin-disk.sh` writes that root onto a journaled HFS+ disk, and `run-vm.sh` takes the disk
  with `DISK=` (and `RUN_SECONDS=`, since a real system never returns from `insmod`; the run is judged by what the guest
  did). In the VM the kernel mounts it (`hfs: mounted PureDarwin`), starts `/sbin/launchd`, which prints
  `launchd[1] has started up`, and `launchd` spawns its daemons and `pd-console-login`, which execs `/bin/zsh`.
- What a hosted macOS userland needed of the machine state, found on the way to `launchd`: **CR4.UMIP must be clear for
  the run**. `libSystem`'s malloc finds the CPU with `sidt` (`__malloc_cpu_number` reads the IDT base), and `SIDT` at CPL 3
  raises #GP when UMIP is set, which Linux sets. `fki_x86_user_run()` clears UMIP with a raw `mov %cr4` (Linux's
  `cr4_pinned_bits` would put it back) and restores Linux's CR4 when the run stops; without it `launchd` dies at that
  instruction, as a user #GP in the log shows. Booting the guest with `clearcpuid=umip` was how this was pinned down.
- `0023` and the SIDT limit, found on the way from `launchd` to a login shell:
  - Darwin's userland reads its CPU number from the IDT limit (`_os_cpu_number()` is `sidt` masked with `0xfff`, XNU
    sets each CPU's limit to `0x1000 + cpu`). libdispatch indexes its continuation heap with it, so Linux's `0xfff` meant
    CPU 4095 and `notifyd` and `configd` died with EXC_BAD_ACCESS. `fki_x86_user_run()` gives the user-mode IDTR that
    limit (vectors stop at 255, so the hardware does not care).
  - `copyio` takes the pmap lock shared, and XNU's workloop update copies in with preemption disabled so that a fault
    fails; the spin lock's slow path panics there. With preemption off it now try-locks and returns EFAULT, which
    `kevent` retries.
  - The root is mounted read-write from the start: PureDarwin's x86 root has no `mount_hfs` or `fsck` to remount it.
  - The log names what kills a process: `linux64: [comm] pid N exits, status .. (signal), reason ns .. code ..`, and
    `linux64: exception N code .. subcode ..` with the map entries at the address and the pc.
- `0024`: the names `hw.machine`, `hw.model`, `hw.target` and `hw.product`. The generic `IOPanicPlatform` that stands in
  for a platform driver answers `x86_64` and `xnulinux` (a Mac's driver reads them from firmware tables); before, the
  sysctls failed with EINVAL and userland logged it at startup. The "Spurious APIC interrupt" lines of earlier runs do
  not appear any more since `0022` (timer interrupts); a 150 s run prints none.
- `0025`: a hang that looked like idling. After `zsh` ran its first commands, XNU's CPU went silent with interrupts masked (the
  monitor reports "made no host call for 2 s": a thread of `xnu.ko` that writes XNU's counters to the kernel log every 2 s, on a
  Linux CPU of its own; `monitor_cpu=-1` leaves it out). `QEMU_MON=<socket>` in `run-vm.sh` opens QEMU's monitor, and `info
  registers -a` on it showed the CPU spinning in `vm_tag_bt`, XNU's allocation-tag frame walk: a thread entered through the world
  switch ends in a frame whose saved pointer is its own, and the loop, bounded only by the stack, never ended. It now stops on a
  frame that does not ascend. With that the guest reaches zsh's prompt (`root@puredarwin / #`); the serial log is line-buffered, so
  the prompt shows up with the next line written.
- `0026`: console input. The serial keyboard thread polls `linux64_console_getc()` (`LINUX64_CALL_CONSOLE_READ`), which returns what
  a host process wrote to fki's `/dev/xnu-chan0`, as the arm64 layer does; `serial_keyboard_init` no longer asks for
  `SERIALMODE_INPUT`, since a hosted XNU has no UART. In the VM, `CONSOLE_INPUT='echo hi\nuname -a\n'` (and `CONSOLE_DELAY=`) in
  `run-vm.sh` types that into the console from the guest's init, and `zsh` runs the lines. `INTERACTIVE=1` makes your terminal the
  console: QEMU's serial port is a unix socket, `serial-bridge.py` (run as you) bridges it to the terminal, and Ctrl-] leaves. The
  guest copies its serial input to `/dev/xnu-chan0`. XNU's output reaches the host a line at a time, so a line that stops growing
  for one keyboard-thread tick (16 ms) is sent as it is, which is how a prompt shows. Keys typed while `zsh` is still setting up its
  prompt are lost (it flushes the tty's input), so wait for the prompt.
- `0027`: SMP. `XNU_CPUS=2 bash xnu-ko/test/x86world/run-vm.sh ...` (the guest gets one CPU more, which Linux keeps) runs XNU
  on two Linux CPUs: `sysctl hw.ncpu hw.activecpu` says 2, and 6 rounds of 8 parallel forking subshells finish.
  - Which CPUs: `xnu.ko`'s `cpus=` goes to XNU as the boot-arg `xnulinux_cpus` (the x86 boot data has no use for a device
    tree). `linux64_x86_init` sets `max_cpus_from_firmware` from it and `IOPanicPlatform::start` registers each CPU with
    `ml_processor_register` (an `IOCPU` object per CPU, `Linux64CPU`: `PE_cpu_machine_init` and the rest call it), which
    AppleACPIPlatform and its CPU driver do on a Mac. XNU CPU n is Linux CPU n; `xnu.ko` needs distinct `LINUX64_CPU_SLOT`s,
    so fewer than 16.
  - Starting: `intel_startCPU` has no INIT/SIPI and no real-mode trampoline; it asks the host (`LINUX64_CALL_CPU_START`,
    `linux64_start_cpu`). The host thread made for that CPU before XNU ran enters `linux64_cpu_entry` = `do_init_slave`
    without what is Linux's (CR0, syscall MSRs, local APIC, MTRR, microcode, LBR, PAT, machine-check banks), and
    `cpu_init` sets `cpu_running`, which `linux64_start_cpu` waits for (and lets Linux run meanwhile).
  - Signals: XNU keeps an event in the target's `cpu_signals`; `lapic_send_ipi` and `lapic_send_nmi` become the host's
    kick (`LINUX64_CALL_IPI`). The target takes them where it already looks (`linux64_ipi_take`: timer polls, idle, a user
    interrupt), and `cpu_signals` is the idle call's wake word. `cpu_signal_handler(NULL)` polls only cross calls and TLB
    flushes, so `MP_AST` and `MP_MAINTENANCE` are handled by `linux64_ipi_take` itself; left set, they made the idle call
    return at once, millions of times a second.
  - Hardware that is Linux's: `host_vmxon` and `vmx_enable` (CR4.VMXE), the topology check (`x86_validate_topology`:
    the CPUID package is not what is registered), the trampoline double map of the LDTs, and `machine_lockdown`. The last
    one matters: IOKit registers the CPUs after lockdown, and that writes `SECURITY_READ_ONLY_LATE` data (`processor_count`),
    which hardware's ACPI driver does earlier; hosted, `__DATA_CONST` stays writable.
  - `copyio` waits for a pmap lock another CPU holds (a bounded run of try-locks) before it says EFAULT.
  - Posix-spawn resource limits are ignored on x86_64: the PureDarwin launchd's attributes carry soft 32740 / hard 8
    file descriptors in every spawn (they do not follow this kernel's layout), so a process with 9 descriptors was killed
    by the fatal-port path (`task_fatal_port_no_senders`, SIGKILL), a few boots in a hundred. One CPU had hidden it
    only by timing.
  - The console line buffer in `linux64_putc` has a lock (a CPU that prints from inside a print keeps it). `cpus=1` stays the
    default.
- FP registers (`fki_x86_user_run`): an interrupt that stops Ring 3 runs Linux's handler, with its softirqs, before XNU has saved
  the thread's registers. Softirqs use the FPU when they may, and a thread could go on with what they left in its vector registers.
  (Two crashes of Apple's KeyRecoveryAssistant looked like it, a pointer zeroed through `%xmm0` that was not zero, but later
  runs without this did not repeat them: not proven.) Ring 3 now runs in a kernel FPU section of Linux's;
  `x86probe` checks it with a softirq that overwrites a register.
- `0037`: `copyin` and `copyout` when the kernel's side is pageable memory (Apple's tmpfs keeps an extended attribute of more than
  128 bytes there: Safari's downloads panicked). The copy runs under the user pmap's lock, where a page fault cannot be
  resolved: it fails through XNU's recovery table, which hosted kernel faults now use, the lock is dropped, the page is brought
  in, and the copy is tried again. A kernel fault that nothing resolves is reported with the registers and the stack's top.
- PureDarwin's `crashreporterd` (in its images of 2026.12) is killed at each start with `EXC_GUARD` flavor 6 (exception behavior
  enforcement): it asks for the corpse port with a behavior this XNU's policy refuses its kind of program.
- `UNTRAIN_RET` (AMD's return predictor, Retbleed and SRSO) runs on every way out of Ring 3, before the first `RET`; it was missing
  after a system call or fault. Not applied at Ring 3's border: `IBRS`, the branch history clear and `VERW` (MDS).
- An NMI that arrives in Ring 3 (the NMI watchdog's, on real hardware: a VM has none) ends the slice and is given to Linux from Ring 0.
  Linux's own entry would take it on the task's stack from the top, over the frames of the `insmod` that runs XNU: the run then ended in
  a general protection fault. Seen with QEMU's `nmi` command.
- The image and boot data need 128 MiB in one piece below 4 GiB (256 MiB with Apple's kexts). A machine that has run for a while, or whose
  crash kernel is there, may not have it: `xnu.ko` then says so and does not start.
- For a machine's own kernel, memory can be set aside at boot: `nokaslr memmap=256M%0x10000000-1 memmap=5888M%0x500000000-1` (where the
  firmware's map has RAM), and `fki.ko carve_base=0x10000000,0x500000000 carve_mb=256,5888`. The image goes to the first region and XNU's
  memory to the second. Checked with macOS in a VM with UEFI (its second region at 4 GiB).
- Not covered: Linux with indirect branch tracking on (`CONFIG_X86_KERNEL_IBT` and a CPU that has it): XNU has no `ENDBR`.
- `fki.ko` flushes a CPU's TLB itself (a change of CR4.PGE): Linux 7.0 exports `__flush_tlb_all()` to KVM only.
- `0036`: the lock of a physical page's list of mappings (`bit_lock`, a spin in assembly) answers TLB flushes as the other locks
  do. Without it a program that forks, remaps and allocates in several threads hung within a second
  (`tests/hosted/memory-threads.c`).
- `0038`: firmlinks for a root that is not APFS: `sysctl kern.linux64_firmlink=/private:/System/Volumes/Data/private` makes the first
  folder one with the second ("The desktop" above). A program that aborts has its call stack in the log.
- `0039`: a stackshot (`spindump`, `fs_usage`, and macOS itself when a program hangs) enters XNU's debugger with an `int3`, which is
  Linux's here and ended the run: the handler is called directly, as `xnu-patches/0001` does for arm64. The other CPUs stop by the
  same signals as for a TLB flush.
- `0035`: Apple's WindowServer draws, with a keyboard and a pointer ("macOS Recovery" above).
  - The boot framebuffer is a device named `display`, which Apple's own `IONDRVFramebuffer` (IONDRVSupport, IOGraphicsFamily)
    drives. WindowServer also wants `AppleGPUWrangler`, a kext of the system's second collection:
    `kclink_x86.py --apple-kc2 BaseSystemKernelExtensions.kc` takes kexts from it (it is linked at 0 and calls the first
    through stubs, so `keep_x86.py` moves its kexts after those of the first and rebases them).
  - Input is `XnuInput`, the arm64 port's kext, driven by Apple's IOHIDFamily. `IOBluetoothFamily` has to be kept too: the
    language list asks bluetoothd, which waits for that kext's service whether there is a radio or not.
  - The platform has a UUID (from `xnu.ko ecid=`): `gethostuuid(3)` waits for one, and with it configd, kernelmanagerd, and
    all who wait for a quiet IOKit registry, WindowServer among them.
  - A CPU that spins in the kernel (`cpu_pause()`) takes XNU's signals and gives Linux a turn. Hosted, no interrupt does that:
    a page-table entry's lock is held over a TLB flush, so the CPU spinning for it has to answer. This replaces the polls of
    `0034`, which flushed with preemption on in the read-write locks.
  - Each CPU has its own record of a kernel page fault (`linux64_fault_info`). There was one for all, so two CPUs that faulted
    at once took each other's address and resumed at each other's instruction. The trampoline also keeps the flags now.
  - The console goes on in the host's log when WindowServer takes the screen.
- `0034`: loops that wait for a lock answer TLB flushes. No interrupt reaches a hosted XNU that spins, so a CPU waiting
  for a lock whose holder waited for that CPU's flush held both up until a deadline (`copyio`, and XNU's spin and
  read-write locks, which poll only with interrupts off).
- `0033`: Apple's own kexts. `scripts/kclink/kclink_x86.py --apple-kc BootKernelExtensions.kc --keep BUNDLE_ID...` takes
  the named kexts and their dependencies from the boot collection of an installed macOS, at the addresses Apple linked
  them at, and binds them to this kernel by symbol name (`scripts/kclink/keep_x86.py`; a name this kernel does not have is
  an error). corecrypto, HFS, APFS, AppleImage4, AMFI, Sandbox, Quarantine and AppleSystemPolicy load and enforce, and
  Apple's `launchd` starts the daemons of the recovery system. For them:
  - the device tree has a model, an empty NVRAM at `/options` (announced as a service: AMFI waits for it) and
    `/efi/platform` (AppleImage4 looks there for a security chip, and finds none);
  - `IORegistryEntry::getProperty(NULL)` finds nothing: AppleImage4 asks that on Intel, and on a Mac address 0 is readable;
  - CPUID's hypervisor bit is hidden, so a system is the same on a machine and in a VM. XNU's own "virtualized" is always
    on instead: Linux schedules its CPUs, so its spin and TLB flush deadlines have to be the long ones;
  - the CPU maximum is announced after all CPUs are counted: the commpage could be written with fewer, and libdispatch
    sizes its heap by it, so daemons died on the CPUs above;
  - a user exception logs the program's frames.
- `0032`: Apple's own macOS binaries. `hw.osenvironment` no longer waits for an EFI NVRAM driver that a hosted XNU does not
  have (Apple's dyld reads it in process 1); `xnu.ko os_environment=recoveryos` says a recovery system boots, as a Mac's
  boot loader does, and XNU then allows what it allows there, the shared cache on an unsealed volume included. With it the
  `/bin/bash` of macOS 26 runs on its own dyld and shared cache, with one and two CPUs, on the Intel host and on an AMD
  model. The boot argument `linux64_trace=<start of a process name, or *>` logs those processes' system calls and what they
  return. Apple's files are not in this repository and are not fetched by it.
- `0031`: any x86-64 CPU, AMD's included. The CPU's maker is not checked, and a family XNU does not know is taken as the newest it
  does. Model-specific registers are Linux's and differ by maker: `rdmsr` under `LINUX64` reads only the segment bases and EFER; any
  other reads 0 and is named once in the log. Caches come from CPUID leaf 0x8000001D on AMD (leaf 4 on Intel), the CPU count from
  `xnulinux_cpus`, and errata workarounds stay off, being Linux's job. A CPU without RDPID (AMD before Zen 2, Intel's Core before
  Ice Lake) works too: `x86_patch_rdpid` in `xnu.ko` rewrites each per-CPU read to `lsl` of Linux's CPU-number segment before XNU
  runs, and refuses the image if one is left. KVM cannot test that (the host's CPU runs RDPID whatever CPUID says); `QEMU_ACCEL=tcg`
  does, with `QEMU_CPU=Haswell-noTSX` and `EPYC`, in about 100 s to `zsh`. Booted to `zsh` with two XNU CPUs as `QEMU_CPU=`
  `EPYC-Milan`, `EPYC` and `Opteron_G5` (each with `,vendor=AuthenticAMD`: under KVM, QEMU otherwise reports the host's maker),
  `Haswell` and `Skylake-Client` (with `KARGS=pti=on`) and the Intel host's own CPU. These are CPU models on an Intel machine. A
  real AMD one, a GitHub runner's EPYC 7763 with Linux 7.0 (`.github/workflows/x86_64.yml`), passes `x86probe`, starts the stub's
  first program (as do two emulated CPUs in the same job, `Haswell-noTSX` and `max,la57=on`), and runs PureDarwin on three XNU CPUs
  through 20 rounds of two `ls -lR` at once. macOS has not run on one.
  - 5-level paging (Zen 4 servers, recent Xeons; Linux turns it on where the CPU has it): CR3 then names a table above the PML4 XNU
    builds, so `fki_x86_64.c` keeps one per CPU, with the PML4 in its first entry and Linux's kernel half in the rest.
    `QEMU_ACCEL=tcg QEMU_CPU=max,la57=on` boots to `zsh`.
  - The Ring 3 trampoline aligns the stack it puts in `sp0` to 16 bytes, as a trap does; before, whether an exception from
    Ring 3 found its context depended on how deep the caller's stack was.
- `0030`: a desktop. Two device nodes (`bsd/dev/linux64_dev.c`): `/dev/fb0` (pwrite pixels; ioctls for the size, the text
  console's font, and `FBIO_GRAB`, which sends the kernel's text to the host's log only while a program draws) and
  `/dev/xnuinput` (read whole 8-byte Linux evdev records from xnu.ko's `input_in`, blocking unless `O_NONBLOCK`).
  They are made after devfs is mounted, not with the other device init. `xnu-ko/desktop/desktop.c` is a small window
  system on them: menu bar, dock, draggable windows, a pointer, terminals (a pty and `/bin/zsh` each), a clock window.
  `xnu-ko/desktop/mk-desktop-disk.sh` puts it in `/usr/local/bin` of a copy of the PureDarwin disk (the system has no
  `forkpty`, so it opens the pty itself). In the VM: `INPUT_CMDS='click 200 200 type "ls" key return'` (xnu-input.py
  commands, `INPUT_AT`/`INPUT_GAP` seconds) with `CONSOLE_INPUT='/usr/local/bin/desktop\n'` and `FB=1`. On a host with a
  desktop, `tools/hosted/xnu-viewer.py` shows the screen in a window (from `fb_dump`, created beforehand) and sends its
  keys and mouse to `input_in`; load xnu.ko with `fb_width fb_height fb_dump fb_dump_ms input_in`. `scripts/x86-macos.sh
  run` uses the viewer with the VM; it has not been used with a module on the host itself.
- `0029`: a screen. `xnu.ko` reserves a framebuffer (`fb_width` x `fb_height`, 32 bits per pixel) after the device tree and
  passes it in `struct linux64_x86_boot`; `linux64_x86_init` puts it in `boot_args.Video` as a text-mode display, so XNU's
  video console draws into it. With a screen the console stays the video one, and `cons_ops` makes it write the host's log
  too. The progress-bar mode (`GRAPHICS_MODE`) left userland waiting and is not used. `FB=1 bash run-vm.sh` copies the
  screen to `$W/fb.raw` about ten times a second while the VM runs and leaves the last one in `$W/screen.png`
  (`tools/hosted/fb2png.py`).
- `0028`: networking. XNU's `en0` is the `XnuEthernet` kext (the same one as arm64) over `linux64_net_send` and
  `linux64_net_recv`, which are `LINUX64_CALL_NET_SEND` and `_RECV`: frames to and from FKI's Linux netdev `xnu0`, where Linux
  routes and NATs. `scripts/x86-kc-build.sh` builds IONetworkingFamily-188 (open source) and `XnuEthernet` into the collection.
  - `en0` has to be named and attached to BSD by `IONetworkStack`, which a Mac's `configd` asks (the interface namer) with an
    entitlement nothing signs here (the log said `No Entitlement`). The kernel task needs none, so `XnuEthernet` asks the stack
    itself, from its own thread (`registerWithStack`: the stack's registration waits for the thread that starts the driver).
  - In the VM, `NET=1` gives the guest's end, `xnu0` as 192.168.77.1/24, and a TCP listener on port 8000 that says
    `hello-from-linux`. PureDarwin's root has no `ifconfig`, so `xnu-ko/test/x86world/mk-net-disk.sh` makes a copy of the
    disk with `ifcfg` (`ifcfg.c`: address and up, by ioctl) in `/usr/local/bin`. Then
    `CONSOLE_INPUT='/usr/local/bin/ifcfg en0 192.168.77.2 255.255.255.0\nping -c 3 192.168.77.1\ntoybox nc -w 5 192.168.77.1 8000\n'`
    pings (3 of 3; 200 of 200 on two XNU CPUs) and reads the greeting over TCP.
  - `NET=out` bridges `xnu0` with a network card of QEMU's (user mode, no root): macOS's own `configd` gets an address by DHCP
    and the system reaches the Internet. Not tried: xnu0's NAT on the host itself (`docs/hosted-service.md`).
- `0020`: user traps in the log, and an early-PT release that can be empty. A userland that dies leaves its pc, address
  and registers in the log (`linux64: user page fault|exception, trap .., err .., cr2 .., rip .., rsp .., rbp ..`, the
  first 64), which is the only trace a hosted system has of one. Separately, `Idle_PTs_release()` hands back nothing when
  the range it inspects was mapped with large pages from the start -- a Mac's firmware-assisted layout never does, a
  hosted boot sometimes does -- and `pmap_free_early_PT(0, 0)` then failed its first assertion, killing the boot at
  random; the release is now skipped when there is nothing to release.
- The other limits of this, as they stand with a userland running (the PDPT resync is done in `0011`, memory above 4 GiB
  in `0019`):
  - The physical map covers the GiBs the image and the DRAM touch. XNU reaches only its own memory through it; the host
    owns every device, so no later driver needs more. A new GiB in XNU's kernel PDPT is handed to the host as it is made.
  - `pv_head_table`, the lock bits and `pmap_phys_attributes` are sized by the span from page 0 up to the highest
    address, as on a Mac, and indexed by raw page number in about 60 places, some reached for device pages with no
    managed-page check, so rebasing them would turn a stray access below the base into a kernel fault. The cost is
    memory: about 33 bytes per page of the span (190 MB for DRAM at 20 GiB). With XNU's 1 GiB at 4 GiB the whole PureDarwin
    userland boots and 5477 pages are wired, so a high carve-out works; a low one costs nothing.
  - `NKPT` (500 tables, 2 MiB) is above what the static range needs and costs only that.
  - PCID is off: a user thread's CR3 is loaded by FKI's trampoline, and Linux's own PCID use is not XNU's to share.
  - There is no double map (a Meltdown mitigation, of no use under Linux's page tables) and no kext basement; kexts come
    from the kernel collection, because x86 XNU has no kxld to link one at run time wherever it would be put.
- Not yet run: `vstart` and `i386_init` themselves. They load the IDT, CR3, GDT, TSS and `%gs`, set `IA32_GS_BASE`
  (which would end Linux's per-CPU access on that CPU at once), overwrite the syscall MSRs and drive Linux's UART, so the
  hosted entry grows its own `vstart` one step at a time instead.
- Open, and this one blocks every pmap patch: XNU's kernel address space has fixed PML4 slots (`KERNEL_PML4_INDEX` 511,
  `KERNEL_KEXTS_INDEX` 510, a physmap at `kernPhysPML4Index`, the double map). With 4-level paging on Linux 6.8 the same
  slots are Linux's: `ESPFIX_PGD_ENTRY` is slot 510 (XNU's kext area), `CPU_ENTRY_AREA_PGD` 508, the direct map and
  vmalloc/vmemmap from about 273 to 235 below. A top-level entry added to an empty slot is not propagated to existing
  address spaces, as an entry under 511's shared PUD page is. So XNU's kext area, physmap and double map have to move
  into PUD slots under 511 or below the kernel, as arm64's patch 0009 (physmap below the kernel) did. 5-level paging
  puts these elsewhere and is not covered.
