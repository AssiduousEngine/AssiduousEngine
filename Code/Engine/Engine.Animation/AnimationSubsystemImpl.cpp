// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Animation - animation.subsystem implementation unit: the component reflection bodies.
//
// Kept out of the :components interface partition: REFLECT_* bodies in an interface unit make
// GCC emit an unreadable gcm cluster for consumers. Components.cppm declares
// RegisterAnimationComponentReflection(); this unit defines it and the RttiRegisterValue_* bodies.

module;
#include "Core/Prelude.h"
#include "Core/Reflection/Reflect.h"

module engine.animation;
import engine.domain;
import foundation.animation.resource;
import foundation.propertyanimation.resource;
import foundation.animation; // AnimationClip: the clip list registered as an array type
import foundation.resource;  // Ref<T>
import foundation.scene.resource; // PrefabResource: an animation effect spawns one

import foundation.core;
import foundation.script;
import foundation.script.facades; // ComponentMethods<T> (of, addTo, removeFrom), RegisterExtra*
import foundation.runtime;
import engine.render; // RenderSubsystem::DebugScene (the IK components' debugDraw)
import foundation.render; // render::debug::DebugDraw (what DebugScene returns)

using namespace foundation::core;
using namespace foundation::animation;
namespace core = foundation::core;

namespace engine::animation
{

    REFLECT_VALUE(SkeletalAnimationComponent, "rtti::engine::animation")
    {
        builder.Attribute("displayName", String(u8"Skeletal Animation"))
            .Attribute("category", String(u8"Animation"))
            .Attribute("description",
                       String(u8"Plays one animation clip on a skeleton and poses the entity's "
                              u8"skinned meshes with it."))
            .DataVersion(2) // v1: meshEntities persist; v2: rootMotion
            .ReadsDataVersionsFrom(1) // a v1 record reads with root motion off
            // Scripts: SkeletalAnimationComponent.of(entity) gives live speed/startTime/autoPlay.
            // play/stop/setClip are player ops on scene.animation (world ops keyed by entity).
            .Apply(&foundation::script::ComponentMethods<SkeletalAnimationComponent>)
            .Property<&SkeletalAnimationComponent::skeleton>("skeleton")
            .Property<&SkeletalAnimationComponent::clip>("clip")
            .Property<&SkeletalAnimationComponent::meshEntities>("meshEntities")
            .PropAttribute("displayName", String(u8"Mesh Entities"))
            .Property<&SkeletalAnimationComponent::speed>("speed")
            .Property<&SkeletalAnimationComponent::startTime>("startTime")
            .Property<&SkeletalAnimationComponent::autoPlay>("autoPlay")
            .Property<&SkeletalAnimationComponent::rootMotionTarget>("rootMotionTarget")
            .PropAttribute("description",
                           String(u8"What Entity mode moves: a gameplay root holding the model (empty: this "
                                  u8"entity)."))
            .Property<&SkeletalAnimationComponent::rootMotion>("rootMotion")
            .PropAttribute("description",
                           String(u8"What the clip's root motion moves: nothing, this entity, the character at "
                                  u8"or above it, or a script's reading."));
    }

    REFLECT_VALUE(AnimationGraphComponent, "rtti::engine::animation")
    {
        builder.Attribute("displayName", String(u8"Animation Graph"))
            .Attribute("category", String(u8"Animation"))
            .Attribute("description",
                       String(u8"Animates a skeleton through an animation graph's states and "
                              u8"blends, posing its skinned meshes."))
            .DataVersion(2) // v1: meshEntities persist; v2: rootMotion
            .ReadsDataVersionsFrom(1) // a v1 record reads with root motion off
            // Scripts: AnimationGraphComponent.of(entity) gives live `active`; graph params
            // (setFloat/setInt/setBool/setTrigger) are player ops on scene.animation.
            .Apply(&foundation::script::ComponentMethods<AnimationGraphComponent>)
            .Property<&AnimationGraphComponent::skeleton>("skeleton")
            .Property<&AnimationGraphComponent::graph>("graph")
            .Property<&AnimationGraphComponent::meshEntities>("meshEntities")
            .PropAttribute("displayName", String(u8"Mesh Entities"))
            .Property<&AnimationGraphComponent::active>("active")
            .Property<&AnimationGraphComponent::rootMotionTarget>("rootMotionTarget")
            .PropAttribute("description",
                           String(u8"What Entity mode moves: a gameplay root holding the model (empty: this "
                                  u8"entity)."))
            .Property<&AnimationGraphComponent::rootMotion>("rootMotion")
            .PropAttribute("description",
                           String(u8"What the graph's root motion moves: nothing, this entity, the character at "
                                  u8"or above it, or a script's reading."));
    }

