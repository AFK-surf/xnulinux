# Hosts without pointer authentication

`fki.ko` with `soft_pac=1` runs macOS on arm64 CPUs without `FEAT_PAuth`. It is experimental. Tested on one host, a
Radxa Dragon Q6A (QCS6490: Cortex-A55 and Cortex-A78, ARMv8.2, 12 GB of RAM, Linux 7.0) with macOS 27.2 and 27.3 on an
SD card. Four of its CPUs and 8400 MB are the hosted system's. ssh answers 38 seconds after the start and the Dock is
there after about two minutes; the first login takes about twenty, most of it for rendering icons.

![The desktop of macOS 27.3 on a host without pointer authentication](images/software-pac-desktop.jpg)

![Chess on the same host, drawn by the CPU](images/software-pac-chess.jpg)

![Blender 5.3 on the same host, drawn by the CPU](images/software-pac-blender.jpg)

![Music on the same host, with Apple's FairPlay driver](images/software-pac-music.jpg)

macOS itself still reports `hw.optional.arm.FEAT_PAuth: 1`.

Pointers stay unsigned everywhere, so **this mode has none of arm64e's protection** against forged pointers. Do not run
it where that protection matters.

## Setup

1. Load `fki.ko` with `soft_pac=1`.
2. Run `scripts/pac-keep.py` in the hosted macOS, or give it the mounted Preboot volume of the system disk, and add the
   `linux64_pac_keep=...` it prints to `xnu.ko`'s `bootargs`. Its addresses belong to one macOS build.

## What happens to the PAC instructions

The hints (`PACIBSP`, `AUTIBSP`, ...) execute as NOPs on such a CPU. Every other PAC instruction is undefined there:

| Code | Its PAC instructions |
|---|---|
| kernel collection | `xnu.ko` writes their plain equivalents (`BLRAA` to `BLR`, ...) before XNU starts. `PACGA` becomes `CRC32CX`: XNU's thread state hash needs a value that depends on its input, but this one can be forged. |
| the kernel's corecrypto | stays as Apple signed it, because its self-test hashes it. `fki.ko` emulates each instruction where it traps. |
| main executables | rewritten when a page is read from disk (patch 0028) |
| all other user code | the first trap in 4 KB of code rewrites that code (patch 0031): in the shared cache in place, in any other library in a copy that all its processes share, so that its file reads as before (`tests/hosted/library-file-unchanged.sh`). `PACGA` gives 0. |
| the user's libcorecrypto | traps until `cc_fips_test` has passed at boot, then as other user code. `linux64_pac_keep=` names its unslid addresses in the shared cache; without this boot-arg the code of the row above is never rewritten and traps every time. |

## What else macOS expects of its CPU

macOS is built for the M1, an ARMv8.5 CPU.

- **Instructions.** SHA3, SHA512, FCMA, FHM, FJCVTZS, FRINTTS and FLAGM are emulated in the user's code (patch 0032).
  In the kernel `xnu.ko` emulates SHA3 and SHA512 with the same code: Apple's `FairPlayIOKit` kext uses `EOR3` without
  asking the CPU, 131,072 times when it starts. Without that kext `fairplayd` exits, and Music waits for it forever.
- **16-byte loads in one piece (`FEAT_LSE2`).** `objc_msgSend` reads a cache entry, the method's name and its address, with
  one `LDP`. On a CPU without `FEAT_LSE2` the name can come with an address that is still 0, and the program jumps to 0.
  Patch 0031 rewrites the four lookup functions to look again (`tests/hosted/objc-cache-race.m`). A CPU with PAC and without
  `FEAT_LSE2` has the same race, and this rewriting does not run there. Other code that relies on such loads is not
  looked for.
- **Real-time memory.** Mappings with the real-time cache mode were device memory, on which unaligned accesses and
  `DC ZVA` fault. They are normal memory now (patch 0036). This applies to every host.

## Limitations

- The rewriting changes the shared cache's pages in the page cache, not on the disk. A program that reads the cache's file
  after its code has run can get the rewritten bytes.
- When a process crashes, XNU does not compare its code with the signature (patch 0031): rewritten code differs, and every
  crash report blamed corrupted memory. A real corruption of code is not reported either.
