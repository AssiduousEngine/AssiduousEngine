# 0.2 backlog - open items for after the 0.1 release

> Work decided for 0.2, not to be looked at for 0.1. Started 2026-10-10 with items moved from
> `weekly_backlog.md`; `backlog-0.1.md` holds the release's work. Pull an item out of here into
> the current weekly when it is started; delete it here when done.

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

- **Stability.** The full lanes (gcc, clang-shared, wasm, ASAN) kept green: last all run
  2026-10-24. A soak run in RelWithDebInfo (`--soak` exists, none recorded; resident memory reads 0
  off Linux, backlog-0.1). The input fuzzer's streams are long, and a failure capture saves no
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
- **Web.** The engine's GUI has never run in a browser (wasm builds it).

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
on such a device, rather than widening the slack until it passes:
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
reports in `Code/` are gone.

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
- **MCP tools confined to the project** (their paths), and the tool table guarded against
  changes during a call.
- **Network design limits**: no admission hook, all network I/O, the TLS handshake and DNS on
  the game thread, whole-component replication at full precision with no budget, one reliable
  stream for every channel, IPv4 only.
- **Unread by the audit**: RHI.Null; most Vulkan, DX12 and WebGPU pipeline and encoder code (and
  DX12 has no test target); the Windows backend beyond file I/O; Editor.Input, Particles,
  ModelPreview, Render, Texture, Physics, Camera, Image and Shaders; Tools.Editor's Main.cpp;
  Android and web export packaging; GUI.Hosting's Offscreen and PassRenderer; GUI.Inspector; most
  per-domain resource factories; Mcp.Reflection and Mcp.Script; Engine.Project; Code/Samples.
- **The audit's findings the spec did not take**, listed below by area (2026-11-13). Each is one
  reader's trace from the audit, at the line numbers of the audited commit, and none is
  re-checked against master: re-read each in source before acting on it. The spec took 61
  findings; everything else is here. Two more, found since by search, are marked (2026-11-13).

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

Measure first, then pick what to speed up. Everything crosses through the reflection layer today,
in both directions, as the code stands:

- **Engine to C#:** each lifecycle call (`onUpdate` every frame, per behaviour) passes the method's
  name as UTF-8; the runtime decodes it, looks the method up by name and calls it through
  `MethodInfo.Invoke`, boxing each argument (`Managed/Runtime.cs`, `Invoke`). Field writes go
  through `FieldInfo.SetValue` the same way.
- **C# to engine:** each generated call (`Engine.g.cs`) wraps every argument, a float included, in a
  `DotNetValue` (a type pointer, a data pointer and a size), and the engine's side turns them into
  Variants for the reflected method (`DotNetBridgeImpl.cpp`). A property read is the same round trip.

To measure: a benchmark in the C# tests (behaviours with an empty `onUpdate`, with a transform read
and write, with a component property, at 100 and 1000 instances), on the JIT and compiled in, the
same scene beside AngelScript and Luau for scale, and a profile of where the time goes. And a native
baseline (the user, 2026-11-17): the same work done in engine code, a component's update calling the
same engine functions directly, so each language's cost reads as its overhead over native.

Likely openings, to be confirmed by the numbers: a delegate built once per class and handler
(no lookup or boxing per call, and no string per frame); a fast path for blittable values (floats,
ints, the math types) passed by pointer without a Variant; the math types (Float3, Quaternion,
Color and the like) mirrored in C# with their operations done there, rather than a call into the
engine per operation; and direct entry points for the hottest calls (transform get and set).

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

## Android: a native player and its export (user 2026-10-11)

Games run on phones today through the web export (touch drives the game UI, touch controls with
their guide, 0.1). A native Android player is the 0.2 step: a game shipped as an app, on Vulkan,
without a browser's limits. Moved here from `weekly_backlog.md` ("Android: shell backend +
touch/input + build"). The pieces:

- **Shell.** The desktop shell is SDL3, which runs on Android: its window, lifecycle (pause,
  resume, a lost surface on going to the background), touch (already normalized, with `pointerX/Y`,
  the contract the web and desktop shells keep) and the back button.
