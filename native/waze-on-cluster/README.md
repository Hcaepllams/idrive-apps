# waze-on-cluster

The part of [Maps on cluster](../../apps/robertn_waze_cluster) that runs in
the background: it puts the CarPlay or Android Auto map on the instrument
cluster of a BMW with iDrive 7.

You don't install or use it on its own. The Store installs it with the
**Maps on cluster** app, and you control it from that app. Settings, what to
do if the map doesn't show, and how to send logs:
[Maps on cluster](../../apps/robertn_waze_cluster/README.md).

## For developers

Shows the CarPlay instrument-cluster map (Waze, Apple Maps or Google Maps),
or Android Auto's (Google Maps), on the instrument cluster of a BMW with an
iDrive 7 head unit (MGU). It runs as root tools on the head unit and is
driven from the HMI by the companion app
[robertn_waze_cluster](../../apps/robertn_waze_cluster).

Both send the cluster map only as H.264 video, with no map data, so this is
a video pipeline:

1. **Ungate the second display.** A patch of carplay, applied in its
   memory at start while `/usr/bin/carplay` stays as it ships, makes `KI_KOMBI_VARIANT` 7 resolve to a supported
   cluster variant, makes CarPlay start the cluster stream itself, and
   advertises the size the map is shown at ([patch/PATCH.md](patch/PATCH.md)).
   Another, applied in aapd's memory while `/usr/bin/aapd` and
   `/etc/aapd.conf` stay as they ship, does the same for Android Auto
   (PATCH.md "Android Auto"). Each is applied only where it is supported,
   and each on its own.
2. **Capture.** The phone sends the stream as RTP to the stock media-bus sink,
   AVB stream `media_transport.avb_streaming.15`; the render joins it as an
   extra receiver. It also listens on a local UDP port and a FIFO, which
   other sink patches can point at.
3. **Decode.** One decode thread depacketises RTP to H.264 Annex B
   (`src/rtp_h264.*`) and decodes it with the unit's Intel Media SDK / VAAPI
   on `/dev/dri/renderD128`, through any lost packets.
4. **Draw.** Each frame goes to the shared cluster renderer,
   [cluster-render](../cluster-render), as a video layer (`src/map_feed.*`)
   on its `map` target, and on `hud` when the map is shown there.

### Install and remove

The Store installs it with the app `robertn_waze_cluster`; it requires
`cluster-render` and `mgu-deploy` (`component.json`, `"requires"`).

**Install.** The deploy tool runs `patchd.js activate` as root. On a car
coded `KI_KOMBI_VARIANT` 7 (`high_4_1`, as the firmware's
`/run/variant/kombi` names it), or whose coding cannot be read (planned as
7),
with any carplay build whose edit sites the
patcher finds and verifies, it plans the patch in memory and arms
CarPlay's next start, on trial until it has run healthy on that car (see
Boot recovery), and never stops, kills or
restarts CarPlay: the Store shows a restart pending, the app `Status:
Patched after restart`, and one head-unit start runs CarPlay with the
patch. Over an earlier release's patch of `/usr/bin/carplay` it puts the
shipped file back in the same step; the earlier patch keeps running until
CarPlay next starts, which then applies the patch in memory, so no restart
is needed for it. It then does the same for Android Auto on any aapd build
it can plan: an earlier release's patch of `/usr/bin/aapd` and `/etc/aapd.conf`
goes back as they ship, and the patch is armed in aapd's memory. Where the
sites are not found or not recognised, or another tool's change is found
beside our own edits, it leaves everything as it is, and the app's Status
says why; bytes away from the sites do not count. On a car coded
otherwise it plans nothing, drops a patch planned for another coding and
puts an earlier release's patch back as it ships. On a cluster coded 9 or
10 CarPlay and Android Auto show the map themselves, and the app says
`Built in`; on 0 (no cluster display) or any other coding the map's
geometry is not known to fit, and it says `Not supported — no cluster
display` or `Not supported — this cluster`. A car software update that
replaces CarPlay or aapd leaves them running as they ship until the next
install or Patch. A patch you turned off with Remove patch stays off across
updates, car software updates and restarts, until you press Patch
(PATCH.md "Install-time activation", "In memory").

