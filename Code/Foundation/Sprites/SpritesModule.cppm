// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// foundation.sprites - a sprite sheet's frames and clips.
//
// A frame is a named rectangle of a sheet, trimmed and turned as a packer stores it; a clip is a
// named run of frames played at a steady rate, once or looping, with events at some of its frames.
// SpriteClipClock says which frame a clip shows at a time and which events a stretch of play
// passes, pure, so an animator, an editor's preview and a test agree. SpriteFrameQuad is the quad a
// frame draws as. CocosSpriteSheet reads a cocos2d sheet's property list (formats 0 to 3), through
// ReadPropertyList, which reads any XML property list into JSON values.

module;
#include "Core/Prelude.h"

export module foundation.sprites;

import foundation.core;
import foundation.json;

using namespace foundation::core;

export namespace foundation::sprites
{
    /// One named picture on a sheet. Its rectangle is where it lies on the sheet in pixels, top left
    /// origin, and its width and height are the picture's own; a rotated frame is stored turned a
    /// quarter clockwise, so it covers height by width on the sheet. A trimmed frame lost its
    /// transparent border: its source size is the picture before trimming, and its offset is how far
    /// the kept rectangle's centre lies from the source's centre, in pixels with y up.
    struct SpriteFrame
    {
        String name;
        i32 x = 0;
        i32 y = 0;
        i32 width = 0;
        i32 height = 0;
        Float2 offset{0.0f, 0.0f}; // the kept rectangle's centre from the untrimmed picture's, y up
        i32 sourceWidth = 0;
        i32 sourceHeight = 0;
        bool rotated = false; // stored turned a quarter clockwise on the sheet
    };

    /// A name a clip raises as it shows one of its frames.
    struct SpriteClipEvent
    {
        i32 frame = 0; // the clip's frame, from nought, as it comes on screen
        String name;
    };

    /// A named run of a sheet's frames, each held for the same time, played once or round and
    /// round, with events at some of its frames.
    struct SpriteClip
    {
        String name;
        Array<String> frames; // the sheet's frame names, in the order they play
        f32 secondsPerFrame = 0.1f;
        bool loop = true;
        Array<SpriteClipEvent> events;

        /// One pass through every frame.
        [[nodiscard]] f32 Duration() const noexcept;

        /// The names in `frameNames` that start with `prefix` and end, before any extension, in a
        /// number, ordered by that number: walk_0, walk_1 ... walk_10 rather than as text sorts
        /// them. A name with no number after the prefix sorts first, by its text.
        static void FramesWithPrefix(Span<const String> frameNames, StringView prefix, Array<String>& outFrames);
    };

    /// A sheet's frames as an asset stores them. A text format writes every field of an object on a
    /// line of its own, some 450 bytes a frame, and a sheet holds hundreds; so in text each frame
    /// is one line:
    ///
    ///     x y width height flags [offsetX offsetY sourceWidth sourceHeight] name
    ///
    /// `flags` is always there, `-`, `r` (rotated), `t` (trimmed) or `rt`, so no name can read as a
    /// flag. The four trim numbers follow only a `t`. The name is everything after the one space
    /// that follows the last number, spaces at either end kept. A binary format stores the frames'
    /// fields in order, as any array of frames.
    struct SpriteFrameList
    {
        Array<SpriteFrame> items;

        /// One frame's line.
        [[nodiscard]] static String Format(const SpriteFrame& frame);

        /// Reads one frame's line; false for one that is not in the form.
        [[nodiscard]] static bool TryParse(StringView line, SpriteFrame& outFrame);

        /// Whether a frame's trim must be stored: its offset is not nought or its source size is
        /// not its own, so an offset on a frame of full size is kept too.
        [[nodiscard]] static bool IsTrimmed(const SpriteFrame& frame) noexcept;
    };

    void Serialize(ISerializer& ar, SpriteFrame& frame);
    void Serialize(ISerializer& ar, SpriteFrameList& frames);
    void Serialize(ISerializer& ar, SpriteClipEvent& clipEvent);
    void Serialize(ISerializer& ar, SpriteClip& clip);

