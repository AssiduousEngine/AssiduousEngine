// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

/// Engine::Render - the `:components` partition.
///
/// The render-facing scene components and their managers: the scene-coupled side of the
/// renderer (foundation.render itself stays scene-agnostic). A MeshComponent references a
/// mesh and material to draw at its entity's transform; a CameraComponent describes a
/// view frustum (its view comes from the entity's world transform). The RenderSubsystem
/// declares these managers for the scene composition; extraction (:extract) reads
/// them into a render::ExtractedScene that gets pushed to the renderer.

module;
#include "Core/Prelude.h"
#include "Core/Reflection/Reflect.h" // RTTI_OBJECT (the profile products)
#include "Core/Log/Log.h"               // an older post block's antialiasing, now the quality level's

export module engine.render:components;

import foundation.core;
import foundation.resource;
import foundation.scene;
import foundation.geometry;
import foundation.materials;
import foundation.rhi; // rhi::TextureView (a SpriteComponent references a texture to draw)
import foundation.texture.resource; // texture::Texture (cooked product behind sprite and decal texture refs)
import foundation.sprites;          // sprites::SpriteClipEvent (the events an animator passes)
import foundation.sprites.resource; // sprites::SpriteAtlas (the frames a sprite draws)
import foundation.render; // SkySnapshot, SkyMode (snapshot layer; render.subsystem depends on render)
import foundation.script.facades; // script::Entity, Scene and CurrentRunResources (the SceneRender handle)

using namespace foundation::core;
using namespace foundation;
using namespace foundation::render;
namespace geometry = foundation::geometry;
namespace materials = foundation::materials;
namespace rhi = foundation::rhi;
namespace texture = foundation::texture;

export namespace engine::render
{
    // Foundation alias (sibling engine::scene would otherwise shadow foundation::scene).
    namespace scene = foundation::scene;

    // What to draw at an entity: a mesh and the material to draw it with. Resource refs
    // (resource::Ref): a serialized Guid resolved through the ResourceManager's proxy handles
    // (hot reload swaps the product behind every holder), or a direct RefPtr for code-created
    // meshes (samples, procedural content; the direct object wins and is never serialized).
    // `color` is a per-instance tint (multiplied into the shaded color), distinct per entity even
    // when many share one mesh and material, so it rides the per-instance data path.
    struct MeshComponent
    {
        foundation::resource::Ref<geometry::StaticMesh> mesh;
        // The material list, indexed by SubMesh::materialIndex. Slot 0 doubles as the whole-mesh
        // material: single-material meshes hold one entry, and a submesh whose index is out of
        // range (or whose slot is unresolved) falls back to slot 0. Serialized identity lives in
        // `materials`; `materialCache` is the raw-pointer view extraction refreshes from the ref
        // proxies every frame, so late cooks and hot reloads heal live (a snapshot taken once at
        // resolve would pin pre-cook nulls), and the renderer stays resource-agnostic.
        Array<foundation::resource::Ref<materials::Material>> materials;
        // mutable: extraction refreshes it as it reads the component, which is no change to it.
        mutable Array<RefPtr<materials::Material>> materialCache; // runtime-only; refreshed at extract
        Color color = Color{1.0f, 1.0f, 1.0f, 1.0f};
        bool visible = true;
        // How far the mesh is faded out, 0 (solid) to 1 (gone), drawn as a screen-door dither: a
        // cutaway wall between the camera and the player. Only its camera pixels thin out; it still
        // casts its whole shadow, so the room behind a cut-away wall stays as dark as it was.
        f32 fade = 0.0f;
        // Whether it casts a shadow (the sun's cascades and the local lights'). Off for what should
        // light up but darken nothing: a ghost, a glow card, a mesh under the floor of a cutaway.
        bool castShadows = true;
        // Material properties set for this mesh alone (runtime, not saved): its material in a slot
        // drawn with one of its own carrying them (a glow, a tint, a flash), the shared material
        // untouched. `materialOverrideVersion` changes with them, so the renderer re-applies.
        Array<foundation::render::MaterialPropertyOverride> materialOverrides;
        u32 materialOverrideVersion = 0;
        // Set (or replace) a property's value in `slot`; `size` is the property's: 4 for a float, 8
        // for a Float2, 12 for a Float3, 16 for a Float4.
        void SetMaterialProperty(u32 slot, StringView name, Float4 value, u32 size)
        {
            ++materialOverrideVersion;
            for (foundation::render::MaterialPropertyOverride& o : materialOverrides)
            {
                if (o.slot == slot && o.name == name)
                {
                    o.value = value;
                    o.size = size;
                    return;
                }
            }
            foundation::render::MaterialPropertyOverride o;
            o.slot = slot;
            o.size = size;
            o.value = value;
            o.name = String(name);
            materialOverrides.PushBack(Move(o));
        }
        // The value set for a property in `slot` for this mesh alone; false when none is.
        [[nodiscard]] bool FindMaterialProperty(u32 slot, StringView name, Float4& value) const
        {
            for (const foundation::render::MaterialPropertyOverride& o : materialOverrides)
            {
                if (o.slot == slot && o.name == name)
                {
                    value = o.value;
                    return true;
                }
            }
            return false;
        }
        // Back to the material's own value; false if it was not set.
        bool ClearMaterialProperty(u32 slot, StringView name)
        {
            for (usize i = 0; i < materialOverrides.Size(); ++i)
            {
                if (materialOverrides[i].slot == slot && materialOverrides[i].name == name)
                {
                    materialOverrides.RemoveAt(i);
                    ++materialOverrideVersion;
                    return true;
                }
            }
            return false;
        }
        // Slot-0 conveniences for runtime code (samples, spawners): refs and raw objects both fit
        // (resource::Ref adopts direct pointers).
        void SetMaterial(const RefPtr<materials::Material>& m)
        {
            materials.Clear();
            materials.PushBack(foundation::resource::Ref<materials::Material>(m));
        }
        void SetMaterials(const Array<RefPtr<materials::Material>>& list)
        {
            materials.Clear();
            for (const RefPtr<materials::Material>& m : list)
            {
                materials.PushBack(foundation::resource::Ref<materials::Material>(m));
            }
        }

        // GPU skinning is not held here: extraction asks the system that poses the mesh for its
        // palette (scene::FindSkinningPalette), so a mesh never points into an animator that went.

        // LOD knobs. lodBias > 0 switches coarser sooner (each unit halves the
        // effective screen coverage; negative holds detail longer). forceLod pins one
        // level for debugging or cinematics (-1 is automatic; clamped to the chain).
        // Copied into MeshRenderData at extraction; selection is per view in the renderer.
        f32 lodBias = 0.0f;
        i32 forceLod = -1;
    };

    // An instanced mesh ("MultiMesh"): one shared mesh and material drawn at N per-instance transforms
    // that live (on the GPU) in a persistent buffer owned by the renderer. Its per-frame CPU cost is O(1)
    // in the instance count: the set is extracted as one render item, culled as one merged AABB, and drawn
    // once per pass (depth, forward and every shadow cascade read the same buffer). Use it for static
    // crowds and scatter (foliage, props, debris); the per-entity MeshComponent stays for genuinely
    // dynamic objects. `instances` is the CPU source of truth; every mutator bumps `version`, and the
    // renderer re-uploads the GPU buffer (and extraction recomputes the merged bounds) only when the
    // version changes.
    struct InstancedMeshComponent
    {
        foundation::resource::Ref<geometry::StaticMesh> mesh;
        // The material list, indexed by SubMesh::materialIndex, as MeshComponent's: slot 0 doubles as
        // the whole-mesh material, so a single-material mesh holds one entry, and a multi-material one
        // (a character of several parts) one per slot. Saved and edited like a mesh's; `materialCache`
        // is the raw view extraction refreshes from the refs each frame (runtime-only).
        Array<foundation::resource::Ref<materials::Material>> materials;
        mutable Array<RefPtr<materials::Material>> materialCache; // a cache extraction refreshes as it reads
        // Seed one identity instance so a freshly added component (editor workflow) renders its mesh
        // at the entity's transform immediately; authored sets replace it (SetInstances, load).
        InstancedMeshComponent() { instances.PushBack(Float4x4::Identity()); }
        // One material for the whole mesh (native code's common case).
        void SetMaterial(const RefPtr<materials::Material>& material)
        {
            materials.Resize(1);
            materials[0] = material;
        }
        // Per-instance transforms, entity-relative: instance i draws at instances[i] * entityWorld,
        // so moving the owning entity moves the whole set (extraction composes and caches the world
        // array, so a set on an unmoved entity is not recomposed each frame).
        Array<Float4x4> instances;
        Color color = Color{1.0f, 1.0f, 1.0f, 1.0f}; // shared tint (used when `tints` is empty)
        // Optional per-instance tint (parallel to `instances`): when its size matches, each instance uses its
        // own tint; otherwise `color` covers all. Read at upload, so set it before SetInstances (which bumps version).
        Array<Color> tints;
        bool visible = true;
        bool castShadows = true; // as a mesh's: off, no instance of the set casts a shadow

        // GPU-skinned crowds: a shared pose pool of `poseCount` skinning palettes (each `boneCount` matrices),
        // set per frame by the InstancedSkinningComponent companion (engine.animation). When posePool is
        // non-null the set draws skinned, and instance i uses pose (i % poseCount), so N animated instances
        // cost only M = poseCount palette computes, not N. Borrowed (valid for the frame it's set); null means
        // the set draws static. The mesh must be a skinned mesh (one with a skin stream).
        const Float4x4* posePool = nullptr;
        const Float4x4* prevPosePool =
            nullptr;       // last frame's palettes (per-bone motion vectors); null reuses the current ones
        u32 poseCount = 0; // M unique phase buckets
        u32 boneCount = 0; // bones per palette

        // Pose-selection policy for the shared pool (see render::PoseAssignment). The default, Hashed,
        // scatters each instance to an unrelated pose (an independent-agent crowd). Set Explicit and fill
        // `poseIndices` (parallel to `instances`, values in [0,poseCount)) for layout-aware looks the
        // renderer can't derive from the flat index: columns, spatial clusters, gameplay. Explicit with an
        // empty or mismatched array falls back to Hashed. Not a mutator (it doesn't bump version: it's read
        // each frame during the offsets fill, not uploaded to the instance buffer).
        PoseAssignment poseAssignment = PoseAssignment::Hashed;
        Array<u32> poseIndices;
        // A clip per instance (parallel to `instances`) when the pool holds several clips (an
        // InstancedSkinningComponent with a clip list): the clip picks its block of poses, the policy
        // the phase in it. Empty or mismatched puts every instance on clip 0. Read each frame, like
        // poseIndices: not a mutator. `posesPerClip` is set with the pool (runtime).
        Array<u32> instanceClips;
        u32 posesPerClip = 0;

        // Change counter: bumped by every mutator so the renderer knows to re-upload and extraction knows to
        // recompute the merged bounds. Starts at 1 so the first extract (uploadedVersion 0) always uploads.
        u32 version = 1;
        // Composed world-space transforms (instances[i] * entityWorld), rebuilt by extraction when the
        // authored set or the entity's world matrix changed; `composedVersion` is what the renderer
        // sees, so an entity move re-uploads the GPU buffer like any other mutation. Runtime-only.
        Array<Float4x4> worldTransforms;
        // `tints` decoded to linear for the renderer (authored colours are sRGB), rebuilt with
        // `worldTransforms` since the renderer reads tints at the same upload. Runtime-only.
        Array<Color> linearTints;
        Float4x4 composedEntityWorld = Float4x4::Identity();
        u32 composedFromVersion = 0; // authored `version` the cache was built from (0: never)
        u32 composedVersion = 0;     // bumped on every recompose (renderer upload key)
        // Cached merged world-space bounds (center and sphere radius), recomputed at extraction when
        // `boundsVersion != composedVersion`. Lets a static set skip the O(N) bounds pass every frame.
        Float3 cachedCenter = Float3{0, 0, 0};
        f32 cachedRadius = 0.0f;
        u32 boundsVersion = 0;
        // Its InstanceMemberComponents this frame (world transforms and clips), gathered by
        // extraction and drawn after the authored instances; never saved. `drawTransforms`,
        // `drawClips` and `drawTints` are the authored and member lists together, when there are
        // members. Runtime-only; mutable, as extraction gathers the member lists while it reads.
        mutable Array<Float4x4> memberWorld;
        mutable Array<u32> memberClips;
        mutable Array<Color> memberTints; // linear
        Array<Float4x4> drawTransforms;
        Array<u32> drawClips;
        Array<Color> drawTints;