    // The scene-bound animation handle: scene.animation.play/stop/setClip (single clip) and
    // setFloat/setInt/setBool/setTrigger (graph params). `of` returns SceneAnimation by value
    // (a concrete cross-backend return), like ScenePhysics. All world ops are keyed by entity, since
    // they reach the manager-owned runtime player.
    REFLECT_VALUE(SceneAnimationFacade, "rtti::engine::animation")
    {
        builder.Attribute("scriptName", "SceneAnimation");
        builder.Method<&SceneAnimationFacade::play>("play", {"entity"});
        builder.Method<&SceneAnimationFacade::stop>("stop", {"entity"});
        builder.Method<&SceneAnimationFacade::pause>("pause", {"entity"});
        builder.Method<&SceneAnimationFacade::resume>("resume", {"entity"});
        builder.Method<&SceneAnimationFacade::isPlaying>("isPlaying", {"entity"});
        builder.Method<&SceneAnimationFacade::time>("time", {"entity"});
        builder.Method<&SceneAnimationFacade::setTime>("setTime", {"entity", "seconds"});
        // setClip by arity: at once, or easing from the pose shown now over blendSeconds.
        builder.Method<static_cast<void (SceneAnimationFacade::*)(foundation::script::Entity, Guid) const>(&SceneAnimationFacade::setClip)>(
            "setClip", {"entity", "resourceId"});
        builder.Method<static_cast<void (SceneAnimationFacade::*)(foundation::script::Entity, Guid, f32) const>(&SceneAnimationFacade::setClip)>(
            "setClip", {"entity", "resourceId", "blendSeconds"});
        // One-shots: a clip once over whatever the entity animates, ending in onAnimationFinished.
        builder.Method<&SceneAnimationFacade::clipLength>("clipLength", {"clip"});
        builder.Method<static_cast<void (SceneAnimationFacade::*)(foundation::script::Entity, Guid) const>(&SceneAnimationFacade::playOneShot)>(
            "playOneShot", {"entity", "clip"});
        builder.Method<static_cast<void (SceneAnimationFacade::*)(foundation::script::Entity, Guid, f32, f32, f32, i32) const>(
            &SceneAnimationFacade::playOneShot)>("playOneShot", {"entity", "clip", "speed", "blendIn", "blendOut", "loops"});
        builder.Method<static_cast<void (SceneAnimationFacade::*)(foundation::script::Entity) const>(&SceneAnimationFacade::stopOneShot)>(
            "stopOneShot", {"entity"});
        builder.Method<static_cast<void (SceneAnimationFacade::*)(foundation::script::Entity, f32) const>(&SceneAnimationFacade::stopOneShot)>(
            "stopOneShot", {"entity", "blendOut"});
        builder.Method<&SceneAnimationFacade::isPlayingOneShot>("isPlayingOneShot", {"entity"});
        builder.Method<&SceneAnimationFacade::setFloat>("setFloat", {"entity", "name", "value"});
        builder.Method<&SceneAnimationFacade::setInt>("setInt", {"entity", "name", "value"});
        builder.Method<&SceneAnimationFacade::setBool>("setBool", {"entity", "name", "value"});
        builder.Method<&SceneAnimationFacade::setTrigger>("setTrigger", {"entity", "name"});
        builder.Method<&SceneAnimationFacade::setIkTarget>("setIkTarget", {"entity", "worldPosition"});
        builder.Method<&SceneAnimationFacade::ikReached>("ikReached", {"entity"});
        builder.Method<&SceneAnimationFacade::ikError>("ikError", {"entity"});
        builder.Method<&SceneAnimationFacade::rootMotionTranslation>("rootMotionTranslation", {"entity"});
        builder.Method<&SceneAnimationFacade::rootMotionYaw>("rootMotionYaw", {"entity"});
        builder.Constructor(); // some backends only materialize constructible foreign classes
    }