**Remove.** In the Store, remove the app, then the tool (refused while the
app is installed). `patchd.js deactivate` turns both patches in memory
off, reverts our edits to carplay, aapd and aapd.conf where an earlier
release wrote them and drops our backups; the deploy tool then removes this
tool's services and files. The next head-unit start runs the original
CarPlay and aapd.

### Using it

The app's **Patch** and **Remove patch** buttons, for CarPlay and for
Android Auto, apply and revert the patches through the root patch daemon
`patchd`. A change takes effect when CarPlay (or aapd) next starts: `patchd`
restarts CarPlay at once only where that cannot restart the head unit
(PATCH.md "Activation"); otherwise, and for Android Auto always (an aapd
started on its own gets no touch input), the app shows **Restart head
unit**.

**Never `systemctl stop` or `restart` carplay or aapd**: CarPlay dumps core
on SIGTERM, which restarts the head unit.

**Boot recovery.** If a patch keeps the head unit restarting, the boot step
stops arming CarPlay's patch in memory (and restores the original aapd)
before CarPlay (or aapd) starts: after three failed starts for a patch not
yet proven on that car, after five for a proven one, or, where the head unit
stays up, at CarPlay's first crash in one start for a patch not yet proven,
its second for a proven one. CarPlay comes back without
the map, its Status reads `Removed — head
unit kept restarting`, and its Patch button applies the patch again
(PATCH.md "Boot recovery"). A start in which CarPlay ran a healthy minute
counts as one that ended in order, with or without a shutdown record,
unless a crash restarted the head unit; so do the Store's restarts.
Android Auto's patch is removed at the first crash of the patched aapd,
and aapd is started again after every end, so Android Auto comes back
without the cluster map; the patch stays off until
its Patch button applies it, an update brings a newer patch, or a car
software update replaces aapd or aapd.conf (then it is tried again, on
trial).

To break a loop by hand: keep the phone from connecting (unplug it, or turn
off its Wi-Fi and Bluetooth), then over SSH run
`sh /var/opt/waze-on-cluster/current/woc-patch.sh off` (CarPlay: its next
start runs stock) or `... woc-patch.sh aa-revert` (Android Auto), and restart
the head unit.

**Android Auto.** **Zoom out** and **Zoom in** change the density the phone
is told (150-400 dpi, 180 by default; lower shows more map with smaller
text), and **Hide phone's turn card** crops Google Maps' turn card off the
top of the map. Each takes effect when aapd next starts.

