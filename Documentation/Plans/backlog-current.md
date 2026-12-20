# Current backlog - open items for the release being worked on (0.1)

> The work queued for the release in progress, in three parts: the editor, the engine, and the
> rest of the release (builds, samples, docs, the website and the flagship game). Everything else
> open is in `backlog-next.md`. Pull an item out of here into the current weekly when it is
> started; delete it here when done (the weekly of the week it shipped is the record). At a
> release, what is left here either moves to `backlog-next.md` or stays for the next one.
>
> Was `backlog-0.1.md` (started 2026-10-10); renamed 2026-12-02.

## In flight

> Work on a branch, or owed before it can merge, newest first. Update this section in the same
> commit as the work; an item leaves it when it merges (its weekly section is the record). Check
> it, and the Specs folder's status lines, before saying what is queued.

- **Windows path follow-ups** (from the long path work, merged 2026-12-20): whether the save
  code's 259-character path limit on Windows stays (proposed: it stays, as Explorer and zip tools
  still fail past 260); process launch, environment variables and library loading still use the
  narrow calls. wasm and ASAN were not run on it (CI covers neither).
- **`sequence-track-fields`**: add_track resolves the field as playback does. Owed: gcc and
  android-arm64 builds (it moved code between modules), then lanes.
- **`pie-run-text`**: pie_run types text into a focused field. Owed: lanes.
- **`performance-pass`** (20 commits, local only): needs a fresh rebase onto master, lanes and a
  force-push. `performance-pass-draws` is its copy from before the last rebase.
- **The Code node** in the Assets panel (`Specs/code-node.md`, approved 2026-12-15, not built).
  Open: whether it also lists `Plugins/`.
- **Owed, not on a branch:** the Sedulous port notes for what landed since the last batch and the
  release note; check the CI runs on master since 412ac0942 (its wasm job failed, fixed by
  32c14fb53); the Net.WebSocket idle-deadline test fails under load on gcc (WebSocketTests.cpp,
  the idle test; passes alone).

## Editor

- **The dialogue stock box's first frame** (user 2026-11-21): the box is pushed on the run's
  screen stack and its sheet set over it (`DialogueStockBox::Ensure`), and the next frame's style
  pass styles it, so its first frame may show it unstyled, as a picker opened before
  `gui-style-popup-before-measure` (827115902). Look frame by frame; if it shows, style the box as
  it is pushed with that branch's `StyleManager::ApplyNewSubtree`.