    // Inverse kinematics. The bone fields carry the `boneName` attribute: the inspector offers the
    // animator's bones for them.
    REFLECT_VALUE(TwoBoneIkComponent, "rtti::engine::animation")
    {
        builder.Attribute("displayName", String(u8"Two Bone IK"))
            .Attribute("category", String(u8"Animation"))
            .Attribute("description",
                       String(u8"Bends a two-bone chain so its end reaches a target, such as a "
                              u8"foot on a step or a hand on a handle."))
            .Apply(&foundation::script::ComponentMethods<TwoBoneIkComponent>)
            .Property<&TwoBoneIkComponent::startBone>("startBone")
            .PropAttribute("boneName", true)
            .PropAttribute("description", String(u8"The chain's first bone (a thigh, an upper arm)."))
            .Property<&TwoBoneIkComponent::midBone>("midBone")
            .PropAttribute("boneName", true)
            .PropAttribute("description", String(u8"The joint that bends (a knee, an elbow)."))
            .Property<&TwoBoneIkComponent::endBone>("endBone")
            .PropAttribute("boneName", true)
            .PropAttribute("description", String(u8"The bone that reaches the target (a foot, a hand)."))
            .Property<&TwoBoneIkComponent::target>("target")
            .PropAttribute("description",
                           String(u8"The entity to reach. Empty: the point a script sets, else this entity."))
            .Property<&TwoBoneIkComponent::matchRotation>("matchRotation")
            .PropAttribute("description", String(u8"The end bone takes the target's rotation as well."))
            .Property<&TwoBoneIkComponent::pole>("pole")
            .PropAttribute("description", String(u8"Optional: the joint bends toward this entity."))
            .Property<&TwoBoneIkComponent::hingeAxis>("hingeAxis")
            .PropAttribute("description",
                           String(u8"The joint's axis in the first bone's space, for a chain that is straight "
                                  u8"with no pole and a straight bind pose."))
            .Property<&TwoBoneIkComponent::weight>("weight")
            .PropAttribute("range", Float4{0.0f, 1.0f, 0.01f, 0.0f})
            .Property<&TwoBoneIkComponent::fadeSeconds>("fadeSeconds")
            .PropAttribute("range", Float4{0.0f, 4.0f, 0.05f, 0.0f})
            .Property<&TwoBoneIkComponent::active>("active")
            .Property<&TwoBoneIkComponent::order>("order")
            .PropAttribute("description", String(u8"Lower runs first, across the animator's IK components."))
            .Property<&TwoBoneIkComponent::debugDraw>("debugDraw")
            .PropAttribute("description", String(u8"Draw the chain and its target while the scene runs."));
    }

    // A bone attachment (BoneAttachment.cppm): its bone picked from the animator's, as an IK chain's.
    REFLECT_VALUE(BoneAttachmentComponent, "rtti::engine::animation")
    {
        builder.Attribute("displayName", String(u8"Bone Attachment"))
            .Attribute("category", String(u8"Animation"))
            .Attribute("description",
                       String(u8"Follows one bone of the animator above it while the scene runs, such as a "
                              u8"weapon in a hand or a hat on a head; its children ride along."))
            .Apply(&foundation::script::ComponentMethods<BoneAttachmentComponent>)
            .Property<&BoneAttachmentComponent::bone>("bone")
            .PropAttribute("boneName", true)
            .PropAttribute("description", String(u8"The bone this entity follows."));
    }

