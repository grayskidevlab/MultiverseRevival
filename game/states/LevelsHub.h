#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>
#include "engine/assets/Sprite.h"
#include "engine/ui/Kit.h"
#include "engine/ui/UiKit.h"
#include "game/levels/LevelCode.h"
#include "game/levels/LevelLibrary.h"
#include "game/levels/OnlineLevelStore.h"
#include "game/levels/StageService.h"
#include "game/levels/VerifiedLevels.h"
#include "game/states/MenuScreens.h"

union SDL_Event;
struct SDL_Renderer;
struct SDL_Texture;

namespace mvr {

class LevelThumbnails;
class TextureCache;

// LEVELS: the place for the player's own levels, the game's levels and online levels (title menu "LEVELS").
// Three tabs: MY LEVELS (MyLevels next to the exe + MyLevels/Downloaded), GAME LEVELS (every data folder, grouped by
// pack) and ONLINE (IStageService; for now MockStageService over MyLevels/.online_mock).
//
// D13: drawn with the UI kit (engine/ui/Kit.h) over the whole canvas, "List + detail" pattern (docs/ui_design_system.md
// 11.7 / 21, site/mockups/online.html): header strip (Back, title, tabs, search, filter), the level cards on the left, the
// selected level's picture and actions on the right (hidden on narrow canvases), a footer with the key hints and the
// Random / Codes / Reset buttons. Every pop-up is a kit window on a scrim. Rows scroll smoothly (wheel, drag, keys).
// Content below keeps the original's rows and strings (research in docs/levels_hub.md):
//   Demo 2.1 GameStateWorldStageDemo (FUN_005f4060): title at (8, 4), one scrolling list at (8, 16), W-16 wide,
//   192 tall, list colour 0x90000000, a bar of 24x24 UIElement icon buttons at y = H-28 (Back to Title at x 8,
//   "Pick random stage" at 36, "Reset search options" at W-60, "Search stage" at W-32). Confirmed.
//   Rows follow 2019 UIWorldStageButton: 32 tall, focus box 0x40FFFFFF, title, "by <creator>", grey second line.
//   Confirmed sizes and colours. The original rows show a 16x16 creator avatar; ours show a picture of the level
//   (52x30, LevelThumbnails) — ours, the original has no level pictures in its lists.
//   Strings in quotes are the original's ("Search stage", "Configure stage filters", "Sort by %ls", "No results",
//   "Download & Play stage", "Play stage", "Like this stage", "Rate this stage", "Back to stage list",
//   "Search stages made by '%ls'", "Stage Title: ", "Stage Creator: "); the tabs, the action menus for files and the
//   on-screen keyboard are ours. BGM "StageList" (GameStateWorldStage, confirmed).
// Controls: up/down move, left/right page, confirm opens the row's actions, back leaves. Tabs: LB/RB, Q/E or Tab,
// or click. X / Ctrl+F / '/' search, Y / F3 filters, F2 rename, Del delete. Mouse: click a row, wheel scrolls.
class LevelsHub : public MenuScreenBase {
public:
    void rescanMine();  // re-reads MyLevels (public: Open in Editor adds a copy there)
    // MY LEVELS with `path`'s row focused ("" = the New level card): the title's Create tile and the editor's way back.
    void openMine(const std::string& path);
    enum class Tab { Mine, Game, Online };
    static constexpr int kTabCount = 3;
    enum class Action { None, Back, Play, Edit, NewLevel, ClearCheck, ImportOld, LanGames };

    static constexpr const char* kBgm = "StageList";       // confirmed
    static constexpr int kThumbW = 52, kThumbH = 30;       // ours: the row picture (LevelThumbnails is 104x60)

    // myDir = MyLevels next to the exe. `service` may be null (ONLINE then says so).
    LevelsHub(std::string myDir, std::vector<std::string> dataDirs, std::shared_ptr<IStageService> service);
    ~LevelsHub();
    LevelsHub(const LevelsHub&) = delete;
    LevelsHub& operator=(const LevelsHub&) = delete;