- **Two main-thread stalls in the editor** (measured 2026-11-08 on the flagship's 2000-asset
  project, while finding the import hang; the user put them here): `script_validate` compiles on
  the main thread, about 1.9 s for a level script with its includes; and at startup each texture's
  finalize takes about 385 ms on the main thread ("finalize of Texture ... took 385 ms on the main
  thread" in the log), nineteen in a row, over 7 s. Neither alone passed the desktop's
  not-responding threshold, but together with other work they can. Move the compile to a worker,
  and find what in a texture's finalize costs that much (a Debug build; measure in reldbg too). A script page's checks share a cached script
  manager since 2026-11-14 (1491514ae); `script_validate` runs a full cook, which still makes its
  own, so its stall is unchanged.

- **The waveform shows a limited master as a solid block** (user 2026-11-05, from the website's
  screenshots): `BuildWaveformPeaks` keeps each of the clip page's 256 buckets' largest absolute
  sample, and mastered music peaks at full scale in every one (PaperKid's `MusicBlockB.ogg`: every
  bucket 1.01 to 1.17), so every bar is full height. The picture is true, but it shows nothing of
  the music's shape. Draw an inner loudness layer (RMS per bucket) inside the peaks, as audio
  editors do, so loud music still shows where it rises and falls
  (`Code/Foundation/Audio/AudioEngineImpl.cpp` `BuildWaveformPeaks`,
  `Code/Editor/Editor.Audio/WaveformView.cppm`, and the import window's preview, which uses both).
- **A prefab page has no light of its own** (user 2026-11-05, from the website's screenshots): a
  prefab opens with the scene defaults (a procedural sky for IBL and a 0.3 flat ambient), which
  light the engine's materials, but a custom shader that lights only from lights and the flat
  ambient (PaperKid's `Toon.hlsl`) renders nearly black there (PaperKid's Car prefab). Give the
  prefab page an editor-only preview light while the prefab has none of its own, never saved with
  it; decide whether a scene page with no light gets it too.
- **The viewport's Overlays menu has no navmesh entry** (user 2026-11-05, from the website's
  screenshots): Colliders is a view setting (`SceneViewSettings::showColliders`, editor state, never
  in the scene), but the navmesh draws only through the scene's own
  `NavigationSceneSettings.debugDraw` (`Engine.Navigation` `NavigationComponents.cppm`), so looking
  at it means changing and saving the scene. Add a Navmesh entry beside Colliders that draws the
  loaded navmesh as an editor overlay, the scene's setting left for the runtime.

- **UAT checks for the user** (user 2026-11-02, from retiring the old smoke checklist): what the
  checklist held that only a person can judge, everything else having been checked, covered by
  tests or made obsolete (week 2026-10-24, "The old smoke checklist retired"):
  - Listening: a paused scene's sounds fade together while one-shots still play; four emitters
    on one clip at 0.75, 1, 1.5 and 2 pitch sound as four notes (AudioPlayground); a bus layout's
    muffled effects and quieter music; varied shots and the cave's reverb (AudioPlayground); a
    sound cue's audition; a reverb zone and a source's reverb send; a named bus muffled alone; no
    click when a voice is stolen.
  - Hardware: the InputActions panel, a rebind kept over a restart and the Deck's touch zones; touch
    in the Game tab on a touchscreen; a real gamepad's focus moving in a game's menus, and two pads
    with the first unplugged (web); dead keys typed into a game's text field; Firefox's wheel
    speed; a HiDPI mouse in the browser; F5, F12 and Ctrl+C reaching the browser while space and the
    arrows do not scroll; iOS Safari, and a phone's adapter, compression formats, memory and frame
    rate; a Windows run of the VG gradients; moving the editor between monitors of different scales.
  - Looks: the PhysicsPlayground's character climbing, pushing and the hinge blade; a character's
    capsule cyan grounded and purple airborne; the graph page's preview (the skeleton playing, the
    active state ring, "blending in"); the clip and skeleton pages' wireframes and the chosen bone's
    marker; the clip page's playhead; the particle page's emission gizmo and curve editing; the
    WebScene content list and its ImGui panel (desktop and browser), the shadow toggle test with the
    sun or its cascades off, and the SSR sliders; billboards placed in the camera preview inset;
    several restored floating windows all drawing on Wayland.
  - Out of the agent's reach: a local's value on hover while a run is paused (`editor_hover` does
    not raise the code editor's hover), and keys typed into another panel never reaching a playtest
    (`editor_key` goes through the editor's keymap only).
  - Split-screen game UI (each half its own HUD, billboards per half) waits on a GUI block in the
    Sandbox's two-view mode.

- **An HDR image's preview is black** (user 2026-11-02, UAT): an `.hdr` imported as an Image
  (`kloofendal_48d_partly_cloudy_puresky_1k.hdr`) shows its facts (1024 x 512, RGBA32F, Linear) but
  the picture is black throughout; a PNG's picture shows. The page's comment says an HDR source
  previews clamped (`ImageEditorPageImpl.cpp`).
- **The skeleton page does not follow a reimport** (user 2026-11-02, UAT): with the Crab's skeleton
  page open, a bone renamed in `Crab.gltf` and reimported reaches the skeleton asset and recooks,
  but the page keeps the old bones until `page_reload`. The page should rebuild when its object
  changes (`SkeletonPageImpl` OnObjectChanged), with a test.
- **Three smaller findings from the UAT check** (user 2026-11-02):
  - The script page stays dirty ("Enemy *", Save enabled) after undo returns to the saved text; the
    undo stack has no clean point there.
  - The debugger's Locals show garbage for a local declared further down the function while paused
    above it (`dx = 3.27e-41`); say it is not declared yet, or leave it out.
  - `editor_hover` does not raise the code editor's hover popups (a type name's API hover, a local's
    value while paused), so an agent cannot check them; the hover reaches the code editor's own
    hover path.
- **Three small editor findings from the UAT check** (user 2026-11-02):
  - `pie_run` does not create its `screenshotDir`: a capture into a folder that is not there fails
    ("could not write ..."). Make the folder, as `editor_screenshot` does its own (check).
  - An Image asset's tile in the Assets panel shows a placeholder, not its picture.
  - A delete (and likely an import) asked for during a cook waits for the cook and then runs, but
    nothing says it is waiting; the old "queued until the current cook finishes" notice is gone.
    Say so in the status bar or a toast.

- **The editor's frame, what is left** (user 2026-11-02, after comparing the old UI and the GUI):
  The user finds the editor slower than the old one, which was snappy even in Debug. Measured so far
  (Debug, clang): on one page of rows built in both sandboxes (GUI_PERF_ROWS / GUI_PERF_MODE, timing
  code never committed; the old UI and its sandbox are deleted since 32cc75105), the GUI was no slower than the old
  UI: at 150 rows a relayout 6.4 ms against 8.2, render 1.2 ms against 3.4, 42 draw commands against
  153. The old editor's viewport called the layout-affecting `Invalidate()` every frame it showed, so it
  relaid out every frame too. The user's printed frame was CPU-bound (38 ms, 1.2 ms on the GPU fence),
  three 3D views about 18 ms of it. Fixed: the toast host's clock asked for a frame every frame
  (fc5842fec). Held until the user has felt the editor with that fix; each item is measured before and
  after:

  1. **Disabled icon buttons draw through offscreen layers.** `button:disabled { opacity: ... }`
     (`Data/Editor/editor.css:265`) on a node with children fades it through a VG layer
     (`Node.cppm`, `layered`), one render pass each: 8 a frame on Sky Hopper's Level 1 (the disabled
     toolbar buttons). Options: a disabled look by colour (`image-color`, text colour), or opacity
     multiplied into the children when they do not overlap. Measured 2026-11-02 on PaperKid's Start
     with a model in the import window (Debug, a frame about 21 ms): GUI.Layers 0.85 ms.
  2. **Draw calls break at every tree row.** 272 GUI draw commands a frame on Level 1, most of the GUI's
     main-thread time in driver calls (`VGRenderer::DrawCommands`); GUI.Encode 5.0 ms of the 21 ms
     frame item 1 measured. A row draws its background, its icon and its text (the glyph atlas), and
     each change of texture or mode starts a new command. The cheap part is built (e29b8101b):
     back-to-back premultiplied images sharing a texture, clip, blend and layer are one command.
     Left: the draw mode per vertex and the glyph atlas and an icon atlas bound together, or merging
     commands across non-overlapping draws (the VG renderer); every clip push still closes a
     command; measure the 272 again.

- **Terrain and vegetation tools: fixes and a regression check** (user 2026-11-01):
  - Sculpting (and maybe the vegetation tool) still acts when the pointer is over UI: a press or
    drag over a panel or the tool's own controls goes through to the viewport.
  - The paint tool's layers UI looks poor and needs a design pass. Its slots spilled over their
    row and were too small to tell apart: they fit, at 40 pixels, and wrap (2f6f0c9b8); the help
    line names the minus key (9d70e997b). The vegetation panel checked on Meadow: fine.
  - Check the vegetation tool the same way.
  - Compare against the old editor's painting (on the `vg` branch, before the editor moved to the
    new GUI) for regressions in behaviour, brushes and controls.

- **Project-wide defaults for scene settings, per domain** (user 2026-10-09, to think about): a
  scene's render settings come from the scene itself (its own values, or a profile asset it
  names, as Lamplight's levels share theirs), else from hard-coded defaults; other domains are
  probably the same. Add a project layer between: each domain's settings with project-wide
  defaults, set in the project settings, so the lookup goes scene, then project, then the
  hard-coded default. Survey which domains have scene settings, and how a project default
  relates to the profiles (a project default could simply name a profile).