        [[nodiscard]] u32 Count() const noexcept { return static_cast<u32>(instances.Size()); }

        // Replace the whole set in one shot (the fast path for static content): a single version bump.
        void SetInstances(Span<const Float4x4> xf)
        {
            instances.Resize(xf.Size());
            if (!xf.IsEmpty())
            {
                MemCopy(instances.Data(), xf.Data(), xf.Size() * sizeof(Float4x4));
            }
            ++version;
        }
        void Add(const Float4x4& m)
        {
            instances.PushBack(m);
            ++version;
        }
        void SetInstance(u32 i, const Float4x4& m)
        {
            if (i < instances.Size())
            {
                instances[i] = m;
                ++version;
            }
        }
        void Reserve(u32 n) { instances.Reserve(n); }
        void Clear()
        {
            instances.Clear();
            ++version;
        }
    };

    // How a camera maps view space to the screen.
    enum class CameraProjection : u32
    {
        Perspective = 0,  // a frustum widening with depth (fovYRadians)
        Orthographic = 1, // a box of fixed size (orthoHeight): a top-down map, an isometric view
    };

    // How what a camera draws after the tone map (world space sprites, interface and particles,
    // and the scene's GUI canvases) blends onto the image.
    enum class PostTonemapBlending : u32
    {
        // In linear light, as the scene is lit: a half transparent white over black shows as a
        // light grey (73%), and soft edges look heavier on a dark background.
        Linear = 0,
        // On the values the screen stores, as a browser composites a page: a half transparent
        // white over black shows as a 50% grey, so interface art matches what its editor showed.
        Encoded = 1,
    };

    // A camera frustum. The view transform is the inverse of the entity's world matrix;
    // these fields define the projection. `primary` marks the camera the renderer uses.
    // `clearColor` is the backdrop the view is cleared to (per camera); it defaults to the
    // cornflower sentinel.
    struct CameraComponent
    {
        f32 fovYRadians = 1.04719755f; // 60 degrees
        f32 aspect = 16.0f / 9.0f;
        f32 nearZ = 0.1f;
        f32 farZ = 1000.0f;
        Color clearColor = Color{0.392f, 0.584f, 0.929f, 1.0f}; // cornflower sentinel
        bool primary = true;
        CameraProjection projection = CameraProjection::Perspective;
        f32 orthoHeight = 10.0f; // Orthographic: the world-space height the view spans
        // A camera with a target renders into that texture (a render texture asset) instead of
        // the screen, every `targetInterval` frames; it is never the screen camera, `primary` or
        // not. A texture made at run time is assigned straight to the Ref and is never saved.
        foundation::resource::Ref<texture::Texture> target;
        u32 targetInterval = 1;
        // How what this camera draws after the tone map blends: in linear light, or on the stored
        // (sRGB encoded) values, as a browser does. A render texture target blends linear.
        PostTonemapBlending postTonemapBlending = PostTonemapBlending::Linear;

        [[nodiscard]] bool HasTarget() const noexcept
        {
            return !target.id.IsNil() || target.Get() != nullptr;
        }
    };

    // The projection matrix of `camera` at `aspect` (width over height). The one place a camera's
    // fields become a matrix: the renderer's camera pick and the editor's camera preview both
    // build through it, so the preview frames what the game draws.
    // The camera's clip planes as drawn: a perspective near plane in front of the eye, and a far
    // plane past the near one. Authored values are not trusted (an inspector or a script can set
    // nearZ 0 or farZ below nearZ), and either would make the projection divide by zero.
    struct CameraClipPlanes
    {
        f32 nearZ = 0.1f;
        f32 farZ = 1000.0f;
    };
    [[nodiscard]] inline CameraClipPlanes ClipPlanesOf(const CameraComponent& camera) noexcept
    {
        constexpr f32 kMinNear = 1.0e-3f;
        constexpr f32 kMinDepth = 1.0e-3f;
        CameraClipPlanes planes;
        planes.nearZ = IsFinite(camera.nearZ) ? camera.nearZ : 0.1f;
        if (camera.projection != CameraProjection::Orthographic)
        {
            planes.nearZ = Max(planes.nearZ, kMinNear);
        }
        planes.farZ = IsFinite(camera.farZ) ? camera.farZ : planes.nearZ + 1000.0f;
        planes.farZ = Max(planes.farZ, planes.nearZ + kMinDepth);
        return planes;
    }

    [[nodiscard]] inline Float4x4 MakeCameraProjection(const CameraComponent& camera, f32 aspect)
    {
        const CameraClipPlanes planes = ClipPlanesOf(camera);
        const f32 safeAspect = (IsFinite(aspect) && aspect > 0.0f) ? aspect : 1.0f;
        if (camera.projection == CameraProjection::Orthographic)
        {
            const f32 height = IsFinite(camera.orthoHeight) ? Max(camera.orthoHeight, 1.0e-4f) : 10.0f;
            return Float4x4::OrthographicRH(height * safeAspect, height, planes.nearZ, planes.farZ);
        }
        // A field of view inside (0, pi): 0 and pi have no finite tangent.
        constexpr f32 kMinFov = 1.0e-3f;
        const f32 fov = IsFinite(camera.fovYRadians) ? Clamp(camera.fovYRadians, kMinFov, kPi - kMinFov)
                                                     : 1.04719755f;
        return Float4x4::PerspectiveFovRH(fov, safeAspect, planes.nearZ, planes.farZ);
    }

    // A light on an entity. Directional uses the entity's forward (-Z); Point and Spot use its world
    // position (and range). Extraction packs these into render::GpuLight shading inputs.
    enum class LightType : u32
    {
        Directional = 0,
        Point = 1,
        Spot = 2
    };

    // How a spot or point light's shadow updates. Realtime re-renders every
    // frame (the default). Static renders into the cached atlas layer, redrawn when the light moves or
    // changes, and where a caster moves, appears or goes (a figure walking, a door swinging) within its
    // reach. Cheap for scenes that mostly stand still.
    enum class ShadowUpdateMode : u32
    {
        Realtime = 0,
        Static = 1
    };

    struct LightComponent
    {
        LightType type = LightType::Directional;
        Color color = Color{1.0f, 1.0f, 1.0f, 1.0f};
        f32 intensity = 1.0f;
        f32 range = 10.0f;     // point/spot falloff distance
        f32 innerAngle = 0.5f; // spot cone inner half-angle (radians)
        f32 outerAngle = 0.6f; // spot cone outer half-angle (radians)
        ShadowUpdateMode shadowUpdate =
            ShadowUpdateMode::Realtime; // spot/point shadow caching
        bool enabled = true;
        bool castsShadows = false; // shadow caster
        // The shadow's tuning, shown while castsShadows: the depth-compare bias as a scale of the
        // light type's default (1 is the default; the sun's and a local light's depths are in different
        // spaces), the normal offset in shadow texels (what keeps a wall the light grazes from
        // shadowing itself), and how dark the shadow gets (1 is full, 0 none).
        f32 shadowDepthBiasScale = 1.0f;
        f32 shadowNormalBias = foundation::render::kShadowBiasDefaultsNormalBias;
        f32 shadowStrength = 1.0f;
    };

    // A textured billboard on an entity, drawn at the entity's world position, sized in world units,
    // facing the camera (or world-aligned). `texture` is borrowed: the app or resource owns it and must keep
    // it alive while the component is attached. Extraction reads this into a render::SpriteRenderData.
    // How a sprite billboard orients itself (mirrors the shader's orientation mode).
    enum class SpriteOrientation : u32
    {
        CameraFacing = 0,   // full billboard: always faces the camera
        CameraFacingY = 1,  // rotates about world-Y only (trees, characters)
        WorldAligned = 2,   // fixed world XY plane (decal-like flat art)
        EntityOriented = 3, // the entity's world right and up axes: turns with it (signs, panels)
    };

    // How a sprite meets what is behind it.
    enum class SpriteBlend : u32
    {
        Alpha = 0,      // drawn over, by its alpha
        Additive = 1,   // added, weighted by its alpha: a glow
        Distortion = 2, // draws no colour: it moves the picture behind it, as its distortion settings say
    };

    // A textured billboard drawn at the entity: a whole texture sized in world units, or a named
    // frame of a sprite atlas, sized by the atlas's pixels per unit. The pivot is the point of the
    // picture that sits on the entity.
    struct SpriteComponent
    {
        rhi::TextureViewHandle texture{}; // runtime override (samples, procedural content); wins over textureAsset
        foundation::resource::Ref<texture::Texture>
            textureAsset; // cooked texture (editor picker, serialized)
        // A sprite atlas: with a frame named, the frame is drawn instead of the texture.
        foundation::resource::Ref<foundation::sprites::SpriteAtlas> atlas;
        String frame;                     // the atlas frame drawn, which a sprite animator sets as its clip plays
        Float2 size = Float2{1.0f, 1.0f}; // world-unit width and height; for an atlas frame, a scale on its own size
        // The point of the picture on the entity, from (0, 0) its bottom left to (1, 1) its top
        // right: (0.5, 0) stands a character on its feet. For an atlas frame, a point of the frame
        // before trimming, so every frame of a clip keeps it in place.
        Float2 pivot = Float2{0.5f, 0.5f};
        Float4 uvRect = Float4{0.0f, 0.0f, 1.0f,
                               1.0f}; // the texture's sub-rect (u, v, w, h); the whole texture by default, an atlas frame sets its own
        Color tint = Color{1.0f, 1.0f, 1.0f, 1.0f};
        SpriteOrientation orientation = SpriteOrientation::CameraFacing;
        // A turn of the picture about the quad's normal, in radians, counter clockwise as seen from
        // the front. Every orientation takes it, so a camera facing sprite turns while it still
        // faces the camera.
        f32 roll = 0.0f;
        // Over by alpha, added (a glow), or a distortion, which draws no colour and moves the
        // picture behind it.
        SpriteBlend blend = SpriteBlend::Alpha;
        // Where a distortion's offset comes from: the picture read as an offset map, a ring or a swirl.
        materials::DistortionShape distortionShape = materials::DistortionShape::Texture;
        // How far the picture behind appears to move, in world units on the sprite, at the shape's
        // strongest. Negative pulls the other way.
        f32 distortionStrength = 0.1f;
        Float2 distortionScroll = Float2{0.0f, 0.0f}; // texture coordinates per second the offset map slides by
        f32 distortionRadius = 0.5f; // a ring's centre line, from the sprite's centre (0) to its edge (1)
        f32 distortionWidth = 0.25f; // a ring's width either side of its centre line, in the same units
        // Drawn after tonemap, in its authored colours (world UI, pixel art). Still hidden behind the
        // scene, but sorted only among the other sprites drawn after it.
        bool postTonemap = false;
        bool visible = true;
    };

    // A screen-space projected decal on an entity: sprays `texture` onto whatever surface is under its
    // oriented box. The box projects along the entity's local +Z; `size` is the box extents (x,y = the
    // footprint, z = how far along the projection axis it reaches). Orient the entity so local +Z points
    // into the surface (e.g. rotate so +Z points down to project onto a floor). `texture` is borrowed.
    struct DecalComponent
    {
        rhi::TextureViewHandle texture{}; // runtime override (samples, procedural content); wins over textureAsset
        foundation::resource::Ref<texture::Texture>
            textureAsset; // cooked texture (editor picker, serialized)
        Float3 size = Float3{1.0f, 1.0f, 1.0f};
        Color color = Color{1.0f, 1.0f, 1.0f, 1.0f};
        f32 fadeStart = 0.0f; // angle-fade start (radians)
        f32 fadeEnd = 1.30f;  // angle-fade end (radians ~75deg)
        bool visible = true;
    };

    // A local reflection probe: captures the scene into a cubemap from the entity's world position and gives
    // parallax-corrected specular reflections to surfaces inside its box volume. The box (world-axis-aligned,
    // from `halfExtents`) is both the influence volume and the parallax proxy; `blendDistance` softens the
    // influence toward the box edge so overlapping probes blend without a seam. `update` selects the capture
    // cadence (ProbeUpdateMode, from the snapshot layer). Extraction reads this into a render::ReflectionProbe.
    struct ReflectionProbeComponent
    {
        Float3 halfExtents =
            Float3{5.0f, 5.0f, 5.0f}; // box influence and proxy half-extents (world units)
        f32 blendDistance = 1.0f;     // soft falloff width inward from the box edge
        f32 intensity = 1.0f;         // reflection multiplier
        u32 priority = 0;             // tie-break when volumes overlap (higher wins)
        ProbeUpdateMode update = ProbeUpdateMode::Static;
        bool parallax = true; // box-project the reflection ray (rather than an infinite env)
        bool enabled = true;
        // Runtime: capture requests made so far (never serialized). A Manual probe captures only
        // when asked; any probe recaptures once when asked (after its room changed).
        u32 captureRequests = 0;
        void capture() { ++captureRequests; }
    };

