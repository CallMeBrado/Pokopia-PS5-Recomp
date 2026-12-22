# Legal

This is an unofficial, fan-made project. It is not affiliated with, endorsed by or sponsored by
Nintendo, The Pokémon Company, Creatures Inc., GAME FREAK inc., KOEI TECMO GAMES or Sony
Interactive Entertainment.

Pokémon and Pokopia are trademarks of Nintendo, Creatures Inc. and GAME FREAK inc. Nintendo
Switch 2 is a trademark of Nintendo. PlayStation and PS5 are trademarks of Sony Interactive
Entertainment Inc. They are used here only to describe what this software works with.

## Game files and screenshots

The screenshots in the README document the port running on PS5. The repository does not
contain extracted game code, data, art, audio, text, shaders or keys, and none will be
accepted. The PlayStation button glyphs and the on-screen keyboard are drawn by scripts
in this repository (`ps5/scripts/gen-ps-glyphs.py`, `ps5/scripts/gen-ps-title.py`,
`ps5/scripts/gen-ps-badge.py`, `ps5/scripts/gen-osk-font.py`).

The RecompStore release (`PPSA94011-<version>.zip`) contains the port's runtime, the game's
code recompiled for the PS5's CPU and the game's shaders translated for its GPU, as other
recompilation ports do. It contains none of the game's executables, data, art, audio, text or
keys. To play, you need your own legally obtained copy of the game: the port runs only with
your own dump's ExeFS and RomFS, and checks that they are the exact version it supports.

## Anonymous reports

The port sends anonymous diagnostic reports unless you turn them off in Port settings. What they
contain, how long they are kept and how to turn them off: [docs/TELEMETRY.md](docs/TELEMETRY.md).

## Contact

Rights holders can reach the maintainer by opening an issue titled "Rights holder contact" or
through GitHub's DMCA process.