- **Vertex snap, the next steps** (from the seeded item, 2026-08-26; the pivot-onto-vertex snap
  is built, week 2026-10-10): pick a SOURCE vertex on the moved object (Blender-style, any corner
  as the anchor, not only the pivot); snap to edges, faces and the grid as well as vertices; a
  skinned mesh in its current pose (today its bind pose, the pose its CPU vertices hold); the
  instanced meshes and other drawn surfaces answering `ISceneSurfaceQuery` too.

- **The PIE tools an agent was missing** (user 2026-10-31, from playtesting the run branch in the
  editor over MCP): what a user does to a Game tab, an agent could not, and had to click the GUI
  for (`editor_click` on `#game-pause`, a hover then the tab's `TabCloseButton`):
  - **Close a Game tab.** `page_close` takes an asset guid and refuses a PIE id ("invalid guid
    'game-page-1'"); no PIE tool closes one. Closing an extra tab releases its instance (its run
    destroyed), a path worth driving in a playtest. Either `pie_close {pie}` or `page_close`
    accepting a PIE id.
  - **Pause and resume one.** No tool sets the tab's pause (the toolbar's toggle, which pauses
    the run: its simulation and its sound), and `pie_state` does not say whether a tab is paused
    (`runTime` keeps counting frames either way, so it cannot tell).
  - **Bring one to the front.** No tool activates a Game tab. With the item below, that is also
    how an agent focuses its run (the one heard, with "Game audio: all instances" off).
  Each new PIE tool bumps `kPieToolCount` (`Code/Editor/Editor.Play/PieMcpTools.cppm`, 8 today)
  and goes into McpGuide.md with the PIE tools.

- **A Game tab made active focuses its run** (user 2026-10-31): today a run takes the focus (the
  one heard, the one the run manager reports focused) only when Play is pressed in its tab
  (`GamePageImpl.cpp:536`) or its viewport takes the keyboard (`:706`); selecting the tab alone
  does not, so switching tabs keeps the other run's sound. The editor knows the active page
  (`EditorContext::ActivePage()`, following the dock's active tab through `NoteActivePanel` in
  `EditorPages.cppm`): the Game tab focuses its run when it becomes the active page, as well as on
  a viewport click.

- **The assets browser's slow-click rename and a typed guid selecting** (X8 parity check, gap 8;
  user 2026-10-27: evaluate later): the old browser started a rename on a slow second click
  (AssetsView.cppm:330 at 4fe177db2) and selected the asset a whole typed guid names, so Enter or
  a double click opened it (AssetsViewImpl.cpp:733); the new one renames by F2 or the menu (GUI
  ItemView begins an edit only on F2 or BeginEdit) and only filters by the guid. Decide whether
  either comes back.
- **An asset or entity dropped on a list appends to it** (X8 parity check, gap 3; tabled by the
  user 2026-10-27): the old ContainerListEditor (ContainerListEditorImpl.cpp:26-76 at 4fe177db2)
  took a drop on a list of references (mesh materials, reflected lists, project fonts, particle
  materials, behaviours) as a new element, a wrong type refused with the types it takes. GUI.Toolkit's
  ListPropertyEditor appends only by Add. Needs a design: the list asking its element's editor
  whether it takes the payload, and the insert and the write as one undo step.
- **Curves and gradients edited in a popup, not on the row** (X8 parity check; user 2026-10-27:
  discuss later): the old particle page edited a curve or a gradient on its row; the toolkit shows
  a preview row that opens an editor in a popup (where a stop's colour can now be edited too).
- **A Composite 2D binding's four keys as a keyboard cross, not rows** (X8 parity check; user
  2026-10-28: backlog): the old input map page drew the four keys as they sit on a keyboard, up
  over left, down and right, each a keycap that captured its own key (InputMapPageImpl.cpp:872-890
  at 4fe177db2); the new page shows them as four rows. Decide which reads better.

- **The editor's accessibility pass** (editor-gui X9; user 2026-10-28: backlog): every control
  reached by the keyboard in a sensible order, focus always shown, every icon-only button named
  (a tooltip at least), the token pairs' contrast checked in both schemes and high contrast, and
  reduced motion honoured everywhere. The keyboard and focus parts are testable; the looks are the
  user's.

- **The profiler page lays its labels out again every frame** (user 2026-10-28: backlog): with the
  page open and recording, GUI.Draw took 5.8 ms a frame in Debug, 5.0 ms of it the profiler views'
  own drawing and 2.4 ms of that text layouts the cache did not hold, 103 a frame (the scopes of
  87be72361 showed it). Every view draws its labels through one `Text` (ProfilerWidget::DrawLabel),
  changing its string per label, so each label is shaped and broken again. Keep laid-out labels by
  their text (a small cache in the views) so an unchanged one is reused; then measure the timeline's
  bars, the rest of the views' 2.6 ms.

- **A process's resident memory on every platform** (user 2026-10-28: backlog): GUISandbox's soak
  log reads `/proc/self/statm`, so it reports 0 MiB resident off Linux. Core's system layer could
  answer it everywhere (`GetProcessMemoryInfo` on Windows, `task_info` on macOS) and the sandbox ask
  it.

- **Windows that ask for high pixel density** (user 2026-10-28: backlog): on a scaled Linux (Wayland)
  or macOS display SDL gives a window its logical size unless it asks for
  `SDL_WINDOW_HIGH_PIXEL_DENSITY`, and the compositor stretches it: blurry text, though it fills. With
  the flag the GUI draws at the display's pixels, as on Windows (tried locally at 133%: correct after
  the root's clip fix). Every window asks since fe6436cc3; left: the 3D views' cost at the higher
  resolution, and Imgui's pointer, which is not scaled yet.

## Engine

- **Effects: a start delay per particle system** (user 2026-12-20): a system inside an effect
  waits a set time before it emits, and its Duration and Looping cycle count from the end of the
  wait, so one effect's layers stagger (a flash at 0 s, a ring at 0.1 s, debris at 0.15 s). Today
  an emitter has rate, bursts, Duration, Looping and prewarm, and nothing that holds off its start.
  Saved in the effect asset, shown in the particle editor, and how prewarm and a restart treat the
  delay decided with it.
