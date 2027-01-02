# Changelog

What changed in AssiduousEngine between releases, newest first. A change that someone using the
engine, the editor or a game made with it would notice gets a line under **Unreleased** in the
commit that makes it; a release turns Unreleased into its version and date. The steps are in
[Documentation/Process/CONVENTIONS.md](Documentation/Process/CONVENTIONS.md), under Releases.

## Unreleased

### Added

- Audio: scripts seek a playing voice (`Audio.seekVoice`), read its playhead (`Audio.voicePosition`)
  and read a clip's length by its id (`Audio.clipDuration`).
- Packaging: a `.pak` stores each entry that shrinks as zstd blocks (Zstandard 1.6.0, vendored),
  read block by block as a game reads it; older paks still open.
- GUI: a project's Screen reference width and height lay its screens (the screen GUI, outside
  any scene) out as if at that size and scale them with the window, as a canvas's reference
  resolution does, without fixing the render resolution.
- Rendering: a camera's Post Tonemap Blending chooses how what it draws after the tone map
  (sprites and particle effects marked Post Tonemap, and the scene's GUI canvases) blends: in
  linear light, as before, or Encoded, on the values the screen stores, as a browser composites a
  page, so half transparent interface art looks as it did in the tool it was painted in. The
  editor's scene view follows the scene's primary camera.
- Particles: a particle effect component's Post Tonemap switch draws its billboards and trails
  after the tone map, in their authored colours, sorted with the sprites drawn there, so a board's
  effects stay over pictures that keep their painted colours. They are still hidden behind the
  scene and still soft. A distorting system and a mesh system draw where they did.

- GUI: a radial gradient reads its shape (`circle` or `ellipse`), its extent (`closest-side`,
  `farthest-side`, `closest-corner`, `farthest-corner`) and its centre (`at <position>`). One
  without a shape is an ellipse to the farthest corner, as in CSS, where it was drawn as a circle,
  so a radial gradient in a box that is not square looks different. A size written as a length
  is not read yet, and the value is refused rather than drawn as something else.
- GUI: an Image draws part of a picture: a region (`src="atlas.png#xywh=0,32,16,16"`), or a
  sprite of an @spritesheet, which a style sheet names as `src: url(star)`, as a background
  does.
- GUI: an Image, a background or a border image in a game's GUI can name a sprite atlas's frame,
  `{atlas guid}#frame`; an Image can name a clip the same way, which plays on the GUI's clock,
  round and round or once as the clip says. A trimmed frame keeps its untrimmed size. Frames
  stored rotated on their sheet are not drawn, with a warning.
- GUI: `filter` takes CSS's colour functions beside `blur()`: `grayscale()`, `sepia()`,
  `saturate()`, `hue-rotate()`, `invert()`, `brightness()`, `contrast()` and `opacity()`, each a
  number or percentage (an angle for `hue-rotate()`), in any order and number, and they
  transition. They apply to the node and its children as one picture, as a blur does. A chain is
  clamped once at its end, where a browser clamps after each step. `backdrop-filter` still takes
  `blur()` only.
- GUI: `filter` takes `drop-shadow(<x> <y> [blur] [color])`, a shadow in the shape of what the
  node and its children draw (an icon's glow, a cut-out portrait's shadow), where `box-shadow`
  shadows the box. Its blur is a standard deviation, as `blur()`'s, and it transitions. Colour
  functions after it in the list tint the shadow too. One drop shadow is drawn; later ones are
  ignored.
- Samples: the Shader Gallery has a twelfth lesson, Cloak, a distortion surface on the knot, in a
  bay that shows the other ways to distort beside it: a heat haze sprite over a vent, a swirl
  sprite on a tiled panel and a shock ring particle effect across the floor.
- Shaders: a mesh can distort what is behind it, a cloaking shimmer or a heat column. A material
  has a Distortion blend, and a surface shader a third model, `// surface: distortion`, whose
  `Surface()` sets `surface.distortion`, how far to move the picture behind it in world units
  along the surface (times the material's `DistortionStrength` when the shader declares one).
  A material whose blend and shader disagree is refused when it loads, naming both.
- Particles: a system can distort what is behind it, with a Distortion blend mode and the same
  settings a sprite has: heat over a fire, a shimmer behind an engine, a wake behind a bolt.
  Billboards draw the shape they are given; each particle's alpha scales the strength, so a fade
  over its life fades the distortion. A trail reads its texture as an offset map along the
  ribbon. Effects saved before it read with the defaults.
- Render: a sprite can distort what is behind it: heat haze, a shock wave, a vortex. Its
  Additive switch becomes a Blend setting (Alpha, Additive or Distortion); a distorting sprite
  draws no colour and moves the picture behind it, by its picture read as an offset map that can
  scroll, a ring that pushes outward, or a swirl, with a strength in world units on the sprite.
  Something in front of a distortion is not smeared into it. Scenes saved before it read their
  Additive switch into the blend.
- Render: a Mesh and an Instanced Mesh have a Cast Shadows switch. Off, the mesh still draws and
  is lit but darkens nothing: a ghost, a glow card, a prop under a cutaway floor. Scenes saved
  before it read with the switch on.
- Render: a sprite samples as its texture is set up, so a sheet imported for sprites (nearest)
  draws pixel art sharp; and a sprite's Post Tonemap switch, which draws it after the tone map in
  its authored colours, is shown in the inspector and saved with the scene.
- Render: a sprite has a Roll, a turn of the picture about its own facing, so a camera facing
  spark or projectile turns while it still faces the camera. Scenes saved before it read
  unturned.
- MCP: `sprite_atlas_read` gives a sprite atlas's texture, scale, frames and clips;
  `sprite_atlas_edit` adds, replaces and removes clips (by frame names, or by a frame prefix
  ordered by the number each name ends in, with events at a frame) and sets the scale. A clip
  naming a frame the sheet does not have refuses the call and nothing is written.
- Import: a sprite sheet's property list (`.plist`, formats 0 to 3) imports as a Sprite Atlas with
  its texture, set up for sprites (nearest filtering, clamped, no mipmaps). The atlas holds the
  frames and the sheet's size in the engine's own format, one line a frame, and cooks from itself
  alone; a re-import replaces the frames and keeps the atlas's clips and scale. An atlas saved
  before takes its frames when the editor or the MCP host opens its project.
- Sprites: a Sprite Animator component plays a clip of its sprite's atlas while the scene runs,
  setting the sprite's frame as the clip goes; the clip's events reach the entity as
  `spriteEvent` (the event's name and the clip's) and a clip played once ends with
  `spriteFinished`. Its manager plays a clip by name, stops, and says whether it is playing or
  has ended.
- Sprites: a sprite can draw a named frame of a sprite atlas (a sheet's texture with its frames
  and clips), sized by the atlas's pixels per unit with its trim and its quarter turn undone, and
  stands on a pivot: (0.5, 0) puts a character's feet on the entity. A sprite saved before keeps
  drawing its whole texture about its centre.
- Sequencer: a Particles track (with the particles plugin) plays its part's effect for each
  section, started fresh as a section begins and stopped as it ends.
- Sequencer: Show/Hide, Look At and Shake tracks. Show/Hide keys a part's active state, Look At
  turns a part to face another part during its sections, and Shake trembles a part on top of
  whatever else moves it, leaving nothing behind.
- MCP: `sequence_edit`'s `key` takes a rotation, as `value` [x, y, z, w] or `degrees`
  {yaw, pitch, roll}, and a key's own `fields` (an event's name and value) in the same edit;
  `sequence_read` shows both.
- Scripting: `scene.sequences.playPath(path)` and `makePath(path)` play a sequence named by its
  content path, as the project shows it.
- Scripting: `scene.particles.playAt(effect, position)` and `playAtPath(path, position)` fire an
  effect once where it happens, on an entity the scene keeps in a pool and uses again once the
  effect has played out.
- Editor: the Assets panel browses the project's code as it is on disk, as it browses Content: a
  Code node first and a Plugins node for the project's own plugin packages, their folders in the
  tree and a folder's folders and files on the right, with the breadcrumb and the search. A file
  opens where the Code Editor preference says; its menu offers the other editor, the file manager
  and its path. New Script on a folder under Code makes one there from its language's starter, by
  kind, and New C# Project makes the project file C# classes build in.
- Particles: a trail can stretch its texture along its length (Texture: Stretch), newest end to
  oldest, so a streak or gradient runs along the ribbon; Column, the default, draws as before.
- Particles: a sub-emitter can fire every so long of a particle's life (Interval) or every so far
  it travels (Distance), so a bolt sheds sparks or smoke along its way.
- Particles: a flipbook can start each particle on a random cell (Random Start), so a field of
  flames does not flicker in step.
- Particles: ground-flat and vertical billboards turn by their particle's rotation, as camera-facing
  ones do, so a ring on the ground or an upright decal can spin.
- Particles: a billboard system has a depth bias, so its billboards are depth tested that far nearer
  the camera: an impact flash shows in front of what it hits while a nearer wall still hides it.
- Particles: each system has an offset, where it emits from in its entity's frame, so one effect
  can put a flash at chest height over a ring on the ground. It turns with the entity.
- GUI: a game's sheets can declare `@font-face`. Its `src` is a font asset's guid, as every `url()`
  in a game's sheet is, and a label asking for that family, weight and style draws with it. A face
  declared in a page's own sheet loads too.
- MCP: `pie_run` types text into the focused text field: a timeline entry `{at, text}` sends it as
  text input, as a keyboard types it, so an agent can fill in a name or a code in a playtest.
- Saves: a game with player profiles keeps each player's slots apart. `Saves.setPlayer(key)` makes
  the slot calls reach that player's slots, in a folder of their own, while the global store stays
  shared; `player`, `players`, `deletePlayer` and `copySlotFromPlayer` go with it. A saves folder
  too deep for a player's files to open on Windows is refused when the player is set.
- Animation: property tracks animate a mesh's material properties (a shield's fade, an aura's glow,
  a beam's scroll) through the `material` source: a track names a material slot and a property as
  the material editor shows it, custom shaders' included, and writes it for that mesh alone.
- Animation: an Animation Effects component plays effect prefabs on its entity's clip events, at a
  bone or at the entity, with an offset, staying where they start or following the bone, with no
  game code.
- Scenes: a Transient component removes its entity and children once nothing under it plays any
  more (an effect that ran out, a sound that ended), or after a set time.
- Particles: an emitter's start delay holds a system back for that many seconds before it emits,
  its duration and bursts counting from the end of the wait, so the systems of one effect can
  start one after another. A looping system waits once; a restart waits again. Effects cook again.
- Particles: a particle effect component's `sizeScale` draws its effect's particles larger or
  smaller at that placement (billboards, mesh particles and trail widths), so one effect serves a
  small target and a large one.
- Editor: About and the status bar show the build's configuration, graphics API and adapter;
  Copy Version copies them too.
- Scripting: a game can point at its world. `Input.pointer()` is where the mouse or first finger
  is over the game's view, 0 to 1 and through its letterbox; `scene.render.viewRay(point)` is the
  world ray under it, and `scene.render.pick(point)` the entity drawn there, without physics.
- Particles: a particle effect's Auto Play, on by default, can be turned off so the effect waits
  for `scene.particles.play`. Play, stop and restart called before the effect has loaded (from
  `onStart`) now apply when it loads, and across a reload.
- Particles: each system sets how far its stretched billboards lengthen with speed (Stretch,
  0.1 as before). Effects cook again.
- Animation: a one-shot fires its clip's events, as the main clip does, so an attack played with
  `playOneShot` can drive its hit and its effects from `onAnimationEvent`.
- Import: an imported clip plays once unless set to loop: a Loop setting in the import window's clip
  details, prefilled from the clip's earlier import. `asset_import` takes `parts`, each part's own
  settings by its name in the file (`{"Walk": {"Loop": true}}`).
- Profiler: the UI's GPU time is measured, as two passes beside the render graph's: `gui.window`,
  a window's own UI (in the editor, the editor's), and `gui.screen`, a game's screen UI (menus and
  HUD, in the player and in the editor's Game tab). They show in the profiler, in `--measure` and
  in `profiler_capture`.

### Changed

- Text: a font's size is its em square, as CSS's `font-size` is, so text draws at the size a
  browser draws it. Text was drawn smaller before, by an amount that depends on the font: about 15
  percent for Roboto and a third for Oswald. Layouts sized around the smaller text may need their
  font sizes lowered.
- C#: a class is known by its full type name (`Holdout.Turret`, a nested class's names joined by
  a dot), so two classes named alike in different namespaces no longer take each other's place.
- Scripts: code is files. A behavior is named by what it is, with its language: a script by its
  path within Code/ (`Scripts/Coin.luau`), a C# class by its full type name, a native class by its
  name. Every script under Code/ cooks with no asset of its own, and the export ships all of the
  project's code. A project made with code assets has its scenes, prefabs and settings rewritten
  to the names as it opens, and the assets removed; their files stay.
- Scripts: `addBehavior(entity, language, key)` takes the behavior's language and name, where it
  took a class asset's guid.
- Editor: an entity's or a scene's behavior and the project's Run behavior are picked from the
  behaviors the project's code provides, by name. File > New > Native Behavior is gone: a native
  class is named as it registers.
