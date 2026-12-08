# Physics

> Status: CURRENT
> Verified: 2026-11-15 @ c18ee48f5
> Track: [[physics-p1]]

Physics in the value-pool component style: rigid bodies, colliders, characters, joints, cooked
collision shapes, a designer collision-group matrix, fixed-timestep stepping with render
interpolation, and real queries + contact events. It is two official plugins over an interface the
engine keeps ([Specs/physics-as-plugins.md](../Specs/physics-as-plugins.md)):

- **`physics`** (`Code/Plugins/Physics`): the components, the scene's world, `scene.physics`, the
  collision assets, physics' part of a model import, and the editor's pages, gizmos and notes. It
  depends on the `physics.backend` slot, so whichever backend the project enables loads first; with
  none, physics is refused, saying a provider is needed.
- **`physics_jolt`** (`Code/Plugins/PhysicsJolt`): the Jolt backend, which provides
  `physics.backend`. Its Engine part registers the backend, in every host, and makes it active.

A project enables both (New Project does; a project written before physics left the engine, at
project data version 20, enables them as it is read). A project that enables neither carries no
components, no `scene.physics` and no Jolt. Terrain depends on physics.

## Modules

- **`foundation.physics`** (`Code/Foundation/Physics`, the engine's) - no backend in it:
  `IPhysicsWorld` and `IPhysicsBackend` with `PhysicsFeatures` (what a backend supports: the
  character, joints by kind, continuous collision, heightfields, planes, hull and slot limits), the
  `PhysicsBackends` registry, `ShapeKind`/`ShapeDesc`, shapes' geometry and the bodies' triangles the
  navigation bake reads. A backend links it and nothing of the physics plugin.
- **`foundation.physics.jolt`** (`physics_jolt`'s Foundation library) - the Jolt backend:
  `PhysicsWorld`, Jolt's cook, bodies, queries, layer/group filtering, contact buffering, temp
  allocation, the job adapter. The only library that links Jolt. `ObjectLayer = (broadphaseLayer <<
  8) | (group & 0x1F)`.
- **`foundation.physics.resource`** (`physics`' Foundation library) - `CollisionShape`, the cooked
  shape product (neutral geometry, with the cooking backend's bytes as a cache) + its runtime
  factory, and `PhysicalMaterial`.
- **`physics.pipeline`** (`physics`' Pipeline part) - the collision-shape / material assets and
  builders, File > New's creators, and physics' part of a model import. A collision shape is cooked
  by the active backend (`IPhysicsBackend::CookConvexHull` / `CookTriangleMesh`, within its limits,
  with its cache), and the backend's id is in the cook key, so changing backends recooks every shape.
- **`engine.physics`** (`physics`' Engine part) - `PhysicsSubsystem` (an `ISceneObserver`;
  interpolation and debug draw), the components and their managers and the per-scene
  `PhysicsSceneSystem`, which owns the scene's world from the active backend (added to every scene
  through `EnginePluginServices`' scene contributions - [[scene-composition]]), fixed-step, and the
  `ScenePhysics` script facade (`scene.physics`). What the active backend lacks is never half made:
  a body or collider of a shape it lacks is left out, a body runs without continuous collision, and a
  character or a joint kind it lacks is not made (its script calls return their failure values);
  each says so in the log (`RigidBodyUnsupported` and its siblings) and in a "Physics backend" note
  in the inspector.
- **`editor.physics`** (`physics`' Editor part) - `CollisionShapePage`, the collision-shape asset
  editor, and the collision-shape thumbnail; and what physics adds to the scene editor
  (`RegisterPhysicsSceneEditor`, through the editor's gizmo providers and inspector extras): the
  collider, character and joint gizmos under Show Colliders, the collision groups section of the
  scene's settings, and the notes under a body with no collider or a component the backend cannot
  run. The scene editor names no physics. (The collision-group matrix grid is `Editor.Scene`'s
  `CollisionMatrixEditor`, a generic grid.)

## Components (value-pool)

- **A moving body (dynamic OR kinematic) needs a CONVEX shape** (box, sphere, capsule, convex
  hull). Jolt's `Shape::MustBeStatic()` names the rest - triangle mesh, plane, heightfield, and
  any compound or decorated shape holding one: no mass, no collision path between two of them,
  and Jolt sets mass properties for every non-static body, so it asserts "Invalid mass" at
  creation (a release build gets a body with no inertia instead). `PhysicsWorld::CreateBody`
  demotes such a body to static with an error, and the scene system names the entity (plane
  and heightfield from the shape kind, a cooked mesh from the collision resource's
  `geometry.convex`). The world reports how a body was made (`PhysicsWorld::MotionOf`, kept as the component's
  `effectiveMotion`) and the subsystem drives it by that, so a demoted body is never moved as a
  kinematic one (`MoveKinematic` refuses a body that is not kinematic). A convex shape degenerate to zero volume (a hull cooked from a flat quad; Jolt refuses
  a zero scale at shape creation) still collides, so it gets the mass of a solid box over its
  bounds and keeps simulating.
- **`RigidBodyComponent`** - `motion` (`MotionKind` Static / Kinematic / Dynamic), the broadphase
  `layer` (`PhysicsLayer` Static / Dynamic / Kinematic / Trigger), the body's own shape (a
  `ShapeKind`: Box / Sphere / Capsule / Plane / Cooked / Heightfield, with the matching params, a
  `Ref<CollisionShape>` for Cooked and a `Ref<Heightfield>` for Heightfield), friction /
  restitution / linear and angular damping, `isTrigger`, `continuousCollision` (Jolt LinearCast),
  `mass` (0 = from density), a `collisionGroup` (`u8`, `[0, 32)`) and an optional
  `Ref<PhysicalMaterial>` that wins over the inline friction and restitution. Runtime control
  (`SetLinearVelocity`, `AddForce`/`AddImpulse`, `Teleport`, ...) is on the world/body surface.
- **`ColliderComponent`** - an extra shape on a descendant entity (the same `ShapeKind` params),
  folded into the nearest ancestor body's compound at start with its offset relative to the body
  (the hierarchy walk stops at nested bodies). One collider component with a kind, not
  per-primitive `BoxShapeComponent` etc.
- **`CharacterComponent`** - Jolt `CharacterVirtual`. Scriptable directly: reflected `move(velocityX,
  velocityZ)` + `jump(speed)` + `launch(speed)` methods (caller-owned velocity). The standard recipe
  moves a grounded character only by its input, so it stands still on a slope; `drive(x, y, z)`
  hands the whole velocity to the script (gravity included) until the next `move`, and the
  read-only `velocity` (the motion over the last step) and `groundNormal` (up in the air) let a
  board or a sled integrate momentum along the ground. `launch` lifts a character into the air
  (where a `jump` waits for the ground); `setPosition`, `grounded` and `positionX/Y/Z` round it out.
  Authored: `radius`, `halfHeight`, `maxSlopeDegrees`, `mass`, `maxStrength`, `stepUp`, `stepDown`.
  A character walking into or out of a trigger raises `TriggerEnter` / `TriggerExit`. It has an
  inner body of its capsule (an internal layer that meets moving bodies, not statics, triggers or
  other characters), so rays, sweeps and overlaps find it and dynamic bodies collide with it;
  characters meet each other through Jolt's character-vs-character check.
- **`JointComponent`** - ONE component with a `JointKind` enum (Fixed / Point / Hinge / Slider /
  Distance) referencing a second entity; `motorEnabled` + `motorTargetVelocity` + `motorLimit`
  motors are actually applied. Deviation: one joint component with a kind, not five component types;
  a nil target binds to the nearest ancestor body.
- **Removal** - a removed or destroyed body, character or joint leaves the world: the component
  managers hand its id to the scene's `PhysicsSceneSystem` (`IPhysicsReleaser`), which drops it at
  its next reconcile (joints first).

## Scene settings, layers + groups

Per-scene (the `PhysicsSceneSettings` block, the Scene tab's Physics section, saved with the scene
- NOT project settings): `gravity` (`Float3`), `collisionSteps`, the collision-group `groupNames` +
`groupCollides` matrix (up to 32 named groups, NxN mask), and a `debugDraw` toggle. Two-level
filtering: a fixed semantic broadphase layer in the high byte x the designer group in the low byte.
Queries take a group mask, and it is actually applied.

## Stepping + interpolation

The per-scene fixed-update lane (`PhysicsSceneSystem::OnFixedUpdate(fixedDeltaTime)`) runs 0..N
times per frame off the runtime accumulator. Per fixed step: kinematic bodies take scene transforms via `MoveKinematic`
(velocity-correct), the coalesced world update runs, the contact buffer drains to events, and
dynamic poses are saved as `prev`/`curr`. Every RENDER frame `ApplyInterpolation(alpha)` writes scene
transforms as `lerp(prev, curr, alpha)` + `Slerp` on rotation (scale untouched), so gameplay reads
the smoothed pose. `Teleport` snaps both poses (no ghost lerp). Transform ownership: dynamic = physics
owns pos/rot; kinematic = scene owns; static = immutable while simulating.

## Queries + events

Ray casts, sweeps, and overlaps carry REAL surface normals, body handle, entity, and
distance/fraction. A ray or sweep that starts inside a body passes out of it without a hit (a
character's probe from inside its own capsule); point and overlap queries report what contains or
overlaps them. Contacts are per body pair (a compound's children touching one body are one
contact), and a pair whose bodies fall asleep touching stays in contact until they wake apart; a
sensor's pair ends as `TriggerExit`. Contact/trigger events are appended to a lock-free buffer on Jolt worker threads
(entity ids packed in body user data - O(1) reverse mapping, no re-entry into Jolt) with an overflow
counter surfaced as a warning, then posted on the main thread after the step as entity events to
the scene (`contactBegin`, `contactEnd`, `triggerEnter`, `triggerExit`, to each side's entity),
which the scene's behavior system hears as `on<Name>`. Contact data (relative velocity,
combined friction/restitution) comes from Jolt's manifold.

Two scene capabilities let systems that do not depend on physics use it: the rigid body manager is
an `IStaticGeometrySource` (the static, non-trigger bodies' world triangles, which the navigation
bake reads) and `ISceneEntityBounds`, and `PhysicsSceneSystem` is an `ISceneRayQuery` (rays
against solid bodies, triggers never; foot IK finds the ground through it).

## Resources + cooking

- **`CollisionShape`** (cooked product) - `ConvexHull` or `TriangleMesh` cooked from a source model.
  It holds the geometry in no backend's terms (a hull's corners and its faces as triangles; a
  mesh's vertices, triangles with no area left out, and a material slot per triangle) and Jolt's
  `SaveBinaryState` bytes as a cache, named by `cacheBackend`. A world loads the cache when its
  backend made it and builds from the geometry otherwise (or when the cache does not load). The
  outline the gizmo, the page and the thumbnail draw is the geometry's triangles. The scene system
  prepares one world shape per collision shape resource (`PhysicsWorld::CreateShape`) and every
  collider naming it uses that handle; the world builds convex shapes at unit density and scales
  each body's mass and inertia to its own density, so a shared shape is never changed for one
  body. (Convex
  decomposition is NOT built - see backlog.)
- **`PhysicalMaterial`** (cooked product) - friction / restitution with combine modes, density, and a
  gameplay `tag`, applied through Jolt's combine callbacks.
- Both resolve through `resource::Ref` and stage into paks; the player needs zero cooking code.

## Editor

`CollisionShapePage` edits the collision-shape asset (cook type + params). Model import reaches
physics through contributors (`modelimporter`'s `IModelImportContributor` and `scene.pipeline`'s
`IModelSceneContributor`, registered by `RegisterPhysicsModelContributors`, under the id
`physics.collision`): physics adds the "Generate collision" and "Convex collision" settings and the
Collision kind of part to a model's import, makes a collision shape per static mesh, records each in
the manifest's `extras`, and gives the generated prefab a collider per shape and a static body on its
root. Model import names no physics itself; without the contributor registered a model imports
without collision, and the records a manifest already has are kept. The collision-group matrix is a grid
editor in the inspector (`Editor.Scene`'s `CollisionMatrixEditor`, covered by
`Editor.Scene.Tests/ScenePageTests`).
Component gizmos draw the shape wires.

## Script facade

`scene.physics` - a reflected, backend-neutral scene-bound value handle, a property of the scene:
queries (`rayCast`, `sphereCast`, `nearestOverlap`, `overlapSphere`, by `Float3` or separate
numbers, each with an optional group mask; `rayCast` and `sphereCast` also take an entity whose
bodies to pass over after the mask; a hit is a `RayCastHit` with `hit`, `distance`,
`position`, `normal`, `surface`, `entity()`, `material()`, `impulse(x, y, z)`), gravity
(`setGravity`, `gravity`, `gravityY`), `bodyCount`, the character verbs by entity
(`moveCharacter`, `jumpCharacter`, `launchCharacter`, `setCharacterPosition`,
`isCharacterGrounded`), and the body ops keyed by entity:
`applyImpulse`, `setVelocity` / `velocity`, and `setForce`, a HELD force applied every fixed step
until set again (Jolt clears a force after each step and behaviors run per frame, so a per-frame
AddForce would land on whichever step came next, or none). An impulse or velocity given to a body
not built yet (a prefab spawned this frame) waits on the component for its creation; queues and
held forces are run-scoped. Physics ops that need world context are keyed on the scene handle
(the component data cannot reach the world); per-character control is on `CharacterComponent`
directly. Certified on AngelScript and Luau (`Engine.Script.Tests/ScriptSceneTests`); the body
ops natively in `Physics.Engine.Tests/PhysicsSceneTests`.

## Portability

Jolt compiles to WASM (single-threaded job fallback via the adapter seam) and ARM/NEON.
Cross-platform determinism is explicitly NOT pursued (revisit only if lockstep networking appears).

## Deferred

Parked, deliberate (convex decomposition / V-HACD, gravity volumes, `JPH_DEBUG_RENDERER` wiring,
per-world job-pool consolidation): `Documentation/Archive/physics-followups-history.md`.

---

Design rationale (the reference survey - ezEngine / Godot / Flax and others - the no-abstraction-
theater call, the layer-model choice, the deviations and their reasons) is in
`Documentation/Archive/physics-design-history.md`.