- **Effects: clip events that play an effect, as data** (user 2026-12-20): event X on a clip plays
  effect prefab Y at a bone or hang point, with an offset, following the bone or left where it
  spawned, authored on the asset (on the clip's event or on a component) with no game code. Today a
  clip event reaches the entity's behaviors as `animationEvent` and game code starts the effect;
  the bone attachment component already follows a bone.
- **Effects: material parameters a clip can animate** (user 2026-12-20): a mesh's own material
  overrides (alpha or tint, UV offset or scroll speed, emissive) become reachable by property
  animation tracks, so one clip or sequence animates a mesh's transform and its material together
  (shield domes, auras, beams). Today the overrides are runtime-only fields set through
  `MeshComponent::SetMaterialProperty` (scripts: `setMaterialFloat`, `setMaterialFloat4`), which
  a track cannot reach.
- **Particles, from a battle-effects proof** (reported 2026-12-20 on the C# port, each checked
  against this engine's code; in priority order; P = `Code/Plugins/Particles`):
  - P1, wrong output or blocks common effects:
    1. **Multiply blend ignores alpha** (a bug): `particle.ps.hlsl:18` returns texture times colour
       for every blend mode (the trail's shader too), and `ParticleRenderer.cppm:518` maps
       Multiply to `BlendState::Multiply()` (dst times src), so transparent texels still darken:
       a multiply quad draws as a dark square and cannot fade. The multiply variant should output
       `lerp(1, c.rgb, c.a)`.
    2. **World-space emitters ignore the entity's rotation:** `ParticleComponents.cppm:280` passes
       only the world position, and `PositionInitializer` adds an unrotated shape sample, so shapes
       and velocities are in world axes. The rotation should orient them while the particles stay
       in world space.
    3. **A position offset per system** within an effect: `ParticleSystem` has none and
       `EmissionShape` no centre, so a flash cannot sit at chest height above a ground ring.
    4. **A per-system depth bias, or a draw-over-characters option:** the depth test is always on
       (`ParticleRenderer.cppm:593`, the trail's at :712), so an impact flash hides behind its
       target.
    - To check: a looping window's restart re-arms the burst count but not `m_burstTimer`
      (`ParticleEffect.cppm:107`), so interval bursts may drift against the cycle.
  - P2, polish:
    5. **Rotation for ground-aligned and vertical billboards:** `particle.vs.hlsl:78-81` hard-codes
       their axes and only camera-facing applies `rot`, so rings and decals cannot spin.
    6. **Colour and alpha over lifetime that multiply** rather than replace (`ParticleModules.cppm`
       around :752 and :793); there is no stored start colour to multiply yet.
    7. **Additive mesh materials that honour alpha:** `PipelineStateCache.cppm:266` blends One/One,
       so a mesh particle fades only by darkening (the per-particle tint does reach the unlit
       shader).
    8. **A random flipbook start frame per particle** (`FlipbookSettings::startFrame` is per
       system).
    9. **Sub-emitters on an interval or by distance** along a particle's path, not only on birth
       and death (`ParticleEventType`), for sparks shed by a projectile.
  - P3, nice to have:
    10. **Trail ribbons map the texture along their length:** `ParticleComponents.cppm:695` fixes
        U at 0.5 (V spans the width), so nothing runs along the trail.
    11. **Non-uniform scale for mesh particles** (only `size.x` is used, around :791).
- **C# on Android** (user 2026-11-30: within the next two releases, beta.6 or beta.7): C# scripting
  left Android and iOS out by scope (`../Archive/dotnet-scripting-history.md`, "NativeAOT's support
  there is its own question"); the `csharp` plugin's manifest leaves Android out, so the editor does
  not offer it and an Android export refuses a C# game. An exported C# game is compiled into the
  player with NativeAOT, as the web compiles it with NativeAOT-LLVM. First a spike: the
  NativeSample-style C# built for `android-arm64` with NativeAOT (`linux-bionic-arm64`) and run on
  the phone, to learn whether the gap is build flags or more; then the manifest, the export, CI and
  the Scripting and BUILDING docs.
- **A sequence play's start order, per scene** (user 2026-11-21): `SequencePlay::Begin` takes its
  start order from a process-wide counter (`s_nextStartOrder`, `SequenceImpl.cpp`), the order by
  which the later-begun of two plays wins a scene's view camera or fade (`SceneClaims`). It is
  correct, with several PIE instances and with shared libraries (one copy, in
  `Foundation::Sequence`; a part over another copy is refused by the plugin ABI stamp), but it is
  the only process-wide counter of its kind, and the numbers only mean something within one
  scene. Revisit: a counter per scene, which the play finds on or adds to its scene, so the order
  lives where it is compared (plays outside Engine.Sequence's manager, the editor's preview and the
  tests, need one too). First check `foundation::scene` can carry a light per-scene counter
  cleanly; if not, keep the global and say why in its comment.

- **A model's clips from other files** (user 2026-11-05): a model import takes the skeleton and
  clips of its own file only (`FileImport.cppm`: a skeleton from the file's first skin, a clip per
  animation in it), so a character whose clips each come in a file of their own imports as one
  model, skeleton and mesh per clip file, every clip named by its file's take. Let a model's
  import take animation files beside it as its clips: the clips bind to the model's skeleton,
  each named by its file (by a naming rule such as `Model@Clip`, or listed in the import's
  settings), with root motion per clip as now; a mesh in a clip file is ignored, and when it differs
  from the model's the import says so. A file of clips with no model of its own names the skeleton
  it animates.
- **The two spellings of a constant another library reads** (2026-11-05, from the MSVC optimized
  shared build): a class's `static constexpr` member is not exported from a shared library, so the
  codebase republishes several at namespace scope. Three carried `ENGINE_EXPORT_DATA`, which breaks
  exactly what they exist for: an inline variable already gets a COMDAT wherever it is odr-used, the
  dllexport suppresses that copy without making the consumer import one, and taking the constant's
  address then yields its own value - it links clean and faults when read (a `CHECK` binding a
  `const&` to `kRecentProjectsSettingsMaxEntries` crashed `Editor.Core.Tests`). Those three are
  fixed and `Prelude.h` says so. Six class statics still carry the macro, which is the documented
  correct use, but `McpActivity` dropped it from its class static too, so there are now two patterns
  in the tree. Audit the six for which are odr-used by address across a library boundary, settle on
  one pattern, and say which in `Prelude.h`.

- **A VG gradient's lookup texture uploaded once a frame, each upload waiting** (user 2026-11-02,
  from the UAT check): VGSandbox makes a new 256x1 lookup texture about once a frame (a new image
  instance each time), and `VGRenderer::GetOrCreateCachedTexture` uploads each through a transfer
  batch of its own that it submits and waits on. Find why the ramp is new each frame (an animated
  gradient, or a cache that misses), keep one per ramp, and put the frame's uploads in one transfer
  or the frame's own encoder; then check whether the GUI's animated gradients do the same.

- **Terrain lit as the forward lights** (user 2026-10-31): `terrain.ps.hlsl` lights with a
  hard-coded ambient (`float3(0.28, 0.30, 0.34)`) and a sun term of `ndl * shadow` with no colour or
  intensity, so terrain ignores the scene's sky, ambient and key light while everything on it
  follows them. The scene's ambient is reachable: the terrain renderer gets the same render context
  as the mesh renderer, and `ctx.ambient` is `scene->Ambient()`, the value `view.hlsli`'s `Ambient`
  carries; it would go in `GpuTerrainView` / `TerrainView` (the pad after `LightDir` is free).
  Taken alone it would darken terrain badly: in the forward, `Ambient` is a fill (default 0.03) on
  top of the IBL diffuse and specular (`lighting.hlsli`, AmbientLight), and terrain has no IBL.
  Light terrain with the forward's ambient model (the SH or IBL diffuse, the flat fill, AO) and the
  key light's colour and intensity, ideally through `lighting.hlsli` rather than a copy, then
  retune the terrain samples (Snowline, the terrain playground) with the user, since every terrain
  scene's look changes.

- **Windows on X11 stay composited, as a setting** (user 2026-10-30, from
  https://github.com/jayrulez/GameEngine/pull/15, closed): SDL asks X11 compositors to stand
  aside for its windows by default (`SDL_HINT_VIDEO_X11_NET_WM_BYPASS_COMPOSITOR`), so the
  editor, the tools and a windowed game are drawn uncomposited on an X11 desktop. The pull request
  set the hint to 0 in `SDL3WindowManager::CreateWindow`; the review asked for the hint to be set
  once, in the SDL3 shell's constructor with the other global hints (`SDL3ShellImpl.cpp`, before
  SDL starts), and for it to be a setting that flows through the window settings, since a
  fullscreen game may still want the compositor out of the way: composited by default, bypassed
  when a game asks. The commit as `Area: what it does`, saying the problem and how it was
  checked (an X11 desktop with a compositor; no unit test). Its author offered to take it.

- **A script sets a scene's sky texture and environment profile** (user 2026-10-10): no script
  can point a scene at another sky texture or Environment Profile. `scene.environment`
  leaves its asset references out of AngelScript (the property loop skips a type it cannot declare)
  and in Luau takes only another bound `Ref` of the same type, a plain copy that nothing
  re-resolves (`EnvironmentSystem::ResolveResources` runs only from ResolveSceneResources and the
  editor); `UseSettingsProfile` is not on the script surface. Give scripts what
  `scene.render.setMesh`/`setMaterial` already do for components: set by asset (guid or a typed
  asset handle) and bind at once, the sky's environment rebaked; switching the profile turns the
  block's source and binds the profile. Mind that the handle resolves to `Effective()`, so in
  Profile mode a write lands in the shared profile. Then tell Sedulous (it copies the value fields
  and leaves its references untouched today).
- **Debug views hold still under TAA** (user 2026-10-13): a debug view (albedo, normals,
  roughness, depth, ...) shows a buffer from before the TAA resolve, which TAA's sub-pixel jitter
  shifts every frame, so its edges shimmer. While a view shows a debug view, draw it unjittered
  (the pipeline applies the jitter where `post.taaEnabled`), with a test that a debug view's
  projection carries no jitter.
- **Smoother shadow edges** (user 2026-10-12; found checking the toon's shadows): a directional
  shadow is filtered by a fixed 3x3 PCF grid (`SampleCascade` in `Data/Engine/Shaders/lighting.hlsli`),
  at 1024 texels per cascade (`kShadowResolution`, `ShadowSystem.cppm`). Soft shading hides the
  grid; a hard edge (a toon's) traces it as a wavy outline. Filter with a disk of 12 to 16 taps
  rotated per pixel, and make the resolution a render setting (1024, 2048, 4096; the size follows
  the quality tier since 1b095766b, 512/768/1024, `ShadowResolutionFor`); local-light
  shadows (`SampleLocalShadow`) the same. Contact hardening (PCSS) after, if wanted. Changes every
  game's shadows slightly: the full lanes and a visual check on the sample games.

- **Luau variants of the sample games, and whether we keep two languages** (user 2026-10-09):
  perhaps write a Luau version of each sample game's scripts (all four are AngelScript), as an
  exercise of the Luau side end to end either way. First decide whether we really want to
  support two scripting languages (the cost of every script facade, test and doc twice, against
  what each brings). The heist plan already had a Luau-only game coming after Lamplight.

- **Spec-gloss glTF materials keep their specular** (Sedulous's user, 2026-10-13; they
  port it after; the FBX half is done, below): both model importers bring Bistro, and anything like it, in as flat dielectrics.
  glTF (`GltfLoader.cppm`, the `KHR_materials_pbrSpecularGlossiness` branch): the diffuse stands in
  for base colour, metallic 0, roughness 1 - glossiness factor, and the specular-glossiness texture
  (RGB specular, A per-pixel glossiness) is ignored, so per-pixel roughness and any metal are lost.
  Wanted: the standard spec-gloss to metal-rough conversion, metalness solved from diffuse and
  specular as the Khronos sample viewer and gltf-transform do, and a metallic-roughness texture
  baked per pixel at import. FBX (`FbxLoader.cppm`, the legacy Lambert/Phong path): metallic 0 and
  roughness 0.8, the specular colour, its texture and the shininess never read. Bistro's FBX binds
  its `*_Specular.dds` to Phong's SpecularColor slot, and its README says those maps pack occlusion
  (R), roughness (G) and metalness (B), so all of its maps are dropped. Wanted: the spec-gloss
  style conversion for real specular maps. The FBX half is now `Archive/phong-material-history.md`: legacy
  Phong and Lambert materials import as authored, onto a built-in Phong material that keeps their
  specular. The import option once wanted here, to read Phong's specular slot as packed ORM, is
  dropped (user, 2026-10-27: no importer case for one asset's convention); Bistro's materials are
  fixed by a script outside the engine (rebuilt as PBR with the packed maps wired as such) so it
  imports normally. Test data: Bistro v5.2 (FBX only) at `~/Downloads/Bistro_v5_2`.
- **The player opens on a black window** (user 2026-10-29, running the exported Linux players): the
  window stays black through startup (the graphics device, the shader and content packs, the GUI's
  fonts and sheets, the game script), then the title appears. The player's only drawn screen is the
  GUI loading overlay (PlayerApplication.h, the boot splash), shown just while the first scene
  loads async, so it shows only where that load is long (Masquerade, the Shader Gallery). The
  editor has what the player lacks: a splash drawn on the CPU into a software window opened before
  the device (EditorSplash.cppm). Wanted: measure a release player's startup phases first (where
  the black time goes; GPU pipeline creation on the first frames is a guess, unmeasured), draw a
  splash at once as the editor does and hold it to the first real frame (the web player its
  equivalent in the page), and cut the time where the measurements show how (a pipeline cache kept
  on disk, if the player keeps none).
- **A blue cast on PaperKid's road and cars, seen once** (user 2026-10-29, playing Block 1 in the
  editor): for two or three frames about every third of a second, then held while paused, the
  road, the pavement and the cars brightened toward blue (road 82,93,123 to 98,147,214) while the
  lawn, the house walls and the sky stayed exactly as they were. Ruled out: the toon shader (it
  held with the materials on PBR), geometry and culling (the scene page drew the road from the
  same camera), TAA and the sky's specular (neither switch changed it); PaperKid has no reflection
  probes and SSR is off. It came in a long editor session with many MCP captures, running the
  build of 76d1ee64a (the tone map fix); the same build played through every level with validation
  on showed nothing, nor did the build before it. That session's log was overwritten. If it comes
  back: keep the log (validation is on in Debug), pause, and capture the editor and the Game tab.

### The GUI's filters: drop-shadow and colour (UI survey 2026-10-14; reframed 2026-10-28)

The survey's gaps were found in foundation.ui, which the engine is leaving; checked against
foundation.gui, what is still open is its filters. `filter` and `backdrop-filter` take `blur()`
alone (`StyleValue.cppm`, ParseFilters): a list naming any other function does not parse.

- **A content-shaped glow**: CSS's `filter: drop-shadow()`, a blurred, tinted copy of what a node
  draws, under it. It needs a layer drawn twice, sharp and blurred. A box's glow is already a
  `box-shadow` with no offset.
- **Colour filters**: `brightness()`, `saturate()`, `contrast()`, `grayscale()`, `sepia()`,
  `hue-rotate()`, `invert()` and `opacity()`. They need a colour pass in VG's layer composite,
  which it does not have yet.

### Scripts

- **A component's `EntityRef` properties are not on the script surface** (found building
  Masquerade, 2026-10-14): AngelScript skips a property whose type it cannot declare, so
  `InstanceMemberComponent.instancedMesh`, `InstancedSkinningComponent.targets` and any other
  entity reference cannot be read or set from a script (Masquerade groups its guests by costume
  and switches a hunter's look by activating children instead). Expose them as `Entity`, resolved
  through the component handle's scene, in both backends.

### What the stability spec left out, by area (2026-11-13; moved from 0.2)

Re-checked against master on 2026-11-15 and taken as `Archive/stability-leftovers-history.md` (approved,
T0 to T7); what it leaves to the backlog is listed there, under "Left in the backlog". The list as
the audit wrote it is in git history.

**GUI, from the comparison with RmlUi (2026-11-13)**
- The game path redraws its GUI every frame: nothing under `Engine.GUI` calls `NeedsFrame`, while
  the editor skips idle frames; `PathCache` has no user outside its tests.
- Style errors are not reported at run time, and text between markup tags is dropped without a
  message.
- Glyph atlases are baked once over a fixed codepoint range, with no glyphs on demand: the largest
  functional gap.
- Flex: three departures from the CSS algorithm, which RmlUi's freeze loop fixes (not re-read):
  grow is one pass, so space clamped by `max-width` is not redistributed; percent and calc
  `min-width` are ignored on the main axis unless the line shrinks; lines break on unclamped base
  sizes (`GUI/Layout/LayoutImpl.cpp:246-248, 278-288, 357-361`). Grid `auto` columns never shrink
  toward min-content (`:713`).
- Style sheets: `@import`, `@font-face` and `@spritesheet` do nothing in subtree sheets, which is
  how the engine applies every component sheet, and a failed import is silent
  (`StyleManager.cppm:784-845`, `GuiSubsystemImpl.cpp:1167`); bad values fail silently and the cook
  checks names only (`StyleSheet.cppm:319-326`, `StyleCheck.cppm:72-91`); a nested `@media`
  replaces the outer condition instead of combining with it (`CSSParser.cppm:225-226`); an unclosed
  at-rule gives no diagnostic; a duplicate `@keyframes` keeps the first where CSS keeps the last
  (`StyleSheet.cppm:686-692`); `! important` with a space is not taken (`CSSParser.cppm:536-541`);
  `currentColor` is replaced as a bare substring, inside `url()` and quoted names too
  (`StyleSheet.cppm:392-424`); property and style lookups are linear by name.
- Rendering: backdrop blur draws nothing inside a path clip (`VG/Context.cppm:528`), so a frosted
  panel in a rounded `overflow: hidden` card has no blur, and each blur walks and relabels every
  earlier command (`:536-549`); idle frames still run layers and blur passes in the window host
  (`GuiHost.cppm:624-631`); damage rectangles are computed and no host uses them, so one spinning
  icon redraws the whole pane; the filter grammar is `blur()` only, though VG carries saturation and
  brightness (`StyleValue.cppm:257-262`); per-draw arrays and path builders in the tree walk
  (`Node.cppm:765, 779`; to measure); the cull margin is a constant 32 px (`DrawContext.cppm:75`).
- Animation: a tick copies the whole string-keyed `ResolvedStyle` and reapplies the full style per
  node, twice on an ending tick (`StyleAnimation.cppm:372-384, 438-439`).
- Layout and text: absolute positioning ignores positioned ancestors and `z-index` cannot lift a
  node above a cousin; no `text-transform`, `word-spacing`, line-through or overline, and
  `text-align: justify` maps to left; labels cannot be selected; a TextArea lays out its whole text
  per edit and undo keeps up to 100 whole copies; each word is shaped twice; `UpdateLayout` gives up
  silently after 8 rounds (`LayoutImpl.cpp:1212`).
- Markup nested to the XML limit (512) is 512 recursive frames in inflate, style, layout and draw
  (inference): measure the stack it takes, on the web above all, and give the GUI its own lower
  limit if it is large.
- Events and data: no cancellable default action (a listener on a node cannot veto its own
  handling, `Node.cppm:1680-1691`); custom events carry one string and do not bubble;
  `DataModel` looks names up linearly and creates an entry for any name read, never removed
  (`DataModel.cppm:132-137, 196-206`); no `data-if` or `data-for` structure in markup.
- Accessibility reaches no platform: the bridge has no production implementer.
- Tests: the input fuzzer draws key codes below 80 only (no keypad or Back, so no Alt
  mnemonics; it passes modifier bits), sends no touch cancel, pinch, held direction, scroll stick, context menu or key
  capture, links only Foundation::GUI (no Toolkit, Code editor, Docking or Gamekit), fuzzes markup
  without a data model, and its "nested deep" case is one repeated character, not nested elements;
  no script-driven target; no headless benchmark suite.

**Editor**
- Undo is unbounded (`EditorCommandStack` has no limit). The groups' coalescing and the merge
  path's `TruncateRedo` are fixed (d31f15b37, 7dcac2d36).
- The hierarchy rebuilds whole per revision, with linear prefab scans.
- Design: Simulate runs in the edit scene behind a snapshot; Play uses the saved scene, not
  unsaved edits.

## Other

The release itself and the work around it: builds and packaging, the samples, the docs, the
website and the flagship game.

- **The other samples' tile seams and double-sided materials** (user 2026-12-14, after Lamplight's
  fix 1e3879fbb): a tile modelled as a closed box and laid edge to edge with its neighbours puts
  their side faces under its top edge at the same depth, and they win some pixels as a dark line
  flickering along the seam. Lamplight's tiles became flat faces; the same pattern is in
  - Masquerade: the gardens' Gravel and Grass (2x2 lawn boxes, so inside a tile too), the Marble
    checks, the canal Water, and, showing only in the grout, the beds under the palace Flags and
    the canal Paving (`Tools/blender/gardens.py`, `palace.py`, `canal.py`, placed by `maps.py`);
  - PaperKid: the road's Asphalt slabs every 8 m and the Kerbs end to end (`Tools/kit.py`,
    `block.py`);
  - Millbrook: the Kenney `road` tile, a closed box, in the square and the road out
    (`Tools/village.py`); a model replaced by a flat one, or one with its sides cut;
  - Sky Hopper, unsure: its `Cube_Bricks` walks overlap by 2 to 4 cm rather than meeting.
  And every sample but NativeSample has materials that cull nothing (`cullMode` None: the source
  marks them double-sided; Blender's default does): Holdout 173 of 173, Masquerade 140 of 152,
  PaperKid 87 of 88, Millbrook 68 of 118, Sky Hopper 65 of 65, Snowline 32 of 36, Shader
  Gallery 1 of 14. Every back face is drawn, and into the shadow maps. The kit3d samples (Masquerade,
  PaperKid, Snowline) take Lamplight's `use_backface_culling` line, keeping cloth (Snowline's flags
  and banners) double-sided; the pack samples (Holdout, Sky Hopper, Millbrook) set each material to
  Back over MCP, keeping foliage cards, fences and thin planes. Re-import over the same assets
  (prefab guids are kept since 5bb8686e6), then a look at every level.

- **Resource.Tests fails when the suites run in parallel** (2026-11-05): `ctest -j8` failed
  `AsyncResourceTests` with 4 of 4 loads still pending and `finalizeCalls == 0`, and again in the
  burst-report case with 3 pending; run on its own it passes every time. Each suite builds a
  `TaskPool` of `DefaultWorkerCount()` (cores - 2) workers, so eight at once ask for roughly eight
  times the machine, and the async loads are not scheduled in time. What makes it a failure rather
  than slowness is that both waits are bounded by iterations - `while (PendingCount() > 0 && pumps
  < 10000)` - so ten thousand pumps with nothing to do pass in moments and the loop gives up while
  the work is still queued. Bound them by wall-clock instead, or have the suite's pool take a
  worker count that does not assume it owns the machine. CI runs ctest serially and does not hit
  it; anyone running the suites in parallel does.

- **The clang lane has no optimized shared build** (2026-11-05): optimized and shared together is
  where a call inlines across a DLL boundary, and the Windows MSVC lane added for it caught three
  bugs the Debug lanes could not see (a `std::strong_ordering` constant left inside Core.dll, a
  dllexport'd inline variable whose address read back as its own value, and a reciprocal the
  optimizer could not prove was guarded). `clang-reldbg-shared` now has a test preset but no CI job,
  so the same gap is still open on the clang side - and clang's answers differ by design (it emits
  its own COMDAT per TU where cl emits one in the owning module). Add the lane, or decide the
  distribution build covers it and say why here.

- **PaperKid's music decodes above full scale** (user 2026-11-05, from the website's screenshots):
  0.1% of `MusicBlockB.ogg`'s samples go past 1.0 (a brick-wall master and the Vorbis decode's
  overshoot), which can clip a little at gain 1. Likely inaudible; Normalize, or a gain a little
  under 1, on the music clips would remove it. Check the other music clips while there.

