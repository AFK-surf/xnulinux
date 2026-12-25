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
- A program with an LLVM of its own (Blender's `liboslexec.dylib`) gets it into every other LLVM of its process whose C++
  symbols are exported: they are weak definitions, and dyld takes the first library's. So `libvulkan_lvp.dylib` exports
  `vk_icd*` alone, and a Metal source is compiled in Metal's service (`_MTLDevice`'s own `newLibraryWithSource:`).
- A shader argument can be a reference to an array of structs (`const constant T (&t)[]`, which Blender's shaders bind
  their storage buffers as): its declared size is one element's. `patches/metal2vulkan/0009` takes it.
- A texture bound to the function can be sampled through a sampler of an argument buffer (Blender's EEVEE keeps its 20
  samplers in one). `patches/metal2vulkan/0010` joins the texture's own binding with that
  sampler. Without it the light pass has no pipeline and the picture is black.
- WebKit's WebGPU makes each bind group's layout from a list of arguments (`newArgumentEncoderWithArguments:`), not from
  a function. Metal's own `_MTLDevice` answers nil there, and every pipeline that binds something then fails.
- WebKit draws WebGPU's render bundles through indirect command buffers, which its shaders write as well. Without
  `newIndirectCommandBufferWithDescriptor:maxCommandCount:options:` the page loses its device. The bridge gives
  metal2vulkan's (`src/xnu-m2v-bridge/src/indirect.rs`), for draws, indexed draws and compute dispatches.
- A pass of metal2vulkan has one encoder. The encoders of a parallel one (`parallelRenderCommandEncoderWithDescriptor:`)
  keep their calls, and `endEncoding` makes them in the order Metal documents: the one in which the encoders were made.
- CoreAnimation makes its compute pipelines with `newComputePipelineStateWithDescriptor:error:`, which is not in Metal's
  headers. `_MTLDevice`'s own answers nil, and CoreAnimation then aborts the window server: the first notification or
  panel that adapts to the brightness behind it (`compute_average_luma`) ended the session.
- SceneKit's skinning, morphing and deformers are kernels with `[[stage_in]]`, whose attributes the pipeline fetches
  (`MTLComputePipelineDescriptor.stageInputDescriptor`, `XnuCpuMetalStageIn.h`).
- A method the plugin does not have answers 0 and is logged to stderr ("stubbed CLASS METHOD"). Without that the program
  ends with an unrecognized selector. Not there: mesh and tile shaders, ray tracing, sparse textures, residency sets.
- A program can bind only what the pipeline's reflection lists (Blender does), and draws nothing without one.
  metal2vulkan knows what each function binds; the bridge gives it as JSON whose keys are the names of Metal's
  properties, and `XnuCpuMetalReflection.h` sets them on objects of Metal's classes. A function's constants and vertex
  attributes come the same way.
- A vertex descriptor without attributes is none, whatever layouts it has (`-[MTLVertexDescriptor
  newSerializedDescriptor]` answers nil): Blender sets one for a shader that reads its vertices from a buffer.
- llvmpipe does not clip lines to the viewport. One from behind the camera ends up to a million pixels away, where its
  32-bit edge steps overflow and fill blocks beside the line (Blender's floor grid). `patches/mesa/0005` clips lines at
  four times the viewport.
- CoreAnimation's color conversion shaders become functions of up to 100000 LLVM instructions. With LLVM's defaults the
  window server needs up to 25 s for each on a Cortex-A78, and the screen stands still. `patches/mesa/0006` sets three
  LLVM options that make it a third without slower shaders.
- OpenGL does not come through this device: macOS's renderer on Metal (`AppleMetalOpenGLRenderer`) wants a GPU of Apple,
  AMD, NVIDIA or Intel and hands it shaders in a form only their compilers read. What is left is Apple's software
  renderer, which does not count as accelerated, so an app that asks for that (VLC, for its video) got no context.
  `scripts/mk-macvm-disk.sh` sets the renderer's preference to count (`com.apple.opengl`, `acceleratedSWRast`).
  Firefox would then draw its window with it, too slowly to start in time; a policy keeps it on its own software renderer.