    // MeshComponent persists (scene round-trip): refs serialize their Guids; the direct
    // pointers and per-frame skinning state never touch disk.
    inline void Serialize(ISerializer& ar, MeshComponent& c)
    {
        foundation::core::Serialize(ar, "mesh", c.mesh);
        foundation::core::Serialize(ar, "materials", c.materials);
        foundation::core::Serialize(ar, "color", c.color);
        foundation::core::Serialize(ar, "visible", c.visible);
        foundation::core::Serialize(ar, "fade", c.fade);
        foundation::core::Serialize(ar, "lodBias", c.lodBias);
        foundation::core::Serialize(ar, "forceLod", c.forceLod);
        // Data version 6. An older record has no switch: its mesh casts, as every mesh did.
        if (ar.Mode() == SerializeMode::Write || ar.Version() >= 6)
        {
            foundation::core::Serialize(ar, "castShadows", c.castShadows);
        }
    }

    inline void ResolveResources(foundation::resource::ResourceManager& manager, MeshComponent& c)
    {
        c.mesh.Bind(manager);
        for (foundation::resource::Ref<materials::Material>& r : c.materials)
        {
            r.Bind(manager);
        }
        // materialCache is refreshed at extract time (per frame, through the proxies); resolve
        // only attaches the bindings.
    }

    // Measures its entities for the scene (ISceneEntityBounds): a mesh's bounds through the
    // entity's world matrix, once the mesh is loaded. Answers rays against its meshes' triangles
    // (ISceneSurfaceQuery; a skinned mesh in its bind pose, the pose its CPU vertices hold).
    class MeshComponentManager final : public scene::SerializableComponentManager<MeshComponent>,
                                       public scene::ISceneEntityBounds,
                                       public scene::ISceneSurfaceQuery
    {
    public:
        MeshComponentManager() : scene::SerializableComponentManager<MeshComponent>(u8"mesh") {}
        [[nodiscard]] scene::ISceneEntityBounds* AsEntityBounds() noexcept override { return this; }
        [[nodiscard]] bool EntityBounds(scene::Scene& scene, scene::EntityHandle entity, AABB& out) override;
        [[nodiscard]] scene::ISceneSurfaceQuery* AsSurfaceQuery() noexcept override { return this; }
        // The material the entity's mesh draws `slot` with; null for no mesh, no such slot, or one
        // not loaded yet.
        [[nodiscard]] materials::Material* MaterialIn(scene::EntityHandle entity, i32 slot) const
        {
            const MeshComponent* mesh = Get(entity);
            if (mesh == nullptr || slot < 0 || static_cast<usize>(slot) >= mesh->materials.Size())
            {
                return nullptr;
            }
            return mesh->materials[static_cast<usize>(slot)].Get();
        }
        [[nodiscard]] bool RaycastSurface(scene::Scene& scene, Float3 origin, Float3 direction, f32 maxDistance,
                                          const Function<bool(scene::EntityHandle)>& accept,
                                          scene::SceneSurfaceHit& out) override;
    };
    // Data-only components persist (scene round-trip and full destroy-undo restore: a destroyed
    // entity's components are snapshotted through serializable managers only).
    inline void Serialize(ISerializer& ar, LightComponent& c)
    {
        u8 type = static_cast<u8>(c.type);
        u8 shadowUpdate = static_cast<u8>(c.shadowUpdate);
        foundation::core::Serialize(ar, "type", type);
        foundation::core::Serialize(ar, "color", c.color);
        foundation::core::Serialize(ar, "intensity", c.intensity);
        foundation::core::Serialize(ar, "range", c.range);
        foundation::core::Serialize(ar, "innerAngle", c.innerAngle);
        foundation::core::Serialize(ar, "outerAngle", c.outerAngle);
        foundation::core::Serialize(ar, "shadowUpdate", shadowUpdate);
        foundation::core::Serialize(ar, "enabled", c.enabled);
        foundation::core::Serialize(ar, "castsShadows", c.castsShadows);
        foundation::core::Serialize(ar, "shadowDepthBiasScale", c.shadowDepthBiasScale);
        foundation::core::Serialize(ar, "shadowNormalBias", c.shadowNormalBias);
        foundation::core::Serialize(ar, "shadowStrength", c.shadowStrength);
        c.type = static_cast<LightType>(type);
        c.shadowUpdate = static_cast<ShadowUpdateMode>(shadowUpdate);
    }

    inline void Serialize(ISerializer& ar, CameraComponent& c)
    {
        foundation::core::Serialize(ar, "fovYRadians", c.fovYRadians);
        foundation::core::Serialize(ar, "aspect", c.aspect);
        foundation::core::Serialize(ar, "nearZ", c.nearZ);
        foundation::core::Serialize(ar, "farZ", c.farZ);
        foundation::core::Serialize(ar, "clearColor", c.clearColor);
        foundation::core::Serialize(ar, "primary", c.primary);
        u8 projection = static_cast<u8>(c.projection);
        foundation::core::Serialize(ar, "projection", projection);
        foundation::core::Serialize(ar, "orthoHeight", c.orthoHeight);
        foundation::core::Serialize(ar, "target", c.target);
        foundation::core::Serialize(ar, "targetInterval", c.targetInterval);
        c.projection = static_cast<CameraProjection>(projection);
        if (ar.Mode() == SerializeMode::Write || ar.Version() >= 3) // older records blend linear
        {
            u8 blending = static_cast<u8>(c.postTonemapBlending);
            foundation::core::Serialize(ar, "postTonemapBlending", blending);
            c.postTonemapBlending = static_cast<PostTonemapBlending>(blending);
        }
    }
    inline void ResolveResources(foundation::resource::ResourceManager& manager, CameraComponent& c)
    {
        c.target.Bind(manager);
    }

    inline void Serialize(ISerializer& ar, ReflectionProbeComponent& c)
    {
        u8 update = static_cast<u8>(c.update);
        foundation::core::Serialize(ar, "halfExtents", c.halfExtents);
        foundation::core::Serialize(ar, "blendDistance", c.blendDistance);
        foundation::core::Serialize(ar, "intensity", c.intensity);
        if (ar.Mode() == SerializeMode::Read && ar.Version() == 0)
        {
            // A v0 probe carried a per-probe resolution the renderer never applied (every probe
            // shares one cube array): read past it.
            u32 resolution = 0;
            foundation::core::Serialize(ar, "resolution", resolution);
        }
        foundation::core::Serialize(ar, "priority", c.priority);
        foundation::core::Serialize(ar, "update", update);
        foundation::core::Serialize(ar, "parallax", c.parallax);
        foundation::core::Serialize(ar, "enabled", c.enabled);
        c.update = static_cast<ProbeUpdateMode>(update);
    }

    // Persist the refs and the authored placement data (instances and tints are the authored content of
    // a scatter set); the skinning pose pool and caches are runtime-only. Loaded sets start at version 1
    // with boundsVersion 0, so the first extract re-uploads and recomputes bounds.
    inline void Serialize(ISerializer& ar, InstancedMeshComponent& c)
    {
        foundation::core::Serialize(ar, "mesh", c.mesh);
        foundation::core::Serialize(ar, "materials", c.materials);
        foundation::core::Serialize(ar, "instances", c.instances);
        foundation::core::Serialize(ar, "color", c.color);
        foundation::core::Serialize(ar, "tints", c.tints);
        foundation::core::Serialize(ar, "visible", c.visible);
        // Data version 1: how instances pick their poses is authored too.
        u8 policy = static_cast<u8>(c.poseAssignment);
        foundation::core::Serialize(ar, "poseAssignment", policy);
        c.poseAssignment = static_cast<PoseAssignment>(policy);
        foundation::core::Serialize(ar, "poseIndices", c.poseIndices);
        foundation::core::Serialize(ar, "instanceClips", c.instanceClips);
        // Data version 2. An older record has no switch: its set casts, as every set did.
        if (ar.Mode() == SerializeMode::Write || ar.Version() >= 2)
        {
            foundation::core::Serialize(ar, "castShadows", c.castShadows);
        }
        // Read over a live set (an undo, a reload in place), its instances changed as SetInstances
        // changes them: the version says so, or the set would draw what it composed before.
        if (ar.Mode() == SerializeMode::Read)
        {
            ++c.version;
        }
    }
    inline void ResolveResources(foundation::resource::ResourceManager& manager,
                                 InstancedMeshComponent& c)
    {
        c.mesh.Bind(manager);
        for (foundation::resource::Ref<materials::Material>& material : c.materials)
        {
            material.Bind(manager);
        }
    }

    // An entity drawn as one instance of another entity's InstancedMeshComponent, at its own world
    // transform and on its clip (an index into the pose pool's clips: an InstancedSkinningComponent's
    // list), instead of a mesh of its own. Whatever moves the entity moves the instance: navigation,
    // physics, replication, a script, the editor's gizmo. Many entities, one draw: pickups, props,
    // units, the guests of a crowd. Extraction adds the members after the instanced mesh's own
    // authored instances each frame; nothing of theirs is saved into the instanced mesh.
    struct InstanceMemberComponent
    {
        scene::EntityRef instancedMesh; // the entity whose InstancedMeshComponent draws it
        u32 clip = 0;                   // its clip in that mesh's pose pool
        // Its own tint (sRGB, as entered), times the set's colour when the set authors no tints:
        // the instance's colour, which a custom shader reads as its input colour (a glow, a mark).
        Color tint = Color{1.0f, 1.0f, 1.0f, 1.0f};
    };

    inline void Serialize(ISerializer& ar, InstanceMemberComponent& c)
    {
        foundation::core::Serialize(ar, "instancedMesh", c.instancedMesh);
        foundation::core::Serialize(ar, "clip", c.clip);
        foundation::core::Serialize(ar, "tint", c.tint);
    }

    class InstanceMemberComponentManager final : public scene::SerializableComponentManager<InstanceMemberComponent>
    {
    public:
        InstanceMemberComponentManager()
            : scene::SerializableComponentManager<InstanceMemberComponent>(u8"instance_member")
        {
        }
    };

    // Measures its entities for the scene (ISceneEntityBounds): the set's merged world sphere,
    // which extraction keeps current, as a box.
    class InstancedMeshComponentManager final
        : public scene::SerializableComponentManager<InstancedMeshComponent>,
          public scene::ISceneEntityBounds
    {
    public:
        InstancedMeshComponentManager()
            : scene::SerializableComponentManager<InstancedMeshComponent>(u8"instanced_mesh")
        {
        }
        [[nodiscard]] scene::ISceneEntityBounds* AsEntityBounds() noexcept override { return this; }
        [[nodiscard]] bool EntityBounds(scene::Scene& scene, scene::EntityHandle entity, AABB& out) override;
    };
    // Persist the texture ref and plain fields; the raw view override is runtime-only.
    inline void Serialize(ISerializer& ar, SpriteComponent& c)
    {
        foundation::core::Serialize(ar, "texture", c.textureAsset);
        foundation::core::Serialize(ar, "size", c.size);
        foundation::core::Serialize(ar, "uvRect", c.uvRect);
        foundation::core::Serialize(ar, "tint", c.tint);
        u32 orientation = static_cast<u32>(c.orientation);
        foundation::core::Serialize(ar, "orientation", orientation);
        c.orientation = static_cast<SpriteOrientation>(orientation);
        if (ar.Mode() == SerializeMode::Read && ar.Version() < 4) // the blend was an additive switch here
        {
            bool additive = false;
            foundation::core::Serialize(ar, "additive", additive);
            c.blend = additive ? SpriteBlend::Additive : SpriteBlend::Alpha;
        }
        else
        {
            u32 blend = static_cast<u32>(c.blend);
            foundation::core::Serialize(ar, "blend", blend);
            c.blend = static_cast<SpriteBlend>(blend);
        }
        foundation::core::Serialize(ar, "visible", c.visible);
        if (ar.Mode() == SerializeMode::Write || ar.Version() >= 1) // v0 records read as a centred texture
        {
            foundation::core::Serialize(ar, "atlas", c.atlas);
            foundation::core::Serialize(ar, "frame", c.frame);
            foundation::core::Serialize(ar, "pivot", c.pivot);
        }
        if (ar.Mode() == SerializeMode::Write || ar.Version() >= 2) // older records draw before tonemap
        {
            foundation::core::Serialize(ar, "postTonemap", c.postTonemap);
        }
        if (ar.Mode() == SerializeMode::Write || ar.Version() >= 3) // older records are unturned
        {
            foundation::core::Serialize(ar, "roll", c.roll);
        }
        if (ar.Mode() == SerializeMode::Write || ar.Version() >= 4) // older records do not distort
        {
            u32 shape = static_cast<u32>(c.distortionShape);
            foundation::core::Serialize(ar, "distortionShape", shape);
            c.distortionShape = static_cast<materials::DistortionShape>(shape);
            foundation::core::Serialize(ar, "distortionStrength", c.distortionStrength);
            foundation::core::Serialize(ar, "distortionScroll", c.distortionScroll);
            foundation::core::Serialize(ar, "distortionRadius", c.distortionRadius);
            foundation::core::Serialize(ar, "distortionWidth", c.distortionWidth);
        }
    }
    inline void ResolveResources(foundation::resource::ResourceManager& manager, SpriteComponent& c)
    {
        c.textureAsset.Bind(manager);
        c.atlas.Bind(manager);
    }

