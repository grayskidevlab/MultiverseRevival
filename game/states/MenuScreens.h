#pragma once
#include <functional>
#include <memory>
#include <string>
#include <SDL_keycode.h>
#include <array>
#include <vector>
#include "engine/assets/Sprite.h"
#include "engine/ui/BitmapFont.h"
#include "engine/ui/UiKit.h"
#include "engine/ui/Kit.h"
#include "game/editor/PixelArtEditor.h"
#include "game/levels/ClearCondition.h"
#include "game/ui/MenuPane.h"
#include "game/states/GameConfig.h"
#include "game/levels/LevelLibrary.h"

struct SDL_Renderer;
struct SDL_Rect;
struct SDL_Texture;

namespace mvr {

class Hud;
class LevelThumbnails;

// The game's menu screens: title + main menu, stage select, pause, confirm pop-up, options,
// controls, credits, stage intro card and the GAME OVER / TIME UP banners. Each screen is a
// small state machine: feed it one UiInput per 60 Hz frame with update(), act on the returned
// enum, and play sound() if it is not empty (Resources/Sound/<name>.wav). draw() only draws.
// Nothing here knows about levels or players: the caller owns those and swaps screens.
// Screen size is the original 416x240. Labels in quotes below are strings from Demo 2.1's
// Mario.exe (confirmed as text; which screen and order they belong to is inferred from where
// they sit in the string pool). Findings and status: docs/ui_assets.md "Menu screens".

namespace MenuSound {
constexpr const char* Move = "MenuTok";     // focus moved (UIContainer::vfunction19/20, confirmed)
constexpr const char* Confirm = "MenuTak";  // button activated (confirmed)
constexpr const char* Pause = "Pause";      // GameStatePause::vfunction3 @ 0x004D9950 (confirmed)
}

// Shared by every screen: the last update's sound cue.
class MenuScreenBase {
public:
    const std::string& sound() const { return sound_; }

protected:
    // Turns a UiMenu event into the matching sound cue.
    void cue(UiMenu::Event e);
    std::string sound_;
};

// Title screen (D2, 1.0): "PRESS ANY KEY TO START", then the home screen on the D1 UI kit (engine/ui/Kit.h), over the
// attract stage (the caller scrolls the level behind it; it stays a peaceful camera pan, CLAUDE.md rule 2).
// Home layout (docs/ui_design_system.md 11.1, site/mockups/title.html): a top bar with the profile chip (circle avatar,
// name, country flag) on the left and 8 icon buttons on the right; the logo; the 5 modes in one centred row of picture
// tiles (the selected one scales up, gets the accent rim + glow, its name and hint appear under the row); a footer.
// Three focus zones: Top (chip + icons, Up from the row), Row (the modes), Foot (Credits link, Down from the row).
// Original (2019 build): GameStateTitle draws the logo from the "Etc" sprite at x = W/2
// (vfunction5 @ 0x004E5040) and the credit line in the fixed font at (16, H-20); its Init loads a
// stage named "Title" and plays BGM "Title" (inferred from the string args; no "Title" stage
// ships in Demo 2.1, v5.22 or v7.8). Two logo layouts exist:
//   Release builds (v0.1.0 .. v7.8): Etc frames 0, 1, 2 = "MARIO" / "Multiverse" / "Super
//     Fanmade Mario Bros.", anchored top-centre, drawn at y = 24, 66, 99. Confirmed.
//   Demo 2.1: Etc frame 0 is the whole "Mario Singleverse" logo (205x85, anchor bottom-centre).
// Picture tiles are the Etc sheet pictures of Title.ui (Stage Pack / Single Stage / Stage World, confirmed) and the
// Demo's Challenge picture; the Editor tile is EditorCard.png or drawn by code (ours). The top bar, the tile row, the
// motion, the sounds and every hint line are ours (the 8 icons follow neoarc's later title; the Demo has none).
// Icons whose feature needs the online service (Gallery, Music, Mail, Messages, Shop, Friends) are shown dimmed and
// answer with a toast; Help opens Options, Exit closes the game, the chip opens the profile (all ours).
class TitleScreen : public MenuScreenBase {
public:
    enum class Action { None, NewGame, Continue, StageSelect, StagePack, Challenge, Editor, Options, Credits, Quit, Profile, Music, Messages, Friends, Mail, Help, Gallery, Shop };
    // Mode items (the first six + Options / Credits / Quit keep their numbers for the callers and tests).
    enum Item { kNewGame, kContinue, kStageSelect, kStagePack, kChallenge, kEditor, kOptions, kCredits, kQuit, kItemCount };
    // The top bar: the profile chip then the 8 icons, left to right.
    enum Top { kTopProfile, kTopGallery, kTopMusic, kTopMail, kTopMessages, kTopShop, kTopHelp, kTopOptions, kTopFriends, kTopExit, kTopCount };
    enum class Zone { Top, Row, Foot };

    static constexpr const char* kBgm = "Title";  // BGM name GameStateTitle plays (inferred)
    static constexpr int kLogoY[3] = {24, 66, 99};  // release layout, confirmed
    static constexpr int kLogoBottom = 104;  // Demo 2.1 single-frame logo / TitleLogo.png; placed by eye
    static constexpr int kCardW = 100, kCardH = 64;  // the Etc sheet's picture size (Title.ui, confirmed)
    // Animation lengths in 60 Hz frames (ours).
    static constexpr int kLogoDropFrames = 28, kLogoBounceFrames = 14;
    static constexpr int kLeaveFrames = 14;  // PRESS ANY KEY flicker + flash after a press
    static constexpr int kMenuSlideFrames = 16;
    static constexpr int kShinePeriod = 360, kShineFrames = 48;

