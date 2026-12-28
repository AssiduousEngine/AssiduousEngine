# Distortion and refraction (bending the picture behind a surface)

> STATUS: APPROVED 2026-12-28 for part A (distortion, D0 to D4), sized L. Part B (refraction for
> glass and water, R0 to R3) is specified in full but left for now by the user's decision. Asked for by the user through a game session that leaves out
> effects it has no way to draw (shock waves laid on the ground, vortices, texture distortions).
> The user asked for something general, not shaped around one game. Every statement under "What
> exists" was read in code on 2026-12-27 in both engines (C++ master 6e3bd079c, C# master
> 0c308a46); nothing here was run. Decisions are language-neutral so each engine follows them one
> for one: C# first, then C++, then the port notes. Read CONVENTIONS.md first.

## Goal

A game bends the picture behind something it draws: heat haze, a shock wave, a vortex, a cloaking
shimmer (part A), and glass and water that refract and tint what is behind them (part B). It works
for sprites, particles and meshes, for a surface facing the camera and for one laid in the world.
A game sets it from a component field or a material, so it is reflected for the editor and the
MCP tools. It costs nothing when no such surface is on screen.

## What exists

- **Nothing reads the scene's colour.** No pass, material or shader function gives a drawn
  surface the colour already drawn behind it. The model importers say so for glass: "the engine
  does not refract", so a transmissive glTF surface draws blended, as see-through as it transmits
  (C++ `Code/Pipeline/ModelImporter/MeshConvert.cppm`, C# `Diligent.ModelImporter/ModelMaterialBuild.cs`).
- **The frame, per view** (C++ `Code/Foundation/Render/PipelineImpl.cpp`, around line 2570; C#
  `Diligent.Render/RenderFrame.View.cs`, `DeclareView`). On the high dynamic range path the order
  is: depth prepass; forward (opaque) and sky into the HDR image; the MSAA resolve; decals; screen
  space GI; reflections; ambient occlusion applied; **temporal antialiasing**; then the
  **transparent pass** (`ForwardPass::DeclareTransparent`) draws blended things into the resolved
  image, colour only, the depth read only, back to front, with the unjittered projection; then
  bloom, eye adaptation and the **tone map**; then the **world UI pass**
  (`DeclarePostTonemapUI`); then FXAA. Without the tone map, the forward, the sky, the
  transparent pass and the world UI pass all write the final target directly.
- **Render categories** carry a sort and a pass affinity (`PassAffinity`: Opaque, Blended,
  PostTonemap, None). Categories are registered at start up, so a new one needs no edit to the
  built-in list (C++ `RenderData.cppm`, C# `CategoryRegistry.cs`).
- **A pass that costs nothing when empty already exists:** `DeclarePostTonemapUI` walks the
  view's draw list and declares no pass when no item has the PostTonemap affinity.
- **Renderers resolve draws for a pass** (`Renderer::Resolve`) and cache pipelines per colour
  format and blend (the sprite renderer's `EnsurePipeline(colorFormat, additive)`), so one renderer
  can draw the same items into a second target of another format.
- **Sprites:** `SpriteComponent` has texture or atlas frame, size, pivot, uvRect, tint,
  orientation (CameraFacing, CameraFacingY, WorldAligned in the XY plane, EntityOriented), roll,
  an `additive` bool, postTonemap and visible. The sprite renderer draws only the Transparent
  category (or WorldUI after the tone map).
- **Particles** (plugin): `ParticleBlendMode` is Alpha, Additive, Premultiplied, Multiply;
  `ParticleRenderMode` is Billboard, StretchedBillboard, HorizontalBillboard, VerticalBillboard,
  Mesh, Trail, Light. HorizontalBillboard lies flat on the ground, which is what a shock wave on
  the ground wants.
- **Materials:** `BlendMode` presets are Opaque, Masked, AlphaBlend, Additive, Multiply,
  PremultipliedAlpha. Custom surface shaders write a `SurfaceOutput` (albedo, alpha, normal,
  metallic, roughness, occlusion, emissive) in `Surface()`; the engine wraps it in a pass
  template per program (forward, depth, pick), from `Data/Engine/Shaders/surface/`.
- **Pixel tests** exist for real backends (C# `Diligent.Render.Backend.Tests`, for example
  `OrthographicProbeTests`, `ColorProbeTests`), which draw a small scene and read pixels back.

## Part A: distortion

### The design: an offset layer, applied once

Distortion surfaces do not each read the scene. Each writes **how far to move the picture**, a
two component screen offset, into a view sized **offset image** (format RGBA16Float, cleared to
zero). The offsets in red and green blend additively; alpha holds the surface's own depth, kept
by a Max blend, so each pixel keeps the nearest distorting surface's depth (reverse Z); blue is
unused. One full screen **apply pass** then reads the lit image at each pixel's
position plus its offset, and writes the result as the new lit image.

Why this and not each surface reading a copy of the scene:

- Overlapping distortions add, in any order, so they need no sort against each other.
- One copy and one full screen pass per view, however many surfaces there are.
- Sprites, particles and meshes all draw into it the same way: a draw that writes its offset
  and its own depth.
- It is what Unreal does (a distortion accumulation pass, then an apply pass), and it covers
  every effect the request lists except tinted glass and water, which are part B.

**Where it runs.** After the transparent pass and before bloom and the tone map: the image it
bends then holds the opaque scene, the sky and the blended things, so smoke behind a heat haze
bends with the wall behind it, and the bend is still in high dynamic range, so bloom and the tone
map see the bent picture. The path without a tone map is the fallback for a tone map that
failed to start (the engine always makes one), and it draws no distortion: there the transparent
pass writes the final target itself, which the apply would have to read and write at once.

**Zero cost when unused.** A new category, `Distortion`, with a new affinity,
`PassAffinity::Distortion`, sorted back to front like Transparent. As `DeclarePostTonemapUI`
does, the view's frame declares the offset pass, the offset image and the apply pass only when an
item in its draw list has that affinity. No distortion on screen, no passes, no image, no copy.

**Depth.** The offset pass tests the scene depth (read only, no write), so a distortion behind a
wall writes nothing. The apply pass guards against **foreground leaking**: when the offset sample
lands on a point in front of the distorting surface, it uses the pixel's own colour instead.
Without that, a pillar in front of a heat haze would smear into it. The surface's depth is the
offset image's alpha where the sample lands, or, where no distortion covers that point, at the
pixel itself. The test is against the surface, not against what the pixel shows: a ring lying on
a floor that slopes toward the camera pushes the picture onto floor nearer than the pixel's own
but still behind the ring, which a test against the pixel would refuse, flattening the ring. A
half float keeps the depth to about one part in two thousand, so the scene must be nearer than
the surface by more than that to count as in front. The apply reads the resolved depth, which the
frame already has after the MSAA resolve.

**Known limit.** Blended things are not in the depth, so a transparent sprite IN FRONT of a
distortion is bent too. Unreal accepts the same limit. A game that needs a blended thing to stay
sharp in front of a distortion draws it after the tone map (postTonemap) or makes it Masked.

**Units.** A surface writes its offset as a direction in its own plane times a **strength in world
units at the surface** (how far the picture behind appears to move, measured on the surface). The
shader turns that into screen units with the projection and the surface's view depth, so a shock
wave far away moves the picture less on screen than one close up, and an orthographic view gets
the same bend at every depth. The direction is turned from the surface's tangent plane into screen
space, so a wave laid on the ground bends with the ground's perspective.

### Where the offset comes from

A shared value type, `Distortion` (Foundation Materials, which sprites, particles and the mesh
material path all reach), which the sprite and particle render data carry and the renderers write into their instance records. The
components carry the same settings as plain fields (`distortionShape`, `distortionStrength` and
so on), so the inspector shows them as it shows any other field:

| Field | Meaning |
|---|---|
| `shape` | `Texture`, `Ring` or `Swirl` |
| `strength` | World units at the surface (above). A game animates it per frame. Negative pulls inward. |
| `scroll` | UV per second the texture slides by (Texture only), so a flow map flows |
| `radius` | Ring: the ring's centre line, 0 to 1 of the quad's half size; a game grows it per frame |
| `width` | Ring: the ring's width, same units |

- **Texture:** the sprite's own texture (or atlas frame, or the particle's texture) is read as an
  offset map: red and green, 0.5 centred, are the direction; alpha masks it. A normal map's red
  and green read the same way, so a normal map works as one. The texture is sampled linearly
  (the texture's own sampler).
- **Ring:** the offset points away from the quad's centre, with a smooth peak at `radius` falling
  to nothing `width` either side. A shock wave grows `radius` and fades `strength`.
- **Swirl:** the offset is tangential, counter clockwise as seen from the front, strongest halfway
  out and falling to nothing at the centre and the edge. A vortex; a negative strength turns it
  the other way.
- **Scroll** is turned into how far the map has slid on the CPU, from the frame's time, and kept
  within one repeat, so its precision does not wear away as the time grows.
- In every shape the sprite's tint alpha and the texture's alpha scale the result, so an atlas
  frame can mask a ring and a fade by alpha works as it does for colour.

### How a game sets it

- **Sprite:** `SpriteComponent::additive` becomes `blend`, an enum `SpriteBlend` { Alpha,
  Additive, Distortion }, and the component gains the distortion fields above. With `blend`
  Distortion, the sprite draws into the offset layer and not into the colour. Every orientation
  works (a camera facing haze, a WorldAligned or EntityOriented wave on the ground), and roll turns
  it. The sprite's data version bumps; an older record's `additive` reads into `blend`. (A sprite
  is one of the three, and a second bool would allow the meaningless pair of both on.)
- **Particles:** `ParticleBlendMode` gains `Distortion`, and the system gains the distortion
  fields. Its strength is multiplied by the particle's alpha over its life, so the existing
  colour over life curve fades it, and by the soft fade against the scene behind (the distortion
  pass hands the scene depth to its renderers as the transparent pass does). Billboard, the
  stretched and horizontal billboards and Light's billboards draw it; Mesh does not (a mesh
  particle uses part A's material path instead). A trail reads its texture as an offset map
  whatever the shape, since a ribbon has no centre for a ring or a swirl; its frame on the screen
  comes from the derivatives of its texture coordinate, and its settings ride a second vertex
  stream read once by its single instance.
- **Meshes:** `BlendMode` gains `Distortion`, and surface shaders gain a third model,
  `// surface: distortion`. Its Surface() writes `SurfaceOutput.distortion` (a new float2, world
  units along the tangent and bitangent, zero by default), times the material's
  `DistortionStrength` property when it declares one and the surface's alpha. Its forward program
  is its own template, which writes the offset only; no lighting runs. It cooks without the
  G-buffer, cut-out and fade variants, since it draws in the distortion pass alone. The cooked
  shader records that it is a distortion surface, and a material is refused when it loads if its
  blend and its shader disagree (a Distortion material on another shader, or another blend on a
  distortion surface), the error naming both. A cloaking shimmer is a mesh with this material
  over the character.
- **Scripts** reach all of it through the reflected fields, as they do every component field.
- **The MCP tools** reach it through `component_set` and the material tools, since the fields are
  reflected; no new tool. The guide's material and sprite notes gain a paragraph.

### Phases

Each phase lands green, in C# first, then C++, then the port notes.

- **D0: the layer.** The Distortion category and affinity; the offset image, the offset pass and
  the apply pass, declared only when an item has the affinity, on both the tone mapped path and
  the path without it; the foreground guard; a debug view showing the offset image. Tests: no
  passes declared without a distortion item (a graph test counting passes), a pixel probe that
  bends a checker behind a test draw by a known offset, and the foreground guard probes (a near
  quad in front stays sharp; a surface nearer than the pixel but behind the distortion still
  bends).
- **D1: sprites.** `SpriteBlend`, the `distortion` struct, the data version bump and its reader,
  the sprite renderer drawing Distortion sprites into the offset pass with the three shapes. Tests:
  extract puts a Distortion sprite in the Distortion category; an older record's `additive`
  reads into `blend`; pixel probes for Texture, Ring and Swirl (the swirl's centre above the probe,
  so a vertical flip fails it).
- **D2: particles.** The blend mode, the emitter field and the alpha over life fade, for the
  billboard and trail modes. Tests: extract, and probes of a horizontal billboard ring and of a
  ribbon's offset map over a ground plane.
- **D3: meshes.** The material blend, the distortion surface model and its forward template,
  `SurfaceOutput.distortion`, and the material check. Tests: the check and cook tests, the
  material refusal, a web export cooking a distortion surface to WGSL, and a probe with a custom
  shader.
- **D4: authoring and documents.** Editor labels and ranges (strength, radius, width,
  scroll), the McpGuide paragraph, the changelog lines, a sample: the Shader Gallery gains a
  distortion bay (heat haze over a vent, a growing ring on the floor, a swirl, a cloaked figure).
  The look is the user's to check.

## Part B: refraction for glass and water

Specified now; left for now by the user's decision (2026-12-28).

### The design: a scene colour copy a material reads

Glass and water need more than a bend: they tint what is behind them, blur it with their
roughness, and water darkens with the depth of water behind it. That needs the surface itself to
read the scene's colour behind it, so:

- **The copy.** Before the transparent pass, after temporal antialiasing, the view copies the lit
  image (opaque, sky, decals: everything behind a blended surface) into a **scene colour image**
  with a short mip chain (to a quarter size), the mips made by a box downsample.
- **Only when used.** A material that reads the scene colour is flagged at cook (the cook sees the
  call in its text); a view declares the copy only when its draw list holds such a material, as
  part A declares its passes.
- **The surface API** gains two functions in `surface.hlsli`, available to a blended material's
  forward program and to nothing else (the cook refuses them in an opaque material, which would
  read the image it is drawing):
  - `SceneColor(float2 screenUv, float blur)`: the colour behind, from the copy, `blur` 0 to 1
    choosing the mip, so a rough glass blurs.
  - `SceneDepth(float2 screenUv)`: the scene's linear depth there, so water knows how much water
    lies behind its surface.
  - `SurfaceInput.screenPos` already gives the pixel position to offset from.
- **Refraction** is the material's own: it offsets the uv by its normal (a cheap screen space
  refraction, the usual one), reads `SceneColor`, tints and mixes, and writes the result as its
  emissive with alpha one, or with `BlendMode::PremultipliedAlpha` so its own highlight adds on top.

### Built-in uses

- **Transmission from imports.** A glTF material with `KHR_materials_transmission` (and its `ior`
  and `volume` thickness when present) gets an engine Glass material that refracts by its normal,
  ior and thickness, tints by its colour and blurs by its roughness, instead of drawing as see
  through. The importers' "does not refract" fallbacks change in the same phase.
- **Water.** A water sample shader (not an engine component): refraction by a scrolling normal
  map, depth tint from `SceneDepth` minus the surface depth, and a fresnel mix with the sky. It
  lives as a custom shader in the Shader Gallery, which is what the gallery is for.

### Limits

- What the surface sees is the scene **before** the blended pass: one glass pane does not show
  another glass pane or a smoke sprite behind it. Engines that do this (Unity's opaque texture,
  Unreal's scene colour in translucency) share the limit; ordered copies per surface would cost a
  copy each.
- Screen space: what is off screen or behind something else cannot be refracted into view; at
  the edges the uv clamps.

### Phases

- **R0: the copy and the API.** The scene colour image and its mips, the cook flag and refusal,
  `SceneColor` and `SceneDepth`. Tests: no copy declared without a reading material; a probe that a
  material showing `SceneColor` unchanged reproduces the background; the cook refuses the call in
  an opaque material.
- **R1: the engine Glass material** and the importers' transmission mapping. Tests: importer
  tests for the mapping, a probe that a glass pane shifts and tints a checker behind it.
- **R2: water** in the Shader Gallery.
- **R3: documents:** McpGuide, the custom shader guide, the changelog.

## Decisions

1. 2026-12-28: the sprite's `additive` switch becomes a `blend` enum (Alpha, Additive,
   Distortion), with a reader for older records.
2. 2026-12-28: part B is left for now.
3. 2026-12-28: a distorting mesh's shader declares itself (`// surface: distortion`) instead
   of the cook compiling a variant per material; a material and shader that disagree are refused
   when the material loads.
