#pragma once
#include <SDL_rect.h>
#include "game/profile/Stats.h"  // D3: lifetime counters bumped from play code
#include <algorithm>
#include <array>
#include <set>
#include <cmath>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>
#include "engine/assets/Level.h"
#include "engine/assets/Sprite.h"
#include "engine/assets/StyleCatalog.h"
#include "engine/assets/Theme.h"
#include "engine/core/Interp.h"
#include "engine/render/TextureCache.h"
#include "game/objects/CustomBlock.h"
#include "game/objects/DoorKey.h"
#include "game/objects/Enemy.h"
#include "game/levels/ClearCondition.h"
#include "game/levels/RoadmapData.h"
#include "game/objects/Fireball.h"
#include "game/objects/Item.h"
#include "game/objects/StarDust.h"
#include "game/objects/Effects.h"
#include "game/objects/BallNChain.h"
#include "game/objects/BgmArea.h"
#include "game/objects/Boomerang.h"
#include "game/objects/Bubble.h"
#include "game/objects/Bumper.h"
#include "game/objects/Door.h"
#include "game/objects/Grinder.h"
#include "game/objects/Lift.h"
#include "game/objects/IceBrothers.h"
#include "game/objects/RotoDisc.h"
#include "game/states/Batch1State.h"
#include "game/states/Batch2State.h"
#include "game/states/Batch3State.h"
#include "game/states/FinalObjectsState.h"
#include "game/states/NoteState.h"
#include "game/objects/Snow.h"
#include "game/objects/SpeechPoint.h"
#include "game/objects/WarpZone.h"
#include "game/player/HealthPoint.h"
#include "game/player/Costume.h"
#include "game/player/Player.h"
#include "game/player/PowerUp.h"
#include "game/render/Backdrop.h"
#include "game/render/Backdrop3D.h"
#include "game/objects/GoalSequence.h"
#include "game/player/Contact.h"
#include "game/states/BgmChoice.h"
#include "game/states/StageCamera.h"
#include "game/states/StyleRules.h"
#include "game/ui/Hud.h"
#include "game/ui/StyleHud.h"
#include "game/ui/DialogueBox.h"
#include "game/ui/DialoguePacing.h"

struct SDL_Renderer;
struct SDL_Texture;
union SDL_Event;

namespace mvr {

class TextureCache;

// Loads real levels and lets you play them with small Mario (or fly the camera freely).
// Keys: arrows move, Z/Space jump, X/Shift run, Tab = play / free camera, PageUp/PageDown = level, R = respawn.
class LevelViewer {
public:
    // dataDirs: one or more original game folders (each containing Resources/). The first is the primary one
    // (shared sprites, HUD); levels and styles come from all of them, e.g. Demo 2.1 + the 2019 package.
    // previewOnly (ours): no level list and no level opened; only for renderPreview (the editor's background theme
    // pictures use one so the open level is never touched).
    LevelViewer(SDL_Renderer* r, std::vector<std::string> dataDirs, bool previewOnly = false);
    ~LevelViewer();

    // SDL_RENDER_DEVICE_RESET (Direct3D device lost: every texture is gone): before it draws next (render) or at its next
    // set-up, each viewer frees its pictures (its own cache, HUD, wide sheets, tile fallbacks, the 3D backdrop, ...; the
    // parked caches go) and they load again when drawn. The stage and the run are never touched.
    // (TARGETS_RESET keeps ordinary textures: not called there.)
    static void renderReset();
    static unsigned renderResets();  // how many so far (the editor drops its own pictures when this changes)
    // How many texture caches of recently used styles a viewer keeps besides its own (b6-themespeed).
    static size_t parkedTextureLimit(bool previewOnly);
    size_t parkedTextureCount() const { return parkedTextures_.size(); }  // tests

    void handleEvent(const SDL_Event& e);
    void tick();
    // The world at 416x240 (Window::beginWorld). The HUD is drawn separately, in the UI pass (Window::beginUi).
    void render(double alpha);
    void renderHud();
    // The HUD with the stage's live values even when not playing (Options' live preview), screenW UI units wide.
    void renderHudPreview(int screenW);
    // Editor-only inspection; gameplay always restores the full original scene.
    enum class SceneLayer { Background, Decorations, Platforms, Liquids, Tiles, Objects, Items, Enemies, Foreground, Count };
    static constexpr std::array<const char*, 9> sceneLayerNames = {"Background", "Scenery", "Platforms", "Liquids", "Terrain", "Objects / pipes", "Items", "Characters", "Foreground"};
    bool sceneLayerVisible(SceneLayer layer) const { return sceneLayers_[static_cast<size_t>(layer)]; }
    void setSceneLayerVisible(SceneLayer layer, bool on) { sceneLayers_[static_cast<size_t>(layer)] = on; }
    bool showSceneLayer(SceneLayer layer) const { return playing_ || sceneLayerVisible(layer); }

    std::string status() const;

    size_t levelCount() const { return levelFiles_.size(); }
    size_t currentLevel() const { return current_; }
    int lives() const { return lives_; }
    // Theme decorations (ours, Anthony ship 62): the stage's "MVRThemeDecorations" (false = none; absent = on, as the
    // original) and "MVRHiddenDecorations" ([[tx, ty], ...] single ones hidden with the editor's eraser).
    bool decorationShown(int tx, int ty) const;
    int decorationsShown() const { return backdrop_.shownCount(); }
    const Backdrop& backdrop() const { return backdrop_; }  // tests
    // The editor's eraser over a decoration: hides that one (stored in MVRHiddenDecorations). False: none there.
    bool hideDecorationAt(int px, int py);
    // Clear conditions (game/levels/ClearCondition.h): the main stage's list, this attempt's progress, Mario now.
    std::vector<clearcond::Condition> clearConditions() const;
    const clearcond::Progress& clearProgress() const { return cc_; }
    clearcond::Live clearLive() const;
    const clearcond::Live& clearGoalLive() const { return ccGoalLive_; }  // Mario when the goal let him clear
    bool clearConditionsMet() const { return clearcond::allMet(clearConditions(), cc_, clearLive()); }
    // The editor's level bot (Can this be beaten? > "Goals must be met" off): the goal ignores the clear conditions while set.
    void setIgnoreClearConditions(bool on) { ignoreClearConditions_ = on; }
    bool ignoringClearConditions() const { return ignoreClearConditions_; }
    // The last "not met" at a goal: its message and the ticks it still shows (0 = none).
    const std::string& clearNotMetText() const { return ccNotMetText_; }
    int clearNotMetTicks() const { return ccNotMetTicks_; }
    clearcond::Progress& clearProgressForTests() { return cc_; }
    bool infiniteLives() const { return infiniteLives_; }  // the stage's InitialLifeCount is -1: the lives screen draws an infinity mark
    // The level's display name for the editor and menus (title, else a clean file name; never a bare number). worldName() stays the file stem.
    std::string worldTitle() const;
    std::string worldName() const;  // shown on the stage intro card
    // The HUD's WORLD text (ours [guess], pending the decomp trace of the original HUD member at +0x54): only a real world-level
    // number such as "1-1" in the file name; never an internal file name like "CommonExit".
    std::string hudWorldName() const;
    std::string levelLabel(size_t index) const;  // "<folder>/<file>" for the stage select list
    // The GameTheme the level file is saved with (documentForSave: the original name while it is shown merged and neither
    // style nor theme changed), and the style whose no-art rule it plays with: a pack-named level keeps its pack's, as
    // before the style merge (b6-styledupe). A playtest plays exactly like the saved file.
    std::string savedStyleName() const;
    std::string noArtStyleName() const;
    const std::string& levelPath(size_t index) const { return levelFiles_[index]; }  // full file path
    size_t levelRoot(size_t index) const { return levelRoots_[index]; }  // which data folder it came from

