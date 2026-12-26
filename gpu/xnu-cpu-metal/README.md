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
  the shader cache: the device then opens with its shaders kept in memory (`patches/metal2vulkan/0006`), and says so
  once. Its sandbox lets it open the bridge's user client because that hangs off an `IOAccelerator`.
- That process is arm64e (Chrome's "Aperitif" helpers) and draws through ANGLE, Dawn and Skia Graphite, which need what
  CoreAnimation does not: multisample passes that resolve into a texture, store actions set by the encoder, depth bias,
  indirect draws, the copies with `options:`, the device's own answer to `supportsTextureSampleCount:`
  (`scripts/test-render-ci.sh` draws each and reads it back).
- The accelerator's parent must not carry the host GPU's `vendor-id`: ANGLE's Metal backend refuses a Mac whose GPU is
  NVIDIA's ("unsupported due to scarcity of the hardware"), looks for the vendor from the device's parent upwards, and
  Chrome then falls back to software for everything. Without one Dawn logs "Failed to find vendor id" and goes on.
- NVIDIA's shader compiler (580.178.04) ends the host's render worker on one comparison of metal2vulkan's flat-grid
  kernels (ANGLE's index conversion); `patches/metal2vulkan/0007` asks the same question another way.
- WindowServer's framebuffers are protected surfaces (`IOSurfaceProtectionOptions`) while protected video plays:
  `IOSurfaceLock` succeeds and `IOSurfaceGetBaseAddress` is NULL. The device draws into such a surface through the
  bridge's user client, which maps its pages into the process (`kexts/XnuDrm`, method 5).
- A texture's swizzle (its descriptor's, or a view's) reaches metal2vulkan: ANGLE reads a depth texture as
  `(d, 0, 0, 1)` through a view swizzled `(red, zero, zero, one)`, where the unswizzled read is Metal's `(d, d, d, 1)`.
- A GLSL sampler array indexed by a loop's variable is, in ANGLE's Metal shader, an array of texture and sampler
  addresses read at a run-time index. `patches/metal2vulkan/0008` keeps the two members' addresses apart there (each
  access is at its member's offset modulo the element's size), so a texture is still one of the textures.
- Apps bundling their own LLVM (e.g., Blender's `liboslexec.dylib`) override weak C++ LLVM symbols in any process library
  that exports them. `libvulkan_lvp.dylib` therefore exports only `vk_icd*`, and Metal source compiles in Metal's service
  (`_MTLDevice`'s `newLibraryWithSource:`).
- Shader storage-buffer arguments declared as struct-array references (`const constant T (&t)[]`, used by Blender) report
  one element's size; `patches/metal2vulkan/0009` supports them.
- `patches/metal2vulkan/0010` pairs function-bound textures with samplers from argument buffers (used by Blender EEVEE's
  20-sampler light pass, which otherwise fails pipeline creation and renders black).
- WebKit WebGPU builds bind-group layouts via `newArgumentEncoderWithArguments:` rather than from a function; `_MTLDevice`
  returns nil, failing every bound pipeline unless implemented.
- WebKit WebGPU render bundles use shader-writable indirect command buffers (`newIndirectCommandBufferWithDescriptor:maxCommandCount:options:`),
  implemented via `src/xnu-m2v-bridge/src/indirect.rs` for draws, indexed draws, and compute dispatches (missing it causes device loss).
- `parallelRenderCommandEncoderWithDescriptor:` records sub-encoder calls and replays them in creation order on `endEncoding`
  (metal2vulkan uses one encoder per pass).
- CoreAnimation builds compute pipelines via private `newComputePipelineStateWithDescriptor:error:`; `_MTLDevice` returns
  nil, aborting WindowServer on the first notification or adaptive-brightness panel (`compute_average_luma`).
- SceneKit skinning/morphing/deformer kernels use `[[stage_in]]` attributes fetched via
  `MTLComputePipelineDescriptor.stageInputDescriptor` (`XnuCpuMetalStageIn.h`).
- MPSGraph stitches specialized kernels via `newLibraryWithDAG:functions:error:`; functions carrying constant values or
  specialized names are specialized through `MTLCompiler` before stitching.
- Automatic and placement `MTLHeap`s (`src/xnu-m2v-bridge/src/heap.rs`) support placed buffers/textures, aliasing,
  size/alignment queries, and `useHeap:` residency.
- Unimplemented plugin methods return 0 and log `"stubbed CLASS METHOD"` to stderr instead of crashing with unrecognized
  selector. Unsupported: mesh/tile shaders, ray tracing, sparse textures, residency sets.
- Pipeline reflection (`XnuCpuMetalReflection.h`) populates Metal reflection objects, function constants, and vertex
  attributes from metal2vulkan JSON (required by apps like Blender that bind strictly from reflection).
- A vertex descriptor without attributes is treated as nil regardless of layouts (`-[MTLVertexDescriptor
  newSerializedDescriptor]` returns nil; Blender passes one for buffer-pulled vertices).
- `patches/mesa/0005` clips llvmpipe lines at 4× viewport; without clipping, behind-camera lines (e.g., Blender's floor
  grid) project up to 10⁶ px away and overflow 32-bit edge steps into filled blocks.
- `patches/mesa/0006` sets three LLVM options cutting CoreAnimation's ≤100K-instruction color-conversion compile time on
  Cortex-A78 by ~3× (from up to 25 s) without slower shaders.
- `AppleMetalOpenGLRenderer` only accepts Apple/AMD/NVIDIA/Intel GPUs and their shader compilers. macOS falls back to
  Apple's software renderer, which reports unaccelerated (blocking apps like VLC); `scripts/mk-macvm-disk.sh` sets
  `com.apple.opengl` `acceleratedSWRast` so it counts as accelerated, and a policy keeps Firefox on its own software
  renderer (otherwise startup times out).
