# Performance pass: findings

**Status: findings, not started (2026-12-16).** Kept for a later performance pass; nothing here is
decided, and the user chooses what is built and in what order. The numbers were measured on the C#
version of this renderer, which shares its design; the C++ locations were read, not measured.
Names given in the C# code's terms (`DrawEmitState`, `DepthLikeDraw`, `MeshDrawOffsets.BoneBase`)
need their counterparts found here.

## Requirements for the work

- This engine first, then the C# one.
- Every applicable path benefits: the extraction path (`ResolveInstanced`, `ResolveDepthInstanced`,
  which share instance offsets between the prepass and forward through `m_instShareCache`) as well
  as the mesh scene path, and both keep working.
- The renderer must run on WebGPU, so no bindless for now; a later bindless path falls back to
  bindings.
- Measure first: stress test modes for masked, multi-material and skinned meshes, and a switch
  forcing the extraction path.

## Measured on the RTX 2060 (2026-12-16)

`scripts/perf-scenes.sh` scenes, RelWithDebInfo, Vulkan, validation off unless said, 120 frames
each; three alternating rounds of the three builds (98439677f, e4198dd8e, aaea7ea97), each scene
started with the GPU at 66 C or below (a set run back to back reached 85 C and throttled, adding up
to 40 percent to its GPU times), the median of the three. Times in ms per frame; Recording is
Compose.Execute, every pass; the retained mesh scene unless "extract" (`--no-mesh-scene`).