    TitleScreen();
    ~TitleScreen();
    TitleScreen(const TitleScreen&) = delete;
    TitleScreen& operator=(const TitleScreen&) = delete;
    // Loads the logo from <logoDir>/Etc.sprite + Etc.png (e.g. a v5.22 / v7.8 Resources/Sprite
    // for the "Mario Multiverse" logo); with an empty logoDir it uses spriteDir. The logo gets its
    // own texture, so a different build's Etc.png never clashes with the game's in TextureCache.
    // Also loads WorldFlag.sprite (the chip's flag) from spriteDir. Without a logo draw() shows a text title.
    void load(const std::string& spriteDir, const std::string& logoDir = "");
    // Loads the mode tiles' pictures now (behind the boot bar) instead of on the first frame that shows them: on the 3DS
    // the Etc sheet took ~5 s the first time the mode row opened.
    void preload(SDL_Renderer* r) const;
    // A whole-picture logo (TitleLogo.png next to the exe, e.g. the newer "Mario Multiverse" logo): drawn centred in
    // place of the Etc sheet. False if the file does not exist.
    bool loadImageLogo(const std::string& pngPath);
    // The Editor tile's picture (EditorCard.png next to the exe, 100x64, the user's own art). Without it the tile is
    // drawn by code. False if the file does not exist.
    bool loadEditorCard(const std::string& pngPath);
    // True when the loaded logo is the three-part release logo.
    bool releaseLogo() const;
    // Mouse / touch: (x, y) in UI pixels of the whole screen (the kit hit-tests rects it measured while drawing, so
    // call draw() once first; before that nothing is hit). Hover focuses; a click activates; applied on the next update().
    void pointer(int x, int y, bool click);
    // Wheel / swipe: steps the mode row (+1 right, -1 left) and cues the move sound.
    void wheel(int dir);
    // Footer text, e.g. "Revival build 214 (1212af9)".
    void setVersion(std::string v) { version_ = std::move(v); }
    // "Update available: <version>" bottom-left above the version line, in yellow ("" = none). hitNotice: a click at this point
    // (UI pixels of the whole screen) is on it. Set by the update check (game/update/UpdateCheck.h).
    void setUpdateNotice(std::string text) { notice_ = std::move(text); }
    bool hasUpdateNotice() const { return !notice_.empty(); }
    bool hitNotice(int x, int y) const;
    // Ours-only mode (no graphics pack): a small pill "Graphics pack not installed ..." with a real "How to add the graphics" button.
    void setGraphicsNotice(bool on) { graphicsNotice_ = on; }
    bool hitGraphicsButton(int x, int y) const;
    // The local profile's name, flag (WorldFlag frame, -1 = none) and avatar, shown in the chip. Call when it changes.
    void setUnreadMail(int n) { unreadMail_ = n; }  // the dot on the Mail icon
    void setProfile(std::string name, pixelart::Bitmap avatar, int flag = -1, int avatarBg = 0) {
        profileName_ = std::move(name);
        profileAvatar_ = std::move(avatar);
        profileFlag_ = flag;
        profileBg_ = avatarBg;
    }

    // Back to the "PRESS ANY KEY" page (game start, after a game over); replays the logo drop.
    void reset();
    // Back to the menu without the press-start page (returning from a sub-screen); no animation.
    void showMenu();
    bool pressStart() const { return pressStart_; }
    void setEnabled(Item item, bool on);
    Action update(const UiInput& in);
    // The whole home screen on the whole UI canvas (the kit scales it to the output; the caller does not use the menu area).
    void draw(SDL_Renderer* r, const UiSkin& skin) const;

    // One-line help for a menu item / top-bar icon (ours).
    static const char* hint(int item);
    static const char* topName(int top);
    // True when the top-bar icon does something today (the rest answer with a toast).
    static bool topWorks(int top);
    // Logo offset from its resting place this frame (drop, bounce, bob). Public for tests.
    int logoOffsetY() const;
    const UiMenu& menu() const { return menu_; }
    UiMenu& menu() { return menu_; }
    Zone zone() const { return zone_; }
    int topFocus() const { return top_; }
    // Where draw() would put things on a canvas w x h u (also what pointer() tests): fills the hit rects.
    void layout(float w, float h) const;
    kit::FRect modeRect(int item) const { return item >= 0 && item < kItemCount ? rects_[item] : kit::FRect{}; }
    kit::FRect topRect(int top) const { return top >= 0 && top < kTopCount ? topRects_[top] : kit::FRect{}; }

private:
    bool isMode(int item) const;
    int sheetFrame(int item) const;  // Etc frame holding a mode's picture, or -1
    void step(int dir);              // moves the mode focus by dir over the enabled modes (wraps)
    Action activate();
    void drawTile(SDL_Renderer* r, int item, kit::FRect rc, float lit) const;
    void drawChip(SDL_Renderer* r, kit::FRect rc, float lit, float alpha) const;
    void drawLogo(SDL_Renderer* r, float cw, float top, float bottom, float dy) const;
    UiMenu menu_;
    Zone zone_ = Zone::Row;
    int top_ = kTopGallery, lastTop_ = kTopGallery;
    bool pressStart_ = true;
    int frame_ = 0;                  // frames since reset()
    bool pendingAny_ = false, pendingClick_ = false, pendingMove_ = false;  // from pointer()
    int ptrX_ = -1, ptrY_ = -1;      // last pointer spot (UI px); -1 = none since the menu opened (a resting mouse doesn't steal focus)
    float hoverX_ = -1, hoverY_ = -1;  // the pointer in kit units (for hit tests), -1 = none
    SpriteSheet cards_, flags_;      // the Demo's Etc sheet (spriteDir) for the tile pictures; WorldFlag
    std::string cardsPng_, flagsPng_;
    mutable SDL_Texture* cardsTex_ = nullptr;
    mutable SDL_Texture* flagsTex_ = nullptr;
    std::string editorPng_;                       // EditorCard.png, "" = draw the Editor tile by code
    mutable SDL_Texture* editorTex_ = nullptr;
    int leave_ = kLeaveFrames;       // frames since the press-start page was left
    int slide_ = kMenuSlideFrames + 8;   // frames since the menu started sliding in
    SpriteSheet etc_;
    std::string logoPng_, version_;
    std::string notice_;  // the update notice (setUpdateNotice)
    mutable kit::FRect noticeRect_{};   // in kit units
    bool graphicsNotice_ = false;       // setGraphicsNotice
    mutable kit::FRect graphicsBtn_{};  // its button, in kit units
    std::string profileName_;
    pixelart::Bitmap profileAvatar_;
    int profileFlag_ = -1, profileBg_ = 0;
    bool imageLogo_ = false;  // logoPng_ is a whole picture, not an Etc sheet
    int logoScale_ = 1;       // its picture pixels per design unit (titlelogo::pictureScale: 4 for ours on PC)
    mutable SDL_Texture* logoTex_ = nullptr;  // created on first draw (needs the renderer)
    // Hit rects measured by layout() / draw() (kit units).
    mutable kit::FRect rects_[kItemCount]{};
    mutable kit::FRect topRects_[kTopCount]{};
    int unreadMail_ = 0;
    int kbX_ = -1, kbY_ = -1;  // where the pointer rested when a key last moved the focus (-1 = none)
    mutable kit::FRect footRect_{};
    mutable float kitPerUi_ = 1;  // UI px -> kit units
    mutable kit::FocusRim rim_;
    mutable kit::Toasts toasts_;
    mutable anim::SpringValue rowShift_;
    mutable bool shiftInit_ = false;
    mutable int coinItem_ = -1;  // the tile the focus coin last popped from (design pass)
    mutable float coinAt_ = -10;
    mutable double lastDraw_ = 0;
};

// A scrolling list of text rows with one focused row: stage select, credits. Up/down move,
// left/right jump a page. Status: the look (UIList box colour, 8 px scrollbar) follows the
// confirmed UIList defaults; rows, pitch and the yellow focus are placed by eye.
class ListView {
public:
    std::vector<std::string> rows;
    std::vector<unsigned> colours;  // per row (0 = default white); optional
    int visible = 12;
    bool selectable = true;         // false: up/down scroll the view instead of moving a focus