**When the map shows.** The map comes up in the cluster's central map slot
at the stream's first non-blank picture and stays while the phone's
cluster stream is live. When the stream ends, stays blank for `blank_ms`
(10 s) or freezes for `freeze_ms` (10 s), the slot goes back to the
cluster's own content until the next picture. The render runs from boot and
decodes whether or not the map is shown, since the phone sends a keyframe
only when its stream starts: a render that missed the start shows nothing
until the phone reconnects. While cluster-render reports the map's target
parked, waiting or unavailable (the cluster shows other content in the slot,
the slot is locked, the HUD gives way to BMW's lists and pop-ups), or its host hides it,
one picture a second is made and none is sent; the newest goes the moment
the map is seen again, and is the first one the cluster writes (cluster-
render's `fresh_ms`) unless the cluster's target cannot wait for it (tiles
of the map a change uncovers there). With a cluster-render that does not
take `fresh_ms`, only a map its host hides counts as not seen.

**BMW's turn box.** While the map shows, BMW's CarPlay turn-by-turn box on
the cluster is hidden (cluster-render README, "Guide hold"). The app's
**Hide BMW's turn box** checkbox turns that off and on at once.

**Turn card.** The next manoeuvre (an arrow, the distance and the road),
the arrival time and the time left as an image layer over the cluster map
(`src/turn_card.h`): at the top of the map, on two lines (the default);
below the phone's position arrow and the street name it writes there,
compact (all on one line); or none. It shows and hides with the map, on
the map slot only (not while hosted, not on the HUD). The app's **Turn
card** sets where, kept in `turn_card_state_file`. Where the carplay
build allows it, CarPlay's patch asks the phone for the map alone, so the phone draws no turn card or arrival
time of its own there, and centres its car arrow in a narrow safe area
down the middle of the map, where every navigation app then puts it
(PATCH.md, Edit 4 "Safe area" and Edit 6). The arrows follow BMW's own: a
heavy white way to go, the roads not taken (a fork's other branch, the
motorway left, a roundabout's ring) grey. The text is antialiased Roboto drawn ahead of time
(`src/card_font.h`, `tools/card_font.py`; Apache License 2.0,
`LICENSES/Apache-2.0.txt`), with Latin, Greek and Cyrillic letters. A road
name in another script takes its letters from that script's pack in
`fonts/`, drawn ahead of time from Noto (`src/card_pack.h`; SIL Open Font
License 1.1, `LICENSES/OFL-1.1.txt`):

| Pack | Letters | Size |
|---|---|---|
| `card-ko.font` | Korean: KS X 1001's 2,350 Hangul syllables | 345 KB |
| `card-ja.font` | Japanese: kana and JIS X 0208's 6,355 kanji | 1.1 MB |
| `card-zh-hans.font` | Simplified Chinese: GB 2312's 6,763 hanzi | 1.1 MB |
| `card-zh-hant.font` | Traditional Chinese: Big5's 5,401 level 1 hanzi | 920 KB |
| `card-he.font` | Hebrew | 2 KB |
| `card-ar.font` | Arabic, Persian and Urdu letters | 19 KB |
| `card-th.font` | Thai | 5 KB |
| `card-ka.font`, `card-hy.font` | Georgian, Armenian | 4 KB, 6 KB |

A pack is mapped, read-only, the first time a road name has a letter of
its script, and only the parts of it drawn are read from the file; road
names in Latin, Greek and Cyrillic open none. A line's CJK letters come
from the Japanese pack where it has kana, otherwise from the first pack,
in the order of the region the last line that told one apart was in,
Simplified then Traditional Chinese then Japanese, that has them all.
Arabic letters are joined, a Hebrew or Arabic line is shown right to left
with its numbers left to right, and Thai tone marks over a vowel are
raised. Scripts that need a shaping engine (Devanagari and the other Indic
scripts, Khmer, Myanmar, Lao) are not drawn. A letter none of the fonts
has is a `?`, and a line that does not fit ends in an ellipsis.
`make build/host/turn_card_preview` writes every kind of card as one
picture, `scripts` the road names in each pack's script.

What it shows is the BMW navigation's next manoeuvre as the cluster's route
box has it, CarPlay's guidance included (`guidance = 1`): the tool reads
GuidanceEventList (SOME/IP 0xFB1B, event 0x8002) as uid 5000, the way the
HMI does, and only reads (`src/guidance_link.h`, `src/route_box.h`). Each
of its events is a kind (a turn, a fork, a roundabout, the destination, an
empty slot) and a direction: a turn's straight on, left, slight, sharp,
right or U-turn, a fork's keep left or right, a roundabout's exit (its angle
and number), the destination's side. Distances come in metres or
kilometres. A kind not seen on a drive yet (a ferry, a motorway entry) gets
a plain mark, with the distance and road still shown, and the log names its
number once, never the road. The box empties now and then while the
navigation guides (a route's start, a recalculation); the tool also reads
whether it guides (Guidance 0xFB1A: guidanceState, event 0x8002, for BMW's
own route, and guidingProvider, event 0x8015, for CarPlay's or Android
Auto's), and while it does the card keeps an instruction with no distance
(the way out) through those spells and one with a distance for 2.5 s
(`src/guided_card.h`). The arrival time, `HH:MM` in bold, over the time
left (`12 min`, `1 h 05`) in a segment of its own after a thin divider at
the card's right end (on the compact card the time left only where the
road still fits), is the destination's as the navigation has it
(Guidance's finalDestinationInfo, event 0x8005, `src/arrival.h`). Nothing
in it says whether its hour is the car's (CarPlay's is UTC until the phone
sends its time zone), so the card checks each payload, as it comes, against
the car's own clock (KombiIF's statusShowTimeDate) plus the time left, and
keeps the outcome until the next one: within 2 min, it shows
it; off by a time zone's whole quarter hours, it shows the car's clock plus
the time left; otherwise, or while the car's clock is not known, no
segment. The log has the event's length and the 26 bytes the card reads, in
hex (not the destination's position after them), and each change of the
check's outcome. The tool loads the unit's libvsomeip3 at run time, once
the card is on, so it starts on head-unit software without vsomeip 3 too.
Without a saved choice the card is at the top over CarPlay's map and off
over Android Auto's, which draws a turn card of its own: the map is the
phone's whose guidance the navigation shows (guidingProvider), or while
none does, Android Auto's while its stream is 1280x720 and CarPlay's
alternate screen is not connected. While the app sends a
manoeuvre (its **Show an example**), the card shows the app's until the
app sends `none`, or for 12 s at most (`src/card_choice.h`): the app's own
end does not come while its page is in the background.

**Where the map shows.** The app's **Show on** sets the cluster, the HUD,
both or neither (**Off**), at once. On the HUD the frames are scaled on the
head unit to the size shown (**Size**, 30 % to 85 % of the HUD's width, or
Standard, about 57 %), moved by **Position**, the corners rounded and a
night map's background made black, which the HUD shows as nothing. With
both, the HUD gets up to half the upload budget, only what it uses. The
HUD map steps aside while BMW's HUD lists and pop-ups show (never for route guidance),
unless **Keep HUD map over BMW's pop-ups** is ticked. **Own settings for
this driver** gives the driver profile in use its own copy of these
settings.

**Inside another app's scene.** An app that shows a scene file on a target
with `layers` 1 can host the map there (cluster-render PROTOCOL.md
"Hosting another target"), and so can an app that draws a target with
layers only, a cluster theme on the panel for example, with no scene file
(PROTOCOL.md "Hosting from layers", cluster-render releases after 0.8.1): the map
is then drawn only in the rect it names, scaled on the head unit to that
part of the picture, under the theme's layers (the map's layer is marked
as the hosted map, so cluster-render knows it). With
`hosted_vpp_scale = 1` the GPU does that scaling instead ("Experimental:
hosted_vpp_scale and always_packed" below). The app hiding its layers,
ending the host or exiting puts the map back on its own slot, and so does
any host whose place the map cannot be drawn in (its part misses the map,
or lands smaller than 64x32), a scene's host included. An app that
shows the map nowhere on one of its pages sends its host with `shown` 0
and `hide` (PROTOCOL.md "Hosting from layers"): the map is then hidden,
nothing of it sent, while the app's layers are drawn on that target and
no other app shows the map; without `hide`, `shown` 0 puts it back on its
own slot.

### Settings

Settings are in `waze-on-cluster.conf` (documented inline), which each
install writes anew. Besides it and the command line (the Android Auto
crop, PATCH.md), the service reads only the app's saved choices
(`/var/opt/waze-on-cluster/map.state.conf` and the turn-box setting) and
the opt-in settings in `/var/opt/waze-on-cluster/features.conf`. On the
cluster the map goes on its map slot, or into a hosting app's scene or theme.

`/var/opt/waze-on-cluster/waze-on-cluster.local.conf`, which versions up to
0.10.9 read, is not read; it stays on the unit for a downgrade, and the log
names it at each start.

### Map size and upload

cluster-render writes only the 64x64 tiles of a frame that changed. The
upload budget is cluster-render's: set it with `upload_kb_per_s` in
`/var/opt/cluster-render/cluster-render.local.conf` (cluster-render README,
"Upload budget").

The map covers the cluster's central map area, 1088x480 on the 1920x720
panel. The patch advertises exactly that, so `tex_size` must equal it.
`src_crop` takes part of a picture of one size and scales it to `tex_size`
(Android Auto's 1280x720 stream has its map in the top 1280x564).
`map_rect` draws the map stretched into a rect of the map slot.
`target_fps` (30) caps the frame rate; `picture_fps` (0: every frame) makes
at most that many pictures a second, which saves CPU when the phone sends
more than the cluster takes (set it to `target_fps` then). While another
app's layer on the cluster asks for upload bandwidth (cluster-render's
`others_fps`), the renderer writes the map at most at the rate it asks, 15
a second at the least, and the pictures follow; when that app hides its
content or exits, both go back to these settings. Nothing is written to
disk for it.
`always_packed = 1` sends fewer bytes for the same map ("Experimental:
hosted_vpp_scale and always_packed" below).

### Experimental: hosted_vpp_scale and always_packed

Two settings for a head unit that is short of CPU or of upload to the
cluster, for example while an app hosts the map in its own scene. Both are
0 (off) by default, and with 0 nothing changes.

| Key | What it does | When it helps | Cost |
|---|---|---|---|
| `hosted_vpp_scale` | While an app hosts the map and the HUD map is off, the decoder's VPP crops the host's part of each picture and scales it to the size shown, on the GPU. The CPU then copies and packs only that part and scales nothing. | A hosted map: the CPU neither copies the whole 1088x480 frame nor scales it. | VPP's scaling looks a little different from the CPU's. |
| `always_packed` | Every update of the cluster's map, in its own slot or hosted, goes as packed 4x4 colour blocks, never the exact picture. Only the blocks that changed are sent, at most 64 rects an update. The whole packed picture goes once when the map's layer starts (a new stream, a new size, a host moving it). A still map sends nothing. The HUD map is not affected. | Little upload to spare: about a third of the exact bytes, or less, for the same change. | A slightly softer picture: thin lines and small text show the 4x4 blocks. |

They can be used alone or together; with both, the GPU-made part is packed.

**Turning them on.** Add the lines to `/var/opt/waze-on-cluster/features.conf`,
which updates keep and earlier versions do not read:

```
hosted_vpp_scale = 1
always_packed = 1
```

They take effect when waze-on-cluster next starts (the next head-unit
start). A restart of the service applies them at once, but the map stays
blank until the phone connects again.

patchd moves any it finds in `waze-on-cluster.local.conf` to
`features.conf`, so a downgrade never meets them there.

**What they need.**
- Both: a waze-on-cluster whose `waze-on-cluster.conf` has the key. An older
  one does not read `features.conf` and sends the map as with 0.
- `hosted_vpp_scale`: only acts while an app hosts the map (cluster-render
  PROTOCOL.md "Hosting another target") and the HUD map is off. Otherwise
  the map goes as with 0.
- `always_packed`: a cluster-render whose hello has `always_packed`
  (PROTOCOL.md), `pan_blocks = 1`, and a map (or host's part) whose width
  and height are multiples of 4. waze-on-cluster reads the hello at every
  connection, so a cluster-render updated later is picked up when it
  reconnects.

**Checking they work.** In the log ("Logs" below):
- `decoder: VPP makes the output's WxH at X,Y as WxH (hosted_vpp_scale)`:
  the GPU makes the host's part.
- `render: map layer on ... every update packed (always_packed)`: the map is
  packed.

If one cannot be used, the log says why once, and the map goes as with 0:
- `decoder: VPP cannot make ...`: the part is an odd size, outside the
  frame, more than 8 times smaller than its rect, or VPP failed. That
  stream's pictures are scaled on the CPU.
- `render: always_packed: the map's WxH not packed, ...`: the size is not
  a multiple of 4, or cluster-render does not take it.

**Side effects of `hosted_vpp_scale`.**
- The freeze watch and the minute's tally judge a blank or frozen picture
  by the part shown, not the whole frame.
- A host moving the map, the map going back to its own slot when the host
  drops it, and the HUD map turning on all show the map from the phone's
  next frame.

**Apps that host the map** can turn these on for their users by writing the
lines into `features.conf`, never over a value the owner set. Remove the
lines when the app is removed.

Not yet measured on a car: the unit's VPP with a part, the packed picture
and the CPU and GPU cost. `waze-on-cluster.conf` has the details for each
key.

### Logs

For a report, use the app's **Logs** page (Maps on cluster README, "Logs
and reporting a problem"), or run as root on the unit
`sh /var/opt/waze-on-cluster/current/collect-logs.sh [-o <folder>]`: it
writes `woc-logs-<UTC date and time>.tar.gz` into the folder (`/tmp` by
default) and prints its path. The archive holds both tools' logs, the kept
journal, patchd's CarPlay and DLT lines and the DLT capture's own log
(`patchd-logs.json`), the status files, the patchers' state and the head
unit's restart records.
`kombi-net.txt` shows the head unit's link to the cluster (KOMBI), whose
display service the map needs, as it is when you press Save logs:
strongSwan's IPsec associations (`ipsec statusall`) and journal, the
kernel's IPsec counters, the head unit's sockets to the cluster, vsomeipd's
lines about services coming and going, and a ping of the cluster. Each
command only reads and is stopped after 5 s; SPIs, long hex runs and hex
dumps are left out. The cluster's fault codes are not read.
`incidents.txt` lists the tools' `INCIDENT` lines (each time the map was
lost), the boots and the time of the export, oldest first. Every file is
scrubbed before it goes in: VINs, MAC addresses, IP addresses outside the
car's own networks, Wi-Fi network names, phone and device names, keys and
tokens are replaced by tags (one address keeps one tag within an archive).
The coding image, core dumps and the deploy tool's tokens, credentials and
sources are left out.

- The render's log: `/var/opt/waze-on-cluster/log/waze-on-cluster.log`
  (and `.log.1`), in UTC.
- Its status, once a second: `/run/waze-on-cluster/status.json` (what the
  app shows) and `probe.txt` (the sources, the decoder, losses, timing).
- The journal service keeps in RAM, in `/run/waze-on-cluster-journal/`
  (10 files of 384 KiB), the tools' journal, the lines of carplay, aapd,
  recmgr and the crash handler, systemd's lines about any unit that starts,
  stops, is killed or fails, and the kernel's, without the high-volume
  lines that explain nothing (the firewall's blocked packets, Wi-Fi scans,
  audit records) and with a short summary of each boot's kernel log. Every
  30 s it adds a load line: the load averages, MemAvailable, the processes
  in D state and the 5 processes that used the most CPU.
- It writes the newest of those lines to `/var/opt/waze-on-cluster/journal/`
  only when they are worth keeping across a restart: shortly after a
  failure (an `INCIDENT` line, a crash or failure of carplay, aapd or one
  of the tools, a segfault or out-of-memory kill, a boot recovery step, a
  patch removed) and a minute later, and at each head-unit shutdown. Each
  write is one file `journal-<UTC>-<reason>.log` of at most 256 KiB: the
  last 10 minutes not written yet, lines that repeat with other numbers
  kept only 3 times. It keeps 16 files, 2 MiB at most, and removes the
  oldest of a shutdown before the oldest of a failure.
- **Save logs** keeps at most 5 archives in `/var/opt/waze-on-cluster/saved`.
  The Logs page serves them to a phone on the car's Wi-Fi hotspot, at the
  address it shows, while the page is open and for 15 minutes after a save.

### Processes

Each Node process costs the head unit tens of MB of RAM, so the tool runs
as few as it safely can, and native code where it can:

| Service | Runs | As |
|---|---|---|
| `waze-on-cluster` | the render (C++) | `hmi_5000` |
| `waze-on-cluster-patchd` | the patches and settings (`patchd.js`) and the DLT capture (`dlt_capture.js`) | root |
| `waze-on-cluster-recovery` | boot recovery's watcher (`woc-recovery`, Rust; `recovery.js` for each start's boot decision) | root |
| `waze-on-cluster-journal` | the journal keeper (`woc-journal`, Rust), from 10 s after boot | dynamic user |
| `waze-on-cluster-logs`, `-logs-fw` | Save logs, only while the Logs page needs them | dynamic user, root |

The DLT capture runs inside patchd: both run as root, and a failure of the
capture restarts the capture, not patchd. Boot recovery stays a process of
its own, so a hang, crash or out-of-memory in any other part can never
delay or stop it from recording a crash and turning a patch off. The journal
keeper stays unprivileged, so it never runs as root. A downgrade lays a
`waze-on-cluster-capture.service` that runs the capture on its own; while
that unit is installed or runs, it serves the capture and patchd doesn't.
The capture's own log is in Save logs' `patchd-logs.json` (`capture`).

### The patches

`patch/carplay_patch.js` and `patch/aapd_patch.js` (Node 8, no
dependencies) find their edit sites in the build and check them.
Their edits go into a plan that `preload/wocpatch.c` (`libwocpatch.so`,
preloaded into carplay or aapd) applies in memory; aapd's reads of
`/etc/aapd.conf` open a copy of it with the cluster geometry, in `/run`,
which needs no site in aapd. Android Auto needs the four sites that turn
the cluster display on, size it and start the map; a build where the
place the map is asked for again as the phone reconnects is missing or in
a form the patch does not know is patched without it. Neither file on `/` is
written but to put back a patch an earlier release wrote, from verified
backups, by atomic rename. The install patches any build whose sites are
all found and verify, on trial until it has run healthy on that car; no
list of builds decides it. Edits and sites:
[patch/PATCH.md](patch/PATCH.md).

`woc-patch.sh` (in `/var/opt/waze-on-cluster/current/`) is the shell path,
for reading the patches' state and undoing them without the app:

| Command | |
|---|---|
| `status`, `aa-status` | what is on disk |
| `probe` | where the edit sites are in a carplay binary and whether it is patchable, without writing |
| `aa-probe [<file>]` | the same for aapd (`/usr/bin/aapd` by default) |
| `verify` | whether carplay's patch is complete |
| `off`, `aa-off` | turns carplay's or Android Auto's patch in memory off: the next start runs stock |
| `revert [--force]` | restores the original carplay where an earlier release patched the file; `--force` over another build (a firmware update) |
| `aa-revert [--force]` | restores the original aapd and aapd.conf where an earlier release patched them |

It remounts `/` read-write only for the write.

### Building and testing

```sh
make test                         # host tests
make test-preload                 # libwocpatch.so against a test program, with the unit's toolchain in Docker
make test-x86                     # the C++ tests with the unit's toolchain in Docker (SSE2 paths)
make target                       # build/target/waze-on-cluster and woc-aa-relays in Docker, imports checked
make test-firmware ROOTFS=<dir>   # DLT capture against the unit's own dlt-daemon in Docker
```

`CR` names cluster-render's tree, `../cluster-render` by default; it also
gives the log, the config, the unit's ABI tools and the build image. The
target builds in Ubuntu 18.04 (gcc 7.5, glibc 2.27) against link-only stubs
of the unit's libmfx, libva, libva-drm and IAS AVB bridge
(`abi/*.symbols`).

The repository carries no BMW binary. The patch tests take copies of the
unit's files: `CARPLAY_BIN` (carplay 22.28.3), `CARPLAY_BINS` (other
carplay builds, separated by `:`), `AAPD_BIN` (aapd 22.39.3),
`AAPD_CONF` and `AAPD_BINS` (other aapd builds, separated by `:`); tests
that need one are skipped without it. `test-firmware` takes `ROOTFS`, an
extracted root file system of the unit.

### License

GPL-3.0-or-later (`LICENSE`). `abi/include/mfx/` is a subset of the Intel
Media SDK headers under the MIT license (`abi/include/mfx/LICENSE`).
Third-party files keep their own licenses.
