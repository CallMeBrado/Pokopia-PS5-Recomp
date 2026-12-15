# Zstandard single-file decompressor

`zstddeclib.c` is zstd 1.5.7's single-file decompressor, copied unchanged from the pinned upstream
(`switch2-recomp-0.2.0/runtime/third_party/zstd_zbic/zstddeclib.c` in the pinned tarball), sha256
2a1ff4b93f1c01f01f6840943ef835c5d9a802073143973b55f1b39ef997a2d2. That folder's README gives its origin: hexkyz/zstd
02a8f10, a fork of facebook/zstd v1.5.7 that adds ZBIC, which these builds leave off.

Licence: zstd's dual licence, used here under the BSD option (`LICENSE`).

Used by `gfx-bridge/nup_zstd.c` (the PS5 setup screen unpacks compressed `.nup` files) and
`ps5/builder/nup-extract.c` (the PC Builder extracts a `.nup`).
