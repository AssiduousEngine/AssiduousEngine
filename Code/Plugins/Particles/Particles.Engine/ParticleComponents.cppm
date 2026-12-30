// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// engine.particles:components - the ECS bridge between foundation.particles (the CPU simulation)
// and the renderer.
//
//   ParticleEffectComponent:        attaches a ParticleEffect to an entity; owns its runtime instance.
//   ParticleEffectComponentManager: a SceneSystem that ticks every instance (scene-driven
//                                   simulation) and packs live billboards into
//                                   ParticleBillboardRenderData during render extraction (the
//                                   IRenderDataProvider role, called by the ParticleSubsystem).

module;
#include "Core/Prelude.h"
#include "Core/Reflection/Reflect.h"
#include "Profiler/Profiler.h" // PROFILE_SCOPE (compiles to nothing when disabled)

export module particles.engine:components;

import foundation.core;
import foundation.profiler;
import foundation.rhi;                // TextureView (billboard texture)
import foundation.scene;              // Scene, ComponentManager, EntityHandle, ScenePhase
import foundation.render;             // ExtractedScene, RenderCategories, MultiMeshRenderData
import foundation.geometry;           // StaticMesh (mesh-mode particles)
import foundation.materials;          // Material (mesh-mode particles)
import particles.foundation;          // ParticleEffect / ParticleEffectInstance / ParticleSystem
import foundation.resource;           // Proxy (cooked-resource handle)
import foundation.texture;            // Texture::View() for resolved per-system textures
import foundation.texture.resource;
import foundation.script.facades; // script::Entity/Scene, CurrentRunResources (the SceneParticles handle)
import engine.render;             // ExtractPrimaryCamera: the point the sort and the ribbons face
import :renderdata;

using namespace foundation::core;
namespace rhi = foundation::rhi;
namespace scene = foundation::scene;
namespace render = foundation::render;
namespace geometry = foundation::geometry;
namespace materials = foundation::materials;
namespace resource = foundation::resource;
namespace texture = foundation::texture;


export namespace particles
{
    // Foundation aliases (sibling engine::* namespaces would otherwise shadow these).
    namespace render = foundation::render;
    namespace scene = foundation::scene;
    namespace script = foundation::script;

    // Attach a particle effect to an entity. On the code path the effect is borrowed (the app owns
    // it); on the cooked path (effectAsset) the component owns a clone. SetEffect spins up the
    // runtime instance.
    // What a particle effect's player last asked of it.
    enum class ParticlePlayRequest : u8
    {
        None, // nothing yet: the component's autoPlay decides
        Play,
        Stop,
    };

    struct ParticleEffectComponent
    {
        ParticleEffect* effect = nullptr; // borrowed
        UniquePtr<ParticleEffectInstance> instance;
        rhi::TextureViewHandle texture{}; // billboard atlas (borrowed); null = untextured (soft dot)
        // Mesh-mode systems (ParticleRenderMode::Mesh) draw this mesh per particle through the instanced-
        // mesh path. Held while attached; per-particle transform = position * axis/rotation *
        // (size.x, size.y, size.x) * meshScale.
        foundation::resource::Ref<geometry::StaticMesh> mesh;
        foundation::resource::Ref<materials::Material> material;
        f32 meshScale = 1.0f;
        // How large this placement draws its particles against the effect's own sizes: one hit
        // effect, scaled up on a large target and down on a small one, without a second asset.
        // Billboards, mesh particles and trail widths alike; where they go is the emitter's.
        f32 sizeScale = 1.0f;
        // Light-mode systems (ParticleRenderMode::Light) add a point light per particle (capped) to the
        // scene's clustered-forward light list, so particles illuminate their surroundings; they also draw
        // the billboard glow. Intensity scales by particle alpha (fades out); range is fixed per emitter.
        f32 lightIntensity = 4.0f;
        f32 lightRange = 4.0f;
        bool visible = true;
        // Billboards and trails drawn after tonemap, in their authored colours, sorted among the
        // Post Tonemap sprites (a board's effects over pictures that keep their painted colours).
        // Still hidden behind the scene. Mesh systems keep their material's pass, and a distorting
        // system its own.
        bool postTonemap = false;
        // Emits as soon as the effect attaches. Off, it waits for play: an attack's effect that
        // starts idle.
        bool autoPlay = true;
        // What play, stop or restart last asked for (runtime only). Kept so that a call made
        // before the effect attaches (from a behaviour's start) or across a re-attach (a reload)
        // still holds.
        ParticlePlayRequest playRequest = ParticlePlayRequest::None;

        // Cooked-resource path: a guid-serialized ref to the cooked effect that follows hot
        // reloads, and the component's own independent clone (a stable address across component
        // moves; the instance borrows *ownedEffect). The manager attaches or re-attaches when the
        // resolved product changes (a pick, a load, or a hot reload).
        foundation::resource::Ref<ParticleEffectResource> effectAsset;
        UniquePtr<ParticleEffect> ownedEffect;
        ParticleEffectResource* attachedResource = nullptr; // what ownedEffect was cloned from

        // Runtime-only scratch (not serialized): a per-system RefPtr view of the effect's resolved
        // material proxies (from the cooked resource's SystemMaterials), refreshed at extract so a
        // mesh system's MultiMeshRenderData can borrow a stable per-submesh array for the frame, as
        // the render MeshComponent's materialCache does. Indexed
        // [systemIndex][SubMesh::materialIndex]; slot 0 is the whole mesh.
        Array<Array<RefPtr<materials::Material>>> effectMaterialCache;

        // Code path: attach a borrowed, app-owned effect (tests/samples building effects in code).
        void SetEffect(ParticleEffect& fx)
        {
            effect = &fx;
            // The component is a value in the manager's pool, and there is no per-manager allocator
            // for what a component owns, so the instance comes from the process allocator.
            instance = MakeUnique<ParticleEffectInstance>(DefaultAllocator(), fx);
            HoldUnlessPlaying();
        }
        // Cooked path: attach a bound ParticleEffectResource. The component clones the cooked template
        // into its own effect (so multiple entities don't share live particle state) and simulates that;
        // each system's bound texture comes from the resource's own systems.
        void SetEffect(resource::Proxy<ParticleEffectResource> res)
        {
            effectAsset.SetProxy(res);
            AttachResource(res.Get());
        }

        // (Re)clone `res` as this component's live effect. Called by SetEffect and by the manager
        // when the ref's resolved product changes.
        void AttachResource(ParticleEffectResource* res)
        {
            attachedResource = res;
            ownedEffect = MakeUnique<ParticleEffect>(DefaultAllocator());
            if (res != nullptr)
            {
                CloneEffect(res->Effect(), *ownedEffect);
            }
            effect = ownedEffect.Get();
            instance = MakeUnique<ParticleEffectInstance>(DefaultAllocator(), *ownedEffect);
            HoldUnlessPlaying();
        }

