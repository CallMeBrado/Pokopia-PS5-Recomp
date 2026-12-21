# Lossless Scaling frame generation passes (LSFG 3.1)

The compute passes that make Lossless Scaling's in-between frame, used by Port settings > Frame generation >
Lossless (`gfx-bridge/lsfg_glue.cpp`).

- **Origin:** lsfg-vk (2025) and the Eden Emulator Project (2026), as adapted to run on the PS5's RADV driver by
  [PS5_WindWakerHD-Lossless](https://github.com/rimidalv333/PS5_WindWakerHD-Lossless) (commit 7ca41bb,
  `wwhd-lsfg.patch`, files `runtime/src/gfx/vulkan/lsfg_*`). Its `lsfg_cut` and `lsfg_present` files are not used.
- **Changes here:** `lsfg_shim.h/.cpp` call Vulkan directly instead of through Wind Waker HD's loader, and record
  the first failed call (`LsfgFailed`) instead of throwing, as the port builds without C++ exceptions.
- **Licence:** GPL-3.0-or-later (`LICENSE`).
- **Shaders:** none are included. `lsfg_dll.cpp` reads the SPIR-V shaders from the player's own Lossless Scaling
  file at run time. Lossless Scaling belongs to THS.
