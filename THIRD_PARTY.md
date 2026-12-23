# Third-party code and notices

The project as a whole is licensed under the GNU General Public License, version 3 or later (see
`LICENSE`). It includes or links the following, each under its own license:

| Component | Where | License |
|---|---|---|
| Pokopia Recomp (`drakolordx7/pokopia-recomp`): the Switch 2 recompiler, runtime and shader tools this port builds on | fetched into `upstream/` (not tracked); parts adapted throughout | GPL-3.0 |
| Vulkan loader shim | `ps5/compat/vkloader/` | MIT / Apache-2.0 (see file headers) |
| AMD FidelityFX Super Resolution 1 (`ffx_a.h`, `ffx_fsr1.h`) | `gfx-bridge/shaders/ffx/` | MIT, Copyright (c) 2021 Advanced Micro Devices, Inc. |
| DejaVu Sans 2.37 glyphs, rasterised into `gfx-bridge/osk_font.h` | `gfx-bridge/osk_font.h` | Bitstream Vera Fonts license; DejaVu changes are public domain (full notice in the header) |
| Mesa RADV Vulkan driver (PS5 port), linked into the title | built separately (`PS5_Vulkan`) | MIT |
| Opus audio codec | fetched into `upstream/` (not tracked) | BSD-3-Clause |
| libvpx 1.17.0 (VP9 video decoder) | `third_party/libvpx/` (headers and a PS5 build made by `ps5/builder/build-vpx.py`) | BSD-3-Clause, with a patent grant (`PATENTS`) |
| Zstandard 1.5.7 single-file decompressor (`runtime/third_party/zstd_zbic/zstddeclib.c` of the pinned upstream), unpacking compressed `.nup` files on the setup screen | fetched into `upstream/` (not tracked); built by `gfx-bridge/nup_zstd.c` | BSD-3-Clause (zstd's dual licence, BSD option) |
| pokopia-native's co-op module (Link Play), as vendored with extensions by Recompia (`Dittobyte/Recompia`) | `third_party/pokopia-coop/` | MIT (`third_party/pokopia-coop/LICENSE`); Recompia's changes GPL-3.0 |
| Recompia's ldn:u and socket service glue, adapted to C | `horizon/ldn.c`, `horizon/bsd_ssl.c`, `gfx-bridge/linkplay.c` | GPL-3.0 |
| MihawkGen (`mihawk-99/PS5_MihawkGen`): frame generation, its network weights included | `third_party/mihawkgen/` (glue in `gfx-bridge/framegen_glue.cpp`) | GPL-3.0-or-later (`third_party/mihawkgen/LICENSE.md`) |
| Lossless Scaling frame generation passes (LSFG 3.1) from lsfg-vk and the Eden Emulator Project, as adapted for the PS5 by PS5_WindWakerHD-Lossless (`rimidalv333/PS5_WindWakerHD-Lossless`) | `third_party/lsfg/` (glue in `gfx-bridge/lsfg_glue.cpp`) | GPL-3.0-or-later (`third_party/lsfg/LICENSE`) |

Lossless Scaling itself, its shaders included, belongs to THS and is not part of this repository or of any
release: Lossless frame generation reads the shaders at run time from the player's own copy (`Lossless.dll`).

Sony's PS5 system libraries are used through the console's own system interfaces; they are not
part of this repository.
