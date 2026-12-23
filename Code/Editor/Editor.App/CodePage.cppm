// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Editor App - :code_page partition
//
// CodePageOf: the behaviour shared by pages whose subject is written as code (a script, a shader,
// a GUI document or sheet), over a page built from markup: an asset's (AssetObjectPage), or one
// over a file under Code/ that is no asset (MarkupPage). The derived page names the source file
// (OpenSource, a path the project's sources mount reads). The page reads it into its markup's code
// editor (`page-code`), coloured by the language the derived page names (CodeLanguages), and checks
// it a moment after each edit; the derived page supplies the check. Problems show in the markup's
// problems list (`page-problems`) and on their lines, and choosing one moves the cursor there. Save
// writes the source when it changed, then what the base page writes (an asset, or nothing), and
// requests a cook; a check afterwards says whether the game takes the new code or keeps the last
// version that built.
//
// There is one history: each step the code's document keeps (typing merges as the document merges
// it) is a command on the page's stack. The bar's Undo and Redo, the Edit menu and the code's own
// Ctrl+Z therefore walk one history with the page's other edits (a shader's entry points), and
// Discard Changes restores the code with the rest. A missing source file is reported as a problem
// in the list, and the code is read-only. A source changed on disk reloads a clean page; a page
// with edits says so, and its Save asks before overwriting it.

module;
#include "Core/Prelude.h"
#include "Profiler/Profiler.h" // PROFILE_SCOPE: the page's check

export module editor.app:code_page;

import foundation.core;
import foundation.profiler;
import foundation.runtime.client;
import foundation.gui;
import foundation.gui.code;
import editor.core;
import :asset_page;
import :code_languages;
import :problems_list;

using namespace foundation::core;

export namespace editor::app
{
    namespace gui = foundation::gui;

    // What a code page offers as ICodePage: it moves the page's code editor's cursor. It is held,
    // not inherited, so the template below has one base and no virtual function of an interface base
    // to make in every module a page is built in.
    class CodeLines final : public ICodePage
    {
    public:
        void Attach(gui::CodeEditor* code) noexcept { m_code = code; }

        void ShowLine(u32 line, u32 column) override
        {
            if (m_code == nullptr)
                return;
            m_code->SetCaret(gui::CodePosition{line > 0 ? line - 1 : 0, column > 0 ? column - 1 : 0});
            m_code->ScrollToCaret();
            m_code->RequestFocus();
        }

    private:
        gui::CodeEditor* m_code = nullptr;
    };

    template <typename PageBase>
    class CodePageOf : public PageBase
    {
    public:
        /// How long the code must go unedited before it is checked, in seconds.
        static constexpr f32 kCheckDelay = 0.6f;

        /// The page is made as its base page is; the derived page's constructor then names its source
        /// (OpenSource), which takes the markup's code editor and problems list.
        using PageBase::PageBase;
        ~CodePageOf() override
        {
            if (m_code != nullptr && m_listening)
                m_code->GetDocument().RemoveChangeListener(m_listener);
        }

        void OnUpdate(foundation::runtime::IApplicationHost& host, f32 dt) override
        {
            PageBase::OnUpdate(host, dt);
            m_nextFileCheck -= dt;
            if (m_nextFileCheck <= 0.0f)
            {
                m_nextFileCheck = kFileCheckInterval;
                CheckSourceOnDisk();
            }
            if (m_checkIn > 0.0f)
            {
                m_checkIn -= dt;
                if (m_checkIn <= 0.0f)
                    CheckNow();
            }
        }

        /// Writes the source when it changed, then what the base page writes, checks the code
        /// again and tells the user whether the game takes it or keeps the last version that built.
        [[nodiscard]] Status Save() override
        {
            if (!m_read)
            {
                this->Context().Notify(NoticeKind::Error,
                                       Format(u8"Not saved: {} is not there", m_fileName.IsEmpty() ? StringView(u8"its source") : m_fileName.AsView()).AsView());
                return Status{ErrorCode::NotFound};
            }
            // Changed outside the editor since the page read or wrote it: the first Save says so and
            // writes nothing; a second Save (the user's choice, having been told) overwrites it.
            // Saved over in silence, an edit made in another editor was lost.
            if (Result<Array<byte>> disk = ReadFile(m_sourcePath.AsView()); disk.HasValue())
            {
                const StringView onDisk(reinterpret_cast<const utf8char*>(disk.Value().Data()), disk.Value().Size());
                const u64 diskHash = HashBytes(onDisk.Data(), onDisk.Size());
                if (onDisk != m_saved.AsView() && diskHash != m_refusedSaveHash)
                {
                    m_refusedSaveHash = diskHash;
                    this->Context().Notify(NoticeKind::Warning,
                                           Format(u8"Not saved: {} changed outside the editor. Save again to overwrite it, or Reload to take it",
                                                  m_fileName).AsView());
                    return Status{ErrorCode::OutOfDate};
                }
            }
            const String text = Text();
            if (text.AsView() != m_saved.AsView() || m_refusedSaveHash != 0)
            {
                const Status written = WriteFile(m_sourcePath.AsView(), Span<const byte>(reinterpret_cast<const byte*>(text.Data()), text.Size()));
                if (!written.IsOk())
                {
                    this->Context().Notify(NoticeKind::Error, Format(u8"Could not write {}", m_fileName).AsView());
                    return written;
                }
                m_saved = text;
                RememberSourceFile();
            }
            const Status saved = PageBase::Save(); // writes what the base page holds and requests a cook
            if (!saved.IsOk())
                return saved;
            CheckNow();
            const bool clean = ErrorCount() == 0;
            this->Context().Notify(clean ? NoticeKind::Success : NoticeKind::Warning,
                                   clean ? StringView(u8"Saved: it cooks again now") : StringView(u8"Saved with errors: the game keeps the last version that built"));
            return saved;
        }