| Scene | Build | Frame | GPU | Recording | forward | depth | shadow.resolve | Draws | Pipeline binds | Bind group binds |
|---|---|---|---|---|---|---|---|---|---|---|
| 2000 unique | baseline | 3.66 | 1.95 | 3.29 | 0.94 | 0.84 | 1.23 | 6472 | 6473 | 16931 |
| 2000 unique | bind skipping | 3.04 | 1.90 | 2.66 | 0.85 | 0.60 | 0.95 | 6472 | 38 | 8511 |
| 2000 unique | draw merging | 2.78 | 1.78 | 2.40 | 0.80 | 0.52 | 0.84 | 2025 | 38 | 4064 |
| 2000 unique, extract | baseline | 3.42 | 1.99 | 2.67 | 0.87 | 0.70 | 0.81 | 6472 | 6473 | 16931 |
| 2000 unique, extract | bind skipping | 2.99 | 1.93 | 2.21 | 0.86 | 0.50 | 0.56 | 6472 | 38 | 8511 |
| 2000 unique, extract | draw merging | 2.97 | 1.89 | 2.13 | 0.83 | 0.53 | 0.47 | 4024 | 38 | 6063 |
| 2000 unique, validation | baseline | 66.54 | 13.16 | 65.16 | 21.57 | 19.21 | 23.14 | 6472 | 6473 | 16931 |
| 2000 unique, validation | bind skipping | 31.81 | 7.07 | 30.46 | 11.44 | 7.88 | 9.75 | 6472 | 38 | 8511 |
| 2000 unique, validation | draw merging | 17.20 | 3.36 | 15.33 | 11.97 | 0.66 | 1.24 | 2025 | 38 | 4064 |
| 8000 unique | baseline | 14.15 | 4.46 | 13.02 | 4.58 | 3.39 | 4.79 | 25101 | 25102 | 66189 |
| 8000 unique | bind skipping | 12.33 | 3.86 | 11.22 | 4.36 | 2.59 | 3.95 | 25101 | 37 | 33139 |
| 8000 unique | draw merging | 11.14 | 3.58 | 10.06 | 4.16 | 2.17 | 3.44 | 8024 | 37 | 16062 |
| 8000 unique, extract | baseline | 14.09 | 4.39 | 11.12 | 4.24 | 3.06 | 3.36 | 25101 | 25102 | 66189 |
| 8000 unique, extract | bind skipping | 11.55 | 3.79 | 8.82 | 3.87 | 2.17 | 2.39 | 25101 | 37 | 33139 |
| 8000 unique, extract | draw merging | 11.21 | 3.59 | 8.47 | 3.91 | 2.17 | 2.02 | 16023 | 37 | 24061 |
| 8000 shared | baseline | 3.67 | 2.91 | 1.03 | 0.10 | 0.30 | 0.39 | 25 | 26 | 39 |
| 8000 shared | bind skipping | 3.65 | 2.94 | 1.02 | 0.10 | 0.28 | 0.39 | 25 | 22 | 34 |
| 8000 shared | draw merging | 3.67 | 2.92 | 1.09 | 0.09 | 0.33 | 0.44 | 25 | 22 | 34 |
| 2000 unique, masked | baseline | 3.64 | 1.91 | 3.27 | 0.82 | 0.23 | 1.95 | 4472 | 4473 | 15381 |
| 2000 unique, masked | bind skipping | 3.15 | 1.90 | 2.78 | 0.76 | 0.22 | 1.55 | 4472 | 41 | 8965 |
| 2000 unique, masked | draw merging | 3.45 | 1.92 | 3.08 | 0.79 | 0.24 | 1.78 | 4472 | 41 | 8965 |
| 2000 unique, masked, extract | baseline | 3.38 | 1.92 | 2.63 | 0.76 | 0.02 | 1.56 | 4472 | 4473 | 15381 |
| 2000 unique, masked, extract | bind skipping | 3.03 | 1.91 | 2.26 | 0.72 | 0.02 | 1.24 | 4472 | 41 | 8965 |
| 2000 unique, masked, extract | draw merging | 3.04 | 1.93 | 2.28 | 0.67 | 0.02 | 1.30 | 4472 | 41 | 8965 |
| 2000 unique, two materials | baseline | 4.33 | 2.04 | 3.94 | 1.33 | 0.94 | 1.36 | 8472 | 8473 | 24931 |
| 2000 unique, two materials | bind skipping | 3.64 | 1.96 | 3.28 | 1.19 | 0.73 | 1.10 | 8472 | 38 | 10518 |
| 2000 unique, two materials | draw merging | 3.33 | 1.89 | 2.98 | 1.11 | 0.62 | 0.98 | 4025 | 38 | 6071 |
| 2000 unique, two materials, extract | baseline | 4.17 | 2.05 | 3.35 | 1.29 | 0.81 | 0.94 | 8472 | 8473 | 24931 |
| 2000 unique, two materials, extract | bind skipping | 3.76 | 2.01 | 2.94 | 1.23 | 0.65 | 0.74 | 8472 | 38 | 10519 |
| 2000 unique, two materials, extract | draw merging | 3.43 | 1.98 | 2.66 | 1.14 | 0.62 | 0.60 | 6024 | 38 | 8070 |
| 200 skinned | baseline | 2.51 | 1.73 | 0.41 | 0.05 | 0.06 | 0.07 | 48 | 49 | 105 |
| 200 skinned | bind skipping | 2.53 | 1.73 | 0.43 | 0.05 | 0.06 | 0.07 | 48 | 27 | 65 |
| 200 skinned | draw merging | 2.54 | 1.76 | 0.42 | 0.05 | 0.06 | 0.07 | 48 | 27 | 65 |
| 200 skinned, extract | baseline | 2.55 | 1.76 | 0.33 | 0.04 | 0.02 | 0.03 | 48 | 49 | 105 |
| 200 skinned, extract | bind skipping | 2.49 | 1.74 | 0.34 | 0.05 | 0.02 | 0.03 | 48 | 32 | 72 |
| 200 skinned, extract | draw merging | 2.55 | 1.79 | 0.34 | 0.04 | 0.02 | 0.03 | 48 | 27 | 65 |

What it says:

- The unique scenes are CPU bound: recording is most of the frame, so cutting it shows without
  validation too. 8000 unique spheres: 14.15 to 11.14 ms a frame; 2000: 3.66 to 2.78. With
  validation 2000 go from 66.5 to 17.2.