    int focus() const { return focus_; }
    int first() const { return first_; }
    void setFocus(int i);
    // Returns true if the focus or the view moved.
    bool update(const UiInput& in);
    void draw(SDL_Renderer* r, const UiSkin& skin, UiRect area, int pitch = 11) const;

private:
    void clampView();
    int focus_ = 0, first_ = 0;
};

// "STAGE SELECT" (D13, kit look): pick one level from the loaded data folders. A kit window over the title's attract stage:
// header (icon, title, "n / total"), a smooth-scrolling list (wheel, drag the bar, arrows; the focus rim glides), and a
// footer with Back and Play. Up / Down move (wrapping), Left / Right jump a page, Confirm plays, Back leaves; a click on a
// row plays it, a click outside the window leaves. Labels are the caller's (level file names).
// Original: Demo 2.1 title strings "STAGE SELECT" and "%d-%d" (world-level numbering); the layout is ours.
// Pointer coordinates are window-UI units (the menu-area units + the menu offset), like Options.
class StageSelectScreen : public MenuScreenBase {
public:
    enum class Action { None, Play, Back };

    void open(std::vector<std::string> levels, int current);
    void pointer(int x, int y, bool click);
    void wheel(int dy);
    Action update(const UiInput& in);
    void draw(SDL_Renderer* r, const UiSkin& skin) const;
    int selected() const { return list_.focus(); }
    int visibleRows() const { return visible_; }  // rows the list shows (the page size of Left / Right)
    // Optional: the level files behind the labels (same order) and the picture source. With them the list shows each level's style
    // plate and the right 40% of the window (List + detail, docs/ui_design_system.md) shows its picture and info: style, theme,
    // creator, size in pages, time limit. Without them the list is just the labels.
    void setSource(std::vector<std::string> paths, LevelThumbnails* thumbs);
    bool hasSource() const { return !paths_.empty(); }
private:
    void keepVisible() const;
    ListView list_;
    mutable int visible_ = 14;
    mutable float top_ = 0;  // first shown row (target), in rows
    int pendingWheel_ = 0;
    bool pendingMove_ = false, pendingClick_ = false, pendingCancel_ = false, dragBar_ = false;
    int ptrX_ = -1, ptrY_ = -1;
    mutable pane::Chrome chrome_;
    mutable kit::FocusRim rim_;
    mutable anim::SpringValue sv_;  // the shown top row
    struct Hits {
        bool valid = false;
        kit::FRect win, list, track, back, play, detail;
        float rowH = 14;
    };
    mutable Hits hits_;
    mutable float px_ = -1, py_ = -1;
    // What is known about each level (loaded lazily while drawing: a few rows a frame, the focused one in full).
    struct Meta {
        bool loaded = false, detailed = false;
        LevelInfo info;
        int timeLimit = -1;  // seconds, -1 = none
    };
    void loadMeta(int i, bool detail) const;
    std::vector<std::string> paths_;
    LevelThumbnails* thumbs_ = nullptr;
    mutable std::vector<Meta> meta_;
    mutable int lastFocus_ = -1;
    mutable float focusAt_ = 0;
};

// Yes / No pop-up (D13, kit look): a small window over a scrim with a warning badge, the question and two buttons. Default
// focus is the safe answer (No); Left / Right move, Confirm answers, Back = No. Hover focuses, a click answers.
// Original: Demo 2.1 strings "ARE YOU SURE TO RESTART ?!?", "No, It's mistake!", "Yes, Please!". Layout ours.
class ConfirmDialog : public MenuScreenBase {
public:
    enum class Action { None, Yes, No };

    // `icon`: the badge's picture (Warning by default; Reset for "Restart now").
    void open(std::string question, std::string no = "No, It's mistake!", std::string yes = "Yes, Please!",
              kit::Icon icon = kit::Icon::Warning);
    void pointer(int x, int y, bool click);  // window-UI coordinates
    Action update(const UiInput& in);
    void draw(SDL_Renderer* r, const UiSkin& skin) const;
    kit::Icon icon() const { return icon_; }

private:
    std::string question_, no_, yes_;
    kit::Icon icon_ = kit::Icon::Warning;
    int ptrX_ = -1, ptrY_ = -1;
    bool pendingMove_ = false, pendingClick_ = false;
    UiMenu menu_;
    mutable pane::Chrome chrome_;
    mutable kit::FocusRim rim_;
    mutable kit::FRect hit_[2];
    mutable float px_ = -1, py_ = -1;
};

// In-level pause pop-up.
// Original: GameStatePause (state 0x16). Opening plays "Pause" and pauses the music
// (FUN_004CA870(1)); Esc resumes (vfunction4 @ 0x004DB190, key 0x1B -> pop state, music on).
// Control actions: 0xC resume, 9 restart via StageIntro, 6 die (GameStateDie), 1 exit to Title,
// 3 / 4 volumes. Labels and hints are Demo 2.1's pause strings: "Continue", "Restart Stage"
// ("- You'll lose all progress"), "Give up 1 life" ("- Continue from CheckPoint"), "Sound
// settings", "Go to Title". Order inferred from the string pool.
// The dim fades in: v += max(1, (target - v) / 3) each frame, drawn as black with alpha 3*v
// (vfunction5 @ 0x004DB730). The target is not traced; 0x30 here is placed by eye. The
// original also slides two panels in from opposite edges; the remake does not.
// 1.0 (ours, docs/modals.md): drawn with the menu kit (pane::Chrome window, Phosphor icons, gliding focus rim, the
// style's accent); the original's labels, order, hints and dim stay. A style that ships its own UIElement.sprite
// (AppContext::playSkin) paints the window with its own panel and title plate; the layout stays the kit's.
// Hover focuses, a click / tap activates; default focus is Continue (the safe choice).
// "Edit level" (ours, 1.0 Open in Editor): opens the stage in the editor (a MyLevels copy when it is not the player's
// own); dimmed and skipped where it cannot apply (a Challenge run, a stage with no file).
class PauseMenu : public MenuScreenBase {
public:
    // kOptions (Beta 6 #23): Demo 2.1's "Sound settings" slot opens the full Options screen (the title's), labelled "Options".
    enum class Action { None, Continue, Restart, GiveUp, Options, EditLevel, Screenshot, BugReport, GoToTitle };
    enum Item { kContinue, kRestart, kGiveUp, kOptions, kEditLevel, kScreenshot, kBugReport, kGoToTitle, kItemCount };
    // Before open(): can the stage be edited, and would that make a copy (changes the hint).
    void setEditable(bool canEdit, bool makesCopy);
    // The last item's text: "Go to Title" (Demo 2.1) only from the title; else where the stage came from ("Back to Levels" ...).
    void setBackLabel(const std::string& label) { menu_.items[kGoToTitle].label = label; }
    // The stage being played, shown under PAUSE (Anthony: "he often doesn't know which level he's playing"): its title,
    // "by <creator>", and where it is from / where Mario is ("Stage pack: ...", "Online", "Sub-area 1"), any may be empty.
    void setLevelInfo(std::string title, std::string by, std::string where) {
        levelTitle_ = std::move(title);
        levelBy_ = std::move(by);
        levelWhere_ = std::move(where);
    }
    const std::string& levelTitle() const { return levelTitle_; }
    const std::string& levelBy() const { return levelBy_; }
    const std::string& levelWhere() const { return levelWhere_; }

