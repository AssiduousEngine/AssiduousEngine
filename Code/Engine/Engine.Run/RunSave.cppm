// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Engine::Run - :save partition.
//
// A run's saves: the values a game keeps between runs, in stores. Every game's saves are a folder
// (`<project>.saves/`): the global store (`global.save.xml`, the values every playthrough shares and
// the player's bindings) and a game's slots (`slot-<name>.save.xml`, one playthrough's values each).
// The host names the folder (the player in the user data directory, play in editor in the
// project's Editor/ folder). A game holds a store by a handle and hands it to whatever keeps state
// for it; nothing picks a store for a game except the bindings, which are the global store's. Each
// file is an ordinary settings file holding a SaveValues section and a SaveInfo section (when it was
// last saved), written whole and atomically.

module;
#include "Core/Prelude.h"
#include "Core/Reflection/Reflect.h" // the Save facade (RTTI_OBJECT)

export module engine.run:save;

import foundation.core;
import foundation.settings;
import foundation.script;
import foundation.input; // InputBindingOverrides: the player's rebinding, kept in the global store

using namespace foundation::core;
using namespace foundation;
namespace core = foundation::core;

export namespace engine::runtime
{
    namespace script = foundation::script;

    // One store's file and its values: the global store, a slot open for writing, or a slot read.
    //
    // Two copies of a game (two play-in-editor instances, or a game started twice) can hold the same
    // file. A store that merges on write (the global store) reads the file again under a lock before
    // it writes, and puts only the values this copy changed over what is there, taking the rest as
    // the file has them: neither copy's changes are lost. A store that does not (a slot, one
    // playthrough's) is written whole, with a warning when another copy saved it since this one read
    // it.
    class SaveFile final : settings::SaveValuesObserver
    {
    public:
        explicit SaveFile(IAllocator& allocator)
            : m_allocator(&allocator), m_path(allocator),
              m_store(MakeUnique<settings::Settings>(allocator, allocator)), m_changedKeys(allocator)
        {
        }
        SaveFile(const SaveFile&) = delete;
        SaveFile& operator=(const SaveFile&) = delete;

        // Names the store's file and reads it. Absent is an empty store. Unreadable is an empty
        // store and a warning, and the file is set aside first ("<path>.unreadable",
        // SetAsideUnreadable) so the next write never replaces the player's progress; when it cannot
        // be moved, the store is closed instead and writes nowhere. An empty path closes the store:
        // values stay readable but are written nowhere. False when it was closed that way.
        bool Open(StringView path);
        // Reads the file at `path` as it is, without naming it for writing: a slot read. False, and
        // an empty store, when it is absent or cannot be read; the file is left where it is.
        bool Read(StringView path);

        [[nodiscard]] bool IsOpen() const noexcept { return !m_path.IsEmpty(); }
        [[nodiscard]] StringView Path() const noexcept { return m_path.AsView(); }

        // The game's values. A change to them marks the file, so the next Flush writes it.
        [[nodiscard]] settings::SaveValues& Values()
        {
            settings::SaveValues& values = m_store->Section<settings::SaveValues>();
            values.SetObserver(this);
            return values;
        }
        // The player's own bindings of the game's controls, a section of their own beside the
        // values (so clearing the values keeps them); the global store's alone. Open replaces the
        // store: ask again after it.
        [[nodiscard]] foundation::input::InputBindingOverrides& Bindings()
        {
            return m_store->Section<foundation::input::InputBindingOverrides>();
        }
        // When this store was last saved (Unix seconds), 0 for one never saved.
        [[nodiscard]] i64 SavedAt() const noexcept;

        // A change the next Flush writes to a section other than the values (the bindings), or a
        // write wanted though nothing changed. The values mark their own changes, by key.
        void MarkChanged() noexcept
        {
            m_changed = true;
            m_sectionsChanged = true;
        }
        [[nodiscard]] bool HasChanges() const noexcept { return m_changed; }

        // Writes the store if it changed since the last write, its saved time set to `now`. True when
        // the file holds it afterwards (nothing to write counts); false when the write failed or there
        // is no file.
        bool Flush(i64 now);
        // Writes the store as it is with its saved time unchanged: a slot made empty, never saved.
        bool WriteAsIs();

        // Which store this is, for a handle: a number no other store of the run has had.
        [[nodiscard]] u64 Serial() const noexcept { return m_serial; }
        void SetSerial(u64 serial) noexcept { m_serial = serial; }

        // Whether a write merges with the file as another copy left it (the global store), rather
        // than replacing it whole.
        void SetMergesOnWrite(bool merges) noexcept { m_mergesOnWrite = merges; }