    // What happened to the player, reported once after the death animation (or a fall into a
    // pit). The level then stays frozen until continueAfterDeath(). The menus decide what follows
    // (original: Die -> StageIntro, TimeUp state, GameOver -> Title).
    // Cleared: the goal sequence ended on a stage whose NextStageName is not one of this level's sub-stages, while
    // setStopAtGoal(true) (Stage Pack / Challenge runs: the caller picks the next stage). Frozen until respawn.
    enum class Event { None, Died, TimeUp, GameOver, Cleared };
    Event takeEvent() {
        // Keep the normal end-of-level event pending until the LAN results are dismissed.
        if (partnerActive_ && event_ == Event::Cleared) return Event::None;
        Event e = event_;
        event_ = Event::None;
        return e;
    }
    void continueAfterDeath();
    // Fresh lives / coins / score for NEW GAME and after GAME OVER.
    void newGame();
    // Run modes (game/states/PlayModes.h): report Event::Cleared at the goal instead of walking on by NextStageName.
    void setStopAtGoal(bool on) { stopAtGoal_ = on; }
    // Challenge: stage time limit as a % of the level's own (100 = normal). Applies from the next respawn.
    void setTimePercent(int pct) { timePercent_ = pct; }
    int timeLeft() const { return timeLeft_; }
    // The cleared stage's "NextStageName" (after Event::Cleared).
    const std::string& clearedNext() const { return clearedNext_; }
    int score() const { return score_; }
    bool shapeChanging() const { return shapeActive_; }  // GameStateShapeChange running (tests)
    int starTicks() const { return starTicks_; }  // star power left (tests)
    int coins() const { return coins_; }
    void setRunStats(int lives, int coins, int score) { lives_ = lives; coins_ = coins; score_ = score; }
    // Opens the next stage of a run: lives, coins, score and Mario's power-up carry over.
    void openNextStage(size_t index);
    // Classic Adventure saves (ours): Mario's power-up (big + form, a powerup::Form value) to save, and to put back after
    // openLevel when a save is continued.
    int playerForm() const { return static_cast<int>(form_); }
    void setPowerState(bool big, int form);
    // Options > Reduce motion (ours): message boxes appear without their pop-in.
    void setReduceMotion(bool on) { reduceMotion_ = on; }
    // The title's live demo (ours): Mario plays the level behind the menu; the stage music stays off.
    void setDemo(bool on) { demo_ = on; }
    bool demo() const { return demo_; }
    // Pause menu "Give up 1 life": the player dies on the spot.
    void giveUpLife();
    // Play (Mario, HUD) or idle view (no player, camera still) — the title screen shows a level behind the menu.
    void setPlaying(bool on) { playing_ = on; scenery_ = false; }
    bool playing() const { return playing_ && !scenery_; }  // the title's living scenery is not play (setScenery)
    // The title's living background (ours, CLAUDE.md rule 2): the world runs and draws exactly as in play (enemies walk,
    // platforms move, items, coins and ? blocks animate) but there is no player: Mario is parked off the level, never drawn,
    // never hit, never dies; no input, timer, goal, camera follow, HUD or music. playing() stays false; the caller moves the
    // camera (panCamera). Any setPlaying / openLevel / newLevel / playtest ends it.
    void setScenery(bool on);
    bool scenery() const { return scenery_; }
    // Moves the camera keeping the previous tick's position, so frames between two ticks are interpolated (a smooth pan).
    void panCamera(double x, double y);
    // Tests (tests/sm64_style_test.cpp): HP / power meter state, Mario's size, and one ordinary hit.
    const HealthPoint& health() const { return hp_; }
    const std::vector<WarpZoneText>& warpTexts() const { return warpTexts_; }  // Text objects (6009), escapes decoded (tests)
    bool playerBig() const { return player_.big(); }
    void testHit() { hurtPlayer(); }
    size_t liveEnemyCount() const { return enemies_.size(); }  // tests: Enemy-class objects spawned
    const std::string& stageMusicFile() const { return stageMusic_; }  // the library song the stage plays ("" = style BGM)
    // --- Editing (game/editor/Editor) ---
    const Level& level() const { return level_; }
    // Paint one tile: changes the level as saved (and as restored on respawn), re-shapes the ground.
    void editTile(int tx, int ty, uint16_t id);
    // The level's full data (object lists, settings). After changing object lists call objectsChanged(); after changing
    // Title / Theme / GameTheme / BackgroundColor call applySettings().
    nlohmann::json& levelData() { return level_.raw; }
    void objectsChanged();  // re-derive pipes, enemies, block contents, start point
    // The pipe piece (tile sheet id; 0x8e..0x9f = a crossing half) on a cell and its Color, -1 when no pipe piece is there (tests).
    int pipePieceAt(int tx, int ty, int* color = nullptr) const {
        for (size_t i = pipeTiles_.size(); i-- > 0;)
            if (pipeTiles_[i].tx == tx && pipeTiles_[i].ty == ty) { if (color) *color = pipeTiles_[i].color; return pipeTiles_[i].tileId; }
        return -1;
    }
    void applySettings();   // re-read settings from levelData() and set the level up again (style, theme, sprites)
    void resizeLevel(int pagesX, int pagesY);
    // Blank 16-page level with ground and a start point. ourLevel: a level made here, so no AbilityFlag key means the
    // pre-Beta 6 default (ability::legacyDefaultFlags) and the first save writes it; false plays like a key-less original.
    void newLevel(const std::string& name, bool ourLevel = true);
    // Undo/redo snapshots (the original editor also keeps whole-level snapshots).
    struct Snapshot { std::vector<uint16_t> tiles; nlohmann::json raw; int widthTiles = 0, heightTiles = 0; };
    Snapshot snapshot() const;
    void restore(const Snapshot& s);
    // Items by tile cell (Index). type 0 removes. An enemy (Goomba, Koopa ...) inside a ? / Brick / Hidden block is stored apart,
    // in the add-on list "MVREnemyBlock" ([{"Index", "Type"}], ours: the original ignores it, and its own "Item" list is
    // untouched); itemAt / setItemAt treat it as that cell's contents, so the editor's badge, clear and replace work as for items.
    static constexpr const char* kEnemyBlockKey = "MVREnemyBlock";
    int itemAt(int tx, int ty) const;
    int enemyContentAt(int tx, int ty) const;  // the enemy type inside that block (0 = none)
    static bool enemyCanHide(int type);        // a type an enemy block can hold (the Enemy class' walkers, not plants)
    static bool containerTile(uint16_t id) { return id == 1 || id == 2 || id == 3; }
    // oursCostume: one of our costumes (1000+) for a Mystery shroom item, stored as "MVRCostume" on the entry (costume::itemTypeFor
    // gives 2800 for ours); -1 = none.
    void setItemAt(int tx, int ty, int type, int oursCostume = -1);
    int itemCostumeAt(int tx, int ty) const;  // the costume a placed item gives: ours (MVRCostume), 2801+N -> N, else -1
    std::vector<std::string> themeNames() const;  // the open style's themes (ThemeDefinition, or the legacy list)
    // What the open theme found on disk (theme sweep, tests/theme_sweep.cpp).
    struct SheetReport { std::string prefix; TextureCache::Found found; bool sheetLoaded = false; };
    struct ThemeReport {
        std::string style, theme, bgColorName;
        bool known = false, legacy = false, bgColorKnown = false;
        int bgColor = 0, environment = 0, decorations = 0, hdTextures = 0;
        TextureCache::Found tile;
        std::vector<std::string> layersFound, layersMissing;
        std::vector<SheetReport> sheets;
    };
    ThemeReport themeReport();
    // One-way floors that draw nothing: the level's semisolid tiles and the platform objects' top rows whose tile has
    // no picture in the open theme's tile sheet ({tx, ty, tile}; tests/semisolid_audit.cpp, the release check).
    std::vector<std::array<int, 3>> invisibleOneWayCells();
    // The tile drawn for a one-way (semisolid) piece: itself, or when the theme's tile sheet has no picture there, the
    // same piece of another SubType column (rows 3-6, columns 7-15 hold three 3-wide sets), then that set's top middle
    // piece (ours: never an invisible floor). -1 = nothing to draw.
    int semiArtTile(int id);
    // Solid 1027 art chain: the style's own cell, else the Wall tile (113 top / 114 body), else the Semi Solid body tile 0x48; the
    // last two borrowed (`darker` set; drawn untinted so the palette icon, which shows the same tile, matches). -1 = none (a stand-in square).
    int solidArtTile(int id, bool topRow, bool& darker);
    // Whether this style's tile sheet can draw a Solid at all (steps 1-3 of the chain): the editor shows the palette entry only then.
    bool solidArtAvailable();
    // Platform art = palette icon (Anthony's rule): the Semi Solid SubType (0..2) whose tile set looks like the style's
    // palette icon (DesignPalette cell 27), for new placements; saved levels keep their own SubType. 0 when unsure.
    int semiSolidIconSubType();
    // Draws palette icon `icon` (DesignPalette cell) as a 16 x 16 world picture at (wx, wy): objects with no original art.
    bool drawPaletteIcon(int icon, double wx, double wy, int cx, int cy);
    // The editor hands over its palette sheet (style folders first, opaque squares cleaned) so a placed object's icon is
    // the very picture in the palette; cleared by the editor's destructor. Without one: DesignPalette from the style.
    void setPaletteSheetSource(std::function<SDL_Texture*()> f) { paletteSheetSource_ = std::move(f); }
    // Objects the open level's style has no art for (Super Mario Maker rule, LevelViewerStyleHide.cpp): left out of the
    // level while it is open in that style, kept in every saved / exported copy.
    std::set<int> noArtTypes() const;
    void setHideNoArt(bool on) { hideNoArt_ = on; }
    // Testing (tests/layer_order_audit.cpp): clear the world with this colour instead of the theme's (-1 = theme).
    void setClearColorOverride(int rgb) { clearOverride_ = rgb; }  // off: every object stays in (tests/style_fallback_audit.cpp)
    size_t hiddenObjectCount() const {
        size_t n = 0;
        for (auto it = hiddenObjects_.begin(); it != hiddenObjects_.end(); ++it) n += it->size();
        return n;
    }
    // Theme sweep: an item out of block (tx, ty), stepped `ticks` frames.
    void addPreviewItem(Item::Kind kind, int tx, int ty, int ticks, int type = 0);  // type: the level item id (e.g. 2051 3UP Moon), 0 = none
    bool legacyStyle() const { return themeSettings_.legacy(); }
    // HD textures (<name>@2x.png partners). Takes effect on the next level set-up.
    void setHdTextures(bool on) { hdTextures_ = on; }
    bool hdTextures() const { return hdTextures_; }
    // Options > Camera: StageCamera::Original (Demo 2.1) or StageCamera::Revival (ours, the default).
    void setCameraMode(int mode) { cameraMode_ = mode; }
    // Options > Character (GameConfig "Character", ours): Mario, Luigi, Toad or Peach. The level plays as the chosen one
    // when the style allows it (StyleRules::characterAllowed), else as Mario. Takes effect at once (sheets reload).
    void setCharacter(const std::string& name);
    // The character in play (after the style's limit) and its small sheet (tests: the image name shows the sheet).
    const std::string& character() const { return character_; }
    bool goalSequenceRunning() const { return goal_ != Goal::None; }  // the flagpole slide / walk / tally (the editor's bot does not call that "stuck")
    const std::string& chosenCharacter() const { return chosenCharacter_; }  // the choice before the style's limit (the editor's bot gives it back)
    bool characterAvailable(const std::string& name) const;  // Peach only where the style has a real Peach sheet
    // Who this stage plays as: the choice, limited by the stage's "PlayableCharacters" and the style (F37).
    std::string stageCharacter() const;
    std::vector<std::string> stageListedCharacters() const;  // the stage's "PlayableCharacters" names (empty = anyone)
    // Would this stage play as `who` (its character list, the style's rule, a real sheet)? The editor's bot panel greys out the others.
    bool characterAllowedHere(const std::string& who) const {
        const std::vector<std::string> listed = stageListedCharacters();
        const std::string as = who == "YellowToad" ? std::string("Toad") : who;
        return (listed.empty() || std::find(listed.begin(), listed.end(), as) != listed.end()) && styleRules_.characterAllowed(who) && characterAvailable(who);
    }
    bool stageAllowsCharacter(const std::string& who) const;
    const SpriteSheet& smallPlayerSheet() const { return mario_; }
    const SpriteSheet& bigPlayerSheet() const { return marioBig_; }  // tests: the big form's sheet (ToadBig, or the style's own ToadSmall)
    void setSpentBlocksVanish(bool on) { vanishOption_ = on; }  // GameConfig "SpentBlocksVanish" (ours)
    void setShowRealtimeTimer(bool on) { showRealtimeTimer_ = on; }  // GameConfig "ShowRealtimeTimer" (Demo 2.1 config)
    void setShakeStrength(int s) { shakeStrength_ = s < 0 ? 0 : s > 100 ? 100 : s; }  // GameConfig "ScreenShakeStrength" (Demo 2.1)
    void setDustEffects(bool on) { dustEffects_ = on; }  // GameConfig "DustEffects" (ours): off = spawnEffect makes no Dust
    bool dustEffects() const { return dustEffects_; }
    size_t effectCount() const { return fx_.size(); }    // live short effects (tests)
    // Show hitboxes (ours; Options, F3, MVR_SHOW_HITBOX): collision boxes of Mario, enemies and items, the tile columns a head
    // bump would hit and a flash on the block that was hit (LevelViewerHitboxes.cpp).
    void setShowHitboxes(bool on) { showHitboxes_ = on; }
    // Options > Performance mode (Beta 5.5): the theme's ground decorations are not drawn (a lot of small draws on a 3DS / Wii).
    void setPerformanceMode(bool on) { performance_ = on; Backdrop3D::setEnabled(!on); }  // Performance mode keeps the 2D far layers
    bool showHitboxes() const;
    // Mario's enemy / hurt box (game/player/HurtBox.h, per style family from the real games): left, top, right; the bottom is
    // his feet. The terrain box is unchanged. Giant Mario keeps the terrain box. (LevelViewerHitboxes.cpp)
    void hurtBox(float& l, float& t, float& r) const;
    // Options > Display > HUD style (GameConfig "HudStyle", ours): true = each game's own arrangement, false = the original
    // Multiverse one. Both use the style's own HUD art.
    void setPerGameHud(bool on) { perGameHud_ = on; }
    // The small sample stage in a style / theme (for the --play screenshot arg of styles that have no level of their own).
    void openStyleSample(const std::string& style, const std::string& theme = "") { loadPreviewStage(style, theme.empty() ? previewThemes(style).front() : theme); }  // theme: dev shots (MVR_SHOT_THEME)
    void setTextOutlineMode(int mode) { styleHud_.setOutlineMode(mode); }  // GameConfig "TextOutline": 0 Auto, 1 On, 2 Off
    bool styleHasBanner(Hud::Banner b) const { return styleHud_.hasOwnBanner(b); }  // else ResultBanner draws letters
    void setWallJumpOption(bool on) { wallJumpOption_ = on; applyAbilities(); }  // GameConfig "WallJump" (ours)
    // Ability cards (engine/assets/AbilityFlag.h): the stage's "AbilityFlag" bits in play (a sub-stage without the key
    // uses the main stage's; a stage without it gets stageDefaultFlags()). applyAbilities re-reads the key (the
    // editor calls it after a checkbox change) and sets Mario's wall jump and water jump from it.
    int abilityFlags() const { return abilityFlags_; }
    // A key-less stage's flags: ability::defaultFlags (0) for an original level, ability::legacyDefaultFlags for ours.
    int stageDefaultFlags() const;
    bool hasAbility(int bit) const { return (abilityFlags_ & bit) == bit; }
    void applyAbilities();
    // The Shop card (ours, game/levels/MapShop.h): one extra ability for this play, kept through sub-stages; newGame clears it.
    void grantAbility(int bit) { bonusAbility_ = bit; applyAbilities(); }
    // The stage sets its own ability cards (an "AbilityFlag" other than the default set): Shop cards are not used there.
    bool abilitiesRestricted() const;
    // Coins collected in this course (a 10 / 30 / 50 coin counts its value): the Shop banks them when the course is cleared.
    int courseCoins() const { return cc_.coins; }
    // The input Mario's physics gets (v7.8 Player::vfunction5 @00548740, the controller's button read):
    // AutoWalk holds right and drops left, NoJump drops jump (v7.8 buttons 4 and 8), AutoAccel holds run and NoAccel
    // drops it (ControllableObject vfunction61 / 90: run = button 5 || bit 4, then && !bit 0x800). Confirmed.
    PlayerInput abilityInput(PlayerInput in) const;
    // Carrying (card CarryObject 0x1, LevelViewerAbilities.cpp): the index in enemies() of the shell Mario holds, or -1.
    int heldEnemy() const { return heldEnemy_; }
    bool holding() const { return heldEnemy_ >= 0 || heldBobomb_ >= 0 || heldPow_ >= 0 || heldPSwitch_ >= 0; }  // a shell, a lit Bob-omb, a POW or a P-Switch
    const std::vector<PSwitchInfo>& pSwitches() const { return pSwitches_; }
    bool yoshiMounted() const {  // Mario rides a Yoshi (Mario state 0x37)
        return b3_.yoshiRider >= 0 && b3_.yoshiRider < static_cast<int>(b3_.yoshis.size()) && b3_.yoshis[static_cast<size_t>(b3_.yoshiRider)].mounted();
    }
    int heldBobomb() const { return heldBobomb_; }
    bool canCarry() const;
    int cameraMode() const { return cameraMode_; }
    // Classic styles scroll forward only with the Revival camera (ours): SMB, SMB1E, SMBLL.
    static bool classicForwardStyle(const std::string& style);
    std::vector<std::string> styleNames() const;  // shown styles (StyleCatalog: no v3 copies, E add-ons merged)
    const StyleCatalog& catalog() const { return catalog_; }
    const StyleRules& styleRules() const { return styleRules_; }  // the open style's power-ups / unsupported types
    // Editor: draws objects the game has no picture for yet (return true when drawn). Screen position = tile/feet box.
    void setPlaceholderDrawer(std::function<bool(const PlacedObject&, int sx, int sy)> fn) { placeholder_ = std::move(fn); }
    // The "Loading level" frame of openLevel: true (default) = the card on plain black, so the title's attract stage / the previous
    // level never flashes before the chosen level. The title's own attract rotation turns it off (its backdrop IS the last picture).
    void setCleanLoadBackdrop(bool on) { cleanLoadBackdrop_ = on; }
    // A menu's theme / stage backdrop (the title's attract stage): no "Loading level" card at all; the caller fades to blank
    // around the load and back in on the new one (Anthony: "just fade it, don't even show the loading thing").
    void setQuietLoad(bool on) { quietLoad_ = on; }
    // Release gate (tests/placeholder_scan.cpp, tests/release_check.cpp): every fallback drawn in play is noted once per
    // level and logged as "<KIND>: <what> (<style>/<theme>)". Kinds: PLACEHOLDER (a coloured box / outline instead of
    // art), MISSING_ART (nothing drawn: the style has no frame), STANDIN (art we drew or borrowed, by design).
    struct Fallback { std::string kind, what; };
    const std::vector<Fallback>& fallbacks() const { return fallbacks_; }
    void noteFallback(const char* kind, const std::string& what);
    // The open level names a style pack that is not installed: its name ("" = none); missingStandIn() is the built-in style
    // its main stage draws with instead.
    const std::string& missingStylePack() const { return missingPack_; }
    const std::string& missingStandIn() const { return missingStandIn_; }
    // "Style pack <name> missing, using <style>" the first time after the level was opened (openLevel / newLevel), then "":
    // the stage intro runs again after each death and time-up, the note does not.
    std::string takeMissingPackNote() {
        if (missingPack_.empty() || missingNoted_ || missingStandIn_ == missingPack_) return {};
        missingNoted_ = true;
        return "Style pack " + missingPack_ + " missing, using " + missingStandIn_;
    }
    const std::vector<std::string>& spriteDirs() const { return spriteDirs_; }
    // The open style's and its BaseTheme's own Sprite folders (level's data folder first), e.g. for the editor palette.
    const std::vector<std::string>& styleSpriteDirs() const { return styleSpriteDirs_; }
    const std::string& themeName() const { return level_.theme; }
    const std::string& styleName() const { return level_.gameTheme; }
    const std::vector<std::string>& dataDirs() const { return dataDirs_; }
    // Editor "Hide from screen": skip drawing tiles / objects.
    void setHidden(bool tiles, bool objects) { hideTiles_ = tiles; hideObjects_ = objects; }
    std::string currentFile() const;     // path of the open level ("" for a new, unsaved one)
    void setCurrentFile(size_t index);   // the open level now is this list entry (after "Save as")
    TextureCache* textures() { return textures_.get(); }
    // The small-hero sheet of any character as this level's style draws it (the sheet in the style's own folder when it has one, else the
    // shared one; Peach wears Mario's): for the stage intro's character row (ours).
    SpriteSheet characterHead(const std::string& who) { return loadCharacterSheet("MarioSmall", who); }
    // Whether the open theme's tile sheet draws something for tile `id` (the editor's palette hides the rest).
    bool tileHasArt(int id) { return !textures_ || theme_.tileImage.empty() || textures_->tileHasArt(theme_.tileImage, id); }  // unknown (no style loaded yet) = show it
    // Objects. Positions are world pixels; map objects snap to tiles, the rest to the tile centre with feet on its bottom.
    void addObject(const std::string& group, int type, double wx, double wy);
    bool removeObjectAt(double wx, double wy);  // topmost object at that point (last placed first)
    // Free camera at (x, y), clamped to the level, no smoothing.
    // pad = false: clamp strictly to the level (the editor's zoom re-centering); true: the editor may rest up to 45% of the view past an edge.
    void setCamera(double x, double y, bool pad = true);
    double cameraX() const { return camX_; }
    double cameraY() const { return camY_; }
    float playerVy() const { return player_.vy(); }  // probes
    void setLegacyFallCamera(bool on) { legacyFallCamera_ = on; }  // probes: the Revival follow without the steady fall (before / after)
    // Play-test from the start point / back to editing with the level as edited.
    void startPlaytest(float feetX = -1, float feetY = -1);  // from (feetX, feetY), else the start point
    // tests: free items standing in the level (placed in cells with no block), out and not yet collected
    int freeItemsInPlay() const;
    float firstFreeItemX(int type, int fromTx = -1) const;  // tests: where a free item of a type (placed at tile fromTx) is now (-1 = none)
    // tests: a block hit from below (Message Blocks...), a Message Block's box, the death sequence
    void hitBlockForTests(int tx, int ty) { hitBlock(tx, ty); }
    bool messagePopupOpen() const;
    // The in-level dialogue box (game/ui/DialogueBox.h): what shows this frame; the UI pass draws it and reports back how many
    // pages it needs and how long the shown page is. advanceDialogue(): a click / tap (Jump / A press the same).
    const DialogueView& dialogue() const { return dlg_; }
    // The Classic box's text for the UI pass (drawn smooth, Beta 6 #29); empty when the pixel font drew it (1:1 screens).
    const ClassicDialogueText& classicDialogueText() const { return classicText_; }
    void setDialogueLayout(const DialogueLayout& l) {
        dlgPages_ = std::max(1, l.pages);
        dlgPageChars_ = l.pageChars;
        dlgPageText_ = l.pageText;
        dlgPageFlags_ = l.pageFlags;
    }
    void advanceDialogue() { dlgClick_ = true; }
    bool dialogueBlocking() const;  // play waits for a press (a Message Block's or an NPC's text)
    // Screenshots (--dialogue-shot): play from beside the first NPC / sign / Message Block that has text, and open it.
    bool showFirstDialogueForShots();
    // Options > Menu look: Classic draws the Beta 4 pixel box in the world pass (game/ui/MessageBox.h), closed by one press.
    void setClassicDialogue(bool on) { classicDialogue_ = on; }
    // The player's profile name for {UserName} / {USERNAME} in level text (fillDialogueTokens).
    void setPlayerName(const std::string& name) { playerName_ = name; }
    std::string fillTextTokens(const std::string& text) const;  // {Name}, {UserName}, ... filled in (DialogueBox.h)
    // Options > Game > Dialogue: Press to talk (true) makes touch NPCs and Speech Points wait for Up / a tap; cutscene
    // Speech Points (PauseGame) and Message Blocks stay automatic.
    void setPressToTalk(bool on) { pressToTalk_ = on; }
    bool pressToTalk() const { return pressToTalk_; }
    // A talk prompt over the speaker Mario can talk to now (screen = world view pixels, the speaker's top centre).
    // b55 smoothing: locked to the speaker's world position and relative to this frame's smoothed camera (screenX / screenY are
    // fractional world pixels from the camera's top-left), so it never steps with Mario. alpha eases 0..1 over 0.15 s both ways;
    // it also stays 0.12 s after the speaker leaves range (hysteresis: no flicker at the edge of the range).
    struct TalkPrompt { bool on = false; float screenX = 0, screenY = 0, alpha = 1; };
    TalkPrompt talkPrompt() const;
    void requestTalk() { talkTap_ = true; }  // a click / tap while a prompt shows: talks on the next tick
    void killForTests() { hurtPlayer(true); }
    const std::vector<IceBrothers>& iceBrosForTests() const { return iceBros_; }
    Player& playerForTests() { return player_; }
    void setTileForTests(int tx, int ty, uint16_t id) { setTile(tx, ty, id); }
    // The drawn tile at (tx, ty): the ground's picked piece (184..254) for ground cells.
    uint16_t displayTileForTests(int tx, int ty) const {
        const size_t cell = static_cast<size_t>(ty) * level_.widthTiles + tx;
        return tx >= 0 && ty >= 0 && tx < level_.widthTiles && cell < display_.size() ? static_cast<uint16_t>(display_[cell]) : 0;
    }
    int dyingTicksForTests() const { return dyingTicks_; }
    // Screenshot / test hook (ours): puts Mario straight into a power-up form (tests/powerup_snapshot.cpp).
    void giveForm(powerup::Form form);
    float playerBoxHeight() const { return player_.height(); }  // the collision box height right now (tests)
    void giveBig() { player_.setBig(true); fitBoxToSprites(); }  // plain Super Mario, no form (tests/hitbox_snapshot.cpp)
    void editTiles(const std::vector<std::array<int, 3>>& edits);  // many tiles at once {tx, ty, id}, one re-shape
    void stopPlaytest();
    // Saves the open level as .sfmb_map (vfs::writeFileSafe). Throws std::runtime_error. refreshBackup false: the .bak
    // stays as it is (frequent auto-saves).
    void saveLevelAs(const std::string& path, bool refreshBackup = true);
    // Saves as plain JSON (.map): the format the original editor writes and the original game reads, for sharing.
    void saveLevelJson(const std::string& path);
    // Draws tile `id` from the open theme's tile sheet at screen (x, y) (16x16); false if the sheet lacks it.
    bool drawTile(uint16_t id, int x, int y);
    // A tile the level's own sheet has no picture for (a blank cell, or an id past the sheet's end like the Marimba Block
    // 256 in a 16-row sheet): the first sheet in the fallback chain that has one (Anthony: "do they have Wii? then just
    // use them"). NSMB family (NSMBU, NSMBWii, NSMBR, NSMB): the sibling styles in that order, then the shared Demo 2.1 /
    // data-folder sheets; other styles: the shared sheets. Each tries the theme's sheet, then TileOverworld. Ours.
    bool fallbackTile(int id, SDL_Texture*& tex, SDL_Rect& src);
    // The Marimba Block (256) in a NSMB-family style, which has none in any sheet: the style's own Music Block (168)
    // tinted to the Marimba's red-orange (the shared 8-bit one is 247, 57, 16), drawn at dst. False when not applicable.
    bool drawDerivedMarimba(int id, const SDL_Rect& dst);
    // Editor (Custom blocks list): draws tile `id`'s level picture - a Custom Block's PixelArtID or the tile's override - at screen
    // (x, y), 16x16; false when it has none.
    bool drawTilePicturePreview(int id, int x, int y) { return !custom_.pictureFor(id).empty() && drawTilePicture(id, x, y); }
    // Main-layer tile ids drawn at priority 7 (behind Semi Solid bodies / water / vines / back pixel art), not 15: the
    // decoration set of FUN_004930d0 @004930d0 [C].
    // The passes of render(), in the order it draws them, with the Demo 2.1 priority of what each draws (docs/layer_order.md,
    // [C] from the Demo 2.1 decomp). A pass drawn later must not have a lower priority: mvr_platicon_tests checks the list.
    struct LayerPass { const char* name; int priority; };
    static const std::vector<LayerPass>& layerPasses() {
        static const std::vector<LayerPass> passes = {
            {"backdrop layers (BgLayer)", 2},
            {"backdrop decorations (BgObject)", 14},
            {"main-layer decoration tiles", 22},
            {"pixel art 6040 / 6044 / 6063, not IsFront", 32},
            {"vines", 32},
            {"Semi Solid / Island / Mushroom bodies, Wall, Bill Blaster bodies", 32},
            {"Water / Poison / Lava map objects", 32},
            {"main-layer and stage liquid (Demo 2.1: 73; held at 32 for now)", 32},
            {"items coming out of blocks", 32},
            {"Piranha Plants moving in / out of a pipe", 32},
            {"Goal Post left post", 32},
            {"main tile layer, platform tops", 33},
            {"objects set to Layer 'In front of the ground' (ours)", 33},
            {"PipeBody / PipeHorz, Bill Blaster tops", 33},
            {"band Low: hazards (Thwomp, Podoboo, RotoDisc...) 36, NPCs 39, gizmos / events 46", 36},
            {"lifts and platforms", 46},
            {"items, coins, Goal Post bar", 47},
            {"band Enemy: enemy classes outside enemies_ (Wiggler 58)", 58},
            {"enemies, the enemy on Yoshi's tongue", 59},
            {"band Yoshi", 61},
            {"Mario (worn helmet 69 with him)", 67},
            {"objects set to Layer 'Over Mario' (ours)", 68},
            {"band High: Shoe / Clown Car / helmets 69, projectiles 70", 69},
            {"Yoshi's tongue", 70},
            {"MapObjectPipe 1001, Goal Post right post", 71},
            {"band Top: Boo, Bumper, Grinder, Fire Bar balls", 75},
            {"pixel art IsFront", 76},
            {"effects", 81},
        };
        return passes;
    }
    static bool isDecorationTile(int id) {
        return (id >= 0x20 && id <= 0x22) || id == 0x36 || (id >= 0x46 && id <= 0x4f) || id == 0x52 || id == 0x53 || id == 0x55 ||
               (id >= 0x57 && id <= 0x5f) || id == 0x62 || id == 0x63 || id == 0x65 || (id >= 0x67 && id <= 0x6f);
    }
    // The sprite frame a palette type shows in the open style (LevelViewerIcons.cpp): enemies, items, object looks.
    // False when it has none here (the editor keeps the DesignPalette icon).
    bool typeIconFrame(int type, SDL_Texture*& tex, SDL_Rect& src);
    SDL_Texture* slopeTexture();                    // slope sheet of the open theme (generated, SlopeArt)
    void drawSlopeSpill(int slopeIdx, int x, int y);  // the top layer running on into the cell under a slope
    int tileSheetCount();  // tiles in the open theme's sheet
    // Adds a level file to the list (e.g. one saved by the editor) and returns its index.
    size_t addLevelFile(const std::string& path);
    // Drop held keys (opening a menu mid-run must not leave Mario walking).
    void releaseInput() { input_ = {}; scrollX_ = scrollY_ = 0; }
    // Testing: the input the play loop reads on the next tick (no window or keyboard needed).
    void setTestInput(const PlayerInput& in) { input_ = in; }
    // Clear check (game/levels/ClearReplay.h): every tick() first appends the held input as one byte to *rec. nullptr = off.
    void setInputRecorder(std::vector<uint8_t>* rec) { recorder_ = rec; }
    // False when the file is missing or unreadable (b6-polish3: was a hard crash further on, json type_error.306): the viewer
    // then holds an empty stage (levelData() an empty object, ticks and drawing skipped) and loadError() says why. Callers
    // that show the stage (play, editor) check it and put up openErrorText() as a toast instead.
    bool openLevel(size_t index);
    bool loadFailed() const { return !error_.empty(); }
    const std::string& loadError() const { return error_; }
    // The toast for a level that could not be opened: "Level not found: X" (no file) or "Could not open X: ..." (damaged).
    static std::string openErrorText(const std::string& path);
    // b6-loadfix: loadError() after a set-up that ran out of memory (std::bad_alloc): the toast says so instead of "damaged".
    static constexpr const char* kOutOfMemoryError = "Not enough memory to open this level: close other programs and try again";
    // The file loads as a level (a dry run of openLevel's read): the editor checks before it replaces the open level.
    static bool canOpen(const std::string& path);
    // A stage hop (pipe to another file, CommonEntrance, sky stage) whose file would not open was skipped, Mario stays in
    // the stage he is in; the game shows this once as a toast (AppFrame). Empty = nothing new.
    std::string takeHopNotice() { std::string n; n.swap(hopNotice_); return n; }
    bool hopTargetOk(const std::string& path);  // canOpen, else notes the hop notice and logs; false = skip the hop
    // Testing: move the camera right by dx pixels from where it is (clamped), no interpolation.
    void panCamera(double dx);