    static constexpr int kDimTarget = 0x30;  // alpha 0x90 at the end; placed by eye

    PauseMenu();
    // Call when the pause opens: resets focus and the fade, cues "Pause".
    void open();
    // Back from a sub-screen (sound settings, the restart question): keeps focus and dim.
    void resume() { sound_.clear(); }
    void pointer(int x, int y, bool click);  // window-UI coordinates (menu-area units + the menu offset)
    Action update(const UiInput& in);
    // `styleSkin`: the skin is the played style's own UIElement art (paints the window panel and title plate).
    void draw(SDL_Renderer* r, const UiSkin& skin, bool styleSkin = false) const;

    int dimLevel() const { return dim_; }
    const UiMenu& menu() const { return menu_; }
    // The buttons' rects after the last draw, in kit units (tests).
    const kit::FRect& buttonRect(int i) const { return hit_[i]; }

private:
    UiMenu menu_;
    int dim_ = 0;
    int ptrX_ = -1, ptrY_ = -1;
    bool pendingMove_ = false, pendingClick_ = false;
    mutable pane::Chrome chrome_;
    mutable kit::FocusRim rim_;
    mutable kit::FRect hit_[kItemCount];
    mutable float px_ = -1, py_ = -1;
    bool editCopy_ = false;
    std::string levelTitle_, levelBy_, levelWhere_;
};

// Options (D1 restyle, docs/ui_design_system.md section 18.1, mockup site/mockups/options.html): a wide kit window over
// the live game (35% scrim), six category tabs with a sliding accent pill (Game, Video, Audio, Controls, Online,
// Accessibility; L / R, Q / E or click), a search box (Ctrl+F or click; filters rows across every tab), rows with animated
// switches, sliders, segmented choices and sub-page links, a changed-from-default dot + reset arrow, Reset section, a live
// preview column, and a footer with the focused row's description, Reset tab and Done. Changes apply at once: edits
// `config` in place and returns Changed; the caller saves it and applies the window settings.
// The settings are the original's and ours as before: "BGM" / "S.E" volumes ("Change volume of BGM" / "Change volume of
// Sound-effect" are Demo 2.1 strings, here "Music" / "Sound effects"), "SkipStageIntro" (Demo 2.1), the rest ours (GameConfig).
// The window layout, wording and motion are ours (the D0 design). On the 3DS (400x240) the same window draws with the
// pixel font and without the preview column.
class OptionsScreen : public MenuScreenBase {
public:
    enum class Action { None, Changed, Controls, Profile, TestOnline, LanGames, WhatsNew, Tutorial, Back };
    // kViewZoom: in-level Zoom slider, GameConfig "ZoomPercent" 50..200 (100 reads "Original"; Screen.h playZoomPct, ours).
    // kView: world view size (Original 416x240 / Fill window / Large; v7.8's "AspectRatio" option, labels ours).
    // kPixelPerfect ("Pixel grid") / kFrameRate: GameConfig pixelPerfect / frameRate (ours). No Camera row (Beta 6 #24b:
    // always the Revival camera, GameConfig::cameraMode).
    // kCharacter: GameConfig "Character" (ours). kAccent: GameConfig "UiAccent" (ours, D1). kProfile / kOnline /
    // kWhatsNew / kTutorial / kControls open other screens.
    enum Item { kBGM, kSE, kZoom, kUiSize, kView, kFullscreen, kSkipIntro, kHdTextures, kReduceMotion, kPixelPerfect,
                kFrameRate, kVSync, kHudStyle, kCharacter, kUpdates, kTextOutline, kShowHitboxes, kAccent, kMenuLook, kProfile, kOnline, kWhatsNew,
                kTutorial, kControls, kUiTheme, kHeaderFont, kNeoarcPictures, kHelper, kLanguage, kRealtimeTimer, kShake, kDialogue, kMenuFont, kMenuAnim, kPerformance, kShowFps, kViewZoom, kWonder3D, kPauseMusic, kDustFx, kLogo, kLanGames, kItemCount };  // kLogo: GameConfig "Logo" (game/ui/TitleLogos.h); kDustFx: GameConfig "DustEffects" (ours); kPauseMusic: GameConfig "PauseMusic" (engine/audio/PauseMusic.h); kUiTheme: GameConfig "UiTheme" (edlook list); kLanguage: GameConfig "Language" (engine/ui/Lang.h); kRealtimeTimer / kShake: Demo 2.1 config
    enum Tab { kTabGame, kTabVideo, kTabAudio, kTabControls, kTabOnline, kTabAccess, kTabCount };
    enum class Kind { Switch, Slider, Choice, Go, Accent };
    enum class Zone { Tabs, Rows, Footer, Search };