    // An animation effect (AnimationEffects.cppm): one row of what a clip event plays.
    REFLECT_VALUE(AnimationEffect, "rtti::engine::animation")
    {
        builder.Property<&AnimationEffect::event>("event")
            .PropAttribute("description", String(u8"The clip event that plays it, by name."))
            .Property<&AnimationEffect::prefab>("prefab")
            .PropAttribute("description",
                           String(u8"The prefab it spawns. Give it a Transient component so it goes once it has played."))
            .Property<&AnimationEffect::bone>("bone")
            .PropAttribute("boneName", true)
            .PropAttribute("description", String(u8"The bone it plays at; empty plays it at this entity."))
            .Property<&AnimationEffect::offset>("offset")
            .PropAttribute("description", String(u8"Where it plays from the bone (or this entity), in the bone's space."))
            .Property<&AnimationEffect::follow>("follow")
            .PropAttribute("description",
                           String(u8"On: it moves with the bone (or this entity); off: it stays where it started."));
    }

    REFLECT_VALUE(AnimationEffectsComponent, "rtti::engine::animation")
    {
        builder.Attribute("displayName", String(u8"Animation Effects"))
            .Attribute("category", String(u8"Animation"))
            .Attribute("description",
                       String(u8"Plays effect prefabs when this entity's clips pass their events, at a bone or at the "
                              u8"entity, with no game code."))
            .Apply(&foundation::script::ComponentMethods<AnimationEffectsComponent>)
            .Property<&AnimationEffectsComponent::effects>("effects")
            .PropAttribute("description", String(u8"Each an effect a clip event plays."));
    }

    REFLECT_VALUE(AimIkBone, "rtti::engine::animation")
    {
        builder.Property<&AimIkBone::bone>("bone")
            .PropAttribute("boneName", true)
            .Property<&AimIkBone::share>("share")
            .PropAttribute("range", Float4{0.0f, 1.0f, 0.01f, 0.0f})
            .PropAttribute("description", String(u8"This bone's part of the turn still to go (the last: 1)."));
    }

    REFLECT_VALUE(AimIkComponent, "rtti::engine::animation")
    {
        builder.Attribute("displayName", String(u8"Aim IK"))
            .Attribute("category", String(u8"Animation"))
            .Attribute("description",
                       String(u8"Turns a chain of bones so the last one points at a target, "
                              u8"such as a head that follows."))
            .DataVersion(1) // v1: maxTurn, maxTilt and beyondLimits for v0's one maxAngle
            .ReadsDataVersionsFrom(0) // a v0 record's maxAngle becomes both limits, held
            .Apply(&foundation::script::ComponentMethods<AimIkComponent>)
            .Property<&AimIkComponent::bones>("bones")
            .PropAttribute("description", String(u8"Root first; the last bone aims (a spine: 0.3, 0.5, 1)."))
            .Property<&AimIkComponent::target>("target")
            .PropAttribute("description",
                           String(u8"The entity to aim at. Empty: the point a script sets, else this entity."))
            .Property<&AimIkComponent::up>("up")
            .PropAttribute("description",
                           String(u8"Optional: the up axis leans toward this entity (else the animated up)."))
            .Property<&AimIkComponent::aimAxis>("aimAxis")
            .Property<&AimIkComponent::upAxis>("upAxis")
            .Property<&AimIkComponent::maxTurn>("maxTurn")
            .PropAttribute("range", Float4{0.0f, 180.0f, 1.0f, 0.0f})
            .PropAttribute("description", String(u8"Degrees to either side of the animated direction."))
            .Property<&AimIkComponent::maxTilt>("maxTilt")
            .PropAttribute("range", Float4{0.0f, 90.0f, 1.0f, 0.0f})
            .PropAttribute("description", String(u8"Degrees above or below the animated direction."))
            .Property<&AimIkComponent::beyondLimits>("beyondLimits")
            .PropAttribute("description",
                           String(u8"A target past the limits: Hold aims as far as they go, toward its side; "
                                  u8"Release eases off until it comes back."))
            .Property<&AimIkComponent::weight>("weight")
            .PropAttribute("range", Float4{0.0f, 1.0f, 0.01f, 0.0f})
            .Property<&AimIkComponent::fadeSeconds>("fadeSeconds")
            .PropAttribute("range", Float4{0.0f, 4.0f, 0.05f, 0.0f})
            .Property<&AimIkComponent::active>("active")
            .Property<&AimIkComponent::order>("order")
            .Property<&AimIkComponent::debugDraw>("debugDraw");
    }

