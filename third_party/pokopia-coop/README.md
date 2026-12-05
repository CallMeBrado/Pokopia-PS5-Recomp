# pokopia-coop: Link Play's transport (vendored)

pokopia-native's co-op module (MIT, see `LICENSE`; https://github.com/xFractals/pokopia-native, `windows/src/coop/` at
035bd9c), as vendored by Recompia (https://github.com/Dittobyte/Recompia, GPL-3.0-or-later, `runtime/third_party/pokopia-coop/`
at 9c64384) with its relay UDP, room list and LAN sweep extensions, each marked in the files.

It is the game's Link Play ("Local connection") carried over the internet: the nn::ldn state machine, the game's UDP sockets on a
virtual 169.254.S.0/24 network, and the transport (TCP and UDP links to a relay). The PS5 port talks to Recompia's public relay
with Recompia's permission (https://github.com/Dittobyte/Recompia/issues/1180), so PS5 and PC players meet in the same room list.

PS5 changes are marked `PS5 port:`. The service glue is `horizon/ldn.c` (ldn:u) and `horizon/bsd_ssl.c` (the game's sockets);
`gfx-bridge/linkplay.c` makes the node from Port settings.