    static constexpr int kStep = 10;

    OptionsScreen();
    void open();
    void resume() { sound_.clear(); }
    // Pointer in UI-canvas units (the whole canvas, not the 416x240 menu area).
    void pointer(int x, int y, bool click);
    void wheel(int dy);
    // Search typing: typeText for SDL_TEXTINPUT while searching(); typeKey for key-downs (Ctrl+F, '/', Backspace,
    // Enter, Esc, Down). Both return true when they used the key.
    bool searching() const { return zone_ == Zone::Search; }
    bool typeText(const char* utf8);
    void setQuery(const std::string& text);  // the on-screen keyboard's search text (opens the search box)
    bool typeKey(SDL_Keycode key, bool ctrl);
    Action update(const UiInput& in);
    void draw(SDL_Renderer* r, const UiSkin& skin) const;

    GameConfig config;
    // kWonder3D picks the renderer before the window opens (app/main.cpp): the value the game started with. A different
    // value shows "Restart to apply" (a renderer cannot change mid-run).
    bool wonder3dAtLaunch = false;  // the default (off)
    // Wonder 3D backgrounds differs from the launch value: the caller offers "Restart now" (game/screens/Options.cpp).
    bool restartNeeded() const { return config.wonder3d != wonder3dAtLaunch; }
    // Its question. From the pause menu it also says the stage's progress is lost (the new copy starts at the title).
    static std::string restartQuestion(bool on, bool fromPause) {
        return std::string(on ? "Restart now to turn on Wonder 3D backgrounds?" : "Restart now to turn off Wonder 3D backgrounds?") +
               (fromPause ? " Your progress in this stage will be lost." : "");
    }
    // Peach on the Character row (Beta 6 #24a): only when the playing style has a real Peach sheet (the caller sets it on open).
    bool peachAvailable = true;
    std::vector<int> characterChoices() const;  // the row's heroes as indices into character::kNames
    int tab() const { return tab_; }
    void setTab(int t);
    Zone zone() const { return zone_; }
    const std::string& query() const { return query_; }
    // The rows on show (current tab, or the search results), as Items in order.
    std::vector<int> visibleItems() const;
    int focusItem() const;  // -1 when the focus is on the tabs, the search box or the footer
    int footerFocus() const { return footer_; }  // 0 Reset tab, 1 Done
    static Kind kind(int item);
    static int tabOf(int item);
    static const char* sectionOf(int item);
    static const char* tabName(int tab);
    const std::string& label(int item) const { return labels_[static_cast<size_t>(item)]; }
    std::string valueText(int item) const;
    static std::string valueTextOf(const GameConfig& c, int item);
    // Slider rows: the setting they move, and its range / step (volumes 0..100 by kStep, UI size 50..125 % by 5).
    int& sliderValue(int item);
    static void sliderRange(int item, int& lo, int& hi, int& step);
    std::vector<std::string> choices(int item) const;
    int choiceIndex(int item) const;
    bool changed(int item) const;  // differs from GameConfig's default
    void resetItem(int item);
    std::string description(int item) const;
    // The "Server" row: tapping it asks the caller (Action::TestOnline) to check <server>/api/health; the caller then
    // shows the outcome here: a short row value ("OK 83 ms", "offline") and a longer line in the description footer.
    void setOnlineStatus(const std::string& rowText, const std::string& detail);
    const std::string& onlineStatus() const { return onlineStatus_; }
    // The LIVE PREVIEW picture: the caller draws the real game into `box` (device pixels, whole) for the focused row's
    // Item. It may change the renderer's scale, viewport and clip; the screen resets them after. Without a drawer the box
    // stays empty (tests).
    using PreviewDrawer = std::function<void(SDL_Renderer* r, const SDL_Rect& box, int item)>;
    void setPreviewDrawer(PreviewDrawer d) { previewDrawer_ = std::move(d); }
    // New 3DS (D17): the panel fills the bottom touch screen (w x h, 24 u touch rows, icon tabs, no search box) while
    // the top screen shows the real game with drawTopInfo's card (the focused row, its value and description).
    void setBottomScreen(int w, int h) { canvasW_ = w; canvasH_ = h; }
    bool bottomScreen() const { return canvasW_ > 0; }
    void drawTopInfo(SDL_Renderer* r, const UiSkin& skin) const;

private:
    bool adjust(int item, int dir, bool confirm);  // left / right / confirm on a value row; true when config changed
    void resetTab();
    void focusRow(int index, bool quiet = false);
    void setSound(UiSfx s);
    float kitScale() const;
    // Hit areas from the last draw (kit units); used by pointer().
    struct RowHit {
        int item = -1;
        kit::FRect rc, control, reset;
        std::vector<kit::FRect> options;
    };
    struct Hits {
        std::vector<kit::FRect> tabs;
        std::vector<RowHit> rows;
        std::vector<std::pair<kit::FRect, std::string>> sectionResets;
        kit::FRect search, resetTab, done, rowsArea, window;
        bool valid = false;
    };
    mutable Hits hits_;
    mutable kit::FocusRim rim_;
    mutable kit::Layer layer_;
    mutable float scroll_ = 0, contentH_ = 0, viewH_ = 0;
    mutable int bloqItem_ = -1, bloqMoves_ = 0;  // Bloq, the helper (design pass): the row it last saw, focus moves
    mutable float bloqAt_ = -10;                  // when its current tip popped up
    mutable bool scrollToFocus_ = true;
    int tab_ = kTabGame, row_ = 0, footer_ = 1;
    Zone zone_ = Zone::Rows;
    std::string query_;
    float openAt_ = -10, tabAt_ = -10;
    int hoverRow_ = -1, hoverTab_ = -1, hoverFooter_ = -1;
    bool hoverSearch_ = false;
    float ptrX_ = -1, ptrY_ = -1;  // kit units
    int dragItem_ = -1;
    bool pendingChanged_ = false;
    Action pendingAction_ = Action::None;
    UiSfx pendingSfx_ = UiSfx::None;
    std::array<std::string, kItemCount> labels_;
    std::string onlineStatus_ = "Tap to test", onlineDetail_;
    PreviewDrawer previewDrawer_;
    int canvasW_ = 0, canvasH_ = 0;
};

// Controls (D13, kit look): a kit window with two tabs, KEYBOARD and GAMEPAD (Left / Right, L / R, Q / E or a click switch).
// One row per action with its key or pad buttons as keycaps; Confirm on a row waits for the next key / pad button (Esc or the
// pad's Back cancels), "Reset to defaults" (this tab only) and Back are the footer buttons. Demo 2.1 has a rebindable config
// ("InputKeyCode", "InputJoyCode", "Joypad.ButtonMap", confirmed field names) but no traced screen: this layout is ours.
// Pointer coordinates are window-UI units (menu-area units + the menu offset).
class ControlsScreen : public MenuScreenBase {
public:
    enum class Action { None, Changed, Back };