    private:
        void ValueChanged(StringView key) override;
        void ForgetChanges() noexcept;
        // Writes the store with its saved time set to `now`; the changes forgotten once written.
        bool WriteSaved(i64 now);
        // Takes the file as another copy left it, puts this copy's changes over it and writes the
        // result, under the file's lock; this store becomes the merged one.
        bool MergeAndWrite(i64 now);
        // Every value this copy did not change as `onDisk` has it, and the other sections as it has
        // them when this copy changed none.
        void TakeTheRest(settings::Settings& onDisk);
        // Warns when another copy saved the file since this one read or wrote it.
        void WarnIfReplaced() const;
        bool Write();

        IAllocator* m_allocator;
        String m_path;
        // The file's whole settings store: its sections, and any section a newer build wrote, kept
        // so this build's write does not drop it.
        UniquePtr<settings::Settings> m_store;
        bool m_changed = false;
        // The values this copy changed since it last wrote: the ones a merge puts over the file's.
        Array<String> m_changedKeys;
        // A section other than the values changed (MarkChanged): written as this copy has it.
        bool m_sectionsChanged = false;
        // While a merge takes the file's values in, which are not this copy's changes.
        bool m_merging = false;
        bool m_mergesOnWrite = false;
        // The saved time the file had when this copy last read or wrote it.
        i64 m_knownSavedAt = 0;
        u64 m_serial = 0;
    };

    // How a slot open for writing is written: as the game plays (when the run stops, when the
    // application goes to the background, on a flush), or only at its save points (its own flush).
    enum class SlotWrites : u8
    {
        AsItPlays,
        AtSavePoints,
    };

    // A store a game holds: the serial of a store of the run's saves, a value (a copy is the same
    // store). Invalid (0), or stale once its store is gone (a slot closed, deleted, replaced, or read
    // again), it reaches nothing. Scripts hold it as `SaveStore` (Saves.global(), Saves.openSlot(...))
    // and hand it to what keeps state for them (Dialogue.useSave); its calls reach the store through
    // the calling script's run's saves, so a stale or invalid one reads every fallback and writes
    // nothing, with one warning.
    struct SaveStoreHandle
    {
        u64 serial = 0;
        [[nodiscard]] bool IsSet() const noexcept { return serial != 0; }
        [[nodiscard]] bool operator==(const SaveStoreHandle&) const noexcept = default;

        // ---- the script's calls ----
        [[nodiscard]] bool isValid() const;
        // The slot's name (in lower case), empty for the global store.
        [[nodiscard]] core::String name() const;
        [[nodiscard]] bool has(core::String key) const;
        void remove(core::String key) const;
        void clear() const;
        [[nodiscard]] i32 getInt(core::String key, i32 fallback) const;
        void setInt(core::String key, i32 value) const;
        [[nodiscard]] f32 getFloat(core::String key, f32 fallback) const;
        void setFloat(core::String key, f32 value) const;
        [[nodiscard]] bool getBool(core::String key, bool fallback) const;
        void setBool(core::String key, bool value) const;
        [[nodiscard]] core::String getString(core::String key, core::String fallback) const;
        void setString(core::String key, core::String value) const;
        // A list of numbers (a recorded run): set whole, read whole; empty when absent or another
        // kind. AngelScript `array<float>`, Luau a table.
        [[nodiscard]] core::Array<f32> getFloats(core::String key) const;
        void setFloats(core::String key, core::Array<f32> values) const;
        // The store's own flush: writes it now if it changed (a save point, for a slot written at
        // its save points). False for a slot read, a stale store, or a failed write.
        bool flush() const;
    };

    // The clock a save's time comes from: Unix seconds. Tests set one.
    using SaveClock = i64 (*)();

    // A run's saves: the global store, at most one slot open for writing, and the slots read for a
    // menu. One per run; the run registers it, and its scripts reach it through their facades.
    class RunSaves
    {
    public:
        explicit RunSaves(IAllocator& allocator);
        RunSaves(const RunSaves&) = delete;
        RunSaves& operator=(const RunSaves&) = delete;

        // Names the saves folder and reads the global store from it; any slot open or read before is
        // let go, unwritten. An empty folder keeps the global store for the run only, and has no
        // slots.
        void Open(StringView folder);
        [[nodiscard]] StringView Folder() const noexcept { return m_folder.AsView(); }