- MCP: `behavior_add` takes the behavior's name as `class`, with `language` when two languages
  have one of that name; `entity_inspect` shows a behavior's `language` and `class` by name.
  The run behavior is `runBehaviorLanguage` and `runBehaviorClass`, where it was `runBehaviorId`.
  `native_behavior_list` answers no assets.
- Editor: a script opens by its file in its code page, with its check, problems and API browser,
  wherever it is opened from.
- MCP: `script_create` writes a file under Code/ (`folder` says where) and answers the behavior's
  `key`; it makes no asset, and the behavior can be attached at once, before any cook. A first C#
  script with no project file above it gets one at the top of Code/ (`projectFile`).
- Code is no asset: a script, a C# project or a native behavior has no asset, and File > New's script
  and C# project entries are gone (the Code browser's New Script makes them). A project made when
  code was assets has its code placed under Code/ and its code assets removed as it opens, as before.
  Dropping a script onto the Assets panel no longer imports it: put it under Code/.
- Export: a project whose scenes, prefabs or settings name a behavior its code does not provide is
  refused, each one named with where it is and the names closest to it. MCP: `project_health`
  lists them as `missingBehaviors`, and a behavior is no longer counted as a dangling reference.
- Editor: the main window opens where it was left, at its size and maximized when it was; a
  first run opens it maximized over most of the primary screen.
- MCP: `asset_cook`'s `unbuildable` counts only sources nothing can cook, as `project_health`'s does; scenes and prefabs, which ship as their sources hold them, are staged, and the cook tool says how many.
- Fonts: an imported font bakes a distance field, sharp at every size, where it baked a raster ramp of 10 to 32 pixels.
- Rendering: meshes whose materials differ only by their values (colour, roughness and so on, not
  their textures) are drawn together, so a scene of many such materials costs far fewer draws.
  Materials that sway in the wind join as well, each with its own wind, and so do cut-outs in the
  shadows, each with its own cut-off. Transparent ones are drawn together when nothing is sorted
  between them. The CPU works out what such meshes share once a pass, not for each material. It
  holds for the built-in materials and every surface shader. A low-level shader joins in by
  declaring `MATERIAL_TABLE` in both stages' variants and beginning its pixel stage with
  `LOAD_MATERIAL(input.materialRow);`; one that does not draws as before. Projects' custom shaders
  cook again once.
- Player: the player is its own part of the engine's source, `Code/Player/Player`, and its
  build is named `Player` (`Player.exe`, `libPlayer.so`, `Player.html` on the web), with
  `GamePlayer` for a project's own player. Export templates built before this name
  `Engine.Player` and need building again.
- Export: an export compiles its shaders on every processor core rather than one. The shader
  pack's bytes are the same.

### Fixed

- Cook: the editor and the headless tools (the MCP host, the export, Tools.Cook) compute one
  recipe for each asset, where each cooked the whole project again after the other; a plugin's
  content is salted with its version in every one of them.
- Audio: a streamed clip sought where its decoder cannot seek (past its end) ends there, where
  its voice played silence for ever.
- GUI: a scene's GUI (a canvas or a billboard) draws its `filter` colour functions, blurs, drop
  shadows and blend modes; before, it kept only their opacity, where a screen drew them all. A
  scene overlay now has a step before its view's pass, as a screen overlay has, where offscreen
  layers are drawn.
- Render: the AgX tone map keeps a grey grey. Its two colour matrices were applied transposed,
  which cast every pale colour pink. Scenes tuned under AgX come out slightly cooler, reds a
  little weaker in the highlights.
- Editor: the Sequence panel takes its cast from the scene's sequence component that plays the
  sequence however the sequence was opened, fills a part still empty with the scene's one entity
  of that name, and names on its bar the parts left with no entity.
- Scenes: a prefab instance's members keep their ids from load to load when the scene does not
  name them (a scene a tool wrote, or a member the prefab gained since the save), so a sequence's
  cast or anything else naming one of them still finds it. `scene_write` stores an id for an
  instance written without one.
- Editor: a game in a Game tab sees each mouse move once. It read the pointer before the editor
  routed it, so every move arrived again at the last frame's place and hover flickered at edges.
- Export: a pruned export from a clean cache ships the project's scripts; no scene names a script,
  so the reachable cook left them out.
- Editor: after Reload Plugins, the mesh, material, shader, particle effect and terrain pages keep
  their preview drawing and following edits; the reload rebuilt their preview scenes, and the
  pages lost track of the entity they showed.
- Editor: a file under Code/ that is no asset (a project's .csproj) opens with its text filling the
  page; the page was blank, its editor laid out a few pixels tall.
- Editor: a build from an outside editor no longer turns its generated sources into assets, nor
  starts a cook: under Code/, the folders a script language's tools write (C#'s bin/ and obj/)
  and hidden folders (.vscode/) are passed by.
- Particles: a mesh particle takes its height from its size's Y and its width and depth from X, so
  a size with separate axes squashes or stretches the mesh as it does a billboard.
- Materials: an additive material adds its colour weighted by its alpha, so an additive mesh
  particle fades with its tint; it blended One/One and could only darken. A fully opaque additive
  material draws as before.
- Particles: colour and alpha over lifetime scale the colour a particle was born with, so a colour
  initializer's random tint and start alpha last its life; they replaced it. Older effects read
  drawing as they did.
- Particles: a looping emitter's interval bursts fall at the same times in every cycle; after the
  first cycle they came early.
- Particles: a world-space effect spawns in its entity's facing. Its shapes, start velocities and
  fixed mesh axis turn with the entity, so a breath or a slash authored once plays the same way in
  every direction; the particles still stay in the world once spawned.
- Particles: a multiply particle leaves the scene alone where it is clear, and fades by its
  alpha, instead of drawing as a dark square.
- Particles: a one-shot emitter no longer loses its burst when a frame is longer than its whole
  duration (a hitch over a short hit effect); the part of the frame inside the window emits.
- Audio: an auto-play sound added while the scene runs, such as one in a spawned prefab, starts on
  its first frame instead of staying silent.
- Fonts: a distance-field font whose glyphs' outlines cross themselves (common in rounded display
  fonts) no longer shows specks inside those glyphs. Cooked fonts re-cook to pick the fix up.
- Text: a page whose style names a font family the project does not have no longer grows in
  memory while it draws. Its text is drawn in the default font, and each size is now made once.
- Windows: files and folders whose path is longer than 260 characters, or whose name is not ASCII,
  open, list, move and delete. The engine's file calls used the narrow Windows functions, which stop
  at 260 characters and read names in the system's code page.
- MCP: `sequence_edit` add_track looks a property track's field up as playback does: a field named
  in another case is corrected and reported, an unknown one is refused with the target's
  animatable fields, and the track's kind is the field's own. Before, such a track was saved and
  then skipped when the sequence played.
- Web: a text field can be typed into in a browser build. A key press that types a character is
  text input while a field takes it, as on the desktop; shortcuts and named keys type nothing.
- Saves: two copies of a game running at once (two play-in-editor instances, or a game started
  twice) no longer undo each other's changes to the global store. A write takes the file again
  under a lock and keeps the values the other copy changed; a copy's own changes win.
- Import: a model load makes its own loaders; two loads at once, such as an import beside a
  preview, could share one loader through the loader registry and read a file the other had
  freed.
- Import: a re-import keeps a material changed since the import (its shader and values); it
  reset every material it made to the built-in the import picks.
- Import: re-importing a changed model removes the meshes, materials, textures and clips it no
  longer has from the model's folder; they stayed in the project and went on cooking.
- PIE: a game played by `pie_run` has a pointer: its scripted mouse moves over the game's render
  resolution, so picking can be tested from MCP; it had no pointer at all.
- Editor: `pie_screenshot` and `viewport_screenshot` no longer hold the page's frame while the
  GPU finishes and the PNG is written, so a run of captures no longer stutters the game.
- Fonts: text drawn larger than a coverage font's largest bake is scaled from the glyph the bake places; its glyphs came out twice as large again as their spacing and overlapped.
- Vulkan: the backend announces whether its validation layers are on through the RHI's log as information; it wrote it to standard error, which a phone's log files as an error.
- Scripts: a native behaviour asset made before its class is named cooks to an empty class, which runs nothing; its cook failed with "native class '' is not registered" until the class was named.
- Editor: an older project's files are placed in their groups' folders once the editor, the MCP host, the cook and the export have registered every type; opening placed them before the pipeline's and the plugins' types were known, so the files of models, fonts, audio and other plugin assets stayed where they were.
- Fonts: a bitmap (raster-ramp) font's text larger than its largest bake is drawn at the size asked for, scaled up from that bake; it was drawn at the largest bake, so a big title came out small.
- GUI: a game exported from a project that names no default UI font draws its text with the built-in Roboto, as the editor does; it drew no text at all, the font being read from a data folder exports do not ship.
- MCP: a call still waiting when the editor's MCP host stops (the project or the editor closing, or the host stopped in the editor) is answered with an error saying why; its connection was closed unanswered.
- Render: a mesh's own value for a float2 or float3 material property is drawn; it was accepted and
  ignored, only a float or a float4 applying.
- Scenes: an entity placed under one of a prefab instance's entities stays under it when the
  scene is loaded again, in the editor and in the game. It came back as a root, so a bone
  attachment added under an imported model's instance lost its animator.
