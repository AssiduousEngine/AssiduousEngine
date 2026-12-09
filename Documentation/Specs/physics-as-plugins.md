# Physics as plugins

> APPROVED 2026-12-07 (user). Nothing here is built. Read on master at `fc8ac7c68`. Physics leaves the
> engine as a backend-neutral `physics` plugin and one backend plugin per physics library, Jolt
> first, so a project can run on Jolt or Box3D. This reverses the 2026-11-26 ruling that physics
> stays in the engine ([systems-as-plugins.md](systems-as-plugins.md), Decided 1); the user
> reopened it with the conditions below.
>
> AMENDED 2026-12-07 (user) after reading Box3D's API: cooked shapes hold neutral geometry, shapes
> are handles the backend owns, and body ids are 64-bit handles (Design 2 and 3).

## Goal

1. A project that has no physics carries none: no physics components in the add menu, no
   collision options at import, no `scene.physics`, no Jolt in a player built for the project.
2. Physics is not tied to one library. A project picks its physics backend the way it picks its
   online backend, and switching it changes no scene, prefab or source asset.
3. Model import keeps making collision when physics is there, and offers nothing it cannot make
   when it is not. Nothing is dropped without the user seeing it.

What does not change: official plugins are compiled into the export templates and stay dormant
unless a project enables them ([plugins.md](plugins.md), Decided 2). A template player keeps
Jolt; only a player built for one project gets smaller.

## Given by the user (2026-12-07)

1. A plugin depending on another plugin is a case to support and expect. Terrain depending on
   physics is fine.
2. Jolt and Box3D should both be possible, and a project may switch between them.
3. The model import cut is solved with interfaces and providers, not with core knowing physics.

## Where physics is wired in today (checked)

**Modules.** `Foundation/Physics` (`PhysicsWorld`, about 2100 lines with its implementation),
`Foundation/Physics.Resource` (the cooked shape), `Pipeline/Physics.Pipeline` (the collision
asset and its cook), `Engine/Engine.Physics` (components, `PhysicsSceneSystem`,
`PhysicsSubsystem`, `ScenePhysicsFacade`, about 3200 lines), `Editor/Editor.Physics` (the
collision shape page and thumbnail).

**Core that names physics:**
- `Engine.Composition/CompositionImpl.cpp:53` lists `PhysicsDomain()` among the engine's domains.
- `Engine.DefaultApp/DefaultApplicationImpl.cpp:236` adds `PhysicsSubsystem`.
- `Pipeline.Registration/RegistrationImpl.cpp:106` registers the physics resource and imports
  `physics.pipeline`.
- `Tools.Editor/Main.cpp` imports `editor.physics`, `physics.pipeline` and the physics modules.
- `Editor.Scene`: the collider gizmo (`ComponentGizmosImpl.cpp`), the inspector extras
  (`BuiltinInspectorExtras.cppm`), the physics settings section (`SettingsExtraSourcesImpl.cpp`).
- Model import, in two places (next section).
- Tests: `Integration.Runtime`, `Integration.ScriptScene`, `Engine.Behavior.Tests`,
  `Editor.Scene.Tests`, the navigation editor tests; the `PhysicsPlayground` sample.

**Plugins that name physics:** Terrain's vegetation scatter tool imports `PhysicsSceneSystem`
(`Terrain.Editor/VegetationScatterToolImpl.cpp:19`).

**Already decoupled.** Animation (IK, foot placement), navigation and vegetation reach physics
through scene capabilities in `Foundation/Scene/SceneSystem.cppm`: `ISceneRayQuery`,
`ISceneCharacterMotion`, `IStaticGeometrySource`, `IStaticColliderSource`. Scripts reach it
through `scene.physics`, added by the domain's `registerScriptFacade`; C# sees plugin facades
since the bindings tool loads the linked official plugins.

**The heightfield.** `Foundation/Heightfield` and its resource are core (navigation reads them
too). Physics' domain registers `kHeightfieldResourceModule` so a heightfield collider loads
without terrain (`PhysicsSubsystemImpl.cpp:958`).

### Model import, the hard cut

1. `ModelImporter/FileImport.cppm`: the import options carry `generateCollision` and
   `collisionConvex` (line 207); `ImportCollisionShapes` (line 1887) writes one
   `CollisionShapeAsset` per static mesh into the model's group and fills
   `ModelManifestSource::collisionGuids` (a list parallel to the meshes, in
   `Foundation/Model.Resource`). The import plan lists `ImportResourceKind::Collision` entries
   (`Pipeline.Importer/Importer.cppm:79`), and the import dialog shows them
   (`Editor.App/ImportDialog.cppm:723`).
