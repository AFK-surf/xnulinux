<!-- SPDX-License-Identifier: GPL-2.0-only -->
# Hosts without pointer authentication

Experimental mode: `fki.ko` with `soft_pac=1` runs macOS on arm64 CPUs lacking `FEAT_PAuth`. Tested on a Radxa Dragon
Q6A (QCS6490: 4× Cortex-A55 + 4× Cortex-A78, ARMv8.2, Adreno 643L, 12 GB RAM, Linux 7.0) with macOS 27.2/27.3 on SD
card (4× Cortex-A78 + 8400 MB assigned to XNU). SSH answers in 21 s, Dock appears within 1 min; first login takes ~20
min (mostly icon rendering).

![The desktop of macOS 27.3 on a host without pointer authentication](images/software-pac-desktop.jpg)

![Chess on the same host, drawn by the CPU](images/software-pac-chess.jpg)

![Blender 5.3 on the same host, drawn by the CPU](images/software-pac-blender.jpg)

![Music on the same host, with Apple's FairPlay driver](images/software-pac-music.jpg)

![Native ARM64 Steam for macOS running on Adreno 643L via Venus](images/software-pac-steam.jpg)

macOS still reports `hw.optional.arm.FEAT_PAuth: 1`.

**Security warning:** pointers remain unsigned everywhere—**no arm64e pointer-forgery protection**. Do not use where
that protection matters.

## Hardware GPU acceleration (Adreno 643L via Venus / Turnip)

On hosts with a Vulkan GPU (tested on Adreno 643L + Mesa Turnip), `xnudrmd` forwards Metal via `metal2vulkan` → Darwin
Venus (`libvulkan_virtio.dylib`) → `XnuDrm.kext` → `virglrenderer` Venus → Turnip:

1. Build `virglrenderer` with `WORKER=thread bash tools/dgx-spark/gpu/build-virglrenderer.sh` so all macOS GPU contexts
   share one render server (~150 MB RSS vs multi-GB per-process workers). Turnip patches (`gpu/venus/virglrenderer-patches/`):
   - `0003-vkr-arm64-cached-host-visible.patch`: promotes WC `HOST_VISIBLE` allocations to cached
     `HOST_COHERENT | HOST_CACHED` to match `XnuDrm`'s ARM64 cacheable mappings.
   - `0004-vkr-dmabuf-host-pointer-import.patch`: bridges `VK_EXT_external_memory_host` through
     `VK_EXT_external_memory_dma_buf` for zero-copy in-place guest `IOSurface`s (`_iosurfaceInPlace = YES`).
   - `0005-vkr-turnip-perf-raster-order-and-private-mem.patch`: hides `VK_{EXT,ARM}_rasterization_order_attachment_access`
     on Turnip (avoids Adreno GRAS `single_prim_mode`/`FLUSH_PER_OVERLAP` per draw, ~2× faster) and keeps
     `DEVICE_LOCAL` on spoofed type 1 so `MTLStorageModePrivate` uses fast un-snooped WC memory (`type 0`) without
     DMA-BUF export.
2. `fki-ko/fki_hostcall.c` exports `XNU_HOSTCALL_FOREIGN` pages as Linux `dma-buf`s and pins `VM_PFNMAP` mappings via
   `dma_buf_attach()` so the `msm` shrinker cannot evict guest-mapped pages.
3. On hosts with <6 GiB Linux RAM, `xnudrmd` defaults `VKR_HEAP_MEMORY_PERCENT=25` for `metal2vulkan`'s small-heap
   allocator (~100–260 MB desktop GEM residency).

### Side-by-side 3D benchmark (Radxa Dragon Q6A, Adreno 643L)

Identical 1280×800 RGBA8+Depth32F scene (58,496 tris: torus knot, 8 spheres, procedural checkerboard, 3-point
Blinn-Phong + rim + fog; native vs hosted pixel diff: `mean=0.0000/255, max=1`, 0 pixels `> 1`):

![3D benchmark: Native Linux Vulkan vs Hosted macOS 27.3 Metal on Adreno 643L](images/adreno-3d-benchmark.png)

| Workload | Lavapipe CPU (macOS) | Adreno 643L Venus (macOS) | Native Linux Vulkan (Turnip) |
|---|---|---|---|
| 3D scene (1280×800, 58.5K tris, 6× pipelined, fast-pow) | — | **871.3 fps** (1.15 ms, 50.97 MTri/s) | **1002.8 fps** (1.00 ms, 58.66 MTri/s) |
| 3D scene (1280×800, 58.5K tris, 6× pipelined, original `pow()`) | — | **677.7–734.9 fps** (1.36–1.48 ms, 39.6–43.0 MTri/s) | — |
| 3D scene (1280×800, 58.5K tris, sync 1×) | 13.25 fps (75.5 ms, 138.7 ms CPU/frame) | **283.9 fps** (3.52 ms, 1.98 ms CPU/frame*) | **782.0 fps** (1.28 ms, 0.23 ms CPU/frame) |
| Metal shader suite (`fill`, 1280×800) | 2899 ms (5.56 s guest CPU) | **663 ms** (**0.66 s** guest CPU, −88.1%) | — |
| Mission Control 4× (`WindowServer`) | 4–6 fps, 97–346 ms wait (+15.13 s CPU) | **58 fps**, **5.7 ms** wait (+5.58 s CPU) | — |

\* `VN_BUSY_WAIT_US=0` (disables Venus userspace spin; default `25` uses 3.68 ms CPU/frame). Pipelined hosted Metal uses
`MTLStorageModePrivate` color/vertex/index and `MTLStorageModeMemoryless` depth; 8 passes/command buffer reaches
**906.0 fps** (`1.10 ms/pass`, **90.3%** of pipelined native Turnip).

## Host and hypervisor overhead reductions

- **Lazy world-MM/TLS/FP switches (`fki-ko`, `xnu-ko`):** fast non-blocking upcalls (`IPI`, `NET_RECV`, unchanged
  `INPUT_READ`, `DISK_START`, `WALLCLOCK`, `CHAN`, `SHM`, `USER_PAC_*`) skip `TO_LINUX_MM`/`TO_XNU_MM` (`2× tlbi
  vmalle1`), `d8`–`d15`, and `TPIDR_EL0`/`TPIDRRO_EL0` save/restore; under `soft_pac=1`, `xnu_world_upcall` skips no-op
  `fki_pac_swap`.
- **Hardirq fast path (`fki_yield()`):** handles pending Linux hardirqs on the Linux stack with preemption/softirqs
  disabled, skipping `TO_LINUX_MM`/`TO_XNU_MM` and `fki_fpsimd_forget()` when no softirq or reschedule is pending.
- **Dirty-frame fb dumps & tmpfs:** `xnu-fb` checks `fb_ctl->frame_seq` before writing 4 MiB (idle CPU `1.4%` → `0.0%`);
  putting `fb_dump`, `input_in`, and `keystore` on `/dev/shm` and pinning `qemu-nbd`/`xnudrmd` to the Linux Cortex-A55
  cluster avoids SD-card and CPU contention with XNU.

## Native ARM64 Steam, Xcode 27.3, 3D Games, and NxNative

Apple's Metal Performance HUD (`MTL_HUD_ENABLED=1`) works natively on `XnuCpuMetal`, showing live FPS, frame intervals,
frametime graph, Game Mode, and `Virtio-GPU Venus (Turnip Adreno (TM) 643)`.

- **Xcode 27.3 & `MetalToolchain` (`27C47`):** full `Xcode.app` (`xcodebuild -runFirstLaunch`) and `MetalToolchain`
  cryptex (`Apple metal version 32023.928`, `air64-apple-darwin25.5.0`) install and run natively on-device.
- **Minecraft: Switch 2 Edition (`v26.60`, NxNative):** built on-device with Xcode 27.3 + `MetalToolchain` (`1.1 GB`
  RomFS, rewritten Switch 2 AArch64 binaries, 1,828 RenderDragon Vulkan 1.3 shaders compiled to Metal via `spirv-cross`
  + `metal`) plus a classic Metal 3 present blit fallback (`dm/gfx/vk/hle_vk.m`). Runs at **26.1–28.8 fps**
  (`34.8–38.3 ms`, 16,800+ frames, 0 skipped draws, 0 audio underruns).
- **SuperTuxKart 1.5:** live races on Gran Paradiso Island (`1280×677`) via 7-layer Vulkan → MoltenVK 1.3.0 → Metal →
  `metal2vulkan` → Venus → virglrenderer → Turnip Adreno 643L at **22.7–27.5 fps** with HUD (**83.9 fps** uncapped avg
  over 2,402 frames, `50.5 fps` cold), alongside native Linux `vkcube`.
- **GZDoom 4.14.2 (Freedoom 2):** fullscreen `1280×800` (`Game Mode On`) via Vulkan → MoltenVK 1.2.6 → Metal → Adreno
  643L at **23.7–25.0 fps** (`42.2 ms`).
- **Steam (`Steam.app`) & games:** `steam.dmg` is x86_64-only, but Valve's `SteamMacBootstrapper.tar.gz` (from
  `appdmg_osx` in `steam_client_osx`, Universal `arm64`+`x86_64`, signed `MXGJJ98X76`) installs native ARM64 `Steam.app`
  without Rosetta 2.
  - **The Farmer Was Replaced** (`arm64` Unity Metal): `1280×800 Direct`, `Game Mode On`, **26.0–28.6 fps**.
  - **Other Steam titles:** *Vampire Survivors* (`arm64` Unity Metal) hits `56.4 fps` on load before exiting after asset
    unload; *Valheim* (`arm64` Unity Metal) reaches `start.unity` before a Mesa Venus ring-wait abort during
    uber-shader creation; *Factorio* (`arm64` Metal) detects Adreno 643L (`5661 MB VRAM`) before failing runtime
    `newLibraryWithSource`; x86_64-only titles (*Stardew Valley*, *RISK: Global Domination*) require Rosetta 2.