    inline void Serialize(ISerializer& ar, DecalComponent& c)
    {
        foundation::core::Serialize(ar, "texture", c.textureAsset);
        foundation::core::Serialize(ar, "size", c.size);
        foundation::core::Serialize(ar, "color", c.color);
        foundation::core::Serialize(ar, "fadeStart", c.fadeStart);
        foundation::core::Serialize(ar, "fadeEnd", c.fadeEnd);
        foundation::core::Serialize(ar, "visible", c.visible);
    }
    inline void ResolveResources(foundation::resource::ResourceManager& manager, DecalComponent& c)
    {
        c.textureAsset.Bind(manager);
    }

    class SpriteComponentManager final : public scene::SerializableComponentManager<SpriteComponent>
    {
    public:
        SpriteComponentManager() : scene::SerializableComponentManager<SpriteComponent>(u8"sprite")
        {
        }
    };
    class DecalComponentManager final : public scene::SerializableComponentManager<DecalComponent>
    {
    public:
        DecalComponentManager() : scene::SerializableComponentManager<DecalComponent>(u8"decal") {}
    };

    // The entity events a sprite animator posts to its scene (Scene::PostEntityEvent), which an
    // entity's listeners hear by name: a clip event it passed, with the event's name and the
    // clip's, and a clip played once that ended, with the clip's name.
    inline constexpr StringView kSpriteClipEvent = u8"spriteEvent";
    inline constexpr StringView kSpriteFinishedEvent = u8"spriteFinished";

    // Where a sprite animator is in its clip.
    enum class SpriteAnimatorState : u8
    {
        Idle,    // nothing playing: never started, or stopped
        Playing,
        Ended,   // a clip played once reached its end and holds its last frame
    };

    // Plays a clip of its sprite's atlas: each frame the clip shows becomes the sprite's frame, the
    // clip's events go to the entity as they pass, and a clip played once tells the entity it ended.
    struct SpriteAnimatorComponent
    {
        String clip;        // the atlas clip played when the scene starts, and by Play without a name
        f32 speed = 1.0f;   // how fast the clip runs: one as authored, two twice as fast
        bool playOnStart = true;

        // Runtime only, never saved.
        String playing;     // the clip playing now, which Play may have changed
        f32 time = 0.0f;    // seconds into the playing clip
        SpriteAnimatorState state = SpriteAnimatorState::Idle;
        bool started = false; // whether the start's play has been made
    };

    inline void Serialize(ISerializer& ar, SpriteAnimatorComponent& c)
    {
        foundation::core::Serialize(ar, "clip", c.clip);
        foundation::core::Serialize(ar, "speed", c.speed);
        foundation::core::Serialize(ar, "playOnStart", c.playOnStart);
    }

    // The pool of sprite animators, which plays each one's clip on its entity's sprite. A clip
    // plays only while the scene simulates, so an editor's still scene keeps the frame its sprite
    // was given. An animator waits while its sprite's atlas loads; one whose atlas has no clip of
    // the name says so once and stops.
    class SpriteAnimatorComponentManager final : public scene::SerializableComponentManager<SpriteAnimatorComponent>
    {
    public:
        SpriteAnimatorComponentManager()
            : scene::SerializableComponentManager<SpriteAnimatorComponent>(u8"spriteAnimator")
        {
        }

        /// Plays `clip` of the sprite's atlas from its start, or the animator's own clip when none
        /// is named. Playing the clip already playing starts it over.
        void Play(scene::EntityHandle entity, StringView clip = {});
        /// Stops where it is, the sprite keeping the frame it shows.
        void Stop(scene::EntityHandle entity);
        [[nodiscard]] bool IsPlaying(scene::EntityHandle entity) const
        {
            return StateOf(entity) == SpriteAnimatorState::Playing;
        }
        /// Whether a clip played once has reached its end.
        [[nodiscard]] bool HasEnded(scene::EntityHandle entity) const { return StateOf(entity) == SpriteAnimatorState::Ended; }
        /// The clip playing or last played; empty when none has.
        [[nodiscard]] StringView PlayingClip(scene::EntityHandle entity) const;
        [[nodiscard]] SpriteAnimatorState StateOf(scene::EntityHandle entity) const;

        void OnSceneCreate(scene::Scene& scene) override { m_scene = &scene; }
        void OnUpdate(scene::ScenePhase phase, f32 deltaTime) override;

    private:
        void Tick(SpriteComponentManager& sprites, SpriteAnimatorComponent& animator, scene::EntityHandle owner, f32 deltaTime);

        scene::Scene* m_scene = nullptr;
        Array<const foundation::sprites::SpriteClipEvent*> m_passed;
        HashSet<String> m_warned; // the clip names already said to be missing
    };
    // Claims on something one per scene that several holders may want at once (the view's
    // camera, its fade), each a value. Of the claims held, the highest `order` wins (a sequence's
    // play begun last), and of equal orders the one claimed last (the shot cut to); when it lets
    // go the next wins. A holder claiming again changes its value and keeps its place. Runtime
    // state only: never saved with the scene.
    template <typename T>
    class SceneClaims
    {
    public:
        void Claim(const void* holder, u64 order, const T& value)
        {
            for (Entry& entry : m_entries)
            {
                if (entry.holder == holder)
                {
                    entry.order = order;
                    entry.value = value;
                    return;
                }
            }
            m_entries.PushBack(Entry{holder, order, m_nextSerial++, value});
        }
        void Release(const void* holder) noexcept
        {
            for (usize i = 0; i < m_entries.Size(); ++i)
            {
                if (m_entries[i].holder == holder)
                {
                    m_entries.RemoveAt(i);
                    return;
                }
            }
        }
        // The winning claim's value; null when none is held.
        [[nodiscard]] const T* WinningValue() const noexcept
        {
            const Entry* best = nullptr;
            for (const Entry& entry : m_entries)
            {
                if (best == nullptr || entry.order > best->order ||
                    (entry.order == best->order && entry.serial > best->serial))
                {
                    best = &entry;
                }
            }
            return best != nullptr ? &best->value : nullptr;
        }

    private:
        struct Entry
        {
            const void* holder = nullptr;
            u64 order = 0;
            u64 serial = 0; // when it was claimed
            T value{};
        };
        Array<Entry> m_entries;
        u64 m_nextSerial = 1;
    };

    class CameraComponentManager final : public scene::SerializableComponentManager<CameraComponent>
    {
    public:
        CameraComponentManager() : scene::SerializableComponentManager<CameraComponent>(u8"camera")
        {
        }

        // Who may take the scene's view from its primary camera: a sequence's camera cut names a
        // camera for as long as its section runs. The camera pick takes the winning claim's
        // camera before the primary one (SceneClaims says which wins).
        [[nodiscard]] SceneClaims<scene::EntityHandle>& ViewClaims() noexcept { return m_viewClaims; }
        // The camera the winning claim names; unassigned when no claim is held.
        [[nodiscard]] scene::EntityHandle ClaimedView() const noexcept
        {
            const scene::EntityHandle* camera = m_viewClaims.WinningValue();
            return camera != nullptr ? *camera : scene::EntityHandle::Invalid();
        }

    private:
        SceneClaims<scene::EntityHandle> m_viewClaims;
    };
    class LightComponentManager final : public scene::SerializableComponentManager<LightComponent>
    {
    public:
        LightComponentManager() : scene::SerializableComponentManager<LightComponent>(u8"light") {}
    };
    class ReflectionProbeComponentManager final
        : public scene::SerializableComponentManager<ReflectionProbeComponent>
    {
    public:
        ReflectionProbeComponentManager()
            : scene::SerializableComponentManager<ReflectionProbeComponent>(u8"reflection_probe")
        {
        }
    };

    // SkyMode is defined in the snapshot layer (foundation.render :data) and reused here.

    // Where a scene settings block's values come from: the scene's own (stored in the scene), or a
    // shared profile asset the block references. Values live in one place, chosen by this.
    enum class SettingsSource : u8
    {
        Scene,
        Profile,
    };

    class EnvironmentProfile; // a shared Environment Profile asset's product (below)
    class PostProcessProfile; // a shared Post Process Profile asset's product (below)

    // The scene's environment: one per scene (not a component). Drives both the IBL ambient and the
    // visible sky. A plain SceneSystem injected by the RenderSubsystem; extraction reads it into the
    // snapshot. When IBL is active these sky settings drive shading; `ambientColor` times
    // `ambientIntensity` remains the flat fallback used when no environment is active.
    struct EnvironmentSettings
    {
        // Flat ambient fill: adds on top of the environment's image-based ambient in every sky
        // mode (intensity 0 is pure IBL); when IBL is unavailable it is the only ambient.
        // sRGB, like every colour.
        Color ambientColor = Color{0.349f, 0.381f, 0.437f, 1.0f};
        f32 ambientIntensity = 0.3f;

        SkyMode skyMode = SkyMode::Procedural;
        // Environment radiance master: baked once into the env cube, so it scales the visible sky's
        // base and the IBL diffuse and specular lighting derived from that cube. Dim it to lower the
        // whole environment (sky and image-based lighting) together.
        f32 skyIntensity = 1.0f;
        // Display-only backdrop dimmer: an extra multiplier on the visible sky (the main view and
        // probe reflections of it) layered on top of skyIntensity. It does not touch IBL lighting:
        // use it to calm a too-bright sky while keeping the scene lit. Default 0.5.
        f32 skyBackgroundIntensity = 0.5f;
        f32 skyRotation = 0.0f; // yaw (radians) for HDR and cubemap skies
        // The textured modes' source: HDREquirect takes a 2D .hdr texture asset; Cubemap a
        // cube-shaped texture asset. Ignored by the untextured modes. (The programmatic
        // RenderSubsystem::SetSkyEquirect and SetSkyCubemap pixel paths serve tools and samples.)
        foundation::resource::Ref<texture::Texture> skyTexture;
        // Procedural sky: a soft, hazy, low-saturation daytime blue rather than a punchy vivid one
        // (dimmer horizon, desaturated zenith, near-neutral ground). sRGB.
        Color skyHorizon = Color{0.748f, 0.798f, 0.854f, 1.0f};
        Color skyZenith = Color{0.485f, 0.634f, 0.786f, 1.0f}; // also the Color-mode color
        Color skyGround = Color{0.547f, 0.547f, 0.547f, 1.0f};
        f32 sunIntensity = 1.0f;
        f32 sunAngularSize = 0.5f; // sun disc size (degrees)
        f32 turbidity = 3.0f;      // Analytic (Preetham) haze (~2..10)
        // Render-time dimmers on the sky's lighting contribution, independent of its visible
        // appearance (which skyIntensity is not: that scales backdrop and lighting together).
        // Split by term: diffuse scales the SH9 irradiance, specular the prefiltered reflections.
        // 1 is full physical strength (a blue sky legitimately blue-lights an unlit scene); dial
        // diffuse down to calm the cast without touching the sky or its reflections.
        f32 iblDiffuseIntensity = 1.0f;
        f32 iblSpecularIntensity = 1.0f;
        // The sun's shadow reach: how far from the camera its cascades cover (clamped to the
        // camera's far plane, but independent of it: a street-scale scene keeps its near shadows
        // sharp with a short reach while the camera sees far), how the cascade splits blend (0 is
        // even, 1 puts more of the map near the camera) and the width it fades out over at the reach.
        f32 shadowDistance = 300.0f;
        f32 shadowCascadeSplit = 0.5f;
        f32 shadowFadeDistance = 40.0f;