- Editor: a page opened over an uncooked project shows everything once the cook finishes. The
  cook made only what the page referred to when it opened, so what those assets refer to in turn
  (a terrain's splat weights and textures) was never cooked: the terrain stayed untextured and its
  vegetation absent until the page was reopened. Each cook now goes on to the references its
  products reveal, until there are none left.
- Editor: a scene's or a prefab's thumbnail drawn over an uncooked project waits for what its
  assets refer to in turn (a terrain's splat weights), not only for the assets themselves, so a
  terrain no longer shows untextured in it.
- Editor: the vegetation warning that a layer's mesh does not resolve fires only when the mesh
  failed to load, not while it is still loading or waiting for the cook.
- Editor: the Game tab's quality dropdown lists the project's quality levels. It was empty in
  every project, so a level could be chosen only over the MCP (`pie_quality`).
- Import: re-importing a model keeps the guid of every entity in its generated prefab and scene
  wherever the node still sits in the same place (its parents' names and its own). Each re-import
  gave them fresh guids, and a scene's placed instance of the model, which refers to its members by
  them, was left referring to nothing: a character's animator drove no meshes and it slid unposed.
- Samples: Lamplight's ground and floor no longer flicker a dark line along the seams between
  tiles. Grass, gravel, flagstones and cobbles lie on a flat face, with the stones standing on it,
  and the manor's floorboards end in a joint, so no tile's side face meets its neighbour's top.
  Its models no longer draw their back faces.

## 0.1.0-rc.1 - 2026-12-11

### Added

- GUI: a GUI Billboard has a Scaler Mode and a Reference Resolution, as a canvas has. With
  `ReferenceResolution` a billboard keeps its share of the screen at any resolution, where it kept
  its pixels and looked smaller on a larger display; `ConstantPixel`, the default, keeps the pixels
  as before. A billboard is saved at data version 2; one saved before reads as `ConstantPixel`.

- Plugins: a package may carry data files in a `Data/` folder beside its manifest (shaders under
  `Data/Engine/Shaders`, editor files under `Data/Editor`). They are read at the paths they would
  have under the engine's data root: in a source checkout every linked plugin's package is laid
  over it, and a project's own package while its plugin is loaded. A package holding a path the
  data root or another package already holds is not laid, and the log names both.
- Plugins: a package may carry assets in `Content/` (and the files they import from in
  `Sources/`). An enabled plugin's assets are the group `Plugins/<id>` of the project's assets, read
  and referred to as the project's own, and gone when the plugin is turned off. The editor cooks one
  when the project's assets reach it or a page or thumbnail shows it, keeps it cooked after, and
  cooks it again when its plugin's version (an official one's, the engine's too) changes. An edit to
  one writes into the package; an official plugin's are read-only in an editor distribution. The
  group cannot be renamed, moved or deleted, a plugin with assets is not enabled while the project
  has a group of its own named `Plugins`, and of two records with one guid the project's answers.
  `project_health` lists `pluginIdClashes` and `pluginReferences` (a plugin's asset referring to one
  outside its plugin and the plugins it depends on).
- Export: a plugin's assets ship only where the game reaches them or they are flagged Always Export,
  whether or not the preset prunes. A player run from a project folder reads the enabled plugins'
  assets as the editor does, and an editor distribution carries the official plugins' assets under
  `Data/Plugins/<id>/`, read-only there.
- Dialogue: the plugin's content holds a conversation box, a document (`DialogueBox`) and a sheet
  (`DialogueBoxSheet`) under `Plugins/dialogue`, which a project names in the new Stock box document
  and Stock box sheet settings to start from. Millbrook's box is that one now. An import into a
  plugin's group copies its file into the plugin's package.
- Editor: a plugin's content group shows a linked folder in the asset browser and the pickers. A
  rename, move, duplicate or delete the plugins' groups or a read-only plugin's assets cannot take
  is refused saying why, and `asset_list` and `asset_info` give a plugin's asset its `plugin` and
  `readOnly`.

- C# on Android: an Android export of a C# game builds the app's player with the game's C#
  compiled in (NativeAOT), which needs the Android NDK (`ANDROID_NDK_HOME`, or one installed under
  the Android SDK). A game with its own native packages, or with a plugin the template does not
  carry, exports to Android the same way.

- Plugins: a dependency in `Plugin.xml` may name a slot instead of a plugin (`slot`, such as
  `physics.backend`): whichever enabled plugin provides the slot loads first, and with none enabled
  the dependent is refused, saying a provider is needed. Manifests are written at data version 2;
  version 1 manifests still read.

### Changed

- The official plugins' data files are in their packages: the particle, terrain and Imgui shaders,
  the dialogue, particle and audio pages, the icons of the plugins' types, and the AngelScript,
  Luau, C# and dialogue code definitions moved from `Data/` to `Code/Plugins/<Name>/Data/`, at the
  same paths under it. An editor distribution carries them under `Data/Plugins/<id>/`, and the
  shader packs it, an export and the web samples cook take the plugins' shaders.

- MCP: `project_health` reports `warnings`, each an asset and a message, in place of `emptyCues`.
  An asset's cook builder says what in it is likely a mistake though it cooks (a sound cue with no
  clip is one), so a plugin's asset types can warn too.
- Export: a native export's player links only the official plugins the project enables on its
  platform, so a game ships no code of a plugin it leaves off (a game without physics carries no
  Jolt). It linked every official plugin. A template export still ships the template's player,
  which carries them all.
- Audio is two official plugins: `audio` (the mixer, the components, `Audio` and `scene.audio`, the
  clips, cues and bus layouts, their cook, import and pages, and the sound sequence track) and
  `audio_miniaudio`, the miniaudio backend, which provides the `audio.backend` slot audio depends
  on. A project that enables neither plays no sound, and its native export carries no miniaudio.
  New Project enables both, and a project written before (project data version 21) enables them
  as it is read; the samples with sound enable them. The project's default bus layout is the audio
  plugin's setting now, in Project Settings under the plugin, moved there as an older project is
  read. Dialogue depends on audio. The interface a backend implements and the decoding stay in the
  engine: a backend is handed decoded sound, streams included.
- Physics is two official plugins: `physics` (the components, the scene's world, `scene.physics`,
  the collision assets, physics' part of a model import and its editor pages, gizmos and notes) and
  `physics_jolt`, the Jolt backend, which provides the `physics.backend` slot physics depends on.
  A project that enables neither runs no physics, and its native export carries no Jolt. New
  Project enables both, and a project written before (project data version 20) enables them as it
  is read; the samples enable them. Terrain depends on physics. The physics interface a backend
  implements stays in the engine.
- Model import: what physics adds to a model's import (the "Generate collision" and "Convex collision"
  settings, the Collision parts and the prefab's colliders) is physics' own part, added through a
  contributor the model import asks, so a plugin can add its own part of a model the same way. A
  model's manifest is saved at data version 4, its collision shapes among `extras` (one written
  before still reads); its settings keep their names, so an import's recorded settings still apply.
- Physics: a cooked collision shape holds its geometry (a hull's corners and faces, or a mesh's
  triangles and material slots) with Jolt's saved shape beside it as a cache, so a shape is no longer
  tied to one physics library. Collision shapes recook once; a mesh's triangles with no area are left
  out.

### Fixed

- Sequences: a sequence holding a track of a plugin the project does not enable (a sound track with
  audio off) loads, plays its other tracks and keeps that track as it was, writing it back on save.
  It failed to load at all. Its cook leaves the track out and cooks again when the plugin is enabled.
- Editor: the editor no longer stalls once a second in a big project. Its looks at Sources/ and
  Content/ for changes made outside it, which read every file, run on a worker, and only what they
  found is taken in on the editor's thread. Coming back to the editor's window now looks at Sources/
  at once too, as it did Content/.
- Profiler: the editor's long work shows on its worker's lane by name ("Content sweep", "Thumbnail",
  "Reading Rider.glb"), not as "Job"; the job system's jobs are still "Job".
- GUI: a click, or the pointer entering the window, no longer restyles the whole GUI. The root took
  :hover and :active like any ancestor, and when a sheet read a state through an ancestor
  (`.row:hover .icon`), its change restyled every widget below it, though no rule can match the
  root: a tenth of a second at each click in the editor.
- Profiler: the profiler's frame graph and counter tracks no longer slow the editor as a capture
  grows. Each draw went through every frame's records again, every scope of each when a scope was
  chosen, so frames took longer the longer it recorded; each frame's totals are now worked out once.
- Editor: a project opens faster. Its scan read every asset file whole to learn each one's id and
  type, which sit in the file's first lines: on a project with 4,500 assets (360 MB) that held the
  splash still for half a minute in a Debug build. It now reads the header alone, and the splash
  counts the assets as it reads them.
- Export: a pruned export carries the assets a plugin's settings name (the dialogue's cast, asset
  list and style sheet). Only the project's own settings were roots, so a game whose dialogue cast
  nothing else used lost it.
- MCP: `asset_uses` and `asset_delete` count a loaded plugin's setting as a use, and
  `project_health` reports one naming an asset that is gone, each as `<plugin>.<setting>`.
- GUI: a scene's billboards take the pointer under a canvas. The box that holds a canvas fills the
  view and caught the pointer itself, so a billboard beneath was neither hovered nor clicked.
- GUI: a click lands where it was made, in the editor and in a game. The GUI read the mouse once a
  frame, so on a slow frame a click landed where the pointer had moved to by the frame's end, two
  clicks counted as one, a release then a press arrived as a press then a release (a drag never
  started), and a drag lost the points in between. It now takes the frame's mouse events in order,
  each at its own place.
- GUI: a shorthand whose value holds `var()` (`border: 4px solid var(--ink)`) is no longer reported
  as a property nothing takes, by a sheet's cook, `gui_validate` or a markup attribute; it drew
  right already.
- GUI: a box whose overflow is not visible clips its children (and a label its text) inside its
  border, to the padding box with each corner's radius less its border, as CSS does; they painted over
  the border at a rounded corner.
- Editor: a GUI document's or sheet's preview clips to rounded corners and fills complex paths as the
  game draws them; it drew without a stencil, so a rounded clip was square there.
- GUI: on a scaled screen, what lies against a border's inside (a progress bar's fill, a child at the
  padding edge) meets it at any position; a box between pixels showed a pixel-wide strip of itself
  between its border and a fill.
- Scripts: a C# class has the members its engine type inherits, as AngelScript and Luau do: a
  `ProgressBar`'s `value`, a `Button`'s `text` and `addClass`. C# had only each type's own.
