# Player - the generic game runner (the engine, the project's content and its game script,
# and the engine's plugins a project may enable).
#
# One runner (PlayerApplication.h), two entry points: Main.cpp on desktop (SDL shell, a device,
# the blocking runner, CLI args) and WebMain.cpp in the browser (web shell, WebGPU, the rAF
# runner, the dist fetched into the virtual FS at startup). The engine, resource and script
# libraries are shared.

# The AssiduousEngine logo baked into every player as its SVG text (EmbeddedEngineLogo.h): the
# default loading screen shows it when a game names no loading document.
set(_engine_logo_svg "${CMAKE_SOURCE_DIR}/Data/Branding/assiduous-logo.svg")
set(_engine_logo_src "${CMAKE_CURRENT_BINARY_DIR}/EmbeddedEngineLogo.cpp")
add_custom_command(
    OUTPUT "${_engine_logo_src}"
    COMMAND ${CMAKE_COMMAND}
        -DIN=${_engine_logo_svg}
        -DOUT=${_engine_logo_src}
        -DSYMBOL=g_embeddedEngineLogo
        -P ${CMAKE_SOURCE_DIR}/cmake/EmbedBinary.cmake
    DEPENDS "${_engine_logo_svg}" "${CMAKE_SOURCE_DIR}/cmake/EmbedBinary.cmake"
    COMMENT "Embedding the engine logo")

if(EMSCRIPTEN)

    # --- Browser player: WebMain.cpp and the web platform trio ---
    # One link list, two players: Player is the reusable template (no project code);
    # GamePlayer (below, only when a project's packages are added) compiles them in.
    # Browsers have no dlopen, so a project's own code on the web exists only in that player.
    set(_web_player_libs
        Foundation::Core
        Foundation::Runtime Foundation::Runtime.Client Foundation::Runtime.Web Engine::DefaultApp
        Foundation::Shell.Web Foundation::Shell Foundation::Graphics Foundation::Graphics.Gpu
        Engine::Scene Foundation::Scene.Resource
        Engine::Render Engine::Animation
        Foundation::Resource Foundation::Geometry.Resource Foundation::Materials.Resource Foundation::Texture.Resource
        Foundation::Animation.Resource Foundation::Image.Resource
        Foundation::Fonts Foundation::Fonts.Resource
        Foundation::Model.Resource
        Foundation::Script
        Foundation::Input Foundation::Input.Resource Engine::Input
        Engine::Project Foundation::VFS.Pak Foundation::Content Foundation::VFS Foundation::Xml.Serialization)

    add_executable(Player WebMain.cpp "${_engine_logo_src}")
    target_link_libraries(Player PRIVATE ${_web_player_libs})
    util_link_plugins(Player ROLE player PLUGINS ${UTIL_HOST_PLUGINS}) # what a project may enable

    # No content is baked into this binary: the player fetches player.xml and Content.pak (the
    # export output) and shaders.dpak (the export-cooked WGSL engine pack) from the serving folder
    # at startup (WebMain.cpp, synchronous under ASYNCIFY). That makes the build a reusable export
    # template (export any project, drop its files beside the player, serve, browse), and the web
    # build needs neither a native cook tool nor a pre-exported dist to configure.

    # Full-window canvas shell, the player's own (shipping-facing: <title>Player</title>, its
    # <canvas id=canvas> matches WebShell's default selector; DPR-aware resize drives the swapchain).
    set(_web_shell "${CMAKE_CURRENT_SOURCE_DIR}/shell.html")
    set_source_files_properties(WebMain.cpp PROPERTIES OBJECT_DEPENDS "${_web_shell}")
    target_link_options(Player PRIVATE
        "--shell-file=${_web_shell}"
        "-sASYNCIFY"               # device bring-up and per-frame GPU fence waits yield to the browser
        "-sASYNCIFY_STACK_SIZE=1048576" # the deep render-frame pump overflows the 4KB default
        "-lwebsocket.js"           # Net.WebSocket's INTERFACE option does not cross static
                                   # private deps ($<LINK_ONLY>), so restate it here
        "-lidbfs.js"               # saves outlive the page: IndexedDB under the user data directory
    )
    set_target_properties(Player PROPERTIES SUFFIX ".html")

    # The project's web player: its packages compiled in (the root CMakeLists links them through
    # util_add_project_plugins, once they are added).
    if(ENGINE_PROJECT_PLUGINS OR ENGINE_GAME_PLAYER)
        add_executable(GamePlayer WebMain.cpp "${_engine_logo_src}")
        target_link_libraries(GamePlayer PRIVATE ${_web_player_libs})
        target_link_options(GamePlayer PRIVATE
            "--shell-file=${_web_shell}"
            "-sASYNCIFY"
            "-sASYNCIFY_STACK_SIZE=1048576"
            "-lwebsocket.js"
            "-lidbfs.js")
        set_source_files_properties(WebMain.cpp PROPERTIES OBJECT_DEPENDS "${_web_shell}")
        # Its own basename (emscripten bakes the .js name into the .html and the .wasm name
        # into the .js, so the trio stays self-consistent as GamePlayer.*; it cannot
        # reuse the template's name, since both targets live in one build).
        set_target_properties(GamePlayer PROPERTIES SUFFIX ".html")
    endif()

    # Stage serve.py (a static server with COOP/COEP, the wasm MIME type and no-store) beside the output, and emit
    # the runtime-libs manifest the export template machinery reads: `--template create <this build
    # dir> --install` packages the player page and these sidecars as an importable "Web" template.
    set(_web_out_dir "$<TARGET_FILE_DIR:Player>")
    # The loading card's logo (shell.html) rides beside the page as well.
    add_custom_command(TARGET Player POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/serve.py" "${_web_out_dir}/serve.py"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                "${_engine_logo_svg}" "${_web_out_dir}/assiduous-logo.svg"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                "${BUILDSYSTEM_NOTICES_FILE}" "${_web_out_dir}/THIRD-PARTY-NOTICES.txt"
        COMMENT "Player(web): staging serve.py, the logo and the third-party notices"
        VERBATIM)
    file(GENERATE OUTPUT "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/Player.runtime-libs"
         CONTENT "Player.js\nPlayer.wasm\nserve.py\nassiduous-logo.svg\nTHIRD-PARTY-NOTICES.txt\n")