- **Rendering.** Vulkan (the RHI's backend); the surface's `currentTransform` drives the present
  transform (`Archive/present-transform-history.md` section "Native, later": `preTransform = currentTransform`,
  the extent swapped, the content turned), so the compositor does no rotation work.
- **Build and export.** An Android export template (NDK, Gradle, an APK or AAB), the player and its
  sidecars as the desktop and web templates are; an export preset (Android) with its icon, its
  orientation (the spec's `ScreenOrientation`) and signing; content in the APK's assets read through
  the VFS.
- **Saves and files.** The user data directory on Android's app storage.
- **Not in it.** The editor stays desktop; on-device MCP and play-in-editor are out.

Check against a real device (the user's phone), as the web demos were: touch, rotation, pause and
resume, the back button.

**The Linux dev box is ready (2026-10-31).** Installed and checked, so nothing here needs looking
up again:

- **JDK:** OpenJDK 17.0.20.1 (`openjdk-17-jdk`, `/usr/bin/java`), what Gradle and the Android
  Gradle Plugin need. Gradle itself is not installed: the project's Gradle wrapper fetches it.
- **SDK root:** `~/Android/Sdk` (2.7 GB), set up from Google's "command line tools only" download
  (`commandlinetools-linux-15859902_latest.zip`, cmdline-tools 22.0) unpacked to
  `~/Android/Sdk/cmdline-tools/latest`; licences accepted by the user.
- **SDK packages** (`sdkmanager --install`):
  - `platform-tools` 37.0.1 (adb 1.0.41);
  - `platforms;android-36` (API 36, revision 2);
  - `build-tools;37.0.0`;
  - `ndk;30.0.16248370` (r30 stable; the other r30 builds and the newest r29 builds were release
    candidates).
- **The NDK's toolchain:** Android's Clang 21.0.0 (build 16134705, based on LLVM r574158c), with
  `clang-scan-deps`, `clangd` and `lld` in
  `$ANDROID_NDK_HOME/toolchains/llvm/prebuilt/linux-x86_64/bin`. That meets the engine's Clang 21
  floor and CMake's module scanning, so the plan is to build with the NDK's own compiler through
  `$ANDROID_NDK_HOME/build/cmake/android.toolchain.cmake`. Watch for: it is Android's snapshot from
  before the 21.1 releases the Linux lanes and CI use (21.1.8), so a module bug fixed in 21.1 could
  still appear; the fallback is this box's `clang++-21` targeting `aarch64-linux-android` against
  the NDK's sysroot and libc++.
- **The NDK's sysroot:** `libc++_static.a` and `libc++_shared.so` for each ABI (aarch64, arm,
  x86_64, i686, riscv64), Vulkan headers (`usr/include/vulkan`) and `libvulkan.so` per API level
  (from 24).
- **Environment** (in the user's `~/.bashrc`):
  ```
  export ANDROID_HOME=$HOME/Android/Sdk
  export ANDROID_NDK_HOME=$ANDROID_HOME/ndk/30.0.16248370
  export PATH=$PATH:$ANDROID_HOME/platform-tools:$ANDROID_HOME/cmdline-tools/latest/bin
  ```
- **A phone over USB:** `android-sdk-platform-tools-common` (the udev rules) is installed; turn on
  USB debugging on the phone and check it with `adb devices`.
- **Already present:** CMake, Ninja and `clang++-21`. Not needed on the device: DXC, Naga and
  Tint cook shaders on the host, and Android renders through the Vulkan backend, not wgpu-native.

Open when the work starts: AngelScript's native calling convention on arm64 Android, SDL3's Java
activity in the Gradle project, and reading content from the APK's assets through the VFS.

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

The small leftovers are in `weekly_backlog.md`; the specs are in `Archive/<name>-history.md`.
- **C# on the Steam Deck** (dotnet-scripting D5d): the Deck's container build with C# compiled into
  the player; Holdout's Windows and Deck runs wait for it.
- **Debugging scripts from an outside editor** (code-editing, decision 4): a `launch.json` a code
  editor attaches with, per language.
- **Script call costs left each to its own decision** (scripting-typed-calls, "What remains"):
  AngelScript's and Luau's handler call (a prepared context per handler, a plain call when no
  debugger is attached), strings crossing by copy, and behavior lists kept contiguous. Each touches
  the debugger.