- Cook: a cook reads only the assets that changed to plan, not every asset in the project. One import
  in a project of thousands of assets (a creature pack's models, clips and materials) waited half a
  minute for the cook it set off; a builder keeps its dependency scan with the asset's file while that
  file is unchanged, and the first cook after updating plans everything once.
- Editor: opening a large project, renaming a group and moving assets no longer read every asset in
  the project. Placing files in their groups' folders read each asset whole to learn the file it
  names, though most (a model's clips, meshes and materials) name none; a project of thousands of
  assets took minutes to open. Only the assets whose header names a file are read now.
- Editor, games: drawing GUI and VG with many images (an asset browser's thumbnails) no longer slows
  every frame. The renderer looked up each image's GPU texture by scanning every image it had drawn,
  twice per texture switch; an idle editor on a project of thousands of assets spent about a sixth of
  its time there.
- Import: a model whose parts are named like it in another case imports. A file named `Skeleton` with
  an unnamed skin gave the skeleton `skeleton`, and the project then refused the model's own
  `Skeleton` (one name, case aside, so it moves between file systems), failing with nothing in the
  log; the parts now take a suffix (`skeleton.2`), and a model that cannot be named says so.

## 0.1.0-beta.6 - 2026-12-02

### Added

- Scripts: C# sees the official plugins' facades and components as it sees the engine's (the
  `Dialogue` facade, `ParticleEffectComponent`, `scene.particles`): the bindings are generated with
  every official plugin loaded. A project's own packages are not in them yet.
- Scripts: C#, beside AngelScript and Luau (experimental): entity, scene and run behaviors written in
  C# over the same facades, built into the project's assembly by the cook. On by default in a
  desktop build, which needs the .NET 10 SDK (`-DOPTION_PLUGIN_CSHARP=OFF` leaves it out); a web
  export of a C# game compiles it in. Holdout, a first-person shooter, is its sample.
- Projects: a **Present mode** setting (Display): vsync, the default, mailbox or immediate, which do
  not wait for the display; an export preset's own window can set its own. The player presents in it
  (it always waited for the display before), and `--present-mode <name>` presents another for one run.
- Scripts: `Display.presentModes()`, `Display.presentMode()` and `Display.setPresentMode(name)` for a
  game's options menu: the window presents in the choice at once, and the player keeps it for the
  next run. In the Game tab a choice lasts the session and the editor's windows keep their own.
- Scripts: `scene.sequences.make(sequence)` makes a play that waits for its parts; `bind` them, then
  `start()` plays time 0 on them. A part bound after `play()` missed time 0 and was warned of.
- Samples: Millbrook's title keeps three games in save slots (Continue, New game, Load with each
  game's progress and when it was saved, Delete), the saves demo; its credits count the fairs opened
  over every game.
- MCP: `save_list`, `save_read`, `save_write` and `save_delete` read and write play in editor's saves
  (the global store and the slots), so a test save, a story set just before a beat, is written by a
  tool; the writes wait while a Game tab plays.
- Editor: Game > Open Saves Folder shows play in editor's saves, and Game > Clear Saves... deletes
  them (asking first), for a new game.
- Scripts: `Time.unixNow()` (the wall clock in Unix seconds) and `Text.formatDate(seconds, pattern)`
  (a local date and time by `YYYY`, `MM`, `DD`, `hh`, `mm`, `ss`).
- Scripts: `Text.parseFloat(text)` reads a decimal from a string, in every script language; text that
  is not one gives 0, or `otherwise` with `Text.parseFloat(text, otherwise)`.
- MCP: `sequence_edit`'s `key` sets a key's interpolation and tangent mode by name (Flat for an
  ease in and out), and `sequence_read` shows them on each key.
- The player (and every application on the default app) takes `--measure <frames>`: after a
  warm-up it averages that many frames from the profiler, every CPU scope and GPU pass, prints them
  (and writes them with `--measure-out <file>`), and exits, for numbers that compare across builds.
- A scene's meshes are kept in a mesh scene fed only what changed, instead of extracted every
  frame, and drawn from its batches in every pass (camera views, shadows, picking, probe capture),
  skinned, faded and overridden meshes included; a mesh's blended slots are still extracted, for
  depth order. On by default: the player, the editor and every application on the default app take
  `--no-mesh-scene` to draw from extraction instead (and `--mesh-scene` to name the default);
  `--measure` reports its draws and uploads as `mesh.scene draws` and `mesh.scene bytes`, and Debug
  builds compare it with an extraction every 120 frames and warn on a difference.
- Sequences and property animation clips key a scene's own settings (the environment's ambient,
  image light and sky dimmer, the post-process), not only an entity's components: the sequence and
  clip panels offer them as `Scene:` tracks, played on no part. A plugin can add targets of its
  own.

### Changed

- Rendering: instanced meshes read each instance's offsets from a storage buffer rather than a
  per-instance vertex stream, which takes a third off the depth prepass and a quarter off shadows
  for many small meshes (100000 spheres: the GPU frame from 19 to 15.5 ms on an RTX 2060). A shader
  of a project's own that includes the engine's `forward_vs.hlsli` follows without change.
- Rendering: a view with no TAA, temporal SSR or SSGI writes no motion vectors, and the transparent
  pass none in any view, so the forward pass passes 8 fewer values a vertex (100000 spheres: the
  forward pass from 8.6 to 7.65 ms). Surface shaders follow after a recook; a low-level shader
  opts in by declaring `NO_MOTION` in both stages' variants.
- Luau is an official plugin, `luau`: a project that writes Luau enables it in its plugins list. A
  project written before (data version 16 or older) whose scripts use Luau enables it as it opens;
  one that does not, and a new project, start without it. `script_validate` and `script_create`
  take the languages the project has, and name them when refusing another.
- AngelScript is an official plugin too, `angelscript`. A new project enables it, unless New
  Project's Languages check boxes or `project_create`'s new `languages` name others (none is a
  choice too). A project written before (data version 17 or older) whose scripts use AngelScript
  enables it as it opens; one with no AngelScript scripts starts without it and carries no
  AngelScript VM. The samples that use it enable it.
- C# is an official plugin as well, `csharp`, on Linux, Windows and the web (not Android). A
  project written before (data version 18 or older) whose scripts are C#, or that has a `.csproj`
  under its Code folder, enables it as it opens; Holdout does.
- The build switches for the script languages are named for their plugins: `OPTION_PLUGIN_ANGELSCRIPT`,
  `OPTION_PLUGIN_LUAU` and `OPTION_PLUGIN_CSHARP` replace `OPTION_ENABLE_ANGELSCRIPT`,
  `OPTION_ENABLE_LUAU` and `OPTION_ENABLE_DOTNET`. A build tree that still has an old name is told
  the new one, and the old one is dropped.
- A scene's components of a plugin that is not loaded survive Simulate, an undone prefab apply or
  revert, and Reload Project Plugins. They were dropped from a scene read from its file (a save after
  would have lost them), and Reload Project Plugins now resolves them when the plugin is back.
- Native code: a component manager's `Get` hands out a read-only component; a write asks `Edit`
  (and `ForEachEdit`, `DenseUnmarked`, `EditComponentInstance` for the other forms), so every write
  is one the manager can see. Native game code that wrote through `Get` changes to `Edit`.
- A plugin turned off keeps its settings: unchecking it in Project Settings, or `plugin_disable`,
  leaves them in the project (`disabledPlugins`), and turning it on again brings them back. They
  were lost, so a dialogue plugin turned off and on forgot its commands and flags and its
  conversations failed to cook.
- A script in a language the project does not enable says so with the plugin to enable: in the cook,
  in the script page's check, and once per language when a run starts its behaviors. The cook skips
  it rather than failing it: the Assets panel shows it Skipped, the cook's toast is not an error,
  and `asset_cook` counts it under `skipped`. It cooks once the plugin is enabled.
- An export refuses a script whose language's plugin the project does not enable on the preset's
  platform (C# on Android, for one), naming the script and the plugin. A player built for a native
  export builds only the script languages the project enables there.
- The engine builds with no script language: switching off AngelScript, Luau and C# is allowed, and
  a game whose logic is native behaviors reads, runs and cooks without one.
- Navigation is an official plugin, `navigation`: a project enables it in its plugins list, and its
  zones, agents, Bake Navigation and the `navigation_bake` MCP tool come with it. A project written
  before (data version 15 or older) enables it as it is read; a new project starts without it. The
  sample projects enable it.
- Terrain and vegetation are an official plugin, `terrain`: a project enables them in its plugins
  list. A project written before (data version 14 or older) enables them as it is read; a new
  project starts without them. The sample projects enable them.
- Particles are an official plugin, `particles`: a project enables them in its plugins list. A
  project written before (data version 13 or older) enables them as it is read, so nothing it did
  stops working; a new project starts without them. The sample projects enable them.
- Plugins: a package may hold a `<Name>.Foundation` library beside its parts, for the types every
  part uses (`util_add_plugin_library()`); it is not a part and its manifest does not list it. A
  part now links what it uses instead of the part before it: the Engine and Pipeline parts link
  the Foundation library only, Tooling links Pipeline, and Editor links Tooling, Pipeline and
  Engine. A Pipeline part that used its Engine part's types moves them into the Foundation library.
  Dialogue's settings, conversations and cast are now in `Dialogue.Foundation`.
- MCP: `sequence_edit` refuses a property track whose target names no component, and points a
  component's shown name at its type name (`Light` is `LightComponent`).
- Saves: a game's saves are a folder, `<project>.saves/` (in the user data directory for the player,
  in the project's `Editor/` folder for play in editor), holding the global store
  (`global.save.xml`) and the game's slots. The `Save` facade is replaced by `Saves`, which hands out
  stores a script holds (`SaveStore`): `Saves.global()` for a game's one save or what every slot
  shares, `Saves.openSlot(name)` for a playthrough (`SlotWrites.AtSavePoints` for one written only
  at its save points), `Saves.readSlot(name)` for a Load menu's summary, and `slots()` (saved last
  first), `copySlot`, `deleteSlot`, `slotTime`. `Save::setInt(...)` becomes
  `Saves::global().setInt(...)`. The dialogue plugin keeps its flags in the store the game gives it,
  `Dialogue.useSave(store)`, and for the run only until it is given one. A save from before
  (`<project>.save.xml`) is not read.
- Scripts: a `VoiceHandle`'s slot is now `index`, as on every other handle; `isValid()` is unchanged.
- The MCP sequence tools name a property track's target by `source` and `target` in place of
  `component`. Clip and sequence assets are saved at data version 1; version 0 ones still read and
  are written as version 1.
- Native code: the renderer's device names its buffers, textures, views, samplers, shaders,
  layouts, bind groups, pipelines and queries by handle (a slot and a generation) instead of by
  pointer, and their methods are the device's calls. Destroying one makes every copy of its handle
  stale, and it is freed once the GPU work recorded before the destroy has completed. Native passes
  that kept pointers change to handles.
- Profiler: a scene's update shows its phases, transform update and cleanup as scopes of their own,
  in a frame profile and in `--measure`.

### Fixed

- The downloaded editor exports a game for the web: the web shader cook's tools (naga and tint) come
  with it, beside its executables, and its third-party notices name them. Before, its cook looked for
  them where the editor had been built, and a web export failed on every shader.
- Profiler: on a device whose clocks the engine cannot read together (WebGPU), a frame's GPU
  passes no longer land outside the frame that drew them, their timings placed milliseconds from
  where the CPU scopes beside them sit. The one sync that maps the GPU clock onto the CPU's is
  only as good as its round trip, and one unlucky sample (a software adapter, a busy machine) was
  kept; the narrowest of several is now taken.
- Rendering: on D3D12, skinned meshes no longer read their bones from a buffer still being copied
  into, and the debug layer no longer stops on the first skinned frame.
- An instanced crowd's (`InstancedSkinningComponent`) clips are a list the inspector, the MCP tools
  and scripts can read and edit; none of them could walk it before.
- Editor: a Mesh component's mesh slot offers skinned meshes as well as static ones, as a model's
  imported prefab already holds; a skinned mesh's own slot still takes skinned meshes only.
- Editor: opening a project, or opening it again after a cook replaced its database, no longer
  crashes in the Assets panel.
- Editor: what a page changes in its update is laid out before it is drawn, so the Game tab's
  "Waiting for cook" badge no longer flashes in its bar's corner for a frame.
- Dialogue: choosing a conversation in the dialogue page's outline puts the cursor on its header,
  not on the line before it.
- An entity parented under another by that entity's destroy hook is destroyed with it; it was left
  naming a freed parent, and moved with whatever entity took its place.
- A Shipping build of the player compiles again.
- Player: exiting with the profiler overlay up (`--profile-overlay`, or F3) no longer crashes. The
  overlay's widgets hold the GUI's element tables, and the overlay host is a member of the
  application, so it was torn down by the application's own destructor, after that GUI had freed
  them. Shutdown now takes the overlay down with the GUI it drew on.

### Removed

- The old UI framework (`foundation.ui` and its UI.Application, UI.Runtime, UI.Shell, UI.Toolkit
  and UI.VFS libraries), its UISandbox and the `OPTION_BUILD_DEPRECATED` switch that built them;
  the engine, the editor and the games are on the GUI. The tag `last-foundation-ui` holds the last
  commit with them.

## 0.1.0-beta.5 - 2026-11-22

### Added

- Native behaviors: a run, scene or entity behavior can be C++ in a plugin of the project, with no
  script language: a class deriving from RunBehavior, SceneBehavior or EntityBehavior, its handlers
  its reflected on<Name> methods and its properties the fields it marks. File > New > Native Behavior
  makes its asset, which is set where a script's class is; it runs with the same lifecycle, events,
  messages, overrides and facades, and its crash report names it. MCP: `native_behavior_list`.
  NativeSample's scene uses one of each kind: its cubes bob, and its scene and run behaviors are C++.
- Dialogue: the official dialogue plugin plays conversations. A project that enables it writes them
  as text in dialogue files (File > New > Dialogue), with a cast and a list of the assets they
  name, each edited on its own page. Scripts play one with `Dialogue.play(dialogue, conversation)`,
  answer it with `advance`, `choose` and `done`, read and set its flags (kept in the game's save),
  bind speakers to entities, resume it after a load, and hear `onDialogueLine`,
  `onDialogueChoice`, `onDialogueCommand` and `onDialogueEnded`. A conversation stages itself with
  `play` (a clip on a speaker), `sound`, `fade` and `sequence`, and a sequence carries lines on a
  Dialogue Lines track, its play waiting at each until it is advanced. The plugin's own dialogue
  box (Stock box in its settings) shows lines typed out and a choice's answers, for the pad, the
  keys and the mouse, and a project restyles it with a sheet of its own. A dialogue file opens in
  a page of its own: its text coloured and checked as you type, an outline of its conversations,
  and Preview, which plays the chosen one in the open scene. MCP: `dialogue_validate` and
  `dialogue_read`.
- Millbrook, the dialogue sample: a village readying its fair, told in conversations with its
  villagers, with choices, flags, the game's own commands, staging, saves and an ending cutscene.
- Sequences: a sequence asset (File > New, under Animation) is a cutscene timeline that drives
  several entities at once: property and transform tracks, skeletal clips, sounds, camera cuts,
  fades, events, holds that wait for the game, and sequences nested in others. Scripts play one
  with `scene.sequences.play(sequence)`, fill its cast with `bind(name, entity)`, and hear
  `onSequenceEvent`, `onSequenceHeld` and `onSequenceFinished`; a Sequence component plays one
  from an entity with its cast picked in the inspector. The editor's sequence panel sits under the
  scene's viewport (its toggle, Scene > Sequence Panel, or a Sequence component's Edit Sequence):
  parts cast from the selection, tracks of every registered kind, keys and section bars in one
  dopesheet (a double click on a section row adds one), markers and holds on the ruler, the chosen
  track's inspector, its own undo, and a preview that poses the scene and puts it back. MCP:
  `sequence_read` and `sequence_edit` (a list of edits, written once), and `sequence_preview` on
  the editor host to pose a scene page with a sequence for `viewport_screenshot`.
- Scripting: players can rebind controls. `Input.rebind(action)` takes the player's next press,
  `Input.setBinding(action, "Key.Space")` sets one by name, and `Input.resetBinding` /
  `Input.resetAllBindings` undo them; the bindings are kept in the game's save and apply when it
  next starts.
- Scripting: an EntityBehavior's `onFixedUpdate(dt)` runs each fixed physics step, as a
  SceneBehavior's does.
- Animation graphs: a transition can be marked Interruptible, so the state it goes to may leave
  while the blend still runs, blending on from the pose of that moment.
- Projects: `mcpFolders` lists folders outside the project that its MCP tools work in, such as a
  game's sources beside it. The editor asks once per project and folder whether agents may reach
  them and remembers the answer on this computer; `Tools.Mcp` reaches only folders approved there.
- Editor: `--mcp-allow-path <dir>`, repeatable, lets the MCP tools reach a folder outside the
  project for that run, as `Tools.Mcp --allow-path` does, without adding it to Preferences.
- Scripting: `Math::MinInt`, `MaxInt` and `ClampInt` (`Math.MinInt` and so on in Luau) take and
  return whole numbers. `Min`, `Max` and `Clamp` are float only, so whole-number arithmetic through
  them came back a float and warned when stored in an int.
- MCP: `code_open` on the editor host opens a script, or a file in the project's `Code/` folder, at a
  line and column where your Code Editor preference says, or the `Code/` folder itself.
- Editor: Preferences, Code chooses where code opens: the built-in editor (the default), VS Code, or
  a command of your own with `{file}`, `{line}`, `{column}` and `{folder}`. Opening a script from the
  Assets panel follows it; its menu's Open in Built-in Editor always opens the editor's own page.
  Project > Open Code Folder opens the project's `Code/` folder there, or in the file manager. The
  built-in editor opens `Code/`'s other files, such as a `.csproj`, as plain text.
- Editor: a project's `Code/` folder keeps what an outside editor needs to complete and check
  scripts against the engine's API: `engine.d.luau` for Luau and `as.predefined` for AngelScript,
  written when the project opens and whenever the API changed. With VS Code chosen,
  `.vscode/extensions.json` recommends luau-lsp and angel-lsp, and `.vscode/settings.json` points
  luau-lsp at the declarations; once you edit either, it is yours and is not written over.
- Editor: a Console line that names a file of the project (with its line and column, as a
  compiler writes them) or one of its assets shows it as a link. A click opens the file where code
  opens or selects the asset; a double click on the line follows its first link, opening the
  asset's page. MCP `log_read` returns each line's references too. A script's compile error, and
  a runtime error with each frame of its stack, link to its file at the line.
- Editor: Preferences, Appearance, Frame rate chooses how the editor's windows present: VSync (the
  default), Uncapped, or Uncapped with tearing. A change applies to every editor window at once,
  with no restart; a device that cannot present in the chosen mode keeps the one it had.
- Windows: a crash in the editor, a player or a tool prints its exception, the address and a
  backtrace (module and offset, which the .pdb names) to stderr, and writes a minidump with the
  same lines beside it to the user data folder's `crashes` (`%LOCALAPPDATA%\assiduousengine\crashes`).
  Access violations, stack overflows, failed asserts and `abort()` all leave one; Visual Studio or
  WinDbg open the `.dmp` with the build's `.pdb` files. Windows' own crash handling still follows.
- A script or script project file saved into `Code/` from another editor becomes an asset by
  itself, in the group its folder names.
- Projects keep their code in a `Code/` folder beside `Sources/`: scripts and script project files
  imported or created land there, so a code editor opened on it sees only code. An older project's
  scripts move into it when it opens.
- Input maps: a Touch drag binding reads how far a touch that came down in its region moved each
  frame, for looking around by dragging on a touch screen.