        // Where the values come from: the scene's own above, or `profile`'s (an Environment
        // Profile asset) while the source is Profile. Scene-only: a profile carries no source.
        SettingsSource source = SettingsSource::Scene;
        foundation::resource::Ref<EnvironmentProfile> profile;
    };

    // The environment's value fields, in one order for the scene block and the profile records (a
    // field added to the block reaches its profile). `shadowReach`: the version 5 fields are present
    // (a scene block read at version 4 has none).
    inline void SerializeEnvironmentValues(ISerializer& ar, EnvironmentSettings& e, bool shadowReach)
    {
        foundation::core::Serialize(ar, "skyTexture", e.skyTexture);
        foundation::core::Serialize(ar, "ambientColor", e.ambientColor);
        foundation::core::Serialize(ar, "ambientIntensity", e.ambientIntensity);
        u32 mode = static_cast<u32>(e.skyMode);
        foundation::core::Serialize(ar, "skyMode", mode);
        if (ar.Mode() == SerializeMode::Read)
        {
            e.skyMode = static_cast<SkyMode>(mode);
        }
        foundation::core::Serialize(ar, "skyIntensity", e.skyIntensity);
        foundation::core::Serialize(ar, "skyBackgroundIntensity", e.skyBackgroundIntensity);
        foundation::core::Serialize(ar, "skyRotation", e.skyRotation);
        foundation::core::Serialize(ar, "skyHorizon", e.skyHorizon);
        foundation::core::Serialize(ar, "skyZenith", e.skyZenith);
        foundation::core::Serialize(ar, "skyGround", e.skyGround);
        foundation::core::Serialize(ar, "sunIntensity", e.sunIntensity);
        foundation::core::Serialize(ar, "sunAngularSize", e.sunAngularSize);
        foundation::core::Serialize(ar, "turbidity", e.turbidity);
        foundation::core::Serialize(ar, "iblDiffuseIntensity", e.iblDiffuseIntensity);
        foundation::core::Serialize(ar, "iblSpecularIntensity", e.iblSpecularIntensity);
        if (shadowReach)
        {
            foundation::core::Serialize(ar, "shadowDistance", e.shadowDistance);
            foundation::core::Serialize(ar, "shadowCascadeSplit", e.shadowCascadeSplit);
            foundation::core::Serialize(ar, "shadowFadeDistance", e.shadowFadeDistance);
        }
    }

    // A shared Environment Profile: the values a scene's environment takes while its source is
    // Profile (the loaded asset; a script's change to it is in memory, seen by every scene of the
    // run sharing it).
    class EnvironmentProfile final : public Object
    {
        RTTI_OBJECT(EnvironmentProfile, Object)
    public:
        EnvironmentSettings values; // source and profile unused here
    };

    class EnvironmentSystem final : public scene::SceneSystem
    {
    public:
        [[nodiscard]] EnvironmentSettings& Environment() noexcept { return m_env; }
        [[nodiscard]] const EnvironmentSettings& Environment() const noexcept { return m_env; }

        // The scene's render clock: seconds accumulated from the scene's own dt (the context,
        // group and scene time scales composed by the scene manager), so a paused or slowed
        // scene's time-driven shading (the wind sway) pauses or slows with it. Advances once per
        // frame in the Update phase and only while the scene simulates: the editor's editing
        // scene ticks every frame with simulation disabled (Simulate enables it), and a frozen
        // world's grass must stand still there. The previous frame's value rides along for
        // motion vectors. Runtime state: never serialized.
        void OnSceneCreate(scene::Scene& scene) override { m_scene = &scene; }
        void OnUpdate(scene::ScenePhase phase, f32 deltaTime) override
        {
            if (phase == scene::ScenePhase::Update &&
                (m_scene == nullptr || m_scene->SimulationEnabled()))
            {
                m_prevTimeSeconds = m_timeSeconds;
                m_timeSeconds += deltaTime;
            }
        }
        [[nodiscard]] f32 TimeSeconds() const noexcept { return m_timeSeconds; }
        [[nodiscard]] f32 PrevTimeSeconds() const noexcept { return m_prevTimeSeconds; }

        // Scene-level settings: the editor's scene inspector edits m_env through the reflected
        // type; SerializeScene persists it (wrapped in the type's versioned payload, so bump the
        // reflected dataVersion whenever a field is added).
        [[nodiscard]] const TypeInfo* SettingsType() const noexcept override
        {
            return &TypeOf<EnvironmentSettings>();
        }
        [[nodiscard]] void* SettingsInstance() noexcept override { return &m_env; }
        [[nodiscard]] StringView SettingsId() const noexcept override { return u8"environment"; }
        // (the clock members sit with the settings below)
        void ResolveResources(foundation::resource::ResourceManager& manager) override
        {
            m_env.skyTexture.Bind(manager);
            m_env.profile.Bind(manager);
            if (EnvironmentProfile* profile = m_env.profile.Get())
            {
                profile->values.skyTexture.Bind(manager); // a profile edit's new reference
            }
        }
        void SerializeSettings(ISerializer& ar) override
        {
            // v5 added the shadow reach, v6 the source (the legacy reader takes v4 and v5 payloads,
            // which read the defaults for what they lack).
            const bool write = ar.Mode() == SerializeMode::Write;
            SerializeEnvironmentValues(ar, m_env, write || ar.Version() >= 5);
            if (write || ar.Version() >= 6)
            {
                u32 source = static_cast<u32>(m_env.source);
                foundation::core::Serialize(ar, "source", source);
                if (!write)
                {
                    m_env.source = static_cast<SettingsSource>(source);
                }
                foundation::core::Serialize(ar, "profile", m_env.profile);
            }
        }

        /// The values in effect: the profile's while the source is Profile and it is loaded, the
        /// scene's own otherwise (what the renderer, the scene's script handle and the inspector
        /// read). Environment() is always the scene's own block (its source, its stored values).
        [[nodiscard]] EnvironmentSettings& Effective() noexcept
        {
            if (m_env.source == SettingsSource::Profile)
            {
                if (EnvironmentProfile* profile = m_env.profile.Get())
                {
                    return profile->values;
                }
            }
            return m_env;
        }
        [[nodiscard]] const EnvironmentSettings& Effective() const noexcept
        {
            return const_cast<EnvironmentSystem*>(this)->Effective();
        }
        [[nodiscard]] const TypeInfo* SettingsProfileType() const noexcept override
        {
            return &EnvironmentProfile::StaticType();
        }
        [[nodiscard]] void* EffectiveSettingsInstance() noexcept override { return &Effective(); }
        [[nodiscard]] Guid SettingsProfile() noexcept override
        {
            return (m_env.source == SettingsSource::Profile && m_env.profile.Get() != nullptr)
                       ? m_env.profile.id
                       : Guid{};
        }
        void UseSettingsProfile(const Guid& profile) override
        {
            m_env.source = profile.IsNil() ? SettingsSource::Scene : SettingsSource::Profile;
            m_env.profile.SetId(profile); // bound by the next ResolveResources
        }
        void CopySettingsProfileIntoScene() override
        {
            const EnvironmentSettings values = Effective(); // a copy: Effective may be this block
            const auto profile = m_env.profile;
            m_env = values;
            m_env.source = SettingsSource::Scene;
            m_env.profile = profile; // kept, so the profile is a pick away
        }

    private:
        scene::Scene* m_scene = nullptr; // borrowed (the scene owns its systems)
        f32 m_timeSeconds = 0.0f;        // the scene render clock (OnUpdate)
        f32 m_prevTimeSeconds = 0.0f;
        EnvironmentSettings m_env;
    };

    // ============================================================================================
    // Post-processing: the authored "look" of a scene (exposure and tonemap, bloom, AO, SSR,
    // anti-aliasing). One per scene (like EnvironmentSettings), reflected, serialized and shown in
    // the inspector with no bespoke UI, extracted per frame and applied per view. The defaults
    // match the RenderSubsystem's own values, so a scene looks the same until an artist edits the
    // block.
    // ============================================================================================

    enum class TonemapOperator : u32
    {
        Clamp = 0,
        AgX = 1
    };
    enum class AaMode : u32
    {
        Off = 0,
        FXAA = 1,
        TAA = 2
    }; // one enum: TAA and FXAA are exclusive

    struct PostProcessSettings
    {
        // Exposure and tonemap. exposureEV is photographic stops: the tonemap applies 2^EV, so 0 is
        // neutral (a 1.0 multiplier), +1 one stop brighter, -1 one stop darker.
        f32 exposureEV = 0.0f;
        TonemapOperator tonemapOperator = TonemapOperator::AgX;

        // Bloom.
        bool bloomEnabled = true;
        f32 bloomThreshold = 1.0f;
        f32 bloomKnee = 0.6f;
        f32 bloomIntensity = 0.05f;

        // Ambient occlusion. `aoStrength` is the master mix (0..1); GTAO's own radius and intensity below.
        AoMode aoMode = AoMode::Off;
        f32 aoStrength = 0.6f;
        f32 aoRadius = 0.5f;
        f32 aoIntensity = 1.0f;

        // Screen-space reflections.
        bool ssrEnabled = false;
        f32 ssrIntensity = 1.0f;

        // Screen-space global illumination (one additive diffuse bounce, temporal).
        bool ssgiEnabled = false;
        f32 ssgiIntensity = 1.0f;

        // Auto-exposure (eye adaptation): exposure follows the scene's average luminance,
        // clamped to +-EV around the authored exposureEV. Off: the fixed EV alone.
        bool autoExposure = false;
        f32 autoExposureKey = 0.18f;    // target "middle gray" the average maps to
        f32 autoExposureSpeed = 2.0f;   // adaptation rate (1/s)
        f32 autoExposureMinEV = -4.0f;  // clamp window (stops, relative)
        f32 autoExposureMaxEV = 4.0f;

        // Display-referred color grading: a strip LUT texture (width size*size, height size;
        // author a neutral 256x16 strip, grade it in an image editor, import with Color Space set
        // to Linear so the samples pass through undecoded). Nil means no grading.
        foundation::resource::Ref<texture::Texture> gradingLut;
        f32 gradingIntensity = 1.0f;

        // How the antialiasing looks where it runs. Which one runs (TAA, FXAA or none) is the
        // quality level's (RenderQualitySettings::antialiasing), not the scene's.
        f32 taaBlendFactor = 0.97f;   // history weight
        f32 taaVarianceGamma = 1.25f; // variance-clip box half-width
        f32 fxaaSubpixel = 0.75f;     // subpixel aliasing removal

        // Where the values come from: the scene's own above, or `profile`'s (a Post Process
        // Profile asset) while the source is Profile. Scene-only: a profile carries no source.
        SettingsSource source = SettingsSource::Scene;
        foundation::resource::Ref<PostProcessProfile> profile;
    };

