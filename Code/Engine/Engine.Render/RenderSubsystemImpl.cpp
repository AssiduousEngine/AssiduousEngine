// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

/// Engine::Render - the `:subsystem` partition.
///
/// RenderSubsystem: the application-level driver that connects scenes to the scene-agnostic
/// renderer. It owns the GPU systems (the DXC compiler, ShaderSystem, PipelineStateCache, the
/// MeshRenderer and RendererRegistry, and the per-frame RenderFrame driver). As an
/// ISceneObserver it reacts to scene teardown; assembly happens through the scene composition.
///
/// It implements ISceneRenderer (Begin, RenderScene per scene, End): the app's render callback brackets
/// the frame with BeginRendering/EndRendering and calls RenderScene per active scene. Each
/// RenderScene extracts the scene into an ExtractedScene snapshot and collects a RenderView;
/// EndRendering composes all views. (The built-in forward shader binds no material set on its
/// own; material binding is handled separately.)

module;
#include "Core/Prelude.h"
#include "Core/Log/Log.h"
#include "Profiler/Profiler.h"

module engine.render;
import engine.domain;
import foundation.geometry.resource;
import foundation.model.resource;
import foundation.materials.resource;
import foundation.texture.resource;
import foundation.image.resource;
import foundation.shaders.resource;
import foundation.sprites.resource;

import foundation.core;
import foundation.rhi;
import foundation.profiler;
import foundation.rendergraph;       // GpuPassTimer
import foundation.runtime;         // Subsystem, Context
import foundation.scene; // Scene
import engine.scene; // SceneSubsystem (to register as scene-aware)
import foundation.shaders.system;  // ShaderSystem (borrowed from the host)
import foundation.materials;       // MaterialSystem
import foundation.materials.pipelinecache;   // PipelineStateCache
import foundation.render;          // MeshRenderer, RendererRegistry, RenderFrame, ExtractedScene
import :components;
import :extract;
import :scene_renderer;

using namespace foundation::core;
using namespace foundation::render;
namespace materials = foundation::materials;
namespace rhi = foundation::rhi;

namespace engine::render
{
    // Foundation alias (sibling engine::scene would otherwise shadow foundation::scene).
    namespace scene = foundation::scene;

    u16 RenderSubsystem::RegisterRenderer(Renderer& renderer)
    {
        m_registry.Register(&renderer);
        return renderer.RendererId();
    }

    void RenderSubsystem::UnregisterRenderer(Renderer& renderer)
    {
        m_registry.Unregister(&renderer);
    }

    void RenderSubsystem::RegisterProvider(scene::Scene& scene, IRenderDataProvider& provider)
    {
        m_providers.PushBack(SceneProvider{&scene, &provider});
    }

    void RenderSubsystem::UnregisterProvider(IRenderDataProvider& provider)
    {
        usize w = 0;
        for (usize r = 0; r < m_providers.Size(); ++r)
        {
            if (m_providers[r].provider != &provider)
            {
                m_providers[w++] = m_providers[r];
            }
        }
        m_providers.Resize(w);
    }

    void RenderSubsystem::Update(f32 deltaTime)
    {
        if (m_frame.Get() != nullptr)
        {
            m_frame->SetDeltaSeconds(deltaTime);
        }
    }

    i32 RenderSubsystem::UpdateOrder() const noexcept
    {
        return 1000;
    } // late (renders, doesn't tick)

    void AddRenderSceneManagers(scene::Scene& scene)
    {
        scene.AddSystem<MeshComponentManager>();
        scene.AddSystem<InstancedMeshComponentManager>();
        scene.AddSystem<InstanceMemberComponentManager>();
        scene.AddSystem<SpriteComponentManager>();
        scene.AddSystem<SpriteAnimatorComponentManager>();
        scene.AddSystem<DecalComponentManager>();
        scene.AddSystem<CameraComponentManager>();
        scene.AddSystem<LightComponentManager>();
        scene.AddSystem<ReflectionProbeComponentManager>();
        scene.AddSystem<EnvironmentSystem>();
        scene.AddSystem<PostProcessSystem>();
    }

    void RenderSubsystem::OnDestroying(scene::Scene& scene)
    {
        usize w = 0;
        for (usize r = 0; r < m_providers.Size(); ++r)
        {
            if (m_providers[r].scene != &scene)
            {
                m_providers[w++] = m_providers[r];
            }
        }
        m_providers.Resize(w);
        // Evict the scene's debug-draw list: the map is keyed on the raw Scene*, and script can
        // mint entries freely (scene.debugDraw), so without this every level reload leaks one
        // entry, and a recycled Scene* address would silently adopt the dead scene's list.
        m_debugScenes.Remove(&scene);
        m_drawnCameras.Remove(&scene);
        // Its retained meshes: the feeder lets go of the scene's lists while the scene is still here.
        if (UniquePtr<RetainedMeshes>* retained = m_meshScenes.Find(&scene))
        {
            if (m_meshRenderer.Get() != nullptr)
            {
                m_meshRenderer->ForgetMeshScene(*(*retained)->meshes);
            }
            (void)m_meshScenes.Remove(&scene);
        }
    }

    void RenderSubsystem::SetMeshScenes(bool on)
    {
        if (!on && m_meshScenesOn)
        {
            ForgetMeshScenes(); // the scenes' meshes stop being kept; extraction draws them
        }
        m_meshScenesOn = on;
    }

    void RenderSubsystem::ForgetMeshScenes()
    {
        for (auto& entry : m_meshScenes)
        {
            if (m_meshRenderer.Get() != nullptr)
            {
                m_meshRenderer->ForgetMeshScene(*entry.value->meshes);
            }
        }
        m_meshScenes.Clear();
    }

    const MeshScene* RenderSubsystem::MeshSceneOf(const scene::Scene& scene) const
    {
        const UniquePtr<RetainedMeshes>* found = m_meshScenes.Find(const_cast<scene::Scene*>(&scene));
        return found != nullptr ? (*found)->meshes.Get() : nullptr;
    }

    MeshScene* RenderSubsystem::SyncMeshScene(scene::Scene& scene)
    {
        PROFILE_SCOPE("Render.MeshSceneSync");
        const foundation::resource::ResourceManager* resources = m_meshSceneResources ? m_meshSceneResources() : nullptr;
        UniquePtr<RetainedMeshes>* found = m_meshScenes.Find(&scene);
        if (found == nullptr)
        {
            UniquePtr<RetainedMeshes> made = MakeUnique<RetainedMeshes>(m_allocator);
            made->meshes = MakeUnique<MeshScene>(m_allocator, m_allocator);
            made->feeder = MakeUnique<MeshSceneFeeder>(m_allocator, m_allocator, scene, *made->meshes, resources);
            made->resources = resources;
            found = &m_meshScenes.InsertOrAssign(&scene, Move(made));
        }
        RetainedMeshes& retained = **found;
        if (retained.resources != resources)
        {
            retained.feeder->SetResources(resources);
            retained.resources = resources;
        }
        {
            PROFILE_SCOPE("MeshScene.BeginFrame");
            retained.meshes->BeginFrame(); // last frame's changes went up with last frame
        }
        retained.feeder->Sync();
#if BUILD_DEBUG
        if (++retained.syncs % kMeshSceneCheckInterval == 0)
        {
            CheckMeshScene(scene, retained);
        }
#endif
        return retained.meshes.Get();
    }

