#pragma once
// Everything the app's screens share (D1b: was the ~80 locals and 47 lambdas of main() in app/main.cpp).
// Members are declared in main()'s old order, so they are built and destroyed in the same order; the constructor runs
// the old boot steps (with the same boot screen percentages) and start() the old "before the loop" steps.
// docs/screens_refactor.md has the layout. Helpers keep the old lambda names (openAttract, startLevel, openOptions, ...).
#include <SDL.h>
#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>
#include "engine/audio/Audio.h"
#include "engine/audio/PauseMusic.h"
#include "engine/core/GameLoop.h"
#include "engine/platform/GamePad.h"
#include "engine/platform/TouchControls.h"
#include "engine/platform/Window.h"
#include "engine/render/TextureCache.h"
#include "engine/ui/UiKit.h"
#include "game/ui/RunBar.h"
#include "game/editor/Editor.h"
#include "game/editor/PixelArtEditor.h"
#include "game/levels/Adventure.h"
#include "game/levels/MapShop.h"
#include "game/levels/LevelThumbnails.h"
#include "game/levels/OnlineLevelStore.h"
#include "game/levels/OnlineProbe.h"
#include "game/levels/NeoarcStageService.h"
#include "game/levels/OnlineStageService.h"
#include "game/levels/OnlineUploader.h"
#include "game/levels/PlayModes.h"
#include "game/levels/Tutorial.h"
#include "game/levels/WorldMap.h"
#include "game/screens/AppScreen.h"
#include "game/screens/Display.h"
#include "game/screens/LaunchArgs.h"
#include "game/screens/ScreenFlags.h"
#include "game/screens/ScreenId.h"
#include "game/states/AdventureScreens.h"
#include "game/states/AvatarScreens.h"
#include "game/states/GameConfig.h"
#include "game/states/KitDemo.h"
#include "game/states/LevelViewer.h"
#include "game/states/LevelsHub.h"
#include "game/states/GalleryScreen.h"
#include "game/states/HelpScreen.h"
#include "game/states/MailScreen.h"
#include "game/states/MenuScreens.h"
#include "game/states/ShopScreen.h"
#include "game/states/MusicScreen.h"
#include "game/states/SocialScreen.h"
#include "game/states/MyLevelsScreen.h"
#include "game/states/StageClearScreen.h"
#include "game/levels/StageRecords.h"
#include "game/states/NavReturn.h"
#include "game/states/PlayModeScreens.h"
#include "game/states/RoadmapHub.h"
#include "game/states/ServerScreen.h"
#include "game/states/StatsScreen.h"
#include "game/states/ProfileHub.h"
#include "game/states/UpdateScreen.h"
#include "game/states/WorldMapScreen.h"
#include "game/ui/Changelog.h"
#include "game/ui/HeadlineFonts.h"
#include "game/ui/Hud.h"
#include "game/ui/OnScreenKeyboard.h"
#include "game/screens/PadScript.h"
#include "game/ui/SceneTransition.h"
#include "game/update/UpdateCheck.h"
#ifdef __WII__
#include "platform/wii/WiiInput.h"
#endif

#include "game/lan/Coop.h"

namespace mvr {

class BootScreen;

struct AppContext {
#if MVR_LAN
    lan::Coop lanGame;
    void openLan();
    bool lanPlay();
#endif
    AppContext(LaunchArgs args, Window& window, LevelViewer& viewer, BootScreen& boot);
    AppContext(const AppContext&) = delete;
    AppContext& operator=(const AppContext&) = delete;

    void start();     // the attract stage, the --editor / --levels / --options / ... starts, the welcome / What's new screen
    void runLoop();   // the 60 Hz loop until the window closes or the title's Close game
    void shutdown();  // the old end-of-main resets, in the old order (main() then closes audio, SDL_image, the window)

