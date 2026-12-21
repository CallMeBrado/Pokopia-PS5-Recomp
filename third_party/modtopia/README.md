# Modtopia core and SDK

[Modtopia](https://github.com/Dittobyte/modtopia) is the mod system Recompia and Pokopia Native use. The port compiles its
core into the PS5 runtime to run the same `.pkmod` mods (`gfx-bridge/mods.c` is the host; `gfx-bridge/mod_elf.c` loads a
mod's `linux-x64` library, which the PS5's x86-64 CPU and calling convention run as they are).

- **Origin:** Dittobyte/modtopia commit e642201953a9c9abddfe350e37b1fccfa33edb9a (2026-12-20): `core/src/`,
  `sdk/include/modtopia/` and `mappings/3.0.0.toml` (the community's names for game 3.0.0's functions, globals and fields;
  shipped with the title as `/app0/modtopia/3.0.0.toml`, and every function it names gets a hook stop in the game module:
  `ps5/build/mod-sites.py`).
- **Changes here,** all in `core/src/mt_util.c` and only on the PS5 (`__PROSPERO__`): libraries load through
  `pokopia_mod_lib_open` / `pokopia_mod_lib_sym` (the console has no `dlopen`); `mt_read_file` uses `open`/`read`; numbers
  are read with a `.` decimal point without asking `localeconv`.
- **Licence:** MIT (`LICENSE`). Mods keep their own licences.
