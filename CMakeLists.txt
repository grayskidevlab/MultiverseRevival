cmake_minimum_required(VERSION 3.20)
project(MultiverseRevival VERSION 1.0.0 LANGUAGES C CXX)

# Compile cache (2026-11-29): every worktree reuses files already compiled by another one (E:/mvr_ccache,
# base_dir = E:/). Off automatically when ccache isn't installed, and for console cross-builds.
find_program(MVR_CCACHE ccache)
if(MVR_CCACHE AND NOT CMAKE_CROSSCOMPILING AND NOT MVR_NO_CCACHE)
  # Build speed (Beta 5.5): the launcher sets two ccache options for this build only (the user's ccache.conf is untouched):
  #  - CCACHE_BASEDIR = this checkout: absolute paths under it are hashed relative to the compile's folder (build/), so
  #    a hit made in one worktree / build folder is a hit in every other (the config's base_dir is one fixed folder and
  #    misses whenever a checkout lives elsewhere);
  #  - CCACHE_SLOPPINESS = pch_defines,time_macros: lets ccache cache compiles that use the precompiled header below.
  set(MVR_CCACHE_LAUNCH ${CMAKE_COMMAND} -E env "CCACHE_BASEDIR=${CMAKE_SOURCE_DIR}"
      "CCACHE_SLOPPINESS=pch_defines,time_macros" ${MVR_CCACHE})
  set(CMAKE_C_COMPILER_LAUNCHER "${MVR_CCACHE_LAUNCH}")
  set(CMAKE_CXX_COMPILER_LAUNCHER "${MVR_CCACHE_LAUNCH}")
  set(SDL_CCACHE OFF CACHE BOOL "SDL would put its own plain ccache launcher over ours" FORCE)  # ours covers SDL too
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# --- Dependencies (downloaded into build/_deps, never committed; all pinned releases) ---
include(FetchContent)

