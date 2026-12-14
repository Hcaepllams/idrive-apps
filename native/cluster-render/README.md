# cluster-render

Cluster renderer draws apps' content, such as the
[Maps on cluster](../../apps/robertn_waze_cluster) map, on the instrument
cluster and the head-up display of a BMW with iDrive 7 or iDrive 8.

You don't install or use it on its own. The Store installs it with the apps
that need it, and there is nothing to set up. If something an app draws doesn't
show, follow that app's instructions; for Maps on cluster, see
[If the map doesn't show](../../apps/robertn_waze_cluster/README.md#if-the-map-doesnt-show).

## For developers

The one renderer every app on a BMW iDrive 7 or iDrive 8 head unit (MGU)
draws through on the instrument cluster and the HUD: maps and video,
widgets, overlays, 2D and 3D, and whole-cluster content. Apps and native
producers are its clients ([PROTOCOL.md](PROTOCOL.md)); it is the head
unit's one custom RAMSES participant and display client (Dcsm2 on
iDrive 7, RAMSES 27's DCSM on iDrive 8, "iDrive 8"), shares the display
slots between its clients, and spends one upload budget for all of them.
`kit/` is the pixel path it shares with producers that prepare frames.

| Part | What | Who links it |
|---|---|---|
| `kit/` | the pixel path: 4:2:0 atlas, dirty tiles, packed blocks, SIMD conversion and rounding, pacer, frame clock, map geometry | the service, and any producer that prepares frames |
| `src/` | the service: slot arbitration, the layer stack, layers, the upload governor, the iDrive 7 and iDrive 8 backends, the socket | — (one process, `hmi_5000`) |
| `include/`, `client/` | the C++ client and protocol, `libcluster_render_client.a` on the unit | native producers |
| `js/cluster_render_client.js` | the Node 8 client | OAP apps |
| `js/cluster_render_text.js`, `include/cluster_render/text.h`, `client/text.cpp` | the text helper, for both clients (PROTOCOL.md "Text") | apps that draw text |
| `dcsm/`, `abi/`, `tools/`, `docker/` | the Dcsm2 client ([dcsm/DCSM.md](dcsm/DCSM.md)), the units' RAMSES 19, RAMSES 27 and vsomeip ABI ([abi/ABI.md](abi/ABI.md), [abi/ABI27.md](abi/ABI27.md)), the ABI checks and the unit's toolchain | the service's build |

Frames cross a socket: a whole 1088x480 video frame is 783 KB. An app's
content is made of the layer kinds and assets below, or, on a target that
takes them, a whole scene file a root install put in place ("Layers").

### Clients

- **Native producers** link `libcluster_render_client.a` and include
  `include/cluster_render/client.h`.
- **OAP apps** copy `js/cluster_render_client.js` into their sources (Node 8,
  only the `net` and `events` builtins). The installed copy is
  `/var/opt/cluster-render/current/cluster_render_client.js`.
- **Text:** `js/cluster_render_text.js` (installed beside the client) and
  `include/cluster_render/text.h` (in `libcluster_render_client.a`) send a
  font's atlas and table once and draw strings from it in text layers,
  laid out by the service; a change of string is one message of the
  string (PROTOCOL.md "Text").
- Any other language speaks [PROTOCOL.md](PROTOCOL.md) over the socket.

A client needs only the socket's group, `tm_oap_app`, which every OAP app
has: no participant, no Dcsm2 client and no `hmi_5000`. A tool or app that
draws through the service requires `cluster-render` in its catalog entry
(`"requires"`).

`js/showcase.js` puts content of every layer kind on a target through the
service and prints every event: a 3D cube in a mesh layer the renderer
turns, plasma in an effect, labels in text layers (one of them a line of
82 characters, one changing ten times a second), a
needle, an alert and a video:

```sh
node showcase.js [--socket PATH] [all|cube|text|needle|plasma|alert|video|glow] \
    [--target panel|map|hud|guide|widget] [--size WxH]   # iDrive 8's map: --size 874x749
```

`js/example_gauges.js` is a small custom cluster built only from layers, to
copy from: a background a shader draws, two dials sampling one mipmapped
asset, two needles the renderer turns, and a seven-segment readout over an
`r8` font. It prints the bytes it sends while idle (none), while the
needles sweep (one message each, once) and while new values come 4 times a
second (about 1.2 KB/s), and what the service wrote for it:

```sh
node example_gauges.js [--socket PATH] [--target panel] [--phase-ms 10000]
```

### Targets

A **target** is one slot with one scene. On iDrive 7:

| Target | Slot | Size | Where |
|---|---|---|---|
| `map` | 0x100 | 1088x480 | the central map area, under the gauges |
| `panel` | 0x203 | 1920x720 | the whole cluster, over the gauges |
| `hud` | 0x323, or 0x373 | 800x480, or 480x240 | the head-up display |

**The HUD.** The F Series HUD (seen on a 1 Series F40) is slot 0x373,
480x240, its pop-ups in 0x371 and 0x372. The KOMBI lists the slots of both
HUDs, enabled (status 1 or 2) for the HUD the car has and disabled (status
0) for the other. With `hud_slot = auto`, the default, `hud` starts on 0x323
and moves to 0x373 for the rest of the run once the slot table has reported
0x373 enabled and 0x323 disabled or not listed for 10 s on end. A report of
0x323 enabled first, or `hud` shown there, keeps it on 0x323 for the run
(logged once: `target hud: stays in slot 0x323 for the rest of the process,
no move to 0x373: ...`), so it never moves back and forth, and a standard
HUD's car is as before. When it moves:

- the log has `target hud: moves to its alternate slot 0x373, 480x240, yield
  slots 0x371,0x372, ...` once, and `client N (...): closed: target hud is
  480x240 in slot 0x373 now` for each client with anything on `hud`, or
  with nothing yet after its hello;
- those clients connect again, and their `hello` says `hud:480x240`. Lay
  out from the hello's size after every hello;
- the status's target line reads `target hud: slot 0x373 scene 0x1000400
  480x240: ... (auto: moved from 0x323)`. Before the move it ends in
  `(auto: 0x373 480x240 once the slot table has it enabled and 0x323 not)`,
  and that goes once 0x323 is reported enabled. The slot lines (`slot 0x373
  status 1: ...`) show what the KOMBI reports.

What is set in the local conf is taken as it is, with no move: a
`hud_size` or `hud_yield_slots` of other values than 800x480 and
0x321,0x322 keep `hud` on 0x323 as before `auto`, `hud_slot = 0x373`, `hud_size =
480x240` and
`hud_yield_slots = 0x371,0x372` force the F Series HUD, and `hud_slot =
0x323` the standard one. `hud` takes no other slot. `hud_slot = auto` need
not be in the local conf (it is the default); there, a cluster-render from
before it would leave the HUD out.

iDrive 8's targets are in "iDrive 8". The service's `hello` event names the
targets and their sizes.

### Arbitration

Every client's layers on a target are drawn in that target's scene.

- **Order.** Every layer is drawn at once, bottom to top by class
  (ambient, content, overlay, alert), then the client's `z`, then the newest
  on top. A layer marked `exclusive` hides the layers below it while it is
  drawn, from the flush after its first write went; they are suspended, not
  removed, and come back when it goes.
- **Slots.** A target is requested while at least one visible layer has
  content (or is `prewarm`) and released when none has for
  `<target>_linger_ms` (`map` 0, `panel` and `hud` 3 s), after a fade-out.
  A client that comes back within the linger is shown at once.
- **Preloading** (iDrive 7). While a layer on a target has `preload` 1,
  visible or not, the cluster keeps the target's scene loaded without
  showing it (`loaded`), and the service keeps drawing into it. A layer
  that then wants the target is shown with no load of the scene, which
  otherwise takes the cluster a moment before anything shows. When nothing
  wants it any more, after the linger, the scene goes off screen and stays
  loaded; with no `preload` layer left, it is released. A loaded scene is
  not on screen: its slot shows other content. While `panel` is shown the
  cluster takes the stock HMI's media widget (slot 0x200) off screen, and
  puts it back as soon as `panel` goes off screen, before its scene is
  released (seen on the car). On iDrive 8 `preload` has no effect.
- **Fades.** A target's video and image layers fade in over `fade_ms`
  (250) once it is shown and out the same way when nothing wants it. Effect
  and mesh layers do not fade. A layer a client drops, or whose client goes,
  goes at once.
- **Other content.** The KOMBI shows one content per slot; a later one waits
  behind it (`parked`). Content of the stock HMI or another app is waited
  for, unless the layer has `contend` 1: then the service asks for the
  slot again after the stock HMI takes it, and on `map` takes the slot from
  the stock map (`map_take_over_stock`). Each `target` event says the
  target's state and who holds the slot (PROTOCOL.md "Service to client").
- **Warnings** (iDrive 7). During a warning or with a door open, the cluster
  locks a group of slots (the middle, the right side or the HUD), takes
  everything in it off screen and keeps what it has loaded. A shown target
  taken off by a lock (or a parked `contend` one) keeps its scene loaded
  and stops drawing; nothing is asked for while the slot is locked. When
  the slot unlocks, the scene is put back at once, so it can show before
  the stock HMI's, and drawing resumes once it shows. If the cluster
  refuses that or has dropped the scene, it is asked for in full. So is a
  scene locked out for over 3 minutes, or when the cluster stops answering
  heartbeats. If the stock map still shows first, `map` takes over from it
  at once, then on its usual steps.
- **The HUD** and **giving way.** `hud` gives way while the stock HMI shows its lists on the
  HUD (0x322: the media source list, playlists, recent calls) or its
  pop-ups (0x321: calls, apps' pop-ups such as Traffic Camera Information,
  the xOffroad and M Drift widgets), and comes back `hud_yield_ms` (1500)
  after they go; never for route guidance. A layer with `yield` 0 keeps it
  shown over them. On the standard HUD, `hud_yield_slots = 0x322` gives way
  to the lists alone (it keeps `hud` on 0x323, "The HUD").
  `map` gives way the same way
  while the cluster shows BMW's assisted driving view (slot 0x111), as the
  stock map does, and comes back `map_yield_ms` (1500) after it goes;
  `map_yield_slots =` (empty) in the local conf keeps it shown under the
  view.
- **Guide hold** (iDrive 7, `guide_hold = 1`, the default). While `map` is
  shown and the stock HMI's CarPlay turn box (content 0x01000310) is in its
  slot (0x105 or 0x103, found by itself with `guide_slots = auto`), the
  service covers that slot with an empty scene, so the box is hidden while
  the map shows. BMW's seat-belt warning takes priority. The hold resumes
  when the warning clears and the box returns. A layer on `map` with
  `guide_hold` 0 keeps the box shown.
  A car that needs a fixed slot sets `guide_slots = 0x103` (or any slot) in
  `cluster-render.local.conf`.
- **Scene ids** come from `scene_ids_allowed`: `map` 0x010004f0, the guide
  hold 0x010004f1, `hud` 0x01000400 and `panel` 0x010004f8. When the KOMBI
  refuses the panel's id as unknown, the panel falls back to
  `panel_fallback_scene_id` (0x01000400, the HUD's) until the service
  restarts; `hud` and such a panel are never shown at once.
- **Restarts.** On iDrive 7, if the service dies, the KOMBI drops its
  content within about 10 s (its per-client watchdog) and systemd starts
  the service again; clients reconnect by themselves and send their layers
  again ("Lifecycle").
- **Start-up** (iDrive 7). When the KOMBI's display service comes up, the
  first request waits until the KOMBI reports the stock HMI's content
  mapped, 10 s at most: a request racing the KOMBI's own first fetches can
  be accepted and never fetched. When the service restarts with the car
  running, the KOMBI already shows the HMI's content and the request goes
  at once.
- **Stalled fetches** (iDrive 7). A fetch the KOMBI accepts and does not
  complete within 5 s, or a request after one that gets no answer, is asked
  for again on the retry steps. So is a fetch the KOMBI keeps failing while
  it holds none of the service's other scenes, as after the KOMBI restarts
  with the head unit. From the second in a row the scene is published again, and every third in a row
  the service reconnects to RAMSES, at most once a minute. Each is logged
  as an `INCIDENT` line.
- **Hidden map area** (iDrive 7). The KOMBI hides the map's area whenever
  a content it remembers in that slot is unmapped, even while ours is
  shown there: after a head-unit boot, a navigation map the HMI asks for
  before it is ready fails to load, its unmap hides the area, and the map
  shows black while the KOMBI still reports it shown. When content that
  is not ours is unmapped within 60 s of a failed fetch (and not fetched
  since) and the shown map's slot lists it, the map is unmapped and mapped again (no
  fetch), which shows the area again; logged as `INCIDENT` lines.

### Upload budget

Every head-unit participant shares one link to the KOMBI, and too much
upload makes the cluster drop scenes. Every layer of every client writes
within one budget (`src/governor.h`, `kit/upload_pacer.h`):

- The cap starts at the ceiling: `upload_kb_per_s` (5500 KB/s), or the
  remembered ceiling below it. When the link shows congestion (a shown
  scene removed, heartbeat replies stalling or slow, the display not
  taking data, refused or slow flushes) it
  steps down by 500 KB/s, to 2000 KB/s at the least, and recovers slowly, up
  to the ceiling. A shown scene the KOMBI removes while the cap is above
  4000 KB/s lowers the ceiling for the rest of the drive. Clients get a
  `budget` event when the cap changes.
- **Link loss.** The display service gone with a target shown, within 5 s
  of heartbeat replies going silent while writes went, and not back within
  2 min of the head unit awake, counts as a removal at the cap (the cap
  before a step down with no removal in the 30 s before the loss: the
  link slowing as the KOMBI stops is the same loss). On the car
  the KOMBI then stopped answering the head unit until the next drive. A
  switch-off (heartbeats silent with nothing being written, or the head
  unit asleep) and a KOMBI that restarts (back within 2 min) are not
  counted. A loss still waiting when the service stops (the head unit
  restarted by hand) is kept in `upload-ceiling.lost` beside the remembered
  ceiling and counted at the next start within 10 min.
- **Remembered ceiling.** A removal also lowers the ceiling for later
  drives to one step below the level it came at, kept in
  `/var/opt/cluster-render/state/upload-ceiling`. After 3 clean drives at
  it (each with a target shown 10 min in all and no removal) the next drive
  tries one step higher, and keeps it if that drive is clean; a removal
  there keeps the old ceiling and starts the count over. A firmware update
  forgets it. `upload_kb_per_s` set in the local
  conf is the ceiling, and the remembered one is not used.
- **What the log keeps.** One `INCIDENT` line each time a shown target is
  lost (why, the cap and ceiling, how long it was shown) and when it is
  back (put back after a lock, asked for in full, or shown again by the
  cluster). On a removal, and when the display service goes away while a
  target is shown, the 30 s before it second by second: KB written, budget
  holds, offer-to-flush time and the deepest TCP send queue on the head
  unit with its peer; once a minute, a summary of the same. With them, on
  iDrive 7:
  - The TCP connection the writes go over (the one whose send queue held
    the most in a second of writes), read from `/proc/net/tcp` every
    100 ms while writes go (`src/link_probe.h`): how low its queue came,
    how long it went without draining to 16 KB, its retransmission
    timeouts in a row, time with a window probe pending, and its
    congestion window.
  - The head unit's TCP segments retransmitted (`/proc/net/snmp`).
  - The slowest reply to a DCSM heartbeat.

  A second with a sign a healthy link does not show is evidence that the
  link to the display falls behind (3 points, as a heartbeat silence; two
  within 30 s step the cap down): a heartbeat reply of 500 ms to 1.5 s
  (14-40 ms on a test unit at full upload; slower ones are left to the
  heartbeat silence), a retransmission timeout on that
  connection, or window probes pending 500 ms or more in the second.
- Within the cap the top layers write first. A video frame whose exact
  write the budget cannot cover (on the HUD: while the cluster's writes
  wait, below) goes as packed 4x4 blocks (with `pan_blocks`), the exact
  picture follows when the budget allows, and only the newest frame waits.
- **Map updates.** A map can ask for smaller uploads with `map_updates` 1.
  The service keeps at most one waiting shared slot and releases superseded
  pictures without copying them. It trims exact writes to changed bytes,
  subdividing small regions along 32-pixel luma and 16-sample chroma
  boundaries when the savings cover the extra writes. A direct 1088×480
  map compares each packed update with its destination buffer. When cheaper
  it sends a table of distinct 4×4 blocks and their indices in that same
  buffer. This preserves the packed colours and detail. A refused map shader
  falls back to direct blocks. A whole exact refresh can span several
  flushes while the packed picture stays visible. At 30 fps the map leaves
  at least 16 ms between ordinary writes even when a deadline was missed.
- **Always packed.** A video layer sent with `always_packed` 1 (optional,
  PROTOCOL.md; only to a service whose hello has `always_packed` 1) writes
  every update as packed 4x4 blocks, never the exact atlas, for about a
  third of the bytes. Updates are planned as exact ones (the tiles,
  `dirty_threshold`, `settle_ms`), and only the blocks in them that changed
  are written, in place, in at most 64 rects. The whole packed buffer goes
  with the layer's first write in a scene and after a failed write; a still
  picture writes nothing. waze-on-cluster's `always_packed` key uses it
  (its README, "Experimental: hosted_vpp_scale and always_packed"). Layers
  without it write as above.
- **Bandwidth for a layer.** A layer sent with `others_fps` (PROTOCOL.md
  "Bandwidth for a layer"; only to a service whose hello has `others_fps`
  1) holds every other client's videos to at most that many writes a
  second, 15 at the least, while it is shown, so a client drawing its own
  cluster gets the bandwidth a map at 30 a second would take. The hold
  ends as soon as the layer is hidden, waits, goes or its client goes, and
  nothing of it is kept. The held clients get an `fps_cap` event; the
  status lists who asks.
- **Fresh frames.** A video layer sent with `fresh_ms` (PROTOCOL.md; only
  to a service whose hello has `fresh_ms` 1): when its target is written
  again after being off screen, a frame of the layer from before waits up
  to that long for a newer one, and only that frame waits; the target's
  other layers are written as usual. waze-on-cluster uses it so a map seen
  again is drawn with its newest picture first.
- **The HUD's share.** While `hud` has a layer, its layers and assets write
  from up to half of the budget, only as much as they spend; what the HUD
  leaves goes to the cluster. With the cluster idle the HUD gets the whole
  cap. Together they never exceed it. A new HUD video frame (with
  `pan_blocks`) goes as packed blocks while the cluster's side of the budget
  is in debt, and exact otherwise, so a moving map on both keeps the HUD at
  its rate and leaves the cluster most of the cap.
- Video tiles wholly covered by opaque layers drawn above them are not
  written while they stay hidden (`src/occlusion.h`). Opaque means a video,
  or an image where its pixels have alpha 255, drawn unturned, unanimated
  and at full opacity, not fading; effect and mesh layers never cover.

`cluster-render status` and `/run/cluster-render/status.txt` show the cap,
why it is what it is, and the remembered ceiling.
`/run/cluster-render/counters.txt` holds the bytes, frames and budget holds
every layer has written since the start (`upload: bytes=… frames=…
holds=…`), rewritten each second something is written, for the upload's
rate a second.

### Stage timing

`/run/cluster-render/stages.txt` shows where the video layers' uploads
spend their time, in windows of 10 s. It holds the last 30 windows that had
any upload or flush, oldest first, a blank line between them, and is
rewritten as each window closes. It lives in RAM and "Save logs" collects
it with the other files of `/run/cluster-render`. A window:

```
window: unix=1797606266 ms=10000 frames=287 writes=290 bytes=31457280 loop_cpu_ms=1734
take: n=287 wall_mean=812 wall_p95=1203 wall_max=2101 cpu_mean=800 cpu_p95=1190 cpu_max=2080
tiles: n=290 ...
pack: n=12 ... pool_mean=4100 pool_p95=5200 pool_max=6020
```

- `window:` the time of day it closed (`unix`, seconds), its length in ms,
  the new frames and the writes (frames, settled tiles, the exact atlas
  coming back) that flushes carried, their bytes, and the CPU time of the
  service's loop thread over the window.
- One line a step that ran in the window: `n` samples, then the mean, 95th
  percentile and largest of their wall time (`wall_…`) and of the CPU time
  of the loop thread they ran on (`cpu_…`), all in µs. The 95th percentile
  is taken from the window's first 4096 samples of a step; the count, mean
  and largest from all of them.

| Step | What it times |
|---|---|
| `take` | copying a frame into the layer, rounding its levels on the way (one pass): out of its shared slot when the layer stages it, or out of the client's message or slot when it arrives |
| `tiles` | comparing the frame with what the buffer holds, 64x64 tile by tile, and planning the write (whole, rects, quiet tiles); also the packed picture's comparison and held tiles' check |
| `trim` | narrowing a map's planned rects to the bytes that differ (`map_updates`) |
| `pack` | packing 4x4 blocks: the picture's blocks on the loop thread and two helpers, or with `always_packed` finding the blocks that changed and packing those; `pool_…` is the CPU time of every packing thread together |
| `map` | the map's block dictionary and its diff with the bank written before (`map_updates`) |
| `write` | handing the rects to the renderer (`setData`), each rect's rows gathered first |
| `stage` | a layer's update once its frame clock and the budget let it go, the steps above included (`take` only for a frame from a shared slot); updates that find nothing to write count too |
| `flush` | every target's flush to the display, all its layers' writes together |

Timing costs a few clock reads a step and is always on.

### Layers

| Kind | What the client sends | What the service does |
|---|---|---|
| video | 4:2:0 atlases (`w*h*3/2` bytes) | one persistent buffer; only 64x64 tiles that changed past a noise filter are written, settled after `settle_ms`; packed 4x4 blocks for motion the budget cannot cover; newest frame only |
| image | RGBA rectangles that changed | one persistent RGBA8 buffer, written in those rectangles at most `fps` a second |
| effect | a fragment shader (GLSL ES 1.00, or 3.00 with a vertex shader of its own), uniforms (arrays too), binds to assets, its blending and colour mask | a quad drawn by it; `u_time` at `time_fps`, or from the renderer's own clock |
| text | a font once (an `r8` atlas and its glyph table), then strings | the line laid out (advances, kerning, alignment, UTF-8), two triangles a glyph in vertex buffers the scene keeps, rewritten in place when the string changes, at most 30 times a second within the budget; up to 256 glyphs a layer |
| mesh | parts: shaders, geometry (`M`), transforms, uniforms, binds to assets, each part's depth test, blending and colour mask | a render pass of its own over its rect, with its own perspective or orthographic camera; geometry replaced at most once a second within the budget; depth cleared, never colour |

Beside the layers:

- **Assets:** RGBA8, R8, `etc2rgba` or `etc2rgb` textures a client uploads
  once and its effect layers and mesh parts on the same target sample, such
  as a glyph atlas or sprites. Not drawn, so they never make a target
  wanted. A compressed asset is sent whole once: a 2048x1024 atlas takes
  2 MiB as `etc2rgba` and 1 MiB as `etc2rgb`. On iDrive 7 the KOMBI draws
  `etc2rgba` atlases up to 2048x2048 on the cluster and the HUD
  ([TEST-ETC2.md](TEST-ETC2.md)); `etc2rgb`, and both on iDrive 8, have not
  been tried on a car. `tools/etc2_test/etc2_encode.py encode IN.rgba W H
  OUT.etc2 [etc2rgb]` encodes them. Which format to use: PROTOCOL.md
  "Choosing a pixel format"; artwork sent once animates with no more pixels
  sent: PROTOCOL.md "Animating preloaded assets". An asset sampled with
  mipmaps has its mip levels, made by the service for `rgba8` and `r8`
  and sent with a compressed one; its sampler may mirror, wrap each axis
  its own way and sample anisotropically (PROTOCOL.md "Mipmaps and
  samplers").
- **Shared values:** a client's float or vector that uniforms of its layers
  and mesh parts follow, set or animated once for all of them, which the
  display holds once, so they never drift apart (PROTOCOL.md "Shared
  values").
- **Canvases:** a client's off-screen pictures (render targets): its
  effect and mesh layers draw in a canvas in passes of its own, and its
  layers on screen sample it as an asset. A canvas may have a depth-stencil
  buffer of its own, the one place stencil tests are offered, and may be
  drawn once and again only when what is in it changes, for artwork the
  display then keeps; one drawn each frame is skipped while nothing shown
  samples it. Its pixels are premultiplied: sample it with `blend`
  `premultiplied` (PROTOCOL.md "Canvases").
- **Render state:** an effect layer or mesh part blends by a preset
  (`alpha`, `add`, `none`, `premultiplied`, `max`, `min`, `subtract`) or
  by its own factors and operations, writes only the colour channels it
  names, and a part tests depth its own way (PROTOCOL.md "Render state").
  Every value and shader is checked before the display sees it; a shader is
  at most 64 KB.
- **Several videos:** clients have up to 8 video layers together, and the
  display holds the buffers of at most two. Past two, the videos on a
  target drawn unturned, at their frame's size and at even x and y are
  composed on the head unit into one video; a turned, scaled or odd-placed
  video always takes a buffer of its own (PROTOCOL.md "Client to service").
- **Turns:** video, image and effect quads rotate and scale about a pivot
  (a needle).
- **Animations:** keys the renderer plays by itself on a quad's rotation,
  offset and scale, a part's pose, a mesh camera, or a uniform, linear,
  stepped or eased (`ease_in`, `ease_out`, `ease_in_out`, `smooth`); nothing
  is sent per frame.
- **Cube maps:** an asset of six square faces a shader samples by direction,
  for reflections, skies and lit gauge bezels (PROTOCOL.md "Cube maps").
- **Draw modes and instances:** a mesh part draws triangles, a triangle
  strip, lines, a line loop or points, and its geometry up to 256 times in
  one draw by `gl_InstanceID` (PROTOCOL.md "Draw modes and instances").
  Instances are on as shipped on iDrive 7, whose cluster draws GLSL ES 3.00
  and instanced draws; `instancing = 0` in `cluster-render.conf` turns them
  off, and with them the GLSL ES 3.00 shader for distance-field text. On
  iDrive 8 they are off (`id8_instancing = 0`): whether its cluster draws
  them is not known.
- **Part hierarchies:** a mesh part can follow another part or a pivot that
  draws nothing, so one animation turns a whole assembly (PROTOCOL.md "Part
  hierarchies").
- **Scene files** (PROTOCOL.md "Scene files"): on a target with
  `<target>_scene_files` 1, a RAMSES scene file and its resource files,
  authored beforehand, loaded as the target's whole scene and changed live
  by edit lines (`--hide`, `--rotate`, `--uniform`, `--set`, ...); an
  animation sequence saved in the file is started (`--play`) or shown at
  its end (`--skip`) by one line, the renderer interpolating it at the time
  the service sets once a tick (PROTOCOL.md "Playing a file's
  animations"). Taken
  only from under `/var/opt/`, owned by root and writable by no one else,
  with the SHA-256 the client gives. With `layers` 1 the target's layers
  are drawn over the file (RAMSES 19 only), and the scene may host another
  target's content (PROTOCOL.md "Hosting another target"), with an
  optional edge: the hosted picture's top and bottom rows drawn on past its
  rect, blurred and darkened, for a picture shorter than the shape it shows
  in.
- **Hosting from layers** (PROTOCOL.md "Hosting from layers"): an app that
  draws a target with layers only, a cluster theme on `panel` for example,
  hosts another target there with no scene file (`host` with `into`): the
  hosted picture (Waze's map, for example, which marks its layer `hosted`)
  is drawn at the rect it names, just under the app's lowest drawn layer
  (over it when that one is exclusive), so its frame and readouts sit over
  it. The picture goes back to its own target while none of the app's
  layers over the rect is drawn, the panel is not on screen, or a scene
  hosts it, and when the app ends the host or exits. A host sent with
  `hide` and `shown` 0 hides the picture while that target is on screen
  with a layer of the app drawn there, instead of putting it back on its
  own slot under the app's layers; any app's shown host wins over it. Of several apps
  hosting the same target into one target the one drawn highest over the
  picture wins, so a background app's early host loses to the visible
  theme; across targets the one holding it keeps it while it can, so a
  host on another target waits (the service cannot tell which screen the
  driver wants: an app first on another screen keeps it there); the
  `hosting` event tells each whether it is live and why not. Both
  backends.

Each target's changes are flushed together once a tick, so the cluster never
shows a half-written frame: a video or exclusive image left half written
holds its target until its whole rewrite goes.

### Lifecycle

- `cluster-render.socket` listens from boot; the first client starts the
  service. Clients reconnect by themselves (0.25, 0.5, 1, then every 2 s)
  and make their assets and layers again with their last settings, images
  and assets sent whole, a video layer's last frame sent whole.
- A client's layers go with its connection, then its assets. A video layer
  whose frames (or repeats) stop for `stall_ms` stops wanting its slot.
- On SIGTERM every target is released.

### Shader pacing

On iDrive 7 the KOMBI's renderer runs under a watchdog that restarts the
cluster and the HUD when one pass of its render loop takes 1.2 s. Uploads
and scene changes are spread over its frames, but each app shader it has not
had since its display service came up is compiled inside one pass, and
compiled shaders stay until it restarts. Many new shaders at once (a theme
of dozens of pieces, each with a shader of its own, or every scene mapped
again after a restart) add up to one long pass. cluster-render therefore
lets up to `shader_burst` (16) new shaders reach it at once, then one every
`shader_pace_ms` (125 ms) across targets: an app with up to a burst of
shaders of its own shows at once, and a layer or mesh part bringing one past
that waits its turn (`a new shader waits its turn on the display`). A layer
whose shaders the KOMBI already has goes at once. A new shader goes into a
target's scene only while the KOMBI fetches it or has it; what goes in
while it fetches counts against the burst until it has it, and if the fetch
fails the layers that brought it wait their turn again for the next.
When the display service goes away the scenes go too, and they are published
again the same way. `shader_pace_ms = 0`: no pacing. Nothing is refused:
pacing only spreads new shaders out. A single shader too costly to compile
or draw is left to the loss guard, which counts a layer's paced arrival as
its app's change.

### Loss guard

An app's layers too heavy for the KOMBI make it restart 1-3 s after they
reach it (iDrive 7, seen on the car): the cluster and the HUD go dark, the
display service (Dcsm2) goes away and comes back 8-60 s later, and the same
layers are mapped again. The loss guard (`src/loss_guard.h`) keeps such an
app off the display so the loop ends, while the other apps keep drawing:

- **Suspects.** When the display service goes away, an app is a suspect
  when, within `loss_guard_window_ms` (10 s) before it, a target it draws on
  (a visible layer or a scene) was mapped (or fetched for a preload), or it
  made a layer, asset, canvas or scene on a target asked for, or sent a
  layer's first content. Every target is mapped again when the display
  service comes back, so a loop always has suspects.
- **Strikes.** The display service back within `loss_guard_ignition_ms` (2
  min) is a strike against a lone suspect. With two or more suspects no one
  is struck.
- **One at a time.** After a loss with any suspect, the apps come back one
  at a time: the first (fewest strikes, then the one connected first) keeps
  its connection; every other app's connections close, so their layers leave
  the scenes, and their reconnects are not answered until their turn. The
  next app's turn comes once the one before has had its content on the
  display (a visible layer or a scene shown, each target it wants shown, no
  layer waiting for its first frame) longer than the window, or at the
  latest after 30 s (20 s past the window when that is longer). A loss
  meanwhile can strike only the app let in last, one let in before that
  which made something within the window, or one whose turn ended before its
  content was shown. Two of them in the window strike nobody; a second such
  loss in a row strikes the one whose event came last before it (of two at
  once, the one let in later), so the loop ends. A loss with no suspect (the
  KOMBI restarting by itself) strikes nobody and leaves every app connected.
- **Quarantine.** `loss_guard_strikes` (2) strikes within
  `loss_guard_span_ms` (10 min) quarantine the app until the next ignition
  cycle or service start: its connections close, and its reconnects get a
  `quarantine` event with the reason in place of the hello, and nothing they
  send reaches the display. One log line names the app and the timings;
  `cluster-render status` lists strikes, quarantines and the apps waiting
  their turn.
- **Ignition cycle.** The display service away `loss_guard_ignition_ms` or
  more, or the head unit asleep that long, forgets every strike, ends every
  quarantine and lets every app back at once. What came before a sleep is
  never a suspect.
- Nothing is kept on disk. `loss_guard_window_ms = 0` or `loss_guard_strikes
  = 0` turns the guard off. iDrive 8's DCSM never reports going away, so the
  guard only acts on iDrive 7.

### Identity and packaging

`hmi_5000` (the one uid allowed Dcsm2 and the RAMSES offers), participant
801, vsomeip application `cluster-demo` and clientID `"\0cluster"`, on
iDrive 7 and iDrive 8. A standalone renderer with the same identity
(`cluster-demo.service`) cannot run beside it, so the service conflicts
with it (`Conflicts=`). One systemd unit serves both generations: it runs
`cluster-render`, which starts `cluster-render-idrive7` or
`cluster-render-idrive8` in its place.

### Supported head units

Every iDrive 7 and iDrive 8 head-unit variant, on head-unit software with
vsomeip 3 (`libvsomeip3.so.3` in `/usr/lib`, which `cluster-render-idrive7`
links and `cluster-render-idrive8` loads through RAMSES 27's
`libvsomeip.so.2`; 2019 software has only vsomeip 2). On a head unit whose
variant cannot be read (a kernel command line with no `hwvariant=`, or two
that disagree), or whose software has no `libvsomeip3.so.3`, the service
draws nothing: it stays up holding only its socket, a
status request gets `not supported on this car (head unit: ...)` and any
other message an `error` event with that reason.

### Install

From the Store ([robertnisipeanu/mgu-store](https://github.com/robertnisipeanu/mgu-store)),
as a requirement of the apps that use it: the binaries, its settings and
the Node client in `/var/opt/cluster-render/`, `cluster-render.socket`
enabled. The same kit installs on iDrive 7 and iDrive 8; `cluster-render`
starts `cluster-render-idrive7` or `cluster-render-idrive8`.

To install a kit built from the working tree over SSH, with mgu-store's
deploy tool (from this repository's root):

```sh
node release/tool_artifact.js native/cluster-render --out /tmp/kit   # runs make target, writes /tmp/kit/cluster-render@<version>.tgz
<mgu-store>/deploy/hu install --artifact /tmp/kit/cluster-render@<version>.tgz
```

### Configure

[`cluster-render.conf`](cluster-render.conf) lists every setting with its
default: the generation (`auto`, `7` or `8`), the identity, the targets
(slot, content class, scene id, size, linger; on iDrive 8 the `id8_` ones),
the targets that take scene files, the guide hold, the upload budget,
shader pacing, the loss guard and the tick. A unit's own settings go in
`/var/opt/cluster-render/cluster-render.local.conf`, which updates keep;
each key there replaces the shipped value, and `key += a,b` adds to a list.
`-s key=value` on the command line overrides both. An error in the shipped
file, local_conf or the command line stops the service (exit 2).

`cluster-render status` prints the targets, the display service's state,
every client's layers and the upload cap. The log is in
`/var/opt/cluster-render/log/cluster-render.log` (and `.log.1`), in UTC.

### iDrive 8

iDrive 8 draws its cluster and HUD with RAMSES 27, which has DCSM built in:
the head unit offers content in a category and the cluster decides when to
show it ([abi/ABI27.md](abi/ABI27.md)). A target's slot is a category and
`id8_<target>_content` the content offered in it. An offered target is
`parked` until the cluster shows it; the cluster shows some categories by
itself (the middle, the HUD, and the head unit's own guiding panel) and a
widget once it is picked in its widget menu. On `23w50`, KOMBI takes back
the shown widget on a layout change and leaves it parked. With `remember`,
the service requests focus to restore the saved widget for the new layout.
There is no take-over and no guide hold, and `panel` does not exist (a layer
on it is refused).

| Target | Category | Content | Size | Where |
|---|---|---|---|---|
| `map` | `Ca_ComCenter_IC` 43100201 | 43204041 | 874x749, all shown | the middle of the cluster, between the gauges; the cluster draws its media placeholder over it |
| `hud` | `Ca_ComCenter_HUD` 43100202 | 43204012 | 353x203, all shown | the HUD, above its speed bar |
| `guide` | `Ca_GuidingPanel_IC` 43100401 | 43204051, a dynamic content | 702x213, all shown | the top centre of the cluster, over the map in the normal layout |
| `widget` | `Ca_Widget_IC` 43100301 | 43204001, a dynamic widget (43202001-43205000) | canvas 2240x896, most of it shown (below) | the middle of the cluster once picked in its widget menu, with the entry `id8_widget_description`, `_order` and `_preview` |
| `popup` | `Ca_Widget_IC` 43100301 | 43204003, a dynamic widget | canvas 2240x896, as `widget` | the middle of the cluster, on a black middle, by itself while a client draws on it: a focus request with the offer |

- **The widget's canvas** is the whole cluster. Shown, in canvas
  coordinates: about x 400-1720, y 143-765 in the normal layout and x
  690-1530, y 185-700 in the M layout, with a black notch at the top middle
  down to about y 167, dimmed behind the gauge panels and the bottom bar. A
  big picture fits best at 1140x480 at 550,220 in layout 4. The safe rect
  moves with the layout (layout 4: 630x570 at 805,125; layout 5: 612x527 at
  814,170); clients are not told it.
- **Widget options:** `id8_<target>_background_id` (43400001, 43400004,
  43400005 or 43400006 black out the cluster's own artwork behind the
  widget), `_layouts` (a mask of the cluster views it is shown in; 1 is
  ROAD) and `_focus` 1 (the cluster switches to the widget by itself
  when it is offered).
- **Remember a widget.** Set `remember` to 1 on a layer of a dynamic widget
  with `_focus = 0`. The default is 0. A visible layer that is ready or
  prewarmed opts its target in, and `set` can change this while it is offered.
  The service saves the last selected widget for each layout in
  `/var/opt/cluster-render/state/widget-selection`. Showing a dynamic widget
  with no layer opted in clears that layout's selection. After a widget
  reports the layout, the service can request focus for its parked selection
  after a 300 ms delay.
  Each request waits up to 3 s for the cluster to show the widget. If it
  has yet to appear in this layout, the service waits 2 s after releasing
  focus before retrying within the 20 s restore window. If the safe area
  expands while the selection is still parked and unseen, the service can
  retry after 300 ms, even after the window closes, up to three times.
  While the widget is shown, the service keeps the request enabled until the
  cluster hides or releases it, its last layer opts out, the layout changes,
  another widget shows, or a static-focus pop-up takes precedence.
  On `contentHide`, the service releases focus immediately and keeps the
  selection. If the cluster then sends `contentRelease`, the service
  requests focus once after 300 ms, even if the safe area never changes.
  If the request fails or the widget stays hidden for the full 3 s,
  a later safe-area expansion in the same layout can trigger one final
  request after 300 ms. Neither request starts a retry loop.
  A direct `contentRelease` of an opted-in widget shown in the current
  layout starts the clear timer only if the cluster reported `NotFocused`
  while the widget was shown and that status still holds. The selection for
  that layout clears after 2 s of continuous `NotFocused` following release.
- **Your own widget.** A target is its keys: `id8_<name>_<field>` for any
  name of lowercase letters and digits, with the fields `category`,
  `content`, `scene_id`, `size`, `linger_ms`, `description`, `order`,
  `preview`, `background_id`, `layouts` and `focus`. A tool installed under
  `/var/opt/<id>/current` adds one with a drop-in there,
  `cluster-render.d/<name>.conf`, which goes with the tool on uninstall;
  the unit's own drop-ins go in `/var/opt/cluster-render/conf.d/`
  (`cluster-render.conf` has an example). A drop-in adds its targets and
  scene ids with `+=` (`id8_targets += mywidget`, `id8_scene_ids_allowed +=
  0x4d4755000020`) and sets only those targets' keys. Each target it adds
  is a widget: category `Ca_Widget_IC` 43100301, a dynamic widget content
  (43202001-43205000, never the head unit's own 43202020-43202120) and a
  scene id `0x4d4755……`, none of them another target's; the drop-ins
  together add at most 8 targets. `_preview` is a regular file of at most
  1 MB. A drop-in is read only as a regular file owned by root and writable
  by no one else; a bad one is skipped whole, with a warning in the log,
  and the service runs without it. `cluster-render status` lists each
  drop-in, `loaded` or `skipped` and why.
- Whether the cluster shows `guide`'s content, and which content it shows
  there during route guidance while the head unit offers its own guiding
  panel in the same category, is not known yet.
- What the head unit does when `cluster-render.service` exits or is
  restarted on iDrive 8 is not known: don't stop or restart it on an
  iDrive 8 car.
- Content ids the head unit offers itself (`C_NaviMap_IC` 43200501,
  `C_GuidingPanels_IC` 43201101, `C_Media_IC` 43202120, ...) are never
  offered: two providers of one content fight.

### Building and testing

In `native/cluster-render`:

```sh
make test                       # every host test
make test-x86                   # the C++ tests with the unit's gcc 7.5 in Docker (SSE2 paths)
make target                     # build/target/cluster-render, cluster-render-idrive7, cluster-render-idrive8
                                # and libcluster_render_client.a, every import checked against the units' libraries
make test-ramses ROOTFS=…       # every layer kind and a scene file on the unit's own libramses
make test-ramses27 ROOTFS=…     # the same on an iDrive 8 unit's libramses 27
```

The host tests need a C++14 compiler and Node; the rest need Docker
(linux/amd64, the image `cluster-render-build` from `docker/Dockerfile`).
`ROOTFS` is a copy of the unit's root filesystem, which is not part of this
repository.

Releases: [release/README.md](../../release/README.md).

### License

The service is GPL-3.0-or-later ([LICENSE](LICENSE)). What apps compile in
or copy, `include/`, `client/`, `kit/`, `js/cluster_render_client.js`,
`js/example_gauges.js` and [PROTOCOL.md](PROTOCOL.md), is MPL-2.0
([LICENSES/MPL-2.0.txt](LICENSES/MPL-2.0.txt)), so apps under any license
can use them; they reach the service over a socket. `abi/include/ramses19/`
declares the API of RAMSES (BMW Car IT, MPL-2.0) and the symbol lists name
the exports of RAMSES and vsomeip, so they are MPL-2.0 too;
`abi/include/ramses27/` is RAMSES 27.0.116's own headers, unchanged, with
their notices (BMW Car IT, MPL-2.0);
`dcsm/third_party/vsomeip/` is COVESA's vsomeip, MPL-2.0, with its own
notices. Source, script and build files name their license in an SPDX
header; the rest is GPL-3.0-or-later.