    // --- the loop (AppInput.cpp / AppFrame.cpp) ---
    bool pollEvents();
    bool quitNow = false;  // the editor's "Save changes?" answered on a window close: quit at the next poll
    bool backClicked(const SDL_Event& e) const;  // the shared Back (kit::backButton) under a click
    void backEsc(SDL_Event& e);                   // ... becomes an Esc press
    bool backPressArmed = false;                  // its mouse-up is swallowed
    void tick();
    void render(double alpha);
    ScreenFlags flags() const;  // the current screen's flags (game/screens/ScreenFlags.h)
    AppScreen& current() { return *screens.get(screen); }  // the current screen's object (game/screens/<Name>.cpp)

    // --- shared helpers (the old lambdas of main(); AppContext.cpp) ---
    void openStats();                // Profile on the Stats tab (F8 / pad X on the title: hidden shortcuts)
    void openProfile(int tab = 0);   // the title's player card: the Profile screen, Back returns to the title
    void applyWindow();
    void applyLogo();  // Options > Logo: picks the title / credits logo picture (game/ui/TitleLogos.h)
    void openUpdate();
    using Fx = SceneTransition::Kind;
    void transition(Fx kind, int frames, std::function<void()> then);
    void fadeThrough(std::function<void()> then);
    void irisThrough(std::function<void()> then);
    void openAttract();
    const std::string& titleBgm();
    void playTitleBgm();
    void setTitleBgm(std::string choice);
    void tickAttract();
    // afterDeath: the intro after a death / time-up (2.1 keeps the hero then: no character select).
    void showIntro(bool afterDeath = false);
    void startLevel(size_t index);
    void startFromTitle(size_t index);
    LevelViewer::Event clearCheckEvent(LevelViewer::Event ev);
    void ensurePacks();
    void endRun();
    // Open in Editor (1.0, ours; Anthony): the player's own level (MyLevels) opens itself; any other level (built-in, stage
    // pack, adventure, downloaded) opens a new MyLevels copy "<name> (copy)" with the hidden MvrCopiedFrom mark
    // (game/levels/DesignFingerprint.h). Shipped files are never written. Ends a run, fades into the editor; leaving the
    // editor goes back to LEVELS when backToHub, else to the title. False (nothing happens) when there is no file.
    bool openInEditor(const std::string& path, bool backToHub);
    // The id stored in a copy's MvrCopiedFrom "source": "online:<id>" for MyLevels/Downloaded "<Title> [<id>]" files,
    // else "official:<data folder name>/<path inside it>".
    std::string levelSourceId(const std::string& path) const;
    void openRunStage(const std::string& path, bool keepPower);
    bool startPack(size_t i);
    void openPackPicker();
    void openChallenge();
    void ensureAdvPath();
    void openSlots();
    void saveAdventure(bool takeStats);
    void playCourse(int course);
    void openMap();
    // viewer.openLevel(index), and on a missing / unreadable file an error toast (b6-polish3: was a hard crash). False then:
    // the caller stays where it is (never plays or edits the empty stage).
    bool openLevelOrToast(size_t index);
    void backFromFailedLoad();  // after a failed play load: no run, back to the hub / My Levels / title
    void askYesNo(const std::string& q, const std::string& no, const std::string& yes, std::function<void(bool)> then,
                  mvr::kit::Icon icon = mvr::kit::Icon::Warning);  // the badge picture (Restart now: Reset)
    // Import from an older version (B3d): pick the old game's Mario.exe, copy its levels into MyLevels, say what happened.
    void importOldLevels();
    bool tutorialReady();
    void startTutorial(std::function<void()> then);
    void offerTutorial(std::function<void()> then);
    void openPlanet();
    void finishChallenge(const std::string& head);
    void runToPicker();
    void toTitle(bool pressStart);
    void openOptions(ScreenId from);
    void syncCreator();
    void saveConfig();
    bool restartGame();  // saves the config, starts a new copy, quits; false (a toast, keeps running) when it could not
    void useServer(const std::string& url);
    void openServerScreen();
    void handleAvatar(const SDL_Event& e);
    void avatarResult(mvr::PixelArtEditor::Result r);  // Save / Cancel from the avatar painter (keys, mouse or pad)
    void openPaint(int slot);
    void openPause();
    // A 416x240 menu centred on the UI canvas.
    template <class F>
    void menuArea(F&& draw) {
        window.beginMenuArea();
        draw();
        window.endMenuArea();
    }

