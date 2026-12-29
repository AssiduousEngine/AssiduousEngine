# Next backlog - open items for after the current release

> Everything open that is not queued for the release in progress (`backlog-current.md`): work
> decided for the next release, then (under "From the weekly backlog") the seeds, leftovers and
> queued items carried across weeks. Pull an item out of here into the current weekly when it is
> started; delete it here when done (the weekly of the week it shipped is the record).
>
> Was `backlog-0.2.md` (started 2026-10-10); renamed 2026-12-02, when `weekly_backlog.md` (started
> 2026-09-12) was appended below and retired.

## A material / shader node graph (user 2026-10-12; moved from 0.1)

The tier-2 half of the 0.1 custom-shader item: visual nodes (texture sample, math, blend, ... to a
surface output) that GENERATE a surface shader, fed through the same cook (variants, entry
points, bytecode packs), on the NodeGraph UI and the AnimationGraphPage pattern. It builds on
0.1's surface shaders (`Archive/custom-shaders-history.md`): a graph is a surface function written for you.

## Download the export templates from the editor (user 2026-11-10; moved from 0.1)

Today a user exporting for another platform downloads `DeploymentTemplate-<version>-<platform>` from
the GitHub release by hand, unpacks it and installs it with the Templates dialog's Install from
Folder; the Export dialog only says "No template for <platform> here". Wanted: the Templates dialog
lists the templates this editor's release publishes and downloads one into the templates root, and
the Export dialog's missing-template line offers the download, with progress and cancel, as the
project manager's Samples tab downloads the samples. The same shape as the samples: the release
publishes a catalog (`templates.json`, each archive's size and SHA-256, beside `samples.json`, by a
step in `release.yml` like `pack-samples.py`), the editor reads it from its own release
(`EngineReleaseDownloadUrl`), checks each download against it, and a build between releases says
none are published. The archive: the editor unpacks zip only (`foundation.zip`) and the Linux and
web templates ship as `.tar.gz`, so the release publishes a zip of each of them as well (user ruling
2026-11-10), the `.tar.gz` staying for people downloading by hand, and the catalog names the zips.
Decide: whether the host's own template, which the editor already has, stays the one listed as
installed.

## An orthographic view that sees behind its eye: revisit (user 2026-10-13; after 0.1)