    // --- Sub-stages (game/states/LevelViewerStages.cpp) ---
    // A level holds a main stage and up to four sub-stages in its "SubStage" list (each a whole stage: own tiles,
    // objects, size, theme; "Name" = "Sub1".."Sub4", confirmed from the shipped levels). Pipes and doors go there
    // through StageName. levelData() / level() are the open stage; saving writes them all back.
    static constexpr int kStageCount = 5;  // Main, Sub1..Sub4
    int stage() const { return stage_; }
    static std::string stageName(int stage) { return stage == 0 ? "Main" : "Sub" + std::to_string(stage); }
    // True for the names levels use for the main stage: the editor writes "MainStage" (1,273 pipes / doors in the Discord archive), older
    // levels and ours "Main"; also "Main Stage", "Mainstage", "Main_Stage" and stray spaces.
    static bool isMainStageName(const std::string& name);
    int rainNow() const { return rainIntensity(); }  // tests: the Rain areas' counter, 0..10
    const std::vector<RainDrop>& rainDrops() const { return b3_.weather.drops; }  // tests: the falling drops / splashes
    size_t bigCoinFxCount() const { return bigCoinFx_.size(); }                   // tests: 10 / 30 / 50 Coin effects alive
    size_t scoreFxCount() const { return scoreFx_.size(); }                       // tests: score signs alive
    static int darknessAlpha(int env, size_t lights, uint64_t tick);  // the black layer's alpha of Environment 1 / 2 / 6 (tests/spawn_test.cpp)
    bool stageExists(int stage) const;  // Main always; a sub-stage when the level has one by that name
    // Read-only, for the level bot's route between stages (game/editor/LevelBot.cpp): the stored sub-stages and the main stage
    // (the open one when stage() == 0, else the copy kept while a sub-stage is open).
    const nlohmann::json& subStagesView() const { return subStages_; }
    const Level& mainStageView() const { return stage_ == 0 ? level_ : mainStage_; }
    // Opens a stage for editing (a missing sub-stage is created blank). The open stage's edits are kept.
    void switchStage(int stage);
    // The whole level as saved: main stage + "SubStage" list with the open stage's edits.
    nlohmann::json documentJson() const;
    // documentJson() plus the old-style style/theme restore, shared by the .sfmb_map and .map writers.
    nlohmann::json documentForSave() const;
    // Doors (6023), keys (Item 2025) and P-switches (6020). Read-only, for tests and the snapshot tools.
    size_t doorCount() const { return doors_.size(); }
    float doorX(size_t i) const { return i < doors_.size() ? doors_[i].x : 0.0f; }
    float doorY(size_t i) const { return i < doors_.size() ? doors_[i].y : 0.0f; }
    int doorPair(size_t i) const { return i < doors_.size() ? doors_[i].pair : 0; }
    std::string doorStage(size_t i) const { return i < doors_.size() ? doors_[i].stage : std::string(); }
    bool doorLocked(size_t i) const { return i < doors_.size() && doors_[i].locked && !doorUnlocked(stage_, doors_[i].pair); }
    size_t pSwitchCount() const { return pSwitches_.size(); }
    int keyCount() const { return keys_; }
    int keyCoinCount() const { return keyCoinCur_; }
    int keyCoinMax() const { return keyCoinMax_; }  // KeyCoins this stage held when it loaded
    bool pairUnlockedForTest(int stage, int pair) const { return doorUnlocked(stage, pair); }
    int keysFlying() const { return static_cast<int>(keyFlights_.size()); }