2. `Scene.Pipeline/ModelPrefab.cppm:BuildModelScene` adds a `ColliderComponent` (shape `Cooked`)
   on each mesh node with a collision guid, and a static `RigidBody` on the root.

Core thus knows the physics asset type, its option names, a resource kind and two components.

### How tied to Jolt it is

- **The interface is Jolt-free, the design is not.** `PhysicsWorld.cppm` keeps JPH types out of
  its interface unit, but it is one concrete class over Jolt with no abstraction (its own comment
  says so).
- **The cooked shape is Jolt's.** `CollisionShapeSource::shapeBlob` is Jolt's binary shape state,
  made by `CookTriangleMesh` / the hull cook in `Physics.Pipeline/PhysicsAsset.cppm`. The SOURCE
  asset (`CollisionShapeAsset`: the source mesh and a `CollisionCookKind`) is neutral.
- **Component semantics follow Jolt in places:** `CharacterComponent` is Jolt's
  `CharacterVirtual` (slopes, steps, stairs, push strength tuned to it); continuous collision is
  Jolt's `LinearCast`; held forces are re-applied every step because Jolt clears them; the
  heightfield collider pads to Jolt's block size and uses Jolt's no-collision sample value.

## Design

### 1. Model import contributors

A registry in `Pipeline.Importer`: `IModelImportContributor`, which a plugin's Pipeline part
registers and unregisters. Core's importer calls each contributor at fixed points and knows none
of them by name.

```cpp
class IModelImportContributor
{
public:
    // Stable id, written into manifests: "physics.collision".
    virtual StringView Id() const = 0;
    // The options it adds to a model's import (a reflected object: "Generate collision",
    // "Convex"), saved with the import settings under its id.
    virtual RefPtr<ISerializable> MakeOptions() const = 0;
    // The plan rows it would make, so the import dialog lists them (kind name, key per mesh).
    virtual void Plan(const ModelImportView& model, const ISerializable& options, ImportPlan& plan) const = 0;
    // After the meshes are imported: make its assets in the model's group and record them.
    virtual Status ImportMeshes(content::Group& group, ModelImportView& model,
                                const ISerializable& options, ModelMeshExtras& out) const = 0;
    // While the model's scene is built: add its components from what it recorded.
    virtual void BuildScene(scene::Scene& scene, const ModelSceneView& model,
                            Span<const ModelMeshExtra> mine) const = 0;
};
```

- **Manifest.** `collisionGuids` becomes `extras`: records of `{contributor id, mesh index,
  guid}`. A data version bump migrates every manifest (`collisionGuids[i]` that is not nil becomes
  `{"physics.collision", i, guid}`).
- **Resource kinds.** `ImportResourceKind::Collision` leaves the enum. A plan row's kind becomes a
  name a contributor registers with its display name ("Collision shape"); the built-in kinds keep
  their enum. The dialog lists what the plan holds, so it needs no list of contributors.
- **Options.** `generateCollision` and `collisionConvex` leave the core options and move into the
  physics contributor's options object. Saved import settings migrate with the same bump.
- **Without the contributor.** The dialog offers no collision and the model imports without it.
  A manifest that already holds `physics.collision` extras keeps them when no contributor has that
  id (as scene snapshots keep records of absent plugins), and the scene build logs once per model
  that it skipped them. Enabling physics again restores the colliders at the next build, with no
  reimport.

The hook carries nothing specific to physics, so later per-mesh contributors (navigation areas,
audio occluders) use it as they are.

### 2. The backend interface

`physics` defines what a world must do; a backend plugin supplies it.

```cpp
class IPhysicsBackend
{
public:
    virtual StringView Id() const = 0;                        // "jolt", "box3d"
    virtual PhysicsFeatures Features() const = 0;             // what it supports (below)
    virtual UniquePtr<IPhysicsWorld> CreateWorld(const PhysicsWorldSettings&, IAllocator&) = 0;
    // Optional: the backend's own prepared form of neutral geometry (Design 3), cached beside
    // the cooked shape. A backend with nothing to prepare returns false.
    virtual bool PrepareShape(const ShapeGeometry&, Array<u8>& cache) = 0;
};

class IPhysicsWorld
{
public:
    // Shapes are the backend's, made from neutral geometry. The backend keeps whatever data the
    // shape needs alive until the handle is destroyed; many bodies may share one handle.
    virtual ShapeHandle CreateShape(const ShapeGeometry&, Span<const u8> cache) = 0;
    virtual void DestroyShape(ShapeHandle) = 0;
    // A body names a shared shape by handle, or carries the data of one used by it alone.
    virtual BodyId CreateBody(const BodyDesc&) = 0;
    // ... the rest of PhysicsWorld's surface, trimmed against Box3D (below).
};
```