    void RenderSubsystem::CheckMeshScene(scene::Scene& scene, RetainedMeshes& retained)
    {
        // A change the feeder missed is a stale mesh: extract the scene as the item path would and
        // compare. Said once per scene, the first difference named.
        PROFILE_SCOPE("Render.MeshSceneCheck");
        ExtractedScene extracted{m_allocator};
        ExtractSceneInto(scene, extracted);
        String first;
        const u32 differing = retained.feeder->Compare(extracted, &first);
        if (differing > 0 && !retained.warned)
        {
            LOG_WARNING(u8"Render", u8"mesh scene of '{}' differs from extraction: {} meshes; {}", scene.Name(),
                        differing, first);
            retained.warned = true;
        }
    }

    void RenderSubsystem::SetSkyEquirect(u32 w, u32 h, Span<const f32> rgba)
    {
        if (m_iblSystem.Get() != nullptr)
        {
            m_iblSystem->SetEquirect(w, h, rgba);
        }
    }

    void RenderSubsystem::SetSkyCubemap(u32 faceSize, Span<const u8> sixFaces)
    {
        if (m_iblSystem.Get() != nullptr)
        {
            m_iblSystem->SetCubemap(faceSize, sixFaces);
        }
    }

    void RenderSubsystem::SetExposure(f32 exposure) noexcept
    {
        m_exposure = exposure;
        m_globalPostActive = true;
    }

    void RenderSubsystem::SetBloomEnabled(bool on) noexcept
    {
        m_bloomEnabled = on;
        m_globalPostActive = true;
    }

    void RenderSubsystem::SetBloomIntensity(f32 v) noexcept
    {
        m_bloomIntensity = v;
        m_globalPostActive = true;
    }

    void RenderSubsystem::SetBloomThreshold(f32 v) noexcept
    {
        m_bloomThreshold = v;
        m_globalPostActive = true;
    }

    void RenderSubsystem::SetAoMode(AoMode m) noexcept
    {
        m_aoMode = m;
        m_globalPostActive = true;
    }

    void RenderSubsystem::SetAoStrength(f32 v) noexcept
    {
        m_aoStrength = v;
        m_globalPostActive = true;
    }

    void RenderSubsystem::SetAoRadius(f32 v) noexcept
    {
        m_aoRadius = v;
        m_globalPostActive = true;
    }

    void RenderSubsystem::SetAoIntensity(f32 v) noexcept
    {
        m_aoIntensity = v;
        m_globalPostActive = true;
    }

    void RenderSubsystem::SetAoDebug(i32 mode) noexcept
    {
        m_aoDebug = mode;
    } // 0 off, 1 AO, 2/3/4 N.xyz, 5 viewZ, 6 depth

    void RenderSubsystem::SetSsrEnabled(bool on) noexcept
    {
        m_ssrEnabled = on;
        m_globalPostActive = true;
    }
    void RenderSubsystem::SetQuality(const RenderQualitySettings& quality)
    {
        m_quality = quality;
        if (m_shadowSystem.Get() != nullptr)
        {
            // The cascades' and the atlas tiles' resolution: High is the sizes they had before the
            // levels; Off draws none, so it holds Low's small textures. Then the environment: the sky's
            // prefiltered lighting every scene's IBL context bakes at, and the reflection probes.
            const ShadowResolution sizes = ShadowResolutionFor(quality.shadows);
            m_shadowSystem->SetResolutions(sizes.cascade, sizes.atlasTile);
        }
        if (m_iblSystem.Get() != nullptr)
        {
            m_iblSystem->SetPrefilterResolution(EnvironmentResolutionFor(quality.environmentResolution));
        }
        if (m_probeSystem.Get() != nullptr)
        {
            m_probeSystem->SetResolution(ProbeResolutionFor(quality.environmentResolution));
        }
    }

    void RenderSubsystem::SetViewportQuality(const void* viewportKey, const RenderQualitySettings& quality)
    {
        m_viewportQuality.InsertOrAssign(viewportKey, quality);
    }

    void RenderSubsystem::ClearViewportQuality(const void* viewportKey)
    {
        (void)m_viewportQuality.Remove(viewportKey);
    }

    const RenderQualitySettings& RenderSubsystem::QualityFor(const void* viewportKey) const noexcept
    {
        const RenderQualitySettings* own = m_viewportQuality.Find(viewportKey);
        return own != nullptr ? *own : m_quality;
    }

    ViewPostConfig RenderSubsystem::ViewPost(scene::Scene& scene, const void* viewportKey) const
    {
        ViewPostConfig post;
        if (m_globalPostActive)
        {
            post.exposure = m_exposure;
            post.agxTonemap = true; // the global override API has no operator toggle
            post.bloomEnabled = m_bloomEnabled;
            post.bloomThreshold = m_bloomThreshold;
            post.bloomKnee = m_bloomKnee;
            post.bloomIntensity = m_bloomIntensity;
            post.aoMode = static_cast<u32>(m_aoMode);
            post.aoStrength = m_aoStrength;
            post.aoRadius = m_aoRadius;
            post.aoIntensity = m_aoIntensity;
            post.taaEnabled = m_taaEnabled;
            post.taaBlend = m_taaBlend;
            post.taaGamma = m_taaGamma;
            post.fxaaEnabled = m_fxaaEnabled;
            post.fxaaSubpixel = m_fxaaSubpixel;
            post.ssrEnabled = m_ssrEnabled;
            post.ssrIntensity = m_ssrParams.intensity;
        }
        else if (const PostProcessSystem* pp = scene.GetSystem<PostProcessSystem>())
        {
            post = ResolveScenePost(pp->Effective()); // the scene's, or its profile's
        }
        // A fade (a sequence's) is the scene's at run time, over either.
        if (const PostProcessSystem* pp = scene.GetSystem<PostProcessSystem>())
        {
            const ScreenFade fade = pp->Fade();
            post.fade = Float4{fade.color.r, fade.color.g, fade.color.b, Clamp(fade.amount, 0.0f, 1.0f)};
        }
        // The view's quality level over either: its MSAA count, its tiers over the effects and its
        // antialiasing, unless a debug panel set its own.
        ApplyQuality(post, QualityFor(viewportKey), !m_globalPostActive);
        return post;
    }