    // Testing / tools: hand Mario keys (the real pickup is a block item 2025, awkward to stage in a unit test).
    void giveKeys(int n) { keys_ += n; if (keys_ < 0) keys_ = 0; }
    int lockedDoorPairs() const;  // locked door pairs still closed in this stage (HUD key bar max)
    int pSwitchTicks() const { return pSwitchTicks_; }
    // Editor show-trail / show-inputs: the player's feet and the keys held now.
    const std::string& tileImageName() const { return theme_.tileImage; }  // the open theme's tile sheet image (tests)
    const std::string& themeBgm() const { return theme_.bgm; }  // the stage's music name (release check)
    // The LAN partner lives only on the host, in this viewer's current world.
    void setPartner(bool connected, const PlayerInput& input = {});
    const Player* partner() const { return partnerActive_ && partnerSpawned_ ? &partner_ : nullptr; }
    uint64_t levelGeneration() const { return levelGeneration_; }
    uint8_t lanFinished() const { return partnerActive_ && event_ == Event::Cleared ? 3 : firstFinisher_; }
    void replayLan();
    uint32_t takeGuestCoins() { const auto amount = guestCoins_; guestCoins_ = 0; return amount; }
    const Player& player() const { return player_; }  // read-only (tests: wall slide, speeds)
    float playerX() const { return player_.x(); }
    float playerY() const { return player_.y(); }
    float playerHeight() const { return player_.height(); }  // read-only, for tests
    float playerVx() const { return player_.vx(); }
    const PlayerInput& heldInput() const { return input_; }
    // Mario's pose now (plain sheets, no costume): animation name, frame shown, the animation's frame count and its delay.
    struct MarioPose { std::string anim; int frame = -1, slot = 0, frames = 0, delay = 0; };  // frame: sheet frame; slot: place in the animation
    MarioPose marioPose() const;
    bool marioHasSwimFrames() const { return marioLook().animation("Swim") != nullptr; }  // tests: the sheet has swim frames
    std::string playerAnimName(const SpriteSheet& look) const;   // the animation Mario shows now (before any costume renaming)
    MarioPose poseFor(const SpriteSheet& look, const std::string& marioAnim, const std::string& sheetAnim) const;
    float marioMinRun() const { return marioMinRun_; }
    bool marioSameSpeedAnim() const { return marioSameSpeedAnim_; }
    // Mystery Mushroom costume Mario wears (game/player/Costume.h), -1 = none. wearCostume(): also for tests and
    // previews (big Mario in that costume; -1 takes it off).
    int costume() const { return costume_; }
    void wearCostume(int id);
    // --- Theme previews (game/states/LevelViewerPreview.cpp, editor Theme menu) ---
    // Between beginPreview() and endPreview() the viewer shows a small sample stage (ground, blocks, a pipe, a
    // Goomba) instead of the open level; endPreview() puts the level back exactly as it was.
    void beginPreview();
    void endPreview();
    bool previewing() const { return preview_ != nullptr; }
    std::vector<std::string> previewThemes(const std::string& style);  // that style's theme names
    // Starts decoding the big pictures a switch to style / theme will load (layers, backgrounds, tiles, Mario) on worker
    // threads (engine/render/TexturePrefetch), so applying it finds them decoded. A newer call replaces the older.
    void prefetchStyle(const std::string& style, const std::string& theme);
    // The picture files a sample stage of style / theme will most likely load (b6-pickerperf): the style's (and its
    // BaseTheme's) sheets named after the theme or its Overworld fallback, plus the shared ones (Background, MapObject,
    // Pipe, Mario...). A best guess (a file it misses loads on the main thread as before); biggest first, capped.
    std::vector<std::filesystem::path> previewSpriteFiles(const std::string& style, const std::string& theme);
    // Draws the sample stage in style/theme into `target` (a 416x240 render target). False on failure.
    bool renderPreview(const std::string& style, const std::string& theme, SDL_Texture* target);
    // The camera's whole-pixel position for a frame: interpolated once, then rounded (sprites use lround too).
    static int cameraPixel(double prev, double cur, double alpha) { return static_cast<int>(std::lround(prev + (cur - prev) * alpha)); }
    // The whole-pixel destination of a sprite that follows the camera (Mario), pixel mode: rounds the SCREEN position
    // (world - camera, both exact), then adds the whole-pixel camera back, so lround(result) - camPx == the screen
    // pixel. A camera that eases after Mario keeps world - camera constant; rounding the two parts separately
    // (lround(world) - lround(camera)) flips between two pixels as their fractions drift (A8 shimmer).
    static double followPixel(double world, double camExact, int camPx) { return camPx + std::lround(world - camExact); }

public:
    // Where Mario was last drawn (tests/pixel_jitter_probe.cpp): the whole-pixel x the picture was placed at, the whole-pixel
    // camera, and the exact world x of its left edge / exact camera behind them.
    struct PlayerDraw { int dstX = 0, camPx = 0; double worldX = 0, camExact = 0; bool valid = false; };
    const PlayerDraw& lastPlayerDraw() const { return playerDraw_; }
    void enableGhost(bool on);
    bool ghostEnabled() const { return ghost_.enabled; }
    bool setRoadmapCharacter(int character); // 0 Mario, 1 Wario, 2 Yoshi (Revival rules).
    int roadmapCharacter() const { return roadmapCharacter_; }
private:
    void resetRoadmap();
    void updateRoadmap();
    void drawRoadmap(int cx, int cy);
    void finishGhost();
    roadmap::GhostRun ghost_;
    std::string ghostKey_;
    bool ghostFinished_=false, roadmapPrevRun_=false;
    int roadmapCharacter_=0, flutterTicks_=0, trackRider_=-1;
    std::vector<roadmap::Track> tracks_;
    std::array<costume::Sheet,2> characterSheets_;
    struct PreviewSave;
    std::shared_ptr<PreviewSave> preview_;
    std::string previewStyleKey_;  // style+base of the last preview stage: same key = keep the style assets
    void loadPreviewStage(const std::string& style, const std::string& theme);
    // b6-loadfix: openLevel draws the start view once into a scratch picture, inside its loading card, so the pictures the
    // first frame needs are read there (the card keeps moving) and not on the stage intro's first frame (a frozen card).
    void warmFirstFrame();
    int stage_ = 0;
    nlohmann::json subStages_ = nlohmann::json::array();  // the level's SubStage list (the open sub-stage's edits are in level_)
    Level mainStage_;                                       // the main stage while a sub-stage is open
    void takeSubStages();                                   // after loading: SubStage moves out of level_.raw
    nlohmann::json subStageJson(const Level& lv) const;     // a sub-stage's level as stored in the list
    void storeSubStage(nlohmann::json& list, const Level& lv) const;
    Level openStageLevel() const;                           // level_ with its edited tiles (not the play state)
    void inheritMainSettings();                             // a sub-stage without GameTheme / Theme uses the main's
    bool goToSubStage(const std::string& stage, int exitIndex);
    bool isOwnStage(const std::string& stage) const;  // "Sub1".."Sub4" (or the main stage) of this level

    TileCollision collisionAt(int tx, int ty) const;
    static constexpr int kMoverPlayer = 1, kMoverEnemy = 2;  // a Custom Block's CollideWith bits
    TileCollision collisionFor(int tx, int ty, int moverBit) const;  // collisionAt with CollideWith for this mover
    void respawn();
    void findSpawn();       // start point from MapObject 1003 / Design.PlayBot
    void setupLevel();
    void followCamera(bool snap = false);
    void pushByAutoScroll();  // auto-scroll right carries Mario at the left edge; a crush hurts him (ours, [guess])
    void drawPlayer(int cx, int cy, double alpha);
    void stepPlayerAnim();                // once per tick: the animation age and walk step counters

    SDL_Renderer* renderer_;
    std::string dataDir_;                   // primary data folder
    std::vector<std::string> dataDirs_;     // all data folders
    std::vector<size_t> levelRoots_;        // per level: index into dataDirs_
    std::vector<std::string> spriteDirs_;   // sprite search order for the open level (style first)
    StyleRules styleRules_;
    std::string chosenCharacter_ = "Mario";  // GameConfig choice
    std::string character_ = "Mario";        // in play: the choice, or Mario when the style does not allow it
    int enemySpriteVersion_ = 2;            // ThemeSettings "EnemySpriteVersion" (frame layout of Enemy.sprite)
    void loadPlayerSprites();
    void warmFormSheet();
    SpriteSheet loadCharacterSheet(const char* marioSheet, const std::string& who = std::string());  // the character's sheet of that Mario sheet name (who: default the current character)
    std::unique_ptr<TextureCache> textures_;
    // Texture caches of recently used styles (b6-themespeed): switching back to a style, closing the theme picker (the stage's
    // own style again) or applying the style just previewed takes its pictures from memory instead of decoding them again.
    // Keyed by the exact search folders + HD, so a lookup answers what a fresh cache would. The stage's own cache is never the
    // one dropped while the picker draws previews of other styles.
    struct ParkedTextures { std::string key; std::unique_ptr<TextureCache> cache; };
    std::vector<ParkedTextures> parkedTextures_;  // oldest first
    std::string texturesKey_;                     // key of textures_
    std::string stageTexturesKey_;                // key of the open stage's own cache (not a preview's)
    unsigned texturesResets_ = 0;                 // renderReset() count the caches were made after (set in the constructor)
    uint64_t texturesGen_ = 0;                    // bumps whenever textures_ is replaced or emptied: caches of its textures key on it
    std::string backdrop3dStyle_;                 // the style backdrop3d_ was loaded for (reloaded after a device reset)
    void reloadStyleTextures(bool reload3d = true);  // device reset: free and reload every picture, the stage untouched
    void useTextures(const std::string& key, std::vector<std::vector<std::string>> tiers);
    std::function<SDL_Texture*()> paletteSheetSource_;
    std::unique_ptr<TextureCache> paletteTex_;  // fallback palette sheet (no editor)
    std::string paletteTexKey_;
    std::vector<std::string> levelFiles_;
    size_t current_ = 0;
    Level level_;
    std::string slopeSheetStyle_, slopeSheetImage_;  // the slope sheet cache key (SlopeArt)
    SDL_Texture* slopeSheetTex_ = nullptr;
    uint64_t slopeSheetGen_ = ~0ull;   // texturesGen_ the slope sheet came from
    uint64_t slopeShapeTick_ = ~0ull;  // cached ground-top picture the slopes are sheared from
    const void* slopeShapeLevel_ = nullptr;
    uint16_t slopeShape_ = 184;
    std::vector<uint16_t> display_;  // level_.tiles with ground shapes applied
    std::vector<uint16_t> pristineTiles_;  // tiles as loaded, restored on respawn
    ResolvedTheme theme_;
    nlohmann::json themeDefs_;  // the style's GameThemeDefinitions
    std::string newName_;       // set while a new, unsaved level is open
    bool hideTiles_ = false, hideObjects_ = false;
    bool styleBlocksVanish_ = false, vanishOption_ = true;  // ours: style flag "MvrBlocksVanish" (SM64: a hit ! box breaks away, no used block) and GameConfig "SpentBlocksVanish" (off: a grey used block)
    std::array<bool, 9> sceneLayers_ = {true,true,true,true,true,true,true,true,true};
    // stageLayer: the stage-wide liquid (BgLiquidBase) draws its body animated; a body tile of the tile layers does not.
    bool drawLiquidTile(int id, int x, int y, int worldTileX, bool stageLayer = false);
    void drawLiquids(int cx, int cy, bool front);
    // Looked up once per drawLiquids call: the themed Liquid sheet and the style's ClassicWaterAnimationStyle.
    SDL_Texture* liquidImage_ = nullptr;
    bool liquidClassic_ = false;

    std::function<bool(const PlacedObject&, int, int)> placeholder_;
    std::vector<Fallback> fallbacks_;  // this level's fallbacks (noteFallback), cleared by setupLevel
    Backdrop backdrop_;  // parallax layers + ground decorations
    Backdrop3D backdrop3d_;  // Wonder: the live 3D far background (extra Backdrop3D/<Theme>.mvb3 file; the 2D layers stay as the fallback)
    std::string error_;
    std::string hopNotice_;  // takeHopNotice

    // camera
    double camX_ = 0, camY_ = 0, prevCamX_ = 0, prevCamY_ = 0;
    double camStepX_ = 0;  // followCamera: the view's horizontal move last tick (the wall stop brakes from it; 0 after a snap)
    bool autoScrollRight_ = false;  // this stage's camera moves right by itself (set by followCamera)
    bool wallJumpOption_ = true, styleWallJump_ = false;
    int abilityFlags_ = 0;          // the stage's AbilityFlag in play (applyAbilities)
    int bonusAbility_ = 0;          // a Shop card's bit for this play (grantAbility)
    int heldEnemy_ = -1;            // carried shell (index in enemies_), -1 = hands empty
    int heldBobomb_ = -1;           // carried lit Bob-omb (index in b3_.bobombs), -1 = none (LevelViewerBatch3.cpp)
    int heldPow_ = -1;              // carried POW block (index in b3_.powBlocks), -1 = none
    int heldPSwitch_ = -1;          // carried P-Switch (index in pSwitches_), -1 = none
    int carryCooldown_ = 0;         // after a release: no pickup for 16 ticks (ControllableObject +0xc = 0x10 [C value])
    int kickPoseTicks_ = 0;         // "Kick" frame after a kick / throw
    int releasedEnemy_ = -1;        // the shell just let go: Mario does not touch it while carryCooldown_ runs
    bool airSpinUsed_ = false;      // card AirSpin 0x400: one air spin per air time
    bool pounding_ = false, poundDownHeld_ = false;  // card GroundPound 0x200 (LevelViewerAbilities.cpp)
    int poundTicks_ = 0, poundCooldown_ = 0;
    float poundVy_ = 0;
    // Landing stall (Demo 2.1 state 0xf "GroundPoundDelay", FUN_005dc4a0 [C]): its age, -1 = not in it. Mario stays in the last
    // pound frame, reads no buttons and does not move until the age passes 12; Down held past age 3 presses again (state 0x10).
    int poundLandAge_ = -1;
    bool poundPressTick_ = false;  // the tick after a press (0x10 -> 0xf entry, age stays 0): traced 0x10 every 6 ticks
    void poundLand(float landVy);  // the landing of state 0xe / 0x10 (FUN_005dbfa0 / FUN_005dc560): blocks, Cannon, dust
    int poundBlockHits_ = 0, poundEnemyHits_ = 0, poundCannons_ = 0;  // blocks / enemies hit, "Cannon" landings (tests)
    void updateGroundPound(bool wasOnGround);
    // Item box (card ItemBox 0x20, LevelViewerAbilities.cpp): the stored item type, -1 = empty (Player +0x154 [C]).
    int reserveItem_ = -1;
    bool itemHeld_ = false;
    int superCrouchTicks_ = 0;  // card SuperJump 0x2000: ticks crouched (a jump after 60+ is 1.0 stronger)
    int jumpChain_ = 0;         // cards DoubleJump / TripleJump: ground jumps in a row (1, 2, 3), landed within kChainWindow ticks
    int landedTick_ = -1000;    // the tick Mario last touched the ground (jump chain window)
    bool superCharged() const { return superCrouchTicks_ > 60 && hasAbility(0x2000); }  // 0x2000 = ability::SuperJump  // Mario flashes (SMB2)
    void stashForItemBox(int newType);
    void updateItemBox();
public:
    bool pounding() const { return pounding_; }
    bool poundStalled() const { return poundLandAge_ >= 0; }  // the landing stall (state 0xf / 0x10)
    int poundBlockHits() const { return poundBlockHits_; }
    int poundEnemyHits() const { return poundEnemyHits_; }
    int poundCannons() const { return poundCannons_; }
    int reserveItem() const { return reserveItem_; }
    void useItemBox();  // releases the stored item (button 6, or a tap on the HUD box)
private:
    int airSpinTicks_ = 0;          // AirSpin frames showing
    void pickUp(int index);
    void carryAnchor(float& x, float& y) const;  // where a held shell sits (Demo 2.1 FUN_005e9390, LevelViewerAbilities.cpp)
    void updateCarry();             // each play tick before updateEnemies: hold, release, held-shell hits
    void releaseCarry();
    void dropCarry();               // lost without a throw (death, respawn, stage change)
    int marioSpriteVersion_ = 3;    // ThemeSettings "MarioSpriteVersion": wall jump needs >= 2 (FUN_0068e9e0) [C]
    bool showHitboxes_ = false;
    bool performance_ = false;  // Options > Performance mode
    float costumeStand_ = 0, costumeCrouch_ = 0, costumeWidth_ = 0;  // the worn costume's measured hitbox (costume::boxFor), 0 = none
    bool legacyFallCamera_ = false;
    int hitFlashTx_ = 0, hitFlashTy_ = 0, hitFlashTicks_ = 0;  // the block a head bump just hit (hitbox overlay)
    void drawHitboxes(int cx, int cy);
    int cameraMode_ = StageCamera::Original;  // the game sets Revival from GameConfig (its default); tests keep Original
    StageCamera revival_;  // the Revival camera's lead / anchor between frames
    int scrollX_ = 0, scrollY_ = 0;