- Scripts: `Input.lockPointer(true)` locks the pointer for mouse look (hidden, held in place, only
  its movement read) and `Input.pointerLocked()` says whether it is; `lockPointer(false)` frees it,
  and a run's end does too. On the web the lock takes effect at the next click, and the browser's
  Escape ends it. The lock carries through an MCP `pie_run`, so its mouse moves turn the view.
- Scene physics settings hold the world's budgets (most bodies, body pairs, contact constraints),
  4096, 4096 and 2048 by default as before.
- Networking: `Net.setRelevanceRadius(r)` on the host sends each player only the networked
  entities within `r` of the one it owns, for less traffic in large worlds. Off by default.
- Export: a game exports to Android, as an APK to install or an App Bundle for Google Play. An
  Android preset gives the app's id, version, name, icon and release keystore (its password asked
  for at export, or read from `ANDROID_KEYSTORE_PASSWORD`); the export builds the app with the
  Android template's Gradle project, so the exporting machine needs the Android SDK and a JDK 17
  (the editor's Preferences > Export name their folders, else `ANDROID_HOME` and `JAVA_HOME`).
  The Android template is published with each release, beside the desktop, web and Steam Deck
  ones (`scripts/build-export-templates.sh android` makes it locally). A game's networking works
  on the phone, and its https and wss connections check servers against Android's own trusted
  certificates.

### Changed

- Editor and MCP: the script creators are named for the kind of behavior they make: **Luau Entity
  Behavior**, **Luau Scene Behavior** and **Luau Run Behavior** (and AngelScript's), where they
  were Behavior, Level and Game, and their starters' comments say so. `script_create` takes
  `kind` (`entity`, `scene` or `run`) in place of `tier`. The sequencer's Camera cut track is
  Camera Cut, as `sequence_edit` names it.
- Projects: a new project starts with every primitive (cube, sphere, plane, cylinder, cone and
  torus), not only the first three. The editor's `--seed-primitives` is gone: `--seed` now seeds
  them all.
- Engine: a domain tells an entity's behaviors what happened to it by posting an entity event to the
  scene (`Scene::PostEntityEvent`); native code listens with `IEntityEventSink`. Physics posts
  contacts and triggers, animation its ended one-shots and clip events. `IContactListener`,
  `IAnimationListener` and the `Engine.Integration` bridges are gone; behaviors' handlers are
  unchanged.
- Scripts: a behavior declares its kind by deriving from `EntityBehavior`, `SceneBehavior` or
  `RunBehavior` (`class Coin : EntityBehavior`; in Luau `Coin = EntityBehavior.class()`), and may
  have any name. The reserved names `Game` and `Level` are gone: a project's scripts add the base
  their class needs, and a script without one is refused where a behavior is set.
- Editor and MCP: a script asset no longer has a Class setting, and `script_validate` no longer
  takes `className`: the class a script plays is the one deriving from a kind, and
  `script_validate` returns its `kind` beside its `className`.
- Scripts: a run behavior's handlers take the names the other kinds use: `launch`, `update` and
  `exit` are now `onStart`, `onUpdate` and `onStop`.
- Scripts: `scene.scripts` is `scene.behaviors` (`SceneBehaviors`), and `addBehavior` takes a
  `behaviorClass`. Editor: the Script component is the Behavior component, with a Class row, and
  the scene's Scene Script settings are Scene Behavior settings. MCP: `behavior_add` takes `class`,
  and an entity's behaviors show their `class` asset and `className`. A scene stores the component
  as `behavior` and the settings as `sceneBehavior`; the sample projects are migrated.
- Project settings: the Startup script is the Run behavior (`runBehaviorId` for MCP's
  `project_settings_set`). A project file saved by an earlier release still opens.
- MCP: `pie_state` reports the run behavior as `runBehavior` (was `script`), and `pie_run` probes
  and `until` take `runBehavior` and `sceneBehavior` (were `script` and `level`).
- Rendering: each of the sun's shadow cascades draws only the casters whose shadow lands on what it
  shades, and a shadow ends at the scene's bounds (a tree's at the ground), so most casters are drawn
  into one cascade, not all four. Over a 40,000-mesh forest the shadows went from about 200 ms a
  frame to 59. The Profiler counts the casters each cascade draws ("Shadow casters cascade N").
- Rendering: shadow and depth prepass draws of a static mesh read a slim position-and-uv copy of
  its vertices (20 bytes a vertex, beside the full 52), a few percent faster in a shadow pass bound
  by its triangles. It takes about 19 MB of GPU memory per million unique vertices.
- MCP `profiler_capture` gives each GPU pass the triangles, vertex shader runs and pixel shader runs
  it took over the capture, where the device counts them: a pass whose time follows its triangles
  and not its pixels is bound by its geometry, and a lower resolution will not speed it up.
- Rendering: the sun's shadows draw only the casters whose shadow can fall on what the view shows,
  and each cascade fits the part of its slice the scene fills, so a view turned to the sky or past
  the scene's edge no longer pays for the whole scene's shadows (a 40,000-mesh forest seen against
  the sky went from about 215 ms of shadow drawing a frame to 2 ms). What the shadows look like is
  unchanged.
- Editor: a scene view's gizmos cost what they draw. Every frame asked every entity about every
  component type, so a scene of 40,000 meshes spent about 29 ms a frame drawing nothing; with Show
  Colliders, the LOD overlay and Entity Markers off it now costs well under a millisecond. The
  Profiler shows each part of a scene page's update (`ScenePage.*`).
- Export: a preset says its kind. A template export copies the template's player; a native export
  builds the game's own player from the engine checkout with its packages. A template export of a
  project that needs its own player is refused and says to make the preset native, where it used to
  build one unasked.
- MCP tools read and write files by a given path only in the open project, the user-data and temp
  folders, the engine's data root, and folders the user allows (`Tools.Mcp --allow-path <dir>` and the folder it starts in;
  the editor's MCP `allowedFolders` setting); other paths are refused.
- Scripting: an entity property never set (or naming an entity not in the scene) is an Entity
  whose `isValid()` is false in both languages, as a lookup that finds nothing already was; in
  Luau it was `nil`. Ask `isValid()` in Luau too: an entity is never `nil`. An AngelScript class
  with such a property no longer logs that it has no setter for it.

### Fixed

- Behaviors no longer hear contacts or animation events that happened before their scene started,
  or that were still queued when it stopped; an editor scene that is not simulating no longer
  queues them without end.
- MCP: reloading a project's plugins from a tool call (an agent's Reload Project Plugins, or
  `project_open` on the open project) keeps the plugins' own MCP tools. They were refused as taken
  by their old copies, which then left, so the tools were gone until the project was opened again.
- Editor: quitting after a picker had been opened (Add Component, an asset field's) no longer
  crashes on the way out and leaves a crash dump.
- Rendering: when a scene switches to another camera, the view starts its history fresh (temporal
  anti-aliasing, reflections, global illumination, exposure and motion vectors), so nothing of the
  last shot smears into the new one.
- GUI: a dialog opened the frame its markup was built no longer opens small in a corner and then
  resizes and re-centres, its text moving with it. The editor's pickers are built the first time
  they are asked for, so Add Component, and every other dialog, did this on its first open. A
  popup is now styled before it is measured, so it opens at its sheet's size, in place.
- Editor and games: on a scaled display (Wayland or macOS at 125% and up) they draw at the
  display's own pixels instead of being stretched by the system, and the pointer lands where it
  points.
- GUI: removing or resizing a world panel or render-texture canvas no longer waits for the GPU
  inside the frame, once per panel; on the web that wait could drop the frame.
- GUI: a scroll bar can be dragged, and shows the arrow cursor, in a view that takes presses on its
  content, such as the code editor.
- Editor: dragging the viewport camera with the right button no longer hovers the panels the hidden
  pointer passes over, nor opens their context menu when the button is released over them.
- Bodies hung on a joint stay where they hang. A body's scale read back as 1.0 one frame and
  0.9999999 the next, which rebuilt it and remade its joint lower each time: Snowline's gate flags
  slid down their poles and through the ground.
- Terrain draws in a view with MSAA on. Its pipelines were always single-sample, so at a quality
  level with MSAA the view showed no terrain and a small copy of the scene in its corner.
- Spot and point lights light their whole cone again. Their shadow pass clamped casters onto its
  near plane as the sun's does, so a lamp's own housing shadowed what it lit: a dark square under
  each post lamp, and a lantern lighting only a small patch.
- Playing a game whose characters animate through a blend tree no longer crashes about ten seconds
  after its assets load. Unused resources were released even while an animation graph still used
  its clips.
- Editor: opening a project with code no longer adds a failing `engine.d` script. The Luau
  declarations the editor writes into `Code/` for an outside editor were taken for a script.
- Editor: dragging entities in the scene hierarchy moves them again: onto a row puts them under it,
  at a row's edge before or after it, onto the scene's row makes them roots.
- A masked material's shadow, and its pick in the editor, cut out at the material's own Alpha
  Cutoff (and its base colour's alpha), as the material itself draws. They had cut at 0.5 whatever
  the material said, so leaves with a lower cutoff cast thinner shadows than they drew.
- Distant trees keep their leaves. A leaf card that maps a whole texture sampled its 1x1 and 2x2
  mipmaps a few pixels across, where one alpha decides the whole card, and every card failed the
  cutoff at once, leaving bare branches past about 60 m. An alpha-tested texture's mipmaps now stop
  at 4x4, the smallest level that still holds its coverage. Textures recook on their own.
- Distant leaves and grass keep their color instead of fading toward pale. An alpha-tested
  texture's mipmaps averaged its clear background (often near white) into the leaves; they now
  average color weighted by alpha, and clear texels take the leaves' color, so edges no longer
  fringe with the background either. Textures recook on their own.
- Leaves, grass and other alpha-tested foliage no longer thin out and vanish with distance. A
  texture's mipmaps averaged each leaf with the gaps round it below the material's cutoff; a
  texture can now keep its cutoff's coverage in every mipmap (Preserve Alpha Coverage, with the
  cutoff as its reference), and a model import sets it for each alpha-tested material's base colour.
  A texture that materials use in different ways becomes one asset per use: a copy per cutoff it is
  tested at, and the alpha as authored for a material that blends with it. Reimport a model to have
  it for textures imported before.
- A body with a joint, edited in play (its size in the inspector, a script), keeps the joint; it
  had stayed on the old body and left the new one free.
- Editor: a game's mouse look in the Game tab keeps turning however far the mouse moves; it stopped
  once the hidden pointer drifted past the tab's edge.
- A textured model no longer stops all drawing after ten seconds of play (the Vulkan device lost):
  a material now holds the textures it draws with, which the resource collection had released
  under it.
- The code editor's Replace All replaces every match, not only the first 100,000, and many matches
  no longer make it sort its edits in quadratic time.
- A saved dock layout whose split share is not a positive number (NaN, negative) is refused and the
  default layout used, instead of laying its panels out as NaN.
- Type lookups are safe while another thread (a cook worker, a plugin loading) registers types.
- A storage image both read and written in one pass takes the layout (Vulkan) and state (DirectX 12)
  a write needs; a non-square texture array of six or more layers is no longer made cube-compatible.
- DirectX 12: a bindless sampler update on a bind group sharing its sampler table reaches the GPU
  (the group takes a table of its own), and a view whose descriptor heap had no room is skipped
  rather than copied from or bound.
- Vulkan: a failing semaphore creation, surface query, queue submit or command buffer begin and end
  is reported (once) and handled, instead of silently going on with a null handle or lost work.
- A light whose intensity, colour or position is not a number is left out of the frame instead of
  turning what it lights into NaN.
- Two scenes drawn at once (two editor pages, a page and its play) no longer share a mesh's material
  overrides or its motion history when their entities have the same handle.
- A navigation zone with a zero (or non-number) Cell Size or Cell Height is no longer baked into
  nonsense; the bake says what to fix, and the inspector keeps both above zero.
- glTF and FBX models without authored tangents get them generated, so their normal maps shade
  right; a model imported before keeps its old tangents until it is imported again.
- Windows: a server whose client left no longer stops reading the frame's other datagrams (the
  connection-reset error a send to the gone client brought back).
- The WebSocket client refuses an address whose host or path holds a line break, control character
  or space, rather than writing it into its upgrade request.
- `Tools.Cook` exits with failure when a source cannot be read, instead of 0.
- MCP: opening a project whose plugins add tools no longer changes the tool table under the running
  call (a possible crash).
- Two assets (or folders) in one folder can no longer differ only in case ("Rock" and "rock"), which
  Windows and macOS keep as one file.
