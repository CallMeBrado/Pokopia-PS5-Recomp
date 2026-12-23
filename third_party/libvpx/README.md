# libvpx

Google's VP9 decoder, used for the game's own videos (`gfx-bridge/movie_adapter.c`).

- Version 1.17.0, https://github.com/webmproject/libvpx/archive/refs/tags/v1.17.0.tar.gz
  (SHA-256 `1020f184046187baa2985dbde38e0691f49c44088bca7a1842b0236c6081dc0a`)
- BSD-3-Clause (`LICENSE`), with the patent grant in `PATENTS`
- `libvpx.ps5.a` is the unmodified source built for the PS5 by `ps5/builder/build-vpx.py`: the VP9 decoder only,
  with no encoder and no VP8. The assembler is NASM 2.16.03.