    REFLECT_VALUE(FootIkLegBones, "rtti::engine::animation")
    {
        builder.Property<&FootIkLegBones::startBone>("startBone")
            .PropAttribute("boneName", true)
            .PropAttribute("description", String(u8"The thigh."))
            .Property<&FootIkLegBones::midBone>("midBone")
            .PropAttribute("boneName", true)
            .PropAttribute("description", String(u8"The shin (the knee bends)."))
            .Property<&FootIkLegBones::endBone>("endBone")
            .PropAttribute("boneName", true)
            .PropAttribute("description", String(u8"The foot."))
            .Property<&FootIkLegBones::hingeAxis>("hingeAxis")
            .PropAttribute("description",
                           String(u8"The knee's axis in the thigh's space, for a straight leg with a straight "
                                  u8"bind pose."));
    }

    REFLECT_VALUE(FootIkComponent, "rtti::engine::animation")
    {
        builder.Attribute("displayName", String(u8"Foot IK"))
            .Attribute("category", String(u8"Animation"))
            .Attribute("description",
                       String(u8"Plants the character's feet on the ground under them, angled "
                              u8"to its slope, and lowers the pelvis so they reach."))
            .Apply(&foundation::script::ComponentMethods<FootIkComponent>)
            .Property<&FootIkComponent::legs>("legs")
            .PropAttribute("description", String(u8"Up to four legs, each thigh, shin, foot."))
            .Property<&FootIkComponent::pelvisBone>("pelvisBone")
            .PropAttribute("boneName", true)
            .PropAttribute("description", String(u8"Lowers so the lower foot can reach (empty: it stays)."))
            .Property<&FootIkComponent::rayUp>("rayUp")
            .PropAttribute("description", String(u8"The ground probe starts this far above the foot."))
            .Property<&FootIkComponent::rayDown>("rayDown")
            .PropAttribute("description", String(u8"And looks this far below it."))
            .Property<&FootIkComponent::groupMask>("groupMask")
            .PropAttribute("description", String(u8"The collision groups that count as ground."))
            .Property<&FootIkComponent::pelvisDropMax>("pelvisDropMax")
            .Property<&FootIkComponent::maxTilt>("maxTilt")
            .PropAttribute("range", Float4{0.0f, 90.0f, 1.0f, 0.0f})
            .PropAttribute("description", String(u8"Degrees a foot turns to its ground's slope."))
            .Property<&FootIkComponent::liftHeight>("liftHeight")
            .PropAttribute("description", String(u8"A foot animated higher than this is swinging and left alone."))
            .Property<&FootIkComponent::groundHeight>("groundHeight")
            .PropAttribute("description",
                           String(u8"The animation's ground along up: 0 when the model's origin is at its feet."))
            .Property<&FootIkComponent::raiseRate>("raiseRate")
            .Property<&FootIkComponent::lowerRate>("lowerRate")
            .Property<&FootIkComponent::weight>("weight")
            .PropAttribute("range", Float4{0.0f, 1.0f, 0.01f, 0.0f})
            .Property<&FootIkComponent::fadeSeconds>("fadeSeconds")
            .PropAttribute("range", Float4{0.0f, 4.0f, 0.05f, 0.0f})
            .Property<&FootIkComponent::active>("active")
            .Property<&FootIkComponent::order>("order")
            .Property<&FootIkComponent::debugDraw>("debugDraw");
    }

    REFLECT_VALUE(InstancedSkinningComponent, "rtti::engine::animation")
    {
        // Scripts: InstancedSkinningComponent.of(entity) gives live poseCount/speed (the crowd
        // skinning tunables). Pure data; the manager reads them each frame.
        builder
            .Attribute("displayName", String(u8"Instanced Skinning"))
            .Attribute("category", String(u8"Animation"))
            .Attribute("description",
                       String(u8"Animates an instanced mesh crowd from a small shared pool of poses, "
                              u8"each instance on one of its clips."))
            .Apply(&foundation::script::ComponentMethods<InstancedSkinningComponent>)
            .Property<&InstancedSkinningComponent::skeleton>("skeleton")
            .Property<&InstancedSkinningComponent::clips>("clips")
            .PropAttribute("description",
                           String(u8"The clips the instances play; an instance's clip is its index here"))
            .Property<&InstancedSkinningComponent::poseCount>("poseCount")
            .PropAttribute("description", String(u8"Phases sampled per clip: more is a smoother spread, and costs more"))
            .Property<&InstancedSkinningComponent::speed>("speed")
            .Property<&InstancedSkinningComponent::targets>("targets")
            .PropAttribute("description", String(u8"The instanced meshes it animates (none: its own)"));
    }