    // Pipes (MapObject 1001 = MapObjectPipe). Status: inferred — vertical "up" pipes only; other directions
    // (Direction 2/4/5) are outlined until MapObjectPipe's own code is rebuilt.
    struct Pipe { int x = 0, y = 0, length = 0, direction = 0, color = 0; };
    std::vector<Pipe> pipes_;  // pipes not drawn yet (other directions), outlined
    // order: platforms' top row (tiles): within a priority a higher platform draws first, so a lower one overlapping it is
    // in front (Anthony: a narrow semi solid stacked on a wide one showed its side edges through the wide one's body).
    // overGround: a pipe piece the ground is not drawn over (the pipe's "IsFront" box, or a pipe buried whole in terrain);
    // obj: the pipe object it belongs to (index in the MapObject list), -1 for other pieces.
    struct PipeTile { int tx, ty, tileId, color; int priority = 14; bool front = false; bool darker = false; int order = 0;
                      bool overGround = false; int obj = -1; int layer = 0; };  // front: MapObjectPipe piece, priority 45 (docs/layer_order.md)
    std::vector<PipeTile> pipeTiles_;
    std::vector<PipeTile> pipeRoots_;  // vertical pipe bodies one cell into the ground (drawPipeRoots), made in buildStructures
    std::string sharedPipeFile_;     // the first Demo 2.1-order Pipe.png in the data folders (the ramps for generated colours); only
    bool sharedPipeTried_ = false;   // this folder search is sticky, the per-style fallback is decided in pipeArt_
    // What drawStructures needs per style / theme, worked out once (not per pipe tile per frame): the style's own Pipe.png, the
    // crossing art flags of the tile sheet, the generated sheets per colour (0 = crossing only, 1-3 = recoloured) and tints.
    struct PipeArtCache {
        const void* owner = nullptr;      // the TextureCache it was made for
        std::string tileImage, pipeImage; // ... and for which sheets
        bool valid = false;
        std::string pipeFile, ramp;       // the style's own Pipe.png path; the ramp file generated colours use ("" = none)
        SDL_Texture* tiles = nullptr;
        SDL_Texture* atlas = nullptr;     // the style's own Pipe.png (nullptr when it is not drawn from)
        bool atlasArt[3][4][5] = {};      // own Pipe.png: piece (colour 1-3, row, column) has art
        bool realArt = false;             // the tile sheet has all four crossing tiles
        bool genTried[4] = {}, genCross[4] = {}, tintTried[4] = {};
        SDL_Texture* gen[4] = {};
        SDL_Texture* tint[4] = {};
    } pipeArt_;
    void ensurePipeArt();
    // Water (1023) and the tile-placing platforms (1021 / 1016 / 1027): background structure, drawn before the tile
    // layer so ground tiles always cover them (they used to draw after the tiles and sat on top of the level).
    std::vector<PipeTile> backTiles_;
    // Ground cells covered by a pipe drawn in front of the ground (1 = covered), for the ground's pieces: see
    // GroundAutoTile::shape's hidden. Empty when no pipe covers ground.
    std::vector<uint8_t> pipeCoveredGround_;
    // fallbackTile: the chain's sheets (a cache per folder group + the sheet names to try) and the answer per tile id.
    struct TileFallbackSource { std::unique_ptr<TextureCache> cache; std::vector<std::string> names; };
    std::vector<TileFallbackSource> tileFallbacks_;
    std::string tileFallbackKey_;
    std::unordered_map<int, std::pair<int, std::string>> tileFallbackHit_;  // id -> (source index or -1, sheet name)
    // Enterable pipes. Down: stand on the head and press Down. Right: walk into a sideways mouth.
    // StageName set -> go there (spawn at its PipeExit with ExitIndex); empty + PipeType 1 -> back to where you came from.
    struct Warp { enum Dir { Down, Right, Up, Left } dir = Down; int x = 0, y = 0; std::string stage; int exitIndex = 0, pipeType = 0; bool arrival = false; };
    // arrival: the pipe is a stage's way in (UseAsExitIndex). With no StageName of its own it is the way back (two-way pipe, ours:
    // the shipped levels' Sub2 pipes have only UseAsExitIndex, so the player was stuck there).
    static bool isReturnPipe(const Warp& w) { return w.stage.empty() && (w.pipeType == 1 || w.pipeType == 4 || w.arrival); }
    // Synthetic exit index of "the pipe at (x, y)": the way back from a sub-stage spawns at the pipe that was entered.
    static int pipeAtKey(int x, int y) { return (1 << 20) + y * 8192 + x; }
    std::vector<std::pair<std::string, int>> returnStack_;    // deeper stages to go back through (Main -> Sub2 -> Sub3: Sub3 returns to Sub2, then Main)
    std::vector<Warp> warps_;
    struct PipeExit { int x = 0, y = 0, dir = 1; };
    std::unordered_map<int, PipeExit> pipeExits_;             // ExitIndex -> pipe mouth position (tiles) + direction
    static constexpr int kPipeAnimTicks = 28;
    int pipeEnterTicks_ = 0, pipeExitTicks_ = 0;
    bool pipeAnimHorz_ = false;
    float pipeStartX_ = 0, pipeStartY_ = 0, pipeEndX_ = 0, pipeEndY_ = 0;
    Warp pipeWarp_;
    void spawnAtPipeExit(int exitIndex, bool big, powerup::Form form);
    std::vector<std::pair<int, int>> checkpoints_;            // MapObject 1008 (tiles)
    std::string returnStage_;                                 // stage to go back to through a PipeType-1 pipe
    int returnExit_ = 0;
    // Stage EntranceType (LevelViewerStages.cpp): 1 = the CommonEntrance walk-in first, 2 = out of the pipe with ExitIndex 0.
    bool entrancePending_ = false;  // set when a stage is opened fresh; used on the first play tick (not after a death)
    int entranceFrom_ = -1;         // while in CommonEntrance: the index of the real stage to go back to, else -1
    bool entranceJumpHeld_ = true;  // Jump skips the walk-in: needs a fresh press
    // The walk-in drives Mario for one tick at a time; the player's own keys are kept aside and given back next tick
    // (input_ is fed by key events, so a key let go during the walk-in must not be lost).
    bool entranceOverride_ = false;
    PlayerInput entranceRealInput_, entranceForced_;
    void restoreEntranceInput();
    void startEntrance();
    bool tickEntranceStage();       // true: this tick was the walk-in's (skip pressed)
    void leaveEntranceStage();
    // Sky stages (LevelViewerStages.cpp, rules in game/objects/SkyExit.h SkyStage): SkyStageName, GameStateEnterSky 0x26,
    // GameStateSkyIntro 0x27, the fall back to the Sky Exit.
    int skyEnterTicks_ = 0;         // > 0 while EnterSky runs (ticks so far)
    int skyIntroTicks_ = -1;        // >= 0 while SkyIntro runs
    int skyVine_ = -1;              // during EnterSky / SkyIntro: the vine Mario is on (b1_.vines index)
    int skyFrom_ = -1;              // level file index of the stage that sent Mario up, -1 none
    bool skyHasExit_ = false;       // that stage's Sky Exit 1015 column (where a fall out of the sky stage lands)
    float skyExitX_ = 0;
    int skyEntries_ = 0;            // counter for tests
    bool tickSky();                 // true: this tick belongs to EnterSky / SkyIntro (replaces Mario's tick)
    void openSkyStage();
    bool skyFallBack();             // fell out of a sky stage: back to the stage that sent him

    // Doors (game/states/LevelViewerDoors.cpp): EventObject 6023, keys (Item 2025), P-switches (6020).
    std::vector<DoorInfo> doors_;
    std::vector<PSwitchInfo> pSwitches_;
    std::vector<std::pair<int, int>> unlockedDoors_;  // (stage, PairIndex) opened with a key, kept across stages
    int keys_ = 0, pSwitchTicks_ = 0, doorCooldown_ = 0;
    // Clear conditions: progress of this attempt (reset with the doors: new level, death, play-test), the enemies of
    // the Enemy class already counted as defeated (by index), and the goal's "not met" feedback.
    clearcond::Progress cc_;
public:
    struct DownTrack { std::map<int, int> down, size; };  // one enemy list, per type: down / present last tick
private:
    std::unordered_map<const void*, DownTrack> ccDown_;   // by list (LevelViewerClearCondition.cpp scanDown)
    std::string ccNotMetText_;
    int ccNotMetTicks_ = 0, ccBuzzCooldown_ = 0;
    unsigned ccMetMask_ = 0;
    clearcond::Live ccGoalLive_;  // clearLive() at the goal touch (the clear card's rows; the tally then runs the time down)  // counted conditions already met (bit per entry): the chime plays once
    // A goal was touched: true = it may clear. Unmet: the "not met" buzzer + message (once a second), no clear.
    bool goalAllowed();
    void updateClearConditions();  // each play tick: ground contact, Enemy-class defeats, the feedback timers
    int keyCoinCur_ = 0, keyCoinMax_ = 0;  // KeyCoin (2024): "CurKeyCoin: %d / Max: %d" (ControllableObject, 7.8) [C]
    std::vector<KeyFlight> keyFlights_;  // keys on their way to a locked door (DoorKey.h)
    void updateKeyFlights();
    void drawKeyFlights(int cx, int cy);
    void unlockDoorWithKey(int pair, int farStage);  // a used key opens the pair here and its far end (LevelViewerDoors.cpp)
    bool pSwitchArmed_ = true, prevUp_ = false;
    PBlockSystem pBlocks_;  // P Block 81 -> 80 while the P timer runs (B14, StageTiles.h)
    // Block tiles (B15 / B16, LevelViewerBlockTiles.cpp): Donut 64 timers and falls, Flip 152 spins.
    std::vector<DonutLiftState> donuts_;
    std::vector<FlipBlockState> flipBlocks_;
    std::vector<StarDust> starDusts_;  // Safe Block kill puffs (effect 5012, game/objects/StarDust.h)
    std::vector<FlyingCostume> flyingCostumes_;  // costume fly-off on a hit (Effects.h, ours)
    void flingCostume();
    std::vector<Effect> fx_;  // Dust / Twinkle / Hit / FireBoom / Moon3Up (game/objects/Effects.h)
    std::vector<BigCoinFx> bigCoinFx_;  // the 10 / 30 / 50 Coin's spin-and-hop after pick-up (Effects.h)
    std::vector<ScoreFx> scoreFx_;      // its rising 1000 / 2000 / 5000 (Effects.h)
    std::vector<std::pair<int, std::string>> seQueue_;  // {ticks to wait, sound name}: played by updateEffects
    void spawnEffect(FxKind kind, float x, float y, int delay = 0);  // LevelViewerEffects.cpp
    void dustPuff(float x, float y, int n);
    void updateEffects();
    void drawEffects(int cx, int cy);
    void resetBlockTiles();
    void updateBlockTiles();  // donut / flip timers, Death Block and Spike Block contact
    void hitFlipBlock(int tx, int ty);  // head hit on tile 152
    bool onIce() const;  // tile 120 under the feet
    // Custom Blocks 900-907 and tile overrides (game/objects/CustomBlock.h; LevelViewerBatch2.cpp)
    CustomBlocks custom_;
    bool drawTilePicture(int id, int x, int y);  // a custom block / overridden tile from its level picture; false = draw the sheet tile
    bool onSlipperyCustomBlock() const;          // Friction < 1 under the feet
    bool updateCustomBlocks();                   // touch rules (hurt / kill / kill enemy); true when Mario died
    void drawBlockTiles(int cx, int cy);
    void pressPBlocks();    // P-Switch press: inactive P blocks become solid
    void releasePBlocks();  // P timer ran out (or a reset): those tiles go back to inactive
    void spawnDoors();
    void resetDoors();  // new level / death / playtest: no keys, no unlocked doors, no P timer
    void updateDoors();
    bool enterDoor();  // Up on a door: unlock with a key if needed, then go to its pair
    void drawDoors(int cx, int cy);
    bool doorUnlocked(int stage, int pair) const;
    void unlockDoorPair(int stage, int pair) { unlockedDoors_.push_back({stage, pair}); }
    int findStageIndex(const std::string& name) const;
    const nlohmann::json* stageObjectsJson(int stage) const;
    bool findDoorInStage(int stage, int pair, float excludeX, float excludeY, float& outX, float& outY) const;