    bool RenderSubsystem::SupportsMsaaSamples(u32 count) const noexcept
    {
        if (count <= 1)
        {
            return true; // 1x (off) is always available
        }
        // MSAA needs the resolve pass; without it (or a device) only 1x is usable. Otherwise defer to
        // the device's exact-count support and the queried ceiling.
        if (m_msaaResolvePass.Get() == nullptr || m_device == nullptr)
        {
            return false;
        }
        return count <= m_maxMsaaSamples && m_device->SupportsSampleCount(count);
    }

    void RenderSubsystem::ViewCullStats(u32& culled, u32& total) const noexcept
    {
        if (m_frame.Get() != nullptr)
        {
            m_frame->CullStats(culled, total);
        }
        else
        {
            culled = 0;
            total = 0;
        }
    }

    void RenderSubsystem::SetFxaaEnabled(bool on) noexcept
    {
        m_fxaaEnabled = on;
        m_globalPostActive = true;
    }

    void RenderSubsystem::SetFxaaSubpixel(f32 v) noexcept
    {
        m_fxaaSubpixel = v;
        m_globalPostActive = true;
    }

    debug::DebugDraw& RenderSubsystem::DebugScene(scene::Scene& s)
    {
        if (debug::DebugDraw* p = m_debugScenes.Find(&s))
        {
            return *p;
        }
        return m_debugScenes.InsertOrAssign(&s, debug::DebugDraw{});
    }

    debug::DebugDraw& RenderSubsystem::DebugView(const void* viewportKey)
    {
        if (debug::DebugDraw* p = m_debugViews.Find(viewportKey))
        {
            return *p;
        }
        return m_debugViews.InsertOrAssign(viewportKey, debug::DebugDraw{});
    }

    void RenderSubsystem::SetTaaEnabled(bool on) noexcept
    {
        m_taaEnabled = on;
        m_globalPostActive = true;
    }

    void RenderSubsystem::SetTaaBlend(f32 v) noexcept
    {
        m_taaBlend = v;
        m_globalPostActive = true;
    }

    void RenderSubsystem::SetTaaGamma(f32 v) noexcept
    {
        m_taaGamma = v;
        m_globalPostActive = true;
    }

    void RenderSubsystem::BeginRendering(rhi::CommandEncoder& encoder, u32 frameIndex)
    {
        PROFILE_SCOPE("Render.Begin");
        if (m_frame.Get() == nullptr)
        {
            return;
        }
        // Dev hot reload (throttled inside the provider): passes destroy and rebuild their
        // version-stamped pipelines; the device keeps the old ones while frames in flight use them.
        if (m_shaders != nullptr)
        {
            (void)m_shaders->PumpReloads();
        }
        m_sceneCount = 0;
        m_snapshotOwners.Resize(m_scenes.Size()); // per-frame scene tags for snapshot sharing
        m_targetScenes.Clear();
        ++m_frameNumber;
        // Provision per-worker extraction arenas for this frame (one per job-system slot, or a
        // single slot when the job system is absent: the serial fallback).
        const u32 slotCount = HasGlobalJobSystem() ? GlobalJobs().SlotCount() : 1u;
        m_renderCtx.BeginFrame(slotCount);
        m_frame->SetExposure(m_exposure);
        m_frame->SetTime(m_timeSeconds); // the wind sway clock (prev is last frame's)
        m_frame->SetBloom(m_bloomEnabled ? m_bloomIntensity : 0.0f, m_bloomThreshold, m_bloomKnee);
        m_frame->SetTaa(m_taaEnabled, m_taaBlend, m_taaGamma, m_taaMotionScale);
        // Debug harness: ENV_AO_DEBUG forces the AO debug channel to screen (0 off, 1 AO,
        // 2/3/4 N.xyz, 5 viewZ, 6 depth) so SSAO reconstruction can be compared across backends.
        {
            static bool s_aoDbgRead = false;
            static i32 s_aoDbg = 0;
            if (!s_aoDbgRead)
            {
                s_aoDbgRead = true;
                if (auto v = GetEnvironmentVariable(u8"ENV_AO_DEBUG");
                    v.HasValue() && !v.Value().IsEmpty())
                {
                    const char8_t c = v.Value()[0];
                    if (c >= u8'0' && c <= u8'9')
                    {
                        s_aoDbg = static_cast<i32>(c - u8'0');
                    }
                }
            }
            if (s_aoDbg != 0)
            {
                m_aoDebug = s_aoDbg;
            }
        }
        m_frame->SetAo(m_aoMode, m_aoStrength, m_aoRadius, m_aoIntensity, m_aoDebug);
        m_frame->SetFxaa(m_fxaaEnabled, m_fxaaSubpixel);
        m_frame->SetInstanceSharing(m_instanceSharing);
        m_frame->SetViewCulling(m_viewCulling);
        m_frame->SetDebug(m_debugPass.Get(), &m_debugGlobal, &m_debugScreen);
        m_frame->SetSceneOverlays(&m_sceneOverlays.Items());
        m_frame->SetDecal(m_decalPass.Get());
        m_frame->SetDistortion(m_distortionPass.Get());
        m_frame->SetSsr(m_ssrPass.Get());
        m_frame->SetSsgi(m_ssgiPass.Get());
        m_frame->SetSsrParams(m_ssrEnabled, m_ssrParams);
        m_frame->SetMsaaResolve(m_msaaResolvePass.Get());
        m_frame->SetPick(&EnsurePickSystem());
        m_frame->SetProbes(m_probeSystem.Get());
        if (m_probeSystem.Get() != nullptr)
        {
            m_probeSystem->BeginFrame();
        } // records re-accumulate per scene
        m_frame->Begin(encoder, frameIndex);
    }