    ControlsScreen();
    void open();
    // True while waiting for a key: the caller passes the next key-down to capture() and the next
    // pad button to capturePad() instead of filling UiInput.
    bool waiting() const { return waiting_; }
    void pointer(int x, int y, bool click);
    Action capture(int keycode);    // SDL_Keycode; Escape cancels (keyboard tab binds it)
    Action capturePad(int button);  // PadButton id; Back cancels (gamepad tab binds it)
    Action update(const UiInput& in);
    void draw(SDL_Renderer* r, const UiSkin& skin) const;
    bool padTab() const { return padTab_; }

    GameConfig config;
    const UiMenu& menu() const { return menu_; }
    std::string valueText(int action) const;  // "Z" / "X / B" (pad labels follow PadPrompts::style)

private:
    UiMenu menu_;
    bool waiting_ = false;
    bool padTab_ = false;
    int ptrX_ = -1, ptrY_ = -1, pendingTabTo_ = -1;
    bool pendingMove_ = false, pendingClick_ = false;
    mutable pane::Chrome chrome_;
    mutable kit::FocusRim rim_;
    struct Hits {
        bool valid = false;
        kit::FRect win, rows, tabs[2], reset, back;
        std::vector<kit::FRect> row;
        float rowH = 15;
    };
    mutable Hits hits_;
    mutable float px_ = -1, py_ = -1, scroll_ = 0;
};

// "See credits" (D13, kit look): a kit window with a smooth, slowly auto-scrolling credits roll (hero, sections, names). Up /
// Down / the wheel / Left / Right (pages) scroll it by hand and the roll waits a few seconds before it moves on; Confirm,
// Back, the Back button or a click outside leaves. Content from Demo 2.1's credit strings (names confirmed; their grouping
// into sections is inferred from the string pool order), plus sections for this remake and the music library.
class CreditsScreen : public MenuScreenBase {
public:
    enum class Action { None, Back };

    CreditsScreen();
    void open();
    Action update(const UiInput& in);
    void draw(SDL_Renderer* r, const UiSkin& skin) const;
    void pointer(int x, int y, bool click);  // window-UI coordinates
    void wheel(int dy);
    float scrollTarget() const { return target_; }  // where the roll is heading (u from the top)
    // Options > Logo: the logo picture the hero shows instead of the "MULTIVERSE REVIVAL" text ("" = the text).
    void setLogo(const std::string& png);
    const std::string& logo() const { return logoPng_; }

    enum class Kind { Heading, Label, Name, Note, Gap };
    struct Line {
        std::string text;
        Kind kind = Kind::Name;
    };
    const std::vector<Line>& lines() const { return lines_; }

private:
    std::vector<Line> lines_;
    std::string logoPng_;
    mutable std::shared_ptr<SDL_Texture> logoTex_;  // loaded on first draw (needs the renderer)
    mutable bool logoTried_ = false;
    mutable float target_ = 0;
    int idle_ = 0, pendingWheel_ = 0;
    bool pendingBack_ = false, dragBar_ = false;
    int ptrX_ = -1, ptrY_ = -1;
    mutable pane::Chrome chrome_;
    mutable anim::SpringValue pos_;
    mutable float maxScroll_ = 100000, viewH_ = 100, totalH_ = 0;
    struct Hits {
        bool valid = false;
        kit::FRect win, view, track, back;
    };
    mutable Hits hits_;
    mutable float px_ = -1, py_ = -1;
};

// Stage intro card: "WORLD <name>" and the character with "* <lives>" on black.
// Original: GameStateStageIntro::vfunction5 @ 0x004EE5D0, classic branch (Game+0x60 == 0):
//   "WORLD %ls" at x = W/2 - 40, "*" at (W/2 - 8, 111), "%d" lives at (W/2 + 15, 111), fixed
//   font, white; then the HUD. The card holds 150 frames (FUN_004EC550: timer == 0x96) and then
//   starts a 30-frame transition. Confirmed. Not traced: the y of the WORLD line (80 here,
//   placed by eye) and where the character is drawn (left of "*", placed by eye).
//   The modern branch's character select (Demo 2.1 StageIntroVisualizerV4) is: setSelecting / character::introRoster.
class StageIntroCard : public MenuScreenBase {
public:
    enum class Action { None, Done };

    static constexpr int kHoldFrames = 150;    // confirmed
    static constexpr int kTransitionFrames = 30;  // confirmed (FUN_004C6410(7, 1, ..., 0x1E))
    static constexpr int kWorldY = 80;         // placed by eye
    static constexpr int kLivesY = 111;        // confirmed (float 111.0 @ 0x007A5CEC)

