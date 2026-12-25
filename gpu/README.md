# Graphics: VideoCore VI (V3D 4.2) for macOS 15

A port of [ProjectMalum](https://github.com/Cam396/ProjectMalum)'s graphics stack, written for the Raspberry Pi 5's V3D 7.1
and macOS 27, to the Pi 4's V3D 4.2 and macOS 15.6.1: its kernel driver, its shader compiler and renderer (on Mesa's V3D
backend), and its Metal plug-in.

**Nothing here has run on a real V3D yet, and macOS does not use it yet.** QEMU's `raspi4b` has no V3D. What is tested is
tested on Linux, against Mesa's own encoders, decoders and validator and against a model of the GPU written for this
(`model/`), which knows the registers, MMU, command lists, TFU and faults but runs no shaders.

| Part | State |
| :-- | :-- |
| Hardware layer: power, reset, identity, MMU, caches, jobs (`v3d42/v3d42.h`) | Passes on the model; lists byte for byte Mesa's |
| Malum's kernel driver for 4.2 | Whole driver runs on the model, polling and with interrupts, with hangs and faults; compiles for arm64 |
| Shader compiler, renderer, compositor for 4.2 | Malum's 45 offline tests pass for 4.2, and still for 7.1; 29 fixed programs pass Mesa's validator |
| Test for a real Pi 4 (`boot/gpu-test.img`) | Passes on the model as far as that goes; in QEMU it reports that there is no V3D and stops |
| Metal plug-in | Builds, links and signs on Linux against 15.6.1's own libraries; never loaded |
| In macOS | Not integrated: see the last section |

## Testing a real Pi 4

1. On the USB stick, rename `malum.img` to `malum-macos.img` and copy `boot/gpu-test.img` there as `malum.img`.
2. Start the Pi and wait for `RESULT`. It takes about a minute; macOS does not start.
3. Read `LOG.TXT` on the stick (or film the screen), then rename `malum-macos.img` back.

It powers the V3D, reads its identity, starts its MMU, fills and copies a picture without shaders, runs two compute shaders,
copies a texture, and draws a scene with Malum's renderer: colour bars, a picture through both texture paths, blending and
two lit cubes, turning in the lower right corner for 15 seconds if every check passed. Each check says `ok` or `FAILED` with the
first wrong values; after a hang it prints the GPU's registers and resets it. `boot/image.sh` rebuilds the image,
`boot/build.sh` the recorded scene.

## Building and testing on Linux

```bash
gpu/fetch.sh WORK
```
```bash
gpu/host/build.sh WORK 42
```
```bash
gpu/host/test.sh WORK 42
```
```bash
gpu/host/test_kernel.sh WORK
```

`fetch.sh` names the packages, gets ProjectMalum and Mesa 26.3.2 and applies `patches/malum-v3d42.patch`. With 71 instead of 42,
everything is as Malum ships it: the port is chosen by `V3D_VERSION` and `MALUM_V3D_VERSION`. `save_patch.sh` writes the patch again
after changes in `WORK/malum`.

The Metal plug-in, given the dyld shared cache of macOS 15.6.1 (not included):

```bash
gpu/metal/toolchain.sh WORK CACHE_DIR
```
```bash
gpu/metal/build.sh WORK 42
```

## V3D 4.2 against 7.1

| | 7.1 (Pi 5) | 4.2 (Pi 4) |
| :-- | :-- | :-- |
| Registers | hub, core, SMS, own reset | hub `0xfec00000`, core `0xfec04000`, no SMS; reset is power off and on: `PM_GRAFX` and the ASB bridge |
| Interrupts | hub and core apart | one, SPI 74 (INTID 106) |
| Compute done | core bit 6 | core bit 7; queue registers at `0x904`, no `CFG7`, batches less one, NaNs kept by a flag |
| TFU | `0x700`, writes raster | `0x400`, other fields, cannot write raster: such copies become render lists in the kernel driver |
| Tile size | in the packets | worked out by the hardware from targets, depth per pixel and MSAA; a second target halves it |
| Render targets | 8, a packet each | 4, one packet for all, clear colours apart; sizes up to 4096 |
| Clear | `CLEAR_RENDER_TARGETS`, 1 byte | `CLEAR_TILE_BUFFERS`, 2 bytes |
| Shader record, textures | | default attribute table, separate VPM segments, no red/blue swap (swizzles instead), sRGB flag |
| Clipper | 1/64 pixel | 1/256 pixel; no depth clamp or depth bounds |
| QPU | saturation, half and byte-dot instructions | none of them: Mesa's 4.2 backend lowers them |

## macOS 15.6.1 against 27

* **Kernel functions.** `kext/kpi.py` finds all 79 that the driver uses in 15.6.1's `vma2` kernel by name, with the virtual table slots
  (they differ: `IOUserClient::externalMethod`, for one). IOGPUFamily and IOAccelerator are both there.
* **How Metal finds the plug-in** is the same: a service of class `IOAccelerator` with `MetalPluginName` and `MetalPluginClassName`.
* **Building it** needs neither a Mac nor Xcode: `metal/toolchain.sh` uses clang and lld, LLVM 23.1.7's libraries from conda-forge and the
  open-source headers. Every imported symbol exists in 15.6.1, since the linker stubs are made from its cache.
* **Metal's protocols.** `metal/abi.py CACHE_DIR WORK/mac/out42/obj/device.o` lists what 15.6.1 requires and the plug-in lacks, and marks what
  QuartzCore, SkyLight, Core Image and Metal send. The device lacks 17 of 489 methods (indirect command buffers, function tables, sparse
  tiles, tiled buffers). Those worth a look first, because the window server or Core Animation has the selector: `setLineWidth:`,
  `setVisibilityResultMode:offset:`, `-[texture rotation]`, `compressionType`, `allocationID`, `isPurgeable`, `gpuResourceID` and `label` on state
  objects. Most were probably missing for macOS 27 as well; without a run nobody knows which are called.
* **Private selectors and structures** the plug-in answers were found on macOS 27. Any may differ in 15.6.1; only running it shows that.

## What is left

1. Run `boot/gpu-test.img` on a Pi 4. The rest is worth little until it passes.
2. In the monitor: map `0x1a000000` to `0x1a401000` (page table and scratch page) for macOS, uncached as the screen is, and pass on SPI 74 through
   the call `0x77770008`; without it the driver polls.
3. A device tree node `/arm-io/v3d` with one interrupt.
4. Link the driver into the translated kernel at 15.6.1's addresses (`kext/kpi.py`) and start it after IOGPUFamily. It also calls Malum's display
   driver (`malum::display`, 16 functions: scan-out and direct presentation) and mailbox (`malum::mbox`, 4: clocks); both need Pi 4 versions or stubs.
5. Install the bundle in `/System/Library/Extensions`, with both hashes in the trust cache, and work through what Metal, QuartzCore and WindowServer say.

ProjectMalum is under the MIT licence (`../LICENSE.malum`), as is Mesa. No Apple code or data is included.