    // Locked stage: "" when a stage of this style can be played here, else the lock text the original shows
    // ("You need '<style>' game theme to play this stage").
    static std::string stageLockReason(const std::vector<std::string>& dataDirs, const std::string& style);

    // Optional art: the StageWorld sheet (2019 / v7.8: frame 0 = background gradient) from the first folder that has
    // it. Without it the hub draws on a plain dim.
    void loadArt(SDL_Renderer* r, const std::vector<std::string>& spriteDirs);
    void setThumbnails(LevelThumbnails* t) { thumbs_ = t; }
    // The Discord list's own preview renders (MyLevels/.neoarc/generated): for levels with no picture.
    void setNeoarcThumbnails(LevelThumbnails* t) { neoThumbs_ = t; }

    // Opens on the last tab; rescans MyLevels. Game levels are scanned once (first open).
    void open();
    // Back from playing / editing: rescans MyLevels, keeps tab, filters and focus.
    void resume();
    // A message from outside the hub (e.g. the result of a clear check), shown as the toast.
    void notify(const std::string& text) { showToast(text); }

    Action update(const UiInput& in);
    // Mouse (UI units), wheel, text and hot keys. Returns true when the event was used (the caller then does not turn
    // it into UiInput). While wantsText(), every key goes here.
    bool handleEvent(const SDL_Event& e);
    // Pad buttons the hub uses itself (LB/RB tabs, X search, Y filters). True when used.
    bool padButton(int button);
    bool wantsText() const;
    // Background over the whole UI canvas (w x h UI units), drawn before the menu area.
    void drawBackground(SDL_Renderer* r, const UiSkin& skin, int w, int h) const;
    void draw(SDL_Renderer* r, const UiSkin& skin);
    // Notch / system-bar insets in kit units (Android, D18).
    void setSafeInsets(float l, float t, float rr, float b) { safe_ = {l, t, rr, b}; }

    // After Action::Play / Edit: the level file.
    const std::string& chosenPath() const { return chosen_; }
    // Name for Action::NewLevel ("New level 3").
    std::string newLevelName() const;

    // State, for tests and the caller.
    Tab tab() const { return tab_; }
    void setTab(Tab t);
    LevelFilter& filter() { return filter_[static_cast<int>(tab_)]; }
    void applyFilter();                 // after changing filter() directly
    size_t shownCount() const;          // rows that pass the filter (without the "New level" row)
    size_t totalCount() const;
    const LevelInfo* focusedLevel() const;   // MY / GAME tabs
    const StageMeta* focusedStage() const;   // ONLINE tab
    int focusRow() const { return focus_; }
    void setFocusRow(int row);
    const std::vector<LevelInfo>& myLevels() const { return mine_; }
    const std::vector<LevelInfo>& gameLevels() const { return game_; }
    const std::vector<StageMeta>& onlineStages() const { return online_; }
    const std::string& toast() const { return toast_; }
    const std::string& onlineError() const { return onlineError_; }  // ONLINE tab: why the list did not load ("" = fine)
    bool onlineBusy() const { return job_ != nullptr || onlineWait_ > 0; }  // a server request is running or about to start
    // ONLINE tab error showing: ask the server again (also what confirm does there). False when there is nothing to retry.
    bool retryOnline();
    // Loads metadata for up to `maxCount` levels of the current tab now (tests; update() does it in time slices).
    void loadMetaNow(size_t maxCount = SIZE_MAX);
    bool popupOpen() const { return popup_ != Popup::None; }
    // Where the player's clear proofs and edit keys live (game/levels/OnlineLevelStore.h). Without it Upload stays locked.
    // The server address changed (Options > Server): forget the old server's list and icons; the tab fetches again when opened.
    void onlineServerChanged();
    void setOnlineStore(std::shared_ptr<OnlineLevelStore> store) { store_ = std::move(store); }
    // neoarc's server (NeoarcStageService, docs/neoarc_server.md): a second source for the ONLINE tab, switched with the
    // footer's "Server" button. Uploads, codes and the clear check always use the Revival service given to the constructor.
    void setNeoarcService(std::shared_ptr<IStageService> s) { neoarc_ = std::move(s); }
    bool onNeoarc() const { return onNeoarc_ && neoarc_; }
    // "Revival server timed out" while the Discord list is shown because of it ("" = the player chose this source).
    const std::string& fallbackReason() const { return fallbackWhy_; }
    void setOnlineSource(bool neoarc);  // switches the ONLINE list (keeps each server's list in its service)
    // The profile name, for "My levels" (neoarc's server: the levels by this creator) and "These are mine".
    void setPlayerName(std::string n) { playerName_ = std::move(n); }
    // Runs one row action by label as if picked from its menu ("Rename" opens the name pop-up; tests type into it
    // with typeText and confirm with submitText).
    Action runAction(const std::string& label);
    void typeText(const std::string& text);
    Action submitText();