        /// Reads the source file and what the base page shows again. Replacing the text drops the
        /// code's own history with the page's.
        bool ReloadFromSource() override
        {
            String text;
            if (m_read)
            {
                Result<Array<byte>> bytes = ReadFile(m_sourcePath.AsView());
                if (!bytes.HasValue())
                    return false;
                text = String(StringView(reinterpret_cast<const utf8char*>(bytes.Value().Data()), bytes.Value().Size()));
            }
            if (!PageBase::ReloadFromSource())
                return false;
            if (m_read)
            {
                m_saved = Move(text);
                if (m_code != nullptr)
                    m_code->SetText(m_saved.AsView());
                RememberSourceFile();
            }
            this->ClearDirty(); // the new text marked the page changed
            CheckSoon();
            return true;
        }

        /// Looks at the source on disk (the page does every second): changed outside the editor, a
        /// clean page reloads it and a dirty one says so once (its Save then asks before overwriting).
        void CheckSourceOnDisk()
        {
            if (!m_read)
                return;
            u64 size = 0;
            i64 time = 0;
            if (!FileStat(m_sourcePath.AsView(), size, time) || (size == m_diskSize && time == m_diskTime))
                return;
            m_diskSize = size;
            m_diskTime = time;
            Result<Array<byte>> bytes = ReadFile(m_sourcePath.AsView());
            if (!bytes.HasValue())
                return;
            const StringView onDisk(reinterpret_cast<const utf8char*>(bytes.Value().Data()), bytes.Value().Size());
            if (onDisk == m_saved.AsView())
                return; // touched, not changed
            if (!this->IsDirty())
            {
                if (ReloadFromSource())
                    this->Context().Notify(NoticeKind::Info, Format(u8"Reloaded {}: it changed outside the editor", m_fileName).AsView());
                return;
            }
            if (!m_conflictWarned)
            {
                m_conflictWarned = true;
                this->Context().Notify(NoticeKind::Warning,
                                       Format(u8"{} changed outside the editor while it has edits here. Save asks before it overwrites that; Reload takes it",
                                              m_fileName).AsView());
            }
        }

        /// Checks the code now with the page's check, showing the problems in the list and on their lines.
        void CheckNow()
        {
            PROFILE_SCOPE("Editor.CodeCheck");
            m_checkIn = 0.0f;
            m_problemsFound = m_read ? CheckCode(Text().AsView()) : Array<CodeProblem>{};
            if (!m_read)
                m_problemsFound.PushBack(CodeProblem{gui::CodeSeverity::Error,
                                                     m_fileName.IsEmpty() ? String(u8"The asset names no source file")
                                                                          : Format(u8"The source file {} is not there (the code cannot be edited)", m_fileName),
                                                     String{}, 0, 0, false});
            Array<gui::CodeDiagnostic> marks;
            for (const CodeProblem& p : m_problemsFound)
                if (p.file.IsEmpty() && m_read && m_code != nullptr)
                    marks.PushBack(gui::CodeDiagnostic{RangeOf(p), p.severity, p.message});
            if (m_code != nullptr)
                m_code->SetDiagnostics(Span<const gui::CodeDiagnostic>(marks.Data(), marks.Size()));
            if (m_problems)
            {
                m_problems->SetClean(m_read ? CleanSummary() : String{});
                m_problems->Show(Span<const CodeProblem>(m_problemsFound.Data(), m_problemsFound.Size()));
            }
            OnCodeChecked();
        }

        /// Moves the cursor to `problem`; only a problem in this code has a place here, not one in
        /// an include.
        void GoTo(const CodeProblem& problem)
        {
            if (m_code == nullptr || !problem.file.IsEmpty())
                return;
            m_code->SetCaret(gui::CodePosition{problem.line, problem.atColumn ? problem.column : 0});
            m_code->ScrollToCaret();
            m_code->RequestFocus();
        }