else()

    # --- Desktop player: the launcher as a library ---
    # The whole boot is Player.Main, a static lib in every mode because it carries the
    # main logic, not engine state. Both players are a thin stub calling PlayerMain, each with
    # its own generated plugin registry (the project's player linking the project's packages),
    # which is why it is not a util_add_engine_library.
    add_library(Player.Main STATIC)
    target_sources(Player.Main
        PUBLIC FILE_SET player_main_modules TYPE CXX_MODULES FILES PlayerMain.cppm
        PRIVATE PlayerMain.cpp "${_engine_logo_src}")
    target_link_libraries(Player.Main PRIVATE
        Foundation::Core
        Foundation::Runtime Foundation::Runtime.Client Foundation::Runtime.Desktop Engine::DefaultApp
        Foundation::Shell.SDL3 Foundation::Shell Foundation::Graphics Foundation::Graphics.Gpu
        Engine::Scene Foundation::Scene.Resource
        Engine::Render Engine::Animation
        Foundation::Resource Foundation::Geometry.Resource Foundation::Materials.Resource Foundation::Texture.Resource
        Foundation::Animation.Resource Foundation::Image.Resource
        Foundation::Fonts Foundation::Fonts.Resource
        Foundation::Model.Resource
        Foundation::Script
        Foundation::Input Foundation::Input.Resource Engine::Input
        Engine::Project Foundation::VFS.Pak Foundation::Content Foundation::VFS Foundation::Xml.Serialization)

    # Its interface names the mounts a host may give (PlayerMounts), so its users see those modules.
    target_link_libraries(Player.Main PUBLIC Foundation::Core Foundation::VFS Foundation::VFS.Pak)

    # On Android the player is the library the app's activity loads (SDL's Java glue calls its
    # SDL_main), and it reads the game and the engine's data from the app's APK.
    if(ANDROID)
        add_library(Player SHARED AndroidMain.cpp)
        target_link_libraries(Player PRIVATE Player.Main Foundation::VFS.Zip Foundation::Policy)
    else()
        add_executable(Player Main.cpp)
        target_link_libraries(Player PRIVATE Player.Main Foundation::Policy)
    endif()
    util_link_plugins(Player ROLE player PLUGINS ${UTIL_HOST_PLUGINS}) # what a project may enable

    # The project's player, when a project's packages are added to this build (ENGINE_PROJECT_PLUGINS,
    # which the exporter sets and which works by hand too): the same launcher, with the packages
    # linked through the generated registry, which the root CMakeLists adds once they are added.
    # On Android it is the library the app loads, as Player is there; the export stages it with
    # the template's app.
    if(ENGINE_PROJECT_PLUGINS OR ENGINE_GAME_PLAYER)
        if(ANDROID)
            add_library(GamePlayer SHARED AndroidMain.cpp)
            target_link_libraries(GamePlayer PRIVATE Player.Main Foundation::VFS.Zip Foundation::Policy)
        else()
            add_executable(GamePlayer Main.cpp)
            target_link_libraries(GamePlayer PRIVATE Player.Main Foundation::Policy)
            util_copy_runtime_deps(GamePlayer EXTRA ${BUILDSYSTEM_WGPU_LIB} ${BUILDSYSTEM_NOTICES_FILE})
        endif()
        if(UNIX AND NOT APPLE AND NOT ANDROID)
            set_property(TARGET GamePlayer APPEND PROPERTY BUILD_RPATH "$ORIGIN")
            set_property(TARGET GamePlayer PROPERTY INSTALL_RPATH "$ORIGIN")
        endif()
    endif()

    # Stage the player's runtime deps beside it and emit Player.runtime-libs (the export
    # host-template reads that list for its sidecars). SDL3 links statically in a static engine
    # build (no DLL to stage) and shared under ENGINE_SHARED_LIBS, where TARGET_RUNTIME_DLLS
    # stages it like any other link dependency.
    # wgpu-native is dlopen'd at runtime (--webgpu) and is not a link dependency, so it is staged
    # explicitly; on Linux, $ORIGIN on the player's RUNPATH lets the loader find it beside the exe
    # (Windows searches the exe dir for a bare DLL by default).
    # DXC is not staged: a player never compiles shaders. A dist renders from its cooked
    # shaders.dpak, and a dev player run from Bin/ finds the vendored compiler at
    # BUILDSYSTEM_DXC_PATH. Only the editor and the cook tools carry DXC (its glibc 2.38 floor would
    # also keep a template from ever running on an older system, the Steam Deck's).
    # The third-party notices ride along the same way (cmake/ThirdPartyNotices.cmake), so every
    # template and export carries them.
    # On Android the player's companions are the app's Gradle project and SDL's Java glue, staged
    # beside the library (cmake/StageAndroidProject.cmake) and listed in its runtime-libs, so an
    # Android export template carries the app it builds.
    if(ANDROID)
        add_custom_command(TARGET Player POST_BUILD
            COMMAND ${CMAKE_COMMAND}
                -DPROJECT_DIR=${CMAKE_CURRENT_SOURCE_DIR}/Android
                -DSDL_JAVA_DIR=${CMAKE_SOURCE_DIR}/ThirdParty/SDL3/android-project/app/src/main/java
                -DNOTICES=${BUILDSYSTEM_NOTICES_FILE}
                -DOUT_DIR=$<TARGET_FILE_DIR:Player>
                -DPLAYER=${BUILTIN_PLAYER_BASENAME}
                -P ${CMAKE_SOURCE_DIR}/cmake/StageAndroidProject.cmake
            VERBATIM
            COMMENT "Staging the Android app's Gradle project beside Player")
    else()
        util_copy_runtime_deps(Player EXTRA ${BUILDSYSTEM_WGPU_LIB} ${BUILDSYSTEM_NOTICES_FILE})
    endif()
    if(UNIX AND NOT APPLE AND NOT ANDROID)
        set_property(TARGET Player APPEND PROPERTY BUILD_RPATH "$ORIGIN")
        set_property(TARGET Player PROPERTY INSTALL_RPATH "$ORIGIN")
    endif()

endif()

set_target_properties(Player PROPERTIES OUTPUT_NAME ${BUILTIN_PLAYER_BASENAME})