    // --- input helpers (AppInput.cpp) ---
    static SDL_Event keyEvent(SDL_Keycode sym, bool down);  // game pad -> the game's own keys
    static SDL_Keycode padDirKey(int button);
    void padMouse(Uint32 type, Uint8 button);
    uint32_t padClickMs = 0;            // the last pad A press (double-click: a second one within kPadDoubleMs nearby)
    double padClickX = -99, padClickY = -99;
    int padScrollDir[2] = {};           // d-pad scroll held in the editor (x, y)
    void onEditorPad(const PadEvent& p);
    void onPad(const PadEvent& p);
    void tickEditorPad();  // once per tick in the editor: the left stick moves the cursor, the right stick scrolls
    // Android (TV remote / D-pad only, Beta 5): the held D-pad or remote arrows move the editor cursor (slow, then faster);
    // held against a screen edge they scroll the level. Called from tickEditorPad.
    void tickDpadCursor();
    void onTouch(const TouchEdge& t);
    void touchFinger(const SDL_Event& e);
    // Lifts every finger held on the overlay (it went away, e.g. Start opened Pause): key-ups to the game, so Mario does
    // not keep running and a finger left on a control does not block taps on the next screen.
    void releaseTouch();
    // The app is going to the background (Android HOME / app switch; the system may kill it there): pauses a running
    // level, writes the editor's auto-save copy and saves settings / stats. SDL delivers this before it blocks (Beta 5).
    void enterBackground();

