# A retained scene for meshes

> ARCHIVED 2026-12-02. Steps 0 to 6 built, then the batches' depth order and the parallel grouping;
> on by default since 2026-11-30 (61efcb069, `--no-mesh-scene` draws from extraction), and the
> grouping fixed for a material per object on 2026-12-01 (7db04035c, 4472241f9). Left open, in
> `Plans/backlog-next.md` ("Left over from the retained mesh scene spec", the review's "weaker
> points" and the reflection probe GPU test): whether extraction of meshes is removed, step 0's
> unread counts, hidden pages' memory, the mesh scene's extra GPU time at rest. Non-authoritative:
> the spec as approved, kept as the record of what was built and why; line numbers have drifted.

> APPROVED 2026-11-28; steps 0 to 6 built and measured (Step 6 results, below), then the batches'
> depth order and the parallel grouping (Depth order and grouping, below); on master, and on by
> default since 2026-11-30 after the user's tour of the games on Windows (`--no-mesh-scene` turns
> it off). Whether extraction of meshes is removed is the user's call
> (proposed 2026-11-24, corrected 2026-11-25 after review,
> refreshed 2026-11-28 on master at `e7f1da1d9`, after scene storage's part D, the change lists it
> relies on, was built). Worked on branch `retained-render-scene`. Line numbers will drift. The stress scene numbers are from
> the paired runs of 2026-11-23 in `build/measure/instance-table/final/` (RelWithDebInfo, Vulkan,
> the RTX 2060 box; that sample presents uncapped). The forest's are from 2026-11-25 in
> `build/measure/present/`, uncapped: the player presented in vsync until `--present-mode`
> (ba86c00f3), and the forest runs before it were capped.

## Goal

The renderer keeps what a scene's meshes draw between frames, and the engine tells it what
changed. A mesh that did not change costs the engine nothing in a frame: it is not visited by
extraction, not sorted, and its record is not compared.

This is the data model a GPU-driven mesh path needs (compute culling and indirect draws read
tables that persist), and it is specified on its own: it draws through the instanced path the
renderer has today, and none of the GPU-driven steps is designed here.

## Why

**The cost today follows the mesh count, whatever changed.** `RenderStressTest` with 100000
spheres at rest, 22 draws a frame:

| Scope | Per frame | What it does per mesh |
|---|---|---|
| `Render` (all of it) | 32.8 ms | |
| `Render.Extract` | 5.0 ms | builds a `MeshRenderData` from the component |
| `Render.AddView` | 6.5 ms | culls, builds a sort key, radix sorts |
| `Compose.Declare` | 3.0 ms | `shadow.viewCull` (below) is inside it; nothing else per mesh was found in it |
| `Compose.Prepare` | 2.1 ms | no per-mesh loop in the pipeline's own code; the renderers' `PrepareFrame` not read |
| `Compose.Execute` | 10.2 ms | resolves each pass: run building, instance records |
| `shadow.viewCull` | 2.2 ms | culls the casters per cascade |

Scopes are summed over threads and nested, so the rows do not add up to the first. At 32000 the
same scene is 9.6 ms of `Render`, of which extraction 1.5 ms and `AddView` 1.7 ms.

**A persistent table fed by a per-frame walk did not pay.** The instance table (its spec's Results,
`Documentation/Archive/instance-table-history.md`) saved 1.4 to 3.5 ms of resolves and spent 0.7 to 5.2 ms
comparing every mesh against its record. Its own list of what would change the answer is this
spec: a mesh at rest must cost nothing, and a batch's instances must sit together.

**What this does not help.** The Megascans forest is bound by the GPU: 82 million primitives in
82 draws, a 124 ms frame of which 123 ms is the GPU's, against 7 ms of `Render.Compose` (uncapped;
in vsync the frame was 144 ms). LOD does not help it either: the benchmark's full-detail comparison
forbids automatic LOD for every engine, and in the optional LOD run 38000 of its 39967 placements are
grass below the importer's 10000-triangle threshold, so the camera pass drew the same 82,052,995
primitives with LOD on (2026-11-25, `build/measure/lod/`). What can help it within the rules is
culling on the GPU, per instance and of what is hidden; this spec does not.