    // The post settings' value fields, in one order for the scene block and the profile records.
    // `storedAaMode`: the payload has the older layout, with the antialiasing mode the quality
    // levels now hold; it is read and dropped (a mode other than Off is logged, for its level to
    // take), and written as Off (a payload at that layout, as a test writes one).
    inline void SerializePostValues(ISerializer& ar, PostProcessSettings& p, bool storedAaMode)
    {
        const auto enumField = [&ar]<typename E>(const char* key, E& value)
        {
            u32 raw = static_cast<u32>(value);
            foundation::core::Serialize(ar, key, raw);
            if (ar.Mode() == SerializeMode::Read)
            {
                value = static_cast<E>(raw);
            }
        };
        foundation::core::Serialize(ar, "exposureEV", p.exposureEV);
        enumField("tonemapOperator", p.tonemapOperator);
        foundation::core::Serialize(ar, "bloomEnabled", p.bloomEnabled);
        foundation::core::Serialize(ar, "bloomThreshold", p.bloomThreshold);
        foundation::core::Serialize(ar, "bloomKnee", p.bloomKnee);
        foundation::core::Serialize(ar, "bloomIntensity", p.bloomIntensity);
        enumField("aoMode", p.aoMode);
        foundation::core::Serialize(ar, "aoStrength", p.aoStrength);
        foundation::core::Serialize(ar, "aoRadius", p.aoRadius);
        foundation::core::Serialize(ar, "aoIntensity", p.aoIntensity);
        foundation::core::Serialize(ar, "ssrEnabled", p.ssrEnabled);
        foundation::core::Serialize(ar, "ssrIntensity", p.ssrIntensity);
        if (storedAaMode)
        {
            u32 aaMode = 0;
            foundation::core::Serialize(ar, "aaMode", aaMode);
            if (ar.Mode() == SerializeMode::Read && aaMode != 0)
            {
                LOG_WARNING(u8"Render",
                            u8"post settings saved with antialiasing {}: antialiasing is the quality "
                            u8"level's now (a Render Quality's `antialiasing`); set it there",
                            aaMode == 2 ? StringView(u8"TAA") : StringView(u8"FXAA"));
            }
        }
        foundation::core::Serialize(ar, "taaBlendFactor", p.taaBlendFactor);
        foundation::core::Serialize(ar, "taaVarianceGamma", p.taaVarianceGamma);
        foundation::core::Serialize(ar, "fxaaSubpixel", p.fxaaSubpixel);
        foundation::core::Serialize(ar, "autoExposure", p.autoExposure);
        foundation::core::Serialize(ar, "autoExposureKey", p.autoExposureKey);
        foundation::core::Serialize(ar, "autoExposureSpeed", p.autoExposureSpeed);
        foundation::core::Serialize(ar, "autoExposureMinEV", p.autoExposureMinEV);
        foundation::core::Serialize(ar, "autoExposureMaxEV", p.autoExposureMaxEV);
        foundation::core::Serialize(ar, "gradingLut", p.gradingLut);
        foundation::core::Serialize(ar, "gradingIntensity", p.gradingIntensity);
        foundation::core::Serialize(ar, "ssgiEnabled", p.ssgiEnabled);
        foundation::core::Serialize(ar, "ssgiIntensity", p.ssgiIntensity);
    }

    // A shared Post Process Profile: the values a scene's post settings take while its source is
    // Profile.
    class PostProcessProfile final : public Object
    {
        RTTI_OBJECT(PostProcessProfile, Object)
    public:
        PostProcessSettings values; // source and profile unused here
    };

    // How much an effect may cost on a quality level. Off turns the effect off whatever a scene asks;
    // Low to High set its samples, steps or resolution. A tier never turns an effect on: a scene
    // without AO has none at High.
    enum class QualityTier : u8
    {
        Off,
        Low,
        Medium,
        High
    };

    // A resolution with no Off: the environment's prefiltered maps (the sky's IBL, the probes).
    enum class ResolutionTier : u8
    {
        Low,
        Medium,
        High
    };

    // A quality level's values: what a game's look costs on one level. The MSAA count and the
    // antialiasing are the level's; every other field is a tier over what the scene authors, which
    // keeps deciding the look and which effects it wants. The defaults are the engine's highest.
    struct RenderQualitySettings
    {
        String label = String(u8"High"); // the name a game's options menu shows
        u32 msaaSamples = 4;             // the scene pass's sample count (1 is off, 2, 4)
        AaMode antialiasing = AaMode::Off;
        QualityTier shadows = QualityTier::High;
        f32 shadowDistanceMax = 0.0f; // caps the scene's shadow reach (metres); 0 caps nothing
        QualityTier ambientOcclusion = QualityTier::High;
        QualityTier reflections = QualityTier::High;        // screen-space reflections
        QualityTier globalIllumination = QualityTier::High; // screen-space GI
        QualityTier bloom = QualityTier::High;
        ResolutionTier environmentResolution = ResolutionTier::High;
    };

    // A quality level's fields, written by its asset and its cooked record alike.
    inline void SerializeQualityValues(ISerializer& ar, RenderQualitySettings& q)
    {
        const auto enumField = [&ar]<typename E>(const char* key, E& value)
        {
            u32 raw = static_cast<u32>(value);
            foundation::core::Serialize(ar, key, raw);
            if (ar.Mode() == SerializeMode::Read)
            {
                value = static_cast<E>(raw);
            }
        };
        foundation::core::Serialize(ar, "label", q.label);
        foundation::core::Serialize(ar, "msaaSamples", q.msaaSamples);
        enumField("antialiasing", q.antialiasing);
        enumField("shadows", q.shadows);
        foundation::core::Serialize(ar, "shadowDistanceMax", q.shadowDistanceMax);
        enumField("ambientOcclusion", q.ambientOcclusion);
        enumField("reflections", q.reflections);
        enumField("globalIllumination", q.globalIllumination);
        enumField("bloom", q.bloom);
        enumField("environmentResolution", q.environmentResolution);
    }

    // A Render Quality asset's product: one quality level a project offers. (Scripts' `RenderQuality`
    // is the facade over the levels a run offers, below.)
    class RenderQualityLevel final : public Object
    {
        RTTI_OBJECT(RenderQualityLevel, Object)
    public:
        RenderQualitySettings values;
    };

    /// One of the levels a run offers its scripts: the Render Quality asset's id and its values.
    struct OfferedQualityLevel
    {
        Guid id;
        RenderQualitySettings values;
    };

    /// The quality levels a run's game offers (what an options menu lists), the one it plays at,
    /// and what choosing one does. The host fills it and gives it to the run: the player plays at
    /// a choice and keeps it in the user's settings, a Game tab plays at it for the session.
    /// Scripts reach it through the `RenderQuality` facade.
    class RenderQualityChoice
    {
    public:
        Array<OfferedQualityLevel> levels; // in the project's order
        Guid current;                      // the level played at; nil: the engine's own
        /// Plays at `level` and keeps the choice. `current` is the level's when it is called.
        Function<void(const OfferedQualityLevel& level)> choose;

        [[nodiscard]] const OfferedQualityLevel* Find(StringView label) const noexcept
        {
            for (const OfferedQualityLevel& level : levels)
                if (level.values.label.AsView() == label)
                    return &level;
            return nullptr;
        }
        [[nodiscard]] const OfferedQualityLevel* Find(const Guid& id) const noexcept
        {
            for (const OfferedQualityLevel& level : levels)
                if (level.id == id)
                    return &level;
            return nullptr;
        }
        /// Plays at the level labelled `label`; false, and nothing changes, when none is.
        bool Choose(StringView label)
        {
            const OfferedQualityLevel* level = Find(label);
            if (level == nullptr)
                return false;
            current = level->id;
            if (choose)
                choose(*level);
            return true;
        }
    };

    /// The `RenderQuality` script facade over the calling run's RenderQualityChoice:
    /// `RenderQuality.levels()`, `.current()` and `.set(label)` in Luau, `RenderQuality::` in
    /// AngelScript. A run that offers no levels lists none, reads an empty label and refuses a set.
    class RenderQualityFacade final : public Object
    {
        RTTI_OBJECT(RenderQualityFacade, Object)
    public:
        [[nodiscard]] static RenderQualityChoice* Resolve();
        /// The levels' labels, in the project's order.
        [[nodiscard]] static Array<String> levels();
        /// The label of the level the game plays at (empty: the engine's own).
        [[nodiscard]] static String current();
        /// Plays at the level labelled `label` now and keeps the choice; false for a label the
        /// game does not offer.
        static bool set(String label);
    };

    /// How a run's window presents, and what choosing another mode does. The host fills it and gives
    /// it to the run: the player offers the modes its window takes, presents in a choice and keeps
    /// it in the user's settings; a Game tab offers the same and keeps a choice for the session
    /// without presenting in it, since it draws in the editor's windows, which present as the
    /// editor's preferences say. Scripts reach it through the `Display` facade.
    class DisplayChoice
    {
    public:
        Array<String> presentModes; // the modes offered, by name ("vsync", "mailbox", "immediate")
        String presentMode;         // the mode presented in
        /// Presents in the mode named, one of presentModes; false when the window refused it.
        Function<bool(StringView name)> choosePresentMode;

        [[nodiscard]] bool OffersPresentMode(StringView name) const noexcept
        {
            for (const String& offered : presentModes)
                if (offered.AsView() == name)
                    return true;
            return false;
        }
        /// Presents in the mode named `name`; false, and nothing changes, when the run does not
        /// offer it or the window refused it.
        bool ChoosePresentMode(StringView name)
        {
            if (!OffersPresentMode(name))
                return false;
            if (choosePresentMode && !choosePresentMode(name))
                return false;
            presentMode = String(name);
            return true;
        }
    };

    /// The `Display` script facade over the calling run's DisplayChoice: `Display.presentModes()`,
    /// `.presentMode()` and `.setPresentMode(name)` in Luau, `Display::` in AngelScript. A run that
    /// offers no modes lists none, reads an empty name and refuses a set.
    class DisplayFacade final : public Object
    {
        RTTI_OBJECT(DisplayFacade, Object)
    public:
        [[nodiscard]] static DisplayChoice* Resolve();
        /// The present modes the window takes, by name, vsync first.
        [[nodiscard]] static Array<String> presentModes();
        /// The mode the window presents in.
        [[nodiscard]] static String presentMode();
        /// Presents in the mode named `name` now, and keeps the choice; false for a mode the run
        /// does not offer or the window refused.
        static bool setPresentMode(String name);
    };

    RTTI_DEFINE_OBJECT(EnvironmentProfile, "rtti::engine::render")
    RTTI_DEFINE_OBJECT(PostProcessProfile, "rtti::engine::render")
    RTTI_DEFINE_OBJECT(RenderQualityLevel, "rtti::engine::render")

    // A fade over a view: `color` as authored (display values), mixed in by `amount` (0 to 1).
    struct ScreenFade
    {
        Color color{0.0f, 0.0f, 0.0f, 1.0f};
        f32 amount = 0.0f;
    };

    class PostProcessSystem final : public scene::SceneSystem
    {
    public:
        [[nodiscard]] PostProcessSettings& Post() noexcept { return m_post; }
        [[nodiscard]] const PostProcessSettings& Post() const noexcept { return m_post; }

        // Scene settings (the same shape as EnvironmentSystem): the inspector edits m_post through
        // the reflected type; SerializeScene persists it (versioned payload; bump the dataVersion
        // whenever a field is added).
        [[nodiscard]] const TypeInfo* SettingsType() const noexcept override
        {
            return &TypeOf<PostProcessSettings>();
        }
        [[nodiscard]] void* SettingsInstance() noexcept override { return &m_post; }
        [[nodiscard]] StringView SettingsId() const noexcept override { return u8"postprocess"; }
        void SerializeSettings(ISerializer& ar) override
        {
            // v5 dropped the antialiasing mode (the quality level's now); v4 added the source (the
            // legacy reader takes a v3 payload: source Scene).
            const bool write = ar.Mode() == SerializeMode::Write;
            SerializePostValues(ar, m_post, !write && (ar.Version() == 3 || ar.Version() == 4));
            if (write || ar.Version() >= 4)
            {
                u32 source = static_cast<u32>(m_post.source);
                foundation::core::Serialize(ar, "source", source);
                if (!write)
                {
                    m_post.source = static_cast<SettingsSource>(source);
                }
                foundation::core::Serialize(ar, "profile", m_post.profile);
            }
        }

        void ResolveResources(foundation::resource::ResourceManager& manager) override
        {
            m_post.gradingLut.Bind(manager);
            m_post.profile.Bind(manager);
            if (PostProcessProfile* profile = m_post.profile.Get())
            {
                profile->values.gradingLut.Bind(manager); // a profile edit's new reference
            }
        }