- The shared and skinned scenes, whose draws were joined already, are unchanged.
- Merging draws cuts recording far less than it cuts draws (8000 unique: a third of the draws,
  11.2 to 10.1 ms). Grouping each pass's batches is what remains, the batch kinds' work (item 4).
- Merging costs a scene that has nothing to join: 2000 masked spheres, 2.78 to 3.08 ms of
  recording on the mesh scene path. Masked draws in the material table, and the batch kinds, are to
  win it back.

## Built on the performance-pass branch

- **7, the pack key,** bb585814a: the stage at bit 35; a test of every stage's every flag bit.
- **9, the box shader's early fill,** 0f874e4d2, with a pixel test on Vulkan and WebGPU.
  Measured on the 2060 (RelWithDebInfo), swapping the shader alone: PaperKid's title menu in the
  player, `gui.screen`, 0.154 to 0.109 ms, three alternating rounds within 0.002 ms. The editor's
  own UI idle on PaperKid, `gui.window`, 1.23 to 0.92 ms, the median of eight 5 s captures each
  (the editor's MCP profiler_capture) in alternating pairs; every capture with the early fill is
  under every one without (0.81 to 0.98, 1.05 to 1.64). The editor waits for the display, so the
  GPU runs at a low, moving clock: compare such captures in pairs. Two captures of an earlier run
  read 1.16 and 1.21 with the early fill, not explained.
- **8 and 11, the UI renderer's uploads and allocations,** an unchanged batch not uploaded again
  (a batch revision, a record per frame slot), vertices copied as they are, the layer order
  reused, the bind group kept over a pipeline switch and the scissor set only on a change. The
  editor idle on PaperKid (RelWithDebInfo, the 2060, four captures each): GUI.Prepare 0.120 to
  0.011 ms a frame, Editor.WindowRender 0.302 to 0.195; GUI.Encode barely moves without validation.
- **2, depth, shadow and pick draws merged across materials** (performance-pass-draws branch),
  InstancedDrawMerger, on the mesh scene path and on the extraction path's shadows and pick (its
  camera prepass stays apart: the forward reuses each run's offsets at a dynamic offset that has to
  stay aligned). 2000 unique spheres: draws 6472 to 2025 (mesh scene) and 4024 (extraction). Masked
  materials stay apart, each binding its own (open case 5).