        /// Moves the cursor to `line` and `column` (1-based; 0 is the start) and brings it into view.
        void ShowLine(u32 line, u32 column) { m_lines.ShowLine(line, column); }

        // === For tests ===
        [[nodiscard]] gui::CodeEditor* Code() const noexcept { return m_code; }
        [[nodiscard]] ProblemsList* Problems() const noexcept { return m_problems.Get(); }
        [[nodiscard]] String Text() const { return m_code != nullptr ? m_code->GetText() : m_saved; }
        [[nodiscard]] bool SourceRead() const noexcept { return m_read; }
        [[nodiscard]] StringView SourceFileName() const noexcept { return m_fileName.AsView(); }
        [[nodiscard]] Span<const CodeProblem> Found() const noexcept { return Span<const CodeProblem>(m_problemsFound.Data(), m_problemsFound.Size()); }
        [[nodiscard]] usize ErrorCount() const
        {
            usize errors = 0;
            for (const CodeProblem& p : m_problemsFound)
                errors += p.severity == gui::CodeSeverity::Error ? 1u : 0u;
            return errors;
        }

    protected:
        /// Reads the source `fileName` (a path the project's sources mount reads, "Code/Player.as";
        /// empty: the subject names none) into the code editor, and from then on keeps the page's
        /// history and dirty state with it. Called once, by the derived page's constructor.
        void OpenSource(StringView fileName)
        {
            TakeMarkup();
            if (!fileName.IsEmpty() && this->Context().Project() != nullptr)
            {
                m_fileName = String(fileName);
                m_sourcePath = this->Context().Project()->SourceFile(m_fileName.AsView());
                if (Result<Array<byte>> bytes = ReadFile(m_sourcePath.AsView()); bytes.HasValue())
                {
                    m_saved = String(StringView(reinterpret_cast<const utf8char*>(bytes.Value().Data()), bytes.Value().Size()));
                    m_read = true;
                    RememberSourceFile();
                }
            }
            if (m_code == nullptr)
                return;
            m_code->SetText(m_saved.AsView());
            m_code->SetReadOnly(!m_read);
            gui::CodeDocument& doc = m_code->GetDocument();
            doc.SetUndoLimit(kUndoLimit); // the page's stack holds every step, so the document must not drop any
            m_steps = doc.UndoCount();
            CodePageOf* self = this;
            m_listener = doc.AddChangeListener([self](const gui::CodeChange&) { self->CodeChanged(); });
            m_listening = true;
            // The code editor's own undo keys walk the page's single history.
            (void)m_code->AddEventListener(gui::EventType::KeyDown, [self](const gui::Event& e)
                                           {
                                               const auto& key = static_cast<const gui::KeyEvent&>(e);
                                               const bool ctrl = (key.Modifiers & gui::KeyModCtrl) != 0;
                                               const bool shift = (key.Modifiers & gui::KeyModShift) != 0;
                                               const auto code = static_cast<gui::KeyCode>(key.KeyCode);
                                               if (!ctrl || (key.Modifiers & (gui::KeyModAlt | gui::KeyModSuper)) != 0)
                                                   return;
                                               if (code == gui::KeyCode::Z && !shift)
                                                   self->Commands().Undo();
                                               else if ((code == gui::KeyCode::Z && shift) || (code == gui::KeyCode::Y && !shift))
                                                   self->Commands().Redo();
                                               else
                                                   return;
                                               e.Handled = true;
                                           },
                                           true);
        }
        /// Colours the code as `languageId` (given by the derived page once it knows it) and checks
        /// it, so the page opens showing its problems.
        void OpenCode(StringView languageId)
        {
            if (m_code != nullptr && this->Services().languages != nullptr)
                m_code->SetLanguage(this->Services().languages->Find(languageId));
            CheckNow();
        }
        /// What the page's check of `text` finds (a compile's errors).
        [[nodiscard]] virtual Array<CodeProblem> CheckCode(StringView text) = 0;
        /// Called after each check (to update a status, or a preview that follows the code).
        virtual void OnCodeChecked() {}
        /// What the problems line says when the check found none (empty: "No problems"), asked
        /// after CheckCode.
        [[nodiscard]] virtual String CleanSummary() const { return String{}; }
        [[nodiscard]] StringView SourcePath() const noexcept { return m_sourcePath.AsView(); }
        /// Schedules a check a moment from now, as after an edit (for when the page's other code
        /// changed, such as a sheet's preview markup).
        void CheckSoon() noexcept { m_checkIn = kCheckDelay; }

    private:
        static constexpr usize kUndoLimit = 100000;