set(SDL_SHARED OFF CACHE BOOL "" FORCE)
set(SDL_STATIC ON CACHE BOOL "" FORCE)
set(SDL_TEST OFF CACHE BOOL "" FORCE)
FetchContent_Declare(SDL2
    URL https://github.com/libsdl-org/SDL/releases/download/release-2.30.9/SDL2-2.30.9.tar.gz)
FetchContent_MakeAvailable(SDL2)

# SDL2_image with its built-in stb_image backend: PNG only, no external libs.
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(SDL2IMAGE_VENDORED OFF CACHE BOOL "" FORCE)
set(SDL2IMAGE_SAMPLES OFF CACHE BOOL "" FORCE)
set(SDL2IMAGE_TESTS OFF CACHE BOOL "" FORCE)
set(SDL2IMAGE_BACKEND_STB ON CACHE BOOL "" FORCE)
foreach(fmt AVIF BMP GIF JPG JXL LBM PCX PNM QOI SVG TGA TIF WEBP XCF XPM XV)
    set(SDL2IMAGE_${fmt} OFF CACHE BOOL "" FORCE)
endforeach()
set(SDL2IMAGE_PNG ON CACHE BOOL "" FORCE)
FetchContent_Declare(SDL2_image
    URL https://github.com/libsdl-org/SDL_image/releases/download/release-2.8.2/SDL2_image-2.8.2.tar.gz)
FetchContent_MakeAvailable(SDL2_image)

# SDL2_mixer with its built-in decoders only: WAV, OGG (stb_vorbis), MP3 (minimp3). No external libs.
set(SDL2MIXER_VENDORED OFF CACHE BOOL "" FORCE)
set(SDL2MIXER_SAMPLES OFF CACHE BOOL "" FORCE)
set(SDL2MIXER_INSTALL OFF CACHE BOOL "" FORCE)
set(SDL2MIXER_DEPS_SHARED OFF CACHE BOOL "" FORCE)
foreach(fmt CMD FLAC GME MOD MIDI OPUS WAVPACK)
    set(SDL2MIXER_${fmt} OFF CACHE BOOL "" FORCE)
endforeach()
set(SDL2MIXER_WAVE ON CACHE BOOL "" FORCE)
set(SDL2MIXER_VORBIS "STB" CACHE STRING "" FORCE)
set(SDL2MIXER_MP3 ON CACHE BOOL "" FORCE)
set(SDL2MIXER_MP3_MINIMP3 ON CACHE BOOL "" FORCE)
set(SDL2MIXER_MP3_MPG123 OFF CACHE BOOL "" FORCE)
FetchContent_Declare(SDL2_mixer
    URL https://github.com/libsdl-org/SDL_mixer/releases/download/release-2.8.0/SDL2_mixer-2.8.0.tar.gz)
FetchContent_MakeAvailable(SDL2_mixer)

# nlohmann/json: JSON + MessagePack (the game's "bJson" format).
FetchContent_Declare(json
    URL https://github.com/nlohmann/json/releases/download/v3.11.3/json.tar.xz)
FetchContent_MakeAvailable(json)

# miniz: zlib inflate for compressed TileData.
FetchContent_Declare(miniz
    URL https://github.com/richgel999/miniz/releases/download/3.0.2/miniz-3.0.2.zip)
FetchContent_GetProperties(miniz)
if(NOT miniz_POPULATED)
    FetchContent_Populate(miniz)
endif()
add_library(miniz STATIC ${miniz_SOURCE_DIR}/miniz.c)
target_include_directories(miniz PUBLIC ${miniz_SOURCE_DIR})

# --- Engine: reusable code ---
add_library(mvr_engine STATIC
    engine/audio/Audio.cpp
    engine/audio/MidiSynth.cpp
    engine/audio/MusicLibrary.cpp
    engine/audio/NoteSynth.cpp
    engine/audio/SoundLibrary.cpp
    engine/core/GameLoop.cpp
    engine/platform/Window.cpp 
    engine/platform/GamePad.cpp
    engine/platform/TouchControls.cpp
    engine/platform/FileDialog.cpp
    engine/platform/Vfs.cpp
    engine/platform/Relaunch.cpp
    engine/net/Http.cpp
    engine/net/HttpWire.cpp
    engine/net/HttpSockets.cpp
    engine/net/HttpAndroid.cpp
    engine/net/HttpWiiU.cpp
    engine/assets/Codec.cpp
    engine/assets/Level.cpp
    engine/assets/LevelWriter.cpp
    engine/assets/OriginalCompat.cpp
    engine/assets/GroundAutoTile.cpp
    engine/assets/SlopeArt.cpp
    engine/assets/Sprite.cpp
    engine/assets/StyleCatalog.cpp
    engine/assets/Theme.cpp
    engine/render/TextureCache.cpp
    engine/render/PipeGen.cpp
    engine/render/TexturePrefetch.cpp
    engine/ui/BitmapFont.cpp
    engine/ui/TrueTypeFont.cpp
    engine/ui/UiKit.cpp
    engine/ui/Anim.cpp
    engine/ui/Kit.cpp
    engine/ui/Loading.cpp
    engine/ui/IconFont.cpp
)
target_include_directories(mvr_engine PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(mvr_engine PUBLIC SDL2::SDL2-static SDL2_image::SDL2_image-static SDL2_mixer::SDL2_mixer-static nlohmann_json::nlohmann_json miniz)
if(WIN32)
    target_link_libraries(mvr_engine PUBLIC comdlg32 winhttp ws2_32 shell32)  # shell32: CommandLineToArgvW (Relaunch)
elseif(APPLE)
    # The macOS SDK includes libcurl. Use the system library for HTTPS and its certificate store.
    target_sources(mvr_engine PRIVATE engine/net/HttpMac.cpp)
    target_link_libraries(mvr_engine PUBLIC curl)
endif()

# Precompiled header (Beta 5.5 build speed): the standard / SDL / json headers nearly every file pulls in, parsed once per
# target instead of once per file. Only third-party and standard headers: our own change all the time and would rebuild
# everything. mvr_game reuses the engine's; the app has its own (it adds a define). Off: -DMVR_NO_PCH=ON, and for console /
# Android cross-builds.
if(NOT MVR_NO_PCH AND NOT CMAKE_CROSSCOMPILING AND NOT ANDROID)
    set(MVR_PCH_HEADERS <algorithm> <array> <cmath> <cstdio> <cstdlib> <filesystem> <fstream> <functional> <map> <memory>
        <set> <sstream> <string> <vector> <SDL.h> <nlohmann/json.hpp>)
    target_precompile_headers(mvr_engine PRIVATE ${MVR_PCH_HEADERS})
endif()

# --- Game ---
add_library(mvr_game STATIC
    game/editor/Editor.cpp
    game/levels/OnlineStageService.cpp
    game/levels/NeoarcStageService.cpp
    game/levels/NeoarcImport.cpp
    game/levels/OnlineLevelStore.cpp
    game/levels/ClearReplay.cpp
    game/levels/ServerList.cpp
    game/states/ServerScreen.cpp
    game/update/UpdateCheck.cpp
    game/states/UpdateScreen.cpp
    game/editor/EditorCostumes.cpp
    game/editor/PixelArtEditor.cpp
    game/editor/EditorDock.cpp
    game/editor/EditorClearCondition.cpp
    game/editor/EditorShell.cpp
    game/editor/EditorInventory.cpp
    game/editor/EditorBot.cpp
    game/editor/LevelBot.cpp
    game/editor/EditorRibbon.cpp
    game/states/LevelViewerIcons.cpp
    game/editor/shell/DockLayout.cpp
    game/editor/shell/Hotbar.cpp
    game/editor/EditorLook.cpp
    game/editor/EditorContext.cpp
    game/editor/ObjectStatus.cpp
    game/editor/EditorTheme.cpp
    game/editor/PreviewHashes.cpp
    game/editor/EditorEnemyTemplate.cpp
    game/editor/EditorMusic.cpp
    game/editor/MusicPicker.cpp
    game/editor/PaletteData.cpp
    game/levels/LevelCode.cpp
    game/levels/LevelLibrary.cpp
    game/levels/VerifiedLevels.cpp
    game/levels/DesignFingerprint.cpp
    game/levels/StageRecords.cpp
    game/levels/ClearCondition.cpp
    game/levels/ImportOld.cpp
    game/levels/PlayModes.cpp
    game/levels/Adventure.cpp
    game/levels/Tutorial.cpp
    game/levels/WorldMap.cpp
    game/levels/MapShop.cpp
    game/levels/LevelThumbnails.cpp
    game/levels/StageService.cpp
    game/objects/BallNChain.cpp
    game/objects/BillBlaster.cpp
    game/objects/Blooper.cpp
    game/objects/BossBridge.cpp
    game/objects/Bowser.cpp
    game/objects/BgmArea.cpp
    game/objects/Boomerang.cpp
    game/objects/BoomerangBrothers.cpp
    game/objects/Bumper.cpp
    game/objects/ChainChomp.cpp
    game/objects/CustomEnemy.cpp
    game/objects/CheepCheep.cpp
    game/objects/Door.cpp
    game/objects/DryBone.cpp
    game/objects/Enemy.cpp
    game/objects/FireBar.cpp
    game/objects/Fireball.cpp
    game/objects/FireBrothers.cpp
    game/objects/Grinder.cpp
    game/objects/HammerBro.cpp
    game/objects/IceBrothers.cpp
    game/objects/Item.cpp
    game/objects/Lakitu.cpp
    game/objects/ObjectSprites.cpp
    game/objects/PixelArt.cpp
    game/objects/Podoboo.cpp
    game/objects/RotoDisc.cpp
    game/objects/SledgeBrothers.cpp
    game/objects/Snow.cpp
    game/objects/Spring.cpp
    game/objects/SpeechPoint.cpp
    game/objects/NoteBlock.cpp
    game/objects/Thwomp.cpp
    game/physics/TileCollision.cpp
    game/player/Costume.cpp
    game/player/Player.cpp
    game/player/PowerUp.cpp
    game/render/Backdrop.cpp
    game/render/Backdrop3D.cpp
    game/render/Backdrop3DGL.cpp
    game/states/LevelViewer.cpp
    game/states/LevelViewerBatch1.cpp
    game/states/LevelViewerDoors.cpp
    game/states/LevelViewerClearCondition.cpp
    game/states/LevelViewerBatch2.cpp
    game/states/LevelViewerBatch3.cpp
    game/states/LevelViewerCustomEnemy.cpp
    game/states/LevelViewerRoadmap.cpp
    game/states/RoadmapHub.cpp
    game/states/LevelViewerFinal.cpp
    game/states/LevelViewerPlatforms.cpp
    game/states/LevelViewerStyleHide.cpp
    game/states/LevelViewerNotes.cpp
    game/states/LevelViewerAbilities.cpp
    game/abilities/AbilityCards.cpp
    game/states/LevelViewerBlockTiles.cpp
    game/states/LevelViewerEffects.cpp
    game/states/LevelViewerOnOff.cpp
    game/states/LevelViewerObjects.cpp
    game/states/LevelViewerPowerUps.cpp
    game/states/LevelViewerBubbles.cpp
    game/states/LevelViewerHitboxes.cpp
    game/states/LevelViewerStages.cpp
    game/states/LevelViewerPreview.cpp
    game/states/LevelsHub.cpp
    game/states/PlayModeScreens.cpp
    game/states/AdventureScreens.cpp
    game/states/AdventureScreensClassic.cpp
    game/states/WorldMapScreen.cpp
    game/states/AvatarScreens.cpp
    game/states/GameConfig.cpp
    game/states/MenuScreens.cpp
    game/states/TitleScreen.cpp
    game/states/OptionsScreen.cpp
    game/states/KitDemo.cpp
    game/profile/Profile.cpp
    game/profile/Stats.cpp
    game/profile/Mailbox.cpp
    game/states/MailScreen.cpp
    game/states/StatsScreen.cpp
    game/states/ProfileHub.cpp
    game/profile/Shop.cpp
    game/profile/NameFilter.cpp
    game/profile/Presets.cpp
    game/profile/MessageComposer.cpp
    game/states/ShopScreen.cpp
    game/states/GalleryData.cpp
    game/states/GalleryScreen.cpp
    game/states/HelpContent.cpp
    game/states/HelpScreen.cpp
    game/states/MyLevelsScreen.cpp
    game/states/StageClearScreen.cpp
    game/states/MusicScreen.cpp
    game/states/SocialScreen.cpp
    game/profile/AvatarPresets.cpp
    game/states/StyleRules.cpp
    game/states/StyleUnsupported.cpp
    game/ui/Hud.cpp
    game/ui/RunBar.cpp
    game/ui/ClearConditionUi.cpp
    game/ui/OptionsPreview.cpp
    game/ui/StyleHud.cpp
    game/ui/Changelog.cpp
    game/ui/HeadlineFonts.cpp
    game/ui/MenuPane.cpp
    game/ui/TextPromptDialog.cpp
    game/ui/LevelText.cpp
    game/ui/MessageBox.cpp
    game/ui/DialogueBox.cpp
    game/ui/DialoguePacing.cpp
    game/ui/OnScreenKeyboard.cpp
    game/ui/SceneTransition.cpp
    game/ui/TitleLogos.cpp
)
target_link_libraries(mvr_game PUBLIC mvr_engine)
target_sources(mvr_game PRIVATE game/lan/Session.cpp game/lan/Coop.cpp game/lan/AudioLink.cpp)
if(WIN32)
    target_link_libraries(mvr_game PUBLIC iphlpapi)
endif()
if(NOT MVR_NO_PCH AND NOT CMAKE_CROSSCOMPILING AND NOT ANDROID)
    target_precompile_headers(mvr_game REUSE_FROM mvr_engine)
endif()

# --- App: the single executable (Play / Editor / Settings modes) ---
# The app: main() and game/screens/ (D1b, docs/screens_refactor.md; the 3DS / Wii U scripts glob game/**).
set(MVR_APP_SOURCES
    app/main.cpp
    game/screens/AppContext.cpp
    game/screens/AppFrame.cpp
    game/screens/AppInput.cpp
    game/screens/Boot.cpp
    game/screens/NoDataHelp.cpp
    game/screens/Display.cpp
    game/screens/LaunchArgs.cpp
    game/screens/ScreenFlags.cpp
    game/screens/Screens.cpp
    game/screens/Editor.cpp
    game/screens/Play.cpp
    game/screens/Pause.cpp
    game/screens/Confirm.cpp
    game/screens/Result.cpp
    game/screens/Intro.cpp
    game/screens/Title.cpp
    game/screens/PadScript.cpp
    game/screens/Levels.cpp
    game/screens/Map.cpp
    game/screens/Worlds.cpp
    game/screens/Adventure.cpp
    game/screens/Summary.cpp
    game/screens/Planet.cpp
    game/screens/Challenge.cpp
    game/screens/StagePack.cpp
    game/screens/Ask.cpp
    game/screens/Changelog.cpp
    game/screens/Name.cpp
    game/screens/PickIcon.cpp
    game/screens/Avatar.cpp
    game/screens/Profile.cpp
    game/screens/Options.cpp
    game/screens/Controls.cpp
    game/screens/Server.cpp
    game/screens/StageSelect.cpp
    game/screens/Update.cpp
    game/screens/Credits.cpp
    game/screens/Music.cpp
    game/screens/Social.cpp
    game/screens/Gallery.cpp
    game/screens/Shop.cpp
    game/screens/Screenshot.cpp
    game/screens/BugReport.cpp
    game/screens/Help.cpp
    game/screens/Mail.cpp
    game/screens/MyLevels.cpp
    game/screens/StageClear.cpp
)
if(ANDROID)
    # Android: SDLActivity loads libmain.so (platform/android, tools/build_android.ps1). SDL is linked in statically.
    add_library(MultiverseRevival SHARED ${MVR_APP_SOURCES})
    set_target_properties(MultiverseRevival PROPERTIES OUTPUT_NAME main)
    target_link_libraries(MultiverseRevival PRIVATE mvr_game android log GLESv2 OpenSLES)
else()
add_executable(MultiverseRevival ${MVR_APP_SOURCES})
endif()
# Use the user's locally supplied downloader icon when available.
if(WIN32 AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/recovery/data/branding/multiverse-revival.ico")
    enable_language(RC)
    target_sources(MultiverseRevival PRIVATE app/windows_icon.rc)
    target_include_directories(MultiverseRevival PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
endif()
# Windows file properties (product name, version, publisher): app/windows_version.rc from app/Version.h.
if(WIN32 AND NOT ANDROID)
    enable_language(RC)
    target_sources(MultiverseRevival PRIVATE app/windows_version.rc)
endif()
# Revival build number for the title footer: commit count + short hash at configure time (build.bat configures every build).
execute_process(COMMAND git rev-list --count HEAD WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    OUTPUT_VARIABLE MVR_BUILD_COUNT OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
execute_process(COMMAND git rev-parse --short HEAD WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    OUTPUT_VARIABLE MVR_BUILD_HASH OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
if(MVR_BUILD_COUNT)
    file(CONFIGURE OUTPUT ${CMAKE_BINARY_DIR}/generated/mvr_build.h
         CONTENT "#define MVR_BUILD \"${MVR_BUILD_COUNT} (${MVR_BUILD_HASH})\"
" @ONLY)
    target_include_directories(MultiverseRevival PRIVATE ${CMAKE_BINARY_DIR}/generated)
    target_compile_definitions(MultiverseRevival PRIVATE MVR_HAVE_BUILD_H)
endif()
if(NOT ANDROID)
    target_link_libraries(MultiverseRevival PRIVATE mvr_game SDL2::SDL2main)
endif()
if(NOT MVR_NO_PCH AND NOT CMAKE_CROSSCOMPILING AND NOT ANDROID)
    target_precompile_headers(MultiverseRevival PRIVATE ${MVR_PCH_HEADERS})
endif()
if(WIN32)
    set_target_properties(MultiverseRevival PROPERTIES WIN32_EXECUTABLE ON)
    if(MINGW)
        target_link_options(MultiverseRevival PRIVATE -static -static-libgcc -static-libstdc++)
    endif()
endif()
if(APPLE)
    # Keep the CMake bundle defaults and explain the LAN permission prompt on macOS.
    file(READ "${CMAKE_ROOT}/Modules/MacOSXBundleInfo.plist.in" MVR_PLIST)
    string(REPLACE "</dict>" "<key>NSLocalNetworkUsageDescription</key>
    <string>Find and play co-op games with players on your local network.</string>
</dict>" MVR_PLIST "${MVR_PLIST}")
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/Info.plist.in" "${MVR_PLIST}")
    set_target_properties(MultiverseRevival PROPERTIES MACOSX_BUNDLE ON
        MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_BINARY_DIR}/Info.plist.in")
endif()

if(ANDROID)
    return()  # the APK needs only libmain.so
endif()

# --- Tests (no window needed): build/mvr_tests ---
if(WIN32 OR APPLE OR CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_executable(mvr_lan_tests tests/lan_test.cpp)
    target_link_libraries(mvr_lan_tests PRIVATE mvr_game)
    if(MINGW)
        target_link_options(mvr_lan_tests PRIVATE -static -static-libgcc -static-libstdc++)
    endif()
endif()

add_executable(mvr_contact_tests tests/contact_test.cpp)
target_link_libraries(mvr_contact_tests PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_contact_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()
add_executable(mvr_tests tests/enemy_test.cpp)
target_link_libraries(mvr_tests PRIVATE mvr_game)
if(MINGW)
    target_link_options(mvr_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()
add_executable(mvr_item_tests tests/item_test.cpp)
target_link_libraries(mvr_item_tests PRIVATE mvr_game)
if(MINGW)
    target_link_options(mvr_item_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# UI kit motion (anim springs, tweens, stagger, sequences, Reduce motion) + accent contrast loop: build/mvr_anim_tests
add_executable(mvr_anim_tests tests/anim_test.cpp)
target_link_libraries(mvr_anim_tests PRIVATE mvr_game)
if(MINGW)
    target_link_options(mvr_anim_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Dialogue typewriter logic (pace, stops, hold / press, blips, emphasis): build/mvr_dialogue_tests
add_executable(mvr_dialogue_tests tests/dialogue_pacing_test.cpp)
target_link_libraries(mvr_dialogue_tests PRIVATE mvr_game)
if(MINGW)
    target_link_options(mvr_dialogue_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()
add_executable(mvr_ui_tests tests/ui_test.cpp)
target_link_libraries(mvr_ui_tests PRIVATE mvr_game)
if(MINGW)
    target_link_options(mvr_ui_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# UI preview: renders the HUD + a sample menu to build/ui_preview.png (needs the game data folder).
add_executable(mvr_ui_preview tests/ui_preview.cpp)
target_link_libraries(mvr_ui_preview PRIVATE mvr_game)
if(MINGW)
    target_link_options(mvr_ui_preview PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Known pack-art fixes table (engine/assets/PackArtFixes.h): build/mvr_pack_art_fix_tests (no data needed)
add_executable(mvr_pack_art_fix_tests tests/pack_art_fixes_test.cpp)
target_include_directories(mvr_pack_art_fix_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
if(MINGW)
    target_link_options(mvr_pack_art_fix_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Per-style HUD snapshot test (Beta 5): every style's HUD, Per game and Multiverse, + contact sheets.
add_executable(mvr_hud_style_tests tests/hud_style_test.cpp)
target_link_libraries(mvr_hud_style_tests PRIVATE mvr_game)
if(MINGW)
    target_link_options(mvr_hud_style_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Open in Editor: marked MyLevels copies, the design fingerprint (docs/server_protocol.md section 6): build/mvr_open_in_editor_tests
add_executable(mvr_open_in_editor_tests tests/open_in_editor_test.cpp)
target_link_libraries(mvr_open_in_editor_tests PRIVATE mvr_game)
if(MINGW)
    target_link_options(mvr_open_in_editor_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()
add_executable(mvr_loading_tests tests/loading_test.cpp)
target_link_libraries(mvr_loading_tests PRIVATE mvr_game)
if(MINGW)
    target_link_options(mvr_loading_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# b55 proof shots (loading spinner panels, platform grow-in strips, talk prompt fade): build/mvr_b55_proof <out> <game data folder>...
add_executable(mvr_b55_proof tests/b55_proof.cpp)
target_link_libraries(mvr_b55_proof PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_b55_proof PRIVATE -static -static-libgcc -static-libstdc++)
endif()
add_executable(mvr_menu_tests tests/menu_test.cpp)
target_link_libraries(mvr_menu_tests PRIVATE mvr_game)
if(MINGW)
    target_link_options(mvr_menu_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Renders each menu screen to a BMP for eyeballing (needs the original Resources/Sprite).
# UI kit preview (D1): Options + the kit demo rendered offscreen at 720p / 1080p / 400x240: build/mvr_kit_preview <Resources/Sprite> <out>
# Options over a real stage (the LIVE PREVIEW): build/mvr_options_preview <Resources/Sprite> <out> <data folders...>
add_executable(mvr_options_preview tests/options_preview.cpp)
target_link_libraries(mvr_options_preview PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_options_preview PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Stage Pack / Challenge / Planet / Summary / Workshop over a real stage (D13 group C): build/mvr_playmode_preview <Resources/Sprite> <out> <data folders...>
add_executable(mvr_playmode_preview tests/playmode_preview.cpp)
target_link_libraries(mvr_playmode_preview PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_playmode_preview PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Levels hub (D13) rendered offscreen: build/mvr_levels_preview <Resources/Sprite> <out> <data folders...>
add_executable(mvr_levels_preview tests/levels_preview.cpp)
target_link_libraries(mvr_levels_preview PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_levels_preview PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# D13 group D (Adventure save files, Select World, tip pop-up, world map) to PNG at 720p / 1080p / 400x240:
# build/mvr_d13_menus_d_preview <game data folder> <out folder> [data/ours folders]
add_executable(mvr_d13_menus_d_preview tests/d13_menus_d_preview.cpp)
target_link_libraries(mvr_d13_menus_d_preview PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_d13_menus_d_preview PRIVATE -static -static-libgcc -static-libstdc++)
endif()
add_executable(mvr_kit_preview tests/kit_preview.cpp)
target_link_libraries(mvr_kit_preview PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_kit_preview PRIVATE -static -static-libgcc -static-libstdc++)
endif()
add_executable(mvr_title_preview tests/title_preview.cpp)
target_link_libraries(mvr_title_preview PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_title_preview PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# D13 group A screens (credits, stage select, confirm, controls, update, server, what's new): build/mvr_d13a_preview <Resources/Sprite> <out> <data/ours>
add_executable(mvr_d13a_preview tests/d13a_preview.cpp)
target_link_libraries(mvr_d13a_preview PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_d13a_preview PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# The shared on-screen keyboard with three prompt sets side by side (keyboard, Xbox, PlayStation): build/mvr_prompt_preview
add_executable(mvr_prompt_preview tests/prompt_preview.cpp)
target_link_libraries(mvr_prompt_preview PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_prompt_preview PRIVATE -static -static-libgcc -static-libstdc++)
endif()
add_executable(mvr_menu_preview tests/menu_preview.cpp)
target_link_libraries(mvr_menu_preview PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_menu_preview PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Level writer vs the original files: build/mvr_level_writer_tests <game data folder>
add_executable(mvr_level_writer_tests tests/level_writer_test.cpp)
target_link_libraries(mvr_level_writer_tests PRIVATE mvr_engine)
if(MINGW)
    target_link_options(mvr_level_writer_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# Level share codes: build/mvr_levelcode_tests <game data folder> [more]
add_executable(mvr_levelcode_tests tests/levelcode_test.cpp)
target_link_libraries(mvr_levelcode_tests PRIVATE mvr_game)
if(MINGW)
    target_link_options(mvr_levelcode_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# Online level service against a real local server/run.py: build/mvr_online_tests
add_executable(mvr_online_tests tests/online_service_test.cpp)
target_link_libraries(mvr_online_tests PRIVATE mvr_game)
if(MINGW)
    target_link_options(mvr_online_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# Clear check replay determinism: build/mvr_clear_tests <game data folder> [more]
add_executable(mvr_clear_tests tests/clear_replay_test.cpp)
target_link_libraries(mvr_clear_tests PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_clear_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# HTTP layer (engine/net): shared wire code + socket backend vs WinHTTP: build/mvr_http_tests
add_executable(mvr_http_tests tests/http_backend_test.cpp)
target_link_libraries(mvr_http_tests PRIVATE mvr_engine)
if(MINGW)
    target_link_options(mvr_http_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# Update check: version order, link rules, parsing, and a real local /version.json: build/mvr_update_tests
add_executable(mvr_update_tests tests/update_check_test.cpp)
target_link_libraries(mvr_update_tests PRIVATE mvr_game)
if(MINGW)
    target_link_options(mvr_update_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# Level display names: build/mvr_level_names_tests <game data folder> [more]
add_executable(mvr_level_names_tests tests/level_names_test.cpp)
target_link_libraries(mvr_level_names_tests PRIVATE mvr_game)
if(MINGW)
    target_link_options(mvr_level_names_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# Server list and address rules: build/mvr_server_list_tests
add_executable(mvr_server_list_tests tests/server_list_test.cpp)
target_link_libraries(mvr_server_list_tests PRIVATE mvr_game)
if(MINGW)
    target_link_options(mvr_server_list_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# Slope test level generator + round-trip check: build/mvr_slope_level [out]
add_executable(mvr_slope_level tests/slope_level_test.cpp)
target_link_libraries(mvr_slope_level PRIVATE mvr_game)
if(MINGW)
    target_link_options(mvr_slope_level PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# Pixel art editor: encode / decode round trip, pencil, fill, flip, undo, level save round trip (no window):
# build/mvr_pixelart_editor_tests <game data folder>
add_executable(mvr_pixelart_editor_tests tests/pixelart_editor_test.cpp)
target_link_libraries(mvr_pixelart_editor_tests PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_pixelart_editor_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# Local profile (R6, ours): name / flag / avatar JSON, clamping, config round trip and file save (temp folder only):
# build/mvr_profile_tests
add_executable(mvr_profile_tests tests/profile_test.cpp)
target_link_libraries(mvr_profile_tests PRIVATE mvr_game)
if(MINGW)
    target_link_options(mvr_profile_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# Profile stats (D3, ours): counters, JSON, config round trip, stats screen keys: build/mvr_stats_tests
add_executable(mvr_stats_tests tests/stats_test.cpp)
target_link_libraries(mvr_stats_tests PRIVATE mvr_game)
if(MINGW)
    target_link_options(mvr_stats_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# Custom Enemy template editor (data helpers, LevelWriter round trip, keys, preview): build/mvr_enemy_template_editor_tests <game data folder>
add_executable(mvr_enemy_template_editor_tests tests/enemy_template_editor_test.cpp)
target_link_libraries(mvr_enemy_template_editor_tests PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_enemy_template_editor_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# Editor driven by simulated input: build/mvr_editor_tests <game data folder> [more folders]
add_executable(mvr_editor_tests tests/editor_test.cpp)
target_link_libraries(mvr_editor_tests PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_editor_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Mystery Mushroom costumes: loader on every sheet, the pick rule, 2800 in play, editor picker; optional PNGs of Mario
# in costumes + the picker (original art: keep local): build/mvr_costume_tests <data folders...> [--shots <out folder>]
add_executable(mvr_costume_tests tests/costume_test.cpp)
target_link_libraries(mvr_costume_tests PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_costume_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Camera-relative pixel snapping of every world picture: build/mvr_pixel_snap_tests
add_executable(mvr_pixel_snap_tests tests/pixel_snap_test.cpp)
target_link_libraries(mvr_pixel_snap_tests PRIVATE mvr_game)
if(MINGW)
    target_link_options(mvr_pixel_snap_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Pictures over the GPU texture size limit (row 41, Android): shrunk sheets still draw the right rects: build/mvr_texture_limit_tests
add_executable(mvr_texture_limit_tests tests/texture_limit_test.cpp)
target_link_libraries(mvr_texture_limit_tests PRIVATE mvr_game)
if(MINGW)
    target_link_options(mvr_texture_limit_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Mario's hitbox per form, crouch and costume: build/mvr_hitbox_tests
add_executable(mvr_hitbox_tests tests/hitbox_test.cpp)
target_link_libraries(mvr_hitbox_tests PRIVATE mvr_game)
if(MINGW)
    target_link_options(mvr_hitbox_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# Mario's jump heights against the original's rules: build/mvr_physics_tests
add_executable(mvr_physics_tests tests/physics_test.cpp)
target_link_libraries(mvr_physics_tests PRIVATE mvr_game)
if(MINGW)
    target_link_options(mvr_physics_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Game pads: dead zone, names, pad bindings + config.json, Controls GAMEPAD tab, SDL virtual pad: build/mvr_gamepad_tests
add_executable(mvr_gamepad_tests tests/gamepad_test.cpp)
target_link_libraries(mvr_gamepad_tests PRIVATE mvr_game)
if(MINGW)
    target_link_options(mvr_gamepad_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Clear conditions (MM2-style goals): round trip, every kind, the goal blocked / allowed: build/mvr_clear_condition_tests
add_executable(mvr_clear_condition_tests tests/clear_condition_test.cpp)
target_link_libraries(mvr_clear_condition_tests PRIVATE mvr_game)
if(MINGW)
    target_link_options(mvr_clear_condition_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Atomic saves (tmp + flush + rename): config + level files never left empty: build/mvr_atomic_save_tests
add_executable(mvr_atomic_save_tests tests/atomic_save_test.cpp)
target_link_libraries(mvr_atomic_save_tests PRIVATE mvr_game)
if(MINGW)
    target_link_options(mvr_atomic_save_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Touch controls: d-pad zones, multi-touch, slides, release, overlay visibility (no window): build/mvr_touch_tests
add_executable(mvr_touch_tests tests/touch_test.cpp)
target_link_libraries(mvr_touch_tests PRIVATE mvr_engine)
if(MINGW)
    target_link_options(mvr_touch_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# The jukebox (title Music icon): track scan, navigation, play / pause / step, audio folders restored: build/mvr_jukebox_tests
add_executable(mvr_jukebox_tests tests/jukebox_test.cpp)
target_link_libraries(mvr_jukebox_tests PRIVATE mvr_game)
if(MINGW)
    target_link_options(mvr_jukebox_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# The jukebox to PNG over the real tracks: build/mvr_music_preview <out folder> <game data>...
add_executable(mvr_music_preview tests/music_preview.cpp)
target_link_libraries(mvr_music_preview PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_music_preview PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Presets + name moderation (pre-built messages as ids, the shared name filter, random names): build/mvr_presets_tests
add_executable(mvr_presets_tests tests/presets_test.cpp)
target_link_libraries(mvr_presets_tests PRIVATE mvr_game)
if(MINGW)
    target_link_options(mvr_presets_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Shop (title Shop icon): the catalogue, buying with coins, coupons, saving, the screen's tabs / keys / scrolling: build/mvr_shop_tests
add_executable(mvr_shop_tests tests/shop_test.cpp)
target_link_libraries(mvr_shop_tests PRIVATE mvr_game)
if(MINGW)
    target_link_options(mvr_shop_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Gallery (title Gallery icon): style / pack / screenshot scans, natural order, tabs, list scrolling, F12 file names: build/mvr_gallery_tests
add_executable(mvr_gallery_tests tests/gallery_test.cpp game/screens/Screenshot.cpp)  # screenshotFileName lives in the exe sources
target_link_libraries(mvr_gallery_tests PRIVATE mvr_game)
if(MINGW)
    target_link_options(mvr_gallery_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Help (title ? icon): pages from the real bindings, page keys, scrolling, the Options button: build/mvr_help_tests
add_executable(mvr_help_tests tests/help_test.cpp)
target_link_libraries(mvr_help_tests PRIVATE mvr_game)
if(MINGW)
    target_link_options(mvr_help_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Chat / Friends screens (title icon row): text + keys: build/mvr_social_tests
add_executable(mvr_social_tests tests/social_test.cpp)
target_link_libraries(mvr_social_tests PRIVATE mvr_game)
if(MINGW)
    target_link_options(mvr_social_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# The local inbox (title Mail icon): mails from the changelog, read / deleted state + save, the screen's keys: build/mvr_mail_tests
add_executable(mvr_mail_tests tests/mail_test.cpp)
target_link_libraries(mvr_mail_tests PRIVATE mvr_game)
if(MINGW)
    target_link_options(mvr_mail_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# The title icon row's new screens to PNG: build/mvr_social_preview <out folder> <game data>...
add_executable(mvr_social_preview tests/social_preview.cpp)
target_link_libraries(mvr_social_preview PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_social_preview PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Screen flags (D1b): every flag against the old screen lists of app/main.cpp (no window): build/mvr_screen_tests
add_executable(mvr_screen_tests tests/screen_flags_test.cpp game/screens/ScreenFlags.cpp)
target_include_directories(mvr_screen_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
if(MINGW)
    target_link_options(mvr_screen_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# Little-endian pack reads (engine/platform/LittleEndian.h; static_asserts also run in a devkitPPC compile): build/mvr_endian_tests
add_executable(mvr_endian_tests tests/endian_test.cpp)
target_include_directories(mvr_endian_tests PRIVATE ${CMAKE_SOURCE_DIR})
if(MINGW)
    target_link_options(mvr_endian_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Add-on packs over the main pak (Beta 5, Vfs mount stack): build/mvr_vfs_addon_tests (no data needed)
add_executable(mvr_vfs_addon_tests tests/vfs_addon_test.cpp)
target_link_libraries(mvr_vfs_addon_tests PRIVATE mvr_engine)
if(MINGW)
    target_link_options(mvr_vfs_addon_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Single-file build check (pack appended by tools/make_pack.py): build/mvr_vfs_check <single exe>
add_executable(mvr_vfs_check tests/vfs_check.cpp)
target_link_libraries(mvr_vfs_check PRIVATE mvr_game)
if(MINGW)
    target_link_options(mvr_vfs_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Audio without a device: .bgm loop points and sound / BGM lookup order: build/mvr_audio_tests
add_executable(mvr_audio_tests tests/audio_test.cpp)
target_link_libraries(mvr_audio_tests PRIVATE mvr_engine)
if(MINGW)
    target_link_options(mvr_audio_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Nothing that comes out of a block shows under it (every block content, ? block and brick, bump included):
# Every pipe with a destination can be entered: build/mvr_pipe_entry_test <data folders> --file <level>
add_executable(mvr_pipe_entry_test tests/pipe_entry_test.cpp)
target_link_libraries(mvr_pipe_entry_test PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_pipe_entry_test PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Which music each style x theme plays: build/mvr_bgm_sweep <out.tsv> [data folders]
add_executable(mvr_bgm_sweep tests/bgm_sweep.cpp)
target_link_libraries(mvr_bgm_sweep PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_bgm_sweep PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Mario never starts inside solid tiles: build/mvr_spawn_tests <game data folder> [more folders]
add_executable(mvr_spawn_tests tests/spawn_test.cpp)
target_link_libraries(mvr_spawn_tests PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_spawn_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# build/mvr_emerge_clip_tests <game data folder> [more folders]
add_executable(mvr_emerge_clip_tests tests/emerge_clip_test.cpp)
target_link_libraries(mvr_emerge_clip_tests PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_emerge_clip_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Enemies inside blocks (add-on MVREnemyBlock): save round trip + hit from below: build/mvr_enemy_block_tests <game data folder>
add_executable(mvr_enemy_block_tests tests/enemy_block_test.cpp)
target_link_libraries(mvr_enemy_block_tests PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_enemy_block_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Release gate: every palette object x style x theme, lists placeholder boxes / missing art / our stand-ins:
# build/mvr_placeholder_scan <out folder> <game data folder> [more folders] [--only <style>]
add_executable(mvr_placeholder_scan tests/placeholder_scan.cpp)
target_link_libraries(mvr_placeholder_scan PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_placeholder_scan PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Theme sweep: one sample level per style x theme -> PNGs + themes.json/js for site/themes.html:
# build/mvr_theme_sweep <out folder> <game data folder> [more folders] [--hd] [--only <style>]
add_executable(mvr_theme_sweep tests/theme_sweep.cpp)
target_link_libraries(mvr_theme_sweep PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_theme_sweep PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# SM64 style (ours): listed, power meter, no shrinking; skipped without the style's data folder (tools/build_sm64_style.py).
# build/mvr_sm64_style_tests <data folder>... [--shot <png>]
add_executable(mvr_sm64_style_tests tests/sm64_style_test.cpp)
target_link_libraries(mvr_sm64_style_tests PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_sm64_style_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Objects added around v7.8 (items + HP, Ice Bros, Ball 'N' Chain, Roto Disc, Grinder, Bumper, Snow, BGM Area,
# Speech Point): build/mvr_v78_tests
add_executable(mvr_v78_tests tests/v78_objects_test.cpp)
target_link_libraries(mvr_v78_tests PRIVATE mvr_game)
if(MINGW)
    target_link_options(mvr_v78_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# The last object ids missing from real levels (Vine item, Sky Exit, Frozen Ice, Loop Resetter, ...): build/mvr_final_tests
add_executable(mvr_final_tests tests/final_objects_test.cpp)
target_link_libraries(mvr_final_tests PRIVATE mvr_game)
if(MINGW)
    target_link_options(mvr_final_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# UI languages (engine/ui/Lang.h): folding, the data/ours/lang files, English fallback: build/mvr_lang_tests [repo dir]
add_executable(mvr_lang_tests tests/lang_test.cpp)
target_link_libraries(mvr_lang_tests PRIVATE mvr_game)
if(MINGW)
    target_link_options(mvr_lang_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# World-language text (engine/ui/TextShape.h): UTF-8, Arabic shaping, RTL order, CJK line breaks: build/mvr_text_shape_tests
add_executable(mvr_text_shape_tests tests/text_shape_test.cpp)
target_link_libraries(mvr_text_shape_tests PRIVATE mvr_game)
if(MINGW)
    target_link_options(mvr_text_shape_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# v7.8 objects in real levels: play each level that uses them, then a PNG next to each object (original art: keep local)
# build/mvr_v78_snapshot <out folder> <game data folder> [more folders]
add_executable(mvr_v78_snapshot tests/v78_snapshot.cpp)
target_link_libraries(mvr_v78_snapshot PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_v78_snapshot PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Every power-up form drawn in game: build/mvr_powerup_snapshot <out folder> <game data folder> [more folders]
add_executable(mvr_fall_camera_probe tests/fall_camera_probe.cpp)
target_link_libraries(mvr_fall_camera_probe PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_fall_camera_probe PRIVATE -static -static-libgcc -static-libstdc++)
endif()

add_executable(mvr_hitbox_snapshot tests/hitbox_snapshot.cpp)
target_link_libraries(mvr_hitbox_snapshot PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_hitbox_snapshot PRIVATE -static -static-libgcc -static-libstdc++)
endif()

add_executable(mvr_powerup_snapshot tests/powerup_snapshot.cpp)
target_link_libraries(mvr_powerup_snapshot PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_powerup_snapshot PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Batch 1 objects (Fire Bar, Podoboo, Thwomp, Dry Bone, Hammer Bro, Checkpoint, Vine, signs, 10/30/50 Coin):
# build/mvr_batch1_tests [game data folder ...] (the folders add the in-game checks)
add_executable(mvr_batch1_tests tests/batch1_objects_test.cpp)
target_link_libraries(mvr_batch1_tests PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_batch1_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Batch 1 objects in real levels: build/mvr_batch1_snapshot <out folder> <game data folder> [more folders]
add_executable(mvr_batch1_snapshot tests/batch1_snapshot.cpp)
target_link_libraries(mvr_batch1_snapshot PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_batch1_snapshot PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Batch 2 objects (Boss Bridge + Axe, Bowser, Bill Blaster, Chain Chomp, Princess, Goal Post, Spring, Trampoline, Wall,
# Water, Pixel Art): build/mvr_batch2_tests [game data folder ...] (the folders add the in-game checks)
add_executable(mvr_batch2_tests tests/batch2_objects_test.cpp)
target_link_libraries(mvr_batch2_tests PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_batch2_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Platforms (Semi Solid, River Bridge, Solid, Lift, Sky Lift): build/mvr_platforms_tests [game data folder ...]
add_executable(mvr_platforms_tests tests/platforms_test.cpp)
target_link_libraries(mvr_platforms_tests PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_platforms_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Options > Pixel grid / Frame rate: draw interpolation and Smooth never change the logic; no tile seams.
# build/mvr_smooth_tests [game data folder ...] [--shots <out folder>]
add_executable(mvr_smooth_tests tests/smooth_render_test.cpp)
target_link_libraries(mvr_smooth_tests PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_smooth_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# A8: Mario's whole-pixel screen X frame to frame, before vs after (build/mvr_jitter_probe <game data folder>)
add_executable(mvr_jitter_probe tests/pixel_jitter_probe.cpp)
target_link_libraries(mvr_jitter_probe PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_jitter_probe PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Platform art = palette icon (Anthony's rule): build/mvr_platicon_tests [data folders] [--styles a,b|all] [--out dir] [--level name]
add_executable(mvr_platicon_tests tests/platform_icon_test.cpp)
target_link_libraries(mvr_platicon_tests PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_platicon_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Platforms in real levels: build/mvr_platforms_snapshot <out folder> <game data folder> [more folders]
add_executable(mvr_platforms_snapshot tests/platforms_snapshot.cpp)
target_link_libraries(mvr_platforms_snapshot PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_platforms_snapshot PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Ability cards (stage AbilityFlag): build/mvr_ability_tests [game data folder ...]
add_executable(mvr_ability_tests tests/ability_flags_test.cpp)
target_link_libraries(mvr_ability_tests PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_ability_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Batch 3 objects (Enemy Generator, Grinder V1, Loop Handler, Loop Flag): build/mvr_batch3_tests [game data folder ...]
add_executable(mvr_batch3_tests tests/batch3_objects_test.cpp)
target_link_libraries(mvr_batch3_tests PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_batch3_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Yoshi in the play loop (pits, Piranha Plants, shells, run animation): build/mvr_batch3_yoshi_tests [game data folder ...] [--shots dir]
add_executable(mvr_batch3_yoshi_tests tests/yoshi_play_test.cpp)
target_link_libraries(mvr_batch3_yoshi_tests PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_batch3_yoshi_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Beta 6 bugs: default ability flags / Bubble Flower jump, Bubble Flower bubbles, Yoshi shells (hold, spit, red fire, blue,
# yellow): build/mvr_b6_yoshi_dj_tests [game data folder ...] [--shots dir]
add_executable(mvr_b6_yoshi_dj_tests tests/b6_yoshi_dj_test.cpp)
target_link_libraries(mvr_b6_yoshi_dj_tests PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_b6_yoshi_dj_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Yoshi in an SMB1 stage, one PNG: build/mvr_yoshi_smb1_snapshot <out png> <game data folder>...
add_executable(mvr_yoshi_smb1_snapshot tests/yoshi_smb1_snapshot.cpp)
target_link_libraries(mvr_yoshi_smb1_snapshot PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_yoshi_smb1_snapshot PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Note Block, Music Block, Marimba Block, Music Block Tuner: build/mvr_noteblock_tests [game data folder ...]
add_executable(mvr_noteblock_tests tests/noteblock_test.cpp)
target_link_libraries(mvr_noteblock_tests PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_noteblock_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Batch 2 objects in real levels: build/mvr_batch2_snapshot <out folder> <game data folder> [more folders]
add_executable(mvr_batch2_snapshot tests/batch2_snapshot.cpp)
target_link_libraries(mvr_batch2_snapshot PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_batch2_snapshot PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Slope art generated from the theme's own ground tiles (ours): unit tests, and contact sheets with --sheet <out> <data>...
add_executable(mvr_slope_art_tests tests/slope_art_test.cpp)
target_link_libraries(mvr_slope_art_tests PRIVATE mvr_engine)
if(MINGW)
    target_link_options(mvr_slope_art_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Music library: base64, Ogg loop tags, loop finder, MIDI + SoundFont render: build/mvr_music_tests
add_executable(mvr_music_tests tests/music_library_test.cpp)
target_link_libraries(mvr_music_tests PRIVATE mvr_engine SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_music_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Music picker look: build/mvr_music_picker_preview <Resources/Sprite> <out> [song id]
add_executable(mvr_music_picker_preview tests/music_picker_preview.cpp)
target_link_libraries(mvr_music_picker_preview PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_music_picker_preview PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Slope look per style: build/mvr_slope_snapshot <out.png> <game data folder> [style]
add_executable(mvr_slope_snapshot tests/slope_snapshot.cpp)
target_link_libraries(mvr_slope_snapshot PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_slope_snapshot PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# LEVELS hub: level lists, rename / duplicate / delete, edit a copy, the offline stage service, hub navigation:
# build/mvr_levels_tests [game data folder ...]
add_executable(mvr_levels_tests tests/levels_test.cpp)
target_link_libraries(mvr_levels_tests PRIVATE mvr_game)
if(MINGW)
    target_link_options(mvr_levels_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Verified levels list (game/levels/VerifiedLevels.h): badges, order, Show unverified, broken question, own levels:
# build/mvr_verified_levels_tests
add_executable(mvr_verified_levels_tests tests/verified_levels_test.cpp)
target_link_libraries(mvr_verified_levels_tests PRIVATE mvr_game)
if(MINGW)
    target_link_options(mvr_verified_levels_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# neoarc's server (docs/neoarc_server.md): list parser, session cache, expired links, credits, "These are mine", hub switch:
# build/mvr_neoarc_tests (no network)
add_executable(mvr_neoarc_tests tests/neoarc_test.cpp)
target_link_libraries(mvr_neoarc_tests PRIVATE mvr_game)
if(MINGW)
    target_link_options(mvr_neoarc_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# Level text: backslash-n escapes and banner wrapping (Message Block / NPC / Speech Point): build/mvr_level_text_tests [Demo 2.1 data]
add_executable(mvr_level_text_tests tests/level_text_test.cpp)
target_link_libraries(mvr_level_text_tests PRIVATE mvr_game)
if(MINGW)
    target_link_options(mvr_level_text_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Player identity screens (icon grid, name, save files) to PNG: build/mvr_identity_preview <out folder> <game data>...
add_executable(mvr_identity_preview tests/identity_preview.cpp)
target_link_libraries(mvr_identity_preview PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_identity_preview PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Message box look over Brothers Super: build/mvr_message_box_preview <out folder> <Demo 2.1 data folder>
add_executable(mvr_message_box_preview tests/message_box_preview.cpp)
target_link_libraries(mvr_message_box_preview PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_message_box_preview PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Beta 4 player experience (ours): Classic Adventure saves (round trip, backup, delete, migration), changelog shown once
# after a version bump, tutorial tips. build/mvr_adventure_tests data/ours
add_executable(mvr_adventure_tests tests/adventure_test.cpp)
target_link_libraries(mvr_adventure_tests PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_adventure_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# The tutorial level clears with a scripted player, every tip once: build/mvr_tutorial_tests data/ours <game data>...
add_executable(mvr_tutorial_tests tests/tutorial_test.cpp)
target_link_libraries(mvr_tutorial_tests PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_tutorial_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Makes data/ours/Tutorial/Tutorial.map with the editor's level code: build/mvr_make_tutorial <out .map> <game data>...
add_executable(mvr_make_tutorial tools/tutorial/make_tutorial.cpp)
target_link_libraries(mvr_make_tutorial PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_make_tutorial PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# build/mvr_playmodes_tests [data folder ...]: Stage Pack order / lives carry-over, Challenge rules
add_executable(mvr_playmodes_tests tests/playmodes_test.cpp)
target_link_libraries(mvr_playmodes_tests PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_playmodes_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# Mario animation timing vs the original: build/mvr_mario_anim_tests [game data folder ...]
add_executable(mvr_mario_anim_tests tests/mario_anim_test.cpp)
target_link_libraries(mvr_mario_anim_tests PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_mario_anim_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# Doors 6023 / keys 2025 / P-switches 6020: parse, pairing, stage names: build/mvr_door_tests
add_executable(mvr_door_tests tests/door_test.cpp)
target_link_libraries(mvr_door_tests PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_door_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# Release check: every level of every data folder auto-played headless (crashes, hangs, load errors, missing art / music):
# build/mvr_release_check <out dir> <data folder>...   (tools\ship.ps1 -ReleaseCheck)
add_executable(mvr_release_check tests/release_check.cpp)
target_link_libraries(mvr_release_check PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_release_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# build/mvr_camera_proof <out folder> <data folder>...: frames of Mario running right / left with the look-ahead camera (local only)
add_executable(mvr_camera_proof tests/camera_proof.cpp)
target_link_libraries(mvr_camera_proof PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_camera_proof PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# build/mvr_door_snapshot <out folder> <data folder>...: door / P-switch pictures from real levels (local only)
add_executable(mvr_door_snapshot tests/door_snapshot.cpp)
target_link_libraries(mvr_door_snapshot PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_door_snapshot PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# Revival roadmap extensions (our own rules and formats).
add_executable(mvr_roadmap_tests tests/roadmap_test.cpp)
target_link_libraries(mvr_roadmap_tests PRIVATE mvr_game)
add_executable(mvr_roadmap_smoke tests/roadmap_smoke.cpp)
target_link_libraries(mvr_roadmap_smoke PRIVATE mvr_game)
if(MINGW)
    target_link_options(mvr_roadmap_tests PRIVATE -static -static-libgcc -static-libstdc++)
    target_link_options(mvr_roadmap_smoke PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Semisolid audit: every one-way / tile-placing platform in every style x theme must change pixels where it stands:
# build/mvr_semisolid_audit docs/semisolid_audit.md <data folders> [--only <style>] [--shots <dir>]
add_executable(mvr_semisolid_audit tests/semisolid_audit.cpp)
target_link_libraries(mvr_semisolid_audit PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_semisolid_audit PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Style fallbacks: objects drawn with another style's art (Super Mario Maker rule: they are not in that style):
# build/mvr_style_fallback_audit docs/style_fallbacks.md <data folders> [--only <style>] [--table game/states/StyleUnsupported.cpp]
add_executable(mvr_style_fallback_audit tests/style_fallback_audit.cpp)
target_link_libraries(mvr_style_fallback_audit PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_style_fallback_audit PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Style / theme picker list: no duplicate entries. build/mvr_style_picker_tests <data folders> [--list]
add_executable(mvr_style_picker_tests tests/style_picker_test.cpp)
target_link_libraries(mvr_style_picker_tests PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_style_picker_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Theme fallbacks + the no-art hide rule: build/mvr_theme_fallback_tests <data folders> (from the repo root)
add_executable(mvr_theme_fallback_tests tests/theme_fallback_test.cpp)
target_link_libraries(mvr_theme_fallback_tests PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_theme_fallback_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Layer order: no background drawing over the tiles, every stage of every level:
# build/mvr_layer_order_audit <report.md> <data folders> [--only <style>] [--shots <dir>]
add_executable(mvr_layer_order_audit tests/layer_order_audit.cpp)
target_link_libraries(mvr_layer_order_audit PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_layer_order_audit PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# Official levels beatable, static pass: build/mvr_beat_check <out.md> <data folders> [--root N] [--csv file]
add_executable(mvr_beat_check tests/beat_check.cpp)
target_link_libraries(mvr_beat_check PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_beat_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Community level check (tools/check_levels.ps1): build/mvr_level_check <result.json> <shots dir> <data folders> --file <level>
add_executable(mvr_level_check tests/level_check.cpp)
target_link_libraries(mvr_level_check PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_level_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# No stand-in art: build/mvr_standin_test [data folders] [--styles A,B] [--out <shots folder>]
add_executable(mvr_standin_test tests/standin_test.cpp)
target_link_libraries(mvr_standin_test PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_standin_test PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Official levels beatable, slice 2 (the bot): build/mvr_beat_bot <out dir> <data folders> [--root N] [--only "a;b"]
add_executable(mvr_beat_bot tests/beat_bot.cpp)
target_link_libraries(mvr_beat_bot PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_beat_bot PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Determinism of a level run (same inputs, same timeline; the online clear check needs it): build/mvr_determinism_tests <data folder>
add_executable(mvr_determinism_tests tests/determinism_test.cpp)
target_link_libraries(mvr_determinism_tests PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_determinism_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Theme picker frame times on real data (cold / warm / second open): build/mvr_theme_perf <game data folder> [more]
add_executable(mvr_theme_perf tests/theme_perf_test.cpp)
target_link_libraries(mvr_theme_perf PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_theme_perf PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# Clear sequences never stall: build/mvr_goal_flow_tests <game data folder> [more]
add_executable(mvr_goal_flow_tests tests/goal_flow_test.cpp)
target_link_libraries(mvr_goal_flow_tests PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_goal_flow_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# Stage-end numbers (flag score, time countdown, fireworks): build/mvr_goal_tests
add_executable(mvr_goal_tests tests/goal_sequence_test.cpp)
target_link_libraries(mvr_goal_tests PRIVATE mvr_game)
if(MINGW)
    target_link_options(mvr_goal_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# SML2Color retired, SML2DX pack is the style: build/mvr_sml2dx_alias_tests (no game data needed)
add_executable(mvr_sml2dx_alias_tests tests/sml2dx_alias_test.cpp)
target_link_libraries(mvr_sml2dx_alias_tests PRIVATE mvr_game)
if(MINGW)
    target_link_options(mvr_sml2dx_alias_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# One picker entry per real style, best copy wins (b6-styledupe): build/mvr_style_dupe_tests (no game data needed)
add_executable(mvr_style_dupe_tests tests/style_dupe_test.cpp)
target_link_libraries(mvr_style_dupe_tests PRIVATE mvr_game)
if(MINGW)
    target_link_options(mvr_style_dupe_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# Theme picker picture scheduling + prefetch warm-up (b6-pickerperf): build/mvr_preview_schedule_tests (no game data needed)
add_executable(mvr_preview_schedule_tests tests/preview_schedule_test.cpp)
target_link_libraries(mvr_preview_schedule_tests PRIVATE mvr_game)
if(MINGW)
    target_link_options(mvr_preview_schedule_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# Door key flight: build/mvr_door_key_tests
add_executable(mvr_door_key_tests tests/door_key_test.cpp)
target_link_libraries(mvr_door_key_tests PRIVATE mvr_game)
if(MINGW)
    target_link_options(mvr_door_key_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# Theme speed per step (picker open, style switch, level of another style, second time): build/mvr_theme_speed <game data folder> [more]
add_executable(mvr_theme_speed tests/theme_speed_test.cpp)
target_link_libraries(mvr_theme_speed PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_theme_speed PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# Style / theme switch timings on real data: MVR_TIMING=1 build/mvr_theme_apply_perf <game data folder> [more]
add_executable(mvr_theme_apply_perf tests/theme_apply_perf_test.cpp)
target_link_libraries(mvr_theme_apply_perf PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_theme_apply_perf PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# Two-way compatibility with the original game (levels): build/mvr_original_compat_tests [game data folder ...]
add_executable(mvr_original_compat_tests tests/original_compat_test.cpp)
target_link_libraries(mvr_original_compat_tests PRIVATE mvr_game)
if(MINGW)
    target_link_options(mvr_original_compat_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Tool: build/mvr_level_compat <level> [--export out.sfmb_map] [--original-copy out.sfmb_map]
add_executable(mvr_level_compat tools/level_compat_main.cpp)
target_link_libraries(mvr_level_compat PRIVATE mvr_engine)
if(MINGW)
    target_link_options(mvr_level_compat PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# The editor's level bot on one level, headless and fast, with a trace (tuning): build/mvr_levelbot_probe <level> <data folders> [--tries N] [--map out.txt]
add_executable(mvr_levelbot_probe tests/levelbot_probe.cpp)
target_link_libraries(mvr_levelbot_probe PRIVATE mvr_game SDL2::SDL2main)
if(MINGW)
    target_link_options(mvr_levelbot_probe PRIVATE -static -static-libgcc -static-libstdc++)
endif()
# Release gate phase 3 (draw check): build/mvr_draw_dump --out <dir> --list <maps.txt> <data folder>...
# Every picture of the first play frame as JSON for tools/accuracy/parity/draw_compare.py (vs orig_draw.py on Demo 2.1).
# The SDL draw / texture calls are intercepted with --wrap (no engine changes): GNU ld / lld only, so not on Apple or MSVC,
# and only built when asked for (cmake --build build --target mvr_draw_dump).
if(NOT APPLE AND NOT MSVC)
    add_executable(mvr_draw_dump EXCLUDE_FROM_ALL tests/draw_dump.cpp)
    target_link_libraries(mvr_draw_dump PRIVATE mvr_game SDL2::SDL2main)
    target_link_options(mvr_draw_dump PRIVATE "LINKER:--wrap=SDL_CreateTextureFromSurface,--wrap=SDL_DestroyTexture,--wrap=SDL_RWFromFile,--wrap=SDL_RenderCopy,--wrap=SDL_RenderCopyF,--wrap=SDL_RenderCopyEx,--wrap=SDL_RenderCopyExF")
    if(MINGW)
        target_link_options(mvr_draw_dump PRIVATE -static -static-libgcc -static-libstdc++)
    endif()
endif()
