// AppContext: what main() used to own, and the shared helpers that were its lambdas (D1b, docs/screens_refactor.md).
#include <SDL.h>
#include <SDL_image.h>
#include "engine/ui/Loading.h"
#include "engine/platform/Relaunch.h"
#include "game/abilities/AbilityCards.h"
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <exception>
#include <new>
#include <filesystem>
#include <functional>
#include <memory>
#include <random>
#include <string>
#include <vector>
#include <sys/stat.h>
#include "engine/audio/Audio.h"
#include "engine/core/GameLoop.h"
#include "engine/platform/GamePad.h"
#include "engine/platform/TouchControls.h"
#include "engine/platform/Window.h"
#include "engine/render/TextureCache.h"
#include "engine/ui/UiKit.h"
#include "engine/ui/Anim.h"
#include "engine/ui/Kit.h"
#include "engine/ui/Lang.h"
#include "game/player/Costume.h"
#include "engine/platform/FileDialog.h"
#include "game/levels/ImportOld.h"
#include "game/levels/LevelLibrary.h"
#include "game/states/KitDemo.h"
#include "game/ui/OptionsPreview.h"
#include "game/states/StatsScreen.h"
#include "game/states/NavReturn.h"
#include "game/profile/Stats.h"
#include "game/editor/Editor.h"
#include "game/levels/LevelThumbnails.h"
#include "game/levels/PlayModes.h"
#include "game/levels/StageService.h"
#include "game/states/LevelViewer.h"
#include "game/states/RoadmapHub.h"
#include "engine/platform/Vfs.h"
#include "game/states/LevelsHub.h"
#include "game/editor/PixelArtEditor.h"
#include "game/profile/Profile.h"
#include "game/profile/AvatarPresets.h"
#include "game/states/GameConfig.h"
#include "game/levels/OnlineStageService.h"
#include "game/levels/NeoarcStageService.h"
#include "game/levels/ServerList.h"
#include "game/levels/ClearReplay.h"
#include "game/levels/OnlineLevelStore.h"
#include "game/levels/OnlineProbe.h"
#include "game/states/ServerScreen.h"
#include "game/states/UpdateScreen.h"
#include "game/levels/ServerList.h"
#include "game/ui/Changelog.h"
#include "game/update/UpdateCheck.h"
#include "game/levels/OnlineUploader.h"
#include <random>
#include "game/states/MenuScreens.h"
#include "game/states/PlayModeScreens.h"
#include "game/ui/TitleLogos.h"
#include "game/levels/Adventure.h"
#include "game/levels/Tutorial.h"
#include "game/states/AdventureScreens.h"
#include "game/states/WorldMapScreen.h"
#include "game/states/AvatarScreens.h"
#include "game/ui/Changelog.h"
#include "game/ui/Hud.h"
#include "game/ui/SceneTransition.h"
#include "app/Version.h"
#include "game/screens/BugReport.h"
#ifdef __3DS__
#include "platform/3ds/N3dsRender.h"
#include "platform/3ds/N3dsSystem.h"
#endif
#ifdef MVR_HAVE_BUILD_H
#include "mvr_build.h"  // MVR_BUILD, written by CMake from git
#endif
#include "game/screens/AppContext.h"
#include "game/player/Character.h"
#include "game/screens/Boot.h"