        /// The values in effect (as EnvironmentSystem::Effective): the profile's while the source
        /// is Profile and it is loaded, the scene's own otherwise.
        [[nodiscard]] PostProcessSettings& Effective() noexcept
        {
            if (m_post.source == SettingsSource::Profile)
            {
                if (PostProcessProfile* profile = m_post.profile.Get())
                {
                    return profile->values;
                }
            }
            return m_post;
        }
        [[nodiscard]] const PostProcessSettings& Effective() const noexcept
        {
            return const_cast<PostProcessSystem*>(this)->Effective();
        }
        [[nodiscard]] const TypeInfo* SettingsProfileType() const noexcept override
        {
            return &PostProcessProfile::StaticType();
        }
        [[nodiscard]] void* EffectiveSettingsInstance() noexcept override { return &Effective(); }
        [[nodiscard]] Guid SettingsProfile() noexcept override
        {
            return (m_post.source == SettingsSource::Profile && m_post.profile.Get() != nullptr)
                       ? m_post.profile.id
                       : Guid{};
        }
        void UseSettingsProfile(const Guid& profile) override
        {
            m_post.source = profile.IsNil() ? SettingsSource::Scene : SettingsSource::Profile;
            m_post.profile.SetId(profile); // bound by the next ResolveResources
        }
        void CopySettingsProfileIntoScene() override
        {
            const PostProcessSettings values = Effective(); // a copy: Effective may be this block
            const auto profile = m_post.profile;
            m_post = values;
            m_post.source = SettingsSource::Scene;
            m_post.profile = profile; // kept, so the profile is a pick away
        }

        // A fade over the scene's whole view (a sequence's fade track): the winning claim's colour
        // mixed over the finished image by its amount, under the HUD. Runtime state only, never
        // saved; not one of the settings.
        [[nodiscard]] SceneClaims<ScreenFade>& FadeClaims() noexcept { return m_fades; }
        // The fade in effect: the winning claim, or none (amount 0).
        [[nodiscard]] ScreenFade Fade() const noexcept
        {
            const ScreenFade* fade = m_fades.WinningValue();
            return fade != nullptr ? *fade : ScreenFade{};
        }

    private:
        SceneClaims<ScreenFade> m_fades;
        PostProcessSettings m_post;
    };

    // Resolve a scene's authored PostProcessSettings into the renderer's per-view ViewPostConfig:
    // exposure EV stops become the tonemap's linear multiplier (2^EV), authoring enums become pass
    // primitives.
    // Whether a view's post settings read motion vectors: TAA, SSR with its temporal pass (`ssrTemporal`,
    // frame-global in SsrPass::Params), and SSGI, whose temporal resolve reprojects by velocity. A view
    // that needs none draws its forward pass without them (ShaderFlags::NoMotion), so an effect that
    // reads them and is missing here reprojects its history by zero motion.
    [[nodiscard]] inline bool ViewNeedsMotion(const ViewPostConfig& post, bool ssrTemporal) noexcept
    {
        return post.taaEnabled || (post.ssrEnabled && ssrTemporal) || post.ssgiEnabled;
    }

    // `needsMotion` gets only the TAA part here (SSR's temporal contribution depends on the frame-global
    // SsrPass::Params, so the caller resolves it with ViewNeedsMotion).
    [[nodiscard]] inline ViewPostConfig ResolveScenePost(const PostProcessSettings& s)
    {
        ViewPostConfig vp;
        vp.exposure = foundation::core::Pow(2.0f, s.exposureEV);
        vp.agxTonemap = (s.tonemapOperator == TonemapOperator::AgX);
        vp.bloomEnabled = s.bloomEnabled;
        vp.bloomThreshold = s.bloomThreshold;
        vp.bloomKnee = s.bloomKnee;
        vp.bloomIntensity = s.bloomIntensity;
        vp.aoMode = static_cast<u32>(s.aoMode);
        vp.aoStrength = s.aoStrength;
        vp.aoRadius = s.aoRadius;
        vp.aoIntensity = s.aoIntensity;
        vp.taaEnabled = false; // which AA runs is the quality level's (ApplyQuality)
        vp.taaBlend = s.taaBlendFactor;
        vp.taaGamma = s.taaVarianceGamma;
        vp.fxaaEnabled = false;
        vp.fxaaSubpixel = s.fxaaSubpixel;
        vp.ssrEnabled = s.ssrEnabled;
        vp.ssrIntensity = s.ssrIntensity;
        vp.ssgiEnabled = s.ssgiEnabled;
        vp.ssgiIntensity = s.ssgiIntensity;
        vp.needsMotion = vp.taaEnabled; // caller ORs in (ssrEnabled && ssr-temporal)
        vp.autoExposure = s.autoExposure;
        vp.autoExposureKey = s.autoExposureKey;
        vp.autoExposureSpeed = s.autoExposureSpeed;
        // The clamp window is authored in relative EV stops; the tonemap clamps a linear
        // multiplier.
        vp.autoExposureMin = foundation::core::Pow(2.0f, s.autoExposureMinEV);
        vp.autoExposureMax = foundation::core::Pow(2.0f, s.autoExposureMaxEV);
        if (texture::Texture* lut = s.gradingLut.Get())
        {
            // Strip layout: the height is the LUT size (a 256x16 strip is 16 slices). A texture
            // that is not wider than tall is not a strip: ignore it rather than garble.
            if (lut->View().IsValid() && lut->Height() >= 2 &&
                lut->Width() == lut->Height() * lut->Height())
            {
                vp.gradingLut = lut->View();
                vp.gradingLutUid = lut->Uid();
                vp.gradingLutSize = static_cast<f32>(lut->Height());
                vp.gradingIntensity = s.gradingIntensity;
            }
        }
        return vp;
    }

    // Apply an editor viewport's ephemeral post "show flags" to a resolved ViewPostConfig, stripping
    // effects for editing clarity (never written back to the scene). Does not recompute needsMotion:
    // the caller finalizes that after (it also depends on the frame-global SSR `temporal` flag).
    inline void ApplyViewPostOverride(ViewPostConfig& vp, const ViewPostOverride& o)
    {
        if (o.disablePost || o.disableBloom)
        {
            vp.bloomEnabled = false;
        }
        if (o.disablePost || o.disableAo)
        {
            vp.aoMode = 0u;
        } // AoMode::Off
        if (o.disablePost || o.disableSsr)
        {
            vp.ssrEnabled = false;
        }
        if (o.disablePost || o.disableSsgi)
        {
            vp.ssgiEnabled = false;
        }
        if (o.disablePost || o.disableAa)
        {
            vp.taaEnabled = false;
            vp.fxaaEnabled = false;
        }
        if (o.disablePost)
        {
            // Editing clarity: the viewport must not shift brightness as the camera moves
            // between dark and bright regions, so freeze to the fixed authored EV.
            vp.autoExposure = false;
        }
        // MSAA is an independent toggle: disablePost and disableAa do not touch it.
        // The editor viewport forces its own off, 2x or 4x count here (0 leaves the resolved count).
        if (o.msaaOverride != 0)
        {
            vp.msaaSamples = o.msaaOverride;
        }
    }

    // A tier's value of three: Low's, Medium's or High's (Off takes Low's; its effect does not run).
    template <typename T>
    [[nodiscard]] constexpr T TierValue(QualityTier tier, T low, T medium, T high) noexcept
    {
        return tier == QualityTier::High ? high : (tier == QualityTier::Medium ? medium : low);
    }

    // A quality level over a view's resolved post: an Off tier turns its effect off (the scene's
    // values stay, for a level that allows it), the other tiers set what each effect may cost
    // (High is each pass's full budget), and the scene pass takes the level's MSAA count. With
    // `antialiasing`, the view also takes the level's antialiasing; without it (a sample's debug
    // panel set its own), the resolved one stays. A tier never turns an effect on.
    inline void ApplyQuality(ViewPostConfig& vp, const RenderQualitySettings& q, bool antialiasing)
    {
        vp.ssaoSamples = TierValue<u8>(q.ambientOcclusion, 8, 12, 16);
        vp.gtaoSlices = TierValue<u8>(q.ambientOcclusion, 2, 2, 3);
        vp.gtaoSteps = TierValue<u8>(q.ambientOcclusion, 4, 6, 6);
        vp.ssrMaxSteps = TierValue<u8>(q.reflections, 32, 64, 96);
        vp.ssgiRayCount = TierValue<u8>(q.globalIllumination, 1, 2, 4);
        vp.ssgiMaxSteps = 12;
        vp.bloomMaxLevels = TierValue<u8>(q.bloom, 4, 5, 7);
        if (q.bloom == QualityTier::Off)
        {
            vp.bloomEnabled = false;
        }
        if (q.ambientOcclusion == QualityTier::Off)
        {
            vp.aoMode = 0u; // AoMode::Off
        }
        if (q.reflections == QualityTier::Off)
        {
            vp.ssrEnabled = false;
        }
        if (q.globalIllumination == QualityTier::Off)
        {
            vp.ssgiEnabled = false;
        }
        vp.msaaSamples = static_cast<u8>(q.msaaSamples < 1 ? 1u : q.msaaSamples);
        if (antialiasing)
        {
            vp.taaEnabled = q.antialiasing == AaMode::TAA;
            vp.fxaaEnabled = q.antialiasing == AaMode::FXAA;
            vp.needsMotion = vp.taaEnabled; // the caller ORs in SSR's and SSGI's temporal passes
        }
    }

    // The shadow textures' sizes a shadows tier takes: each cascade's resolution and the local-light
    // atlas's tile. High is the sizes they had before the levels; Off draws none, so it takes Low's.
    struct ShadowResolution
    {
        u32 cascade = 1024;
        u32 atlasTile = 512;
    };
    [[nodiscard]] constexpr ShadowResolution ShadowResolutionFor(QualityTier tier) noexcept
    {
        return ShadowResolution{TierValue<u32>(tier, 512, 768, 1024), TierValue<u32>(tier, 256, 512, 512)};
    }

    // The face resolution an environment tier gives the sky's prefiltered lighting (each scene's IBL):
    // High is the size it had before the levels.
    [[nodiscard]] constexpr u32 EnvironmentResolutionFor(ResolutionTier tier) noexcept
    {
        return tier == ResolutionTier::Low ? 128u : 256u;
    }

    // The face resolution an environment tier gives every reflection probe (one shared array): High is
    // the size it had before the levels.
    [[nodiscard]] constexpr u32 ProbeResolutionFor(ResolutionTier tier) noexcept
    {
        return tier == ResolutionTier::Low ? 64u : 128u;
    }

    // A quality level over a scene's extracted frame: shadows Off draws none, and the level's cap
    // shortens the scene's shadow reach (a cap of 0 leaves it).
    inline void ApplyQuality(foundation::render::ExtractedScene& scene, const RenderQualitySettings& q)
    {
        if (q.shadows == QualityTier::Off)
        {
            scene.DisableShadows();
        }
        if (q.shadowDistanceMax > 0.0f && scene.ShadowSettings().distance > q.shadowDistanceMax)
        {
            foundation::render::SceneShadowSettings capped = scene.ShadowSettings();
            capped.distance = q.shadowDistanceMax;
            scene.SetShadowSettings(capped);
        }
    }

    // Live re-resolving handles over the render scene systems' one-per-scene settings:
    // scene.environment and scene.postProcess return a handle typed as the
    // settings struct that re-resolves the scene's live settings on every field access, so a
    // behavior edits the scene's actual sky, fog and ambient (EnvironmentSystem) or exposure,
    // tonemap, bloom and AA (PostProcessSystem). The same idea as a component's `.of`, but
    // scene-scoped: these settings are one per scene, owned by the render scene systems, not entities.
    namespace settingsref
    {
        // Nothing: the handle's anchor, the scene's life, is all its resolver reads.
        struct SceneSettingsCtx
        {
        };


        [[nodiscard]] inline void* ResolveEnvironmentSettings(const Variant& value, ResolveFor)
        {
            scene::Scene* scene = scene::AnchoredScene(value); // null once the scene is gone
            if (scene == nullptr)
            {
                return nullptr;
            }
            EnvironmentSystem* system = scene->GetSystem<EnvironmentSystem>();
            return system != nullptr ? &system->Effective() : nullptr; // the values in effect
        }
        [[nodiscard]] inline void* ResolvePostProcessSettings(const Variant& value, ResolveFor)
        {
            scene::Scene* scene = scene::AnchoredScene(value); // null once the scene is gone
            if (scene == nullptr)
            {
                return nullptr;
            }
            PostProcessSystem* system = scene->GetSystem<PostProcessSystem>();
            return system != nullptr ? &system->Effective() : nullptr; // the values in effect
        }
    }