        // A fresh instance emits; this stops it when the player asked it to, or when nothing has
        // been asked and the component does not play on its own.
        void HoldUnlessPlaying()
        {
            const bool play = playRequest == ParticlePlayRequest::Play ||
                              (playRequest == ParticlePlayRequest::None && autoPlay);
            if (!play && instance)
            {
                instance->Stop();
            }
        }

        // Attach a resource for render-resource lookup only (its systems' bound meshes, textures and
        // materials), without re-cloning the effect. The editor
        // preview keeps its live borrowed effect (SetEffect(ParticleEffect&)) for the simulation,
        // so scalar edits stay live, while these resolved resources drive rendering. Safe on the
        // code path (no effectAsset proxy, so the manager never re-attaches over it). The caller
        // owns `res`, keeps it alive and rebuilds it when the effect's refs or system set change.
        void SetRenderResources(ParticleEffectResource* res) noexcept { attachedResource = res; }
    };

    // Persist the resource refs and tunables; the live instance, the clone and the raw view are
    // runtime-only.
    inline void Serialize(ISerializer& ar, ParticleEffectComponent& c)
    {
        foundation::core::Serialize(ar, "effect", c.effectAsset);
        foundation::core::Serialize(ar, "mesh", c.mesh);
        foundation::core::Serialize(ar, "material", c.material);
        foundation::core::Serialize(ar, "meshScale", c.meshScale);
        foundation::core::Serialize(ar, "lightIntensity", c.lightIntensity);
        foundation::core::Serialize(ar, "lightRange", c.lightRange);
        foundation::core::Serialize(ar, "visible", c.visible);
        if (ar.Mode() == SerializeMode::Write || ar.Version() >= 2) // older records read as playing
        {
            foundation::core::Serialize(ar, "autoPlay", c.autoPlay);
        }
        if (ar.Mode() == SerializeMode::Write || ar.Version() >= 3) // older records draw the effect's sizes
        {
            foundation::core::Serialize(ar, "sizeScale", c.sizeScale);
        }
        if (ar.Mode() == SerializeMode::Write || ar.Version() >= 4) // older records draw before tonemap
        {
            foundation::core::Serialize(ar, "postTonemap", c.postTonemap);
        }
    }

    inline void ResolveResources(resource::ResourceManager& manager, ParticleEffectComponent& c)
    {
        c.effectAsset.Bind(manager);
        c.mesh.Bind(manager);
        c.material.Bind(manager);
    }