    // Verified levels (game/levels/VerifiedLevels.h, Anthony's design, Beta 6). GAME and ONLINE only: every row carries its
    // mark ("Looks right" sorted first, "Revival", "Differs from 2.1", "Not checked yet"); Broken levels are left out unless a
    // search names them, and playing one asks first (kBrokenAsk). The footer's "Only show ready levels" toggle (one kit
    // button; V / R3 shown as a badge) lists only the "Looks right" ones. MY LEVELS and the player's own uploads are never
    // filtered or badged. Without a verdict file nothing is filtered or badged.
    static constexpr const char* kBrokenTitle = "Broken level";
    static constexpr const char* kBrokenAsk = "This level may crash or can't be finished. Play anyway?";
    static constexpr const char* kReadyLabel = "Only show ready levels";
    void setOnlyReady(bool on);  // the saved setting (config "OnlyReadyLevels"); does not call the hook
    bool onlyReady() const { return onlyReady_; }
    void setOnlyReadyHook(std::function<void(bool)> f) { onOnlyReady_ = std::move(f); }  // the button: saves config
    void toggleOnlyReady();      // what the button does
    // The verdict table: read from <ours>/parity/verified_levels.json on the first open(); tests hand one in instead.
    void setVerifiedTable(verified::Table t) { verified_ = std::move(t); verifiedLoaded_ = true; onlineMark_.clear(); }
    const verified::Table& verifiedTable() const { return verified_; }
    VerifyMark onlineMark(size_t onlineIndex) const { return onlineIndex < onlineMark_.size() ? onlineMark_[onlineIndex] : VerifyMark::Unchecked; }
    VerifyMark gameMark(size_t gameIndex) const { return gameIndex < gameMark_.size() ? gameMark_[gameIndex] : VerifyMark::Unchecked; }
    size_t hashReads() const { return hashes_.reads(); }  // level files read for hashing (tests: once per list load)
    bool readyButtonShown() const { return barRects_[kBarReady].w > 0; }  // after a draw()
    // Activates the footer's "Only show ready levels" button as a click / pad press on it would (tests).
    Action pressReadyButton() { return activateBar(kBarReady); }

private:
    enum class Popup { None, Actions, Confirm, Text, Filter, Detail, Rate, Code };
    enum class Zone { List, Bar };
    enum class TextPurpose { Search, Rename, OnlineCode };
    // kBarSource: ONLINE's server switch; kBarReady: "Only show ready levels" (GAME / ONLINE, when a verdict file loaded)
    enum BarItem { kBarBack, kBarRandom, kBarReset, kBarFilter, kBarSearch, kBarShare, kBarSource, kBarReady, kBarLan, kBarCount };