        // Takes the markup's code editor and problems list, and offers the page as code.
        void TakeMarkup()
        {
            m_problemsFound = Array<CodeProblem>(this->Context().Allocator());
            m_code = this->template Find<gui::CodeEditor>(u8"page-code");
            m_lines.Attach(m_code);
            this->template Provide<ICodePage>(m_lines);
            if (auto* host = this->template Find<gui::UIWidget>(u8"page-problems"))
            {
                m_problems = MakeUnique<ProblemsList>(this->Allocator(), this->Allocator(), *host);
                CodePageOf* self = this;
                m_problems->SetOnChoose([self](const CodeProblem& problem) { self->GoTo(problem); });
            }
        }
        static constexpr f32 kFileCheckInterval = 1.0f;

        // One of the code's steps on the page's stack. It is already done when pushed (the code
        // editor did it), and its undo and redo are the code document's.
        class CodeStepCommand final : public IEditorCommand
        {
        public:
            explicit CodeStepCommand(CodePageOf& page) : m_page(&page) {}
            [[nodiscard]] bool Execute() override
            {
                if (m_done)
                    m_page->Step(gui::TextEditCommand::Redo);
                m_done = true;
                return true;
            }
            void Undo() override { m_page->Step(gui::TextEditCommand::Undo); }
            [[nodiscard]] StringView TypeId() const override { return u8"code_text"; }

        private:
            CodePageOf* m_page;
            bool m_done = false;
        };

        [[nodiscard]] static bool IsWordByte(char8_t c) noexcept
        {
            return (c >= u8'a' && c <= u8'z') || (c >= u8'A' && c <= u8'Z') || (c >= u8'0' && c <= u8'9') || c == u8'_' || c >= 0x80;
        }
        // Where a problem is marked: the word at its place, or one character; the whole line's text
        // when the check named no column.
        [[nodiscard]] gui::CodeRange RangeOf(const CodeProblem& p) const
        {
            const gui::CodeDocument& doc = m_code->GetDocument();
            const u32 l = doc.LineCount() == 0 ? 0 : Min(p.line, doc.LineCount() - 1);
            const StringView text = doc.LineText(l);
            if (!p.atColumn)
            {
                u32 first = 0;
                while (first < text.Size() && (text[first] == u8' ' || text[first] == u8'\t'))
                    ++first;
                return gui::CodeRange{gui::CodePosition{l, first}, gui::CodePosition{l, static_cast<u32>(text.Size())}};
            }
            const u32 c = Min(p.column, static_cast<u32>(text.Size()));
            u32 end = c;
            while (end < text.Size() && IsWordByte(text[end]))
                ++end;
            if (end == c && end < text.Size())
                ++end;
            return gui::CodeRange{gui::CodePosition{l, c}, gui::CodePosition{l, end}};
        }

        void CodeChanged()
        {
            this->MarkDirty(); // typing merged into a step already on the stack changes the code too
            m_checkIn = kCheckDelay;
            if (m_stepping)
                return;
            const usize steps = m_code->GetDocument().UndoCount();
            if (steps > m_steps)
                (void)this->Commands().Execute(UniquePtr<IEditorCommand>(EditorRootAllocator().New<CodeStepCommand>(*this), EditorRootAllocator()));
            m_steps = steps;
        }
        void Step(gui::TextEditCommand command)
        {
            if (m_code == nullptr)
                return;
            m_stepping = true;
            (void)m_code->Run(command);
            m_stepping = false;
            m_code->GetDocument().BreakMerge(); // typing after an undo starts a step of its own
            m_steps = m_code->GetDocument().UndoCount();
            m_checkIn = kCheckDelay;
        }
        void RememberSourceFile() noexcept
        {
            (void)FileStat(m_sourcePath.AsView(), m_diskSize, m_diskTime);
            m_refusedSaveHash = 0;
            m_conflictWarned = false;
        }

        gui::CodeEditor* m_code = nullptr; // owned by the markup
        UniquePtr<ProblemsList> m_problems;
        String m_fileName;
        String m_sourcePath;
        String m_saved; // the source as read or last written
        // The source file's size and time as the page last read or wrote it; the hash of the disk
        // text a refused Save warned about (a second Save overwrites that text); and whether an
        // outside change under unsaved edits has been warned about.
        u64 m_diskSize = 0;
        i64 m_diskTime = 0;
        u64 m_refusedSaveHash = 0;
        bool m_conflictWarned = false;
        f32 m_nextFileCheck = 1.0f;
        bool m_read = false;
        bool m_listening = false;
        u32 m_listener = 0;
        usize m_steps = 0;       // how many of the code's steps the page's stack holds
        bool m_stepping = false; // the page is walking the code's history: push no new step
        f32 m_checkIn = 0.0f;
        Array<CodeProblem> m_problemsFound;
        CodeLines m_lines;
    };
}