    // scene.environment: a re-resolving handle over the scene's live environment settings
    // (empty if the scene has no EnvironmentSystem). The scene's property declares it as
    // EnvironmentSettings (ExtendScene's declared type), since the getter hands back a Variant.
    [[nodiscard]] inline Variant EnvironmentSettingsOf(const foundation::script::Scene& sceneHandle)
    {
        scene::Scene* scene = sceneHandle.scene;
        if (scene == nullptr)
        {
            return Variant{};
        }
        // The scene is the anchor and the whole context: the resolver reads it from the anchor.
        return Variant::Resolving(&TypeOf<EnvironmentSettings>(), &settingsref::ResolveEnvironmentSettings, settingsref::SceneSettingsCtx{}, scene->Life().Get());
    }
    // scene.postProcess: a re-resolving handle over the scene's live post settings.
    [[nodiscard]] inline Variant PostProcessSettingsOf(const foundation::script::Scene& sceneHandle)
    {
        scene::Scene* scene = sceneHandle.scene;
        if (scene == nullptr)
        {
            return Variant{};
        }
        // The scene is the anchor and the whole context: the resolver reads it from the anchor.
        return Variant::Resolving(&TypeOf<PostProcessSettings>(), &settingsref::ResolvePostProcessSettings, settingsref::SceneSettingsCtx{}, scene->Life().Get());
    }

    // What scene.render.pick found under a point: the entity whose drawn surface the view ray met
    // first, how far along the ray, where and facing which way. It travels by value; entity()
    // reads the scene at call time, so a hit kept past its entity's end answers an invalid entity.
    struct SurfaceHit
    {
        scene::WeakSceneRef scene; // read through the scene's life: null once it is gone
        scene::EntityHandle handle = scene::EntityHandle::Invalid();
        bool hit = false;
        f32 distance = -1.0f; // world units along the ray; -1 on a miss
        Float3 position{0.0f, 0.0f, 0.0f};
        Float3 normal{0.0f, 0.0f, 0.0f};

        // The entity the ray met, or an invalid entity on a miss or once it is gone.
        [[nodiscard]] foundation::script::Entity entity() const
        {
            if (!hit || scene == nullptr || !scene->IsValid(handle))
            {
                return foundation::script::Entity{};
            }
            foundation::script::Entity e;
            e.scene = scene;
            e.entityIndex = handle.index;
            e.entityGeneration = handle.generation;
            return e;
        }
    };

    // A scene-bound render handle (scene.render): runtime world operations on render
    // components that need a run service the component data cannot reach, such as swapping a
    // resource::Ref by id (mesh, material slot). Keyed by entity, like ScenePhysics (the component is
    // auto-reflected data; the scene handle does world operations keyed by entity). A value type
    // carrying the scene pointer.
    struct SceneRenderFacade
    {
        scene::WeakSceneRef scene; // read through the scene's life: null once it is gone

        // How much light reaches `position` (linear RGB, the units lights are authored in): every
        // enabled light with the renderer's own range falloff and spot cone, a light that casts
        // shadows stopped by what stands between (a ray through the scene's solid surfaces, among
        // the collision groups in `groupMask`), plus the ambient. The light a surface facing each
        // light would get, before its colour and angle: a CPU estimate of the shading for a light
        // meter or a guard's eye, not a read of the frame (the sky's image-based light is not in
        // it). Ask from a point off any surface: a ray that starts inside a wall is stopped by it.
        [[nodiscard]] Float3 lightAt(Float3 position) const;
        [[nodiscard]] Float3 lightAt(Float3 position, u32 groupMask) const;

        // The world ray under `point` on the view the scene was last drawn in, the point 0 to 1
        // across and down from the view's top left (Input.pointer()): through its primary camera
        // as drawn, at the shape it drew at, so a letterboxed or stretched view needs no size from
        // the game. Before the scene is first drawn (or with no window) the camera's own aspect
        // stands in. A zero ray (no direction) when the scene has no primary camera.
        [[nodiscard]] Ray viewRay(Float2 point) const;
        // The entity whose drawn surface is under `point` (as viewRay), nearest first, up to the
        // camera's far plane: the triangles of its visible meshes (a skinned mesh in its bind
        // pose), no physics needed. hit is false on a miss.
        [[nodiscard]] SurfaceHit pick(Float2 point) const;

        // Swap the entity's MeshComponent mesh to resource `id`, binding it through the run's
        // resource manager so the swap takes effect live (a bare VM with no manager sets the id
        // only, unbound). False (a no-op) if the scene is null or the entity has no MeshComponent.
        bool setMesh(foundation::script::Entity entity, Guid id) const
        {
            MeshComponent* mesh = MeshOf(entity);
            if (mesh == nullptr)
            {
                return false;
            }
            mesh->mesh.SetId(id);
            if (auto* resources = foundation::script::CurrentRunResources())
            {
                mesh->mesh.Bind(*resources);
            }
            return true;
        }

        // Swap the entity's material in `slot` (slot 0: single-material meshes, the whole-mesh slot)
        // to resource `id`, binding it through the run's resource manager; the slots grow to reach
        // it. False for an entity without a mesh or a negative slot.
        bool setMaterial(foundation::script::Entity entity, Guid id) const
        {
            return setMaterial(entity, id, 0);
        }
        bool setMaterial(foundation::script::Entity entity, Guid id, i32 slot) const
        {
            MeshComponent* mesh = MeshOf(entity);
            if (mesh == nullptr || slot < 0)
            {
                return false;
            }
            while (mesh->materials.Size() <= static_cast<usize>(slot))
            {
                mesh->materials.PushBack(foundation::resource::Ref<materials::Material>{});
            }
            mesh->materials[static_cast<usize>(slot)].SetId(id);
            if (auto* resources = foundation::script::CurrentRunResources())
            {
                mesh->materials[static_cast<usize>(slot)].Bind(*resources);
            }
            return true;
        }

        // Set one of the entity's material properties for it alone: the material in `slot` draws with
        // `value` for the property `name` (as the material editor shows it: Roughness, EmissiveColor,
        // or an effect's value as `Effect.Property`: Wind.Strength), every other mesh using that
        // material unchanged. A Float4 for a colour or a vector: a colour
        // as authored, sRGB rgba, and an HDR colour (EmissiveColor) sRGB rgb with its intensity in w.
        // A name the material does not have, or a value wider than the property, changes nothing.
        // Runtime only: not saved with the scene. False for an entity without a mesh or a negative slot.
        bool setMaterialFloat(foundation::script::Entity entity, i32 slot, String name, f32 value) const
        {
            MeshComponent* mesh = MeshOf(entity);
            if (mesh == nullptr || slot < 0)
            {
                return false;
            }
            mesh->SetMaterialProperty(static_cast<u32>(slot), name, Float4{value, 0, 0, 0}, sizeof(f32));
            return true;
        }
        bool setMaterialFloat4(foundation::script::Entity entity, i32 slot, String name, Float4 value) const
        {
            MeshComponent* mesh = MeshOf(entity);
            if (mesh == nullptr || slot < 0)
            {
                return false;
            }
            mesh->SetMaterialProperty(static_cast<u32>(slot), name, value, sizeof(Float4));
            return true;
        }
        // Put a property set by setMaterialFloat/Float4 back to the material's own value; false if it
        // was not set.
        bool clearMaterialProperty(foundation::script::Entity entity, i32 slot, String name) const
        {
            MeshComponent* mesh = MeshOf(entity);
            return mesh != nullptr && slot >= 0 && mesh->ClearMaterialProperty(static_cast<u32>(slot), name);
        }

        // Point the entity's camera at the texture `id` (a render texture asset): it then draws
        // into that texture instead of the screen. A nil id clears the target, so the camera may
        // be the screen's again. Bound through the run's resource manager, like setMesh. False
        // (a no-op) for an entity without a CameraComponent.
        bool setCameraTarget(foundation::script::Entity entity, Guid id) const
        {
            CameraComponentManager* cameras =
                (scene != nullptr) ? scene->GetSystem<CameraComponentManager>() : nullptr;
            CameraComponent* camera = (cameras != nullptr) ? cameras->Edit(entity.Handle()) : nullptr;
            if (camera == nullptr)
            {
                return false;
            }
            camera->target = foundation::resource::Ref<texture::Texture>{};
            camera->target.SetId(id);
            if (auto* resources = foundation::script::CurrentRunResources(); resources != nullptr &&
                                                                             !id.IsNil())
            {
                camera->target.Bind(*resources);
            }
            return true;
        }

        // The scene's own, read by scripts as a property of the scene (ExtendScene).
        [[nodiscard]] static SceneRenderFacade ForScene(const foundation::script::Scene& sceneHandle)
        {
            return SceneRenderFacade{sceneHandle.scene};
        }

    private:
        [[nodiscard]] MeshComponent* MeshOf(foundation::script::Entity entity) const
        {
            if (scene == nullptr)
            {
                return nullptr;
            }
            MeshComponentManager* meshes = scene->GetSystem<MeshComponentManager>();
            return (meshes != nullptr) ? meshes->Edit(entity.Handle()) : nullptr;
        }
    };

    // scene.debugDraw: immediate-mode debug drawing into a scene's per-scene gizmo list, drawn
    // in every view of that scene (including play-in-editor) and cleared each frame, so a persistent overlay
    // (an aim path, a marker) must be re-issued every tick from a script's update. A value handle
    // carrying the scene ptr; each call resolves the RenderSubsystem via the per-context render
    // service and appends to DebugScene(scene). Colors are 0..1 sRGB floats, as entered everywhere
    // (alpha 1); world units.
    // Methods are defined in RenderComponentsImpl.cpp (the impl unit can see :subsystem's
    // RenderSubsystem; this :components interface cannot).
    struct DebugDrawFacade
    {
        scene::WeakSceneRef scene; // read through the scene's life: null once it is gone

        // A depth-tested world-space segment from (x0,y0,z0) to (x1,y1,z1).
        void line(f32 x0, f32 y0, f32 z0, f32 x1, f32 y1, f32 z1, f32 r, f32 g, f32 b) const;
        // A segment from `origin` extending along `direction` (drawn to origin+direction).
        void ray(f32 x, f32 y, f32 z, f32 dx, f32 dy, f32 dz, f32 r, f32 g, f32 b) const;
        // A line with an arrowhead at the end point (direction cue).
        void arrow(f32 x0, f32 y0, f32 z0, f32 x1, f32 y1, f32 z1, f32 r, f32 g, f32 b) const;
        // A wireframe sphere, or a 3-axis cross marker, at a point.
        void sphere(f32 x, f32 y, f32 z, f32 radius, f32 r, f32 g, f32 b) const;
        void cross(f32 x, f32 y, f32 z, f32 size, f32 r, f32 g, f32 b) const;
        // A world-space text label anchored at (x,y,z).
        void text(f32 x, f32 y, f32 z, String label, f32 r, f32 g, f32 b) const;

        // ---- points by Float3, a Color, and `overlay` to draw over the scene instead of depth
        // tested ----
        void line(Float3 from, Float3 to, Color color) const;
        void line(Float3 from, Float3 to, Color color, bool overlay) const;
        void ray(Float3 origin, Float3 direction, Color color) const;
        void ray(Float3 origin, Float3 direction, Color color, bool overlay) const;
        void wireBox(Float3 min, Float3 max, Color color) const;
        void wireBox(Float3 min, Float3 max, Color color, bool overlay) const;
        void wireSphere(Float3 center, f32 radius, Color color) const;
        void cross(Float3 center, f32 size, Color color) const;
        void cross(Float3 center, f32 size, Color color, bool overlay) const;
        void arrow(Float3 start, Float3 end, Color color) const;
        void arrow(Float3 start, Float3 end, Color color, f32 headSize) const;
        void text(Float3 worldPosition, String label, Color color) const;
        // Text in screen pixels from the top left, at `scale`.
        void screenText(f32 x, f32 y, String label, Color color) const;
        void screenText(f32 x, f32 y, String label, Color color, f32 scale) const;

        // The scene's own, read by scripts as a property of the scene (ExtendScene).
        [[nodiscard]] static DebugDrawFacade ForScene(const foundation::script::Scene& sceneHandle)
        {
            return DebugDrawFacade{sceneHandle.scene};
        }
    };

} // namespace foundation::render (exported)

// Registers all render component and enum reflection (idempotent). Called by RenderSubsystem::OnInit
// so every app with a renderer gets reflected components for free. Non-inline: the body touches
// module-linkage registration functions, which an exported inline definition may not.
export namespace engine::render
{
    void RegisterRenderComponentReflection();

    // Surfaces the render components to scripts: registers MeshComponent and LightComponent
    // in the global type registry, seeds their emission roots, and makes their class names
    // import-visible in behavior/Level preludes, so `MeshComponent.of(entity).visible = false` etc.
    // work on both backends. Called by the composition root (like RegisterPhysicsScriptFacade).
    void RegisterRenderScriptFacade();
}