- **Shapes are handles.** `ShapeGeometry` is a sphere, box, capsule, cylinder, convex hull
  points, triangles with material slots, or a height grid. `CreateShape` returns a `ShapeHandle`
  to the backend's prepared geometry, which bodies attach. Jolt's handle holds a `ShapeRefC`,
  shared by the bodies as it is. Box3D makes a shape per body (`b3CreateMeshShape(bodyId, ...)`)
  that keeps pointing at the shared `b3MeshData`, `b3HullData` or `b3HeightFieldData`
  (`box3d.h:908-921`), so its handle owns that data, and a body attaching it gets its own
  `b3ShapeId`. Either way one cooked shape is prepared once for every body that uses it.
- **Handle or data (decided 2026-12-07).** A body description may still carry a cooked shape's
  data, which the world prepares for that body alone and frees with it, so one description of a
  body serves both body creation (with the handle) and the navigation bake, which has no world
  and reads the geometry. The scene system always shares: one handle per collision shape
  resource. Primitives (box, sphere, capsule, plane) stay values in the description; neither
  backend shares them. A heightfield goes as data: it is one body's, and terrain edits it in place.
- **Density.** A shared shape cannot carry each body's density, so convex shapes are prepared at
  unit density and a body's mass and inertia are scaled to its own.
- **Body ids are opaque 64-bit handles.** `BodyId` widens from 32 bits to 64, and nothing outside
  the backend reads its bits. Box3D's ids (index, world, generation) fit in it as they are; Jolt's
  `BodyID` is stored in the low bits. No backend keeps a mapping table.

- `IPhysicsWorld` takes `PhysicsWorld`'s present public surface as its first
  draft, then is trimmed against Box3D's API before it is fixed. Read Box3D first; an interface
  drawn from Jolt alone only renames Jolt.
- **Features.** `PhysicsFeatures` says what the backend has: character controller, joints by kind,
  continuous collision, heightfield shapes, sensors, convex cooking. The engine asks it, never a
  backend's id. A component the backend cannot run reports so in the inspector and the log (not a
  silent no-op), and a script call on it returns its failure value.
- **The character.** Where a backend has no character controller, `physics` supplies one built on
  the world's shape casts, so `CharacterComponent` means the same in every project. Jolt keeps
  `CharacterVirtual` behind it.
- **Jolt-shaped details move into `physics_jolt`:** clearing and re-applying held forces,
  `LinearCast`, heightfield block padding and the no-collision value. The components keep their
  meaning ("held force", "continuous collision", "no surface at this sample"), and each backend
  maps it.

### 3. Cooked shapes hold neutral geometry

The source asset stays as it is. The cooked shape holds geometry no backend owns, and a backend
may add its own prepared form beside it:

- `CollisionShapeSource` replaces `shapeBlob` with the geometry: hull points for a convex hull;
  vertices, triangles and a material slot per triangle for a mesh. The heightfield resource
  already is a height grid. This is the truth every backend builds its shape from.
- **The cache.** `CollisionShapeSource` may carry one backend's prepared bytes (`cacheBackend`,
  `cache`): Jolt's saved shape state, so loading skips building the hull or the mesh tree. A
  world uses the cache only when `cacheBackend` is its own id and otherwise builds from the
  geometry, so a project that switches backends loads every shape without a recook, only slower
  until it cooks again. The cook key includes the backend id, so the caches of two backends
  never mix.
- The cook builds the geometry itself (hull reduction, welding, degenerate triangles) in
  `physics`, so both backends start from the same points. Backend limits (Box3D hulls take at
  most 128 points, meshes at most 256 material slots) are in `PhysicsFeatures`; the cook reduces
  to the active backend's limit and says so in the log.
- The navigation bake and the editor's outline and thumbnail read the plain triangles, with no
  backend in them.
- A data version bump on the cooked shape; existing cooked shapes recook. Nothing under
  `Content/` changes.

### 4. Plugins

| Plugin | Parts | Provides | Depends on |
|---|---|---|---|
| `physics` | Foundation, Engine, Pipeline, Editor | | the `physics.backend` slot |
| `physics_jolt` | Foundation, Engine | `physics.backend` | |
| `physics_box3d` (experiment) | Foundation, Engine | `physics.backend` | |
| `terrain` | as today | | `physics` |

(Plugin ids are lower case with underscores, so `physics_jolt`, not `physics-jolt`.)

- **The interface stays in the engine (decided 2026-12-07).** `foundation.physics` (`IPhysicsWorld`,
  `IPhysicsBackend`, the registry, the shape and body vocabulary, shapes' geometry and their
  triangles; about 1,100 lines linking only Core) is an engine library, as `ISceneRayQuery` and the
  heightfield are. Backends link it and depend on no plugin; `physics` depends on the slot, so a
  backend loads first. Had the interface moved into `physics`, each backend would depend on
  `physics` and `physics` on the slot: a cycle the host refuses. A project without physics
  carries those types and nothing that runs: no components, no `scene.physics`, no Jolt.