- **3 in part, the material table read by the built-in forward shaders** (performance-pass-draws
  branch), their `MATERIAL_TABLE` variant: opaque and masked meshes of PBR, Phong and unlit
  materials whose constants differ but whose textures do not are one forward draw, on the mesh
  scene and extraction, skinned, with several materials a mesh, and with overrides of their own.
  The extraction path's camera prepass joins them too. The material's first row shares the fade's
  lane in the per-instance record (22 bits and 10), so the record stays 16 bytes; a submesh's draw
  has records of its own. Custom shaders too: a `properties` block
  expands to both forms, surface shaders use it through their templates (`Surface()` and
  `Vertex()`), and a low-level shader opts in with the flag and `LOAD_MATERIAL`. The surface PBR
  drawn from the table and from its own buffers is the same picture, to the channel value, on
  Vulkan and WebGPU (Integration.Shaders). An effect's values (the wind's) are the rows
  before its material's constants, so swaying materials join as well. A MultiMesh set's instances share
  their draw offsets with every other set, so its material's row is in its `InstanceSet` block, one
  block and bind group for each of its material slots; sets do not join, but those with the same
  textures bind one material group. The depth prepass and the shadows read the table too
  (`shadow_depth` and a surface's `.depth`): cut-outs, swaying materials and surfaces with a depth
  program of their own join there, the material's row and the built-in cut-out's threshold in the two
  lanes of the record those passes do not use (`GpuDepthTableDrawOffsets`). A swaying opaque
  material's depth draw binds no textures, so it joins whatever they are. The pick keeps each
  material's buffer: its record is full with the entity, and it runs only when the editor picks. So
  do a MultiMesh set's depth draws, which read the set's own instances and could not join. A
  transparent draw joins only the one sorted just before it, since instances of one draw keep their
  order; one that cannot join (a material with its own buffer, a MultiMesh set) first emits what is
  merged. 2000 blended spheres, unique materials, one run each: 2022 draws to 23, `transparent` 0.66 to
  0.49 ms of CPU and 0.48 to 0.27 ms of GPU, the frame 2.22 to 1.97 ms. The variant doubles the count of each forward
  stage that declares it in a cooked pack while both forms are used.
  Measured on the 2060 (RelWithDebInfo, mesh scene, the same binary with the variant taken out of
  the shaders' directives and put back, medians of three alternating rounds). Reading the table
  costs next to nothing: 8000 shared spheres, nothing to join, 1.46 to 1.50 ms of forward GPU time,
  inside the rounds' spread (1.34 to 1.50).

  | spheres | table | frame ms | forward CPU | forward GPU | draws |
  |---|---|---|---|---|---|
  | 2000 unique | off | 3.11 | 0.84 | 0.72 | 2025 |
  | 2000 unique | on | 2.80 | 0.65 | 0.60 | 26 |
  | 8000 unique | off | 11.62 | 3.89 | 2.16 | 8024 |
  | 8000 unique | on | 10.24 | 3.14 | 1.64 | 25 |

  Cut-outs in the shadows, 2000 unique masked spheres on the same machine, one run each: draws 2473
  to 25, bind group binds 4937 to 41, `shadow.resolve` 1.59 to 1.06 ms, the frame 3.08 to 2.65 ms.

  Screenshots with the table on and off are the same outside the frame rate's text (2000 unique
  spheres: plain, masked, and two materials a mesh on both paths). What remained of the forward's
  CPU time was resolving each batch, the batch kinds' work (item 4).
- **4, batch kinds, on the mesh scene path** (performance-pass-draws branch). Once a frame each batch
  gets two kinds, one for the forward and one for the depth prepass and shadows: its mesh, flags, and
  each slot's material kind (its pipeline, effects, textures and depth program) with the slots that
  share a material. A pass resolves the first batch of a kind at each level of detail, category and
  skinning, and adds every other's instances to those draws, with its own materials' rows and
  thresholds. It covers several materials a mesh, cut-outs, swaying and skinned meshes, and overrides;
  a batch with a material outside the table, and the pick, resolve as before. The extraction path
  does not use it: by default it draws only blended meshes, which keep their sorted order. With
  `--no-mesh-scene` it draws every mesh, 8000 unique in 9.41 ms a frame (one run). One run each on the 2060 (RelWithDebInfo), after the cut-outs joined:

  | spheres | kinds | frame ms | `shadow.resolve` | `forward` | `depth.prepass` | `mesh.materials` |
  |---|---|---|---|---|---|---|
  | 2000 unique | off | 2.72 | 0.82 | 0.61 | 0.52 | 0.16 |
  | 2000 unique | on | 2.17 | 0.39 | 0.13 | 0.22 | 0.39 |
  | 2000 unique masked | off | 2.65 | 1.06 | 0.55 | 0.21 | 0.15 |
  | 2000 unique masked | on | 2.39 | 0.42 | 0.13 | 0.18 | 0.50 |
  | 8000 unique | off | 10.14 | 2.96 | 3.23 | 2.04 | 0.72 |
  | 8000 unique | on | 5.84 | 1.24 | 0.44 | 0.80 | 2.24 |

  8000 shared, nothing to gain: 3.59, with 3.58 to 3.69 in the runs before.

  Finding the kinds was most of `mesh.materials`. Each material kind now keeps its depth kind, and a
  batch is first compared with the kind found before it: 2.21 and 2.24 ms became 1.88 twice at 8000
  unique, the frame 5.86 and 5.87 ms became 5.53 and 5.55. Each frame still compares every material's
  pipeline, shader names and effects with its kind's, since nothing marks a change to them.
- **The UI's GPU time,** as `gui.window` (a window's own UI, GuiHost) and `gui.screen` (a game's
  screen overlays, RenderSubsystem), timed by GpuPassTimer beside the render graph's passes.