- The editor no longer replaces a settings file it cannot read (its own or a project's) when it
  could not move the file aside; the log says so.
- An asset open in the generic property page shows a change made outside it (by an agent, say)
  when the page has no edits, and warns when it has.
- The move, rotate and scale gizmo, Delete and Duplicate act on every selected entity, not the first
  only; scaling a mirrored entity keeps it mirrored.
- Separate inspector actions of one kind (adding two components, two Active toggles) are separate
  undo steps; Undo took them all back at once.
- Prefab Apply and Revert can be undone, each as one step, and Apply marks the scene changed.
- Script, shader and GUI code pages no longer save over a source changed outside the editor: a
  clean page reloads it, and a page with edits says so and asks for a second Save before overwriting.
- DirectX 12: a scene with more than 2048 material bind groups, or more than 4096 texture views, no
  longer fails or crashes; a tearing (Immediate) swap chain survives a window resize; and barriers
  over "the rest of the mips" and buffer barriers use the right ranges and states.
- Rendering: the clustered light lists take a fraction of the GPU memory they did (about 13 MB a view
  at 1080p at most, from 50 MB, and far less for a scene of a few lights).
- Core: a long environment variable (a PATH, a compiler's INCLUDE) is read whole, not cut at 1023
  bytes; malformed UTF-8 (overlong forms, surrogates) reads as the replacement character.
- Files of 2 GiB and more read and write whole, on Linux and Windows.
- Export: a failed build's errors at the end of a long log are kept in what the editor shows
  (only the first 64 KiB of a tool's output was), and the shader cook gives up on a WebGPU tool that
  hangs instead of waiting for good.
- Code editor: pasting lines copied on Windows into several carets no longer leaves a stray carriage
  return at the end of each.
- Editor: "Add transition" in an animation graph's node menu starts the transition, rather than
  being cancelled by the click that chose it.
- Fonts: text whose size animates no longer builds a new font for every size it passes through,
  and a size that cannot be built is not rebuilt on every frame.
- SVG: an image with a width, a height and a `viewBox` is drawn at its size (it was scaled by its
  raw coordinates); `fill-rule` is honoured and defaults to nonzero as SVG says; an out-of-range
  number no longer turns a shape into nothing.
- Vector drawing: round and bevel stroke corners draw round and bevelled, with smooth edges, rather
  than as sharp mitres.
- GUI: a box sized in percent inside a container that sizes to its content now grows that container
  when something inside it grows, rather than leaving it at its old size.
- GUI: Chinese, Japanese and Korean text wraps between its characters, keeping closing punctuation
  off the start of a line, rather than running out of its box as one long word.
- Text settings and assets saved as XML keep a value made only of spaces (a separator, padding),
  which read back empty before.
- Exported games start faster: reading an asset from the game's pak no longer copies it whole into
  memory twice, startup reads only each asset's header, and finding an asset no longer walks the
  whole table.
- Content: two asset files with one identity (a file copied outside the editor) are reported by
  name, rather than one silently hiding the other.
- Cook: a source file saved again within a second of the last cook, at the same size, is cooked
  again rather than kept stale; a change to a cooked format recooks its assets. The first cook after
  updating cooks everything once.
- Resources: assets nothing uses any more are unloaded after about ten seconds, rather than kept
  for the whole run; a game that moves between levels no longer keeps every level's assets.
- Resources: an asset reloaded while it was still loading keeps the reloaded version, rather than
  the load in flight putting the old one back.
- Networking: a second game hosting on a port another already uses now fails to host, rather than
  sharing the port and taking some of the first one's players' traffic.
- HTTP: a server's interim answer (100 Continue, 103 Early Hints) is no longer taken as the response;
  the real one after it is read.
- HTTP: a request whose header, method or URL holds a line break is refused before anything is
  sent, so a game's data can no longer write headers of its own into a request.
- Networking: changing scenes in a networked game starts replication afresh, rather than keeping
  the last scene's entity ids and what each player had been sent.
- Networking: a player who joins late no longer sees scene objects that were destroyed before they
  joined.
- Plugins: a plugin part loaded from a shared library that was built for another engine version,
  compiler or configuration (a Debug part in a Release editor), or over a shared engine when the
  editor's is static, is refused with the reason, rather than loaded and run against types laid
  out otherwise or registered where the editor never sees it. A part built before parts carried a stamp
  is refused as built by an older engine; rebuild the project's plugins.
- Runs: events a game posted just before it stopped no longer reach the next play. A game's scenes
  are stopped and torn down while the engine's systems are still running when the player quits,
  and the app's `maxFixedStepsPerFrame` setting now applies to scenes (it was always 4).
- Web: keys and buttons held when the page loses focus or is hidden are let go, rather than staying
  held; a mouse button released outside the game's canvas is released in the game.
- Input: unplugging a gamepad no longer renumbers the others, so each player keeps their pad; a
  pad plugged in takes the free number.
- Editor: a file dialog's answer is handled on the editor's own thread, not the dialog's.
- Input: actions read the frame's own input, not the last frame's. `wasPressed` and `wasReleased`
  in `onFixedUpdate` see each press once, whether the frame runs two fixed steps or none; a key
  tapped inside one frame counts; and no action reads pressed before the first frame.
- Scene: moving one entity no longer recomputes every transform under its root; its parent and
  siblings stay as they were.
- Web: games draw in Safari and in every browser on iPhone and iPad. Their shaders wrote a very
  large number in full digits, which WebKit's WebGPU refused, so the screen stayed black while the
  game and its sound ran; the cook writes such numbers with an exponent.
- Rendering: the first frame a scene shows its particles draws them; it drew none and logged a
  full particle ring.
- Tools.Cook exits 1 when any cook fails; it exited with the failure count, which a shell reads
  modulo 256, so 256 failures read as success.
- Editor: a read-only code page no longer changes on Undo, Redo, Move lines or Duplicate lines;
  the curve editor no longer hangs on a flat curve at a large value; a value past a narrow integer
  field's range is clamped (300 into a u8 was 44); an export no longer packs scenes a failed
  export left behind; a drag between windows over a node the other window removes no longer
  crashes.
- Games: a screen handler that pops screens while the stack settles no longer reads freed
  screens.
- Rendering: a frame that draws more than eight views (cameras, render textures, editor
  previews) draws each with its own inputs. The ninth view shared the first's tone map, FXAA,
  sky and debug slots, its TAA, SSR, SSGI and exposure history, and its clustered lights, so one
  view could show another's image or ghost with its history.
- Rendering: a reflection probe captured in a scene with few meshes bakes them on every face;
  past the first face they drew nothing. A material with an unset cube texture slot gets a white
  cube instead of a flat texture its layout refuses.
- Rendering: a camera whose target is not a render texture (an imported image, a depth texture)
  is skipped with a warning instead of failing the frame. A camera with a near plane of 0, a far
  plane below its near one or a field of view of 0, and a spot light whose inner cone is wider
  than its outer one, draw clamped to sensible values instead of breaking the view.
- Rendering: a tall object reaching toward the sun past a shadow cascade casts its shadow
  instead of losing it. Moving the sun no longer rebakes the lighting of an HDR, cubemap or
  coloured sky, and a slowly moving sun rebakes a procedural sky every half degree, not every
  frame. On Vulkan, a texture updated after first use keeps its new contents.
- Editor: editing an engine shader include rebuilds the project's own shaders that include it.
- Rendering: in a scene with more than 256 lights, the lights near the camera and the brightest
  are the ones drawn; before, the ones extracted last were dropped wherever they were.
- Android: a game that opens fullscreen no longer crashes at startup when the phone recreates its
  window surface. A lost graphics device or a failing swapchain is now logged instead of the
  picture silently stopping.
- Rendering: in a split screen, ambient occlusion and TAA work on each side as they do on a
  full screen; one side's occlusion was misplaced and a moving camera smeared under TAA.
- Physics: characters are solid to the world. Rays, sweeps and overlaps find them, dynamic bodies
  collide with them and two characters no longer walk through each other. A ray or sweep that
  starts inside a body now passes out of it instead of hitting it at distance 0, and `rayCast` and
  `sphereCast` take an entity to pass over. A script that casts a ray at a character (a guard's
  line of sight to the player) now hits the character itself.
- Physics: a body falling out of a trigger raises `onTriggerExit`; a body that comes to rest on
  another keeps its contact instead of ending it as it falls asleep; a compound body touching
  with two of its parts begins one contact.
- Navigation: a navmesh of more than 256 tiles loads; it failed silently before.
- Navigation: an agent sent somewhere it cannot reach stops and reports it: `finished()` is true
  and the new `failed()` says why (it stood still forever before).
- Animation: a clip's events reach the entity's scripts as `onAnimationEvent(string name)`. A glTF
  clip with cubic-spline keys plays its curve as authored (its keys were read from the wrong place
  and its tangents dropped; reimport such a model to pick this up). An animation graph trigger set
  while the graph crossfades is no longer lost.
- Particles: a one-shot effect finishes (and `play()` starts it over); an emitter thinned by
  distance still spawns, at its thinned rate; a newly placed emitter's first particles no longer
  fly off at the distance it was moved.
- Audio: a looping sound that lost its voice to louder ones plays again once a voice is free; with
  every voice taken, a new 2D sound takes the oldest instead of the one just started.
- Physics: a world past its body or contact limits says so in the log. Vegetation regrown after a
  layer change is drawn (the old scatter could stay on screen).
- Physics: moving a simulated body's entity (from a script or the editor) moves the body; editing
  a body's shape, size or surface while the game runs rebuilds it; a box, sphere, capsule or plane
  collider, and a terrain, take their entity's scale (they collided at their unscaled size). A
  terrain hole's drawn rim now has collision, so the player no longer falls through ground drawn
  around a hole.
- Web: a game with a render size of its own (Sky Hopper, PaperKid) takes taps on phones and
  tablets. Its buttons answered a mouse but not a finger, since the browser shell, unlike the
  native ones, did not give the finger to the mouse; a quick tap or click within one frame also
  counts now.

## 0.1.0-beta.4 - 2026-11-14

### Added

- Scripting: the `script_declarations` MCP tool writes the bound script API as the declarations file an
  external editor reads (`as.predefined` for AngelScript, `engine.d.luau` for luau-lsp), so VS Code
  and the like complete and check a project's scripts.
- Editor: a right click in a script, shader or GUI page's code opens a menu of its edit
  commands (Undo, Redo, Cut, Copy, Paste, Select all, Toggle comment), each with its keys; a
  script page adds Toggle breakpoint for the line. The click moves the caret unless it lands in
  the selection.
- Rendering: quality levels. A Render Quality asset is one level a game offers: its label, the
  scene pass's MSAA count and antialiasing, a tier (Off to High) for shadows, AO, SSR, SSGI and
  bloom, a cap on the shadow reach and the environment's resolution. The project lists its levels
  and the one it starts at, and an export preset picks its own, so a phone's export can ask less
  than a desktop's. The player starts at its preset's level and play-in-editor at the project's; an
  Off tier turns its effect off whatever a scene asks, and no tier turns one on. High is each
  effect's full cost, as before the levels; Medium and Low cost less: fewer AO samples, SSR steps,
  SSGI rays and bloom levels, smaller shadow maps, and at Low a smaller environment.
- Editor: quality levels. A Render Quality asset's page draws its preview at the level as it is
  edited. The Game tab has a quality dropdown (the preset's level, or any of the project's), a
  scene viewport's Shading chip a Quality Level menu, and the Export dialog a Quality level row
  for the preset's own level. MCP: `pie_quality` reads and sets a Game tab's level.
- Scripting: the `RenderQuality` facade, an options menu's graphics setting. `levels()` lists the
  project's quality levels by label, `current()` reads the one the game plays at, and `set(label)`
  switches at once. The player keeps the choice in the user's settings and starts the next run at
  it; in the Game tab it picks the level in the quality dropdown.
- MCP: `asset_rename` renames an asset within its group as the Assets browser does, keeping its
  guid; the default scene's path follows.
- Player: `--quality <label>` starts a run at one of the game's quality levels, ahead of the saved
  choice, without keeping it.
- Samples: each sample game offers Low, Medium and High quality levels; High is how it drew
  before the levels. Their Steam Deck and Web exports start at Medium, and Sky Hopper's and
  PaperKid's settings choose the graphics level.

### Changed

- Scripting: the plain types (Float2, Float3, Float4, Color, Quaternion, Transform, Guid, AABB, Plane,
  Rectangle, Entity, the scene's facades such as `scene.physics`, hit results) are values in scripts,
  as a C# struct is. In AngelScript they are declared without `@` (`Entity self;`, `Color tint`),
  an entity that names none answers `isValid()` false instead of being null, a property read is a
  copy (`light.color.r = 0.5` is refused; copy, change and write back), and a value's own fields
  are members (`p.x += 1`). Luau reads a plain property as a copy too. Math in scripts allocates
  nothing (five allocations an operation before in AngelScript). A script still writing `Color@`
  is refused with a message saying so; the sample games are migrated. Components are unchanged:
  `LightComponent.of(e)` is the light itself.
- Editor: its windows present with two swapchain images, as a game does, a frame less between
  input and the screen; they had three.
- Rendering: the MSAA count and the antialiasing are the quality level's. The project's MSAA
  setting and a scene's or post profile's antialiasing mode are gone; a project saved before opens
  with one level, Default, at its MSAA count. The antialiasing is not carried over: an older scene
  or profile that ran TAA or FXAA says so in the log when it loads, and its level's `antialiasing`
  takes it. A scene's post settings keep how TAA and FXAA look.
- Building: Clang builds on Linux link with LLD, which they now require (see
  Documentation/BUILDING.md), and Clang's module interfaces are reduced
  (`-fmodules-reduced-bmi`). A clean Debug build of the engine and editor compiles in about a third
  of the time, and links about five times as fast.

### Fixed

- Scripting (AngelScript): a project cooked by an older engine recooks its scripts after an update
  that changes how the engine binds its types; it loaded the old bytecode and the scripts failed
  ("The bytecode is invalid").
- Scripting (AngelScript): a handler a behaviour inherits from a base class in an included file is
  called; only handlers written in the class's own file were.
- Scripting (AngelScript): a script that allocates past the heap budget (`ScriptBudget::heapBytes`)
  fails its call with "Out of memory", as a Luau script does; it took the machine's memory. For
  AngelScript the cap is one for the whole process.
- Editor: in a script page, Return, Backspace, Delete, the arrow keys and the code editor's other
  keys work; the page took typed text and Tab and nothing else.
- Scripting: the garbage collectors no longer run a full collection every frame; each frame does a
  step of at most half a millisecond (`ScriptBudget::collectSeconds`), and a full collection waits
  for a scene to stop or unload. A frame with garbage to free took the whole collection's time.
- Scripting (AngelScript): reloading a behaviour frees the replaced version's compiled code once no
  instance, coroutine or delegate of it is left; every version stayed loaded until the run stopped.
- Scripting (AngelScript): `#include` works as one path rule everywhere: it resolves against the
  including file, inside the project's sources; editing an included file recooks the scripts that
  include it; an error or a breakpoint in one names that file; and a class compiled from source
  (the editor's run) includes them as the cooked one does. The cook read includes relative to the
  process and never declared them, and a class compiled from source failed on its `#include`.
- Scripting: a behaviour that fails to compile no longer stops every behaviour loaded after it, and
  each behaviour loads once instead of again for every behaviour after it.
- Scripting: changing an engine method's parameter or return type, or an enumeration's values,
  recooks the scripts; their stale bytecode failed to load.
- Editor: on an asset page without a page of its own, undoing back to the last save leaves it
  saved, and Discard Changes works; the page stayed unsaved and Discard failed.
- Editor: a breakpoint inside an AngelScript coroutine hits; it was passed over.
- Scripting (AngelScript): a call needing more than 16 arguments is refused with an error; it was
  made with the arguments past 16 dropped.
- Scripting: an AngelScript coroutine that fails is reported, and a cancelled one no longer
  reports a budget stop; a Luau `waitUntil` predicate that fails is reported.
- Scripting: a runtime error's report includes the script call stack.
- Scripting (AngelScript): compiler warnings are shown, as warnings, in the script page's
  problems, the log and `script_validate`; they were dropped.
- Scripting: a container call on an object that is gone raises an error; AngelScript could crash
  and Luau returned nil.
- Scripting: a native call that fails raises an error naming the method; AngelScript went on with
  a default value.
- Scripting (Luau): 8 and 16-bit integer properties, parameters and returns (a collider's
  collision group) cross between script and engine; they did not.
- Content: an asset's files are its own exactly. Deleting, renaming, moving or cloning `Rock`
  took the files of a `Rock.2` beside it (the name the editor gives a second `Rock`), and an export
  that pruned or stripped `Rock` dropped or packed `Rock.2`'s as well. A data stream's name may no
  longer contain a dot.
- Files: every save replaces its file whole or not at all. Assets, scenes, settings, sources and
  exports were written over in place, so a crash, a power loss or a full disk mid-save could leave
  a file cut short; each write now goes to a temporary beside it, flushed to the disk, then renamed
  over. The editor's MCP token file is readable by its user alone (it was readable by every account
  on the machine).
- Files: an XML file that is not well-formed, or could not be read whole, fails to load and says
  why. It was read as empty, so whatever loaded it got its defaults and could save them over it.
- Files: a game's save, the editor's settings, a project's export presets and the model viewer's
  library that do not read are set aside as `<file>.unreadable` before anything is written, and the
  log says where. They were replaced by an empty store or the defaults, which the next save wrote
  over the file.
- Editor: names and paths read from files stay where they belong. Removing an export template
  deletes the folder whose `template.xml` names it, never a path built from that id, and a template
  whose id is a path is not imported. A script, GUI document or shader made with the name of one in
  another group takes its own source file instead of writing over the first one's, and
  `asset_create` refuses a name the New dialog refuses. A glTF's sidecar whose uri is absolute or
  leaves the model's folder is not copied.
- Editor: Discard Changes goes back to the page's last save. It undid every step since the page
  opened, past a save, and marked the page saved; during Simulate it froze the editor. It stops
  Simulate first now, and a page whose history no longer reaches the save reads its file again.
  Undoing back to the save marks the page saved.
- Editor: Save during Simulate writes the scene as it was when Simulate started. It wrote what the
  run had done to it.
- Editor: terrain and vegetation brush strokes are saved with the page they were made on, by
  Save, Save All and the save when closing or exiting; only Save wrote them, and wrote every
  page's. Discard, or closing the page without saving, drops them and shows the terrain as last
  saved. A sculpt after a hole cut no longer loses the holes on save.
- Editor: Export stops, and says so, when the cook before it failed an asset or could not read
  one; it exported without them. It also waits for a cook asked for during the first one.
  Exports from MCP and the command line stop as well on an asset the game uses whose source does
  not read. MCP: `asset_cook` reports `unreadable` apart from `unbuildable` (types with no
  builder, as scenes and prefabs).
- Editor: a navigation bake that finds no geometry, or no walkable surface, leaves the zone its
  last navmesh and says so. It wrote an empty one over it.
- Scripting: an event handler may subscribe and unsubscribe, itself included, and a scene may
  stop from inside one. Unsubscribing freed the handler while it ran and skipped the next one, and
  subscribing could move the handlers under the one running.
- Scripting: destroying an entity or a scene from the fixed step, an event handler, a network
  message or a destroy hook waits until that step or handler is done, as it did inside an update;
  it was done at once, under the code still walking the scene, and could crash the game. The
  entity stays valid until then.
- Scripting: `run.loadScene` loads the scene before it returns, and the scene becomes the level at
  the next frame's start, as `run.loadSceneAsync`'s does; the level it replaces is destroyed then.
  Called from the fixed step or an event handler, it destroyed the scene the script was running in.
- Networking: `Net.disconnect`, `Net.host` or `Net.join` from a `Net.on` handler no longer crashes
  the game. The handler freed the connection that was delivering its message; it is now closed at
  once and freed after the message delivery returns, and no further message from it is delivered.
- Editor and games: a floating window closed by a click inside it (its close button, a docked
  panel's) closes once the click has been handled, in the same frame; it was freed while the click
  was still being delivered to it.
- Scripting: an entity, a scene, a component or a scene's settings kept in a script past its scene
  (a Game class member across a level load) reads as gone, and its calls do nothing; they reached
  the freed scene.
- Scripting: an `onDestroy` that moves entities between parents, or adds or removes components,
  no longer corrupts the scene or crashes it.
- Scripting (Luau): a coroutine that starts coroutines, or whose owner is destroyed while it runs,
  no longer crashes the game; a cancelled coroutine never runs again.
- GUI: a node can no longer be added under itself or one of its descendants, and `popup` refuses
  content that holds its anchor; either made the tree a loop and froze the game.
- GUI: a menu or list box row a script destroys leaves the menu or list; it stayed listed, freed,
  and the next hover, key or redraw reached it. A list's selection follows its row.
- GUI: a field that moves the focus elsewhere when it loses it (a validation on blur) no longer
  leaves the container it was moving into styled as holding the focus.
- Editor: a Play whose default scene does not load undoes its start as Stop does; the debugger,
  breakpoint sync and hover values stayed wired to the Game tab, and reached it after it closed.
- Editor: the inspector reads and edits the selected entity's components where they are now. A
  component added to or removed from another entity could move them, and the inspector showed,
  or wrote, what was at their old place.
- Animation: a skinned mesh whose animator is removed, or no longer names it, draws in its bind
  pose; it drew from the animator's freed matrices. `MeshComponent` no longer carries bone
  matrices: drawing asks the system that poses the mesh for them.
- Rendering: an instanced mesh set restored by an undo or a reload draws its restored instances;
  it drew the ones it held before, and read past them when it had fewer.
- Physics: a kinematic body over a mesh, plane or heightfield shape, simulated as static (as the
  log says), is no longer moved as a kinematic one, which crashed the game when its entity moved.
- Scripting: `Component.removeFrom` during a frame takes the component away at once for every
  lookup (`of`, `removeFrom` again) and frees it, its body or voice with it, at the end of that
  step, so the systems walking those components never see it move. `addTo` before then gives it
  back as it was.
- Core: arrays, strings and maps accept their own elements as arguments (`a.PushBack(a[0])`,
  `s.Append(s)`, `m.InsertOrAssign(k, m[j])`, an insert of an element before itself), and
  `head = Move(head->next)` keeps the next node; each read freed memory when it grew or released.
- Core: a frame of infinite or enormous length (a clock gone wrong, a long debugger pause) runs at
  most the fixed step's cap and goes on; the fixed-step loop never ended.
- Rendering: meshes that share a mesh and their first material but differ in another slot's draw
  each with their own; drawn as one batch, they all took the first one's.
- Rendering: an animated and a still copy of one mesh, side by side, each draw as they are; batched
  together, the still ones were drawn with the animated one's skinning, or the animated ones
  without it.
- Rendering: a double-sided material (foliage cards, a sail, a flag) casts its shadow from both
  sides, and a material that culls front faces casts from its back; shadows always came from the
  front faces.
- Editor: a script page opens at once and checks an edit without a pause; each check made and
  registered a new script engine, about half a second, before compiling for a few milliseconds.
- Scripting (Luau): assigning a value of the wrong type to an engine property says what the
  property takes and what it was given (`property 'facing' takes Facing, not string`); it said
  the property was read-only.
- GUI: a grid item placed on a row line past the grid's rows widens the rows instead of hanging
  the layout (in a column flow) or writing past the grid's cells, and a grid line or span above
  1000 is taken as 1000 instead of allocating that many tracks.
- GUI: a style sheet with `@media` nested more than 16 deep skips the deeper blocks with a warning
  instead of overflowing the stack, and a stray `}` is skipped with a warning; the rules after it
  were dropped.
- GUI: a selector whose `:not()`, `:is()` or `:where()` nest more than 32 deep matches nothing
  instead of overflowing the stack, and an `:nth-child()` number too large for 32 bits is invalid
  instead of wrapping to a small one.
- GUI: a declaration whose `var()` references expand past 64 KB is left out, as a cycle is;
  variables that each name the one before twice expanded a short sheet to megabytes.
- GUI: an event handler that removes its own node (the last reference to it) no longer leaves
  the dispatch reading freed memory: wheel, pointer move and press keep their nodes alive to the
  end, and a node's own listeners keep it alive while they run.
- GUI: a widget made at the address of a destroyed one styled outside any GUI starts with its own
  style; it took the old widget's cached style and transitioned from it.
- VG: drawing past the 128 layers a batch holds logs a warning, once; those layers drew as plain
  opacity, losing their blend, blur and filters, without a word.
- Rendering (Vulkan): a frame is presented only after it is drawn. The swapchain's wait and signal
  went to whichever submit came first after the acquire, and a profiler sync point or an offscreen
  pass could take them. `Queue::SubmitFrame` names the swapchain the frame renders; code that
  submits its own frames (the RHI samples) calls it in place of the fenced `Submit`.
- Rendering: a window whose swapchain goes out of date without changing size (a surface lost, a
  display change) is made again instead of staying blank, and a failed rebuild keeps the old
  swapchain and is retried, where before the next frame read freed semaphores.
- XML: a document nested more than 512 elements deep is refused (`NestingTooDeep`) instead of
  overflowing the stack of whatever read it.
- Fonts: a truncated or damaged font file is refused instead of read past its end (a crafted one
  could crash the game or editor that loaded it).
- Models: a glTF file that fails validation (an accessor or buffer view past its buffer) fails
  to import instead of being read past its buffers' ends.
- SVG: a path with a number after `Z` is an error instead of hanging the load; a self-closing
  element (`<rect .../>`, `<g/>`) no longer swallows the elements after it as its children; groups
  nested more than 128 deep fail the load instead of overflowing the stack.
- Scripting (AngelScript): calls run under the same time budget, and recursion that never ends
  fails its call at 20000 nested calls. Global variable initializers run when the game loads
  the script, under the budget, and no longer during the cook: a faulting initializer fails the
  load, not the cook.
- Scripting (Luau): a call into script that runs longer than its budget (5 s by default) or
  allocates past it (512 MB) is stopped with an error that fails that call, not the game; a script
  loop that never ended used to hang it. `IScriptManager::SetBudget` sets both.
- Scripting (Luau): `newproxy` is gone, and a reflected method or property called on an object of
  another type (`local f = a.method; f(b)`) raises an error instead of running on the wrong object.
- HTTP: a redirect to another origin no longer carries the request's Authorization,
  Proxy-Authorization or Cookie headers.
- Networking: the WebSocket gateway closes a connection that has not upgraded within 10 s or an
  upgraded one silent for 30 s, closes a browser's connection when the game drops that player,
  and reports every client it loses.
- Networking: an HTTP, WebSocket or TLS connection whose peer stops reading is closed once 8 MB
  waits unsent, instead of the sender buffering without limit.
- Networking: a length in a packet is checked against what the packet holds before anything is
  allocated for it; a crafted replication record could make a client allocate 4 GB.
- Networking: an empty UDP datagram no longer stops the frame's reads, which let a stream of them
  hold back every real packet.
- Networking: a received message is held to `maxMessageBytes` as a sent one is; a peer's fragments
  past it are dropped instead of reassembled without limit.
- Networking: at most 1024 reliable messages are in flight to a peer, and a receiver buffers none
  further ahead; a peer that leaves more than `maxQueuedReliable` (16384) unacknowledged is
  disconnected.
- Networking: before the first round trip is measured, an unacknowledged message is resent after
  200 ms, then twice as long each time, instead of every 20 ms.
- Networking: a server makes a peer only for a client that answers its challenge, and holds at
  most `maxPeers` (64 by default); data packets carry the session token. The wire format changed:
  a game built before this cannot connect to one built after.
- Rendering and GUI: a fixed per-frame budget that runs out (a renderer's ring, the vector
  renderer's uniform slots) now logs a warning the first time instead of dropping draws silently.
- GUI and vector graphics: a complex shape (concave, or several contours) filled inside a clip
  path no longer paints outside the clip; and a draw list whose indices outgrow the frame's
  buffers draws from the next frame instead of never.
- Terrain: a frame with many terrains or chunks draws all of them from the next frame on; the
  ones past the renderer's first budget never drew.
- Rendering: sprites and particles no longer vanish in a busy frame: past the eighth run of
  transparent draws in a frame, or the eighth view, the rest drew nothing.
- Rendering: lights no longer go missing, or come from another scene, when a scene has many
  lights or several scenes are drawn at once (editor pages side by side, a page and its play).
- Rendering: the sky's diffuse light is right along world z: one of its nine terms was three
  times too strong, so a sky brighter to the front or back over- or under-lit surfaces facing
  those ways. Scenes lit by such a sky look a little different.
- Rendering: a Static spot or point light keeps its shadow while something moves near another
  Static light; the cached shadows of every other Static light were wiped whenever one of them
  redrew.
- Rendering: an animated character is culled where its pose puts it, not where its bind pose
  stands: a character walked or reaching away from its bind pose no longer vanishes at the edge of
  the view.
- Rendering: two scenes drawn at once (two editor pages, a page and its play) no longer share
  an instanced mesh's instances or a reflection probe's cube when their entities have the same
  handle.
- Rendering: a reflection probe added after sixteen others had ever existed (probes deleted and
  added in the editor, levels loaded one after another) now reflects; its slot was never handed
  back, so it was dropped.
- Rendering: the GPU copies of meshes that are gone (a level unloaded, an asset reimported) are
  freed and their space reused; every mesh ever drawn stayed in GPU memory until the renderer
  closed. A mesh rebuilt in place (`StaticMesh::ContentChanged`) uploads again.
- Rendering: a shader that fails to build is tried again when it is edited, not on every draw
  (each draw of a broken material rebuilt it, every frame), and pipelines a shader reload replaces
  are freed once the frames using them are done; they were kept until the renderer closed.

## 0.1.0-beta.3 - 2026-11-12

### Added

- Rendering: the player draws its frame turned for a display that presents turned (a phone held
  away from its natural orientation), so the display has nothing to turn (pre-rotation); its scene,
  its screens and a screenshot follow the turn, and the pointer is unchanged. A window asks for it
  (`RenderWindowDesc::preRotate`); the RHI samples and the editor do not.
- Editor: Preferences' templates folder has a Browse button, which picks the folder with the
  system's folder dialog.
- Export: `Tools.Export --content-only` stages the game's content, settings and shader pack with no
  player and no template, and `--platform <name>` exports a preset for another platform.
- Runtime: an app the platform takes out of view (a phone's home button, another app in front)
  stops updating, drawing and sounding, writes what each run's game saved, and lets go of its
  window's surface, which a phone takes away; it comes back where it was. Applications and
  subsystems hear it through `OnEnterBackground` and `OnEnterForeground`.
- Input: a Back key (a phone's back button, a keyboard's or a browser's Back) that a game can bind;
  in a menu it backs out as Escape does. A Back press nothing in the game handles (no action binds
  it, no menu or screen uses it) goes to the platform: a phone puts the app in the background.
- Rendering: the game keeps inside the window's safe area, what a phone's status bar, navigation
  bar and camera cutout leave of it: its frame, its screens and its pointer are fitted there.

### Changed

- Samples: Lamplight and Masquerade smooth their edges with FXAA in place of TAA.
- Native code: the Dear ImGui plugin draws as a screen overlay of the render subsystem, over the
  game's screens, in the shared overlay pass (blending encoded colours as the screens do), and
  turned with a pre-rotated window. An application with a render subsystem no longer calls
  `ImguiSubsystem::Render`; one without (a plain `IApplication`) still does.
- Native code: the SDL3 shell is `Shell.SDL3` (module `foundation.shell.sdl3`, target
  `Foundation::Shell.SDL3`); it was `Shell.Desktop`, but it is Android's shell too.
- GUI: a command every handler passes on (`Propagate`: not mine) is unhandled: `runCommand`
  returns false for it, and its key goes on as an unbound key does, where before any handler on
  the path took the key. A screen stack passes on a Back it pops nothing with.
- Projects: a new project starts with 4x MSAA (it was off), and the sample games have it on.
- Downloads: the editor's archive is named `Assiduous-Editor-<version>-<platform>` (it was
  `Editor-...`), so a download says what it is.
- Animation: the root motion mode that moves nothing and holds the travel for the game to apply
  is called `Manual` (it was `Script`), since game code reads it as well as a script; a script
  names it `RootMotionMode::Manual`. Saved scenes read unchanged.
- Editor: an export preset's extra files are the project's: Add Files picks from the project's own
  files (not what the editor, a cook or an export writes) and names each relative to the project, so
  the preset travels with it; From Disk takes a file of the project's through the system's dialog and
  refuses one outside it.

### Fixed

- Editor: play-in-editor draws the game at the project's scene-pass MSAA, as the player does; it
  drew at 1x.
- Rendering: a game with MSAA on keeps its scenes' post-processing in the player (auto exposure,
  AO, SSR and TAA, from the scene or its profile); the project's MSAA setting replaced them with the
  engine's defaults, so since the samples turned MSAA on the player drew them darker and plainer
  than the editor.
- Rendering: a scene's sky lighting (IBL) and its reflection probes bake once, not again in each of
  the scene's first 20 frames; on a phone those frames ran at about 4 fps, the first seconds of
  every game.
- Rendering: a Vulkan surface that offers RGBA formats and no BGRA ones (an Android phone's) gets an
  sRGB swapchain and its UNORM view; it got a UNORM one, which drew every game too dark.
- Rendering: the MSAA resolve and TAA retire a bind group they replace until the frames in flight
  that may use it have finished; they freed it at once, which Vulkan's validation reports as a
  descriptor set freed while in use (`vkFreeDescriptorSets`), at the start of a scene with MSAA.
- Networking: the reliable UDP transport resends a reliable message whose first packet was lost
  (that packet was acked by mistake), lets a client connect again from the same address (after a
  restart or a disconnect, its messages were dropped as duplicates), keeps sequenced messages in
  order (they were sent as plain unreliable ones), and finds a connection without searching all of
  them. The wire format changes: an older build does not talk to this one.
- Editor: the Export dialog shows the selected preset's settings again; since the property grid
  measured its rows, the column beside the presets had shrunk to nothing.
- Rendering (Vulkan): the screen UI waits for the scene's last pass before drawing over it, where on
  a phone's GPU it could drop out of a frame and flicker. A render target reused every frame waits
  for the frame before it to finish with it, where before the two could overlap, which on a phone's
  GPU can lose the device (the picture froze while the game ran on).
- Touch: the on-screen controls appear after the first tap however quick it is, where a tap that
  landed and lifted within one slow frame went unseen.
- Editor: a project opened before it was cooked (a downloaded sample) shows its scenes' and
  prefabs' thumbnails whole: they wait for the cook to make what they show, where before they were
  drawn with those meshes missing and kept so, even after the cook. A thumbnail is drawn again
  when a cook remakes what it shows. Opening such a project no longer logs a warning for each
  reference still waiting for the cook; the page says once how many it waits for.

## 0.1.0-beta.2 - 2026-11-10

### Added

- Scenes: a native component field naming a scene (a level's exit) is a `SceneRef`: the inspector
  picks a scene for it, an agent sets it by guid, and a pruned export keeps the scene it names.
  Naming a scene never loads it.

- Editor: a scene, prefab or asset changed, added or deleted in the project's `Content/` outside
  the editor (a git pull, a text editor, another tool) is picked up: an open page reloads, or warns
  when it has unsaved edits, and a page whose file was deleted stays open and writes it back when
  saved; before, the editor kept the old copy and a later save overwrote the change.

- Scripts: `scene.animation.playOneShot` plays a clip once over whatever an entity is animating
  (its clip or its graph), blending in and out, after which it carries on with its own animation;
  `stopOneShot` and `isPlayingOneShot`, and `onAnimationFinished(clip)` on the entity's behaviours
  when it ends. `clipLength(clip)` gives a clip's length, and `setClip(entity, clip, blendSeconds)`
  crossfades instead of snapping.

- Scripts: `Input.describe(action)` names the control an action takes on the device in hand
  ("Space", or "Pad South" once a pad is picked up), as a GUI prompt shows it, for a sentence that
  tells the player what to press.

- Scripts: `Component.addTo(entity)` and `Component.removeFrom(entity)` beside `Component.of`, on
  every component a script reaches, in AngelScript and Luau.

- Editor: a scene page's Simulate shows what its scripts put on screen over the page's viewport,
  as a Game tab shows its game's.

### Changed

- Scripts: what acts on a whole scene is a property of the scene: `scene.physics`,
  `scene.animation`, `scene.audio`, `scene.render`, `scene.particles`, `scene.splines`,
  `scene.scripts`, `scene.prefabs`, `scene.debugDraw`, `scene.environment` and
  `scene.postProcess`, in place of `ScenePhysics::of(scene)` and the rest, which are gone. A
  script written against `of` changes `ScenePhysics::of(scene)` to `scene.physics` (Luau
  `ScenePhysics.of(scene)` to `scene.physics`), and so on for each.
- Samples: Lamplight's, Snowline's and Sky Hopper's hints and controls lists name the control on
  the device in hand (and follow a rebinding) instead of an action's name or a fixed key and pad
  button.
- Editor: each scene page's Simulate runs its scripts apart from other pages', with their own
  script context and clock.
- Editor: a Simulate's sound is heard while its page has the focus, as a Game tab's is: starting
  it, or clicking into its viewport, gives it the focus.

### Fixed

- Prefabs: spawning a prefab no longer reads it from disk each time, and a prefab saved in the
  editor reaches the next spawn of a running game. A level that places a prefab many times reads
  it once, and places it as a spawn would.
- Export: a pruned export (a preset's `pruneToReachable`) keeps the assets a script property names:
  a behaviour's or a Level's asset value (a prefab it spawns, a clip it plays). Before, an asset
  named only there was left out and the exported game could not find it. The same for an asset
  named only by one placed prefab's override (a mesh swapped, a script property set on that
  placement).
- Player: a game run from its project folder spawns prefabs (a script's spawn, a replicated
  spawn) and loads scenes from a script (`run.loadScene`, `run.loadSceneAsync`); both read the
  cooked database, which holds no scene or prefab there, and found nothing.
- GUI: a tween of a property code set on a node (a script's `node.opacity = 0`, then
  `node.tween("opacity", "1", ...)`) moves it; it did nothing before, as the property was code's
  and the style the tween went through left it alone. A game's fade of a panel it made did not show.
- Scenes: entities added to one scene in two places (two branches, two people) no longer get the
  same id, which a merge would have put on two entities in one file: each scene's ids now come from
  a generator seeded from the system's entropy, as assets' already did.
- MCP: `scene_write` and `prefab_write` given a `name` already taken in its group refuse instead of
  writing over the asset that holds it (a GUI document's record once became a prefab's this way).
- Physics: a destroyed entity, or a removed rigid body, character or joint, no longer leaves its
  body in the physics world (an invisible collider) until the scene ends.
- Audio: a destroyed entity's sound, or a removed audio source's, stops at once instead of playing
  on.
- Editor: importing an asset no longer freezes the editor for seconds in a large project: each
  import read every asset in the project to check one file name.
- Scripts: assigning a struct-valued property, such as a light's colour, or a field of one
  (`light.color.r = 0.5`) now writes it. AngelScript lost both, Luau the field write.
- Editor: what a Simulate's scripts put on screen goes when it stops, and no longer shows over a
  later Play.
- Editor: context menus open at the pointer under a UI scale other than 100% (the asset browser,
  the hierarchy, the log, the pickers, the bus layout, the particle, animation graph and model
  viewer pages), and a tab's Move to opens below its tab.
- Editor: the UI scale preference shows its percentage while its slider is dragged.
- Editor: Add Component is disabled while a scene simulates, as the rest of the inspector is.
- Play: a game with no startup script keeps its save, in play in editor and in the player.

## 0.1.0-beta - 2026-11-07

The first public beta.