namespace mvr {

namespace fs = std::filesystem;

namespace {
std::unique_ptr<TextureCache> makeMenuTextures(SDL_Renderer* r, const std::string& spriteDir) {
    auto tex = std::make_unique<TextureCache>(r);
    tex->setSearchPaths({spriteDir});
    tex->setHd(true);  // load @2x partners where a menu sheet has one: only drawUiPicture(hd = true) uses them (an HD style's intro art), the rest stays 1x
    return tex;
}

// b6-loadfix (Anthony: "the game just crashed", no Windows error report): an uncaught C++ exception (std::bad_alloc when the
// PC runs out of memory) ends a MinGW program through std::terminate -> abort, which Windows does not report. Now it leaves a
// line in crash_log.txt next to config.json and, on a desktop, a message box saying what happened, before it ends.
#ifndef __WII__
// Everything the handler needs is set up front in fixed buffers: it may run after std::bad_alloc, so it allocates nothing
// (no std::string, no concatenation); the log line is written first, the message box (which may allocate inside SDL) last.
char g_crashLog[1024] = "";
bool g_crashBox = false;
[[noreturn]] void crashNote() {
    const char* what = "unknown error";
    bool oom = false;
    if (std::exception_ptr e = std::current_exception()) {
        try {
            std::rethrow_exception(e);
        } catch (const std::bad_alloc&) {
            what = "out of memory (std::bad_alloc)";
            oom = true;
        } catch (const std::exception& ex) {
            what = ex.what();
        } catch (...) {
        }
    }
    const std::time_t now = std::time(nullptr);
    std::tm tmv{};
    char when[32] = "?";
#ifdef _WIN32
    if (localtime_s(&tmv, &now) == 0) std::strftime(when, sizeof when, "%Y-%m-%d %H:%M:%S", &tmv);
#else
    if (localtime_r(&now, &tmv)) std::strftime(when, sizeof when, "%Y-%m-%d %H:%M:%S", &tmv);
#endif
    if (g_crashLog[0])
        if (FILE* f = std::fopen(g_crashLog, "a")) {
            std::fprintf(f, "%s build %s: the game stopped: %s\n", when, MVR_VERSION, what);
            std::fclose(f);
        }
    std::fprintf(stderr, "Fatal: %s\n", what);
#if !defined(__3DS__) && !defined(__WII__) && !defined(__WIIU__) && !defined(__ANDROID__)
    if (g_crashBox) {
        static char msg[768];
        if (oom)
            std::snprintf(msg, sizeof msg, "Multiverse Revival ran out of memory and has to close.\n\nClose other programs and start it again.");
        else
            std::snprintf(msg, sizeof msg, "Multiverse Revival hit an error and has to close:\n\n%s", what);
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Multiverse Revival", msg, nullptr);
    }
#endif
    std::abort();
}
#endif

void installCrashNote(const std::string& logPath, bool messageBox) {
#ifndef __WII__  // the Wii has its own terminate hook (platform/wii/WiiDebug.h)
    std::snprintf(g_crashLog, sizeof g_crashLog, "%s", logPath.size() < sizeof g_crashLog ? logPath.c_str() : "crash_log.txt");
    g_crashBox = messageBox;
    std::set_terminate(crashNote);
#else
    (void)logPath; (void)messageBox;
#endif
}
}  // namespace

// The old boot steps of main(), in order (boot.frame(50 ... 100) at the same points).
AppContext::AppContext(LaunchArgs launch, Window& w, LevelViewer& v, BootScreen& b)
    : args(std::move(launch)), window(w), viewer(v), boot(b),
      // Menus use the primary folder's shared sprites. The title logo comes from the first folder whose Etc sheet is the
      // three-part release logo (a 2019 package), else the primary one (Demo 2.1's single-frame logo).
      spriteDir((fs::path(args.dataDirs.front()) / "Resources" / "Sprite").string()),
      menuTex(makeMenuTextures(window.renderer(), spriteDir)),
      skin(UiSkin::load(*menuTex, spriteDir)),
      workshop(viewer, args.dataDirs) {
    statsScreen.load(spriteDir);
    if (args.profileLayout == "single") statsScreen.setLayout(mvr::StatsScreen::Layout::Single);
    else if (args.profileLayout == "portrait") statsScreen.setLayout(mvr::StatsScreen::Layout::Portrait);
    else if (args.profileLayout == "top") statsScreen.setLayout(mvr::StatsScreen::Layout::Top);
    else if (args.profileLayout == "bottom") statsScreen.setLayout(mvr::StatsScreen::Layout::Bottom);
    hud = mvr::Hud::load(spriteDir);
    boot.frame(50);
    title = std::make_unique<mvr::TitleScreen>();
    title->load(spriteDir);
    for (size_t i = 1; i < args.dataDirs.size() && !title->releaseLogo(); ++i) {
        const fs::path logoDir = fs::path(args.dataDirs[i]) / "Resources" / "Sprite";
        if (mvr::vfs::exists(logoDir / "Etc.sprite")) title->load(spriteDir, logoDir.string());
    }
    if (!title->releaseLogo()) title->load(spriteDir);
    // Our title logos (Options > Logo, game/ui/TitleLogos.h: TitleLogo.png = Revival, TitleLogoClassic.png ...) and the
    // Editor card (EditorCard.png) replace the sheet logo / drawn card. First found wins: next to the exe (an override),
    // then Ours next to the exe (packed releases), ../data/ours (build\), data/ours, then any data folder named "ours".
    // The logo itself is picked in applyLogo(), once config.json is read.
    {
        logoDirs = mvr::titlelogo::pictureDirs(args.dataDirs);
        { std::vector<std::string> sd; for (const fs::path& d : logoDirs) sd.push_back(d.generic_string()); statsScreen.setArtDirs(sd); }  // D3: Profile/stat_*.png
        bool card = false;
        for (const fs::path& d : logoDirs)
            if (!card) card = title->loadEditorCard((d / "EditorCard.png").string());  // the user's Editor card picture
    }
    mvr::bugreport::installLogRing();  // the last 200 log lines for Report a bug (game/screens/BugReport.h)
#ifdef MVR_BUILD
    title->setVersion("Revival " MVR_VERSION MVR_PRERELEASE " (build " MVR_BUILD ")");
#else
    title->setVersion("Revival " MVR_VERSION MVR_PRERELEASE);
#endif
    // The editor saves into MyLevels next to the exe (never over the original files); those levels join the list.
    // Writable files go to vfs::userDir(): the exe's folder, or %APPDATA%\MultiverseRevival when that is read-only.
    saveDir = "MyLevels";
    if (const std::string user = mvr::vfs::userDir(); !user.empty()) saveDir = (fs::path(user) / "MyLevels").string();
    { std::error_code ec; fs::create_directories(saveDir, ec); }
    if (fs::exists(saveDir))
        for (const auto& f : fs::directory_iterator(saveDir))
            if (f.path().extension() == ".sfmb_map" || f.path().extension() == ".map") viewer.addLevelFile(f.path().string());
    boot.frame(60);
    editor = std::make_unique<mvr::Editor>(window.renderer(), viewer, skin, saveDir);
    editor->setCharacterHooks([this] { return config.character; },
                              [this](const std::string& name) {  // the START marker's Character row = Options > Character
                                  config.character = name;
                                  viewer.setCharacter(name);
                                  if (!config.save(configPath)) SDL_Log("Could not save %s", configPath.c_str());
                              });
    boot.frame(70);
    // LEVELS hub (title menu): MyLevels, every game level by pack, and online levels (OnlineStageService).
    // ONLINE tab: the level server named in config.json ("OnlineServer"). Not live yet, so it shows "server offline".
    onlineCfgPath = mvr::vfs::userDir().empty() ? std::string("config.json") : mvr::vfs::userDir() + "config.json";
    // No settings file before this run = the first launch (the welcome screen). Checked here: the device key below saves one.
    hadConfig = fs::exists(onlineCfgPath);
    onlineCfg.load(onlineCfgPath);
    if (onlineCfg.deviceKey.size() < 16) {  // first run: a random id for this install (likes and reports count once per install)
        std::random_device rd;
        std::string key;
        for (int i = 0; i < 32; ++i) key += "0123456789abcdef"[rd() % 16];
        onlineCfg.deviceKey = key;
        onlineCfg.save(onlineCfgPath);
    }
    // Test hook: MVR_ONLINE_SERVER=<url> points the Revival list at another address (e.g. a dead one, to see the Discord fallback).
    const char* testUrl = std::getenv("MVR_ONLINE_SERVER");
    onlineService = std::make_shared<mvr::OnlineStageService>(testUrl && *testUrl ? std::string(testUrl) : onlineCfg.onlineServer, onlineCfg.deviceKey);
    levelsHub = std::make_unique<mvr::LevelsHub>(saveDir, args.dataDirs, onlineService);
    onlineStore = std::make_shared<mvr::OnlineLevelStore>((fs::path(saveDir) / ".online.json").string());
    levelsHub->setOnlineStore(onlineStore);
    // neoarc's server (docs/neoarc_server.md): ONLINE's second source, read-only; address from servers.json "NeoarcServer".
    neoarcService = std::make_shared<mvr::NeoarcStageService>(mvr::loadNeoarcServer(mvr::changelog::searchDirs(), mvr::vfs::userDir()),
                                                              (fs::path(saveDir) / ".neoarc").string());
    levelsHub->setNeoarcService(neoarcService);
    uploader = std::make_unique<mvr::OnlineUploader>(onlineService, onlineStore);
    {
        std::vector<std::string> spriteDirs;
        for (const std::string& d : args.dataDirs) spriteDirs.push_back((fs::path(d) / "Resources" / "Sprite").string());
        levelsHub->loadArt(window.renderer(), spriteDirs);
    }
    // Level pictures for the hub: made lazily by a viewer of their own (created on first use), cached as PNGs in
    // MyLevels/.thumbs.
    thumbs = std::make_unique<mvr::LevelThumbnails>(window.renderer(), (fs::path(saveDir) / ".thumbs").string());
    levelsHub->setThumbnails(thumbs.get());
    neoThumbs = std::make_unique<mvr::LevelThumbnails>(window.renderer(), (fs::path(saveDir) / ".neoarc" / "generated").string());
    levelsHub->setNeoarcThumbnails(neoThumbs.get());
    editor->setThumbnails(thumbs.get());  // the Open list's detail pane shows level pictures too
    // File > Upload level online: the picture is the hub's card picture for the same file, if it has been made.
    editor->setUploadHook([this, saveDir = saveDir](const std::string& levelKey, const std::string& code) {
        const std::string path = (fs::path(saveDir) / levelKey).string();
        uploader->start(levelKey, code, thumbs ? thumbs->cachePath(mvr::levelInfoFor(path, mvr::LevelSource::Mine, "")) : std::string());
    });
    profileScreen.load(spriteDir);
    profileScreen.setStats(&statsScreen);
    profileScreen.setDataDirs(args.dataDirs);
    // Avatars that are never blank (ours): the character's face when none is painted, and ready-made picks on the profile
    // screen, made from the loaded sprites (game/profile/AvatarPresets.h).
    for (const std::string& d : args.dataDirs) avatarDirs.push_back((fs::path(d) / "Resources" / "Sprite").string());
    for (auto& p : mvr::profile::avatarPresets(avatarDirs)) avatarIcons.emplace_back(p.name, p.bitmap);
    profileScreen.setAvatarPresets(avatarIcons);
    if (onlineCfg.checkUpdates) updateChecker.start(onlineCfg.onlineServer, MVR_VERSION);
    intro.load(spriteDir); { SpriteSheet cards; if (mvr::abilities::loadImprovedSheet(args.dataDirs, cards)) intro.setCards(std::move(cards)); }  // improved Demo ability cartridges in every mode
    changes = mvr::changelog::load(mvr::changelog::searchDirs());
    // Settings: config.json next to the exe (Demo 2.1 field names, see game/states/GameConfig.h).
    if (const std::string user = mvr::vfs::userDir(); !user.empty()) configPath = user + "config.json";
    installCrashNote((fs::path(configPath).parent_path() / "crash_log.txt").string(), args.padScript.empty());
    if (const std::string base = mvr::vfs::baseDir(); !base.empty()) padMappings = base + "gamecontrollerdb.txt";
    config.load(configPath);
    // LEVELS: "Only show ready levels" (verified levels list) is remembered in config.json ("OnlyReadyLevels").
    levelsHub->setOnlyReady(config.onlyReadyLevels);
    levelsHub->setOnlyReadyHook([this](bool on) {
        config.onlyReadyLevels = on;
        if (!config.save(configPath)) SDL_Log("Could not save %s", configPath.c_str());
    });
    applyLogo();  // Options > Logo: title + credits
    options.wonder3dAtLaunch = config.wonder3d;  // app/main.cpp read the same file before the window opened
    mvr::relaunch::captureLaunch();  // Options > Wonder 3D backgrounds > Restart now: this exe, these arguments, this folder
    mvr::kit::setFontSearchDirs(args.dataDirs);  // Mario / Mario Maker header fonts (Beta 5.1 row 46)
    {   // UI language (engine/ui/Lang.h): <ours>/lang/<code>.json
        const std::string ours = mvr::costume::oursDir();
        mvr::lang::setDirectory((fs::path(ours.empty() ? std::string("data/ours") : ours) / "lang").string());
        mvr::lang::set(config.language);
    }
    if (neoarcService) neoarcService->setPicturesEnabled(config.neoarcPictures);
    records.load((fs::path(configPath).parent_path() / "challenge_records.json").string());  // local leaderboard
    stageRecords.load((fs::path(configPath).parent_path() / "stage_records.json").string());  // STAGE CLEAR best time / score
    saves.setDir(fs::path(configPath).parent_path().string());  // Classic Adventure saves, next to config.json
    if (!args.padScript.empty() && !padScript.load(args.padScript)) SDL_Log("pad script: cannot read %s", args.padScript.c_str());
    padScript.setProbe([this](const std::string& what) -> std::string {  // "remember" / "same" (b6-exithang)
        if (what == "level") return viewer.currentFile();
        if (what == "hubfocus" && levelsHub) {
            if (const mvr::LevelInfo* lv = levelsHub->focusedLevel()) return lv->path;
            if (const mvr::StageMeta* s = levelsHub->focusedStage()) return "online:" + s->id;
            return "(none)";
        }
        return "?";
    });
    pads.init(padMappings);
#ifdef __WII__
    wiiInput.init();
    pads.setStyle(mvr::PadStyle::WiiRemote);
#endif
    pads.useAxis = config.padAxis;
    // Sound: SE + BGM channels at the config's volumes (0 = off). Without a device the game runs silent.
    boot.frame(80);
    audio.init();
    boot.frame(95);
    title->preload(window.renderer());  // the mode tiles' pictures, behind the boot bar (not on the first menu frame)
    audio.setVolumes(config.volumeBGM, config.volumeSE);
    applyWindow();
    boot.frame(100);
    boot.done();
    makeScreens(*this, screens);
}

ScreenFlags AppContext::flags() const {
    NavState nav;
    nav.optionsReturn = optionsReturn;
    nav.changelogReturn = changelogReturn;
    nav.viewerPlaying = viewer.playing();
    nav.editorPlaytesting = editor && editor->playtesting();
    nav.editorPicking = editor && editor->picking();
    nav.askOverMap = askOverMap;
    nav.askOverPause = askOverPause;
    return flagsFor(screen, nav);
}

// The old steps between boot and the loop: the attract stage, the testing starts, the welcome / What's new screen.
void AppContext::start() {
    if (!args.attractStyle.empty())  // --attract-style: the first level of that style
        for (size_t i = 0; i < viewer.levelCount() && i < 600; ++i) {
            viewer.openLevel(i);
            if (viewer.styleName() == args.attractStyle) { kAttractLevel = i; break; }
        }
    openAttract();
    if (args.startInEditor) {  // --editor: a fresh level of the player's, never the attract level (someone else's)
        viewer.newLevel(levelsHub->newLevelName());
        editor->open();
        if (!args.editorStyle.empty()) editor->switchStyle(args.editorStyle);
        editor->setZoom(editor->comfortZoom(), false);
        screen = ScreenId::Editor;
    }
    else if (args.startInLevels >= 0) {
        levelsHub->open();
        levelsHub->setTab(static_cast<mvr::LevelsHub::Tab>(std::min(args.startInLevels, mvr::LevelsHub::kTabCount - 1)));
        if (args.startOnDiscord) levelsHub->setOnlineSource(true);
        screen = ScreenId::Levels;
    }
    else transition(Fx::FadeIn, 40, nullptr);  // ours: the title fades in from black
    // Options > LIVE PREVIEW: the real game. The attract (or paused) stage the world pass just drew is copied into the box
    // at a whole number of screen pixels per game pixel (1:1 at 720p, 2:1 at 1080p), so Pixel grid / Smooth, HD textures
    // and the view all show exactly as they will; Window size / View rows show the whole view to see its shape; Pixel grid
    // zooms in to show the pixels. The real HUD is drawn on top at the live UI-to-world size ratio (UI size).
    options.setPreviewDrawer([&](SDL_Renderer* r, const SDL_Rect& box, int item) {
        mvr::drawOptionsPreview(r, window.worldTarget(), viewer, box, item);
    });
    if (args.classicMenus) config.classicMenus = true;  // --classic-menus (screenshots)
    if (!args.startDialogueShot.empty()) {  // --dialogue-shot <level>: beside its first NPC / sign / Message Block, the box open
        if (openLevelOrToast(viewer.addLevelFile(args.startDialogueShot)) && viewer.showFirstDialogueForShots()) screen = ScreenId::Play;
    }
    // A missing / unreadable level file below: an error toast over the title, never a crash (b6-polish3).
    if (!args.startIntro.empty() && openLevelOrToast(viewer.addLevelFile(args.startIntro))) {  // --intro <level>: its stage intro card (screenshots)
        viewer.setPlaying(true);
        viewer.releaseInput();
        showIntro();
    }
    if (!args.editorLevel.empty() && openLevelOrToast(viewer.addLevelFile(args.editorLevel))) {  // --editor-level <level>: that level open in the editor (screenshots)
        editor->open();
        editor->setZoom(editor->comfortZoom(), false);
        screen = ScreenId::Editor;
    }
    if (!args.playLevel.empty() && openLevelOrToast(viewer.addLevelFile(args.playLevel))) {  // --play-level <level>: that level playing at once (screenshots)
        viewer.startPlaytest();
        screen = ScreenId::Play;
    }
    if (!args.startStageClear.empty() && openLevelOrToast(viewer.addLevelFile(args.startStageClear))) {  // --stage-clear <level>: its STAGE CLEAR card, 6:24.98 played (screenshots)
        viewer.setPlaying(false);
        stageFrames = 23099;
        viewer.setRunStats(viewer.lives(), viewer.coins(), 57970);
        openStageClear();
    }
    if (!args.startGameOver.empty() && openLevelOrToast(viewer.addLevelFile(args.startGameOver))) {  // --game-over <level>: its free-play GAME OVER (Continue / Back to My Levels; screenshots)
        viewer.setPlaying(false);
        playFrom = PlayFrom::MyLevels;
        result.open(mvr::ResultBanner::Kind::GameOver, gameOverExit());
        screen = ScreenId::Result;
    }
    if (args.startInMyLevels) {  // --my-levels: straight to MY LEVELS over the title (screenshots)
        title->showMenu();
        openMyLevels();
    }
    if (args.startInOptions) {  // --options: straight to Options over the title (screenshots, D1)
        title->showMenu();
        openOptions(ScreenId::Title);
    }
    if (args.startInKitDemo) kitDemo.open();  // --kit-demo
    if (!args.forceHudStyle.empty()) viewer.setPerGameHud(args.forceHudStyle != "multiverse");  // --hud-style (screenshots)
    if (!args.startPlayStyle.empty()) {  // --play <style>: straight into the first level of that style (screenshots)
        // Hitbox proof shots: MVR_SHOT_CHARACTER=Luigi / Toad / YellowToad picks the character, MVR_SHOT_BIG=1 starts big.
        if (const char* c = std::getenv("MVR_SHOT_CHARACTER")) viewer.setCharacter(c);
        const bool sampleTest = std::getenv("MVR_SAMPLE_TEST") != nullptr;  // screenshot checks: the sample stage, always
        for (size_t li = 0; !sampleTest && li < viewer.levelCount(); ++li) {
            viewer.openLevel(li);
            if (viewer.level().gameTheme == args.startPlayStyle) { viewer.startPlaytest(); screen = ScreenId::Play; break; }
        }
        if (screen != ScreenId::Play) {  // a style with no level of its own (a style pack): the small sample stage in that style
            viewer.openStyleSample(args.startPlayStyle);
            if (sampleTest && std::getenv("MVR_SAMPLE_CHAR")) viewer.setCharacter(std::getenv("MVR_SAMPLE_CHAR"));
            viewer.startPlaytest();
            if (sampleTest) viewer.addPreviewItem(Item::Kind::Star, 5, 11, 0, 2005);  // a bouncing Super Star
            screen = ScreenId::Play;
        }
        if (std::getenv("MVR_SHOT_BIG")) viewer.setPowerState(true, 0);
    }
    if (args.startInProfile) openStats();  // --profile
    syncCreator();
    // What's new (1.0 Beta 4, ours): a welcome screen on the first launch, "What's new in <version>" once after an update
    // (config "LastVersionSeen"; a config from before Beta 4 counts as Beta 3). Options > What's new shows it all.
    if (screen == ScreenId::Title) {
        using mvr::changelog::Show;
        const Show show = mvr::changelog::decide(config.lastVersionSeen, hadConfig, MVR_VERSION);
        if (show != Show::None) {
            const std::string seen = config.lastVersionSeen.empty() ? std::string(mvr::changelog::kBeforeTracking) : config.lastVersionSeen;
            const auto news = mvr::changelog::since(changes, show == Show::Welcome ? std::string() : seen, MVR_VERSION);
            if (show == Show::Welcome || !news.empty()) {
                // The very first run gets the welcome and the how-to tips only: no "what's new" entries (there is nothing new to a new player).
                changelogScreen.open(show == Show::Welcome ? mvr::ChangelogScreen::Mode::Welcome : mvr::ChangelogScreen::Mode::WhatsNew,
                                     MVR_VERSION, show == Show::Welcome ? std::vector<mvr::changelog::Entry>{} : news);
                changelogReturn = ScreenId::Title;
                screen = ScreenId::Changelog;
            }
            config.lastVersionSeen = MVR_VERSION;
            saveConfig();
        }
    }
}

void AppContext::runLoop() {
    loop.run({
        .pollEvents = [this] { return pollEvents(); },
        .tick = [this] { tick(); },
        .render = [this](double alpha) { render(alpha); },
    });
}

#if MVR_LAN
bool AppContext::lanPlay() {
    return !clearCheck && !fx.blocksInput() && !workshop.active() && !kitDemo.active() && !osk.active() &&
           viewer.playing() && (screen == ScreenId::Play || (screen == ScreenId::Editor && editor && editor->playtesting()));
}

void AppContext::openLan() {
    ui = {};
    padRepeat.clear();
    viewer.releaseInput();
    lanGame.open(profile::current().name, screen == ScreenId::Title || screen == ScreenId::Levels ||
                 (screen == ScreenId::Options && optionsReturn == ScreenId::Title));
}
#endif

void AppContext::shutdown() {
#if MVR_LAN
    lanGame.shutdown();
#endif
    mvr::loading::setPresenter({});  // the presenter captures this AppContext; nothing may call it after app.reset() (review)
    pads.shutdown();
    workshop.shutdown();
    editor.reset();
    levelsHub.reset();  // saves the level info cache
    thumbs.reset();
    thumbViewer.reset();
    title.reset();  // menu textures go before the renderer
    mvr::kit::shutdown();  // and the UI kit's font / icon textures
    packUiSkin.reset();  // before the textures it draws from, which go before the renderer
    packUiTex.reset();
    menuTex.reset();
}

void AppContext::openProfile(int tab) {  // the default face follows Options > Character, like the title's corner
    if (avatarFaceOf != config.character) {
        avatarFaceOf = config.character;
        avatarFace = mvr::profile::characterFace(avatarDirs, config.character);
        profileScreen.setFallbackAvatar(avatarFace);
    }
    statsScreen.setFallbackAvatar(avatarFace);
    profileScreen.setStats(&statsScreen);
    openOptions(ScreenId::Title);
    profileNav.enter(ScreenId::Title);  // Back returns to the title, not to Options
    profileScreen.open(tab);
    screen = ScreenId::Profile;
}

void AppContext::openStats() { openProfile(ProfileHub::kStats); }

// Options > Logo (game/ui/TitleLogos.h): the title and the credits show the chosen (or, on Auto, today's) logo picture.
// No picture found keeps the Etc sheet logo on the title and the text hero on the credits.
void AppContext::applyLogo() {
    const char* shot = std::getenv("MVR_LOGO");  // proof shots: MVR_LOGO=Christmas ... (not saved)
    const mvr::titlelogo::Date today = mvr::titlelogo::today();
    const std::string setting = shot ? std::string(shot) : config.logo;
    // Every Options change calls this: the folders are searched only when the logo to show is a different one.
    const std::string want = mvr::titlelogo::resolve(setting, today);
    if (want == appliedLogo) return;
    appliedLogo = want;
    const std::string png = mvr::titlelogo::findPicture(logoDirs, setting, today);
    if (!png.empty()) title->loadImageLogo(png);
    credits.setLogo(png);
}

void AppContext::applyWindow() {
    mvr::screenLayout().uiPercent = config.uiScalePercent;  // Options > UI size (%): HUD / pixel menus
    mvr::kit::setUiPercent(config.uiScalePercent);           // ...and the kit menus, live while the slider moves
    mvr::screenLayout().viewMode = config.viewMode;  // Options > View (Original / Fill / Large)
    mvr::screenLayout().playZoomPct = config.zoomPercent;  // Options > Display > Zoom (100 = Original)
    window.setHdWorld(config.hdTextures && !config.performanceMode);  // Options > HD textures: 2x world target + @2x pictures
    editor->setReduceMotion(config.reduceMotion);  // Options > Reduce motion: no editor style-switch sweep
    mvr::anim::setReduceMotion(config.reduceMotion);  // and the UI kit's springs / tweens snap (D1)
    kitDemo.setBaseReduceMotion(config.reduceMotion);
#if defined(__3DS__) || defined(__WII__)
    mvr::anim::setLight(true);  // New 3DS budget: 1-rect shadows, stagger cap 5 (section 17.5)
#endif
    viewer.setReduceMotion(config.reduceMotion);  // and no pop-in on level message boxes
    mvr::BitmapFont::setOutlineEnabled(config.textOutline != 2);  // Options > Text outline (Auto: the HUD decides per style)
    viewer.setTextOutlineMode(config.textOutline);
    viewer.setHdTextures(config.hdTextures && !config.performanceMode);
    viewer.setPerformanceMode(config.performanceMode);  // Options > Performance mode: no ground decorations
    mvr::screenLayout().pixelPerfect = config.pixelPerfect;  // Options > Pixel grid (off = Smooth: free rendering)
    // Options > Frame rate: 60 = one frame per tick; Monitor = vsync at the screen's rate with frames between ticks
    // interpolated; Unlimited = no vsync. The logic stays 60 Hz either way.
    // Options > Display > VSync: on = the screen paces frames; off = a frame limiter at the Frame rate (applied live,
    // SDL_RenderSetVSync). 3DS / Wii U keep their VSync.
    loop.setOneFramePerTick(config.frameRate == mvr::GameConfig::Fps60);
    loop.setLockstep(!args.recordFile.empty());  // --record: one tick per video frame
#if !defined(__3DS__) && !defined(__WIIU__) && !defined(__WII__)
    const bool vsyncOn = config.vsync && window.setVSync(true);
    if (!config.vsync) window.setVSync(false);
    loop.setFrameCap(vsyncOn ? 0
                     : config.frameRate == mvr::GameConfig::Fps60     ? 60
                     : config.frameRate == mvr::GameConfig::FpsMonitor ? window.refreshRate()
                                                                       : 0);
    if (std::getenv("MVR_UNCAPPED")) { window.setVSync(false); loop.setFrameCap(0); }  // dev (render backend / frame time checks): no vsync, no limiter
#endif
    viewer.setWallJumpOption(config.wallJump);
    viewer.setSpentBlocksVanish(config.spentBlocksVanish);
    viewer.setShowHitboxes(config.showHitboxes);
    viewer.setShowRealtimeTimer(config.showRealtimeTimer);  // Options > Show realtime timer
    viewer.setShakeStrength(config.screenShakeStrength);     // Options > Screen shake
    viewer.setDustEffects(config.dustEffects);               // Options > Comfort > Dust effects (ours)
    viewer.setPerGameHud(config.perGameHud);               // Options > Display > HUD style
    mvr::kit::setMenuFont(config.menuFont);                // Options > Video > Menu text (b55)
    mvr::anim::setMenuAnimations(config.menuAnimations);   // Options > Comfort > Menu animations (b55)
    mvr::kit::setHeaderFont(config.headerFont);           // Options > Video > Header font (Beta 5.1 row 46)
    viewer.setCameraMode(config.cameraMode);                 // always Revival (Beta 6 #24b: no Camera row; GameConfig forces 1)
    const char* shotCharacter = std::getenv("MVR_SHOT_CHARACTER");  // hitbox proof shots (see --play)
    viewer.setCharacter(shotCharacter ? shotCharacter : config.character);  // Options > Character (Mario / Luigi / Toad / Peach)
    SDL_Window* w = SDL_RenderGetWindow(window.renderer());
    if (!w) return;
#if defined(__ANDROID__) || defined(__WII__)
    return;  // always full screen (Wii: the TV mode libogc picked, 640x480 / 640x528)
#endif
    SDL_SetWindowFullscreen(w, config.fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
    if (args.forceW > 0 && args.forceH > 0) {  // --size WxH (screenshots)
        SDL_SetWindowFullscreen(w, 0);
        SDL_SetWindowSize(w, args.forceW, args.forceH);
        SDL_SetWindowPosition(w, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
        if (args.hidden) SDL_HideWindow(w);  // --hidden: a screenshot run does not show a window on the desktop
    } else if (!config.fullscreen) {
        SDL_SetWindowSize(w, mvr::Window::kVirtualWidth * config.zoom, mvr::Window::kVirtualHeight * config.zoom);
        SDL_SetWindowPosition(w, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
    }
}

void AppContext::openUpdate() {  // the "Update available" screen (title notice: U key or a click / tap on it)
#ifdef __WIIU__
    constexpr bool canOpenLink = false;  // no browser on the Wii U: the link is shown as text
#else
    constexpr bool canOpenLink = true;
#endif
    updateScreen.open(updateInfo, mvr::update::linkFor(updateInfo, mvr::update::platformName()), canOpenLink);
    screen = ScreenId::Update;
}

void AppContext::transition(Fx kind, int frames, std::function<void()> then) {
    fx.start(kind, frames);
    afterFx = std::move(then);
}
// Fade out, switch, fade in (ours: screen changes the original has no traced effect for, e.g. the editor).
void AppContext::fadeThrough(std::function<void()> then) {
    transition(Fx::FadeOut, 20, [&, then] {
        then();
        if (!fx.active()) fx.start(Fx::FadeIn, 20);  // unless the new screen started its own (stage intro)
    });
}
// Title card -> its screen (ours, 1.0 Beta 4, Mario Maker style): the circle closes on the demo Mario and opens on the
// next screen; a plain fade with Reduce motion.
void AppContext::irisThrough(std::function<void()> then) {
    if (config.reduceMotion) { fadeThrough(then); return; }
    transition(Fx::CircleClose, 24, [&, then] {
        then();
        if (!fx.active()) fx.start(Fx::CircleOpen, 24);
    });
    const mvr::ScreenLayout& sl = mvr::screenLayout();
    const double fx0 = (viewer.playerX() - viewer.cameraX()) / std::max(1, sl.worldW);
    const double fy0 = (viewer.playerY() - 12 - viewer.cameraY()) / std::max(1, sl.worldH);
    if (viewer.demo() && fx0 > 0 && fx0 < 1 && fy0 > 0 && fy0 < 1) fx.setCentre(fx0, fy0);
}

const std::string& AppContext::titleBgm() {
    if (!activeTitleMusic.empty()) return activeTitleMusic;
    activeTitleMusic = mvr::TitleScreen::kBgm;
    if (config.titleMusic.empty()) return activeTitleMusic;
    if (config.titleMusic != "shuffle") {
        if (mvr::vfs::exists(config.titleMusic)) activeTitleMusic = config.titleMusic;
        return activeTitleMusic;
    }
    if (musicScreen.groups().empty()) musicScreen.scan(args.dataDirs);
    std::vector<std::string> all, featured(8, mvr::TitleScreen::kBgm);
    for (const auto& group : musicScreen.groups())
        for (const auto& track : group.tracks) {
            const std::string path = track.dir + "/" + track.file;
            all.push_back(path);
            if (group.title == "Construct SMW" && track.name == "Sunset") featured.insert(featured.end(), 6, path);
            if (group.title == "Menus and general" && (track.name == "Overworld" || track.name == "Athletic" || track.name == "Bonus"))
                featured.insert(featured.end(), 2, path);
        }
    static std::mt19937 rng(std::random_device{}());
    const auto& pool = !all.empty() && std::uniform_int_distribution<int>(0, 3)(rng) == 0 ? all : featured;
    activeTitleMusic = pool[std::uniform_int_distribution<size_t>(0, pool.size() - 1)(rng)];
    return activeTitleMusic;
}

void AppContext::playTitleBgm() {
    const bool shuffle = config.titleMusic == "shuffle";
    const std::string& track = titleBgm();
    if (shuffle && audio.bgm() == track && audio.bgmLengthMs() > 0 && audio.bgmFinished()) {
        const std::string previous = track;
        activeTitleMusic.clear();
        const std::string& next = titleBgm();
        if (next == previous) audio.restartBGM(next, false);
        else audio.playBGMAsync(next, false);
        return;
    }
    audio.playBGMAsync(track, !shuffle);
}

void AppContext::setTitleBgm(std::string choice) {
    config.titleMusic = std::move(choice);
    activeTitleMusic.clear();
    saveConfig();
}

void AppContext::openAttract() {
    attractStale = false;
    size_t pick = kAttractLevel;
    if (args.attractStyle.empty()) {
        if (attractPool.empty()) {
            const size_t n = viewer.levelCount();
            for (size_t i = 0; i < n; ++i) attractPool.push_back(i);
            for (const auto& lv : mvr::scanMyLevels(saveDir))
                if (lv.source == mvr::LevelSource::Mine) attractPool.push_back(viewer.addLevelFile(lv.path));
            static std::mt19937 rng(std::random_device{}());
            std::shuffle(attractPool.begin(), attractPool.end(), rng);
            if (attractPool.size() > 1 && attractPool.back() == lastAttractLevel)
                std::swap(attractPool.back(), attractPool.front());
        }
        if (!attractPool.empty()) {
            pick = attractPool.back();
            attractPool.pop_back();
            lastAttractLevel = pick;
        }
    }
    viewer.setCleanLoadBackdrop(false);  // the title's attract rotation keeps its own look (its backdrop is the last picture)
    {
        // A menu backdrop: fade to blank and back in on the new theme, no loading card or bar. A guard, so an exception in the
        // load can never leave the quiet flag on for the next real level load.
        struct QuietLoadGuard {
            LevelViewer& v;
            explicit QuietLoadGuard(LevelViewer& viewerRef) : v(viewerRef) { v.setQuietLoad(true); }
            ~QuietLoadGuard() { v.setQuietLoad(false); }
        } quiet(viewer);
        // A damaged / vanished level in the pool: the next few picks instead, then the first level (never an empty title stage).
        for (int tries = 0; !viewer.openLevel(pick) && tries < 4; ++tries) {
            if (!attractPool.empty()) { pick = attractPool.back(); attractPool.pop_back(); }
            else pick = kAttractLevel;
        }
    }
    viewer.setCleanLoadBackdrop(true);
    viewer.newGame();
    viewer.setPlaying(false);  // peaceful camera pan on the title screen (Mario does not auto-walk or die)
    viewer.setDemo(false);
    demoTick = demoStuck = demoJump = 0;
    demoLastX = viewer.playerX();
    viewer.releaseInput();
    attractX = 0;
    viewer.setCamera(0, viewer.cameraY());
    // A living background (Anthony: "enemies and stuff should move like they do in the game, and things should animate"):
    // the world ticks exactly as in play with no player at all (LevelViewer::setScenery: Mario parked off the level, never
    // drawn, never hit, no input, no deaths, no music). Still not the demo: playing() stays false and nobody walks.
    viewer.setScenery(true);
    // No outline boxes for objects without art behind the title (the editor sets its own drawer on open).
    viewer.setPlaceholderDrawer([](const mvr::PlacedObject&, int, int) { return true; });
}

void AppContext::tickAttract() {
    attractFx.tick();
    if (attractFx.kind() == Fx::FadeOut) {
        if (attractFx.finished()) {
            attractX = 0;
            if (viewer.demo()) openAttract();  // the demo starts over
            else { if (args.attractStyle.empty()) ++attractIdx; openAttract(); }  // next stage (a forced --attract-style stays)
            attractFx.start(Fx::FadeIn, 40);
        }
        return;
    }
    // The attract stage is always the demo while it is behind a menu: a screen that is not "over the title" may have
    // turned the demo off, and a non-demo stage here would play its own music and sounds over the title's.
    if (viewer.playing() && !viewer.demo()) viewer.setDemo(true);
    if (viewer.playing() && viewer.demo()) {
        ++demoTick;
        // Stuck (no progress for 12 ticks) or every 3 s: a jump held for 22 ticks; a short calm walk otherwise.
        if (viewer.playerX() > demoLastX + 0.5f) { demoStuck = 0; demoLastX = viewer.playerX(); }
        else ++demoStuck;
        if (demoJump > 0) --demoJump;
        else if (demoStuck > 12 || demoTick % 180 == 90) { demoJump = 22; demoStuck = 0; }
        mvr::PlayerInput in;
        in.right = true;
        in.run = (demoTick / 240) % 2 == 1;  // walk, then run a while
        in.jump = demoJump > 4;
        viewer.setTestInput(in);
        mvr::Audio::get().setSeMuted(true);
        viewer.tick();
        mvr::Audio::get().setSeMuted(false);
        const auto ev = viewer.takeEvent();
        if ((ev != mvr::LevelViewer::Event::None || demoTick > 60 * 90) && !attractFx.active()) attractFx.start(Fx::FadeOut, 40);
        return;
    }
    mvr::Audio::get().setSeMuted(true);  // the world's sounds stay off behind the title
    viewer.tick();
    mvr::Audio::get().setSeMuted(false);
    viewer.takeEvent();  // nothing should come out of the scenery; never let one reach play
    const double maxX = std::max(0, viewer.level().widthTiles * 16 - mvr::screenLayout().worldW);
    attractX = std::min(attractX + kAttractSpeed, maxX);
    // panCamera keeps last tick's position, so the frames between ticks are interpolated: a sub-pixel pan in smooth (free)
    // rendering, whole pixels only in pixel mode (LevelViewer::render). setCamera reset both and stepped 1 px every 2 ticks.
    if (viewer.scenery()) viewer.panCamera(attractX, viewer.cameraY());
    else viewer.setCamera(attractX, viewer.cameraY());
    if ((attractX >= maxX || ++demoTick >= 60 * 20) && !attractFx.active()) attractFx.start(Fx::FadeOut, 40);
}

void AppContext::showIntro(bool afterDeath) {
    bool selecting = false;
    {  // the row of heroes uses the playing style's own sheets (the ones the level draws them with)
        SpriteSheet heads[5];
        for (size_t i = 0; i < character::kNames.size(); ++i) heads[i] = viewer.characterHead(character::kNames[i]);
        // Demo 2.1's character select (character::introPlan / introRoster [C]): a stage listing 2+ playable heroes gets the
        // blocking select, the first listed one highlighted; a stage listing nobody keeps the non-blocking card with every
        // playable hero and the Options choice (the roster rule, ours). After a death / time-up the hero is kept (flag +0x24).
        // Skip Stage Intro: no select and no forced first hero (the Options hero plays when the stage lists it).
        const character::IntroPlan plan = character::introPlan(
            viewer.stageListedCharacters(),
            [&](const std::string& who) { return viewer.characterAvailable(who) && viewer.styleRules().characterAllowed(who); },
            viewer.character(), afterDeath, config.skipStageIntro);
        const std::vector<int>& roster = plan.roster;
        selecting = plan.selecting;
        if (!plan.startAs.empty()) viewer.setCharacter(plan.startAs);  // 2.1 highlights (and starts as) the first listed hero
        intro.setRoster(roster);
        // Only one hero can play here while another was chosen: say so on the card instead of a silent swap (Beta 5.1).
        intro.setForcedNote(!afterDeath && roster.size() == 1 && character::normalize(config.character) != viewer.character()
                                ? std::string("This level: ") + character::displayName(viewer.character()) + " only"
                                : std::string());
        intro.setHeads(heads, viewer.textures());
    }
    intro.setHd(StyleCatalog::isHdStyle(viewer.dataDirs(), viewer.styleName()));  // HD style: the character art is smooth (hd-ui-art)
    const std::string credited = viewer.currentFile().empty() ? std::string() : creditedCreator(viewer.currentFile());  // a Discord level: its forum author
    intro.open(viewer.worldTitle(), viewer.lives(), viewer.infiniteLives(), credited.empty() ? viewer.level().creator : credited, viewer.character());
    intro.setSelecting(selecting);  // waits for the pick (StageIntroCard::setSelecting)
    intro.setWorldLabel(mvr::StageIntroCard::worldLabelFor(viewer.hudWorldName(), viewer.worldTitle()));  // "WORLD 1-3" in the top strip
    intro.setAbilities(viewer.abilityFlags());  // ability cards along the bottom (GameStateStageIntro FUN_005e6c30)
    intro.setClearConditions(viewer.clearConditions());  // the clear condition card above them (ours, MM2)
    // A level made with a style pack this game does not have (Beta 6, "why are all levels just smb1"): say which built-in
    // style stands in for it (StyleCatalog::canonical picks the nearest one). Once per level open: this intro also runs after
    // every death and time-up, the note does not (LevelViewer::takeMissingPackNote).
    if (const std::string note = viewer.takeMissingPackNote(); !note.empty()) gameToasts.push(note);
    screen = config.skipStageIntro ? ScreenId::Play : ScreenId::Intro;
    // StageIntro starts with a 40-frame fade in (GameStateTitle.c:293, confirmed).
    if (screen == ScreenId::Intro) fx.start(Fx::FadeIn, 40);
    else fx.clear();
}

void AppContext::startLevel(size_t index) {
    lastPlayed = index;
    stageFrames = 0;  // CLEAR TIME counts from here (a death keeps counting, as the run goes on)
    if (clearCheck) { clearRec.clear(); viewer.setInputRecorder(&clearRec); viewer.setStopAtGoal(true); }
    else viewer.setInputRecorder(nullptr);
    if (!clearCheck && run == Run::None) viewer.setStopAtGoal(false);  // a stop-at-goal left by the editor playtest must not leak into free play
    viewer.setPlaceholderDrawer(nullptr);
    if (!openLevelOrToast(index)) { backFromFailedLoad(); return; }  // missing / damaged file: a toast, back to the list
    viewer.setPlaying(true);
    viewer.releaseInput();
    attractFx.clear();
    showIntro();
}

// A stage that could not be opened (the caller already put up the toast): nothing playing, back where play was started
// from, with leavePlay's routing: a run (adventure / pack / challenge / tutorial) to its map or picker, the editor's
// play-test back into the editor when its file opens, the LEVELS hub tab, MY LEVELS, else the title.
void AppContext::backFromFailedLoad() {
    clearCheck = false;
    viewer.setInputRecorder(nullptr);
    viewer.setStopAtGoal(false);
    viewer.setPlaying(false);
    viewer.setDemo(false);
    viewer.releaseInput();
    attractStale = true;
    const PlayFrom from = playFrom;
    if (run == Run::Adventure && worldMap.areas.empty()) {  // no world map: openMap would replay this course at once (a loop)
        playFrom = PlayFrom::Title;
        endRun();
        openAttract();
        fx.start(Fx::FadeIn, 40);
        openSlots();
        return;
    }
    if (run != Run::None) { playFrom = PlayFrom::Title; runToPicker(); return; }  // endRun, then its map / picker
    endRun();
    if (from == PlayFrom::Editor) {
        const std::string file = viewer.currentFile();
        const bool toMine = editorToMyLevels;
        if (!file.empty() && mvr::LevelViewer::canOpen(file) && openInEditor(file, fromHub)) { editorToMyLevels = toMine; return; }
    }
    playFrom = PlayFrom::Title;
    if (levelsHub && from == PlayFrom::Levels) { levelsHub->resume(); screen = ScreenId::Levels; }
    else if (levelsHub && from == PlayFrom::MyLevels) openMyLevels();
    else { toTitle(false); return; }
    fx.start(Fx::FadeIn, 20);
}
// Title -> StageIntro: circle closing on the screen centre, 30 frames (FUN_004E46F0, confirmed).
void AppContext::startFromTitle(size_t index) {
    transition(Fx::CircleClose, 30, [&, index] { viewer.newGame(); startLevel(index); });
}
// During a clear check: restart on a failure, finish on the goal. Returns Event::None once it has handled the event.
mvr::LevelViewer::Event AppContext::clearCheckEvent(mvr::LevelViewer::Event ev) {
    using E = mvr::LevelViewer::Event;
    if (ev == E::None) return ev;
    if (ev == E::Cleared) {
        const std::vector<uint8_t> rec = clearRec;
        const std::string file = clearCheckFile;
        const size_t idx = lastPlayed;
        clearCheck = false;
        viewer.setInputRecorder(nullptr);
        viewer.setStopAtGoal(false);
        transition(Fx::FadeOut, 30, [&, rec, file, idx] {
            std::string msg, code, err, why;
            if (!mvr::levelFileToCode(file, code, err, mvr::kLatestLevelCodeVersion, mvr::profile::uploadName())) {
                msg = "Clear check passed, but the level could not be read: " + err;
            } else {
                mvr::ClearProof proof;
                proof.frames = static_cast<int>(rec.size());
                proof.fps = mvr::kClearFps;
                proof.clearMs = static_cast<int>(rec.size() * 1000 / mvr::kClearFps);
                // The game re-plays its own recording first: only a replay that really clears goes to the server.
                const bool replays = mvr::verifyReplay(viewer, idx, rec, why);
                if (replays) proof.replay = mvr::encodeReplay(rec);
                onlineStore->saveProof(mvr::levelCodeCrc(code), proof);
                char t[32];
                std::snprintf(t, sizeof t, "%.1f", proof.clearMs / 1000.0);
                msg = std::string("Clear check passed in ") + t + " s. You can upload it now." +
                      (replays ? "" : " (replay not checked: " + why + ")");
            }
            viewer.setPlaying(false);
            levelsHub->resume();
            levelsHub->notify(msg);
            screen = ScreenId::Levels;
            fromHub = false;
        });
        return E::None;
    }
    // Died, TimeUp or GameOver: start the check again from the beginning.
    transition(Fx::FadeOut, 20, [&] { viewer.newGame(); startLevel(lastPlayed); });
    return E::None;
}
// --- Stage Pack / Challenge runs ---
void AppContext::ensurePacks() {
    if (packsScanned) return;
    packs = mvr::scanStagePacks(args.dataDirs, saveDir);
    packsScanned = true;
}

void AppContext::endRun() {
    if (run == Run::Adventure && advSlot >= 0) {  // leaving an adventure: keep the time played
        mvr::adventure::Slot& s = saves.slot(advSlot);
        s.playSeconds += advFrames / 60;
        s.lastPlayed = std::time(nullptr);
        advFrames = 0;
        if (!saves.save()) SDL_Log("Could not save %s", saves.file().c_str());
    }
    tutTip = -1;
    workshop.cancelRun();
    run = Run::None;
    viewer.setStopAtGoal(false);
    viewer.setTimePercent(100);
}
std::string AppContext::levelSourceId(const std::string& path) const {
    const fs::path p(path);
    if (mvr::isInFolder(path, (fs::path(saveDir) / "Downloaded").string())) {
        const std::string stem = p.stem().string();  // "<Title> [<ID>]" (LevelsHub keeps that name for ONLINE)
        const size_t a = stem.rfind('['), b = stem.rfind(']');
        if (a != std::string::npos && b != std::string::npos && b > a + 1) return "online:" + stem.substr(a + 1, b - a - 1);
        return "online:" + stem;
    }
    std::error_code ec;
    const fs::path full = fs::weakly_canonical(p, ec);
    for (const std::string& d : args.dataDirs) {
        const fs::path root = fs::weakly_canonical(fs::path(d), ec);
        const fs::path rel = full.lexically_relative(root);
        if (!rel.empty() && *rel.begin() != "..")
            return "official:" + (root.filename() / rel).generic_string();
    }
    return "official:" + p.filename().generic_string();
}

void AppContext::openStageClear() {
    const std::string file = viewer.currentFile();
    const int64_t ms = static_cast<int64_t>(stageFrames) * 1000 / 60;  // the game runs 60 ticks a second
    StageRecords::Result rec;
    if (!file.empty()) {
        rec = stageRecords.add(StageRecords::keyFor(file), ms, viewer.score());
        if (!stageRecords.save()) SDL_Log("Could not save the stage records");
    } else {
        rec.best = {ms, viewer.score()};  // a new, unsaved level: shown, not kept
    }
    // The level's own name, never the downloaded file's "[online id]" (displayNameFor via worldTitle; Anthony, Beta 6).
    const std::string title = viewer.worldTitle();
    const std::string back = backLabel();  // where the stage was started from (Anthony)
    stageClear.open(title, ms, viewer.score(), rec, back, !file.empty());
    {  // the clear conditions' results ("Collect 50 coins   50 / 50"), as Mario was at the goal (ours, MM2)
        std::vector<mvr::clearui::ResultRow> rows;
        for (const mvr::clearcond::Condition& c : viewer.clearConditions())
            rows.push_back(mvr::clearui::resultRow(c, viewer.clearProgress(), viewer.clearGoalLive()));
        stageClear.setConditionRows(std::move(rows));
    }
    screen = ScreenId::StageClear;
}

void AppContext::leaveClearedStage() { leavePlay(); }

std::string AppContext::backLabel() const {
    switch (run) {
        case Run::Adventure: return "Back to World map";
        case Run::Pack: return "Back to Stage Packs";
        case Run::Challenge: return "Back to Challenge";
        case Run::Tutorial: return "Back to title";
        default: break;
    }
    switch (playFrom) {
        case PlayFrom::Levels:
            return levelsHub && levelsHub->tab() == mvr::LevelsHub::Tab::Online ? "Back to Online" : "Back to Levels";
        case PlayFrom::MyLevels: return "Back to My Levels";
        case PlayFrom::Editor: return "Back to editor";
        default: return "Go to Title";  // only a stage started from the title itself (Demo 2.1's "Go to Title")
    }
}

void AppContext::leavePlay() {
    const PlayFrom from = playFrom;
    const std::string file = viewer.currentFile();
    if (run == Run::None && from == PlayFrom::Editor && !file.empty()) {  // back into the editor on the level (its own fade)
        const bool toMine = editorToMyLevels;
        viewer.setStopAtGoal(false);
        openInEditor(file, fromHub);
        editorToMyLevels = toMine;  // leaving the editor still goes where it was opened from
        return;
    }
    transition(Fx::FadeOut, 30, [this, from, file] {
        const Run was = run;
        viewer.setStopAtGoal(false);
        if (was == Run::None && levelsHub && (from == PlayFrom::Levels || from == PlayFrom::MyLevels)) {
            // b6-exithang (Anthony: "died, tried exiting a level, not responding ... it went to another level"): straight
            // back to the list. toTitle() here loaded a random title stage (openAttract: a full blocking level load, seconds
            // for a big Wonder / SM64 one) that the hub then covered. The played stage stays in the viewer, stopped; the
            // title stage loads when a screen that shows it comes up (attractStale, AppContext::tick / Levels Back).
            playFrom = PlayFrom::Title;
            viewer.newGame();
            viewer.setPlaying(false);
            viewer.setDemo(false);
            viewer.releaseInput();
            attractStale = true;
            if (from == PlayFrom::Levels) { levelsHub->resume(); screen = ScreenId::Levels; }  // same tab and row
            else openMyLevels(file);                                                         // on the level just played
            fx.start(Fx::FadeIn, 40);
            return;
        }
        toTitle(false);
        if (was != Run::None) runToPicker();  // its own list (progress lost)
    });
}

// The title's Create tile and the editor's way back (Beta 5, Anthony: the separate MY LEVELS screen had no Back and "felt
// weird"): the LEVELS hub's MY LEVELS tab, one screen and one code path with LEVELS > My levels. Its Back pill goes to the
// title, where both ways in start.
void AppContext::openMyLevels(const std::string& focusPath) {
    if (!levelsHub) return;
    levelsHub->openMine(focusPath);
    fromHub = true;
    screen = ScreenId::Levels;
}

bool AppContext::openInEditor(const std::string& path, bool backToHub) {
    editorToMyLevels = false;  // MY LEVELS sets it again after this call
    if (path.empty()) return false;
    std::string target = path;
    bool copied = false;
    if (!mvr::isInFolder(path, saveDir)) {  // not the player's own: edit a marked copy, never the shipped file
        const mvr::FileResult r = mvr::copyForEditing(path, saveDir, levelSourceId(path));
        if (!r.ok) {
            SDL_Log("Open in Editor: %s", r.error.c_str());
            return false;
        }
        target = r.path;
        copied = true;
        if (levelsHub) levelsHub->rescanMine();
    }
    fadeThrough([this, target, copied, backToHub] {
        endRun();
        clearCheck = false;
        fromHub = backToHub;
        viewer.setPlaying(false);
        if (!openLevelOrToast(viewer.addLevelFile(target))) {  // missing / damaged: a toast, the editor never opens on nothing
            if (backToHub && levelsHub) { levelsHub->resume(); screen = ScreenId::Levels; }
            else { title->showMenu(); screen = ScreenId::Title; }
            return;
        }
        editor->open();
        if (copied) editor->notice("Editing a copy: " + fs::path(target).stem().string());
        screen = ScreenId::Editor;
    });
    return true;
}

// Opens a run's stage (stage intro next). keepPower: Mario's power-up carries over (lives / score always do).
void AppContext::openRunStage(const std::string& path, bool keepPower) {
    runStage = path;
    viewer.setStopAtGoal(true);
    const size_t idx = viewer.addLevelFile(path);
    lastPlayed = idx;
    viewer.setPlaceholderDrawer(nullptr);
    if (keepPower) viewer.openNextStage(idx);
    else viewer.openLevel(idx);
    if (viewer.loadFailed()) {  // a pack / adventure / tutorial stage file missing or damaged: a toast, never a crash
        gameToasts.push(viewer.loadError() == mvr::LevelViewer::kOutOfMemoryError ? viewer.loadError()
                                                                                    : mvr::LevelViewer::openErrorText(path), true);
        backFromFailedLoad();
        return;
    }
    viewer.setPlaying(true);
    viewer.releaseInput();
    attractFx.clear();
    showIntro();
}

bool AppContext::startPack(size_t i) {
    ensurePacks();
    const std::string first = i < packs.size() ? mvr::firstStage(packs[i]) : std::string();
    if (first.empty()) return false;
    packIndex = i;
    run = Run::Pack;
    fromHub = false;
    viewer.setTimePercent(100);
    transition(Fx::CircleClose, 30, [&, first] { viewer.newGame(); openRunStage(first, false); });
    return true;
}

void AppContext::openPackPicker() {
    ensurePacks();
    packScreen.open(packs, static_cast<int>(packIndex));
    screen = ScreenId::StagePack;
}

void AppContext::openChallenge() {
    challengeScreen.open(&records);
    screen = ScreenId::Challenge;
}
// --- Classic Adventure (1.0 Beta 4, ours) ---
void AppContext::ensureAdvPath() {
    if (advPathBuilt) return;
    ensurePacks();
    if (!packs.empty()) advPath = mvr::adventure::buildPath(packs[mvr::defaultStagePack(packs)]);
    advPathBuilt = true;
}

void AppContext::openSlots() {
    ensureAdvPath();
    if (advPath.courses.empty()) { startFromTitle(0); return; }  // no Classic pack in the data: the old NEW GAME
    saves.load();
    const int last = saves.lastPlayedSlot();
    slotScreen.open(saves, advPath, last >= 0 ? last : 0);
    screen = ScreenId::Adventure;
}
// Autosave: the slot takes the viewer's lives, coins, score and power-up (takeStats) and the time played.
void AppContext::saveAdventure(bool takeStats) {
    if (advSlot < 0) return;
    mvr::adventure::Slot& s = saves.slot(advSlot);
    if (takeStats) {
        s.lives = std::max(0, viewer.lives());
        s.coins = viewer.coins();
        s.score = viewer.score();
        s.big = viewer.playerBig();
        s.form = viewer.playerForm();
    }
    s.playSeconds += advFrames / 60;
    advFrames %= 60;
    s.lastPlayed = std::time(nullptr);
    if (!saves.save()) SDL_Log("Could not save %s", saves.file().c_str());
}
// Starts course `course` of the open slot with the slot's lives, coins, score and power-up.
void AppContext::playCourse(int course) {
    if (advSlot < 0 || course < 0 || course >= static_cast<int>(advPath.courses.size())) return;
    const mvr::adventure::Slot s = saves.slot(advSlot);
    const std::string path = advPath.courses[static_cast<size_t>(course)].path;
    run = Run::Adventure;
    fromHub = false;
    advCourse = course;
    advFrames = 0;
    viewer.setTimePercent(100);
    transition(Fx::CircleClose, 30, [&, path, s] {
        viewer.newGame();
        viewer.setRunStats(s.lives, s.coins, s.score);
        openRunStage(path, false);
        if (run != Run::Adventure) return;  // the course file failed (toast, back to the map): the armed card and the save stay
        viewer.setPowerState(s.big, s.form);
        // The Shop card picked on the map (ours): used up here when this course allows it, else it stays in the inventory.
        mvr::adventure::Slot& live = saves.slot(advSlot);
        if (live.armedCard &&
            mvr::mapshop::cardUsable(live.armedCard, viewer.abilitiesRestricted(), !viewer.clearConditions().empty(), viewer.abilityFlags())) {
            viewer.grantAbility(mvr::mapshop::useArmed(live));
            intro.setAbilities(viewer.abilityFlags());  // the intro's cartridge row shows the card too
            saveAdventure(false);
        }
    });
}
// The slot's world map: cleared courses re-sync the revealed paths (older saves), Mario on his saved node.
void AppContext::openMap() {
    if (!worldMapTried) {
        worldMapTried = true;
        // The data-driven map first: Super Mario Bros. Deluxe's world map, ripped from the player's own ROM into a game data
        // folder (WorldMaps/smbdx/map.json, tools/worldmap/smbdx_rip); else our own classic map. Later a stage pack names its own.
        if (!mvr::worldmap::loadById(args.dataDirs, "smbdx", worldMap) &&
            !mvr::worldmap::load(mvr::changelog::searchDirs(), "classic.json", worldMap))
            SDL_Log("World map not found (WorldMaps/smbdx or Ours/WorldMap/classic.json): playing courses in order");
        mapScreen.loadArt(window.renderer(), mvr::changelog::searchDirs());
        mapScreen.loadMario(spriteDir);
        { SpriteSheet cards; if (mvr::abilities::loadImprovedSheet(args.dataDirs, cards)) mapScreen.setCards(std::move(cards)); }  // the Shop's card pictures
        mapScreen.setPreview([&](const std::string& stem) {
            const int i = advPath.indexOf(stem);
            if (i < 0) return stem;
            mvr::LevelInfo li = mvr::levelInfoFor(advPath.courses[static_cast<size_t>(i)].path, mvr::LevelSource::Game, "");
            mvr::loadMeta(li);
            std::string t = stem;
            if (!li.title.empty() && li.title != stem) t += "  " + li.title;
            if (!li.creator.empty()) t += "  by " + li.creator;
            return t;
        });
    }
    if (advSlot < 0) return;
    mvr::adventure::Slot& s = saves.slot(advSlot);
    if (worldMap.areas.empty()) { playCourse(std::max(0, advPath.indexOf(s.course))); return; }
    mvr::worldmap::syncFromCleared(worldMap, s.cleared, s.map);
    run = Run::None;
    mapScreen.open(worldMap, s.map, {"MARIO", s.lives, s.coins, s.score});
    mapScreen.setShop(&s);  // the Shop spends this slot's banked coins (game/levels/MapShop.h)
    screen = ScreenId::Map;
}
// A yes / no question over the current screen; `then` gets the answer (the screen it sets is the next one).
void AppContext::importOldLevels() {
    static const char kFilter[] = "Mario Multiverse (Mario.exe or a level)\0*.exe;*.sfmb_map;*.map\0All files\0*.*\0";
    const std::string picked = mvr::openFileDialog("Import from an older version: pick its Mario.exe",
                                                   std::string(kFilter, sizeof kFilter), "");
    if (picked.empty()) {
#ifdef _WIN32
        levelsHub->notify("Import: nothing picked");
#else
        levelsHub->notify("Import: copy the old game's Resources/Map levels into MyLevels (no file picker here)");
#endif
        return;
    }
    const mvr::importold::Result res = mvr::importold::importLevels(mvr::importold::findRoot(picked), saveDir, args.dataDirs);
    if (res.levels + res.downloaded > 0) levelsHub->resume();
    levelsHub->notify(res.summary());
}

void AppContext::askYesNo(const std::string& q, const std::string& no, const std::string& yes, std::function<void(bool)> then,
                          mvr::kit::Icon icon) {
    ask.open(q, no, yes, icon);
    askThen = std::move(then);
    screen = ScreenId::Ask;
}

bool AppContext::openLevelOrToast(size_t index) {
    if (viewer.openLevel(index)) return true;
    const std::string path = index < viewer.levelCount() ? viewer.levelPath(index) : std::string();
    gameToasts.push(viewer.loadError() == mvr::LevelViewer::kOutOfMemoryError ? viewer.loadError()
                                                                                : mvr::LevelViewer::openErrorText(path), true);
    attractStale = true;  // the viewer holds an empty stage now: the title stage loads again where a screen shows it
    return false;
}

bool AppContext::tutorialReady() {
    if (!tutTried) {
        tutTried = true;
        tutLoaded = mvr::tutorial::load(mvr::changelog::searchDirs(), tutScript, tutPath);
        if (!tutLoaded) SDL_Log("Tutorial level not found (Ours/Tutorial/tutorial.json)");
    }
    return tutLoaded;
}
// The tutorial level as a run of its own; `then` runs when it ends (cleared, game over or Go to Title = skipped).
void AppContext::startTutorial(std::function<void()> then) {
    if (!tutorialReady()) { if (then) then(); return; }
    endRun();
    afterTutorial = std::move(then);
    run = Run::Tutorial;
    fromHub = false;
    tutTracker.reset();
    tutTip = -1;
    viewer.setTimePercent(100);
    transition(Fx::CircleClose, 30, [&] { viewer.newGame(); openRunStage(tutPath, false); });
}
// The first time Adventure or LEVELS is picked: offer the tutorial once (config "TutorialOffered").
void AppContext::offerTutorial(std::function<void()> then) {
    if (config.tutorialOffered || !tutorialReady()) { then(); return; }
    config.tutorialOffered = true;
    if (!config.save(configPath)) SDL_Log("Could not save %s", configPath.c_str());
    askYesNo("First time here? Play the short tutorial?", "No, skip it", "Yes, show me!", [&, then](bool yes) {
        if (yes) startTutorial(then);
        else then();
    });
}

void AppContext::openPlanet() {
    mvr::LevelInfo li = mvr::levelInfoFor(challenge.current(), mvr::LevelSource::Game, "");
    mvr::loadMeta(li);
    planetScreen.open(challenge, li.title.empty() ? li.name : li.title, li.creator);
    screen = ScreenId::Planet;
}
// ChallengeSummary: the run's score (stages cleared) goes to the local leaderboard.
void AppContext::finishChallenge(const std::string& head) {
    const int cleared = challenge.clearedCount();
    const bool best = records.submit(challenge.difficulty(), challenge.lifeMode(), cleared, mvr::formatDate(std::time(nullptr)));
    if (best && !records.save()) SDL_Log("Could not save the challenge records");
    summary.open(head, {std::string(mvr::challengeDifficultyName(challenge.difficulty())) + "  " +
                            mvr::challengeLifeModeName(challenge.lifeMode()),
                        "Cleared " + std::to_string(cleared) + (best ? "  New best!" : ""),
                        "Score " + std::to_string(viewer.score())});
    challenge.end();
    screen = ScreenId::Summary;
}
// Back from a run to its picker, the attract stage behind it.
void AppContext::runToPicker() {
    const Run was = run;
    endRun();
    openAttract();
    fx.start(Fx::FadeIn, 40);
    if (was == Run::Challenge) openChallenge();
    else if (was == Run::Adventure) { if (advSlot >= 0) openMap(); else openSlots(); }
    else if (was == Run::Tutorial) {
        auto then = std::move(afterTutorial);
        afterTutorial = nullptr;
        title->showMenu();
        screen = ScreenId::Title;
        if (then) then();
    } else openPackPicker();
}

void AppContext::toTitle(bool pressStart) {
    playFrom = PlayFrom::Title;
    openAttract();
    if (pressStart) title->reset();
    else title->showMenu();
    screen = ScreenId::Title;
    fx.start(Fx::FadeIn, 40);  // ours
}

void AppContext::openOptions(ScreenId from) {
    options.config = config;
    // Beta 6 #24a (roster rule): in a level (the pause menu) Peach is offered only where that style has a real Peach sheet;
    // from the title / main menu, when any installed style ships one (she is then played only in those styles).
    if (from == ScreenId::Pause) {
        options.peachAvailable = viewer.characterAvailable("Peach") && viewer.styleRules().characterAllowed("Peach");
    } else {
        if (peachInAnyStyle < 0) {
            peachInAnyStyle = 0;
            const StyleCatalog& cat = viewer.catalog();
            for (const std::string& style : cat.styles()) {
                for (const std::string& dir : cat.spriteDirs(style))
                    if (mvr::vfs::exists(fs::path(dir) / "PeachSmall.sprite")) { peachInAnyStyle = 1; break; }
                if (peachInAnyStyle) break;
            }
        }
        options.peachAvailable = peachInAnyStyle == 1;
    }
    options.open();
    optionsReturn = from;
    screen = ScreenId::Options;
}
// The profile icon every online upload carries (empty icon = a blank, unpainted avatar: none is sent).
void AppContext::syncCreator() {
    const mvr::profile::Profile& pr = mvr::profile::current();
    bool painted = false;
    for (int i = 0; i < pr.avatar.w * pr.avatar.h && !painted; ++i)
        painted = mvr::pixelart::channel(pr.avatar.get(i % pr.avatar.w, i / pr.avatar.w), 3) != 0;
    onlineService->setCreator(painted ? mvr::pixelart::encode(pr.avatar) : std::string(), mvr::profile::avatarBgArgb(pr.avatarBg),
                             mvr::profile::uploadName());
}

void AppContext::saveConfig() {
    if (!config.save(configPath)) SDL_Log("Could not save %s", configPath.c_str());
    syncCreator();  // the profile (name, icon) may have changed
}
// Options > Wonder 3D backgrounds > "Restart now" (Anthony: "Shouldn't it restart it for me?"): save the config, start a
// new copy (same exe, arguments and working folder), then quit the normal way. If it fails the game keeps running.
bool AppContext::restartGame() {
    const bool started = mvr::relaunch::restart([this] {
        const bool ok = config.save(configPath);
        if (!ok) SDL_Log("Could not save %s", configPath.c_str());
        return ok;
    }, mvr::relaunch::launchPlan());
    if (started) quit = true;
    else gameToasts.push("Could not restart the game. Close it and start it again to apply.", true);
    return started;
}
// A server was chosen (known list or typed): remember it, point the online code at it, forget the old server's list.
void AppContext::useServer(const std::string& url) {
    config.onlineServer = url;
    options.config.onlineServer = url;
    onlineCfg.onlineServer = url;
    saveConfig();
    onlineService->setBase(url);
    levelsHub->onlineServerChanged();
    serverScreen.setCurrent(url);
    serverScreen.setStatus(mvr::serverIsSecure(url) ? "Saved. Press Test connection." : "Saved. This address is not encrypted (http). Press Test connection.");
    options.setOnlineStatus("tap to test", "");
}

void AppContext::openServerScreen() {
    serverScreen.open(mvr::loadKnownServers(mvr::changelog::searchDirs(), mvr::vfs::userDir()), onlineCfg.onlineServer);
    screen = ScreenId::Server;
}
// Avatar painter (R6, ours): Save keeps the picture as the profile's avatar and returns to the profile screen;
// Esc / Cancel returns without saving.
void AppContext::handleAvatar(const SDL_Event& e) { avatarResult(avatarPaint.handleEvent(e)); }

void AppContext::avatarResult(mvr::PixelArtEditor::Result r) {
    switch (r) {
        case mvr::PixelArtEditor::Result::Save: {  // C1b: into its slot (a new one, or the one being edited); it becomes the avatar
            mvr::profile::Profile p = mvr::profile::current();
            int idx = paintSlot;
            if (idx >= 0) mvr::profile::setSlot(p, idx, avatarPaint.bitmap());
            else idx = mvr::profile::addSlot(p, avatarPaint.bitmap());
            if (idx >= 0) mvr::profile::useSlot(p, idx);
            else { p.avatar = avatarPaint.bitmap(); p.activeSlot = -1; }  // no free slot: still the current avatar
            mvr::profile::setCurrent(p);
            saveConfig();
            avatarPick.open(avatarIcons, mvr::profile::current().avatar, mvr::profile::current().slots, mvr::profile::current().activeSlot);
            screen = ScreenId::PickIcon;
            break;
        }
        case mvr::PixelArtEditor::Result::Cancel:
            avatarPick.open(avatarIcons, mvr::profile::current().avatar, mvr::profile::current().slots, mvr::profile::current().activeSlot);
            screen = ScreenId::PickIcon;
            break;
        case mvr::PixelArtEditor::Result::None: break;
    }
}

void AppContext::openPaint(int slot) {  // C1b: open the painter on slot slot (-1 = a new one, starting from the current avatar)
    paintSlot = slot;
    nlohmann::json pictures = nlohmann::json::array();
    const mvr::profile::Profile& cur = mvr::profile::current();
    pictures.push_back(mvr::pixelart::makeEntry("Avatar", slot >= 0 && slot < static_cast<int>(cur.slots.size()) ? cur.slots[static_cast<size_t>(slot)] : cur.avatar));
    if (avatarPaint.open(pictures, 0)) screen = ScreenId::Avatar;
}

void AppContext::openPause() {
#if MVR_LAN
    if (lanGame.connected()) {
        viewer.releaseInput();
        lanGame.pause();
        return;
    }
#endif
    viewer.releaseInput();
    {  // Edit level (Open in Editor): not in a Challenge (a scored run), not for a stage that has no file
        const std::string file = viewer.currentFile();
        pause.setEditable(!file.empty() && run != Run::Challenge, !file.empty() && !mvr::isInFolder(file, saveDir));
        pause.setBackLabel(backLabel());  // "Back to Levels" / "Back to My Levels" / ... / "Go to Title"
        // The level card under PAUSE (which level this is): title, creator, where it is from and the sub-area Mario is in.
        // Its own saved name, else the file name without a downloaded level's " [online id]" (displayNameFor via worldTitle, the
        // same as the intro card, the clear screen, the hub and the editor; Anthony: "random ass code shouldn't show").
        const std::string title = viewer.worldTitle();
        const std::string credited = file.empty() ? std::string() : creditedCreator(file);  // a Discord level: its forum author
        std::string where;
        if (run == Run::Pack && packIndex < packs.size()) where = "Stage pack: " + packs[packIndex].name;
        else if (run == Run::Adventure) where = "Adventure: " + advPath.packName;
        else if (run == Run::Challenge) where = "Challenge";
        else if (run == Run::Tutorial) where = "Tutorial";
        else if (!file.empty() && mvr::isInFolder(file, (fs::path(saveDir) / "Downloaded").string())) where = "Online level";
        else if (playFrom == PlayFrom::MyLevels) where = "My Levels";
        if (viewer.stage() > 0) where += (where.empty() ? "" : "  -  ") + std::string("Sub-area ") + std::to_string(viewer.stage());
        pause.setLevelInfo(title, credited.empty() ? viewer.level().creator : credited, where);
    }
    pause.open();
    mvr::playSE(pause.sound());  // "Pause" (GameStatePause::vfunction3, confirmed)
    screen = ScreenId::Pause;
    ui = {};
}

UiSkin& AppContext::playSkin() {
    const std::string key = viewer.styleName();
    if (key != packUiKey) {  // the file lookup runs once per style, not every frame
        packUiKey = key;
        packUiWant.clear();
        for (const std::string& d : viewer.styleSpriteDirs())
            if (vfs::exists(fs::path(d) / "UIElement.sprite")) { packUiWant = d; break; }
    }
    const std::string& dir = packUiWant;
    if (dir.empty()) { packUiSkin.reset(); packUiTex.reset(); packUiDir.clear(); return skin; }
    if (dir != packUiDir) {
        packUiDir = dir;
        packUiSkin.reset();
        try {
            packUiTex = std::make_unique<TextureCache>(window.renderer());
            packUiTex->setSearchPaths({dir, spriteDir});
            const bool packHd = vfs::exists(fs::path(dir) / "UIElement@2x.png");  // an HD pack skin: native, smooth
            if (packHd) packUiTex->setHd(true);
            BitmapFont font = vfs::exists(fs::path(dir) / "FontPP.sprite") ? BitmapFont::load(dir) : BitmapFont::load(spriteDir);
            packUiSkin = std::make_unique<UiSkin>(*packUiTex, loadSprite(dir, "UIElement"), std::move(font));
            packUiSkin->setHd(vfs::exists(fs::path(dir) / "UIElement@2x.png"));
        } catch (const std::exception& ex) {
            SDL_Log("style UI skin %s: %s", dir.c_str(), ex.what());
        }
    }
    return packUiSkin ? *packUiSkin : skin;
}

}  // namespace mvr