**The samples are small.** Mesh components in each sample's largest scenes, counted in the scene
files (2026-11-28; meshes inside prefab instances and anything spawned at run time are not in the
count): Masquerade's Gardens 550, Millbrook 506, Masquerade's Canal 489 and Palace 464, Lamplight's
Cellars 311. Scaled from the 100000-sphere rows above, which grow with the mesh count, 550 meshes
are hundredths of a millisecond of extraction and of the draw list (an estimate, not a
measurement). The win this spec is after is in the stress scenes and in a game far larger than the
samples; whether to build past E1 and E2 is the user's call (step 0).

## What exists today

A frame, for meshes:

1. **Extract** (`ExtractImpl.cpp:144`): every `MeshComponent` becomes a `MeshRenderData` in a
   frame arena, across the job system above 256 components. It reads the world matrix, bounds,
   colour, fade, the mesh and material pointers (refreshed from their references every frame),
   the skinning palette, the LOD knobs and the overrides.
2. **Draw list per view** (`Views.cppm:129`): every item is culled by its sphere, given a key of
   category, batch key and depth, and radix sorted.
3. **Shadow caster list** (`BuildShadowCasterList`, `PipelineImpl.cpp:1001`): every item again, for receiver bounds, the
   caster list and which casters moved (two hash maps of bounds by entity, swapped per frame).
4. **Resolve per pass** (`MeshRendererImpl.cpp`): the sorted items are cut into runs of equal
   mesh and materials, and each run writes its instances' 144-byte records and 16-byte offsets.

Read later, on `master` at `c7a8e0922`, what those steps spend on reaching their data:

- **The draw list follows a pointer per item** for its sphere, centre and batch key, and looks up
  its category's sort mode per item (`Views.cppm:129`). The shadow path does not: the caster
  list carries a flat `casterBounds` array.
- **A hash lookup per skinned instance** in the record loops (`MeshRendererImpl.cpp:1492`,
  `:1625`): its bone slot (`m_boneStart.Find`), per pass. The previous world is now the instance
  table's (`GpuInstance::prevWorld`, `InstanceTable.cppm:32`): the per-pass `PrevWorldFor` writes
  this spec once described are gone with it. The prepass's records are found again by the forward
  pass through a map (`m_instShareCache`), once per run.
- **Walks of every item** to find the skinned and the multi-mesh ones, in `UploadSkinning`
  (`MeshRendererImpl.cpp:494`) and `UploadMultiMeshes` (`:696`). Which profiler scope they fall
  under was not confirmed.

What the scene already knows about change:

- **Transforms: moved lists** (scene storage D, `811d1b6e3`). A consumer registers a list once
  (`AddMovedList`); every world-matrix recompute appends the entity's handle to it once until the
  consumer clears it (`Moved`, `ClearMoved`), whatever calls `UpdateTransforms()` and however many
  updates pass before a render. A destroyed entity's entry reads as invalid through `IsValid`.
  `TransformsUpdatedThisFrame()` stays, rewritten by every update (the scene page's,
  `ScenePageImpl.cpp:681`, the MCP tools', the thumbnail stages'), and is not what feeds this.