- **1, bind skipping,** e4198dd8e. 2000 unique spheres: pipeline binds 6473 to 38, bind group
  binds 16931 to 8511; every other scene's binds fall the same way.

## Draws

1. **Bind skipping.** `EmitDraw` (`Code/Foundation/Render/Pipeline.cppm:263`) rebinds everything on
   every draw, and the Vulkan encoders pass each bind straight to `vkCmdBind*`. A draw state kept
   across draws, reset on a pipeline change and per encoder, skips repeated binds. 2000 spheres:
   Vulkan with validation 85.9 to 39.9 ms; DX12 with the debug layer 66.6 to 43.9 ms.
2. **Depth, shadow and pick draws merged across materials,** by the depth draw each resolves to:
   a further 39.8 to 22.7 ms (Vulkan validated); draws 6472 to 2025 at 2000 spheres. This engine's
   depth and shadow batching keys have not been checked.
3. **A shared material table.** One storage buffer of 64-byte material constants, a per-instance
   material index (carried in the bone base for non-skinned draws), a bind group per distinct
   texture set, a material-table forward variant (one more shader flag, which needs the pack key
   fix below), and forward draws joined by the same merging. 8000 unique spheres: draws 8024 to 25;
   Vulkan validated 82.0 to 21.1 ms; DX12 GPU 16.9 to 4.6 ms. Built-in PBR forward, non-skinned,
   one-material meshes only. What remains is the CPU's per-pass grouping (shadow resolve about
   8.6 ms at 8000).
4. **Batch kinds once per frame.** Each plain batch (rigid, one opaque material, no effect groups,
   no own depth or pick program) gets a depth kind (mesh, category, faded, cull mode) and, on the
   frame's first forward pass, a forward kind (plus the material table group and pipeline config
   equality); each pass resolves one draw per kind and LOD and only appends instances for the rest.
   Recomputed every frame, because a material's pipeline can change with no notice. 8000 unique
   spheres: about 20 to 8 ms with the same 25 draws.
   **Decided for 3 and 4 here (2026-12-16):** the table covers every mesh material path, not the C#
   version's cases alone: skinned (the material index a field of its own in the per-instance
   record, not the bone base), several materials a mesh (an index per submesh draw), masked (in the
   forward, shadow, prepass and pick, the cut-out threshold in the table), Phong, unlit and custom
   shaders (the generator writes the table form of a shader's material block), wind and other effect
   groups, per-entity overrides (an entry each), and transparent draws that are neighbours in the
   sorted order. Both the mesh scene and extraction. Textures still split draws: no bindless.
   **The table's shape here:** one storage buffer of 16-byte rows for every material, whatever its
   properties. A material's constants take as many rows as its constant buffer had, packed the same
   way, its effect groups' rows after them, and an instance's material index is its first row. So
   one buffer serves every shader, a generated accessor per property reads its row and lanes, and no
   shader needs a layout of its own. The material's bind group then holds its textures and samplers
   alone, and materials with the same ones share it. The forward's fragment stage reads six storage
   buffers now; the table makes seven, under WebGPU's default limit of eight.
   **To check first:** what reading the table costs the GPU against a constant buffer (8000 shared
   spheres, nothing to join, is the scene that would show it); a shader that declares its own
   `cbuffer Material` by hand, which must keep working; and edits to a material while earlier
   frames are in flight.
   **In order:** the table and its upload, with tests; the index in the per-instance record; the
   shaders (PBR, Phong, unlit, the generator's custom shaders, effects, then the cut-outs of the
   depth, shadow and pick passes); the forward draws joined on both paths; the batch kinds.
5. **Open cases for 3 and 4:** masked (kinds and table variants of `shadow_depth` and `pick_ids`),
   multi-material (an index per submesh draw), skinned (the bone base is taken; pack the index with
   the fade), wind and effects (an effect buffer table), custom shaders (the generator emits the
   table variant), transparent (little gain), and textures still split draws (no bindless on
   WebGPU).
6. **Forward recording chunks.** `EmitParallel` (`Code/Foundation/Render/PipelineImpl.cpp:535`)
   splits 256 or more draws into one chunk per job slot (20 there). With validation on, a cap of
   about 4 chunks: Vulkan forward 23.2 to 13.4 ms, summed worker time 339 to 30 ms, the cost being
   the validation layer's core checks. Validation off, 20 chunks stays slightly fastest. It matters
   only for scenes with 256 or more forward draws after merging.

Tests to have with this work: probes of the mesh scene's draws, joined draws and an edited
material in the mesh scene tests, the draw emitter, and the pack key test below.

## Shaders

7. **The shader pack key is full (a latent bug).** `CombineKey`
   (`Code/Foundation/Shaders/Pack.cppm:412`) packs `stage << 16 | flags << 3 | format`, leaving 13
   flag bits; `ShaderFlags` ends at `NoMotion`, bit 12, so a fourteenth flag makes one stage's
   variant answer for another's with no error. A fix: shift the stage to bit 35 (the key in memory
   only, no format change), with a test of all 32 flag bits per stage.