    REFLECT_ENUM(AimBeyondLimits, "rtti::engine::animation")
    {
        builder.Value("Hold", AimBeyondLimits::Hold);
        builder.Value("Release", AimBeyondLimits::Release);
    }

    REFLECT_ENUM(RootMotionMode, "rtti::engine::animation")
    {
        builder.Value("Ignore", RootMotionMode::Ignore);
        builder.Value("Entity", RootMotionMode::Entity);
        builder.Value("Character", RootMotionMode::Character);
        builder.Value("Manual", RootMotionMode::Manual);
    }

    REFLECT_ENUM(PropertyLoopMode, "rtti::engine::animation")
    {
        builder.Value("Once", PropertyLoopMode::Once);
        builder.Value("Loop", PropertyLoopMode::Loop);
        builder.Value("PingPong", PropertyLoopMode::PingPong);
    }

    REFLECT_VALUE(PropertyAnimatorComponent, "rtti::engine::animation")
    {
        // Reflected property-curve animation: the clip Ref needs its InspectorView ref-picker
        // dispatch entry or no picker renders. Scripts: .of(entity) gives the live tunables and the
        // play/stop methods.
        builder.Attribute("displayName", String(u8"Property Animator"))
            .Attribute("category", String(u8"Animation"))
            .Attribute("description",
                       String(u8"Plays a property animation clip on the entity, animating its "
                              u8"transform and component values."))
            .Apply(&foundation::script::ComponentMethods<PropertyAnimatorComponent>)
            // Playback ops for scripts: animator.of(entity).play()/stop()/pause()/... (no facade library).
            .Method<&PropertyAnimatorComponent::play>("play")
            .Method<&PropertyAnimatorComponent::stop>("stop")
            .Method<&PropertyAnimatorComponent::pause>("pause")
            .Method<&PropertyAnimatorComponent::resume>("resume")
            .Method<&PropertyAnimatorComponent::isPlaying>("isPlaying")
            .Method<&PropertyAnimatorComponent::currentTime>("time")
            .Method<&PropertyAnimatorComponent::setTime>("setTime", {"seconds"})
            .Property<&PropertyAnimatorComponent::clip>("clip")
            .PropAttribute("displayName", String(u8"Clip"))
            .Property<&PropertyAnimatorComponent::autoplay>("autoplay")
            .PropAttribute("displayName", String(u8"Autoplay"))
            .Property<&PropertyAnimatorComponent::speed>("speed")
            .PropAttribute("displayName", String(u8"Speed"))
            .Property<&PropertyAnimatorComponent::loopMode>("loopMode")
            .PropAttribute("displayName", String(u8"Loop Mode"));
    }

    void RegisterAnimationComponentReflection()
    {
        static const bool once = []()
        {
            // The meshEntities lists reflect as containers (the inspector's list editor and the
            // prefab spawn's EntityRef remap walker both introspect through ContainerInfo).
            core::RegisterArrayType<foundation::scene::EntityRef>();
            // An instanced crowd's clips: a list of references, as a mesh's materials are.
            core::RegisterArrayType<foundation::resource::Ref<foundation::animation::AnimationClip>>();
            RttiRegisterEnum_RootMotionMode();
            RttiRegisterEnum_AimBeyondLimits();
            RttiRegisterValue_SkeletalAnimationComponent();
            RttiRegisterValue_AnimationGraphComponent();
            RttiRegisterValue_InstancedSkinningComponent();
            RttiRegisterValue_TwoBoneIkComponent();
            RttiRegisterValue_AimIkBone();
            core::RegisterArrayType<AimIkBone>(); // the bone list (list editor and scripts)
            RttiRegisterValue_AimIkComponent();
            RttiRegisterValue_FootIkLegBones();
            core::RegisterArrayType<FootIkLegBones>();
            RttiRegisterValue_FootIkComponent();
            RttiRegisterValue_BoneAttachmentComponent();
            RttiRegisterValue_AnimationEffect();
            core::RegisterArrayType<AnimationEffect>(); // the effect list (list editor and scripts)
            RttiRegisterValue_AnimationEffectsComponent();
            RttiRegisterEnum_PropertyLoopMode();
            RttiRegisterValue_PropertyAnimatorComponent();
            RegisterAnimationSequenceTracks(); // a sequence's clips
            return true;
        }();
        (void)once;
    }