    // Flagpole (EventObject 6001) and GoalPoint (6002), in pixels. Status: inferred sequence (slide 2 px/tick,
    // walk to the goal, next stage = "NextStageName").
    float flagX_ = -1, flagBaseY_ = 0, goalX_ = -1, goalY_ = 0;
    bool flagCanJumpOver_ = true;  // 6001 FlagPole "PlayerCanJumpOver" (default true; false blocks jumping over the top)
    bool goalBigCastle_ = false;
    struct GoalDecor { float x, y; bool big; };
    std::vector<GoalDecor> goalDecor_;  // every GoalPoint is drawn (castle + flag), only the last one ends the stage
    bool hideHud_ = false;         // stage "HideHUD"
    bool showRealtimeTimer_ = false;  // Options > Show realtime timer (GameConfig "ShowRealtimeTimer")
    int shakeStrength_ = 50;          // Options > Screen shake (GameConfig "ScreenShakeStrength", 0..100)
    bool dustEffects_ = true;         // Options > Dust effects (GameConfig "DustEffects")
    uint64_t playClock_ = 0;          // ticks played in this stage run (the realtime timer)
    bool infiniteLives_ = false;   // stage "InitialLifeCount" == -1
    int restartBgmMethod_ = 0;     // stage "RestartBGMMethod": 0 Default, 1 Force restart, 2 Force continue
    enum class Goal { None, Slide, Walk, Done } goal_ = Goal::None;
    int goalTicks_ = 0;
    goalseq::Countdown goalCd_;         // the Done phase: time -> points, then fireworks (GoalSequence.h, [I])
    bool goalViaEvent_ = false;         // Goal Box / Orb: report Cleared when the countdown ends
    // Soft-lock guard (docs/gameflow_parity.md, castle plan): a clear sequence ends by itself, whatever the level holds.
    static constexpr int kGoalWatchTicks = 60 * 45;   // whole sequence (slide + walk + tally + fireworks / axe / post / princess) [ours]
    static constexpr int kGoalSlideCapTicks = 300;    // the pole slide [ours]
    int goalWatch_ = 0;                 // ticks since the first goal tick
    bool goalSkipHeld_ = false;         // jump held last tick: a fresh press in the tally skips it (original: skip key, AddScore(Time*50) [C])
    void tallyGoalNow();                // all time left -> points at once, fireworks done
    void reportCleared(const std::string& next);
    std::vector<std::pair<float, int>> bursts_;  // fireworks: x offset from the castle, age in ticks
    void drawFireworks(int cx, int cy);  // bursts_ above the castle
    void beginGoalEnd(const char* music, bool viaEvent);  // goal box / orb / post start the same Done phase
    float flagDrop_ = 0;
    void drawFlagpole(int cx, int cy);
    void drawCastleFront(int cx, int cy);
    bool enterPipe();
    bool goToStage(const std::string& stage, int exitIndex);  // false: no such stage next to this level
    bool keepPower_ = false;  // carry power-up state into the next stage
    std::vector<uint8_t> structureSolid_;  // per tile: 1 = solid because of a map object (pipes), 2 = one-way floor (Semi Solid, River Bridge)
    void buildStructures();
    // The per-object Layer box (ours, Anthony: "each object type goes on a layer"): 0 the type's own layer, 1 behind the
    // ground, 2 in front of the ground, 3 over Mario. Passes: Back (before the main tile layer), Mid (right after it),
    // Front (right after Mario; front pixel art after the pipes).
    enum class DrawPass { Back, Mid, Front };
    static DrawPass passFor(int layer, DrawPass byDefault) {
        return layer == 1 ? DrawPass::Back : layer == 2 ? DrawPass::Mid : layer == 3 ? DrawPass::Front : byDefault;
    }
    // The Demo 2.1 priority band the object lists draw in now (docs/layer_order.md "Revival vs 2.1 vs 7.8"): render() calls
    // drawV78Objects (and with it drawBatch1 / 2 / 3 / drawFinal) once per band, and each list draws only in its own band.
    //   Low    36-46  hazards (Thwomp, Podoboo, FireBar body, RotoDisc, Skewer), NPC 39, gizmos / events 46, doors, signs
    //   Enemy  58-59  every enemy class outside enemies_ (Bros, Wiggler, Chomp, Bowser, Rex, ...)
    //   Yoshi  61     Yoshi (8001 / 8005-8007)
    //   High   69-70  Shoe / Clown Car / helmets 69, projectiles 70 (hammers, fireballs, boomerangs, Banzai Bill, Yoshi's tongue)
    //   Top    75     Boo, Bumper, Grinder, Fire Bar balls (over the pipes, 71)
    enum class ObjBand { Low, Enemy, Yoshi, High, Top };
    ObjBand objBand_ = ObjBand::Low;
    bool inBand(ObjBand b) const { return objBand_ == b; }
    // `for (const X& x : band(list, ObjBand::Enemy))`: the list in its own band, an empty one in every other band.
    template <class V>
    const V& band(const V& list, ObjBand b) const {
        static const V none;
        return objBand_ == b ? list : none;
    }
    // Goal Post 6029 (Demo 2.1 FUN_004ea2f0 [C]): left post + cap 0x20 (32, behind the tiles), bar 0x2f (47, with the items, only
    // while not hit), right post + cap 0x47 (71, with the pipes, over Mario). part: 0 left post, 1 bar, 2 right post.
    void drawGoalPosts(int cx, int cy, int part);
    void drawYoshiTongues(int cx, int cy);  // 70: after Mario (Demo 2.1 FUN_00453eb0 [C])
    void drawBackStructures(int cx, int cy, DrawPass pass);
    void drawStructures(int cx, int cy, bool front = false);  // front: pipe pieces (priority 45), drawn above Mario / enemies / items
    void drawPipePiece(const PipeTile& pt, int cx, int cy);
    void drawPipeRoots(int cx, int cy);  // vertical pipe bodies one cell into the ground, behind the tiles (Demo 2.1 layer 2)
    void drawObjects(int cx, int cy);
    const SpriteSheet* objectSheet(const std::string& name);  // cached Resources/Sprite/<name>.sprite
    std::unordered_map<std::string, SpriteSheet> objectSheets_;
    struct ESheet { SpriteSheet sheet; SDL_Texture* tex = nullptr; };
    // typeIconFrame results for the open style / theme / texture set (rebuilt when any of them changes).
    struct IconFrame { SDL_Texture* tex = nullptr; SDL_Rect src{}; bool ok = false; };
    std::unordered_map<int, IconFrame> iconCache_;
    std::string iconStyle_, iconTheme_;   // what iconCache_ was made for (compared, never rebuilt per call)
    uint64_t iconTexturesGen_ = ~0ull;    // texturesGen_ iconCache_ was made from (a new cache may get the old one's address)
    bool computeIconFrame(int type, SDL_Texture*& tex, SDL_Rect& src);
    SDL_Texture* themedTexture(const std::string& prefix, const SpriteSheet* sheet);
    std::unordered_map<std::string, TextureCache::Found> themedImages_;  // per sheet prefix, for the open theme
    ThemeSettings themeSettings_;        // the open style's settings
    nlohmann::json hiddenObjects_ = nlohmann::json::object();  // group -> objects the style has no art for (kept)
    bool hideNoArt_ = true;
    int clearOverride_ = -1;
    nlohmann::json withHiddenObjects(nlohmann::json raw) const;
    void mergeHiddenObjects();
    void hideNoArtObjects();
    StyleCatalog catalog_;               // every style, newest data first (v3 / E add-ons merged)
    void showMergedStyle();
    nlohmann::json origStyle_, origTheme_;  // the level's own GameTheme / Theme when shown merged (null: unchanged)
    std::string shownStyle_, shownTheme_;
    std::string missingPack_;  // the level's GameTheme when that style pack is not installed (drawn as shownStyle_), else ""
    std::string missingStandIn_;  // the main stage's stand-in style for missingPack_
    bool missingNoted_ = false;   // takeMissingPackNote gave its note since the level was opened
    std::unordered_map<std::string, SpriteSheet> layerSheets_;  // Layer<Name>.sprite by "<folder>|<name>
    TextureCache::Found tileLookup_;     // how the tile sheet was found
    bool hdTextures_ = false;
    const ESheet* enemySheet(int type);              // E_<Name>.sprite for a type id, or nullptr
    std::unordered_map<int, ESheet> enemySheets_;
    // Pictures of E_ sheets borrowed from a sibling HD style (enemySheet): one cache per borrowed folder, cleared with
    // enemySheets_.
    std::vector<std::unique_ptr<TextureCache>> siblingEnemyTex_;
    // A sheet by file name (E_Wing, E_CharginChuck...): the style's folders, then every shared folder, then ours (data/ours).
    const ESheet* sharedSheet(const std::string& key);
    std::unordered_map<std::string, ESheet> sharedSheets_;
    std::string semiIconKey_;
    int semiIconSubType_ = 0;
    std::vector<std::string> styleSpriteDirs_;       // the style's and its BaseTheme's Sprite folders
    uint64_t tick_ = 0;

    // Enemies with behaviour (Goomba, Koopas). Other enemy types are still drawn statically.
    std::vector<Enemy> enemies_;
    void spawnEnemies();
    void spawnAllObjects();  // spawnEnemies minus the style's hidden types (ours)
    void updateEnemies();
    // Walkers turn on an enemy ahead across every enemy list (Enemy, Goombrat / Goombud, Rex, Chuck, Pokey; Enemy.h
    // decideWalkerTurns) [C 2.1]. walkerBodies_ is kept between ticks so the pass allocates nothing.
    void turnWalkersAcrossKinds();
    std::vector<WalkerBody> walkerBodies_;
    // The crates as solid boxes for enemies and items this tick (TileCollision.h SolidBox); nullptr when there are none.
    const std::vector<SolidBox>* crateBoxes();
    std::vector<SolidBox> crateBoxes_;
    void drawEnemies(int cx, int cy, DrawPass pass);  // Back: Piranha Plants moving + Layer 1; Mid: the rest; Front: Layer 3
    int dyingTicks_ = 0;  // > 0 while Mario's death animation plays
    Event event_ = Event::None;
    bool deathReported_ = false;  // death reported; frozen until continueAfterDeath()
    bool stopAtGoal_ = false, clearedReported_ = false;
    bool ignoreClearConditions_ = false;  // the bot's "goals need not be met" run
    std::vector<uint8_t>* recorder_ = nullptr;  // clear check: the input of every tick
    int timePercent_ = 100;
    std::string clearedNext_;
    // The shared level message box (game/ui/MessageBox.h): which popup is showing and since when (pop-in).
    void drawLevelMessage(const void* owner, const std::string& text, int sx, int sy, bool prompt,
                          DialogueView::Kind kind = DialogueView::Kind::Message, std::string speaker = {}, bool blocking = true);
    void flushLevelMessage();  // draws the queued box on top of everything in the world pass
    struct PendingMessage {
        bool on = false; const void* owner = nullptr; std::string text; int sx = -1, sy = -1; bool prompt = false;
        DialogueView::Kind kind = DialogueView::Kind::Message; std::string speaker; bool blocking = true;
        float textScale = 1.0f; bool wordWrap = true, proportional = true;  // an NPC's TextRendering options
        int effect = 0;  // TextEffect (the message's own "MVRTextEffect")
        SDL_Texture* portrait = nullptr; SDL_Rect portraitSrc{0, 0, 0, 0}; bool portraitFlip = false;  // the speaker's own sprite frame
    };
    DialogueView dlg_;                 // the box this frame (dialogue())
    ClassicDialogueText classicText_;  // the Classic box's text this frame (classicDialogueText())
    dlgpace::Typewriter dlgTw_;        // page, typed bytes, wait, blip gap, bounce / idle ticks (game/ui/DialoguePacing.h)
    int dlgPages_ = 1, dlgPageChars_ = 1 << 20;  // from the UI's layout (setDialogueLayout); until then nothing is fully typed
    bool dlgClick_ = false;            // a click / tap since the last tick
    std::string dlgPageText_;          // the shown page's characters (punctuation pauses)
    std::vector<unsigned char> dlgPageFlags_;  // per byte of it: emphasis / line end (dlgpace flags)
    int dlgShake_ = 0;                 // ticks of box shake left (an emphasised word started)
    bool dlgReleased_ = false;         // Jump let go since the box opened (holding then types fast)
    bool classicDialogue_ = false;
    std::string playerName_;           // the profile name ({UserName})
    bool pressToTalk_ = false;         // Options > Game > Dialogue (the app sets it every frame; its default is on)
    bool talkTap_ = false;             // requestTalk() since the last tick
    bool talkUpPrev_ = false;          // Up held last tick
    bool talkPress_ = false;           // this tick: a fresh Up or a tap (Speech Points)
    bool talkHeld_ = false;            // this tick: Up held or a tap (NPCs keep their own fresh-press edge)
    void tickDialogue();              // typewriter + the press: whole page, next page, close
    void closeDialogue();
    PendingMessage pendingMsg_;
    const void* msgOwner_ = nullptr;
    uint64_t msgOpenTick_ = 0, msgSeenTick_ = 0;
    bool reduceMotion_ = false;
    bool demo_ = false;
    void reportDeath();
    float deathVy_ = 0;
    int invincibleTicks_ = 0;  // after shrinking: can't be hurt, flashes
    int starTicks_ = 0;        // star power left: Starman BGM
    bool hurryUp_ = false;     // the HurryUp jingle is playing (100 time left)
    void updateMusic();
    void hurtPlayer(bool lethal = false);  // lethal: lava and pits, skipping the power-down step
    void loseLife();

