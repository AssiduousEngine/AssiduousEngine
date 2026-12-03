// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Engine::Composition - :plugin_services partition.
//
// What an Engine part of a plugin adds to the engine, through the service its host provides
// (PluginContext::Find<EnginePluginServices>): a domain (its resource modules, reflection and
// facade join the full composition) and a scene manager (it reaches live scenes and new ones).
// The service records what each plugin added, so the plugin host's unload takes it all out again,
// in reverse. A plugin's per-run state belongs to the runs themselves (foundation.run: a listener
// on the run manager adds it to each run as the run is made).

module;
#include "Core/Prelude.h"

export module engine.composition:plugin_services;

import foundation.core;
import foundation.runtime;
import foundation.scene;
import engine.domain;
import engine.run; // RunServiceContribution

using namespace foundation::core;

export namespace engine
{
    /// Told as a plugin's domain joins the full composition and as it leaves, so what a host made
    /// from the composition (its resource factories) follows it whenever the plugin loads: before
    /// the host made it, or after.
    class IPluginDomainObserver
    {
    public:
        virtual ~IPluginDomainObserver() = default;
        /// After the domain has joined the composition.
        virtual void OnDomainAdded(const DomainModule& module) = 0;
        /// As the plugin unloads, before its library closes: nothing of the domain's may be used
        /// after this returns.
        virtual void OnDomainRemoved(const DomainModule& module) = 0;
    };

    class EnginePluginServices final : public foundation::runtime::IRegistrationRecorder
    {
    public:
        explicit EnginePluginServices(IAllocator& allocator) : m_entries(allocator) {}
        ~EnginePluginServices() override = default;

        EnginePluginServices(const EnginePluginServices&) = delete;
        EnginePluginServices& operator=(const EnginePluginServices&) = delete;

        /// Hands this service to `host`'s plugins and records what they add through it, and the
        /// scene managers they contribute. Before the host loads; this outlives the host.
        [[nodiscard]] bool Attach(foundation::runtime::PluginHost& host);

        /// Adds a domain to the full composition (AddPluginDomain). False, with nothing added,
        /// for a domain with a scene installer: scene managers come through AddSceneManager.
        [[nodiscard]] bool AddDomain(const DomainModule& module);
        /// Adds a scene manager to every live scene and every scene created after.
        void AddSceneManager(const foundation::scene::SceneModuleContributions::Contribution& contribution);
        /// Who hears the domains plugins add and remove (null: no one). Borrowed: it outlives the
        /// plugins it hears about.
        void SetObserver(IPluginDomainObserver* observer) noexcept { m_observer = observer; }
        /// Adds a service to every live run and every run created after (the plugin's per-run
        /// state); taken out of each run as the plugin unloads. False for one with no type or no
        /// install.
        [[nodiscard]] bool AddRunService(const engine::runtime::RunServiceContribution& contribution);

        // IRegistrationRecorder: armed around each part's load, so what it added is recorded
        // against it, and reversed when it unloads.
        void Arm(Array<TypeId>& sink) override { m_sink = &sink; }
        void Disarm() override { m_sink = nullptr; }
        void Reverse(TypeId id) override;

    private:
        struct Entry
        {
            u64 token;          // this service's, what the recording keeps
            u64 domain = 0;     // the composition's token, for a domain
            u64 runService = 0; // the run contributions' token, for a run service
            const DomainModule* module = nullptr; // the domain, told to the observer as it leaves
        };

        Array<Entry> m_entries;
        Array<TypeId>* m_sink = nullptr;
        IPluginDomainObserver* m_observer = nullptr;
        u64 m_nextToken = 1;
    };
}