    class ParticleEffectComponentManager final
        : public scene::SerializableComponentManager<ParticleEffectComponent>,
          public render::IRenderDataProvider,
          public scene::IScenePlayback
    {
    public:
        ParticleEffectComponentManager()
            : scene::SerializableComponentManager<ParticleEffectComponent>(u8"particle_effect")
        {
        }

        [[nodiscard]] scene::IScenePlayback* AsPlayback() noexcept override { return this; }

        // True while the effect is still emitting or still has live particles, and while one set to
        // play has not attached yet (its effect still loading), so a transient entity spawned with
        // it is not taken for finished before it starts. An effect that failed to load has ended.
        [[nodiscard]] bool IsPlaying(scene::EntityHandle entity) override
        {
            const ParticleEffectComponent* c = Get(entity);
            if (c == nullptr)
            {
                return false;
            }
            if (c->instance.Get() != nullptr)
            {
                return !c->instance->IsFinished();
            }
            const bool willPlay = c->playRequest == ParticlePlayRequest::Play ||
                                  (c->playRequest == ParticlePlayRequest::None && c->autoPlay);
            if (!willPlay)
            {
                return false;
            }
            if (c->effect != nullptr || c->effectAsset.Get() != nullptr)
            {
                return true;
            }
            const auto* handle = c->effectAsset.GetProxy().Handle();
            return c->effectAsset.id != Guid{} &&
                   (handle == nullptr || handle->State() != foundation::resource::ResourceState::Failed);
        }

        void OnSceneCreate(scene::Scene& scene) override { m_scene = &scene; }
        [[nodiscard]] bool IsSimulationOnly() const noexcept override { return false; }

        /// Begins or resumes the entity's effect; before the effect attaches, it attaches playing.
        void Play(scene::EntityHandle entity)
        {
            if (ParticleEffectInstance* i = Request(entity, ParticlePlayRequest::Play))
            {
                i->Play();
            }
        }
        /// Stops emitting (live particles finish out); before the effect attaches, it attaches
        /// stopped.
        void Stop(scene::EntityHandle entity)
        {
            if (ParticleEffectInstance* i = Request(entity, ParticlePlayRequest::Stop))
            {
                i->Stop();
            }
        }
        /// Empties the effect and begins emitting fresh (a one-shot fired again).
        void Restart(scene::EntityHandle entity)
        {
            if (ParticleEffectInstance* i = Request(entity, ParticlePlayRequest::Play))
            {
                i->Reset();
                i->Play();
            }
        }

        /// Plays the effect asset `effect` once at `position`, turned by `rotation`, on an entity of a
        /// pool this manager keeps: one that played the effect out is used again, so a game firing the
        /// same burst many times makes its entities once. The entity goes back to the pool when the
        /// effect has played out, so a looping one plays until it is stopped. That entity is the
        /// pool's: move it while it plays, but do not keep it or destroy it. Invalid outside a scene.
        scene::EntityHandle PlayAt(foundation::resource::ResourceManager& resources, const Guid& effect,
                                   Float3 position, Quaternion rotation = Quaternion::Identity)
        {
            if (m_scene == nullptr || effect.IsNil())
            {
                return scene::EntityHandle{};
            }
            scene::EntityHandle entity{};
            if (Array<scene::EntityHandle>* idle = m_pooledIdle.Find(effect))
            {
                while (!idle->IsEmpty() && !entity.IsAssigned())
                {
                    const scene::EntityHandle candidate = idle->Back();
                    idle->PopBack();
                    if (m_scene->IsValid(candidate) && Get(candidate) != nullptr)
                    {
                        entity = candidate;
                    }
                }
            }
            const bool reused = entity.IsAssigned();
            if (!reused)
            {
                entity = m_scene->CreateEntity(u8"Particle Effect");
                ParticleEffectComponent& c = Add(entity);
                c.effectAsset.SetId(effect);
                c.effectAsset.Bind(resources);
            }
            m_scene->SetLocalTransform(entity, Transform{position, rotation, Float3::One});
            if (reused)
            {
                m_scene->SetActive(entity, true);
                Restart(entity);
            }
            m_pooledPlaying.PushBack(Pooled{entity, effect});
            return entity;
        }
        /// PlayAt the effect at content path `path` ("Effects/Spark"). Invalid when the path names
        /// no particle effect, which the resource manager says once.
        scene::EntityHandle PlayAt(foundation::resource::ResourceManager& resources, StringView path,
                                   Float3 position, Quaternion rotation = Quaternion::Identity)
        {
            if (!resources.Find<ParticleEffectResource>(path))
            {
                return scene::EntityHandle{};
            }
            return PlayAt(resources, resources.IdAt(path), position, rotation);
        }
        /// How many entities PlayAt keeps waiting to play `effect` again.
        [[nodiscard]] usize PooledIdleCount(const Guid& effect) const
        {
            const Array<scene::EntityHandle>* idle = m_pooledIdle.Find(effect);
            return idle != nullptr ? idle->Size() : 0u;
        }

        // The dispatch id of the ParticleRenderer (set by the ParticleSubsystem after it registers it).
        void SetBillboardRendererId(u16 id) noexcept { m_billboardRendererId = id; }
        /// The mesh renderer's registration id, for the instanced-mesh sets (never assume 0).
        void SetMeshRendererId(u16 id) noexcept { m_meshRendererId = id; }

        /// The camera position the alpha sort and the trail ribbons work from: the scene's
        /// primary camera as of the last tick (the origin until one exists).
        [[nodiscard]] Float3 CameraPosition() const noexcept { return m_cameraPos; }

        // Scene-driven simulation: advance every instance in PostTransform, once the transforms are
        // final (and before render extraction reads them). Run any earlier, an effect spawned this
        // frame (a prefab a behaviour placed in its update) would read its not-yet-composed world
        // position, the origin, and fire a one-shot burst there.
        void OnUpdate(scene::ScenePhase phase, f32 deltaTime) override
        {
            if (phase != scene::ScenePhase::PostTransform || m_scene == nullptr)
            {
                return;
            }
            PROFILE_SCOPE("Particles.Simulate");
            // The point the back-to-front sort and the camera-facing ribbons work from: the scene's
            // primary camera, refreshed every tick.
            {
                render::ViewCamera camera;
                if (::engine::render::ExtractPrimaryCamera(*m_scene, camera))
                {
                    m_cameraPos = camera.position;
                }
            }
            ForEachEdit(
                [&](ParticleEffectComponent& c, scene::EntityHandle owner)
                {
                    if (!m_scene->IsEffectivelyActive(owner))
                    {
                        return; // no simulation, no emission; live particles freeze
                    }
                    // Attach/re-attach when the ref's resolved product changed (a pick, a scene load's
                    // resolve pass, or a hot reload swapping the product behind the proxy).
                    ParticleEffectResource* res = c.effectAsset.Get();
                    if (res != c.attachedResource && res != nullptr)
                    {
                        c.AttachResource(res);
                    }
                    if (!c.instance)
                    {
                        return;
                    }
                    c.instance->position = m_scene->GetWorldPosition(owner);
                    c.instance->rotation = m_scene->GetWorldRotation(owner);
                    c.instance->Update(deltaTime, m_cameraPos);
                });
            ReturnPlayedOut();
        }

        // render::IRenderDataProvider: pack each visible billboard system's live particles into a
        // ParticleBillboardRenderData batch and add it to the snapshot. Called during render extraction
        // (this scene's turn). Mesh-mode systems are handled elsewhere (instanced mesh).
        void ExtractRenderData(render::ExtractedScene& snapshot) override
        {
            PROFILE_SCOPE("Particles.Extract");
            const u16 billboardRendererId = m_billboardRendererId;
            m_scratchUsed = 0;
            m_xformUsed = 0;
            m_tintUsed = 0;
            m_trailUsed = 0;
            ForEachEdit(
                [&](ParticleEffectComponent& c, scene::EntityHandle owner)
                {
                    if (!c.visible || !c.instance ||
                        (m_scene != nullptr && !m_scene->IsEffectivelyActive(owner)))
                    {
                        return; // frozen particles also do not render
                    }
                    // The emitter's world transform, used to re-base Local-space particles at extract.
                    m_emitterWorld = (m_scene != nullptr) ? m_scene->GetWorldMatrix(owner)
                                                          : Float4x4::Identity();
                    m_sizeScale = c.sizeScale;
                    ParticleEffect& fx = c.instance->Effect();
                    for (i32 s = 0; s < fx.SystemCount(); ++s)
                    {
                        ParticleSystem* sys = fx.GetSystem(s);
                        if (sys == nullptr)
                        {
                            continue;
                        }
                        if (sys->renderMode == ParticleRenderMode::Mesh)
                        {
                            ExtractMeshSystem(*sys, c, owner, s, snapshot);
                            continue;
                        }
                        if (sys->renderMode == ParticleRenderMode::Trail)
                        {
                            ExtractTrailSystem(*sys, c, s, snapshot);
                            continue;
                        }
                        const i32 alive = sys->AliveCount();
                        if (alive <= 0)
                        {
                            continue;
                        }
                        // Light-mode: illuminate the scene with a capped set of point lights (drawn as billboards too).
                        if (sys->renderMode == ParticleRenderMode::Light)
                        {
                            ExtractLights(*sys, c, snapshot);
                        }

                        Array<ParticleBillboardInstance>& scratch = AcquireScratch();
                        scratch.Resize(static_cast<usize>(alive));
                        Float3 boundsMin{1e30f, 1e30f, 1e30f}, boundsMax{-1e30f, -1e30f, -1e30f};
                        const i32* order =
                            (sys->sortParticles && sys->blendMode == ParticleBlendMode::Alpha)
                                ? BuildBackToFrontOrder(*sys)
                                : nullptr;
                        PackBillboards(*sys, scratch.Data(), boundsMin, boundsMax, order);

                        ParticleBillboardRenderData* rd =
                            snapshot.Add<ParticleBillboardRenderData>();
                        if (rd == nullptr)
                        {
                            continue;
                        }
                        rd->category = CategoryOf(*sys, c.postTonemap);
                        rd->rendererId = billboardRendererId;
                        rd->instances = scratch.Data();
                        rd->count = static_cast<u32>(alive);
                        rd->texture = SystemTextureView(c, s);
                        rd->blend = sys->blendMode;
                        rd->distortion = DistortionOf(*sys);
                        const Float3 center = (boundsMin + boundsMax) * 0.5f;
                        rd->worldCenter = center;
                        rd->worldRadius =
                            Length(boundsMax - center) + LargestSize(*sys) * m_sizeScale;
                    }
                });
        }

    private:
        // A distorting system draws offsets, not colour, in a category of its own. Otherwise drawn
        // after tonemap means world UI, with the sprites that keep their authored colours.
        [[nodiscard]] static render::RenderCategory CategoryOf(const ParticleSystem& sys, bool postTonemap) noexcept
        {
            return sys.blendMode == ParticleBlendMode::Distortion ? render::RenderCategories::Distortion
                   : postTonemap                                ? render::RenderCategories::WorldUI
                                                                : render::RenderCategories::Transparent;
        }

        [[nodiscard]] static materials::Distortion DistortionOf(const ParticleSystem& sys) noexcept
        {
            materials::Distortion d{};
            d.shape = sys.distortionShape;
            d.strength = sys.distortionStrength;
            d.scroll = sys.distortionScroll;
            d.radius = sys.distortionRadius;
            d.width = sys.distortionWidth;
            return d;
        }

        // Records what the player asked for and hands back the instance to apply it to, null
        // while no effect is attached.
        [[nodiscard]] ParticleEffectInstance* Request(scene::EntityHandle entity, ParticlePlayRequest request)
        {
            ParticleEffectComponent* c = Edit(entity);
            if (c == nullptr)
            {
                return nullptr;
            }
            c->playRequest = request;
            return c->instance.Get();
        }

        struct Pooled
        {
            scene::EntityHandle entity;
            Guid effect;
        };

        // PlayAt's entities whose effect has played out go back to the pool, inactive; one
        // destroyed from outside is forgotten.
        void ReturnPlayedOut()
        {
            for (usize i = m_pooledPlaying.Size(); i-- > 0;)
            {
                const Pooled pooled = m_pooledPlaying[i];
                if (!m_scene->IsValid(pooled.entity) || Get(pooled.entity) == nullptr)
                {
                    m_pooledPlaying.RemoveAtSwap(i);
                    continue;
                }
                if (IsPlaying(pooled.entity))
                {
                    continue;
                }
                m_scene->SetActive(pooled.entity, false);
                Array<scene::EntityHandle>* idle = m_pooledIdle.Find(pooled.effect);
                if (idle == nullptr)
                {
                    idle = &m_pooledIdle.InsertOrAssign(pooled.effect, Array<scene::EntityHandle>{});
                }
                idle->PushBack(pooled.entity);
                m_pooledPlaying.RemoveAtSwap(i);
            }
        }

        // Map a render mode to the shader's orientation mode (0 camera / 1 camera-about-Y / 2 world-XY).
        [[nodiscard]] static f32 OrientationMode(ParticleRenderMode m) noexcept
        {
            switch (m)
            {
            case ParticleRenderMode::VerticalBillboard:
                return 1.0f;
            case ParticleRenderMode::HorizontalBillboard:
                return 2.0f;
            default:
                return 0.0f; // Billboard / Stretched
            }
        }

        // `order` (nullable) remaps output slot -> source particle index; null = identity. Sorted
        // back-to-front for alpha systems so overlapping transparents composite correctly.
        void PackBillboards(ParticleSystem& sys, ParticleBillboardInstance* out, Float3& bmin,
                            Float3& bmax, const i32* order = nullptr)
        {
            ParticleStreamContainer& st = sys.Streams();
            CPUStream<Float3>* pos = st.Positions();
            CPUStream<Float2>* sizes = st.Sizes();
            CPUStream<Float4>* cols = st.Colors();
            CPUStream<f32>* rots = st.Rotations();
            CPUStream<Float3>* vels = st.Velocities();
            CPUStream<f32>* ages = st.Ages();
            CPUStream<f32>* lifes = st.Lifetimes();
            const bool stretch = (sys.renderMode == ParticleRenderMode::StretchedBillboard);
            const f32 modeF = OrientationMode(sys.renderMode);
            const f32 softDist = sys.softParticles ? sys.softDistance : 0.0f; // 0: no soft fade
            const bool flip = sys.flipbook.IsActive();
            CPUStream<f32>* flipStarts = (flip && sys.flipbook.randomStart) ? st.FlipbookStarts() : nullptr;
            const i32 alive = sys.AliveCount();
            const Float4x4 xform =
                sys.simulationSpace == ParticleSpace::Local ? m_emitterWorld : Float4x4::Identity();
            const bool localXform = sys.simulationSpace == ParticleSpace::Local;
            for (i32 k = 0; k < alive; ++k)
            {
                const i32 i = (order != nullptr) ? order[k] : k;
                Float3 p = (pos != nullptr) ? (*pos)[i] : Float3::Zero;
                if (localXform)
                {
                    p = TransformPoint(p, xform);
                }
                const Float2 sz =
                    ((sizes != nullptr) ? (*sizes)[i] : Float2{0.1f, 0.1f}) * m_sizeScale;
                ParticleBillboardInstance& o = out[k];
                o.position = p;
                o.width = sz.x;
                o.height = sz.y;
                o.rotation = (rots != nullptr) ? (*rots)[i] : 0.0f;
                o.mode = modeF;
                o.softDistance = softDist;
                o.depthBias = sys.depthBias;
                // The renderer fills the distortion for a distorting system's draw.
                o.distortionShape = 0.0f;
                o.distortionScroll = Float2{0.0f, 0.0f};
                o.distortionStrength = 0.0f;
                o.distortionRadius = 0.0f;
                o.distortionWidth = 0.0f;
                o.pad0 = 0.0f;
                o.color = (cols != nullptr) ? ParticleColorToLinear((*cols)[i])
                                            : Float4{1.0f, 1.0f, 1.0f, 1.0f};
                const f32 lifeRatio = (ages != nullptr && lifes != nullptr && (*lifes)[i] > 0.0f)
                                          ? ((*ages)[i] / (*lifes)[i])
                                          : 0.0f;
                o.uvRect = flip ? sys.flipbook.FrameUV(lifeRatio, (*ages)[i],
                                                       (flipStarts != nullptr) ? (*flipStarts)[i] : 0.0f)
                                : Float4{0.0f, 0.0f, 1.0f, 1.0f};
                Float3 v = (stretch && vels != nullptr) ? (*vels)[i] : Float3::Zero;
                if (localXform && stretch)
                {
                    v = TransformDirection(v, xform);
                }
                o.velocity = v;
                o.stretch = stretch ? sys.stretchScale : 0.0f;
                bmin = Float3{Min(bmin.x, p.x), Min(bmin.y, p.y), Min(bmin.z, p.z)};
                bmax = Float3{Max(bmax.x, p.x), Max(bmax.y, p.y), Max(bmax.z, p.z)};
            }
        }

        // Fill `order` with alive-particle indices sorted back-to-front (farthest camera distance first)
        // so an alpha-blended system composites correctly. Local-space positions are transformed first.
        const i32* BuildBackToFrontOrder(ParticleSystem& sys)
        {
            PROFILE_SCOPE("Particles.Sort");
            const i32 alive = sys.AliveCount();
            CPUStream<Float3>* pos = sys.Streams().Positions();
            if (pos == nullptr)
            {
                return nullptr;
            }
            const bool localXform = sys.simulationSpace == ParticleSpace::Local;
            m_sortOrder.Resize(static_cast<usize>(alive));
            m_sortDist.Resize(static_cast<usize>(alive));
            for (i32 i = 0; i < alive; ++i)
            {
                Float3 p = (*pos)[i];
                if (localXform)
                {
                    p = TransformPoint(p, m_emitterWorld);
                }
                m_sortOrder[static_cast<usize>(i)] = i;
                m_sortDist[static_cast<usize>(i)] = LengthSquared(p - m_cameraPos);
            }
            const f32* dist = m_sortDist.Data();
            m_sortOrder.Sort([dist](i32 a, i32 b) { return dist[a] > dist[b]; }, m_sortMerge); // farthest first
            return m_sortOrder.Data();
        }

        [[nodiscard]] static f32 LargestSize(ParticleSystem& sys) noexcept
        {
            CPUStream<Float2>* sizes = sys.Streams().Sizes();
            if (sizes == nullptr)
            {
                return 0.5f;
            }
            f32 m = 0.0f;
            for (i32 i = 0; i < sys.AliveCount(); ++i)
            {
                m = Max(m, Max((*sizes)[i].x, (*sizes)[i].y));
            }
            return m;
        }

        // Per-batch scratch pool (UniquePtr so growth never moves a live buffer; a render-data points
        // into one, valid for the frame). Reused each extraction.
        Array<ParticleBillboardInstance>& AcquireScratch()
        {
            if (m_scratchUsed >= m_scratch.Size())
            {
                m_scratch.PushBack(
                    MakeUnique<Array<ParticleBillboardInstance>>(m_scene->Allocator()));
            }
            return *m_scratch[m_scratchUsed++];
        }

        // Maps a mesh-particle material's blend preset to a render category (as the render
        // subsystem's CategoryForMaterial does). Opaque and Masked keep their pass, a distortion
        // material draws in the distortion pass; everything else is Transparent.
        [[nodiscard]] static render::RenderCategory
        MeshCategoryFor(const materials::Material* m) noexcept
        {
            if (m == nullptr)
            {
                return render::RenderCategories::Opaque;
            }
            switch (m->pipeline.blendMode)
            {
            case materials::BlendMode::Opaque:
                return render::RenderCategories::Opaque;
            case materials::BlendMode::Masked:
                return render::RenderCategories::Masked;
            case materials::BlendMode::Distortion:
                return render::RenderCategories::Distortion;
            default:
                return render::RenderCategories::Transparent;
            }
        }

        // Mesh-mode: emit a MultiMeshRenderData drawn by the shared mesh renderer (the
        // instanced-mesh path), with a per-particle world transform and tint; a bumped version
        // re-uploads the (dynamic) set each frame. Particles reuse the InstancedMesh
        // persistent-buffer machinery, so no new renderer is needed.
        void ExtractMeshSystem(ParticleSystem& sys, ParticleEffectComponent& c,
                               scene::EntityHandle owner, i32 sysIndex,
                               render::ExtractedScene& snapshot)
        {
            // Each mesh system's mesh and per-submesh materials come resolved from attachedResource
            // (each system's bound references). attachedResource is that resource on
            // both the cooked runtime path (the live effectAsset product) and in the editor preview
            // (attached for render lookup without re-cloning the live simulation effect, so
            // previews render every mesh system while scalar edits stay live). Null on the bare
            // code path (an app-built effect, no resources).
            ParticleEffectResource* const res = c.attachedResource;

            // Mesh: the component's mesh wins (the per-placement override); the system's resolved
            // mesh is the fallback. meshScale follows whichever mesh is drawn.
            geometry::StaticMesh* const componentMesh = c.mesh.Get();
            const ParticleSystem* const effectSystem = (res != nullptr) ? res->Effect().GetSystem(sysIndex) : nullptr;
            geometry::StaticMesh* const effectMesh = (effectSystem != nullptr) ? effectSystem->mesh.Get() : nullptr;
            geometry::StaticMesh* const mesh = (componentMesh != nullptr) ? componentMesh : effectMesh;
            const f32 meshScale =
                ((componentMesh != nullptr) ? c.meshScale : sys.meshScale) * m_sizeScale;

            // Material: the component's material wins; the system's resolved per-submesh list is
            // the fallback. When the fallback is used, refresh the component's RefPtr cache for
            // this system so the snapshot can borrow a stable per-submesh array (slot 0 is the
            // whole mesh; with more than one slot, each submesh by SubMesh::materialIndex). The
            // component itself carries a single material.
            Array<RefPtr<materials::Material>>* matCache = nullptr;
            if (c.material.Get() == nullptr && effectSystem != nullptr && sysIndex >= 0)
            {
                if (static_cast<i32>(c.effectMaterialCache.Size()) <= sysIndex)
                {
                    c.effectMaterialCache.Resize(static_cast<usize>(sysIndex) + 1);
                }
                const Array<resource::Ref<materials::Material>>& proxies = effectSystem->materials;
                Array<RefPtr<materials::Material>>& cache =
                    c.effectMaterialCache[static_cast<usize>(sysIndex)];
                cache.Resize(proxies.Size());
                for (usize i = 0; i < proxies.Size(); ++i)
                {
                    cache[i] = RefPtr<materials::Material>(proxies[i].Get());
                }
                if (!cache.IsEmpty())
                {
                    matCache = &cache;
                }
            }
            materials::Material* const material =
                (c.material.Get() != nullptr)                          ? c.material.Get()
                : (matCache != nullptr && (*matCache)[0].Get() != nullptr) ? (*matCache)[0].Get()
                                                                         : nullptr;

            const i32 alive = sys.AliveCount();
            if (alive <= 0 || mesh == nullptr)
            {
                return;
            }

            Array<Float4x4>& xf = AcquireXformScratch();
            Array<Color>& tint = AcquireTintScratch();
            xf.Resize(static_cast<usize>(alive));
            tint.Resize(static_cast<usize>(alive));
            Float3 bmin{1e30f, 1e30f, 1e30f}, bmax{-1e30f, -1e30f, -1e30f};
            PackMeshTransforms(sys, meshScale, xf.Data(), tint.Data(), bmin, bmax);

            render::MultiMeshRenderData* rd = snapshot.Add<render::MultiMeshRenderData>();
            if (rd == nullptr)
            {
                return;
            }
            rd->multiMesh = true;
            rd->key = (static_cast<u64>(owner.index) << 16) |
                      static_cast<u64>(static_cast<u32>(sysIndex) & 0xFFFFu);
            rd->transforms = xf.Data();
            rd->tints = tint.Data();
            rd->instanceCount = static_cast<u32>(alive);
            rd->version = ++m_meshVersion; // dynamic: transforms change every frame, so re-upload
            rd->mesh = mesh;
            rd->material = material;
            // Per-submesh materials: when the effect carries more than one slot, hand the array to
            // the renderer so ResolveMultiMesh draws each submesh with
            // submeshMaterials[SubMesh::materialIndex] (falling back to `material` for null or out
            // of range). A single slot leaves this null, and `material` covers all.
            const bool perSubmesh = (matCache != nullptr) && (matCache->Size() > 1);
            rd->submeshMaterials = perSubmesh ? matCache->Data() : nullptr;
            rd->submeshMaterialCount = perSubmesh ? static_cast<u32>(matCache->Size()) : 0u;
            rd->rendererId = m_meshRendererId; // the mesh renderer, by its real registration id
            // Category from the material's blend mode, as for regular meshes: an opaque material
            // stays Opaque; a transparent or additive one routes to the Transparent pass
            // (ResolveMultiMesh still instances it; the set sorts as one item, fine for additive
            // and approximate for alpha).
            rd->category = MeshCategoryFor(material);
            const Float3 center = (bmin + bmax) * 0.5f;
            rd->worldCenter = center;
            rd->worldRadius = Length(bmax - center) + LargestSize(sys) * meshScale;
        }

        // Light-mode: add a point light per particle (capped and evenly strided across the set to
        // stay under the forward light budget), coloured by the particle, its intensity faded by
        // its alpha.
        void ExtractLights(ParticleSystem& sys, ParticleEffectComponent& c,
                           render::ExtractedScene& snapshot)
        {
            CPUStream<Float3>* pos = sys.Streams().Positions();
            if (pos == nullptr)
            {
                return;
            }
            CPUStream<Float4>* cols = sys.Streams().Colors();
            const i32 alive = sys.AliveCount();
            const i32 cap = Min(alive, kLightParticleCap);
            const i32 step = Max(1, alive / Max(cap, 1));
            i32 added = 0;
            for (i32 i = 0; added < cap && i < alive; i += step, ++added)
            {
                render::GpuLight g;
                g.positionWS = (sys.simulationSpace == ParticleSpace::Local)
                                   ? TransformPoint((*pos)[i], m_emitterWorld)
                                   : (*pos)[i];
                g.range = c.lightRange;
                const Float4 cv = (cols != nullptr) ? ParticleColorToLinear((*cols)[i])
                                                    : Float4{1.0f, 1.0f, 1.0f, 1.0f};
                g.color = Float3{cv.x, cv.y, cv.z};
                g.intensity = c.lightIntensity * cv.w; // fade with the particle's alpha
                g.directionWS = Float3{0.0f, -1.0f, 0.0f};
                g.type = 1.0f;         // point (LightType::Point)
                g.shadowIndex = -1.0f; // particles don't cast shadows
                snapshot.AddLight(g);
            }
        }

        // Resolve a system's billboard or trail texture: the cooked resource's per-system
        // Proxy<Texture> (which follows hot reloads) when this component is resource-driven, else
        // the code-set c.texture.
        [[nodiscard]] static rhi::TextureViewHandle SystemTextureView(const ParticleEffectComponent& c,
                                                                 i32 systemIndex)
        {
            if (ParticleEffectResource* res = c.effectAsset.Get())
            {
                const ParticleSystem* system = res->Effect().GetSystem(systemIndex);
                if (texture::Texture* t = (system != nullptr) ? system->texture.Get() : nullptr)
                {
                    return t->View();
                }
            }
            return c.texture;
        }

        // Trail-mode: build camera-facing ribbon geometry from each live particle's recorded point ring.
        // Each pair of consecutive points becomes a quad (2 triangles) whose side is perpendicular to both
        // the segment and the view direction, so the ribbon always faces the camera. Width tapers from
        // widthStart to widthEnd along the trail; alpha fades with each point's age. The vertices are
        // packed into a frame-lived scratch buffer and handed off as one ParticleTrailRenderData batch.
        void ExtractTrailSystem(ParticleSystem& sys, ParticleEffectComponent& c, i32 systemIndex,
                                render::ExtractedScene& snapshot)
        {
            const i32 mp = sys.TrailMaxPoints();
            const i32 alive = sys.AliveCount();
            if (mp < 2 || alive <= 0)
            {
                return;
            }
            const TrailSettings& t = sys.trail;
            const Span<const ParticleTrailState> states = sys.TrailStates();
            const Span<const TrailPoint> points = sys.TrailPoints();
            const f32 now = sys.TotalTime();
            const f32 invLife = 1.0f / Max(t.lifetime, 1e-3f);

            const bool localXform = sys.simulationSpace == ParticleSpace::Local;

            Array<TrailVertex>& verts = AcquireTrailScratch();
            verts.Clear();
            Float3 bmin{1e30f, 1e30f, 1e30f}, bmax{-1e30f, -1e30f, -1e30f};

            // `u` runs along the ribbon (TrailTextureMode) and `v` across it, so its edges take the
            // texture's top and bottom.
            const bool stretchTexture = t.textureMode == TrailTextureMode::Stretch;
            auto push = [&](const Float3& p, f32 u, f32 v, const Float4& col)
            {
                verts.PushBack(TrailVertex{p, Float2{u, v}, col});
                bmin = Float3{Min(bmin.x, p.x), Min(bmin.y, p.y), Min(bmin.z, p.z)};
                bmax = Float3{Max(bmax.x, p.x), Max(bmax.y, p.y), Max(bmax.z, p.z)};
            };

            for (i32 pi = 0; pi < alive; ++pi)
            {
                const ParticleTrailState& st = states[static_cast<usize>(pi)];
                const i32 n = Min(st.count, mp);
                if (n < 2)
                {
                    continue;
                }
                const TrailPoint* base = &points[static_cast<usize>(pi) * static_cast<usize>(mp)];
                for (i32 k = 0; k + 1 < n; ++k)
                {
                    // Ring order is newest -> oldest: index 0 sits at head, walking backwards.
                    const TrailPoint& p0 = base[((st.head - k) % mp + mp) % mp];
                    const TrailPoint& p1 = base[((st.head - (k + 1)) % mp + mp) % mp];
                    const Float3 pos0 =
                        localXform ? TransformPoint(p0.position, m_emitterWorld) : p0.position;
                    const Float3 pos1 =
                        localXform ? TransformPoint(p1.position, m_emitterWorld) : p1.position;
                    const Float3 seg = pos0 - pos1;
                    if (LengthSquared(seg) < 1e-8f)
                    {
                        continue;
                    }
                    const Float3 mid = (pos0 + pos1) * 0.5f;
                    const Float3 view = Normalized(mid - m_cameraPos);
                    Float3 side = Cross(Normalized(seg), view);
                    if (LengthSquared(side) < 1e-8f)
                    {
                        continue;
                    }
                    side = Normalized(side);

                    const f32 f0 =
                        static_cast<f32>(k) / static_cast<f32>(n - 1); // 0 at newest, 1 at oldest
                    const f32 f1 = static_cast<f32>(k + 1) / static_cast<f32>(n - 1);
                    const f32 w0 = Lerp(t.widthStart, t.widthEnd, f0) * 0.5f * m_sizeScale;
                    const f32 w1 = Lerp(t.widthStart, t.widthEnd, f1) * 0.5f * m_sizeScale;
                    const f32 a0 = Clamp(1.0f - (now - p0.recordTime) * invLife, 0.0f, 1.0f);
                    const f32 a1 = Clamp(1.0f - (now - p1.recordTime) * invLife, 0.0f, 1.0f);
                    const Float4 l0c = ParticleColorToLinear(p0.color);
                    const Float4 l1c = ParticleColorToLinear(p1.color);
                    const Float4 c0{l0c.x, l0c.y, l0c.z, l0c.w * a0};
                    const Float4 c1{l1c.x, l1c.y, l1c.z, l1c.w * a1};

                    const Float3 l0 = pos0 + side * w0, r0 = pos0 - side * w0;
                    const Float3 l1 = pos1 + side * w1, r1 = pos1 - side * w1;
                    // Along it: the centre column, or newest to oldest over the texture's width.
                    const f32 u0 = stretchTexture ? f0 : 0.5f;
                    const f32 u1 = stretchTexture ? f1 : 0.5f;
                    push(l0, u0, 0.0f, c0);
                    push(r0, u0, 1.0f, c0);
                    push(l1, u1, 0.0f, c1); // tri 1
                    push(r0, u0, 1.0f, c0);
                    push(r1, u1, 1.0f, c1);
                    push(l1, u1, 0.0f, c1); // tri 2
                }
            }

            if (verts.IsEmpty())
            {
                return;
            }
            ParticleTrailRenderData* rd = snapshot.Add<ParticleTrailRenderData>();
            if (rd == nullptr)
            {
                return;
            }
            rd->category = CategoryOf(sys, c.postTonemap);
            rd->rendererId =
                m_billboardRendererId; // trails ride the same particle rendererId (told apart by particleKind)
            rd->vertices = verts.Data();
            rd->vertexCount = static_cast<u32>(verts.Size());
            rd->texture = SystemTextureView(c, systemIndex);
            rd->blend = sys.blendMode;
            rd->distortion = DistortionOf(sys);
            const Float3 center = (bmin + bmax) * 0.5f;
            rd->worldCenter = center;
            rd->worldRadius = Length(bmax - center) + t.widthStart * m_sizeScale;
        }

        void PackMeshTransforms(ParticleSystem& sys, f32 meshScale, Float4x4* xf, Color* tint,
                                Float3& bmin, Float3& bmax)
        {
            ParticleStreamContainer& st = sys.Streams();
            CPUStream<Float3>* pos = st.Positions();
            CPUStream<Float2>* sizes = st.Sizes();
            CPUStream<Float4>* cols = st.Colors();
            CPUStream<Float3>* axes = st.Axes();
            CPUStream<f32>* rots = st.Rotations();
            const bool localXform = sys.simulationSpace == ParticleSpace::Local;
            const i32 alive = sys.AliveCount();
            for (i32 i = 0; i < alive; ++i)
            {
                const Float3 p = (pos != nullptr) ? (*pos)[i] : Float3::Zero;
                // Its height from the size's y and its width and depth from x, so a size authored
                // with separate axes squashes or stretches the mesh as it does a billboard.
                const Float2 sz = ((sizes != nullptr) ? (*sizes)[i] : Float2{0.1f, 0.1f}) * meshScale;
                Transform t;
                t.position = p;
                t.scale = Float3{sz.x, sz.y, sz.x};
                if (rots != nullptr)
                {
                    const Float3 axis = (axes != nullptr) ? (*axes)[i] : Float3::UnitY;
                    t.rotation = Quaternion::FromAxisAngle(
                        (LengthSquared(axis) > 1e-6f) ? Normalized(axis) : Float3::UnitY,
                        (*rots)[i]);
                }
                xf[i] = localXform ? (t.ToMatrix() * m_emitterWorld)
                                   : t.ToMatrix(); // local particle -> world via emitter
                const Float3 wp = localXform ? TransformPoint(p, m_emitterWorld) : p;
                const Float4 cv = (cols != nullptr) ? ParticleColorToLinear((*cols)[i])
                                                    : Float4{1.0f, 1.0f, 1.0f, 1.0f};
                tint[i] = Color{cv.x, cv.y, cv.z, cv.w};
                bmin = Float3{Min(bmin.x, wp.x), Min(bmin.y, wp.y), Min(bmin.z, wp.z)};
                bmax = Float3{Max(bmax.x, wp.x), Max(bmax.y, wp.y), Max(bmax.z, wp.z)};
            }
        }

        Array<Float4x4>& AcquireXformScratch()
        {
            if (m_xformUsed >= m_xformScratch.Size())
            {
                m_xformScratch.PushBack(MakeUnique<Array<Float4x4>>(m_scene->Allocator()));
            }
            return *m_xformScratch[m_xformUsed++];
        }
        Array<Color>& AcquireTintScratch()
        {
            if (m_tintUsed >= m_tintScratch.Size())
            {
                m_tintScratch.PushBack(MakeUnique<Array<Color>>(m_scene->Allocator()));
            }
            return *m_tintScratch[m_tintUsed++];
        }
        Array<TrailVertex>& AcquireTrailScratch()
        {
            if (m_trailUsed >= m_trailScratch.Size())
            {
                m_trailScratch.PushBack(MakeUnique<Array<TrailVertex>>(m_scene->Allocator()));
            }
            return *m_trailScratch[m_trailUsed++];
        }

        // Max point lights one Light system contributes per frame. Kept well above a Light system's
        // typical alive count so the selection stride stays 1 (every particle gets a light): a
        // smaller cap strides across the set and, because swap-remove reshuffles indices each
        // frame, makes lights pop in and out. Still far under the clustered-forward budget (256 per
        // view).
        static constexpr i32 kLightParticleCap = 200;

        scene::Scene* m_scene = nullptr;
        Array<Pooled> m_pooledPlaying;                            // PlayAt's entities still playing
        HashMap<Guid, Array<scene::EntityHandle>> m_pooledIdle; // per effect, those played out, inactive
        Float3 m_cameraPos{0.0f, 0.0f, 0.0f};
        Float4x4 m_emitterWorld =
            Float4x4::Identity(); // current component's emitter transform (Local space)
        f32 m_sizeScale = 1.0f;   // current component's sizeScale: every size its extract packs
        Array<i32> m_sortOrder;   // back-to-front particle order (alpha systems)
        Array<f32> m_sortDist;    // squared camera distance per particle (sort key)
        Array<i32> m_sortMerge;   // the sort's merge buffer, kept so a frame's sort does not allocate
        u16 m_billboardRendererId = 0;
        u16 m_meshRendererId = 0; // set by the subsystem from the render subsystem
        Array<UniquePtr<Array<ParticleBillboardInstance>>> m_scratch;
        usize m_scratchUsed = 0;
        Array<UniquePtr<Array<Float4x4>>> m_xformScratch; // mesh-particle world transforms
        Array<UniquePtr<Array<Color>>> m_tintScratch;     // mesh-particle per-instance tints
        usize m_xformUsed = 0;
        usize m_tintUsed = 0;
        Array<UniquePtr<Array<TrailVertex>>>
            m_trailScratch; // trail ribbon vertices (per Trail-mode system)
        usize m_trailUsed = 0;
        u32 m_meshVersion = 0; // bumped per mesh batch so the instanced-mesh path re-uploads
    };

