# Pointer-authentication assumptions

This is a repository-wide map of the requested keyword search in tracked files; generated build outputs and this
inventory itself are excluded. Entries include build/test references as well as runtime requirements. An `arm64e`
mention does not by itself mean that the Linux host requires PAC.

| File | Line | Category | Proposed Handling |
|---|---:|---|---|
| `.github/workflows/metal-plugin.yml` | 2, 3, 49, 50, 55, 59–61, 64–70, 78 | build flag | Keep the macOS arm64/arm64e GPU bundle matrix; it is separate from the Linux host's FKI mode. |
| `AGENTS.md` | 26 | runtime check | Keep the default PAC requirement and document the paired experimental pocket-arm/no-PAC opt-in. |
| `README.md` | 109 | runtime check | Keep PAC as the default host requirement; point to the documented experimental exception. |
| `docs/free-kc.md` | 26, 39, 102 | build flag | Keep arm64e kernel/kext ABI requirements for the current XNU build; no-PAC translation is not a general ABI conversion. |
| `docs/hosted-service.md` | 36, 53, 69, 76 | runtime check | Keep the default runtime requirement and make the experimental paired-flag limits explicit. |
| `fki-ko/fki.h` | 45 | hard dependency | Keep the PAC-key state in the ABI; advertise and use it only when `FKI_CAP_PAC` is present. |
| `fki-ko/Makefile` | 10 | build flag | In the paired opt-in, define both feature macros and disable compiler branch protection for every FKI object; leave defaults unchanged. |
| `fki-ko/fki_arm64.c` | 152, 155–160, 165–170, 831, 861 | runtime check | Keep key-register accesses and the CPU check out of the paired no-PAC build; preserve the default PAC check. |
| `fki-ko/fki_arm64.c` | 188, 201, 209 | build flag | Keep key-switch entry points free of compiler-generated pointer authentication. |
| `fki-ko/test/hostcall/hctest.c` | 21 | build flag | Retain the test's `branch-protection=none` attribute so its host-call boundary is stable. |
| `fki-ko/test/iface/main.c` | 63 | build flag | Retain the test's `branch-protection=none` attribute. |
| `fki-ko/test/iface/main.c` | 134, 135, 139, 140 | runtime check | Keep the integration test conditional on advertised PAC capability before reading key registers. |
| `gpu/venus/build-darwin.sh` | 6, 16 | build flag | Keep the Darwin arm64/arm64e build targets; unrelated to the Linux FKI host check. |
| `gpu/venus/patches/0004-util-darwin-use-page-size.patch` | 8 | build flag | Retain the Darwin architecture context; this hit is not a PAC runtime dependency. |
| `gpu/xnu-cpu-metal/README.md` | 12, 28, 30, 31, 44 | build flag | Keep documentation of the arm64e GPU build products; do not treat it as FKI support for non-PAC XNU. |
| `gpu/xnu-cpu-metal/patches/mesa/0001-arm64e-gallivm-jit-pac.patch` | 4, 12, 13, 26, 27, 42, 43, 55, 56, 65, 66, 67, 78, 79, 91, 93, 94, 107, 109–111, 124, 126 | hard dependency | Keep the GPU JIT PAC workaround scoped to its arm64e macOS consumer. |
| `gpu/xnu-cpu-metal/scripts/build-bundle-universal.sh` | 15, 18, 23, 28, 85, 86, 103, 115 | build flag | Keep its universal arm64/arm64e bundle builds; no change to default FKI. |
| `gpu/xnu-cpu-metal/scripts/build-lavapipe-arm64e.sh` | 7–9, 22–29, 53 | build flag | Keep the arm64e toolchain settings for the macOS GPU stack. |
| `gpu/xnu-cpu-metal/scripts/build-llvm-arm64e.sh` | 6, 7, 15 | build flag | Keep the arm64e LLVM target for the JIT. |
| `gpu/xnu-cpu-metal/scripts/build-m2v-arm64e.sh` | 7, 8, 15, 20, 23, 24, 29, 44, 45, 59 | build flag | Keep the arm64e Rust/bridge build steps; this is not part of FKI's cross-kernel ABI. |
| `gpu/xnu-cpu-metal/scripts/build-vkloader-arm64e.sh` | 34 | build flag | Keep the macOS loader architecture selection. |
| `gpu/xnu-cpu-metal/scripts/fetch-sources.sh` | 36, 37 | build flag | Keep pinned upstream sources for the arm64e GPU builds. |
| `gpu/xnu-cpu-metal/scripts/mesa-arm64e-jit-pac.note` | 2, 4, 16 | hard dependency | Retain the JIT PAC notes with the GPU component; do not infer host PAC support from them. |
| `gpu/xnu-cpu-metal/scripts/rust-pac-rewrite.py` | 3, 49 | hard dependency | Keep the rewrite scoped to its arm64e Mach-O input; it is not the kernel-collection translator. |
| `gpu/xnu-cpu-metal/scripts/setup-deps.sh` | 7 | build flag | Keep the arm64e loader build reference. |
| `gpu/xnu-cpu-metal/src/xnu-m2v-bridge/src/lib.rs` | 49 | hard dependency | Keep the documented arm64e process boundary; it is unrelated to the FKI host CPU check. |
| `gpu/xnu-m2v-remote/into-bundle.sh` | 10 | build flag | Keep the Darwin universal-bundle architecture list. |
| `kexts/XnuEAN/XnuEAN.cpp` | 21, 192, 193 | hard dependency | Keep the `ptrauth.h` and pointer-stripping uses for this kext's current ABI; audit before claiming no-PAC XNU compatibility. |
| `linux/drivers/fki/fki.c` | 97, 102–107, 112–117 | runtime check | Preserve the minimal in-tree FKI v0 behavior; it is not the out-of-tree `fki.ko` backend and must not be used by it. |
| `linux/include/linux/fki.h` | 45 | hard dependency | Keep the v0 PAC state field consistent with its separate interface. |
| `scripts/free-kc/build.sh` | 5 | build flag | Keep the current arm64e XNU/kext build target. |
| `scripts/free-kc/kcc.py` | 3, 14, 36 | build flag | Keep arm64e compiler settings for hosted kexts; a no-PAC translation does not change their source ABI. |
| `scripts/free-kc/lib.sh` | 37 | build flag | Keep the arm64e XNU build environment selection. |
| `scripts/kclink/kextld.py` | 2, 52, 83, 84, 86, 87 | hard dependency | Keep validation of arm64e input objects; the separate `--no-pac` pass only neutralizes supported instructions. |
| `tests/kclink/mkmacho.py` | 6, 28, 29, 38, 104, 107, 331, 462, 471, 486, 491, 492 | hard dependency | Retain arm64e fixture generation and compiler checks; add no-PAC translator cases separately. |
| `tests/kclink/test_kextld_definitions.py` | 128, 133 | hard dependency | Keep the arm64e object-format expectation covered by the linker test. |
| `tests/kclink/test_kextld_relocations.py` | 7 | hard dependency | Keep the arm64e relocation test context; it does not assert host PAC availability. |
| `tests/scripts/gpu-build-scripts.test.sh` | 116, 126–128, 130, 132, 133 | build flag | Keep tests for Darwin GPU build architecture flags; they do not select FKI behavior. |
| `tests/scripts/relative-paths.test.sh` | 149, 153 | build flag | Keep arm64e compile-record test inputs. |
| `tools/dev/kcdis.py` | 15 | hard dependency | Keep the arm64e disassembly fixture context; this is a developer tool, not a runtime dependency. |
| `tools/hosted/xnu-sound/build-darwin.sh` | 9 | build flag | Keep its Darwin bundle target. |
| `xnu-ko/test/test.c` | 31 | build flag | Keep the test's local handling of the compiler target attribute. |
| `xnu-ko/test/test.c` | 1673, 1686 | hard dependency | Retain the PAC feature-register and opcode fixtures; they describe current XNU text and are distinct from host-PAC requirements. |
| `xnu-ko/xnu_main.c` | 114, 116, 815, 826, 843, 2290 | hard dependency | Preserve the existing arm64e/XNU assumptions; review all of them before extending the experimental no-PAC claim beyond FKI loading. |
| `xnu-patches/0001-linux64-machine-layer.patch` | 3818, 3828, 3842, 3852, 4128, 4838, 4842, 4867, 4912–4914, 4916, 4919, 4924, 5043, 5044, 5158, 5313, 5442, 6157–6159, 9512, 9515, 11502 | hard dependency | Audit PAC-related SCTLR, register, compiler, and exception-path assumptions before claiming full non-PAC XNU support. |
| `xnu-patches/0002-linux64-host-devices.patch` | 607, 662, 663, 665–667, 693, 694, 696, 698–701 | hard dependency | Keep the current ptrauth integration visible for a later no-PAC compatibility audit. |
| `xnu-patches/0014-linux64-el0-no-preemption-while-the-host-holds-the-registers.patch` | 13 | hard dependency | This is a comment-level `retab` mention; verify the corresponding code separately if that patch changes. |
| `xnu-patches/0021-linux64-pointer-authentication-by-any-algorithm.patch` | 4–6, 14, 17, 20–25, 32, 33, 36–38, 40, 41, 44, 45, 48 | hard dependency | Keep the PAC feature/algorithm patch explicit; do not assume the FKI flag makes this XNU patch safe on non-PAC hardware. |
| `xnu-patches/corecrypto/include/corecrypto/cc.h` | 41, 42, 44 | hard dependency | Keep the current ptrauth feature guards and annotations visible for a later XNU/corecrypto audit. |

## Raspberry Pi 5 references

These are architectural references only; no third-party source files or code were copied. Project Malum documents
native Pi 5 bring-up and notes the processor lacks pointer authentication; Pectin documents BCM2712, RP1, and
VideoCore VII platform context. Consult their linked technical documentation for later hardware work. These references
do not establish that xnulinux's existing XNU, kext, memory-layout, or device code is compatible with that hardware.

- [Project Malum README: Security](https://github.com/Cam396/ProjectMalum#security) — the Pi's lack of pointer authentication.
- [Project Pectin README: Native on your Pi](https://github.com/Cosmo/pectin#native-on-your-pi) and
  [Graphics](https://github.com/Cosmo/pectin#graphics) — BCM2712/RP1 and VideoCore VII platform context.
