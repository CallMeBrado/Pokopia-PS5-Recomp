# ftpsrv (PS5 payload)

`ftpsrv-ps5.elf` is drakmor's ftpsrv, release 1.16-ng-stable, unmodified:

- Source: https://github.com/drakmor/ftpsrv/tree/dc45a4924789eb67905d5934eed3227b16e3dce8
- Binary: https://github.com/drakmor/ftpsrv/releases/tag/1.16-ng-stable (`ftpsrv-ps5.elf`,
  SHA-256 f19ae469b25453a7a4af4529527521d31f143100f18a2c6839666e7121c8bd32)
- License: GPL-3.0 (LICENSE in this folder)

Why it is here: the PS5 slows a game's own file writes to a few MB/s after about a gigabyte, while an
FTP server payload writes at full speed. The first-launch setup screen hands uploads to the console's
FTP server; when none is running, it sends this payload to the ELF loader on 127.0.0.1:9021, uses
it for the uploads, and stops it (`KILL`) when the setup screen closes.

`ftpsrv_elf.inc` is generated from the ELF by `make-inc.py`.