For 0.1 an orthographic editor view draws from one view height behind its eye (`EditorCamera::
DrawPullBack`), so a view tipped down shows the ground below the eye, with the shadow reach
lengthened to match (`ViewCamera::pullBack`, `ShadowReach`); what stands further behind stays
clipped. The user was unsure between that and a view volume that starts behind the eye (a
negative near plane, which games' orthographic cameras could use too), and asked to revisit it.
A negative near meets every pass that takes a view depth to be positive: the cluster slices'
`Log(far / near)`, the cascade splits' logarithmic start (`Max(nearZ, 0.01f)`), TAA's
disocclusion ratio, the depth linearizations. What other engines do (surveyed 2026-10-13, on
their current code):
- ezEngine: a negative near. Its editor's axis-aligned orthographic views draw -1000..+1000 about
  the eye (`ViewRenderSettings.cpp`), and focusing puts the eye at the selection's centre. The
  cost shows: clustered lights have a todo for orthographic and directional shadows are off in
  those views; its depth linearization is perspective-only. Its directional-shadow cameras use
  both: the render camera pulled back with near 0, the culling camera with a negative near.
- Traktor: a negative near. Every orthographic view is -far..+far about the eye (`WorldRender
  View::setOrthogonal`, the near ignored), editor axis views only. Its cluster slices take
  `log(far / near)` of that negative near and its cascades start at a positive near, with no
  orthographic branch in either.
- Doriax: a negative near by default (game cameras -10..10; its 2D editor view -10000..10000),
  shadows forced to one cascade fitted to the whole volume; no 3D orthographic editor view.
- LunarSong, Zero: a positive near; the eye stands a distance back from a pivot (Zero's
  LookDistance, LunarSong's orbit distance doubling as the view height), so the pull-back is a
  side effect of placing the eye, not a fix. LunarSong's near extraction turns a near of 0 or
  less into 0.1, and Zero clamps a camera's near to 0.01.
- Lumix: our old behaviour, near 0.1 from the perspective eye, tilted views allowed, nothing
  compensating.
None makes its renderer correct behind the eye: those with a negative near switch off or leave
broken what assumes a positive one. Doing it properly here means each of those passes, on every
backend, with a test of each; the payoff is games' orthographic cameras seeing behind themselves.

## A Shipping build in CI (2026-12-02)

CI builds Debug, the shared libraries and the Release distributions, never a Shipping
configuration, so code that only Shipping compiles differently (profiling, asserts and logging
compiled out) is first built by the release workflow's web template. 0.1.0-beta.6's stopped on an
unused profiling helper. A CI job that builds the player in `clang-shipping` (and so the web's
Shipping code paths, on a cheaper toolchain) would catch it on the push that adds it.

## A plugin's ABI stamp tells one beta from the next (2026-12-02)

The stamp a plugin part carries and the loader compares (`PLUGIN_ABI_STAMP`, `cmake/Plugins.cmake`)
is `project(VERSION)`, the compiler and its version, the configuration and the linkage. A beta's
label is not in it, so a plugin built for 0.1.0-beta.5 passes the check in 0.1.0-beta.6 and loads,
although beta.6 changed native code's ABI (a component manager's `Get` and `Edit`, the renderer's
handles): a stale plugin can misbehave or crash rather than being refused with a message. The
beta.6 release notes tell users to rebuild. Put the label (the displayed version) in the stamp, or
an ABI number bumped by hand whenever native code's ABI changes, with a test that a part stamped
by another version is refused. Plugins and projects stay compatible by `project(VERSION)` alone
(the version's label comment in the root CMakeLists); only native plugin libraries are stamped.

## Test the published samples on the release's templates automatically (user 2026-12-02)

Before a release is announced, every sample game is exported on the templates the release
published and played by hand on each platform (`Process/RELEASING.md`, after the release, step 4).
Automate what a machine can judge, so a release's samples are checked the same way every time:
a job (in the release workflow, after the templates are attached, or a script run on the release)
that installs the published templates, exports each sample game's presets with them, and runs each
export headless where it can: starts it, plays a scripted opening (input injected as play in editor's
tools do), loads and saves, and checks the log for errors and the frames for a picture (a
screenshot compared loosely, not to the pixel). Web through a headless browser, Linux natively,
Windows on the Windows runner; the Steam Deck and Android builds at least start in a container or
emulator. What only a person can judge (feel, looks, sound) stays the maintainer's, on fewer
builds once the rest is checked.

## The profiler: a live connection to a running player (user 2026-10-13; after 0.1)

0.1's profiler (`Archive/profiler-history.md`) profiles an exported game through capture files (a key or
`--profile-capture` in the player, opened in Perfetto). Add a live view: the editor connects to
a running player (a desktop player, the Steam Deck, a phone) over the network and its Profiler
panel shows that player's frames as it shows the editor's, as Traktor's target connection and
ezInspector do. The capture store is UI-free already; this is a transport (the engine's reliable
UDP), a player-side server armed by a flag, and the panel choosing its source.

## The GUI: what its stability campaign and its phases left (reframed 2026-10-28)

The campaign of 2026-10-17 (stability before the GUI could replace foundation.ui) is past its
decision: the editor and every sample are on the GUI, and Engine.UI and foundation.ui are deleted
(foundation.ui's last commit is the tag `last-foundation-ui`). Its steps done: the user's pass over every sandbox page, `--sweep` over every
page on both backends and in Arabic (GUISandbox's CMakeLists), the five fuzz targets
(GUI.Fuzz.Tests), real screens (the editor, the six samples), and the toolkit and gamekit. Checked
against the code on 2026-10-28; what is still open:

- **Stability.** The full lanes ran green again 2026-11-22 (gcc, clang and clang-shared 211/211,
  wasm built, ASAN clean). Left: a soak run in RelWithDebInfo (`--soak` exists, none recorded; resident memory reads 0
  off Linux, backlog-current.md). The input fuzzer's streams are long, and a failure capture saves no
  screenshot.
- **Text.** Full UAX #29 (Hangul jamo, Indic conjuncts; common ranges only, by ruling) and words
  from the shaper (a character-class scan, TextSegmentation.cppm); `unicode-bidi: plaintext` by
  name (the behaviour is `direction: auto`'s); GUI and GUI.Hosting install no shaper of their own,
  so a new host must install HarfBuzz; a bold or italic run falls back to regular faces, no generic
  family maps to a bundled font, and a font with no shaper draws its fallback stretches in the
  run's own face.
- **Accessibility.** The platform adapters (UI Automation, NSAccessibility, AT-SPI) and real speech
  are host work (ruled out of scope for now); a table's cells are no nodes (a row reads as its
  first column); items without nodes are counted, not listed; the narrator speaks a root that is
  off screen.
- **Layout.** A container's baseline is its content box's bottom (only text widgets give one); grid
  and stack place `baseline` as start; text is not snapped to the pixel grid (boxes are); a node
  scrolling on both axes sizes `fr` columns to their content.
- **Keyboard.** Asking for text input over a list would raise an on-screen keyboard on touch;
  Ctrl+Tab from a Tab-capturing widget inside a tab view switches tabs before moving focus.
- **Styling.** Parts take no motion and no text properties (ApplyPartStyle); `inherit` takes the
  parent's resolved style, not its live value; attribute selectors read id, class and reflected
  properties only; a reflected property set in code before the first styling loses to the sheet;
  `@icon` is not read; a background with no `background-size` fills its box rather than its
  natural size; `@import` resolves from the data root, not the importing sheet; the token list is
  not generated into a document, nor shown beside a part in the inspector.
- **Motion.** A sheet property's tween shows only after a StyleManager pass; groups do not
  ping-pong; a spring retargeted across shadows, transforms or gradients keeps its speed in
  progress, not the value's units; a node's own scale is not reflected.
- **Overlays.** Modality is per dispatcher, not per root (GuiHost has none); a tooltip's content is
  its text alone. Popups stay inside their root and the menu bar opens on release (no
  press-drag-release), both by ruling (editor-gui.md ruling 8, the 2026-10-19 ruling).
- **Controls.** The range is a base class, so a progress bar carries a page it hides; a tree resets
  on any change to its model, a moved or dropped node included (TreeModel::MoveNode).
- **Drag and drop.** A drag crosses the roots and windows of one GUI, not between GUIs or out to the
  OS; a script accepts a drop by taking it, never choosing the effect or refusing; the scroll band
  and hover delay are dispatcher settings, not styles; an OS file shows nothing while dragged over;
  a copy of a tree's own nodes is not taken; whether the pad's d-pad moves focus in a keyboard drag
  inside a list is untested (StepDirection does not ask the drop again).
- **Rendering.** No host presents part of a frame (damage is unused); a node's drawing is
  tessellated again every frame it draws; the stress page's 3000 animating out-of-view children
  still have their reach read each frame; the GPU-and-wait time growing with load is unexplained.
- **Scripts.** `gui.trCount` ignores a script's format arguments.
- **Direction.** The mirror audit skips docks, point popups, recycled rows and the Stress and Motion
  pages; transforms stay physical; no Arabic speaker has checked the Arabic.
- **Touch.** A third finger is ignored; the second finger has no capture of its own; no trackpad
  rotation.
- **Docking.** A float's whole surface cannot be dragged back into the dock; Shift-drag over a
  float's window asks for no float; a restored layout's floats are not kept on screen; Move to is a
  list of places, not a map.

## A CPU rasterizer for VG (user 2026-10-28)

VG already does all but the last step on the CPU: an SVG parses into VG paths (VG.SVG), and fills
and strokes tessellate into triangles that carry their colour and an anti-aliasing coverage
(Tessellation.cppm). A CPU backend would fill a batch's triangles into an RGBA buffer instead of
the GPU. Two sizes (estimates): solid fills, normal blending and the scissor clip, enough for the
logos (a few hundred lines); or a twin of VG.Renderer (textures, distance-field text, radial and
conic gradients, the box shadow, blur, layers, stencil clipping, the blend modes and spaces;
1,500 to 2,500 lines, the GPU renderer and its shaders being about 2,800). The first is the
second's first step.

Its uses: the GUI's reference images and sweeps running on CI with no GPU (they skip with 77
today), against references of their own; the splash, the window icons and export art (a Windows
`.ico`, Steam artwork) rendered from one SVG instead of PNGs at each size; vector thumbnails in a
host with no GPU. The splash took a 2x PNG instead for now (scripts/logo-splash.py).

## GPU particles: the simulation mode that is a stub today (user 2026-10-29)

A particle system's `SimulationMode` offers CPU, GPU and Auto (`Foundation/Particles/
ParticleTypes.cppm`), and each behavior declares whether it runs on the CPU, the GPU or both
(`BehaviorSupport`), but the GPU simulator was never built: `ParticleEffect::ResolveSimulationMode`
records the choice and every system still updates on the CPU ("GPU is stubbed (Phase 6)"). Build
it: a compute pass that spawns, updates and compacts each GPU system's particles in a buffer the
billboard, trail and mesh renderers draw from, the behaviors that declare GPU support given
compute versions, Auto choosing it for large systems, on Vulkan, Direct3D 12 and WebGPU (the
engine already runs compute there: the light clusters). Found by the Traktor comparison
(`Documentation/Comparisons/engine-vs-traktor.md`, "Particles"); Traktor's GPU emitters are
`code/Spray/EmitterInstanceGPU.cpp` beside its CPU ones.

## A GPU test that draws reflection probes (user 2026-10-29)

No GPU test renders a reflection probe: `Render.Tests` checks which records each scene gets and
their values by name, and `Integration.ShaderBlocks` that the record and `lighting.hlsli` agree,
but nothing captures a probe and reads back what it reflects. Found while naming the probe lanes
(shader-blocks-cleanup phase 4). A probe in `Render.Backend.Tests`, Vulkan and WebGPU: a metallic
sphere inside a probe's box with a coloured surround the probe captures (through the capture pass,
`ReflectionProbeSystem::Captures`), its reflection read back at a texel; the same sphere outside
the box reflects the sky instead; parallax on and off move the reflection.

## The GUI lab's inspector as MCP tools: a phase of its own (user 2026-10-17)

The lab's inspector (`Archive/gui-lab-evolution-history.md`, E8e) answers its questions through a C++ API
over the core (`foundation.gui.inspector`: the tree, a node described with its states, box,
reflected properties, commands and listeners, a selector query, a property set as markup sets
it, and `StyleManager::ExplainStyle` for where each style came from). Serve the same answers as
MCP tools, as eepp's server and LunarSong's tools do, so an agent can read and drive a running
GUI. Not before the lab has a place in the foundation or the engine (the user, 2026-10-17: until
then nothing hosts a GUI an agent would ask about); then a standalone phase: the tools, their
place in `McpGuide.md` and the engine's tool count, and a session that finds a node, explains its
styles and edits it.

## The shader page: the cooked code, and project include files (2026-10-12; after 0.1)

What custom shaders left after 0.1 (`Archive/custom-shaders-history.md`, phase 8): a toggle on the shader
page showing the cooked SPIR-V or WGSL of a chosen variant (the parity doc's "live disassembly",
from the cook's own output), and a project's own `.hlsli` include files with their dependency
tracking (today `#include` reaches the engine's shader library only).

## A dedicated-server launch of the player, with its TLS files (user 2026-10-30)

A game hosts only when its script calls `Net.startServer`, from its menu: the player has no
headless or command-line hosting (`DefaultApplication::SetNetworkStartup` exists and nothing calls
it), so a public server is a desktop player left running on the server machine. The item: launch
the player as a dedicated server from the command line (port, map or start scene, no window or
GPU), and let it take a certificate and key for its browser gateway (`--tls-cert <file>
--tls-key <file>` into `WebSocketTls`), reloading them when the files change, since certificates
last 90 days or less and a host restarted to renew drops its players. Never a project or player
setting: a private key must not ship in an export. Until then a TLS proxy in front of the gateway
is the documented way (`Documentation/Shipping/Hosting.md`). From the TLS spec's open host-side
question (`Archive/tls-http-wss-history.md`, P5).

## A sound cue's thumbnail: its variants' waveforms stacked (user 2026-10-26)

A sound cue shows only its type icon in the assets browser and the pickers; no editor ever drew it
a thumbnail (the one audio thumbnail, Editor.Audio's AudioClipThumbnailGenerator, takes clips
alone). A cue's thumbnail would draw each variant's clip as a band of its waveform, one under the
other, so cues tell apart at a glance. The clip generator's pattern: read each variant's clip from
its source (the audio pages' `ReadAuditionClip`), its peaks into a band. Decide: an empty variant's
band, whether the weights show (a band's height or shade), and refreshing when a variant's clip
changes (the thumbnail's recipe hashing the clips' sources).

## Dear ImGui: a Foundation library under the plugin, and its colours checked (user 2026-11-11)

**The split.** All of ImGui lives in the plugin's one part (`Code/Plugins/Imgui/Imgui.Engine`): the
RHI renderer (`ImguiRenderer`: pipeline, font atlas, per-frame buffers, Prepare and Draw), the
context, the input feed, and the subsystem that registers with the render subsystem as a screen
overlay. Only the last is the engine's. Split the rest into a Foundation library (the renderer, the
context and the input feed over RHI, Shell and Shaders, with no Runtime or Engine dependency), so a
Foundation-level host (the RHI samples, a tool) can draw ImGui without the plugin, and leave the
plugin's `Engine` part as the subsystem and the overlay over it. The renderer's geometry suite
(`Imgui.Engine.Tests`) moves with it.

**The colours.** Dear ImGui's colours are sRGB values, and its shader passes them through
(`Data/Engine/Shaders/imgui.ps.hlsl`: vertex colour times the atlas, an `RGBA8Unorm` texture). Until
dd9452761 it drew straight into the backbuffer, `BGRA8UnormSrgb` by default
(`Graphics.cppm`), which encodes them a second time: lighter than ImGui's own look. It now draws in
the shared overlay pass through the backbuffer's UNORM view when the window has one, as the GUI's
screens do, which should match ImGui's look. Investigate and settle:
- Compare a sample's ImGui against Dear ImGui's own demo on a UNORM target (the reference look).
- The stand-alone path (`ImguiSubsystem::Render(frame)`, for a host with no render subsystem:
  InputActions) still draws into the sRGB view; give it the UNORM view too, or encode in the shader.
- A window with no UNORM twin (a non-sRGB swapchain; whether the web's canvas has one is unchecked):
  the overlay pass draws the target as it is there; check each backend's case.
- A colour picker or an image in ImGui (`ImGui::Image` of a linear texture) under the encoded blend.

## The GPU profile probe's frame check on a device without calibrated timestamps (user 2026-11-12)

`Render.Backend.Tests`' GPU profile probe (`GpuProfileProbeTests.cpp`) checks that every GPU pass
lies inside its frame's CPU span, give or take 2 ms (`slack`). On CI's Windows clang Debug job it
failed once on WebGPU (`outsideFrame` 20, CI on bfb22ac89) and passed on a rerun. It failed the
same way twice more, on Windows' software adapter (Microsoft Basic Render Driver): run 44398182132,
and run 44482531143 on 7fefb9087 (MSVC RelWithDebInfo shared, 20 of 24 passes outside), and run
45217250039 on 0ecd5188a (MSVC Debug, 20 of 24). WebGPU has no
calibrated timestamps (`Features::timestampCalibration` false, `WebGpuQueue.cppm`), so the
profiler maps GPU time to CPU time from one sync point taken at the start (`GraphProfiler::
Calibrate`, `SyncPoint`) and never again: the error is the sync point's own uncertainty plus the
two clocks' drift since, and on a loaded CI machine that passes 2 ms. Settle what the check means
on such a device, rather than widening the slack until it passes. The sync point is sharper since
b5c109017 (eight samples, the narrowest round trip kept, and the probe names where an outside pass
landed); the check still uses the flat 2 ms and nothing re-syncs:
- Bound the sync point's error (it lies between a submit and a wait's end; keep that window and
  check against it), or take a sync point again from time to time, as the calibrated path does once
  a second.
- Or check only what the mapping cannot move (passes in order, and within the frame's length of
  each other), and keep the absolute check for calibrated devices.

## The AngelScript bridge reads arguments at misaligned addresses (2026-11-12)

The ASAN lane (UBSan) reports 46 misaligned accesses in `Code/Foundation/Script.AngelScript/
AngelScriptScriptImpl.cpp`, on 49a575473: member calls at 181 and a constructor call at 188 (the
`std::string` bridge), a reference bound at 1256, loads at 1279 and 1309 (an object handle and a
function handle read from an argument address), and a constructor call at 1453 (a returned
`std::string`). AngelScript lays arguments and return slots out on 4-byte boundaries, so an 8-byte
pointer or a `std::string` in one can be misaligned; the code dates from August to October and is
not new. x86-64 tolerates the loads; an `std::string` built in place at a misaligned address is
undefined behaviour anywhere, and ARM64 (Android) is where it would show first. Read and write those
slots through `memcpy` (or `asIScriptGeneric`'s typed getters where AngelScript gives one), and
check what AngelScript's own add-ons (`scriptstdstring`) do for a string return; then the lane's
reports in `Code/` are gone. A value at a 4-byte address is copied aligned before a method is
called on it since f5ac9008d; the ASAN run of 2026-11-22 still lists 61 such reports (the
`std::string` bridge, the handle loads, the string return). The run of 2026-12-29 on 4c1697435 lists 68, the
bridge now in `Code/Plugins/AngelScript/AngelScript.Foundation/AngelScriptScriptImpl.cpp`: the
`std::string` bridge at 188 and 195, a reference bound at 1773, handle loads at 1780, 1804, 1834
and 2175, and a constructor call at 1978.

## Render quality: values per tier in a scene (user 2026-11-12; evaluate later)

`Archive/render-quality-history.md` scales one authored value per scene by the quality tier (Decided 4).
Traktor lets a scene author one entry per tier instead (`WorldRenderSettings::shadowSettings[Quality]`:
reach, resolution, bias, cascade splits), which the global tier picks. Evaluate once the levels are
in the samples: whether a game needs a different value at Low than the tier's scaling gives (a
shadow reach that suits the phone but not the desktop), and if so which fields, and how a scene
page shows several values without drowning the one most scenes use.

## Render quality: per-effect overrides from an options menu (user 2026-11-12; evaluate later)

`Archive/render-quality-history.md` has a platform and a preset pick one named level made of per-effect
tiers, and a script switch between levels (Decided 5). Evaluate letting a game's options menu
override single effects over the chosen level (shadows Off at High, AO Low): where the overrides
are kept (beside the saved level, in the player's settings), how the `RenderQuality` facade names
them, and what happens to them when the player picks another level. Traktor, Flax and ezEngine set
quality per effect at runtime; Traktor's user config overrides a target's per effect.

## Render quality: cheaper effects, a render scale and half-resolution traces (user 2026-11-12)

The render quality spec's last phase, backlogged when its levels landed in the samples
(`Archive/render-quality-history.md`, Q6). Why, from the Pixel 6 measurements (week 2026-10-24,
"the samples' levels, measured on the phone"): an effect there costs mostly by being on, at full
resolution. Medium's smaller counts saved little on the samples with SSGI and AO (Lamplight 94 ms
at Medium against 129 at High, 21 at Low with them off), because the passes that do not scale with
the counts (SSGI's resolve, composite, denoise and blur, about 20 ms) dominate.

- **A render scale as a level field**: the 3D scene at a fraction of the output, then upscaled,
  the screen UI at full size. It differs from the project's render resolution, which is a design
  size: a fixed width and height (and so a fixed shape, with bars or a crop by its fit mode) that
  the screen UI lays out at and the pointer reads in, the same on every platform. A scale is a
  cost: a fraction of whatever the output is, the window's shape kept, the UI and the pointer at
  the window's pixels, chosen per level and so per preset and by the player. The two compose (a
  1920 x 1080 game at 0.5 renders 960 x 540 and fits as before). The mechanism is there: a view
  with a scene size of its own runs its chain at that size and the tone map's copy scales it into
  its rectangle (`Views.cppm`, `PipelineImpl.cpp`); the scale sets that size from the output and
  the render resolution.
- **The upscaler as the level's second field** (user 2026-11-13): the scale decides how many
  pixels render, the upscaler how they become the output's. FSR's quality modes are scales by
  another name (Quality 0.67, Balanced 0.59, Performance 0.5). Three kinds:
  - **Copy**: the tone map's filtered copy the scaled view has today. Free, soft below about 0.8.
  - **Spatial** (FSR 1's edge-adaptive upscale and sharpen, Snapdragon GSR): one finished frame,
    after the tone map and before the screen UI. Cheap enough for the phone, the web and the
    Deck; it needs an antialiased input, since it sharpens jaggies rather than removing them.
    FSR 1 is MIT and small enough to port as our own shader (check the licence, credit it).
  - **Temporal** (FSR 2 and 3, XeSS, DLSS, MetalFX's temporal mode): replaces TAA. A jittered
    frame at the render size, its depth and motion vectors and a history at the output size
    reconstruct the output; 0.5 can come close to native. It runs before the post chain, which
    then runs at the output size, and it is the antialiasing, so a level with it turns MSAA off.
    Our TAA has most of it (`taa.ps.hlsl`: the jitter, per-pixel motion vectors with skinning
    and sway, a history that keeps depth to drop stale history where something was uncovered):
    a temporal upscaler is that TAA with an output larger than its input, the jitter in render
    pixels and the history at the output size. DLSS is NVIDIA's and closed; FSR 4 and DLSS's
    newer models need their vendors' hardware.
  - Likely fit, unmeasured: copy at 0.85 and above, spatial for the cheap levels and the web,
    temporal for desktop levels at 0.5 to 0.67. The phone may not pay for temporal.
- **Half-resolution SSR and SSGI traces as a tier**, their resolve, denoise and composite
  following.
- Measure each on the Pixel 6 as the levels were: the RelWithDebInfo development app, each game
  run with `--profile-capture 30 --exit-after 40 --quality <label>`, GPU frame ms at the median.

## Stability: left over (2026-11-13)

What the audit of 2026-11-11 raised that `Archive/stability-history.md` leaves out, to take up after it:

- **Autosave and crash recovery.** Atomic saves stop a crash from corrupting a file; nothing
  keeps unsaved work.
- **An allocation-failure policy.** Allocators return null; containers assert, and the asserts
  are compiled out of Shipping.
- **Network design limits**: no admission hook, all network I/O, the TLS handshake and DNS on
  the game thread, whole-component replication at full precision with no budget, one reliable
  stream for every channel, IPv4 only.
- **Unread by the audit**: RHI.Null; most Vulkan, DX12 and WebGPU pipeline and encoder code (and
  DX12 has no test target); the Windows backend beyond file I/O; Editor.Input, Particles,
  ModelPreview, Render, Texture, Physics, Camera, Image and Shaders; Tools.Editor's Main.cpp;
  Android and web export packaging; GUI.Hosting's Offscreen and PassRenderer; GUI.Inspector; most
  per-domain resource factories; Mcp.Reflection and Mcp.Script; Engine.Project; Code/Samples.

The audit's other findings became the stability leftovers spec, built and archived
(`Archive/stability-leftovers-history.md`, whose own remainders are listed there).

## Model import: embedded images kept as decoded pixels, once per model (2026-11-17)

An image embedded in a glTF or GLB imports as an embedded TextureAsset: its decoded RGBA8 pixels in
the asset's `pixels` stream under Content/ (`ModelImporter/FileImport.cppm`, the `rgba8` branch), a
copy per model. Holdout's kit shows the cost: a small fence PNG embedded in three models is 3.2 MB
of pixels three times, most of why its Content/ is 26 MB. Two ways, decided against for now (user):
extract each embedded image's encoded bytes into Sources/ and import it file-backed (the same
bytes shared as one file, which needs the model loader to keep the encoded bytes), or share one
texture asset among models whose decoded pixels match.

## glTF: every skin, and a reimport identity that survives renames (user 2026-11-16)

From the stability leftovers (T5), moved here by the user. Two parts, each its own layer:

- **Every skin.** The importer and the cook take skin 0 only (`FileImport.cppm` ImportSkeletonAndClips,
  `Cook.cppm` "skin 0 only"): a second character in one file loses its skeleton and its skinning.
  Needs one skeleton per skin in the model manifest, each mesh bound to its own skin's skeleton, and
  clips remapped per skeleton; the manifest version bumps and existing imports migrate.
- **Reimport identity.** `ClaimInstance` matches an existing output by name and type, so a mesh or
  material renamed in the source comes back as a new asset and every reference to the old one is
  lost. Record a key from the source (the glTF node, mesh, material or image index path, or its
  name where the format guarantees one) in the manifest at import, and match on it first.

## Scripting: later (2026-11-14)

What `Archive/scripting-history.md` leaves out, from the same review of the AngelScript integration:

- **Typed messages and delayed posting**: a handler whose parameter type selects the message, beside
  the named events, and a message posted for a later frame.
- **An update scheduler** that spreads interval updates over frames, rather than a per-behaviour
  accumulator checked every tick (`Engine.Script/ScriptSubsystem.cppm`).
- **Interned string literals**, and enum scoping required in scripts.
- **Up and down casts generated from the type hierarchy.**
- **Shipping**: the compiler and debug information stripped from shipped builds, the source left out
  of packs, and loaded bytecode validated against hostile input.
- **Default argument values from reflection** (moved from the spec's last phase by the user,
  2026-11-14): a reflected method's trailing parameters with defaults, so a script may leave them
  out, in both languages.
- **Bitflag enums** (moved likewise): an enum the reflection marks as flags combines with `|` and
  tests with `&` in script, in both languages.
- **A context per language in one run** (moved out of `Archive/scripting-typed-calls-history.md`, 2026-11-18):
  `ScriptRunHost::EnsureContext` refuses a second language in a run. One context, manager and
  debugger per language would let a project mix them (a typed gameplay core with light level
  scripts). Messages and events already cross as `Variant`s, so behaviours in different languages
  reach each other; a script object handed across goes as an opaque engine handle or not at all
  (to decide, and say in the script guide); garbage steps and coroutines run per context, sharing
  the frame's collector budget. A CHANGELOG line and a section in `Shipping/Scripting.md` with it.

## Native behaviors: live objects carried across a plugin reload (user 2026-11-21)

`Archive/native-behaviors-history.md` reloads native classes with their plugin while editing only: the
editor's `ReloadPlugins` stops every run first, so no behavior object outlives a reload. Later, a
run could survive it, as Godot's GDExtension reload does (`GDExtension::prepare_reload` /
`finish_reload`): before the plugin unloads, save each live native object's properties by their
name hashes; after it loads, make each object again from its class, write the saved values back
(the overrides path, so a property the new class dropped is skipped and a new one takes its
default), and tell it it was reloaded (an `onReloaded` handler). Reflected properties make the save
and the restore cheap. Not needed until native behaviors are built and a game asks for it.

## C#: the cost of crossing between the engine and C# (user 2026-11-17)

Measured (Integration.ScriptScene's benchmark, every language against native, the C# leg Debug and
Release, 9a02553b6; numbers in week-2026-11-14), and the main crossings made cheap: a handler is
bound once and called by its id with delegate fast paths (c79cc9dc8, 7c0784ba4), and calls into the
engine take the typed entry, no Variant (b018f6f13). Left: the math types (Float3, Quaternion,
Color and the like) mirrored in C# with their operations done there, rather than a call into the
engine per operation; direct entry points for the hottest calls (transform get and set); the
general case still goes through `MethodInfo.Invoke` (`Managed/Runtime.cs`).

## Reduced module interfaces on Android: memcpy through one core wrapper (user 2026-11-12)

The root CMakeLists gives Clang `-fmodules-reduced-bmi` everywhere but Android (8b51e8fff). With it,
NDK r30's Clang 21.0.0 fails one unit of the Android player, `Engine.Render/RenderComponentsImpl.cpp`
(the module's reflection bodies): "definition with same mangled name '_ZL6memcpy...'" at bionic's
`bits/fortify/string.h:52`. Bionic's fortified `memcpy` is a `static inline` function in
`<string.h>`, and each core partition that calls `memcpy` in inline or template code includes
`<cstring>` in its global module fragment (43 calls in 19 interfaces: `Array.cppm`, `Variant.cppm`,
`Allocator.cppm` and more), so each carries its own copy. A unit that instantiates code of two of
them emits both; with full BMIs Clang merges them, and with reduced ones this Clang does not (the
desktop's Clang 21.1.8 compiles the unit clean; that a later Clang fixed it is an inference). The
rest of the Android player compiles with the flag, its summed compile time 25.1 to 12.0 minutes.

The fix in our code (the user's pick, 2026-11-12): a core `MemCopy` over `__builtin_memcpy` (MSVC's
`memcpy` where there is no builtin), which names no header function, used at every `memcpy` call in
a module interface; likewise for the other fortified functions those interfaces call (`memset`,
`memmove`, `memcmp`, `strlen`: 9 calls). Then the flag for Android, checked by a full Android
build. Turning `_FORTIFY_SOURCE` off is not the fix (it gives up bionic's checks). Check first
whether an NDK with a newer Clang has shipped, which would make the change unneeded.

## Android: Run on device from the editor (user 2026-11-11)

The Android export stops at the file: the editor writes the APK to `Dist/` and the user installs it
(`adb install`, or the APK copied to the phone). A Run on device step beside Export, as other
engines' Build and Run: after the export, find adb (`$ANDROID_HOME/platform-tools/adb`), list the
devices it sees (a picker when more than one is attached, USB or wireless), `adb install -r` the
APK, start it (`adb shell am start -n <application id>/com.assiduousengine.player.GameActivity`),
and stream the game's logcat lines (`Engine`, `SDL`, `AndroidRuntime`) into the editor's Console.
What it needs is in place: the APK's path, the preset's application id, `RunProcess`, the SDK
folder (Preferences or `ANDROID_HOME`). Backlogged by the user at A4's export.

## Android: the brief squish when the phone is first turned (user 2026-11-11)

With pre-rotation (master e9aa18fe8 and the layers before it), turning the Pixel 6 shows a squished
picture for a moment on the first turn of a run (Debug build); later turns look right. The
swapchain log shows two rebuilds about a frame apart on every turn: Android reports the window's
new size a frame before the surface's new turn, so the first rebuild takes the old turn and the
next present's "suboptimal" makes the second. What was tried on 2026-11-11 and taken back out:

- Waiting for the new turn before rebuilding (no draw, up to 250 ms): worse, a squish on every
  turn. The surface did not report the new turn until a swapchain of the new size existed, so the
  wait ran out and drew the stale turn anyway.
- Rebuilding at once at the new size but drawing nothing until the new turn came (one frame
  later): no frame was drawn with a stale turn, yet the squish showed on many turns. The likely
  cause (not proven): until the app presents at the new size, the system shows its last frame
  stretched into the window's new shape, so anything that delays that first frame lengthens the
  squish, even skipping a wrong one.
- `ROTATION_ANIMATION_SEAMLESS` on the activity's window: worse, every turn squished and flashed
  the wrong size.

Seen again on 2026-11-15 (Debug, master 793aa189a, with the SDL surface-gap fix): still there, and
the user saw it on Sedulous's Sky Hopper too, so it is not one engine's difference.

To investigate: whether it is the first turned frame's cost in Debug (pipelines made on first use
for the turned present copy): time it in a RelWithDebInfo build first; if it stays, look at making
the turned frame's work ahead of the first turn, and at how other engines handle Android's rotation
with pre-rotation (the system's rotation animation, `ROTATION_ANIMATION_JUMPCUT`).

## Seeded: mountable content directories (user 2026-08-29)

Origin: reviewing Sedulous's VFS while building the editor's `data://` discovery+mount. Sedulous lets
a project MOUNT MULTIPLE content directories. The ask: allow an editor project to mount additional
content dirs beyond its own Sources/ - so authored content can be packaged (zip a data dir), shipped
to someone else, and they DOWNLOAD + MOUNT it into their editor project (asset packs, shared prefabs,
sample content). Builds on foundation.vfs (schemes/mounts) + the content DB.

Sketch: a project references N mounted content roots (its own + external packs); the content DB and
asset browser union them; GUID stability across packs (a pack's assets keep their guids so references
resolve after mounting). Decide: mount persistence (in project settings), conflict handling (same
guid in two packs), whether external mounts are read-only, and product/cook handling for mounted
sources. Relates to the `data://` discovery work + [[vfs-and-resource-stack]].

## Web: Firefox refuses our render bundles in read-only depth passes (user 2026-11-15)

Sky Hopper on the web draws wrong in Firefox (160, Windows) alone, with `Render bundle has
incompatible read-only flags: bundle has flags depth = false and stencil = true, while the pass has
flags depth = true and stencil = true` on every submit. Chrome, Opera, Safari and desktop WebGPU
(wgpu-native 29) are fine.

- **Firefox's bug, not ours.** A ten-line WebGPU page (a bundle created with `depthReadOnly: true`,
  executed in a depth-read-only pass, which the spec allows) fails the same way in Firefox 160 and
  passes in Opera. Firefox's `Device::CreateRenderBundleEncoder` (`dom/webgpu/Device.cpp`) copies a
  bundle descriptor's format, sample count, label and color formats, never `depthReadOnly` or
  `stencilReadOnly`, which stay false while `gfx/wgpu_bindings/src/client.rs` hands them to wgpu.
  Its conformance expectations mark the render-bundle cases of
  `attachment_compatibility:render_pass_or_bundle_and_pipeline,depth_stencil_read_only_write_state`
  as `expected: FAIL` (`implementation-status: backlog`); no Bugzilla bug was found for it
  (component Core :: Graphics: WebGPU, searched 2026-11-15). Filing one is worth it.
- **What hits it:** the transparent and world UI passes hold the scene depth read-only and execute
  bundles recorded read-only (`PipelineImpl.cpp`, `bd.depthReadOnly`); the opaque pass writes depth
  and is unaffected.
- **Fix when taken:** on WebGPU those two passes record their draws straight into the pass
  (`EmitDraw` takes the shared `RenderCommandEncoder`), chosen by a device capability the WebGPU
  backend clears, so no bundle reaches a read-only pass; Vulkan and DX12 keep bundles. Making the
  passes' depth writable instead is out: the transparent pass samples the opaque depth for soft
  particles.
- **Built, uncommitted:** a check in the WebGPU backend that names a bundle that may write an aspect
  its pass holds read-only (`LOG_ERROR`, once per encoder), with its test in RHI.WebGPU.Tests;
  native wgpu does not validate this, so it would catch a real mismatch of our own. It stayed silent
  in Firefox, which showed our flags right.

## Core.Tests hung once (2026-11-19)

A clang `ctest` run of Core.Tests (normally about 8.5 s) sat for 65 minutes at 0% CPU, every thread
in a futex wait, on master after the behavior rename (which does not touch Core). It could not be
attached to (ptrace scope), so the test case is unknown; five reruns with `-s -d` passed. Find it
by running the suite in a loop under `timeout` with `-s` until it hangs, then read the last test
case printed; the threading tests are the first suspects.

## Review EntityHandle against Core's handle (user 2026-11-22)

The RHI handles spec (`Specs/rhi-handles.md`) adds one generational handle and pool to Core and
moves the RHI, physics, navigation, audio and render graph ids onto it; `EntityHandle` stays the
scene's own for now (user, 2026-11-22). Review later whether it moves too: the scene's tables carry
more per slot (the entity's name, hierarchy and active state), so it moves only if Core's pool can
hold that at no cost to the scene's iteration, and the scene gains the pool's id stamp (a handle
from one scene failing in another, which `WeakSceneRef` covers for scripts today).

## Left over from the specs archived 2026-11-27 (the large ones)

The small leftovers are under "From the weekly backlog" below; the specs are in `Archive/<name>-history.md`.
- **C# on the Steam Deck** (dotnet-scripting D5d): the Deck's container build with C# compiled into
  the player; Holdout's Windows and Deck runs wait for it.
- **Debugging scripts from an outside editor** (code-editing, decision 4): a `launch.json` a code
  editor attaches with, per language.
- **Script call costs left each to its own decision** (scripting-typed-calls, "What remains"):
  AngelScript's and Luau's handler call (a prepared context per handler, a plain call when no
  debugger is attached), strings crossing by copy, and behavior lists kept contiguous. Each touches
  the debugger.

# From the weekly backlog (merged 2026-12-02)

What `weekly_backlog.md` held: seeded ideas, leftovers from archived specs and items queued by
week, each with its original dating.

## Specs not started, kept as specs (2026-11-02)

Proposed and still wanted; each spec holds its design:
- `Specs/2d-games.md`: 2D inside the 3D world, L0 to L7 (sprite fixes, sort layers, sprite sheets, a
  plane lock, a sample, tilemaps, editor tooling). Its orthographic camera came with render textures.
- `Specs/whiteboxing.md`: parametric blockout pieces driving a mesh and a collider, P0 to P3.
- `Specs/script-run-modules.md`: one script module per run, hot reload that migrates live state, P0
  to P2. Its origin was a fault seen on the Sedulous side; whether it is wanted here is the user's.
- `Specs/terrain-improvements.md` (proposed 2026-11-14): detiling, steep faces, distance scale,
  geomorphing, ground rules, authoring, T0 to T6.
- `Specs/online.md` (approved 2026-11-22, not started): online services behind a backend plugin,
  O0 to O7.

## Left over from the specs archived 2026-11-27

Each spec is in `Archive/<name>-history.md`, its banner saying what was built.
- **entity-events**: skip an entity event whose target has no handler for it before building the
  message (`OnEntityEvent` builds it always); the spec named it as the cost it makes easy to fix.
- **stability-recheck**: the TypeRegistry lock and the reverb race are only shown by TSan, which no
  lane runs; a project-level setting for the network peer caps (both clients stay at 64).
- **systems-as-plugins**: G7, plugin shaders (optional; `particle*.hlsl` and `terrain*.hlsl` are still
  in `Data/Engine/Shaders`); check that a sequence track of an absent plugin's kind (dialogue's line
  track) survives opening the sequence without the plugin, as unresolved components do.
- **script-backends-as-plugins**: a native export of a project with no language (NativeSample) run
  end to end; the editor and play in editor were run on it 2026-11-27.
- **run-and-behavior-naming**: two old names left, `SerializeSceneScriptSettings`
  (Engine.Behavior) and `GameEditorPage::StartGameScriptFromProject` (Editor.Play); decision 4, the
  spelling "behavior" everywhere (about 280 "behaviour" left, mostly comments, a few identifiers such
  as `ReplicateBehaviourState`, `BindBoxBehaviours`, `FillScriptBehaviour`; AngelScript's own API
  names are exempt).
- **native-behaviors**: the cooked property list checked against reflection when an object is made,
  faulting it on a mismatch (decided, not built); a cook after Reload Project Plugins (the asset's
  environment hash makes the next cook redo it, but nothing starts one).
- **code-editing**: an entity reference handler for log lines, once something logs entity references.
- **sequencer**: preview cuts in the editor's panel; sound when the panel plays (an editor scene has
  no audio group until it simulates); the later track kinds (time dilation, look-at, spawning a
  prefab). The first game's own cutscenes on sequences are that game's.
- **dialogue**: the cast's own checks in `dialogue_validate` (a duplicate id, a speaker with no
  mood); an indentation warning on the page; the smaller D2 items (`list(<name>)` values, a
  portrait per mood warning, adding every clip in a folder on the cast page). D7, the first game
  moved onto the plugin, is that game's.
- **dialogue-sample** (Millbrook): screenshots for its README; its export played on Linux.
- **csharp-shooter** (Holdout): F6, a README with pictures, its `Samples.json` entry, an Integration
  check that it reads and cooks (as Millbrook's), its Linux native export run; crouch, and the
  gamepad aim slowdown over an enemy.
- **dotnet-scripting**: a C# sample's export run on Windows (the user's).
- **scripting-typed-calls**: the measures on the web (desktop and phone browsers); the C# runtime's
  allocator (left undecided).

## Left over from the save slots spec (archived 2026-11-24)

- The docs site (its own repository): the saving page (`Saves`, `SaveStore`, slots,
  `Dialogue.useSave`, `Text.formatDate`, `Time.unixNow`) and the MCP save tools.
- Cloud saves (online.md, O4): a slot deleted on one machine while another was offline comes back
  from the other; a record of deleted slots in the global store is the likely answer.

## Left over from the property targets spec (archived 2026-11-24)

- Keying a baked environment field re-bakes the whole prefilter chain every frame a track moves it
  (`IBLSystem::PrecomputeEqual`: `skyMode`, `skyIntensity`, `skyRotation`, the procedural sky's
  colours, `sunIntensity`, `turbidity`). A sequence that dims the sky over a few seconds pays a
  bake a frame. The sun's direction already re-bakes only past an angle (`kSunRebakeCos`); the
  same throttle for the sky's fields, or keying them as live multipliers where they can be, would
  let them animate. Found while checking the spec's risk; not built (the first game keys the live
  fields).

## Left over from the RHI handles spec (archived 2026-11-23)

- The Validation layer's encoders check a bound pipeline only for null, not that it is live
  (`ValidatedRenderPassEncoder::SetPipeline`); a GPU backend's lookup reports a stale one, the
  layer does not. Bind groups and buffers bound through the encoders: the same check, to see.
- `EntityHandle` stays the scene's own (user, 2026-11-22); whether it moves onto Core handles is
  an item above ("Review EntityHandle against Core's handle").

## Left over from the specs archived 2026-11-02

The specs were checked against the code and the history and moved to `Documentation/Archive/`;
what each left open and no backlog held is here, by spec (the archived spec has the detail).
Marked "(to check)" where the check was by reading, not running.

- **async-resource-loading:** P4, the web pass (measure Pump in WebScene, chunk the worst decode);
  a scene load's progress per batch rather than the manager's whole (`GameInstance.cppm`); the
  model composite resource.
- **asset-variants:** ETC2, RDO knobs, GPU encoding, a per-asset per-platform override page; the
  "Future" refinements (a shared store, salting, a recook hash log, better downsamplers).
- **color-pipeline:** its "Known gaps": post-tonemap passes writing linear into a plain UNORM target
  (to check), the ImGui extension's raw byte colours, the terrain shader's fallback ramp constants.
- **custom-shaders:** the built-in depth and shadow pipelines' "vertex attribute not consumed"
  validation warnings.
- **data-layout:** `cube_sky`'s source and licence (the user's to look up). The editor's
  distribution carries no sample projects (`scripts/build-editor-dist.sh`).
- **editor-actions:** layer 7: (a) the assets browser publishes `EditorContext::AssetSelection()`,
  AssetsView's hand-bound Open/Rename/Duplicate become actions; (b) `project.import/cook/rebuild`;
  (c) `asset.*`; (d) `scene.entity.copyId`, `particle.emitter.*`, `animGraph.node.*`.
- **editor-gui:** ruling 17, a "System" theme following the platform; ruling 21, wireframe shading;
  ruling 15, vector fields stacked.
- **editor-gui-catalog:** its in-scope defects (a gradient stop's colour, undo merging, u8 wrap,
  Return-then-type, the collision shape's undo) were to land with tests in X3 to X6; only the
  engine-version one has a test found (to check the rest).
- **editor-lists-and-asset-slots:** P4, the generic asset page reflection-first (a `Ref<T>` as a typed
  slot, enums as a dropdown, the list widget); Editor.Generic is still serialize-scanned. It also
  carries reflection-track's P4.
- **engine-composition:** Pipeline.Registration still lists resource types by hand
  (`RegistrationImpl.cpp`) (to check).
- **game-native-code:** an end-to-end check in CI that builds, exports and runs the NativeSample.
- **game-ready-scripting2:** a bus's dynamic `subscribe` (build on need). Components keep their
  names (user, 2026-11-14), so no ScriptName sweep; its UI parts are obsolete.
- **i18n:** the library is built; left: (1) a string table asset and pipeline (CSV); (2) integration:
  the game host's and the editor's language, the script surface, `languageChanged`, the setting, the
  editor's own strings; (3) a font bake's charset from the tables.
- **import-window:** W4's wireframe view; a sound's bit depth among its facts; gain over 1 on "As
  imported".
- **lamplight:** P5's Integration.Mcp check (nothing in `Code/Integration` reads Lamplight, and
  AGENTS.md's list leaves it out); level 5 played through by the user.
- **masquerade:** P6: installed on the Deck; P4's two-machine and browser playtest and P5's look and
  sound check are the user's.
- **mcp-agent-access:** the Agent panel's chat window in the editor (the calls and their outcomes are
  the MCP panel's since 2026-11-04; parked questions for unattended calls still open); P2G, a game host in the
  player (`game_step`, `game_send_event`), largely met by the editor's PIE tools; P3: skills
  (`SkillAsset`, `skill_create`, prompts), progress over SSE, resource subscriptions.
- **mesh-lod:** weight-aware simplification, per-instance LOD buckets, cross-fades, LOD-aware physics
  cooking.
- **model-viewer:** model thumbnails on the tabs, once the tab bar takes icons.
- **msaa:** measured costs, then the default (play-in-editor draws at the project's MSAA since
  3c5eb6d9f); P3: the
  camera preview inset taking the main view's count; an alpha-to-coverage spike; the probes on
  Windows; DX12's sample-count queries cached.
- **paperkid:** the streak bonus the plan names was never built.
- **phong-material:** phase 4, Ed1's creature reimported for the user's look (tabled until after the
  Ed1 animation graph test).
- **property-animation:** review pass 10's test debt: an animator PingPong test (none exists), a
  negative speed, a Serialize round trip.
- **property-animation-editor:** ruling 1 (the commit returns the key remap); A4 (the loop default
  seeded from the animator); a dirty prompt as the scene page closes (needs a close veto); P3 polish
  (copy and paste keys, scale and ease, handle modes, a path in the viewport, box select in the curve
  view); P4's activation affordances.
- **reflection-track:** P3, the runtime gameplay surface; the particle facade (as consumers ask).
- **run-context:** P4 (optional), the run host installing script services from the run.
- **sample-gui-ports:** the exported players and the touch guide checked on the GUI.
- **scene-authoring-tools:** P1, a headless batched `scene_edit` / `prefab_edit` / `scene_outline`;
  P2, `page_edit` / `page_outline` (batched, one undo step per call); P3, list operations and
  script attach and override. Live single edits shipped as the per-operation tools.
- **scene-format-reference:** P2: pregeneration, a checked-in copy and its golden test; the editor's
  distribution staging `Documentation/Shipping` (`scripts/build-editor-dist.sh` stages none, so a
  distributed editor serves no `docs://`).
- **shared-libraries:** clang-cl unverified; section 7's SDK and exporter link driver.
- **source-path-p3-p4:** P4, a source-path lint.
- **terrain-holes:** holes from an image's alpha or a sibling `_holes.png`; a "fill all" action; a
  hole-aware CDLOD morph; the holes drawn over the heightfield page.
- **terrain-vegetation:** per-view fade prefixes.
- **vegetation-colliders:** its "not now": other shapes, streaming colliders, breakable vegetation.
- **vg-and-gui-lab:** its open limits: refusing to unload a library while its widgets live, the entity
  anchor, restyle scope and partial redraw, G5's formats and observable properties, G7's key repeat
  and keymap gaps, a binding that must not yield (to check against the GUI entries above).

## Queued 2026-12-02 (the plans clean-up): the uniform ring's bounds check can wrap

Noted in passing while the debug-draw minimize leak was chased (archived as
`Archive/prompt-debug-draw-minimize-leak-history.md`) and still so: `DynamicUniformRing`'s
`AllocateRange` and `MakeRoom` (`Render/Resources.cppm`) check `m_cursor + count` against
`m_slotsPerFrame` in u32, which wraps for a huge `count` and lets the check pass, turning a bad
count into a write past the frame's region of mapped GPU memory. Widen the sum (u64) or compare
`count > m_slotsPerFrame - m_cursor`; a test with a count near 2^32.

## Left over from the retained mesh scene spec (archived 2026-12-02)

`Archive/retained-render-scene-history.md`; the review's weaker points are the next section.

- **Whether extraction of meshes is removed** (the user's call). `--no-mesh-scene` still draws
  plain meshes from extraction, and Debug builds compare the two every 120 frames.
- **Step 0's unread parts**: the meshes the samples' prefab instances and run-time spawns add,
  and what `Compose.Prepare`'s 2.1 ms is spent on.
- **Hidden editor pages** keep their mesh scene as long as the scene exists, where motion history
  is dropped after a while; the memory per object needs a number.
- **More GPU time than items at rest** (measured 2026-12-01, RenderStressTest at 100000 spheres,
  medians of three): 16.1 ms against 13.3, the depth prepass +0.9 ms and the forward +1.7 ms, with
  the same draws, binds and pipeline counts; with everything moving the two are even. Not
  investigated (`~/Dev/CPP/benchmarks/results/three-engines-2026-12-01`).

## Queued 2026-11-29 (a review of the retained mesh scene): its weaker points

Found by reading, not measured or seen to fail; none draws a wrong picture today. To settle before
the mesh scene becomes the default or mesh extraction is removed:

- **Changed records are forgotten whether or not they were uploaded.** `BeginFrame` clears the list
  at the next sync, and the upload returns early without a trace when its grow or staging reserve
  fails (`InstanceTable.cppm`). The Debug comparison reads the CPU records, so it cannot see a
  stale GPU copy.
- **Any product change describes every mesh again.** The generation moves for every resource type
  and for evictions, so the editor and a streaming load will trigger it often; the cost at 100,000
  meshes is not measured.
- **Lists grow while a scene simulates but is not drawn.** The mesh manager's removed list is not
  deduplicated, and the moved and activity lists gain an entry per destroy-and-respawn.
- **`MeshScene::Compact` is never called outside tests.** Its header says free ranges close past
  half; the slot span only grows.
- **The level-of-detail memory clears itself past 65,536 entries** (`RememberLod`). Older than the
  mesh scene, but 100,000 objects with level chains would clear it every frame and lose the
  hysteresis.
- Small: `m_skinned` takes a duplicate when a skinned mesh's component is removed and added in one
  frame; `BeginFrame` reallocates the moved array every frame instead of swapping it.

## Queued 2026-11-29 (user, testing the render cost work): motion vectors in the debug view

Motion vectors show in the scene page's Shading chip, Render Textures, as `forward.velocity`
(`msaa.resolvedVelocity` under MSAA, where the multisampled target is hidden), but the view says
little:

- A view nothing reads motion vectors in (no TAA, temporal SSR or SSGI) writes zero motion since
  the forward pass leaves them out (`RenderRecordContext::needsMotion`), so the debug view of the
  velocity target is black. Choosing a velocity target in the debug view should count as a reader
  and turn motion on for that view.
- The editor blits the texture raw (`ViewDebugView` range 0 to 1, RGB; the menu sets neither range
  nor channel), and motion vectors are small signed offsets: leftward or upward motion clamps to
  black and slow motion is near black. Either a Motion semantic beside albedo and normal that
  encodes direction and speed, or range and channel controls on the Render Textures view.

## Queued 2026-11-26 (user, during the systems-as-plugins work): settings name asset types

A settings type shows an asset setting by its `assetType` attribute, which names the asset type the
editor's picker offers (`DialogueCastAsset`). The setting attributes moved from `engine.project` to
`foundation.settings` so a plugin's Foundation library (`Dialogue.Foundation`, which holds
`DialogueSettings`) can reach them; they are only string keys there, naming no type. But neither
Foundation nor `engine.project` should know about asset types: the attribute is the pipeline's and
the editor's notion. To revisit: where the asset-type attribute belongs, and how a settings type in a
Foundation library says what its Guid settings take without it.

## Queued 2026-11-25 (user, after the mesh slot fix): where the reference-to-asset join lives

Which asset types a reference slot offers (a `Ref<StaticMesh>` takes static and skinned mesh assets)
is answered by `editor::mcp::SourceAssetTypesFor` (`Editor.Mcp/SceneReferenceImpl.cpp`), written for
the MCP tools' scene reference. The inspector's picker reaches it through the context's
`SourceAssetTypesOf` hook, which `EditorSession.cppm` sets; the render settings profiles' pickers use
the same hook. So a question about the project and its pipeline (what builds into what) lives in the
MCP library. `Editor.Project` was proposed and the user is not sure it is the right place either: to
review where it belongs, then move it.

## Queued 2026-11-02 (user, after profiling the import preview): a time budget for GPU mesh uploads

The renderer puts a mesh on the GPU the first time it draws it, on the main thread inside the frame
(`GpuMeshCache::GetOrUpload`, `Foundation/Render/GpuMesh.cppm:65`, called from the mesh renderer's
resolves). A model shown for the first time uploads every mesh in one frame: profiled on BistroInterior
in a Debug editor (1,186 meshes, about a million triangles), one frame of 2,668 ms, 2,390 ms of it in
`shadow.resolve` (the shadow pass draws the new model first); every other frame's `shadow.resolve` is
at most 20 ms. Any scene or model shown for the first time pays it, not only the import preview.

Decided (user): a time budget per frame. The cache uploads at least one mesh a frame and, past the
budget, returns null for the rest, which draw a frame or two later (every caller already skips a null
mesh); `MeshRenderer::PrepareFrame` starts each frame's budget. Open when picked up: the default
budget (4 ms was the lean, configurable). Watch the one-shot captures: the model viewer's
`ThumbnailRenderer` stages a model, waits two frames and captures one render, so a big model would be
captured missing meshes; the cache should count the meshes it deferred last frame and such a capture
wait until that is zero (the editor's `viewport_screenshot` of a just-spawned model likewise). With a
test that a mesh over budget draws a frame later.

## Queued 2026-11-02 (user, an outside suggestion): a constant-time IsA by class ranges

To discuss: replacing the chain walk behind `IsA`/`Cast` with a range test. Number the classes in
depth-first order and keep each one's count of descendants; a class's descendants are then the
numbers just after its own, and "is X an A" is `u32(index(X) - index(A)) <= descendants(A)`,
one subtraction and compare whatever the depth. Today `IsDerivedFrom`
(`Core/RTTI/Object.cppm:45`) walks the single-inheritance chain comparing by `TypeId`, a few
steps at the depths this engine has. Questions: does a profile show `Cast` costing anything
(nothing measured yet; measure before building); the type set changes while running
(`TypeRegistry::Unregister`, types arriving and leaving with shared libraries, native game code,
dynamic extensions), so the numbering must be redone on each change and a type outside it falls
back to the walk; and each shared library holds its own copy of a `TypeInfo` (the reason the walk
compares ids), so the numbers live in the registry by id or are written to every copy. Callers
would not change either way.

## Queued 2026-10-31 (user, after a survey of the engine): transient textures reused within a frame

The render graph pools transient textures across frames only (`TransientTexturePool.cppm`: an
exact descriptor match, aged out after unused frames). `TryAcquire` takes the entry it hands out,
so two transients in one frame never share a texture even when one's last pass precedes the
other's first; `firstUsePass`/`lastUsePass` are recorded (`RenderGraph.cppm`, the lifetime pass)
and nothing reads them. The work: alias transients with disjoint lifetimes over the execution
order (return a texture to a per-frame free list after its last pass, or plan the assignment up
front), keep the barrier solver right across the handover (the next user starts from Undefined, so
its first access discards), and measure the memory it saves on the samples (a probe capture alone
makes five G-buffer transients per face).

## Queued 2026-10-31 (user, after a survey of the engine): input rebinding wired into the engine

Built 2026-11-20 (6d255f52b): the input subsystem applies the overrides, the run's save keeps them,
and scripts rebind, set and reset (`Input.rebind`, `setBinding`, `resetBinding`, ...). Left: a
script call that lists an action's bindings (`Input.describe` names only the control for the device
in hand), and tests through Code/Integration.

## Queued 2026-10-31 (user, after a survey of the engine): script hot reload resets transient state

To discuss: a script's reload during play re-instantiates each behaviour on the new class and
re-applies its serialized overrides; everything the script set at run time is lost
(`ScriptSubsystem.cppm:1070`, "transient script state resets; documented v1"). Questions: whether
to carry the old instance's fields across (by name and type, through reflection), what happens to
a field that changed type or went away, whether coroutines, timers and event subscriptions in
flight survive or restart, how the Level and Game scripts differ from behaviours, and what the two
backends can each offer (AngelScript and Luau hold state differently).

## Queued 2026-10-31 (user, after a survey of the engine): more editor testing

To discuss: most editor tests call widgets directly; pointer input is injected in a handful of
editor test files, and no editor test target imports `foundation.gui.testing` (its Finder and
Tester drive a GUI the way a user does; only Editor.App imports it, for the MCP input tools).
Tests of that kind build a panel, press its buttons and read the texts; cost tests assert
per-frame work budgets. Questions: which pages and dialogs get input-driven tests first, whether a
headless editor fixture can host a page for a Tester, whether to add idle-frame cost budgets, and
how these relate to the MCP-driven checks (`editor_click`, `editor_find`) done by hand today.

## Queued 2026-10-31 (user, after a survey of the engine): native components that migrate their state

To discuss: a game's native code is a project plugin package now, and Project > Reload Project
Plugins (`EditorSession::ReloadPlugins`) stops every run, captures each live scene as a snapshot,
unloads and loads the plugins again, and restores the scenes; a running game's state is not
carried (`Archive/game-native-code-history.md`, N6: run-bracketed reload only). Another design also
reloads with play stopped, but captures the live components, restores their state through
reflection and rolls back to the old binary when the new one fails to load or validate. Questions:
whether a package that fails to load should roll back to its last good build (today the reload
warns "some did not load" and the scenes restore without it), whether the reload should start
itself when a build finishes (it is a menu command today), and whether components should migrate
through reflection rather than the scene snapshot (what that buys over the wire format, which
already goes through the DataVersion gates).
## Queued 2026-10-30 (user, during the run spec): where the application time scale lives

To discuss: moving the application's time scale off `runtime::SubsystemManager`
(`SetTimeScale` / `TimeScale`, the outermost term of the time model: host delta x application x
run x scene). The subsystem manager is a registry and lifecycle driver; the time scale (and the
fixed step beside it, which scenes copy) is application configuration that rides along with it.
Questions: where it belongs (the application host, a time service the manager holds, the
application itself), what reads it today (the host's tick, `SceneSubsystem` seeding scenes, the
input runtime's per-action time scale), and whether the run spec's run tier changes the answer.
Left out of `Archive/run-context-history.md` ("Not in scope") and `Archive/subsystem-manager-rename-history.md`.

## Queued 2026-10-06 (user, PaperKid on TAA)

- **A flash during play in PaperKid's player** (user 2026-10-06): with TAA on and its jitter fixed
  (the per-view history keys, the pixel-based motion drop), the user saw flashing while riding a
  block in the desktop player. Not reproduced yet: 60 consecutive player frames on block 1's title
  and 3 s of play in the editor show only smooth drift (auto exposure adapting as cars pass, up to
  3 to 4%), and a 13-level drop that was the Route failed panel. Ask what flashes (the whole screen,
  the minimap, part of the scene) and when (the level start with its camera shake, a car, a throw),
  then capture it with `--screenshot-count` in the player. First suspect: auto exposure (it now snaps
  on a scene change, and the minimap no longer shares the main view's history).

## Queued 2026-10-02 (user, PaperKid)

- **A failed `run::loadScene` says nothing**: the project-folder player finds its scenes since
  6c3077e79 (`DefaultApplication::SetSceneDatabase`), but `loadScene` still returns false and
  `loadSceneAsync` 0 with no log line (`DefaultApplicationImpl.cpp`, around `loadScene`). Log it.
- **The loading screen shows only at the player's boot** (found 2026-10-04; corrected 2026-10-10):
  the player does show the project's `loadingDocumentId` (or a built-in splash) while its default
  scene loads (`PlayerApplication::PushSplash`, since 3aff5736, 2026-08-02), but a script's
  `loadScene` / `loadSceneAsync` and the editor's Play show nothing. When built: a loading screen
  belongs to the RUN that is loading, not the shared screen tier, or every editor Game tab shows it
  (Documentation/Archive/run-screens-history.md: each run has its own tier with run screens on; the overlay
  API, `PushScreenOverlay` / `RemoveScreenOverlay`, has no run yet and only the shared tier's
  overlay layer; give it a run as `ScreensFor` has, keeping truly global overlays, a debug badge,
  shared). Check what Sedulous does first.
- **Save data follow-up** (2026-10-04, Documentation/Archive/save-data-history.md "Not now"; the
  MCP tools for play in editor's saves were built with the save slots, 2026-11-24): the player's audio
  volumes are still written at shutdown only, not through the atomic write at the moment they change.
- **Recheck on the GUI: the Console panel squeezed very short** (found 2026-10-03): with the dock's
  top area at 97% of the window, the old editor asserted binding a row past the Console's filtered
  rows. The Console is a GUI list since 96cd9cad4 and that code is gone; try the 97% layout once.
- **Every new particle system has the same random seed** (found 2026-10-03, PaperKid's confetti):
  `ParticleSystem`'s default seed is one constant, so two systems in an effect spawn their
  particles in identical places and only the last drawn shows (four confetti colours drew as one
  green). PaperKid's `fx.py` seeds each system by name. Fix: give a system a fresh seed when the
  particle page (and `asset_create`'s default) adds one.

## Queued 2026-09-23 (user, during the terrain holes work)

- **A blank flat heightfield cannot be dug into** (confirmed): a blank is zero-filled, sample 0
  = Min Height, and the lower brush (SculptRaise with a negative strength) clamps at sample 0;
  editing Min Height moves the whole plane. Build: a base height on blank creation (a fresh
  flat sits mid-range), or a "base height" field on the heightfield page that re-quantizes.

## Queued 2026-09-23 (the editor main-thread work)

- **Large source scene parse on the UI thread**: with the binds async, a scene page's remaining
  UI-thread cost is the XML parse of the source (Bistro prefab: 49 MB, 2.7 s of a 2.9 s open).
  Options: parse on a worker (page shows a placeholder until the scene lands) or a binary source
  form for machine-generated scenes. Measure with the page's `opened scene` line.
- **Texture finalize at ~100 ms** (Bistro open after the settle-reload fix, Debug + validation):
  44 of 816 finalizes past 50 ms, all `Texture`, tightly clustered at 90-105 ms - a uniform
  wait, not size-proportional (a transfer-batch submit + wait?). Not a freeze (the burst pops in
  over 20 s at the 2 ms pump budget); measure in RelWithDebInfo before chasing, per the user
  (Debug-only shader compile / pipeline creation is expected and not this).
- **Remove the vegetation legacy reader** (`ReadsDataVersionsFrom(1)` on
  `TerrainVegetationComponent`) once the user's scenes are re-saved at version 2.
- **Per-mesh import bookkeeping** (~0.5 s of Bistro's 0.9 s main-thread import): ClaimInstance +
  XML envelope writes per mesh; a batched claim if a bigger model shows it.

## Open follow-ups filed during week 2026-09-05 (moved 2026-09-12)

Small items left open inside that week's DONE/audit sections; the full write-ups are in
week-2026-09-05.md under the section named.

- **Net, deferred with the unification ruling** ("Net: unification ruling"): IPv6 (the u64
  DatagramEndpoint packs an IPv4 quad; `HttpClientImpl.cpp` says the sockets are IPv4). TLS is
  built (Net.Tls, af4cdb00c). The Win32 host-resolution path is written but the MSVC lane is the
  user's to run.

## Seeded: occlusion culling (user schedule 2026-08-26)

Origin: Documentation/Parity/LumixEngine/parity-2026-08-26.md - occlusion
culling is called out as ABSENT ON BOTH SIDES (the GPU-driven bullet + the
gap list). Draconic already culls by view frustum (brute-force bounding
sphere, default-off - [[view-frustum-culling]]) and by screen-coverage LOD,
but NOTHING skips geometry hidden BEHIND other geometry, so a dense interior
still pays for every occluded draw. `DrawIndirect` exists in the RHI and is
UNUSED - occlusion culling is the natural first consumer of a GPU-driven path.

Goal: skip (or GPU-cull) draws whose bounds are fully occluded, layered on top
of the existing frustum + coverage culls, per view.

Approach decision is the FIRST gate (design before build):
- **Hi-Z GPU occlusion (two-phase)**: we already run a depth prepass (MRT /
  depth-prepass, [[renderer-postfx-plan]]); build a Hi-Z depth pyramid from it
  and test each object's bounds against the coarsest covering mip, then a
  second pass for the false-negatives. Pairs with the unused `DrawIndirect` and
  is the modern GPU-driven shape - but WebGPU has no cheap GPU->CPU readback, so
  the cull result must stay on-GPU (indirect draw args), not stall the CPU.
- **CPU software occlusion**: rasterize a few chosen occluders into a tiny
  depth buffer and test bounds CPU-side. Portable (no backend divergence, works
  on the Null device + headless tests), no readback latency, but needs
  occluder selection and costs CPU.
- Portability-first is the house bias (Vulkan + WebGPU + DX12), so weigh the
  Hi-Z path's WebGPU story carefully; a CPU pre-pass may be the pragmatic v1
  with the GPU path as the follow-on that also lights up `DrawIndirect`.

Open questions for week start:
- Which path (Hi-Z GPU vs CPU software vs hybrid), and does v1 target meshes
  only (like the LOD v1) or also terrain chunks / instanced sets?
- Occluder selection: all opaque geometry, or a curated occluder set?
- Interaction with clustered-forward + the depth prepass already in the graph
  (occlusion wants to run AFTER prepass, BEFORE the opaque pass records draws).
- Test story: coverage math is unit-testable headless (bounds-vs-Hi-Z or
  bounds-vs-software-depth); on-screen = a boxes-behind-a-wall probe.

## Seeded: investigate deferred rendering (user 2026-08-26)

> Checked 2026-10-10: not investigated; no decision doc. `Systems/renderer.md` lists
> deferred / visibility-buffer rendering as a v1 non-goal. Since the seed, the forward pass writes
> a fifth target, diffuse albedo, for SSGI (02ed2d57), which brings a G-buffer closer.

Origin: same parity doc - Draconic is clustered FORWARD (GPU-built froxels,
16px tiles, MSAA-compatible) while Lumix is DEFERRED (CPU-built 64px clusters,
cheaper at high light counts, no MSAA). Several Lumix-ahead items downstream of
having a G-buffer: deferred G-buffer decals (ours are v1 forward
fullscreen-tri-per-decal blends - [[decals]]), cheaper many-lights.

This is an INVESTIGATION, not a build - produce a written recommendation, not a
renderer rewrite. The question: should Draconic add a deferred (or hybrid /
visibility-buffer) lighting path, or stay clustered-forward?

Grounding the investigation must not skip:
- We ALREADY write a fat MRT in the forward path (SV_Target1 view-space normal,
  Target2 motion, Target3 roughness/metallic - the terrain PS + mesh PS write
  the full 4-target GBUFFER the post stack reads). So a deferred path is closer
  than "from scratch" - it moves lighting to a fullscreen pass over that buffer.
- What forward BUYS us that a naive deferred loses: MSAA (clustered-forward is
  MSAA-compatible; classic deferred is not), portability (the whole
  Vulkan/WebGPU/DX12 clustered-forward + froxel + post infrastructure is built
  and test-covered - [[renderer-roadmap-status]]), and per-material shading.
- What deferred BUYS: high-light-count cost, G-buffer decals, and a cleaner
  many-effects G-buffer surface - weigh against the above.
- Consider the MODERN alternatives, not just classic deferred: a hybrid (deferred
  opaque + forward transparents/MSAA-edge), or a visibility-buffer / deferred-
  texturing path that sidesteps the fat-G-buffer bandwidth. Note the dead
  mesh-shader + ray-tracing pipeline objects that exist unused (parity §1 LOD).

Deliverable: a decision doc (Documentation/Specs/ or a Parity follow-up) with a
recommendation - stay forward, add an OPTIONAL deferred path, or go hybrid - and
if "add", a phased sketch. No renderer code this week.

## Seeded: contact shadows (user 2026-08-26)

Origin: same parity doc - "Lumix-only: contact shadows (SSS)" (also in Lumix's
deferred-effects list). Draconic ships CSM (cascaded shadow maps, texel-snapped,
per-cascade caster culling - [[renderer-roadmap-status]], shadows track) but has
NO screen-space contact shadows, so fine contact occlusion the cascade
resolution misses (the gap right where objects touch a surface, thin-feature
peter-panning) is absent.

What they are: a SHORT-RANGE screen-space ray march along the light direction
through the DEPTH buffer, adding fine occlusion at contact points. COMPLEMENTS
CSM (min of the two shadow terms), does not replace it.

Why it fits cleanly: we already have a depth prepass + the directional light in
the terrain/mesh view UBO. A contact-shadow term reads depth + light dir,
marches a handful of steps in screen space, and attenuates the DIRECT sun term.
Portable - it needs only the depth buffer, so it works Vulkan / WebGPU / DX12
with no special feature (unlike the DX12-only Lumix effects).

Scope for the week: a directional-light (sun) contact-shadow term with the usual
knobs (step count, max world distance, thickness), combined with the CSM sample.

Open questions for week start:
- Where it slots: folded into the forward lighting sun sample (cheapest, reuses
  the depth already bound) vs a separate screen-space pass writing a shadow
  factor the lighting reads.
- Noise/undersampling: dither the march start and let TAA resolve it (we have TAA
  - [[renderer-postfx-plan]]); pick step count vs cost.
- Sun-only v1 vs also the strongest local lights (defer locals unless cheap).
- Tests: a probe where an object hovering just above a surface shows a contact
  shadow CSM alone misses; Vk/WebGPU parity; the no-op case (contact shadows off)
  stays byte-identical.

## Seeded: CDLOD morph for terrain seam quality (user 2026-08-26)

Origin: same parity doc, terrain section - "Verdict: Lumix-ahead on seam
quality, Draconic-ahead on culling; CDLOD morph is Draconic's documented
deferral." Our terrain HARD-SWITCHES chunk LODs and hides the resulting cracks
with double-sided skirts (Terrain.cppm:124-146), which is robust and portable
but POPS at the transition; Lumix geomorphs at ring boundaries for popping-free
seams. This closes that gap. It was explicitly deferred in terrain.md and the
[[terrain-track]] deferral list.

Goal: continuous (CDLOD-style) LOD - in the terrain VS, morph a chunk's
higher-detail vertices toward their lower-detail PARENT positions across a
transition band as the camera nears the LOD switch, so a chunk blends smoothly
into the next level instead of snapping. Popping-free seams, no skirt pop.

Why it fits our model (and stays portable): it is a VERTEX-SHADER change, not
tessellation - the shared 65x65 chunk grid morphs odd vertices toward their even
(parent-grid) neighbours by a per-vertex morph factor derived from camera
distance vs the chunk's LOD range; height re-sampled from the already-bound
height texture. No hull/domain shader, so the WebGPU-portability ruling
(terrain.md:165-167, one path incl. WebGPU) HOLDS.

Scope for the week: the morph factor (per chunk, from its screen-coverage LOD
distance band - align the morph window to the EXISTING coverage LOD selection +
hysteresis, [[view-frustum-culling]] / mesh-lod coverage math) + the VS vertex
morph + a decision on skirts (morph aligns edges, so skirts may shrink to a
safety net or drop). Terrain-only.

Open questions for week start:
- Morph-factor source: a per-chunk uniform LOD-range (start/end) the VS lerps
  over, vs fully per-vertex - keep it aligned with the coverage LOD + hysteresis
  that already picks the chunk LOD so the morph completes exactly at the switch.
- The DEPTH/shadow VS: morph there too (so shadows match) or keep the coarse
  clamp (shadow-pass LOD clamping already exists) - matching avoids self-shadow
  swim.
- Skirts: keep as a belt-and-suspenders crack guard, or remove once the morph
  aligns boundary edges - measure.
- Tests: the morph-factor math is unit-testable headless (distance -> factor,
  boundary continuity); a Vk/WebGPU terrain probe that the morphed boundary is
  seamless (band-edge vertices agree with the neighbour LOD); morph-off stays
  byte-identical to today.

## Seeded: erosion + hole cutting for terrain (user 2026-08-26)

> Checked 2026-10-10: hole cutting is BUILT (`Archive/terrain-holes-history.md` P0-P2, 2026-09-23: a
> per-sample cut plane, the Cut Holes brush, the alpha-tested rim; 0da5fcb7, c0a2ed66, efa2266a),
> differing from the sketch below (a per-sample plane, not a 1-bit sidecar; holed chunks get their
> own index buffers). Its small leftovers: a hole overlay on the heightfield page, and the spec's
> "fill all" and `_holes.png` items. Erosion is still open.

Origin: same parity doc, terrain section - "Both lack erosion + hole cutting"
and (holes/caves) "Both absent". Both are documented Draconic deferrals
([[terrain-track]] deferral list: holes, erosion/derived bakes). We already have
strong terrain sculpt: headless-testable brush cores (raise/lower/smooth/flatten,
Heightfield.cppm), region-delta undo per stroke, live BumpVersion re-upload. Two
DISTINCT workstreams hang off that spine - pick phasing at week start.

### Erosion (a heightfield transform)

What: hydraulic + thermal erosion on the heightfield samples - carve drainage,
settle talus slopes, deposit sediment - the natural-terrain look sculpting alone
cannot cheaply make. It is a SAMPLE-MATH op on the pure Heightfield model (the
headless-testable layer), so it reuses the sculpt spine: region-delta (or
full-field) undo + BumpVersion re-upload; no render change.

Scope: a terrain-page/tool BAKE with parameters - thermal (talus angle) as the
cheap starter, then hydraulic (droplet or grid, iterations / rain / evaporation /
sediment capacity). Live as a whole-terrain bake button and/or an erosion brush.
Open Qs: whole-field vs brush; a reusable Heightfield::Erode* core the sculpt
tool and a page button both call; determinism (seeded) for the headless tests.

### Hole cutting (a new terrain channel + render + physics)

What: mask out terrain cells for caves / cellar mouths / tunnels - a per-texel
HOLE MASK; the renderer skips holed cells and physics skips collision there.

The pieces:
- **Data**: a dedicated hole raster on the terrain (1 bit/texel), cooked to a
  sidecar exactly like the splat weights / palette streams (and DELETED-when-empty
  per the on-demand-sidecar rule just fixed). A hole BRUSH paints it on/off on
  the same brush spine.
- **Render**: v1 = sample the hole mask in the terrain PS and `discard` holed
  cells (portable, alpha-test-style, works Vk/WebGPU/DX12); crisp index-level cell
  skip at chunk build is the follow-on. Watch the interaction with skirts + the
  CDLOD morph at hole edges.
- **Physics**: Jolt HeightFieldShape already supports non-colliding cells
  (`cNoCollisionValue` - the collider path pads with it today, [[terrain-track]]);
  holed samples map to that at shape build, so collision opens up for free through
  the existing shared-Ref<Heightfield> collider. Verify the mapping.

Open Qs: hole-mask storage (dedicated 1-bit raster vs a sentinel height like some
engines use) - a dedicated mask is cleaner and avoids height aliasing; render
approach (PS discard v1 vs index skip); edge cleanup where a hole meets a skirt
or a morph band.

Tests: erosion core is deterministic + headless (seeded field -> expected
carve/deposit); hole mask round-trips through cook (present/absent + delete);
a Vk/WebGPU probe that a holed cell renders nothing and a Jolt test that a ray
passes through a holed cell but hits an unholed one.

## Left over from terrain vegetation (built through P2; checked 2026-10-10)

The seed of 2026-08-26 (grass / vegetation / foliage for terrain) was built to
`Archive/terrain-vegetation-history.md` P0-P2: splat-driven grass as per-chunk instanced sets (95db51e0),
the painted density mask and wind (a477bd3f, b834ae39), the prop scatter brush (12998377), and
since then solid layers with trunk capsules (8f0f6ead). What the spec left as P3, each its own
seed:

- **Baked octahedral impostors** as the far LOD: the impostors seed below.
- **GPU-driven scatter and culling** over `DrawIndirect`, which the engine does not use yet.
- **Grass riding the CDLOD-morphed surface**, waiting on the CDLOD morph seed above.

## Left over from root motion and IK (built 2026-10-05; checked 2026-10-10)

The seeds of 2026-08-26 for root motion and inverse kinematics were built to their specs
(`Archive/root-motion-history.md` P0-P3, `Archive/inverse-kinematics-history.md` P0-P4: the clip bake and strip, the
graph's blended deltas, the Entity / Character / Script modes, the editor's travel views; the
two-bone and aim solvers, foot IK, the components, bone pickers and gizmos, the proofs in
PaperKid, Sky Hopper and Snowline). What the seeds or the specs left open:

- **An N-bone solver (FABRIK or CCD)** for longer chains (spines, tails, tentacles): named in the
  IK seed, left out of the spec ("seed it when a game needs it"). Only two-bone and aim exist.
  IK runs as components after the graph, not as graph nodes (the spec's choice over Lumix's).
- **The graph page's preview running IK**: deferred in IK P4, since the graph page previews an
  asset with no entity to take IK from; give the page its own IK preview controls when a game
  needs one.
- **A cull distance for foot IK**: deferred in IK P3 (no main camera at that layer); a viewer
  point a script sets, past which foot IK stops probing.
- **Vertical root motion for a character**: Character mode walks, it does not climb (the
  delta's vertical is ignored), so a jump, climb or vault clip cannot carry a physics
  character up. Entity mode keeps vertical when the clip extracts it.

## Seeded: ragdoll (user 2026-08-26)

Origin: parity doc - "Both absent: ragdoll (Lumix REMOVED theirs; Draconic has
Jolt's Ragdoll / SkeletonMapper VENDORED but UNWIRED)." So unlike most gaps this
is a WIRING job, not a port: `ThirdParty/JoltPhysics/Jolt/Physics/Ragdoll/`
(Ragdoll.cpp/.h) + Jolt's SkeletonMapper already ship; nothing above the physics
layer drives them. We have the skeleton + Jolt world + CharacterVirtual
([[physics-p1]]) + the animation pose to feed it.

Goal: physics-driven skeletons - bones become constrained rigid bodies for
death/impact reactions, and (powered/active ragdoll) blend between the animated
pose and the simulation.

The pieces:
- **Ragdoll asset** - per-bone collision shapes + joint constraints (limits)
  built FROM the skeleton, authored/generated (Jolt's RagdollSettings shape).
- **Activate** - switch a character from animated to simulated: instantiate the
  Jolt Ragdoll, seed body poses from the current animated pose (no snap).
- **Read-back** - map the simulated body transforms back onto the skeleton pose
  (Jolt SkeletonMapper does exactly this) so skinning follows the simulation.
- **Blend (follow-on)** - powered ragdoll / partial (upper-body hit reaction) /
  get-up, driving Jolt motors toward the animated pose.

Scope for the week: likely spec + P0 = a ragdoll asset from the skeleton +
full-body activate + SkeletonMapper read-back (a character that goes limp on a
trigger). Powered/partial/get-up as P1.

Open questions for week start: where the ragdoll asset lives + how it is authored
(from the skeleton page? auto-generated shapes?); the animator <-> ragdoll
hand-off (pose seeding + read-back each frame); interaction with CharacterVirtual
(disable the controller while simulated); LOD/sleep for many ragdolls.

Tests: asset build from a skeleton (bodies + joints match the bone hierarchy);
activate seeds bodies from the pose (no first-frame snap); SkeletonMapper
read-back drives the pose (headless, a dropped ragdoll settles); ragdoll-off is
byte-identical (animation plays normally).

## Seeded: morph target animations (user 2026-08-26)

Origin: parity doc - "Both absent: ... morph targets (Draconic has a RESERVED
SEAM AnimationPose.cppm:23 + importer TODO; Lumix ZERO TRACE)." A chance to get
AHEAD, not just reach parity: the runtime pose already reserves
`morphWeights` (per-morph-target weights, `HasMorphWeights()`), and glTF carries
morph targets natively - so the seam exists, the import path just does not read
them yet.

Goal: blend-shape / morph-target animation - per-vertex position (+ optional
normal) DELTAS blended by weight, for facial expressions, shape variation, and
authored deform animation.

The pipeline (mirrors the skin/LOD stream shape we already cook):
- **Import** - the glTF loader ([[image-model-port]]) reads the primitive morph
  targets (position/normal deltas per target) + default weights + any animation
  channels that target the weights array (the importer TODO).
- **Cook/store** - the cooked mesh gains a MORPH-TARGET stream (N targets of
  vertex deltas) beside the geometry/skin streams; version bump = the migration
  (pre-bump meshes = zero targets).
- **Drive weights** - per-target weights over time. Our property/timeline
  animation is decisive (parity) - weights can ride a weight track, or a
  dedicated morph channel on the clip; the reserved `AnimationPose.morphWeights`
  carries them into the frame.
- **Apply** - the skinning VS sums `pos += sum(w_i * delta_i)` BEFORE the bone
  palette (a small loop for facial rigs; a sparse/compute path if target counts
  grow). Portable - delta buffers bound + a weights uniform, no special feature.

Scope for the week: likely spec + P0 = import + cook the delta stream + VS apply
with SET/scripted weights (a face mesh deforms when a weight changes); animating
the weights via clips/property animation as P1.

Open questions for week start:
- Weight-count budget + the VS-loop-vs-compute threshold (facial rigs are few
  targets; some assets have dozens).
- Deltas: positions only vs positions + normals (lighting on strong morphs).
- Where weights are authored/driven: reuse the property-animation channels vs a
  dedicated morph track on the clip.
- Interaction with skinning (morph THEN skin) + motion vectors (prev-frame
  weights, mirroring the prev-frame bone palette we already keep).

Tests: import round-trips N targets + deltas; VS apply moves vertices by the
weighted sum (a pixel/vertex probe: weight 0 == base mesh byte-identical, weight
1 == the target); weights animate over a clip; compat (a no-morph mesh loads as
zero targets, byte-identical).

## Seeded: animation compression (user 2026-08-26)

Origin: parity doc - "Compression: Lumix decisive - constant-track collapse +
per-channel bit-packing driven by authored error tolerances + smallest-three
quats, with in-editor size stats. Draconic stores RAW f32 keys
(AnimationResource.cppm:163) - THOUGH variable keyframe density + cubic tangents
are preserved (the better substrate for a future compressor)." So we pay full
raw-key memory/bandwidth, but our data model is the RIGHT substrate to compress.

Goal: an offline (cook-time) clip compressor with error-bounded quality, a
compact runtime form the sampler decodes, and editor size stats.

The techniques (biggest-win-first):
- **Constant-track collapse** - a track whose keys never change (within epsilon)
  collapses to ONE value; huge for the many bones a clip does not move.
- **Keyframe reduction** - drop keys the curve can reconstruct within an AUTHORED
  per-channel error tolerance, exploiting the cubic tangents we already keep
  (fit-and-cull, not fixed decimation).
- **Quantization / bit-packing** - rotations as SMALLEST-THREE quats (drop the
  largest component, N-bit each + index); translations/scales range-packed per
  track to the authored precision.
- **Editor size stats** - per-clip before/after on the clip page (Lumix's parity
  feature).

Scope for the week: P0 = constant-track collapse + error-bounded keyframe
reduction (the memory/quality wins, minimal format churn); P1 = quantization /
bit-packing + the smallest-three quat form + the editor stats. Clip resource
version bump = the migration (raw clips still load; re-cook compresses).

Open questions for week start:
- Error tolerance: a global default + per-clip (or per-channel) override; the
  metric is POSE error (bone position/rotation deviation), not raw key delta, so
  a distant bone tolerates more angular error.
- Runtime cost: the sampler must decode the compact form cheaply (the sample hot
  path); keep the smallest-three unpack + range-expand branch-light.
- Ordering vs mesh LOD's meshopt work: independent, but both are cook-time size
  wins worth landing behind a size-report so regressions are visible.

Tests: a compressed clip samples within the authored tolerance of the raw clip
at every frame (per-bone pose-error bound, headless); a constant track collapses
to one key; measured size reduction logged by the cook test; sampler round-trip
(compress -> decode == within tolerance).

## Seeded: stochastic (hashed) alpha for cutout surfaces (user 2026-08-26)

Its half "alpha-coverage-preserving mips" is built: coverage kept in every mip (cfc672efa), the
importer turning it on per alpha-tested material (0dfeb8cee); tests in TexturePipelineTests.

- **Stochastic / hashed alpha (SHADER)**: alpha-test with a per-pixel HASHED threshold so the
  cutout DISSOLVES smoothly (order-independent) instead of a hard binary edge, and mip transitions
  stop shimmering; TAA resolves the dither to smooth coverage. A per-material option on
  alpha-tested surfaces. Confirm the reading of "stochastic mips" first (hashed-alpha testing vs
  stochastic mip-level selection); jitter the hash per frame so TAA integrates it. Tests: the
  dither is deterministic and TAA-stable (probe).

## Seeded: impostors - octahedral bake as final LOD (user 2026-08-26)

Origin: parity doc - "Lumix ships octahedral IMPOSTORS (bake + runtime + shadow)
... impostor baking as the last LOD"; Draconic's mesh-LOD chain ends at the
COARSEST REAL MESH (no impostor level). Also the deferred P2 of the grass item
seeded this week. An impostor is a single billboard that samples a baked
octahedral atlas of a mesh's appearance from many view directions - it REPLACES
geometry entirely at extreme distance (forests, rock fields, distant props), the
biggest far-field win for dense vegetation.

Goal: an octahedral impostor as the LOD level AFTER the last real mesh LOD -
bake, runtime billboard, and a cheap shadow.

The pieces (builds on shipped mesh LOD [[mesh-lod-track]] + instanced mesh
[[instanced-mesh]]):
- **Bake (offline/editor)** - render N x N octahedral views of the mesh into an
  atlas: albedo + packed NORMAL (so it still lights) + DEPTH (parallax / edge).
  An editor bake step (the reflection-probe bake is the precedent for an
  editor-driven capture) producing an impostor asset / a mesh-LOD extension.
- **Runtime** - a camera-facing billboard, selected by the SAME coverage LOD math
  beyond the last mesh LOD; the VS/PS pick the octahedral cell by view direction
  (optionally blend the nearest cells to hide the pop), lit via the baked normal.
- **Shadow** - the impostor casts a cheap shadow (Lumix bakes this too).

Scope for the week: likely spec + P0 = bake + runtime billboard for ONE mesh at
extreme distance (a tree that becomes a card far away, view-correct). Cell
blending, shadow, and instanced-crowd integration (grass/forest) as follow-ons.

Open questions for week start:
- Atlas resolution + view count (octahedral grid density, e.g. 8x8-16x16);
  hemispherical (ground props) vs full sphere.
- Channels: albedo + normal + depth (depth for parallax/soft edge) - budget vs
  quality.
- Integration point: a SYNTHETIC final level in the mesh LOD chain (one
  Ref<StaticMesh> stays, coverage picks the impostor) vs a separate component.
- Adjacent-cell blend to hide the octahedral pop; where the bake runs + asset
  storage; the shadow-caster form.

Tests: bake produces a view-indexed atlas; the runtime billboard picks the
correct cell for a given view direction (the impostor from angle X matches the
real mesh's silhouette within tolerance, headless/probe); coverage LOD selects
the impostor beyond the last mesh LOD; impostor-off = the mesh chain unchanged.

## Seeded: investigate large world support (user 2026-08-26)

Origin: parity doc - "Lumix-ahead on WORLD SCALE - DVec3 double-precision
positions + camera-relative getRelativeMatrix. Draconic is FLOAT-ONLY: no
large-world support." Our scene transforms store `Float3` positions, so beyond a
few km from origin f32 precision degrades - vertex swim, z-fighting, physics
jitter. INVESTIGATE first (does our content need it, and which approach), not a
committed build.

The approaches, cheapest-first (the investigation should tier + recommend):
- **Camera-relative rendering (the pragmatic first step)**: keep float storage,
  but translate geometry to be RELATIVE TO THE CAMERA before the GPU (subtract the
  camera position at high precision on the CPU, upload camera-relative matrices).
  Fixes the VISIBLE jitter/z-fighting with no storage change, and is PORTABLE -
  GPUs are float-only, so rendering MUST go camera-relative even if positions
  become double later. Likely the recommended v1; moderate, high-value.
- **Double-precision scene positions (Lumix's DVec3)**: store positions as f64,
  derive camera-relative float matrices for rendering. Fixes gameplay/physics math
  far out too, but INVASIVE (the whole transform system + serialization + physics
  interop; Jolt is float unless the heavy double build is used). Only if truly
  planet-scale.
- **Floating origin / rebasing**: periodically recenter the world around the
  player (shift all positions) to stay near origin - simpler than double, but
  needs discontinuity handling + touches anything caching world positions.
- Relates to the STREAMING/PAGING gap (parity: both absent; Draconic documents
  multi-terrain tiling as the interim) - tiles with local origins compose with any
  of the above.

Deliverable: a recommendation - do our target games need large worlds, and if so
which tier (almost certainly camera-relative rendering FIRST since it is the
portable prerequisite, double/floating-origin only if the scale demands it) - with
a phased sketch. No large-world code this week beyond a possible camera-relative
spike if the investigation lands early.

Open questions for week start: the target world SCALE (what do the games actually
need - a big level, or planet-scale?); how camera-relative threads through the
render graph + the froxel/clustered-forward view UBOs + shadows (all consume view
matrices); physics far-from-origin behaviour (Jolt float limits); whether
multi-terrain tiling already covers the near-term need.

## Seeded: memory profiling (user 2026-08-26)

> Checked 2026-10-10: the data source is built (memory tags and byte tracking, ea498f3c;
> `MemoryTagReport()` in `Core/Memory/MemoryTag.cppm`, tagged per subsystem since week 2026-08-29),
> but nothing outside Core calls it: the live and peak readout, the graph over time and the panel
> remain, as below.

Origin: parity doc - Lumix has "a hierarchical MEMORY profiler with tag
allocators ... memory profiler UI grouping live allocations by stack tree";
"Draconic: no memory profiling" (called out as part of "Draconic's WIDEST editor
gap" with the CPU/GPU timeline). We already have the PRIMITIVE:
`TrackingAllocator` reports LiveBytes / TotalBytesAllocated / PeakBytes
(Core/Memory/TrackingAllocator.cppm) - what is missing is per-subsystem
attribution and a VIEW. Pairs with the GPU-profiler + profiler-visualization item
seeded this week (memory is the third panel beside CPU + GPU).

Goal: know WHERE memory goes (per subsystem/tag: render, physics, audio, scene,
UI, ...) with live + peak + an over-frame graph, and catch growth/leaks.

The pieces (build on TrackingAllocator):
- **Tagged allocators** - a per-subsystem tag/category so live/peak ROLL UP by
  owner (Lumix's tag allocators). Cleanest on our stack: a `TrackingAllocator`
  instance per subsystem (or a tag threaded through Allocate), reported into a
  registry.
- **Aggregation** - a registry that each frame collects per-tag live/total/peak
  (the numbers TrackingAllocator already exposes).
- **View** - a memory panel: grouped bars/tree by tag + a memory-over-TIME graph,
  UNIFIED into the profiler visualization (same panel as CPU/GPU). Compile-gated
  debug tool, not shipped in dist.
- **Stretch** - call-site / stack-tree grouping for leak hunting (ASAN already
  covers hard leaks; this is for growth attribution).

Scope for the week: P0 = per-subsystem tagged tracking + the aggregation registry
+ a live/peak readout and over-frame graph (reuse TrackingAllocator per
subsystem); stack-tree/call-site grouping deferred. Land the panel INTO the
profiler-viz work so there is one profiler surface, not three.

Open questions for week start:
- Tag assignment: a TrackingAllocator per subsystem (natural given the type
  exists) vs a tag argument on Allocate (finer but more invasive) - start
  per-allocator.
- Overhead: keep tracking cheap + compile-gated (the CPU profiler is already
  gated); atomics on the hot alloc path only when enabled.
- UI home: fold into the profiler-visualization panel (shared timeline) rather
  than a separate window.

Tests: a tagged-allocator registry rolls up per-tag live/peak correctly (allocate
+ free under tags, assert the rollup, headless); peak tracks the high-water mark;
tracking-off (gated out) is zero-overhead.

Context: the data source shipped with I5 this week (per-tag live/peak/total +
`MemoryTagReport()` rollup rows - record in week-2026-08-29.md); the
panel/graph work here remains.

## Seeded: crash reporting + dumps (user 2026-08-26)

> Checked 2026-10-10: Linux has a fatal-signal backtrace to stderr (9efd2a9d, 39cfdce1, 03d7b742;
> `LinuxSystem.cpp`, installed by `ApplicationHost`). Remaining: Windows (`InstallCrashBacktrace`
> is a no-op there, `WriteBacktrace` prints raw addresses), the crash report file with a log tail
> and build id, minidumps, offline symbolication and a "force crash" command.
> Checked 2026-11-18: Windows done. `InstallCrashBacktrace` in `Win32System.cpp` installs an
> unhandled exception filter and a SIGABRT handler. Each prints the exception, the address and a
> backtrace of module offsets, and writes a minidump plus a .txt copy to the user data folder's
> `crashes`, from a reporter thread so a stack overflow is covered too. `WriteBacktrace` prints
> module offsets. Remaining: the log tail and build id in the report, Linux minidumps (it relies on
> system core dumps), offline symbolication and a "force crash" command.
> Checked 2026-12-02: also built since, a per-thread crash note saying what the crashing thread was
> doing (448b286ea, f3b14d92e). The remaining list above stands.

Origin: parity doc, editor platform - Lumix has "crash reporting (WINDOWS)";
Draconic has none. A chance to be AHEAD via portability: Lumix's is Windows-only,
ours should be CROSS-PLATFORM (Linux + Windows; web is separate) - the house bias
is platform logic in Core/System BACKENDS, not #if ([[naming-full-and-backend-fanout]]).

Goal: on an unhandled crash (segfault / abort / unhandled exception), capture a
STACK TRACE + a minimal dump + the log tail to a crash folder, so a crash in the
editor or the exported PLAYER leaves a diagnosable artifact instead of vanishing.

The pieces (a Core/System platform feature, per-backend):
- **Handler install** - POSIX: `SIGSEGV`/`SIGABRT`/`SIGFPE` handlers; Win32:
  `SetUnhandledExceptionFilter`. Async-signal-SAFE on the POSIX path (minimal
  work, no allocation in the handler).
- **Capture** - a backtrace (POSIX `backtrace` / Win32 StackWalk) + the crashing
  context; include build id/version, loaded modules, and the recent LOG TAIL (the
  logger already buffers).
- **Write** - a crash report file in the user-data dir (`GetUserDataDirectory`);
  Win32 minidump via `MiniDumpWriteDump` (dbghelp) as the richer artifact.
- **Symbolication** - resolve frames to symbols (DEBUG builds carry them -
  [[dev-build-config]]); in-process `backtrace_symbols` now, offline addr2line on
  raw offset+build-id as the robust path.

Scope for the week: P0 = install the handler + write a stack trace + log tail +
build/version to the user-data crash folder on POSIX and Win32 (raw frames if
symbolication is not ready). Win32 minidump + any upload/telemetry are follow-ons
(upload is an outward-facing decision - keep local-only by default).

Open questions for week start:
- Symbolication path (in-process vs offline addr2line on offsets + a stored build
  id) and whether dist strips symbols.
- What the report contains (stack, log tail, version, OS/GPU info) + the format.
- Editor AND exported player both install it (the player is where field crashes
  happen); web/Emscripten is out of scope (browser handles it).
- Signal-safety discipline on the POSIX handler; re-entrancy / double-fault guard.

Tests: the report WRITER formats + writes a given synthetic stack/context + log
tail correctly (headless); install/uninstall of the handler is clean; a
dev-only "force crash" command verifies end-to-end manually (a real crash is not
unit-testable).

## Seeded: real-time global illumination (user 2026-09-03)

> Checked 2026-12-02: tier 1, SSGI, is built (4e49a87ef, 73e5078cf, 02ed2d577, fix 702cf7fc4).
> Tiers 2 and 3, the surfel cache and the open rulings below remain.

Origin: user request 2026-09-03; design discussion in-session. Constraint that
decides everything: WEBGPU-FIRST - hardware ray tracing does not exist on the
web target, so HWRT can only ever be a native-only enhancement behind
capability flags (the RT pipeline objects in Vulkan/DX12 are dormant but
proven - Sample021/028), never the GI itself.

Recommended ladder (agreed direction, not yet signed off):
- **Tier 1 - SSGI**: "SSR for diffuse" - cosine-weighted screen rays sampling
  last frame's lit color, sky/probe fallback on miss, temporal accumulation.
  Rides the existing SsrPassImpl trace core + GTAO sampling + TAA/motion
  vectors. Small, ships on every backend, kills the flat-ambient look.
- **Tier 2 - irradiance probe volumes (the backbone)**: IrradianceVolumeComponent
  grid of diffuse probes; DDGI-style octahedral irradiance + mean/variance
  depth for visibility weighting (anti-leak) - or SH9, resurrecting the
  deferred SH9 item from [[reflection-probes-plan]]. Updates amortized
  round-robin through the EXISTING runtime probe-capture path (N probes/frame,
  time-of-day-speed dynamism, no RT needed). Dynamic objects sample the
  volume; specular stays reflection probes + SSR. Plain textures + compute =
  WebGPU-safe.
- **Tier 3 (later)**: ray-traced probe UPDATES against a scene BVH - compute
  traversal everywhere, dormant HWRT natively. Upgrades tier 2's update speed,
  not its representation.

Rejected: voxel cone tracing (poor clustered-forward + WebGPU fit, dated),
SDF-GI/Lumen-style (needs a mesh-distance-field pipeline we don't have; thin
walls leak; live terrain sculpting would invalidate the global SDF
constantly; the SDF only answers WHERE a ray hits - a surface-radiance cache
as big as the SDF layer is still needed on top).
Radiance cascades = watching brief only.

SURFEL-CACHE GI (GIBS/SEED family) - evaluated 2026-09-03, the candidate
EVOLUTION of tier 3 (not a step before it): screen-spawned world-persistent
surfels accumulating irradiance via rays; no content pipeline, no thin-wall
problem, dynamic/skinned-friendly, ~MBs of memory, multi-bounce ~free
(surfels sample surfels), ray count scales with surfel count not resolution
(software-BVH friendly, WebGPU-feasible: compute + atomics + indirect).
Gated on the scene BVH (shared with the lightmap baker - build once, use
thrice) and on debug views (surfel systems fail by boiling/flicker, hardest
class to debug blind). It COMPOSES with tier 2, never replaces it:
never-seen areas have no surfels, so probe volumes stay as the fallback
layer; specular stays SSR + reflection probes. Decision point: once the BVH
exists, choose RT-updated probes vs surfel cache over probe fallback.

Open rulings for week start: probe encoding (DDGI octahedral+depth vs SH9),
volume placement/authoring UX, SSGI half-res vs full-res, where the indirect
term lands in the forward shader (replaces ambient for lit pixels).

## Seeded: lightmap baking (user 2026-09-03)

Origin: user request 2026-09-03; design discussion in-session. LAST in the
decided order (after debug views -> SSGI -> probe volumes). A PIPELINE
feature more than a renderer one - the cook substrate (content-hash recipes,
headless CLI, WriteData sidecars) and the nav-bake editor precedent (progress
UI, parallel bake, partial rebake, stage viz) are exactly the needed shape.

Recommended shape (not yet signed off):
- **UV2 unwrap**: vendor xatlas (MIT - fits the license rule). Chart
  generation at model import or bake time; meshoptimizer does not unwrap.
- **Baker core**: GPU compute progressive path tracer (Godot/Bakery-style):
  lightmap-space G-buffer raster (position/normal per texel via a UV2-space
  pass), CPU SAH BVH of the static scene uploaded to compute, accumulate
  bounces, dilate, a-trous denoise. Host-side tool = Vulkan/DX12 regardless of
  the web runtime; dormant HWRT can accelerate later. AVOID vendoring embree
  (heavyweight; collides with [[vendored-binary-portability]]).
- **Directionality**: L1 SH lightmaps (~4 textures, Witness/Bakery-style) so
  normal maps survive on static geometry. RGBA16F first; this is the concrete
  forcing function for the BC6H gap in the parity doc.
- **Runtime**: per-instance UV2 atlas scale/offset + "lightmap static" flag on
  MeshRenderer; forward shader substitutes lightmap irradiance for
  probe/ambient diffuse on static instances. Dynamic objects sample the GI
  tier-2 probe volume - and the SAME baker bakes those probes, so static and
  dynamic agree.
- **RULING NEEDED**: GPU path tracing is not byte-deterministic across GPUs,
  which collides with the cook's same-input->byte-identical philosophy.
  Proposed: lightmaps are an AUTHORED ARTIFACT (explicit bake action, stored
  source-side like the baked navmesh), not a cook product - cook stays
  deterministic, bake uses whatever hardware is present.

Checked 2026-10-10: tier 1, SSGI, is built (4e49a87e, 73e5078c, 02ed2d57); tiers 2 and 3, the
surfel cache and the open rulings remain. Steps 1 and 2 of the order below are done.

DECIDED ORDER (user 2026-09-03) across all four renderer seeds:
1. debug views -> 2. GI tier 1 (SSGI) -> 3. GI tier 2 (probe volumes) ->
4. lightmap baking LAST. Runtime probe updates / RT acceleration remain a
later follow-on; the baker's scene BVH seeds GI tier 3 - build once, use
twice.

## Backlog absorbed from roadmap.md (archived 2026-09-01)

The engine roadmap synced to reality and moved to Documentation/Archive/
roadmap-history.md; everything still open there lives HERE now (the weekly docs
are the one planning surface). Grouped by track, each with its trigger/state. Checked
2026-10-10: finished items removed (save-game, export hardening, BC6H and the normal-map fix,
the WebSocket client and web export integration, the importer chooser):

**Core hardening (build when a consumer appears)**
- Local convenience test-runner (one command -> all ctest presets).
- SIMD hot-path migration - MEASURED and deferred: the naive swap was ~1.05x;
  a real win needs data kept in SIMD across a whole hot loop. Profile-gated.
- Concurrent / lock-free containers (only the JobSystem's internal deque exists).
- Allocators: general-purpose heap (TLSF/buddy) + debug guard-page/quarantine.
- Unicode normalization + collation (basic decode/encode only today).
- Pak compression (zstd/lz4; kCompressionNone today) + runtime write/watch.

**Rendering**
- Texture cook tail: KTX2/basis import (the WASM/Android transcode path). BC6H and the
  normal-map fix shipped (0be5a25f, 78655c02).
- GPU memory sub-allocation: Vulkan -> VMA, DX12 -> D3D12MA (one allocation per
  resource today; the vkAllocateMemory-FAILED warnings stay as the tripwire).
- Spatial acceleration STRUCTURE (BVH/octree) - brute-force sphere culling
  shipped; dense/shadowed scenes are the trigger.
- Post-processing phases 4/5 - auto exposure and the grading LUT shipped
  (`Systems/post-processing-config.md`); depth of field, vignette, motion blur and phase 5
  (per-camera overrides, post volumes) remain.
- The DX12 blit pipeline (D3DCompile in `DxDevice.cppm`): run it on Windows once (its stale
  TODO comment went in 8c71c4f7b).
- GPU-compute particle sim (CPU sim + full authoring triad shipped).
- Scene streaming / partitioning.

**Subsystems**
- Behavior trees (navmesh/pathfinding/crowd complete; this is the AI half).
- Networking tail: per-field bitmask delta (replication diffs per component),
  project-settings -> NetworkStartup
  (`SetNetworkStartup` has no caller), Win32 socket backend validation; the
  net-extraction spec (P1-P4) is written and unbuilt.

**Portability**
- Web tail: Firefox was tried and refuses our render bundles (fa7afa1ba); its workaround is an
  item above ("Web: Firefox refuses our render bundles").

**Editor + MVP closer**
- Asset browser: dropping an asset into the viewport to spawn it, and assets other than a
  prefab (a prefab dropped on the hierarchy spawns, `HierarchyViewImpl.cpp`).

## Backlog absorbed from navigation.md (archived 2026-09-01)

The navigation track doc moved to Documentation/Archive/navigation-history.md
(COMPLETE + review PASS; terrain surfaces feed the bake since 2026-08-31).
Still open, each with its trigger:

- **Editor on-screen verify (user sign-off owed)**: the P4b Bake button + zone
  gizmo + inspector flow, exercised in a real editor session.
- **Async bake**: BakeNavigationZone stays SYNCHRONOUS by ruling; go async
  (job system + progress) only when a MEASURED bake stutters (>~100ms on a real
  zone). The call site is one function, so the move is mechanical.
- **Interactive box-extents gizmo handles**: a SHARED problem - decals, probes,
  and nav zones all want the same handles. Build ONE shared helper for all
  three when any of them needs it; never a nav-specific one.
- **NavigationTool (viewport tool + panel)**: the genuine trigger is modal
  authoring - off-mesh LINK placement (jump/ladder) or walkable-AREA painting.
  Build the tool then, on the parked IViewportTool + tool_panel seams.
- **P2 features**: cross-zone stitching/portals, dynamic obstacles
  (DetourTileCache - or possibly just RebakeNavigationZoneRegion triggers,
  which shipped 2026-09-02 with the full partial-rebake chain), NavBlocker
  volumes. (The MCP `navigation_bake` tool shipped, c08cec05.)
  Terrain-as-bake-source is DONE (0c05ad89), the bake is TILED + PARALLEL
  (toggleable) and partial rebake is wired end to end - do not re-plan
  any of those.
- **Lumix nav parity round: ALL FOUR DONE 2026-09-02** - full record in
  week-2026-08-29.md (per-agent speed/stopDistance, agent introspection,
  tiled bake + per-tile regen, bake stage viz). USER VISUAL VERIFY owed
  (agent labels, stage overlay, tiled zone in a real session).

## Backlog absorbed from docking-v2.md (archived 2026-09-01)

The docking-v2 doc moved to Documentation/Archive/docking-v2-history.md (BUILT
2026-08-24: Linux OS-chromed floats, drop preview + tab chip, close-veto,
stuck-drag watchdog). Still open:

- **Recheck on GUI.Docking - secondary-window viewport render** (the editor docks through
  GUI.Docking since 85c7927ab, so this may be gone): a detached viewport only draws
  while the main window is visible. The window loop is ruled out (all windows
  render uniformly - verified); suspects in order: the page's offscreen scene
  render scheduling after a float (host rebind), present/acquire when the
  primary is occluded, UIHost single-window update routing starving the
  float's layout. Needs a live session to bisect.
- **User visual verify on Wayland**: float a panel (OS title bar + close/
  resize/snap working), re-dock via header drag (chip + drop preview, window
  stays put) and via double-click, dirty-page veto on the OS close button.
- **Optional, unprompted-by-need**: dock-zone hints from OS window-move events
  (platforms that report positions mid-move; not Wayland), and a user setting
  over SetOSChromeOverride if anyone wants borderless Linux floats back.

## Backlog absorbed from Core.md (archived 2026-09-01)

The Core implementation plan moved to Documentation/Archive/Core-history.md
(done + load-bearing; the archive stamp corrects its stale §10 - most of that
list shipped). Genuinely still open:

- **Win32 runtime validation depth**: the Win32 System/Threading backends and
  MSVC build are CI-green as COMPILATION; runtime validation on real Windows
  (incl. CaptureStackBackTrace on the assert path) has never had a proper
  pass. Rides any real Windows session. (A Windows session ran the tests, 148 of 148, the dev
  loop and hot reload in week 2026-09-05; the assert path is still unexercised.)
- **Async IO**: no async file API exists; no consumer has needed one (the job
  system + sync streams cover the cook and streaming paths so far). Build when
  a measured stall names it.
- **DynamicLibrary name/extension resolution**: callers pass full platform
  file names today. Minor; build with the first real plugin consumer (the
  plugin SYSTEM itself is phase-never by MVP ruling - static-link modules).

(Lock-free containers, TLSF/guard allocators, Unicode collation, pak
compression are in the roadmap-absorbed backlog above - not duplicated here.)

## Backlog absorbed from renderer-improvements.md (archived 2026-09-01)

The renderer optimization backlog moved to Documentation/Archive/
renderer-improvements-history.md (the full measured analysis lives there; this
is the work list). Priority order preserved:

1. **Parallel command recording + draw-list sort (1a)** - THE priority. (Checked 2026-12-02:
   the forward pass records through per-worker bundles, the instance table writes in parallel
   (27cd8d401), and the mesh scene's cull, grouping and sort run in jobs (1975b58d4, 6455dc861,
   7db04035c); the shadow cascades and the atlas still record on one thread, `PipelineImpl.cpp`
   `SetExecute`.) The
   Godot 4.7 A/B (same RTX 2060, shadows on) put Draconic ~40% behind per
   sphere at 144k, and the entire gap is single-threaded CPU: BuildDrawList
   sort 6.47ms, pass record single-threaded while extraction is already
   job-parallel. renderer.md section 7 pre-designed the thread-range seam;
   fill it. Target: CPU below the ~30ms GPU -> GPU-bound -> Godot parity.
2. **Shadow instance reuse across cascades (1b), de-dup fills (1c)**: the instance table writes
   each record once (on master since 2026-11-25, `Archive/instance-table-history.md` Results) and
   de-duplicated the fills; per-cascade index lists measured no net win after the upload cost.
   Left only if a profile shows `shadow.resolve` again.
4. **MultiMesh deferrals** - compact per-instance data (144B -> 3x4 48B),
   per-instance LOD selection (pairs with GPU-driven), coarse spatial-split
   culling for huge sets, no-prepass mode for cheap-shading crowds (must stay
   a MODE - the prepass feeds SSAO/motion vectors), static shadow caching for
   static crowds.
5. **GPU-driven / indirect-draw path** - the designed-not-built seam (batches
   produce indirect args, compute cull drops in). Build AFTER 1a shows its
   ceiling; they share the submission-interface assumption.
6. **Spatial acceleration structure (BVH/octree)** - same item as the
   roadmap-absorbed entry above; drops in behind the existing cull seam
   (worldCenter/worldRadius are the ready-made index). Trigger: a profile
   where culling dominates (many objects x many views/lights). A stress-test
   no-op by construction (everything framed).
7. **Feature backlog** - SSR polish (reproject, Hi-Z, stochastic GGX, IBL
   de-double-count, metallic tint), OIT transparency, reflection-probe
   parallax/blend extensions, further post passes - as product needs pull.

Shadow knobs (distance/far-fade/per-cascade culls) SHIPPED and tunable;
remaining shadow perf is item 2 or accepting the far cascade's honest GPU cost.

## Backlog folder absorbed (Documentation/Backlog -> Archive, 2026-09-01)

All 21 Backlog docs moved to Documentation/Archive/*-history.md; still-open
items live HERE, corrected against the tree. The archives keep the full detail
(measurements, per-issue diagnoses, growth paths) - this is the index.

**Subsystem follow-ups (all consumer/demand-gated; details in each archive):**
- *Input*: per-player device pairing (awaits a split-screen consumer),
  action-triggered haptics (a script can rumble since eef9d560), per-scene input.
- *Audio*: the grain-bank GROWTH PATH a-d (in-loop-out cues -> parameter
  system -> blend cues -> composite cues; grown, never big-bang ported -
  user ruling 2026-07-19). (Issue I7 is done: 63e79bae, 4b830b03, 43c95317.)
- *Physics*: convex decomposition (V-HACD vendoring decision), gravity
  volumes, JPH_DEBUG_RENDERER wiring, per-world Jolt job-pool consolidation.
  (Contacts into per-entity script handlers shipped, 960b0352.)
- *Scripting*: live-state-preserving hot reload (blocked on a getter
  convention), script-defined editor tooling hooks, debugger P2 profiler /
  P3 remote transport / P4 extras, luau-analyze CLI (P5b), delegate
  funcdefs registered per reflected signature (facades register the shapes they use,
  `RegisterDelegateShape`, fdddcb56f; also a carried weekly item), Entity type into the
  script contract lib, Coroutine namespace completeness. CORRECTION: Wren
  retirement is DONE (backend set = AngelScript + Luau) - the archive's
  "deferred by the user" note is stale.
- *Networking*: the refinement list (per-field bitmask delta, priority/bandwidth
  budget; client interpolation, ranged-float quantization and a relevance radius are built;
  congestion/encryption/authority/lockstep/IPv6/web transports/
  NAT+services later) + Win32 socket validation - the one genuinely
  UNVERIFIED surface. Supersedes the shorter roadmap-absorbed networking
  entry above.
- *VG*: overlay-tier MSAA (resolve-attachment plumbing is the real work),
  EvenOdd clip paths, nested clips - all deferred by choice post-#121.
- *Web (task #112)*: (A) WebSocketTransport + native WS accept path BUILT
  2026-09-01. OWED: the user browser
  smoke (native host, the net demo recipe; browser WebScene joins,
  replicated state moves) - node cannot proxy WS so the browser proof is
  manual by design. Then (B) Firefox compat, (C) audio autoplay
  resume-on-gesture + AS browser smoke.

**Editor polish (remaining after P1/P2 shipped; recheck each on the GUI editor, 85c7927ab):**
import-dialogs audit,
theming-gaps audit (hardcoded colors -> palette), authored SVG icons for the
placeholder spots, docking feel (hit zones, drag preview, re-dock hysteresis),
per-page panel-size persistence in editor settings.

**Build times (task #136):** MEASURED (profile in the archive: clean 228s,
ThirdParty ~46%, 3 chokepoint interface edges with 90+ TU fan-out). Reduced-BMI interfaces
and LLD landed (8b51e8fff: summed compile time 145 to 50 minutes). CORRECTION to the candidate levers: ccache is BANNED with modules
(proven stale-BMI corruption) - that lever is dead; the live ones left are
interface hygiene on the fat modules, module splits, split-dwarf, and
ThirdParty rebuild confirmation.

**Issues triage (user-filed, 2026-08-08) - still open (checked 2026-10-10; I1, I2, I5, I6, I7
and I10 are done):** I4 memory ballooning (the root cause fixed and instrumented; cache eviction
and the partial header parse remain), I8 Linux exported-player colors (hardened: the swapchain
format is logged and the tonemap encodes for a non-sRGB target, 1b552069; the user's retest is
owed), I11 scene-pass MSAA (shipped, its probes rerun with the effect stack at 4x, MsaaProbeTests; what
it left is under "Left over from the specs archived 2026-11-02").

**Deferred-by-design (do NOT build without a user go-ahead):** GPU particle
sim, post 4/5 (1-3 VERIFIED 2026-09-03 - unblocked, still needs the
go-ahead), AS debugger P2/P3, draconic.gui
(parked entirely - the keyframes fix shipped), SIMD layout migration, web
pthreads, the WebGPU map-flush MemCompare. (Skinned crowds GRADUATED -
shipped, no longer on this list.)

**Superseded records now archive-only:** parity-2026-08 (replaced by the
Parity/ folder surveys; its MISSING list is stale - navigation, terrain,
property animation all shipped since), editor-pages-gap (the coverage gap
CLOSED - every asset type opens), gui-gaps (moot while draconic.gui is
parked), sedulous-backport (raw commit lists for the OTHER repo's back-port -
consult when that work resumes).

## Backlog absorbed from asset-thumbnails.md (archived 2026-09-01)

The thumbnail spec moved to Documentation/Archive/asset-thumbnails-history.md -
generation is DONE (13 asset types across the CPU lane + the GPU stage; CPU
tripwire 5, scene tripwire 8). Still open:

- **P4 tail**: picker-DIALOG thumbnails DONE 2026-09-01 (record in
  week-2026-08-29.md; live row refresh on OnThumbnailReady deferred until
  Function grows multicast/tokens, the UI-core P4 item). Remaining: a
  settings knob for thumbnail size, and a cache-maintenance action
  (clear/regenerate all; the cache dir is <project>/.cache/thumbs, safe to
  delete).
- **On-device pixel probe for the GPU stage**: needs an editor-host harness
  (RenderSubsystem + SceneSubsystem + resources + a cooked product) no test
  target stands up today - the one honest test gap in the track.
- **Terrain thumbnail** stays icon-by-ruling (recorded in terrain-backlog.md).

## Carried from week-2026-08-29 (incomplete; moved 2026-09-07)

Still-open items from last week that had no entry here. Completed items stay in
week-2026-08-29.md as that week's record; the full write-ups are there too -
this is the list, with the section to read for each.

### Work items

1. **AngelScript delegate funcdef surface** (Fable, not urgent): facades register the delegate
   shapes they use (`RegisterDelegateShape`, fdddcb56f); left: auto-registration per reflected
   delegate-param signature, and the misnamed `ScriptDelegate` (double(double)). Read:
   "AngelScript delegate funcdef surface is ad-hoc".
2. **Spline P2 remainder**: scatter-along-spline, particle spline opcode, road
   extrusion (P0/P1/path-follow DONE 2026-08-31). Read: "spline + spline editor".
3. **Renderer debug views remainder**: pixel inspector, wipe/compare, semantic
   coverage for terrain/sprite/unlit shaders when needed (layers 1 + 2 LANDED
   2026-09-03). Read: "renderer debug views in the editor viewport".
4. **Bone attachments**: BoneAttachmentComponent is DONE 2026-10-29 (1eac3373b,
   with 0829bdb28; record in week-2026-10-24). STILL OPEN: the drop-pure-joint-nodes import
   option, which RIDES the import-UX planning pass (merge-meshes); an attached bone
   node must survive it. Read: "bone attachments + joint-node import noise".
5. **PaperKid editor-use feedback** (still open): seed input map / bus layout / UI theme
   for new projects (font, sky, primitives already seeded); WASD default input
   map; detached window does not render its viewport unless the main window is visible (the
   same recheck as docking's secondary-window bug).
6. **Asset-variants sign-off (a)**: the web pak selection is MANIFEST-FREE
   (pak-name convention) - needs the user ruling, or a manifest gets built.
   (b) browser/mobile functional check of the variant paks = user UAT.

### Verifications owed (user visual)

- Texture page UX pass: profiles row on top, Content then Sampling, the lint
  on a Normal + sRGB combination, Cooks-to updating with usage/compression.
  Cooks-to now reads "BC6H" for HDR assets (2026-09-07).
- Screen-Space GI on a lit scene (coloured wall near a floor bleeds; stable
  under camera motion) + the grain retest, still and moving.

## APPROVED, QUEUED: acceleration-structure sizing (user 2026-09-07 - "keep it in the weekly, don't do it yet")

Raptor's CreateAccelStruct allocates a FIXED 256 KB buffer (VkDevice.cppm
init(..., 256 * 1024)) and nothing anywhere calls
vkGetAccelerationStructureBuildSizesKHR: AccelStructDesc carries no geometry,
so creation cannot size, and BuildBottom/TopLevelAccelStruct never validates
the AS or scratch capacity. Small builds fit the floor and work (the Beef
port floored at 1 KB, which is why ITS builds were rejected); anything past
256 KB fails silently at build. Ray tracing has NO Raptor test - the recording
-only test the agent cites is the Beef one. PROPOSED (needs the user's call,
it changes the shared RHI surface and touches DX12 which cannot be built
here). Design APPROVED by the user 2026-09-07; scheduling deferred - do not start
until asked. (1) Device::QueryAccelStructSizes(const AccelStructBuildDesc&,
AccelStructSizes& out) returning {structureBytes, scratchBytes,
updateScratchBytes} - Vulkan via vkGetAccelerationStructureBuildSizesKHR,
DX12 via GetRaytracingAccelerationStructurePrebuildInfo, Null returns a
deterministic estimate, Validation forwards; (2) AccelStructDesc gains
`u64 sizeBytes` (0 = the backend's floor, kept for the existing callers);
(3) Build* validates dst capacity + scratch size against the query and
reports (Validation layer error), instead of letting the driver reject.
Then a Vulkan probe: one triangle BLAS + one-instance TLAS build + trace.

## Seeded: depth-ordered transform update + per-phase system lists (user 2026-09-20)

Origin: the pre-Beef "Assiduous" experiments (C# and Beef rewrites of Raptor's core, in
/home/robert/Dev/CS/GameEngine/{CSharp,Beef}/Assiduous, notes in
/home/robert/Dev/CS/GameEngine/ARCHITECTURE.md sections 11.3 and 11.4). That tree may go
away, so the whole design is written down here. The agent of the time called it "the one
considered divergence" from Raptor's scene and reported it "built, and it removed more than it
added". NOT started on Raptor; the user asked what the remark was, then to file it.

### What Raptor does today (Scene::UpdateTransforms, Foundation/Scene/SceneImpl.cpp)

`TransformData`, one per entity slot in a parallel array: `Transform local; Float4x4 worldMatrix,
prevWorldMatrix; EntityHandle parent, firstChild, lastChild, nextSibling, prevSibling; bool
dirty, updatedThisFrame`. Intrusive doubly-linked sibling lists with head AND tail on the parent
and back-pointers, so append and remove are O(1). Three details each encode a bug already paid
for, and any replacement must keep them:
- `effectiveActive`, a cached bit = the entity's own active flag AND every ancestor's, on the
  entity slot, recomputed by a pruning subtree walk at the three choke points that can change
  it (set-active, reparent, creation); ALL runtime gating reads it, never the raw flag.
- Dirty marking cascades DOWN the subtree and UP to the root. Up exists only because the update
  scans for dirty TOPS, and an ancestor must be marked to be found.
- Two passes. Pass one walks last frame's updated-index list and, for entities now clean, copies
  world into previous-world: a stopped object reports a zero motion vector instead of a stale
  smear (TAA/motion blur). Pass two is a linear scan of every slot for alive dirty nodes whose
  parent is absent or clean, recursing depth-first from each; not roots-only because a freshly
  REPARENTED entity under a clean parent is a top a roots-only scan misses (the symptom was
  pasted/duplicated children rendering at the origin).

### The experiment's design (TransformHierarchy.cs / TransformHierarchy.bf)

Entries kept SORTED BY DEPTH: `mByDepth[depth]` is a list of node indices; each node records
`Depth` and `BucketSlot` (its position in its bucket) so removal is O(1) swap-back (move the
last entry into the slot, fix that entry's BucketSlot, pop). `AddToBucket` grows the bucket
list as needed. `SetParent` = Detach, Attach, `Redepth(index, parentDepth + 1)` which removes
and re-adds the node and recurses over the subtree (each child depth + 1), marking each dirty.
Roots sit at depth 0. The update, verbatim in shape:

```
Update():
  for index in updatedLastFrame:            // pass one, as Raptor's
    if !alive: continue
    if dirty: continue                       // still moving; keep last frame's
    prevWorld[index] = world[index]; updatedThisFrame = false
  updatedLastFrame.clear()
  for depth in 0..byDepth.count:            // pass two: one forward pass, parents final first
    for index in byDepth[depth]:
      if !alive: continue
      parentUpdated = parent != None && nodes[parent].updatedThisFrame
      effectiveActive = active && (parent == None || nodes[parent].effectiveActive)
      if !dirty && !parentUpdated: updatedThisFrame = false; continue
      prevWorld[index] = world[index]
      world[index] = parent == None ? local.ToMatrix() : local.ToMatrix() * world[parent]
      dirty = false; updatedThisFrame = true; updatedLastFrame.add(index)
MarkDirty(index): nodes[index].dirty = true   // ONE node; no cascade either way
```

What that removes from Raptor's version: (1) the UP-cascade in MarkDirty (a node updates when it
is dirty OR its parent updated, and the parent's flag is already final - the top-scan the
up-cascade served is gone); (2) the DOWN-cascade too (descendants notice through parentUpdated);
(3) the choke-point recomputation of effectiveActive (own AND parent's, in the same pass);
(4) recursion (a 2000-deep chain is a flat loop; no stack-depth concern); and it gives
sequential memory access per bucket instead of chasing firstChild/nextSibling, and each depth
level is independently parallelisable (a depth's nodes read only the previous depth's
results).

What it costs: depth order must be maintained across reparenting (the Redepth subtree walk -
comparable to Raptor's reparent, which already walks the subtree for MarkDirty and for
effectiveActive); per-node bucket bookkeeping (Depth, BucketSlot, one list per depth); and
effectiveActive is recomputed for every alive node every frame where Raptor caches it and only
touches it at the choke points. The forward pass still VISITS every alive node per frame, as
Raptor's top-scan does, so the complexity class is the same; the win is the removed cascades,
the access order, and the parallel option. Honest expectation: pays on deep hierarchies and
large crowds (AnimatedCrowd, AnimStressTest), neutral on flat scenes.

### The second remark, phases (ARCHITECTURE.md 11.4)

Raptor's `Scene::RunPhase` iterates every sorted system and calls `OnUpdate(phase, dt)` on all
of them; each system's body early-returns for phases not its own. Five phases run per frame
(PreUpdate, Update, AsyncUpdate, PostUpdate, PostTransform; TransformUpdate is the scene's own,
Initialize/Cleanup are not RunPhase'd), so a system that serves one phase takes four no-op
virtual calls per frame. The experiment registers each system's phases at add time and keeps
one list per phase. Small and free. It also notes `AsyncUpdate` is a name only on Raptor:
nothing in the scene update runs in parallel (the job system is used for render extraction and
command recording only).

### If picked up

- Gate: measure first. AnimStressTest and RenderStressTest on the clang-reldbg lane, transform
  update time and total frame, before and after; a synthetic deep-chain case (2000 deep) and a
  wide-crowd case (50k roots) in Scene.Tests as the unit-level timing probes.
- Keep the three paid-for behaviours as tests: stopped object -> zero motion vector; reparent
  under a clean parent updates the same frame; effectiveActive gating unchanged for every
  consumer (the entity-active-state rule: every tick/extract loop gates on it).
- The per-phase lists are a separate, smaller commit; do it first, it changes no semantics.
- Scope decision for the user: transform update only, or also the AsyncUpdate promise (a
  parallel per-depth-level pass is the natural first use of it).