        // Makes the slot calls reach `player`'s slots, in a folder of their own (players/<key>/);
        // the global store stays the one every player shares, where the game keeps its list of
        // players. The key is the game's own for the player (a profile's id it made, such as a GUID
        // without its dashes), named by the slot names' rule: 1 to 32 letters, digits, '-' and '_',
        // case not counting. Empty returns to the slots outside any player.
        //
        // The open slot is written first by its rule and let go, and every slot read and time is
        // forgotten, so nothing of one player's reaches another's menu. False, and the player as it
        // was, when the key breaks the rule, there is no folder, or the player's slot files would be
        // longer than this platform opens.
        bool SetPlayer(StringView player);
        // The player whose slots the slot calls reach (folded), empty for those outside any player.
        [[nodiscard]] StringView Player() const noexcept { return m_player.AsView(); }
        // Every player with a slots folder (folded keys), in order.
        [[nodiscard]] Array<String> Players() const;
        // Deletes a player's slots, their folder and all. Refused for the player set now (set
        // another first); false when there was none.
        bool DeletePlayer(StringView player);
        // The longest path a slot's file may have: a player whose slots would be longer is refused.
        // Windows' limit there, none elsewhere; tests set their own.
        void SetPathLimit(usize limit) noexcept { m_pathLimit = limit; }

        [[nodiscard]] SaveFile& Global() noexcept { return m_global; }
        [[nodiscard]] SaveStoreHandle GlobalHandle() const noexcept { return {m_global.Serial()}; }

        // The slot `name` open for writing, made at once (an empty file, never saved) when it has no
        // file. The slot open before is written first by its rule, then let go. Invalid, and the
        // open slot as it was, when the name breaks the rule, there is no folder, or the file cannot
        // be read and cannot be set aside. The open slot again returns its handle, its rule changed
        // to `writes`.
        SaveStoreHandle OpenSlot(StringView name, SlotWrites writes = SlotWrites::AsItPlays);
        // The slot `name` as it is on disk now, read only: a snapshot for a menu's summary. A slot
        // read again replaces the earlier read of it. Invalid when there is no such slot, or its file
        // cannot be read (left where it is, with a warning).
        SaveStoreHandle ReadSlot(StringView name);
        [[nodiscard]] SaveStoreHandle OpenedSlot() const noexcept;
        [[nodiscard]] StringView OpenedSlotName() const noexcept { return m_slotName.AsView(); }
        // Writes the open slot by its rule and lets it go.
        void CloseSlot();

        // Every slot's name, the one saved last first (by the time inside each, then by name; never
        // saved last). A file that cannot be read is left out, with a warning.
        [[nodiscard]] Array<String> Slots() const;
        [[nodiscard]] bool HasSlot(StringView name) const;
        // Deletes the slot's file; the open slot is let go first, unwritten. False when there was none.
        bool DeleteSlot(StringView name);
        // Copies `from` over `to` (made or replaced), keeping its saved time. The open slot as `from`
        // is written first when it is written as it plays (one written at save points is copied as it
        // was last saved). Refused onto the open slot: its next write would undo the copy.
        bool CopySlot(StringView from, StringView to);
        // Copies `fromPlayer`'s slot `from` over the slot `to` of the player set now (empty for the
        // slots outside any player): a game taking slots made before it had players into a
        // player's. The same rules as CopySlot.
        bool CopySlotFromPlayer(StringView fromPlayer, StringView from, StringView to);
        // When the slot was last saved (Unix seconds); 0 when it was never saved or there is none.
        [[nodiscard]] i64 SlotTime(StringView name) const;

        // The store a handle reaches, or null when it is invalid or stale.
        [[nodiscard]] SaveFile* Resolve(SaveStoreHandle handle) noexcept;
        // Whether the handle reaches a slot read, whose values are not for writing.
        [[nodiscard]] bool IsReadOnly(SaveStoreHandle handle) const noexcept;
        // The store's name: a slot's (folded), empty for the global store or a stale handle.
        [[nodiscard]] String NameOf(SaveStoreHandle handle) const;
        // One warning a run each, for a stale store used and a slot read written.
        void WarnStale();
        void WarnReadOnly();

        // Writes every store that changed, but a slot written at its save points: the end of a run,
        // the application going to the background, a general flush. True when every store written
        // holds its values afterwards.
        bool Flush();
        // A store's own flush: writes it whatever its rule (a save point). False for a slot read, a
        // stale handle, or a failed write.
        bool Flush(SaveStoreHandle handle);

        void SetClock(SaveClock clock) noexcept { m_clock = clock; }
        [[nodiscard]] i64 Now() const noexcept;