    void RenderSubsystem::RenderScene(scene::Scene& scene, rhi::TextureViewHandle target,
                                      rhi::TextureFormat targetFormat, u32 width, u32 height,
                                      ViewportRect viewport, const CameraOverride* cameraOverride,
                                      const TargetState& targetState,
                                      const ViewPostOverride* postOverride, const void* viewportKey,
                                      const ViewDebugView* debugView, const SceneSize& sceneSize)
    {
        if (m_frame.Get() == nullptr || !target.IsValid())
        {
            return;
        }

        // One extraction per scene per frame: a scene rendered through several views
        // (split-screen) shares one snapshot, so the per-scene shadow, probe and IBL work
        // grouped on the snapshot downstream runs once, not per view. (Scenes must not
        // mutate between RenderScene calls of one frame: the Begin/End bracket contract.)
        ExtractedScene* snapshot = nullptr;
        for (usize i = 0; i < m_sceneCount; ++i)
        {
            if (m_snapshotOwners[i] == &scene)
            {
                snapshot = m_scenes[i].Get();
                break;
            }
        }
        const bool firstSight = (snapshot == nullptr);

        // The view's camera, resolved before extraction: the first view's position rides on the
        // snapshot for producers that thin by distance (vegetation's fade prefix).
        ViewCamera camera;
        scene::EntityHandle cameraEntity = scene::EntityHandle::Invalid(); // none: the host's own
        CameraOverride fallback;                 // the default backdrop (no primary camera)
        Color clearColor = fallback.clearColor; // linear: cameras' authored colours are decoded
        if (cameraOverride != nullptr)
        {
            camera = cameraOverride->camera;
            clearColor = cameraOverride->clearColor;
        }
        else
        {
            // The clear comes from the camera; the projection takes the shape of what the scene
            // draws at: its own size, else the viewport, else the whole target.
            f32 aspectWidth = static_cast<f32>(width);
            f32 aspectHeight = static_cast<f32>(height);
            if (sceneSize.IsSet())
            {
                aspectWidth = static_cast<f32>(sceneSize.width);
                aspectHeight = static_cast<f32>(sceneSize.height);
            }
            else if (viewport.width > 0 && viewport.height > 0)
            {
                aspectWidth = static_cast<f32>(viewport.width);
                aspectHeight = static_cast<f32>(viewport.height);
            }
            if (ExtractPrimaryCamera(scene, camera, &clearColor,
                                     aspectHeight > 0.0f ? aspectWidth / aspectHeight : 0.0f,
                                     &cameraEntity))
            {
                m_drawnCameras.InsertOrAssign(&scene, camera); // a script's view ray goes through it
            }
        }

        if (firstSight)
        {
            snapshot = AcquireScene();
            if (m_snapshotOwners.Size() < m_sceneCount)
            {
                m_snapshotOwners.Resize(m_sceneCount);
            }
            m_snapshotOwners[m_sceneCount - 1] = &scene;
        }
        if (firstSight)
        {
            PROFILE_SCOPE("Render.Extract");
            if (m_meshScenesOn)
            {
                // The scene's plain meshes are its mesh scene's, brought up to date from what changed;
                // only the parts it does not draw (blended slots) are extracted as items.
                snapshot->Reset();
                (void)SyncMeshScene(scene);
                if (UniquePtr<RetainedMeshes>* retained = m_meshScenes.Find(&scene))
                {
                    ExtractMeshItemsInto(scene, (*retained)->feeder->ItemMeshes(), *snapshot);
                }
            }
            else
            {
                ExtractSceneInto(scene, *snapshot,
                                 m_renderCtx); // parallel when the job system is up (resets snapshot)
            }
            snapshot->SetViewOrigin(camera.position); // after the reset, before the providers
            snapshot->SetSceneSerial(scene.Serial()); // a new scene restarts the view's history
            ExtractInstancedMeshesInto(
                scene, *snapshot); // instanced sets (MultiMesh): one item each, O(1) per frame
            if (m_spriteRenderer.Get() != nullptr)
            { // billboards (into the same snapshot, after meshes)
                ExtractSpritesInto(scene, *snapshot, m_spriteRenderer->RendererId());
            }
            ExtractDecalsInto(scene,
                              *snapshot); // screen-space decals (DecalPass, not the Renderer path)
            ExtractLightsInto(scene, *snapshot); // lights are shading inputs, not draws
            ExtractReflectionProbesInto(scene,
                                        *snapshot); // reflection probes (capture and prefilter inputs)
            ExtractEnvironmentInto(scene, *snapshot); // per-scene ambient
            ApplyQuality(*snapshot, QualityFor(viewportKey)); // the level's shadows over the scene's
            // Downstream systems (particles, world-UI, ...) registered for this scene contribute into
            // the same snapshot; render stays ignorant of their types (scene-free IRenderDataProvider).
            for (const SceneProvider& sp : m_providers)
            {
                if (sp.scene == &scene && sp.provider != nullptr)
                {
                    sp.provider->ExtractRenderData(*snapshot);
                }
            }
            snapshot->RankLights(); // past the view's budget, the least of them are the ones cut
            if (m_probeSystem.Get() != nullptr)
            { // map probes to persistent array slots
                m_probeSystem->Assign(snapshot, snapshot->ReflectionProbes());
            }
        }
        // After extraction, so the snapshot's view origin is this view's camera, not a target's.
        RenderTargetCameras(scene);

        ViewSettings settings;
        settings.clear = rhi::ClearColor{clearColor.r, clearColor.g, clearColor.b, clearColor.a};
        settings.viewportX = viewport.x;
        settings.viewportY = viewport.y;
        settings.viewportWidth = viewport.width;
        settings.viewportHeight = viewport.height;
        settings.scene = sceneSize;
        settings.targetTexture = targetState.texture;
        settings.targetCurrentState = targetState.currentState;
        settings.targetFinalState = targetState.finalState;
        settings.targetAlternateView = targetState.alternateView;
        settings.encodedBlending =
            CameraBlendsEncoded(scene, cameraEntity, cameraOverride != nullptr && !m_renderingTargets);

        // Resolve this view's post-processing: the samples' global override once touched, else the
        // scene's authored PostProcessSettings (exposure in EV stops resolved to the tonemap's
        // linear multiplier), with the host's scene-pass MSAA either way.
        settings.post = ViewPost(scene, viewportKey);
        // Editor viewport "show flags": ephemeral per-view overrides that strip effects for editing
        // clarity, layered on top of the resolved post and never written back to the scene.
        if (postOverride != nullptr)
        {
            ApplyViewPostOverride(settings.post, *postOverride);
            settings.frustumCull = !postOverride->disableCulling;
        }
        // Editor debug view: pass-through selection (validated per view at declare time;
        // an unknown resource name simply shows the final image).
        if (debugView != nullptr)
        {
            settings.debug = *debugView;
        }
        settings.viewportKey = viewportKey; // pick requests bind to it
        // Who this view is from frame to frame, for the state it carries between frames (motion
        // vectors' previous camera, TAA, SSR, SSGI and exposure history): its viewport's key (an editor
        // page, the Game tab), or a render texture's own view (target cameras), with the scene and
        // the viewport's corner (split screen). Not the window's target: its view changes with
        // the swapchain image.
        {
            u64 h = kFnv1a64OffsetBasis;
            const auto mix = [&h](u64 v) { h = (h ^ v) * kFnv1a64Prime; };
            mix(static_cast<u64>(reinterpret_cast<usize>(viewportKey)));
            mix(m_renderingTargets ? target.Key() : 0u);
            mix(scene.Serial());
            mix(static_cast<u64>(static_cast<u32>(viewport.x)) << 32 | static_cast<u32>(viewport.y));
            settings.historyKey = (h != 0) ? h : 1u;
        }
        // The camera entity the view is drawn from: when the scene's pick moves to another (a
        // switch in a game, a cut in a sequence), the view's history starts fresh.
        settings.cameraKey = cameraEntity.IsAssigned()
                                 ? ((static_cast<u64>(cameraEntity.generation) << 32) | cameraEntity.index) + 1u
                                 : 0u;
        settings.sceneOverlays = !m_renderingTargets;
        // Finalize the per-view motion-vector need after any override. SSR's `temporal` stays
        // frame-global, so it is resolved here, not in ResolveScenePost.
        settings.post.needsMotion = ViewNeedsMotion(settings.post, m_ssrParams.temporal);
        // Scene-pass MSAA: snap the authored intent to what the device supports.
        // The valid set is not [1 .. ceiling]: WebGPU supports only {1, 4}, never 2. So clamp to the
        // ceiling, then snap down to the nearest device-supported count (2x on WebGPU degrades to 1x;
        // 4x stays 4x). An unsupported count reaching texture or pipeline creation aborts the device,
        // so this snap, not just a ceiling clamp, keeps a 2x request from crashing on the web.
        {
            u32 s = settings.post.msaaSamples;
            if (s < 1)
            {
                s = 1;
            }
            if (s > m_maxMsaaSamples)
            {
                s = m_maxMsaaSamples;
            }
            while (s > 1 && !m_device->SupportsSampleCount(s))
            {
                s >>= 1;
            }
            settings.post.msaaSamples = static_cast<u8>(s);
        }
        {
            PROFILE_SCOPE("Render.AddView"); // binds the view, builds and sorts its draw list
            // Every view of a scene draws that scene's per-scene list (physics and nav debug, what
            // play-in-editor shows). A keyed view also draws its own DebugView list (editor grid
            // and selection gizmos), which never appears in another view of the same scene (the
            // camera-preview inset). Either pointer may be null when nothing was drawn this frame;
            // the debug pass null-checks.
            // A target camera's view (a minimap, a monitor) is the game's picture, not a debug
            // view: the scene's debug lines stay out of it.
            const void* sceneDebug =
                m_renderingTargets ? nullptr : static_cast<const void*>(m_debugScenes.Find(&scene));
            const void* viewDebug = (viewportKey != nullptr)
                                        ? static_cast<const void*>(m_debugViews.Find(viewportKey))
                                        : nullptr;
            RenderView* view = m_frame->AddView(*snapshot, camera, settings, target, targetFormat, width, height,
                                                sceneDebug,
                                                scene.Key(), viewDebug);
            if (view != nullptr && m_meshScenesOn)
            {
                if (UniquePtr<RetainedMeshes>* retained = m_meshScenes.Find(&scene))
                {
                    view->SetMeshScene((*retained)->meshes.Get());
                }
            }
        }
    }

