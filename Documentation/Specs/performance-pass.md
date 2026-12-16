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

## Baseline on this engine (2026-12-16)

`scripts/perf-scenes.sh`, RelWithDebInfo, Vulkan, validation off unless said, 120 frames each.

**THE GPU AND FRAME TIMES BELOW ARE THE INTEL INTEGRATED GPU'S, not the laptop's RTX 2060:** the
NVIDIA driver could not load (an update waiting for a reboot: `nvidia-smi` reports a
driver/library version mismatch, and `vulkaninfo --summary` lists only the Intel UHD and llvmpipe).
The draw, bind and pipeline counts and the CPU's recording times stand; the GPU times, the frame
times and every conclusion drawn from them (that each scene is GPU bound, the UI's gui.window and
gui.screen figures) are to be measured again on the 2060. For scale, a GTX 1060 desktop measured
origin/performance-pass at f2490bda0 (Windows, 1280x720): GPU 2.50 ms for 2000 unique, 5.65 for
8000 unique, 3.34 for 8000 shared, 2.40 for 2000 masked; 8000 unique is CPU bound there (9.44 ms
recording against 5.65 GPU), so merging draws shows in the frame without validation. Times in ms per frame; Compose.Execute is the recording of every pass; the
retained mesh scene unless "extract" (`--no-mesh-scene`). The draw counts match the C# version's.

| Scene | Frame | GPU | Compose.Execute | forward | depth | shadow.resolve | Draws | Pipeline binds | Bind group binds |
|---|---|---|---|---|---|---|---|---|---|
| 2000 unique | 23.1 | 23.0 | 7.6 | 2.6 | 1.8 | 2.8 | 6472 | 6473 | 16931 |
| 2000 unique, extract | 23.0 | 22.9 | 6.3 | 2.2 | 1.6 | 2.1 | 6472 | 6473 | 16931 |
| 2000 unique, validation | 81.6 | 20.6 | 79.7 | 23.8 | 23.4 | 30.7 | 6472 | 6473 | 16931 |
| 8000 unique | 79.7 | 79.6 | 24.4 | 6.9 | 7.5 | 9.6 | 25101 | 25102 | 66189 |
| 8000 unique, extract | 76.3 | 76.3 | 21.0 | 6.6 | 6.7 | 7.1 | 25101 | 25102 | 66189 |
| 8000 shared | 34.2 | 34.2 | 1.6 | 0.2 | 0.4 | 0.6 | 25 | 26 | 39 |
| 2000 unique, masked | 24.1 | 24.1 | 7.9 | 2.3 | 0.5 | 4.7 | 4472 | 4473 | 15381 |
| 2000 unique, masked, extract | 24.2 | 24.2 | 6.7 | 2.3 | 0.0 | 3.8 | 4472 | 4473 | 15381 |
| 2000 unique, two materials | 42.5 | 42.4 | 8.7 | 3.4 | 1.9 | 3.0 | 8472 | 8473 | 24931 |
| 2000 unique, two materials, extract | 45.3 | 45.3 | 7.8 | 3.1 | 1.8 | 2.4 | 8472 | 8473 | 24931 |
| 200 skinned | 21.6 | 21.4 | 0.8 | 0.1 | 0.1 | 0.1 | 50 | 50 | 107 |
| 200 skinned, extract | 21.4 | 21.3 | 0.7 | 0.1 | 0.1 | 0.1 | 50 | 50 | 107 |

On the integrated GPU every scene was GPU bound with validation off; on a discrete GPU the large
scenes are not (see above), and recording is what the draw work below cuts.

## Built on the performance-pass branch

- **7, the pack key,** bb585814a: the stage at bit 35; a test of every stage's every flag bit.
- **9, the box shader's early fill,** 0f874e4d2, with a pixel test on Vulkan and WebGPU.
  Measured once the UI's GPU time was (the next item): the editor's own UI on PaperKid,
  `gui.window`, 5.3 to 5.6 ms a frame before and 3.75 after (Debug build, the editor's MCP
  profiler_capture, two 5 s captures each); PaperKid's title menu in the player, `gui.screen`,
  0.684 to 0.50 ms with the same pipeline statistics (--measure 180).
- **8 and 11, the UI renderer's uploads and allocations,** an unchanged batch not uploaded again
  (a batch revision, a record per frame slot), vertices copied as they are, the layer order
  reused, the bind group kept over a pipeline switch and the scissor set only on a change. The
  editor idle on PaperKid (RelWithDebInfo): GUI.Prepare 0.123 to 0.018 ms a frame,
  Editor.WindowRender 0.717 to 0.609 ms; GUI.Encode barely moves without validation.
- **2, depth, shadow and pick draws merged across materials** (performance-pass-draws branch),
  InstancedDrawMerger, on the mesh scene path and on the extraction path's shadows and pick (its
  camera prepass stays apart: the forward reuses each run's offsets at a dynamic offset that has to
  stay aligned). 2000 unique spheres: draws 6472 to 2025 (mesh scene) and 4024 (extraction);
  recording 6.8 to 5.1 ms, 8000: 23.6 to 15.4; validated frame 46.0 to 23.7 ms. Masked
  materials stay apart, each binding its own (open case 5).
- **The UI's GPU time,** as `gui.window` (a window's own UI, GuiHost) and `gui.screen` (a game's
  screen overlays, RenderSubsystem), timed by GpuPassTimer beside the render graph's passes.
- **1, bind skipping,** e4198dd8e. 2000 unique spheres: pipeline binds 6473 to 38, bind group
  binds 16931 to 8511; with validation the frame 81.6 to 46.0 ms and recording 79.7 to 43.8;
  without, recording 7.6 to 6.8 ms. Every other scene's binds fall the same way; GPU time is
  unchanged (8000 unique, three reruns: 79.8 ms, the baseline's).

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

The pipeline config hash, which allocates on every lookup in C#, hashes the name in place here
(`Code/Foundation/Materials/PipelineConfig.cppm:85`).
