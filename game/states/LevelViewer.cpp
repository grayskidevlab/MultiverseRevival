#include "engine/render/Stereo.h"
#include "engine/core/Prof.h"
#include "game/levels/ClearReplay.h"
#include "game/levels/LevelLibrary.h"
#include "game/states/LevelViewer.h"
#include "game/ui/ClearConditionUi.h"
#include "engine/ui/Kit.h"
#include "engine/ui/Loading.h"
#include "engine/platform/Vfs.h"
#include "engine/assets/LevelWriter.h"
#include <SDL.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <new>
#include <unordered_set>
#include "engine/assets/GroundAutoTile.h"
#include "engine/assets/AbilityFlag.h"
#include "engine/audio/Audio.h"
#include "engine/platform/Window.h"
#include "engine/render/TextureCache.h"
#include "game/objects/NonPlayerCharacter.h"
#include "game/objects/ObjectSprites.h"
#include "game/objects/Platforms.h"
#include "game/player/Character.h"
#include "game/player/Costume.h"
#include "game/player/PlayerAnim.h"
#include "game/states/StageCamera.h"
#include "game/render/PipeArt.h"

namespace mvr {

namespace fs = std::filesystem;
static constexpr int T = Level::kTileSize;
static unsigned gRenderResets = 0;  // LevelViewer::renderReset (main thread)

LevelViewer::LevelViewer(SDL_Renderer* r, std::vector<std::string> dataDirs, bool previewOnly)
    : renderer_(r), dataDirs_(std::move(dataDirs)), textures_(std::make_unique<TextureCache>(r)), previewOnly_(previewOnly) {
    texturesResets_ = gRenderResets;  // a reset before this viewer existed is not its business
    dataDir_ = dataDirs_.empty() ? std::string() : dataDirs_.front();
    catalog_.setDataDirs(dataDirs_);
    {
        // Theme fallbacks (data/ours/theme_fallbacks.json, "Ours" next to the exe): which theme a style shows for one it
        // does not have.
        std::string text;
        const std::string ours = costume::oursDir();
        if (!ours.empty() && vfs::readText((fs::path(ours) / "theme_fallbacks.json").string(), text))
            catalog_.setThemeFallbacks(nlohmann::json::parse(text, nullptr, false));
    }
    // Levels from every data folder, in folder order. Each level remembers which folder it came from.
    for (size_t root = 0; root < dataDirs_.size() && !previewOnly; ++root) {
        fs::path mapDir = fs::path(dataDirs_[root]) / "Resources" / "Map";
        if (!vfs::exists(mapDir)) continue;
        std::vector<std::string> files;
        for (const auto& e : vfs::listRecursive(mapDir)) {
            auto ext = e.path().extension().string();
            if (e.is_regular_file() && (ext == ".sfmb_map" || ext == ".map")) files.push_back(e.path().string());
        }
        std::sort(files.begin(), files.end());
        for (auto& f : files) { levelFiles_.push_back(std::move(f)); levelRoots_.push_back(root); }
    }

    try {
        hud_ = Hud::load((fs::path(dataDir_) / "Resources" / "Sprite").string());
        hudTextures_ = std::make_unique<TextureCache>(renderer_);
        hudTextures_->setSearchPaths({(fs::path(dataDir_) / "Resources" / "Sprite").string()});
        hudLoaded_ = true;
    } catch (const std::exception& ex) {
        SDL_Log("Hud.sprite not loaded: %s", ex.what());
    }
    if (previewOnly) return;
    if (levelFiles_.empty()) error_ = "No levels found in the given data folder(s)";
    else openLevel(0);
}

LevelViewer::~LevelViewer() = default;

bool LevelViewer::openLevel(size_t index) {
    ++levelGeneration_;
    firstFinisher_ = 0;
    // b55: the whole load runs on this thread; a first "Loading level" frame goes up before it (only for the real viewer: the
    // editor's hidden picture viewer and the thumbnail maker open many levels quietly). Fast loads skip it (LoadingScope).
    std::unique_ptr<LoadingScope> wait;
    if (!previewOnly_ && !quietLoad_ && index < levelFiles_.size()) wait = std::make_unique<LoadingScope>("Loading level", true, cleanLoadBackdrop_);
    if (wait) SDL_Log("Opening level: %s", fs::path(levelFiles_[index]).filename().string().c_str());  // b6-loadfix: bug reports
    if (index < levelFiles_.size()) current_ = index;  // status() / currentFile() index the list: never past its end
    scenery_ = false;  // a level opened for play or the editor is never the title background (setScenery)
    talkSmooth_ = {};  // no talk bubble carried over from the last level
    poolPick_ = -1;  // "Once per play": a new level picks again (deaths and checkpoints keep the pick)
    returnStage_.clear();  // the way back through a sub-stage's pipe belongs to one level
    returnExit_ = 0;
    returnStack_.clear();
    newName_.clear();
    error_.clear();
    missingPack_.clear();
    missingStandIn_.clear();
    missingNoted_ = false;
    resetDoors();
    try {
        if (index >= levelFiles_.size()) throw std::runtime_error("no level number " + std::to_string(index + 1));
        level_ = loadLevel(levelFiles_[index]);
        if (!level_.raw.is_object()) throw std::runtime_error("not a level file");
    } catch (const std::exception& ex) {
        error_ = dynamic_cast<const std::bad_alloc*>(&ex) ? std::string(kOutOfMemoryError) : std::string(ex.what());
        if (error_.empty()) error_ = "unreadable level";
        level_ = Level{};
        level_.raw = nlohmann::json::object();  // never null: .value() on null was json type_error.306 (a hard crash)
        takeSubStages();
        SDL_Log("Level not opened: %s (%s)", index < levelFiles_.size() ? levelFiles_[index].c_str() : "?", error_.c_str());
        return false;
    }
    loading::pump();  // b6-loadfix: the file is read; the card moves on before the set-up
    takeSubStages();  // the main stage opens; sub-stages wait in subStages_ (LevelViewerStages.cpp)
    pristineTiles_.clear();
    try {
        showMergedStyle();
        setupLevel();
    } catch (const std::exception& ex) {
        // b6-loadfix (Anthony: "the game just crashed", ~1.6 GB free): an exception out of the set-up (std::bad_alloc when the
        // PC is out of memory, a json type error in an odd level) ended the game with no message and no Windows error report
        // (an uncaught C++ exception: terminate). Now the stage is left empty like an unreadable file and the caller's toast
        // says why (openErrorText / loadError).
        const bool oom = dynamic_cast<const std::bad_alloc*>(&ex) != nullptr;
        error_ = oom ? std::string(kOutOfMemoryError) : std::string("set-up failed: ") + ex.what();
        SDL_Log("Level not opened: %s (%s)", levelFiles_[index].c_str(), error_.c_str());
        level_ = Level{};
        level_.raw = nlohmann::json::object();
        takeSubStages();
        return false;
    }
    entrancePending_ = true;  // EntranceType runs on the first play tick (startEntrance)
    entranceFrom_ = -1;
    skyEnterTicks_ = 0;  // openSkyStage / skyFallBack set the sky state again after they open a stage
    skyIntroTicks_ = -1;
    skyVine_ = -1;
    skyFrom_ = -1;
    if (wait) warmFirstFrame();
    return true;
}

void LevelViewer::warmFirstFrame() {
#if !defined(__3DS__) && !defined(__WII__) && !defined(__WIIU__)  // consoles: unchanged (small render-target budgets)
    if (!renderer_ || !error_.empty()) return;
    const ScreenLayout& sl = screenLayout();  // the world view's size: the same tiles and backdrop pictures as the real frame
    SDL_Texture* scratch = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_TARGET, std::max(1, sl.worldW),
                                             std::max(1, sl.worldH));
    if (!scratch) return;  // no render targets: the first frame loads them, as before
    SDL_Texture* target = SDL_GetRenderTarget(renderer_);
    float sx = 1, sy = 1;
    SDL_Rect vp{};
    SDL_RenderGetScale(renderer_, &sx, &sy);
    SDL_RenderGetViewport(renderer_, &vp);
    SDL_SetRenderTarget(renderer_, scratch);
    SDL_RenderSetScale(renderer_, 1, 1);
    SDL_RenderSetViewport(renderer_, nullptr);
    render(1.0);
    dlg_.on = false;  // the scratch frame's queued box / words are not shown (the real first frame queues them again)
    dlg_.portrait = nullptr;
    classicText_.lines.clear();
    SDL_SetRenderTarget(renderer_, target);
    SDL_RenderSetScale(renderer_, sx, sy);
    SDL_RenderSetViewport(renderer_, &vp);
    SDL_DestroyTexture(scratch);
#endif
}

std::string LevelViewer::openErrorText(const std::string& path) {
    const fs::path p(path);
    const std::string name = p.stem().string().empty() ? path : p.stem().string();
    std::error_code ec;
    if (path.empty() || !fs::exists(p, ec)) return "Level not found: " + name;
    return "Could not open " + name + ": the file is damaged or not a level";
}

bool LevelViewer::hopTargetOk(const std::string& path) {
    if (canOpen(path)) return true;
    hopNotice_ = openErrorText(path);
    SDL_Log("Stage hop skipped: %s", hopNotice_.c_str());
    return false;
}

bool LevelViewer::canOpen(const std::string& path) {
    try {
        return !path.empty() && loadLevel(path).raw.is_object();
    } catch (const std::exception&) {
        return false;
    }
}

// Old style names (v3 copies, E add-ons, renamed themes) are shown as the merged style / theme (StyleCatalog); the
// original values are kept for saving (saveLevelAs).
void LevelViewer::showMergedStyle() {
    origStyle_ = nullptr;
    origTheme_ = nullptr;
    const std::string gs = level_.raw.value("GameTheme", std::string());
    const StyleCatalog::Pair c = catalog_.canonical(gs, level_.theme);
    missingPack_ = catalog_.missing(gs) ? gs : std::string();  // openLevel runs this for the main stage only
    missingStandIn_ = missingPack_.empty() ? std::string() : c.style;
    if (c.style == (gs.empty() ? "SMB" : gs) && c.theme == level_.theme) return;
    origStyle_ = gs;
    origTheme_ = level_.raw.contains("Theme") ? level_.raw["Theme"] : nlohmann::json();
    shownStyle_ = c.style;
    shownTheme_ = c.theme;
    level_.raw["GameTheme"] = c.style;
    level_.gameTheme = c.style;
    if (!c.theme.empty()) {
        level_.raw["Theme"] = c.theme;
        level_.theme = c.theme;
    }
}

std::string LevelViewer::savedStyleName() const {
    // The same test as documentForSave: the original name only while both style and theme are the shown ones.
    if (origStyle_.is_string() && level_.gameTheme == shownStyle_ && level_.theme == shownTheme_) return origStyle_.get<std::string>();
    return level_.gameTheme;
}

std::string LevelViewer::noArtStyleName() const {
    if (const StyleCatalog::PackInfo* p = StyleCatalog::packFor(savedStyleName())) return p->style;
    return catalog_.canonical(level_.gameTheme, "").style;
}

// Everything derived from level_: ground shapes, style, sprites, backdrop, objects, start point. Used after loading a
// file and after the editor changes the level's style, theme or size.
void LevelViewer::noteFallback(const char* kind, const std::string& what) {
    for (const Fallback& f : fallbacks_)
        if (f.what == what && f.kind == kind) return;
    fallbacks_.push_back({kind, what});
    SDL_Log("%s: %s (%s/%s)", kind, what.c_str(), level_.gameTheme.c_str(), level_.theme.c_str());
}

// MVR_TIMING=1: setupLevel logs how long each part took (ms) - where a style / theme switch spends its time.
namespace {
struct SetupLaps {
    bool on = std::getenv("MVR_TIMING") != nullptr;
    Uint64 t0 = SDL_GetPerformanceCounter(), last = t0;
    std::string text;
    void lap(const char* name) {
        loading::pump();  // b6-loadfix: the "Loading level" card keeps drawing between the set-up steps (a no-op outside a load)
        if (!on) return;
        const Uint64 now = SDL_GetPerformanceCounter();
        char b[64];
        std::snprintf(b, sizeof b, " %s=%.1f", name, (now - last) * 1000.0 / SDL_GetPerformanceFrequency());
        text += b;
        last = now;
    }
    ~SetupLaps() {
        if (on) SDL_Log("setupLevel %.1f ms:%s", (last - t0) * 1000.0 / SDL_GetPerformanceFrequency(), text.c_str());
    }
};
}  // namespace

void LevelViewer::renderReset() { ++gRenderResets; }
unsigned LevelViewer::renderResets() { return gRenderResets; }

// After SDL_RENDER_DEVICE_RESET: every texture this viewer holds is dead. The pictures are freed and load again when next
// drawn; the stage itself is never touched (no set-up: tiles, spawn, lives, timer and enemies stay as they are). The
// TextureCache objects (textures_, hudTextures_) stay, with the same folders and key, so pointers to them stay valid (the
// stage intro card holds textures()). What held a texture from them is dropped and looked up again.
// reload3d false (setupLevel): the 3D backdrop is only dropped; the set-up loads the new stage's own.
void LevelViewer::reloadStyleTextures(bool reload3d) {
    texturesResets_ = gRenderResets;
    parkedTextures_.clear();  // other styles' pictures: made again if that style comes back
    if (textures_) textures_->forgetTextures();
    if (hudTextures_) hudTextures_->forgetTextures();
    styleHud_.forgetTextures();
    ++texturesGen_;  // icon frames and the slope sheet are looked up again
    pipeArt_.valid = false;
    slopeSheetStyle_.clear();
    slopeSheetImage_.clear();
    slopeSheetTex_ = nullptr;
    iconCache_.clear();
    wideSheets_.clear();
    hdSheetPicks_.clear();
    tileFallbacks_.clear();
    tileFallbackHit_.clear();
    tileFallbackKey_.clear();
    enemySheets_.clear();  // (they hold texture pointers; looked up again by enemySheet / sharedSheet)
    sharedSheets_.clear();
    siblingEnemyTex_.clear();
    paletteTex_.reset();
    paletteTexKey_.clear();
    if (flakeTex_) SDL_DestroyTexture(flakeTex_);
    flakeTex_ = nullptr;
    if (backdrop3d_.active()) {  // the live 3D layer's pictures
        backdrop3d_.clear();
        if (reload3d && !backdrop3dStyle_.empty()) backdrop3d_.load(renderer_, dataDirs_, backdrop3dStyle_, theme_.name);
    }
}

// The texture cache for these search folders: the current one, a parked one of a recently used style, or a new one. The one
// it replaces is parked (b6-themespeed). The 3DS and the Wii keep none: their memory holds one style; Wii U and Android one,
// desktop two. A preview-only viewer (thumbnails, the editor's background pictures, the gallery) keeps none either: it
// draws one style after another and is thrown away.
size_t LevelViewer::parkedTextureLimit(bool previewOnly) {
    if (previewOnly) return 0;
#if defined(__3DS__) || defined(__WII__)
    return 0;
#elif defined(__WIIU__) || defined(__ANDROID__)
    return 1;
#else
    return 2;
#endif
}

void LevelViewer::useTextures(const std::string& key, std::vector<std::vector<std::string>> tiers) {
    if (textures_ && texturesKey_ == key) return;
    const size_t kParked = parkedTextureLimit(previewOnly_);
    std::unique_ptr<TextureCache> next;
    for (auto it = parkedTextures_.begin(); it != parkedTextures_.end(); ++it)
        if (it->key == key) {
            next = std::move(it->cache);
            parkedTextures_.erase(it);
            break;
        }
    if (textures_ && kParked > 0 && !texturesKey_.empty()) parkedTextures_.push_back({texturesKey_, std::move(textures_)});
    while (parkedTextures_.size() > kParked) {  // drop the oldest, but not the stage's own while previews run
        auto drop = parkedTextures_.begin();
        if (drop->key == stageTexturesKey_ && parkedTextures_.size() > 1) ++drop;
        parkedTextures_.erase(drop);
    }
    textures_.reset();  // (kParked 0) the old pictures go before the new ones load
    if (!next) {
        next = std::make_unique<TextureCache>(renderer_);
        next->setHd(hdTextures_);
        next->setSearchTiers(std::move(tiers));
    }
    textures_ = std::move(next);
    texturesKey_ = key;
    ++texturesGen_;  // (a new cache may get the freed one's address: nothing may key on the pointer)
    pipeArt_.valid = false;
}

void LevelViewer::setupLevel() {
    SetupLaps laps;
    if (texturesResets_ != gRenderResets) reloadStyleTextures(false);  // the renderer's device was reset (3D: loaded below)
    const size_t index = current_;
    error_.clear();
    fallbacks_.clear();
    hideNoArtObjects();  // objects this style has no art for are left out (kept for saving; LevelViewerStyleHide.cpp)
    pristineTiles_ = level_.tiles;
    hideHud_ = level_.raw.value("HideHUD", false);
    if (level_.raw.contains("RestartBGMMethod") && level_.raw["RestartBGMMethod"].is_number())
        restartBgmMethod_ = level_.raw["RestartBGMMethod"].get<int>();
    else
        restartBgmMethod_ = level_.raw.value("ForceRestartBGMAfterDie", false) ? 1 : 0;
    // InitialLifeCount: lives at stage start (-1 = infinite). Ignored in Challenge mode (timePercent_ != 100) and sub-stages.
    if (stage_ == 0 && !keepPower_ && timePercent_ == 100 &&
        level_.raw.contains("InitialLifeCount") && level_.raw["InitialLifeCount"].is_number()) {
        const int initLives = level_.raw["InitialLifeCount"].get<int>();
        if (initLives < 0) { infiniteLives_ = true; lives_ = 99; }
        else if (initLives > 0) { infiniteLives_ = false; lives_ = initLives; }
        else { infiniteLives_ = false; }
    } else if (stage_ == 0 && !keepPower_) {
        infiniteLives_ = false;
    }
    display_ = GroundAutoTile::shape(level_, level_.raw.value("RandomSeed", 0), pipeCoveredGround_.empty() ? nullptr : &pipeCoveredGround_);
    buildStructures();
    laps.lap("shape");

    // Style lookup: data folders newest first (data_folders.txt order: Demo 2.1, v7.8, 2019; ours, "newest wins").
    // Within each: the style, its BaseTheme, SMB (the default style), then the shared Resources/Sprite. The style and
    // theme go through the catalog: v3 copies -> base, E add-ons merged into their base (engine/assets/StyleCatalog).
    (void)index;
    const StyleCatalog::Pair real = catalog_.real(level_.gameTheme, level_.theme);
    laps.lap("real");
    const std::string style = real.style;
    const std::vector<std::string>& roots = dataDirs_;
    ThemeSettings settings = catalog_.settings(style);
    laps.lap("styleSettings");
    // Gameplay follows the level's SAVED GameTheme (b6-styledupe: a level plays exactly as before the style merge): a level
    // saved as a pack ("SMB3 DEMO2", "SMM") drawn by its official entry keeps the pack's physics, power-ups, unsupported
    // types ...; art keys (sprite formats, colours, theme list) stay the drawing folder's.
    const std::string playStyle = catalog_.playStyle(savedStyleName(), level_.gameTheme, level_.theme);
    if (playStyle != style) settings.takeGameplay(catalog_.settings(playStyle));
    static const nlohmann::json kNoSettings = nlohmann::json::object();
    const nlohmann::json& tj = settings.raw().is_object() ? settings.raw() : kNoSettings;  // a style folder without ThemeSettings
    const std::string base = tj.value("BaseTheme", std::string());
    if (settings.needsBaseDefinitions())  // no ground-decoration sets of its own: the BaseTheme's, else SMB's
        for (const std::string& b : {base, std::string("SMB")}) {
            if (b.empty() || b == style) continue;
            settings.inheritDefinitions(catalog_.settings(b));
            if (!settings.needsBaseDefinitions()) break;
        }
    laps.lap("playStyle+base");
    themeDefs_ = settings.definitions();
    theme_ = settings.resolve(real.theme);
    laps.lap("resolve");
    // The colour is ARGB in a signed int: opaque colours are NEGATIVE (black 0xFF000000 = -16777216: 40 Discord archive levels with a black sky
    // were drawn with the style's default sky because this tested >= 0). Only the loader's "not in the file" value -1 means unset.
    if (level_.backgroundColor != -1) theme_.bgColor = level_.backgroundColor & 0xFFFFFF;
    // 2019 ThemeSet presets take the style's colour (FUN_00537840: Underground/Castle/GhostHouse -> ColorUnderground,
    // Underwater -> ColorWater, the rest ColorSky). Confirmed.
    if (level_.themeSet >= 1 && level_.themeSet <= 8) {
        const int set = level_.themeSet;
        const char* key = set == 4 ? "ColorWater" : (set == 2 || set == 3 || set == 5) ? "ColorUnderground" : "ColorSky";
        if (auto c = tj.find(key); c != tj.end() && c->is_number()) theme_.bgColor = static_cast<int>(c->get<int64_t>() & 0xFFFFFF);
    }
    // Styles without their own GameThemeDefinitions (ThemeVersion 1 / none) draw the 2019 way: one FarBackground<Theme>.
    theme_.legacyBackground = theme_.legacyBackground || settings.legacy();  // merged legacy themes set it per theme
    themeSettings_ = settings;
    enemySpriteVersion_ = tj.value("EnemySpriteVersion", 2);
    marioSameSpeedAnim_ = tj.value("MarioUsesSameSpeedForRunAnimation", false);  // FUN_0063b240 reads it (confirmed)
    marioMinRun_ = tj.value("MarioMinimumSpeedForRun", 3.11f);  // default inferred (the value 3.11 / 3.5 in every style)
    styleRules_ = StyleRules::from(tj);
    {
        const std::string shown = noArtStyleName();
        styleRules_.addNoArt(shown, [&](const std::string& picture) { return catalog_.hasPicture(shown, picture); });
    }
    laps.lap("noArt");
    {
        std::string mode = tj.value("PhysicsMode", std::string());
        std::transform(mode.begin(), mode.end(), mode.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
        player_.setPhysicsMode(mode == "SMB3" ? Player::PhysicsMode::SMB3 : mode == "SMW" ? Player::PhysicsMode::SMW
                                                                                          : Player::PhysicsMode::Classic);
    }
    // Wall slide / wall jump for stages WITHOUT an "AbilityFlag" key (ours): the NSMB-like styles plus Odyssey; a ThemeSettings
    // "WallJump" key wins if present. A stage with the key uses its bit 0x40 instead (applyAbilities, LevelViewerAbilities.cpp).
    styleWallJump_ = tj.contains("WallJump") ? tj.value("WallJump", false)
                                             : (playStyle == "NSMB" || playStyle == "NSMBR" || playStyle == "NSMBU" ||
                                                playStyle == "NSMBWii" || playStyle == "SMO");  // the saved style's rule
    marioSpriteVersion_ = tj.value("MarioSpriteVersion", 3);  // ThemeSettings, "(Default is v3)" (MapEditor text) [C]
    applyAbilities();
    player_.setBigHeight(std::min(30.0f, static_cast<float>(tj.value("ControllableObjectBigHeight", 30))));
    player_.setSmallHeight(static_cast<float>(tj.value("ControllableObjectSmallHeight", 16)));
    laps.lap("settings");

    // Editor theme pictures: when only the theme changed inside the same style, keep the style's texture cache, sprite
    // folders and sheets (the slow part: they come from disk) and redo just the themed bits.
    const std::string styleKey = style + "|" + base;
    const bool reuseStyle = preview_ && textures_ && previewStyleKey_ == styleKey;
    previewStyleKey_ = preview_ ? styleKey : std::string();
    if (!reuseStyle) {
    spriteDirs_.clear();
    styleSpriteDirs_.clear();
    enemySheets_.clear();
    siblingEnemyTex_.clear();
    ++texturesGen_;  // icon frames may point into the sibling caches just freed
    sharedSheets_.clear();
    for (const std::string& st : {style, base})
        if (!st.empty())
            for (const fs::path& f : StyleCatalog::styleFolders(roots, st))
                if (vfs::exists(f / "Sprite")) styleSpriteDirs_.push_back((f / "Sprite").string());
    styleBlocksVanish_ = tj.value("MvrBlocksVanish", false);
    styleWalkStride_ = tj.value("MvrWalkStridePx", 0.0f);
    // Tier of each style folder (0 the style, 1 its BaseTheme, 2 SMB): decided here, because a pack's folder is not
    // named after its style.
    std::map<std::string, int> tierOf;
    for (const std::string& st : {style, base, std::string("SMB")}) {
        if (st.empty()) continue;
        const int t = st == style ? 0 : st == base ? 1 : 2;
        for (const fs::path& f : StyleCatalog::styleFolders(roots, st)) {
            spriteDirs_.push_back((f / "Sprite").string());
            tierOf.emplace((f / "Sprite").string(), t);
        }
    }
    for (const auto& root : roots) spriteDirs_.push_back((fs::path(root) / "Resources" / "Sprite").string());
    if (const std::string ours = costume::oursDir(); !ours.empty()) spriteDirs_.push_back((fs::path(ours) / "Resources" / "Sprite").string());  // our own art, last
    spriteDirs_.erase(std::remove_if(spriteDirs_.begin(), spriteDirs_.end(), [](const std::string& d) { return !vfs::exists(d); }), spriteDirs_.end());

    {
        // Sheet lookups go folder group by folder group: style, BaseTheme, shared (FUN_00613950 slots 1, 5, 9).
        // Confirmed order. Each group spans every data folder (the level's own first). "SMB" stays a last resort.
        std::vector<std::vector<std::string>> tiers(3);
        for (const auto& d : spriteDirs_) {
            const auto t = tierOf.find(d);
            tiers[t == tierOf.end() ? 2 : static_cast<size_t>(t->second)].push_back(d);
        }
        // Slope overrides (ours): data/ours/slopes/<Style>__<tile image>.png. The generator (tools/gen_slopes.py)
        // writes these; a missing sheet keeps the automatic shear.
        std::vector<fs::path> oursTries;
        if (char* base = SDL_GetBasePath()) {
            oursTries.push_back(fs::path(base) / "Ours" / "Slopes");
            oursTries.push_back(fs::path(base) / ".." / "data" / "ours" / "slopes");
            SDL_free(base);
        }
        oursTries.push_back(fs::path("data") / "ours" / "slopes");
        for (const fs::path& p : oursTries)
            if (vfs::exists(p)) { tiers[0].insert(tiers[0].begin(), p.string()); break; }
        // SMB folders before the shared ones inside group 3 keep the old order there.
        std::string key = hdTextures_ ? "hd" : "sd";
        for (const auto& t : tiers) {
            key += '\n';
            for (const auto& d : t) { key += d; key += '|'; }
        }
        useTextures(key, std::move(tiers));
    }
    }
    if (!preview_) stageTexturesKey_ = texturesKey_;
    laps.lap("dirs+cache");
    {
        const TextureCache::Found tile = textures_->findThemed("Tile", theme_.suffixes("Tile"), "Tile");
        tileLookup_ = tile;
        if (!tile.image.empty()) { theme_.tileImage = tile.image; }
        pipeArt_.valid = false;  // the pipe art of the new style / theme is decided again (ensurePipeArt)
    }
    laps.lap("tile");
    // Per-style HUD (game/ui/StyleHud, Beta 5): the style's own Hud sheet, the theme's HudSprite picture and the
    // style's HUDTextWidth pitch; Options > Display > HUD style picks the original arrangement or the real game's.
    if (hudLoaded_) {
        styleHud_.setShared(&hud_, hudTextures_.get());
        styleHud_.configure(renderer_, roots, style, theme_.suffixes("Hud"));
    }
    // Music library (ours): the style picks the SoundFont a MIDI song plays through; the stage's own song, if any.
    laps.lap("hud");
    if (!previewOnly_) {  // the editor's hidden picture viewer leaves the game's music alone
        Audio::get().setMusicStyle(style, roots);
        refreshStageMusic();
    }
    laps.lap("music");
    // Sounds and music: same order as the sprites (style, BaseTheme, SMB, then shared), per data folder.
    if (!reuseStyle) {
    if (!previewOnly_) Audio::get().setSearchDirs(SoundLibrary::styleDirs(roots, style, base, "Sound"),
                               SoundLibrary::styleDirs(roots, style, base, "BGM"));
    objectSheets_.clear();
    hdSheetPicks_.clear();  // the style's own sheets / sibling folders, looked up again (sheetWithFrame hdOnly)
    themedImages_.clear();
    layerSheets_.clear();
    loadPlayerSprites();
    }
    else if (stageCharacter() != character_) loadPlayerSprites();  // same style, but this stage limits the characters (F37)
    laps.lap("playerSprites");
    // A theme with no track in any data folder gets the closest one (SoundLibrary::resolveBgm): never silence (ours).
    {
        SoundLibrary lib;
        const std::string bgm = lib.resolveBgm(theme_.bgm, SoundLibrary::styleDirs(roots, style, base, "BGM"));
        if (!bgm.empty() && bgm != theme_.bgm) {
            SDL_Log("BGM: %s/%s has no \"%s\" track, playing \"%s\"", style.c_str(), theme_.name.c_str(), theme_.bgm.c_str(), bgm.c_str());
            theme_.bgm = bgm;
        }
    }
    // "BackgroundTheme" picks the decoration set apart from the tile Theme, for any Theme form (the Demo / v7.8 editors rebuild
    // only the background when it changes [C]). None of the 94 Demo 2.1 maps sets it on a named Theme (scan), so they look as before.
    // A class the style has no BgObjectSetDefinition for keeps the theme's own set (Backdrop::load).
    if (auto bt = level_.raw.find("BackgroundTheme"); bt != level_.raw.end() && bt->is_number_integer() && bt->get<int>() >= 0) {
        static const int kSetClass[] = {-1, 0, 9, 10, 3, 11, 12, 5, 2};  // ThemeSet 1..8 forces its own class (FUN_00537840) [C]
        theme_.backgroundClass = level_.themeSet >= 1 && level_.themeSet <= 8 ? kSetClass[level_.themeSet] : bt->get<int>();
    }
    else theme_.backgroundClass = -1;
    // ours: the stage can turn the theme's decorations off or hide single ones (Stage settings, the editor's eraser).
    backdrop_.setShowFn([this](int tx, int ty) { return decorationShown(tx, ty); });
    backdrop_.load(settings.definitions(), theme_, level_.widthTiles, level_.heightTiles,
                   [this](int tx, int ty) {
                       if (tx < 0 || ty < 0 || tx >= level_.widthTiles || ty >= level_.heightTiles) return -1;
                       return static_cast<int>(level_.tiles[static_cast<size_t>(ty) * level_.widthTiles + tx]);
                   },
                   [this](const std::string& name) { return objectSheet(name); },
                   [this](const std::string& image) { return textures_->get(image) != nullptr; },
                   [&](const std::string& name, const SpriteSheet*& sheet, std::string& image) {
                       // Style folder, then BaseTheme folder; the SMB style's art is the shared Resources/Sprite.
                       for (const std::string& st : {style, base, std::string(theme_.smbLayers ? "SMB" : "")}) {
                           if (st.empty()) continue;
                           std::vector<std::string> dirs;
                           if (st == "SMB") {
                               for (const auto& root : roots) {
                                   const fs::path d = fs::path(root) / "Resources" / "Sprite";
                                   if (vfs::exists(d)) dirs.push_back(d.string());
                               }
                           } else {
                               for (const fs::path& f : StyleCatalog::styleFolders(roots, st))
                                   if (vfs::exists(f / "Sprite")) dirs.push_back((f / "Sprite").string());
                           }
                           for (const auto& d : dirs)
                               if (vfs::exists(fs::path(d) / ("Layer" + name + ".sprite"))) {
                                   try {
                                       auto& slot = layerSheets_[d + "|" + name] = loadSprite(d, "Layer" + name);
                                       if (!slot.frames.empty()) { sheet = &slot; image = slot.image; return true; }
                                   } catch (const std::exception& ex) { SDL_Log("Layer%s.sprite: %s", name.c_str(), ex.what()); }
                               }
                           for (const auto& d : dirs)
                               if (vfs::exists(fs::path(d) / ("FarBackground" + name + ".png"))) { image = "FarBackground" + name; return true; }
                       }
                       return false;
                   });
    // Wonder's live 3D far background (Beta 5.5): an EXTRA file next to the theme's original-format 2D files. The original
    // game ignores Backdrop3D/, so shared themes / levels still load there; the FarBackground<Theme>.png layers are never
    // changed, they simply are not drawn while the 3D layer is (and are the fallback when the file is missing or 3D is off).
    backdrop3d_.clear();
    backdrop3dStyle_ = style;
    if (!previewOnly_ && Backdrop3D::enabled()) backdrop3d_.load(renderer_, roots, style, theme_.name);

    laps.lap("backdrop");
    stageGravity_ = level_.raw.value("Gravity", 0.33f);
    if (stageGravity_ <= 0) stageGravity_ = 0.33f;

    // Classic pack: the level file is Resources/Map/Classic/<file> (Demo path parser @_global.c:236350). Confirmed.
    {
        bool classic = false;
        if (newName_.empty() && current_ < levelFiles_.size()) {
            const fs::path dir = fs::path(levelFiles_[current_]).parent_path();
            classic = dir.filename() == "Classic" && dir.parent_path().filename() == "Map" &&
                      dir.parent_path().parent_path().filename() == "Resources";
        }
        player_.setClassicPack(classic);
    }
    // Water. LiquidLayer 2 = Water: the BgLiquidBase rect (0060ce80) starts at (stage height - max(LiquidLayerHeight, 1))
    // * 16 - 8 and covers the rest of the stage. Confirmed. "Theme default" (0) in an Underwater theme: the whole stage
    // is water. Inferred (the Demo's Classic 2-2 / 7-2 have no LiquidLayer and are swum through).
    {
        const int layer = level_.raw.value("LiquidLayer", 0);
        // Underwater = ThemeDefinition Environment 1 (water); the legacy builder gives 1 to Underwater and
        // *CastleUnderWater* themes (FUN_005bd550, confirmed constants; "Environment 1 = whole stage water" inferred).
        const bool underwaterTheme = theme_.environment == 1;
        float surface = 1e9f;
        if (layer == 2) surface = (level_.heightTiles - std::max(level_.raw.value("LiquidLayerHeight", 1), 1)) * T - 8.0f;
        else if (layer == 0 && underwaterTheme) surface = -1e9f;
        waterSurfaceY_ = surface;
        // + 1023 Water pools, + water tiles placed in the stage (85 surface / 101 body: the tiles the LiquidLayer 2 Water layer is
        // drawn with, drawLiquids). Before, a placed water tile was drawn but Mario walked and fell through it like air (Anthony:
        // "water doesn't work"). Status: the tile ids are the original's Water tiles [C, LiquidLayer drawing]; swimming in them [I].
        player_.setWater([this](float x, float y) { return y >= waterSurfaceY_ || inBatch2Water(x, y) || waterTileAt(x, y); });
    }

    laps.lap("water");
    findSpawn();
    respawn();
    laps.lap("spawn");

    // The window keeps the plain game name. It used to add status() ("[1/400] <level> (SMB/Athletic, 400x16 tiles)"), a debug
    // line Anthony saw at the top-left edge over the boot loading screen (the viewer opens its first level at boot 40 %);
    // status() still goes to the log (app/main.cpp) and to --snapshot's index.txt.
    SDL_SetWindowTitle(SDL_RenderGetWindow(renderer_), "Multiverse Revival");
}

bool enemyKind(int type, Enemy::Kind& kind) {
    switch (type) {
        case 3001: case 3043: kind = Enemy::Kind::Goomba; return true;      // Goomba, Galoomba
        case 3002: case 3009: kind = Enemy::Kind::GreenKoopa; return true;  // Turtle
        case 3004: case 3005: kind = Enemy::Kind::RedKoopa; return true;    // RedTurtle
        case 3017: kind = Enemy::Kind::Buzzy; return true;                  // BuzzyBeetle
        case 3049: kind = Enemy::Kind::SpikeTop; return true; // Revival roadmap addition
        case 3018: kind = Enemy::Kind::Spiny; return true;                  // Spiny
        case 3003: case 3020: case 3026: kind = Enemy::Kind::Piranha; return true;  // PiranhaPlant
        case 3019: kind = Enemy::Kind::BulletBill; return true;             // BulletBill
        default: return false;
    }
}

void LevelViewer::spawnEnemies() {
    // Ours (Mario Maker rule): a style marked "MvrSkipHidden" (the SM64 style) does not spawn the object types it hides
    // (UnsupportedTypes) when a level is played in it - they have no art there. The level data is filtered only while
    // the spawners run and is put back after, so the editor and saved levels keep every object.
    std::vector<PlacedObject> keptObjects;
    nlohmann::json keptRaw;
    const bool skipHidden = playing_ && themeSettings_.raw().value("MvrSkipHidden", false);
    if (skipHidden) {
        keptObjects = level_.objects;
        keptRaw = nlohmann::json::object();
        level_.objects.erase(std::remove_if(level_.objects.begin(), level_.objects.end(),
                                            [&](const PlacedObject& o) { return !styleRules_.allows(o.type); }),
                             level_.objects.end());
        for (const char* group : {"Enemy", "Item", "MapObject", "EventObject", "Vehicle", "Helmet"}) {
            auto it = level_.raw.find(group);
            if (it == level_.raw.end() || !it->is_array()) continue;
            keptRaw[group] = *it;
            nlohmann::json shown = nlohmann::json::array();
            for (const auto& o : *it)
                if (!o.is_object() || styleRules_.allows(o.value("Type", 0))) shown.push_back(o);
            *it = std::move(shown);
        }
    }
    spawnAllObjects();
    if (skipHidden) {
        level_.objects = std::move(keptObjects);
        for (auto it = keptRaw.begin(); it != keptRaw.end(); ++it) level_.raw[it.key()] = it.value();
    }
    // Crates take in what lies inside them: once at play start, after every list is filled (Demo 2.1 Stage::OnLoadAfterSelectCharacter
    // FUN_0057ec40 -> FUN_0058ff30 [C]). Not in the editor view: the editor shows every object where it was placed.
    if (playing_) captureCrateContents();
}

void LevelViewer::spawnAllObjects() {
    enemies_.clear();
    emergingEnemies_.clear();
    tongueEnemies_.clear();
    tongueVariants_.clear();
    for (const PlacedObject& o : level_.objects) {
        Enemy::Kind kind;
        if (o.group == "Enemy" && enemyKind(o.type, kind)) {
            if (isHiddenInContainerBlock(static_cast<float>(o.x), static_cast<float>(o.y), o.type)) continue;  // #53: inside ?/brick block
            enemies_.emplace_back(kind, static_cast<float>(o.x), static_cast<float>(o.y));
            enemies_.back().setType(o.type);
            enemies_.back().setLayer(o.layer);
            if (const ESheet* es = enemySheet(o.type)) {  // box at least as tall as the drawn walking sprite
                const float walk = costume::headHeight(es->sheet, "Walk", styleSpriteDirs_);
                if (walk > 14.0f && walk <= 32.0f) enemies_.back().setWalkHeight(walk);
            }
            if (auto es = level_.raw.find("Enemy"); es != level_.raw.end() && es->is_array())
                for (const auto& raw : *es) {
                    if (!raw.is_object() || raw.value("Type", 0) != o.type || raw.value("X", 0.0) != o.x || raw.value("Y", 0.0) != o.y) continue;
                    if (raw.value("MVRFrozen", false)) enemies_.back().freeze(raw.value("MVRFreezeTicks", 600));
                    enemies_.back().setPiranhaDirection(raw.value("Direction", 0));
                    enemies_.back().setArtFlip(raw.value("FlipH", false), raw.value("FlipV", false));
                    // Winged (Paragoomba, Parakoopa, flying Red Koopa ...; Enemy.h setWinged) [C keys]. Stored as a bool or a
                    // number by the different editors.
                    const auto key = [&](const char* k, double dflt) {
                        const auto it = raw.find(k);
                        if (it == raw.end()) return dflt;
                        if (it->is_boolean()) return it->get<bool>() ? 1.0 : 0.0;
                        return it->is_number() ? it->get<double>() : dflt;
                    };
                    enemies_.back().setWinged(key("Winged", 0) != 0);
                    enemies_.back().setFlight(static_cast<int>(key("MoveDistance", Enemy::kDefaultMoveDistance)),
                                              static_cast<int>(key("FlyMode", 0)));
                    break;
                }
            enemies_.back().setLevelBottom(static_cast<float>(level_.heightTiles * T));
        }
    }
    spawnV78Objects();
}

int LevelViewer::migrateOurCostumes() {
    int changed = 0;
    if (!level_.raw.is_object()) return 0;
    if (auto p = level_.raw.find("CostumePool"); p != level_.raw.end() && p->is_array())
        for (auto& v : *p)
            if (v.is_number_integer() && costume::migrateLegacy(v.get<int>()) != v.get<int>()) {
                v = costume::migrateLegacy(v.get<int>());
                ++changed;
            }
    auto it = level_.raw.find("Item");
    if (it == level_.raw.end() || !it->is_array()) return changed;
    std::vector<int> originals;
    bool looked = false;
    for (auto& o : *it) {
        if (!o.is_object()) continue;
        const int type = o.value("Type", 0);
        if (type < costume::kFirstSpecific + 164 || type > costume::kFirstSpecific + 167) continue;
        if (!looked) { originals = costume::available(dataDirs_); looked = true; }
        const int id = costume::migrateItemType(type, originals);
        if (id < 0) continue;
        o["Type"] = costume::kMysteryType;
        o["MVRCostume"] = id;
        ++changed;
    }
    return changed;
}

void LevelViewer::loadBlockContents() {
    blockContents_.clear();
    blockShoeExtra_.clear();
    coinBrickHits_.clear();
    looseItems_.clear();
    migrateOurCostumes();
    {  // NPCs: the old "MVRFacePlayer" becomes "MVRFacing" (NonPlayerCharacter.h), in the stage and its sub-stages
        auto npcKeys = [](nlohmann::json& stage) {
            if (!stage.is_object()) return;
            if (auto ev = stage.find("EventObject"); ev != stage.end() && ev->is_array())
                for (auto& o : *ev) migrateFacingKey(o);
        };
        npcKeys(level_.raw);
        if (auto subs = level_.raw.find("SubStage"); subs != level_.raw.end() && subs->is_array())
            for (auto& s : *subs) npcKeys(s);
    }
    const int w = std::max(1, level_.widthTiles);
    if (auto it = level_.raw.find("Item"); it != level_.raw.end() && it->is_array()) {
        for (const auto& o : *it) {
            if (!o.is_object() || !o.contains("Index")) continue;
            const int index = o.value("Index", -1);
            // One of ours (1000+): a Random shroom in the file with "MVRCostume"; in play it carries its own number (Costume.h).
            const int ours = costume::itemCostumeOf(o);
            const int type = ours >= 0 ? costume::kOursRuntimeType + ours : o.value("Type", 0);
            if (index < 0) continue;
            // In a block: its contents (comes out when hit). In an empty cell: a free item standing there (Anthony: "Why
            // can't power-ups just be placed?"; loose coins were not drawn either).
            if (level_.tileAt(index % w, index / w) != 0) blockContents_[index] = type;
            else looseItems_.push_back({index, type, o.value("MVRStill", false)});
        }
    }
    // Enemy contents (ours, the add-on list "MVREnemyBlock"): an enemy inside a ? / Brick / Hidden block, popped out when it is hit.
    // An "Item" entry in the same cell wins (the original's own contents never change).
    if (auto it = level_.raw.find(kEnemyBlockKey); it != level_.raw.end() && it->is_array()) {
        for (const auto& o : *it) {
            if (!o.is_object()) continue;
            const int index = o.value("Index", -1), type = o.value("Type", 0);
            if (index < 0 || !enemyCanHide(type) || !containerTile(level_.tileAt(index % w, index / w))) continue;
            blockContents_.emplace(index, type);
        }
    }
    // Beta 5.2 (#53): Enemies, Vehicles (including Kuribo's Shoe 8004), and Helmets placed inside ?/Brick/Hidden blocks.
    auto tryContain = [&](float x, float y, int type) -> int {
        const int tx = static_cast<int>(std::floor(x / T));
        const int ty = static_cast<int>(std::floor((y - T * 0.5f) / T));
        if (tx < 0 || ty < 0 || tx >= level_.widthTiles || ty >= level_.heightTiles) return -1;
        if (!isContainerBlockTile(level_.tileAt(tx, ty))) return -1;
        const int idx = ty * w + tx;
        if (blockContents_.count(idx)) return -1;
        blockContents_[idx] = type;
        return idx;
    };
    for (const PlacedObject& o : level_.objects) {
        Enemy::Kind kind;
        if (o.group == "Enemy" && enemyKind(o.type, kind)) tryContain(static_cast<float>(o.x), static_cast<float>(o.y), o.type);
    }
    if (auto it = level_.raw.find("Vehicle"); it != level_.raw.end() && it->is_array()) {
        for (const auto& o : *it) {
            if (!o.is_object()) continue;
            const int type = o.value("Type", 0);
            if (type != 8001 && type != 8003 && type != 8004 && type != 8005 && type != 8006 && type != 8007) continue;
            const int idx = tryContain(static_cast<float>(o.value("X", 0.0)), static_cast<float>(o.value("Y", 0.0)), type);
            if (idx >= 0 && type == 8004) {
                auto flag = [&](const char* k) { auto f = o.find(k); return f != o.end() && (f->is_boolean() ? f->get<bool>() : f->is_number() && f->get<double>() != 0); };
                auto st = o.find("ShoeType");
                blockShoeExtra_[idx] = {st != o.end() && st->is_number() && st->get<int>() == 1, flag("Winged"), flag("PowerUp")};
            }
        }
    }
    if (auto it = level_.raw.find("Helmet"); it != level_.raw.end() && it->is_array()) {
        for (const auto& o : *it) {
            if (!o.is_object()) continue;
            const int type = o.value("Type", 0);
            if (type != 9001 && type != 9002 && type != 9500) continue;
            tryContain(static_cast<float>(o.value("X", 0.0)), static_cast<float>(o.value("Y", 0.0)), type);
        }
    }
}

Item::Kind LevelViewer::itemKindFor(int itemType) const {
    // Power-up suits (PowerUp.h): a Suit item when the style supports it, else the Fire Flower the original swaps
    // in (v7.8 item factory + FUN_0058a300(0x12), Demo FUN_005bd2c0(0x12); confirmed). "X or Mushroom" (2101+)
    // gives the Mushroom while Mario is small, exactly like 2100.
    if (itemType == 2028) return Item::Kind::Clock;
    if (powerup::isProgressive(itemType))
        return !player_.big() ? Item::Kind::Mushroom : styleRules_.allows(itemType, character_) ? Item::Kind::Suit : Item::Kind::FireFlower;
    if (powerup::formForItem(itemType) != powerup::Form::None)
        return styleRules_.allows(itemType, character_) ? Item::Kind::Suit : Item::Kind::FireFlower;
    switch (itemType) {
        case 2001: case 2023: case 2024: case 2036: return Item::Kind::Coin;
        case 2002: return Item::Kind::Mushroom;
        case 2003: return Item::Kind::OneUp;
        case 2051: return Item::Kind::OneUp;  // 3-UP Moon: three lives (coin/3-UP item ids confirmed)
        case 2004: return Item::Kind::FireFlower;
        case 2005: return Item::Kind::Star;
        case 2025: return Item::Kind::Key;  // DoorKey: collected into the key inventory (see LevelViewerDoors.cpp)
        case 2100: return player_.big() ? Item::Kind::FireFlower : Item::Kind::Mushroom;  // progressive
        // v7.8 items.
        case 2040: return Item::Kind::Heart;
        case 2041: return Item::Kind::HeartContainer;
        case 2042: return styleRules_.supportsPowerUp("Boomerang", character_) ? Item::Kind::BoomerangFlower : Item::Kind::FireFlower;
        case 2037: case 2038: case 2039: return Item::Kind::BigCoin;  // 10 / 30 / 50 Coin (BigCoin)
        case 2047: return Item::Kind::PoisonMushroom;
        case 2048: case 2049: return Item::Kind::RottenMushroom;
        default: return Item::Kind::Mushroom;
    }
}

void LevelViewer::spawnLooseItems() {
    items_.erase(std::remove_if(items_.begin(), items_.end(), [](const Item& i) { return i.isPlaced(); }), items_.end());
    const int w = std::max(1, level_.widthTiles);
    for (const auto& [index, type, still] : looseItems_) {
        if (type == 2019 || type == 2017) continue;  // a Yoshi Egg / Vine needs a block to come out of
        items_.push_back(Item::placed(itemKindFor(type), index % w, index / w, type, still));
        items_.back().setWinged(type == 2049);
    }
}

float LevelViewer::firstFreeItemX(int type, int fromTx) const {
    for (const Item& i : items_)
        if (i.isPlaced() && i.type() == type && i.state() == Item::State::Active && (fromTx < 0 || i.blockTx() == fromTx)) return i.x();
    return -1;
}

int LevelViewer::freeItemsInPlay() const {
    return static_cast<int>(std::count_if(items_.begin(), items_.end(),
                                          [](const Item& i) { return i.isPlaced() && i.state() == Item::State::Active; }));
}

void LevelViewer::respawn() {
    partnerSpawned_ = false;
    dropCarry();
    kickPoseTicks_ = carryCooldown_ = 0;
    player_.setPMeter(0);
    player_.setSpinJump(false);
    flying_ = false;
    airSpinUsed_ = false;
    airSpinTicks_ = 0;
    jumpChain_ = 0;
    landedTick_ = -1000;
    pounding_ = false;
    poundLandAge_ = -1;
    poundPressTick_ = false;
    poundCooldown_ = 0;
    resetRoadmap();
    // Restore the level as loaded: used blocks, broken bricks and collected items come back.
    if (!pristineTiles_.empty() && level_.tiles != pristineTiles_) {
        level_.tiles = pristineTiles_;
        display_ = GroundAutoTile::shape(level_, level_.raw.value("RandomSeed", 0), pipeCoveredGround_.empty() ? nullptr : &pipeCoveredGround_);
    }
    loadBlockContents();
    keyCoinMax_ = 0;  // counted once: hitBlock erases the contents as they come out
    for (const auto& c : blockContents_) keyCoinMax_ += c.second == 2024;
    keyCoinCur_ = 0;
    items_.clear();
    spawnLooseItems();
    bumps_.clear();
    debris_.clear();
    invincibleTicks_ = 0;
    starTicks_ = 0;
    combo_.reset();
    comboGrounded_ = false;
    hurryUp_ = false;
    spawnEnemies();
    dyingTicks_ = 0;
    deathReported_ = false;
    clearedReported_ = false;
    event_ = Event::None;
    if (!keepPower_) {
        player_.setBig(false);
        clearForm();
        costume_ = -1;
    }
    keepPower_ = false;
    if (hp_.meter && !player_.big()) player_.setBig(true);  // power-meter style (SM64): Mario is always full size (ours)
    goal_ = Goal::None;
    goalCd_ = {};  // the stage-clear tally of the previous run must not leak into this one (a castle / goal post ending reaches Done without re-initialising it)
    objRand_ = 12345;  // the shared object RNG starts every level run from the same seed (it only had its initial value at construction)
    timeLeft_ = level_.raw.value("Time", 0) > 0 ? level_.raw.value("Time", 300) : 300;  // level "Time" or 300 (inferred default)
    if (timePercent_ != 100) timeLeft_ = std::max(1, timeLeft_ * timePercent_ / 100);  // Challenge time rule (ours)
    timeTicks_ = 0;
    playClock_ = 0;
    goalTicks_ = 0;
    goalWatch_ = 0;
    goalSkipHeld_ = false;
    flagDrop_ = 0;
    fireballs_.clear();
    marioIceBalls_.clear();
    marioHammers_.clear();
    bubbles_.clear();
    yoshiFires_.clear();
    bubbleHeat_ = 0;
    tailTicks_ = dashTicks_ = giantTicks_ = clockTicks_ = 0;
    throwTicks_ = 0;
    pipeEnterTicks_ = pipeExitTicks_ = 0;
    // Never start inside solid tiles: a level with no Starting Point (1-3 Bullet Bill Heights has none: the default spot is the stage's
    // bottom-left, which is ground there) or one placed in the ground starts at the first free spot straight up [ours; the original's
    // default is not traced].
    float spawnFeetY = spawnY_;
    {
        // Inside = a point just above the feet (the last pixel row of the body, left / middle / right) is in a solid tile. Only the feet row:
        // a start whose head overlaps a block above (a test starting under a Music Block) is left alone, and touching a tile's top is not inside it.
        auto blocked = [&](float feet) {
            const int ty = static_cast<int>(std::floor((feet - 1.0f) / T));
            for (const float dx : {-5.0f, 0.0f, 5.0f})
                if (collisionAt(static_cast<int>(std::floor((spawnX_ + dx) / T)), ty) == TileCollision::Solid) return true;
            return false;
        };
        for (int guard = 0; guard < level_.heightTiles * T && spawnFeetY > 16.0f && blocked(spawnFeetY); ++guard) spawnFeetY -= 1.0f;
        if (spawnFeetY != spawnY_) SDL_Log("spawn: the start point is inside solid tiles, moved up %d px", static_cast<int>(spawnY_ - spawnFeetY));
    }
    player_.spawn(spawnX_, spawnFeetY);
    prevPX_ = player_.x();
    prevPY_ = player_.y();
    followCamera(true);
    prevCamX_ = camX_;
    prevCamY_ = camY_;
    interp_.clear();  // a respawn snaps: nothing slides from where it was
}

std::string LevelViewer::status() const {
    if (levelFiles_.empty()) return error_;
    std::string name = fs::path(levelFiles_[current_]).filename().string();
    if (!error_.empty()) return "[" + std::to_string(current_ + 1) + "/" + std::to_string(levelFiles_.size()) + "] " + name + " — ERROR: " + error_;
    return "[" + std::to_string(current_ + 1) + "/" + std::to_string(levelFiles_.size()) + "] " +
           (level_.title.empty() ? name : level_.title) + " (" + (level_.gameTheme.empty() ? "SMB" : level_.gameTheme) + "/" +
           theme_.name + ", " + std::to_string(level_.widthTiles) + "x" + std::to_string(level_.heightTiles) + " tiles)";
}

// Collision class from the original table (game/physics/TileCollision). Level sides are walls; above/below is open.
TileCollision LevelViewer::collisionAt(int tx, int ty) const {
    if (tx < 0 || tx >= level_.widthTiles) return TileCollision::Solid;
    if (ty < 0 || ty >= level_.heightTiles) return TileCollision::None;
    if (const uint8_t s = structureSolid_[static_cast<size_t>(ty) * level_.widthTiles + tx]) {
        if (s == 1) return TileCollision::Solid;
        if (tileCollision(level_.tileAt(tx, ty)) != TileCollision::Solid) return TileCollision::SemiSolid;  // 2: one-way (platform objects)
    }
    const uint16_t id = level_.tileAt(tx, ty);
    if (id == 3) return TileCollision::Hidden;  // hidden block (passable in the original table; revealed by a head-hit)
    if (CustomBlocks::isCustom(id)) return custom_.solid(id) ? TileCollision::Solid : TileCollision::None;  // 900-907 (CustomBlock.h)
    return tileCollision(id);
}

// The same for one kind of mover: a Custom Block is solid only for the movers its CollideWith names (bit 1 Player, bit 2 Enemy).
// Mario's physics and the walking enemies use it; other objects keep collisionAt (solid when any bit is set) [I].
TileCollision LevelViewer::collisionFor(int tx, int ty, int moverBit) const {
    if (tx >= 0 && ty >= 0 && tx < level_.widthTiles && ty < level_.heightTiles &&
        !structureSolid_[static_cast<size_t>(ty) * level_.widthTiles + tx])
        if (const CustomBlockDef* d = custom_.def(level_.tileAt(tx, ty)))
            return (d->collideWith & moverBit) ? TileCollision::Solid : TileCollision::None;
    return collisionAt(tx, ty);
}

void LevelViewer::setTile(int tx, int ty, uint16_t id) {
    if (tx < 0 || ty < 0 || tx >= level_.widthTiles || ty >= level_.heightTiles) return;
    const size_t i = static_cast<size_t>(ty) * level_.widthTiles + tx;
    level_.tiles[i] = id;
    display_[i] = id;
    slopeShapeTick_ = ~0ull;
}

// Block hit from below. Status: inferred — tile ids (1 brick, 2 "?", 3 hidden, 5 used) from the tile sheet and the
// level data; contents from the level's Item list (Index = ty * width + tx); multi-coin bricks give up to 10 coins.
int LevelViewer::knockEnemiesOnBlock(int tx, int ty) {
    const float bcx = tx * T + T / 2.0f, top = static_cast<float>(ty * T);
    int n = 0;
    // `feet` = the enemy's feet y (HammerBro and friends report y() as feet too); standing on the block = feet at its top.
    const auto on = [&](float x, float feet) { return std::fabs(x - bcx) < T && std::fabs(feet - top) < 2.0f; };
    for (Enemy& e : enemies_)
        if (e.state() != Enemy::State::Gone && on(e.x(), e.y())) { e.knockAway(bcx); ++n; }
    // The Bros, Dry Bones, Blooper ... : the same message in 7.8 (they all run EnemyObjectBase's knocked-away state); [I] per class.
    const auto each = [&](auto& list) {
        for (auto& e : list)
            if (!e.gone() && !e.knockedAway() && on(e.x(), e.y())) { e.knockAway(bcx); ++n; }
    };
    each(b1_.hammerBros);
    each(b1_.fireBros);
    each(b1_.boomerangBros);
    each(b1_.sledgeBros);
    each(iceBros_);
    each(b1_.bloopers);
    each(b1_.cheepCheeps);
    each(b1_.lakitus);
    each(b1_.suns);
    for (HeavyBrothers& h : b1_.heavyBros)
        if (!h.body.gone() && !h.body.knockedAway() && on(h.body.x(), h.body.y())) { h.body.knockAway(bcx); ++n; }
    // Demo 2.1 decides per class whether the bump (generic hit 0x4a, hit-type 2) lands: virtual +0x3f8 (slot 254) canBeHit(type).
    // The base FUN_00568be0 ignores the type (true while +0x6c < 1 and +0x64 < 1): Hammer/Boomerang/Fire/Sledge Bros, Magikoopa,
    // Monty Mole, Pokey, Rex, Charging Chuck all take it. These classes override it and refuse type 2 (their switch lists the types
    // they take, 2 is not one): Boo 0x00487da0, Thwomp 0x00482380, Wiggler 0x0048c000, Chain Chomp 0x0047c570, Dry Bones 0x00483850,
    // Fish Bone 0x0048fff0, Buzzy Beetle 0x00478690. So those are left alone here (Dry Bones and Chain Chomp used to be knocked
    // away: wrong for Demo 2.1). Rocky Wrench 0x0044e2f0 always says yes; Bobomb 0x0047ee10 says yes to type 2 (except lit state
    // 0x97); Koopa/Red Koopa/Spiny 0x00468d10 say no only in state 0x92 and while a shell timer runs (+0xe8) [I: shell states].
    // The base reaction FUN_005ab5e0 sets vy = -3.0 (0xc0400000) and pushes away from the source, then the enemy dies; the Batch3
    // classes have no flipped sprite, so they leave the way their stomp does [I].
    const auto defeat = [&](auto& list) {
        for (auto& e : list)
            if (!e.gone() && on(e.x(), e.y())) { e.bumpDefeat(); ++n; }
    };
    defeat(b3_.montyMoles);
    defeat(b3_.rockyWrenches);
    defeat(b3_.magikoopas);
    for (VariantEnemy& ve : b3_.variants)  // public x / y members
        if (!ve.gone() && on(ve.x, ve.y)) { ve.bumpDefeat(); ++n; }
    const auto defeatHp = [&](auto& list) {
        for (auto& e : list)
            if (!e.defeated() && on(e.x(), e.y())) { e.bumpDefeat(); ++n; }
    };
    defeatHp(b3_.rexes);
    defeatHp(b3_.chucks);
    defeatHp(b3_.pokeys);
    // Bob-omb: the bump is message 0x4a with hit type 2 (the comment above) [C]; FUN_0047ee10 takes type 2 unless lit (0x97), and
    // the handler FUN_0047cc70 knocks it away (state 9: no fuse, no explosion) [C]; it sets vx / vy only for the sources
    // 0xfa1 / 0xbcc / 0xfa7, so for a block they stay as they were [C]. (It used to light the fuse, a guess.)
    for (Bobomb& b : b3_.bobombs)
        if (b.state() == Bobomb::State::Walk && on(b.x(), b.y()) && b.hitType2(0.0f, false)) ++n;
    return n;
}

void LevelViewer::creditShopCoin(bool guest) {
    if (partnerActive_ && (guest || firstFinisher_ == 1)) ++guestCoins_;
    else stats::bump(stats::Coins);
}

void LevelViewer::hitBlock(int tx, int ty, bool byShell, bool guest) {
    hitFlashTx_ = tx; hitFlashTy_ = ty; hitFlashTicks_ = 12;  // hitbox overlay flash (cheap, always recorded)
    const uint16_t id = level_.tileAt(tx, ty);
    if (noteKind(id) != NoteKind::None) { noteHit(tx, ty, -1); return; }  // Note / Music / Marimba block (NoteBlock.h)
    const int index = ty * level_.widthTiles + tx;
    auto content = blockContents_.find(index);
    const bool hasItem = content != blockContents_.end();
    const int type = hasItem ? content->second : 0;

    auto bump = [&] {
        bumps_.push_back({tx, ty, 0});
        playSE("HitBlock");  // name confirmed (Game::vfunction13 preload list); used for every bump: inferred
        // Anything standing on the block gets knocked away (enemies) or bounced (items like Mushrooms/1-Ups/Stars).
        const float bcx = tx * T + T / 2.0f;
        knockEnemiesOnBlock(tx, ty);
        bumpCratesOnBlock(tx, ty);
        for (Item& it : items_)
            if (it.state() == Item::State::Active && std::fabs(it.x() - bcx) < T && std::fabs(it.y() - ty * T) < 3.0f)
                it.bumpFromBelow(bcx);
    };
    auto spawnItem = [&](int itemType) {
        if (itemType == 2019) { spawnYoshiEgg(tx, ty); return; }  // Yoshi Egg (YoshiEgg.h)
        if (itemType == 2017) { growVine(tx, ty); return; }  // Vine item: grows a climbable vine (GrowingVine.h)
        // Beta 5.2 (#53): Enemies, Kuribo's Shoe (8004), Vehicles, and Helmets placed inside ?/Brick blocks.
        const float cx = tx * T + T / 2.0f, topY = static_cast<float>(ty * T);
        Enemy::Kind ek;
        if (enemyKind(itemType, ek)) {
            playSE("ItemPop");
            spawnEffect(FxKind::Twinkle, cx, topY - 4.0f);
            // Rises out of the block's top over kEnemyEmergeTicks, then walks (updateEmergingEnemies).
            EmergingEnemy em{Enemy(ek, cx, topY), 0, topY};
            em.enemy.carry(0.0f, topY + T);  // starts inside the block, feet on its bottom edge
            em.enemy.setType(itemType);
            em.enemy.setLevelBottom(static_cast<float>(level_.heightTiles * T));
            if (const ESheet* es = enemySheet(itemType)) {
                const float walk = costume::headHeight(es->sheet, "Walk", styleSpriteDirs_);
                if (walk > 14.0f && walk <= 32.0f) em.enemy.setWalkHeight(walk);
            }
            emergingEnemies_.push_back(std::move(em));
            return;
        }
        if (itemType == 8004) {
            playSE("ItemPop");
            spawnEffect(FxKind::Twinkle, cx, topY - 4.0f);
            BlockShoeExtra ex;
            if (auto se = blockShoeExtra_.find(index); se != blockShoeExtra_.end()) ex = se->second;
            b3_.shoes.emplace_back(cx, topY, ex.stiletto ? GoombaShoe::Type::Stiletto : GoombaShoe::Type::Goomba, ex.winged, ex.powerUp);
            return;
        }
        if (itemType == 8003) {
            playSE("ItemPop");
            spawnEffect(FxKind::Twinkle, cx, topY - 4.0f);
            b3_.clownCars.emplace_back(cx, topY);
            return;
        }
        if (itemType == 8001 || itemType == 8005 || itemType == 8006 || itemType == 8007) {
            playSE("ItemPop");
            spawnEffect(FxKind::Twinkle, cx, topY - 4.0f);
            const auto col = itemType == 8005 ? YoshiVehicle::Color::Red : itemType == 8006 ? YoshiVehicle::Color::Yellow : itemType == 8007 ? YoshiVehicle::Color::Blue : YoshiVehicle::Color::Green;
            b3_.yoshis.emplace_back(cx, topY, col);
            return;
        }
        if (itemType == 9001 || itemType == 9002 || itemType == 9500) {
            playSE("ItemPop");
            spawnEffect(FxKind::Twinkle, cx, topY - 4.0f);
            const auto hk = itemType == 9002 ? ShellHelmet::Kind::Spiny : itemType == 9500 ? ShellHelmet::Kind::Pumpkin : ShellHelmet::Kind::Buzzy;
            b3_.helmets.emplace_back(cx, topY, hk);
            return;
        }
        const Item::Kind kind = itemKindFor(itemType);
        // Sounds: "Coin" (EffectCoin::vfunction38, confirmed), "ItemPop" when an item rises out
        // (ItemObjectBase::vfunction38, confirmed), "1UP" at 100 coins (file name; call point inferred).
        if (itemType == 2024) { ++keyCoinCur_; ++cc_.keyCoins; }  // a KeyCoin out of a block counts toward the stage counter
        if (kind == Item::Kind::Coin) {
            ++coins_;
            ++cc_.coins;  // clear conditions
            creditShopCoin(guest);
            score_ += 200;
            playSE("Coin");
            if (coins_ >= 100) { coins_ -= 100; ++lives_; playSE("1UP"); }
        } else {
            playSE("ItemPop");
            spawnEffect(FxKind::Twinkle, tx * T + T / 2.0f, ty * T - 4.0f);  // item popping out sparkles (FUN_004be8e0 / 004c06f0 ItemPop sites) [I] placement
        }
        items_.emplace_back(kind, tx, ty);
        items_.back().setWinged(itemType == 2049);  // 2049 = RottenMushroom with the Winged flag (+0x65; confirmed)
        items_.back().setType(itemType);  // 2800 / 2801+N: a Mushroom that gives a costume (MysteryMushroom; confirmed)
    };
    for (MessageBlock& mb : b3_.messageBlocks)
        if (mb.tileX() == tx && mb.tileY() == ty) {
            if (!mb.message().empty() && !byShell) {  // an empty message shows nothing, so it opens (and pauses) nothing; a shell only bumps it
                mb.bonkFromBelow();
                msgJumpHeld_ = true;
            }
            bump();
            return;
        }
    if (false) {
    };

    if (const CustomBlockDef* cb = custom_.def(id)) {  // Custom Block 900-907 (CustomBlock.h) [I]
        if (cb->strength == 1 && (player_.big() || byShell)) {  // Weak Brick: breaks like a brick
            setTile(tx, ty, 0);
            playSE("BreakBlock");
            for (int k = 0; k < 4; ++k)
                debris_.push_back({tx * T + (k % 2 ? 12.0f : 4.0f), ty * T + (k < 2 ? 4.0f : 12.0f), k % 2 ? 1.0f : -1.0f, k < 2 ? -6.0f : -4.0f});
            knockEnemiesOnBlock(tx, ty);
            bumpCratesOnBlock(tx, ty);
            for (Item& it : items_)
                if (it.state() == Item::State::Active && std::fabs(it.x() - (tx * T + T / 2.0f)) < T && std::fabs(it.y() - ty * T) < 3.0f)
                    it.bumpFromBelow(tx * T + T / 2.0f);
        } else if (cb->bounceOnHit) {
            bump();
        }
        return;
    }
    if (id == 152) {  // Flip Block (B15, LevelViewerBlockTiles.cpp): bounces and spins
        hitFlipBlock(tx, ty);
        return;
    }
    if (id == 0xB0) {  // On/Off Switch (176): hit from below swaps the on/off blocks (LevelViewerOnOff.cpp) [C]
        pressOnOff();
        bump();
        return;
    }
    const int spent = styleBlocksVanish_ && vanishOption_ ? 0 : 5;  // 5 = the used block; SM64 style: the box is simply gone (ours)
    if (id == 2 || id == 3) {  // "?" block or hidden block
        setTile(tx, ty, spent);
        bump();
        spawnItem(hasItem ? type : 2001);
        if (hasItem) blockContents_.erase(content);
    } else if (id == 1) {  // brick
        if (hasItem && (type == 2001 || type == 2036) && byShell) {  // shell: one coin, then the used block (Anthony's SMB3 rule)
            setTile(tx, ty, spent);
            bump();
            spawnItem(type);
            blockContents_.erase(content);
        } else if (hasItem && (type == 2001 || type == 2036)) {
            bump();
            spawnItem(type);
            if (++coinBrickHits_[index] >= 10) { setTile(tx, ty, spent); blockContents_.erase(content); }
        } else if (hasItem) {
            setTile(tx, ty, spent);
            bump();
            spawnItem(type);
            blockContents_.erase(content);
        } else if (player_.big() || byShell) {  // a shell breaks an empty brick whatever Mario's size (ours, SMB3 rule)
            setTile(tx, ty, 0);  // break
            playSE("BreakBlock");  // ControllableObject::vfunction77 (confirmed name and caller)
            for (int k = 0; k < 4; ++k)
                debris_.push_back({tx * T + (k % 2 ? 12.0f : 4.0f), ty * T + (k < 2 ? 4.0f : 12.0f), k % 2 ? 1.0f : -1.0f, k < 2 ? -6.0f : -4.0f});
            knockEnemiesOnBlock(tx, ty);
            bumpCratesOnBlock(tx, ty);
            for (Item& it : items_)
                if (it.state() == Item::State::Active && std::fabs(it.x() - (tx * T + T / 2.0f)) < T && std::fabs(it.y() - ty * T) < 3.0f)
                    it.bumpFromBelow(tx * T + T / 2.0f);
        } else {
            bump();
        }
    }
}

int LevelViewer::bumpOffset(int tx, int ty) const {
    if (const int n = notes_.offset(tx, ty)) return n;
    for (const Bump& b : bumps_)
        if (b.tx == tx && b.ty == ty) return -std::min(b.t, 8 - b.t) / 2 * 2;  // up 8 px and back over 8 ticks (inferred)
    return 0;
}

void LevelViewer::updateEmergingEnemies() {
    for (EmergingEnemy& em : emergingEnemies_) {
        ++em.t;
        // Feet rise from the block's bottom edge to its top edge in kEnemyEmergeTicks even steps.
        em.enemy.carry(0.0f, em.topY + T - static_cast<float>(T) * std::min(em.t, kEnemyEmergeTicks) / kEnemyEmergeTicks);
    }
    for (size_t i = 0; i < emergingEnemies_.size();) {
        if (emergingEnemies_[i].t < kEnemyEmergeTicks) { ++i; continue; }
        Enemy e = std::move(emergingEnemies_[i].enemy);
        emergingEnemies_.erase(emergingEnemies_.begin() + static_cast<std::ptrdiff_t>(i));
        e.activate(player_.x());  // out: active from now (the on-screen wake rule does the rest)
        enemies_.push_back(std::move(e));
    }
}

void LevelViewer::updateItems() {
    updateEmergingEnemies();
    auto collide = [this](int tx, int ty) { return collisionAt(tx, ty); };
    for (Bump& b : bumps_) ++b.t;
    bumps_.erase(std::remove_if(bumps_.begin(), bumps_.end(), [](const Bump& b) { return b.t > 8; }), bumps_.end());
    for (Debris& d : debris_) { d.vy += stageGravity_ * 2; d.x += d.vx; d.y += d.vy; }
    debris_.erase(std::remove_if(debris_.begin(), debris_.end(), [this](const Debris& d) { return d.y > level_.heightTiles * T + 32; }), debris_.end());

    const std::vector<SolidBox>* crates = crateBoxes();  // crates are solid to items (TileCollision.h SolidBox) [C 2.1]
    for (Item& it : items_) {
        it.setTarget(player_.x(), starTicks_ > 0);
        it.tick(collide, stageGravity_, crates);
        if (!it.collectable()) continue;
        // Pickups enter the same inventory and score once, regardless of who reached them.
        const bool partnerTouch = partner() && !it.harmful() &&
                                  std::fabs(it.x() - partner_.x()) < 7 + partner_.halfWidth() &&
                                  it.y() > partner_.y() - partner_.height() && it.y() - 14 < partner_.y();
        const bool leadTouch = std::fabs(it.x() - player_.x()) < 7 + player_.halfWidth() &&
                               it.y() > player_.y() - player_.height() && it.y() - 14 < player_.y();
        const bool touch = leadTouch || partnerTouch;
        // Card GetItemByShell 0x80 (Demo FUN_005b7830 [C]): coins 2001 / 2023, KeyCoin 2024, key 2025, 2028 and 2037-2039 are Mario's
        // when one of his kicked Koopa / Buzzy shells (0xbba 0xbbc 0xbc9 0xbca) touches them. All sliding shells here are his.
        auto shellGets = [&]() {
            if (!hasAbility(ability::GetItemByShell)) return false;
            const int t = it.type();
            if (!(t == 2001 || t == 2023 || t == 2024 || t == 2025 || t == 2028 || (t >= 2037 && t <= 2039))) return false;
            for (const Enemy& s : enemies_)
                if (s.state() == Enemy::State::ShellSliding && std::fabs(it.x() - s.x()) < 7 + s.halfWidth() && it.y() > s.y() - s.height() &&
                    it.y() - 14 < s.y())
                    return true;
            return false;
        };
        if (!(touch || (!it.harmful() && yoshiTongueReaches(it.x(), it.y() - 7.0f)) || shellGets()) || dyingTicks_ > 0) continue;  // Yoshi's tongue picks items up too
        if (it.harmful()) {
            // Poison / Rotten Mushroom: 1 damage, the item is gone, no score or sound (v7.8 vfunction263 @ 0x005a5fc0,
            // Rotten vfunction265 @ 0x005a6f10; confirmed). Only while Mario can be hurt; a starred Mario kills the
            // Rotten one (confirmed).
            if (starTicks_ > 0 && it.kind() == Item::Kind::RottenMushroom) { it.collect(); score_ += 200; playSE("Kicked"); continue; }
            if (invincibleTicks_ > 0) continue;
            it.collect();
            if (it.kind() == Item::Kind::RottenMushroom)
                skulls_.push_back({player_.x(), player_.y() - player_.height() - 2, -0.5f, 0});
            hurtPlayer();
            if (dyingTicks_ > 0) return;
            continue;
        }
        if (it.kind() == Item::Kind::Coin) {  // a placed coin (Item::placed): counted like a block's coin
            it.collect();
            ++coins_;
            ++cc_.coins;  // clear conditions
            score_ += 200;
            playSE("Coin");
            if (coins_ >= 100) { coins_ -= 100; ++lives_; playSE("1UP"); }
            continue;
        }
        if (it.kind() == Item::Kind::Key) {
            it.collect();
            ++keys_;
            ++cc_.keys;  // clear conditions
            playSE("DoorKey");  // ControllableObject pickup case 0x7e9 (confirmed name and caller)
            continue;
        }
        it.collect();
        if (it.type() == 2024) { ++keyCoinCur_; ++cc_.keyCoins; }
        if (it.kind() == Item::Kind::Suit || it.kind() == Item::Kind::Mushroom || it.kind() == Item::Kind::FireFlower)
            // card ItemBox: what he had goes in the box, before the new item applies. An item made from its kind alone has
            // type 0 (block contents, preview items): its kind's item id stands in (Mushroom 2002, Fire Flower 2004).
            stashForItemBox(it.type() ? it.type() : it.kind() == Item::Kind::Mushroom ? 2002 : it.kind() == Item::Kind::FireFlower ? 2004 : 0);
        if (it.kind() == Item::Kind::Clock) {  // Clock: enemies stand still (duration ours: 10 s)
            playSE("Clock");                   // name confirmed (Resources/Sound/Clock)
            score_ += 1000;
            freezeEnemies(600);
            continue;
        }
        if (it.kind() == Item::Kind::Suit) {  // a power-up suit (PowerUp.h)
            powerup::Form f = powerup::formForItem(it.type());
            if (f == powerup::Form::None) f = powerup::progressiveFormForItem(it.type(), true);
            if (f != powerup::Form::None) {
                if (f == powerup::Form::Giant) setForm(f);  // Mega Mushroom: its own grow (ours), no shape-change freeze
                else beginShapeChange(true, f);             // GameStateShapeChange (vfunction38 6..0x11 + state 0x17) [C]
                dustPuff(player_.x(), player_.y() - player_.height() * 0.5f, 2);  // PowerUpSmoke (FUN_005d2330 etc.) [I] placement
                score_ += 1000;
                // The original's own pick-up sounds (Resources/Sound): Mega and Weird have their own, the rest PowerUp.
                playSE(f == powerup::Form::Giant ? "PowerUpMega" : f == powerup::Form::Weird ? "PowerUpWeird" : "PowerUp");
            }
            continue;
        }
        if (it.kind() == Item::Kind::Heart || it.kind() == Item::Kind::HeartContainer || it.kind() == Item::Kind::BoomerangFlower ||
            it.kind() == Item::Kind::BigCoin) {
            collectV78Item(it, partnerTouch && !leadTouch);
            continue;
        }
        // Mystery shroom (2800) / a set costume (2801+N): game/player/Costume.h has the rule and its sources.
        if (costume::isCostumeItem(it.type())) {
            playSE("PowerUp");
            score_ += costume::kPoints;
            // ours: the stage's Random pool (editor), empty in original levels; read defensively (Costume.h)
            const std::vector<int> pool = costume::readPool(level_.raw);
            const int id = costume::pickWithPool(it.type(), pool, costume::readPoolOnce(level_.raw), &poolPick_,
                                                 [] { return std::rand(); });
            if (costume_ != id) wearCostume(id);
            continue;
        }
        // Getting an item (ControllableObject::vfunction169): "PowerUp" for power-ups (confirmed name and caller),
        // "1UP" for the green mushroom (inferred: the name is not a plain string in v7.8). Star: Starman BGM only.
        if (it.kind() == Item::Kind::Mushroom || it.kind() == Item::Kind::FireFlower) playSE("PowerUp");
        else if (it.kind() == Item::Kind::OneUp) playSE("1UP");
        switch (it.kind()) {
            case Item::Kind::Mushroom:  // 0x7d2: only a small Mario changes shape (FUN_0047e300 check) [C]
                score_ += 1000;
                if (!player_.big()) beginShapeChange(true, form_);
                break;
            case Item::Kind::FireFlower:  // 0x7d4: shape 4 unless already Fire [C]
                score_ += 1000;
                if (form_ != powerup::Form::Fire) beginShapeChange(true, powerup::Form::Fire);
                break;
            case Item::Kind::OneUp:
                if (it.type() == 2051) {  // 3UP Moon: three lives, the "1UP" sound three times, the "3UP" sign (Effect 151) [doc, devlog]
                    lives_ += 3;
                    cc_.oneUps += 3;
                    seQueue_.push_back({12, "1UP"});  // the first plays above; 12 ticks apart [I]
                    seQueue_.push_back({24, "1UP"});
                    spawnEffect(FxKind::Moon3Up, player_.x(), player_.y() - player_.height() - 8.0f);
                } else {
                    lives_ += 1;
                    cc_.oneUps += 1;
                }
                break;
            case Item::Kind::Star: ++cc_.stars; score_ += 1000; invincibleTicks_ = starTicks_ = contact::kStarTicks; break;  // 768 ticks, +1000 (ControllableObject::vfunction158 @ 0x005ff250, confirmed)
            default: break;
        }
    }
    // A flower form replaces the costume (power 4 etc.; confirmed); a small Mario (time up, give up) has none.
    if (hasForm() || !player_.big()) costume_ = -1;
    items_.erase(std::remove_if(items_.begin(), items_.end(), [](const Item& i) { return i.state() == Item::State::Gone; }), items_.end());
}

bool LevelViewer::messagePopupOpen() const {
    return std::any_of(b3_.messageBlocks.begin(), b3_.messageBlocks.end(),
                       [](const MessageBlock& mb) { return mb.activePopup() && !mb.message().empty(); });
}

void LevelViewer::wearCostume(int id) {
    costume_ = id;
    if (id < 0) return;
    player_.setBig(true);
    clearForm();
    for (int k = 0; k < 2; ++k) {
        const int sheet = k == 0 ? id : costume::sheetFor(id, true);
        costumeSheets_[k] = {};
        if (k == 1 && sheet == id) continue;
        if (!costume::load(dataDirs_, sheet, costumeSheets_[k])) costumeSheets_[k] = {};
    }
    {
        const costume::Box b = costume::boxFor(costumeSheets_[0]);  // the box depends on the costume sheet (Anthony)
        costumeStand_ = b.stand;
        costumeCrouch_ = b.crouch;
        costumeWidth_ = b.width;
        player_.setCostume(costumeStand_, costumeCrouch_, costumeWidth_);
    }
}

// emergingOnly: items still rising out of their block, drawn before the tiles so the block covers them (as in the
// Mario games). Otherwise everything else, after the tiles. Status: inferred draw order.
void LevelViewer::drawItems(int cx, int cy, bool emergingOnly) {
    const SpriteSheet* sheet = objectSheet("Item");
    if (!sheet) return;
    SDL_Texture* tex = themedTexture("Item", sheet);
    if (!tex) return;
    if (!emergingOnly) {
        // A Vine item (2017) standing free in an empty cell (sky stages) is drawn as its head (Item frame 11, feet 15 px below the
        // cell's top) over its body (frame 12, 16 px lower) [I: Demo 2.1 draw check, Classic 4-2Sky, BonusSky1, BonusSky2].
        const int w = std::max(1, level_.widthTiles);
        for (const auto& [index, type, still] : looseItems_) {
            if (type != 2017) continue;
            const float vx = static_cast<float>(index % w * T + T / 2), vy = static_cast<float>(index / w * T);
            drawFrame(sheet, tex, 11, vx, vy + 15.0f, cx, cy);
            drawFrame(sheet, tex, 12, vx, vy + 31.0f, cx, cy);
        }
    }
    for (const Item& it : items_) { const auto lerpHere = lerpScope(items_, it);
        if ((it.state() == Item::State::Emerging) != emergingOnly) continue;
        // v7.8 items (frames 67-84) in levels whose Item.sprite ends sooner: the newer sheet (sheetWithFrame).
        const SpriteSheet* wsh = nullptr;
        SDL_Texture* wtex = nullptr;
        if (const int wf = it.wingFrame(tick_); wf >= 0 && sheetWithFrame("Item", wf, wsh, wtex))
            drawFrame(wsh, wtex, wf, it.x(), it.y(), cx, cy);  // winged Rotten Mushroom: wings behind it (ItemObjectBase vf49)
        const int fi0 = costume::isCostumeItem(it.type()) ? costume::kMysteryItemFrame : it.frame(tick_);
        // While the P timer runs, a spinning coin holds frame 1 and a Big Coin holds its first frame
        // (StaticCoin::vfunction223 @00555dc0, BigCoin::vfunction223 @0055c7c0; confirmed).
        const int fi = pSwitchTicks_ > 0 && it.kind() == Item::Kind::Coin ? 1
                      : pSwitchTicks_ > 0 && it.kind() == Item::Kind::BigCoin
                          ? 0x37 + 4 * (it.type() == 2038 ? 1 : it.type() == 2039 ? 2 : 0)
                          : fi0;
        if (fi >= static_cast<int>(sheet->frames.size())) {
            if (sheetWithFrame("Item", fi, wsh, wtex)) drawFrame(wsh, wtex, fi, it.x(), it.y(), cx, cy);
            continue;
        }
        if (fi < 0) continue;
        const SpriteFrame& f = sheet->frames[fi];
        // Rising out of a block: crop the rows below the block's bottom edge (where the block is drawn now, bump
        // included), in world pixels, so none of it shows under the block at any scale / HD / Fill (ours).
        const float top = it.y() - f.oy;
        const int h = f.h - it.hiddenRows(top, f.h, it.state() == Item::State::Emerging ? bumpOffset(it.blockTx(), it.blockTy()) : 0);
        if (h <= 0) continue;
        SDL_Rect src{f.x, f.y, f.w, h};
        drawTexture(renderer_, tex, &src, worldDst(it.x() - f.ox, top, f.w, h, cx, cy));
    }
    if (emergingOnly) return;
    // Fireballs (Bullet.sprite frames 0–3).
    if (const SpriteSheet* bullets = objectSheet("Bullet"))
        if (SDL_Texture* btex = textures_->get(bullets->image))
            for (const Fireball& fb : fireballs_) { const auto lerpHere = lerpScope(fireballs_, fb);
                const int fi = fb.frame(tick_);
                if (fi >= static_cast<int>(bullets->frames.size())) continue;
                const SpriteFrame& f = bullets->frames[fi];
                SDL_Rect src{f.x, f.y, f.w, f.h};
                drawTexture(renderer_, btex, &src, worldDst(fb.x() - f.w / 2.0f, fb.y() - f.h / 2.0f, f.w, f.h, cx, cy));
            }
    drawFormProjectiles(cx, cy);
    drawBubbles(cx, cy);
    // Brick debris: quarter-brick pieces from the tile sheet's brick (tile 1).
    if (SDL_Texture* tiles = textures_->get(theme_.tileImage))
        for (const Debris& d : debris_) { const auto lerpHere = lerpScope(debris_, d);
            SDL_Rect src{T, 0, 8, 8};
            WorldDst dst = worldDst(d.x, d.y, 8, 8, cx, cy);
            dst.ix -= 4; dst.iy -= 4; dst.fx -= 4; dst.fy -= 4;
            drawTexture(renderer_, tiles, &src, dst);
        }
}

// Fire Mario throws on the run button. At most 2 on screen (classic rule; inferred). Fireballs knock out
// Goombas/Koopas and pop; they vanish off-screen.
void LevelViewer::updateFireballs(bool runPressed) {
    if (throwTicks_ > 0) --throwTicks_;
    // Not on Yoshi: Mario's attack gate FUN_005d5170 is off in state 0x37 with vehicle kind 0x37 (Yoshi), so Run is the
    // tongue (Demo 2.1 [C]).
    if (form_ == powerup::Form::Fire && runPressed && fireballs_.size() < 2 && dyingTicks_ == 0 && !yoshiMounted()) {
        const float dir = static_cast<float>(player_.facing());
        fireballs_.emplace_back(player_.x() + dir * 8.0f, player_.y() - player_.height() * 0.6f, player_.facing());
        stats::bump(stats::Fireballs);
        throwTicks_ = 8;
        playSE("ThrowFireball");  // name confirmed (FireBrothers throw + preload); Mario's call point inferred
    }
    auto collide = [this](int tx, int ty) { return collisionAt(tx, ty); };
    for (Fireball& f : fireballs_) {
        f.tick(collide, stageGravity_);
        if (f.x() < camX_ - T || f.x() > camX_ + screenLayout().worldW + T || f.y() > level_.heightTiles * T) f.pop();
        if (!f.alive()) continue;
        for (Enemy& e : enemies_) {
            if (e.state() == Enemy::State::Gone || e.state() == Enemy::State::KnockedAway || e.state() == Enemy::State::Squashed) continue;
            if (std::fabs(e.x() - f.x()) < e.halfWidth() + 4 && f.y() > e.y() - e.height() - 4 && f.y() < e.y() + 4) {
                if (!e.fireproof()) { e.knockAway(f.x()); score_ += 200; playSE("Kicked"); }  // knocked out: Goomba::vfunction54 "Kicked" (confirmed)
                else playSE("HitBlock");  // FireBall::vfunction62 "HitBlock" (confirmed name; this use inferred)
                spawnEffect(FxKind::FireBoom, f.x(), f.y());  // [I] spawn point; frames / life [C] (Effects.h)
                f.pop();
                break;
            }
        }
        if (!f.alive()) continue;
        // Bob-ombs (Demo 2.1 FireBall 0xfa1, enemy contact FUN_0044f2a0) [C]: canBeHit(2) through the hurt gate FUN_0047ee10;
        // a walking Bob-omb takes it (message 0x4a, type 2: knocked away, vx = fireball vx x 0.2, vy -1.0, state 9, no fuse,
        // no explosion), the fireball makes FireBoom (0x138c) and is destroyed (state 0xaa). A lit one (0x97) takes only type 6:
        // the fireball goes on. Box: the Bob-omb's 16 x 16 [I], the same 4 px margin as the enemies above [I].
        for (Bobomb& b : b3_.bobombs) {
            if (b.state() != Bobomb::State::Walk || b.isCarried()) continue;
            if (std::fabs(b.x() - f.x()) < 8.0f + 4 && f.y() > b.y() - 16.0f - 4 && f.y() < b.y() + 4 && b.hitType2(f.vx())) {
                score_ += 200;  // as the enemies above [I]
                playSE("Kicked");
                spawnEffect(FxKind::FireBoom, f.x(), f.y());
                f.pop();
                break;
            }
        }
        if (!f.alive()) continue;
        // Crates (Demo 2.1 FireBall vf40 -> FUN_0044ea80) [C]: the object it meets is asked vf254(2); an Ice crate says yes and takes
        // attack kind 2 (class 1, 2 damage), any other crate says no and "HitBlock" plays. Either way FireBoom (0x138c) at the
        // fireball (x, y - 4) and the fireball is gone. Its box: 8 x 8 [I].
        for (const StageGizmo& c : b3_.gizmos) {
            if (!c.active || c.type != 6065 || c.left() > f.x() + 4.0f || c.right() < f.x() - 4.0f || c.top() > f.y() + 4.0f ||
                c.bottom() < f.y() - 4.0f) continue;
            if (!attackCrates(f.x() - 4.0f, f.y() - 4.0f, f.x() + 4.0f, f.y() + 4.0f, 2)) playSE("HitBlock");
            spawnEffect(FxKind::FireBoom, f.x(), f.y() - 4.0f);
            f.pop();
            break;
        }
    }
    fireballs_.erase(std::remove_if(fireballs_.begin(), fireballs_.end(), [](const Fireball& f) { return !f.alive(); }), fireballs_.end());
}

void LevelViewer::awardKill(int base) {
    const contact::Award a = combo_.next(base);
    if (a.oneUp) { ++lives_; playSE("1UP"); }
    else score_ += a.score;
}

void LevelViewer::hurtPlayer(bool lethal) {
    if (scenery_) return;  // the title background has no player to hurt (setScenery)
    if (lethal) {  // lava and pits: no power-down step, and a star does not save Mario (inferred)
        starTicks_ = 0;
        dyingTicks_ = 1;
        deathVy_ = -4.0f;
        loseLife();
        return;
    }
    if (invincibleTicks_ > 0) return;
    cc_.damaged = true;  // clear conditions: "without taking damage" (a hit Yoshi / shoe / helmet takes counts too)
    if (yoshiAbsorbHit()) return;  // a mounted Yoshi takes the hit (LevelViewerBatch3.cpp)
    if (wearableAbsorbHit()) return;  // a ridden car / shoe or a worn helmet takes the hit (LevelViewerBatch3.cpp)
    if (hp_.enabled) {  // HP mode (game/player/HealthPoint.h): one heart per hit, the power-up drops only at 1-2 HP
        const int power = powerLevel();
        switch (hp_.hurt(power)) {
            case HealthPoint::Hit::Die: break;
            case HealthPoint::Hit::LoseHP:
                loseHpTicks_ = HealthPoint::kLoseHpTicks;
                loseHpBlink_ = true;
                invincibleTicks_ = HealthPoint::kInvincibleTicks;
                playSE("HPLose");
                return;
            case HealthPoint::Hit::ShrinkToSmall:
            case HealthPoint::Hit::DropToBig:
                player_.setBig(hp_.hp == 2 && power == 2);  // flower form at 2 HP -> Big, else small
                clearForm();
                if (costume_ >= 0) flingCostume();  // ours
                costume_ = -1;
                invincibleTicks_ = HealthPoint::kInvincibleTicks;
                playSE("PowerDown");
                dustPuff(player_.x(), player_.y() - player_.height() * 0.5f, 4);  // FUN_00607a10 PowerDown: 4 Dust [C count, placement I]
                return;
        }
    } else if (costume_ >= 0 && player_.big()) {  // costume -> small, "PowerDownHelmet" (Demo FUN_005e5d30; confirmed)
        flingCostume();  // ours: the costume flies off in an arc (Effects.h FlyingCostume)
        player_.setBig(false);
        costume_ = -1;
        invincibleTicks_ = 120;
        playSE("PowerDownHelmet");
        dustPuff(player_.x(), player_.y() - player_.height() * 0.5f, 4);  // [I]
        return;
    } else if (player_.big()) {  // shrink: GameStateShapeChange to shape 1, then 0xf0 = 240 ticks safe (vfunction38: offset_0x48 = 0xf0) [C]
        beginShapeChange(false, powerup::Form::None);  // fire or big -> small (classic SMB rule; inferred)
        invincibleTicks_ = 240;
        playSE("PowerDown");  // ControllableObject::vfunction269 (confirmed)
        dustPuff(player_.x(), player_.y() - player_.height() * 0.5f, 4);  // FUN_00607a10: 4 Dust [C count, placement I]
        return;
    }
    starTicks_ = 0;
    dyingTicks_ = 1;
    deathVy_ = -4.0f;
    loseLife();
}

// Lives: start with 3 (or stage InitialLifeCount; -1 = infinite). Below 0 it is GAME OVER (reported by reportDeath).
void LevelViewer::loseLife() {
    if (scenery_) return;  // never on the title background
    stats::bump(stats::Deaths);
    // GameStateDie::Enter: stop the BGM, then SE "Die" (the style's own Sound/Die.wav) [C v5.22 @004dd240; v7.8 same]. The old code played
    // BGM "Death", which only the v7.8 shared BGM folder has: any other style or data set died in silence.
    if (!demo_) {
        if (restartBgmMethod_ != 2) Audio::get().stopBGM();  // 2 = Force continue: the stage music keeps playing across the death
        playSE("Die");
    }
    if (!infiniteLives_) --lives_;
}

// Order follows the original states: time ran out -> GameStateTimeUp (which then goes to StageIntro
// or GameOver); no lives left -> GameStateGameOver; otherwise GameStateDie -> StageIntro.
void LevelViewer::reportDeath() {
    if (scenery_) return;  // no death, time-up or game over on the title background
    event_ = timeLeft_ <= 0 ? Event::TimeUp : lives_ < 0 ? Event::GameOver : Event::Died;
    deathReported_ = true;
}

void LevelViewer::continueAfterDeath() {
    deathReported_ = false;
    event_ = Event::None;
    if (restartBgmMethod_ == 1) Audio::get().stopBGM();  // 1 (Force restart)
    resetDoors();  // keys are items in the stage: a lost life starts with none and every door closed
    if (entranceFrom_ >= 0) { leaveEntranceStage(); return; }  // a life lost in the walk-in: the real stage, plain start (ours)
    if (stage_ != 0) switchStage(0);  // a life lost in a sub-stage starts again from the main stage (inferred)
    respawn();
}

void LevelViewer::newGame() {
    poolPick_ = -1;
    bonusAbility_ = 0;  // a Shop card lasts one play
    lives_ = 3;
    coins_ = 0;
    score_ = 0;
    resetDoors();
}

void LevelViewer::openNextStage(size_t index) {
    keepPower_ = true;
    const bool big = player_.big();
    const powerup::Form form = form_;
    openLevel(index);
    player_.setBig(big);
    setForm(form);
}

void LevelViewer::giveUpLife() {
    if (dyingTicks_ > 0 || deathReported_ || !playing_) return;
    invincibleTicks_ = 0;
    player_.setBig(false);
    clearForm();
    hurtPlayer(true);  // lethal: in an HP (hearts) style a plain hit only took one heart and Mario played on
}

std::string LevelViewer::levelLabel(size_t index) const {
    if (index >= levelFiles_.size()) return {};
    const fs::path p(levelFiles_[index]);
    const std::string folder = p.parent_path().filename().string();
    return (folder.empty() || folder == "Map" ? std::string() : folder + "/") + p.stem().string();
}

void LevelViewer::buildStructures() {
    pipes_.clear();
    pipeTiles_.clear();
    pipeRoots_.clear();
    backTiles_.clear();
    warps_.clear();
    pipeExits_.clear();
    checkpoints_.clear();
    flagX_ = goalX_ = -1;
    goalDecor_.clear();
    flagCanJumpOver_ = true;
    structureSolid_.assign(static_cast<size_t>(level_.widthTiles) * level_.heightTiles, 0);
    auto solidify = [&](int tx, int ty) {
        if (tx >= 0 && ty >= 0 && tx < level_.widthTiles && ty < level_.heightTiles) structureSolid_[static_cast<size_t>(ty) * level_.widthTiles + tx] = 1;
    };
    // run down from y until solid ground or another pipe (stops upper pipes from shooting through lower pipes, e.g. 1-1 Goomba Plains X=161)
    auto runDown = [&](int x, int y) {
        int yy = y + 1;
        auto blocked = [&](int tx, int ty) {
            if (tileCollision(level_.tileAt(tx, ty)) == TileCollision::Solid) return true;
            if (tx >= 0 && ty >= 0 && tx < level_.widthTiles && ty < level_.heightTiles &&
                structureSolid_[static_cast<size_t>(ty) * level_.widthTiles + tx]) return true;
            return false;
        };
        while (yy < level_.heightTiles && !blocked(x, yy) && !blocked(x + 1, yy)) ++yy;
        return std::max(1, yy - y);
    };

    if (auto ev = level_.raw.find("EventObject"); ev != level_.raw.end() && ev->is_array())
        for (const auto& o : *ev) {
            if (!o.is_object()) continue;
            const int type = o.value("Type", 0);
            if (type == 6001) {
                flagX_ = o.value("X", 0.0f);
                flagBaseY_ = o.value("Y", 0.0f);
                flagCanJumpOver_ = o.value("PlayerCanJumpOver", true);
            }  // FlagPole (pixels, base)
            if (type == 6002) { goalX_ = o.value("X", 0.0f); goalY_ = o.value("Y", 0.0f); goalBigCastle_ = o.value("IsBigCastle", false); goalDecor_.push_back({goalX_, goalY_, goalBigCastle_}); }  // GoalPoint
        }

    auto it = level_.raw.find("MapObject");
    if (it == level_.raw.end() || !it->is_array()) return;
    std::vector<int> bodyColumns;
    struct BuiltPipe { int x, y, dir; };
    std::vector<BuiltPipe> builtPipes;
    std::vector<std::pair<int, std::pair<int, int>>> rawPipeExits;
    struct RunEnd { int ex, y, color; bool runsRight; int obj; };  // the column just past a horizontal pipe's last body piece
    std::vector<RunEnd> runEnds;
    for (const auto& o : *it)
        if (o.is_object() && o.value("Type", 0) == 1010 && o.value("IsVertical", true)) bodyColumns.push_back(o.value("X", 0));
    // The cells every vertical pipe body covers (1001 upright / upside-down with its Length or run, 1010 vertical). Demo 2.1 [C]
    // writes every pipe object's first pass (vertical pieces) into the stage before any horizontal body run (pass 3 of
    // FUN_00512c10 / FUN_005134c0 / FUN_00518430), so a horizontal run stops at a vertical pipe whatever the file order.
    // This pre-pass is also the ONE place a vertical pipe's extent is measured: it runs in file order like Demo 2.1's first pass,
    // each run seeing the tiles and the vertical pieces of the objects before it (marked in structureSolid_ as it goes; cleared
    // again below), never a horizontal run. The real pass draws exactly these rows (vertRows), so the two always agree whatever
    // the object order (review: before, the pre-pass ran with structureSolid_ empty while the real pass saw earlier objects).
    std::set<std::pair<int, int>> vertPipeCells;
    std::map<int, std::pair<int, int>> vertRows;  // object index -> (top row, rows)
    {
        const auto cellFree = [&](int tx, int ty) {  // the upside-down pipe's climb test (the dir 4 branch below)
            return tx >= 0 && ty >= 0 && tx < level_.widthTiles && ty < level_.heightTiles &&
                   tileCollision(level_.tileAt(tx, ty)) != TileCollision::Solid;
        };
        // Where the horizontal pipes lie (their top row; tiles-only stop, Length or 16 cells): a vertical pipe with no Length
        // that runs down onto one ends with that pipe's two rows (an L / T joint: the crossing forms there, nothing hangs below),
        // whatever the file order. A designer's Length does that in Demo 2.1 (pass 2 writes Length rows [C]); our run to the
        // ground is ours. Before, the joint depended on the order: listed after the horizontal pipe the vertical stopped above it
        // (no crossing), listed before it ran on to the ground under it.
        std::set<std::pair<int, int>> horizTop;
        for (const auto& o : *it) {
            if (!o.is_object()) continue;
            const int type = o.value("Type", 0), x = o.value("X", 0), y = o.value("Y", 0), len = o.value("Length", 0);
            int dir = o.value("Direction", 0);
            if (type == 1001 && dir == 0) dir = o.value("UpToDown", true) ? 1 : 4;
            int step = 0, count = 0;
            if (type == 1001 && dir == 2) { step = 1; count = len > 0 ? len : 16; }
            else if (type == 1001 && (dir == 5 || dir == 3)) { step = -1; count = len > 0 ? len : 16; }
            else if (type == 1009) { step = 1; count = len > 0 ? len : 16; }
            else if (type == 1010 && !o.value("IsVertical", true)) { step = 1; count = std::max(1, len); }
            if (step == 0) continue;
            horizTop.insert({x, y});
            for (int k = 1; k < count; ++k) {
                const int cx = x + step * k;
                if (!cellFree(cx, y) || !(y + 1 >= level_.heightTiles || cellFree(cx, y + 1))) break;
                horizTop.insert({cx, y});
            }
        }
        const auto endAtJoint = [&](int x, int top, int rows) {
            for (int ty = top + 1; ty < top + rows; ++ty)
                if (horizTop.count({x, ty}) || horizTop.count({x + 1, ty})) return std::min(rows, ty + 2 - top);
            return rows;
        };
        int idx = -1;
        for (const auto& o : *it) {
            ++idx;
            if (!o.is_object()) continue;
            const int type = o.value("Type", 0), x = o.value("X", 0), y = o.value("Y", 0), len = o.value("Length", 0);
            // The other things the real pass writes into structureSolid_ before a later pipe runs down (same marks, same
            // order): message blocks, Bill Blaster stacks / walls / water, platforms. Only horizontal pipe runs are left out.
            if (type == 1022) { solidify(x, y); continue; }
            if (type == 1018 || type == 1020 || type == 1026 || type == 1023 || type == 1024 || type == 1025 || type == 1014) {
                for (const MapCell& mc : batch2Cells(o)) if (mc.solid) solidify(mc.tx, mc.ty);
                continue;
            }
            if (isPlatformObject("MapObject", type)) {
                for (const PlatformCell& c : platformCellsOf(o)) {
                    if (c.tx < 0 || c.ty < 0 || c.tx >= level_.widthTiles || c.ty >= level_.heightTiles) continue;
                    uint8_t& s = structureSolid_[static_cast<size_t>(c.ty) * level_.widthTiles + c.tx];
                    if (c.coll == PlatformCell::Coll::Solid) s = 1;
                    else if (c.coll == PlatformCell::Coll::Semi && s == 0) s = 2;
                }
                continue;
            }
            int top = 0, rows = 0;
            if (type == 1001) {
                int dir = o.value("Direction", 0);
                if (dir == 0) dir = o.value("UpToDown", true) ? 1 : 4;
                if (dir == 1) { top = y; rows = len > 0 ? len : endAtJoint(x, y, runDown(x, y)); }
                else if (dir == 4) {  // head at y, body up: Length rows, or (Length 0) up to the first solid tile, 16 at most
                    rows = 1;
                    const int maxLen = len > 0 ? len : 16;
                    while (rows < maxLen && y - rows >= 0 && (len > 0 || (cellFree(x, y - rows) && cellFree(x + 1, y - rows)))) ++rows;
                    top = y - rows + 1;
                }
            } else if (type == 1010 && o.value("IsVertical", true)) {
                top = y; rows = endAtJoint(x, y, runDown(x, y - 1));
            }
            if (rows <= 0) continue;
            vertRows[idx] = {top, rows};
            for (int dy = 0; dy < rows; ++dy) {
                vertPipeCells.insert({x, top + dy}); vertPipeCells.insert({x + 1, top + dy});
                solidify(x, top + dy); solidify(x + 1, top + dy);  // later vertical runs stop on it (runDown)
            }
        }
        std::fill(structureSolid_.begin(), structureSolid_.end(), 0);  // the real pass marks everything again
    }
    const auto vertPipeAt = [&](int tx, int ty) { return vertPipeCells.count({tx, ty}) != 0; };

    int objIndex = -1;
    for (const auto& o : *it) {
        ++objIndex;
        if (!o.is_object()) continue;
        const int type = o.value("Type", 0);
        const int x = o.value("X", 0), y = o.value("Y", 0);
        const int color = o.value("Color", 0);
        const bool frontPipe = type == 1001;  // MapObjectPipe pieces draw at priority 45; PipeBody / PipeHorz at 15 (docs/layer_order.md)
        const bool isPipe = type == 1001 || type == 1009 || type == 1010;
        // The pipe's Layer box (ours): 2 / 3 over the ground, 1 behind it even when buried, 0 the default (behind the ground
        // unless the pipe is buried whole, below). "IsFront" (the first version of the box) still reads as 2.
        const int pipeLayer = isPipe ? (o.value("Layer", 0) != 0 ? o.value("Layer", 0) : o.value("IsFront", false) ? 2 : 0) : 0;
        const bool overGround = isPipe && pipeLayer >= 2;
        auto add = [&](int tx, int ty, int tileId) {
            pipeTiles_.push_back({tx, ty, tileId, color, 14, frontPipe, false, 0, overGround, isPipe && pipeLayer == 0 ? objIndex : -1});
            solidify(tx, ty);
        };

        if (type == 1006) { rawPipeExits.push_back({o.value("ExitIndex", 0), {x, y}}); continue; }  // MapObjectPipeExit marker
        if (type == 1008) { checkpoints_.push_back({x, y}); continue; }                 // MapObjectCheckPoint
        if (type == 1022) { add(x, y, 20); continue; }                                  // MapObjectMessageBlock (tile 0x14)

        if (type == 1001) {  // MapObjectPipe
            Pipe p;
            p.x = x; p.y = y;
            p.length = o.value("Length", 0);
            p.direction = o.value("Direction", 0);
            p.color = color;
            // A pipe that is a stage's way in (sub-stages: "UseAsExitIndex" n, e.g. Skewer Sanctum's Sub1 pipe) works
            // like a PipeExit marker on the tile above its head (inferred: the head is at (X, Y)).
            // Resolved below after dir (1=upright, 2=left, 4=upside-down, 5=right).
            int dir = p.direction;
            if (dir == 0) dir = o.value("UpToDown", true) ? 1 : 4;  // FUN_005edf30: UpToDown false -> upside-down (4), else upright (1)
            builtPipes.push_back({x, y, dir});
            if (const int ex = o.value("UseAsExitIndex", -1); ex >= 0 && !pipeExits_.count(ex)) pipeExits_[ex] = {x, y, dir};
            pipeExits_[pipeAtKey(x, y)] = {x, y, dir};  // the way back from a sub-stage lands on the pipe that was entered
            // A horizontal run's lower row past the stage bottom counts as free (review: a pipe on the last row lost its whole body).
            const auto notSolid = [&](int tx, int ty) {
                if (tx < 0 || ty < 0 || tx >= level_.widthTiles) return false;
                return ty >= level_.heightTiles || tileCollision(level_.tileAt(tx, ty)) != TileCollision::Solid;
            };
            if (dir == 4) {  // Upside-down vertical pipe (FUN_005f0090: head 46/47 at y, body 30/31 going up)
                add(x, y, 46); add(x + 1, y, 47);
                const int rows = vertRows.count(objIndex) ? vertRows[objIndex].second : 1;  // measured in the pre-pass
                for (int dy = 1; dy < rows; ++dy) { add(x, y - dy, 30); add(x + 1, y - dy, 31); }
                if (o.contains("StageName") || o.contains("PipeType") || o.contains("UseAsExitIndex"))
                    warps_.push_back({Warp::Up, x, y, o.value("StageName", std::string()), o.value("ExitIndex", 0), o.value("PipeType", 0), o.contains("UseAsExitIndex")});
                continue;
            }
            if (dir == 2) {  // Horizontal pipe facing left, body going right (FUN_005f02e0: mouth 11/27, body 12/28)
                add(x, y, 11); add(x, y + 1, 27);
                const int maxLen = p.length > 0 ? p.length : 16;
                int dx = 1;
                // Demo 2.1 FUN_00512c10 [C]: the run goes from x+1 to x+Length and breaks at the first cell where either row is
                // taken (a vertical pipe's body, solid ground); Length is only the cap. Before (ours) a set Length skipped the stop
                // test, so a run overran a vertical pipe and the crossing never formed (Forest of the Wild (81,11)).
                for (; dx < maxLen && x + dx < level_.widthTiles; ++dx) {
                    if ((p.length <= 0 && std::find(bodyColumns.begin(), bodyColumns.end(), x + dx) != bodyColumns.end()) ||
                        vertPipeAt(x + dx, y) || vertPipeAt(x + dx, y + 1) || !notSolid(x + dx, y) || !notSolid(x + dx, y + 1)) break;
                    add(x + dx, y, 12); add(x + dx, y + 1, 28);
                }
                runEnds.push_back({x + dx, y, color, true, objIndex});  // body ends on a vertical pipe: crossing (pipeart::crossingFor)
                if (o.contains("StageName") || o.contains("PipeType") || o.contains("UseAsExitIndex"))
                    warps_.push_back({Warp::Right, x, y, o.value("StageName", std::string()), o.value("ExitIndex", 0), o.value("PipeType", 0), o.contains("UseAsExitIndex")});
                continue;
            }
            if (dir == 5 || dir == 3) {  // Horizontal pipe facing right, body going left (FUN_005f05d0: mouth 13/29, body 12/28)
                add(x, y, 13); add(x, y + 1, 29);
                const int maxLen = p.length > 0 ? p.length : 16;
                int dx = 1;
                for (; dx < maxLen && x - dx >= 0; ++dx) {
                    // FUN_005134c0 [C]: same stop test as the rightward run, Length only caps it.
                    if (vertPipeAt(x - dx, y) || vertPipeAt(x - dx, y + 1) || !notSolid(x - dx, y) || !notSolid(x - dx, y + 1)) break;
                    add(x - dx, y, 12); add(x - dx, y + 1, 28);
                }
                runEnds.push_back({x - dx, y, color, false, objIndex});  // FUN_005134c0: body runs left, ends on the vertical body's right column
                if (o.contains("StageName") || o.contains("PipeType") || o.contains("UseAsExitIndex"))
                    warps_.push_back({Warp::Left, x, y, o.value("StageName", std::string()), o.value("ExitIndex", 0), o.value("PipeType", 0), o.contains("UseAsExitIndex")});
                continue;
            }
            if (false) {  // outlined for now; a StageName still warps (Down / Right entry, inferred)
                if (p.length <= 0) p.length = 2;
                pipes_.push_back(p);
                if (const std::string to = o.value("StageName", std::string()); !to.empty() && (p.direction == 1 || p.direction == 2))
                    warps_.push_back({p.direction == 1 ? Warp::Down : Warp::Right, x, y, to, o.value("ExitIndex", 0), o.value("PipeType", 0)});
                continue;
            }
            if (p.length <= 0) p.length = vertRows.count(objIndex) ? vertRows[objIndex].second : runDown(x, y);  // the pre-pass run
            for (int dy = 0; dy < p.length; ++dy) { add(x, y + dy, dy == 0 ? 14 : 30); add(x + 1, y + dy, dy == 0 ? 15 : 31); }
            if (o.contains("StageName") || o.contains("PipeType") || o.contains("UseAsExitIndex"))
                warps_.push_back({Warp::Down, x, y, o.value("StageName", std::string()), o.value("ExitIndex", 0), o.value("PipeType", 0), o.contains("UseAsExitIndex")});
        } else if (type == 1010 && !o.value("IsVertical", true)) {
            // MapObjectPipeBody with IsVertical false: a horizontal body (Demo 2.1 FUN_00518430 pass 3 [C]): cells x .. x+Length-1,
            // pieces 12 / 28 on every cell whose two rows are free, the run ends at the first taken cell after it began; then the
            // column past each end becomes a crossing when it is a vertical pipe's body (right end 30 -> 0x8f / 0x9f, left end
            // 31 -> 0x8e / 0x9e). Before (ours) IsVertical was never read and these drew as a flat-topped vertical body
            // (Sunny Waterfalls, Anthony's shot 28; Forest of the Wild (176,13)). Length missing: one cell [I].
            const int len = std::max(1, o.value("Length", 0));
            const auto taken = [&](int tx) {
                return tx < 0 || tx >= level_.widthTiles || vertPipeAt(tx, y) || vertPipeAt(tx, y + 1) ||
                       tileCollision(level_.tileAt(tx, y)) == TileCollision::Solid || tileCollision(level_.tileAt(tx, y + 1)) == TileCollision::Solid;
            };
            int first = -1, cx = x;
            for (; cx < x + len; ++cx) {
                if (taken(cx)) { if (first >= 0) break; continue; }
                if (first < 0) first = cx;
                add(cx, y, 12); add(cx, y + 1, 28);
            }
            if (first >= 0) {
                runEnds.push_back({cx, y, color, true, objIndex});
                runEnds.push_back({first - 1, y, color, false, objIndex});
            }
        } else if (type == 1010) {  // MapObjectPipeBody: vertical body, no head
            // Demo 2.1 FUN_00518430 pass 2 [C] stops after Length rows; ours still runs down to the ground (levels made in our
            // editor store Length 2 and show a full body), so the pre-pass above uses the same run.
            const int len = vertRows.count(objIndex) ? vertRows[objIndex].second : runDown(x, y - 1);  // the pre-pass run
            for (int dy = 0; dy < len; ++dy) { add(x, y + dy, 30); add(x + 1, y + dy, 31); }
        } else if (type == 1009) {  // MapObjectPipeHorz: mouth facing left at (x, y..y+1), runs right
            const int pdir = o.value("UpToDown", true) ? 2 : 5;
            builtPipes.push_back({x, y, pdir});
            if (const int ex = o.value("UseAsExitIndex", -1); ex >= 0 && !pipeExits_.count(ex)) pipeExits_[ex] = {x, y, pdir};
            pipeExits_[pipeAtKey(x, y)] = {x, y, pdir};
            int len = o.value("Length", 0);
            if (len <= 0) {
                len = 1;
                while (x + len < level_.widthTiles && std::find(bodyColumns.begin(), bodyColumns.end(), x + len) == bodyColumns.end() &&
                       tileCollision(level_.tileAt(x + len, y)) != TileCollision::Solid) ++len;
            }
            // Polish (2026-11-29): UpToDown false = facing right, so the mouth (13 / 29) is the right end, not the left (ours).
            const bool mouthRight = pdir == 5;
            for (int dx = 0; dx < len; ++dx) {
                const bool mouth = dx == (mouthRight ? len - 1 : 0);
                add(x + dx, y, mouth ? (mouthRight ? 13 : 11) : 12); add(x + dx, y + 1, mouth ? (mouthRight ? 29 : 27) : 28);
            }
            if (!mouthRight) runEnds.push_back({x + len, y, color, true, objIndex});  // PipeHorz FUN_00516ec0 checks the rightward run only
            warps_.push_back({Warp::Right, x, y, o.value("StageName", std::string()), o.value("ExitIndex", 0), o.value("PipeType", 0), o.contains("UseAsExitIndex")});
        } else if (type == 1018 || type == 1020 || type == 1026 || type == 1023 || type == 1024 || type == 1025 || type == 1014) {  // Bill Blaster stack, Wall, Water: tile cells (LevelViewerBatch2.cpp)
            for (const MapCell& mc : batch2Cells(o)) {
                // Water is background scenery: behind the tile layer, so ground tiles win. Blaster / Wall stay in front.
                if (type == 1023 || type == 1024 || type == 1025 || type == 1014 || type == 1020 || type == 1026) backTiles_.push_back({mc.tx, mc.ty, mc.tile, 0});
                else pipeTiles_.push_back({mc.tx, mc.ty, mc.tile, 0});
                if (mc.solid) solidify(mc.tx, mc.ty);
            }
        } else if (isPlatformObject("MapObject", type)) {  // Semi Solid, River Bridge, Solid (LevelViewerPlatforms.cpp)
            addPlatformCells(o);
        }
    }
    // Pipe crossings (Demo 2.1 [C]: FUN_00512c10 / FUN_005134c0 / FUN_00516ec0, see game/render/PipeArt.h): a horizontal pipe whose
    // body run ends against a vertical pipe's body turns the two cells it touches into half of the crossing picture. The original
    // writes every object's first pass before these body runs, so the order of the pipes in the file does not matter (done here
    // after all of them). A vertical body of another colour does not match (the original compares the run's own colour's piece).
    if (!runEnds.empty()) {
        std::unordered_map<size_t, size_t> lastAt;  // cell -> its newest piece in pipeTiles_
        const auto cellOf = [&](int tx, int ty) { return static_cast<size_t>(ty) * level_.widthTiles + tx; };
        const auto inside = [&](int tx, int ty) { return tx >= 0 && ty >= 0 && tx < level_.widthTiles && ty < level_.heightTiles; };
        for (size_t i = 0; i < pipeTiles_.size(); ++i)
            if (inside(pipeTiles_[i].tx, pipeTiles_[i].ty)) lastAt[cellOf(pipeTiles_[i].tx, pipeTiles_[i].ty)] = i;
        const auto tileOf = [&](int tx, int ty, int color) {  // -1 = nothing of this colour's body there
            if (!inside(tx, ty)) return -1;
            if (auto f = lastAt.find(cellOf(tx, ty)); f != lastAt.end()) return pipeTiles_[f->second].color == color ? pipeTiles_[f->second].tileId : -1;
            return color == 0 ? static_cast<int>(level_.tileAt(tx, ty)) : -1;  // a pipe body painted in the tile layer (green only)
        };
        for (const RunEnd& re : runEnds) {
            int top = 0, bottom = 0;
            if (!pipeart::crossingFor(re.runsRight, tileOf(re.ex, re.y, re.color), tileOf(re.ex, re.y + 1, re.color), top, bottom)) continue;
            for (int k = 0; k < 2; ++k) {
                const int tile = k == 0 ? top : bottom, ty = re.y + k;
                if (auto f = lastAt.find(cellOf(re.ex, ty)); f != lastAt.end()) pipeTiles_[f->second].tileId = tile;
                else pipeTiles_.push_back({re.ex, ty, tile, re.color, 14, false, false, 0, false, -1});
            }
        }
    }
    // Overlapping platforms: the lower one in front (Mario Maker). drawBackStructures draws by priority (body 14, top 15,
    // SemiSolid::draw @005f6b50), then in this order; placement order decided it before, so a higher platform placed
    // later drew its body (side edges) over the lower one's body.
    std::stable_sort(backTiles_.begin(), backTiles_.end(), [](const PipeTile& a, const PipeTile& b) { return a.order < b.order; });
    // A pipe buried whole in terrain (every piece on a ground / slope tile or a platform cell: nothing of it would show)
    // was put there to be seen: levels made for the original, which draws pipes over the ground (Abacta's Collection,
    // CandyArcade 2-2...). It stays in front of the ground, as if its "In front" box were ticked.
    {
        std::set<size_t> platformCells;
        for (const PipeTile& bt : backTiles_)
            if ((bt.priority == 14 || bt.priority == 15) && bt.tx >= 0 && bt.ty >= 0 && bt.tx < level_.widthTiles && bt.ty < level_.heightTiles)
                platformCells.insert(static_cast<size_t>(bt.ty) * level_.widthTiles + bt.tx);
        std::map<int, bool> buried;  // pipe object -> every piece on terrain so far
        for (const PipeTile& pt : pipeTiles_) {
            if (pt.obj < 0) continue;
            // A piece past the stage edge (a Length 17 pipe from row 9 of a 16-row stage) shows nowhere, so it neither buries nor
            // un-buries the pipe. Before, it counted as "not on terrain": SMBXA 5-2 Raft Ride's pipe inside a Semi Solid body
            // (IsBodyPartOnly, the forest fill) stayed behind it and was invisible (Anthony, "pipes invisible and broken").
            if (pt.tx < 0 || pt.ty < 0 || pt.tx >= level_.widthTiles || pt.ty >= level_.heightTiles) continue;
            const uint16_t id = level_.tileAt(pt.tx, pt.ty);
            const bool terrain = GroundAutoTile::isGround(id) || isSlopeTile(id) ||
                                 platformCells.count(static_cast<size_t>(pt.ty) * level_.widthTiles + pt.tx) != 0;
            auto [b, fresh] = buried.emplace(pt.obj, terrain);
            if (!fresh) b->second = b->second && terrain;
        }
        for (PipeTile& pt : pipeTiles_)
            if (pt.obj >= 0 && buried[pt.obj]) pt.overGround = true;
    }
    // Ground under a pipe drawn in front of it is covered: it does not count as a neighbour when the ground picks its
    // pieces, so the wall a pipe runs into shows its side edge where the pipe meets it (Anthony, NSMBWii 1-1 Goomba Plains:
    // the pipe at X 43 sits on the wall's edge column, which left the visible wall without a side). Ours.
    {
        std::vector<uint8_t> covered(level_.tiles.size(), 0);
        bool any = false;
        for (const PipeTile& pt : pipeTiles_)
            if (pt.overGround && pt.tx >= 0 && pt.ty >= 0 && pt.tx < level_.widthTiles && pt.ty < level_.heightTiles) {
                covered[static_cast<size_t>(pt.ty) * level_.widthTiles + pt.tx] = 1;
                any = true;
            }
        if (any || !pipeCoveredGround_.empty()) {
            pipeCoveredGround_ = any ? std::move(covered) : std::vector<uint8_t>{};
            display_ = GroundAutoTile::shape(level_, level_.raw.value("RandomSeed", 0), pipeCoveredGround_.empty() ? nullptr : &pipeCoveredGround_);
        }
    }
    // Pipe roots (drawPipeRoots): a body piece 30 / 31 over a ground cell that holds no pipe piece, one copy in that cell.
    // Worked out once here, with the pieces final (crossings applied), not per frame.
    {
        std::unordered_set<long long> pipeCells;
        const auto key = [](int tx, int ty) { return (static_cast<long long>(ty) << 32) ^ static_cast<unsigned>(tx); };
        for (const PipeTile& pt : pipeTiles_) pipeCells.insert(key(pt.tx, pt.ty));
        for (const PipeTile& pt : pipeTiles_) {
            if (pt.tileId != 30 && pt.tileId != 31) continue;
            const int ty = pt.ty + 1;
            if (pt.tx < 0 || pt.tx >= level_.widthTiles || ty < 0 || ty >= level_.heightTiles || pipeCells.count(key(pt.tx, ty))) continue;
            if (!GroundAutoTile::isGround(level_.tileAt(pt.tx, ty))) continue;
            PipeTile root = pt;
            root.ty = ty;
            pipeRoots_.push_back(root);
        }
    }
    for (const auto& [exIdx, pos] : rawPipeExits) {
        const int exX = pos.first, exY = pos.second;
        PipeExit resolved{exX, exY + 1, 1};
        for (const BuiltPipe& bp : builtPipes) {
            const int pw = (bp.dir == 1 || bp.dir == 4) ? 1 : 0;
            const int ph = (bp.dir == 2 || bp.dir == 5 || bp.dir == 3) ? 1 : 0;
            if (bp.x <= exX + 1 && bp.x + pw >= exX && bp.y <= exY + 1 && bp.y + ph >= exY) {
                resolved = {bp.x, bp.y, bp.dir};
                break;
            }
        }
        pipeExits_[exIdx] = resolved;
    }
    if (false) {
        if (false) {
    return;
        }
    }
}

// Green pipes come from the theme's tile sheet (vertical head 14/15, body 30/31; horizontal mouth 11/27, body 12/28).
// Coloured ones (Color 1–3) come from Pipe.png, where each colour is a 5-tile-wide block: vertical pipe in columns 3–4
// (head row 0, body row 1, upside-down head row 2), horizontal pipe in columns 0–2 (rows 0–1), the crossing in columns 0–1
// (rows 2–3). Color 1 / 2 / 3 = orange / blue / red [C] (Demo 2.1's Pipe.png, confirmed).
// Water, one-way platforms and bridges: drawn after the backdrop and before the tiles, so the level's ground always
// covers them (Anthony's Athletic tree/platform was sitting in front of the ground when this was in pipeTiles_).
void LevelViewer::drawBackStructures(int cx, int cy, DrawPass pass) {
    SDL_Texture* tiles = textures_->get(theme_.tileImage);
    if (!tiles) return;
    for (int priority : {14, 15}) for (const PipeTile& pt : backTiles_) {
        if (pt.priority != priority || passFor(pt.layer, DrawPass::Back) != pass) continue;
        if (pt.tileId == 82 || pt.tileId == 83 || pt.tileId == 85 || pt.tileId == 98 || pt.tileId == 99 || pt.tileId == 101) continue;
        int art = pt.tileId;
        // A Solid 1027 piece is picked by solidArtTile when the structures are built, which happens before the level's tile
        // sheet is known (buildStructures runs ahead of the style lookup), so a sub type the sheet lacks stayed blank: Anthony,
        // NSMBU AirShip "Brothers Super", an invisible Solid SubType 1 (NSMBU has only the 242..250 set). Picked again here,
        // with the sheet this frame draws from; order = the object's top row.
        if (art >= 0 && ((art >= 242 && art <= 250) || art == 8 || art == 9 || art == 10 || art == 24 || art == 25 || art == 26 ||
                         art == 40 || art == 41 || art == 42) && !textures_->tileHasArt(theme_.tileImage, art)) {
            bool darker = false;
            art = solidArtTile(art, pt.ty == pt.order, darker);
        }
        if (art < 0) {  // Solid 1027 with no art at all in the sheet: a stand-in square (never invisible)
            SDL_Rect r{pt.tx * T - cx, pt.ty * T - cy, T, T};
            SDL_SetRenderDrawColor(renderer_, 96, 84, 70, 255);
            SDL_RenderFillRect(renderer_, &r);
            SDL_SetRenderDrawColor(renderer_, 140, 124, 104, 255);
            SDL_RenderDrawRect(renderer_, &r);
            continue;
        }
        const size_t cell = static_cast<size_t>(pt.ty) * level_.widthTiles + pt.tx;
        if (cell < structureSolid_.size() && structureSolid_[cell] == 2 && (art = semiArtTile(pt.tileId)) < 0) continue;
        SDL_Rect src{(art % 16) * T, (art / 16) * T, T, T};
        SDL_Rect dst{pt.tx * T - cx, pt.ty * T - cy, T, T};
        if (dst.x + T < 0 || dst.x > screenLayout().worldW || dst.y + T < 0 || dst.y > screenLayout().worldH) continue;
        drawTexture(renderer_, tiles, &src, &dst);
    }
}

// Demo BgLiquidBase::draw @0060c820: water top frames 1..4 / body 17..20,
// poison 33..36 / 49..52, lava 65..68 / 81..84, advancing every 20 ticks.
// MapObjectWaterBase::draw @00638090 submits one top row and body below it.
bool LevelViewer::drawLiquidTile(int id, int x, int y, int worldTileX, bool stageLayer) {
    int base = id == 82 || id == 98 ? 32 : id == 83 || id == 99 ? 64 : 0;
    const bool body = id == 98 || id == 99 || id == 101;
    SDL_Texture* image = liquidImage_;  // set by drawLiquids, the only caller
    if (image) {
        int width = 0, height = 0; textureSize(image, &width, &height);
        // Phase (tick % 80) / 20; a style with ClassicWaterAnimationStyle (ThemeSetting +0x188, Demo 2.1's SMB: true) moves
        // every column together, else each column is one phase on (BgLiquidBase::draw @0060c820 [C]; the tile layers are
        // assumed to follow the same flag [I]: draw check, every 2.1 surface at tick 1 is phase 0 in SMB levels).
        const int phase = static_cast<int>((tick_ / 20 + (liquidClassic_ ? 0 : worldTileX)) % 4 + 4) % 4;
        // Body: the stage layer animates it (0x11 / 0x31 / 0x51 + phase, @0060c820); a body tile of the tile layers is the
        // still frame 0x10 / 0x30 / 0x50 (FUN_00585fb0 [C]).
        const int frame = base + (body ? (stageLayer ? 17 + phase : 16) : 1 + phase);
        const int cols = std::max(1, width / T);
        if (frame >= cols * (height / T)) return false;
        SDL_Rect src{frame % cols * T, frame / cols * T, T, T}, dst{x,y,T,T};
        drawTexture(renderer_, image, &src, &dst);
        return true;
    }
    // Original packages without Liquid.png keep their native tile-sheet graphics.
    return drawTile(static_cast<uint16_t>(id), x, y);
}

// Two passes (Demo 2.1 [C], docs/layer_order.md): the cells of Water / Poison / Lava map objects (1023-1025) under a main
// tile draw behind the tiles (front = false); their cells on empty ground go with the main-layer liquid (front = true). Liquid tiles in the main tile layer (0x52, 0x53, 0x55, 0x62, 0x63, 0x65:
// Stage tile draw FUN_00585fb0, 73) and the stage-wide liquid layer (BgLiquidBase @0060c820, 74) draw in front of Mario
// (67), the enemies and the pipes (71) (front = true); their body art is see-through (alpha 64), a tint over what swims in it.
void LevelViewer::drawLiquids(int cx, int cy, bool front) {
    // A cell map removes overlapping pool submissions and prevents inner surface seams.
    std::map<std::pair<int,int>, int> cells;
    std::set<std::pair<int,int>> fromTiles;  // cells that come from the main tile layer (front pass)
    {  // once per call, not per tile (drawLiquidTile reads these)
        const auto found = textures_->findThemed("Liquid", theme_.suffixes("Liquid"), "Liquid");
        liquidImage_ = found.image.empty() ? nullptr : textures_->get(found.image);
        const nlohmann::json& ts = themeSettings_.raw();
        const auto cw = ts.is_object() ? ts.find("ClassicWaterAnimationStyle") : ts.end();
        liquidClassic_ = cw != ts.end() && (cw->is_boolean() ? cw->get<bool>() : cw->is_number() && cw->get<double>() != 0);
    }
    auto liquid = [](int id) { return id == 82 || id == 83 || id == 85 || id == 98 || id == 99 || id == 101; };
    const int vx0 = cx / T - 1, vy0 = cy / T - 1;
    const int vx1 = (cx + screenLayout().worldW) / T + 2, vy1 = (cy + screenLayout().worldH) / T + 2;
    for (const auto& t : backTiles_)
        if (t.tx >= vx0 && t.tx < vx1 && t.ty >= vy0 && t.ty < vy1 && liquid(t.tileId)) cells[{t.tx,t.ty}] = t.tileId;
    for (int y = std::max(0,cy / T - 1); y < std::min(level_.heightTiles,(cy + screenLayout().worldH) / T + 2); ++y)
        for (int x = std::max(0,cx / T - 1); x < std::min(level_.widthTiles,(cx + screenLayout().worldW) / T + 2); ++x) {
            const int id = level_.tileAt(x,y); if (liquid(id)) { cells[{x,y}] = id; fromTiles.insert({x,y}); }
        }
    // 2.1 draws each liquid run one column wider on both sides, under a wall tile that stands right next to it (decoration layer 20,
    // hidden by the wall) [I: Demo 2.1 draw check, BeginnerBrothers 3, Classic 1-4 and 11 more stages, same row, same top / body frame].
    std::set<std::pair<int,int>> sideCells;
    {
        std::map<std::pair<int,int>, int> side;
        for (const auto& [pos, id] : cells)
            for (const int dx : {-1, 1}) {
                const std::pair<int,int> n{pos.first + dx, pos.second};
                if (n.first < 0 || n.first >= level_.widthTiles || cells.count(n)) continue;
                const int t = level_.tileAt(n.first, n.second);
                if (t == 121) side.emplace(n, id);  // only tile 121: 531 of the 543 missing cells sit under it; 2.1 skips other walls
            }
        for (const auto& s : side) sideCells.insert(s.first);
        cells.insert(side.begin(), side.end());
    }
    for (const auto& [pos, id] : cells) {
        const auto [x,y] = pos;
        if (x*T+T < cx || x*T > cx+screenLayout().worldW || y*T+T < cy || y*T > cy+screenLayout().worldH) continue;
        // Front (73): main-layer liquid tiles, and a Water / Poison / Lava object's cells where the main layer is empty;
        // its cells under a main tile stay in the decoration pass (20), behind the tiles that cover them (Demo 2.1 tile draw
        // FUN_00585fb0 [C]; which cells, from the draw check on Classic 1-4 [I]).
        const int tile = level_.tileAt(x,y);
        const bool inFront = fromTiles.count(pos) != 0 || tile == 0 || liquid(tile);
        if (inFront != front) continue;
        // Behind the tiles: a cell under solid ground is not drawn at all (the ground hides it; 2.1's hidden cells there are
        // not modelled, and drawing ours there only added draws 2.1 does not have).
        if (!front && tile && !liquid(tile) && tileCollision(static_cast<uint16_t>(tile)) == TileCollision::Solid && !sideCells.count(pos)) continue;
        int drawId = id;
        if (id == 82 || id == 83 || id == 85) {
            auto above = cells.find({x,y-1});
            if (above != cells.end() && (above->second == id || above->second == id+16)) drawId += 16;
        }
        drawLiquidTile(drawId,x*T-cx,y*T-cy,x);
    }
    // The stage-wide liquid (74, after the tile-layer liquid). Demo 2.1 stage setup [C]: LiquidLayer 2 / 3 / 4 makes BgWater /
    // BgPoison / BgLava (FUN_00591090 area, _global.c:296155); a theme with Environment 3 (Castle, Volcano, VolcanoCave) makes
    // a BgLava of its own when LiquidLayer is not 1-4 (_global.c:399345, FUN_0058d9b0). Its height is LiquidLayerHeight only
    // when the stage's LiquidLayer is that liquid (FUN_0060c630), else 0. 2.1 takes that Environment branch only when the
    // stage's theme resolves in the active style's theme map (the map find above _global.c:399345 [C]): a level whose
    // style pack is not installed (a GameThemeUUID style missing here) gets no Environment lava. The extra stage-option test
    // there (stage+0x15c: +0x30 == 1 && +0x48 == 1) is not modelled (meaning unknown) [I].
    int layer = level_.raw.value("LiquidLayer",0), depth = 0;
    if (layer >= 2 && layer <= 4) depth = level_.raw.value("LiquidLayerHeight",1);
    else if (layer != 1 && theme_.environment == 3 && missingPack_.empty()) layer = 4;
    else layer = 0;
    if (front && layer != 0) {
        // BgLiquidBase rect @0060ce80: the surface row sits one tile above the top of the swim zone, max(1, height) tiles up
        // from the bottom. BgLiquidBase::draw @0060c820: one surface row, then the body (height rows) only when height > 1.
        const int top = layer == 2 ? 85 : layer == 3 ? 82 : 83;
        const int surfaceY = (level_.heightTiles - std::max(1, depth)) * T - T;
        const int lastY = depth > 1 ? surfaceY + depth * T : surfaceY;
        // Its columns are submitted at x = 16 n with the Liquid frames' anchor (8, 16): half a tile left of the tile grid
        // (draw check, Classic 1-4: world x 16 n - 8 [I]).
        for (int y = std::max(surfaceY, cy / T * T - T); y <= std::min(lastY, cy + screenLayout().worldH); y += T)
            for (int x = cx / T - 1; x <= (cx + screenLayout().worldW) / T + 2; ++x)
                drawLiquidTile(y == surfaceY ? top : top + 16, x*T-T/2-cx,y-cy,x, true);
    }
}

// The pipe art decisions of the current style / theme, made once (and again only when the texture cache or the tile / pipe sheet
// changes), not per pipe tile per frame: the style's own Pipe.png, the crossing art flags, the ramp file for generated colours.
void LevelViewer::ensurePipeArt() {
    PipeArtCache& pa = pipeArt_;
    if (pa.valid && pa.owner == textures_.get()) return;  // (setupLevel clears `valid` whenever the theme's sheets change)
    const auto pipeLookup = textures_->findThemed("Pipe", theme_.suffixes("Pipe"), "Pipe");
    pa = PipeArtCache();
    pa.valid = true;
    pa.owner = textures_.get();
    pa.tileImage = theme_.tileImage;
    pa.pipeImage = pipeLookup.image;
    pa.tiles = textures_->get(theme_.tileImage);
    // A style's own Pipe.png always wins and is drawn as it is (the original does the same; v7.25's WarioLand yellow / green /
    // pink is that style's real art). Only the SHARED ramp file must follow Demo 2.1's orange / blue / red order.
    pa.pipeFile = textures_->pathOf(pipeLookup.image);
    const bool matchingAtlas = pipeLookup.tier >= 0 && pipeLookup.tier <= tileLookup_.tier && !pa.pipeFile.empty();
    if (matchingAtlas) {
        pa.atlas = textures_->get(pipeLookup.image);
        for (int c = 0; c < 3; ++c)
            for (int r = 0; r < 4; ++r)
                for (int k = 0; k < 5; ++k) pa.atlasArt[c][r][k] = textures_->tileHasArt(pipeLookup.image, r * 16 + c * 5 + k);
    }
    pa.realArt = true;
    for (int t : {142, 143, 158, 159}) pa.realArt = pa.realArt && textures_->tileHasArt(theme_.tileImage, t);  // all four, else it is built whole
    if (!sharedPipeTried_) {  // the data-folder ramp file: the first Demo 2.1-order Pipe.png (searched once)
        sharedPipeTried_ = true;
        for (const std::string& dir : dataDirs_) {
            const std::string f = (fs::path(dir) / "Resources" / "Sprite" / "Pipe.png").string();
            if (vfs::exists(f) && textures_->pipeFileFollowsOrder(f)) { sharedPipeFile_ = f; break; }
        }
    }
    // The ramp for this style: the data-folder file, else (decided per style) its own Pipe.png when that follows the order.
    pa.ramp = sharedPipeFile_;
    if (pa.ramp.empty() && matchingAtlas && textures_->pipeFileFollowsOrder(pa.pipeFile)) pa.ramp = pa.pipeFile;
}

// One pipe piece, from the style's own Pipe.png, a recoloured sheet or the tile sheet (drawStructures, drawPipeRoots).
void LevelViewer::drawPipePiece(const PipeTile& pt, int cx, int cy) {
    ensurePipeArt();
    PipeArtCache& pa = pipeArt_;
    SDL_Texture* tiles = pa.tiles;
    {
        SDL_Texture* sheet = tiles;
        int tileId = pt.tileId;
        int col = tileId % 16, row = tileId / 16;
        // 1. The style's own Pipe.png (colours 1-3) always wins (the original draws it as it is, whatever its colours).
        bool own = false;
        int pipeCol = -1, pipeRow = 0;
        const bool pipePiece = pipeart::atlasPiece(tileId, pipeCol, pipeRow);
        if (pt.color >= 1 && pt.color <= 3 && pipePiece && pa.atlas && pa.atlasArt[pt.color - 1][pipeRow][pipeCol]) {
            sheet = pa.atlas; col = (pt.color - 1) * 5 + pipeCol; row = pipeRow; own = true;
        }
        // 2. Otherwise a coloured pipe is recoloured from the theme's own green pipe tiles, and a crossing the sheet has no art
        // for is built from its own body tiles (engine/render/PipeGen.h, runtime only). Whatever sheet ends up drawn, a crossing
        // it holds no art for is drawn as the plain body (never a blank 2x2 hole in the pipe).
        const bool crossing = pipeart::isCrossing(tileId);
        const bool realArt = !crossing || pa.realArt;
        const bool recolour = pt.color >= 1 && pt.color <= 3 && pipePiece;
        bool sheetCross = realArt;  // does the chosen sheet hold the crossing tiles
        if (!own && (recolour || !realArt)) {
            const int idx = recolour ? pt.color : 0;
            if (!pa.genTried[idx]) {
                pa.genTried[idx] = true;
                pa.gen[idx] = textures_->pipeGenerated(theme_.tileImage, pa.ramp, idx, &pa.genCross[idx]);
            }
            if (pa.gen[idx]) { sheet = pa.gen[idx]; sheetCross = pa.genCross[idx]; }
            else if (recolour) {
                if (!pa.tintTried[idx]) { pa.tintTried[idx] = true; pa.tint[idx] = textures_->pipeTint(theme_.tileImage, idx); }
                if (pa.tint[idx]) { sheet = pa.tint[idx]; sheetCross = pa.realArt; }
            }
        }
        if (static const bool logPipes = std::getenv("MVR_PIPE_LOG") != nullptr; logPipes) {  // proof: what each pipe piece is drawn from
            static std::set<std::string> said;
            const std::string what = std::string(own ? "own Pipe.png" : recolour ? "generated recolour" : "tile sheet") + (crossing ? (own || realArt ? ", crossing real" : sheetCross ? ", crossing generated" : ", crossing plain body") : "");
            const std::string line = "PIPEART style=" + styleName() + " tileSheet=" + theme_.tileImage + " pipeSheet=" + pa.pipeImage + " pipeFile=" + pa.pipeFile + " color=" + std::to_string(pt.color) + " " + what + (sheet ? (TextureCache::hasHdPartner(sheet) ? " [hd partner]" : " [no hd partner]") : "");
            if (said.insert(line).second) SDL_Log("%s", line.c_str());
        }
        if (crossing && !own && !sheetCross) { tileId = pipeart::plainBodyFor(tileId); col = tileId % 16; row = tileId / 16; }
        if (!sheet) return;
        SDL_Rect src{col * T, row * T, T, T};
        // bumpOffset: a Message Block (MapObject 1022, tile 0x14, drawn here, not by the tile layer) hops when hit, like a ?
        // block (Anthony: the NSMBU / NSMBWii "speaker" block gave no sign it was hit; its bump was set but not drawn).
        SDL_Rect dst{pt.tx * T - cx, pt.ty * T - cy + bumpOffset(pt.tx, pt.ty), T, T};
        if (dst.x + T < 0 || dst.x > screenLayout().worldW || dst.y + T < 0 || dst.y > screenLayout().worldH) return;
        drawTexture(renderer_, sheet, &src, &dst);
    }
}

// The root of a vertical pipe in the ground: a body piece (30 / 31) standing on a ground tile is drawn once more in that
// ground cell, behind the main tile layer (tile layer 2, priority 20), so it shows through the open parts of the ground's
// top edge. Measured on Demo 2.1's first frames [I: draw check, E:/mvr_tmp/parity/draw2/orig]: every 30 / 31 piece over a
// ground cell gets it (287 of 287), no other piece does (head 14 / 15, horizontal 12 / 28, crossings 0x8e-0x9f: 0 of 193),
// nor a body over a block or another pipe piece. The list (pipeRoots_) is made in buildStructures.
void LevelViewer::drawPipeRoots(int cx, int cy) {
    const int w = screenLayout().worldW, h = screenLayout().worldH;
    for (const PipeTile& root : pipeRoots_) {
        const int x = root.tx * T - cx, y = root.ty * T - cy;
        if (x + T < 0 || x > w || y + T < 0 || y > h) continue;
        drawPipePiece(root, cx, cy);
    }
}

void LevelViewer::drawStructures(int cx, int cy, bool front) {
    ensurePipeArt();
    SDL_Texture* tiles = pipeArt_.tiles;
    for (const PipeTile& pt : pipeTiles_)
        if (pt.front == front) drawPipePiece(pt, cx, cy);
    // Ground in front of pipes (Anthony: a pipe going into the ground is hidden by it, in every style, play and editor).
    // The original draws MapObjectPipe at priority 45, over the ground tiles (15) as well as Mario (28) and enemies (41)
    // (docs/layer_order.md [C]); the pipe keeps its place over Mario / Piranha Plants, and only the ground tiles that
    // share a cell with a pipe piece are drawn again on top of it. Ours by request; terrain only (ground shapes and
    // slopes), not blocks. Terrain made of platform objects counts too (Semi Solid / Mushroom / Island bodies and tops,
    // Solid 1027: Anthony's NSMB "1-3 Bullet Bill Heights", whose ground is mostly platforms): their cells under a pipe
    // piece are drawn again as well.
    if (tiles && !hideTiles_ && showSceneLayer(SceneLayer::Tiles)) {
        std::unordered_map<size_t, std::vector<const PipeTile*>> platformAt;
        for (const PipeTile& bt : backTiles_)
            if ((bt.priority == 14 || bt.priority == 15) && bt.tileId != 82 && bt.tileId != 83 && bt.tileId != 85 &&
                bt.tileId != 98 && bt.tileId != 99 && bt.tileId != 101 && bt.tx >= 0 && bt.ty >= 0)
                platformAt[static_cast<size_t>(bt.ty) * level_.widthTiles + bt.tx].push_back(&bt);
        for (const PipeTile& pt : pipeTiles_) {
            if (pt.front != front || pt.overGround || pt.tx < 0 || pt.ty < 0 || pt.tx >= level_.widthTiles || pt.ty >= level_.heightTiles) continue;
            const size_t cell = static_cast<size_t>(pt.ty) * level_.widthTiles + pt.tx;
            const int x = pt.tx * T - cx, y = pt.ty * T - cy;
            if (x + T < 0 || x > screenLayout().worldW || y + T < 0 || y > screenLayout().worldH) continue;
            if (auto it = platformAt.find(cell); it != platformAt.end())
                for (int priority : {14, 15})
                    for (const PipeTile* bt : it->second) {
                        if (bt->priority != priority) continue;
                        int art = bt->tileId;
                        if (art < 0) continue;
                        if (cell < structureSolid_.size() && structureSolid_[cell] == 2 && (art = semiArtTile(bt->tileId)) < 0) continue;
                        const SDL_Rect src{(art % 16) * T, (art / 16) * T, T, T};
                        const SDL_Rect dst{x, y, T, T};
                        drawTexture(renderer_, tiles, &src, &dst);
                    }
            if (cell >= display_.size()) continue;
            const uint16_t id = static_cast<uint16_t>(display_[cell]);
            if (id == 0 || !(GroundAutoTile::isGround(id) || isSlopeTile(id))) continue;
            drawTile(id, x, y);
        }
    }
    if (front) return;
    for (const Pipe& p : pipes_) {  // pipes facing other directions: outline until MapObjectPipe is rebuilt
        noteFallback("PLACEHOLDER", "MapObject 1001 pipe outline");
        SDL_SetRenderDrawColor(renderer_, 40, 180, 60, 255);
        SDL_Rect r{p.x * T - cx, p.y * T - cy, 2 * T, std::max(1, p.length) * T};
        SDL_RenderDrawRect(renderer_, &r);
    }
    drawFlagpole(cx, cy);
}

// Pole + ball + flag from MapObject.sprite (frames placed by eye: 0 = pole segment, 1 = ball, 2 = flag).
// Pole height: 9 tiles above the base, like SMB1 (inferred).
void LevelViewer::drawCastleFront(int cx, int cy) {
    if (goalX_ < 0 || !playing_ || (goal_ != Goal::Walk && goal_ != Goal::Done) || player_.x() < goalX_ - 8.0f) return;
    const SpriteSheet* s = objectSheet("MapObject");
    SDL_Texture* t = s ? themedTexture("MapObject", s) : nullptr;
    const int fi = goalBigCastle_ ? 0x54 : 0x52;
    if (sheetWithFrame("MapObject", fi, s, t)) drawFrame(s, t, fi, goalX_, goalY_, cx, cy);
}

void LevelViewer::drawFlagpole(int cx, int cy) {
    // Every GoalPoint draws its castle (frame 81, plus 83 + 84 for the big one) at 38 and the flag (frame 5) at 37 from the first
    // frame; the flag sits 60 px (156 on the big castle) above the feet [I: Demo 2.1 draw check, 64 stages, E:/mvr_tmp/parity/draw2/orig].
    const SpriteSheet* s = objectSheet("MapObject");
    SDL_Texture* t = s ? themedTexture("MapObject", s) : nullptr;
    for (const GoalDecor& g : goalDecor_) {
        if (g.x < 0) continue;
        const bool last = g.x == goalX_ && g.y == goalY_;
        float flagRaise = 0.0f;
        if (last && goal_ == Goal::Done) flagRaise = std::min(20.0f, static_cast<float>(goalTicks_) * 0.5f);  // rises until it sits flush on the castle top (goalY - 80)
        const float starY = g.y - 60.0f - (g.big ? 96.0f : 0.0f) - flagRaise;
        if (sheetWithFrame("MapObject", 5, s, t)) drawFrame(s, t, 5, g.x, starY, cx, cy);
        if (g.big) {
            if (sheetWithFrame("MapObject", 0x51, s, t)) drawFrame(s, t, 0x51, g.x, g.y - 96.0f, cx, cy);
            if (sheetWithFrame("MapObject", 0x53, s, t)) drawFrame(s, t, 0x53, g.x, g.y, cx, cy);
            if (sheetWithFrame("MapObject", 0x54, s, t)) drawFrame(s, t, 0x54, g.x, g.y, cx, cy);
        } else {
            if (sheetWithFrame("MapObject", 0x51, s, t)) drawFrame(s, t, 0x51, g.x, g.y, cx, cy);
        }
    }
    if (flagX_ < 0) return;
    const SpriteSheet* sheet = objectSheet("MapObject");
    SDL_Texture* tex = sheet ? themedTexture("MapObject", sheet) : nullptr;
    const int baseY = static_cast<int>(flagBaseY_), topY = baseY - 9 * T;
    const int px = static_cast<int>(flagX_);
    if (!sheet || !tex || sheet->frames.size() < 3) {  // fallback: plain line
        SDL_SetRenderDrawColor(renderer_, 120, 200, 80, 255);
        SDL_RenderDrawLine(renderer_, px - cx, topY - cy, px - cx, baseY - cy);
        return;
    }
    auto blit = [&](int fi, int x, int y) {
        const SpriteFrame& f = sheet->frames[fi];
        SDL_Rect src{f.x, f.y, f.w, f.h};
        SDL_Rect dst{static_cast<int>(x - f.ox) - cx, static_cast<int>(y - f.oy) - cy, f.w, f.h};
        drawTexture(renderer_, tex, &src, &dst);
    };
    const SpriteFrame& pole = sheet->frames[0];
    for (int y = baseY; y > topY; y -= std::max(1, pole.h)) blit(0, px, y);
    blit(1, px, topY);
    // Flag hangs off the left of the pole, starting just below the ball, and slides down with Mario.
    const SpriteFrame& flag = sheet->frames[2];
    SDL_Rect src{flag.x, flag.y, flag.w, flag.h};
    SDL_Rect dst{px - flag.w - cx, topY + 4 + static_cast<int>(flagDrop_) - cy, flag.w, flag.h};
    drawTexture(renderer_, tex, &src, &dst);
    // Editor indicator when PlayerCanJumpOver == false: red X barrier above the flagpole top (matches MarioMapEditor).
    if (!playing_ && !flagCanJumpOver_) {
        SDL_SetRenderDrawColor(renderer_, 230, 45, 25, 255);
        for (int y = topY - T; y > cy - T; y -= T) {
            const int x0 = px - 6 - cx, x1 = px + 6 - cx, y0 = y - 12 - cy, y1 = y - cy;
            SDL_RenderDrawLine(renderer_, x0, y0, x1, y1);
            SDL_RenderDrawLine(renderer_, x1, y0, x0, y1);
        }
    }
}

// Enter a pipe the player is using right now. Status: inferred entry rules (centred on a vertical pipe's head
// and pressing Down; walking into a sideways mouth while on the ground).
bool LevelViewer::enterPipe() {
    if (pipeEnterTicks_ > 0 || pipeExitTicks_ > 0) return true;
    for (const Warp& w : warps_) {
        bool inside = false;
        if (w.dir == Warp::Down)
            inside = input_.down && player_.onGround() && (poundLandAge_ < 0 || poundLandAge_ > 3) &&  // pound: press state 0x10 [C]
                     std::fabs(player_.y() - w.y * T) < 0.5f &&
                     player_.x() > w.x * T + 4 && player_.x() < (w.x + 2) * T - 4;
        else if (w.dir == Warp::Up)
            inside = input_.up && player_.vy() <= 0.5f && std::fabs((player_.y() - player_.height()) - (w.y + 1) * T) < 4.0f &&
                     player_.x() > w.x * T + 4 && player_.x() < (w.x + 2) * T - 4;
        else if (w.dir == Warp::Right)
            inside = input_.right && player_.onGround() && std::fabs(player_.y() - (w.y + 2) * T) < 0.5f &&
                     player_.x() + player_.halfWidth() >= w.x * T - 0.5f && player_.x() < w.x * T;
        else
            inside = input_.left && player_.onGround() && std::fabs(player_.y() - (w.y + 2) * T) < 0.5f &&
                     player_.x() - player_.halfWidth() <= (w.x + 1) * T + 0.5f && player_.x() > (w.x + 1) * T;
        if (!inside) continue;
        if (w.stage.empty() && !(isReturnPipe(w) && !returnStage_.empty()) && entranceFrom_ < 0) continue;
        pipeWarp_ = w;
        pipeEnterTicks_ = kPipeAnimTicks;
        pipeAnimHorz_ = (w.dir == Warp::Right || w.dir == Warp::Left);
        if (w.dir == Warp::Down) {
            pipeStartX_ = player_.x();
            pipeStartY_ = static_cast<float>(w.y * T);
            pipeEndX_ = static_cast<float>((w.x + 1) * T);
            pipeEndY_ = static_cast<float>(w.y * T) + player_.height();
        } else if (w.dir == Warp::Up) {
            pipeStartX_ = player_.x();
            pipeStartY_ = static_cast<float>((w.y + 1) * T) + player_.height();
            pipeEndX_ = static_cast<float>((w.x + 1) * T);
            pipeEndY_ = static_cast<float>((w.y + 1) * T);
        } else if (w.dir == Warp::Right) {
            pipeStartX_ = player_.x();
            pipeStartY_ = static_cast<float>((w.y + 2) * T);
            pipeEndX_ = static_cast<float>(w.x * T) + player_.halfWidth() + 4.0f;
            pipeEndY_ = pipeStartY_;
        } else {
            pipeStartX_ = player_.x();
            pipeStartY_ = static_cast<float>((w.y + 2) * T);
            pipeEndX_ = static_cast<float>((w.x + 1) * T) - player_.halfWidth() - 4.0f;
            pipeEndY_ = pipeStartY_;
        }
        playSE("PipeEnter");  // GameStateEnterPipe::vfunction3 (confirmed)
        return true;
    }
    return false;
}

void LevelViewer::spawnAtPipeExit(int exitIndex, bool big, powerup::Form form) {
    keepPower_ = true;
    player_.setBig(big);
    setForm(form);
    const auto e = pipeExits_.find(exitIndex);
    float startX = spawnX_, startY = spawnY_, endX = spawnX_, endY = spawnY_;
    bool hasExit = (e != pipeExits_.end());
    int dir = 1;
    if (hasExit) {
        const int ex = e->second.x, ey = e->second.y;
        dir = e->second.dir;
        const float ph = player_.height();
        if (dir == 4) {  // Upside-down ceiling pipe: emerge downward below the pipe mouth (x..x+1, y)
            endX = static_cast<float>((ex + 1) * T);
            endY = static_cast<float>((ey + 1) * T) + ph;
            startX = endX;
            startY = static_cast<float>((ey + 1) * T);
        } else if (dir == 2) {  // Horizontal pipe facing left: emerge leftward from mouth (x, y..y+1)
            endX = static_cast<float>(ex * T) - 8.0f;
            endY = static_cast<float>((ey + 2) * T);
            startX = static_cast<float>(ex * T) + player_.halfWidth() + 4.0f;
            startY = endY;
        } else if (dir == 5 || dir == 3) {  // Horizontal pipe facing right: emerge rightward from mouth (x, y..y+1)
            endX = static_cast<float>((ex + 1) * T) + 8.0f;
            endY = static_cast<float>((ey + 2) * T);
            startX = static_cast<float>((ex + 1) * T) - player_.halfWidth() - 4.0f;
            startY = endY;
        } else {  // Upright vertical pipe: emerge upward onto the pipe head (x..x+1, y)
            endX = static_cast<float>((ex + 1) * T);
            endY = static_cast<float>(ey * T);
            startX = endX;
            startY = static_cast<float>(ey * T) + ph;
        }
        spawnX_ = endX;
        spawnY_ = endY;
    }
    keepPower_ = true;
    player_.setBig(big);
    setForm(form);
    respawn();
    player_.setBig(big);
    setForm(form);
    if (hasExit && playing_) {
        pipeExitTicks_ = kPipeAnimTicks;
        pipeAnimHorz_ = (dir == 2 || dir == 5 || dir == 3);
        pipeStartX_ = startX;
        pipeStartY_ = startY;
        pipeEndX_ = endX;
        pipeEndY_ = endY;
        player_.spawn(startX, startY);
        prevPX_ = startX;
        prevPY_ = startY;
        playSE("PipeEnter");  // GameStateExitPipe::vfunction3 (confirmed)
    }
}

#if 0
    for (const Warp& w : warps_) {
        bool inside = false;
        if (w.dir == Warp::Down)
            inside = input_.down && player_.onGround() && (poundLandAge_ < 0 || poundLandAge_ > 3) &&  // pound: press state 0x10 [C]
                     std::fabs(player_.y() - w.y * T) < 0.5f &&
                     player_.x() > w.x * T + 4 && player_.x() < (w.x + 2) * T - 4;
        else
            inside = input_.right && player_.onGround() && std::fabs(player_.y() - (w.y + 2) * T) < 0.5f &&
                     player_.x() + player_.halfWidth() >= w.x * T - 0.5f && player_.x() < w.x * T;
        if (!inside) continue;
        if (!w.stage.empty()) {
            returnStage_ = stage_ != 0 ? stageName(stage_) : fs::path(levelFiles_[current_]).stem().string();
            playSE("PipeEnter");  // GameStateEnterPipe::vfunction3 (confirmed)
            goToStage(w.stage, w.exitIndex);
            return true;
        }
        if (w.pipeType == 1 && !returnStage_.empty()) {
            playSE("PipeEnter");
            goToStage(returnStage_, returnExit_);
            returnStage_.clear();
            return true;
        }
    }
    return false;
}

#endif
// All the time left becomes points now, the fireworks are skipped (the original's skip key: AddScore(Time * 50), Time = 0 [C]).
void LevelViewer::tallyGoalNow() {
    score_ += goalCd_.timeLeft * goalseq::kPointsPerTimeUnit;
    goalCd_.timeLeft = 0;
    timeLeft_ = 0;
    goalCd_.fired = goalCd_.fireworks;
    goalCd_.wait = goalseq::kFireworkTail;
}

// The one place a finished clear sequence tells the caller (Event::Cleared). `next` = NextStageName ("" when none).
void LevelViewer::reportCleared(const std::string& next) {
    if (clearedReported_) return;
    clearedReported_ = true;
    clearedNext_ = next;
    event_ = Event::Cleared;
}

// Load another stage from the same folder and place Mario at its PipeExit (or its start point). Keeps power-ups.
bool LevelViewer::goToStage(const std::string& stage, int exitIndex) {
    if (goToSubStage(stage, exitIndex)) return true;  // "Sub1".."Sub4" / "Main" of this level (LevelViewerStages.cpp)
    const fs::path dir = fs::path(levelFiles_[current_]).parent_path();
    for (size_t i = 0; i < levelFiles_.size(); ++i) {
        const fs::path p(levelFiles_[i]);
        if (p.parent_path() != dir || p.stem().string() != stage) continue;
        if (!hopTargetOk(levelFiles_[i])) return false;  // a missing / damaged file: Mario stays here (toast), never an empty stage
        const bool big = player_.big();
        const powerup::Form form = form_;
        keepPower_ = true;
        // openLevel forgets the way back (a fresh level); a stage of the same level keeps it (review fix, int51 merge).
        auto keepStage = std::move(returnStage_);
        const int keepExit = returnExit_;
        auto keepStack = std::move(returnStack_);
        openLevel(i);
        returnStage_ = std::move(keepStage);
        returnExit_ = keepExit;
        returnStack_ = std::move(keepStack);
        entrancePending_ = false;  // arriving through a pipe: the PipeExit below places Mario, not the stage's EntranceType
        spawnAtPipeExit(exitIndex, big, form);
        return true;
        if (false) {
        if (false) {
            // PipeExit marks the tile above the pipe Mario climbs out of: stand on top of it, centred on the 2-wide pipe.
            spawnX_ = 0;
            spawnY_ = 0;
            keepPower_ = true;
            player_.setBig(big);
            setForm(form);
            respawn();
        }
        return true;
        }
        player_.setBig(big);
        setForm(form);
        return true;
    }
    SDL_Log("Stage '%s' not found next to %s", stage.c_str(), levelFiles_[current_].c_str());
    return false;
}

void LevelViewer::drawObjects(int cx, int cy) {
    constexpr double kMargin = 256;  // larger than any object sprite (ours)
    const double vx0 = cx - kMargin, vy0 = cy - kMargin;
    const double vx1 = cx + screenLayout().worldW + kMargin, vy1 = cy + screenLayout().worldH + kMargin;
    for (const PlacedObject& o : level_.objects) {
        {
            const bool tiles = o.group == "MapObject";
            const double wx = tiles ? o.x * T : o.x, wy = tiles ? o.y * T : o.y;
            if (wx < vx0 || wx > vx1 || wy < vy0 || wy > vy1) continue;
        }
        if (o.group == "MapObject" && (o.type == 1003 || o.type == 1001 || o.type == 1006 || o.type == 1008 || o.type == 1009 || o.type == 1010 || o.type == 1011 || o.type == 1022)) continue;  // start, pipes, pipe exits, checkpoints, camera stop, message block
        if (o.group == "EventObject" && (o.type == 6001 || o.type == 6002)) continue;  // flagpole + goal point drawn separately
        if (o.group == "EventObject" &&
            (o.type == 6009 || o.type == 6016 || o.type == 6056)) continue;  // warp zone text / flag / boundary warp (drawWarpZone*)
        if (isDoorObject(o.group, o.type)) continue;  // doors / P-switches draw themselves (drawDoors)
        if (o.group == "Item") continue;  // items sit inside blocks (Index), revealed when hit
        if (Enemy::Kind k; o.group == "Enemy" && enemyKind(o.type, k)) continue;  // live enemies draw themselves
        if (isBatch1Object(o.group, o.type)) continue;  // batch 1 objects draw themselves (drawBatch1)
        if ((isBatch3Object(o.group, o.type) || isFinalObject(o.group, o.type)) &&
            (playing_ || (o.type != 6012 && o.type != 6035 && o.type != 6004 && o.type != 6014 && o.type != 6015 &&
                          o.type != 6038 && o.type != 6039 && o.type != 6053 && o.type != 6060 &&
                          o.type != 1015 && o.type != 1017))) continue;  // batch 3 / final objects draw themselves (drawBatch3, drawFinal)
        if (isBatch2Object(o.group, o.type)) continue;  // batch 2 objects draw themselves (drawBatch2, pipe tiles)
        if (isPlatformObject(o.group, o.type)) continue;  // platforms: tiles / drawPlatforms
        // v7.8 objects draw themselves (drawV78Objects); their invisible areas (Snow, BGM Area, Speech Point) show only
        // in the editor.
        if (isV78Object(o.group, o.type) && (playing_ || o.group == "Enemy" || o.type == 6045 || o.type == 6034)) continue;
        const bool tileCoords = o.group == "MapObject";  // MapObject X/Y are tiles; others are pixels (feet). Status: inferred.
        if (const ObjectLook* look = tileCoords ? nullptr : objectLook(o.group, o.type)) {
            const SpriteSheet* sheet = objectSheet(look->sheet);
            SDL_Texture* tex = nullptr;
            if (sheet) {
                tex = look->imagePrefix[0] ? themedTexture(look->imagePrefix, sheet) : textures_->get(sheet->image);
            }
            if (sheet && tex && !look->frames.empty()) {
                const int fi = look->frames[(tick_ / std::max(1, look->ticksPerFrame)) % look->frames.size()];
                if (fi >= 0 && fi < static_cast<int>(sheet->frames.size())) {
                    const SpriteFrame& f = sheet->frames[fi];
                    SDL_Rect src{f.x, f.y, f.w, f.h};
                    SDL_Rect dst{static_cast<int>(o.x - f.ox) - cx, static_cast<int>(o.y - f.oy) - cy, f.w, f.h};
                    drawTexture(renderer_, tex, &src, &dst);
                    continue;
                }
            }
        }
        const int px = tileCoords ? static_cast<int>(o.x) * T : static_cast<int>(o.x) - T / 2;
        const int py = tileCoords ? static_cast<int>(o.y) * T : static_cast<int>(o.y) - T;
        if (placeholder_ && placeholder_(o, px - cx, py - cy)) continue;
        if (playing_) noteFallback("PLACEHOLDER", o.group + " " + std::to_string(o.type) + " box");
        SDL_Rect r{px - cx, py - cy, T, T};
        if (r.x + T < 0 || r.y + T < 0 || r.x > screenLayout().worldW || r.y > screenLayout().worldH) continue;
        if (o.group == "Enemy") SDL_SetRenderDrawColor(renderer_, 220, 40, 40, 255);
        else if (o.group == "MapObject") SDL_SetRenderDrawColor(renderer_, 40, 180, 60, 255);
        else SDL_SetRenderDrawColor(renderer_, 200, 80, 220, 255);
        SDL_RenderDrawRect(renderer_, &r);
    }
}

const SpriteSheet* LevelViewer::objectSheet(const std::string& name) {
    auto it = objectSheets_.find(name);
    if (it != objectSheets_.end()) return it->second.frames.empty() ? nullptr : &it->second;
    SpriteSheet sheet;
    for (const auto& dir : spriteDirs_) {
        if (!vfs::exists(fs::path(dir) / (name + ".sprite"))) continue;
        try { sheet = loadSprite(dir, name); } catch (const std::exception& ex) { SDL_Log("%s.sprite: %s", name.c_str(), ex.what()); }
        break;
    }
    auto& slot = objectSheets_[name] = std::move(sheet);
    return slot.frames.empty() ? nullptr : &slot;
}

// Mario sheets from the style folder. Old text-format sheets have no animation names; every style uses the same
// frame layout (MarioSpriteVersion 3), so they borrow the named animations of the shared sheet.
// The character this stage plays as. The stage key "PlayableCharacters" (Demo 2.1 Stage key, a comma list such as "Luigi" or
// "Mario,Toad"; 15 of the 94 Demo maps set it [C]) limits who can play: the chosen character when listed, else the first
// listed one the style allows. The Demo's select screen for 2+ names is not built: the Options choice stands in for it.
// No key / an empty list: the chosen character. Either way the style's SupportedCharacters still applies, else Mario.
std::vector<std::string> LevelViewer::stageListedCharacters() const {
    std::vector<std::string> listed;
    if (auto it = level_.raw.find("PlayableCharacters"); it != level_.raw.end() && it->is_string()) {
        const std::string s = it->get<std::string>();
        size_t i = 0;
        while (i <= s.size()) {
            size_t c = s.find(',', i);
            if (c == std::string::npos) c = s.size();
            std::string name = s.substr(i, c - i);
            name.erase(0, name.find_first_not_of(" \t"));
            name.erase(name.find_last_not_of(" \t") + 1);
            for (const char* n : character::kNames)
                if (name == n) listed.push_back(name);
            i = c + 1;
        }
    }
    return listed;
}

// Can `who` play this stage by its PlayableCharacters list (none = anyone; a listed "Toad" lets Yellow Toad play too).
bool LevelViewer::stageAllowsCharacter(const std::string& who) const {
    const std::vector<std::string> listed = stageListedCharacters();
    const std::string as = who == "YellowToad" ? std::string("Toad") : who;
    return listed.empty() || std::find(listed.begin(), listed.end(), as) != listed.end() ||
           std::find(listed.begin(), listed.end(), who) != listed.end();  // a stage that lists "YellowToad" itself
}

std::string LevelViewer::stageCharacter() const {
    const std::vector<std::string> listed = stageListedCharacters();
    // Roster rule (Anthony): the 5-character roster's own check (characterAvailable: Peach only with a real Peach sheet;
    // Yellow Toad plays by Toad's style permission). Not available: the next listed name, else Mario.
    auto playable = [&](const std::string& who) {
        return styleRules_.characterAllowed(who) && characterAvailable(who);
    };
    // A stage that lists "Toad" lets either Toad play (Yellow Toad is a Toad).
    const std::string chosenAs = chosenCharacter_ == "YellowToad" ? std::string("Toad") : chosenCharacter_;
    if (listed.empty() || std::find(listed.begin(), listed.end(), chosenAs) != listed.end() ||
        std::find(listed.begin(), listed.end(), chosenCharacter_) != listed.end())
        if (playable(chosenCharacter_)) return chosenCharacter_;
    for (const std::string& n : listed)
        if (playable(n)) return n;
    return "Mario";
}

void LevelViewer::loadPlayerSprites() {
    // The character in play: stageCharacter() (the choice, limited by the stage, the style and the roster).
    character_ = stageCharacter();
    const nlohmann::json& tj = themeSettings_.raw();
    // Legacy / Mario-designed levels give all characters Mario's exact physics by default so Luigi/Toad don't break
    // Mario-tuned jumps. Character-specific stages (PlayableCharacters restricting to Luigi/Toad without Mario) or
    // levels opting in via "MVRCharacterPhysics": true use each character's unique physics (Anthony).
    const std::vector<std::string> listed = stageListedCharacters();
    const bool marioListed = std::find(listed.begin(), listed.end(), "Mario") != listed.end();
    const bool uniquePhysics = level_.raw.value("MVRCharacterPhysics", false) || (!listed.empty() && !marioListed);
    player_.setProperties(uniquePhysics ? PhysicalProperties::forCharacter(character::baseName(character_), tj.value("ToadJumpsSameHeightAsMario", false))
                                        : PhysicalProperties{});
    // (The big box height, Toad's 24 included, is set by fitBoxToSprites below.)
    mario_ = loadCharacterSheet("MarioSmall");
    marioBig_ = loadCharacterSheet("MarioBig");
    // Every power-up form's sheet (PowerUp.h) loads when the form is first worn (formSheet()); a missing sheet falls back
    // to big / small Mario when drawn.
    for (SpriteSheet& s : formSheets_) s = SpriteSheet();
    formLoaded_ = 0;
    static const bool eager = std::getenv("MVR_EAGER_FORMS") != nullptr;  // A/B for the timing test: the old behaviour
    if (eager)
        for (unsigned i = 1; i < static_cast<unsigned>(powerup::Form::Count); ++i) {
            formLoaded_ |= 1u << i;
            formSheets_[i] = loadCharacterSheet(powerup::sheetName(static_cast<powerup::Form>(i)));
        }
    fitBoxToSprites();
}

// One not-yet-loaded power-up form sheet per rendered frame, right after a style / character change (not in the theme
// picker's sample stages): by the time Mario can grab a flower they are all there, and a switch itself stays quick.
void LevelViewer::warmFormSheet() {
    if (preview_ || formLoaded_ == (1u << static_cast<unsigned>(powerup::Form::Count)) - 2u) return;
    for (unsigned i = 1; i < static_cast<unsigned>(powerup::Form::Count); ++i)
        if (!(formLoaded_ >> i & 1u)) {
            formLoaded_ |= 1u << i;
            formSheets_[i] = loadCharacterSheet(powerup::sheetName(static_cast<powerup::Form>(i)));
            return;
        }
}

// "LuigiSmall" for Luigi; a character without its own sheet in the data (Peach has none) wears Mario's sheet.
SpriteSheet LevelViewer::loadCharacterSheet(const char* marioSheet, const std::string& whoArg) {
    const std::string& who = whoArg.empty() ? character_ : whoArg;
    auto hasSheet = [&](const std::string& name) {
        // The style's own sheet counts first (the style, its BaseTheme, then the shared folders: spriteDirs_), so a style that ships
        // PeachSmall / ToadSmall wears them even when no shared sheet exists (v7.8 / Classic 2019 have no shared Peach).
        for (const std::string& dir : spriteDirs_)
            if (vfs::exists(fs::path(dir) / (name + ".sprite"))) return true;
        for (const auto& root : dataDirs_)
            if (vfs::exists(fs::path(root) / "Resources" / "Sprite" / (name + ".sprite"))) return true;
        return false;
    };
    // The style's own art wins over the shared SMB1 sheets (Anthony, ship 62: "in NSMBU Toad is still the 8-bit Toad"). Many styles
    // ship only ToadSmall (NSMB, NSMBU, NSMBR, NSMBWii ...): big / fire Toad used to fall through to the shared 8-bit ToadBig. Now a
    // character with its own small sheet in the style keeps wearing that for a form the style has no sheet for.
    auto ownSheet = [&](const std::string& nm) {  // the style or its BaseTheme, not the shared Resources/Sprite
        for (const std::string& dir : spriteDirs_) {
            std::string d = fs::path(dir).generic_string();
            while (!d.empty() && d.back() == '/') d.pop_back();
            if (d.size() >= 16 && d.compare(d.size() - 16, 16, "Resources/Sprite") == 0) continue;
            if (vfs::exists(fs::path(dir) / (nm + ".sprite"))) return true;
        }
        return false;
    };
    std::string name = marioSheet;
    if (who != "Mario") {
        std::vector<std::string> tries{character::sheetFor(who, marioSheet), character::sheetFor(who, "MarioSmall")};  // own art first
        if (who == "YellowToad")  // no yellow sheet: the blue one
            for (const char* f : {marioSheet, "MarioSmall"}) tries.push_back(character::sheetFor("Toad", f));
        bool found = false;
        for (const std::string& t : tries)
            if (ownSheet(t)) { name = t; found = true; break; }
        if (!found) {  // then the shared sheets (the SMB1 heroes)
            if (hasSheet(character::sheetFor(who, marioSheet))) name = character::sheetFor(who, marioSheet);
            else if (who == "YellowToad" && hasSheet(character::sheetFor("Toad", marioSheet))) name = character::sheetFor("Toad", marioSheet);
        }
    }
    SpriteSheet s;
    if (const SpriteSheet* found = objectSheet(name)) s = *found;
    if (s.animations.empty())
        for (const auto& root : dataDirs_) {
            const fs::path dir = fs::path(root) / "Resources" / "Sprite";
            if (!vfs::exists(dir / (name + ".sprite"))) continue;
            try { s.animations = loadSprite(dir.string(), name).animations; } catch (...) {}
            if (!s.animations.empty()) break;
        }
    return s;
}

// The lowest camera Y in the original is levelHeight - 256 (BgLayer code, FUN_006102d0): with a 240-pixel screen the
// level's last 16-pixel row stays below the screen. Status: inferred from the layer formulas. A taller view (Options >
// View) keeps the same 16-pixel row hidden; a level shorter than the view sits on the screen bottom (camera Y < 0, ours).
static double cameraMaxY(int levelH) { return levelH - (screenLayout().worldH + 16); }
static double cameraMinY(int levelH) { return std::min(0.0, cameraMaxY(levelH)); }

// Peach is offered only where the style (or its base theme) ships a real Peach sheet: the shared Resources/Sprite one does not count.
// Everyone else is always on the roster (a missing sheet wears Mario's, a missing Yellow Toad the Blue Toad).
bool LevelViewer::characterAvailable(const std::string& name) const {
    if (name != "Peach") return true;
    for (const std::string& dir : spriteDirs_) {
        std::string d = dir;
        std::replace(d.begin(), d.end(), '\\', '/');
        while (!d.empty() && d.back() == '/') d.pop_back();
        if (d.size() >= 16 && d.compare(d.size() - 16, 16, "Resources/Sprite") == 0) continue;  // the shared folder
        if (vfs::exists(fs::path(dir) / "PeachSmall.sprite")) return true;
    }
    return false;
}

void LevelViewer::setCharacter(const std::string& name) {
    chosenCharacter_ = character::normalize(name);
    if (!dataDirs_.empty()) loadPlayerSprites();
}

void LevelViewer::findSpawn() {
    // Start point: MapObject 1003 (present exactly once in 91 of 94 demo levels; tile coordinates).
    for (const PlacedObject& o : level_.objects)
        if (o.group == "MapObject" && o.type == 1003) {
            spawnX_ = static_cast<float>(o.x * T + T / 2);
            spawnY_ = static_cast<float>((o.y + 1) * T);
            return;
        }
    // No start point: the original's default (2019 Stage OnLoad @ _global.c:100563, [C]): x = 40 px; y starts at the bottom
    // (level height * 16 - 49) and climbs one pixel at a time while the tile there is solid (FUN_0048ed90: empty, hidden,
    // one-way and liquid tiles are not). The original moves one tile right when it climbs past -16; above the stage top
    // there are no tiles, so we move right as soon as a column is solid up to the top row (ours: same intent, the
    // original's literal check could never fire). Never past the last column; a stage solid everywhere keeps x 40.
    // Design.PlayBot is the editor's test-bot spot and is never the play start (Beta 6: "why did this stage begin at the end":
    // SML 1-1 has no start point and its PlayBot sat by the goal). The editor's "Start test" reads PlayBot itself.
    const int bottom = level_.heightTiles * T - 49;
    auto blocked = [&](int px, int py) {
        const int tx = px / T, ty = py / T;  // px, py >= 0 here
        if (tx >= level_.widthTiles || ty >= level_.heightTiles) return false;
        const TileCollision c = collisionAt(tx, ty);
        return c != TileCollision::None && c != TileCollision::Hidden && c != TileCollision::SemiSolid;
    };
    spawnX_ = 40;
    spawnY_ = static_cast<float>(bottom);
    for (int x = 40; x < level_.widthTiles * T; x += T) {
        int y = bottom;
        while (y >= 0 && blocked(x, y)) --y;
        if (y >= 0) {
            spawnX_ = static_cast<float>(x);
            // The feet go ON the first free pixel row, as the original stores it (no + 1): one pixel over a ground top, so
            // Mario drops onto it and the first frame shows him falling (Demo 2.1's first frame: 124 stages without a start
            // point draw MarioSmall frame 6 at y 207 [I: draw check, E:/mvr_tmp/parity/draw2/orig]; before, ours stood at 208).
            spawnY_ = static_cast<float>(y);
            return;
        }
    }
}

static const char* const kObjectGroups[] = {"MapObject", "Enemy", "EventObject", "Vehicle", "Helmet"};

// Map objects store tile coordinates; enemies, event objects, vehicles and helmets store pixels (feet).
// Status: confirmed from the shipped levels (e.g. Classic/1-1: MapObject X 28 Y 11, Enemy X 648.0 Y 208.0).
static bool groupUsesTiles(const std::string& group) { return group == "MapObject"; }

void LevelViewer::addObject(const std::string& group, int type, double wx, double wy) {
    nlohmann::json o = nlohmann::json::object();
    o["Type"] = type;
    if (groupUsesTiles(group)) {
        o["X"] = static_cast<int>(wx) / T;
        o["Y"] = static_cast<int>(wy) / T;
    } else {
        o["X"] = static_cast<double>(static_cast<int>(wx) / T * T + T / 2);  // snapped: tile centre, feet on the tile bottom
        o["Y"] = static_cast<double>((static_cast<int>(wy) / T + 1) * T);
    }
    nlohmann::json& list = level_.raw[group];
    if (!list.is_array()) list = nlohmann::json::array();
    list.push_back(std::move(o));
    objectsChanged();
}

bool LevelViewer::removeObjectAt(double wx, double wy) {
    const int tx = static_cast<int>(wx) / T, ty = static_cast<int>(wy) / T;
    for (const char* group : kObjectGroups) {
        auto it = level_.raw.find(group);
        if (it == level_.raw.end() || !it->is_array()) continue;
        for (size_t i = it->size(); i-- > 0;) {
            const nlohmann::json& o = (*it)[i];
            const double x = o.value("X", 0.0), y = o.value("Y", 0.0);
            const bool hit = groupUsesTiles(group) ? (static_cast<int>(x) == tx && static_cast<int>(y) == ty)
                                                   : (std::fabs(x - wx) < T && wy > y - T && wy <= y + 1);
            if (!hit) continue;
            it->erase(i);
            objectsChanged();
            return true;
        }
    }
    return false;
}

void LevelViewer::objectsChanged() {
    resetRoadmap();
    refreshObjects(level_);
    buildStructures();
    findSpawn();
    loadBlockContents();
    spawnLooseItems();
    spawnEnemies();
}

bool LevelViewer::decorationShown(int tx, int ty) const {
    if (performance_) return false;
    const nlohmann::json& d = level_.raw;
    if (auto on = d.find("MVRThemeDecorations"); on != d.end() && on->is_boolean() && !on->get<bool>()) return false;
    if (auto hid = d.find("MVRHiddenDecorations"); hid != d.end() && hid->is_array())
        for (const auto& c : *hid)
            if (c.is_array() && c.size() == 2 && c[0].is_number() && c[1].is_number() && c[0].get<int>() == tx && c[1].get<int>() == ty)
                return false;
    return true;
}

bool LevelViewer::hideDecorationAt(int px, int py) {
    const int i = backdrop_.decorationAt(px, py);
    if (i < 0) return false;
    const Backdrop::Decoration& dec = backdrop_.decorations()[static_cast<size_t>(i)];
    nlohmann::json& list = level_.raw["MVRHiddenDecorations"];
    if (!list.is_array()) list = nlohmann::json::array();
    list.push_back({dec.tx, dec.ty});
    return true;
}

LevelViewer::Snapshot LevelViewer::snapshot() const {
    Snapshot s;
    s.tiles = pristineTiles_.empty() ? level_.tiles : pristineTiles_;
    s.raw = withHiddenObjects(level_.raw);
    s.widthTiles = level_.widthTiles;
    s.heightTiles = level_.heightTiles;
    return s;
}

void LevelViewer::restore(const Snapshot& s) {
    const bool resized = s.widthTiles != level_.widthTiles || s.heightTiles != level_.heightTiles;
    const bool restyled = s.raw.value("Theme", std::string()) != level_.raw.value("Theme", std::string()) ||
                          s.raw.value("GameTheme", std::string()) != level_.raw.value("GameTheme", std::string()) ||
                          s.raw.value("BackgroundColor", -1) != level_.raw.value("BackgroundColor", -1) ||
                          s.raw.value("BackgroundTheme", -1) != level_.raw.value("BackgroundTheme", -1);
    level_.tiles = s.tiles;
    level_.raw = s.raw;
    hiddenObjects_ = nlohmann::json::object();  // the snapshot holds every object; the style hides its own again
    hideNoArtObjects();
    level_.widthTiles = s.widthTiles;
    level_.heightTiles = s.heightTiles;
    if (resized || restyled) {
        applySettings();
        return;
    }
    pristineTiles_ = level_.tiles;
    display_ = GroundAutoTile::shape(level_, level_.raw.value("RandomSeed", 0), pipeCoveredGround_.empty() ? nullptr : &pipeCoveredGround_);
    objectsChanged();
}

void LevelViewer::applySettings() {
    level_.title = level_.raw.value("Title", std::string());
    resolveLegacyTheme(level_);
    level_.gameTheme = level_.raw.value("GameTheme", std::string());
    inheritMainSettings();  // a sub-stage without its own style / theme uses the main stage's
    auto bg = level_.raw.find("BackgroundColor");
    level_.backgroundColor = bg != level_.raw.end() && bg->is_number() ? bg->get<int>() : -1;
    const double camX = camX_, camY = camY_;
    refreshObjects(level_);
    setupLevel();
    setCamera(camX, camY);
}

// Grows or shrinks the level in whole pages. The bottom-left corner stays put (levels are built up from the ground),
// so rows are added or removed at the top and every object moves with the bottom. Placed by eye: the original
// editor's resize anchor is not traced.
void LevelViewer::resizeLevel(int pagesX, int pagesY) {
    mergeHiddenObjects();  // hidden objects move with the rest
    pagesX = std::clamp(pagesX, 1, 200);
    pagesY = std::clamp(pagesY, 1, 50);
    const int w = pagesX * Level::kPageTiles, h = pagesY * Level::kPageTiles;
    if (w == level_.widthTiles && h == level_.heightTiles) return;
    const int dy = h - level_.heightTiles;  // rows added at the top
    const std::vector<uint16_t> old = pristineTiles_.empty() ? level_.tiles : pristineTiles_;
    std::vector<uint16_t> tiles(static_cast<size_t>(w) * h, 0);
    for (int y = 0; y < level_.heightTiles; ++y)
        for (int x = 0; x < std::min(w, level_.widthTiles); ++x) {
            const int ny = y + dy;
            if (ny >= 0 && ny < h) tiles[static_cast<size_t>(ny) * w + x] = old[static_cast<size_t>(y) * level_.widthTiles + x];
        }
    const int oldW = level_.widthTiles;
    for (const char* group : {"MapObject", "Enemy", "EventObject", "Vehicle", "Helmet"}) {
        auto it = level_.raw.find(group);
        if (it == level_.raw.end() || !it->is_array()) continue;
        nlohmann::json kept = nlohmann::json::array();
        for (nlohmann::json o : *it) {
            const bool tiles = std::string(group) == "MapObject";
            const double y = o.value("Y", 0.0) + (tiles ? dy : dy * T);
            const double x = o.value("X", 0.0);
            if (y < 0 || x >= (tiles ? w : w * T)) continue;  // fell off the shrunk level
            if (tiles) o["Y"] = static_cast<int>(y);
            else o["Y"] = y;
            kept.push_back(std::move(o));
        }
        *it = std::move(kept);
    }
    for (const char* itemKey : {"Item", kEnemyBlockKey})  // items and the add-on enemy contents sit by cell index
    if (auto it = level_.raw.find(itemKey); it != level_.raw.end() && it->is_array()) {
        nlohmann::json kept = nlohmann::json::array();
        for (nlohmann::json o : *it) {
            const int idx = o.value("Index", -1);
            const int x = idx % oldW, y = idx / oldW + dy;
            if (idx < 0 || x >= w || y < 0 || y >= h) continue;
            o["Index"] = y * w + x;
            kept.push_back(std::move(o));
        }
        *it = std::move(kept);
    }
    level_.tiles = std::move(tiles);
    level_.widthTiles = w;
    level_.heightTiles = h;
    if (auto d = level_.raw.find("Design"); d != level_.raw.end() && d->is_object())  // the editor's test start (PlayBot)
        if (auto p = d->find("PlayBot"); p != d->end() && p->is_object() && p->contains("Y")) {
            (*p)["Y"] = std::clamp(p->value("Y", 0.0) + dy * T, static_cast<double>(T), static_cast<double>(h * T));
            (*p)["X"] = std::clamp(p->value("X", 0.0), static_cast<double>(T / 2), static_cast<double>(w * T - T / 2));
        }
    level_.raw["MaxPage"] = pagesX;
    level_.raw["MaxVerticalPage"] = pagesY;
    applySettings();
}

int LevelViewer::itemAt(int tx, int ty) const {
    auto it = level_.raw.find("Item");
    const int index = ty * level_.widthTiles + tx;
    if (it != level_.raw.end() && it->is_array())
        for (const auto& o : *it)
            if (o.is_object() && o.value("Index", -1) == index) return o.value("Type", 0);
    return enemyContentAt(tx, ty);  // no item: an enemy inside the block counts as its contents (editor)
}

bool LevelViewer::enemyCanHide(int type) {
    Enemy::Kind k;
    return enemyKind(type, k) && k != Enemy::Kind::Piranha;
}

int LevelViewer::enemyContentAt(int tx, int ty) const {
    auto it = level_.raw.find(kEnemyBlockKey);
    if (it == level_.raw.end() || !it->is_array()) return 0;
    const int index = ty * level_.widthTiles + tx;
    for (const auto& o : *it)
        if (o.is_object() && o.value("Index", -1) == index) return o.value("Type", 0);
    return 0;
}

// Items sit in a tile cell (Index = row * width + column), inside a block or floating like coins.
void LevelViewer::setItemAt(int tx, int ty, int type, int oursCostume) {
    if (tx < 0 || ty < 0 || tx >= level_.widthTiles || ty >= level_.heightTiles) return;
    const int index = ty * level_.widthTiles + tx;
    // An enemy for a ? / Brick / Hidden block goes to the add-on list; anything else to the original's "Item" list. Either way the
    // cell's old contents (item or enemy) are replaced.
    if (auto eb = level_.raw.find(kEnemyBlockKey); eb != level_.raw.end() && eb->is_array()) {
        for (size_t i = eb->size(); i-- > 0;)
            if ((*eb)[i].is_object() && (*eb)[i].value("Index", -1) == index) eb->erase(i);
        if (eb->empty()) level_.raw.erase(kEnemyBlockKey);  // never leave an empty add-on list in a level
    }
    if (type > 0 && enemyCanHide(type) && containerTile(level_.tileAt(tx, ty))) {
        if (auto it = level_.raw.find("Item"); it != level_.raw.end() && it->is_array())
            for (size_t i = it->size(); i-- > 0;)
                if ((*it)[i].is_object() && (*it)[i].value("Index", -1) == index) it->erase(i);
        nlohmann::json& eb = level_.raw[kEnemyBlockKey];
        if (!eb.is_array()) eb = nlohmann::json::array();
        eb.push_back({{"Index", index}, {"Type", type}});
        objectsChanged();
        return;
    }
    nlohmann::json& list = level_.raw["Item"];
    if (!list.is_array()) list = nlohmann::json::array();
    for (size_t i = list.size(); i-- > 0;)
        if (list[i].is_object() && list[i].value("Index", -1) == index) list.erase(i);
    if (type > 0) {
        nlohmann::json e = {{"Index", index}, {"Type", type}};
        if (type == costume::kMysteryType && costume::isOurs(oursCostume)) e["MVRCostume"] = oursCostume;
        list.push_back(std::move(e));
    }
    objectsChanged();
}

int LevelViewer::itemCostumeAt(int tx, int ty) const {
    auto it = level_.raw.find("Item");
    if (it == level_.raw.end() || !it->is_array()) return -1;
    const int index = ty * level_.widthTiles + tx;
    for (const auto& o : *it)
        if (o.is_object() && o.value("Index", -1) == index) {
            if (const int ours = costume::itemCostumeOf(o); ours >= 0) return ours;
            return costume::specificCostume(o.value("Type", 0));
        }
    return -1;
}

std::vector<std::string> LevelViewer::themeNames() const {
    std::vector<std::string> names = catalog_.themes(level_.gameTheme);
    if (names.empty()) names = {"Overworld", "Underground", "Castle", "Underwater"};
    return names;
}

// A sheet's picture for the open theme: <prefix><theme or inherited theme>, <prefix>Overworld, the sheet's own image,
// per folder group (TextureCache::findThemed). Cached per prefix.
SDL_Texture* LevelViewer::themedTexture(const std::string& prefix, const SpriteSheet* sheet) {
    auto it = themedImages_.find(prefix);
    if (it == themedImages_.end()) {
        TextureCache::Found f = textures_->findThemed(prefix, theme_.suffixes(prefix), sheet ? sheet->image : prefix);
        it = themedImages_.emplace(prefix, f).first;
    }
    return it->second.image.empty() ? nullptr : textures_->get(it->second.image);
}

void LevelViewer::addPreviewItem(Item::Kind kind, int tx, int ty, int ticks, int type) {
    items_.emplace_back(kind, tx, ty);
    if (type) items_.back().setType(type);
    for (int i = 0; i < ticks; ++i) items_.back().tick([this](int x, int y) { return collisionAt(x, y); }, stageGravity_);
}

LevelViewer::ThemeReport LevelViewer::themeReport() {
    ThemeReport r;
    r.style = catalog_.real(level_.gameTheme, level_.theme).style;  // the style folder that draws it
    r.theme = theme_.name;
    r.known = theme_.known || legacyStyle();
    r.legacy = legacyStyle();
    r.tile = tileLookup_;
    r.bgColor = theme_.bgColor;
    r.bgColorName = theme_.bgColorName;
    r.bgColorKnown = theme_.bgColorKnown;
    r.environment = theme_.environment;
    for (const auto& l : backdrop_.layers()) {
        if (textures_->exists(l.imageName)) r.layersFound.push_back(l.imageName);
        else r.layersMissing.push_back(l.imageName);
    }
    for (const auto& name : backdrop_.missingLayers()) {
        r.layersMissing.push_back(name);
    }
    r.decorations = backdrop_.shownCount();  // the ones showing now (ground under them, not off / hidden)
    for (const char* p : {"Enemy", "Item", "Effect", "MapObject", "Hud", "Helmet"}) {
        const SpriteSheet* sheet = objectSheet(p);
        if (!sheet) { r.sheets.push_back({p, {}, false}); continue; }
        themedTexture(p, sheet);
        r.sheets.push_back({p, themedImages_[p], true});
    }
    r.hdTextures = textures_->hdCount();
    return r;
}

std::vector<std::string> LevelViewer::styleNames() const { return catalog_.styles(); }

void LevelViewer::newLevel(const std::string& name, bool ourLevel) {
    scenery_ = false;
    missingPack_.clear();
    missingStandIn_.clear();
    missingNoted_ = false;
    Level lv;
    lv.widthTiles = 16 * Level::kPageTiles;
    lv.heightTiles = Level::kPageTiles;
    lv.tiles.assign(static_cast<size_t>(lv.widthTiles) * lv.heightTiles, 0);
    for (int y = lv.heightTiles - 3; y < lv.heightTiles; ++y)  // ground: the top ground row is levelHeight-3
        for (int x = 0; x < lv.widthTiles; ++x) lv.tiles[static_cast<size_t>(y) * lv.widthTiles + x] = GroundAutoTile::kGround;
    lv.gameTheme = level_.gameTheme.empty() ? "SMB" : level_.gameTheme;
    lv.theme = "Overworld";
    lv.title = name;
    lv.raw = {{"Version", "Neoarc's Mario Map v2.4"}, {"Title", name}, {"Creator", ""}, {"GameTheme", lv.gameTheme},
              {"Theme", lv.theme}, {"MaxPage", 16}, {"MaxVerticalPage", 1}, {"Time", 300},
              {"MapObject", nlohmann::json::array({{{"Type", 1003}, {"X", 3}, {"Y", lv.heightTiles - 4}}})}};
    lv.legacyAbilityDefault = ourLevel;  // documentForSave writes the key on the first save
    level_ = std::move(lv);
    takeSubStages();
    refreshObjects(level_);
    // A new level is not a file yet: it joins the list when the editor saves it.
    newName_ = name;
    origStyle_ = nullptr;
    setupLevel();
    setCamera(0, 1e9);
}

void LevelViewer::editTile(int tx, int ty, uint16_t id) {
    if (tx < 0 || ty < 0 || tx >= level_.widthTiles || ty >= level_.heightTiles) return;
    const size_t i = static_cast<size_t>(ty) * level_.widthTiles + tx;
    if (level_.tiles[i] == id) return;
    level_.tiles[i] = id;
    pristineTiles_ = level_.tiles;
    display_ = GroundAutoTile::shape(level_, level_.raw.value("RandomSeed", 0), pipeCoveredGround_.empty() ? nullptr : &pipeCoveredGround_);
    slopeShapeTick_ = ~0ull;
}

void LevelViewer::setCamera(double x, double y, bool pad) {
    const double vw = screenLayout().worldW, vh = screenLayout().worldH;
    const double maxX = std::max(0.0, level_.widthTiles * T - vw);
    const double fit = level_.heightTiles * T - vh;
    const double maxY = std::max(0.0, fit) + 16;
    if (!playing_ && pad) {
        // Editor (#51): allow scrolling past all 4 level edges so docked side/bottom UI panels never hide the level.
        const double padX = vw * 0.45, padY = vh * 0.45;
        camX_ = prevCamX_ = std::clamp(x, -padX, maxX + padX);
        camStepX_ = 0;
        // y >= 1e8 means "the bottom" (new level / sub-stage, where stages are built from): the real bottom, not the padding.
        camY_ = prevCamY_ = y >= 1e8 ? maxY : std::clamp(y, std::min(-32.0, fit - 16) - padY, maxY + padY);
        return;
    }
    camX_ = prevCamX_ = std::clamp(x, 0.0, maxX);
    camStepX_ = 0;
    camY_ = prevCamY_ = std::clamp(y, std::min(-32.0, fit - 16), maxY);
}

void LevelViewer::startPlaytest(float feetX, float feetY) {
    ++levelGeneration_;
    firstFinisher_ = 0;
    playing_ = true;
    scenery_ = false;
    goal_ = Goal::None;
    goalCd_ = {};
    resetDoors();
    findSpawn();
    if (feetX >= 0) {  // the editor's "Start test" begins at the PlayBot position
        spawnX_ = feetX;
        spawnY_ = feetY;
    }
    poolPick_ = -1;  // each test is a new play
    entrancePending_ = false;  // the editor's test starts where it was asked to (ours)
    respawn();
}

void LevelViewer::stopPlaytest() {
    playing_ = false;
    scenery_ = false;
    input_ = {};
    resetDoors();
    findSpawn();
    respawn();  // restores the tiles as edited (blocks hit during the test come back)
    playing_ = false;
}

void LevelViewer::editTiles(const std::vector<std::array<int, 3>>& edits) {
    bool any = false;
    for (const auto& [tx, ty, id] : edits) {
        if (tx < 0 || ty < 0 || tx >= level_.widthTiles || ty >= level_.heightTiles) continue;
        level_.tiles[static_cast<size_t>(ty) * level_.widthTiles + tx] = static_cast<uint16_t>(id);
        any = true;
    }
    if (!any) return;
    pristineTiles_ = level_.tiles;
    display_ = GroundAutoTile::shape(level_, level_.raw.value("RandomSeed", 0), pipeCoveredGround_.empty() ? nullptr : &pipeCoveredGround_);
}

void LevelViewer::saveLevelAs(const std::string& path, bool refreshBackup) {
    // The main stage with every sub-stage (the open one as edited), LevelViewerStages.cpp.
    const nlohmann::json doc = documentForSave();
    const std::vector<uint8_t> bytes = encodeBJson(doc);
    // tmp + flush + rename (Vfs.h): a kill mid-save never leaves an empty or half-written level; the previous readable
    // copy stays as "<path>.bak" and loadLevel opens it if the file is ever damaged.
    if (!vfs::writeFileSafe(path, bytes.data(), bytes.size(), [](std::string_view s) { return levelBytesReadable(s.data(), s.size()); },
                            {}, refreshBackup))
        throw std::runtime_error("cannot write " + path);
}

void LevelViewer::saveLevelJson(const std::string& path) {
    const nlohmann::json doc = documentForSave();
    std::ofstream out(path, std::ios::binary);
    if (!out) throw std::runtime_error("cannot write " + path);
    out << doc.dump(1) << "\n";
    if (!out) throw std::runtime_error("write failed: " + path);
}

nlohmann::json LevelViewer::documentForSave() const {
    nlohmann::json doc = documentJson();
    // Every save carries the key (the original editor always writes it [I]): a stage without one gets the value it plays
    // with (0 for a key-less original, the pre-Beta 6 default for ours), so it never changes meaning later. [ours]
    if (doc.is_object() && !ability::read(doc)) doc["AbilityFlag"] = stageDefaultFlags();
    // A level opened as an old style (SMWE, SMB2v3, ...) is shown under the merged style; if the style and theme were
    // not changed, the file keeps its original values so the original game still opens it.
    if (!origStyle_.is_null() && doc.value("GameTheme", std::string()) == shownStyle_ &&
        doc.value("Theme", nlohmann::json()) == nlohmann::json(shownTheme_)) {
        doc["GameTheme"] = origStyle_;
        if (origTheme_.is_null()) doc.erase("Theme");
        else doc["Theme"] = origTheme_;
    }
    return doc;
}

// The slope sheet of the open theme's tile image, cached by (style, tile image).
SDL_Texture* LevelViewer::slopeTexture() {
    if (texturesResets_ != gRenderResets) reloadStyleTextures();  // (the editor asks before render)
    const std::string& styleName = shownStyle_.empty() ? level_.gameTheme : shownStyle_;
    if (!textures_ || styleName.empty() || theme_.tileImage.empty()) return nullptr;
    if (slopeSheetStyle_ != styleName || slopeSheetImage_ != theme_.tileImage || slopeSheetGen_ != texturesGen_) {
        slopeSheetGen_ = texturesGen_;  // (the sheet lives in textures_: a replaced cache freed it)
        slopeSheetStyle_ = styleName;
        slopeSheetImage_ = theme_.tileImage;
        slopeSheetTex_ = textures_->slopeSheet(styleName + "__" + theme_.tileImage, theme_.tileImage);
    }
    return slopeSheetTex_;
}

// Under a slope the top layer (grass, snow...) runs on into the cell below: the spill row of the slope sheet.
void LevelViewer::drawSlopeSpill(int slopeIdx, int x, int y) {
    SDL_Texture* ov = slopeTexture();
    if (!ov) return;
    int sw = 0, sh = 0;
    textureSize(ov, &sw, &sh);
    if (sh < 2 * T || slopeIdx < 0 || slopeIdx >= 6) return;  // hand-made sheets may have no spill row
    SDL_Rect s{slopeIdx * T, T, T, T};
    SDL_Rect d{x, y, T, T};
    drawTexture(renderer_, ov, &s, &d);
}

bool LevelViewer::drawDerivedMarimba(int id, const SDL_Rect& dst) {
    if (id != 256 || !textures_ || theme_.tileImage.empty()) return false;
    static const char* const kHd[] = {"NSMBU", "NSMBWii", "NSMBR", "NSMB"};
    const std::string style = catalog_.real(level_.gameTheme, level_.theme).style;
    if (std::find_if(std::begin(kHd), std::end(kHd), [&](const char* s) { return style == s; }) == std::end(kHd)) return false;
    SDL_Texture* sheet = nullptr;
    SDL_Rect src{(168 % 16) * T, (168 / 16) * T, T, T};
    if (style == "NSMBWii") {
        // NSMBWii has no Music Block: its cell 168 is the red-white checker block in every Tile sheet (v7.8 and
        // Classic 2019, 1x and @2x; checked for row 3), so the Marimba drew as a checker. The sibling HD style's Music
        // Block instead (fallbackTile's chain: NSMBU first).
        if (!fallbackTile(168, sheet, src)) return false;
    } else {
        if (!textures_->tileHasArt(theme_.tileImage, 168)) return false;
        sheet = textures_->get(theme_.tileImage);
    }
    if (!sheet) return false;
    // Anthony, ship 67: "still 8-bit" in NSMBWii. No HD Marimba Block exists in any data folder (the only Marimba art is
    // Demo 2.1's 8-bit tile 256 and the 1x v7.25 ASMB / SMBS sheets), so the HD Music Block is recoloured (multiplied:
    // its peach face turns red-orange, the black note stays black). Any tint already on the sheet is kept; the @2x
    // partner takes the tint too (TextureCache pick; before, NSMBU drew a plain Music Block).
    Uint8 r0 = 255, g0 = 255, b0 = 255;
    SDL_GetTextureColorMod(sheet, &r0, &g0, &b0);
    SDL_SetTextureColorMod(sheet, static_cast<Uint8>(r0 * 255 / 255), static_cast<Uint8>(g0 * 80 / 255), static_cast<Uint8>(b0 * 40 / 255));
    drawTexture(renderer_, sheet, &src, &dst);
    SDL_SetTextureColorMod(sheet, r0, g0, b0);
    return true;
}

bool LevelViewer::fallbackTile(int id, SDL_Texture*& tex, SDL_Rect& src) {
    if (texturesResets_ != gRenderResets) reloadStyleTextures();  // (the editor asks before render)
    if (id <= 0 || !renderer_) return false;
    const std::string style = catalog_.real(level_.gameTheme, level_.theme).style;
    const std::string key = style + "|" + theme_.tileImage;
    if (key != tileFallbackKey_) {  // the chain for this style and sheet
        tileFallbackKey_ = key;
        tileFallbacks_.clear();
        tileFallbackHit_.clear();
        std::vector<std::string> names{theme_.tileImage};
        if (theme_.tileImage != "TileOverworld") names.push_back("TileOverworld");
        auto source = [&](const std::vector<std::string>& dirs) {
            if (dirs.empty()) return;
            TileFallbackSource s;
            s.cache = std::make_unique<TextureCache>(renderer_);
            s.cache->setHd(hdTextures_);
            s.cache->setSearchPaths(dirs);
            s.names = names;
            tileFallbacks_.push_back(std::move(s));
        };
        static const char* const kHd[] = {"NSMBU", "NSMBWii", "NSMBR", "NSMB"};
        const bool hd = std::find_if(std::begin(kHd), std::end(kHd), [&](const char* s) { return style == s; }) != std::end(kHd);
        if (hd)
            for (const char* sibling : kHd) {
                if (style == sibling) continue;
                std::vector<std::string> dirs;
                for (const std::string& root : dataDirs_) {
                    const fs::path d = fs::path(root) / "Resources" / "GameThemes" / sibling / "Sprite";
                    if (vfs::exists(d)) dirs.push_back(d.string());
                }
                source(dirs);
            }
        std::vector<std::string> shared;
        for (const std::string& root : dataDirs_) {
            const fs::path d = fs::path(root) / "Resources" / "Sprite";
            if (vfs::exists(d)) shared.push_back(d.string());
        }
        source(shared);
    }
    auto hit = tileFallbackHit_.find(id);
    if (hit == tileFallbackHit_.end()) {
        std::pair<int, std::string> found{-1, std::string()};
        for (size_t i = 0; i < tileFallbacks_.size() && found.first < 0; ++i)
            for (const std::string& name : tileFallbacks_[i].names)
                if (tileFallbacks_[i].cache->exists(name) && tileFallbacks_[i].cache->tileHasArt(name, id)) {
                    found = {static_cast<int>(i), name};
                    break;
                }
        hit = tileFallbackHit_.emplace(id, found).first;
    }
    if (hit->second.first < 0) return false;
    tex = tileFallbacks_[static_cast<size_t>(hit->second.first)].cache->get(hit->second.second);
    src = {(id % 16) * T, (id / 16) * T, T, T};
    return tex != nullptr;
}

bool LevelViewer::drawTile(uint16_t id, int x, int y) {
    // The logical ground tile has no picture of its own: show a ground-top shape from the level (a ground tile with
    // ground left and right and none above), else the first drawn ground shape.
    // Slopes (our own, Inferred): the ground-top picture cut (shaved) along the slope's diagonal, not stretched: the SMM2 SMB1-style look. No theme sheet we have has slope art, so every style uses this fallback.
    const uint16_t slopeId = id;
    const bool slope = isSlopeTile(id);
    if (id == GroundAutoTile::kGround || slope) {
        if (slopeShapeTick_ != tick_ || slopeShapeLevel_ != &level_.tiles) {
            slopeShapeTick_ = tick_;
            slopeShapeLevel_ = &level_.tiles;
            uint16_t shape = 184;
            for (int ty = 1; ty < level_.heightTiles && shape == 184; ++ty)
                for (int tx = 1; tx + 1 < level_.widthTiles; ++tx) {
                    const size_t i = static_cast<size_t>(ty) * level_.widthTiles + tx;
                    if (level_.tiles[i] == GroundAutoTile::kGround && level_.tiles[i - 1] == GroundAutoTile::kGround &&
                        level_.tiles[i + 1] == GroundAutoTile::kGround && level_.tiles[i - level_.widthTiles] != GroundAutoTile::kGround) {
                        shape = display_[i];
                        break;
                    }
                }
            slopeShape_ = shape;
        }
        id = slopeShape_;
    }
    SDL_Texture* sheet = textures_ ? textures_->get(theme_.tileImage) : nullptr;
    if (!sheet) return false;
    int sheetW = 0, sheetH = 0;
    textureSize(sheet, &sheetW, &sheetH);  // file pixels (a sheet over the GPU limit is stored smaller; row 41)
    const int perRow = std::max(1, sheetW / T);
    if (id >= perRow * (sheetH / T) || (noteKind(id) != NoteKind::None && !textures_->tileHasArt(theme_.tileImage, id))) {
        // Not in this sheet: the fallback chain's picture, so the palette icon is what the level draws (Marimba Block 256).
        if (drawDerivedMarimba(id, SDL_Rect{x, y, T, T})) return true;  // NSMB family: its own Music Block, recoloured
        SDL_Texture* ft = nullptr;
        SDL_Rect fsrc{};
        if (!fallbackTile(id, ft, fsrc)) return false;
        const SDL_Rect fdst{x, y, T, T};
        drawTexture(renderer_, ft, &fsrc, &fdst);
        return true;
    }
    SDL_Rect src{(id % perRow) * T, (id / perRow) * T, T, T};
    SDL_Rect dst{x, y, T, T};
    if (slope) {
        // The slope sheet generated from this theme's own ground tiles (engine/assets/SlopeArt; or hand-made art for the
        // theme, TextureCache::slopeSheet): row 0 holds the six slopes.
        if (SDL_Texture* ov = slopeTexture()) {
            const int idx = static_cast<int>(slopeId) - 768;
            if (idx >= 0 && idx < 6) {
                SDL_Rect s{idx * T, 0, T, T};
                SDL_Rect d{x, y, T, T};
                drawTexture(renderer_, ov, &s, &d);
                return true;
            }
        }
        int l = 0, r = 0;
        slopeHeights(tileCollision(slopeId), l, r);
        // Shear, not crop (ours; fixed after SMB1 was the only style that read well): the source tile's top row follows
        // the slope surface, and the rows below it fill the body. Cropping instead removed the top edge, so the slope
        // showed the tile's flat interior at the surface and looked like a cut block in every style with a bevel or
        // grass cap.
        for (int c = 0; c < T; ++c) {
            const int h = l + static_cast<int>((r - l) * (c + 0.5f) / T);
            if (h >= T) continue;
            SDL_Rect s{src.x + c, src.y, 1, T - h};  // top row anchored at the surface
            SDL_Rect d{x + c, y + h, 1, T - h};
            drawTexture(renderer_, sheet, &s, &d);
        }
        return true;
    }
    drawTexture(renderer_, sheet, &src, &dst);
    return true;
}

int LevelViewer::tileSheetCount() {
    SDL_Texture* sheet = textures_ ? textures_->get(theme_.tileImage) : nullptr;
    if (!sheet) return 0;
    int w = 0, h = 0;
    textureSize(sheet, &w, &h);
    return (w / T) * (h / T);
}

size_t LevelViewer::addLevelFile(const std::string& path) {
    for (size_t i = 0; i < levelFiles_.size(); ++i)
        if (levelFiles_[i] == path) return i;
    levelFiles_.push_back(path);
    levelRoots_.push_back(0);
    return levelFiles_.size() - 1;
}

std::string LevelViewer::currentFile() const {
    return newName_.empty() && current_ < levelFiles_.size() ? levelFiles_[current_] : std::string();
}

void LevelViewer::setCurrentFile(size_t index) {
    if (index >= levelFiles_.size()) return;
    current_ = index;
    newName_.clear();
}

std::string LevelViewer::worldTitle() const {
    const std::string credited = levelFiles_.empty() || current_ >= levelFiles_.size() ? std::string() : creditedTitle(levelFiles_[current_]);
    return displayNameFor(worldName(), !credited.empty() ? credited : level_.title);
}

std::string LevelViewer::worldName() const {
    if (!newName_.empty()) return newName_;
    return levelFiles_.empty() ? std::string() : fs::path(levelFiles_[current_]).stem().string();
}

std::string LevelViewer::hudWorldName() const {
    // What the original prints after "WORLD" is the stage's Name string, not a parsed number: Mario78 HUD (_global.c @00549c..) prints
    // `local_44 + 0x34c` of the root stage; Stage + 0x34c is the "Name = %s" of Stage::EnsureReadyToPlay's log lines, and NextStageName
    // refers to these names (file names without the extension); the Title is a separate field (+0x360). Demo 2.1 prints " %s" of the same
    // kind of name string [I for Demo]. So: the level's file name without the extension, cut to its slot by Hud::fit.
    // Ours: the " [thread id]" our Discord download adds to the file name is not part of the name.
    std::string n = worldName();
    if (n.size() > 3 && n.back() == ']') {
        const size_t b = n.rfind(" [");
        bool digits = b != std::string::npos && b + 2 < n.size() - 1;
        for (size_t i = b + 2; digits && i + 1 < n.size(); ++i) digits = std::isdigit(static_cast<unsigned char>(n[i])) != 0;
        if (digits) n.erase(b);
    }
    while (!n.empty() && n.back() == ' ') n.pop_back();
    return n;
}

void LevelViewer::handleEvent(const SDL_Event& e) {
    if (e.type == SDL_MOUSEBUTTONDOWN && e.button.button == SDL_BUTTON_LEFT && dialogueBlocking()) {  // a click / tap (editor test)
        dlgClick_ = true;
        return;
    }
    if (e.type != SDL_KEYDOWN && e.type != SDL_KEYUP) return;
    const bool down = e.type == SDL_KEYDOWN;
    switch (e.key.keysym.sym) {
        case SDLK_LEFT: input_.left = down; scrollX_ = down ? -1 : (scrollX_ < 0 ? 0 : scrollX_); break;
        case SDLK_RIGHT: input_.right = down; scrollX_ = down ? 1 : (scrollX_ > 0 ? 0 : scrollX_); break;
        case SDLK_UP: input_.up = down; scrollY_ = down ? -1 : 0; break;
        case SDLK_DOWN: input_.down = down; scrollY_ = down ? 1 : 0; break;
        case SDLK_z: case SDLK_SPACE: input_.jump = down; break;
        case SDLK_x: case SDLK_LSHIFT: case SDLK_RSHIFT: input_.run = down; break;
        case SDLK_a: input_.item = down; break;  // item box release (card 0x20); the readme's "A item" key
        case SDLK_s: input_.spin = down; break;  // dedicated spin button (Spin Jump / Air Spin)
        case SDLK_TAB: if (down) playing_ = !playing_; break;
        case SDLK_r: if (down) respawn(); break;
        case SDLK_F3: if (down) showHitboxes_ = !showHitboxes_; break;  // Show hitboxes (Options > Show hitboxes is the saved setting)
        case SDLK_PAGEDOWN: if (down && !levelFiles_.empty()) openLevel((current_ + 1) % levelFiles_.size()); break;
        case SDLK_PAGEUP: if (down && !levelFiles_.empty()) openLevel((current_ + levelFiles_.size() - 1) % levelFiles_.size()); break;
        default: break;
    }
}

// The original's stage camera (game/states/StageCamera.h): dead zone, 1/8 easing, auto-scroll, CameraStop, clamps.
// snap = start of a stage / respawn (no easing).
// Parity exception (Anthony, 2026-12-07): horizontally both modes use our look-ahead (Mario behind the middle, room ahead),
// not the original's trailing dead zone; each mode's vertical follow is unchanged. See StageCamera.h.
bool LevelViewer::classicForwardStyle(const std::string& style) {
    return style == "SMB" || style == "SMB1E" || style == "SMBLL" || style == "ASMB";  // ASMB (v7.25, base SMB): inferred
}

void LevelViewer::followCamera(bool snap) {
    StageCamera c;
    c.viewW = screenLayout().worldW;
    c.viewH = screenLayout().worldH;
    c.levelW = level_.widthTiles * T;
    c.levelH = level_.heightTiles * T;
    const nlohmann::json& j = level_.raw;
    auto flag = [&](const char* k) { auto it = j.find(k); return it == j.end() || !it->is_boolean() || it->get<bool>(); };
    c.canGoBack = flag("CanGoBack");
    c.canGoDown = flag("CanGoDown");
    c.autoScroll = j.value("AutoScroll", 0);
    c.customX = j.value("AutoScrollXSpeed", 0.0);
    c.customY = j.value("AutoScrollYSpeed", 0.0);
    autoScrollRight_ = c.scrollsRight();
    for (const PlacedObject& o : level_.objects)  // MapObjectCameraStop: right edge = its tile X * 16 [C]
        if (o.group == "MapObject" && o.type == 1011) { c.stopX = o.x * T; break; }
    c.x = camX_;
    c.y = camY_;
    const double prevFollowX = camX_;  // the view before this tick's follow (the wall stop never pushes it back past this)
    if (cameraMode_ == StageCamera::Revival) {
        c.forwardOnly = classicForwardStyle(styleName());
        c.catchV = revival_.catchV;
        c.lookDir = revival_.lookDir;
        c.anchorY = revival_.anchorY;
        c.lead = revival_.lead;
        {  // SMB3 family: Mario 3's vertical scroll (StageCamera::smb3Vertical); other styles keep following each landing height
            const std::string& st = styleName();
            c.smb3Vertical = st == "SMB3" || st == "SMB3E" || st == "SMB3v3" || st == "SMA4";
        }
        if (snap) c.startRevival(player_.x(), player_.y(), player_.facing());
        else c.followRevival(player_.x(), player_.y(), player_.vx(), player_.onGround(), legacyFallCamera_ ? 0.0f : player_.vy());
        revival_ = c;
    } else {
        // Original mode: the original's vertical follow, our horizontal look-ahead (parity exception, StageCamera.h).
        c.lookDir = revival_.lookDir;
        c.lead = revival_.lead;
        if (snap) c.startLookAhead(player_.x(), player_.y(), player_.facing());
        else c.followLookAhead(player_.x(), player_.y(), player_.vx());
        revival_.lookDir = c.lookDir;
        revival_.lead = c.lead;
    }
    camX_ = c.x;
    camY_ = c.y;
    // Wall stop (ours, b6 #30, StageCamera::wallStopX): a solid column from the top to the bottom of the view stops the scroll
    // like Mario Maker's: the view eases up to it like the follow, never jumps and never moves backwards (CanGoBack holds); a
    // column that turns solid behind the view's edge does not pull it back. The game camera is the Revival one (menus21
    // drops the Camera option); this runs after whichever follow ran, not while the stage auto-scrolls; vertical untouched.
    if (playing_) {
        double sx = 0, sy = 0;
        c.autoSpeed(sx, sy);
        if (sx == 0 && sy == 0) {
            const int rowTop = std::max(0, static_cast<int>(std::floor(camY_ / T)));
            const int rowBottom = std::min(level_.heightTiles - 1, static_cast<int>(std::floor((camY_ + c.viewH - 1) / T)));
            const double wx = StageCamera::wallStopX(prevFollowX, camX_, c.viewW, player_.x(), rowTop, rowBottom, level_.widthTiles, T,
                                                     [&](int tx, int ty) { return collisionAt(tx, ty) == TileCollision::Solid; }, snap,
                                                     camStepX_);
            camX_ = std::clamp(wx, 0.0, c.maxX());
        }
    }
    // Camera Boundary (6053, CameraBoundary [C]; lock rule [guess], GizmosBatch4.h): until it unlocks, the view does not
    // scroll past it in its Direction. Unlock: Mario touches it (2), or any (0) / all (1) of the solid tiles inside it at the
    // start are gone; a boundary with no such tiles is open.
    if (playing_)
        for (StageGizmo& g : b3_.gizmos) {
            if (!g.active || g.type != 6053) continue;
            if (!g.unlocked && g.passedBy(player_.x(), player_.y() - player_.height() * 0.5f)) g.unlocked = true;
            if (!g.unlocked) {
                if (g.unlockCond == 2) {
                    const float hw = player_.halfWidth();
                    g.unlocked = g.touches(player_.x() - hw, player_.y() - player_.height(), player_.x() + hw, player_.y());
                } else {
                    if (!g.blocksScanned) {
                        g.blocksScanned = true;
                        for (int ty = static_cast<int>(g.top()) / T; ty * T < g.bottom(); ++ty)
                            for (int tx = static_cast<int>(g.left()) / T; tx * T < g.right(); ++tx)
                                if (level_.tileAt(tx, ty)) g.blocks.emplace_back(tx, ty);
                    }
                    int gone = 0;
                    for (const auto& [tx, ty] : g.blocks) gone += level_.tileAt(tx, ty) ? 0 : 1;
                    g.unlocked = g.blocks.empty() || (g.unlockCond == 0 ? gone > 0 : gone == static_cast<int>(g.blocks.size()));
                }
            }
            g.lockCamera(camX_, camY_, c.viewW, c.viewH, player_.x(), player_.y());
        }
    camStepX_ = snap ? 0.0 : camX_ - prevFollowX;  // the wall stop's braking starts from this next tick
}

// Auto-scroll push (ours, [guess]): while the view scrolls right, Mario is carried along at its left edge. If a solid
// tile blocks him at that edge he is crushed (a lethal hit, as lava and pits are).
void LevelViewer::pushByAutoScroll() {
    if (!playing_ || !autoScrollRight_ || dyingTicks_ > 0 || pipeEnterTicks_ > 0 || pipeExitTicks_ > 0 || goal_ != Goal::None) return;
    const float hw = player_.halfWidth(), feetY = player_.y(), feetX = player_.x();
    const float nx = static_cast<float>(StageCamera::pushX(feetX, hw, camX_));
    if (nx == feetX) return;
    const int left = static_cast<int>(std::floor((nx - hw) / T)), right = static_cast<int>(std::floor((nx + hw - 1) / T));
    const int top = static_cast<int>(std::floor((feetY - player_.height()) / T)), bottom = static_cast<int>(std::floor((feetY - 1) / T));
    for (int ty = top; ty <= bottom; ++ty)
        for (int tx = left; tx <= right; ++tx)
            if (collisionAt(tx, ty) == TileCollision::Solid) {
                hurtPlayer(true);
                return;
            }
    player_.setFeetX(nx);
}

const std::vector<SolidBox>* LevelViewer::crateBoxes() {
    crateBoxes_.clear();
    for (const StageGizmo& g : b3_.gizmos)
        if (StageGizmo::isCrate(g)) crateBoxes_.push_back(g.solidBox());
    return crateBoxes_.empty() ? nullptr : &crateBoxes_;
}

void LevelViewer::turnWalkersAcrossKinds() {
    // One body per enemy, list by list; the same order is used to hand the turns back.
    std::vector<WalkerBody>& b = walkerBodies_;
    b.clear();
    for (const Enemy& e : enemies_) b.push_back({e.x(), e.y(), e.halfWidth(), e.height(), e.vx(), e.bumpable(), e.turnsOnEnemies(), false});
    for (const RexEnemy& r : b3_.rexes)
        b.push_back({r.x(), r.y(), r.bodyHalfWidth(), r.bodyHeight(), r.vx(), !r.defeated(), !r.defeated(), false});
    for (const VariantEnemy& v : b3_.variants)  // Goombrat / Goombud walk; the piranhas are not bodies (slot 0x454 no) [C]
        b.push_back({v.x, v.y, v.halfWidth(), v.boxHeight(), v.faceLeft() ? -v.walkSpeed() : v.walkSpeed(), v.walking(), v.walking(), false});
    // Bodies only (they do not turn here): Chargin' Chuck charges at Mario; Pokey has its own slot 0x498 (FUN_004a8a90) [C].
    for (const ChargingChuck& ch : b3_.chucks) b.push_back({ch.x(), ch.y(), 12.0f, 26.0f, 0.0f, !ch.defeated(), false, false});
    for (const PokeyEnemy& p : b3_.pokeys)
        b.push_back({p.x(), p.y(), 8.0f, p.segments() * PokeyEnemy::kSegmentHeight, 0.0f, !p.defeated(), false, false});
    decideWalkerTurns(b);
    size_t i = 0;
    for (Enemy& e : enemies_) if (b[i++].turn) e.turnFromEnemy();
    for (RexEnemy& r : b3_.rexes) if (b[i++].turn) r.turnFromEnemy();
    for (VariantEnemy& v : b3_.variants) if (b[i++].turn) v.turnFromEnemy();
}

void LevelViewer::updateEnemies() {
    auto collide = [this](int tx, int ty) {
        for (const auto& es : b3_.enemyStops)
            if (es.contains(tx, ty)) return TileCollision::Solid;
        return collisionFor(tx, ty, kMoverEnemy);  // a Custom Block's CollideWith: the enemy bit
    };
    std::set<const Enemy*> wokeThisTick;
    // Wake enemies inside the Demo 2.1 object window: the view widened by 128 px left, 32 right, 256 up and 128 down
    // (FUN_00588d40, ENT-006; constants 0x00c32900 = 128, 0x00c32888 = 32, 0x00c32950 = 256 [C]).
    {
        const ScreenLayout& sl = screenLayout();
        for (Enemy& e : enemies_)
            if (!e.active() && e.x() > camX_ - 128.0f && e.x() < camX_ + sl.worldW + 32.0f && e.y() > camY_ - 256.0f &&
                e.y() < camY_ + sl.worldH + 128.0f) {
                e.activate(player_.x());
                if (e.x() >= camX_ + sl.worldW) wokeThisTick.insert(&e);  // woken past the right edge: 2.1 first moves it next tick [I: draw check, Classic 3-3, 8-1 and 5 more]
            }
    }
    const std::vector<SolidBox>* crates = crateBoxes();  // crates are solid to enemies (TileCollision.h SolidBox) [C 2.1]
    for (Enemy& e : enemies_) {
        if (wokeThisTick.count(&e)) continue;
        e.tick(collide, stageGravity_, player_.x(), player_.y(), crates);
        // Ice-frozen enemy (Ice Ball) floats in water like the Demo 2.1 FrozenIce block (Enemy::floatFrozen). Water is
        // tested at the block's middle [I]. Only the ice freeze: the Stopwatch freeze never calls Enemy::freeze.
        if (e.frozen()) e.floatFrozen(objectInWater(e.x(), e.y() - e.height() * 0.5f), stageGravity_, collide, floatRand());
        // A sliding shell bumps a block / wall: bounce + "HitBlock" (the original's whole rule: v5.22 Turtle::vfunction46 case
        // 0x37, v7.8 Turtle::vfunction155 / 116 only hit enemies; no shell path breaks or opens a block [C]). Ours, Anthony's
        // SMB3 rule (2026-12-02): the shell also hits the block it slid into, as a head bump would: a brick with contents
        // gives them (coins count for Mario) and turns used, an empty brick breaks, ? blocks pop their item, note and
        // on / off blocks trigger. Plain ground just bounces.
        if (e.takeWallBump()) {
            const int tx = e.wallTx(), ty = e.wallTy();
            const uint16_t id = level_.tileAt(tx, ty);
            const bool block = id == 1 || id == 2 || id == 0xB0 || id == 152 || noteKind(id) != NoteKind::None || custom_.def(id) != nullptr;
            if (block && tx >= 0 && ty >= 0 && tx < level_.widthTiles && ty < level_.heightTiles) hitBlock(tx, ty, true);
            else playSE("HitBlock");
        }
        // A thrown ice block that hit a wall breaks: "FrozenBlockBreak", the enemy inside is defeated (Enemy.h freeze).
        if (e.takeIceBreak()) {
            e.knockAway(e.x() - static_cast<float>(e.iceBreakDir()));  // on, the way it flew (vx is 0 by now)
            score_ += 200;
            playSE("FrozenBlockBreak");
        }
    }
    // Walkers that meet another enemy ahead turn around, whatever list the other one is in (Enemy.h turnsOnEnemies;
    // Demo 2.1 slot 0x498 FUN_00568f30 / FUN_0056c470 [C]).
    turnWalkersAcrossKinds();

    // A thrown ice block breaks on the first enemy it hits and knocks it out (7.8 FrozenIce::vfunction153 / 155 [C 7.8]).
    for (Enemy& s : enemies_) {
        if (!s.iceThrown()) continue;
        for (Enemy& e : enemies_) {
            if (&e == &s || e.state() == Enemy::State::KnockedAway || e.state() == Enemy::State::Gone || e.state() == Enemy::State::Squashed) continue;
            if (std::fabs(e.x() - s.x()) < e.halfWidth() + s.iceHalfWidth() && e.y() > s.y() - s.iceHeight() && e.y() - e.height() < s.y()) {
                e.knockAway(s.x());
                s.knockAway(e.x());
                score_ += 400;
                playSE("FrozenBlockBreak");
                break;
            }
        }
    }

    // Sliding shells knock out every other enemy they touch (not one frozen mid-slide or in Mario's hands: it is not moving).
    for (Enemy& s : enemies_) {
        // A thrown Galoomba is one too (Beta 6, Anthony: thrown at another Galoomba it "went layered in front of it"). Demo 2.1,
        // traced (E:/mvr_tmp/gameplay/orig_throw_galoomba_*.csv): state 0x47 knocks out the Goomba / Galoomba it touches (state
        // 0x4a, vx 1.0 away), even late in its bounces, and its own vx turns back (1.97 -> -1.97).
        const bool galoombaShot = s.thrown() && s.state() == Enemy::State::Shell;
        if ((s.state() != Enemy::State::ShellSliding && !galoombaShot) || s.frozen() || s.held()) continue;
        bool hitAny = false;
        if (!galoombaShot)  // crates: the kicked shell's attack only (a Galoomba's on crates is not read)
        // Crates: a kicked Koopa / Red Koopa / Buzzy / Dry Bones shell (vf130 / vf186 -> FUN_004686a0) sends attack kind 5 to the
        // events list objects whose box meets its own, skipping a POW or crate it rests on (its bottom 0..2 px into the top) [C]:
        // class 0xb, 3 damage, not Metal (0xc for a giant shell, byte +0x7c: Revival has none).
        // Its box grown 1 px sideways: the crate is solid to it, so the shell only meets its side (a shared edge counts) [I].
        attackCrates(s.x() - s.halfWidth() - 1.0f, s.y() - s.height(), s.x() + s.halfWidth() + 1.0f, s.y() - 3.0f, 5);
        for (Enemy& e : enemies_) {
            if (&e == &s || e.state() == Enemy::State::KnockedAway || e.state() == Enemy::State::Gone || e.state() == Enemy::State::Squashed) continue;
            if (std::fabs(e.x() - s.x()) < e.halfWidth() + s.halfWidth() && e.y() > s.y() - s.height() && e.y() - e.height() < s.y()) {
                e.knockAway(s.x());
                score_ += 200;
                playSE("Kicked");
                hitAny = true;
            }
        }
        if (galoombaShot && hitAny) s.turnBack();
    }

    // A frozen enemy is a block Mario stands on (Ice Flower / ice ball; NSMB rule, inferred). Held like a lift deck: while he stays
    // over it and is not jumping, his feet are put back on its top every tick, so the player tick starts on the ground (walk,
    // jump) instead of falling a little and being snapped back each tick (Anthony: "gets glitched when he tries to stand on them").
    if (frozenStand_ >= 0) {
        bool keep = frozenStand_ < static_cast<int>(enemies_.size());
        if (keep) {
            const Enemy& f = enemies_[static_cast<size_t>(frozenStand_)];
            const float top = f.y() - f.solidHeight();  // the ice block's top (Enemy.h freeze: size + 16)
            keep = f.frozen() && !f.held() && f.state() != Enemy::State::Gone && f.state() != Enemy::State::KnockedAway && player_.vy() >= 0 &&
                   !player_.swimming() && std::fabs(f.x() - player_.x()) < f.solidHalfWidth() + player_.halfWidth() && player_.y() <= top + 6.0f;
            if (keep) player_.standOn(top);
        }
        if (!keep) frozenStand_ = -1;
    }

    // Mario vs enemies. Stomp = falling and feet were above the enemy's top half last tick. Status: inferred.
    // Contact.h: the stomp test uses Mario's velocity from BEFORE this loop, so a bounce off the first enemy cannot turn a second
    // overlapping one into a side hit (stomp-chain bug); a star kills every hittable enemy it touches.
    const float px = player_.x(), py = player_.y();
    const bool fallingAtStart = player_.vy() > 0;
    bool stompedThisTick = false;
    // The chain goes back to 0 when Mario lands, but not while the star runs (ControllableObject landing @ 0x005fe7d0:
    // "if (offset_0x50 == 0) FUN_004d58a0()", +0x50 = star timer, FUN_004d58a0 zeroes the counter; confirmed v5.22).
    const bool grounded = player_.onGround();
    if (contact::resetsChain(grounded && !comboGrounded_, starTicks_)) combo_.reset();
    comboGrounded_ = grounded;
    // Contact uses the hurt box (per style family, game/player/HurtBox.h); the frozen-enemy push below keeps the terrain width.
    float hurtL, hurtT, hurtR;
    hurtBox(hurtL, hurtT, hurtR);
    for (Enemy& e : enemies_) {
        if (e.state() == Enemy::State::Gone || e.state() == Enemy::State::KnockedAway || e.state() == Enemy::State::Squashed) continue;
        if (e.held()) continue;  // the shell in his hands (updateCarry)
        if (e.bubbled()) continue;  // inside a Bubble Flower bubble (LevelViewerBubbles.cpp): the bubble is what Mario touches
        if (carryCooldown_ > 0 && releasedEnemy_ == static_cast<int>(&e - enemies_.data())) continue;  // just let go: 16 ticks untouched [C]
        const bool frozenSolid = e.frozen();  // frozen enemies are solid: the terrain box touches them
        const bool overlapX = frozenSolid ? std::fabs(e.x() - px) < e.solidHalfWidth() + player_.halfWidth()
                                          : e.x() + e.halfWidth() > hurtL && e.x() - e.halfWidth() < hurtR;
        const bool overlapY = py > e.y() - e.solidHeight() && (frozenSolid ? py - player_.height() : hurtT) < e.y();
        if (!overlapX || !overlapY) continue;
        if (starTicks_ > 0 && !e.frozen()) {  // Starman: flip, fall off screen, "Kicked", combo score
            e.knockAway(px);
            awardKill(100);
            playSE("Kicked");
            continue;
        }
        if (e.frozen()) {  // a solid ice block: land on top, bump the head from below, pushed out at the sides
            const int idx = static_cast<int>(&e - enemies_.data());
            if (frozenStand_ == idx) continue;
            const float top = e.y() - e.solidHeight(), bottom = e.y();
            const float prevHead = prevPY_ - player_.height();
            if (player_.vy() >= 0 && prevPY_ <= top + 1.0f) { player_.standOn(top); frozenStand_ = idx; continue; }
            if (player_.vy() < 0 && prevHead >= bottom - 1.0f) { player_.bumpHead(bottom); playSE("HitBlock"); continue; }
            // Run at the side: carried like a shell (FrozenIce carry states 0x47 / 0x94 [C]); without the Carry card Run
            // breaks it as before (ours).
            if (e.canPickUpIce() && !holding() && carryCooldown_ == 0 && canCarry()) { pickUp(idx); continue; }
            if (input_.run && !e.iceThrown()) { e.knockAway(px); score_ += 200; playSE("FrozenBlockBreak"); continue; }
            // Pushed out at the nearer side, never into a solid tile (the box grows by 16 when an enemy freezes next to him):
            // that side blocked -> the other side; both blocked -> he stays put.
            const auto bodyFree = [&](float x) {
                const int l = static_cast<int>(std::floor((x - player_.halfWidth()) / T));
                const int r = static_cast<int>(std::floor((x + player_.halfWidth() - 0.01f) / T));
                const int t0 = static_cast<int>(std::floor((player_.y() - player_.height()) / T));
                const int t1 = static_cast<int>(std::floor((player_.y() - 0.01f) / T));
                for (int ty = t0; ty <= t1; ++ty)
                    for (int tx = l; tx <= r; ++tx)
                        if (collisionAt(tx, ty) == TileCollision::Solid) return false;
                return true;
            };
            const float leftX = e.x() - e.solidHalfWidth() - player_.halfWidth();
            const float rightX = e.x() + e.solidHalfWidth() + player_.halfWidth();
            const float first = px < e.x() ? leftX : rightX, second = px < e.x() ? rightX : leftX;
            if (bodyFree(first)) player_.shift(first - px, 0);
            else if (bodyFree(second)) player_.shift(second - px, 0);
            continue;
        }
        // Carry before stomp / kick (FUN_004cc650 [C]): a carriable shell touched with Run held is picked up.
        if (e.canBePickedUp() && !holding() && carryCooldown_ == 0 && canCarry()) {
            pickUp(static_cast<int>(&e - enemies_.data()));
            continue;
        }
        if (player_.slopeSliding() && e.harmful() && e.type() != 3020) {
            e.knockAway(player_.x());
            awardKill(100);
            playSE("Kicked");
            continue;
        }
        const bool fromAbove = fallingAtStart && prevPY_ <= e.y() - e.height() * 0.5f;
        // Ground pound falling faster than 1.0: Demo FUN_005d6fb0 hits what is under him with attack type 3 instead of a stomp
        // (updateGroundPound knocks it out, he goes through) [C]; a stomp here first would squash it and leave nothing to pound.
        if (fromAbove && pounding_ && poundVy_ > 1.0f && !(e.kind() == Enemy::Kind::Piranha && e.type() == 0xbcc)) continue;
        if (!fromAbove && stompedThisTick && e.stompable()) continue;  // still bouncing off the neighbour: no side hit from a stompable walker
        // A Yoshi / spin stomp on a Spiny or Piranha leaves it standing: while Mario rises off it (a few ticks) it must not hit him [I].
        if (!fromAbove && !e.stompable() && stompTick_ != ~0ull && tick_ - stompTick_ < 12 && player_.vy() < 0) continue;
        // Spin-jump stomp: in state 0x1b Mario's stomp is attack kind 4, the Yoshi stomp (ControllableObject.c:868 [C]). Goomba /
        // Koopa handlers (Goomba.c:144, Turtle.c:313): finished outright, no shell, puff (vfunction123(1): 4 star bits + spin puff)
        // and "YoshiStomp" [C]. Spiny / Piranha / Podoboo ... (Spiny.c:114): unharmed, puff, "YoshiStompImmune" [C]; that
        // Mario bounces off them unhurt is [I]. A Bullet Bill / Spike Top here follows the walker / immune split by stompable() [I].
        // Riding Yoshi: Yoshi::vfunction236(2) answers attack kind 4 whatever the rider does (Mario78 Yoshi.c:228 [C]; Mario's own
        // answers 4 only while spin jumping), so a stomp from Yoshi's back is the same "YoshiStomp" kind: a Koopa / Buzzy / shell
        // (resting too) is finished outright instead of being kicked or stopped, and a Spiny / Piranha is bounced off unhurt
        // [C names, the stomp-test choice of kind 2 vs 4 is I].
        const bool yoshiStomp = fromAbove && yoshiMounted() && (e.harmful() || e.isShell());
        if ((fromAbove && player_.spinJump() && e.harmful()) || yoshiStomp) {
            if (e.stompable()) {
                e.remove();
                awardKill(100);
                playSE("YoshiStomp");
                for (const float dx : {-6.0f, 6.0f}) spawnEffect(FxKind::Twinkle, e.x() + dx, e.y() - e.height() * 0.5f);
            } else {
                playSE("YoshiStompImmune");
            }
            spawnEffect(FxKind::Hit, e.x(), e.y() - e.height());
            player_.bounce(input_.jump);
            stompedThisTick = true;
            stompTick_ = tick_;
            continue;
        }
        if (fromAbove) {
            // Stomp: "Pressed" (Goomba/Turtle/... vfunction53, the stomped handler; confirmed name and caller).
            const float top = e.y() - e.height();  // before stomp(): a squashed enemy is shorter
            // Landing on an already stunned Galoomba only bounces Mario: no points, combo step or stomp count (int51 review: a
            // Mario left bouncing on one climbed the stomp combo to endless 1-UPs).
            const bool restomp = e.galoomba() && e.state() == Enemy::State::Shell;
            if (e.stomp(px)) {
                // Mario's feet go onto the enemy's top, as the original's downward collision puts them (GameObjectBase::vfunction24
                // runs the stomp on the objects his fall landed on; inferred). Without it his feet stayed up to half an enemy deep,
                // and on the next tick, bouncing up, a walker standing right next to the stomped one hit him from the side.
                // Never into a ceiling: lift him only as far as his head stays out of solid tiles (big Mario on a tall Koopa
                // under a low ceiling or in a one-tile gap would otherwise end up inside the tile above).
                if (player_.y() > top) {
                    auto headClear = [&](float feet) {
                        const float head = feet - player_.height();
                        const int ty = static_cast<int>(std::floor(head / T));
                        const int l = static_cast<int>(std::floor((px - Player::kHalfWidth) / T));
                        const int r = static_cast<int>(std::floor((px + Player::kHalfWidth - 0.01f) / T));
                        for (int tx = l; tx <= r; ++tx)
                            if (collisionAt(tx, ty) == TileCollision::Solid) return false;
                        return true;
                    };
                    float feet = player_.y();
                    while (feet - 1.0f >= top && headClear(feet - 1.0f)) feet -= 1.0f;
                    if (feet > top && headClear(top)) feet = top;
                    player_.shift(0.0f, feet - player_.y());
                }
                player_.bounce(input_.jump); stompedThisTick = true; stompTick_ = tick_; playSE("Pressed");
                if (!restomp) {
                    awardKill(100);
                    stats::bump(stats::Stomps);
                    spawnEffect(FxKind::Hit, e.x(), e.y() - e.height() * 0.5f);  // Hit sparkle: spawn point [I]
                }
            }
            else if (e.harmful() && e.kind() == Enemy::Kind::Spiny && wearingSpinyHelmet()) {  // worn Spiny helmet: stomp it [guess]
                e.knockAway(px); player_.bounce(input_.jump); score_ += 100; playSE("Pressed");
            }
            else if (e.harmful()) { hurtPlayer(); if (dyingTicks_ > 0) return; }  // Spiny, Piranha: can't be stomped
        } else if (e.galoomba() && e.state() == Enemy::State::Shell) {
            // A stunned Galoomba still moving (thrown, bouncing) is kicked when Mario walks into it without Run: Demo 2.1 traced it
            // going to state 0x47 at vx 3.5 away from him [T]. One lying still just lies there (with Run the carry branch above
            // takes it, 7.8 Galoomba::vfunction201 [C]); that touch was not traced, so not guessed.
            if (e.thrown() && e.vx() != 0.0f && !e.kickGraceActive()) {
                e.galoombaKick(e.x() >= px);
                playSE("Kicked");
            }
        } else if (e.state() == Enemy::State::Shell) {
            e.kick(px);
            playSE("Kicked");  // shell kick (EnemyObjectBase::vfunction54, confirmed name; inferred split from stomp)
        } else if (e.harmful()) {
            hurtPlayer();
            if (dyingTicks_ > 0) return;
        }
    }
}

void LevelViewer::drawEnemies(int cx, int cy, DrawPass pass) {
    const SpriteSheet* sheet = objectSheet("Enemy");
    if (!sheet) return;
    SDL_Texture* tex = themedTexture("Enemy", sheet);
    if (!tex) return;
    for (const Enemy& e : enemies_) { const auto lerpHere = lerpScope(enemies_, e);
        if (passFor(e.layer(), e.behindScenery() ? DrawPass::Back : DrawPass::Mid) != pass) continue;
        if (e.kind()==Enemy::Kind::SpikeTop && e.state()!=Enemy::State::Gone) {
            // Procedural shell artwork (ours); points follow the contact surface.
            if (playing_) noteFallback("STANDIN", "Enemy SpikeTop shell drawn by us (no original sprite)");
            const int d=e.surfaceDirection(), nx=SpikeTopCrawler::dy[d], ny=-SpikeTopCrawler::dx[d];
            const int x=(int)e.x()-cx,y=(int)e.y()-7-cy;
            SDL_SetRenderDrawColor(renderer_,e.frozen()?120:200,e.frozen()?210:50,e.frozen()?255:55,255);
            SDL_Rect shell{x-6,y-6,12,12}; SDL_RenderFillRect(renderer_,&shell);
            SDL_SetRenderDrawColor(renderer_,250,240,210,255);
            SDL_RenderDrawLine(renderer_,x,y,x-nx*11,y-ny*11);
            continue;
        }
        if (e.state() == Enemy::State::Gone) continue;
        // EnemySpriteVersion 2 + an E_<Name> sheet for this type: its named animation (Demo FUN_005600f0, confirmed);
        // otherwise Enemy.sprite with the numbered frame (both versions use the same numbers).
        const SpriteSheet* useSheet = sheet;
        SDL_Texture* useTex = tex;
        int fi = -1;
        if (const ESheet* es = enemySheet(e.type())) {
            bool animated = true;
            if (const SpriteAnimation* a = es->sheet.animation(e.animation(animated)); a && !a->frames.empty()) {
                // Loop: first + (timer % (count*delay)) / delay (FUN_005a5c30). Default delay when the sheet has none: 6,
                // placed by eye (the callers' own defaults are not all traced).
                const uint64_t delay = a->delay > 0 ? static_cast<uint64_t>(a->delay) : 6;
                const uint64_t n = a->frames.size();
                const uint64_t at = e.animTick(tick_);  // frozen: held on the frame it froze on
                fi = a->frames[animated ? static_cast<size_t>((at % (n * delay)) / delay) : 0];
                useSheet = &es->sheet;
                useTex = es->tex;
            }
        }
        if (useSheet == sheet) fi = e.frame(e.animTick(tick_));
        if (fi < 0 || fi >= static_cast<int>(useSheet->frames.size())) continue;
        const SpriteFrame& f = useSheet->frames[fi];
        // The placed flip mirrors the picture: left/right around X, upside down around the box's middle (the box stays).
        const bool fx = e.flipX() != e.artFlipH(), fy = e.flipY() != e.artFlipV();
        const float ox = fx ? f.w - f.ox : f.ox;
        SDL_Rect src{f.x, f.y, f.w, f.h};
        float left = e.x() - ox, top = e.y() - f.oy;
        if (e.artFlipV()) top = 2.0f * (e.y() - e.height() * 0.5f) - (top + f.h);
        // Piranha Direction 1 / 2 / 3 (FUN_0046da80 [C]): the upright picture, laid out on its upright box (frame ox / oy and
        // the placed flips as above), turned 90 / 180 / -90 around the box's middle, which is the turned box's middle (Enemy.h
        // box()). A real turn, so the ceiling plant is not a mirror image.
        const double angle = e.piranhaAngle();
        if (angle != 0.0) {
            const float half = Enemy::kSidePiranhaReach * 0.5f;  // the upright box's middle, above its feet
            const float mx = e.x(), my = e.y() - e.height() * 0.5f;
            float t0 = half - f.oy;  // upright top, from the box's middle
            if (e.artFlipV()) t0 = -(t0 + f.h);
            const float dx = -ox + f.w * 0.5f, dy = t0 + f.h * 0.5f;  // picture middle from the box's middle, upright
            const double rad = angle * 3.14159265358979 / 180.0;
            const float c = static_cast<float>(std::cos(rad)), s = static_cast<float>(std::sin(rad));
            left = mx + dx * c - dy * s - f.w * 0.5f;
            top = my + dx * s + dy * c - f.h * 0.5f;
        }
        // Melting ice (last 60 ticks): the block and the enemy shake by rand%200/100 - 1 px (FUN_004f3fc0 [C]; a hash of the
        // tick instead of rand() so a redraw does not change it [I]).
        const size_t idx = static_cast<size_t>(&e - enemies_.data());
        const float shake = e.iceMelting() ? static_cast<float>((tick_ * 31u + idx * 17u) % 200u) / 100.0f - 1.0f : 0.0f;
        const WorldDst dst = worldDst(left + shake, top, f.w, f.h, cx, cy);
        const int cull = angle != 0.0 ? std::max(dst.iw, dst.ih) : 0;  // a turned picture reaches past its unturned rect
        if (dst.ix + dst.iw + cull < 0 || dst.ix - cull > screenLayout().worldW || dst.iy - cull > screenLayout().worldH ||
            dst.iy + dst.ih + cull < 0)
            continue;
        const int flip = (fx ? SDL_FLIP_HORIZONTAL : 0) | (fy ? SDL_FLIP_VERTICAL : 0);
        // Frozen: the FrozenIce block art over the enemy (Effect.sprite frame 0x81, sparkle 0x82..0x84 while the block's
        // timer % 120 > 101, 6 ticks each: FUN_004f5b50 [C]), scaled from 32 x 32 to the enemy's size + 16 (FUN_004f3c50 /
        // FUN_004f5c00 [C]), bottom on the enemy's feet [I]. Blinks in the last 60 ticks (FUN_004f4110 [C]). No Effect
        // sheet with that frame: the old pale-blue tint (ours).
        const SpriteSheet* ice = nullptr;
        SDL_Texture* iceTex = nullptr;
        const bool iceArt = e.frozen() && sheetWithFrame("Effect", 0x81, ice, iceTex);
        if (e.frozen() && !iceArt) SDL_SetTextureColorMod(useTex, 150, 205, 255);
        // Winged: a wing behind the body (Demo 2.1 Goomba / RedKoopa draw FUN_00463690 / FUN_004699c0 call the wing draw, slot
        // 0xe0, after the body when +0x7d is set [C]). E_Wing, the sheet the Monty Mole and Custom Enemy wings use; placed on
        // its back, about 60% up the box [I].
        if (e.winged() && e.state() == Enemy::State::Walk && !e.frozen()) {
            if (const ESheet* ws = sharedSheet("E_Wing"); ws && !ws->sheet.frames.empty()) {
                const int n = static_cast<int>(ws->sheet.frames.size());
                const int wf = static_cast<int>(e.animTick(tick_) / (n > 4 ? 3 : 6)) % n;
                const bool right = !e.facingLeft();
                drawFrame(&ws->sheet, ws->tex, wf, e.x() + (right ? -5.0f : 5.0f), e.y() - e.height() * 0.6f, cx, cy, !right);
            } else if (playing_) noteFallback("MISSING_ART", "Winged enemy: no E_Wing sheet in the style, the data or data/ours");
        }
        drawTextureEx(renderer_, useTex, &src, dst, angle, flip);
        if (e.frozen() && !iceArt) SDL_SetTextureColorMod(useTex, 255, 255, 255);
        if (iceArt && e.iceVisible()) {
            const int t = (Enemy::kIceLife - e.frozenTicks()) % 120;
            int iceFi = t > 0x65 ? 0x82 + (t - 0x66) / 6 : 0x81;
            if (iceFi >= static_cast<int>(ice->frames.size())) iceFi = 0x81;
            const SpriteFrame& g = ice->frames[iceFi];
            const float w = 2.0f * e.iceHalfWidth(), h = e.iceHeight();
            SDL_Rect isrc{g.x, g.y, g.w, g.h};
            drawTexture(renderer_, iceTex, &isrc, worldDst(e.x() - w * 0.5f + shake, e.y() - h, w, h, cx, cy));
        }
    }
}

// E_<Name> sheets are looked for only in the style's own Sprite folder, then its BaseTheme's (FUN_00611980 /
// FUN_00613950 slots {1, 5}, confirmed); never in the shared Resources/Sprite. Only with EnemySpriteVersion 2.
const LevelViewer::ESheet* LevelViewer::sharedSheet(const std::string& key) {
    auto it = sharedSheets_.find(key);
    if (it == sharedSheets_.end()) {
        ESheet es;
        std::vector<std::string> dirs = styleSpriteDirs_;
        for (const std::string& d : spriteDirs_) if (std::find(dirs.begin(), dirs.end(), d) == dirs.end()) dirs.push_back(d);
        for (const std::string& dir : dirs) {
            if (!vfs::exists(fs::path(dir) / (key + ".sprite"))) continue;
            try {
                es.sheet = loadSprite(dir, key);
                es.tex = textures_->get(es.sheet.image);
            } catch (const std::exception& ex) { SDL_Log("%s.sprite: %s", key.c_str(), ex.what()); }
            break;
        }
        it = sharedSheets_.emplace(key, std::move(es)).first;
    }
    return it->second.tex && !it->second.sheet.frames.empty() ? &it->second : nullptr;
}

const LevelViewer::ESheet* LevelViewer::enemySheet(int type) {
    if (enemySpriteVersion_ != 2) return nullptr;
    const char* key = Enemy::sheetKey(type);
    if (!key) return nullptr;
    auto it = enemySheets_.find(type);
    if (it == enemySheets_.end()) {
        ESheet es;
        for (const std::string& dir : styleSpriteDirs_) {
            if (!vfs::exists(fs::path(dir) / (std::string(key) + ".sprite"))) continue;
            try {
                es.sheet = loadSprite(dir, key);
                // Per-theme picture E_<Name>_<Theme>.png with the same .sprite (e.g. SMB3 E_Bobomb_Underground): the
                // enemy suffix list, then Overworld, then the sheet's own image (FUN_00611980 -> FUN_00612430 /
                // FUN_00613950, confirmed order; the "_" joiner is inferred from the file names).
                const std::string img = textures_->findThemed(key, theme_.suffixes("Enemy"), es.sheet.image, "_").image;
                es.tex = textures_->get(img.empty() ? es.sheet.image : img);
            } catch (const std::exception& ex) { SDL_Log("%s.sprite: %s", key, ex.what()); }
            break;
        }
        // A NSMB-family style without this E_ sheet (NSMBR has 2 of the ~40, NSMB / NSMBU / NSMBWii lack a few) borrows
        // the sibling HD style's, NSMBU > NSMBWii > NSMBR > NSMB, before the shared 8-bit Enemy.sprite frame (Anthony,
        // rows 27-28: the Bros were low-res pixel art). Ours.
        if (es.sheet.frames.empty()) {
            static const char* const kHd[] = {"NSMBU", "NSMBWii", "NSMBR", "NSMB"};
            const std::string style = catalog_.real(level_.gameTheme, level_.theme).style;
            const bool hd = std::find_if(std::begin(kHd), std::end(kHd), [&](const char* s) { return style == s; }) != std::end(kHd);
            for (size_t si = 0; hd && si < std::size(kHd) && es.sheet.frames.empty(); ++si) {
                if (style == kHd[si]) continue;
                for (const std::string& root : dataDirs_) {
                    const fs::path dir = fs::path(root) / "Resources" / "GameThemes" / kHd[si] / "Sprite";
                    if (!vfs::exists(dir / (std::string(key) + ".sprite"))) continue;
                    try {
                        SpriteSheet sheet = loadSprite(dir.string(), key);
                        auto cache = std::make_unique<TextureCache>(renderer_);
                        cache->setHd(hdTextures_);
                        cache->setSearchPaths({dir.string()});
                        const std::string img = cache->findThemed(key, theme_.suffixes("Enemy"), sheet.image, "_").image;
                        SDL_Texture* tex = cache->get(img.empty() ? sheet.image : img);
                        if (tex && !sheet.frames.empty()) {
                            es.sheet = std::move(sheet);
                            es.tex = tex;
                            siblingEnemyTex_.push_back(std::move(cache));
                        }
                    } catch (const std::exception& ex) { SDL_Log("%s.sprite: %s", key, ex.what()); }
                    if (!es.sheet.frames.empty()) break;
                }
            }
        }
        it = enemySheets_.emplace(type, std::move(es)).first;
    }
    return it->second.tex && !it->second.sheet.frames.empty() ? &it->second : nullptr;
}

void LevelViewer::panCamera(double dx) {
    const double maxX = std::max(0, level_.widthTiles * T - screenLayout().worldW);
    camX_ = prevCamX_ = std::clamp(camX_ + dx, 0.0, maxX);
    camStepX_ = 0;
}

// Where every moving object list stands before this tick moves it (draw interpolation only; Interp.h).
void LevelViewer::saveInterp() {
    interp_.save(b1_.bloopers);
    interp_.save(b1_.boomerangBros);
    interp_.save(b1_.boomerangs);
    interp_.save(b1_.cheepCheeps);
    interp_.save(b1_.clouds);
    interp_.save(b1_.dryBones);
    interp_.save(b1_.fireBalls);
    interp_.save(b1_.fireBros);
    interp_.save(b1_.hammerBros);
    interp_.save(b1_.hammers);
    interp_.save(b1_.spinySpikes);
    interp_.save(b1_.heavyBros);
    interp_.save(b1_.lakitus);
    interp_.save(b1_.podoboos);
    interp_.save(b1_.sledgeBros);
    interp_.save(b1_.thwomps);
    interp_.save(b2_.bowsers);
    interp_.save(b2_.chomps);
    interp_.save(b2_.flames);
    interp_.save(b2_.princesses);
    interp_.save(b2_.springs);
    interp_.save(b3_.banzaiBills);
    interp_.save(b3_.bobombs);
    interp_.save(b3_.boomBooms);
    interp_.save(b3_.boos);
    interp_.save(b3_.boulders);
    interp_.save(b3_.bowserJrs);
    interp_.save(b3_.chucks);
    interp_.save(b3_.clownCars);
    interp_.save(b3_.customEnemies);
    interp_.save(b3_.dryBowsers);
    interp_.save(b3_.dryFlames);
    interp_.save(b3_.eeries);
    interp_.save(b3_.fishBones);
    interp_.save(b3_.helmets);
    interp_.save(b3_.magicOrbs);
    interp_.save(b3_.magikoopas);
    interp_.save(b3_.montyMoles);
    interp_.save(b3_.npcs);
    interp_.save(b3_.pokeys);
    interp_.save(b3_.powBlocks);
    interp_.save(b3_.rexes);
    interp_.save(b3_.rockyWrenches);
    interp_.save(b3_.rugbyBalls);
    interp_.save(b3_.shoes);
    interp_.save(b3_.skewers);
    interp_.save(b3_.stretches);
    interp_.save(b3_.wigglers);
    interp_.save(b3_.yoshis);
    interp_.save(boomerangs_);
    interp_.save(bumpers_);
    interp_.save(debris_);
    interp_.save(enemies_);
    interp_.save(fin_.eggs);
    interp_.save(fin_.ices);
    interp_.save(fireballs_);
    interp_.save(grinders_);
    interp_.save(iceBalls_);
    interp_.save(iceBros_);
    interp_.save(items_);
    interp_.save(marioHammers_);
    interp_.save(marioIceBalls_);
    interp_.save(plat_.lifts);
    interp_.save(skulls_);
    for (GoalPost& g : b2_.goalPosts) g.savePrev();  // the bar moves by its offset, not its position (GoalPost::drawOffset)
}

// The dark layer of Environments 1 / 2 / 6: black at alpha% * 255 / 100 (Demo 2.1 Stage draw FUN_00583ba0, end of the function [C]), n = the number
// of light sources:  1 Dark cave: max(65, 95 - n);  6 Dark cave (less): max(45, 75 - n);
// 2 Lighthouse: p = sin(t / 40) * 8 + 95 - n, alpha 165 when p < 65 else min(255, p * 255 / 100)  (t = the stage's tick counter; period constant 40.0,
// amplitude 8.0, offset 95.0 read from the exe; the sine itself follows the x87 call FUN_00460970 [I]).
int LevelViewer::darknessAlpha(int env, size_t lights, uint64_t tick) {
    const int n = static_cast<int>(lights);
    if (env == 1) return std::max(65, 95 - n) * 255 / 100;
    if (env == 6) return std::max(45, 75 - n) * 255 / 100;
    if (env == 2) {
        const int p = static_cast<int>(std::sin(static_cast<float>(tick) / 40.0f) * 8.0f + 95.0f - static_cast<float>(n));
        return p < 65 ? 165 : std::min(255, p * 255 / 100);
    }
    return 0;
}

// Per-channel blend of two 0xRRGGBB colours: out = (b * (100 - pct) + a * pct) / 100 (Demo 2.1 FUN_0059dcb0 [C]).
static uint32_t envBlend(uint32_t a, uint32_t b, int pct) {
    pct = std::clamp(pct, 0, 100);
    uint32_t out = 0;
    for (int shift : {16, 8, 0}) out |= static_cast<uint32_t>((((b >> shift) & 255) * (100 - pct) + ((a >> shift) & 255) * pct) / 100) << shift;
    return out;
}

// Environment looks. Stage::draw FUN_00583ba0 / sky colour / FUN_00588120 / FUN_005881f0 / FUN_00583a80 (Demo 2.1) [C]:
//  3 ThunderStorm   sky 0x3a3a3a; backdrop layers x 0x464646; backdrop objects x 0x323232; tiles x 0x0f0f0f
//  5 ThunderStorm (far)  the same sky and layer tint, objects and tiles untouched
//  4 Silhouette     sky = half way to 0x505050; layers x 0xaaaaaa; objects x 0x222222; tiles black (0x000000)
// A lightning flash (timer stormFlash_, set to 70 by a strike) blends each tint toward white by min(timer, 60) / 60 [I: the blend direction
// follows from the helper's constants; the white peak of the sky is FUN_*: timer 70 -> pure white, back to the sky colour by timer 51].
LevelViewer::EnvLook LevelViewer::environmentLook(uint32_t sky) const {
    EnvLook out;
    out.sky = sky;
    if (playing_) {  // inside a Rain area (WithDarkSky): the sky fades toward 0x303030 (FUN_00587f00: (sky * (100 - p) + 0x30 * p) / 100)
        int p = 0;
        for (const RainArea& r : b3_.weather.rains)
            if (r.darkSky) p = std::max(p, r.level * 10);
        if (p > 0) out.sky = envBlend(0x303030, sky, p);
    }
    const int env = playing_ ? level_.raw.value("Environment", 0) : 0;
    const int flashPct = static_cast<int>(static_cast<float>(std::min(stormFlash_, 60)) / 60.0f * 100.0f);
    if (env == 3 || env == 5) {
        uint32_t s = envBlend(out.sky, 0x3a3a3a, flashPct);  // dark grey, the level's own sky when the flash is at its strongest
        if (stormFlash_ >= 51) s = envBlend(s, 0xFFFFFF, static_cast<int>(static_cast<float>(70 - std::min(stormFlash_, 70)) / 20.0f * 100.0f));
        out.sky = s;
        out.layers = envBlend(0xFFFFFF, 0x464646, flashPct);
        if (env == 3) {
            out.objects = envBlend(0xFFFFFF, 0x323232, flashPct);
            out.tiles = envBlend(0xFFFFFF, 0x0f0f0f, flashPct);
        }
    } else if (env == 4) {
        out.sky = envBlend(out.sky, 0x505050, 50);
        out.layers = 0xaaaaaa;
        out.objects = 0x222222;
        out.tiles = 0x000000;
    }
    return out;
}

void LevelViewer::addRainArea(const nlohmann::json& o) {
    RainArea a;
    a.x = static_cast<float>(o.value("X", 0.0));
    a.y = static_cast<float>(o.value("Y", 0.0));
    a.w = o.value("Width", 0);
    a.h = o.value("Height", 0);
    a.darkSky = !o.contains("WithDarkSky") || !o["WithDarkSky"].is_boolean() || o["WithDarkSky"].get<bool>();
    a.soft = o.contains("IsSoftRain") && o["IsSoftRain"].is_boolean() && o["IsSoftRain"].get<bool>();
    b3_.weather.rains.push_back(a);
}

// Rain::vfunction38 [C]: every 20 ticks the counter goes up by 1 (to 10) while Mario is in the area, down by 1 (to 0) while he is out.
void LevelViewer::tickRain() {
    stepRainDrops();
    if (b3_.weather.rains.empty() || tick_ % 20 != 0) return;
    for (RainArea& r : b3_.weather.rains) {
        const bool inX = r.w <= 0 || std::fabs(player_.x() - r.x) <= r.w * 8.0f;
        const bool inY = r.h <= 0 || (player_.y() <= r.y + 0.5f && player_.y() >= r.y - r.h * 16.0f);
        const bool inside = inX && inY;
        if (inside) r.level = std::min(10, r.level + 1);
        else r.level = std::max(0, r.level - 1);
    }
}

// The drops and splashes of every Rain area whose counter is above 0 (v7.8 spawner @0045db80, EffectRainDrop @004434f0;
// numbers in GizmosBatch4.h RainDrop). Drops move by their constant velocity, so the slant of their sprite (down-left)
// and their motion (down-left) agree. The old screen-space streaks were drawn leaning down-left but scrolled down-RIGHT
// (+4, +9 a tick): Anthony's "falling one way, pointing the other way".
void LevelViewer::stepRainDrops() {
    WeatherEffect& w = b3_.weather;
    const float camL = static_cast<float>(camX_), camT = static_cast<float>(camY_);
    const float camR = camL + screenLayout().worldW, camB = camT + screenLayout().worldH;
    for (RainDrop& d : w.drops) { d.x += d.vx; d.y += d.vy; ++d.age; }
    w.drops.erase(std::remove_if(w.drops.begin(), w.drops.end(), [&](const RainDrop& d) {
        if (d.splash) return d.age >= 9;
        return d.x < camL - 0x80 || d.x > camR + 0x80 || d.y < camT - 0x80 || d.y > camB + 0x80;
    }), w.drops.end());
    auto rnd = [&w]() { w.rng = w.rng * 1103515245u + 12345u; return (w.rng >> 16) & 0x7fff; };
    auto range = [&](float a, float b) { return a + (b - a) * static_cast<float>(rnd()) / 32768.0f; };
    for (const RainArea& r : w.rains) {
        const int level = playing_ ? r.level : 10;
        if (level <= 0) continue;
        const int n = r.soft ? level / 2 : level;
        for (int i = 0; i < n; ++i) {
            RainDrop d;
            d.x = range(camL, camR + (camR - camL));
            d.y = range(camT - 0x30, camT - 0x10);
            d.vx = r.soft ? range(-2.0f, -1.0f) : range(-3.0f, -2.0f);
            d.vy = r.soft ? range(4.0f, 6.0f) : range(6.0f, 8.0f);
            d.longDrop = !r.soft && (rnd() & 1) != 0;
            w.drops.push_back(d);
        }
        if (tick_ % static_cast<uint64_t>(11 - level) != 0) continue;
        const int tl = static_cast<int>(std::floor(camL / T)), tt = static_cast<int>(std::floor(camT / T));
        const int tr = static_cast<int>(std::floor(camR / T)) + 1, tb = static_cast<int>(std::floor(camB / T)) + 1;
        for (int tries = 0; tries < 49; ++tries) {
            const int tx = tl + static_cast<int>(rnd() % static_cast<uint32_t>(tr - tl));
            const int ty = tt + static_cast<int>(rnd() % static_cast<uint32_t>(tb - tt));
            if (ty < 1 || tx < 0 || tx >= level_.widthTiles) continue;
            const TileCollision c = collisionAt(tx, ty), up = collisionAt(tx, ty - 1);
            if ((c == TileCollision::Solid || c == TileCollision::SemiSolid) && up == TileCollision::None) {
                RainDrop s;
                s.splash = true;
                s.x = static_cast<float>(tx * T) + range(2.0f, 14.0f);
                s.y = static_cast<float>(ty * T);
                w.drops.push_back(s);
                break;
            }
        }
    }
}

int LevelViewer::rainIntensity() const {
    int best = 0;
    for (const RainArea& r : b3_.weather.rains) best = std::max(best, playing_ ? r.level : 10);
    return best;
}

// The lightning of Environment 3 / 5: FUN_00583ef0 strikes when its counter is over 30 and rand() % 100 == 4 (timer = 70). The counter's reset
// and the timer's decay (one per tick) are not traced [guess].
void LevelViewer::tickEnvironment() {
    const int env = level_.raw.value("Environment", 0);
    if (env != 3 && env != 5) { stormFlash_ = 0; return; }
    if (stormFlash_ > 0) --stormFlash_;
    ++stormSince_;
    stormRng_ = stormRng_ * 1664525u + 1013904223u;  // our own generator: the level's random numbers are untouched
    if (stormSince_ > 30 && (stormRng_ >> 16) % 100 == 4) { stormFlash_ = 70; stormSince_ = 0; }
}

void LevelViewer::setScenery(bool on) {
    scenery_ = on;
    if (!on) return;
    playing_ = true;  // the world draws and ticks as in play (playing() still answers false)
    input_ = {};
    dyingTicks_ = 0;
    deathReported_ = false;
    event_ = Event::None;
    parkPlayer();
}

void LevelViewer::parkPlayer() {
    // A neutral target: the middle of the view across, far above the level. Enemies that face or chase Mario turn toward the
    // screen's centre (as if he stood there), not all to one side; he is 4096 px above everything, so nothing touches, stomps,
    // carries, collects or warps him. Never drawn (render) and never hit (hurtPlayer).
    player_.spawn(static_cast<float>(camX_ + screenLayout().worldW * 0.5), -4096.0f);
    prevPX_ = player_.x();
    prevPY_ = player_.y();
    invincibleTicks_ = 0;
    starTicks_ = 0;
}

void LevelViewer::panCamera(double x, double y) {
    const double maxX = std::max(0.0, static_cast<double>(level_.widthTiles * T - screenLayout().worldW));
    const double fit = static_cast<double>(level_.heightTiles * T - screenLayout().worldH);
    camX_ = std::clamp(x, 0.0, maxX);  // prevCamX_ stays last tick's: render interpolates between the two
    camY_ = std::clamp(y, std::min(-32.0, fit - 16), std::max(0.0, fit) + 16);
    camStepX_ = 0;
}

void LevelViewer::tickScenery() {
    // The world half of the play tick (below), nothing of the player's: no input, physics, timer, goal, pipes, doors, camera
    // follow or music. Objects wake by the camera (updateEnemies) as in play. Sounds are the caller's to mute (Note blocks'
    // tunes are skipped here: playNote ignores the SE mute).
    // Nothing of the run or the profile changes: a shell hitting a coin block, an enemy knocked off... count no stats (frozen),
    // and coins, score and lives are put back after the tick.
    const int coins = coins_, lives = lives_, score = score_;
    const bool wasFrozen = stats::frozen();
    stats::setFrozen(true);
    parkPlayer();
    saveInterp();
    updateItems();
    updateEnemies();
    if (dyingTicks_ == 0) updateV78Objects();
    parkPlayer();
    stats::setFrozen(wasFrozen);
    coins_ = coins;
    lives_ = lives;
    score_ = score;
}

void LevelViewer::tick() {
    if (firstFinisher_ == 1) input_ = partnerInput_; // guest now leads the camera and can use pipes and doors
    // The one flush point for crate contents, at the end of the tick whatever return it takes (LevelViewer::releaseCrate).
    struct CrateFlush { LevelViewer* v; ~CrateFlush() { v->flushCrateReleases(); } } crateFlush{this};
    restoreEntranceInput();  // the CommonEntrance walk-in hands the player's keys back (LevelViewerStages.cpp)
    if (recorder_) recorder_->push_back(inputMask(input_));
    // Press to talk: a fresh Up this tick, or a click / tap on the play screen while a talk prompt shows (requestTalk).
    talkPress_ = (input_.up && !talkUpPrev_) || talkTap_;
    talkHeld_ = input_.up || talkTap_;
    talkUpPrev_ = input_.up;
    talkTap_ = false;
    ++tick_;
    lastTickMs_ = SDL_GetTicks64();
    prevCamX_ = camX_;
    prevCamY_ = camY_;
    if (playing_ && error_.empty()) tickEnvironment();
    if (!error_.empty()) return;
    if (playing_ && scenery_) { tickScenery(); return; }  // the title's living background (setScenery)

    if (playing_) {
        prevPX_ = player_.x();
        prevPY_ = player_.y();
        saveInterp();
        stepPlayerAnim();
        if (!demo_) updateMusic();  // the title's demo play leaves the music to the menu
        if (deathReported_) return;  // frozen until continueAfterDeath()
        if (entrancePending_) { entrancePending_ = false; startEntrance(); }
        if (entranceFrom_ >= 0 && tickEntranceStage()) return;
        if (swallowJump_ && !input_.jump) swallowJump_ = false;  // the closing press was let go
        if (dyingTicks_ > 0 && dialogueBlocking()) closeDialogue();  // death goes on (a box opened in the same tick closes)
        // Message Block popup: the original shows it in a game state of its own (GameStateMessageBlock @ 0x005ffc10), so
        // play waits while it is up [I]. A fresh jump press closes it (the old check in updateBatch3 compared against
        // prevJumpHeld_, already updated this tick, so it never fired and the box stayed: Anthony 2026-11-30).
        if (dyingTicks_ == 0 && dialogueBlocking()) {  // a Message Block's or an NPC's box: play waits (tickDialogue)
            player_.slide(0.0f);  // stop horizontal momentum when talking so Mario doesn't slide on close (Anthony)
            tickDialogue();
            return;
        }
        if (dyingTicks_ > 0) {
            // Death: pause, pop up, fall off the screen, then restart the level. Status: inferred timing.
            ++dyingTicks_;
            if (dyingTicks_ > 30) { deathVy_ = std::min(deathVy_ + stageGravity_, 4.0f); player_.spawn(player_.x(), player_.y() + deathVy_); }
            if (dyingTicks_ > 180 && !deathReported_) reportDeath();
            return;
        }
        if (pipeEnterTicks_ > 0) {
            --pipeEnterTicks_;
            const float t = 1.0f - static_cast<float>(pipeEnterTicks_) / static_cast<float>(kPipeAnimTicks);
            player_.spawn(pipeStartX_ + (pipeEndX_ - pipeStartX_) * t, pipeStartY_ + (pipeEndY_ - pipeStartY_) * t);
            if (pipeEnterTicks_ == 0) {
                const Warp w = pipeWarp_;
                if (entranceFrom_ >= 0) leaveEntranceStage();  // CommonEntrance's pipe leads back to the real stage
                else if (!w.stage.empty()) {
                    // Remember the way back (a stack: Main -> Sub2 -> Sub3 returns to Sub2, then to Main), landing on the pipe entered.
                    const bool backWhereFrom = !returnStage_.empty() && (w.stage == returnStage_ || (isMainStageName(w.stage) && (isMainStageName(returnStage_) || returnStage_ == fs::path(levelFiles_[current_]).stem().string())));
                    if (backWhereFrom) {  // an explicit pipe back to the stage we came from: that way back is used up
                        returnStage_.clear();
                        returnExit_ = 0;
                        if (!returnStack_.empty()) { returnStage_ = returnStack_.back().first; returnExit_ = returnStack_.back().second; returnStack_.pop_back(); }
                    } else {
                        if (!returnStage_.empty()) returnStack_.push_back({returnStage_, returnExit_});
                        returnStage_ = stage_ != 0 ? stageName(stage_) : fs::path(levelFiles_[current_]).stem().string();
                        returnExit_ = pipeAtKey(w.x, w.y);
                    }
                    goToStage(w.stage, w.exitIndex);
                } else if (isReturnPipe(w) && !returnStage_.empty()) {
                    const std::string ret = returnStage_;
                    const int retExit = returnExit_;
                    returnStage_.clear();
                    returnExit_ = 0;
                    if (!returnStack_.empty()) { returnStage_ = returnStack_.back().first; returnExit_ = returnStack_.back().second; returnStack_.pop_back(); }
                    goToStage(ret, retExit);
                }
            }
            return;
        }
        if (pipeExitTicks_ > 0) {
            --pipeExitTicks_;
            const float t = 1.0f - static_cast<float>(pipeExitTicks_) / static_cast<float>(kPipeAnimTicks);
            player_.spawn(pipeStartX_ + (pipeEndX_ - pipeStartX_) * t, pipeStartY_ + (pipeEndY_ - pipeStartY_) * t);
            followCamera();
            return;
        }
        if (goal_ != Goal::None || b2_.seq != Batch2State::Seq::None) {
            finishGhost();
            // Watchdog: a clear sequence can never stall (a missing door, a blocked walk, an axe with nothing to cut ...).
            if (++goalWatch_ > kGoalWatchTicks && !clearedReported_) {
                SDL_Log("Clear sequence watchdog: forced the end after %d ticks", goalWatch_);
                b2_.seq = Batch2State::Seq::None;
                goal_ = Goal::Done;
                tallyGoalNow();
            }
        }
        if (goal_ == Goal::None && b2_.seq != Batch2State::Seq::None && runBatch2Sequence()) return;  // castle / goal post / princess endings
        if (goal_ != Goal::None) {
            // Flagpole sequence: slide down, walk to the goal point, then the next stage. Status: inferred.
            ++goalTicks_;
            const bool skipPressed = input_.jump && !goalSkipHeld_;  // a fresh press, not the jump that grabbed the pole
            goalSkipHeld_ = input_.jump;
            const float poleBottom = flagBaseY_;
            if (goal_ == Goal::Slide) {
                flagDrop_ = std::min(flagDrop_ + 2.0f, 7.0f * T);
                player_.spawn(flagX_ - player_.halfWidth(), std::min(player_.y() + 2.0f, poleBottom));
                if ((player_.y() >= poleBottom && flagDrop_ >= 7.0f * T) || goalTicks_ > kGoalSlideCapTicks) { goal_ = Goal::Walk; goalTicks_ = 0; }
            } else if (goal_ == Goal::Walk) {
                PlayerInput walk;
                walk.right = goalX_ < 0 || player_.x() < goalX_;
                player_.tick(walk, [this](int tx, int ty) { return collisionAt(tx, ty); }, stageGravity_);
                if (!walk.right || goalTicks_ > 600) { goal_ = Goal::Done; goalTicks_ = 0; }
            } else {
                if (skipPressed && !clearedReported_) tallyGoalNow();  // skip key: the tally at once (original [C])
                const int before = goalCd_.score;
                const bool over = goalCd_.tick();
                score_ += goalCd_.score - before;
                timeLeft_ = goalCd_.timeLeft;
                if (goalCd_.fireworkDue()) { playSE("Coin"); bursts_.emplace_back(static_cast<float>((goalCd_.fired % 3 - 1) * 28), 0); }  // SE name [guess]
                for (auto& b : bursts_) ++b.second;
                if (!over) { followCamera(); return; }
                if (clearedReported_) { followCamera(); return; }
                if (goalViaEvent_) { reportCleared(std::string()); followCamera(); return; }
                const std::string next = level_.raw.value("NextStageName", std::string());
                if ((stopAtGoal_ || partnerActive_) && !isOwnStage(next)) reportCleared(next);  // a run: the caller opens the next stage (Event::Cleared)
                else if (!next.empty() && goToStage(next, -1)) {}           // the next stage of this level folder
                else reportCleared(next);  // nothing to load (free play, or the stage is missing): the caller moves on, never a restart
            }
            followCamera();
            return;
        }
        // GameStateLoseHP: the world stands still for 40 ticks while Mario blinks (confirmed).
        if (loseHpTicks_ > 0) { --loseHpTicks_; return; }
        // GameStateShapeChange: only Mario's shape changes, everything else stands still (confirmed).
        if (stepShapeChange()) return;
        // GameStateSpeech: a Speech Point with PauseGame freezes everything but itself (confirmed).
        if (updateSpeech()) { player_.slide(0.0f); return; }
        if (costume_ >= 0) player_.setCostume(costumeStand_, costumeCrouch_, costumeWidth_);  // every costume change clears it below
        else if (!roadmapCharacter_) player_.setCostume(0, 0);
        if (yoshiMounted()) player_.setRide(YoshiVehicle::kRideHeight, YoshiVehicle::kRideCrouch, YoshiVehicle::kRideWidth);  // Yoshi + rider body [C]
        else if (player_.riding()) player_.setRide(0, 0, 0);
        const bool wasOnGround = player_.onGround();
        const float prevVy = player_.vy();
        // Frozen by an ice ball: no control, the body still falls (inferred).
        if (!tickSky() && !climbVine()) { // EnterSky / SkyIntro or hanging on a vine replaces the physics tick.
            player_.setSlippery(onIce() || onSlipperyCustomBlock());  // Ice 120 / a Custom Block with Friction < 1 under the feet
            PlayerInput in = abilityInput(frozenTicks_ > 0 ? PlayerInput{} : input_);
            if (swallowJump_) in.jump = false;  // the press that closed a message box
            // Ground pound states 0xe / 0xf / 0x10 read no direction, jump or run (FUN_005dbfa0 / 005dc4a0 / 005dc560 [C]): vx stays 0.
            if (pounding_ || poundLandAge_ >= 0) in = PlayerInput{};
            // The propeller jump needs empty hands (+0x44 == 0 [C]): carrying, Up + Jump is a normal jump.
            if (form_ == powerup::Form::Propeller && holding() && !player_.swimming()) in.up = false;
            player_.tick(in, [this](int tx, int ty) { return collisionFor(tx, ty, kMoverPlayer); }, stageGravity_);
            // Skid dust: the cadence stays [I]. Demo 2.1 (checked Beta 6): entering the skid state 6 plays "RunBreak" once when
            // vx > 2.0 (FUN_005d2b50 case 6, DAT_00c326e0) [C] and spawns no Dust there; the only per-tick "RunBreak" + Dust loop
            // is FUN_005dccf0, every 8 ticks of its state age (age & 7 == 0) [C], Dust variant 0x1392 (frames 0x24+), vy -0.5,
            // x +-6 plus a -2..2 jitter, y - 4 [C]; that state's jump goes to 0x13 (the wall kick), so it reads as the wall
            // slide, not this skid [I]. No skid-dust spawn was found in the Demo's Mario states, so ours keeps every 4 ticks.
            if (player_.skidding() && player_.onGround() && tick_ % 4 == 0)
                spawnEffect(FxKind::Dust, player_.x() - (player_.facing() > 0 ? 4.0f : -4.0f), player_.y() - 4.0f);
        }
        // Jump sounds (ControllableObject::vfunction54, the jump state: "JumpBig" / "JumpSmall" by size, "SwimJump"
        // for a stroke; names and caller confirmed, the size test inferred).
        if (player_.spinJump() && player_.onGround()) player_.setSpinJump(false);  // a spin jump ends on landing
        // Wall kick (7.8 ControllableObject state 0x13: new vx / vy, facing flipped, then "JumpBig" / "JumpSmall" by size
        // [C]; Demo 2.1 has no wall jump). The ground-jump test below never saw it, so it was silent (AccAppsBlued, Beta 6).
        if (player_.takeWallKick()) playSE(player_.big() ? "JumpBig" : "JumpSmall");
        if (player_.swimming() || player_.inWater()) {
            player_.setSpinJump(false);
            if (input_.jump && !prevJumpHeld_ && player_.vy() < prevVy) playSE("SwimJump");
        } else if (wasOnGround && !player_.onGround() && player_.vy() < 0) {
            // Spin jump (card SpinJump 0x2): Up held as the jump starts, hands empty (ControllableObject.c:7583, vfunction30(2)
            // and +0xd8 == 0 [C]) -> state 0x1b: vy -4.0 (DAT_007917e0) and "JumpSpin" (l.3773) [C]. That it starts from the
            // ground jump like this is [I] (the caller is reached through a vtable slot).
            // Super jump (card SuperJump 0x2000, Demo 2.1 only): the jump entry (l.348709) takes 1.0 more off vy (DAT_00c32638)
            // when the crouch state (005d7be0) has counted more than 60 ticks; every other state's entry zeroes that count [C].
            if (hasAbility(ability::SuperJump) && superCrouchTicks_ > 60) player_.boostJump(player_.vx(), player_.vy() - 1.0f);
            // SM64-style cards (Beta 5.5, ours [guess] numbers): Long jump = running + crouch held at take-off: faster, lower, longer.
            // Double / Triple jump = ground jumps in a row (each within kChainWindow ticks of landing, moving): the 2nd lifts 0.75 more,
            // the 3rd 1.5 more with a flip (the AirSpin frames).
            constexpr int kChainWindow = 14;
            const bool moving = std::fabs(player_.vx()) > 0.6f;
            const bool chain = static_cast<int>(tick_) - landedTick_ <= kChainWindow && moving && jumpChain_ > 0;
            jumpChain_ = chain ? jumpChain_ + 1 : 1;
            const bool longJump = hasAbility(ability::LongJump) && input_.down && std::fabs(player_.vx()) > 1.2f &&
                                  player_.vy() > -5.0f;
            if (longJump) {
                const float lvx = std::clamp(player_.vx() * 1.5f, -3.5f, 3.5f);
                player_.boostJump(lvx, -3.0f);  // a low, long arc
                jumpChain_ = 0;
            } else if (jumpChain_ == 2 && (hasAbility(ability::DoubleJump) || hasAbility(ability::TripleJump))) {
                // Triple includes the double's 2nd jump: the editor lets only one of the two be ticked (ability::toggleCard).
                player_.boostJump(player_.vx(), player_.vy() - 0.75f);
            } else if (jumpChain_ == 3) {
                if (hasAbility(ability::TripleJump)) {
                    player_.boostJump(player_.vx(), player_.vy() - 1.5f);
                    airSpinTicks_ = 28;  // the flip
                }
                jumpChain_ = 0;
            }
            // Propeller jump (Up + Jump, state 0x1f): its entry plays "PropellerFly" instead of the jump sound (Demo 2.1 [C]).
            if (player_.spinning() && form_ == powerup::Form::Propeller) playSE("PropellerFly");
            else playSE(player_.big() ? "JumpBig" : "JumpSmall");
            if (input_.jump) cc_.jumped = true;  // clear conditions: "without jumping" (a spring launch without the button is no jump)
        } else if (player_.onGround() && input_.spin && !prevSpinHeld_ && hasAbility(ability::SpinJump) &&
                   !holding() && !hasAbility(ability::NoJump) && form_ != powerup::Form::Propeller) {
            // Dedicated Spin button on the ground: Spin Jump (state 0x1b, vy -4.0, JumpSpin) without hijacking normal Jump.
            player_.setSpinJump(true);
            player_.push(player_.vx(), -4.0f);
            playSE("JumpSpin");
            cc_.jumped = true;
        }
        // Air spin (card AirSpin 0x400): dedicated Spin button in mid-air (never hijacks normal Jump).
        if (player_.onGround() || player_.swimming()) airSpinUsed_ = false;
        if (airSpinTicks_ > 0) --airSpinTicks_;
        if (!player_.onGround() && !wasOnGround && input_.spin && !prevSpinHeld_ && hasAbility(ability::AirSpin) && !airSpinUsed_ &&
            !player_.swimming() && !player_.inWater() && b1_.vine < 0 && !flying_ && !holding() && !pounding_ && !hasAbility(ability::NoJump) &&
            !player_.wallSliding() && player_.vy() >= prevVy - 0.5f &&  // a wall jump / other jump this tick keeps its own lift
            form_ != powerup::Form::Propeller && form_ != powerup::Form::Cloud && form_ != powerup::Form::Bubble) {
            airSpinUsed_ = true;
            airSpinTicks_ = Player::kAirSpinTicks;  // the AirSpin frames show while state 0x11 lasts (18 ticks [C])
            player_.startAirSpin();                  // vy -0.5, then the state-0x11 float (Player.h)
            playSE("JumpSpinOnce");                  // state 0x11 entry sound (FUN_005d2b50 case 0x11 [C]); was "JumpSpin"
        }
        if (player_.onGround() && !wasOnGround) landedTick_ = static_cast<int>(tick_);  // the jump chain's window starts here
        updateGroundPound(wasOnGround);  // card GroundPound 0x200 (LevelViewerAbilities.cpp)
        // Super jump charge: one tick per tick crouched on the ground (crouch state counter param[0x59], card 0x2000) [C].
        superCrouchTicks_ = hasAbility(ability::SuperJump) && player_.crouching() && player_.onGround() && !player_.swimming()
                                ? superCrouchTicks_ + 1 : 0;
        prevJumpHeld_ = input_.jump;
        prevSpinHeld_ = input_.spin;
        if (partnerActive_ && !firstFinisher_) tickPartner();
        updateClearConditions();  // ground contact, defeated enemies, the "not met" timers (LevelViewerClearCondition.cpp)
        if (updateCustomBlocks()) return;  // a Custom Block that kills / hurts on touch (LevelViewerBatch2.cpp)
        if (enterPipe()) return;
        updateKeyFlights();
        if (enterDoor()) return;  // Up on a door / P door (LevelViewerDoors.cpp)
        prevUp_ = input_.up;
        // Checkpoints become the respawn point once touched (MapObject 1008, tile coordinates).
        for (const auto& [cxT, cyT] : checkpoints_)
            if (std::fabs(player_.x() - (cxT * T + T / 2.0f)) < T && player_.y() > cyT * T - 2 * T && player_.y() <= (cyT + 1) * T + 1) {
                const float sx = static_cast<float>(cxT * T + T / 2), sy = static_cast<float>((cyT + 1) * T);
                if (sx != spawnX_ || sy != spawnY_) playSE("CheckPoint");  // CheckPointFlag::vfunction38 (confirmed name)
                spawnX_ = sx;
                spawnY_ = sy;
            }
        // Touching the flagpole starts the goal sequence (when PlayerCanJumpOver == false, jumping above the top also triggers it).
        // A clear condition not met yet (ours, MM2 rule): no clear, a buzzer and its words; Mario plays on (goalAllowed).
        auto grabsFlag = [&](const Player& p) {
            return flagX_ >= 0 && std::fabs(p.x() - flagX_) < p.halfWidth() + 1 &&
                   (!flagCanJumpOver_ || p.y() > flagBaseY_ - 10 * T);
        };
        const bool hostGrab = grabsFlag(player_);
        const bool guestGrab = partner() && grabsFlag(partner_);
        if ((hostGrab || guestGrab) && goalAllowed() && finishContact(hostGrab, guestGrab)) {
            playSE("FlagDown");  // name confirmed (preload list); played on touching the pole: inferred
            goal_ = Goal::Slide;
            stats::bump(stats::StagesCleared);
            goalTicks_ = 0;
            score_ += goalseq::flagScore(flagBaseY_ - player_.y());  // by grab height [I]
            goalCd_ = {}; goalCd_.timeLeft = timeLeft_; goalCd_.fireworks = goalseq::fireworkCount(timeLeft_, level_.gameTheme);
            goalViaEvent_ = false; bursts_.clear();
            return;
        }
        if (player_.y() > level_.heightTiles * T + 48) { if (skyExitFall()) return; loseLife(); reportDeath(); return; }  // fell into a pit (a Sky Exit sends him back instead)
        if (hitFlashTicks_ > 0) --hitFlashTicks_;
        for (int hx, hy; player_.takeHeadHit(hx, hy);) hitBlock(hx, hy);  // every block the head bump hit (Player.cpp)
        ++playClock_;  // Options > Show realtime timer: the stage's play time in ticks
        if (++timeTicks_ >= 60) {  // timer: one unit per second (inferred)
            timeTicks_ = 0;
            if (timeLeft_ > 0 && --timeLeft_ == 0) { invincibleTicks_ = 0; player_.setBig(false); clearForm(); hp_.hp = 1; hurtPlayer(); return; }
            if (timeLeft_ == 100) { hurryUp_ = true; if (!demo_) Audio::get().restartBGM("HurryUp", false); }  // the title demo leaves the music to the menu  // 100 left: inferred
        }
        updateItems();
        updateFormAbilities(input_.run && !prevRun_ && frozenTicks_ == 0);
        updateBoomerangs(input_.run && !prevRun_ && frozenTicks_ == 0);
        updateFireballs(input_.run && !prevRun_ && frozenTicks_ == 0);
        updateBubbles(input_.run && !prevRun_ && frozenTicks_ == 0);
        prevRun_ = input_.run;
        if (invincibleTicks_ > 0) --invincibleTicks_;
        if (starTicks_ > 0) --starTicks_;
        updateRoadmap();
        updateItemBox();  // button 6 / A drops the item box's item (LevelViewerAbilities.cpp)
        updateCarry();  // the held shell follows Mario or is let go (LevelViewerAbilities.cpp)
        updateEnemies();
        if (dyingTicks_ == 0) updateV78Objects();
        followCamera();
        pushByAutoScroll();
    } else {
        const bool fast = SDL_GetModState() & KMOD_SHIFT;
        camX_ += scrollX_ * (fast ? 12.0 : 4.0);
        camY_ += scrollY_ * (fast ? 12.0 : 4.0);
        const double maxX = std::max(0, level_.widthTiles * T - screenLayout().worldW);
        const double minY = cameraMinY(level_.heightTiles * T), maxY = std::max(minY, cameraMaxY(level_.heightTiles * T));
        camX_ = std::clamp(camX_, 0.0, maxX);
        camY_ = std::clamp(camY_, minY, maxY);
    }
}

// The one BGM channel, from the play state (status of each track below). Jingles play once.
void LevelViewer::updateMusic() {
    Audio& a = Audio::get();
    a.pump();
    if (dyingTicks_ > 0 || deathReported_) {
        // Silence (or the kept stage music, RestartBGMMethod 2): the death sound is the SE "Die" played once in loseLife().
    } else if (goal_ == Goal::Slide) {
        a.stopBGM();  // the music stops on the pole (inferred), the FlagDown sound plays
    } else if (goal_ != Goal::None || (b2_.seq != Batch2State::Seq::None && b2_.keepJingle)) {
        // The goal post / castle jingles run while goal_ is still None (runBatch2Sequence): the stage track below used to
        // take the channel back the next tick, so the stage music restarted at the tape (Beta 6 #15).
        if (!b2_.keepJingle) a.playBGM("LevelComplete", false);  // GameStateFlagDown::vfunction4 (confirmed); the castle / goal post jingles stay

    } else if (hurryUp_) {
        if (a.bgmFinished()) { hurryUp_ = false; a.restartBGM(bgm::loopTrack(starTicks_, areaBgmFile_.empty() ? areaBgm_ : areaBgmFile_, stageBgm())); }  // "HurryUp" (confirmed name)
    } else {
        // Starman (until 192 ticks are left, confirmed) > the 6050 BGM Area Mario is inside (BgmArea, confirmed) > the stage's own track
        // (music library song, else ThemeDefinition "BGM" or the theme name). See BgmChoice.h. Stage / area songs decode on a worker
        // (playBGMAsync never blocks a frame); the short Starman loop plays at once.
        const std::string track = bgm::loopTrack(starTicks_, areaBgmFile_.empty() ? areaBgm_ : areaBgmFile_, stageBgm());
        if (track == "Starman") a.playBGM(track);
        else a.playBGMAsync(track);
    }
}

// The animation Mario shows (names as in FUN_0063b240). Ground movement: "RunMax" from the style's MarioMinimumSpeedForRun
// while run is held, "Walk" below speed 2.0, "Run" above (confirmed; the run-held reading of the +0x470 check is ours).
std::string LevelViewer::playerAnimName(const SpriteSheet& look) const {
    if (dyingTicks_ > 0) return "DieFreeze";
    if (pipeEnterTicks_ > 0 || pipeExitTicks_ > 0) {
        if (pipeAnimHorz_) return "Walk";
        // A costume may have its own "PipeIn" / "PipeOut" (Hotel Mario faces the camera in pipes); others keep Crouch / Idle (ours).
        const char* own = pipeEnterTicks_ > 0 ? "PipeIn" : "PipeOut";
        if (look.animation(own)) return own;
        return pipeEnterTicks_ > 0 && pipeWarp_.dir == Warp::Down ? "Crouch" : "Idle";
    }
    if (throwTicks_ > 0 && form_ == powerup::Form::Fire) return "ThrowFire";
    if (throwTicks_ > 0 && form_ == powerup::Form::Bubble && look.animation("ThrowFire")) return "ThrowFire";  // MarioBubble's only throw pose
    if (throwTicks_ > 0 && form_ == powerup::Form::Boomerang) return "ThrowBoomerang";
    if (throwTicks_ > 0 && form_ == powerup::Form::Ice) return "ThrowIce";
    if (throwTicks_ > 0 && form_ == powerup::Form::Hammer) return "ThrowHammer";
    if (tailTicks_ > 0 && (form_ == powerup::Form::Raccoon || form_ == powerup::Form::Tanooki)) return "RaccoonAttack";
    if (dashTicks_ > 0 && form_ == powerup::Form::Shell) return "ShellSlide";
    if (dashTicks_ > 0 && form_ == powerup::Form::Penguin) return "PenguinSlide";
    if (player_.spinning() && form_ == powerup::Form::Propeller) return "PropellerJump";
    // On Yoshi (Mario state 0x37): the sheet's "Ride", "RideCommand" while Yoshi's tongue / spit pose runs (MarioSmall /
    // MarioBig .sprite have both [C names]; which pose when is [I]).
    if (yoshiMounted()) {
        const YoshiVehicle& yv = b3_.yoshis[static_cast<size_t>(b3_.yoshiRider)];
        if (yv.attackPose() && look.animation("RideCommand")) return "RideCommand";
        if (look.animation("Ride")) return "Ride";
    }
    if (b1_.vine >= 0) {
        // Climb frames (v5.22 animation picker, _global.c:253070-253120 [C]): state 0x22 (holding still) -> "ClimbIdle", or
        // "ClimbBackIdle" when the back view is on; 0x23 (moving) -> "Climb" (5 ticks a frame) or "ClimbBack". The back view is
        // the style's ThemeSettings "UseClimbBackForVine" (ThemeSetting +0x116 [C]; that the picker's vtable test 0x448 reads it is [I]).
        // A sheet without a frame keeps the plain one; never the walk / jump frames.
        const auto it = themeSettings_.raw().find("UseClimbBackForVine");
        const bool back = it != themeSettings_.raw().end() && (it->is_boolean() ? it->get<bool>() : it->is_number() && it->get<double>() != 0);
        const char* name = back ? (b1_.climbMoving ? "ClimbBack" : "ClimbBackIdle") : (b1_.climbMoving ? "Climb" : "ClimbIdle");
        if (look.animation(name)) return name;
        if (back && look.animation(b1_.climbMoving ? "Climb" : "ClimbIdle")) return b1_.climbMoving ? "Climb" : "ClimbIdle";
        return look.animation("ClimbIdle") || !look.animation("Climb") ? "ClimbIdle" : "Climb";
    }
    // Carrying: the style's Carry* frames (MarioSmall / MarioBig ... .sprite have CarryIdle / CarryRun / CarryJump / CarryCrouch /
    // CarryLookUp / CarrySwim and Kick [C]); a sheet without one falls back to the plain pose. Which pose when is ours [I].
    if (holding()) {
        auto pick = [&](const char* carry, std::string plain) { return look.animation(carry) ? std::string(carry) : plain; };
        if (player_.swimming() && !player_.onGround()) return pick("CarrySwim", "Swim");
        if (!player_.onGround()) return pick("CarryJump", player_.vy() < 0 ? "Jump" : "JumpDown");
        if (player_.crouching()) return pick("CarryCrouch", "Crouch");
        if (std::fabs(player_.vx()) > 0.05f) return pick("CarryRun", playeranim::groundAnim(player_.vx(), input_.run, marioMinRun_));
        if (input_.up) return pick("CarryLookUp", "Idle");
        return pick("CarryIdle", "Idle");
    }
    if (kickPoseTicks_ > 0 && look.animation("Kick")) return "Kick";
    // Spin jump (state 0x1b): the style's "SpinJump" (anim picker _global.c:252923 [C]); a sheet without it keeps the jump frames.
    if (player_.spinJump() && !player_.onGround() && look.animation("SpinJump")) return "SpinJump";
    if (airSpinTicks_ > 0 && !player_.onGround() && look.animation("AirSpin")) return "AirSpin";  // state 0x11 frames [C name]
    if ((pounding_ || poundLandAge_ >= 0) && look.animation("GroundPound")) return "GroundPound";  // states 0xe / 0xf / 0x10 [C name]
    // Swimming (Demo Mario frame function, states 0x15 / 0x16): sinking (vy > 0) "SwimIdle", rising / stroking "Swim" [C]. Before,
    // Mario showed his jump / fall frames under water.
    if (player_.swimming() && !player_.onGround() && look.animation("Swim"))
        return player_.vy() > 0.0f && look.animation("SwimIdle") ? "SwimIdle" : "Swim";
    if (!player_.onGround()) return player_.vy() < 0 ? "Jump" : player_.wallSliding() && look.animation("WallSlide") ? "WallSlide" : "JumpDown";
    if (player_.slopeSliding()) return look.animation("Slide") ? "Slide" : "Crouch";
    if (player_.crouching()) return "Crouch";
    if (player_.skidding()) return "Skid";
    if (std::fabs(player_.vx()) > 0.05f) return playeranim::groundAnim(player_.vx(), input_.run, marioMinRun_);
    return "Idle";
}

// Once per tick: the animation age (ticks since the animation group began, the original's state age) and the walk step
// counter (ControllableObject::vfunction52: +1 on the ticks where age % period == 0, period by speed; see PlayerAnim.h).
void LevelViewer::stepPlayerAnim() {
    const std::string name = playerAnimName(mario_);
    const std::string group = playeranim::isWalkAnim(name) ? std::string("Walk") : name;
    if (group != animGroup_) { animGroup_ = group; animAge_ = 0; }
    else ++animAge_;
    if (playeranim::isWalkAnim(name) && animAge_ % playeranim::walkPeriod(player_.vx()) == 0) ++walkStep_;
    if (styleWalkStride_ > 0.0f && playeranim::isWalkAnim(name)) walkCycles_ += std::fabs(player_.vx()) / styleWalkStride_;
}

// Which frame of `look` shows: the sheet animation's Delay (else the original's default for that animation), looping or
// play-once, counted in ticks since the state began (or walk steps). Confirmed rule, see PlayerAnim.h.
LevelViewer::MarioPose LevelViewer::poseFor(const SpriteSheet& look, const std::string& marioAnim, const std::string& sheetAnim) const {
    MarioPose pose;
    pose.anim = marioAnim;
    const SpriteAnimation* anim = look.animation(sheetAnim);
    if (!anim || anim->frames.empty()) anim = look.animation("Idle");
    if (!anim || anim->frames.empty()) return pose;
    const playeranim::Timing t = playeranim::timing(marioAnim, anim->delay, marioSameSpeedAnim_);
    int counter = t.stepCounter ? walkStep_ : animAge_;
    if (marioAnim == "ThrowFire" || marioAnim == "ThrowBoomerang") counter = std::max(0, 8 - throwTicks_);  // elapsed since the throw (ours)
    if (marioAnim == "RideCommand" && yoshiMounted())  // 0x16 - Yoshi's pose timer (Demo 2.1 [C]): a spit (12) starts on the last frame
        counter = std::max(0, YoshiVehicle::kTonguePose - b3_.yoshis[static_cast<size_t>(b3_.yoshiRider)].attackPoseTicks());
    // Landing stall 0xf / press 0x10: the picker passes "GroundPound" through FUN_005a5f70, the animation's last frame (traced: sprite
    // 47 of 42..47 the whole stall) [C], whatever the flip reached before landing.
    if (marioAnim == "GroundPound" && poundLandAge_ >= 0) counter = 1 << 20;
    pose.frames = static_cast<int>(anim->frames.size());
    if (t.stepCounter && styleWalkStride_ > 0.0f) counter = static_cast<int>(walkCycles_ * pose.frames);  // by distance (ours)
    pose.delay = t.delay;
    pose.slot = playeranim::frameSlot(counter, pose.frames, t.delay, t.once);
    pose.frame = anim->frames[static_cast<size_t>(pose.slot)];
    return pose;
}

LevelViewer::MarioPose LevelViewer::marioPose() const {
    const SpriteSheet& look = marioLook();
    const std::string a = playerAnimName(look);
    return poseFor(look, a, a);
}

void LevelViewer::setPartner(bool connected, const PlayerInput& input) {
    if (connected && !partnerActive_) {
        lanStartLives_ = lives_;
        lanStartCoins_ = coins_;
        lanStartScore_ = score_;
    }
    if (!connected && partnerActive_) {
        // If the guest leaves while the host is spectating, honour the host's finish.
        if (firstFinisher_ == 1 && goal_ == Goal::None && !clearedReported_ && playing())
            reportCleared(level_.raw.value("NextStageName", std::string()));
        firstFinisher_ = 0;
        guestCoins_ = 0;
        partnerSpawned_ = false;
        releaseInput();
    }
    partnerActive_ = connected;
    partnerInput_ = connected ? input : PlayerInput{};
}

bool LevelViewer::finishContact(bool lead, bool buddy) {
    if (!lead && !buddy) return false;
    if (!partnerActive_ || firstFinisher_ || (lead && buddy)) return true;
    firstFinisher_ = lead ? 1 : 2;
    if (lead) {
        // Keep the shared world intact. Hand the player slot and camera to the remaining runner.
        dropCarry();
        player_.spawn(partner_.x(), partner_.y());
        player_.setFacing(partner_.facing());
        prevPX_ = player_.x();
        prevPY_ = player_.y();
        input_ = partnerInput_;
        followCamera(true);
    }
    partnerSpawned_ = false;
    playSE("Goal");
    return false;
}

void LevelViewer::replayLan() {
    if (lanFinished() != 3) return;
    if (stage_ != 0) switchStage(0);
    setRunStats(lanStartLives_, lanStartCoins_, lanStartScore_);
    releaseInput();
    partnerInput_ = {};
    startPlaytest();
}

void LevelViewer::spawnPartner() {
    // Copy the stage's physics profile and water callback, never the host's held objects.
    partner_ = player_;
    partner_.setRide(0, 0, 0);
    partner_.setCostume(0, 0);
    partner_.setGiant(false);
    partner_.setBig(false);
    partner_.setInvincible(false);
    partner_.setFrog(false);
    partner_.setFloat(false);
    partner_.setPropeller(false);
    partner_.setWeird(false);
    partner_.setExtraJumps(0);
    partner_.spawn(player_.x(), player_.y());
    partnerPrevX_ = partner_.x();
    partnerPrevY_ = partner_.y();
    partnerShield_ = 70;
    partnerSpawned_ = true;
}

void LevelViewer::tickPartner() {
    if (!partnerSpawned_) spawnPartner();
    Player& p = partner_;
    partnerPrevX_ = p.x();
    partnerPrevY_ = p.y();
    const bool grounded = p.onGround();
    const PlayerInput in = abilityInput(partnerInput_);
    p.tick(in, [this](int tx, int ty) { return collisionFor(tx, ty, kMoverPlayer); }, stageGravity_);
    if (grounded && !p.onGround() && p.vy() < 0) {
        cc_.jumped = true;
        playSE("JumpSmall");
    }
    // A shared camera. Regroup after a pit, a warp or falling behind the host.
    if (p.y() > level_.heightTiles * T + 32 || p.x() < camX_ - 16 ||
        p.y() > camY_ + screenLayout().worldH + 24 || p.y() < camY_ - 64 ||
        p.x() > camX_ + screenLayout().worldW + 32) {
        spawnPartner();
        return;
    }
    const float right = float(camX_ + screenLayout().worldW) - p.halfWidth();
    if (p.x() > right) p.setFeetX(right);
    for (int x, y; p.takeHeadHit(x, y);) hitBlock(x, y, false, true);
    if (partnerShield_) --partnerShield_;
    for (Enemy& e : enemies_) {
        if (e.held() || e.bubbled() || e.state() == Enemy::State::Gone || e.state() == Enemy::State::KnockedAway ||
            e.state() == Enemy::State::Squashed || std::fabs(e.x() - p.x()) >= p.halfWidth() + e.solidHalfWidth() ||
            p.y() <= e.y() - e.solidHeight() || p.y() - p.height() >= e.y()) continue;
        if (p.vy() >= 0 && partnerPrevY_ <= e.y() - e.solidHeight() * 0.5f) {
            if (e.frozen()) { p.standOn(e.y() - e.solidHeight()); continue; }
            if (e.stomp(p.x())) {
                p.bounce(in.jump);
                score_ += 100;
                playSE("Stomp");
                break;
            }
        }
        if (!partnerShield_) { spawnPartner(); break; }
    }
}

void LevelViewer::drawPartner(int cx, int cy, double alpha) {
    const auto& p = partner_;
    std::string name = "Idle";
    if (!p.onGround()) name = p.swimming() ? "Swim" : p.vy() < 0 ? "Jump" : "JumpDown";
    else if (p.crouching()) name = "Crouch";
    else if (std::fabs(p.vx()) > 0.05f) name = playeranim::groundAnim(p.vx(), partnerInput_.run, marioMinRun_);
    auto anim = mario_.animation(name);
    if (!anim || anim->frames.empty()) anim = mario_.animation(p.onGround() ? "Idle" : "Jump");
    if (!anim || anim->frames.empty()) anim = mario_.animation("Idle");
    if (!anim || anim->frames.empty()) return;
    const int delay = anim->delay > 0 ? anim->delay : playeranim::walkPeriod(p.vx());
    int i = anim->frames[(tick_ / std::max(1, delay)) % anim->frames.size()];
    if (i < 0 || i >= int(mario_.frames.size())) return;
    SDL_Texture* tex = textures_->get(mario_.image);
    if (!tex) return;
    const SpriteFrame& f = mario_.frames[i];
    const bool left = p.facing() < 0;
    double x = partnerPrevX_ + (p.x() - partnerPrevX_) * alpha - (left ? f.w - f.ox : f.ox);
    double y = partnerPrevY_ + (p.y() - partnerPrevY_) * alpha - f.oy;
    SDL_Rect src{f.x, f.y, f.w, f.h};
    drawTextureEx(renderer_, tex, &src, worldDst(x, y, f.w, f.h, cx, cy), 0,
                  left ? SDL_FLIP_HORIZONTAL : SDL_FLIP_NONE);
}

void LevelViewer::drawPlayer(int cx, int cy, double alpha) {
    drawPlayerSprite(cx, cy, alpha);
    drawWornHelmet(cx, cy);  // Anthony: the hat in front of Mario (it drew behind him: his cap showed through)
}

void LevelViewer::drawPlayerSprite(int cx, int cy, double alpha) {
    playerSpriteDrawn_ = false;
    // [I] Mario walks into the castle door and is hidden behind it (the decomp has no explicit hide; the door picture is drawn
    // over him, GoalPoint.c vf40). Hidden once he reaches the door during the walk / tally of a flag-pole clear.
    if (goalX_ >= 0 && !goalViaEvent_ && (goal_ == Goal::Walk || goal_ == Goal::Done) && player_.x() >= goalX_ - 2.0f) return;
    // Costume: its own sheet (the pre-mirrored copy when facing left); while dying Mario's own frames (ours: the
    // costume sheets have no death frame).
    const bool facingLeft = player_.facing() < 0;
    const costume::Sheet* worn = nullptr;
    if (roadmapCharacter_ && dyingTicks_ == 0) {
        worn=facingLeft && !characterSheets_[1].sheet.frames.empty()?&characterSheets_[1]:&characterSheets_[0];
        if(worn->sheet.frames.empty())worn=nullptr;
    } else if (costume_ >= 0 && player_.big() && !hasForm() && dyingTicks_ == 0) {
        worn = facingLeft && !costumeSheets_[1].sheet.frames.empty() ? &costumeSheets_[1] : &costumeSheets_[0];
        if (worn->sheet.frames.empty()) worn = nullptr;
    }
    const SpriteSheet& look = worn ? worn->sheet : marioLook();
    if (look.frames.empty()) return;
    SDL_Texture* sheet = textures_->get(look.image);
    if (!sheet) return;
    if (shapeActive_ && !shapeTo_.big && shapeTick_ % 2) return;  // shrinking: drawn on even ticks only (MarioBase draw, shape 1) [C]
    if (invincibleTicks_ > 0 && dyingTicks_ == 0 && loseHpTicks_ == 0 && !shapeActive_ && (invincibleTicks_ / 2) % 2) return;  // blink
    if (loseHpTicks_ > 0 && loseHpBlink_ && tick_ % 4 >= 2) return;  // GameStateLoseHP: drawn when t % 4 < 2 (confirmed)

    const std::string marioAnim = playerAnimName(look);
    const std::string sheetAnim = worn ? costume::animationFor(marioAnim) : marioAnim;
    const int frameIndex = poseFor(look, marioAnim, sheetAnim).frame;
    if (frameIndex < 0 || frameIndex >= static_cast<int>(look.frames.size())) return;
    const SpriteFrame& f = look.frames[frameIndex];

    // A jump longer than kSnapPx in one tick (warp, pipe exit, door, respawn) snaps instead of sliding (Interp.h).
    if (std::fabs(player_.x() - prevPX_) > kSnapPx || std::fabs(player_.y() - prevPY_) > kSnapPx) alpha = 1.0;
    const double px = prevPX_ + (player_.x() - prevPX_) * alpha;
    double py = prevPY_ + (player_.y() - prevPY_) * alpha;
    // On Yoshi: drawn on his back, 13 px above the feet (8 crouching or with the tongue out) (FUN_00506a40 [C]).
    if (yoshiMounted()) py -= b3_.yoshis[static_cast<size_t>(b3_.yoshiRider)].riderLift(player_.crouching());
    const bool flip = facingLeft;
    const float ox = flip ? f.w - f.ox : f.ox;
    SDL_Rect src{f.x, f.y, f.w, f.h};
    // Mega Mushroom: the big sheet drawn at 2x, feet kept in place (ours; the MarioGiant sheet is laid out at 4x).
    // Pixel mode: Mario's screen X is rounded once (followPixel), so he never flickers between two pixels while the
    // camera eases after him. Free (smooth) rendering keeps its float positions.
    // A costume whose art sits off its anchor gets a draw offset (costume::drawOffset; the sweep found them); never the box.
    const costume::DrawOffset fix = (worn && !roadmapCharacter_ && costume_ >= 0) ? costume::drawOffset(costume_) : costume::DrawOffset{};
    const float gs = player_.giant() ? 2.0f : 1.0f;  // giant: the offset scales with the sprite
    const double dx = (player_.giant() ? px - ox * 2.0f : px - ox) + (flip ? -fix.dx : fix.dx) * gs;
    const double dxDraw = (playing_ && !worldFree()) ? followPixel(dx, camDrawX_, cx) : dx;
    WorldDst dst = player_.giant() ? worldDst(dxDraw, py - f.oy * 2.0f + fix.dy * gs, f.w * 2, f.h * 2, cx, cy)
                                   : worldDst(dxDraw, py - f.oy + fix.dy, f.w, f.h, cx, cy);
    playerDraw_ = {dst.ix, cx, dx, camDrawX_, true};
    {  // a worn helmet goes on this frame's "Helmet" point (drawWornHelmet), mirrored when facing left
        const float k = player_.giant() ? 2.0f : 1.0f;
        float hx = f.hx, hy = f.hy;
        if (!f.hasHelmet) {  // a sheet without the point (costumes): about the same spot [I]
            hx = 0;
            hy = player_.height() <= 16.0f ? -8.0f : -(player_.height() - 11.0f);
        }
        helmetAtX_ = dxDraw + ox * k + (flip ? -hx : hx) * k;
        helmetAtY_ = py + hy * k;
    }
    // Super jump charged (card SuperJump, SMB2): Mario flashes gold while the jump is ready.
    const bool flash = superCharged() && player_.onGround() && (tick_ / 3) % 2 == 0;
    if (flash) SDL_SetTextureColorMod(sheet, 255, 215, 60);
    drawTextureEx(renderer_, sheet, &src, dst, 0, flip ? SDL_FLIP_HORIZONTAL : SDL_FLIP_NONE);
    if (flash) SDL_SetTextureColorMod(sheet, 255, 255, 255);
    // Debug overlay (MVR_SHOW_HITBOX=1): the player's collision box, magenta.
    if (showHitboxes()) {
        SDL_SetRenderDrawColor(renderer_, 255, 0, 255, 255);
        const float bh = player_.height();
        SDL_Rect r{static_cast<int>(std::lround(px - player_.halfWidth())) - cx, static_cast<int>(std::lround(py - bh)) - cy,
                   static_cast<int>(player_.halfWidth() * 2), static_cast<int>(std::lround(bh))};
        SDL_RenderDrawRect(renderer_, &r);
    }
    playerSpriteDrawn_ = true;
}

void LevelViewer::render(double alpha) {
    // No box until this frame's flushLevelMessage() queues one: an early return below never leaves last frame's box (and its
    // portrait texture pointer) for the UI pass.
    dlg_.on = false;
    dlg_.portrait = nullptr;
    classicText_.lines.clear();
    // The device was reset: the pictures load again before anything is drawn (the stage and the run are left alone).
    if (texturesResets_ != gRenderResets) reloadStyleTextures();
    warmFormSheet();
    const EnvLook envLook = environmentLook(static_cast<uint32_t>((clearOverride_ >= 0 ? clearOverride_ : theme_.bgColor) & 0xFFFFFF));  // Environment 3 / 4 / 5
    const int bg = static_cast<int>(envLook.sky);
    SDL_SetRenderDrawColor(renderer_, (bg >> 16) & 0xff, (bg >> 8) & 0xff, bg & 0xff, 255);
    SDL_RenderClear(renderer_);
    if (!error_.empty()) return;

    // Pixel-perfect: one interpolated camera, rounded to whole pixels; every sprite is drawn at lround(world pos) -
    // camera, so Mario, enemies, items and tiles move together (truncating the camera while rounding sprites made
    // Mario shimmer by a pixel against the world).
    // Free rendering (ours): the same whole-pixel camera for the tile loops, plus its exact fraction as one shared
    // sub-pixel shift (TextureCache.h), and sprites at their float positions: one float transform for everything.
    // The editor's own canvas stays on whole pixels (its overlays are drawn that way).
    // Not ticking (pause, a menu over the level, the editor canvas): draw the newest state, not a mix of the last two.
    // A camera jump longer than a screen step (warp, pipe, door) snaps (Interp.h kSnapPx).
    if (lastTickMs_ == 0 || SDL_GetTicks64() - lastTickMs_ > 50) alpha = 1.0;
    alpha_ = alpha;
    if (std::fabs(camX_ - prevCamX_) > kSnapPx || std::fabs(camY_ - prevCamY_) > kSnapPx) alpha = 1.0;
    int cx = cameraPixel(prevCamX_, camX_, alpha);
    int cy = cameraPixel(prevCamY_, camY_, alpha);
    // Screen shake (POW, Yoshi's ground pound, Sledge Bros' landing: b3_.quakeTimer): the world view jumps up and down by
    // 2 px every 2 ticks at the default strength. Options > Screen shake (Demo 2.1 config "ScreenShakeStrength": 0 none,
    // 50 default, 100 twice as strong [C strings]); 0 is exactly no offset. The HUD is drawn apart and never shakes.
    const int shakeY = playing_ && b3_.quakeTimer > 0 && shakeStrength_ > 0
                           ? ((b3_.quakeTimer >> 1) & 1 ? 1 : -1) * std::max(1, static_cast<int>(std::lround(2.0 * shakeStrength_ / 50.0)))
                           : 0;
    cy += shakeY;
    const double camFX = prevCamX_ + (camX_ - prevCamX_) * alpha, camFY = prevCamY_ + (camY_ - prevCamY_) * alpha + shakeY;
    camDrawX_ = camFX;
    camDrawY_ = camFY;
    const bool freeCam = worldFree() && playing_;
    // Pixel mode, playing: every worldDst picture snaps relative to the exact camera (TextureCache.h setWorldCamera), the same
    // rule as Mario, so enemies, items, platforms and projectiles never flicker between two pixels as the camera eases.
    struct CameraSnapScope { ~CameraSnapScope() { setWorldCamera(false); } } cameraSnapScope;
    setWorldCamera(playing_ && !freeCam && !worldFree(), camFX, camFY);
    if (freeCam) {
        cx = static_cast<int>(std::floor(camFX));
        cy = static_cast<int>(std::floor(camFY));
        setWorldSubpixel(cx - camFX, cy - camFY);
    }
    struct SubpixelReset {
        ~SubpixelReset() { setWorldSubpixel(0, 0); }
    } subpixelReset;

    if (showSceneLayer(SceneLayer::Background) && backdrop3d_.active()) {
        MVR_PROF(0, "layers3d");
        const ScreenLayout& sl = screenLayout();
        backdrop3d_.draw(renderer_, freeCam ? camFX : cx, freeCam ? camFY : cy, sl.worldW, sl.worldH, level_.heightTiles * 16, static_cast<double>(tick_) / 60.0);
    } else
    if (showSceneLayer(SceneLayer::Background)) { MVR_PROF(0, "layers"); backdrop_.drawLayers(renderer_, *textures_, freeCam ? camFX : cx, freeCam ? camFY : cy, tick_, envLook.layers); }
    if (showSceneLayer(SceneLayer::Decorations)) { MVR_PROF(1, "decor"); backdrop_.drawDecorations(renderer_, *textures_, cx, cy, tick_, envLook.objects); }
    // The main tile layer in two passes. Stage::vfunction14 @0049add0 [C] draws a main-layer tile whose id is in the
    // decoration set (FUN_004930d0 @004930d0 [C]: 0x20-0x22, 0x36, 0x46-0x4f, 0x52, 0x53, 0x55, 0x57-0x5f, 0x62, 0x63, 0x65,
    // 0x67-0x6f) at priority 7 instead of 15: behind back pixel art, vines, Semi Solid bodies and water (14), so those cover
    // it. The rest of the layer (ground, blocks: 15) comes after them, as before.
    auto tilePass = [&](bool decorationSet) {
        SDL_Texture* sheet = (hideTiles_ || !showSceneLayer(SceneLayer::Tiles)) ? nullptr : textures_->get(theme_.tileImage);
        if (!sheet) return;
        int sheetW = 0, sheetH = 0;
        textureSize(sheet, &sheetW, &sheetH);
        const int perRow = std::max(1, sheetW / T);
        const int maxId = perRow * (sheetH / T);
        struct TileTintReset {
            SDL_Texture* t;
            ~TileTintReset() { SDL_SetTextureColorMod(t, 255, 255, 255); }
        } tileTintReset{sheet};
        SDL_SetTextureColorMod(sheet, (envLook.tiles >> 16) & 255, (envLook.tiles >> 8) & 255, envLook.tiles & 255);  // Environment 3 / 4: dark tile layer
        for (int ty = cy / T; ty <= (cy + screenLayout().worldH) / T; ++ty)
            for (int tx = cx / T; tx <= (cx + screenLayout().worldW) / T; ++tx) {
                if (tx < 0 || ty < 0 || tx >= level_.widthTiles || ty >= level_.heightTiles) continue;
                const int id = display_[static_cast<size_t>(ty) * level_.widthTiles + tx];
                if (isDecorationTile(id) != decorationSet) continue;
                if (isSlopeTile(static_cast<uint16_t>(id))) { drawTile(static_cast<uint16_t>(id), tx * T - cx, ty * T - cy); continue; }
                // Custom Blocks 900-907 and tile overrides (Import TileSet): drawn from their level picture (CustomBlock.h).
                if (id != 0 && (CustomBlocks::isCustom(id) || !custom_.overrides.empty()) &&
                    drawTilePicture(id, tx * T - cx, ty * T - cy + bumpOffset(tx, ty)))
                    continue;
                if (id == 0) continue;
                // No picture in this sheet (past its end, like the Marimba Block 256 in a 16-row sheet, or a blank note-block
                // cell): the fallback chain's (fallbackTile). Anthony: the NSMBU Marimba Block was invisible, so a hit showed nothing.
                if (id >= maxId || (noteKind(static_cast<uint16_t>(id)) != NoteKind::None && !textures_->tileHasArt(theme_.tileImage, id))) {
                    const SDL_Rect fdst{tx * T - cx, ty * T - cy + bumpOffset(tx, ty), T, T};
                    if (drawDerivedMarimba(id, fdst)) continue;  // NSMB family: its own Music Block, recoloured
                    SDL_Texture* ft = nullptr;
                    SDL_Rect fsrc{};
                    if (fallbackTile(id, ft, fsrc)) drawTexture(renderer_, ft, &fsrc, &fdst);
                    continue;
                }
                if (id == 82 || id == 83 || id == 85 || id == 98 || id == 99 || id == 101) continue;
                if (id == 3 && playing_) continue;  // hidden blocks are invisible in play
                int art = id;
                if (tileCollision(static_cast<uint16_t>(id)) == TileCollision::SemiSolid && (art = semiArtTile(id)) < 0) continue;
                SDL_Rect src{(art % perRow) * T, (art / perRow) * T, T, T};
                SDL_Rect dst{tx * T - cx, ty * T - cy + bumpOffset(tx, ty), T, T};
                drawTexture(renderer_, sheet, &src, &dst);
                if (ty > 0 && GroundAutoTile::isGround(static_cast<uint16_t>(id))) {  // the top layer of a slope above spills in
                    const int above = display_[static_cast<size_t>(ty - 1) * level_.widthTiles + tx];
                    if (isSlopeTile(static_cast<uint16_t>(above))) drawSlopeSpill(above - 768, dst.x, dst.y);
                }
            }
    };
    // Pipe roots in the ground (tile layer 2, priority 20): before the decoration tiles (22) and the main layer (33).
    if (!hideObjects_ && showSceneLayer(SceneLayer::Objects)) drawPipeRoots(cx, cy);
    { MVR_PROF(11, "tiles7"); tilePass(true); }
    // Background pixel art (6040 / 6044 / 6063 without IsFront): layer 0xE, the Semi Solid body's layer, behind the tiles
    // (PixelArt.h; confirmed layer numbers, relative order inferred). It used to be drawn after the tiles and could
    // cover the ground (tests/layer_order_audit.cpp).
    if (!hideObjects_ && showSceneLayer(SceneLayer::Decorations)) { drawPixelArt(cx, cy, DrawPass::Back); drawGizmoArt(cx, cy, DrawPass::Back); }
    // Vines: priority 14 like the map objects below, but Stage::vfunction9 @00499de0 submits the event list (6000s, Vine) before the
    // map objects, and equal priorities keep call order, so Semi Solid bodies / Wall / Water (14) cover the vines (docs/layer_order.md).
    if (!hideObjects_ && showSceneLayer(SceneLayer::Objects)) drawBatch1(cx, cy, true);  // vines: priority 14, behind the tiles
    if (!hideObjects_ && showSceneLayer(SceneLayer::Enemies)) drawBatch3Back(cx, cy);  // Rocky Wrench in its hole: priority 14
    if (!hideTiles_ && showSceneLayer(SceneLayer::Platforms)) { MVR_PROF(2, "backstruct"); drawBackStructures(cx, cy, DrawPass::Back); }  // water / one-way platforms sit behind the tile layer

    // Liquids behind the tiles: the cells of Water / Poison / Lava objects under a main tile (decoration layer, 20). The
    // main-layer liquid (73) and the stage-wide liquid (74) come after the pipes, see below.
    if (showSceneLayer(SceneLayer::Liquids)) { MVR_PROF(3, "liquids"); drawLiquids(cx, cy, false); }
    if (showSceneLayer(SceneLayer::Items)) drawItems(cx, cy, true);  // items rising out of blocks sit behind the tiles
    if (!emergingEnemies_.empty() && !hideObjects_ && showSceneLayer(SceneLayer::Enemies)) {  // so do enemies popping out of a block
        std::vector<Enemy> rising;
        for (EmergingEnemy& em : emergingEnemies_) rising.push_back(em.enemy);
        rising.swap(enemies_);  // drawEnemies draws enemies_ (no interpolation for this list: it is not saved)
        drawEnemies(cx, cy, DrawPass::Mid);
        rising.swap(enemies_);
    }
    if (playing_ && (pipeEnterTicks_ > 0 || pipeExitTicks_ > 0)) drawPlayer(cx, cy, alpha);  // sliding inside a pipe: drawn behind tiles and pipe structures
    // Tiles: id n -> frame n in the 16-wide tile sheet (16x16 px each).
    MVR_PROF(4, "tiles+rest");
    // Piranha Plants moving in / out of a pipe: 32 in Demo 2.1 (FUN_0046d530 [C]), behind the tile layer (33) and every pipe.
    if (!hideObjects_ && showSceneLayer(SceneLayer::Enemies)) { MVR_PROF(5, "enemiesB"); drawEnemies(cx, cy, DrawPass::Back); drawVariantPiranhas(cx, cy); }
    if (!hideObjects_ && showSceneLayer(SceneLayer::Objects)) drawGoalPosts(cx, cy, 0);  // Goal Post left post: 32 (FUN_004ea2f0 [C])
    { MVR_PROF(11, "tiles"); tilePass(false); }
    // Objects whose Layer box says "In front of the ground" (ours).
    if (!hideObjects_ && showSceneLayer(SceneLayer::Decorations)) { drawPixelArt(cx, cy, DrawPass::Mid); drawGizmoArt(cx, cy, DrawPass::Mid); }
    if (!hideTiles_ && showSceneLayer(SceneLayer::Platforms)) drawBackStructures(cx, cy, DrawPass::Mid);

    if (!hideObjects_) {
        if (showSceneLayer(SceneLayer::Objects)) {
            { MVR_PROF(6, "structures"); drawStructures(cx, cy); }
            { MVR_PROF(7, "objects"); drawObjects(cx, cy); }
            objBand_ = ObjBand::Low;  // hazards 36, NPC 39, gizmos / events 46
            { MVR_PROF(8, "v78"); drawV78Objects(cx, cy); }
        }
    }
    // The object lists of one Demo 2.1 band (objBand_): every list draws only in its own band, then back to Low.
    auto objectBand = [&](ObjBand b) {
        if (hideObjects_ || !showSceneLayer(SceneLayer::Objects)) return;
        objBand_ = b;
        drawV78Objects(cx, cy);
        objBand_ = ObjBand::Low;
    };
    if (showSceneLayer(SceneLayer::Platforms)) {
        MVR_PROF(9, "platforms");
        drawPlatforms(cx, cy);
        drawRoadmap(cx, cy);
    }
    // Demo 2.1 order [C] (docs/layer_order.md): items 47, enemies 59, Yoshi 61, Mario 67 (his worn helmet 69 with him), vehicles /
    // helmets 69, projectiles and Yoshi's tongue 70, MapObjectPipe and the Goal Post's right post 71, main-layer / stage liquid
    // 73-74, Boo / Bumper / Grinder 75, front pixel art 76, effects 81. (7.8 has Mario under
    // items and enemies: docs/layer_order.md "Anthony decides".)
    if (showSceneLayer(SceneLayer::Items)) { MVR_PROF(12, "items"); drawItems(cx, cy, false); }
    if (!hideObjects_ && showSceneLayer(SceneLayer::Objects)) drawGoalPosts(cx, cy, 1);  // the bar: 47
    objectBand(ObjBand::Enemy);
    if (!hideObjects_ && showSceneLayer(SceneLayer::Enemies)) {
        MVR_PROF(15, "enemiesF");
        drawEnemies(cx, cy, DrawPass::Mid);
        if (!tongueEnemies_.empty()) {  // on Yoshi's tongue: an enemy (59), so it goes in under Yoshi's head (61)
            tongueEnemies_.swap(enemies_);  // drawEnemies draws enemies_ (no interpolation for this list: it is not saved)
            for (DrawPass p : {DrawPass::Back, DrawPass::Mid, DrawPass::Front}) drawEnemies(cx, cy, p);
            tongueEnemies_.swap(enemies_);
        }
    }
    objectBand(ObjBand::Yoshi);
    if (playing_ && !scenery_) {  // the title background has no Mario (setScenery)
        // Frozen Mario: tinted ice blue (stand-in for the FrozenIce block, placed by eye).
        if (frozenTicks_ > 0) noteFallback("STANDIN", "frozen Mario: blue tint instead of the FrozenIce block art");
        const Uint8 g = frozenTicks_ > 0 ? 210 : 255, rr = frozenTicks_ > 0 ? 150 : 255;
        SpriteSheet noForm;
        SpriteSheet* wornForm = const_cast<SpriteSheet*>(formSheet());  // the form worn now (loads it if needed)
        if (!wornForm) wornForm = &noForm;
        for (SpriteSheet* sh : {&mario_, &marioBig_, wornForm, &costumeSheets_[0].sheet, &costumeSheets_[1].sheet})
            if (SDL_Texture* t = sh->frames.empty() ? nullptr : textures_->get(sh->image)) SDL_SetTextureColorMod(t, rr, g, 255);
        if (pipeEnterTicks_ == 0 && pipeExitTicks_ == 0) {
            MVR_PROF(13, "player");
            setStereoDepth(-0.15f);  // 3DS 3D: Mario a little in front of the level (ours)
            if (partner()) drawPartner(cx, cy, alpha);
            drawPlayer(cx, cy, alpha);
            setStereoDepth(0);
        }
        if (frozenTicks_ > 0)
            for (SpriteSheet* sh : {&mario_, &marioBig_, wornForm, &costumeSheets_[0].sheet, &costumeSheets_[1].sheet})
                if (SDL_Texture* t = sh->frames.empty() ? nullptr : textures_->get(sh->image)) SDL_SetTextureColorMod(t, 255, 255, 255);
    }
    // Objects whose Layer box says "Over Mario" (ours); front pixel art comes after the pipes (76, drawBatch2Front).
    if (!hideTiles_ && showSceneLayer(SceneLayer::Platforms)) drawBackStructures(cx, cy, DrawPass::Front);
    if (!hideObjects_ && showSceneLayer(SceneLayer::Enemies)) drawEnemies(cx, cy, DrawPass::Front);
    objectBand(ObjBand::High);  // Shoe / Clown Car / helmets 69, projectiles 70
    if (!hideObjects_ && showSceneLayer(SceneLayer::Objects)) drawYoshiTongues(cx, cy);  // 70: over Yoshi and his rider
    if (!hideObjects_ && showSceneLayer(SceneLayer::Objects)) {
        drawStructures(cx, cy, true);  // pipes: 71, above Mario (67) and enemies (59)
        drawGoalPosts(cx, cy, 2);      // Goal Post right post: 71, over Mario
    }
    // Main-layer liquid 73 and the stage-wide liquid 74 (BgLiquidBase): over Mario, the enemies and the pipes, under Boo /
    // Bumper / Grinder (75) [C]. Checked against 2.1 with the draw check (tools/accuracy/parity, phase 3). They had been held
    // behind the tiles since the 2026-12-01 layer audit (lava rows over grass on Discord levels): those rows were the stage
    // liquid drawn without 2.1's rules (no Environment 3 lava, a body down to the screen bottom).
    if (showSceneLayer(SceneLayer::Liquids)) drawLiquids(cx, cy, true);
    objectBand(ObjBand::Top);  // Boo, Bumper, Grinder, Fire Bar balls 75
    if (showSceneLayer(SceneLayer::Foreground)) {
        MVR_PROF(14, "front");
        drawWarpZoneText(cx, cy, true);  // IsFront text and art stay above actors
        drawBatch2Front(cx, cy);
        drawCastleFront(cx, cy);
        drawFireworks(cx, cy);
        drawSnow(cx, cy);
    }
    if (!hideObjects_ && showSceneLayer(SceneLayer::Objects)) {
        drawEffects(cx, cy);      // effects: 81, above everything in the level
        drawCratePieces(cx, cy);  // EffectCrateDebris: 0x51 = 81 too (vf55 @004cd0d0 [C])
    }
    if (!hideObjects_) drawSpeech(cx, cy);
    { MVR_PROF(10, "darkness"); drawDarkness(cx, cy); }
    if (showHitboxes()) drawHitboxes(cx, cy);
    flushLevelMessage();  // NPC / Message Block / princess box: above every layer and sprite
}

void LevelViewer::renderHudPreview(int screenW) {
    if (!hudLoaded_ || hideHud_) return;
    HudValues hv;
    hv.character = static_cast<HudValues::Character>(character::hudIndex(character_));
    hv.lives = lives_;
    hv.coins = coins_;
    hv.score = score_;
    hv.time = timeLeft_;
    hv.worldName = hudWorldName();
    if (hp_.enabled) { hv.hp = hp_.hp; hv.hpMax = hp_.max; hv.hpSlots = hp_.stageMax; }
    if (hp_.meter && textures_) hv.powerMeter = textures_->get("PowerMeter" + std::to_string(std::clamp(hp_.hp, 0, 8)));
    styleHud_.draw(renderer_, hv, static_cast<int>(tick_), perGameHud_ ? StyleHud::Mode::PerGame : StyleHud::Mode::Multiverse, screenW);
}

void LevelViewer::renderHud() {
    if (playing_ && !scenery_ && hudLoaded_) {
        // The HUD ignores Options > UI size (row 33): drawn on the world-locked HUD layout, the menus' layout restored after.
        struct HudScale {
            SDL_Renderer* r;
            ScreenLayout saved;
            explicit HudScale(SDL_Renderer* rr) : r(rr), saved(screenLayout()) {
                const ScreenLayout hud = saved.forHud();
                if (hud.uiScale != saved.uiScale) {
                    screenLayout() = hud;
                    SDL_RenderSetScale(r, hud.uiScale, hud.uiScale);
                }
            }
            ~HudScale() {
                if (screenLayout().uiScale != saved.uiScale) SDL_RenderSetScale(r, saved.uiScale, saved.uiScale);
                screenLayout() = saved;
            }
        } hudScale(renderer_);
        const ScreenLayout& s = screenLayout();
        HudValues hv;
        hv.character = static_cast<HudValues::Character>(character::hudIndex(character_));  // Hud heads: Mario/Luigi/Toad/Peach
        hv.lives = lives_;
        hv.coins = coins_;
        hv.score = score_;
        hv.time = timeLeft_;
        hv.pMeter = player_.pMeter();  // the real run meter, Demo +0x13c (Player.h) [C]; the HUD lights one arrow per 10, all at 70
        hv.worldName = hudWorldName();
        if (hp_.enabled) { hv.hp = hp_.hp; hv.hpMax = hp_.max; hv.hpSlots = hp_.stageMax; }
        if (hp_.meter && textures_) hv.powerMeter = textures_->get("PowerMeter" + std::to_string(std::clamp(hp_.hp, 0, 8)));
        // Keys: the original HUD collectible bar (FUN_00481300) is the stage counter; our key inventory stands in for
        // the flying key, so show keys held against the locked pairs still closed (LevelViewerDoors.cpp).
        const int keyNeeded = lockedDoorPairs();
        const bool keyBar = keys_ > 0 || keyNeeded > 0;
        if (keyCoinMax_ > 0) {  // KeyCoins make the stage counter (Stage+0x338 in the original; "CurKeyCoin / Max") [C]
            hv.collected = keyCoinCur_;
            hv.collectMax = keyCoinMax_;
            if (keyBar) { hv.collected2 = keys_; hv.collectMax2 = std::max(keyNeeded, keys_); }  // door keys on a second row
        } else if (keyBar) {
            hv.collected = keys_;
            hv.collectMax = std::max(keyNeeded, keys_);
        }
        hv.showReserve = hasAbility(ability::ItemBox);  // the item box (card 0x20)
        if (!hideHud_) styleHud_.draw(renderer_, hv, static_cast<int>(tick_), perGameHud_ ? StyleHud::Mode::PerGame : StyleHud::Mode::Multiverse, s.uiW);
        if (!hideHud_ && hv.showReserve && reserveItem_ >= 0) {  // the stored item, centred both ways in the box the HUD drew (ours)
            SDL_Texture* itex = nullptr;
            SDL_Rect isrc{};
            if (computeIconFrame(reserveItem_, itex, isrc) && itex) {
                // StyleHud::reserveBoxCenter: the box picture's own middle, safe-area inset included. A look with no box keeps
                // the old spot (W/2, 26: the middle of the shared 28x28 box at bottom 40), moved by the inset.
                int bx = s.uiW / 2, by = 26 + (screenLayout().uiW == s.uiW ? screenLayout().hudInsetY() : 0);
                styleHud_.reserveBoxCenter(perGameHud_ ? StyleHud::Mode::PerGame : StyleHud::Mode::Multiverse, s.uiW, bx, by);
                const SDL_Rect idst{bx - isrc.w / 2, by - isrc.h / 2, isrc.w, isrc.h};
                drawUiPicture(renderer_, itex, &isrc, &idst, false);  // rect scaled if the sheet is stored smaller (row 41)
            }
        }
        if (showRealtimeTimer_ && !hideHud_ && textures_) {  // Demo 2.1 "Show realtime timer: show stage playtime in HUD" [C strings]
            const uint64_t cs = playClock_ * 100 / 60;  // 60 ticks a second -> hundredths
            char buf[32];
            std::snprintf(buf, sizeof buf, "%llu:%02llu.%02llu", static_cast<unsigned long long>(cs / 6000),
                          static_cast<unsigned long long>(cs / 100 % 60), static_cast<unsigned long long>(cs % 100));
            speechFont_.draw(renderer_, *textures_, buf, 6, s.uiH - 14, 0xFFFFFFFF, BitmapFont::Align::Left, true);  // bottom-left
        }
        if (goal_ == Goal::Walk || goal_ == Goal::Done)
            styleHud_.drawBanner(renderer_, Hud::Banner::StageClear, s.uiW / 2, s.uiH / 2);
        else if (dyingTicks_ > 0 && timeLeft_ <= 0)
            styleHud_.drawBanner(renderer_, Hud::Banner::TimeUp, s.uiW / 2, s.uiH / 2);
        // Clear conditions (ours, MM2): the live pills under the HUD, and the "not met" banner at a goal (kit look).
        const std::vector<clearcond::Condition> ccList = clearConditions();
        if (!ccList.empty() || ccNotMetTicks_ > 0) {
            kit::loadFonts(renderer_);
            const kit::Canvas cv = kit::begin(renderer_);
            if (!hideHud_ && goal_ == Goal::None) clearui::drawHud(renderer_, ccList, cc_, clearLive(), cv.w / 2, 26);
            if (ccNotMetTicks_ > 0)
                clearui::drawNotMet(renderer_, ccNotMetText_, cv.w / 2, cv.h * 0.4f, std::min(1.0f, ccNotMetTicks_ / 20.0f));
            kit::end(renderer_);
        }
    }
}

}  // namespace mvr

namespace mvr {
// Plain expanding sparks (the original shows its own sprite; none is traced) [guess].
void LevelViewer::drawFireworks(int cx, int cy) {
    if (bursts_.empty() || goalX_ < 0) return;
    static const SDL_Color kCols[3] = {{255, 80, 60, 255}, {255, 230, 80, 255}, {120, 200, 255, 255}};
    for (size_t i = 0; i < bursts_.size(); ++i) {
        const int age = bursts_[i].second;
        if (age > 40) continue;
        const SDL_Color c = kCols[i % 3];
        SDL_SetRenderDrawColor(renderer_, c.r, c.g, c.b, static_cast<Uint8>(255 - age * 6));
        const float bx = goalX_ + bursts_[i].first, by = goalY_ - 120.0f - static_cast<float>(i % 2) * 20.0f;
        for (int k = 0; k < 8; ++k) {
            const float a = k * 0.785398f, r = age * 0.9f;
            SDL_Rect d{static_cast<int>(bx + std::cos(a) * r) - cx - 1, static_cast<int>(by + std::sin(a) * r) - cy - 1, 3, 3};
            SDL_RenderFillRect(renderer_, &d);
        }
    }
}
// Goal Box / Magic Orb: the jingle named after the state (HitGoalBox / HitGoalOrb, confirmed strings) plays once, then
// the time converts to points like at the flagpole, then the stage clear.
void LevelViewer::beginGoalEnd(const char* music, bool viaEvent) {
    if (scenery_) return;  // no goal, jingle or clear on the title background
    goal_ = Goal::Done;
    goalTicks_ = 0;
    goalViaEvent_ = viaEvent;
    goalCd_ = {};
    goalCd_.timeLeft = timeLeft_;
    b2_.keepJingle = true;
    Audio::get().playBGM(music, false);
}
}  // namespace mvr