    void RenderSubsystem::RenderTargetCameras(scene::Scene& scene)
    {
        if (m_renderingTargets)
        {
            return; // a target's own view: its scene is already being handled
        }
        for (scene::Scene* done : m_targetScenes)
        {
            if (done == &scene)
            {
                return;
            }
        }
        m_targetScenes.PushBack(&scene);
        CollectTargetCameras(scene, m_frameNumber, m_targetViews);
        if (m_targetViews.IsEmpty())
        {
            return;
        }
        m_renderingTargets = true; // the views below render no targets of their own
        for (const TargetCameraView& view : m_targetViews)
        {
            // The factory leaves a render texture shader-readable, and so does every render into
            // it, so each render starts and ends there.
            TargetState state;
            state.texture = view.target->GpuTexture();
            state.currentState = rhi::ResourceState::ShaderRead;
            state.finalState = rhi::ResourceState::ShaderRead;
            // No TAA, bloom, AO or SSR: a small second view stays cheap and out of the per-view
            // history (exposure and the tonemap stay, so it still displays).
            ViewPostOverride post;
            post.disablePost = true;
            RenderScene(scene, view.target->View(), view.target->Format(), view.target->Width(),
                        view.target->Height(), {}, &view.camera, state, &post);
        }
        m_renderingTargets = false;
    }

    void RenderSubsystem::GetDebugResources(Array<DebugResourceInfo>& out)
    {
        out.Clear();
        for (const DebugResourceInfo& row : m_debugResourceSnapshot)
        {
            out.PushBack(row);
        }
    }

    void RenderSubsystem::EndRendering()
    {
        PROFILE_SCOPE("Render.Compose");
        if (m_frame.Get() != nullptr)
        {
            m_frame->End();
            // Snapshot the frame's graph-texture inventory while the graph still holds it
            // (Begin resets the graph); the editor's debug-view picker reads this copy.
            m_frame->CollectDebugResources(m_debugResourceSnapshot);
        }
        // Immediate-mode: clear all debug lists after rendering, so next frame's draws start empty
        // (the app accumulates during its update, before the next BeginRendering). EndFrame clears
        // them as well, for the iterations that render nothing.
        ClearDebugLists();
    }

    void RenderSubsystem::EndFrame()
    {
        ClearDebugLists();
    }

    void RenderSubsystem::ClearDebugLists()
    {
        m_debugGlobal.Clear();
        m_debugScreen.Clear();
        for (auto& kv : m_debugScenes)
        {
            kv.value.Clear();
        }
        for (auto& kv : m_debugViews)
        {
            kv.value.Clear();
        }
    }

    void RenderSubsystem::UnregisterOverlay(IScreenOverlay* overlay)
    {
        m_screenOverlays.Remove(overlay);
    }

