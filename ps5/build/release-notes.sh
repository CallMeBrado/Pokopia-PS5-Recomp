#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Print a release's notes: the version's patch notes (docs/releases/<tag>.md; RecompStore shows them
# as the listing's "What's new"), then one line on what you need and how to install.
#     sh ps5/build/release-notes.sh v1.1.1 > notes.md
set -eu
tag="$1"
version="${tag#v}"
root="$(cd "$(dirname "$0")/../.." && pwd)"
game=$(sed -n 's/^DUMP_VERSION = "\([0-9.]*\).*/\1/p' "$root/ps5/builder/pipeline.py")
notes="$root/docs/releases/$tag.md"
if [ -f "$notes" ]; then
    cat "$notes"
    echo
fi
# 1.4.0 and later run game 3.0.0 too (older releases keep their 2.0.1-only line)
if [ "$(printf '%s\n' 1.4.0 "$version" | sort -V | head -n 1)" = 1.4.0 ]; then
    needs="Pokopia 2.0.1 or 3.0.0"
else
    needs="Pokopia ${game:-2.0.1} (update 655360)"
fi
echo "_Needs your own dump of $needs; no game files are included. Install"
echo "\"Pokopia (PS5)\" from RecompStore and add your dump's exefs and romfs, or build the whole title"
echo "yourself with PokopiaPS5Builder-${version}.exe._"