    // A scene-bound particles handle (scene.particles): runtime world operations on
    // particle effects that need the component's manager-owned runtime ParticleEffectInstance,
    // which the component data cannot reach: play, stop, restart and pause emission, query, and
    // swap the effect by resource id. Keyed by entity, like ScenePhysics, SceneRender, SceneAudio
    // and SceneAnimation (the component is auto-reflected data: visible/meshScale/light*; the scene
    // handle does world operations). The manager builds the instance lazily when the effect
    // resolves; play, stop and restart are remembered on the component, so one made before then
    // (from onStart) applies when it attaches.
    struct SceneParticlesFacade
    {
        scene::WeakSceneRef scene; // read through the scene's life: null once it is gone

        // Begin or resume emission on the entity's effect. Before the effect attaches, it
        // attaches playing.
        void play(foundation::script::Entity entity) const
        {
            if (ParticleEffectComponentManager* manager = Manager())
            {
                manager->Play(entity.Handle());
            }
        }
        // Stop emitting (live particles finish out). Before the effect attaches, it attaches
        // stopped.
        void stop(foundation::script::Entity entity) const
        {
            if (ParticleEffectComponentManager* manager = Manager())
            {
                manager->Stop(entity.Handle());
            }
        }
        // Reset to empty and begin emitting fresh (a one-shot re-trigger).
        void restart(foundation::script::Entity entity) const
        {
            if (ParticleEffectComponentManager* manager = Manager())
            {
                manager->Restart(entity.Handle());
            }
        }
        // Pause or resume the whole simulation for this effect (freezes live particles too).
        void pause(foundation::script::Entity entity, bool paused) const
        {
            if (ParticleEffectInstance* i = Instance(entity))
            {
                i->isActive = !paused;
            }
        }
        // True while the effect is still emitting or has live particles.
        [[nodiscard]] bool isPlaying(foundation::script::Entity entity) const
        {
            ParticleEffectInstance* i = Instance(entity);
            return i != nullptr && !i->IsFinished();
        }
        // Swap the entity's effect to resource `id`, binding it through the run's resource manager;
        // the manager re-attaches (re-clones) the new effect next tick.
        void setEffect(foundation::script::Entity entity, Guid id) const
        {
            if (ParticleEffectComponent* c = Component(entity))
            {
                c->effectAsset.SetId(id);
                if (auto* resources = foundation::script::CurrentRunResources())
                {
                    c->effectAsset.Bind(*resources);
                }
            }
        }