    void RenderSubsystem::RenderOverlays(rhi::CommandEncoder& encoder, rhi::TextureViewHandle target,
                                         rhi::TextureFormat targetFormat, u32 width, u32 height,
                                         u32 frameIndex, rhi::TextureViewHandle encodedTarget, Rectangle safeArea,
                                         ContentRotation preRotation)
    {
        if (!target.IsValid() || width == 0 || height == 0 || m_screenOverlays.IsEmpty())
        {
            return;
        }
        // Stencil attachment for overlay UI (stencil-then-cover fills). Cached at the
        // target size; a resize destroys the old texture (the device keeps it while a frame in
        // flight uses it) and recreates. Cleared every frame, so it transitions from Undefined.
        if (!m_overlayDsProbed)
        {
            m_overlayDsFormat = PickStencilFormat(*m_device);
            m_overlayDsProbed = true;
        }
        if (m_overlayDsFormat != rhi::TextureFormat::Undefined &&
            (!m_overlayDsTexture.IsValid() || m_overlayDsWidth != width ||
             m_overlayDsHeight != height))
        {
            m_device->DestroyTextureView(m_overlayDsView);
            m_device->DestroyTexture(m_overlayDsTexture);
            rhi::TextureDesc dsDesc{};
            dsDesc.dimension = rhi::TextureDimension::Texture2D;
            dsDesc.format = m_overlayDsFormat;
            dsDesc.width = width;
            dsDesc.height = height;
            dsDesc.depth = 1;
            dsDesc.usage = rhi::TextureUsage::DepthStencil;
            dsDesc.label = u8"screen.overlay.ds";
            if (m_device->CreateTexture(dsDesc, m_overlayDsTexture).IsOk() &&
                m_overlayDsTexture.IsValid())
            {
                if (!m_device->CreateTextureView(m_overlayDsTexture, rhi::TextureViewDesc{},
                                                 m_overlayDsView)
                         .IsOk())
                {
                    m_device->DestroyTexture(m_overlayDsTexture);
                    m_overlayDsView = {};
                }
            }
            m_overlayDsWidth = width;
            m_overlayDsHeight = height;
        }
        // Drawn through the target's UNORM view when the host gave one (the overlays blend encoded values).
        const bool encoded = encodedTarget.IsValid() && rhi::SrgbTwin(targetFormat) != rhi::TextureFormat::Undefined;
        rhi::RenderPassDesc pass;
        rhi::ColorAttachment color;
        color.view = encoded ? encodedTarget : target;
        color.loadOp = rhi::LoadOp::Load;
        color.storeOp = rhi::StoreOp::Store;
        pass.colorAttachments.Add(color);
        const bool haveDs = m_overlayDsView.IsValid();
        if (haveDs)
        {
            // The backend does not auto-transition pass attachments; fully cleared, so
            // previous contents are discardable and Undefined is the correct source.
            encoder.TransitionTexture(m_overlayDsTexture, rhi::ResourceState::Undefined,
                                      rhi::ResourceState::DepthStencilWrite);
            rhi::DepthStencilAttachment ds{};
            ds.view = m_overlayDsView;
            ds.depthLoadOp = rhi::LoadOp::Clear;
            ds.depthStoreOp = rhi::StoreOp::DontCare;
            ds.stencilLoadOp = rhi::LoadOp::Clear; // stencil-then-cover expects 0
            ds.stencilStoreOp = rhi::StoreOp::DontCare;
            ds.stencilClearValue = 0;
            pass.depthStencilAttachment = ds;
        }
        ScreenOverlayView view;
        view.width = width;
        view.height = height;
        view.targetFormat = encoded ? rhi::SrgbTwin(targetFormat) : targetFormat;
        view.encodedTarget = encoded;
        view.depthStencilFormat = haveDs ? m_overlayDsFormat : rhi::TextureFormat::Undefined;
        view.frameIndex = frameIndex;
        view.safeArea = safeArea;
        view.preRotation = preRotation;
        foundation::rendergraph::GpuPassTimer& timer = OverlayTimer();
        timer.Begin(*m_device, encoder, frameIndex, m_framesInFlight);
        for (IScreenOverlay* overlay : m_screenOverlays.Items())
        {
            overlay->PrepareOverlay(encoder, view);
        }
        if (rhi::RenderPassEncoder* rp = encoder.BeginRenderPass(pass))
        {
            for (IScreenOverlay* overlay : m_screenOverlays.Items())
            {
                overlay->Render(*rp, view);
            }
            rp->End();
        }
        timer.End(encoder);
    }

    foundation::rendergraph::GpuPassTimer& RenderSubsystem::OverlayTimer()
    {
        const u64 frame = foundation::profiler::Profiler::Get().CurrentFrameNumber();
        if (frame != m_overlayTimerFrame)
        {
            m_overlayTimerFrame = frame;
            m_overlayTimersUsed = 0;
        }
        if (m_overlayTimersUsed == m_overlayTimers.Size())
        {
            m_overlayTimers.PushBack(MakeUnique<foundation::rendergraph::GpuPassTimer>(
                m_allocator, m_allocator, StringView(u8"gui.screen")));
        }
        return *m_overlayTimers[m_overlayTimersUsed++];
    }