    // `character` is a player sprite name (e.g. "MarioSmall"); frame 0 is drawn if found.
    void load(const std::string& spriteDir, const std::string& character = "MarioSmall");
    // creator: the level's author, drawn under the title. infiniteLives: draw an infinity mark instead of the number.
    void open(std::string worldName, int lives, bool infiniteLives = false, std::string creator = {}, std::string character = "Mario");
    // 1.0 (ours, D4 stage intro): only the hero being played is shown, a bit bigger, above the lives (Anthony: "since I'm just playing as
    // one character, why do a bunch of characters show up?"). While selecting (setSelecting), small arrows beside him (with the
    // key / pad words) switch with Left / Right or a click / tap on an arrow, the new hero sliding in, and a Start pill under him
    // (or confirm) picks. Confirm does not skip the card: it holds at least 150 frames [C].
    Action update(const UiInput& in);
    // A click / tap in window-UI coordinates (the Intro screen's mouse events): on an arrow it switches the hero, on Start it picks.
    // Without a click it only moves the hover.
    void pointer(int uiX, int uiY, bool click);
    static constexpr int kSlideFrames = 8;  // the quick slide when the hero changes
    // The one whole-number scale every hero on the row is drawn at (Beta 6 item 21: same form, same scale): x2 while the
    // tallest small-sheet frame on the row fits 20 px, else x1 (big / HD sheets). Empty: x2.
    static int heroScaleFor(const std::vector<int>& frameHeights) {
        int tallest = 0;
        for (int h : frameHeights) tallest = std::max(tallest, h);
        return tallest <= 20 ? 2 : 1;
    }
    // Demo 2.1's character select (character::introRoster [C]): call after open() with true on the first entry of a stage whose
    // roster has 2+ heroes. The card then waits for the pick: Left / Right (or the arrows) move around the row and wrap, the
    // "Start" pill or confirm picks; it ends kAfterPickFrames after the pick (V4 state 4 lasts 0x3c frames [C]) and never
    // before the usual 150. Without it the card closes on time: with 2+ heroes (a stage listing nobody) Left / Right still
    // switch while it shows (browsing, as before the select); after a death or with one hero nothing can be switched.
    void setSelecting(bool on) { selecting_ = on && roster_.size() > 1; }
    bool selecting() const { return selecting_; }
    // The non-blocking card (no select): more than one hero, Left / Right switch while it shows, it closes on time.
    bool browsing() const { return !selecting_ && sincePick_ < 0 && roster_.size() > 1; }
    static constexpr int kAfterPickFrames = 60;
    // The character picked since the last call ("" when none): the caller sets the player's character to it.
    std::string takeCharacterChange() { std::string c = std::move(chosen_); chosen_.clear(); return c; }
    int selectedCharacter() const { return selected_; }  // position in the roster
    // Who is on the character row, as indices into character::kNames (the caller leaves Peach out where the style has no real one);
    // 4 or 5 heads, centred. Default: Mario, Luigi, Toad, Yellow Toad.
    void setRoster(std::vector<int> roster) { if (!roster.empty()) roster_ = std::move(roster); }
    const std::vector<int>& roster() const { return roster_; }
    // "This level: Luigi only" under the hero when the level forces a hero other than the chosen one ("" = none). Beta 5.1.
    void setForcedNote(std::string note) { forcedNote_ = std::move(note); }
    const std::string& forcedNote() const { return forcedNote_; }
    // Draws the card. The caller draws the HUD on top if wanted (the original does).
    void draw(SDL_Renderer* r, const UiSkin& skin) const;

    int frame() const { return frame_; }
    // The backdrop's slow pan (Anthony: "if the background can pan, it would look really nice"): how far right of the start view the
    // level is drawn, in world pixels, eased in and out over the hold (alpha: the draw's fraction of the next frame). The Intro
    // screen shifts the camera by it for its draw only; 0 with Reduce motion is the caller's rule. The fade to Play hides the cut back.
    static constexpr double kPanPx = 96;  // six tiles in 2.5 s: a gentle drift
    double panOffset(double alpha) const {
        const double t = std::clamp((frame_ + (frame_ < kHoldFrames ? alpha : 0.0)) / kHoldFrames, 0.0, 1.0);
        return kPanPx * t * t * (3 - 2 * t);
    }

