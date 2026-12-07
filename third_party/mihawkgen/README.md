# MihawkGen (PS5_FrameGen)

Frame generation for the PS5 by Mihawk: https://github.com/mihawk-99/PS5_MihawkGen
(GPL-3.0-or-later, see LICENSE.md; the commit is in UPSTREAM_COMMIT).

Vendored here: the library only (`framegen/include`, `framegen/src` with its compiled shaders, and the trained
weights `framegen/models/network.fgw`). The training code, tools and examples stay upstream. Nothing is changed;
`gfx-bridge/framegen_glue.cpp` is the port's C interface to it, and `gfx-bridge/live_present.c` uses its neural
method to make one frame between two real ones (Port settings > Frame generation).