    // --- state (main()'s old locals, same order) ---
    LaunchArgs args;
    Window& window;
    LevelViewer& viewer;
    BootScreen& boot;
    // Menus use the primary folder's shared sprites.
    std::string spriteDir;
    std::vector<std::filesystem::path> logoDirs;  // where our own pictures (logos, Editor card, stat art) are looked for
    std::string appliedLogo;                      // the logo applyLogo() last showed ("Revival", "Christmas" ...)
    std::unique_ptr<TextureCache> menuTex;
    // b6-loadfix: Mario's run frames for the level-load screen's running-Mario bar (game/ui/RunBar.h, the boot screen's);
    // loaded on the first level load through menuTex.
    runbar::Runner loadRunner;
    bool loadRunnerTried = false;
    UiSkin skin;
    HeadlineFonts headlineFonts;  // each theme's own letters for kit::headline (AppFrame picks them per style)
    // B9 (ours): the pause menu, confirm box and stage-clear screen use the played style's own UIElement.sprite / FontPP.sprite
    // when it ships them (docs/style_packs.md); otherwise the shared skin above.
    UiSkin& playSkin();
    std::unique_ptr<TextureCache> packUiTex;
    std::unique_ptr<UiSkin> packUiSkin;
    std::string packUiDir;
    std::string packUiKey, packUiWant;  // playSkin(): the style looked at last, and its UIElement folder ("" = none)
    RoadmapHub workshop;
    KitDemo kitDemo;  // F7: the UI kit demo (D1)
    StatsScreen statsScreen;  // F8: the profile / stats screen (D3)
    PadScript padScript;      // --pad-script: a pad-only walk (testing)
    OnScreenKeyboard osk;     // the one on-screen keyboard (game/ui/OnScreenKeyboard.h), drawn over any screen
    // True when text should be typed on the on-screen keyboard: a pad is in use, or the platform has no keyboard.
    static bool wantsOsk();
    void oskEvent(const SDL_Event& e);  // pollEvents while osk is open
    Hud hud;
    std::unique_ptr<TitleScreen> title;
    std::string saveDir;  // MyLevels (vfs::userDir())
    std::unique_ptr<Editor> editor;
    GameConfig onlineCfg;  // the same config.json, read once more here because the hub is built before `config` below
    std::string onlineCfgPath;
    bool hadConfig = false;  // a settings file existed before this run (else: the first launch, the welcome screen)
    std::shared_ptr<OnlineStageService> onlineService;
    std::shared_ptr<mvr::NeoarcStageService> neoarcService;  // LEVELS > ONLINE > Server: neoarc (docs/neoarc_server.md)
    std::unique_ptr<LevelsHub> levelsHub;
    std::shared_ptr<OnlineLevelStore> onlineStore;
    std::unique_ptr<OnlineUploader> uploader;
    OnlineProbe onlineProbe;  // Options > Server
    std::unique_ptr<LevelThumbnails> thumbs;
    std::unique_ptr<LevelThumbnails> neoThumbs;  // previews of Discord-list levels that have no picture (MyLevels/.neoarc/generated)
    std::unique_ptr<LevelViewer> thumbViewer;
    bool fromHub = false;  // the level being played / edited was started from LEVELS (going back returns there)
    // Where a free-play stage was started from (Anthony: "Back to ..." must follow where you came from; "to title" only
    // from the title). A run (Adventure, Stage pack, Challenge, Tutorial) goes back to its own list first.
    enum class PlayFrom { Title, Levels, MyLevels, Editor };
    PlayFrom playFrom = PlayFrom::Title;
    std::string backLabel() const;  // "Back to Levels" / "Back to Online" / "Back to My Levels" / "Back to editor" / "Back to World map" / ... / "Go to Title"
    void leavePlay();               // goes there (the list position kept); the stage stops
    // GAME OVER's pills (Continue first): the exit, named by where the stage started or the run's own list (backLabel), and
    // for a run whose exit is not the title already, Main menu (Anthony: "why are we forcing people?").
    std::string gameOverExit() const { return backLabel(); }
    std::string gameOverMenu() const {
        return run == Run::Adventure || run == Run::Pack || run == Run::Challenge ? std::string("Main menu") : std::string();
    }
    PauseMenu pause;
    ConfirmDialog confirm;
    OptionsScreen options;
    ControlsScreen controls;
    ProfileHub profileScreen;  // the Profile screen: tabs Profile | Stats | Items (the title's player card, Options > Profile)
    PixelArtEditor avatarPaint;   // the avatar painter, opened from the profile screen (R6, ours)
    std::vector<std::string> avatarDirs;
    std::vector<std::pair<std::string, pixelart::Bitmap>> avatarIcons;
    // The icon picker and the name screen (game/states/AvatarScreens.h): from Options > Profile, and once on the first launch.
    AvatarPickScreen avatarPick;
    NamePromptScreen namePrompt;
    bool firstRunSetup = false;
    int paintSlot = -1;  // C1b: the avatar slot the painter is editing (-1 = a new slot)
    pixelart::Bitmap avatarFace = pixelart::Bitmap(16, 16);
    std::string avatarFaceOf;
    StageSelectScreen stageSelect;
    CreditsScreen credits;
    MusicScreen musicScreen;  // the title's Music icon (the jukebox)
    SocialScreen socialScreen;  // the title's Messages / Friends icons
    MailScreen mailScreen;      // the title's Mail icon (the local inbox)
    HelpScreen helpScreen;      // the title's ? icon
    GalleryScreen galleryScreen;  // the title's Gallery icon
    ShopScreen shopScreen;        // the title's Shop icon
    ScreenId shopReturn = ScreenId::Title;  // where the Shop's Back goes: the title, or Profile when the rename coupon sent the player here
    bool nameNeedsCoupon = false;   // the name screen was opened from the profile (not the first launch): a changed name spends one coupon
    mvr::kit::Toasts gameToasts;  // short notes over any screen ("Saved to Gallery"), bottom right
    bool screenshotQueued = false;  // F12: the next frame is saved to <user dir>/Screenshots (game/screens/Screenshot.h)
    bool bugReportQueued = false;   // Shift+F12 / Pause > Report a bug: a BugReport zip of the next frame (game/screens/BugReport.h)
    std::vector<mail::Mail> mailAll;  // the inbox, built from the changelog (and the player's name)
    bool mailBuilt = false;
    MyLevelsScreen myLevels;
    StageClearScreen stageClear;  // STAGE CLEAR result card (free play)
    StageRecords stageRecords;    // best time / score per stage (stage_records.json next to config.json)
    int stageFrames = 0;          // play ticks since the stage started (its CLEAR TIME); deaths keep counting  // MY LEVELS (title > Create): the player's levels as cards
    bool editorToMyLevels = false;  // leaving the editor goes back to MY LEVELS (set when it was opened from there)
    void openMyLevels(const std::string& focusPath = {});
    // STAGE CLEAR (free play): records this clear (stage_records.json) and shows the card. leaveClearedStage() goes back where
    // the stage was opened from (LEVELS, MY LEVELS or the title).
    void openStageClear();
    void leaveClearedStage();
    // Update check (game/update/UpdateCheck.h): one silent background ask at startup; a newer version puts a notice on the title.
    UpdateScreen updateScreen;
    ServerScreen serverScreen;  // Options > Server: pick or type the level server
    update::Checker updateChecker;
    update::Info updateInfo;
    bool updateAvailable = false;
    StageIntroCard intro;
    ResultBanner result;
    // Stage Pack / Challenge runs (title cards; game/levels/PlayModes.h, game/states/PlayModeScreens.h).
    enum class Run { None, Pack, Challenge, Adventure, Tutorial };
    Run run = Run::None;
    std::vector<StagePackInfo> packs;
    bool packsScanned = false;
    size_t packIndex = 0;
    std::string runStage;  // the run's stage being played
    StagePackScreen packScreen;
    ChallengeScreen challengeScreen;
    ChallengePlanetScreen planetScreen;
    RunSummaryScreen summary;
    ChallengeRun challenge;
    ChallengeRecords records;
    // Classic Adventure (1.0 Beta 4, ours): three save slots over the default stage pack (game/levels/Adventure.h), saved
    // next to the config (adventure_saves.json + .bak.json), and the screens for it (game/states/AdventureScreens.h).
    adventure::SaveStore saves;
    adventure::Path advPath;
    bool advPathBuilt = false;
    int advSlot = -1, advCourse = -1;
    int64_t advFrames = 0;  // play frames since the slot's time was last saved
    AdventureSlotScreen slotScreen;
    WorldSelectScreen worldScreen;
    // The world map (SMW rules, SMB Deluxe look): game/levels/WorldMap.h, Ours/WorldMap/classic.json.
    worldmap::Map worldMap;
    bool worldMapTried = false, askOverMap = false, castlePrompt = false;
    // The question is over a paused stage (Pause > Options > Restart now): ScreenFlags keeps the stage still (no title demo)
    // and its music held, and the Ask screen leaves the music alone.
    bool askOverPause = false;
    WorldMapScreen mapScreen;
    // What's new / welcome (game/ui/Changelog.h) and a yes / no question with a follow-up (delete a save, the tutorial offer).
    std::vector<changelog::Entry> changes;
    ChangelogScreen changelogScreen;
    ConfirmDialog ask;
    std::function<void(bool)> askThen;
    // First-time tutorial (game/levels/Tutorial.h): its tips by Mario's column; the editor's first-time tips.
    tutorial::Script tutScript;
    std::string tutPath;
    bool tutTried = false, tutLoaded = false;
    tutorial::Tracker tutTracker;
    int tutTip = -1, editorTip = -1;
    std::function<void()> afterTutorial;
    // Settings: config.json next to the exe (Demo 2.1 field names, see game/states/GameConfig.h).
    std::string configPath = "config.json";
    std::string padMappings = "gamecontrollerdb.txt";
    GameConfig config;
    GamePad pads;
    std::vector<PadEvent> padEvents;
#ifdef __WII__
    wii::WiiInput wiiInput;  // Wii Remote / Nunchuk / Classic / GameCube pads and the IR pointer (platform/wii/WiiInput.h)
#endif
    Audio& audio = Audio::get();
    PauseMusic pauseMusic;  // Options > Sound > Music when paused: the fade / hold, ticked in tick()
    GameLoop loop;  // fixed 60 Hz logic; Options > Frame rate sets how often it draws (applyWindow)
    std::array<int, GameConfig::kActionCount> defaultKeys = GameConfig::viewerKeys();  // the level code's own keys; the player's bindings are config.keys