## UI renderer (`Code/Foundation/VG.Renderer/Renderer.cppm`)

8. **Uploads every frame.** `Prepare` converts and uploads every vertex, box and index each frame
   even when the batch is reused (:359-362, :452); `DrawCommands` drops the bound group after each
   pipeline switch though all its pipelines share one layout (:922); the scissor is set on every
   draw (:978, :982). The C# fix: a per-batch revision, per-slice upload records, the group kept
   across switches, the scissor set only on a change. Idle editor prepare 0.17 to 0.008 ms; the
   whole window 0.364 to 0.184 ms (Release, Vulkan).
9. **The box shader's early fill.** The box shader returns the premultiplied fill for interior
   pixels (`abs(local) < halfSize - (max(radii, borders) + 2 px)`): editor UI GPU 0.60 to 0.40 ms on
   Vulkan, about 0.55 to 0.43-0.47 ms on DX12 (GTX 1060). Small and independent; the first to port.
10. **One UI pipeline** for shapes, text, premultiplied icons, boxes and shadows: draws 285 to 98,
    window CPU 0.183 to 0.102 ms (validated 1.98 to 0.70 ms), but GPU 0.52 ms against 0.40 with 9
    alone; not decided. Design notes: icons must be included, 4 texture slots, clips and borders in
    a storage buffer, the clip test kept rare, the fill and interior extent in the vertex, WGSL
    derivatives before branches.

## Allocations

Found by reading the code, not a full audit.

11. **The UI renderer allocates every frame:** the `renderVerts` array (Renderer.cppm:359) for the
    whole batch, even an unchanged one, and the layer order arrays (:370, :595). The C# fix copies
    vertices straight into the mapped buffer, skips unchanged batches and reuses the order list,
    with a test that an unchanged batch allocates nothing.
12. **One Vulkan memory allocation per resource.** `vkAllocateMemory` per resource in
    `Code/Foundation/RHI.Vulkan`: `VkBuffer.cppm:82`, `VkTexture.cppm:94`, `VkAccelStruct.cppm:60`,
    `VkTransferBatch.cppm:253`. Not per frame: at creation, which includes a buffer growing
    mid-frame, so the likely costs are hitches while loading or growing and the driver's
    `maxMemoryAllocationCount`. The usual answer is sub-allocating from larger blocks; unmeasured,
    and the largest change here.
13. **The render graph's compile made its arrays anew every frame**: each pass's reads and writes,
    and the ordering's working arrays. Fixed: they are kept between frames and gathered once, with
    a test that compiling again allocates nothing.

The pipeline config hash, which allocates on every lookup in C#, hashes the name in place here
(`Code/Foundation/Materials/PipelineConfig.cppm:85`).