    // Pause: no ability-card row (the pause screen has no slot for one; Anthony / coordinator decision, 2026-12-01).
    // Ability cards (stage "AbilityFlag", engine/assets/AbilityFlag.h): one spinning EffectAbilityFlagCard per set
    // bit along the bottom of the intro. Original: GameStateStageIntro FUN_005e6c30 (v7.8), on intro tick 0x18:
    // n cards, 0x18 + 0x10 = 40 px apart, centred (first x = W/2 - (n*40 - 16)/2 + 12), feet at H - 0x18; each
    // waits |W/2 - x| / 20 ticks (EffectAbilityFlagCard vfunction10: +0xc0 = -delay), fades in over 16 ticks
    // (alpha = t * 0x10, vfunction48) and plays its AbilityFlag.sprite named animation (8 frames, Delay 8).
    // All confirmed. Bit i -> card i in bit order (the loop pushes i for bit 1 << i) [C]; the 14th card (SuperJump,
    // Demo 2.1 only) follows the same rule [I].
    void setAbilities(int flags) { abilities_ = flags; }
    // The level's clear conditions (ours, MM2): a "CLEAR CONDITION" card above the ability cards ("Collect 50 coins!").
    void setClearConditions(std::vector<clearcond::Condition> list) { clearConds_ = std::move(list); }
    // The small label in the top strip ("WORLD 1-3", ours): the level's numbered name; empty = none. Call after open().
    void setWorldLabel(std::string label) { worldLabel_ = std::move(label); }
    // "WORLD 1-3" for a level whose name (file name, LevelViewer::hudWorldName) is a number like "1-3" and whose title doesn't
    // already say it; else "".
    static std::string worldLabelFor(const std::string& levelName, const std::string& title);
    const std::string& worldLabel() const { return worldLabel_; }
    // HD style (hd-ui-art): the character row draws the @2x partners of its sprites smoothly when they exist (StyleCatalog::isHdStyle).
    void setHd(bool on) { hd_ = on; }
    // The four heroes as the playing style draws them (LevelViewer::characterHead) and the texture cache that holds their images;
    // empty / null: the shared Resources/Sprite sheets loaded by load().
    void setHeads(const SpriteSheet (&sheets)[5], TextureCache* tex) { for (int i = 0; i < 5; ++i) styleHeads_[i] = sheets[i]; headTex_ = tex; }
    void setCards(SpriteSheet s) { cards_ = std::move(s); }  // the improved card sheet (abilities::loadImprovedSheet)
    int abilities() const { return abilities_; }
    static constexpr int kCardStart = 0x18, kCardStep = 0x18 + 0x10, kCardLift = 0x18, kCardFade = 0x10;
    struct CardPos { int bit; const char* anim; int x, y, wait; };
    // Where each card sits and how long it waits after kCardStart (W x H = the 416 x 240 menu screen).
    static std::vector<CardPos> cardLayout(int flags, int w, int h);
    // The name as drawn: cleaned for the font (printable ASCII), "WORLD 8-13" style labels in capitals, wrapped to at most kMaxLines
    // lines of kMaxChars characters (an over-long name ends in "..."), each line centred by its own measured width.
    const std::vector<std::string>& lines() const { return lines_; }
    static constexpr int kMaxChars = 46;  // (416 - 2 * 24) / 8
    static constexpr int kMaxLines = 3;
    // maxChars: the longest line the screen can show (see charsFor); the default is the 416 px card.
    static std::vector<std::string> layoutName(const std::string& name, int maxChars = kMaxChars);
    // How many 8 px characters fit on one title line of a screen `uiW` UI units wide (the card is 416 wide, centred, so a
    // narrower screen cuts its sides): the narrower of the two minus a margin each side, never below 12 (ours).
    static int charsFor(int uiW) { return std::max(12, (std::min(416, uiW) - 2 * kTitleMargin) / BitmapFont::kCell); }
    static constexpr int kTitleMargin = 16;

private:
    std::vector<std::string> lines_;
    SpriteSheet character_;
    SpriteSheet heads_[5];  // by character::kNames (Mario / Luigi / Toad / Yellow Toad / Peach), small (frame 0), for the character row (the shared sheets)
    SpriteSheet styleHeads_[5];  // the same, as the playing style draws them (setHeads)
    std::vector<int> roster_{0, 1, 2, 3};  // the heads on the row, indices into character::kNames (setRoster)
    std::string forcedNote_;               // setForcedNote
    TextureCache* headTex_ = nullptr;
    std::string creator_;
    int selected_ = 0;
    int slidePrev_ = -1, slideDir_ = 0, slideT_ = 0;  // the hero sliding out (roster position) / +1 right / -1 left / frames left
    int pendingStep_ = 0;  // from pointer(): -1 / +1
    bool selecting_ = false;     // setSelecting: waiting for the pick
    bool pendingPick_ = false;   // from pointer(): the Start pill was clicked
    int sincePick_ = -1;         // frames since the pick (-1: no pick made on this card)
    mutable float ptrX_ = -1, ptrY_ = -1;  // the pointer in kit units (hover on the Start pill)
    struct HitBox { float x = 0, y = 0, w = 0, h = 0; bool contains(float px, float py) const { return w > 0 && px >= x && py >= y && px < x + w && py < y + h; } };
    mutable HitBox arrowL_, arrowR_, startBtn_;  // kit units, set by draw()
    void step(int dir);
    bool hd_ = false;
    std::string chosen_;
    SpriteSheet cards_;  // AbilityFlag.sprite
    BitmapFont fixed_ = BitmapFont::fixedGrid();
    std::string world_;
    int lives_ = 0;
    bool infinite_ = false;
    int abilities_ = 0;
    std::vector<clearcond::Condition> clearConds_;
    std::string worldLabel_;
    int frame_ = 0;
};

// GAME OVER / TIME UP banner on a black screen.
// Original: GameStateTimeUp (0x29) draws the HUD and Hud frame 30 at (W/2, 120) with a 0x90000000
//   shadow (vfunction5 @ 0x004EF7E0), or the text "TIME UP" at (W/2 - 32, 128) when the Hud sheet
//   is missing; it holds 180 frames, or jumps to the end on a jump / confirm press, then goes to
//   StageIntro (lives left) or GameOver. GameStateGameOver (0x2A) draws "GAME OVER" as text at
//   (W/2 - 40, 128), plays BGM "GameOver" and holds 360 frames (skippable), then goes to the
//   Title. Confirmed. The remake draws both with Hud::drawBanner (frames 29 / 30), without the
//   shadow; the black background is inferred (no backdrop draw in either state).
// 1.0 (ours, docs/modals.md): a click / tap skips like confirm, and after kHintAfter frames a small kit pill under the
// banner says how to go on (Phosphor icon, the style's accent); the banner art stays the style's own HUD sheet.
// Single-stage GAME OVER (free play: LEVELS / MY LEVELS / Online / the editor's In game / a stage from the title): opened with an
// exitLabel, the banner does not time out but offers two kit pills, Continue (the stage again with fresh lives) and the exit
// named after where the stage started ("Back to My Levels", ...; the same label as Pause and STAGE CLEAR). The original's
// single-stage state (7.8 GameStateSingleStageGameOver [C], docs/gameflow_parity.md) offers Retry / Rate this stage / Back to
// the title in that order; Continue is its Retry and the exit its Back (rating is not in 1.0). Pad / keys / mouse / touch.
class ResultBanner : public MenuScreenBase {
public:
    enum class Kind { GameOver, TimeUp };
    // MainMenu: the third pill of a run's GAME OVER (Adventure / Stage pack / Challenge; Anthony: "it should say main menu
    // or continue ... why are we forcing people?"). 7.8 plays challenges as single stages (modes 4 / 5), whose GAME OVER is
    // this Retry / Back menu [C].
    enum class Action { None, Done, Continue, Exit, MainMenu };

    static constexpr int kTimeUpFrames = 180;   // confirmed (0xB4)
    static constexpr int kGameOverFrames = 360;  // confirmed (0x168)
    static constexpr int kBottomY = 120;         // banner bottom edge (anchor), confirmed
    static constexpr int kHintAfter = 45;        // ours: the "Continue" pill fades in after 0.75 s

    // exitLabel (GAME OVER only): non-empty gives the Continue / exit choice instead of the timed banner; menuLabel
    // non-empty adds a third pill (Main menu).
    void open(Kind k, std::string exitLabel = {}, std::string menuLabel = {});
    void click() { pendingClick_ = true; }  // mouse / tap: the next update skips, as confirm does
    void pointer(int x, int y, bool click);  // window-UI coordinates (menu-area units + the menu offset)
    Action update(const UiInput& in);
    // ownBanner false: the style has no GAME OVER / TIME UP picture of its own, so the words are drawn as a headline in
    // its own letters (kit::headline) instead of the shared picture.
    void draw(SDL_Renderer* r, const UiSkin& skin, const Hud& hud, bool ownBanner = true) const;

    Kind kind() const { return kind_; }
    int holdFrames() const { return kind_ == Kind::GameOver ? kGameOverFrames : kTimeUpFrames; }
    bool choices() const { return !exitLabel_.empty(); }
    bool choicesShown() const { return choices() && frame_ >= kHintAfter; }
    const std::string& exitLabel() const { return exitLabel_; }
    const std::string& menuLabel() const { return menuLabel_; }
    int buttonCount() const { return choices() ? (menuLabel_.empty() ? 2 : 3) : 0; }
    int focus() const { return focus_; }

private:
    Kind kind_ = Kind::GameOver;
    int frame_ = 0;
    bool done_ = false;
    bool pendingClick_ = false;
    std::string exitLabel_, menuLabel_;
    int focus_ = 0;  // 0 Continue (first, as the original's Retry), 1 the exit, 2 Main menu
    bool pendingMove_ = false;
    int ptrX_ = -1, ptrY_ = -1;
    mutable float px_ = -1, py_ = -1;
    mutable std::vector<kit::FRect> hit_;
    mutable kit::FocusRim rim_;
};

}  // namespace mvr