    std::vector<LevelInfo>& list();
    const std::vector<LevelInfo>& list() const;
    int rowCount() const;          // shown + the "New level" row on MY LEVELS
    bool newRow(int row) const { return tab_ == Tab::Mine && row == 0; }
    int indexOfRow(int row) const;  // into shown_, -1 for the New level row / none
    void ensureGame();
    void ensureOnline(bool force = false);
    void tickMeta();
    void clampView();
    void moveFocus(int delta);
    Action openRow(int row);
    Action activateBar(int item);
    Action detailButton(int k);
    Action pickRandom();
    Action playStage(const StageMeta& s);
    void openActions();
    void openSearch();
    void openRename();
    void openFilter();
    // Level codes and level files (game/levels/LevelCode.h): the share pop-up, the code entry window, paste (Ctrl+V or the
    // Paste code button), and the row actions "Copy level code" / "Export level file".
    void openShare();
    void openCodeEntry();
    void pasteCode();
public:
    // "Type code": the app opens its on-screen keyboard and hands the text back to useCode().
    bool takeTypeCodeRequest() { const bool r = typeCodeRequested_; typeCodeRequested_ = false; return r; }
    void useCode(const std::string& text);
    // The text window (search, rename, online code) for the app's shared on-screen keyboard: its fields one by one.
    int textFieldCount() const { return static_cast<int>(fields_.size()); }
    std::string textFieldLabel(int i) const;
    std::string textFieldValue(int i) const { return i >= 0 && i < textFieldCount() ? fields_[static_cast<size_t>(i)].second : std::string(); }
    bool textIsCode() const { return textPurpose_ == TextPurpose::OnlineCode; }
    void setTextField(int i, const std::string& v) { if (i >= 0 && i < textFieldCount()) fields_[static_cast<size_t>(i)].second = v.substr(0, 64); }
    void submitTextNow() { pending_ = submitText(); }
    void cancelText();
private:
    bool typeCodeRequested_ = false;
    bool runShareAction(const std::string& label, Action& result);
    void openDetail();
    void openReport();
    void openOnlineCode();
    void closePopup();
    void setColumns(int moreThan);
    void showToast(std::string t);
    Action updatePopup(const UiInput& in);
    Action filterChange(int row, int dir);
    std::vector<std::string> filterRows() const;
    void reselect(const std::string& path);  // focus the row showing this file
    // Layout + drawing (kit units). layout() fills the hit rects below; draw() calls it every frame.
    void layout(float w, float h, bool pixel);
    kit::FRect rowRect(int visibleRow) const;
    void drawHeader(SDL_Renderer* r);
    void drawList(SDL_Renderer* r);
    void drawRow(SDL_Renderer* r, int row, kit::FRect rc, bool focused, bool hover, float press);
    void drawDetailPanel(SDL_Renderer* r);
    void drawFooter(SDL_Renderer* r);
    void drawThumb(SDL_Renderer* r, const LevelInfo* lv, kit::FRect rc, float round, const std::string& styleTile = {});
    void drawAvatar(SDL_Renderer* r, const std::string& stageId, const std::string& icon, uint32_t bg, float cx, float cy, float rad);
    void drawPopup(SDL_Renderer* r);
    void drawButtonList(SDL_Renderer* r, kit::FRect area, float btnH);
    void drawKeyboard(SDL_Renderer* r, kit::FRect area);
    int popHit(float x, float y) const;
    void toKit(int ux, int uy, float& kx, float& ky) const;
    std::string summary() const;
    // On-screen keyboard (ours, for pads and touch; keyboard users just type).
    void keyPressed(int key);
    kit::FRect keyRect(int key, kit::FRect area) const;
    int keyCount() const;
    std::string keyLabel(int key) const;