        // Plays the effect `effect` once at `position` on an entity the scene's particles keep in a
        // pool and use again once it has played out: move it while it plays, never keep it. An
        // invalid entity when there is no effect to play.
        [[nodiscard]] foundation::script::Entity playAt(Guid effect, Float3 position) const
        {
            return playAt(effect, position, Quaternion::Identity);
        }
        [[nodiscard]] foundation::script::Entity playAt(Guid effect, Float3 position, Quaternion rotation) const
        {
            auto* manager = scene != nullptr ? scene->GetSystem<ParticleEffectComponentManager>() : nullptr;
            auto* resources = foundation::script::CurrentRunResources();
            if (manager == nullptr || resources == nullptr)
            {
                return foundation::script::Entity{};
            }
            return foundation::script::WrapEntity(scene.Get(), manager->PlayAt(*resources, effect, position, rotation));
        }
        // The same for the effect at content path `path` ("Effects/Spark"), as the project names it;
        // a path that names no effect is warned of once.
        [[nodiscard]] foundation::script::Entity playAtPath(String path, Float3 position) const
        {
            auto* manager = scene != nullptr ? scene->GetSystem<ParticleEffectComponentManager>() : nullptr;
            auto* resources = foundation::script::CurrentRunResources();
            if (manager == nullptr || resources == nullptr)
            {
                return foundation::script::Entity{};
            }
            return foundation::script::WrapEntity(scene.Get(), manager->PlayAt(*resources, path.AsView(), position));
        }