- **`--screenshot` in the framework samples** (user 2026-11-02, from the UAT check): the samples
  built on `SampleApp` (VGSandbox, the RHI samples, WebTriangle) take the `--screenshot` flags, but
  none calls `CaptureBackbuffer`, as the framework asks (since 8ad96bca7, 2026-10-16), so no picture
  is written and with `--screenshot-exit` the run never ends. Let the framework capture by itself
  (or give each sample the call), with a test that a sample run with the flags writes its PNG and
  exits. It blocks the UAT's VG gradient and blend checks (pad, reflect, radial rings, screen blend,
  the SVG badge).

- **Documentation cleaned up and made proper, for the 0.1 release** (user 2026-10-09): the
  documentation as a user of the engine meets it, current and organised (getting started, the
  editor, each system, scripting, exporting, the MCP guide). Ruled 2026-10-11: it is written
  fresh in its own repository, `AssiduousEngine/docs` (Astro Starlight, private source, published
  to the public `docs-site` at https://assiduousengine.github.io/docs-site/), from the DeepWiki
  page, corrected against `Documentation/` and the source; this repository's `Documentation/`
  stays as the engine's development documentation. Started 2026-10-11: the home page and the
  introduction, with the outline in its README.

  Where it stands (2026-10-31, paused by the user): every page was checked against the source and
  rewritten plainly (docs 95cf7ba); the four screenshots from the old editor UI are replaced; 37
  screenshots are in, through docs 26cc8a9. Still to capture, each under the section named:
  - editor: the import dialog for a .glb (assets "Importing your own files"); the Snap step menu
    (scene-viewport toolbar); the F3 overlay in a running game (profiler); paused at a breakpoint
    with Call stack and Locals (debugging "Looking around");
  - rendering: the Initializers right-click menu (particles); New Splat Weights and the terrain
    tools menu (terrain "Making a terrain"); a Terrain Vegetation procedural layer with grass
    (vegetation); Sky Mode HDREquirect in the scene row and a texture page's Preset menu on
    Equirect Sky (skies); a profile row with Source = Profile, and a polished floor with and
    without a probe (environment); one leaf card as Opaque, Masked and AlphaBlend (meshes
    "Blending");
  - scripting: the Script component with two behaviors, the scene's Level Script field, and the
    Assets menu at New > Scripts;
  - systems: the property animation panel (dopesheet and curve view) and a clip's Root motion
    section (animation); the Physics section's Collision Groups grid and a Collision Shape
    asset's inspector (physics); a style sheet page with its Previewed Over pane and a nameplate
    in game (user interface);
  - tools: the model viewer's model, Browse and Library tabs and its Preferences.
  The capture recipe: the editor with `--mcp-port` on a scratch copy of a sample, pages opened
  with `page_open`, dialogs through the command palette (`action_execute` cancels dialogs), shots
  with `editor_screenshot`, cropped and placed under each section's first paragraph.
- **The 0.1 release** (user 2026-10-09): the release itself, with
  - **a website** for the engine: started 2026-10-11 as `AssiduousEngine/website` (Astro, private
    source, published to the public `assiduousengine.github.io`, live at
    https://assiduousengine.github.io/): a landing page and the sample games, whose web builds
    publish apart to the public `AssiduousEngine/demos` at `/demos/` (the website's
    `scripts/publish-demos.sh`), replacing the old GameEngineDemos site (user 2026-10-11); the
    domains are the user's, their DNS not yet set up;
  - **a showcase game**: the engine's flagship, released on Steam. Separate from the sample
    games in this repository and not part of it (its own project and repository); the samples
    stay the engine's examples.
  The items marked for 0.1 above (the documentation) belong to it.
- **The model viewer, a standalone build** (user 2026-10-30): the viewer is in use for curating
  the flagship game's assets, from the Debug tree. Build the relocatable release with
  `scripts/build-model-viewer-dist.sh` (RelWithDebInfo, the clang-reldbg preset: a full build, so
  it takes the build lane), check it starts from its own folder, and ship it with the 0.1 tools;
  a Windows build of the same with the other Windows downloads.
- **The 0.1 release builds and samples** (user 2026-10-09; after every other 0.1 item but the
  release notes and download links, user 2026-10-11): build and package what users
  download for 0.1: the export templates (each platform), the editor and the command-line tools
  (Tools.Mcp, Tools.Export, Tools.Cook and the rest a user needs; `scripts/build-editor-dist.*`
  and `scripts/build-export-templates.*` are the starting point), and the sample projects
  packaged so users have something to open and play with. The packaging is in place (the dist
  and template scripts, the Deck template in the release workflow, the beta tags) and the editor's
  Samples tab downloads the release's sample games (63288dcdd); left: the 0.1 build itself.
- **The players' size in the export templates** (user 2026-10-29), measured 2026-10-29:
  - Native: neither template's player is fully stripped, so every exported game carries 5.5 to
    5.8 MB of symbol names (Linux 22.8 MB, Deck 24.9 MB). The Linux template strips only the debug
    info (its `.debug` is kept beside the build); the Deck template is made from the build's
    unstripped player (`build-steamdeck.sh` runs `Tools.Export --template create "$BIN"`), while
    the container strips only the copy it stages into `dist/` (19.0 MB). First find whether the
    crash log names its backtrace from the symbol table; then strip fully, keeping a `.debug`
    beside each build (the Deck build keeps none). The Deck player is larger by its static C++
    runtime (about 1 MB, needed for SteamOS) and, plausibly, `-O3` against `-O2`.
  - The code itself (13 MB on Linux): the engine's own about 7 MB, of which the reflection and
    script-binding glue is 1.7 MB in 5,330 small template instances and the GUI 1.4 MB; SDL3
    1.7 MB, Jolt 1.2 MB, HarfBuzz 0.9 MB, AngelScript 0.8 MB and Luau 0.4 MB (both languages
    linked, a game uses one), miniaudio 0.5 MB. Unwind tables 2.1 MB.
  - Web: the shipping wasm is 15.2 MB (4.5 MB gzipped), almost all code (14.6 MB), and already
    carries no names. It is built at `-O3` with `-sASYNCIFY` unrestricted, which instruments
    every function that may reach a yield and is commonly a large part of a wasm's size;
    `ASYNCIFY_ONLY`/`ASYNCIFY_REMOVE` lists, JSPI where browsers have it, `-Os`/`-Oz` and LTO are
    the levers to measure. The web profile player is no larger than the shipping one (15.18
    against 15.22 MB), not yet explained.