    std::string myDir_;
    std::vector<std::string> dataDirs_;
    std::shared_ptr<IStageService> service_;
    std::shared_ptr<IStageService> neoarc_;
    bool onNeoarc_ = false;
    float segSplit_ = 0;  // the source switch: x of the split between its two halves (kit units, from the last draw)
    static const char* const kSourceLabels[2];
    std::string playerName_;
    std::unordered_map<std::string, SDL_Texture*> pictureTex_;  // server pictures by file (drawing only)
    std::unordered_map<std::string, int> pictureUsed_;          // file -> frame_ last drawn (oldest go first past the cap)
    int pictureLoads_ = 0, pictureLoadFrame_ = -1;              // picture files read this frame (a budget: scrolling stays smooth)
    std::string prefetchId_;                                    // the ONLINE row focused, for the level prefetch after a short look
    int prefetchFrames_ = 0;
    void tickOnlineSpeed();                                     // background list swap + level prefetch (update())
    // Fast scrolling (ship 57): how many new pictures may be read this frame (3 at rest, 1 while the list moves, none while it
    // flies past), and the "Saved" check per card kept by stage id instead of a file check per card every frame.
    int pictureBudget() const;
    bool scrollingFast() const;
    std::unordered_map<std::string, bool> savedCache_;
    bool isSaved(const StageMeta& s);
    mutable std::unordered_map<std::string, pixelart::Bitmap> iconCache_;  // decoded creator icons by stage id (drawing only)
    std::shared_ptr<OnlineLevelStore> store_;  // clear proofs, online ids and edit keys of the player's own levels

    // The one network task that may run (list, download, like, report, upload). It runs on a worker thread with the
    // service's own timeouts, so the hub never waits on the network; update() picks the result up.
    enum class JobKind { None, List, Download, Like, Report, Upload, Lookup, Import };
    struct Job {
        std::atomic<bool> done{false};
        bool ok = false;
        std::string error, message, stageId, playPath;
        std::vector<StageMeta> list;
        StageMeta found;       // Lookup: the level a share code points at
        std::string shareCode; // Upload: the code to put on the clipboard
        std::string label;     // Upload: "Upload online" / "Update online" (Retry repeats it)
        int likes = -1;
    };
    std::shared_ptr<Job> job_;
    JobKind jobKind_ = JobKind::None;
    // b6-exithang: "Download & Play" plays the level when the download is done only while the player is still waiting for
    // it in the hub. Leaving the hub (another level played, the title) and coming back clears it (resume / open), so a late
    // download no longer starts a stage by itself the moment the list comes back ("it went to another level").
    bool playWhenDownloaded_ = false;
    void startJob(JobKind kind, std::function<void(Job&, IStageService&)> work, std::shared_ptr<IStageService> svc = nullptr);
    Action finishJob();  // a finished job's effect; Action::Play when a download is ready
    bool remote() const;            // the Revival service is a network one (uploads, codes)
    std::shared_ptr<IStageService> listService() const { return onNeoarc() ? neoarc_ : service_; }
    bool listRemote() const;        // the ONLINE list's service is a network one
    bool listReadOnly() const;      // ... and browse-and-download only (neoarc's server)
    void showMyNeoarcLevels();      // neoarc's server: search for levels by the profile name
    void importMine(const StageMeta& s);  // "These are mine" (NeoarcImport.h), downloading first when needed
    bool drawPicture(SDL_Renderer* r, const StageMeta& s, kit::FRect rc, float round);  // a server picture; false = none yet
    // A rendered preview of the level itself (service->previewLevelFile + neoThumbs_) when the server has no picture.
    bool drawGenerated(SDL_Renderer* r, const StageMeta& s, kit::FRect rc, float round);
    LevelThumbnails* thumbs_ = nullptr;
    LevelThumbnails* neoThumbs_ = nullptr;
    std::unordered_map<std::string, LevelInfo> neoPreview_;  // stage id -> its cached level file as a LevelInfo
    LevelMetaCache meta_;

