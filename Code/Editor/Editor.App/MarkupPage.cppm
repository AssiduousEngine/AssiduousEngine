// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Editor App - :markup_page partition
//
// MarkupPage: a page built from its markup (a file under Data/), with the kit's bar. Its
// `page-save`, `page-undo`, `page-redo`, `page-discard`, `page-cook` and `page-rebuild` buttons are
// bound to the page's actions and follow their state each frame. It is the base of a page over an
// asset (AssetObjectPage) and of one over a file that is no asset (a script under Code/). Save, as
// it stands here, has nothing of its own to write: it marks the page clean and asks for a cook, so
// what a derived page wrote reaches the game.

module;
#include "Core/Prelude.h"

export module editor.app:markup_page;

import foundation.core;
import foundation.runtime.client;
import foundation.gui;
import editor.core;
import :ui_page;
import :asset_page;
import :page_action_bar;

using namespace foundation::core;

export namespace editor::app
{
    namespace gui = foundation::gui;

    class MarkupPage : public UIEditorPage
    {
    public:
        /// The page named `title`, from the markup at `markupPath` (no content when it does not load).
        MarkupPage(EditorContext& context, AssetPageServices services, StringView title, StringView markupPath)
            : UIEditorPage(context.Allocator()), m_context(&context), m_services(Move(services)), m_title(title)
        {
            m_content = m_services.loadMarkup ? m_services.loadMarkup(markupPath) : RefPtr<gui::Node>{};
            if (!m_content)
                return;
            m_bar = MakeUnique<PageActionBar>(Allocator(), Allocator(), context.Actions(), *this);
            m_bar->Bind(Find<gui::ButtonBase>(u8"page-save"), u8"file.save");
            m_bar->Bind(Find<gui::ButtonBase>(u8"page-undo"), u8"edit.undo");
            m_bar->Bind(Find<gui::ButtonBase>(u8"page-redo"), u8"edit.redo");
            m_bar->Bind(Find<gui::ButtonBase>(u8"page-discard"), u8"page.discardChanges");
            m_bar->Bind(Find<gui::ButtonBase>(u8"page-cook"), u8"build.cookPage");
            m_bar->Bind(Find<gui::ButtonBase>(u8"page-rebuild"), u8"build.rebuildPage");
        }
        MarkupPage(const MarkupPage&) = delete;
        MarkupPage& operator=(const MarkupPage&) = delete;

        [[nodiscard]] StringView Title() const override { return m_title.AsView(); }
        [[nodiscard]] RefPtr<gui::Node> Content() override { return m_content; }
        void OnUpdate(foundation::runtime::IApplicationHost&, f32) override { Refresh(); }

        /// Nothing of its own to write: the page is clean, and a cook takes what it wrote.
        [[nodiscard]] Status Save() override
        {
            ClearDirty();
            m_context->RequestCook(false);
            return Status{};
        }

        /// Nothing of its own to read: a derived page reads what it shows, then calls this.
        bool ReloadFromSource() override { return true; }

        /// Called once a frame: syncs the bar with the state of the page's actions.
        virtual void Refresh()
        {
            if (m_bar)
                m_bar->Sync();
        }

    protected:
        [[nodiscard]] EditorContext& Context() const noexcept { return *m_context; }
        [[nodiscard]] const AssetPageServices& Services() const noexcept { return m_services; }
        /// Binds a button of the page's own to the action `id`, as the kit's bar buttons are bound
        /// (a clip's transport to the playback actions). Its enabled and checked states and its
        /// tooltip follow the action each frame.
        void BindAction(gui::ButtonBase* button, StringView id)
        {
            if (m_bar)
                m_bar->Bind(button, id);
        }
        template <typename T>
        [[nodiscard]] T* Find(StringView id) const
        {
            return m_content ? FindById<T>(*m_content, id) : nullptr;
        }

    private:
        EditorContext* m_context;
        AssetPageServices m_services;
        String m_title;
        RefPtr<gui::Node> m_content;
        UniquePtr<PageActionBar> m_bar;
    };
}