    // Blocks and items. Level "Item" entries sit inside blocks: Index = ty * width + tx.
    // Beta 5.2 (#53): Enemies (3000s), Vehicles (8001-8007 incl. Kuribo's Shoe 8004), and Helmets (9001+) placed inside
    // container blocks (? / Brick / Hidden) are also stored in blockContents_ and spawned when bumped.
    std::unordered_map<int, int> blockContents_;  // tile index -> item/enemy/vehicle/helmet type
    // An enemy that came out of a block (hit from below or broken): it rises out of the block's top for kEnemyEmergeTicks, with no
    // contact and no AI (like an item emerging; no enemy reaches Mario or the world yet), then joins enemies_ and walks on its own.
    // Timing: 18 ticks for the tile (an item takes 32 at 0.5 px/tick; the task asked ~16-20) [guess; not traced in the original].
    static constexpr int kEnemyEmergeTicks = 18;
    struct EmergingEnemy { Enemy enemy; int t = 0; float topY = 0; };
    std::vector<EmergingEnemy> emergingEnemies_;
    void updateEmergingEnemies();
    // What Yoshi's tongue caught, riding the tip back into his mouth (Demo 2.1 FUN_004532f0 [C]: the caught object is put at the
    // tongue's x +-(length + 4), y + 4 every tick and destroyed at tick 0x15, when Yoshi takes it). A copy taken out of enemies_ /
    // b3_.variants: no AI, no contact; drawn in the enemies band (59, under Yoshi 61), so it goes in behind his head.
    std::vector<Enemy> tongueEnemies_;
    std::vector<VariantEnemy> tongueVariants_;
    void placeTongueCatch();
    struct BlockShoeExtra { bool stiletto = false, winged = false, powerUp = false; };
    std::unordered_map<int, BlockShoeExtra> blockShoeExtra_;
    static bool isContainerBlockTile(uint16_t id) { return id == 1 || id == 2 || id == 3; }
    bool isHiddenInContainerBlock(float x, float y, int type) const {
        const int w = std::max(1, level_.widthTiles);
        const int tx = static_cast<int>(std::floor(x / Level::kTileSize));
        const int ty = static_cast<int>(std::floor((y - Level::kTileSize * 0.5f) / Level::kTileSize));
        if (tx < 0 || ty < 0 || tx >= level_.widthTiles || ty >= level_.heightTiles) return false;
        if (!isContainerBlockTile(level_.tileAt(tx, ty))) return false;
        auto it = blockContents_.find(ty * w + tx);
        return it != blockContents_.end() && it->second == type;
    }
    struct LooseItem { int index = 0, type = 0; bool still = false; };
    std::vector<LooseItem> looseItems_;  // Item-list entries in cells with no block ("MVRStill": stays still, ours)
    void spawnLooseItems();                         // they stand in the level as free items (respawn / edits)
    Item::Kind itemKindFor(int itemType) const;     // the item a type gives (progressive ones by Mario's size)
    std::unordered_map<int, int> coinBrickHits_;  // multi-coin bricks: coins given so far
    std::vector<Item> items_;
    struct Bump { int tx, ty, t; };
    std::vector<Bump> bumps_;
    struct Debris { float x, y, vx, vy; };
    std::vector<Debris> debris_;
    int coins_ = 0, lives_ = 3;
    // HUD (game/ui/Hud, original Hud.sprite). Score values and the timer rate are classic SMB rules (inferred):
    // stomp 100, coin 200, power-up 1000, enemy knocked out 200; time counts down once per second (60 ticks).
    Hud hud_;
    std::unique_ptr<TextureCache> hudTextures_;  // shared Resources/Sprite only: style folders have differently laid-out Hud.png
    bool hudLoaded_ = false;
    StyleHud styleHud_;       // the style's own HUD art and arrangement (game/ui/StyleHud)
    bool perGameHud_ = true;  // GameConfig "HudStyle": Per game (default) or Multiverse (ours)
    int score_ = 0, timeLeft_ = 300, timeTicks_ = 0;
    void loadBlockContents();
    // Beta 5 numbers of our costumes (164-167) in the open level -> Revival numbers (1000+): CostumePool entries, and set-costume
    // items (2801 + 164..167, unless a data folder now ships that original) become a Random shroom with "MVRCostume". The level
    // is saved with the new numbers next time. Returns how many entries changed.
    int migrateOurCostumes();
    void setTile(int tx, int ty, uint16_t id);
    // A block at (tx, ty) was hit (bumped or broken): every enemy standing on it is knocked away, whichever list it lives in
    // (Goomba, Koopa, Dry Bones, the Bros, Blooper, Cheep Cheep, Lakitu, Angry Sun, Chain Chomp ...). Hazards with no
    // knock-away (Thwomp, Grinder, fire bars, Podoboo, bosses, cannons) are not touched. Returns how many were knocked.
    int knockEnemiesOnBlock(int tx, int ty);
    // Crate (6065) contents, Demo 2.1 (LevelViewerBatch3.cpp, docs/accuracy/work/crate_contents_21.md): taken in at play start,
    // moved with the crate, let out when it breaks.
    void captureCrateContents();
    void moveCrateContents();
    void releaseCrate(size_t index);
    void bumpCratesOnBlock(int tx, int ty);  // message 0x33 to the crates standing on a hit block
    void tickCrateWaits();                   // the crates' hit cooldowns, once a tick
    void tickCratePieces();                  // a broken crate's flying pieces (EffectCrateDebris)
    void drawCratePieces(int cx, int cy);
    void poundCrates(float l, float t, float r, float b);  // message 0x48 (ground pound) to the crates in this box
    void hitBlock(int tx, int ty, bool byShell = false, bool guest = false);  // byShell: a sliding shell's side hit (breaks bricks at any Mario size)
    // On/Off switch (LevelViewerOnOff.cpp): tile 176 hit from below and 6062 On/Off Button stepped on press it.
    bool pressOnOff();  // swaps every 178/179 and 182/183 tile when the switch is idle; false if busy
    void updateOnOff();  // busy timer and the 6062 button landing check
    void updateItems();
    void drawItems(int cx, int cy, bool emergingOnly);
    int bumpOffset(int tx, int ty) const;

    // play mode
    bool playing_ = true;
    bool scenery_ = false;  // setScenery: the world ticks with no player (title background)
    void tickPartner();
    bool finishContact(bool lead, bool partner);
    void creditShopCoin(bool guest = false);
    uint32_t guestCoins_ = 0;
    void spawnPartner();
    uint8_t firstFinisher_ = 0;
    int lanStartLives_ = 0, lanStartCoins_ = 0, lanStartScore_ = 0;
    void drawPartner(int cx, int cy, double alpha);
    Player partner_;
    PlayerInput partnerInput_;
    bool partnerActive_ = false, partnerSpawned_ = false;
    float partnerPrevX_ = 0, partnerPrevY_ = 0;
    int partnerShield_ = 0;
    uint64_t levelGeneration_ = 0;
    Player player_;
    PlayerInput input_;
    SpriteSheet mario_, marioBig_;
    void fitBoxToSprites();  // hitbox heights from the drawn sprites (LevelViewerPowerUps.cpp)
    // Every power-up form's sheet (MarioIce, MarioTanooki, ...), loaded once at level start (PowerUp.h has the list).
    // Power-up form sheets load the first time a form is worn (a style switch used to parse all 14: ~150-300 ms).
    mutable std::array<SpriteSheet, static_cast<size_t>(powerup::Form::Count)> formSheets_;
    mutable uint32_t formLoaded_ = 0;  // bit per Form
    const SpriteSheet* formSheet() const;
    // The sheet to draw: the current form's, else big / small Mario (costume handling stays in drawPlayer).
    const SpriteSheet& marioLook() const;
    powerup::Form form_ = powerup::Form::None;  // current suit (implies big); None = small / Super only
    void setForm(powerup::Form f);              // applies the sheet flags to the player (frog, float, jumps, giant)
    void clearForm() { setForm(powerup::Form::None); }
    bool hasForm() const { return form_ != powerup::Form::None; }
    int costume_ = -1;            // Mystery Mushroom costume (power state 5; implies big), -1 = none
    int poolPick_ = -1;           // ours: the stage's "CostumePoolOnce" pick for this play (-1 = none yet; kept across deaths)
    costume::Sheet costumeSheets_[2];  // [0] the costume, [1] its pre-mirrored copy for facing left (if any)
    int throwTicks_ = 0;          // > 0 while the throw pose shows
    std::vector<Fireball> fireballs_;
    void updateFireballs(bool runPressed);
    bool prevRun_ = false;
    bool prevJumpHeld_ = false;
    bool prevSpinHeld_ = false;
    bool msgJumpHeld_ = true;    // Message Block popup: jump must be let go, then pressed, to close it
    bool swallowJump_ = false;   // the press that closed a popup does not also jump: Mario sees no jump until it is let go
    bool previewOnly_ = false;   // a hidden viewer for theme pictures: never touches the game's audio
    bool quietLoad_ = false;  // openLevel shows no loading card (a menu backdrop; see setQuietLoad)
    bool cleanLoadBackdrop_ = true; // openLevel's "Loading level" frame is the card on black (never the last world picture)
    float spawnX_ = 24, spawnY_ = 208;
    float prevPX_ = 0, prevPY_ = 0;
    // Draw interpolation of every moving object between its last two ticks (engine/core/Interp.h; ours). Saved at the
    // start of each play tick (saveInterp), read only by the draw code: the logic is the same with it or without.
    Interpolator interp_;
    PlayerDraw playerDraw_;
    double camDrawX_ = 0;         // this frame's exact (interpolated) camera X, for Mario's pixel-mode rounding
    double camDrawY_ = 0;         // and Y (the talk prompt follows the smoothed camera)
    struct TalkSmooth { int id = -1; float wx = 0, wy = 0, a = 0, lostFor = 0; bool want = false; double last = 0; };
    mutable TalkSmooth talkSmooth_;  // talkPrompt(): which speaker, where, how faded in
    double alpha_ = 1.0;          // this frame's alpha (render), 1 when the game is not ticking (pause, menus)
    uint64_t lastTickMs_ = 0;     // SDL_GetTicks64 at the last tick
    void saveInterp();
    // Offset for one object's draws: `const auto lerpHere = lerpScope(list, object);` in a draw loop.
    template <class V, class T>
    WorldLerpScope lerpScope(const V& list, const T& item) const {
        double ox = 0, oy = 0;
        if (playing_) interp_.offset(list, item, alpha_, ox, oy);
        return WorldLerpScope(ox, oy);
    }
    float stageGravity_ = 0.33f;
    bool waterTileAt(float x, float y) const;  // a placed Water tile (85 / 101) at this world point
    float waterSurfaceY_ = 1e9f;  // world y where the liquid layer's water starts (1e9 = no water)
    // Mario's animation counters (game/player/PlayerAnim.h): ticks since the animation group began (the original's
    // state age, reset on a state change), and the walk step counter that rises with speed.
    int animAge_ = 0;
    int walkStep_ = 0;
    // ours: style key "MvrWalkStridePx" (SM64: 15): the walk / run animation advances by distance, one full cycle per this
    // many pixels, so the feet match the ground speed (the original steps it by a speed table).
    float styleWalkStride_ = 0.0f;
    double walkCycles_ = 0.0;
    std::string animGroup_;
    bool marioSameSpeedAnim_ = false;   // ThemeSettings MarioUsesSameSpeedForRunAnimation (walk anims run at one speed)
    float marioMinRun_ = 3.11f;         // ThemeSettings MarioMinimumSpeedForRun (RunMax from this speed)

    // Objects added around v7.8 (game/states/LevelViewerObjects.cpp): Ice Bros, Ball 'N' Chain, Roto Disc, Grinder,
    // Bumper, Snow, BGM Area, Speech Point, the HP system and Boomerang Mario.
    std::vector<IceBrothers> iceBros_;
    std::vector<IceBall> iceBalls_;
    std::vector<BallNChain> ballNChains_;
    std::vector<RotoDisc> rotoDiscs_;
    std::vector<Grinder> grinders_;
    std::vector<Bumper> bumpers_;
    std::vector<Snow> snows_;
    std::vector<BgmArea> bgmAreas_;
    std::vector<SpeechPoint> speechPoints_;
    std::vector<Boomerang> boomerangs_;
    // Form abilities (PowerUp.h): Mario's ice balls, thrown hammers, the tail-attack window, the slide/dash timer and
    // the Mega Mushroom timer. IceBall / ThrownHammer are the original's own projectile classes (game/objects).
    std::vector<IceBall> marioIceBalls_;
    std::vector<ThrownHammer> marioHammers_;
    int tailTicks_ = 0;    // Raccoon / Tanooki tail attack window
    int dashTicks_ = 0;    // Penguin slide / Blue Shell dash
    int giantTicks_ = 0;   // Mega Mushroom time left
    int clockTicks_ = 0;   // Clock item: enemies stand still
    void updateFormAbilities(bool runPressed);
    // Flight on a full run meter (Raccoon / Tanooki; LevelViewerPowerUps.cpp).
    void updateFlight();
    bool flying_ = false, flyJumpHeld_ = false, flyWasGround_ = false;
    int flyTicks_ = 0;
    float flyVy_ = 0;  // flight state 0x58: its own vertical speed (its own gravity, see updateFlight)
public:
    bool flying() const { return flying_; }
    // Bubble Flower bubbles (game/objects/Bubble.h, LevelViewerBubbles.cpp). enemy: the enemies_ index inside, or -1.
    struct BubbleShot { Bubble b; int enemy = -1; };
    const std::vector<BubbleShot>& bubbles() const { return bubbles_; }
    // Yoshi's spat fire, YoshiFire 0xfa5 (Demo 2.1; LevelViewerBubbles.cpp): straight flight, Bullet.sprite frames 12 / 13.
    struct YoshiFireShot { float x, y, vx, vy; int t = 0; bool alive = true; };
    const std::vector<YoshiFireShot>& yoshiFires() const { return yoshiFires_; }
private:
    std::vector<YoshiFireShot> yoshiFires_;
    void spitYoshiFire(float x, float y, int dir, bool riderFire);
    void updateYoshiFires();
    std::vector<BubbleShot> bubbles_;
    int bubbleHeat_ = 0;              // Mario +0x150: shots refused over 20, +30 a shot, -1 a tick (Bubble.h)
    uint32_t bubbleRng_ = 0x2f6b1u;   // the wobble's rand() (MSVC rand formula, ours seed)
    uint32_t bubbleRand() { bubbleRng_ = bubbleRng_ * 214013u + 2531011u; return (bubbleRng_ >> 16) & 0x7fffu; }
    void updateBubbles(bool runPressed);
    void drawBubbles(int cx, int cy);
    void updateFormProjectiles();
    void drawFormProjectiles(int cx, int cy);
    void freezeEnemies(int ticks);  // Clock item
    struct PoisonSkull { float x, y, vy; int t; };  // 5065 EffectPoisonSkull
    std::vector<PoisonSkull> skulls_;
    HealthPoint hp_;
    int loseHpTicks_ = 0;      // GameStateLoseHP: world frozen, Mario blinks
    // GameStateShapeChange (state 0x17, v5.22 @004dca60; LevelViewerPowerUps.cpp): grow / shrink / suit change. The world is
    // frozen, Mario flickers between his old and new shape, the new one is applied at tick 60.
    struct Shape { bool big = false; powerup::Form form = powerup::Form::None; };
    bool shapeActive_ = false;
    int shapeTick_ = 0;
    Shape shapeFrom_, shapeTo_;
    void beginShapeChange(bool toBig, powerup::Form toForm);
    void showShape(const Shape& s);
    bool stepShapeChange();  // true while it runs (the caller skips the rest of the tick)
    int frozenStand_ = -1;     // enemies_ index of the frozen enemy Mario stands on (held like a lift deck), -1 = none
    bool loseHpBlink_ = true;  // false for an HP gain ("+")
    int frozenTicks_ = 0;      // frozen by an Ice Bro's ball
    std::string areaBgm_;      // BGM of the BGM Area Mario is in ("" = none)
    std::string areaBgmFile_;  // the same, resolved to a file for "Style:Name"
    contact::ComboCounter combo_;  // stomp / kick / star chain (Contact.h), reset when Mario lands with no star
    bool comboGrounded_ = false;   // Mario stood on the ground last tick (landing edge for combo_)
    uint64_t stompTick_ = ~0ull;   // tick_ of the last stomp in the main enemy loop: later loops this tick still see Mario as falling
    // One kill worth `base` points: combo score, or a 1UP at the end of the chain. Returns the points shown.
    // (Clear conditions count defeats from the enemies themselves: updateClearConditions, not here.)
    void awardKill(int base);
    SDL_Texture* flakeTex_ = nullptr;
    BitmapFont speechFont_;   // world font for Speech Point bubbles (FontPP)
    bool speechFontTried_ = false;
    BitmapFont warpTextFont_;  // Text objects (6009): the fixed 8 px grid, as Demo 2.1 draws them
    bool warpTextFontTried_ = false;
    BitmapFont speechFontMono_;  // the same font, fixed width (an NPC with ProportionalPitch off)
    bool speechFontMonoTried_ = false;
    unsigned objRand_ = 12345;
    unsigned objRand();
    static bool isV78Object(const std::string& group, int type);  // handled by the code below (not drawn as placeholder)
    void spawnV78Objects();
    void updateV78Objects();     // after updateEnemies; may hurt / kill Mario
    bool updateSpeech();         // true while a Speech Point pauses the world
    void updateBoomerangs(bool runPressed);
    void drawV78Objects(int cx, int cy);
    void drawSpeech(int cx, int cy);
    void drawSnow(int cx, int cy);

