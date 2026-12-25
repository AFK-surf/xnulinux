# XnuCpuMetal: a CPU Metal device for the hosted macOS

`XnuCpuMetal.bundle` is a Metal plugin (`/Library/GPUBundles`) whose device runs in the calling process:
Metal API → `XnuCpuMetalDevice` (an `IOGPUMetalDevice` subclass) → metal2vulkan (AIR → SPIR-V, Metal runtime on Vulkan) →
Vulkan loader → Mesa lavapipe (llvmpipe JIT on the CPU). The kernel side is `kexts/XnuCpuMetal` (an `IOAccelerator` naming the plugin).
It gives the hosted macOS a working `MTLCreateSystemDefaultDevice()` with no GPU and no window server: enough for Xcode's
build-time renderers (`ictool`/Icon Composer, `actool`, CoreImage).

## What is here (ours) and what is fetched
- `src/xnu-cpu-metal-bundle/`: the plugin (Objective-C++); `XnuCpuMetalShim.h` adapts UniXNU/AdrenoMetal's shim (BSD-2-Clause-Patent).
- `src/xnu-m2v-bridge/`: the Rust C-ABI bridge over metal2vulkan (`libxnu_m2v.dylib`).
- `scripts/`: builds (arm64 and arm64e), host-side tests.
- `scripts/fetch-sources.sh` fetches, at pinned revisions and **never committed**: metal2vulkan (GPL-2.0-or-later / LGPL-3.0-or-later),
  Vulkan-Loader (Apache-2.0), Mesa 26.3.1 (lavapipe, MIT), LLVM 22.1.8. None of it goes into XNU or the Linux kernel.

## Build (on an Apple silicon Mac with Xcode, Homebrew and rustup)
Once, the tools (what `.github/workflows/metal-plugin.yml` installs):

    brew install meson ninja cmake pkgconf bison flex glslang zstd python3 llvm@22
    brew unlink spirv-tools             # it comes with glslang; Mesa must not link Homebrew's SPIRV-Tools into the bundle
    rustup toolchain install 1.100.0 --profile minimal
    rustup toolchain install nightly-2026-11-03-aarch64-apple-darwin --profile minimal --component rust-src

Then, in this order (each step uses what the ones before it left under `build/` and `dist/`):

    scripts/fetch-sources.sh
    scripts/setup-deps.sh                                           # build/pyvenv, build/vk-deps: Python, bison, flex, Vulkan headers
    scripts/build-vkloader-arm64e.sh                                # the Vulkan loader, arm64 and arm64e
    scripts/build-lavapipe.sh && scripts/build-m2v.sh               # arm64
    scripts/build-llvm-arm64e.sh                                    # LLVM for the arm64e llvmpipe JIT: about 40 minutes
    scripts/build-lavapipe-arm64e.sh && scripts/build-m2v-arm64e.sh # arm64e
    ../venus/build-darwin.sh                                        # optional: the Venus driver, taken into the bundle when built
    scripts/build-bundle-universal.sh                               # -> dist/XnuCpuMetal.bundle
Install: `scripts/mk-macvm-disk.sh` (repo root) puts the bundle on the system disk; the hosted kernel needs the boot-arg `lp-sip0=2`.

## Hosted-system findings (what Metal requires of a plugin, beyond the host tests)
- The accelerator service must not carry `Removable` / `SafeEjectRequested` at all (Metal skips a service on which either exists).
- `/Library/GPUBundles` is trusted only with `CSR_ALLOW_UNRESTRICTED_FS` (boot-arg `lp-sip0=2` in the hosted kernel).
- The device class must conform to `MTLDeviceSPI` (`MTLAddDevice` asserts it).
- `targetDeviceArchitecture` must be an `MTLTargetDeviceArchitecture` (the AIR type here), or binary archives assert.
- A browser's GPU process (Chrome's) may write no file but the system Metal cache's own, by name, so no directory takes
  the shader cache: the device then opens with its shaders kept in memory, and says so
  once. Its sandbox lets it open the bridge's user client because that hangs off an `IOAccelerator`.