    std::vector<LevelInfo> mine_, game_;
    std::vector<StageMeta> online_;
    // ONLINE navigation (Anthony, Beta 5: "more navigation options since it's a lot"), in the Filter pop-up (mouse, touch, pad):
    enum OnlineShow { kShowAll, kShowMine, kShowFavourites, kShowNotPlayed, kShowPlayed, kShowPicture, kShowCount };
    int onlineShow_ = kShowAll;     // "Show:" (was the My uploads switch)
    int onlineSortPick_ = 0;        // index into onlineSortNames(): Newest, Oldest, A-Z, Creator, Most liked, Most played, Random
    uint32_t shuffleSeed_ = 1;      // "Random" order: a new one each time it is picked
    std::string creatorIdFilter_, creatorIdName_;  // the creator page: one author (by id, names change), name shown
    std::set<std::string> favourites_;            // "server:<id>" / "discord:<id>" (MyLevels/.favourites.json)
    bool stateLoaded_ = false;
    std::vector<std::string> onlineSortNames() const;
    static const char* showName(int show);
    bool isFavourite(const StageMeta& s) const;
    void toggleFavourite(const StageMeta& s);
    void loadState();
    void saveState() const;
    void liveSearch();              // the search pop-up filters as you type
    // "Version:" (Demo 1 / Demo 2 / Demo 2.1 / Full game): read from each downloaded / cached level file's header, a file a frame,
    // kept in MyLevels/.level_versions.json (path, size -> label) so each file is read once.
    struct VersionFact { uintmax_t size = 0; std::string label; };
    std::unordered_map<std::string, VersionFact> versionCache_;
    std::vector<std::string> versionQueue_;
    std::set<std::string> versionQueued_;
    bool versionsLoaded_ = false, versionsDirty_ = false;
    int versionPick_ = 0, versionsReadSinceFilter_ = 0;
    static const std::vector<std::string>& versionNames();
    std::string stageFile(const StageMeta& s) const;   // downloaded copy, else the service's cached copy, else ""
    std::string versionOf(const StageMeta& s);         // a versionNames() label, "" while not read yet
    void tickVersions();
    void saveVersions();
    // "Check:" Works in Revival / Has missing objects, from QA's level check (tools/check_levels.ps1 results.json); the row only
    // shows when that file exists.
    std::unordered_map<std::string, int> checkByKey_;  // lower-case path or file name -> 1 works, 2 missing objects / errors
    bool checkLoaded_ = false;
    int checkPick_ = 0;
    void loadLevelCheck();
    int checkOf(const StageMeta& s) const;             // 0 not checked
    // Verified levels (see setOnlyReady). Marks are worked out in applyFilter(): the GAME tab's in gameMark_ (by game_
    // index), the ONLINE tab's in onlineMark_ (by online_ index). Hashes come from hashes_ (each file read once per path +
    // time + size).
    std::vector<VerifyMark> gameMark_;
    verified::Table verified_;
    bool verifiedLoaded_ = false;
    verified::HashCache hashes_;
    bool onlyReady_ = true;
    std::function<void(bool)> onOnlyReady_;
    std::vector<VerifyMark> onlineMark_;
    bool brokenOk_ = false;       // "Play anyway" picked: the play action runs without asking again
    std::string brokenPlay_;      // the play action the broken-level question holds ("Play", "Play stage", ...)
    void loadVerified();
    bool filtersVerified() const { return tab_ == Tab::Online && !verified_.empty(); }  // never the GAME or MY LEVELS tab
    void markLists();             // the current tab's marks (cache hits after the first list load)
    VerifyMark focusedMark() const;   // the focused GAME / ONLINE row's mark (Listed for the player's own uploads)
    bool askIfBroken(const std::string& playLabel);  // a Broken row: opens the question and returns true
    // Grid / List view (ONLINE): the grid shows big pictures, cols_ cards a line. first_ / scroll_ / visRows_ count lines.
    bool gridView_ = false;
    int cols_ = 1;
    int lineCount() const { return (rowCount() + cols_ - 1) / std::max(1, cols_); }
    void drawTile(SDL_Renderer* r, int row, kit::FRect rc, bool focused, bool hover, float press);
    std::string uploadMsg_;         // the upload pop-up's line (Uploading / Uploaded / why it failed)
    std::string uploadLabel_;       // what Retry repeats
    void openUploadPopup(const std::string& title, const std::string& msg, std::vector<std::string> buttons);
    std::vector<LevelInfo> onlinePreview_;  // per online_ entry: its preview file as a LevelInfo (for pictures)
    bool gameScanned_ = false, onlineFetched_ = false;
    int onlineWait_ = 0;  // frames until the ONLINE list is fetched (one "Loading stage list" frame first)
    std::string onlineError_;
    std::string fallbackWhy_;  // ONLINE: the Revival server failed and the Discord list is shown instead: why, one short line ("" = no fallback)

