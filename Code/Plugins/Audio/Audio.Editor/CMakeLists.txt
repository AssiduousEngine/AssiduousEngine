# Audio.Editor (Plugins::Audio.Editor) - `editor.audio`: the audio pages on the GUI (the clip's
# audition page, the sound cue page, the bus layout page), the sound file import preview, the clip
# thumbnails and the editor's game-audio preference.
util_add_plugin_part()
target_link_libraries(${PLUGIN_PART}
    PUBLIC Foundation::Core Foundation::Content Foundation::Runtime.Client Foundation::GUI Foundation::GUI.Toolkit
           Foundation::Image Foundation::Image.IO Foundation::VFS
           Editor::Core Editor::App Foundation::Settings Foundation::Runtime Foundation::Policy)
target_sources(${PLUGIN_PART}
    PRIVATE
        AudioEditor.cpp # the part's entry
        AudioClipPageImpl.cpp SoundCuePageImpl.cpp BusLayoutPageImpl.cpp SoundFilePreviewImpl.cpp
    PUBLIC
        FILE_SET editor_audio_modules TYPE CXX_MODULES FILES
            AudioClipPage.cppm Audition.cppm WaveformView.cppm SoundCuePage.cppm BusLayoutModel.cppm BusLayoutPage.cppm
            AudioClipThumbnailGenerator.cppm SoundFilePreview.cppm
            GameAudioSettings.cppm) # the editor's "Game audio" preference