    void RenderSubsystem::OnInit()
    {
        RegisterRenderComponentReflection(); // tooling: reflected components (idempotent)

        // The ShaderSystemHost makes the pack or dev decision over the data mount (a cooked
        // Shaders/shaders.dpak needs no compiler; otherwise DXC and a file provider over Shaders/
        // with hot reload). Every consumer (VG, UI, ImGui) uses the same host. Inert if neither is present.
        if (!m_shaderHost.Initialize(*m_device, *m_dataFileSystem))
        {
            return; // neither a compiler nor a pack: the renderer stays inert
        }
        m_shaders = m_shaderHost.System();
        const rhi::ShaderFormat shaderFmt = m_device->PreferredShaderFormat();
        const char* const shaderFmtName = shaderFmt == rhi::ShaderFormat::WGSL   ? "WGSL"
                                          : shaderFmt == rhi::ShaderFormat::DXIL  ? "DXIL"
                                                                                  : "SPIR-V";
        if (m_shaderHost.UsingPack())
        {
            rhi::LogInfof("RenderSubsystem: using cooked shader pack (%u variants, %s) - no runtime "
                          "compiler",
                          static_cast<unsigned>(m_shaderHost.PackVariantCount()), shaderFmtName);
        }
        else
        {
            rhi::LogInfof("RenderSubsystem: using runtime shader compiler (%s)", shaderFmtName);
            if (shaderFmt == rhi::ShaderFormat::WGSL)
            {
                // The runtime compiler (DXC) cannot emit WGSL; that is a cook-time path (naga).
                // Every shader lookup will miss and the scene renders black. The usual cause is
                // ENV_WEBGPU_WGSL=1 without OPTION_USE_SHADER_PACK=1 (or no cooked
                // Shaders/shaders.dpak in the data root).
                rhi::LogErrorf("RenderSubsystem: the device wants WGSL but there is no cooked "
                               "shader pack - the runtime compiler cannot produce WGSL, so "
                               "NOTHING will render. Cook a WGSL Shaders/shaders.dpak into the "
                               "data root and set OPTION_USE_SHADER_PACK=1.");
            }
        }

        m_psoCache =
            MakeUnique<materials::PipelineStateCache>(m_allocator, *m_shaders, *m_device);
        m_materialSystem = MakeUnique<materials::MaterialSystem>(m_allocator);
        if (!m_materialSystem->Initialize(*m_device).IsOk())
        {
            m_materialSystem.Reset();
            return;
        }

        m_meshRenderer = MakeUnique<MeshRenderer>(m_allocator, m_allocator, *m_device, *m_shaders,
                                                  *m_psoCache, *m_materialSystem, m_framesInFlight);
        if (!m_meshRenderer->Initialize().IsOk())
        {
            m_meshRenderer.Reset();
            return;
        }
        m_registry.Register(
            m_meshRenderer.Get()); // first, so renderer id 0 (the RenderData default)
        // Sprites: registered after the mesh renderer (id 1); shares the blended forward pass.
        m_spriteRenderer =
            MakeUnique<SpriteRenderer>(m_allocator, *m_device, *m_shaders, m_framesInFlight);
        if (m_spriteRenderer->Initialize().IsOk())
        {
            m_registry.Register(m_spriteRenderer.Get());
        }
        else
        {
            m_spriteRenderer.Reset();
        }

        // Debug toggles: flip to false to isolate a subsystem (e.g. bisecting a rendering bug). When
        // off, the renderer falls back gracefully: clustering off uses the shader's all-lights path;
        // shadows off renders unshadowed. Kept as compile-time flags (zero cost when on).
        constexpr bool kEnableClusters = true;
        constexpr bool kEnableShadows = true;

        // Clustered light culling: a build compute pass per view (declared into the frame graph by
        // RenderFrame). Optional: if it fails to init, the renderer runs without clustering.
        if (kEnableClusters)
        {
            m_clusterSystem = MakeUnique<ClusterSystem>(m_allocator, *m_device, *m_shaders,
                                                        m_framesInFlight);
            if (!m_clusterSystem->Initialize().IsOk())
            {
                m_clusterSystem.Reset();
            }
            if (m_clusterSystem)
            {
            }
        }

        // HDR resolve: forward renders linear HDR, this pass tonemaps to the LDR target. Optional:
        // if it fails to init, the renderer falls back to writing the LDR target directly.
        m_tonemapPass =
            MakeUnique<TonemapPass>(m_allocator, *m_device, *m_shaders, m_framesInFlight);
        if (!m_tonemapPass->Initialize().IsOk())
        {
            m_tonemapPass.Reset();
        }

        // Directional shadow map. Optional: if it fails to init, the scene renders unshadowed.
        if (kEnableShadows)
        {
            m_shadowSystem =
                MakeUnique<ShadowSystem>(m_allocator, *m_device, m_framesInFlight);
            if (!m_shadowSystem->Initialize().IsOk())
            {
                m_shadowSystem.Reset();
            }
            if (m_shadowSystem)
            {
                m_shadowSystem->SetShaderSystem(m_shaders);
                // A level set before the renderer started (a host's first SetQuality).
                const ShadowResolution sizes = ShadowResolutionFor(m_quality.shadows);
                m_shadowSystem->SetResolutions(sizes.cascade, sizes.atlasTile);
            }
        }

        // Image-based lighting. Optional: if it fails to init, the scene uses flat ambient.
        m_iblSystem = MakeUnique<IBLSystem>(m_allocator, *m_device, *m_shaders);
        if (!m_iblSystem->Initialize().IsOk())
        {
            m_iblSystem.Reset();
        }
        if (m_iblSystem)
        {
            m_iblSystem->SetPrefilterResolution(EnvironmentResolutionFor(m_quality.environmentResolution));
        }

        m_probeSystem =
            MakeUnique<ReflectionProbeSystem>(m_allocator, *m_device, *m_shaders);
        m_probeSystem->SetResolution(ProbeResolutionFor(m_quality.environmentResolution)); // made at it
        if (!m_probeSystem->Initialize().IsOk())
        {
            m_probeSystem.Reset();
        }

        // Visible sky (background) from the IBL environment. Optional.
        m_skyPass =
            MakeUnique<SkyPass>(m_allocator, *m_device, *m_shaders, m_framesInFlight);
        if (!m_skyPass->Initialize().IsOk())
        {
            m_skyPass.Reset();
        }

        // HDR bloom (composited at tonemap). Optional.
        m_bloomPass = MakeUnique<BloomPass>(m_allocator, *m_device, *m_shaders);
        if (!m_bloomPass->Initialize().IsOk())
        {
            m_bloomPass.Reset();
        }

        // Temporal AA resolve (per-view history). Optional.
        m_taaPass = MakeUnique<TaaPass>(m_allocator, *m_device, *m_shaders);
        if (!m_taaPass->Initialize().IsOk())
        {
            m_taaPass.Reset();
        }
        else
        {
        }

        // Ambient occlusion (GTAO or SSAO from the G-buffer). Optional.
        m_aoPass = MakeUnique<AoPass>(m_allocator, *m_device, *m_shaders);
        if (!m_aoPass->Initialize().IsOk())
        {
            m_aoPass.Reset();
        }

        // Screen-space reflections (reflect the lit HDR before AO and TAA). Optional.
        m_ssrPass = MakeUnique<SsrPass>(m_allocator, *m_device, *m_shaders);
        if (!m_ssrPass->Initialize().IsOk())
        {
            m_ssrPass.Reset();
        }

        // Screen-space GI (the diffuse counterpart of SSR). Optional.
        m_ssgiPass = MakeUnique<SsgiPass>(m_allocator, *m_device, *m_shaders);
        if (!m_ssgiPass->Initialize().IsOk())
        {
            m_ssgiPass.Reset();
        }

        // Scene-pass MSAA first-sample resolve. Optional: null leaves MSAA unavailable
        // (views clamp to 1x), so the engine still renders without it.
        m_msaaResolvePass = MakeUnique<MsaaResolvePass>(m_allocator, *m_device, *m_shaders);
        if (!m_msaaResolvePass->Initialize().IsOk())
        {
            m_msaaResolvePass.Reset();
        }
        else
        {
        }
        // Scene-pass MSAA device ceiling: the max sample count the device supports
        // for color and depth, capped at 4 by the query. Views clamp their authored intent to this. If the
        // resolve pass failed to init, MSAA is unavailable regardless, so force 1x.
        m_maxMsaaSamples =
            (m_msaaResolvePass.Get() != nullptr) ? m_device->MaxColorDepthSampleCount() : 1u;
        LOG_INFO(u8"Render", u8"scene-pass MSAA: resolve-pass={} device-ceiling={}x",
                 (m_msaaResolvePass.Get() != nullptr) ? u8"ok" : u8"FAILED", m_maxMsaaSamples);

        // FXAA (the fallback AA without TAA). Optional.
        m_fxaaPass =
            MakeUnique<FxaaPass>(m_allocator, *m_device, *m_shaders, m_framesInFlight);
        if (!m_fxaaPass->Initialize().IsOk())
        {
            m_fxaaPass.Reset();
        }

        // Editor debug-view blit (visualize any graph texture in a viewport). Optional.
        m_debugBlitPass =
            MakeUnique<DebugBlitPass>(m_allocator, *m_device, *m_shaders, m_framesInFlight);
        if (!m_debugBlitPass->Initialize().IsOk())
        {
            m_debugBlitPass.Reset();
        }

        // Screen-space decals (project onto depth, blend into HDR before AO and TAA). Optional.
        m_decalPass =
            MakeUnique<DecalPass>(m_allocator, *m_device, *m_shaders, m_framesInFlight);
        if (!m_decalPass->Initialize().IsOk())
        {
            m_decalPass.Reset();
        }
        if (m_decalPass)
        {
        }

        // Distortion (bends the lit image by what distorts in a view). Optional.
        m_distortionPass =
            MakeUnique<DistortionPass>(m_allocator, *m_device, *m_shaders, m_framesInFlight);
        if (!m_distortionPass->Initialize().IsOk())
        {
            m_distortionPass.Reset();
        }

        // Debug draw (per-view gizmos and screen text). Optional.
        m_debugPass =
            MakeUnique<DebugDrawPass>(m_allocator, *m_device, *m_shaders, m_framesInFlight);
        if (!m_debugPass->Initialize().IsOk())
        {
            m_debugPass.Reset();
        }

        m_exposurePass =
            MakeUnique<ExposurePass>(m_allocator, *m_device, *m_shaders, m_framesInFlight);
        if (!m_exposurePass->Initialize().IsOk())
        {
            m_exposurePass.Reset(); // auto-exposure silently unavailable; fixed EV still works
        }

        m_frame = MakeUnique<RenderFrame>(
            m_allocator, m_allocator, *m_device, m_registry, m_framesInFlight,
            m_clusterSystem.Get(),
            m_tonemapPass.Get(), m_shadowSystem.Get(), m_iblSystem.Get(), m_skyPass.Get(),
            m_bloomPass.Get(), m_taaPass.Get(), m_aoPass.Get(), m_fxaaPass.Get(),
            m_exposurePass.Get(), m_debugBlitPass.Get());
    }

