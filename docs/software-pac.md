# Hosts without pointer authentication

`fki.ko` with `soft_pac=1` runs macOS on arm64 CPUs without `FEAT_PAuth`. It is experimental. Tested on one host, a
Radxa Dragon Q6A (QCS6490: Cortex-A55 and Cortex-A78, ARMv8.2, 12 GB of RAM, Linux 7.0): macOS 27.2 boots to its desktop
on four CPUs with the software Metal plugin. From an SD card the Dock is there about two minutes after the start; the
first login took about twenty, most of it for rendering icons.

![About This Mac on a host without pointer authentication](images/software-pac-about.jpg)

![Terminal on the same host](images/software-pac-terminal.jpg)

macOS itself still reports `hw.optional.arm.FEAT_PAuth: 1`.

Pointers stay unsigned everywhere, so **this mode has none of arm64e's protection** against forged pointers. Do not run
it where that protection matters.

## What happens to the PAC instructions

The hints (`PACIBSP`, `AUTIBSP`, ...) execute as NOPs on such a CPU. Every other PAC instruction is undefined there:

| Code | Its PAC instructions |
|---|---|
| kernel collection | `xnu.ko` writes their plain equivalents (`BLRAA` to `BLR`, ...) before XNU starts. `PACGA` becomes `CRC32CX`: XNU's thread state hash needs a value that depends on its input, but this one can be forged. |
| the kernel's corecrypto | stays as Apple signed it, because its self-test hashes it. `fki.ko` emulates each instruction where it traps. |
| main executables | rewritten when a page is read from disk (patch 0028) |
| all other user code | the first trap in 4 KB of code rewrites that code (patch 0031). `PACGA` gives 0. |
| the user's libcorecrypto | traps until `cc_fips_test` has passed at boot, then as other user code. `linux64_pac_keep=` (made by `scripts/pac-keep.py`) names its unslid addresses in the shared cache of the installed macOS build; without this boot-arg the code of the row above is never rewritten and traps every time. |

macOS is built for the M1. Its instructions that ARMv8.2 lacks (SHA3, SHA512, FCMA, FHM, FJCVTZS, FRINTTS, FLAGM) are
emulated in the user's code (patch 0032).

## Limitations

- The rewriting changes pages of the page cache, not the disk. A program that reads such a file (a copy, `codesign -v`)
  after its code has run can get the rewritten bytes. The shared cache and libraries outside of it are concerned.
- A crash report of such a process says "Text page corruption detected": the text no longer matches its signature. It
  is not the cause of the crash.
- The addresses in `linux64_pac_keep=` belong to one macOS build.