    void RegisterAnimationScriptFacade()
    {
        RegisterAnimationComponentReflection(); // ensure component TypeData (incl `of`) is built first
        // Surface the animation components to script (SkeletalAnimationComponent.of(entity), ...):
        // register them, seed the emission roots, and name them for the behavior prelude.
        struct Entry
        {
            const core::TypeInfo* type;
            core::StringView name;
        };
        const Entry components[] = {
            {&core::TypeOf<SkeletalAnimationComponent>(), u8"SkeletalAnimationComponent"},
            {&core::TypeOf<AnimationGraphComponent>(), u8"AnimationGraphComponent"},
            {&core::TypeOf<InstancedSkinningComponent>(), u8"InstancedSkinningComponent"},
            {&core::TypeOf<PropertyAnimatorComponent>(), u8"PropertyAnimatorComponent"},
            {&core::TypeOf<TwoBoneIkComponent>(), u8"TwoBoneIkComponent"},
            {&core::TypeOf<AimIkComponent>(), u8"AimIkComponent"},
            {&core::TypeOf<FootIkComponent>(), u8"FootIkComponent"},
            {&core::TypeOf<BoneAttachmentComponent>(), u8"BoneAttachmentComponent"},
            {&core::TypeOf<AnimationEffectsComponent>(), u8"AnimationEffectsComponent"}};
        for (const Entry& component : components)
        {
            GlobalTypeRegistry().Register(*component.type);
            foundation::script::RegisterExtraScriptRootType(component.type);
            foundation::script::RegisterExtraFacadeName(component.name);
        }

        // The scene-bound animation handle (scene.animation): reflect, register, seed and name it.
        RttiRegisterValue_SceneAnimationFacade();
        GlobalTypeRegistry().Register(core::TypeOf<SceneAnimationFacade>());
        foundation::script::RegisterExtraScriptRootType(&core::TypeOf<SceneAnimationFacade>());
        foundation::script::RegisterExtraFacadeName(u8"SceneAnimation");
        foundation::script::ExtendScene<&SceneAnimationFacade::ForScene>("animation"); // scene.animation
    }
}

namespace engine::animation
{
    // The IK components on an entity, as the script calls see them.
    namespace
    {
        template <typename F>
        void ForEachIk(foundation::scene::Scene* scene, foundation::scene::EntityHandle entity, F&& visit)
        {
            if (scene == nullptr)
            {
                return;
            }
            if (auto* twoBone = scene->GetSystem<TwoBoneIkComponentManager>())
            {
                if (TwoBoneIkComponent* c = twoBone->Edit(entity))
                {
                    visit(c->runtime);
                }
            }
            if (auto* aim = scene->GetSystem<AimIkComponentManager>())
            {
                if (AimIkComponent* c = aim->Edit(entity))
                {
                    visit(c->runtime);
                }
            }
            if (auto* feet = scene->GetSystem<FootIkComponentManager>())
            {
                if (FootIkComponent* c = feet->Edit(entity))
                {
                    visit(c->runtime);
                }
            }
        }
    }

    void SceneAnimationFacade::setIkTarget(foundation::script::Entity entity, Float3 worldPosition) const
    {
        ForEachIk(scene, entity.Handle(),
                  [&](IkRuntime& rt)
                  {
                      rt.hasTargetPoint = true;
                      rt.targetPoint = worldPosition;
                  });
    }

