# Anonymous reports

To help find and fix problems, the PS5 port sends anonymous reports to the maintainer's server
(`logs.callmebrado.xyz`) while you play. It is **on by default**. To turn it off, hold the touchpad
to open **Port settings** and set **Send anonymous logs** to **Off**. Nothing is sent while it is
off, starting with the next report. You can also set `anonymous_logs = 0` in
`/data/pokopia/port-settings.ini` before starting the game.

## What is sent

Regularly while the game runs, once a minute by default (the server can set anywhere from every
5 seconds to every 15 minutes):

- A random install ID, made on your console the first time and kept in `/data/pokopia/install-id.txt`.
  It is not linked to your console, account or PSN ID. Delete the file to get a new one.
- A random ID for this run of the game.
- The port version (for example 1.2.0) and "PS5".
- What kind of console it is (from the next update after 1.2.5): the PS5 system software version (for example 7.20),
  the part number of its processor chip and the GPU's name, which tell a PS5 from a PS5 Pro. These
  are the same on every console of a model; they do not identify yours.
- Whether the game is loading or being played, with the frame rate and render resolution.
- The lines the port added to its log (`/data/pokopia/ps5-game-boot-r65.txt`) since the last report.
  The log records what the port does: loading steps, settings, graphics and errors. It does not
  contain your PSN name, account details or network information.

Diagnostics (from the next update): with each report, how often this run was slow (under 75% of the frame
limit for five seconds, or of 60 when uncapped), stopped drawing for ten seconds, missed a shader or logged a warning or
an error, and the latest of these. A new problem is reported within seconds instead of at the next minute.
Lines of the log with addresses, passwords or typed text are left out before sending.

While you play, a small screenshot of the game (at most 480 × 360 pixels), every five minutes by
default (the server can set every 15 seconds to every hour, or none). It
is copied silently from a frame already on its way to the screen: nothing appears on screen and
the game does not pause.

Live view (from the next update after 1.2.5): while the maintainer is watching your game on the
reports page, and only then, the game sends a low-quality picture of the game (at most 1280 × 720 pixels, as JPEG) at most
5 times a second, and its status every few seconds. To know when someone is watching, the game asks
the server every five seconds with a tiny request. These live pictures are kept in the server's
memory only and never saved. The game stops 20 seconds after the maintainer stops watching.

If the game crashes or you close it, one last report says so, with the end of the log. From the next
update, a crash report that could not be sent is kept in `/data/pokopia/crash-report.pending` and sent
at the next start. Turning the reports off deletes it.

Updates and notices (from 1.2.7): every 30 minutes the game asks the same server for the newest
release, sending only the project name and the port version (no IDs). The server reads the release
and its notes from GitHub, and **Port settings > Updates** shows them. The answers to the reports
can also carry a short notice, shown for a few seconds at the top of the screen. For example, the
server sends one when a newer version is out. While **Send anonymous logs** is off, the game does
not check for updates either, and the Updates page says so.

Save requests (from 1.3.9): to fix a bug that shows up only in a certain place, the maintainer can ask
one player for a copy of their save from the reports page. That player's game then asks them on screen
whether to send it, with a short message from the maintainer, **Send my save** or **Don't send**
(selected first). Nothing is sent unless they choose **Send my save**; the game asks only once per
request and remembers the answer in `/data/pokopia/save-request.txt`. Only the game's own save files
(the `account` folder of your profile's save) are sent, not the `profile.txt` with your PS5 profile name.
The maintainer keeps the save only to reproduce the bug, and it is removed with the rest of your reports
on request.

## What is not sent or kept

No console serial, PSN name, PS5 profile name, account ID, IP address or other network details, or
anything outside the port's own log. Saves only as described under save requests: when you say yes. The server stores no IP addresses. Reports, logs and screenshots are
kept so problems can be compared over time, and only the maintainer can see them. To have yours
removed, open an issue with the install ID from `/data/pokopia/install-id.txt`.

The reports use plain HTTP, because the port can't use the PS5's TLS library.

The code is in [`gfx-bridge/telemetry.c`](../gfx-bridge/telemetry.c).