    // Warp zone objects (LevelViewerObjects.cpp): 6009 level text, 6016 warp flag, 6056 boundary warp.
    std::vector<WarpZoneText> warpTexts_;
    std::vector<WarpZoneFlag> warpFlags_;
    std::vector<BoundaryWarp> boundaryWarps_;
    int warpCooldown_ = 0;
    void updateWarpZones();
    void drawWarpZoneText(int cx, int cy, bool front);
    void drawWarpZoneMarkers(int cx, int cy);  // editor-only flag / boundary markers
    SDL_Texture* sheetTexture(const std::string& prefix, const SpriteSheet* sheet);
    // The level's own <name>.sprite when it has frame fi, else the first data folder whose sheet does, with that
    // folder's picture (2019-package levels load the 2019 sheets, which end before the v7.x frames).
    // hdOnly: in an HD style (NSMBU / NSMBWii / NSMBR / NSMB, Wonder) whose own folders lack <name>.sprite, a sibling HD
    // style's sheet with the frame comes before the shared 8-bit Resources/Sprite one (the NPC sheet: the modern Toad in
    // NSMBU / Wonder); the shared sheet is still the last resort.
    bool sheetWithFrame(const std::string& name, int fi, const SpriteSheet*& sheet, SDL_Texture*& tex, bool hdOnly = false);
    // engine/assets/PackArtFixes.h: should frame fi of this sheet (as last drawn through themedTexture) be drawn mirrored
    // top-to-bottom, because the open style's pack ships it upside down? Only when the pack's own PNG is the one in use.
    bool packArtFlipV(const std::string& sheet, int fi) const;
    struct WideSheet { SpriteSheet sheet; std::unique_ptr<TextureCache> tex; };
    std::unordered_map<std::string, WideSheet> wideSheets_;
    // hdOnly look-up, once per "style|name": the style has its own sheet, else the sibling HD folders that have one.
    struct HdSheetPick { bool own = false; std::vector<std::string> dirs; };
    std::unordered_map<std::string, HdSheetPick> hdSheetPicks_;
    // Yoshi's art (LevelViewerBatch3.cpp yoshiVehicleArt): the first Vehicle sheet that really holds Yoshi frames, from
    // the style, its family, then the shared folders. Never the cloud / egg frames. Cached per style + theme.
    bool yoshiVehicleArt(const SpriteSheet*& sheet, SDL_Texture*& tex);
    std::string yoshiArtKey_, yoshiArtDir_;
    void drawFrame(const SpriteSheet* sheet, SDL_Texture* tex, int fi, float x, float y, int cx, int cy,
                   bool flipX = false, double angle = 0, float scale = 1.0f, float scaleY = -1.0f);  // scaleY < 0: = scale
    // Power level for the HP rules: 0 small, 1 big, 2 flower form.
    int powerLevel() const { return hasForm() ? 2 : player_.big() ? 1 : 0; }
    void collectV78Item(const Item& it, bool guest = false);
    std::string resolveAreaBgm(const BgmArea& a) const;
    // Music library (engine/audio/MusicLibrary.h): stage key "MVRMusic" = song id; a Custom MIDI rides along in
    // "MVRMidis". stageMusic_ = the file to play ("" = the style's BGM: also when the song is not on this PC).
    void refreshStageMusic();
    std::string stageBgm() const { return stageMusic_.empty() ? theme_.bgm : stageMusic_; }
    std::string librarySongFile(const std::string& id) const;
    std::string stageMusic_;
    mutable std::unordered_map<std::string, std::string> songFileCache_;  // song id -> file

    // Batch 1 objects (game/states/LevelViewerBatch1.cpp): Fire Bar, Podoboo, Thwomp, Dry Bone, Hammer Bro, Checkpoint,
    // Vine, Start Point Sign, Sign.
    Batch1State b1_;
    static bool isBatch1Object(const std::string& group, int type);
    void spawnBatch1();
    void updateBatch1();  // after updateV78Objects; may hurt / kill Mario
    bool climbVine();     // true while Mario hangs on a vine (replaces his physics tick)
    void drawBatch1(int cx, int cy, bool vinesOnly = false);  // vinesOnly: Vine, priority 14, behind the tiles

    // Batch 2 objects (game/states/LevelViewerBatch2.cpp): Boss Bridge, Axe, Bowser, Bill Blaster, Chain Chomp, Princess,
    // Goal Post, Spring, Trampoline, Wall, Water, Pixel Art.
    Batch2State b2_;
    static bool isBatch2Object(const std::string& group, int type);
    std::vector<MapCell> batch2Cells(const nlohmann::json& o) const;  // Bill Blaster stack / Wall / Water cells
    void setStructureSolid(int tx, int ty, bool solid);
    bool inBatch2Water(float x, float y) const;
    void spawnBatch2();
    void updateBatch2();          // after updateBatch1; may hurt / kill Mario or start an ending sequence
    bool runBatch2Sequence();     // the castle / goal post / princess endings; true while one runs
    void goalClearEnemies();      // a goal's entry: enemies still in play pop away for combo points (FUN_005ca270, GoalSequence.h)
    void drawBatch2(int cx, int cy);
    void drawBatch2Front(int cx, int cy);  // front-layer Pixel Art and the princess's thanks, above Mario
    void drawPixelArt(int cx, int cy, DrawPass pass);
    void drawGizmoArt(int cx, int cy, DrawPass pass);  // 6044 Animated Pixel Art and 6063 Pixel Art Wall pictures
    bool drawCustomEnemyArt(const CustomEnemy& ce, int cx, int cy);  // 3068 picture (current frame, flip, rolling); false when it has none (placeholder drawn)
    bool drawPixelArtById(const std::string& id, float x, float y, int cx, int cy, bool flipH = false);  // 6052 NPC (PixelArt): bottom-center at x,y
    void updateCustomEnemies();                                       // 3068 (LevelViewerCustomEnemy.cpp): Mario, projectiles, weapons, sounds
    void drawCustomEnemyExtras(const CustomEnemy& ce, int cx, int cy);  // wings (stand-in) and the HP bar
    // Batch 3 objects (game/states/LevelViewerBatch3.cpp): Enemy Generator, Loop Handler, Loop Flag (Grinder V1 is the V2 saw).
    Batch3State b3_;
    static bool isBatch3Object(const std::string& group, int type);
    void spawnBatch3();
    void updateBatch3();  // after updateBatch2: generators spawn, the castle maze loops
    void updateYoshi();   // mount / ride / dismount / tongue / colour abilities (LevelViewerBatch3.cpp)
    bool yoshiAbsorbHit();  // hurtPlayer hook: a mounted Yoshi takes the hit and runs away
    bool yoshiTongueReaches(float x, float y) const;  // the tongue tip is near this point (items are pulled in)
    void updateVehicles();  // Goomba's Shoe 8004 and Clown Car 8003: mount on landing, ride, dismount (LevelViewerBatch3.cpp)
    void updateHelmets();   // Buzzy / Spiny shell helmets 9001 / 9002: touch to wear (LevelViewerBatch3.cpp)
    bool wearableAbsorbHit();  // hurtPlayer hook after yoshiAbsorbHit: a ridden car / shoe or a worn helmet takes one hit
    bool wearingSpinyHelmet() const;  // a worn Spiny helmet lets Mario stomp Spiny enemies
    void drawBatch3(int cx, int cy);
    void drawBatch3Back(int cx, int cy);  // Rocky Wrench in play: priority 14, behind the tile layer
    void drawVariantPiranhas(int cx, int cy);  // Aggressive / Jumping Piranha in play: 32, with drawEnemies(Back)
    // An enemy type's named animation from its own sheet, else Enemy.sprite frame `legacy` (drawBatch3's enemyFrame).
    void drawEnemyTypeFrame(int type, const char* anim, int legacy, float x, float y, bool flip, int cx, int cy,
                            double angle = 0.0, float scale = 1.0f);
    void drawPlayerSprite(int cx, int cy, double alpha);
    void drawWornHelmet(int cx, int cy);  // after the player sprite, only when it was drawn (not while blinking / hidden)
    bool playerSpriteDrawn_ = false;
    double helmetAtX_ = 0, helmetAtY_ = 0;  // the drawn frame's "Helmet" point (world px)
    void drawDarkness(int cx, int cy);  // Environment 1 / 2 / 6 (dark cave, lighthouse): dark layer with lit discs, play only
    // Environment 3 / 4 / 5 (Demo 2.1 stage draw FUN_00583ba0 and its colour helpers FUN_00588120 / FUN_005881f0 / FUN_00583a80 / sky FUN_00588*): the
    // sky colour and the 0xRRGGBB tints of the backdrop layers, backdrop objects and tile layer, with the thunder flash timer (Stage +0x24).
    struct EnvLook { uint32_t sky = 0; uint32_t layers = 0xFFFFFF, objects = 0xFFFFFF, tiles = 0xFFFFFF; };
    EnvLook environmentLook(uint32_t sky) const;
    void tickEnvironment();            // the lightning of 3 / 5 (render-only state: nothing in the simulation reads it)
    void tickScenery();                // setScenery: one world tick with no player
    void parkPlayer();                 // setScenery: Mario off the level, out of every object's reach
    void addRainArea(const nlohmann::json& o);  // Rain 6039 (area)
    void tickRain();
    void stepRainDrops();                       // the drops / splashes (GizmosBatch4.h RainDrop), once a tick
    int rainIntensity() const;                 // 0..10: the fullest area's counter (the editor shows them at full)
    int stormFlash_ = 0, stormSince_ = 31;
    uint32_t stormRng_ = 20241201u;
    const void* crateRide_ = nullptr;     // the crate / wall Mario stood on last tick (compared only, never dereferenced)
    const void* crateRideNow_ = nullptr;  // ... and this tick
    uint32_t floatRng_ = 20261203u;  // crate / ice block buoyancy jitter (the original calls rand(); ours is seeded, deterministic)
    uint32_t floatRand() { floatRng_ = floatRng_ * 1103515245u + 12345u; return (floatRng_ >> 16) & 0x7fffu; }
    bool objectInWater(float x, float y) const { return y >= waterSurfaceY_ || inBatch2Water(x, y) || waterTileAt(x, y); }
    // Last object batch (game/states/LevelViewerFinal.cpp): Vine item 2017, Sky Exit 1015, Frozen Ice 6036, Loop Resetter 6060.
    FinalObjectsState fin_;
    static bool isFinalObject(const std::string& group, int type);
    void spawnFinal();
    void updateFinal();
    void drawFinal(int cx, int cy);
    void growVine(int tx, int ty, int maxTiles = -1);  // maxTiles < 0: GrowingVine::kDefaultTiles
    void spawnYoshiEgg(int tx, int ty);
    bool skyExitFall();
    // Platforms (game/states/LevelViewerPlatforms.cpp): Semi Solid, River Bridge, Solid (tiles), Lift, Sky Lift (moving).
    PlatformState plat_;
    static bool isPlatformObject(const std::string& group, int type);
    void addPlatformCells(const nlohmann::json& o);
    std::vector<struct PlatformCell> platformCellsOf(const nlohmann::json& o) const;  // game/objects/Platforms.h, no side effects
    void spawnPlatforms();
    void updatePlatforms();  // after Mario's tick: lifts move, carry him and catch him from above
    void drawPlatforms(int cx, int cy);
    // Note Block, Music Block, Marimba Block, Music Block Tuner (game/states/LevelViewerNotes.cpp, rules in game/objects/NoteBlock.h).
    NoteState notes_;
    void spawnNotes();
    void updateNotes();                         // after updateBatch2: landing bounce and side bumps
    void noteHit(int tx, int ty, int dir);
    void bounceEnemies();  // enemies standing on a note block hop (LevelViewerNotes.cpp)      // dir: -1 from below, 0 side, +1 landed on
public:
    const NoteState& notes() const { return notes_; }
    const Batch1State& batch1() const { return b1_; }  // read-only, for tests
    bool inEntranceStage() const { return entranceFrom_ >= 0; }
    int entranceType() const { auto it = level_.raw.find("EntranceType"); return it != level_.raw.end() && it->is_number_integer() ? it->get<int>() : 0; }
    const Batch2State& batch2() const { return b2_; }
    const CustomBlocks& customBlocks() const { return custom_; }  // read-only, for tests
    const Batch3State& batch3() const { return b3_; }
    const FinalObjectsState& finalObjects() const { return fin_; }
    const PlatformState& platforms() const { return plat_; }
    PlatformState& platformsForTest() { return plat_; }  // proof tools only (tests/b55_proof.cpp drops a lift to watch it respawn)
    Batch3State& batch3ForTest() { return b3_; }        // tests only (crate breaks inside list loops)
    std::vector<Enemy>& enemiesForTest() { return enemies_; }
    const std::vector<Enemy>& enemies() const { return enemies_; }
    int emergingEnemyCount() const { return static_cast<int>(emergingEnemies_.size()); }  // read-only, for tests (enemy blocks)
    const std::vector<Item>& items() const { return items_; }  // read-only, for tests
    // Crate (6065) number `index` in batch3().gizmos takes `damage` HP; at HP < 1 it breaks and lets its contents out. Hits from
    // the game go through here too (bumpCratesOnBlock).
    void damageCrate(size_t index, int damage);
    // Message 0x4a (attack kind `kind`, Crate vf254 / vf61 @005019e0) to every crate whose box touches [l, r] x [t, b]. big = the
    // attacker's +0x7c flag, shoe = a Goomba's Shoe attacker. True when a crate took the attack (vf254 said yes).
    bool attackCrates(float l, float t, float r, float b, int kind, bool big = false, bool shoe = false);
    size_t crateOtherCount() const { return b3_.crateOthers.size(); }  // tests: held objects of the other lists
    // Adds what broken crates gave back to the stage lists (run once at the end of every tick; tests call it after damageCrate).
    void flushCrateReleases();
    int flyingCostumeCount() const { return static_cast<int>(flyingCostumes_.size()); }  // costume fly-off pieces alive (tests)
    int blockBump(int tx, int ty) const { return bumpOffset(tx, ty); }  // px the block is drawn above its place (tests)
    TileCollision beatCollision(int tx, int ty) const { return collisionAt(tx, ty); }  // read-only, for tests/beat_check.cpp
    bool playerOnGround() const { return player_.onGround(); }                          // read-only, for tests/beat_bot.cpp
    bool playerInWater() const { return player_.inWater(); }
    // Tests (tests/emerge_clip_test.cpp): a block holding `content` (2xxx item type) at (tx, ty), and hitting it from below.
    void testPlaceBlock(int tx, int ty, uint16_t tile, int content) {
        setTile(tx, ty, tile);
        blockContents_[ty * level_.widthTiles + tx] = content;
        if (content == 2024) ++keyCoinMax_;  // the real count is made when the stage loads
    }
    void testHitBlock(int tx, int ty) { hitBlock(tx, ty); }
    void testMakeShell(size_t i) { if (i < enemies_.size()) enemies_[i].testMakeShell(); }
    void testPlaceItem(Item::Kind kind, int tx, int ty, int type) { items_.push_back(Item::placed(kind, tx, ty, type, true)); }
    int testMigrateOurCostumes() { return migrateOurCostumes(); }  // tests: the Beta 5 -> 1000+ costume renumbering of the open level
};

}  // namespace mvr