| App / Game | Execution / Graphics Stack | Measured FPS (Adreno 643L) |
|---|---|---|
| **Minecraft: Switch 2 Edition** (`v26.60`, NxNative) | Switch 2 AArch64 → NxNative → Vulkan 1.3 → Metal 3 → `m2v` → Venus → Turnip | **26.1–28.8 fps** (`34.8–38.3 ms`) |
| **SuperTuxKart 1.5** (Gran Paradiso Island) | Vulkan 1.3 → MoltenVK 1.3 → Metal → `m2v` → Venus → Turnip | **22.7–27.5 fps** live (**83.9 fps** uncapped) |
| **The Farmer Was Replaced** (Steam, `arm64`) | Unity Metal (`1280×800 Direct`, `Game Mode On`) → `m2v` → Venus → Turnip | **26.0–28.6 fps** (`35.0–38.4 ms`) |
| **GZDoom 4.14.2** (Freedoom 2, `1280×800`) | Vulkan → MoltenVK 1.2.6 → Metal → `m2v` → Venus → Turnip | **23.7–25.0 fps** (`42.2 ms`) |
| **Xcode 27.3** (`27C47`) + `MetalToolchain` | Native `arm64e` (software PAC) + `metalfe 32023.928` | Native GUI & on-device shader builds |