    ScreenId screen = ScreenId::Title;
    ScreenId optionsReturn = ScreenId::Title;  // Options opens from the title or from the pause menu
    int peachInAnyStyle = -1;  // Beta 6 #24a: does any installed style ship a real PeachSmall sheet (-1 = not looked yet)
    NavReturn<ScreenId> profileNav{ScreenId::Options};  // where the profile screen was opened from: Back returns there
    ScreenId changelogReturn = ScreenId::Title;  // What's new opens at start (title) or from Options
    UiInput ui;           // menu presses this frame (key-down edges)
    bool quit = false;

    // Screen transitions (game/ui/SceneTransition.h). A fade out / circle close blocks the screen's update, like
    // the original; `afterFx` runs once the screen is covered.
    SceneTransition fx;
    std::function<void()> afterFx;
    // Title -> editor: the editor opens on the same level zoomed out and eases in to 100 % (ours; none with Reduce motion).
    int editorZoomIn = 0;
    static constexpr int kEditorZoomFrames = 40, kEditorZoomFrom = 55;

    // Attract stage behind the title. The original loads a stage named "Title" (GameStateTitle Init); none ships
    // in Demo 2.1, v5.22 or v7.8, so the title shows the first level and scrolls the camera slowly to the right,
    // fading to black and back to the start at the end (ours: speed, loop, fade). The fade covers only the world.
    static constexpr double kAttractSpeed = 0.5;  // px per frame; ours
    size_t kAttractLevel = 0;
    std::string activeTitleMusic;
    std::vector<size_t> attractPool;
    size_t lastAttractLevel = static_cast<size_t>(-1);
    // b6-exithang: leaving a stage for the LEVELS hub keeps the stage in the viewer (the hub covers the whole screen) instead
    // of loading a random title stage on the spot (a full blocking level load: "not responding", then "another level"). The
    // title stage is loaded when a screen that shows it comes up (AppContext::tick).
    bool attractStale = false;
    size_t attractIdx = 0;  // D2: the title cycles through shuffled stages: each scrolls past, fades out, the next fades in
    SceneTransition attractFx;
    double attractX = 0;
    size_t lastPlayed = 0;  // stage select opens on the last stage played
    // Live title (ours, 1.0 Beta 4, Mario Maker style): the attract stage is really played by a demo Mario who walks right
    // and jumps when something stops him or now and then; sound effects muted and the stage music left to the menu. A death,
    // the goal or the time running out fades back to the start. Falls back to the slow pan if the level has no start.
    int demoTick = 0, demoStuck = 0, demoJump = 0;
    float demoLastX = 0;
    // Clear check (docs/server_api.md "Clear proof"): the creator plays their level once, start to goal, while every tick's input is
    // recorded. Dying or running out of time restarts it from scratch (a replay must start at the very beginning).
    bool clearCheck = false;
    std::string clearCheckFile;
    std::vector<uint8_t> clearRec;
    // Editor cursor (UI units), moved by the left stick; real mouse motion moves it too.
    double padCursorX = 0, padCursorY = 0;
    bool rightScroll[4] = {};  // left, right, up, down held through the right stick
    mvr::PadRepeat padRepeat;  // hold-repeat of a d-pad / stick direction in menus
    void pollPadRepeat();      // once per poll: feeds due repeats to onPad (menus and editor pop-ups only)
    bool dpadCursor[4] = {};   // Android: left, right, up, down held on the D-pad / remote while editing
    bool edgeScroll[4] = {};   // the scroll keys tickDpadCursor holds while the cursor is at an edge
    int dpadTicks = 0;         // how long the D-pad cursor has been moving (it speeds up)
    // Touch (engine/platform/TouchControls.h): a finger on the overlay presses the keys a keyboard or pad would. Play:
    // the arrows, Jump and Run go to the level, Start and Back pause. Menus: a press is an arrow, Enter or Esc. Taps on
    // menu rows still arrive as SDL's synthetic mouse clicks (see the hints in main()).
    TouchControls touch;
    uint32_t lastPadMs = 0;  // SDL ticks of the last pad / TV remote / key input (hides the touch overlay until a touch)
    std::vector<TouchEdge> touchEdges;

    Display display{*this};  // the window and the 3DS bottom screen (game/screens/Display.h)
    ScreenStack screens;     // one object per ScreenId (game/screens/Screens.cpp); made last, destroyed first
};

}  // namespace mvr