    Tab tab_ = Tab::Mine;
    LevelFilter filter_[kTabCount];
    LevelSort localSort_[2] = {{true, true}, {false, false}};  // MY: Saved time-, GAME: Name+ (list order)
    StageSort onlineSort_;
    std::vector<size_t> shown_;
    int focusOf_[kTabCount] = {0, 0, 0}, firstOf_[kTabCount] = {0, 0, 0};
    int focus_ = 0, first_ = 0;
    Zone zone_ = Zone::List;
    int barFocus_ = kBarSearch;
    int metaFrames_ = 0;
    bool metaDirty_ = false;
    int visRows_ = 5;  // whole rows that fit the list (set by layout())

    Popup popup_ = Popup::None;
    UiMenu popMenu_;          // the open pop-up's buttons (actions, yes / no, detail, filter rows)
    std::string popTitle_;
    Action pending_ = Action::None;  // from a click; update() returns it
    TextPurpose textPurpose_ = TextPurpose::Search;
    std::vector<std::pair<std::string, std::string>> fields_;  // label, value
    int field_ = 0;
    int key_ = 0;            // focused on-screen key
    bool upper_ = true;
    int lastMouseX_ = INT32_MIN, lastMouseY_ = INT32_MIN;  // last pointer position (menu area units)
    bool swallowText_ = false;  // drop the text event of the key that opened the search
    int rateStars_ = 3;
    std::string actionPath_;  // the file the open pop-up acts on
    DecodedLevelCode shared_;  // what the Code window read from the clipboard (ok, or the error)
    std::string chosen_;
    std::string toast_;
    int toastFrames_ = 0;
    int frame_ = 0;

    // Kit drawing state: rects from the last draw (the pointer uses them), smooth scroll, hover / press.
    struct Safe { float l = 0, t = 0, r = 0, b = 0; } safe_;
    float canvasW_ = 416, canvasH_ = 240;
    bool pixel_ = false, wide_ = true, compact_ = false;
    kit::FRect headerR_, listR_, detailR_, footerR_, popWin_, searchR_;
    kit::FRect barRects_[kBarCount], tabRects_[kTabCount], detailBtn_[3], retryR_;
    std::vector<kit::FRect> popRects_, keyRects_;  // pop-up buttons, on-screen keys
    std::vector<kit::FRect> fieldRects_, starRects_;
    float rowPitch_ = 36, rowH_ = 34;
    float scroll_ = 0;          // smooth first_ (rows)
    float kitPerUi_ = 1;
    float hoverX_ = -1, hoverY_ = -1;
    int hoverRow_ = -1, hoverTab_ = -1, hoverBar_ = -1, hoverDetail_ = -1, hoverPop_ = -1;
    bool pressDown_ = false, dragging_ = false;
    float pressX_ = 0, pressY_ = 0, pressScroll_ = 0, lastDragY_ = 0, dragVel_ = 0;
    int pressRow_ = -1, pressBar_ = -1, pressTab_ = -1, pressDetail_ = -1;
    float popOpenAt_ = 0;
    int keyCols_ = 13;
    kit::FocusRim rim_;
    kit::Toasts toasts_;
    int popupWas_ = 0;
    float listAt_ = 0;
    std::vector<std::pair<int, kit::FRect>> hitRows_;
    kit::FRect rimTarget_;
    int pressPop_ = -1;
    bool pressRetry_ = false, pressInList_ = false;

    // Art
    std::unique_ptr<TextureCache> art_;
    SpriteSheet stageWorld_;
};

}  // namespace mvr