![Ubuntu 26.04.1 LTS desktop running a live macOS 27.3 window running NxNative running Minecraft: Nintendo Switch 2 Edition alongside native Linux vkcube](images/software-pac-linux-macos-minecraft-sw2.jpg)

![Minecraft: Nintendo Switch 2 Edition autosave prompt on macOS 27.3 with Apple Metal Performance HUD showing Virtio-GPU Venus (Turnip Adreno 643)](images/software-pac-minecraft-sw2-autosave.jpg)

![Ubuntu 26.04.1 LTS desktop running macOS 27.3 running SuperTuxKart 1.5 (7-layer Vulkan to Metal to Vulkan round-trip) alongside native Linux vkcube on the same Adreno 643L](images/software-pac-linux-macos-supertuxkart.jpg)

![Ubuntu 26.04.1 LTS desktop (zero hardware PAC) running macOS 27.3 (FEAT_PAuth: 1) running full Xcode 27.3 and Apple metalfe natively on-device alongside Linux vkcube](images/software-pac-linux-macos-xcode.jpg)

![SuperTuxKart 1.5 live 3D race with both built-in FPS counter and Apple Metal Performance HUD on Adreno 643L](images/software-pac-supertuxkart.jpg)

![The Farmer Was Replaced (native ARM64 Steam Unity Metal game) running at 26 fps with Game Mode On and Apple Metal Performance HUD](images/software-pac-farmer-steam.jpg)