- That process is arm64e (Chrome's "Aperitif" helpers) and draws through ANGLE, Dawn and Skia Graphite, which need what
  CoreAnimation does not: multisample passes that resolve into a texture, store actions set by the encoder, depth bias,
  indirect draws, the copies with `options:`, the device's own answer to `supportsTextureSampleCount:`
  (`scripts/test-render-ci.sh` draws each and reads it back).
- The accelerator's parent must not carry the host GPU's `vendor-id`: ANGLE's Metal backend refuses a Mac whose GPU is
  NVIDIA's ("unsupported due to scarcity of the hardware"), looks for the vendor from the device's parent upwards, and
  Chrome then falls back to software for everything. Without one Dawn logs "Failed to find vendor id" and goes on.
- NVIDIA's shader compiler (580.178.04) ends the host's render worker on one comparison of metal2vulkan's flat-grid
  kernels (ANGLE's index conversion); `patches/metal2vulkan/0003` asks the same question another way.
- WindowServer's framebuffers are protected surfaces (`IOSurfaceProtectionOptions`) while protected video plays:
  `IOSurfaceLock` succeeds and `IOSurfaceGetBaseAddress` is NULL. The device draws into such a surface through the
  bridge's user client, which maps its pages into the process (`kexts/XnuDrm`, method 5).
- A texture's swizzle (its descriptor's, or a view's) reaches metal2vulkan: ANGLE reads a depth texture as
  `(d, 0, 0, 1)` through a view swizzled `(red, zero, zero, one)`, where the unswizzled read is Metal's `(d, d, d, 1)`.
- A GLSL sampler array indexed by a loop's variable is, in ANGLE's Metal shader, an array of texture and sampler
  addresses read at a run-time index. `patches/metal2vulkan/0004` keeps the two members' addresses apart there (each
  access is at its member's offset modulo the element's size), so a texture is still one of the textures.
- Where the device imports the hosted pages (Venus over a host whose driver takes them), a texture over an IOSurface is
  over the surface's own pages: nothing is copied either way, so what the copies ordered has to be ordered here. Of one
  surface every request of the same form gets the same texture (metal2vulkan tracks two images over the same pages apart).
  The surface is in use (`IOSurfaceIncrementUseCount`) until the GPU is done with it, as with Apple's drivers, or Core
  Animation draws the next frame into pages WindowServer still reads. While a process has a frame in flight that draws
  into the pages, the surface's value `XnuCpuMetalWriting.<pid>` is true, and another process waits for it before it
  reads. Each of these left black or half-drawn areas in windows where it was missing.
- WindowServer's framebuffers alone are drawn as images of their own, which the frame's last pass copies to their pages:
  WindowServer draws into a framebuffer the host may still be showing.
- XnuDisplay gives up the frame it waits for when a newer one is swapped. A frame's commit returns once the frame before
  it is finished, so where a frame takes longer than the display's period each is still shown.
- Every new texture was zeroed by the GPU ahead of its first use: 100 MB a frame in WindowServer at 3024x1964, most of
  them targets that their first pass clears or does not load. `patches/metal2vulkan/0008` leaves it to that pass.
- WindowServer's blends read the pass's own attachment (`[[color(n)]]`). metal2vulkan reads its tile image, or goes through
  the attachment feedback loop, only where the device lists `VK_EXT_attachment_feedback_loop_dynamic_state` too, which
  Mesa's Honeykrisp does not (25.2.8). `patches/metal2vulkan/0011` does without that one, so the tile reads of
  `gpu/honeykrisp/patches` stay.
- A video's picture is a `420v` or `420f` surface opened as one texture of its two planes.
- A 2D array over a buffer (`newLinearTextureWithDescriptor:offset:bytesPerRow:bytesPerImage:`) is an image of its own,
  which the runtime copies the slices into and back (`patches/metal2vulkan/0010`): Vulkan lays the layers of a linear
  image out at the driver's own pitch.
- Not there: indirect command buffers, whose creation answers nil, so no kernel encodes one either. A pipeline state in
  an argument buffer has no other use, and is not written there; the pipeline of a kernel that encodes with one fails
  with a message that says so.
- Not there: `getBytes` of a multisampled texture in other formats than a stencil, a 16-bit or float depth, `RGBA8Unorm`
  and `BGRA8Unorm`, which fails with a message that says so.