        // The scene's own, read by scripts as a property of the scene (ExtendScene).
        [[nodiscard]] static SceneParticlesFacade ForScene(const foundation::script::Scene& sceneHandle)
        {
            return SceneParticlesFacade{sceneHandle.scene};
        }

    private:
        [[nodiscard]] ParticleEffectComponentManager* Manager() const
        {
            return scene != nullptr ? scene->GetSystem<ParticleEffectComponentManager>() : nullptr;
        }
        [[nodiscard]] ParticleEffectComponent* Component(foundation::script::Entity entity) const
        {
            ParticleEffectComponentManager* manager = Manager();
            return (manager != nullptr) ? manager->Edit(entity.Handle()) : nullptr;
        }
        [[nodiscard]] ParticleEffectInstance* Instance(foundation::script::Entity entity) const
        {
            ParticleEffectComponent* c = Component(entity);
            return (c != nullptr) ? c->instance.Get() : nullptr;
        }
    };

} // exported namespace

// Reflection (tooling). The REFLECT_VALUE body and RegisterParticleComponentReflection() live in
// ParticleSubsystemImpl.cpp, kept out of this interface for GCC's module handling.
export namespace particles
{
    void RegisterParticleComponentReflection();

    // Surfaces the particle component to script: ParticleEffectComponent.of(entity) for the data
    // (visible/meshScale/light*), and scene.particles for the world operations
    // (play/stop/restart/pause/isPlaying/setEffect). Registers, seeds and names them. Called by the
    // composition root (like RegisterRenderScriptFacade).
    void RegisterParticleScriptFacade();
    // Takes back what RegisterParticleScriptFacade gave the script surface: the plugin unloading.
    void RemoveParticleScriptFacade();
}