![GZDoom 4.14.2 (Freedoom 2) running fullscreen at 23.7 fps with both GZDoom FPS and Apple Metal Performance HUD](images/software-pac-gzdoom.jpg)

![Steam for macOS (native ARM64) on Adreno 643L](images/software-pac-steam.jpg)

![NxNative macOS GUI running on Adreno 643L](images/software-pac-nxnative.jpg)

## Setup

1. Load `fki.ko` with `soft_pac=1`.
2. Run `scripts/pac-keep.py` in hosted macOS (or against the mounted Preboot volume) and add its `linux64_pac_keep=...`
   output to `xnu.ko`'s `bootargs` (addresses are build-specific).

## PAC instruction handling

Hints (`PACIBSP`, `AUTIBSP`, …) execute as NOPs; all other PAC instructions trap as undefined:

| Code | Handling |
|---|---|
| kernel collection | `xnu.ko` rewrites to plain equivalents (`BLRAA` → `BLR`, …) before boot; `PACGA` → `CRC32CX` (input-dependent, forgeable). |
| kernel corecrypto | Untouched (self-test hashes it); `fki.ko` emulates each trapping instruction. |
| main executables | Rewritten per page on disk read (patch 0032). |
| other user code | First trap in a 4 KB page rewrites it (patch 0035): shared cache in place; other libraries in a shared copy leaving the file unchanged (`tests/hosted/library-file-unchanged.sh`). `PACGA` → 0. |
| user `libcorecrypto` | Traps until `cc_fips_test` passes at boot, then rewrites like other user code. `linux64_pac_keep=` gives its unslid shared-cache addresses; without it, user code above never rewrites and traps every time. |

## Other ARMv8.5 expectations

macOS targets M1 (ARMv8.5):

- **Instructions:** SHA3, SHA512, FCMA, FHM, FJCVTZS, FRINTTS, and FLAGM are emulated in user code (patch 0036);
  `xnu.ko` emulates kernel SHA3/SHA512 (`FairPlayIOKit` executes `EOR3` 131,072 times at boot without probing; without
  it `fairplayd` exits and Music hangs).
- **16-byte atomic loads (`FEAT_LSE2`):** `objc_msgSend` reads `(selector, imp)` with one `LDP`, which can tear without
  `FEAT_LSE2` and jump to 0. Patch 0035 rewrites the four lookup functions to re-check (`tests/hosted/objc-cache-race.m`);
  does not run on PAC CPUs lacking `FEAT_LSE2`, and other LSE2-dependent code is not searched for.
- **Real-time memory:** real-time cache-mode mappings were device memory (faulting on unaligned accesses and `DC ZVA`);
  patch 0040 makes them normal memory on all hosts.

## Limitations

- Shared-cache rewriting modifies page-cache pages, not disk; reading the cache file after execution can observe
  rewritten bytes.
- Crash-time code-signature verification is skipped (patch 0035) because rewritten text differs; real code corruption
  is not flagged either.