        // A slot name: 1 to 32 letters, digits, '-' and '_'. Folded to lower case for the file, so a
        // name is one slot on every platform.
        [[nodiscard]] static bool IsSlotName(StringView name) noexcept;
        [[nodiscard]] static String FoldSlotName(StringView name);
        // The files in a saves folder, the one place their names are spelled: the global store's,
        // and the slot `name`'s (folded; `name` already a slot name).
        [[nodiscard]] static String GlobalFile(StringView folder, IAllocator& allocator);
        [[nodiscard]] static String SlotFile(StringView folder, StringView name, IAllocator& allocator);
        // The folder of a player's slots in a saves folder (`player` a slot name, folded): one beside
        // the global store, which every player shares.
        [[nodiscard]] static String PlayerFolder(StringView folder, StringView player, IAllocator& allocator);

    private:
        struct SlotRead
        {
            String name;
            UniquePtr<SaveFile> file;
        };
        // A slot's saved time as last read or written by this run, so a menu's Slots, SlotTime and
        // ReadSlot read each file once. Kept by every write this run makes to the slot; a file
        // changed from outside the run (none while it plays) is read again by Forget.
        struct KnownTime
        {
            String name;
            i64 savedAt = 0;
        };

        [[nodiscard]] String GlobalPath() const;
        [[nodiscard]] String SlotPath(StringView folded) const;
        // Where the slot calls reach: the player's folder, or the saves folder outside any player.
        [[nodiscard]] String SlotFolder() const;
        bool CopySlot(StringView from, StringView to, StringView fromPlayer, StringView call);
        // The folded name when it is a slot name and there is a folder; else a warning and nothing.
        [[nodiscard]] bool CheckSlotName(StringView name, StringView call, String& folded) const;
        void ForgetReads(StringView folded);
        void KnowTime(StringView folded, i64 savedAt) const;
        void ForgetTime(StringView folded) const;
        [[nodiscard]] const KnownTime* FindTime(StringView folded) const noexcept;
        // Writes the open slot by its rule; its time known after.
        void FlushSlot();
        void LetGoOfSlot(bool write);

        IAllocator* m_allocator;
        String m_folder;
        // The player whose slots these are (folded), empty for the slots outside any player.
        String m_player;
        usize m_pathLimit;
        // A player was set in this run: a slot opened outside any player since is worth a warning.
        bool m_playersUsed = false;
        bool m_warnedNoPlayer = false;
        SaveFile m_global;
        UniquePtr<SaveFile> m_slot;
        String m_slotName;
        SlotWrites m_slotWrites = SlotWrites::AsItPlays;
        Array<SlotRead> m_reads;
        mutable Array<KnownTime> m_times;
        u64 m_nextSerial = 1;
        SaveClock m_clock = nullptr;
        bool m_warnedStale = false;
        bool m_warnedReadOnly = false;
    };

    // The `Saves` script facade: the calling context's run's saves, the same shape in every script
    // language (`Saves::global()`, `Saves.openSlot("1")` in Luau). It hands out stores; a context with
    // no run saves (an editor tool) gets invalid ones, which read every fallback and write nothing.
    class SavesFacade final : public Object
    {
        RTTI_OBJECT(SavesFacade, Object)
    public:
        [[nodiscard]] static RunSaves* Resolve() { return script::CurrentService<RunSaves>(); }

        [[nodiscard]] static SaveStoreHandle global();
        [[nodiscard]] static SaveStoreHandle openSlot(core::String name);
        [[nodiscard]] static SaveStoreHandle openSlot(core::String name, SlotWrites writes);
        [[nodiscard]] static SaveStoreHandle readSlot(core::String name);
        [[nodiscard]] static SaveStoreHandle openedSlot();
        static void closeSlot();
        [[nodiscard]] static core::Array<core::String> slots();
        [[nodiscard]] static bool hasSlot(core::String name);
        static bool deleteSlot(core::String name);
        static bool copySlot(core::String from, core::String to);
        // Whose slots the slot calls reach (RunSaves::SetPlayer): the game's key for the player, ""
        // for the slots outside any player. False, and the player as it was, when refused.
        static bool setPlayer(core::String player);
        [[nodiscard]] static core::String player();
        [[nodiscard]] static core::Array<core::String> players();
        static bool deletePlayer(core::String player);
        static bool copySlotFromPlayer(core::String fromPlayer, core::String from, core::String to);
        // When the slot was last saved, in Unix seconds (Time.unixNow's clock); 0 when it was never
        // saved or there is none.
        [[nodiscard]] static f64 slotTime(core::String name);
        // Writes every store that changed, but a slot written at its save points (its own flush).
        static bool flush();
    };

    // Registers the `Saves` facade, the `SaveStore` value and `SlotWrites` (and the save sections'
    // types, which reading a save file needs). Idempotent; the run domain calls it with the run
    // facade.
    void RegisterSaveScriptFacade();
}