    void RenderSubsystem::OnReady()
    {
        // Register as a scene observer (reactive provider cleanup).
        if (foundation::runtime::SubsystemManager* ctx = Manager())
        {
            if (auto* scenes = ctx->GetSubsystem<engine::scene::SceneSubsystem>())
            {
                scenes->RegisterObserver(this, scene::SceneLifecycleStage::Destroying);
            }
        }
    }

    RenderSubsystem::~RenderSubsystem()
    {
        ReleaseOverlayDepth();
        m_overlayTimers.Clear(); // their query sets, while the device lives
    }

    void RenderSubsystem::ReleaseOverlayDepth()
    {
        if (m_overlayDsView.IsValid())
        {
            m_device->DestroyTextureView(m_overlayDsView);
            m_overlayDsView = {};
        }
        if (m_overlayDsTexture.IsValid())
        {
            m_device->DestroyTexture(m_overlayDsTexture);
            m_overlayDsTexture = {};
        }
    }

    void RenderSubsystem::OnShutdown()
    {
        if (foundation::runtime::SubsystemManager* ctx = Manager())
        {
            if (auto* scenes = ctx->GetSubsystem<engine::scene::SceneSubsystem>())
            {
                scenes->UnregisterObserver(this);
            }
        }
        m_device->WaitIdle();     // GPU must finish before we free its buffers, PSOs and descriptors
        ForgetMeshScenes();       // feeders let go of their scenes' lists; buffers before the renderer
        ReleaseOverlayDepth();
        m_frame.Reset();          // releases the forward pass's per-frame GPU resources
        m_pickSystem.Reset();     // pick readback buffers (device idle above)
        m_clusterSystem.Reset();  // before the ShaderSystem it borrows
        m_tonemapPass.Reset();    // before the ShaderSystem it borrows
        m_exposurePass.Reset();   // before the ShaderSystem it borrows (auto-exposure, with tonemap)
        m_shadowSystem.Reset();   // shadow depth textures
        m_skyPass.Reset();        // before the ShaderSystem it borrows
        m_bloomPass.Reset();      // before the ShaderSystem it borrows
        m_taaPass.Reset();        // before the ShaderSystem it borrows
        m_aoPass.Reset();         // before the ShaderSystem it borrows
        m_ssrPass.Reset();        // before the ShaderSystem it borrows
        m_ssgiPass.Reset();       // before the ShaderSystem it borrows (with SSR)
        m_fxaaPass.Reset();       // before the ShaderSystem it borrows
        m_decalPass.Reset();      // before the ShaderSystem it borrows
        m_distortionPass.Reset(); // before the ShaderSystem it borrows
        m_debugPass.Reset();      // before the ShaderSystem it borrows
        m_debugBlitPass.Reset();  // before the ShaderSystem it borrows (with the debug pass)
        m_probeSystem.Reset();    // probe textures and buffers (before the ShaderSystem it borrows)
        m_iblSystem.Reset();      // IBL textures and buffers (before the ShaderSystem it borrows)
        m_spriteRenderer.Reset(); // before the ShaderSystem it borrows
        m_meshRenderer.Reset(); // before the systems it borrows (releases material instances first)
        m_materialSystem.Reset();
        m_psoCache.Reset();
        m_shaders = nullptr;      // borrowed from the host; the host owns and destroys the ShaderSystem
        m_shaderHost.Shutdown();  // after every pass that borrowed *m_shaders
    }

    PickSystem& RenderSubsystem::EnsurePickSystem()
    {
        if (m_pickSystem.Get() == nullptr)
        {
            m_pickSystem = MakeUnique<PickSystem>(m_allocator, m_allocator, *m_device, m_framesInFlight);
        }
        return *m_pickSystem;
    }

    PickRequestId RenderSubsystem::RequestPick(const void* viewportKey, i32 x, i32 y, u32 width,
                                               u32 height)
    {
        if (viewportKey == nullptr)
        {
            return kInvalidPickRequest; // nothing could ever answer it
        }
        return EnsurePickSystem().Request(viewportKey, PickRect{x, y, width, height});
    }

    bool RenderSubsystem::TryTakePickResult(PickRequestId id, PickResult& out)
    {
        return m_pickSystem.Get() != nullptr && m_pickSystem->TryTakeResult(id, out);
    }

    bool RenderSubsystem::IsPickPending(PickRequestId id) const noexcept
    {
        return m_pickSystem.Get() != nullptr && m_pickSystem->IsPending(id);
    }

    void RenderSubsystem::CancelPicks(const void* viewportKey)
    {
        if (m_pickSystem.Get() != nullptr)
        {
            m_pickSystem->Cancel(viewportKey);
        }
    }

    ExtractedScene* RenderSubsystem::AcquireScene()
    {
        if (m_sceneCount == m_scenes.Size())
        {
            m_scenes.PushBack(MakeUnique<ExtractedScene>(m_allocator, m_allocator));
        }
        ExtractedScene* s = m_scenes[m_sceneCount++].Get();
        s->Reset();
        return s;
    }
}

namespace engine::render
{
    const engine::DomainModule& RenderDomain() noexcept
    {
        static const foundation::resource::ResourceModule* const kResources[] = {
            &foundation::geometry::kGeometryResourceModule,
            &foundation::model::kModelResourceModule,
            &foundation::materials::kMaterialsResourceModule,
            &foundation::texture::kTextureResourceModule,
            &foundation::image::kImageResourceModule,
            &foundation::shaders::kShadersResourceModule,
            &foundation::sprites::kSpriteResourceModule,
            &kRenderProfileResourceModule};
        static const engine::DomainModule kModule{
            .id = u8"render",
            .installScene = &AddRenderSceneManagers,
            .registerReflection = &RegisterRenderComponentReflection,
            .registerScriptFacade = &RegisterRenderScriptFacade,
            .resources = foundation::core::Span<const foundation::resource::ResourceModule* const>{
                kResources, sizeof(kResources) / sizeof(kResources[0])}};
        return kModule;
    }
}