    bool SceneAnimationFacade::ikReached(foundation::script::Entity entity) const
    {
        bool any = false;
        bool all = true;
        ForEachIk(scene, entity.Handle(),
                  [&](IkRuntime& rt)
                  {
                      any = true;
                      all = all && rt.status == IkStatus::Solving && rt.modifier.Get() != nullptr &&
                            rt.modifier->solved && rt.modifier->result.reached;
                  });
        return any && all;
    }

    f32 SceneAnimationFacade::ikError(foundation::script::Entity entity) const
    {
        f32 worst = 0.0f;
        ForEachIk(scene, entity.Handle(),
                  [&](IkRuntime& rt)
                  {
                      if (rt.modifier.Get() != nullptr && rt.modifier->solved)
                      {
                          worst = Max(worst, rt.modifier->result.error);
                      }
                  });
        return worst;
    }

    void AnimationSubsystem::PostAnimationEvents()
    {
        for (foundation::scene::Scene* scene : m_scenes)
        {
            // Drained whether or not anything listens, so the managers' lists never grow.
            m_ended.Clear();
            m_events.Clear();
            if (auto* graphs = scene->GetSystem<AnimationGraphComponentManager>())
            {
                graphs->DrainEnded(m_ended);
                graphs->DrainEvents(m_events);
            }
            if (auto* clips = scene->GetSystem<SkeletalAnimationComponentManager>())
            {
                clips->DrainEnded(m_ended);
                clips->DrainEvents(m_events);
            }
            if (auto* effects = scene->GetSystem<AnimationEffectsComponentManager>())
            {
                effects->Play(Span<const ClipEventFired>(m_events.Data(), m_events.Size()));
            }
            if (!scene->WantsEntityEvents())
            {
                continue;
            }
            for (const OneShotEnded& e : m_ended)
            {
                const Variant clip = Variant::From<Guid>(e.clip);
                scene->PostEntityEvent(foundation::scene::EntityEvent{e.entity, kAnimationFinishedEvent, Span<const Variant>(&clip, 1)});
            }
            for (const ClipEventFired& e : m_events)
            {
                const Variant name = Variant::From<String>(String(e.name));
                scene->PostEntityEvent(foundation::scene::EntityEvent{e.entity, kAnimationClipEvent, Span<const Variant>(&name, 1)});
            }
        }
        m_ended.Clear();
        m_events.Clear();
    }

    void AnimationSubsystem::Update(f32)
    {
        PostAnimationEvents(); // headless too: before the debug drawing, which needs a renderer
        foundation::runtime::SubsystemManager* context = Manager();
        auto* render = context != nullptr ? context->GetSubsystem<engine::render::RenderSubsystem>() : nullptr;
        if (render == nullptr)
        {
            return;
        }
        for (foundation::scene::Scene* scene : m_scenes)
        {
            auto* twoBone = scene->GetSystem<TwoBoneIkComponentManager>();
            auto* aim = scene->GetSystem<AimIkComponentManager>();
            auto* feet = scene->GetSystem<FootIkComponentManager>();
            if ((twoBone == nullptr || twoBone->Count() == 0) && (aim == nullptr || aim->Count() == 0) &&
                (feet == nullptr || feet->Count() == 0))
            {
                continue;
            }
            foundation::render::debug::DebugDraw& draw = render->DebugScene(*scene);
            if (twoBone != nullptr)
            {
                twoBone->DrawDebug(draw);
            }
            if (aim != nullptr)
            {
                aim->DrawDebug(draw);
            }
            if (feet != nullptr)
            {
                feet->DrawDebug(draw);
            }
        }
    }

    const engine::DomainModule& AnimationDomain() noexcept
    {
        static const foundation::resource::ResourceModule* const kResources[] = {
            &foundation::animation::kAnimationResourceModule,
            &foundation::propertyanimation::kPropertyAnimationResourceModule};
        static const engine::DomainModule kModule{
            .id = u8"animation",
            .installScene = &AddAnimationSceneManagers,
            .registerReflection = &RegisterAnimationComponentReflection,
            .registerScriptFacade = &RegisterAnimationScriptFacade,
            .resources = foundation::core::Span<const foundation::resource::ResourceModule* const>{
                kResources, sizeof(kResources) / sizeof(kResources[0])}};
        return kModule;
    }
}