- **`physics`** holds the components, `PhysicsSceneSystem` (over `IPhysicsWorld`), the subsystem,
  `scene.physics`, the scene capabilities it implements, the collision asset and its import
  contributor, the collision shape page, the gizmo, the inspector extras and the settings section.
- **Backends** hold the library (Jolt is vendored under `ThirdParty/JoltPhysics`; it moves into
  `physics_jolt`'s build and its notice stays in `cmake/ThirdPartyNotices.cmake`) and register
  their `IPhysicsBackend` when loaded.
- **Depending on a slot.** `dependsOn` names plugin ids today. It gains slot entries (`{slot:
  "physics.backend"}`): satisfied by whichever enabled plugin provides the slot, loaded before
  the dependent. With none enabled, `physics` is refused with a message saying a backend is
  needed. The editor's plugin list offers the backends beside it.
- **The heightfield resource** is registered by core composition (it is a Foundation resource
  with no physics in it), so terrain and navigation load heightfields with physics off.
- **Terrain** declares `dependsOn: physics` and its scatter tool uses `physics`' exported scene
  system (or an overlap query on a scene capability; either is fine once the dependency is
  declared). This is the first official plugin with a dependency; it gets tests for load order,
  for a refused dependency disabling terrain, and for unloading in reverse order.

### 5. Data and projects

- One data version bump: projects read at older versions enable `physics` and `physics_jolt`
  (`ProjectSettings::kFormerlyBuiltIn`, as particles and terrain did); manifests and import
  settings migrate as in Design 1.
- Seven of the nine samples use physics components (PaperKid, Sky Hopper, Snowline, Lamplight,
  Holdout, Masquerade, Millbrook); each is replayed after the move. Shader Gallery and
  NativeSample have none.
- New Project enables `physics` and `physics_jolt` by default, as it checks AngelScript.

## Order of work

Each step lands on master with its tests and leaves every lane green.

1. **Import contributors.** The registry, the manifest `extras` and the data bump, the plan kind
   by name, and physics' collision moved onto it while physics is still in the engine. This
   removes core's knowledge of physics from import before anything moves.
2. **The backend interface, in the engine.** `IPhysicsBackend` and `IPhysicsWorld` behind
   `PhysicsSceneSystem`, `PhysicsFeatures`, shape handles, 64-bit body ids, and the cooked shape
   as neutral geometry with Jolt's cache beside it. Jolt is the only backend. The physics suites must pass unchanged: that is the proof the
   interface changed nothing.
3. **Slot dependencies** in the manifest and `PluginHost`, with their tests.
4. **The move.** `physics` and `physics_jolt` become plugins; the core imports and links in the
   list above go; the data bump enables them; terrain declares its dependency. clang and
   clang-shared on each commit (a plugin is its own library there).
5. **Box3D, as an experiment.** `physics_box3d`, starting from what its `Features()` reports, on
   a scratch project and then a sample. Whether it becomes official is decided after.

Steps 1 and 2 are worth having even if the move waits.

## Open

1. **The character without a backend controller.** Build it in `physics` from shape casts (one
   behaviour everywhere, more code), or let the component be unsupported on such a backend.
   Box3D has none, only mover building blocks (a mover cast and solve, a ground spring ray) that
   its docs call experimental; slopes, stairs and push strength would be ours, a few hundred lines.
2. **One backend per project, or per platform.** Slots are already per platform; a project could
   run Jolt on desktop and Box3D on the web. Allow it, or require one backend everywhere?
3. **Both backends in one editor at once,** for side-by-side comparison. The slot rule forbids two
   providers; switching the project's backend and replaying is the proposed way to compare.
4. **The Sedulous port.** The Beef side ports this as it ports other engine work; whether it
   takes the backend split or only the move is its session's question to raise.

## Verification

- Step 1: the model importer suite (collision on, off, a manifest keeping extras with physics
  off, migration of an old manifest and old import settings), the import dialog listing
  contributor rows, Integration.Mcp's sample cooks.
- Step 2: Physics.Tests and Engine.Physics.Tests green with only the changes the new ids and shape
  handles force on them; a fake backend in the tests that reports fewer features, to check the
  inspector and script failure paths; a cooked shape built from its geometry with and without the
  cache gives the same contacts; an old cooked shape recooks.
- Step 4: every lane (clang, gcc, clang-shared, wasm, Android, ASAN); every sample opened, cooked
  and played; an export of a project without physics, checked to carry no Jolt symbols.
- How bodies and the character feel is the user's to check in play, on each backend.