    /// Which frame a clip shows at a time from its start, and which of its events a stretch of
    /// play passes.
    class SpriteClipClock
    {
    public:
        /// The frame, from nought, the clip shows `time` seconds in: round and round for a looping
        /// clip, and held on its last for one played once, which has `outEnded` from its duration
        /// on. Minus one for a clip with no frames.
        [[nodiscard]] static i32 FrameAt(const SpriteClip& clip, f32 time, bool& outEnded) noexcept;

        /// Adds to `outEvents` the clip's events whose frames come on screen in [from, to): a
        /// frame's event at its start, so the first stretch from nought raises the first frame's,
        /// and each pass of a looping clip raises its events again.
        static void EventsBetween(const SpriteClip& clip, f32 from, f32 to, Array<const SpriteClipEvent*>& outEvents);
    };

    /// What a frame draws as: a quad of `size` world units whose centre lies `offset` from the
    /// entity along the quad's right and up, and the part of the sheet it samples, as an origin
    /// and an extent in nought to one with v down. `rotated` says the sheet holds the picture
    /// turned a quarter clockwise, which the sampling turns back.
    struct SpriteFrameQuad
    {
        Float2 size{0.0f, 0.0f};
        Float2 offset{0.0f, 0.0f};
        Float4 uvRect{0.0f, 0.0f, 0.0f, 0.0f};
        bool rotated = false;

        /// A frame of a `sheetWidth` by `sheetHeight` sheet at `pixelsPerUnit`, scaled by
        /// `scale`, with the entity at `pivot` of the untrimmed picture: (0, 0) its bottom left,
        /// (0.5, 0) its bottom centre. A trimmed frame's quad covers only what was kept, placed
        /// where it lay in the picture, so the entity stays at the same point of every frame of a
        /// clip.
        [[nodiscard]] static SpriteFrameQuad Of(const SpriteFrame& frame, i32 sheetWidth, i32 sheetHeight, f32 pixelsPerUnit,
                                                Float2 pivot, Float2 scale) noexcept;

        /// A whole picture of `size` world units, with the entity at `pivot` of it.
        [[nodiscard]] static Float2 PivotOffset(Float2 size, Float2 pivot) noexcept;
    };

    /// An XML property list read into JSON values: a dict an object (its keys in the document's
    /// order), an array an array, a string a string, an integer or a real a number, true and false
    /// a bool. A date reads as its text and data as its base64 text, which no reader here needs
    /// decoded. False for text that is not XML or not a property list. The binary property list is
    /// not read: the files this serves (cocos2d sprite sheets and particle systems) are XML. The
    /// document is parsed with `allocator`.
    [[nodiscard]] bool ReadPropertyList(IAllocator& allocator, StringView text, foundation::json::JsonValue& outRoot);

    /// A cocos2d sprite sheet as its property list describes it: the texture file it names, the
    /// sheet's size, and its frames ordered by name.
    struct CocosSpriteSheet
    {
        String textureFileName; // as the list names it, relative to the list's folder; empty when none
        i32 width = 0;          // nought when the list does not say
        i32 height = 0;
        Array<SpriteFrame> frames;

        /// Whether `text` is a sprite sheet's property list: a dictionary with a frames dictionary,
        /// which a particle system's list does not have.
        [[nodiscard]] static bool IsSpriteSheet(IAllocator& allocator, StringView text);

        /// Reads a sheet's property list, in any of the four frame layouts (format nought to
        /// three). Fails with InvalidArgument for text that is not a sprite sheet or has a frame
        /// without its rectangle, and NotSupported for a layout it does not know.
        [[nodiscard]] static Result<CocosSpriteSheet> Read(IAllocator& allocator, StringView text);
    };

    /// Registers the frame, clip and clip event's reflection (an inspector and an agent read them).
    /// Idempotent.
    void RegisterSpriteTypes();
}