- **Components: marks** (D, `00a16edf5`, `6821a6559`). `Get` hands out a read-only component and
  `Edit` a writable one; with marking on (`SetMarking`), every write form lists the component once
  until `ClearMarked`: `Edit`, `ForEachEdit`, `EditComponentInstance` (the inspector, the edit
  commands), `ReadComponent` (a load, an undo's paste), `Add`, and a script's property set or
  non-const method call through its handle. `Marked()` drops components removed since. In Debug a
  consumer's `SetMarkCheck` logs a component changed without a mark. A manager also has
  `OnComponentCreated`, `OnComponentInitialized` and `OnComponentDestroyed`.
- **Active state.** A scene system has `OnEntityActiveChanged` and `OnEntityDestroyed`. The first
  is called for **the entity whose own flag changed only** (`Scene::SetActive`,
  `SceneImpl.cpp:205`): its descendants' effective state changes with it and they hear nothing, and
  a reparent under an inactive parent changes effective state with no call at all.
  `RefreshEffectiveActive` (`:209`) visits every entity whose effective state flips.

What it does not know:

- **Which field was written.** A mark says the component changed, not which field (the feeder
  compares, below).
- **Effective activity, as a list.** Only an entity's own flag change is told (above).
- **Resources.** A mesh or material reference that resolves late, or reloads, is picked up
  because extraction rereads the pointer every frame into `materialCache`
  (`RenderComponents.cppm:60`, a `mutable` cache since D, so extraction only reads the component).
  Whether the resource system can notify a holder was not read. If it cannot, the feeder walks every
  mesh's references each frame and the walk this spec removes comes back: step 0's answer can end
  the design.
- **Skinning.** The palette is asked for per mesh per frame (`scene::FindSkinningPalette`).

Instanced mesh sets (`MultiMeshRenderData`) are already retained in the renderer: a persistent
buffer per set, uploaded when its version changes.

## Early steps, which stand without the mesh scene

Two changes to what extraction hands the renderer. Neither needs the mesh scene, neither changes
what is drawn, and the mesh scene keeps both: the arrays become its columns and the indices its
fields. They are built first because they are small and because they tell how much of the frame
is reach and how much is work.

### E1. Arrays beside the item list

Extraction writes, once, in the order of `Items()`:

- **Bounds:** a `Float4` per item (centre, radius). `BuildDrawList` culls over it and touches an
  item only if it survived, as the cascade cull does with `casterBounds`.
- **Sort inputs:** the category and batch key per item. The category's sort mode is read once
  per category.
- **Lists by kind:** the skinned items and the multi-mesh items, so the four walks above visit
  only what they are looking for.

Extraction fills items across the job system, so the arrays are sized first and written by
index, not appended.

Its ceiling is the cull's share of `Render.AddView` and the upload walks. It does not touch the
sort, which stays one key per visible item until batches order the frame.

The flat bounds array is also what a SIMD cull needs ([simd.md](simd.md), its `CullSpheres`
kernel). That is a second gain and not a dependency: a scalar loop over the array already drops
the pointer per item.

### E2. The bone slot in the item

Found once per skinned item in `UploadSkinning`, which already visits them, and written into the
item; the record loops read it in place of `m_boneStart.Find` per instance per pass. (The
previous world, which this step once wrote once a frame, is the instance table's now.)

Its ceiling is the skinned share of `Compose.Execute`. At 100000 static
spheres it should measure as nothing, so it is measured on an animated scene.

**Expected, not measured.** If E1 and E2 together do not move a frame by a millisecond, the
Results say so: reaching the data is not where the time goes, and the work itself (extraction,
the sort, building runs) is what the mesh scene removes.

## Step 0, the reads (2026-11-28)

- **A reload or a late resolve reaches a holder through its handle, silently.** A reference holds
  a shared `ResourceHandle`; a reload rebuilds the product into it (`ReloadRecursive`, then
  `BuildInto`, `ResourceModule.cppm:1169`) and every holder sees the new one at its next `Get`.
  Nothing tells a holder: the one callback is `OnReady`, fired once when an async load lands, a
  single slot cleared after it fires. This does not end the design. As built (step 2): the
  resource manager keeps one product generation, raised wherever a handle's product is built,
  rebuilt, loaded, evicted or unloaded (`ProductGeneration`); the feeder compares it once a frame
  and, on the rare frame it moved, describes every mesh again. Ordinary frames pay one compare;
  only a reload's or a load's frame pays a walk. (The per-handle generation checked per batch,
  first proposed here, was not needed: the manager's one counter says the same for less.)
  A component whose reference has not resolved stays on the pending list (Feeding it).
- **The upload walks are inside `Compose.Prepare`.** `UploadSkinning` (which runs
  `UploadMultiMeshes`) is called from the `Compose.Prepare` scope (`PipelineImpl.cpp:1422`), beside
  each renderer's `PrepareFrame`, the shadow and probe uploads and the light lists. So the 2.1 ms
  includes the walks of every item; no narrower scope splits them out, and E1 adds one each for
  the skinning and multi-mesh uploads so its effect on them is measured.
- **Still open:** the meshes that prefab instances and run-time spawns add to the samples' scene
  counts (550 at most in a scene file). Counting them needs the samples running; it is taken with
  E1's measures.

## E1 results (2026-11-28)

`92d275927`, measured in `build/clang-reldbg` against master at `e7f1da1d9` (the same
RenderStressTest, 100000 spheres at rest, `--measure 300`), three runs each, alternated, a minute
apart:

| | Frame | `Render` | `Compose.Prepare` | `Render.AddView` | `Render.Extract` |
|---|---|---|---|---|---|
| Before | 32.1 to 32.8 ms | 31.5 to 32.1 | 5.17 to 5.25 | 6.21 to 6.37 | 4.64 to 4.71 |
| After | 30.0 to 31.8 ms | 29.3 to 31.2 | 3.01 to 3.08 | 5.94 to 6.21 | 4.62 to 5.90 |

- **The upload walks were 2.2 ms** of `Compose.Prepare`: visiting only the skinned and instanced
  lists removed them.
- **The cull gained little**, about 0.25 ms of `Render.AddView`: the view now pays for the index
  (one pass over the items, on its first ask), which takes back most of what the flat cull saves.
  It pays more with several views of a scene, each culling over the one index.
- **The frame is about 1.6 ms faster** (5%), past the bar this spec set for E1 and E2 together.
- `mesh.skinning`, the new scope, reads 3.0 ms with nothing skinned: it holds the instance
  table's upload (`UploadInstances`, its own `mesh.instances` scope), which E1 does not touch.

## E2 results (2026-11-28)

`c2ed6b2cb`, measured in `build/clang-reldbg` against E1 alone (`92d275927`, with AnimStressTest's
`--characters` from `2db7c9bd6`), 3000 animated characters, `--measure 300`, three runs each,
alternated, a minute apart:

| | Frame | `Render` | `Compose.Execute` | `Compose.Prepare` |
|---|---|---|---|---|
| E1 alone | 19.5 to 19.9 ms | 5.63 to 5.70 | 1.05 to 1.06 | 1.83 to 1.84 |
| E1 and E2 | 19.3 to 19.5 ms | 5.47 to 5.60 | 0.86 to 0.92 | 1.89 |

- **The per-instance map lookups were 0.17 ms** of `Compose.Execute` (16% of it); writing the
  slot into each item once costs 0.05 ms of `Compose.Prepare`. `Render` is about 0.1 ms faster; the
  frame's difference is within the runs' spread.

**Where this leaves step 0's stop.** E1 and E2 together took the 100000-sphere frame from about 32.5
to 30.9 ms, the upload walks being nearly all of it. What is left per mesh is the work itself:
extraction (4.6 ms there), the cull and sort (about 6 ms) and building runs. That is what the mesh
scene removes, and only scenes far larger than the samples' 550 meshes pay it. Building the mesh
scene was the user's call: DECIDED 2026-11-28, it is built (steps 1 to 6).

## Step 6 results (2026-11-28)

Measured in `build/clang-reldbg` at `b4bed7c65`, Vulkan on the RTX 2060 box, `--measure 300` after
120 frames of warm-up, three runs with meshes extracted and three with `--mesh-scene`, alternated,
a minute apart (`build/measure/mesh-scene-2/`). The stress samples present uncapped; the player ran
with `--present-mode immediate`. Frame is the CPU frame; GPU the GPU's.

| Case | Extracted frame | Fed frame | Extracted GPU | Fed GPU |
|---|---|---|---|---|
| RenderStressTest, 100000 spheres at rest | 30.9 to 32.2 ms | 20.6 to 20.8 ms | 19.1 to 19.5 | 19.9 to 20.2 |
| the same, 1000 of them moving | 30.5 to 32.9 ms | 21.0 to 21.7 ms | 19.2 to 19.3 | 20.3 to 21.2 |
| the same, all moving | 41.0 to 42.9 ms | 36.3 to 36.9 ms | 18.5 to 18.6 | 19.7 to 19.8 |
| 32000 spheres, a material each | 53.1 to 54.6 ms | 54.2 to 55.6 ms | 15.3 to 16.0 | 15.2 to 15.5 |
| AnimStressTest, 3000 characters | 20.5 to 21.2 ms | 20.6 to 21.2 ms | 8.6 | 8.1 to 8.2 |
| Masquerade's Gardens (550 meshes) | 6.92 to 7.06 ms | 7.01 to 7.08 ms | 6.2 to 6.3 | 6.3 |

- **At rest, a third off the frame.** Extraction (4.7 ms), the view's cull and sort (6.0 ms) and
  `Compose.Prepare`'s instance table (3.1 ms) go; the frame is now GPU-bound, the GPU 0.7 ms slower
  than the item path (batches are not ordered by depth). The same with 1000 moving.
- **Everything moving still wins, by less.** Placing 100000 moved meshes is 11 ms of
  `MeshFeed.Place` across the job system (extraction is 5 ms, also across it); the frame is
  4.5 ms faster from the cull and sort it no longer does.
- **A material each, and the characters, are even.** `Compose.Execute` is the cost left: the passes
  cull and group every object on one thread (10 to 14 ms at rest against the items' 7.2 ms of
  resolves), and with 32000 batches of one the per-batch work outweighs what extraction saved.
- **The samples do not notice.** Gardens is GPU-bound and its 550 meshes were 0.2 ms of extraction.
- **The first round** (`build/measure/mesh-scene/`, at `19ad0b70b`) found the two losses fixed in
  `b4bed7c65`: batch casters culled by the cascade alone drew 6.4 million shadow primitives against
  2.7 million (3.7 ms of GPU at rest, 33000 more draws with a material each), and the feeder placed
  moved and skinned meshes on one thread (17.4 ms all moving, 6 ms for the characters). The rest
  case was then 24.6 ms, bound by the GPU's 24 ms.
- **Not measured:** the forest. It drew 3 things a frame in both modes: its terrain's factory is not
  registered in this player (`TerrainSource`), as terrain became a plugin after the forest's last
  run; the project needs cooking again.
- **What is left to win** is `Compose.Execute`: culling and grouping each pass's objects across the
  job system, and ordering batches by depth for the GPU. Whether extraction of meshes is removed is
  the user's call.

## Depth order and grouping (2026-11-29)

The two losses Step 6 left: batches were not ordered by depth, and `Compose.Execute` culled and
grouped every object on one thread. RelWithDebInfo, Vulkan, the RTX 2060 box, 300 frames after
120 of warm-up; results in `~/Dev/CPP/benchmarks/results/ours-*-2026-11-29`.

- **Each batch's members draw nearest first** in the camera passes (`MemberKey`: LOD level, then
  24 bits of depth, then the member, radix sorted). The forest drew 10% more fragments from the
  mesh scene than from items before; after it, the two are even (105.6 to 107.4 ms a frame
  against the items' 105.8 to 106.2). Sorted on one thread per pass, it cost the spheres CPU: at
  rest 21.1 ms, all moving 42.6 (16.8 to 17.0 and 37.7 to 38.1 before it).
- **A camera view is grouped once a frame**, its prepass and forward pass sharing it, and the sort
  runs across the job system: at rest 16.4 ms, all moving 34.0 to 34.4; `Compose.Execute` at rest
  17.7 to 10.0 ms.
- **The grouping culls in chunks** of 4096 members across the job system, since the spheres are one
  batch and per-batch jobs gained nothing (35.1 to 35.3 ms all moving). LOD choice is split from
  the write that remembers it, so the chunks only read. At rest 16.65 to 16.96 ms (GPU 16.0 to
  16.3), all moving 30.2 to 30.4 ms, `Compose.Execute` 4.6 to 5.1 ms, `mesh.scene.group` 2.1 ms.
  The forest is even with items (104.8 against 103.5 ms, one run each).
- The items' path at rest is 32.4 to 34.4 ms (GPU 14.5), all moving 44.2 to 44.5: the mesh scene's
  frame is GPU-bound, and its GPU is 1.5 to 1.8 ms slower than the items', which order across
  batches by depth too.

## The design

### The mesh scene

A `MeshScene`, in `Code/Foundation/Render`, one per scene that draws meshes, owned by the render
subsystem for as long as the scene lives. Like `ExtractedScene` it knows nothing of
`scene::Scene`. (`RenderSubsystem::RenderScene` is a function already, so the type is not called
that.)

It holds **objects** and **batches**.

- **An object** is one mesh at one transform: a handle (index and generation) the feeder keeps.
  Its data is in flat arrays by index, the culling data apart from the rest: bounding sphere,
  world box, and flags (casts shadows, skinned, blended) in one set; entity tag, colour, fade,
  LOD knobs, batch memberships and instance slot in another.
- **A batch** is every object that draws with the same mesh, the same material in every slot,
  the same category and the same skinned flag. Its key is those values compared exactly, not a
  hash. It holds its members and a reference on the mesh and each material, so nothing it draws
  can be freed between the frame's sync and its recording.
- An object whose material slots draw in more than one category belongs to one batch per
  category, as it is split into one item per category today. An object with material overrides
  is a batch of one.
- An object keeps its per-view LOD state (the level it drew at, for hysteresis) beside its culling
  data, one entry per view that draws it.

Its interface is changes:

```
MeshObjectHandle Add(const MeshObjectDescription&);
void SetTransform(MeshObjectHandle, const Float4x4& world, const AABB& localBounds);
void Set(MeshObjectHandle, const MeshObjectDescription&);   // anything but the transform
void SetVisible(MeshObjectHandle, bool visible);            // its entity's effective activity
void Remove(MeshObjectHandle);
```

`SetTransform` touches the culling arrays and the instance record. `Set` may move the object to
another batch. Nothing else moves an object between batches. `SetVisible` sets a culling flag: a
hidden object keeps its batch and its instance slot, so hiding and showing a subtree does not
churn slot ranges as removing and adding it would.

### Instance records

The instance table, on master since 2026-11-25, stays as the store: one GPU buffer of `GpuInstance`
records, a CPU mirror, a staging ring and one copy per frame. Two things change in it:

- **It is written by the changes above**, not by a walk. `Claim`, `Refresh` and the rest check
  go; `SetTransform` and `Set` mark a slot.
- **A batch owns a contiguous range of slots**. A batch that outgrows its range moves to one twice
  its size, so a batch filled one member at a time (a level spawning thousands at load) copies each
  record a bounded number of times; the old range goes on a free list of ranges, merged with its
  free neighbours. A batch that shrinks below a quarter of its range moves to one half the size.
  When free ranges pass half the table, the sync compacts it, moving batches down in one copy each.
  A batch whose members are all visible draws its range directly; the GPU reads neighbours.

A moved mesh is written on the frame it moves and once more on the next, when its previous
world catches up, as now.

### Feeding it

A scene system in `Engine.Render` (the mesh component manager itself, or one beside it) keeps a
flat array from entity index to object handle and turns scene changes into calls:

| Change | Source (built in D unless said) | Call |
|---|---|---|
| Mesh component created, destroyed | the manager's hooks (an added one is also marked) | `Add`, `Remove` |
| Entity's effective activity changed (its own flag, an ancestor's, a reparent) | a list of activity changes the scene keeps until the consumer clears it | `SetVisible` |
| Entity moved | the scene's moved list (`AddMovedList`, `Moved`, `ClearMoved`) | `SetTransform` |
| A component written, read in (load, undo) or set by a script | the mesh manager's marks (`SetMarking`, `Marked`, `ClearMarked`) | `Set` |
| A reference resolved or reloaded | step 0 establishes how | `Set` |

The calls are made at one point in the frame, where `Render.Extract` runs today. `Marked()` lists
each component once however often it was written. A scene drawn by several views in one frame (the
editor's viewport and a Game tab) syncs once.

**Moves come from the scene's moved list**, not from `TransformsUpdatedThisFrame()`: it keeps every
recompute until the mesh scene clears it, whatever calls `UpdateTransforms()` and however many
updates pass before a render, so a hidden page's moves wait for its next render. Its entries are
entity handles: one destroyed since reads as invalid and is skipped (its component's destroy hook
has already sent `Remove`).

**Activity changes need a list of their own**, built as the moved lists are: `RefreshEffectiveActive`
appends each entity whose effective state flips to every registered activity list, once until
cleared. `OnEntityActiveChanged` cannot feed this, as it tells only the entity whose own flag
changed.

**Meshes that change every frame** are sent every frame, and that is correct: a skinned mesh's
palette and posed bounds, a mesh mid-fade. They are a list the feeder walks, in place of every
mesh.

**A reference that has not resolved** keeps its component on a pending list that is walked each
frame until it does.

### Drawing a frame from it

Per view:

1. **Cull** the sphere array against the frustum, across the job system. This still visits every
   object, as a tight loop over 16-byte spheres in place of a pointer per item (E1's array, now
   the mesh scene's own).
2. **Gather** per batch: its visible members, their LOD by coverage, their offsets entries (16
   bytes each, as today). A batch with every member visible at one LOD skips the gather.
3. **Order** the batches by category, then pipeline state, then the depth of the batch's bounds.
4. **Draw** one instanced draw per batch and LOD.

Blended meshes need depth order against sprites and particles, so each visible one is emitted as
a frame item into the view's draw list, as today. They are few.

Shadows cull the same arrays per cascade and per local light. The mesh scene knows which objects
moved this frame, which replaces the two hash maps the caster list builds to find them.

The pick pass, probe capture and the depth prepass read the same batches.

### What stays extracted

Instanced mesh sets, vegetation, terrain, sprites, particles, decals, lights, probes and every
`IRenderDataProvider`. `ExtractedScene` stays for them; plain mesh items leave it.

### Both paths in one build

A setting on the render subsystem, and a launch flag beside `--measure`, chooses per run whether
meshes are extracted or fed. Both stay in the tree until the samples match and the measurements
are in. Two paths in one binary also gives the comparison the instance table lacked: the same
build, runs interleaved.

## What changes for the frame

Expected, not measured:

| Stage | Today | With the mesh scene |
|---|---|---|
| Extraction | every mesh | changed meshes |
| Cull | every item, by pointer | every object, flat array |
| Sort | every visible item | batches |
| Run building | every visible item, per pass | none: batches are the runs |
| Instance records | 144 bytes per visible instance per pass (shared prepass to forward) | 144 bytes per changed mesh, once |
| Moved shadow casters | hash map insert per caster | the changed list |

**What is lost:** opaque instances inside one batch are no longer ordered front to back. Today
the key orders by batch first and depth inside it. The forward pass tests equal against the
depth prepass, so its cost should not move; the prepass and the shadow passes lose the order
inside a batch. To be measured on the GPU.

## To decide

1. **How a write is noticed.** DECIDED and BUILT (scene storage part D): the manager marks on
   write access (What exists today). The mark says the component changed, not which field. `Set`
   reads the component again and compares it with what the mesh scene holds for that object:
   nothing differs, it does nothing; the batch key is the same, it rewrites the instance record;
   the key differs, the object moves batch. So a coarse mark costs one compare, and field precision
   comes from the compare, not from the mark. The mesh scene gives the manager that compare for
   its Debug check (`SetMarkCheck`). Considered and not taken:
   - *Setters on the component's fields* (this spec's earlier recommendation). A component is a
     plain value that knows neither its entity nor its manager, so a setter can set a flag in
     itself but cannot reach the manager's list; finding the flags is then the walk again, or
     every component carries a manager pointer and its entity.
   - *A manager method per field* (`SetColor(entity, color)`), as Lumix Engine does. It marks
     naturally, and costs a method per field per type and a reflection setter that can reach
     the manager for each.
   - *An explicit `Mark` call* after a write: a forgotten one is a stale mesh, silently.
   - *Comparing the fields per frame*: the walk again, which is what the instance table showed
     does not pay.
2. **Meshes only.** Recommended. Lights, decals, sprites and probes are few and cheap to
   extract; nothing measured says they need it.
3. **The instance table.** Merged to master on 2026-11-25. Recommended: keep its buffer, staging
   and copy, and build this on it; its per-frame walk is removed by step 2.
4. **The name.** `MeshScene` here. `RenderScene` is taken by a function.

## Order of work

0. **Establish.** Answered already: the samples' mesh counts (Why, above: 550 at most in a scene
   file) and the run-time writers of `MeshComponent` (D's sweep: a script's property set through
   `SceneRenderFacade`; property animation and sequences write through `EditComponentInstance`,
   which marks while they animate, as it should). Still to do: count the meshes the samples'
   prefab instances and run-time spawns add; read how a resource reload or a late resolve can
   reach a holder; read the renderers' `PrepareFrame` and name what `Compose.Prepare` spends
   2.1 ms on; confirm which scope the upload walks are in. Then stop and report: the samples are
   small, so going past E1 and E2 is the user's call. E1 and E2 do not wait on it; they stand
   without the mesh scene.
   - **E1**, the arrays beside the item list, with a test that a fixed scene's draw lists are
     the same items in the same order before and after. Measured interleaved.
   - **E2**, the bone slot in the item and the previous world written once, with the same test
     on an animated scene. Measured interleaved.
1. **`MeshScene`**: objects, batches, handles, slot ranges, with tests in `Render.Tests` on the
   Null device.
2. **Activity lists in the scene**, as the moved lists are (register, list once, clear), filled by
   `RefreshEffectiveActive`; tests: a parent made inactive lists its subtree, a reparent under an
   inactive parent lists the entity, an entity flipped twice before a read is listed once. Then
   **the feeder**, and the test that guards everything after it: build a scene, mutate it every
   way the table above lists, and compare the mesh scene against a fresh extraction of the same
   scene (entity, world, mesh, materials, category, colour, fade). The same comparison runs in
   Debug builds every N frames while both paths exist (built in step 5: 62e26c16d, every 120 syncs).
3. **Camera views draw from it**, behind the setting: opaque and masked meshes, LOD, the prepass. Built
   (b428ef820, 7bc0e267e): `--mesh-scene` on the default app; extraction still makes the items the
   batch path skips.
4. **Shadows, picking, probe capture.** Built (5eb85ceef): one depth resolve for the prepass, shadows and
   picks; a batch caster is culled by the cascade's frustum alone, so a cascade can draw a few more
   than the item path's reach test keeps. Probe capture faces draw from the scene's mesh scene;
   no GPU test captures a probe yet.
5. **The rest of what meshes do today**: skinning, overrides, fade, category splits, blended
   meshes, several scenes in one frame. The sample tour is the user's. Built: fade (2416d7fb0),
   category splits (931903d8b), overrides (c9b3b1139), skinning (fff25d453, f1b703c0f), two scenes
   in one frame (3196a08db), and the setting now choosing fed over extracted (a67ea54c4): blended
   slots are the only mesh items left, the cascades fit to the mesh scene's world boxes and the
   cached tiles redraw from its caster changes. The Debug comparison (62e26c16d).
6. **Measure**, interleaved in one build and uncapped (the native samples ask for it; the player takes
   `--present-mode immediate`): the stress scenes at rest and moving, the unique material scenes,
   the forest, and the largest sample. Then decide whether extraction of meshes
   is removed.

Each step is a commit with its tests, clang lane per commit, the other lanes when the feature is
done.

## Risks

- **A missed change is a stale mesh.** This is the failure a retained scene adds and extraction
  cannot have. Decision 1, the scene's moved flag and the comparison in step 2 are the defence.
- **One consumer of marks per manager.** A manager keeps one marked list. A second consumer of
  mesh writes (a spatial index, replication) needs the registration form the moved lists have.
- **A reload the feeder cannot hear** brings back a per-frame walk of every mesh's references
  (Resources, above). Step 0 settles it before any code.
- **The mesh renderer's behaviour has to be matched piece by piece**: LOD hysteresis, dither
  fade, overrides, masked shadows, wind, motion vectors, picking. Step 5 is long.
- **Changes after the sync point.** Today the snapshot is read at record time, after the scene
  may have changed again. Removals after the sync are applied next frame; the batch's references
  keep the resources alive until then.
- **Hidden editor pages** keep their mesh scene for as long as the scene exists, where motion
  history is dropped after a while today. Memory per object needs a number.
- **The engine has no render thread** (none found by search). The interface is a list of changes
  so one could be added; this spec does not.
- **The win may be confined to stress scenes.** Step 0 answers this before any code.

## Not in this work

Indirect draws, culling or LOD selection in compute, one vertex and index buffer for all meshes,
a material table, bindless textures, a spatial structure for culling
([spatial-index.md](spatial-index.md)), SIMD kernels ([simd.md](simd.md)), and the terrain, sprite,
particle, decal and GUI renderers. A retained scene is what the first four read from; each is
its own spec.
