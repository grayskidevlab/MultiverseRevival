// LevelViewer: "batch 3 & batch 4" objects:
//   Events & Maze: Enemy Generator (6012), Object Generator (6035), Bowser Fire Generator (6004), Loop Handler (6014), Loop Flag (6015), Camera Boundary (6053).
//   Stops & Finishes: Enemy Stop (1017), Goal Box (6028), Magic Orb (2050).
//   Interactive Gizmos: Conveyor Belt (6030), Cannon (6024), Cannon Ball (3037), Skewer (3045), Burner (6033), Banzai Bill Blaster (6054), Banzai Bill (3069), Message Block (1022).
//   Decorations & Switches: Animated Pixel Art (6044), Pixel Art Wall (6063), Magnet (6059), Crate (6065), Music Block Tuner (6061), On/Off Button (6062), Wind (6038), Rain (6039).
//   Items & Blocks: POW Block (6026, 6047, 6048), Light Block (6041), Weird Mushroom (2026, 2103).
//   Bosses: Bowser Jr. (3032), Boom Boom (3042), Dry Bowser (3082).
//   Extended Enemies: Wiggler (3039), Bob-omb (3022), Boo (3033), Stretch (3044), Eerie (3085), Monty Mole (3035), Rocky Wrench (3036), Magikoopa (3041), Fish Bone (3034), Rex (3083), Chargin' Chuck (3031), RugbyBall (3076), Boulder (3075), Pokey (3080).
//   Custom Enemy (3068): built from the level's CustomEnemyTemplate, every key run (game/objects/CustomEnemy.h; the level side is LevelViewerCustomEnemy.cpp).
//   Classic Variants: Goombrat (3060), Goombud (3074), Aggressive Piranha (3051), Jumping Piranha (3084).
//   Vehicles & Helmets: Yoshi (8001, 8005, 8006, 8007), Shoe (8004), Clown Car (8003), Buzzy Helmet (9001), Spiny Helmet (9002).
//   NPCs: NonPlayerCharacter (6032), NPC PixelArt (6052).
#include "game/editor/Palette.h"
#include "game/states/LevelViewer.h"
#include "game/ui/LevelText.h"
#include "game/ui/MessageBox.h"
#include <SDL.h>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include "engine/audio/Audio.h"
#include "engine/platform/Vfs.h"
#include "engine/platform/Window.h"
#include "engine/render/TextureCache.h"
#include "engine/ui/Kit.h"
#include "game/render/LightMask.h"
#include "game/ui/DialoguePacing.h"

namespace mvr {

namespace {
// True when `dir`'s Vehicle.png has Yoshi pixels where Vehicle.sprite puts body frame 8 and head frame 14 (NSMBU's
// sheet lists those frames but the picture holds only Lakitu's cloud there).
bool vehicleHasYoshi(const std::string& dir, const SpriteSheet& sheet) {
    if (sheet.frames.size() <= 24) return false;
    SDL_Surface* raw = vfs::loadSurface((std::filesystem::path(dir) / ((sheet.image.empty() ? std::string("Vehicle") : sheet.image) + ".png")).string());
    if (!raw) return false;
    SDL_Surface* s = SDL_ConvertSurfaceFormat(raw, SDL_PIXELFORMAT_RGBA32, 0);
    SDL_FreeSurface(raw);
    if (!s) return false;
    auto opaque = [&](const SpriteFrame& f) {
        for (int y = std::max(0, f.y); y < std::min(s->h, f.y + f.h); ++y)
            for (int x = std::max(0, f.x); x < std::min(s->w, f.x + f.w); ++x)
                if (static_cast<const uint8_t*>(s->pixels)[y * s->pitch + x * 4 + 3] > 0) return true;
        return false;
    };
    const bool ok = opaque(sheet.frames[8]) && opaque(sheet.frames[14]);
    SDL_FreeSurface(s);
    return ok;
}
// The styles whose Yoshi stands in when a style has none, nearest look first: the HD NSMB family borrows the NSMB Wii /
// NSMB R / NSMB one, every other style the SMW one (ours; the original has a Yoshi in every sheet it uses).
std::vector<std::string> yoshiFamily(const std::string& style) {
    std::string u;
    for (const char c : style) u += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    if (u.find("NSMB") != std::string::npos || u == "SMO" || u == "SMBS") return {"NSMBWii", "NSMBR", "NSMB", "SMW"};
    return {"SMW", "SMWv3", "NSMB"};
}
// The 8-bit (NES) styles whose own Yoshi is the shared Demo 2.1 V_Yoshi sheets (Resources/Sprite/V_Yoshi*.png: an NES Yoshi,
// the art the Demo 2.1 SMB style draws [C sheet names D:28702-28711; that the default style reads them from Resources/Sprite
// is [I]]). They must not borrow the SMW family's 16-bit two-part Yoshi: Anthony's shot 13 (b6-smb1fix) was that SMW Yoshi
// under an 8-bit Mario, its body hidden by the rider and the tongue (placed for the V_Yoshi mouth, y - 10) hanging below
// the raised SMW head.
bool nesYoshiStyle(const std::string& style) {
    std::string u;
    for (const char c : style) u += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return u.empty() || u == "SMB" || u == "SMBLL" || u == "SMB1E";
}
}  // namespace

bool LevelViewer::yoshiVehicleArt(const SpriteSheet*& sheet, SDL_Texture*& tex) {
    sheet = nullptr;
    tex = nullptr;
    const std::string key = level_.gameTheme + "|" + level_.theme;
    if (key != yoshiArtKey_) {
        yoshiArtKey_ = key;
        yoshiArtDir_.clear();
        std::vector<std::string> dirs = styleSpriteDirs_;
        // SMB1 / NES (raw or resolved style): 2.1's own folders only, never the SMW family's 16-bit Yoshi (the baby was SMW art).
        const bool nes = nesYoshiStyle(level_.gameTheme) || nesYoshiStyle(catalog_.real(level_.gameTheme, level_.theme).style);
        for (const std::string& fam : nes ? std::vector<std::string>{} : yoshiFamily(level_.gameTheme))
            for (const std::string& root : dataDirs_) dirs.push_back((std::filesystem::path(root) / "Resources" / "GameThemes" / fam / "Sprite").string());
        if (nes) for (const std::string& d : spriteDirs_) if (vfs::exists(std::filesystem::path(d) / "V_Yoshi.sprite")) dirs.push_back(d);  // 2.1's Resources/Sprite first
        for (const std::string& d : spriteDirs_) dirs.push_back(d);
        for (const std::string& d : dirs) {
            if (!vfs::exists(std::filesystem::path(d) / "Vehicle.sprite")) continue;
            SpriteSheet s;
            try { s = loadSprite(d, "Vehicle"); } catch (...) { continue; }
            if (vehicleHasYoshi(d, s)) { yoshiArtDir_ = d; break; }
        }
    }
    if (yoshiArtDir_.empty()) return false;
    const std::string wkey = "yoshi|" + yoshiArtDir_;
    auto it = wideSheets_.find(wkey);
    if (it == wideSheets_.end()) {
        WideSheet w;
        try { w.sheet = loadSprite(yoshiArtDir_, "Vehicle"); } catch (...) {}
        w.tex = std::make_unique<TextureCache>(renderer_);
        w.tex->setHd(hdTextures_);
        w.tex->setSearchPaths({yoshiArtDir_});
        it = wideSheets_.emplace(wkey, std::move(w)).first;
    }
    WideSheet& w = it->second;
    sheet = &w.sheet;
    tex = w.tex->get(w.sheet.image.empty() ? std::string("Vehicle") : w.sheet.image);
    return tex != nullptr && w.sheet.frames.size() > 24;
}

// Message Blocks, signs / NPCs and the princess's thanks share one box (game/ui/MessageBox.h): style by the level's game
// style, placed away from Mario, a tail to the source (sx, sy on screen; -1 = none), popping in when `owner` first shows.
void LevelViewer::drawLevelMessage(const void* owner, const std::string& text, int sx, int sy, bool prompt, DialogueView::Kind kind,
                                   std::string speaker, bool blocking) {
    // Only queued here: flushLevelMessage() at the very end of render() hands it to the UI pass (the kit box, drawn above
    // every layer, enemy, Mario and the darkness mask), or draws the Classic pixel box there.
    pendingMsg_ = {true, owner, fillTextTokens(text), sx, sy, prompt, kind, std::move(speaker), blocking};
}

std::string LevelViewer::fillTextTokens(const std::string& text) const {
    if (text.find_first_of("{$") == std::string::npos) return text;  // tokens, or '$' (the coin icon)
    DialogueTokens t;
    t.name = costume_ >= 0 ? std::string(costume::name(costume_)) : character_;  // the costume's own name, as the demo [C]
    t.userName = playerName_.empty() ? std::string("Player") : playerName_;
    t.fps = 60.0;  // the game's fixed tick rate (ours: the demo showed its measured frame rate)
    t.spriteCount = static_cast<int>(enemies_.size() + items_.size());
    return fillDialogueTokens(text, t);
}

void LevelViewer::flushLevelMessage() {
    classicText_.lines.clear();
    if (!pendingMsg_.on) {
        dlg_.on = false;
        return;
    }
    const PendingMessage m = pendingMsg_;
    pendingMsg_.on = false;
    if (m.owner != msgOwner_ || tick_ > msgSeenTick_ + 2) {  // a new box, or the same one shown again: from its first page
        msgOwner_ = m.owner;
        msgOpenTick_ = tick_;
        dlgTw_.reset();
        dlgPages_ = 1;
        dlgPageChars_ = 1 << 20;  // until the UI has laid it out, nothing counts as fully typed
        dlgPageText_.clear();
        dlgPageFlags_.clear();
        dlgShake_ = 0;
        dlgReleased_ = false;
    }
    msgSeenTick_ = tick_;
    const size_t revealed = static_cast<size_t>(std::max(0, dlgTw_.reveal));
    if (classicDialogue_) {  // Options > Menu look: Classic: the Beta 4 pixel box in the world pass, typed out, one page
        dlg_.on = false;
        dlg_.kind = m.kind;  // not drawn, but the typewriter's pace follows the speaker
        dlg_.speaker = m.speaker;
        dlg_.effect = m.effect;
        dlgPages_ = 1;
        const std::string text = stripDialogueTags(m.text);  // the pixel box has no effects: {shake}..{/} tags never show as text
        dlgPageChars_ = static_cast<int>(text.size());
        dlgPageText_ = text;  // the original's stops look at it (Classic has no emphasis / line-end flags)
        dlgPageFlags_.clear();
        MessageBoxParams p;
        p.screenW = screenLayout().worldW;
        p.screenH = screenLayout().worldH;
        p.playerY = playing_ ? static_cast<int>(player_.y() - camY_) - 16 : -1;
        p.sourceX = m.sx;
        p.sourceY = m.sy;
        p.openFrames = static_cast<int>(tick_ - msgOpenTick_);
        p.reduceMotion = reduceMotion_;
        size_t cut = std::min(text.size(), revealed);
        while (cut > 0 && cut < text.size() && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80) --cut;  // whole characters (the coin)
        const std::string shown = m.blocking ? text.substr(0, cut) : text;
        p.prompt = m.prompt && (!m.blocking || revealed >= text.size());
        p.tick = static_cast<int>(tick_);
        if (!m.wordWrap) p.maxTextWidth = 1 << 16;  // WordWrap off: only the text's own new lines break it
        const BitmapFont& font = !m.proportional && speechFontMono_.loaded() ? speechFontMono_ : speechFont_;
        // Beta 6 #29 (Anthony: "make sure the text is smooth as well"): where a world pixel is 2+ screen pixels the text leaves
        // the world's pixel grid and the UI pass draws it smooth on the same lines (the 3DS's 1:1 screen keeps the pixel font).
        std::vector<MessageBoxParams::Line> lines;
        const bool smoothText = screenLayout().worldPx >= 2.0 && kit::smoothTextAvailable();
        if (smoothText) p.textOut = &lines;
        const MessageBoxStyle st = messageBoxStyle(level_.gameTheme);
        if (font.loaded()) drawMessageBox(renderer_, *textures_, font, shown, st, p);
        classicText_.argb = st.text;
        classicText_.outline = st.outline;
        for (const MessageBoxParams::Line& l : lines) classicText_.lines.push_back({l.text, l.x, l.y, l.w});
        return;
    }
    dlg_.on = true;
    dlg_.kind = m.kind;
    dlg_.speaker = m.speaker;
    dlg_.text = m.text;
    dlg_.srcX = m.sx;
    dlg_.srcY = m.sy;
    dlg_.blocking = m.blocking;
    dlg_.page = dlgTw_.page;
    dlg_.reveal = m.blocking ? dlgTw_.reveal : 1 << 20;
    dlg_.openTicks = static_cast<int>(tick_ - msgOpenTick_);
    dlg_.style = level_.gameTheme;
    dlg_.textScale = m.textScale;
    dlg_.wordWrap = m.wordWrap;
    dlg_.effect = m.effect;  // TextEffect (DialogueBox.h)
    // Beta 6 #29: the name / portrait hop as a page starts, the pop of the last letters, the shake, emphasis words, the portrait.
    dlg_.pageTicks = m.blocking ? dlgTw_.pageTicks : static_cast<int>(tick_ - msgOpenTick_);
    dlg_.idleTicks = m.blocking ? dlgTw_.idle : 1 << 20;
    dlg_.shake = static_cast<float>(dlgShake_) / 8.0f;
    dlg_.charTicks = dlgpace::voiceFor(static_cast<int>(m.kind), m.speaker, false).charTicks;
#ifdef __WII__
    dlg_.emphasis = false;  // the Wii keeps the smooth text but skips the per-letter pop and the box shake (speed)
#else
    dlg_.emphasis = m.effect == static_cast<int>(TextEffect::Typewriter);
#endif
    dlg_.portrait = m.portrait;
    dlg_.portraitX = m.portraitSrc.x;
    dlg_.portraitY = m.portraitSrc.y;
    dlg_.portraitW = m.portraitSrc.w;
    dlg_.portraitH = m.portraitSrc.h;
    dlg_.portraitFlip = m.portraitFlip;
}

bool LevelViewer::dialogueBlocking() const {
    if (messagePopupOpen()) return true;
    return std::any_of(b3_.npcs.begin(), b3_.npcs.end(), [](const NonPlayerCharacter& n) { return n.isTalking() && !n.message().empty(); });
}

// While a box waits for you (a Message Block's popup, GameStateMessageBlock; an NPC's talk, GameStateNpcTalk [C]) play
// waits. The text types out with the style's "Text" sound (game/ui/DialoguePacing.h): Classic at the original's pace (v7.8
// [C]: a Message Block 1 character every 5 frames, 25 after "."; an NPC / sign every 2 frames, 10 after "." "," "!"), Modern
// with each speaker's own voice (pace, stops after . ! ? , and line ends, a pitched blip at most every few ticks, a shake on
// ALL-CAPS / "!" words). Holding the button types one per frame. A press (a fresh Jump / A, Enter, a click or a tap) shows the
// whole page, then the next page; the last one closes it (Anthony, docs/QUEUE.md item 51; the original waits for the end of
// the text, then closes on the press).
void LevelViewer::tickDialogue() {
    const bool press = (input_.jump && !msgJumpHeld_) || dlgClick_;
    if (!input_.jump) dlgReleased_ = true;  // the jump that hit the block does not count as holding
    const bool held = input_.jump && msgJumpHeld_ && dlgReleased_;
    dlgClick_ = false;
    msgJumpHeld_ = input_.jump;
    if (dlgShake_ > 0) --dlgShake_;
    const int kind = static_cast<int>(dlg_.kind);
    const dlgpace::Voice voice = dlgpace::voiceFor(kind, dlg_.speaker, classicDialogue_);
    const dlgpace::Page page{&dlgPageText_, &dlgPageFlags_, dlgPageChars_, dlgPages_};
    const bool instant = dlg_.effect == static_cast<int>(TextEffect::Instant);
    const dlgpace::Step s = dlgTw_.tick(voice, kind, page, press, held, instant, classicDialogue_);
    if (s.blip) {
        if (classicDialogue_) playSE("Text");
        else playSEPitched("Text", voice.pitchPct);
    }
#ifndef __WII__  // the Wii: no box shake (speed)
    if (s.emphasis && !reduceMotion_) dlgShake_ = 8;
#endif
    if (s.action == dlgpace::Action::NextPage) {
        dlgPageChars_ = 1 << 20;  // until the UI lays the new page out
        dlgPageText_.clear();
        dlgPageFlags_.clear();
    } else if (s.action == dlgpace::Action::Close) {
        closeDialogue();
    }
}

bool LevelViewer::showFirstDialogueForShots() {
    for (size_t i = 0; i < b3_.npcs.size(); ++i) {
        if (b3_.npcs[i].message().empty()) continue;
        const float x = b3_.npcs[i].x(), y = b3_.npcs[i].y();
        startPlaytest(std::max(8.0f, x - 40), y);
        if (i < b3_.npcs.size()) b3_.npcs[i].startTalk();
        return true;
    }
    for (size_t i = 0; i < b3_.messageBlocks.size(); ++i) {
        if (b3_.messageBlocks[i].message().empty()) continue;
        const MessageBlock& mb = b3_.messageBlocks[i];
        startPlaytest(static_cast<float>(mb.tileX() * 16 + 8), static_cast<float>((mb.tileY() + 4) * 16));
        if (i < b3_.messageBlocks.size()) b3_.messageBlocks[i].bonkFromBelow();
        return true;
    }
    return false;
}

void LevelViewer::closeDialogue() {
    for (MessageBlock& mb : b3_.messageBlocks) mb.closePopup();
    for (NonPlayerCharacter& n : b3_.npcs)
        if (n.isTalking()) n.finishTalk();
    dlgTw_.reset();
    dlgPages_ = 1;
    dlgPageChars_ = 1 << 20;  // the next box starts untyped even before the UI lays it out (tests, a box with no frame drawn)
    dlgPageText_.clear();
    dlgPageFlags_.clear();
    dlgShake_ = 0;
    dlgReleased_ = false;
    swallowJump_ = true;  // the closing press does not make Mario jump
}
static constexpr int T = Level::kTileSize;

bool enemyKind(int type, Enemy::Kind& kind);  // LevelViewer.cpp: the enemies the game can make

bool LevelViewer::isBatch3Object(const std::string& group, int type) {
    if (group == "MapObject") return type == 1017 || type == 1022;
    if (group == "Enemy") {
        return type == 3039 || type == 3022 || type == 3045 || type == 3037 ||
               type == 3032 || type == 3042 || type == 3082 || type == 3033 ||
               type == 3044 || type == 3085 || type == 3035 || type == 3036 ||
               type == 3041 || type == 3034 || type == 3083 || type == 3031 ||
               type == 3076 || type == 3075 || type == 3080 || type == 3068 ||
               type == 3060 || type == 3074 || type == 3051 || type == 3084 || type == 3069;
    }
    if (group == "Item") {
        return type == 6026 || type == 6047 || type == 6048 || type == 6041 ||
               type == 2050 || type == 2026 || type == 2103;
    }
    if (group == "Vehicle") {
        return type == 8001 || type == 8005 || type == 8006 || type == 8007 ||
               type == 8004 || type == 8003;
    }
    if (group == "Helmet") {
        return type == 9001 || type == 9002 || type == 9500;
    }
    return group == "EventObject" && (type == 6012 || type == 6035 || type == 6004 || type == 6014 ||
                                      type == 6015 || type == 6028 || type == 6030 || type == 6024 ||
                                      type == 6026 || type == 6047 || type == 6048 || type == 6041 ||
                                      type == 6032 || type == 6052 || type == 6053 || type == 6033 ||
                                      type == 6054 || type == 6044 || type == 6063 || type == 6059 ||
                                      type == 6065 || type == 6061 || type == 6062 || type == 6038 ||
                                      type == 6039 || type == 2050);
}

void LevelViewer::spawnBatch3() {
    b3_.reset();
    // Level keys are numbers or booleans (the shipped maps store Ignited / Winged / IsAnger / CanFire / CanThrowHammer / PowerUp
    // as true / false): a boolean reads as 1 / 0. It used to read only numbers, so every boolean key fell back to its default.
    auto num = [](const nlohmann::json& o, const char* key, int def) {
        auto f = o.find(key);
        if (f == o.end()) return def;
        if (f->is_boolean()) return f->get<bool>() ? 1 : 0;
        if (!f->is_number()) return def;
        // Clamped before the cast: a double outside int (an internet level) is undefined behaviour in static_cast<int>.
        const double d = f->get<double>();
        return d != d ? def : static_cast<int>(std::clamp(d, -1.0e9, 1.0e9));
    };
    auto str = [](const nlohmann::json& o, const char* key, const char* def) {
        auto f = o.find(key);
        return f != o.end() && f->is_string() ? f->get<std::string>() : std::string(def);
    };

    if (auto it = level_.raw.find("MapObject"); it != level_.raw.end() && it->is_array()) {
        for (const auto& o : *it) {
            if (!o.is_object()) continue;
            const int type = o.value("Type", 0);
            if (type == 1017) {
                b3_.enemyStops.emplace_back(num(o, "X", 0), num(o, "Y", 0), num(o, "Width", 1), num(o, "Height", 1));
            } else if (type == 1022) {
                b3_.messageBlocks.emplace_back(num(o, "X", 0), num(o, "Y", 0), unescapeLevelText(str(o, "Message", "")));  // "\n" [C]
                b3_.messageBlocks.back().setEffect(num(o, "MVRTextEffect", 0));
            }
        }
    }

    // 3068: the template list is the open stage's own, then the main stage's (a sub-stage's objects name templates the level keeps
    // with the main stage) [I]. Kept as one shared list for the enemies' transforms.
    {
        nlohmann::json merged = nlohmann::json::array();
        auto addList = [&merged](const nlohmann::json& raw) {
            if (!raw.is_object()) return;
            if (auto ct = raw.find("CustomEnemyTemplate"); ct != raw.end() && ct->is_array())
                for (const auto& t : *ct) merged.push_back(t);
        };
        addList(level_.raw);
        if (stage_ != 0) addList(mainStage_.raw);
        b3_.customTemplates = std::make_shared<const nlohmann::json>(std::move(merged));
    }
    const nlohmann::json* customTemplates = b3_.customTemplates.get();

    if (auto it = level_.raw.find("Enemy"); it != level_.raw.end() && it->is_array()) {
        for (const auto& o : *it) {
            if (!o.is_object()) continue;
            const int type = o.value("Type", 0);
            const float x = static_cast<float>(o.value("X", 0.0)), y = static_cast<float>(o.value("Y", 0.0));
            if (isHiddenInContainerBlock(x, y, type)) continue;  // #53: inside ?/brick block
            switch (type) {
                case 3039: b3_.wigglers.emplace_back(x, y, num(o, "IsAnger", 0) != 0); break;
                case 3022: b3_.bobombs.emplace_back(x, y, num(o, "Ignited", 0) != 0); break;
                case 3045: b3_.skewers.emplace_back(x, y, num(o, "Direction", 0), num(o, "Length", 6)); break;  // no key = Direction 0 (Down), [C] Demo 2.1 data
                case 3032:
                    b3_.bowserJrs.emplace_back(x, y);
                    b3_.bowserJrs.back().setAttacks(num(o, "CanFire", 1) != 0, num(o, "CanThrowHammer", 0) != 0, num(o, "PowerUp", 0) != 0);
                    break;
                case 3042: b3_.boomBooms.emplace_back(x, y, num(o, "Winged", 0) != 0); break;
                case 3082:  // Dry Bowser: the Bowser class, bones as hammers, fire breath [guess]
                    b3_.dryBowsers.emplace_back(x, y, true, true, false, 8, true, 3082u);
                    b3_.dryBowsers.back().setLevelBottom(static_cast<float>(level_.heightTiles * T));
                    break;
                case 3033:
                    if (num(o, "CirclingBuddies", 0) != 0) {  // ring of 10, 30 degrees apart (ExtendedEnemies.h)
                        for (int i = 0; i < 10; ++i) b3_.boos.emplace_back(x, y, num(o, "Winged", 0) != 0, i * 30.0f);
                    } else b3_.boos.emplace_back(x, y);
                    break;
                case 3044: b3_.stretches.emplace_back(x, y); break;
                case 3085: b3_.eeries.emplace_back(x, y, static_cast<int>(num(o, "MoveType", 0)), static_cast<int>(num(o, "Direction", 0)), num(o, "Winged", 0) != 0); break;
                case 3035: b3_.montyMoles.emplace_back(x, y, num(o, "Winged", 0) != 0); break;  // Winged: the hopping mole [C]
                case 3036: b3_.rockyWrenches.emplace_back(x, y); break;
                case 3041: b3_.magikoopas.emplace_back(x, y); break;
                case 3034: b3_.fishBones.emplace_back(x, y); break;
                case 3083: b3_.rexes.emplace_back(x, y, true, num(o, "IsSquished", 0) != 0); break;
                case 3031: b3_.chucks.emplace_back(x, y); break;
                case 3076: b3_.rugbyBalls.emplace_back(x, y); break;
                case 3075: b3_.boulders.emplace_back(x, y); break;
                case 3080: b3_.pokeys.emplace_back(x, y, num(o, "Length", PokeyEnemy::kDefaultSegments)); break;
                case 3069: b3_.banzaiBills.emplace_back(x, y); break;
                case 3060:
                case 3074:
                case 3051:
                case 3084:
                    b3_.variants.emplace_back(type, x, y);
                    break;
                case 3068: {
                    // The pictures (Texture) are read here when Batch 2 did not read them; drawn by drawCustomEnemyArt.
                    if (b2_.images.empty()) {
                        auto texList = [&](const nlohmann::json& raw) {
                            if (!b2_.images.empty() || !raw.is_object()) return;
                            if (auto tx = raw.find("Texture"); tx != raw.end() && tx->is_array()) {
                                b2_.images = loadPixelArtImages(*tx);
                                b2_.artTextures.assign(b2_.images.size(), nullptr);
                            }
                        };
                        texList(level_.raw);
                        if (stage_ != 0) texList(mainStage_.raw);
                    }
                    b3_.customEnemies.emplace_back(x, y, resolveCustomEnemy(o, customTemplates), b3_.customTemplates);
                    b3_.customEnemies.back().setArtFlip(o.value("FlipH", false), o.value("FlipV", false));
                    break;
                }
                default: break;
            }
        }
    }

    if (auto it = level_.raw.find("Vehicle"); it != level_.raw.end() && it->is_array()) {
        for (const auto& o : *it) {
            if (!o.is_object()) continue;
            const int type = o.value("Type", 0);
            const float x = static_cast<float>(o.value("X", 0.0)), y = static_cast<float>(o.value("Y", 0.0));
            if (isHiddenInContainerBlock(x, y, type)) continue;  // #53: inside ?/brick block
            switch (type) {
                case 8001: b3_.yoshis.emplace_back(x, y, YoshiVehicle::Color::Green); break;
                case 8005: b3_.yoshis.emplace_back(x, y, YoshiVehicle::Color::Red); break;
                case 8006: b3_.yoshis.emplace_back(x, y, YoshiVehicle::Color::Yellow); break;
                case 8007: b3_.yoshis.emplace_back(x, y, YoshiVehicle::Color::Blue); break;
                case 8004: {  // keys "ShoeType", "Winged", "PowerUp" (Vehicles.h)
                    auto flag = [&](const char* k) { auto f = o.find(k); return f != o.end() && (f->is_boolean() ? f->get<bool>() : f->is_number() && f->get<double>() != 0); };
                    auto st = o.find("ShoeType");
                    const bool stiletto = st != o.end() && st->is_number() && st->get<int>() == 1;
                    b3_.shoes.emplace_back(x, y, stiletto ? GoombaShoe::Type::Stiletto : GoombaShoe::Type::Goomba, flag("Winged"), flag("PowerUp"));
                    break;
                }
                case 8003: b3_.clownCars.emplace_back(x, y); break;
                default: break;
            }
            // Yoshi "IsBaby" (Mario78 Yoshi.c [C]): a Baby Yoshi (1-1 Goomba Plains), see YoshiVehicle::baby().
            if ((type == 8001 || type == 8005 || type == 8006 || type == 8007) && o.contains("IsBaby") && o["IsBaby"].is_boolean())
                b3_.yoshis.back().setBaby(o["IsBaby"].get<bool>());
        }
    }

    if (auto it = level_.raw.find("Helmet"); it != level_.raw.end() && it->is_array()) {
        for (const auto& o : *it) {
            if (!o.is_object()) continue;
            const int type = o.value("Type", 0);
            const float x = static_cast<float>(o.value("X", 0.0)), y = static_cast<float>(o.value("Y", 0.0));
            if (isHiddenInContainerBlock(x, y, type)) continue;  // #53: inside ?/brick block
            if (type == 9001) b3_.helmets.emplace_back(x, y, ShellHelmet::Kind::Buzzy);
            else if (type == 9002) b3_.helmets.emplace_back(x, y, ShellHelmet::Kind::Spiny);
            else if (type == 9500) b3_.helmets.emplace_back(x, y, ShellHelmet::Kind::Pumpkin);
        }
    }

    if (auto it = level_.raw.find("Item"); it != level_.raw.end() && it->is_array()) {
        for (const auto& o : *it) {
            if (!o.is_object()) continue;
            const int type = o.value("Type", 0);
            const float x = static_cast<float>(o.value("X", 0.0)), y = static_cast<float>(o.value("Y", 0.0));
            if (type == 2050) b3_.magicOrbs.emplace_back(x, y);
            else if (type == 2026 || type == 2103) b3_.weirdForm.active = true;
        }
    }

    if (auto it = level_.raw.find("EventObject"); it != level_.raw.end() && it->is_array()) {
        for (const auto& o : *it) {
            if (!o.is_object()) continue;
            const int type = o.value("Type", 0);
            const float x = static_cast<float>(o.value("X", 0.0)), y = static_cast<float>(o.value("Y", 0.0));
            if (isHiddenInContainerBlock(x, y, type)) continue;  // #53: inside ?/brick block
            switch (type) {
                case 6012:
                case 6035: {
                    EnemyGenerator::Params p;
                    p.enemyType = num(o, "EnemyType", -1);
                    p.generateType = num(o, "GenerateType", -1);
                    p.interval = num(o, "Interval", 1);
                    p.chance = num(o, "Chance", 100);
                    p.maxCount = num(o, "MaxCount", 3);
                    p.range = num(o, "Range", 0);
                    p.position = num(o, "GeneratePosition", 0);
                    b3_.generators.emplace_back(x, y, p);
                    break;
                }
                case 6004: {
                    EnemyGenerator::Params p;
                    p.enemyType = 31;
                    p.interval = num(o, "Interval", 4);
                    p.chance = 100;
                    p.maxCount = 2;
                    p.range = 1;
                    p.position = 2;
                    b3_.generators.emplace_back(x, y, p);
                    break;
                }
                case 6014:
                    b3_.handlers.emplace_back(x, y, num(o, "NextPage", -1), num(o, "RequiredCorrectWayCount", 0));
                    break;
                case 6015:
                    b3_.flags.emplace_back(x, y);
                    break;
                case 6028:
                    b3_.goalBoxes.emplace_back(x, y);
                    break;
                case 2050:
                    b3_.magicOrbs.emplace_back(x, y);
                    break;
                case 6030:
                    b3_.conveyors.emplace_back(x, y, num(o, "Length", 2), num(o, "Direction", 0), num(o, "Speed", 1), num(o, "Design", 0));
                    break;
                case 6024:  // an absent Chance is 30 (v5.22 Cannon ctor: offset 0x18 = 0x1e [C]; 109 shipped cannons leave it out)
                    b3_.cannons.emplace_back(x, y, num(o, "Direction", 4), num(o, "Interval", 3), num(o, "Chance", 30), num(o, "FireType", 1),
                                             o.value("Ignited", false));
                    break;
                case 6033:
                    b3_.burners.emplace_back(x, y, num(o, "Direction", BurnerHazard::kDefaultDirection), 180, num(o, "Action", 0), num(o, "Bullet", 0));
                    break;
                case 6054:
                    b3_.banzaiBlasters.emplace_back(x, y, num(o, "Interval", BanzaiBillBlaster::kDefaultIntervalSeconds));
                    break;
                case 6026:
                    b3_.powBlocks.emplace_back(x, y, PowBlock::Color::Blue);
                    break;
                case 6047:
                    b3_.powBlocks.emplace_back(x, y, PowBlock::Color::Red);
                    break;
                case 6048:
                    b3_.powBlocks.emplace_back(x, y, PowBlock::Color::Yellow);
                    break;
                case 6041:
                    b3_.lightBlocks.emplace_back(x, y);
                    b3_.lightBlocks.back().setCycle(num(o, "LightingCycle", 0));
                    break;
                case 6032:
                case 6052: {
                    const auto trig = num(o, "Trigger", 0) == 1 ? NonPlayerCharacter::Trigger::UpButton
                                                                : NonPlayerCharacter::Trigger::Touch;
                    b3_.npcs.emplace_back(x, y, num(o, "NpcType", 0), trig, unescapeLevelText(str(o, "Message", "")),
                                          num(o, "ItemAfterEvent", 0), type == 6052);
                    NonPlayerCharacter::TextOptions to;  // TextRendering group (NonPlayerCharacter.h)
                    to.font = num(o, "TextFont", 1);
                    to.effect = num(o, "MVRTextEffect", 0);
                    if (auto f = o.find("ProportionalPitch"); f != o.end() && f->is_boolean()) to.proportional = f->get<bool>();
                    if (auto f = o.find("WordWrap"); f != o.end() && f->is_boolean()) to.wordWrap = f->get<bool>();
                    b3_.npcs.back().setTextOptions(to);
                    b3_.npcs.back().setFacing(npcFacingOf(o));  // MVRFacing, else the old MVRFacePlayer, else LookAt (NonPlayerCharacter.h)
                    if (type == 6052) {  // idle and talk picture lists, PixelArtDelay (NonPlayerCharacter.h)
                        NonPlayerCharacter& n = b3_.npcs.back();
                        n.setPixelArtIds(NonPlayerCharacter::splitIds(str(o, "PixelArtID", "")));
                        n.setTalkPixelArtIds(NonPlayerCharacter::splitIds(str(o, "PixelArtID-Talk", "")));
                        n.setPixelArtDelay(num(o, "PixelArtDelay", NonPlayerCharacter::kDefaultPixelArtDelay));
                    }
                    break;
                }
                case 6038:
                    b3_.weather.windActive = true;
                    break;
                case 6039:
                    b3_.weather.rainActive = true; addRainArea(o);
                    break;
                case 6044:
                case 6063:
                case 6059:
                case 6065:
                case 6061:
                case 6062:
                case 6053: {
                    StageGizmo g{type, x, y, true};
                    // Animated Pixel Art 6044 reads IsFront into the same PixelArt field as Pixel Art 6040 (PixelArtAnimation /
                    // PixelArt loaders, Mario78 decomp [C]): without it, behind the tiles like 6040 (Anthony: waterfalls drew
                    // over the cliffs). Pixel Art Wall 6063 too: across every level the original game reports IsFront false for
                    // every wall whose file has no IsFront key (3,686 of 3,686; files only store true) [C, parity dumps
                    // 2026-12-08]. A front default drew Splunkin Groveyard's bushes over Mario. The others keep their old default.
                    g.front = type != 6044 && type != 6063;
                    if (auto f = o.find("IsFront"); f != o.end() && f->is_boolean()) g.front = f->get<bool>();
                    g.layer = num(o, "Layer", 0);
                    g.opacity = num(o, "Opacity", 100);
                    g.scale = std::max(1, num(o, "Scale", type == 6063 ? 2 : 1));
                    g.scale = std::min(16, g.scale);  // 1..16 for 6044 and 6063 (the attachable's clamp, GizmosBatch4.h). For 6063 an ABSENT Scale is 2 (8x8 art fills a tile), an explicit 1 is 1: a minimum of 2 doubled Into the Nether's 16x16 obsidian / planks (the author's picture shows 16 px tiles)
                    if (auto f = o.find("FlipH"); f != o.end() && f->is_boolean()) g.flipH = f->get<bool>();
                    if (auto f = o.find("FlipV"); f != o.end() && f->is_boolean()) g.flipV = f->get<bool>();
                    g.behavior = num(o, "Behavior", 0);
                    g.crateKind = std::clamp(num(o, "SubType", 0), 0, 4);
                    g.crateDamage = std::clamp(num(o, "DamageState", 0), 0, 2);
                    g.crateHp = 6 - 2 * g.crateDamage;  // HP 6 / 4 / 2 (GizmosBatch4.h crateHp)
                    g.delay = std::clamp(num(o, "Delay", 16), 1, 0x7fff);  // Demo 2.1 default 0x10 (GizmosBatch4.h); < 1 counts as 1
                    g.animBase = num(o, "AnimationBase", 0);
                    g.wTiles = std::max(1, num(o, "Width", 1));
                    g.hTiles = std::max(1, num(o, "Height", 1));
                    // The Pixel Art Wall and the Crate draw (and collide) tile by tile: 1..256 tiles each way, so a level
                    // from the internet cannot make every frame loop over millions of tiles (ours, review).
                    constexpr int kMaxGizmoTiles = 256;
                    if (type == 6063) {
                        g.wTiles = std::min(g.wTiles, kMaxGizmoTiles);
                        g.hTiles = std::min(g.hTiles, kMaxGizmoTiles);
                    }
                    if (type == 6053) {  // CameraBoundary [C keys]: Direction 0 Right / 1 Left / 2 Bottom, UnlockCondition 0 any / 1 all / 2 touch
                        g.camDir = std::clamp(num(o, "Direction", 0), 0, 2);
                        g.unlockCond = std::clamp(num(o, "UnlockCondition", 0), 0, 2);
                    }
                    if (type == 6065) {  // Demo 2.1 Crate [C] (factory case 0x17b1, box FUN_00503f80): Width x Height tiles,
                        // default 3 x 3; X is the box's centre, Y its bottom. Kept here as the top-left corner.
                        g.wTiles = std::clamp(num(o, "Width", 3), 1, kMaxGizmoTiles);
                        g.hTiles = std::clamp(num(o, "Height", 3), 1, kMaxGizmoTiles);
                        g.x = x - g.wTiles * 8.0f;
                        g.y = y - g.hTiles * 16.0f;
                    }
                    const std::string list = str(o, "PixelArtID", "");
                    for (size_t s = 0; s <= list.size();) {
                        size_t e = list.find(',', s);
                        if (e == std::string::npos) e = list.size();
                        std::string id = list.substr(s, e - s);
                        const size_t a = id.find_first_not_of(" \t"), b = id.find_last_not_of(" \t");
                        if (a != std::string::npos) g.ids.push_back(id.substr(a, b - a + 1));
                        s = e + 1;
                    }
                    b3_.gizmos.push_back(std::move(g));
                    break;
                }
                default: break;
            }
        }
    }
}

// Crate (6065) contents, Demo 2.1 [C] (docs/accuracy/work/crate_contents_21.md).
// At play start FUN_0058ff30 goes through every crate and, for each, scans the item list, then the enemy list, then the events and
// the 8000 list (FUN_00590150). An object whose box, shrunk 2 px each side (DAT_00c326e0 = 2.0), lies completely inside the crate's
// own box (vf328) and that answers vf272 (0x440) "can go in a crate" yes is taken in: its state is saved and set to 0x4f, its
// position becomes relative to the crate's X centre / Y bottom, it goes on the crate's vector (@00503c10) and is erased from the
// stage list (FUN_004d3b00), so it neither ticks nor collides. One that is not inside but whose shrunk box overlaps the crate's
// box shrunk 4 px (DAT_00c327b8 = 4.0) is hit with message 0x4a, attack kind 0x10, when its vf254(0x10) allows it: every
// EnemyObjectBase enemy (@00568be0, yes while its hurt timers are 0) is knocked away; items say no (@0044e2b0) and stay.
// (The call site at 0059002b builds {crate, &full box, &box - 4} for FUN_00590150: its param_1[1] is the full box, [2] the shrunk
// one; the first version had them the other way round, and the coins in the top and bottom rows of Splunkin Groveyard's first
// Pumpkin crate stayed out. The 2.1 draw dump of that level has all four at priority 44, the crate's contents [C].)
// An item's box (vf328 @005b8120 with vf332 @005b8260 at scale 1): 13 x 16, x - 6 .. x + 5, y - 15 .. y [C].
// Here: items_ (every item, coins included, vf272 yes for all of them), enemies_ (the EnemyObjectBase walkers), then Revival's
// other lists whose classes say yes: the Bros, Blooper, Cheep Cheep, Rex, Bob-omb (enemies, +0x84), the POW Block, Spring and
// Light Block (events, +0xb4) and Yoshi, the Goomba's Shoe and the Clown Car (vehicles, +0xc0). Those are kept inside a
// CrateOther and come back at crate origin + offset on the break; their box is 16 x 16 above their (x, y) point [I: each class's
// own vf328 box is not read], and the crate does not draw them (a see-through Ice / Crystal crate shows only items and enemies_)
// [ours: their draw code lives in the per-list band loops]. Not taken in: PSwitch (a door-system list, no position setter), the
// Cloud vehicle, Frozen Ice and the Chain Chomp stake (no such list objects at play start in Revival) [ours: not done].
// Which classes say yes, from the 2.1 vtables [C]: vf272 @0044e2d0 calls vf270 (0x438); vf270 @0044e220 returns 1, @0044e200
// returns 0; a few classes have vf272 = @0044e220 itself. Yes: every item, the EnemyObjectBase walkers, CustomEnemy (3068: vf272
// @0044e2d0 -> vf270 @0044e220), DryBone, Thwomp, the Hammer / Fire / Boomerang / Sledge / Ice Bros and the three Heavy Bros,
// Lakitu, Blooper, Cheep Cheep, Bob-omb, Chain Chomp, Bill Blaster, Bowser, Dry Bowser, Bowser Junior, Boom Boom, Boo, Stretch,
// Eerie, Monty Mole, MagiKoopa, Fish Bone, Wiggler, Rex, Goombrat / Goombud / Jumping Piranha (Revival's VariantEnemy), Cannon,
// Banzai Bill, Banzai Bill Blaster, POW Block, Spring, Light Block, PSwitch, FrozenIce, ChainChompStake, Yoshi, Goomba's Shoe,
// Clown Car, Cloud. No (vf270 @0044e200): Rocky Wrench, Rugby Ball, Boulder, Pokey, Skewer, Fire Bar, Roto Disc, Ball 'n'
// Chain, Grinder, Bumper, Burner, Conveyor Belt, Donut / Flip blocks, NPCs, Pixel Art, signs, the goal objects. Unread (the
// export has only 13 slots of their vtables): Chargin' Chuck, Podoboo; Revival's Angry Sun is ours: those stay out [I].
// Box: 16 x 16 above the (x, y) point for the classes whose vf328 is not read [I]; CustomEnemy's vf328 @00483ed0 is
// X - W/2 .. X + W/2 - 1, Y - H + 1 .. Y with vf332 @004afe10's size (16 x 16, else HitBoxWidth / Height) [C].
namespace {
template <class T> float crateObjX(const T& o) { return o.x(); }
template <class T> float crateObjY(const T& o) { return o.y(); }
template <class T> void crateObjPlace(T& o, float x, float y) { o.setPosition(x, y); }
template <class T> int crateObjType(const T&, int type) { return type; }
template <class T> void crateObjBox(const T& o, float& l, float& t, float& r, float& b) {
    l = crateObjX(o) - 8.0f; r = crateObjX(o) + 8.0f; t = crateObjY(o) - 16.0f; b = crateObjY(o);
}
// Revival's VariantEnemy keeps its position in public fields.
float crateObjX(const VariantEnemy& o) { return o.x; }
float crateObjY(const VariantEnemy& o) { return o.y; }
void crateObjPlace(VariantEnemy& o, float x, float y) { o.x = x; o.y = y; }
int crateObjType(const VariantEnemy& o, int) { return o.type; }
void crateObjBox(const VariantEnemy& o, float& l, float& t, float& r, float& b) {
    l = o.x - 8.0f; r = o.x + 8.0f; t = o.y - 16.0f; b = o.y;
}
// A Heavy Bro is a Sledge Bro body plus its stomp count.
float crateObjX(const HeavyBrothers& o) { return o.body.x(); }
float crateObjY(const HeavyBrothers& o) { return o.body.y(); }
void crateObjPlace(HeavyBrothers& o, float x, float y) { o.body.setPosition(x, y); }
void crateObjBox(const HeavyBrothers& o, float& l, float& t, float& r, float& b) {
    l = o.body.x() - 8.0f; r = o.body.x() + 8.0f; t = o.body.y() - 16.0f; b = o.body.y();
}
void crateObjBox(const CustomEnemy& o, float& l, float& t, float& r, float& b) {
    l = o.x() - o.halfWidth(); r = o.x() + o.halfWidth() - 1.0f; t = o.y() - o.height() + 1.0f; b = o.y();
}

template <class T>
void takeIntoCrate(std::vector<T>& list, int type, size_t ci, float ox, float oy,
                   const std::function<bool(float, float, float, float)>& inside, std::vector<Batch3State::CrateOther>& out) {
    for (size_t k = 0; k < list.size();) {
        const T& o = list[k];
        float l, t, r, b;
        crateObjBox(o, l, t, r, b);
        if (!inside(l, t, r, b)) { ++k; continue; }
        std::vector<T>* home = &list;
        out.push_back({ci, crateObjType(o, type), crateObjX(o) - ox, crateObjY(o) - oy, [held = o, home](float x, float y) mutable {
                           crateObjPlace(held, x, y);
                           home->push_back(held);
                       }});
        list.erase(list.begin() + static_cast<std::ptrdiff_t>(k));
    }
}
}  // namespace

void LevelViewer::captureCrateContents() {
    auto& gz = b3_.gizmos;
    b3_.crateItems.clear();
    b3_.crateEnemies.clear();
    b3_.crateOthers.clear();
    for (size_t ci = 0; ci < gz.size(); ++ci) {
        const StageGizmo& c = gz[ci];
        if (!c.active || c.type != 6065) continue;
        // The crate's box as vf328 @00503f80 gives it: X - W/2 .. X + W/2 - 1, Y - 16 H .. Y [C].
        const float cl = c.left(), ct = c.top(), cr = c.right() - 1.0f, cb = c.bottom();
        const float il = cl + 4.0f, itop = ct + 4.0f, ir = cr - 4.0f, ib = cb - 4.0f;
        const float ox = c.originX(), oy = c.originY();
        const auto inside = [&](float l, float t, float r, float b) {
            return l + 2.0f >= cl && t + 2.0f >= ct && r - 2.0f <= cr && b - 2.0f <= cb;
        };
        const auto overlaps = [&](float l, float t, float r, float b) {
            return l + 2.0f <= ir && r - 2.0f >= il && t + 2.0f <= ib && b - 2.0f >= itop;
        };
        for (size_t k = 0; k < items_.size();) {  // items first (the stage list +0x90)
            const Item& m = items_[k];
            if (m.state() == Item::State::Active && inside(m.x() - 6.0f, m.y() - 15.0f, m.x() + 5.0f, m.y())) {
                b3_.crateItems.push_back({ci, m, m.x() - ox, m.y() - oy});
                items_.erase(items_.begin() + static_cast<std::ptrdiff_t>(k));
            } else {
                ++k;
            }
        }
        for (size_t k = 0; k < enemies_.size();) {  // then enemies (+0x84)
            Enemy& e = enemies_[k];
            if (e.state() == Enemy::State::Gone) { ++k; continue; }
            const float l = e.x() - e.halfWidth(), r = e.x() + e.halfWidth(), b = e.y(), t = b - e.height();
            if (inside(l, t, r, b)) {
                b3_.crateEnemies.push_back({ci, e, e.x() - ox, e.y() - oy});
                enemies_.erase(enemies_.begin() + static_cast<std::ptrdiff_t>(k));
                continue;
            }
            if (overlaps(l, t, r, b)) e.knockAway(ox);  // hit 0x4a / kind 0x10; the base reaction knocks it away [I: per-class refusals]
            ++k;
        }
        const std::function<bool(float, float, float, float)> in = inside;
        auto& o = b3_.crateOthers;
        takeIntoCrate(b1_.hammerBros, 3015, ci, ox, oy, in, o);
        takeIntoCrate(b1_.fireBros, 3030, ci, ox, oy, in, o);
        takeIntoCrate(b1_.boomerangBros, 3029, ci, ox, oy, in, o);
        takeIntoCrate(b1_.sledgeBros, 3023, ci, ox, oy, in, o);
        takeIntoCrate(b1_.bloopers, 3010, ci, ox, oy, in, o);
        takeIntoCrate(b1_.cheepCheeps, 3011, ci, ox, oy, in, o);
        takeIntoCrate(b3_.rexes, 3083, ci, ox, oy, in, o);
        takeIntoCrate(b3_.bobombs, 3022, ci, ox, oy, in, o);
        takeIntoCrate(b3_.customEnemies, 3068, ci, ox, oy, in, o);
        takeIntoCrate(b1_.dryBones, 3025, ci, ox, oy, in, o);
        takeIntoCrate(b1_.thwomps, 3024, ci, ox, oy, in, o);
        takeIntoCrate(b1_.heavyBros, 3077, ci, ox, oy, in, o);
        takeIntoCrate(iceBros_, 3054, ci, ox, oy, in, o);
        takeIntoCrate(b1_.lakitus, 3016, ci, ox, oy, in, o);
        takeIntoCrate(b2_.chomps, 3021, ci, ox, oy, in, o);
        takeIntoCrate(b2_.blasters, 1018, ci, ox, oy, in, o);
        takeIntoCrate(b2_.bowsers, 3008, ci, ox, oy, in, o);
        takeIntoCrate(b3_.dryBowsers, 3082, ci, ox, oy, in, o);
        takeIntoCrate(b3_.bowserJrs, 3032, ci, ox, oy, in, o);
        takeIntoCrate(b3_.boomBooms, 3042, ci, ox, oy, in, o);
        takeIntoCrate(b3_.boos, 3033, ci, ox, oy, in, o);
        takeIntoCrate(b3_.stretches, 3044, ci, ox, oy, in, o);
        takeIntoCrate(b3_.eeries, 3085, ci, ox, oy, in, o);
        takeIntoCrate(b3_.montyMoles, 3035, ci, ox, oy, in, o);
        takeIntoCrate(b3_.magikoopas, 3041, ci, ox, oy, in, o);
        takeIntoCrate(b3_.fishBones, 3034, ci, ox, oy, in, o);
        takeIntoCrate(b3_.wigglers, 3039, ci, ox, oy, in, o);
        takeIntoCrate(b3_.variants, 3060, ci, ox, oy, in, o);
        takeIntoCrate(b3_.cannons, 6024, ci, ox, oy, in, o);
        takeIntoCrate(b3_.banzaiBills, 3069, ci, ox, oy, in, o);
        takeIntoCrate(b3_.banzaiBlasters, 6054, ci, ox, oy, in, o);
        takeIntoCrate(b3_.powBlocks, 6026, ci, ox, oy, in, o);
        takeIntoCrate(b2_.springs, 6017, ci, ox, oy, in, o);
        takeIntoCrate(b3_.lightBlocks, 6041, ci, ox, oy, in, o);
        takeIntoCrate(b3_.yoshis, 8001, ci, ox, oy, in, o);
        takeIntoCrate(b3_.shoes, 8004, ci, ox, oy, in, o);
        takeIntoCrate(b3_.clownCars, 8003, ci, ox, oy, in, o);
    }
}

// The contents ride with their crate: crate origin + the offset they were taken in at (FUN_00503c10 / the draw @005015f0) [C].
void LevelViewer::moveCrateContents() {
    auto& gz = b3_.gizmos;
    for (auto& h : b3_.crateItems) {
        if (h.crate >= gz.size()) continue;
        const float tx = gz[h.crate].originX() + h.rx, ty = gz[h.crate].originY() + h.ry;
        h.item.carry(tx - h.item.x(), ty);
    }
    for (auto& h : b3_.crateEnemies) {
        if (h.crate >= gz.size()) continue;
        const float tx = gz[h.crate].originX() + h.rx, ty = gz[h.crate].originY() + h.ry;
        h.enemy.shiftBy(tx - h.enemy.x(), ty - h.enemy.y());  // y() stays the placed y (not carry: that subtracts sink_)
    }
}

// Breaking lets everything out, in the order it was taken in (FUN_005037c0) [C]: the old state comes back and the position becomes
// absolute again (crate origin + offset). A Coin 0x7d1 (2001) is collected on the spot (vf63 0xfc(0xaa)) and an object 0x7e7 is
// spawned where it was (the coin popping up: here the block coin, [I]); it does not come back. Other items (2000-2999) get vf64
// (the pending state is applied, @00565ed0), vx = 0 and state 0x29, whose enter (@005b6f20) sets vx 0, vy -4.0: they jump
// straight up (Item::popFromCrate) [C]; no sound of its own [C: FUN_005037c0 plays none]. Enemies and the rest come back as they
// were.
// Ours: the break can come from inside a loop over enemies_, items_, b3_.bobombs... (a kicked shell, a block bumped by a shell,
// a Bob-omb blast), so nothing is pushed onto a stage list here: the returns wait in b3_.crateOut and flushCrateReleases() adds
// them once, at the end of the tick (a guard in tick()). They show from the next frame.
void LevelViewer::flushCrateReleases() {
    auto out = std::move(b3_.crateOut);
    b3_.crateOut.clear();
    for (auto& f : out) f();
}

void LevelViewer::releaseCrate(size_t index) {
    moveCrateContents();
    const float ox = index < b3_.gizmos.size() ? b3_.gizmos[index].originX() : 0.0f;
    for (auto& h : b3_.crateItems) {
        if (h.crate != index) continue;
        Item m = h.item;
        if (m.type() == 2001) {
            ++coins_;
            ++cc_.coins;  // clear conditions
            score_ += 200;
            playSE("Coin");
            if (coins_ >= 100) { coins_ -= 100; ++lives_; playSE("1UP"); }
            const int tx = static_cast<int>(std::floor(m.x() / T));
            const int ty = static_cast<int>(std::lround(m.y() / T)) - 1;
            b3_.crateOut.push_back([this, tx, ty] { items_.emplace_back(Item::Kind::Coin, tx, ty); });  // pops up and goes, like a block's coin
            continue;
        }
        m.popFromCrate();
        b3_.crateOut.push_back([this, m] { items_.push_back(m); });
    }
    for (auto& h : b3_.crateEnemies)
        if (h.crate == index) b3_.crateOut.push_back([this, e = h.enemy] { enemies_.push_back(e); });
    if (index < b3_.gizmos.size()) {
        const float oy = b3_.gizmos[index].originY();
        for (auto& h : b3_.crateOthers)
            if (h.crate == index) b3_.crateOut.push_back([give = h.giveBack, x = ox + h.rx, y = oy + h.ry]() mutable { give(x, y); });
    }
    b3_.crateOthers.erase(std::remove_if(b3_.crateOthers.begin(), b3_.crateOthers.end(), [&](const auto& h) { return h.crate == index; }),
                          b3_.crateOthers.end());
    b3_.crateItems.erase(std::remove_if(b3_.crateItems.begin(), b3_.crateItems.end(), [&](const auto& h) { return h.crate == index; }),
                         b3_.crateItems.end());
    b3_.crateEnemies.erase(std::remove_if(b3_.crateEnemies.begin(), b3_.crateEnemies.end(), [&](const auto& h) { return h.crate == index; }),
                           b3_.crateEnemies.end());
}

// Damage, and the break at HP < 1: state 0x97 -> vf189 @005021f0 [C]: (only at age 0 of that state) the pieces (FUN_00502ee0), the
// contents out (FUN_005037c0), the crate removed (vf61 0xaa), then SE "CrateBreak%s" with %s by SubType: Wooden, Pumpkin, Metal,
// Ice, Crystal (the format string at 00c02518 and the names at 00c02534 / 00c024b4 / 00c024d8 / 00c024d0 / 00c024f0, read from the
// disassembly: Ghidra dropped them).
// The pieces, FUN_00502ee0(crate, 0) [C]: one EffectCrateDebris 0x13cf per 16 px tile of the crate (x = X - w/2 + 8 + 16 col,
// y = Y - h + 16 + 16 row), then 10 more from its middle (X, Y - h/2 + 8). Each: Crate.png frame = the crate's picture base
// (vf4fc) + {3, 0x13, 0x23}[rand % 3] (a Pumpkin re-rolls 0 into 1 + rand % 2: no stems), vx = rand%400/100 - 2,
// vy = rand%300/100 - 5, spin = rand%1000/100 - 5 (tile pieces) or rand%500/100 - 2.5 (middle ones), angle = rand%36000/100. A
// Pumpkin also throws its stem (frame base + 3) with spin rand%2800/100 - 14 [C]. (rand here is rand() * rand(), as the original.)
void LevelViewer::damageCrate(size_t index, int damage) {
    if (index >= b3_.gizmos.size()) return;
    StageGizmo& c = b3_.gizmos[index];
    if (!c.active || c.type != 6065) return;
    c.crateTakeDamage(damage);
    if (c.crateHp >= 1) return;
    const int kind = std::clamp(c.crateKind, 0, 4);
    const int base = kind <= 2 ? kind * 4 : (kind == 3 ? 0x30 : 0x60) + 4 * std::clamp(c.crateDamage, 0, 2);
    auto roll = [](int n) { return static_cast<float>((static_cast<long long>(std::rand()) * std::rand()) % n) / 100.0f; };
    auto piece = [&](float x, float y, float spinRange, float spinOff, int frame) {
        Batch3State::CratePiece p{};
        p.x = x;
        p.y = y;
        p.vx = roll(400) - 2.0f;
        p.vy = roll(300) - 5.0f;
        p.spin = roll(static_cast<int>(spinRange * 100.0f)) - spinOff;
        p.angle = roll(36000);
        p.frame = frame;
        p.bounce = (std::rand() & 1) == 0;  // the constructor: byte +0x138 = ~rand() & 1 [C]
        b3_.cratePieces.push_back(p);
    };
    auto offset = [&]() {
        int i = std::rand() % 3;
        if (kind == 1 && i == 0) i = 1 + std::rand() % 2;
        static const int kOff[3] = {3, 0x13, 0x23};
        return base + kOff[i];
    };
    const float ox = c.originX(), oy = c.originY();
    const int w = std::max(1, c.wTiles), h = std::max(1, c.hTiles);
    const float x0 = ox - w * 8.0f + 8.0f, y0 = oy - h * 16.0f + 16.0f;
    for (int row = 0; row < h; ++row)
        for (int col = 0; col < w; ++col) piece(x0 + col * 16.0f, y0 + row * 16.0f, 10.0f, 5.0f, offset());
    for (int k = 0; k < 10; ++k) piece(x0 + w * 8.0f - 8.0f, y0 + h * 8.0f - 8.0f, 5.0f, 2.5f, offset());
    if (kind == 1) piece(x0 + w * 8.0f - 8.0f, y0 + h * 8.0f - 8.0f, 28.0f, 14.0f, base + 3);
    releaseCrate(index);
    c.active = false;
    static const char* const kBreakSE[5] = {"CrateBreakWooden", "CrateBreakPumpkin", "CrateBreakMetal", "CrateBreakIce", "CrateBreakCrystal"};
    playSE(kBreakSE[kind]);
}

// EffectCrateDebris tick @004ccf40 [C]: gravity (vf78) 0.75 a tick while rising, 0.5 while falling, falling at most 4.0; while it
// falls its vx is multiplied by min(age x 0.001 + 0.975, 1.0); landing with the bounce byte set (once): vy x -0.75 and a new spin
// rand%4000/100 - 20. A wall turns vx round (vf70 @004cd1e0: vx x -1). Drawn at 0x51 (81) turned by its angle (vf55). It goes when
// it leaves the screen (vf3a4) [I: the turn rate is the spin added to the angle each tick; the box is 12 x 12 (vf332)].
void LevelViewer::tickCratePieces() {
    auto& ps = b3_.cratePieces;
    for (auto& p : ps) {
        ++p.age;
        const bool falling = p.vy > 0.0f;
        p.vy = std::min(p.vy + (falling ? 0.5f : 0.75f), 4.0f);
        if (falling) p.vx *= std::min(p.age * 0.001f + 0.975f, 1.0f);
        const float nx = p.x + p.vx;
        if (collisionAt(static_cast<int>(std::floor(nx / T)), static_cast<int>(std::floor((p.y - 6.0f) / T))) == TileCollision::Solid)
            p.vx = -p.vx;
        else
            p.x = nx;
        const float ny = p.y + p.vy;
        const int ty = static_cast<int>(std::floor((ny + 6.0f) / T));
        if (p.vy > 0.0f && collisionAt(static_cast<int>(std::floor(p.x / T)), ty) == TileCollision::Solid) {
            p.y = ty * T - 6.0f;
            if (p.bounce && !p.bounced) {
                p.bounced = true;
                p.vy *= -0.75f;
                p.spin = static_cast<float>((static_cast<long long>(std::rand()) * std::rand()) % 4000) / 100.0f - 20.0f;
            } else {
                p.vy = 0.0f;
                p.vx = 0.0f;
                p.spin = 0.0f;
            }
        } else {
            p.y = ny;
        }
        p.angle += p.spin;
    }
    const float bottom = camY_ + screenLayout().worldH + 32.0f;
    const float left = camX_ - 32.0f, right = camX_ + screenLayout().worldW + 32.0f;
    ps.erase(std::remove_if(ps.begin(), ps.end(), [&](const auto& p) { return p.y > bottom || p.x < left || p.x > right || p.age > 600; }),
             ps.end());
}

void LevelViewer::drawCratePieces(int cx, int cy) {
    if (b3_.cratePieces.empty()) return;
    SDL_Texture* ct = textures_ ? textures_->get("Crate") : nullptr;
    if (!ct) return;
    for (const auto& p : b3_.cratePieces) {
        const SDL_Rect src{(p.frame % 16) * 16, (p.frame / 16) * 16, 16, 16};
        drawTextureEx(renderer_, ct, &src, worldDst(p.x - 8.0f, p.y - 8.0f, 16, 16, cx, cy), p.angle, 0);
    }
}

// A hit block sends message 0x33 to what stands on it (the stage's block hit FUN_0058a210, used by every block hitter) [C]; a crate
// on it takes 1 (Wooden / Pumpkin), 0 (Metal) or 3 (Ice / Crystal) (StageGizmo::crateBumpDamage), only while its landing-hit wait
// +0x138 is over (case 0x33 tests it < 1) [C].
void LevelViewer::bumpCratesOnBlock(int tx, int ty) {
    const float bl = static_cast<float>(tx * T), br = bl + T, top = static_cast<float>(ty * T);
    for (size_t i = 0; i < b3_.gizmos.size(); ++i) {
        const StageGizmo& c = b3_.gizmos[i];
        if (!c.active || c.type != 6065 || std::fabs(c.bottom() - top) > 2.0f || c.right() <= bl || c.left() >= br) continue;
        if (c.crateLandWait > 0) continue;
        damageCrate(i, StageGizmo::crateBumpDamage(c.crateKind));
    }
}

void LevelViewer::tickCrateWaits() {
    for (StageGizmo& c : b3_.gizmos) {
        if (c.type != 6065) continue;
        if (c.crateAttackWait > 0) --c.crateAttackWait;
        if (c.crateLandWait > 0) --c.crateLandWait;
    }
}

// Message 0x4a: Crate vf61 @005019e0 case 0x4a [C]. Ignored while +0x148 > 0; the kind must pass vf254 (crateCanBeHit; every sender
// asks it first, and a fireball turned down plays "HitBlock" instead); the kind becomes a hit class (crateAttackClass) and the
// damage is FUN_00502b60(class, SubType) (crateHitDamage). Unless it broke, +0x148 = 2. The boxes touch when their edges meet
// (the senders compare with <=).
bool LevelViewer::attackCrates(float l, float t, float r, float b, int kind, bool big, bool shoe) {
    bool took = false;
    const int form = form_ == powerup::Form::Giant ? 0xe : player_.big() ? 2 : 1;
    for (size_t i = 0; i < b3_.gizmos.size(); ++i) {
        StageGizmo& c = b3_.gizmos[i];
        if (!c.active || c.type != 6065 || c.crateHp < 1) continue;
        if (c.left() > r || c.right() < l || c.top() > b || c.bottom() < t) continue;
        if (!StageGizmo::crateCanBeHit(kind, c.crateKind)) continue;
        took = true;
        if (c.crateAttackWait > 0) continue;
        const int cls = StageGizmo::crateAttackClass(kind, big, form, shoe);
        damageCrate(i, cls < 0 ? 0 : StageGizmo::crateHitDamage(cls, c.crateKind));
        if (c.active) c.crateAttackWait = 2;
    }
    return took;
}

// Message 0x48 from a ground pound (Demo FUN_005d6fb0: Mario in state 0xe / 0x10 falling faster than 1.0, his lower half down to
// 2 px under his feet; the Crate's vf250 @00503d50 lets kind 3 through for those two states) -> case 0x48 -> FUN_00502e00 [C]: only
// while +0x138 < 1 and with at least 1 px of sideways overlap; class crateLandClass (6 for the Goomba's Shoe, 4 small Mario, 5
// otherwise); then +0x138 = 4.
void LevelViewer::poundCrates(float l, float t, float r, float b) {
    bool shoe = false;
    for (const GoombaShoe& s : b3_.shoes) shoe = shoe || s.mounted();
    for (size_t i = 0; i < b3_.gizmos.size(); ++i) {
        StageGizmo& c = b3_.gizmos[i];
        if (!c.active || c.type != 6065 || c.crateHp < 1 || c.crateLandWait > 0) continue;
        if (c.top() > b || c.bottom() < t) continue;
        if (std::min(c.right(), r) - std::max(c.left(), l) < 1.0f) continue;
        c.crateLandWait = 4;
        damageCrate(i, StageGizmo::crateHitDamage(StageGizmo::crateLandClass(!player_.big(), shoe), c.crateKind));
    }
}

// Yoshi (8001 / 8005 / 8006 / 8007), see Vehicles.h for what is confirmed and what is a guess.
// Landing on his back mounts; Up + Jump gets off; Run = tongue (or spit when the mouth is full); Red spits fire,
// Yellow shakes the ground on landing and Blue flutters, both while holding an enemy (Demo 2.1 rules, Vehicles.h).
void LevelViewer::updateYoshi() {
    auto& ys = b3_.yoshis;
    const bool runEdge = input_.run && !b3_.yoshiPrevRun;
    b3_.yoshiPrevRun = input_.run;
    b3_.yoshiPrevDown = input_.down;
    const float stageH = static_cast<float>(level_.heightTiles * T);
    const YoshiVehicle::SolidFn solid = [this](int tx, int ty) {
        const TileCollision c = collisionAt(tx, ty);
        return c == TileCollision::Solid || c == TileCollision::SemiSolid;
    };
    for (YoshiVehicle& yv : ys) yv.tick(stageGravity_, stageH, solid);
    if (b3_.yoshiRider >= static_cast<int>(ys.size())) b3_.yoshiRider = -1;
    placeTongueCatch();  // the caught thing follows the tip; gone (eaten) once the tongue is in
    if (dyingTicks_ > 0) return;

    if (b3_.yoshiRider < 0) {
        if (b3_.shoeRider >= 0 || b3_.clownRider >= 0) return;  // already riding the shoe or car
        for (size_t i = 0; i < ys.size(); ++i) {
            if (ys[i].canMount(player_.x(), player_.y(), player_.vy())) {
                // FUN_00506bc0 / FUN_005ea9e0: Mario stops, takes Yoshi's facing, "YoshiRide" [C]. Feet on Yoshi's feet:
                // the combined 12 x 28 body stands where Yoshi stood (see the ride box in the main tick).
                ys[i].mount();
                stats::bump(stats::YoshiRides);
                b3_.yoshiRider = static_cast<int>(i);
                player_.setFacing(ys[i].facing());
                player_.spawn(ys[i].x() - static_cast<float>(ys[i].facing()), ys[i].y());
                b3_.yoshiPrevJump = input_.jump;
                b3_.yoshiWasOnGround = true;
                playSE("YoshiRide");
                break;
            }
        }
        return;
    }

    YoshiVehicle& yv = ys[b3_.yoshiRider];
    if (!yv.mounted()) { b3_.yoshiRider = -1; return; }
    yv.syncRider(player_.x(), player_.y(), player_.facing());
    const bool jumpEdge = input_.jump && !b3_.yoshiPrevJump;
    b3_.yoshiPrevJump = input_.jump;

    // Up held + Jump pressed: Mario jumps off with Yoshi's speed (Mario state 7); Yoshi stays (FUN_005e0890) [C].
    if (input_.up && jumpEdge) {
        yv.dismount();
        player_.bounce(true);  // Mario's own jump [I: state 7 through the bounce helper]
        b3_.yoshiRider = -1;
        return;
    }
    // Blue: jumping (or Jump again after 12 ticks of it) while holding an enemy flutters (state 0x58) [C].
    if (jumpEdge && yv.canFlutter() && (!yv.fluttering() || yv.flutterRestartable())) {
        player_.push(player_.vx(), yv.startFlutter(player_.vy()));
        ++b3_.yoshiFlightLift;
    } else if (yv.fluttering()) {
        const float vy = yv.flutterStep(player_.onGround());
        if (yv.fluttering()) { player_.push(player_.vx(), vy); ++b3_.yoshiFlightLift; }
    }
    // Yellow: landing while holding an enemy: two shock waves along the ground and a 24-tick shake (FUN_00509e10) [C].
    // The waves (object 0x178b) are not built as objects: each knocks the grounded enemies it reaches, travelling
    // 2 px a tick for the shake's length [I].
    const bool onGround = player_.onGround();
    if (onGround && !b3_.yoshiWasOnGround && yv.shocksOnLanding()) {
        b3_.quakeTimer = YoshiVehicle::kShockShake;
        playSE("Thwomp");
        const float reach = YoshiVehicle::kShockSpeed * YoshiVehicle::kShockShake + YoshiVehicle::kRideWidth * 0.5f;
        for (Enemy& e : enemies_) {
            if (e.state() == Enemy::State::Gone || e.state() == Enemy::State::KnockedAway) continue;
            if (std::fabs(e.x() - player_.x()) < reach && std::fabs(e.y() - player_.y()) < 8.0f) {
                e.knockAway(player_.x());
                score_ += 200;
            }
        }
    }
    b3_.yoshiWasOnGround = onGround;

    // Run: the tongue with an empty mouth, a spit with a full one (FUN_005091f0) [C]. Mario's own fireball is off while
    // he rides Yoshi (FUN_005d5170; updateFireballs checks yoshiMounted()).
    if (runEdge) {
        if (yv.hasMouthItem()) {
            const int kind = yv.mouthKind();
            const int held = yv.spit();
            const int dir = yv.facing();
            const float sx = yv.x() + dir * YoshiVehicle::kTongueX, sy = yv.y() - YoshiVehicle::kTongueY;
            if (yv.spitsFire(held)) {  // YoshiFire 0xfa5: one, three in a spread for a Fire Mario rider (Demo 2.1) [C] (LevelViewerBubbles.cpp)
                spitYoshiFire(sx, sy + 8.0f, dir, form_ == powerup::Form::Fire);
                playSE("YoshiFire");
            } else if (YoshiVehicle::isEnemyType(held)) {  // state 0x69 / 0x6a (Down): a kicked / placed shell [I]
                enemies_.emplace_back(static_cast<Enemy::Kind>(kind), sx, yv.y());
                Enemy& sh = enemies_.back();
                sh.setType(held);
                sh.activate(player_.x());
                sh.stomp(0.0f);
                if (!input_.down) sh.kick(sx - dir * 5.0f);
                playSE("YoshiSpit");
            } else {
                playSE("YoshiSpit");
            }
        } else if (yv.startTongue()) {
            playSE("YoshiTongue");
        }
    }

    // The tip catches the first catchable thing (vtable +0x418): every enemy kind here; of the plants (PiranhaPlant /
    // JumpingPiranhaPlant FUN_0046cd50 [C]) all but 0xbcc = 3020 Muncher, so the Piranha Plant 3003, Fire Piranha 3026,
    // Aggressive 3051 and Jumping 3084 are all eaten, in every style. Items are taken through yoshiTongueReaches (updateItems).
    // Koopas, Buzzy and Spiny stay in the mouth; the rest is swallowed [C]. The caught one rides the tip back (placeTongueCatch).
    if (yv.tongueCatching()) {
        const float tx = yv.tongueTipX(), ty = yv.tongueTipY();
        bool caught = false;
        for (Enemy& e : enemies_) {
            if (e.state() == Enemy::State::Gone || e.state() == Enemy::State::KnockedAway) continue;
            if (e.kind() == Enemy::Kind::Piranha && e.type() == 0xbcc) continue;
            // A plant: only the part out of its pipe / wall / ceiling can be reached (Enemy::piranhaOutBox, along the plant's own
            // axis: vertical for Direction 0 / 2, horizontal for 1 / 3); one fully inside is not touched, so the tongue never
            // takes it through the tiles (ours [I]: they are in the way). Other enemies: their whole box.
            const Enemy::Box ob = e.piranhaOutBox();
            if (ob.empty()) continue;
            if (tx > ob.l - YoshiVehicle::kTongueReach && tx < ob.r + YoshiVehicle::kTongueReach && ty > ob.t - 2.0f && ty < ob.b + 2.0f) {
                const bool hold = e.kind() == Enemy::Kind::GreenKoopa || e.kind() == Enemy::Kind::RedKoopa ||
                                  e.kind() == Enemy::Kind::Buzzy || e.kind() == Enemy::Kind::Spiny;
                // RedKoopa 0xbc1 is held as 0xbba (FUN_005087a0) [C]; it comes back out as a red shell here [I].
                yv.catchWithTongue(e.type(), static_cast<int>(e.kind()), hold);
                tongueEnemies_.push_back(e);
                e.remove();
                score_ += 100;
                caught = true;
                break;
            }
        }
        // Aggressive / Jumping Piranha Plants: the same rule as the plain plant above, on the part of the 16 x 24 body that is
        // out of the pipe (bodyTop() down to the mouth y, or to the feet drawY() while a Jumping one is above the mouth). This box
        // used to sit 24 px above the drawn plant and skipped a plant with rise <= 4, so the tongue went through it on screen.
        for (VariantEnemy& v : b3_.variants) {
            if (caught) break;
            if (v.gone() || !v.isPiranha() || v.rise() <= 0.0f) continue;
            if (std::fabs(v.x - tx) < v.halfWidth() + YoshiVehicle::kTongueReach && ty > v.bodyTop() - 2.0f &&
                ty < std::min(v.drawY(), v.y) + 2.0f) {
                yv.catchWithTongue(v.type, 0, false);
                tongueVariants_.push_back(v);
                v.remove();
                score_ += 100;
                caught = true;
            }
        }
        if (caught) placeTongueCatch();
    }
    if (yv.takeSwallow()) playSE("YoshiSwallow");
}

// Demo 2.1 FUN_004532f0 [C]: while the tongue holds something, it is put at (tongue x +-(length + 4), tongue y + 4) every tick; at
// tick 0x15 it is destroyed and Yoshi has it. That the point set (vtable +0x4b8) is the feet / bottom centre is [I].
void LevelViewer::placeTongueCatch() {
    if (tongueEnemies_.empty() && tongueVariants_.empty()) return;
    const YoshiVehicle* holder = nullptr;
    for (const YoshiVehicle& yv : b3_.yoshis)
        if (yv.tongueHolding()) { holder = &yv; break; }
    if (!holder) { tongueEnemies_.clear(); tongueVariants_.clear(); return; }  // the tongue is in: eaten
    const float x = holder->tongueBaseX() + holder->facing() * (holder->tongueLength() + 4.0f);
    const float feet = holder->tongueBaseY() + 4.0f;
    for (Enemy& e : tongueEnemies_) {
        e.bubbleAt(x, feet);
        e.bubbleAt(x, feet - (e.y() - feet));  // y() adds a plant's sink: keep the drawn feet on the point
    }
    for (VariantEnemy& v : tongueVariants_) { v.x = x; v.setFeet(feet); }
}

// Yoshi's tongue (Demo 2.1 YoshiTongue draw FUN_00453eb0 [C]): Bullet.sprite frame 10 (a 4 x 2 strip) every 4 px from the
// tongue's point out to its length, then frame 11 (the 8 x 6 tip) at the length, all at priority 0x46 = 70 (over Yoshi 61 and
// his rider 67), mirrored when he faces left. The frames' own offsets (7, 1) / (7, 3) put the root 7 px back, inside his open
// "Attack" mouth, so the tongue comes out of the mouth. It used to be a pink box drawn by us, from x +-19 out, under Mario.
void LevelViewer::drawYoshiTongues(int cx, int cy) {
    for (const YoshiVehicle& yv : b3_.yoshis) {
        if (yv.gone() || !yv.tongueOut() || yv.baby()) continue;
        const auto lerpHere = lerpScope(b3_.yoshis, yv);
        const bool left = yv.facing() < 0;
        const float x0 = yv.tongueBaseX(), y0 = yv.tongueBaseY();
        const int len = static_cast<int>(yv.tongueLength());
        const SpriteSheet* sh = nullptr;
        SDL_Texture* tex = nullptr;
        if (sheetWithFrame("Bullet", 11, sh, tex)) {
            for (int i = 0; i < len; i += 4) drawFrame(sh, tex, 10, x0 + (left ? -i : i), y0, cx, cy, left);
            drawFrame(sh, tex, 11, x0 + (left ? -len : len), y0, cx, cy, left);
            continue;
        }
        // No Bullet sheet with the tongue frames in this style: the same pieces as plain red boxes (ours).
        if (playing_) noteFallback("STANDIN", "Yoshi's tongue: no Bullet.sprite frames 10 / 11 in this style, red boxes instead");
        SDL_SetRenderDrawColor(renderer_, 224, 48, 40, 255);
        const float root = left ? x0 + 3.0f : x0 - 7.0f, tip = left ? x0 - len - 1.0f : x0 + len - 7.0f;
        const WorldDst stem = worldDst(std::min(root, tip), y0 - 1.0f, std::fabs(tip - root) + 4.0f, 2.0f, cx, cy);
        const SDL_Rect s{stem.ix, stem.iy, stem.iw, stem.ih};
        SDL_RenderFillRect(renderer_, &s);
        const WorldDst head = worldDst(tip, y0 - 3.0f, 8.0f, 6.0f, cx, cy);
        const SDL_Rect h{head.ix, head.iy, head.iw, head.ih};
        SDL_RenderFillRect(renderer_, &h);
    }
}

// Items the tongue touches are picked up as if Mario touched them (updateItems).
bool LevelViewer::yoshiTongueReaches(float x, float y) const {
    if (b3_.yoshiRider < 0 || b3_.yoshiRider >= static_cast<int>(b3_.yoshis.size())) return false;
    const YoshiVehicle& yv = b3_.yoshis[b3_.yoshiRider];
    return yv.mounted() && yv.tongueOut() && std::fabs(x - yv.tongueTipX()) < 8.0f && std::fabs(y - yv.tongueTipY()) < 10.0f;
}

// hurtPlayer hook: a mounted Yoshi takes the hit instead of Mario.
bool LevelViewer::yoshiAbsorbHit() {
    if (b3_.yoshiRider < 0 || b3_.yoshiRider >= static_cast<int>(b3_.yoshis.size())) return false;
    YoshiVehicle& yv = b3_.yoshis[b3_.yoshiRider];
    if (!yv.mounted()) return false;
    // FUN_005e5d30 -> FUN_00506c70 [C]: Mario takes no damage; Yoshi drops him (Mario stands about 20 px above Yoshi's
    // feet: the rider body was 28 high, so his feet stay put here) and runs off, "YoshiDamaged". The 90 grace ticks are
    // ours, so the same enemy does not hit Mario on the next tick [I].
    yv.hurtRunOff();
    b3_.yoshiRider = -1;
    invincibleTicks_ = 90;
    playSE("YoshiDamaged");
    return true;
}

// Goomba's Shoe (8004) and Clown Car (8003). Mounting by landing on them from above, Run + Down dismounts, and one hit breaks
// them. Every rule here is [guess] (the 2019 riding code is not recovered; docs/object_index.md "B7 wearables").
// Mount: Mario lands on the shoe or car. Shoe: hops every GoombaShoe::kHopInterval ticks on the ground. Car: Left/Right
// steer, Jump rises, no Jump sinks slowly, and Mario sits in it.
void LevelViewer::updateVehicles() {
    const bool runEdge = input_.run && !b3_.vehPrevRun;
    const bool downEdge = input_.down && !b3_.vehPrevDown;
    b3_.vehPrevRun = input_.run;
    b3_.vehPrevDown = input_.down;
    auto& shoes = b3_.shoes;
    auto& cars = b3_.clownCars;
    for (GoombaShoe& gs : shoes) gs.tick();
    for (ClownCar& cc : cars) cc.tick();
    if (b3_.shoeRider >= static_cast<int>(shoes.size())) b3_.shoeRider = -1;
    if (b3_.clownRider >= static_cast<int>(cars.size())) b3_.clownRider = -1;
    if (dyingTicks_ > 0) return;
    const float px = player_.x(), py = player_.y();
    const bool dismountInput = (input_.down && runEdge) || (input_.run && downEdge);

    // Goomba's Shoe
    if (b3_.shoeRider < 0 && b3_.yoshiRider < 0 && b3_.clownRider < 0) {
        for (size_t i = 0; i < shoes.size(); ++i) {
            if (shoes[i].canMount(px, py, player_.vy())) {
                shoes[i].mount();
                b3_.shoeRider = static_cast<int>(i);
                playSE("Stomp");
                break;
            }
        }
    } else if (b3_.shoeRider >= 0) {
        GoombaShoe& gs = shoes[b3_.shoeRider];
        if (!gs.mounted()) {
            b3_.shoeRider = -1;
        } else {
            gs.syncRider(px, py);
            if (dismountInput) {
                gs.dismount();
                player_.push(player_.vx(), -4.5f);  // hop off [guess]
                b3_.shoeRider = -1;
            } else if (gs.powerUp() && downEdge && !input_.run) {
                player_.push(0.0f, GoombaShoe::kPowerLeapVy);  // PowerUp shoe: Down leaps straight up (state 0xe; no SE there) [C numbers]
            } else if (const float fv = gs.flutter(player_.vy(), player_.onGround(), input_.jump); fv != player_.vy()) {
                player_.push(player_.vx(), fv);  // Winged shoe: Jump held slows the fall (state 0x46) [C numbers]
            } else if (gs.hopDue(player_.onGround())) {
                player_.push(player_.vx(), -4.5f);  // the shoe hops with Mario [guess]
                playSE("Kicked");
            }
        }
    }

    // Clown Car
    if (b3_.clownRider < 0 && b3_.yoshiRider < 0 && b3_.shoeRider < 0) {
        for (size_t i = 0; i < cars.size(); ++i) {
            if (cars[i].canMount(px, py, player_.vy())) {
                cars[i].mount();
                b3_.clownRider = static_cast<int>(i);
                playSE("Stomp");
                break;
            }
        }
    } else if (b3_.clownRider >= 0) {
        ClownCar& cc = cars[b3_.clownRider];
        if (!cc.mounted()) {
            b3_.clownRider = -1;
        } else if (dismountInput) {
            cc.dismount();
            player_.push(player_.vx(), -2.0f);  // Mario drops out of the car [guess]
            b3_.clownRider = -1;
        } else {
            const int dx = (input_.right ? 1 : 0) - (input_.left ? 1 : 0);
            const int dy = input_.jump ? -1 : 0;
            cc.tickFlight(dx, dy);
            player_.shift(cc.x() - px, cc.y() - py);  // Mario sits in the car, feet at its feet
            player_.push(0.0f, 0.0f);                  // no fall of his own while he is in it
        }
    }
}

// Helmets (9001 Buzzy, 9002 Spiny): touching one wears it. Only one helmet is worn at a time [guess].
void LevelViewer::updateHelmets() {
    if (dyingTicks_ > 0 || b3_.helmetWorn >= 0) return;
    const float px = player_.x(), py = player_.y();
    for (size_t i = 0; i < b3_.helmets.size(); ++i) {
        ShellHelmet& hm = b3_.helmets[i];
        if (hm.worn() || hm.broken()) continue;
        if (std::fabs(hm.x() - px) < 12.0f && std::fabs(hm.y() - py) < 16.0f) {
            hm.equip();
            b3_.helmetWorn = static_cast<int>(i);
            playSE("PowerUp");
            break;
        }
    }
}

bool LevelViewer::wearingSpinyHelmet() const {
    return b3_.helmetWorn >= 0 && b3_.helmetWorn < static_cast<int>(b3_.helmets.size()) &&
           b3_.helmets[b3_.helmetWorn].spikesOverhead();
}

// hurtPlayer hook (after yoshiAbsorbHit): one hit is taken by the car, else the shoe, else the helmet. Mario keeps his
// power-up and is invincible for a moment [guess]. Returns true when the hit was absorbed.
bool LevelViewer::wearableAbsorbHit() {
    if (b3_.clownRider >= 0 && b3_.clownRider < static_cast<int>(b3_.clownCars.size())) {
        b3_.clownCars[b3_.clownRider].breakOff();
        b3_.clownRider = -1;
        invincibleTicks_ = 90;
        playSE("Kicked");
        return true;
    }
    if (b3_.shoeRider >= 0 && b3_.shoeRider < static_cast<int>(b3_.shoes.size())) {
        b3_.shoes[b3_.shoeRider].breakOff();
        b3_.shoeRider = -1;
        invincibleTicks_ = 90;
        playSE("Kicked");
        return true;
    }
    if (b3_.helmetWorn >= 0 && b3_.helmetWorn < static_cast<int>(b3_.helmets.size())) {
        b3_.helmets[b3_.helmetWorn].breakOff();
        b3_.helmetWorn = -1;
        invincibleTicks_ = 90;
        playSE("PowerDownHelmet");
        return true;
    }
    return false;
}

void LevelViewer::updateBatch3() {
    if (dyingTicks_ > 0) return;
    const float px = player_.x(), py = player_.y(), ph = player_.height();
    const float ml = px - player_.halfWidth(), mr = px + player_.halfWidth(), mt = py - ph, mb = py;
    const float camL = static_cast<float>(camX_), camT = static_cast<float>(camY_);
    const float camR = camL + screenLayout().worldW, camB = camT + screenLayout().worldH;
    const float stageW = static_cast<float>(level_.widthTiles * T);
    const float stageH = static_cast<float>(level_.heightTiles * T);
    const bool isFalling = player_.vy() > 0;

    if (b3_.quakeTimer > 0) --b3_.quakeTimer;

    tickRain();  // Weather Rain (6039) areas: the counters follow Mario in / out of them
    // Weather Wind (6038).
    if (b3_.weather.windActive) {
        player_.spawn(player_.x() + b3_.weather.windVx, player_.y());
    }

    // Enemy & Object Generators (6012, 6035, 6004).
    for (EnemyGenerator& g : b3_.generators) {
        const int id = g.spawnId();
        Enemy::Kind kind;
        // GenerateType items (table DAT_008773e0.. [C]): Mushroom / 1UP / Fire Flower / Star, Mega Mushroom 2018 and Blue Shell
        // 2021 come out as Items, the kind the block items use (itemKindFor).
        Item::Kind itemKind = Item::Kind::Mushroom;
        const bool isItem = (id >= 2002 && id <= 2005) || id == 2018 || id == 2021;
        // 2023: the generator's coin (the original swaps 2001 for 0x7e7 at spawn, vf49 [C]); a loose coin that falls and is
        // picked up by touch (Item::placed) [I: its class was not traced].
        const bool isCoin = id == 2023;
        // Enemies that live in the batch lists, made here the way the level loader makes them (LevelViewerBatch1 / 3).
        const bool isBatch = id == 3007 || id == 3010 || id == 3011 || id == 3012 || id == 3015 || id == 3022 || id == 3023 || id == 3025 ||
                             id == 3008 || id == 3021 || id == 8002 || id == 6020;  // + Bowser, Chain Chomp, Cloud, P-Switch
        if (isItem) itemKind = itemKindFor(id);
        else if (!isCoin && !isBatch && !enemyKind(id, kind)) { g.tick(1 << 20, 99); continue; }
        const int pos = g.params().position;
        if ((pos == 0 || pos == 3) && g.params().range != 1 && (g.x() < camL - 256 || g.x() > camR + 256)) continue;
        int alive = 0;
        if (isItem || isCoin) {
            for (const Item& it : items_)
                if (it.type() == id && it.state() != Item::State::Gone) ++alive;
        } else if (isBatch) {
            switch (id) {
                case 3007: alive = static_cast<int>(b1_.podoboos.size()); break;
                case 3010: alive = static_cast<int>(b1_.bloopers.size()); break;
                case 3011: case 3012: alive = static_cast<int>(b1_.cheepCheeps.size()); break;
                case 3015: alive = static_cast<int>(b1_.hammerBros.size()); break;
                case 3022: alive = static_cast<int>(b3_.bobombs.size()); break;
                case 3023: alive = static_cast<int>(b1_.sledgeBros.size()); break;
                case 3008: alive = static_cast<int>(b2_.bowsers.size()); break;
                case 3021: alive = static_cast<int>(b2_.chomps.size()); break;
                case 8002: alive = static_cast<int>(b1_.clouds.size()); break;
                case 6020: alive = static_cast<int>(pSwitches_.size()); break;
                default: alive = static_cast<int>(b1_.dryBones.size()); break;  // 3025
            }
        } else {
            for (const Enemy& e : enemies_)
                if (e.type() == id && e.state() != Enemy::State::Gone) ++alive;
        }
        const int rollA = static_cast<int>(objRand()), rollB = static_cast<int>(objRand());
        if (!g.tick(static_cast<int>(objRand()), alive)) {
            g.place(camL, camT, camR, camB, stageW, rollA, rollB);
            continue;
        }
        g.place(camL, camT, camR, camB, stageW, rollA, rollB);
        if (isItem) {
            items_.emplace_back(itemKind, static_cast<int>(g.spawnX() / 16.0f), static_cast<int>(g.spawnY() / 16.0f) + 1);  // [guess] emerges at the spot
            items_.back().setType(id);
            playSE("ItemPop");
            continue;
        }
        if (isCoin) {
            items_.push_back(Item::placed(Item::Kind::Coin, static_cast<int>(g.spawnX() / 16.0f), static_cast<int>(g.spawnY() / 16.0f) - 1, id));
            continue;
        }
        if (isBatch) {
            const float sx = g.spawnX(), sy = g.spawnY();
            const unsigned seed = static_cast<unsigned>(objRand());
            switch (id) {
                case 3007: b1_.podoboos.emplace_back(sx, sy, player_.classicPack(), seed); break;
                case 3010: b1_.bloopers.emplace_back(sx, sy); b1_.bloopers.back().setLevelBottom(stageH); break;
                case 3011: case 3012: b1_.cheepCheeps.emplace_back(sx, sy, id); b1_.cheepCheeps.back().setLevelBottom(stageH); break;
                case 3015: b1_.hammerBros.emplace_back(sx, sy, 3015 + seed); b1_.hammerBros.back().setLevelBottom(stageH); break;
                case 3022: b3_.bobombs.emplace_back(sx, sy, false); break;
                case 3023: b1_.sledgeBros.emplace_back(sx, sy, 3023 + seed); b1_.sledgeBros.back().setLevelBottom(stageH); break;
                case 3008:  // Bowser with the loader's defaults (no fire, no hammers, no power-up, RealType 8)
                    b2_.bowsers.emplace_back(sx, sy, false, false, false, 8, player_.classicPack(), seed);
                    b2_.bowsers.back().setLevelBottom(stageH);
                    break;
                case 3021:  // a Chain Chomp on its stake (the loader's default ChainedToStake)
                    b2_.chomps.emplace_back(sx, sy, true, false, 3021 + seed);
                    b2_.chomps.back().setLevelBottom(stageH);
                    break;
                case 8002: b1_.clouds.emplace_back(sx, sy); break;           // Lakitu's Cloud (a vehicle)
                case 6020: pSwitches_.push_back(PSwitchInfo::at(sx, sy)); break;  // a P-Switch
                default: b1_.dryBones.emplace_back(sx, sy); b1_.dryBones.back().setLevelBottom(stageH); break;  // 3025
            }
            continue;
        }
        if (id == 3019) playSE("Cannon");  // spawning enemy 0xbcb (Bullet Bill) plays "Cannon" (vf49 @0x00598e40) [C]
        enemies_.emplace_back(kind, g.spawnX(), g.spawnY());
        enemies_.back().setType(id);
        enemies_.back().setLevelBottom(stageH);
        enemies_.back().activate(px);
    }

    // Loop Flags (6015) and Loop Handlers (6014).
    for (size_t i = 0; i < b3_.flags.size(); ++i) {
        LoopFlag& f = b3_.flags[i];
        if (!f.tick(f.touches(ml, mt, mr, mb))) continue;
        const int h = f.findHandler(b3_.handlers);
        if (h >= 0) b3_.handlers[static_cast<size_t>(h)].addFlag(static_cast<int>(i));
    }
    for (LoopHandler& h : b3_.handlers) {
        if (!h.tick(h.touches(ml, mt, mr, mb))) continue;
        ++b3_.loops;
        const float dx = h.shift();
        player_.spawn(px + dx, py);
        camX_ = prevCamX_ = std::clamp(camX_ + dx, 0.0, std::max(0.0, static_cast<double>(stageW - screenLayout().worldW)));
        camStepX_ = 0;
        break;
    }

    // Goal Boxes (6028) & Magic Orbs (2050). A clear condition not met (ours): the box / orb stays, goalAllowed() buzzes.
    const bool goalBlocked = !clearConditionsMet();
    const float goalMw = player_.halfWidth() * 2.0f;
    for (GoalBox& gb : b3_.goalBoxes) {
        gb.tick(static_cast<uint64_t>(tick_));
        if (goalBlocked) {
            if (!gb.hit() && px + goalMw * 0.5f > gb.x() - 8.0f && px - goalMw * 0.5f < gb.x() + 8.0f && py > gb.y() - 16.0f && py - ph < gb.y())
                goalAllowed();
            continue;
        }
        if (partner()) {
            // Probe copies: the first touch must leave the goal available for the other player.
            auto lead = gb, buddy = gb;
            const bool a = lead.checkHit(px, py, goalMw, ph);
            const bool b = buddy.checkHit(partner_.x(), partner_.y(), partner_.halfWidth() * 2, partner_.height());
            if ((a || b) && !finishContact(a, b)) return;
        }
        if (gb.checkHit(px, py, goalMw, ph)) {
            goalAllowed();  // met: keeps Mario's state for the STAGE CLEAR rows
            playSE("Goal");
            beginGoalEnd("HitGoalBox", true);
        }
    }
    for (MagicOrb& orb : b3_.magicOrbs) {
        if (goalBlocked) {
            if (std::fabs(px - orb.x()) < goalMw * 0.5f + 8.0f && std::fabs((py - ph * 0.5f) - (orb.y() - 8.0f)) < ph * 0.5f + 8.0f) goalAllowed();
            continue;
        }
        if (partner()) {
            // Probe copies: the first touch must leave the goal available for the other player.
            auto lead = orb, buddy = orb;
            const bool a = lead.checkCollect(px, py, goalMw, ph);
            const bool b = buddy.checkCollect(partner_.x(), partner_.y(), partner_.halfWidth() * 2, partner_.height());
            if ((a || b) && !finishContact(a, b)) return;
        }
        if (orb.checkCollect(px, py, goalMw, ph)) {
            goalAllowed();  // met: keeps Mario's state for the STAGE CLEAR rows
            playSE("Goal");
            // BGM\HitGoalOrb.ogg exists in the Demo 2.1 data only [C: Data/*/Resources/BGM]; a style without it plays the Goal Box jingle [guess].
            beginGoalEnd(Audio::get().bgmPath("HitGoalOrb").empty() ? "HitGoalBox" : "HitGoalOrb", true);
        }
    }

    // Conveyor Belts (6030).
    for (const ConveyorBelt& cb : b3_.conveyors) {
        float nx = player_.x();
        if (player_.onGround() && cb.applyMotion(nx, player_.y())) {
            player_.spawn(nx, player_.y());
        }
    }

    // POW Blocks (6026, 6047, 6048). Carried like a shell (card CarryObject 0x1): PowBlock answers the "can be carried" query
    // (vf181 true for params 5 / 9 [C]; that the carry asks one of those is [I]); a throw lands and slams. Hand spot ours.
    if (heldPow_ >= static_cast<int>(b3_.powBlocks.size()) || (heldPow_ >= 0 && !b3_.powBlocks[static_cast<size_t>(heldPow_)].isCarried()))
        heldPow_ = -1;
    if (heldPow_ >= 0) {
        PowBlock& hp = b3_.powBlocks[static_cast<size_t>(heldPow_)];
        const float handX = player_.x() + player_.facing() * (player_.halfWidth() + 8.0f);
        if (!canCarry()) {
            const float f = static_cast<float>(player_.facing());
            // Only the kick (0x37) sets the POW's throw flag; 0x6b clears it (PowBlock::vfunction53 [C]), so a put-down or
            // a throw up lands without slamming (PowBlock.h).
            if (input_.down) { hp.setPosition(handX, player_.y()); hp.throwBlock(0.0f, 0.0f, false); }  // 0x6a place
            else if (input_.up) hp.throwBlock(f * 1.0f, -8.0f, false);                                     // 0x6b kick up
            else { hp.throwBlock(f * 3.3f, -2.0f); kickPoseTicks_ = 8; }                           // 0x37 kick
            playSE("Kicked");
            heldPow_ = -1;
            carryCooldown_ = 16;
        } else {
            hp.setPosition(handX, player_.y());
        }
    }
    const PowBlock::SolidFn powSolid = [this](int tx, int ty) {
        const TileCollision c = collisionAt(tx, ty);
        return c == TileCollision::Solid || c == TileCollision::SemiSolid;
    };
    for (PowBlock& pow : b3_.powBlocks) {
        if (!holding() && carryCooldown_ == 0 && !pow.isCarried() && !pow.isAirborne() && !pow.isSpent() && canCarry() &&
            std::fabs(pow.x() - px) < player_.halfWidth() + 8.0f && pow.y() > py - ph - 2.0f && pow.y() - 16.0f < py) {
            pow.setCarried(true);
            heldPow_ = static_cast<int>(&pow - b3_.powBlocks.data());
            continue;
        }
        if (pow.tick(stageGravity_, stageH, powSolid)) {
            playSE("Cannon");
            b3_.quakeTimer = 24;
            for (Enemy& e : enemies_) {
                if (e.active() && e.state() != Enemy::State::Gone) {
                    e.knockAway(true);
                }
            }
        }
    }

    // Light Blocks (6041).
    for (LightBlock& lb : b3_.lightBlocks) {
        lb.tick(stageGravity_, stageH);
        lb.tickLight(static_cast<int64_t>(playClock_));  // 2.1's stage frame counter (+0x36c), from 0 each run
    }

    // Cannons (6024) and Cannon Balls (3037).
    for (Cannon& c : b3_.cannons) {
        if (c.tick()) {
            playSE("Cannon");
            if (const int shot = c.pendingShot()) {  // FireType 2 / 3 / 4: an item or a Bob-omb instead of a ball (Cannon.h)
                c.clearPending();
                const float dirX = (c.direction() == 0 || c.direction() == 1 || c.direction() == 7) ? 1.0f : (c.direction() == 2 || c.direction() == 6) ? 0.0f : -1.0f;
                b3_.bobombs.emplace_back(c.x() + dirX * 12.0f, c.y(), shot == 3047, dirX <= 0);  // 3047 is ignited [C]
            }
        }
        for (CannonBall& ball : const_cast<std::vector<CannonBall>&>(c.balls())) {
            bool stomp = false;
            if (ball.checkMario(px, py, player_.halfWidth() * 2.0f, ph, isFalling, stomp)) {
                if (stomp) {
                    player_.bounce(input_.jump);
                    playSE("Stomp");
                } else {
                    hurtPlayer();
                }
            }
        }
    }

    // Burners (6033) & Banzai Bills (3069 / 6054).
    for (BurnerHazard& br : b3_.burners) {
        br.tick();
        if (br.hurtsMario(px, py, player_.halfWidth() * 2.0f, ph)) {
            hurtPlayer();
        }
    }
    // Banzai Bill Blasters (6054) fire while on screen; Banzai Bills (3069 and fired ones) hurt on a side touch and are
    // knocked out by a falling stomp (bounce). Rules and evidence in game/objects/GizmosBatch4.h (B13).
    for (BanzaiBillBlaster& bl : b3_.banzaiBlasters) {
        const bool onScreen = bl.x() > camL - 64.0f && bl.x() < camR + 64.0f;
        if (bl.tick(onScreen)) {
            b3_.banzaiBills.push_back(bl.fire(px));
            playSE("Cannon");
        }
    }
    for (BanzaiBill& bb : b3_.banzaiBills) {
        bool stomp = false, hurt = false;
        if (bb.checkMario(px, py, player_.halfWidth() * 2.0f, ph, isFalling, stomp, hurt)) {
            if (stomp) {
                player_.bounce(input_.jump);
                playSE("Stomp");
            } else if (hurt) {
                hurtPlayer();
            }
        }
        bb.tick(stageGravity_);
        // Crates: Banzai Bill vf68 (@0049c670) sends attack kind 0xf to the events list objects its box meets [C]: class 0x11, 6
        // damage, every kind of crate. Box: BanzaiBill::kHalfWidth x kHeight [guess sizes].
        attackCrates(bb.x() - BanzaiBill::kHalfWidth, bb.y() - BanzaiBill::kHeight, bb.x() + BanzaiBill::kHalfWidth, bb.y(), 0xf);
    }
    b3_.banzaiBills.erase(std::remove_if(b3_.banzaiBills.begin(), b3_.banzaiBills.end(),
                                         [&](const BanzaiBill& bb) { return bb.gone(stageW, stageH); }),
                          b3_.banzaiBills.end());

    // Bosses (3032 Bowser Jr., 3042 Boom Boom, 3082 Dry Bowser): stomp or fireball to hurt them, a touch hurts Mario.
    // Rules and evidence labels in game/objects/Bosses.h and Bowser.h. Their deaths do not end the level (the Bowser rule).
    {
        const float bossW = player_.halfWidth() * 2.0f;
        auto fireballHit = [&](float ex, float ey, float halfW, float h) -> bool {
            for (Fireball& f : fireballs_)
                if (f.alive() && std::fabs(ex - f.x()) < halfW + 4 && f.y() > ey - h - 4 && f.y() < ey + 4) { f.pop(); return true; }
            return false;
        };
        const BowserJr::CollisionFn bossGround = [this](int tx, int ty) {
            for (const auto& es : b3_.enemyStops)
                if (es.contains(tx, ty)) return TileCollision::Solid;
            return collisionAt(tx, ty);  // solid, semi-solid, slopes; lifts carry him in updatePlatforms
        };
        for (BowserJr& bj : b3_.bowserJrs) {
            const float prevX = bj.x();
            bj.tick(px, stageGravity_, stageH);
            bj.collide(bossGround, stageGravity_, prevX);  // falls and lands (2019 BowserJunior [C]); he floated before
            if (bj.defeated()) continue;
            // His throws go in the shared enemy projectile lists (moved, drawn and hurting Mario in LevelViewerBatch1.cpp).
            // 0xfa1 is the FireBall class, the same bouncing fireball a Fire Bro throws [C]; the decomp aims it at Mario's
            // height (one of 4 rows at random), here only toward his side [I]. "ThrowFireball" [C].
            const int toMario = px < bj.x() ? -1 : 1;
            if (bj.takeFireball()) {
                b1_.fireBalls.emplace_back(bj.x() + toMario * 8.0f, bj.y() - BowserJr::kHeight * 0.6f, toMario);
                playSE("ThrowFireball");
            }
            if (bj.takeHammer()) b1_.hammers.emplace_back(bj.x(), bj.y() - BowserJr::kHeight, toMario);  // 0xfa3 ThrowingHammer [C]
            if (fireballHit(bj.x(), bj.y(), BowserJr::kHalfWidth, BowserJr::kHeight)) {
                if (bj.hurt(BowserJr::kFireDamage)) { score_ += 5000; playSE("Kicked"); } else playSE("HitBlock");
                continue;
            }
            bool stomp = false;
            if (bossTouch(bj.x(), bj.y(), BowserJr::kHalfWidth, BowserJr::kHeight, px, py, bossW, ph, isFalling, stomp)) {
                if (stomp) {
                    const bool counted = bj.stomp();
                    player_.bounce(input_.jump);
                    if (counted) playSE(bj.defeated() ? "Kicked" : "Stomp");
                    if (counted && bj.defeated()) score_ += 5000;
                } else {
                    hurtPlayer();
                }
            }
        }
        for (BoomBoom& bm : b3_.boomBooms) {
            bm.tick(px, stageGravity_, stageH);
            if (bm.defeated()) continue;
            bool stomp = false;
            if (bossTouch(bm.x(), bm.y(), BoomBoom::kHalfWidth, BoomBoom::kHeight, px, py, bossW, ph, isFalling, stomp)) {
                if (stomp && !bm.spiked()) {
                    const bool counted = bm.stomp();
                    player_.bounce(input_.jump);
                    if (counted) {
                        score_ += bm.defeated() ? 2000 : 100;  // decomp points (confirmed)
                        playSE(bm.defeated() ? "Kicked" : "Pressed");
                    }
                } else {
                    hurtPlayer();  // side touch, or the spiked shell
                }
            }
        }
        const auto bossCollide = [this](int tx, int ty) { return collisionAt(tx, ty); };
        for (Bowser& db : b3_.dryBowsers) {
            const Bowser::Output out = db.tick(bossCollide, stageGravity_, px);
            if (out.fire) {
                b3_.dryFlames.emplace_back(db.fireX(), db.fireY(), db.facing(), db.nextFireTarget());
                playSE("BowserFire");
            }
            if (out.hammer) b1_.hammers.emplace_back(db.handX(), db.handY(), db.facing());
            if (db.dying() || db.gone()) continue;
            if (fireballHit(db.x(), db.y(), db.halfWidth(), db.height())) {
                if (db.flash() == 0 && db.hurt()) { score_ += 5000; playSE("Kicked"); } else playSE("HitBlock");
                continue;
            }
            bool stomp = false;
            if (bossTouch(db.x(), db.y(), db.halfWidth(), db.height(), px, py, bossW, ph, isFalling, stomp)) {
                if (stomp) {
                    player_.bounce(input_.jump);
                    if (db.flash() == 0) {
                        playSE("Stomp");
                        if (db.hurt(Bowser::kFireballDamage)) score_ += 5000;  // [guess] stomp damage
                    }
                } else {
                    hurtPlayer();
                }
            }
        }
        for (BowserFire& f : b3_.dryFlames) {
            f.tick();
            if (!f.alive()) continue;
            if (f.x() < camL - 96 || f.x() > camR + 96) { f.pop(); continue; }
            if (ml < f.x() + BowserFire::kHalfWidth && mr > f.x() - BowserFire::kHalfWidth && mt < f.y() && mb > f.y() - BowserFire::kHeight) {
                f.pop();
                hurtPlayer();
            }
        }
        b3_.dryFlames.erase(std::remove_if(b3_.dryFlames.begin(), b3_.dryFlames.end(), [](const BowserFire& f) { return !f.alive(); }),
                            b3_.dryFlames.end());
        b3_.dryBowsers.erase(std::remove_if(b3_.dryBowsers.begin(), b3_.dryBowsers.end(), [](const Bowser& w) { return w.gone(); }),
                             b3_.dryBowsers.end());
        b3_.bowserJrs.erase(std::remove_if(b3_.bowserJrs.begin(), b3_.bowserJrs.end(), [](const BowserJr& w) { return w.gone(); }),
                            b3_.bowserJrs.end());
        b3_.boomBooms.erase(std::remove_if(b3_.boomBooms.begin(), b3_.boomBooms.end(), [](const BoomBoom& w) { return w.gone(); }),
                            b3_.boomBooms.end());
    }

    // Ghost House & Extended Enemies.
    for (BooEnemy& boo : b3_.boos) boo.tick(px, py, player_.facing() >= 0);
    for (EerieEnemy& ee : b3_.eeries) ee.tick();
    for (FishBone& fb : b3_.fishBones) fb.tick(px, py);
    for (ChargingChuck& cc : b3_.chucks) {
        if (cc.tick(px)) b3_.rugbyBalls.emplace_back(cc.x(), cc.y() - 12.0f, px < cc.x() ? -2.5f : 2.5f);  // thrown [guess]
    }
    for (RugbyBallEnemy& rb : b3_.rugbyBalls) rb.tick();
    for (BoulderEnemy& bl : b3_.boulders) bl.tick();
    for (PokeyEnemy& pk : b3_.pokeys) pk.tick();
    b3_.rugbyBalls.erase(std::remove_if(b3_.rugbyBalls.begin(), b3_.rugbyBalls.end(),
                                        [](const RugbyBallEnemy& rb) { return rb.gone(); }), b3_.rugbyBalls.end());
    b3_.boulders.erase(std::remove_if(b3_.boulders.begin(), b3_.boulders.end(),
                                      [](const BoulderEnemy& bl) { return bl.gone(); }), b3_.boulders.end());

    // B9 chuck group: Chargin' Chuck (3031) takes three stomps (bounce + Kicked) and hurts on a side touch. Rugby Balls (3076)
    // and Boulders (3075) hurt on any touch and are never stomped. Pokey (3080) hurts on a side touch; a stomp removes its top segment.
    for (ChargingChuck& cc : b3_.chucks) {
        bool stomp = false, hurt = false;
        if (cc.checkMario(px, py, player_.halfWidth() * 2.0f, ph, isFalling, stomp, hurt)) {
            if (stomp) {
                player_.bounce(input_.jump);
                playSE("Kicked");
            } else if (hurt) {
                hurtPlayer();
            }
        }
    }
    for (RugbyBallEnemy& rb : b3_.rugbyBalls) {
        bool stomp = false, hurt = false;
        if (rb.checkMario(px, py, player_.halfWidth() * 2.0f, ph, isFalling, stomp, hurt) && hurt) hurtPlayer();
    }
    for (BoulderEnemy& bl : b3_.boulders) {
        bool stomp = false, hurt = false;
        if (bl.checkMario(px, py, player_.halfWidth() * 2.0f, ph, isFalling, stomp, hurt) && hurt) hurtPlayer();
    }
    for (PokeyEnemy& pk : b3_.pokeys) {
        bool stomp = false, hurt = false;
        if (pk.checkMario(px, py, player_.halfWidth() * 2.0f, ph, isFalling, stomp, hurt)) {
            if (stomp) {
                player_.bounce(input_.jump);
                playSE("Kicked");
            } else if (hurt) {
                hurtPlayer();
            }
        }
    }

    // Stage gizmos: Animated Pixel Art (6044, real), Pixel Art Wall (6063), Magnet (6059), Crate (6065), Camera Boundary
    // (6053): the last four are Revival-only guesses, see GizmosBatch4.h.
    {
        auto& gz = b3_.gizmos;
        const float pcx = px, pcy = py - ph * 0.5f;
        for (StageGizmo& g : gz) {
            g.tick();
            // Wall piece size = its FIRST picture times Scale, 16 x 16 without one (Demo 2.1 vf332 @00500f70 [C]); the block is
            // Width x Height pieces (StageGizmo::width / height).
            if (g.type == 6063 && g.wPx <= 0) {
                g.wPx = g.hPx = 16.0f;
                if (!g.ids.empty())
                    for (const PixelArtImage& im : b2_.images)
                        if (im.id == g.ids.front()) {
                            g.wPx = static_cast<float>(im.width * g.scale);
                            g.hPx = static_cast<float>(im.height * g.scale);
                            break;
                        }
            }
            if (g.type == 6063 && g.active && playing_) {
                // Behavior (fade / smoke / blink / appear), Demo 2.1 @004f6720 [C]: Mario's distance to the wall's box.
                const float pw = player_.halfWidth() * 2.0f;
                const float l = g.left(), t = g.top(), r = g.right(), b = g.bottom();
                const bool overlap = px + pw * 0.5f > l && px - pw * 0.5f < r && py > t && py - ph < b;
                float d = 0.0f;
                if (!overlap) {
                    const float dx = (l + r) * 0.5f - pcx, dy = (t + b) * 0.5f - pcy;
                    d = std::max(0.0f, std::sqrt(dx * dx + dy * dy) - (g.width() + g.height()) * 0.25f - (pw + ph) * 0.25f);
                }
                if (g.behavior == 1 && !g.trollChecked) {  // once: is some tile under the wall empty? (@004f6bd0)
                    g.trollChecked = true;
                    for (int ty = static_cast<int>(std::floor(t / T)); ty * T < b && !g.trollable; ++ty)
                        for (int tx = static_cast<int>(std::floor(l / T)); tx * T < r && !g.trollable; ++tx)
                            if (collisionAt(tx, ty) == TileCollision::None) g.trollable = true;
                }
                g.tickWallBehavior(d, g.trollable);
                if (g.vanish) {
                    g.active = false;
                    dustPuff((l + r) * 0.5f, (t + b) * 0.5f, 4);  // smoke stand-in for effect 0x13bf / 0x1391 [I for the art]
                }
            }
        }
        // Pixel Art Walls (6063) are pictures, not solids (Demo 2.1: no collision key, visibility-only Behaviors; GizmosBatch4.h).
        const StageGizmo::SolidFn crateSolid = [&](int tx, int ty) {
            const TileCollision c = collisionAt(tx, ty);
            return c == TileCollision::Solid || c == TileCollision::SemiSolid;
        };
        // Magnets pull Mario and crates sideways (weak, constant).
        for (const StageGizmo& m : gz) {
            if (!m.active || m.type != 6059) continue;
            const float pull = m.magnetPull(pcx, pcy);
            if (pull != 0 && !(collisionAt(static_cast<int>(std::floor((pcx + (pull > 0 ? 1 : -1) * player_.halfWidth()) / T)), static_cast<int>(std::floor(pcy / T))) == TileCollision::Solid))
                player_.shift(pull, 0);
            for (StageGizmo& c : gz)
                if (c.active && c.type == 6065) c.pushX(c.crateRoomX(m.magnetPull(c.x + c.width() * 0.5f, c.y + c.height() * 0.5f), gz), crateSolid);
        }
        // Crates fall and get pushed; walls and crates are solid for Mario. Crates are solid to each other too, every side
        // (StageGizmo::settleOnCrates / crateRoomX) [C: Demo 2.1 Crate FUN_00503db0].
        for (StageGizmo& c : gz) {
            if (!c.active || c.type != 6065) continue;
            c.tickCrate(stageGravity_, stageH, crateSolid, objectInWater(c.x + c.width() * 0.5f, c.y + c.height() * 0.5f), floatRand());
            c.settleOnCrates(gz);
        }
        moveCrateContents();  // what a crate holds rides with it (no tick of its own)
        tickCrateWaits();
        tickCratePieces();
        // Giant Mario (form +0xb0 == 0xe) hits what he touches with attack kind 0x10 (Demo FUN_005cfa00 / FUN_005e58b0) [C]: a
        // crate takes class 0x11, 6 damage, Metal too. His box grown 1 px: the crate is solid to him, so he only ever meets its
        // edge (the original's int boxes count a shared edge) [I].
        if (form_ == powerup::Form::Giant)
            attackCrates(player_.x() - player_.halfWidth() - 1.0f, player_.y() - player_.height() - 1.0f,
                         player_.x() + player_.halfWidth() + 1.0f, player_.y() + 1.0f, 0x10);
        crateRideNow_ = nullptr;
        for (StageGizmo& g : gz) {
            if (!g.active || g.type != 6065) continue;  // only Crates are solid for Mario (6063 is a picture layer)
            const float cx0 = player_.x(), cy0 = player_.y();
            const SolidHit h = resolveAgainstRect(cx0 - player_.halfWidth(), cy0 - ph, cx0 + player_.halfWidth(), cy0, player_.vy(), g.left(), g.top(), g.right(), g.bottom());
            // Riding a crate that moves (sinks, bobs in water, gets pushed): while Mario stood on it last tick and his feet are still
            // within 6 px above its top with no jump, he stays ON it. Without this the grounded flag flickered between ground and air
            // each time the top slipped away from him, and idle / walk / run flickered with it. Ours.
            const bool rode = crateRide_ == &g && player_.vy() >= 0.0f && cx0 + player_.halfWidth() > g.left() && cx0 - player_.halfWidth() < g.right();
            if (!h.hit) {
                if (rode && cy0 <= g.top() + 0.01f && g.top() - cy0 <= 6.0f) { player_.standOn(g.top()); crateRideNow_ = &g; }
                continue;
            }
            if (h.landOn) { player_.standOn(h.landY); crateRideNow_ = &g; continue; }
            if (h.headHit) { player_.bumpHead(h.headY); continue; }
            float dx = h.dx;
            float moved = 0;
            if (g.type == 6065) {  // pushed at most 1 px a tick [guess]; what it cannot move blocks Mario
                const float want = g.crateRoomX(std::clamp(-dx, -1.0f, 1.0f), gz);  // never into the next crate
                moved = g.pushX(want, crateSolid);
                dx += moved;
            }
            player_.shift(dx, 0);
            // Blocked from the side: his speed becomes what really moved (the crate's push, or 0), so the run
            // animation and the P-meter follow the real movement instead of spinning at full speed (Beta 5.1). [guess]
            if (dx != 0 && (player_.vx() > 0) == (dx < 0)) player_.slide(moved);
        }
        crateRide_ = crateRideNow_;
        // Camera Boundary: clamp the camera while Mario is inside (applied again after the camera follows, see followCamera).
    }

    // Vehicles (8001, 8005, 8006, 8007, 8004, 8003) and Helmets (9001, 9002).
    updateYoshi();
    updateVehicles();
    updateHelmets();

    // Wigglers (3039).
    auto solidCheck = [this](int tx, int ty) {
        for (const auto& es : b3_.enemyStops)
            if (es.contains(tx, ty)) return true;
        return collisionAt(tx, ty) == TileCollision::Solid;
    };
    for (Wiggler& w : b3_.wigglers) {
        w.tick(solidCheck, stageGravity_, stageH);
        bool stomp = false, hurt = false;
        if (w.checkMario(px, py, player_.halfWidth() * 2.0f, ph, isFalling, stomp, hurt)) {
            if (stomp) {
                player_.bounce(input_.jump);
                playSE("Kicked");
            } else if (hurt) {
                hurtPlayer();
            }
        }
    }

    // Bob-ombs (3022).
    // Carrying a lit Bob-omb (card CarryObject 0x1): Bobomb handles the carry messages 0x37 / 0x6a / 0x6b (Bobomb.c:285, 431 [C])
    // and a lit one may be carried (Bobomb.h [C]); same pick-up / release rules as a shell (LevelViewerAbilities.cpp).
    if (heldBobomb_ >= static_cast<int>(b3_.bobombs.size()) || (heldBobomb_ >= 0 && !b3_.bobombs[static_cast<size_t>(heldBobomb_)].isCarried()))
        heldBobomb_ = -1;
    if (heldBobomb_ >= 0) {
        Bobomb& hb = b3_.bobombs[static_cast<size_t>(heldBobomb_)];
        const float handX = player_.x() + player_.facing() * (player_.halfWidth() + 7.0f);
        if (hb.isExploding() || hb.isDead()) {
            hb.throwBomb(0, 0);
            heldBobomb_ = -1;
        } else if (!canCarry()) {
            const float f = static_cast<float>(player_.facing());
            if (input_.down) { hb.setPosition(handX, player_.y()); hb.throwBomb(0.0f, 0.0f); }  // 0x6a place
            else if (input_.up) hb.throwBomb(f * 1.0f, -8.0f);                                    // 0x6b kick up
            else { hb.throwBomb(f * 3.3f, -2.0f); kickPoseTicks_ = 8; }                          // 0x37 kick
            playSE("Kicked");
            heldBobomb_ = -1;
            carryCooldown_ = 16;
        } else {
            hb.setPosition(handX, player_.y());
        }
    }
    for (Bobomb& b : b3_.bobombs) {
        if (b.tick(solidCheck, stageGravity_, stageH)) {
            playSE("Cannon");
            // The blast, Demo FUN_0047dd70 [C]: its box (vf328) grown 16 px (DAT_00c32834) each side; a crate (or POW) in it gets
            // attack kind 0xc -> class 0xd: Metal 0, Ice 6, others 3. The Bob-omb's box is 16 x 16 above its feet [I].
            attackCrates(b.x() - 8.0f - 16.0f, b.y() - 16.0f - 16.0f, b.x() + 8.0f + 16.0f, b.y() + 16.0f, 0xc);
        }
        if (heldBobomb_ < 0 && heldEnemy_ < 0 && carryCooldown_ == 0 && b.isIgnited() && !b.isCarried() && canCarry() &&
            std::fabs(b.x() - px) < player_.halfWidth() + 8.0f && b.y() > py - ph - 2.0f && b.y() - 16.0f < py) {
            b.setCarried(true);
            heldBobomb_ = static_cast<int>(&b - b3_.bobombs.data());
            continue;
        }
        bool stomp = false, hurt = false;
        if (b.checkMario(px, py, player_.halfWidth() * 2.0f, ph, isFalling, stomp, hurt)) {
            if (stomp) {
                player_.bounce(input_.jump);
                playSE("Stomp");
            } else if (hurt) {
                hurtPlayer();
            }
        }
    }

    // Monty Mole (3035), Rocky Wrench (3036), Magikoopa (3041), Rex (3083): a stomp kills (Rex needs two), side touches and
    // their shots hurt. Same stomp rule as the Wiggler.
    const float mw = player_.halfWidth() * 2.0f;
    for (MontyMole& mm : b3_.montyMoles) {
        mm.tick(solidCheck, stageH, px);
        bool stomp = false, hurt = false;
        if (mm.checkMario(px, py, mw, ph, isFalling, stomp, hurt)) {
            if (stomp) {
                player_.bounce(input_.jump);
                playSE("Kicked");
            } else if (hurt) {
                hurtPlayer();
            }
        }
    }
    for (RockyWrench& rw : b3_.rockyWrenches) {
        rw.tick(px);  // no throw sound: the lookup finds none in the Rocky Wrench code
        bool stomp = false, hurt = false;
        if (rw.checkMario(px, py, mw, ph, isFalling, stomp, hurt)) {
            if (stomp) {
                player_.bounce(input_.jump);
                playSE("Kicked");
            } else if (hurt) {
                hurtPlayer();
            }
        }
        if (rw.hurtsMario(px, py, mw, ph)) hurtPlayer();
    }
    for (Magikoopa& mk : b3_.magikoopas) {
        mk.tick(px, py);
        bool stomp = false, hurt = false;
        if (mk.checkMario(px, py, mw, ph, isFalling, stomp, hurt)) {
            if (stomp) {
                player_.bounce(input_.jump);
                playSE("Kicked");
            } else if (hurt) {
                hurtPlayer();
            }
        }
        if (mk.hurtsMario(px, py, mw, ph)) hurtPlayer();
    }
    for (RexEnemy& rx : b3_.rexes) {
        rx.tick(solidCheck, stageH);
        bool stomp = false, hurt = false;
        if (rx.checkMario(px, py, mw, ph, isFalling, stomp, hurt)) {
            if (stomp) {
                player_.bounce(input_.jump);
                playSE("Kicked");
            } else if (hurt) {
                hurtPlayer();
            }
        }
    }

    // Classic variants (B6): Goombrat (3060) and Goombud (3074) are stomped (bounce + Kicked) and hurt on side touch; the
    // Aggressive (3051) and Jumping (3084) Piranha Plants are never stomped and hurt while out of the pipe. Custom Enemy
    // (3068 is CustomEnemy now, updateCustomEnemies below.)
    for (VariantEnemy& v : b3_.variants) {
        v.tick(solidCheck, stageH, px);
        bool stomp = false, hurt = false;
        if (v.checkMario(px, py, mw, ph, isFalling, stomp, hurt)) {
            if (stomp) {
                player_.bounce(input_.jump);
                // Goombrat goes flat like a Goomba ("Stomped" frame [C], "Pressed" + 100 like the Goomba stomp [I]); Goombud keeps
                // its base class's Kicked [I].
                if (v.type == 3060) { awardKill(100); playSE("Pressed"); }
                else playSE("Kicked");
            } else if (hurt) {
                hurtPlayer();
            }
        }
    }

    updateCustomEnemies();  // 3068 (LevelViewerCustomEnemy.cpp)

    // Ghosts: Boo (3033) and Eerie (3085) hurt on touch and cannot be stomped [C for Boo, guess for Eerie]. Stretch (3044) below.
    // Fish Bone (3034) dies to a stomp, else hurts [inferred].
    const float gw = player_.halfWidth() * 2.0f;
    for (const BooEnemy& boo : b3_.boos) {
        if (boo.checkMario(px, py, gw, ph)) hurtPlayer();
    }
    // Stretch (3044, E3, Stretch.c): hides, pops up, walks, sinks; over a hole it becomes a Boo (factory 0xbd9) [C].
    // Its stomp is the base rule: 100 points, Pressed, bounce [C]. Touch hurts only while it walks [C gating].
    for (StretchEnemy& st : b3_.stretches) {
        st.tick(solidCheck, stageH);
        if (st.spawnedBoo()) b3_.boos.emplace_back(st.x(), st.y());
        bool stomp = false, hurt = false;
        if (st.checkMario(px, py, gw, ph, isFalling, stomp, hurt)) {
            if (stomp) {
                player_.bounce(input_.jump);
                score_ += 100;
                playSE("Pressed");
            } else if (hurt) {
                hurtPlayer();
            }
        }
    }
    b3_.stretches.erase(std::remove_if(b3_.stretches.begin(), b3_.stretches.end(),
                                       [](const StretchEnemy& st) { return st.gone(); }),
                        b3_.stretches.end());
    for (const EerieEnemy& ee : b3_.eeries) {
        if (ee.checkMario(px, py, gw, ph)) hurtPlayer();
    }
    for (FishBone& fb : b3_.fishBones) {
        bool stomp = false, hurt = false;
        if (fb.checkMario(px, py, gw, ph, isFalling, stomp, hurt)) {
            if (stomp) {
                player_.bounce(input_.jump);
                playSE("Kicked");
            } else if (hurt) {
                hurtPlayer();
            }
        }
    }

    // Skewers (3045).
    for (Skewer& sk : b3_.skewers) {
        if (sk.tick()) {
            playSE("Thwomp");
        }
        // Crates: the Skewer (FUN_00498050 from vf146) asks the stage for every object in its spike's box (FUN_0058e170) and
        // sends attack kind 0xd [C]: class 0xf, 3 damage, not Metal. Box: the shaft from its base to the tip, 16 px wide [I].
        {
            const float ext = std::max(16.0f, sk.extension());
            const int d = sk.direction();
            const float dx = d == 0 ? 1.0f : d == 2 ? -1.0f : 0.0f, dy = d == 1 ? 1.0f : d == 3 ? -1.0f : 0.0f;
            const float tx = sk.x() + dx * (ext + 8.0f), ty = sk.y() + dy * (ext + 8.0f);
            attackCrates(std::min(sk.x(), tx) - (dx == 0.0f ? 8.0f : 0.0f), std::min(sk.y(), ty) - (dy == 0.0f ? 8.0f : 0.0f),
                         std::max(sk.x(), tx) + (dx == 0.0f ? 8.0f : 0.0f), std::max(sk.y(), ty) + (dy == 0.0f ? 8.0f : 0.0f), 0xd);
        }
        if (sk.checkMario(px, py, player_.halfWidth() * 2.0f, ph)) {
            hurtPlayer();
        }
    }

    // NPCs (6032, 6052).
    // Talking: the box, its typewriter, pages and closing are the shared dialogue (tickDialogue); play waits meanwhile.
    // Only the nearest NPC that would talk starts (startNearestTalk). A talk with a person (not a Sign Board; Message Blocks
    // are not NPCs) turns Mario to face them (Beta 6, ours).
    if (const int who = startNearestTalk(b3_.npcs, px, py, talkHeld_, pressToTalk_); who >= 0) {
        const NonPlayerCharacter& npc = b3_.npcs[static_cast<size_t>(who)];
        if (npc.npcType() != NonPlayerCharacter::kNpcSignBoard && npc.x() != px) player_.setFacing(npc.x() > px ? 1 : -1);
    }
    for (MessageBlock& mb : b3_.messageBlocks) {  // the popup opens after the block's hop, with the "MessageBlock" sound [C]
        const bool was = mb.activePopup();
        mb.tick();
        if (!was && mb.activePopup() && !mb.message().empty()) playSE("MessageBlock");
    }
    if (input_.jump && !prevJumpHeld_) {
        for (MessageBlock& mb : b3_.messageBlocks) {
            if (mb.activePopup()) mb.closePopup();
        }
    }
}

// Rocky Wrench (3036) in play: priority 14, behind the main tile layer (15) in every state of its hole cycle [C] (2019 vfunction224
// @ 0x0057fc90). The ground covers it while it is sunk and while it rises; only the part above the surface shows.
void LevelViewer::drawBatch3Back(int cx, int cy) {
    if (!playing_) return;  // the editor draws the placed object in drawBatch3
    for (const RockyWrench& rw : b3_.rockyWrenches) { const auto lerpHere = lerpScope(b3_.rockyWrenches, rw);
        if (rw.gone()) continue;
        const SpriteSheet* sheet = nullptr;
        SDL_Texture* tex = nullptr;
        const int legacy = rw.frame();
        if (sheetWithFrame("Enemy", legacy, sheet, tex)) drawFrame(sheet, tex, legacy, rw.x(), rw.y(), cx, cy, player_.x() > rw.x());
        else noteFallback("MISSING_ART", "Enemy 3036 (no Enemy frame " + std::to_string(legacy) + ")");
    }
}

// Aggressive (3051) / Jumping (3084) Piranha Plants come up out of their pipe like the plain plant: Demo 2.1 draws the plants at
// 32, behind the tile layer 33 (FUN_0046d530 [C]); render calls this right after drawEnemies(Back), so liquids, back structures
// and the rest under 32 stay behind them and the part still in the pipe is hidden. In play only (the editor shows them in
// drawBatch3); one riding Yoshi's tongue is drawn by drawBatch3 too (in front: it is out of the pipe).
void LevelViewer::drawVariantPiranhas(int cx, int cy) {
    if (!playing_) return;
    for (const VariantEnemy& v : b3_.variants) {
        if (v.gone() || !v.isPiranha()) continue;
        drawEnemyTypeFrame(v.type, "Idle", 45 + static_cast<int>((tick_ / 8) & 1), v.x, v.drawY(), false, cx, cy);
    }
}

void LevelViewer::drawEnemyTypeFrame(int type, const char* anim, int legacy, float x, float y, bool flip, int cx, int cy,
                                     double angle, float scale) {
    if (const ESheet* es = enemySheet(type))
        if (const SpriteAnimation* a = es->sheet.animation(anim); a && !a->frames.empty()) {
            const uint64_t delay = a->delay > 0 ? static_cast<uint64_t>(a->delay) : 6, n = a->frames.size();
            drawFrame(&es->sheet, es->tex, a->frames[static_cast<size_t>((tick_ % (n * delay)) / delay)], x, y, cx, cy, flip, angle, scale);
            return;
        }
    const SpriteSheet* sheet = nullptr;
    SDL_Texture* tex = nullptr;
    if (sheetWithFrame("Enemy", legacy, sheet, tex)) drawFrame(sheet, tex, legacy, x, y, cx, cy, flip, angle, scale);
    else if (playing_) noteFallback("MISSING_ART", "Enemy " + std::to_string(type) + " (no '" + anim + "' animation, no Enemy frame " + std::to_string(legacy) + ")");
}

void LevelViewer::drawBatch3(int cx, int cy) {
    auto enemyFrame = [&](int type, const char* anim, int legacy, float x, float y, bool flip, double angle = 0.0, float scale = 1.0f) {
        drawEnemyTypeFrame(type, anim, legacy, x, y, flip, cx, cy, angle, scale);
    };

    const SpriteSheet* mo = objectSheet("MapObject");
    SDL_Texture* moTex = mo ? sheetTexture("MapObject", mo) : nullptr;
    const SpriteSheet* itemSheet = objectSheet("Item");
    SDL_Texture* itemTex = itemSheet ? themedTexture("Item", itemSheet) : nullptr;

    // Each list draws in its Demo 2.1 band only (objBand_, LevelViewer.h): gizmos Low, enemies Enemy, Yoshi Yoshi, vehicles /
    // helmets / projectiles High, Boo Top.
    // Goal Boxes (6028) & Magic Orbs (2050).
    for (const GoalBox& gb : band(b3_.goalBoxes, ObjBand::Low)) {
        const SpriteSheet* s = mo;
        SDL_Texture* t = moTex;
        if (sheetWithFrame("MapObject", 0x4b, s, t)) drawFrame(s, t, 0x4b, gb.x(), gb.y(), cx, cy);
        const int cardFi = 2 + gb.cardFrame();  // 2 = Mushroom, 3 = Flower, 4 = Star
        if (itemSheet && itemTex) {
            drawFrame(itemSheet, itemTex, cardFi, gb.x(), gb.hit() ? gb.cardY() : (gb.y() - 6.0f), cx, cy);
        }
    }
    for (const MagicOrb& orb : band(b3_.magicOrbs, ObjBand::Low)) { const auto lerpHere = lerpScope(b3_.magicOrbs, orb);
        if (orb.collected()) continue;
        const SpriteSheet* s = itemSheet;
        SDL_Texture* t = itemTex;
        const int orbFi = 76 + static_cast<int>((tick_ / 6) % 4);  // Item.sprite 76~79 (neoarc devlog 2023-12-31)
        if (sheetWithFrame("Item", orbFi, s, t)) drawFrame(s, t, orbFi, orb.x(), orb.y(), cx, cy);
        else if (sheetWithFrame("Item", 0x36, s, t)) drawFrame(s, t, 0x36, orb.x(), orb.y(), cx, cy);
        else if (itemSheet && itemTex) drawFrame(itemSheet, itemTex, 4, orb.x(), orb.y(), cx, cy);
    }

    // Conveyor Belts (6030).
    for (const ConveyorBelt& cb : band(b3_.conveyors, ObjBand::Low)) {
        const int len = cb.length();
        const int phase = static_cast<int>((tick_ / 4) % 4);
        for (int i = 0; i < len; ++i) {
            const float tx = cb.left() + i * T + T / 2.0f;
            const float ty = cb.bottom();
            const int baseFi = (i == 0) ? 0x56 : (i == len - 1) ? 0x5e : 0x5a;
            const SpriteSheet* s = mo;
            SDL_Texture* t = moTex;
            if (sheetWithFrame("MapObject", baseFi + phase, s, t)) {
                drawFrame(s, t, baseFi + phase, tx, ty, cx, cy, cb.direction() == 1);
            } else {
                drawTile(5, static_cast<int>(cb.left()) + i * T - cx, static_cast<int>(cb.top()) - cy);
            }
        }
    }

    // POW Blocks (6026, 6047, 6048) & Light Blocks (6041).
    for (const PowBlock& pow : band(b3_.powBlocks, ObjBand::Low)) { const auto lerpHere = lerpScope(b3_.powBlocks, pow);
        if (pow.isSpent()) continue;
        const SpriteSheet* s = mo;
        SDL_Texture* t = moTex;
        const int fi = pow.color() == PowBlock::Color::Red ? 0x86 : pow.color() == PowBlock::Color::Yellow ? 0x89 : 0x4a;
        if (sheetWithFrame("MapObject", fi, s, t)) drawFrame(s, t, fi, pow.x(), pow.y(), cx, cy);
        else if (sheetWithFrame("MapObject", 0x4a, s, t)) drawFrame(s, t, 0x4a, pow.x(), pow.y(), cx, cy);
    }
    for (const LightBlock& lb : band(b3_.lightBlocks, ObjBand::Low)) {
        const SpriteSheet* s = mo;
        SDL_Texture* t = moTex;
        // The glow (LightBlock.h): dark 0x83 under the lit 0x82 at alpha lit * 255 / 100 until fully lit [C].
        if (sheetWithFrame("MapObject", 0x82, s, t)) {
            // In the editor the block is not ticked, so it is drawn lit, matching its palette icon (0x82).
            const int lit = playing_ ? std::clamp(lb.lit(), 0, 100) : 100;
            if (lit < 100) {
                const SpriteSheet* ds = mo;
                SDL_Texture* dt = moTex;
                if (sheetWithFrame("MapObject", 0x83, ds, dt)) drawFrame(ds, dt, 0x83, lb.x(), lb.y(), cx, cy);
                SDL_SetTextureAlphaMod(t, static_cast<Uint8>(std::min(255, lit * 255 / 100)));
            }
            drawFrame(s, t, 0x82, lb.x(), lb.y(), cx, cy);
            SDL_SetTextureAlphaMod(t, 255);
        } else if (sheetWithFrame("MapObject", 0x4a, s, t)) drawFrame(s, t, 0x4a, lb.x(), lb.y(), cx, cy);
    }

    // Cannons (6024) & Cannon Balls (3037).
    for (const Cannon& c : band(b3_.cannons, ObjBand::Low)) {
        enemyFrame(6024, "Cannon", 0x89, c.x(), c.y() - 8.0f, false, c.direction() * 45.0);
        enemyFrame(6024, "Idle", 0x88, c.x(), c.y(), false, 0.0);
        for (const CannonBall& ball : c.balls()) {
            if (!ball.active()) continue;
            enemyFrame(3037, "Idle", 0x99, ball.x(), ball.y(), ball.vx() > 0);
        }
    }

    // Burners (6033) & Banzai Bills (3069 / 6054).
    for (const BurnerHazard& br : band(b3_.burners, ObjBand::Low)) {
        const SpriteSheet* s = mo;
        SDL_Texture* t = moTex;
        const double ang = BurnerHazard::spriteAngle(br.direction());  // (Direction - 1) * 90 [C], 0 left, 1 up, 2 right, 3 down
        if (sheetWithFrame("MapObject", 0x71, s, t)) drawFrame(s, t, 0x71, br.x(), br.y(), cx, cy, false, ang);
        if (br.flaming()) {
            const SpriteSheet* bs = nullptr;
            SDL_Texture* bt = nullptr;
            // The flame cycles Bullet frames 0x1d..0x22 (BurnerFlame::vfunction223 [C]); 0x23, drawn before, is only Burner's
            // see-through preview (a black spike in the Demo 2.1 sheet), not the flame (Beta 6 installed-build check).
            int ffi = BurnerHazard::flameFrame(br.flameAge(), br.flameLength());
            if (!sheetWithFrame("Bullet", ffi, bs, bt)) ffi = 0x23;
            if (sheetWithFrame("Bullet", ffi, bs, bt)) {
                float fx = br.x(), fy = br.y();
                BurnerHazard::flameSpot(br.x(), br.y(), br.direction(), fx, fy);
                drawFrame(bs, bt, ffi, fx, fy, cx, cy, false, ang);
            }
        }
    }
    for (const BanzaiBillBlaster& bl : band(b3_.banzaiBlasters, ObjBand::Low)) {
        if (playing_) noteFallback("STANDIN", "EventObject 6054 Banzai Bill Blaster: borrowed Enemy frame 0x88, x2 [guess]");
        enemyFrame(6054, "Idle", 0x88, bl.x(), bl.y(), false, 0.0, 2.0f);  // placeholder frame [guess]
    }
    // Banzai Bill: 0x46 = 70, a projectile's band (FUN_0049ce10 [C]).
    for (const BanzaiBill& bb : band(b3_.banzaiBills, ObjBand::High)) { const auto lerpHere = lerpScope(b3_.banzaiBills, bb);
        if (playing_) noteFallback("STANDIN", "Enemy 3069 Banzai Bill: Bullet Bill frame x4 (E_BanzaiBill art not mapped)");
        enemyFrame(3019, "Idle", 85, bb.x(), bb.y(), false, 0.0, 4.0f);  // placeholder: Bullet Bill frame until E_BanzaiBill art is mapped
    }

    // Wigglers (3039).
    for (const Wiggler& w : band(b3_.wigglers, ObjBand::Enemy)) { const auto lerpHere = lerpScope(b3_.wigglers, w);
        if (!w.active()) continue;
        const bool flip = !w.isFaceLeft();
        const auto& segs = w.segments();
        for (size_t i = segs.size(); i-- > 0;) {
            const int segFi = (w.isAngry() ? 0x92 : 0x8d) + static_cast<int>(((tick_ / 8) + i) & 1);
            enemyFrame(3039, w.isAngry() ? "AngryWalk" : "Walk", segFi, segs[i].x, segs[i].y, flip);
        }
        const int headFi = (w.isAngry() ? 0x91 : 0x8c);
        enemyFrame(3039, w.isAngry() ? "AngryWalk" : "Walk", headFi, w.x(), w.y(), flip);
    }

    // Bob-ombs (3022).
    for (const Bobomb& b : band(b3_.bobombs, ObjBand::Enemy)) { const auto lerpHere = lerpScope(b3_.bobombs, b);
        if (b.isDead()) continue;
        if (b.isExploding()) {
            const SpriteSheet* fx = nullptr;
            SDL_Texture* fxTex = nullptr;
            if (sheetWithFrame("Effect", 0x16, fx, fxTex)) drawFrame(fx, fxTex, 0x16, b.x(), b.y(), cx, cy);
            continue;
        }
        const int fi = b.isIgnited() ? (0xa2 + static_cast<int>((tick_ / 4) & 1)) : (0x56 + static_cast<int>((tick_ / 8) & 1));
        // Every Bob-omb picture faces right (Enemy.sprite in SMW / SMB1, the E_Bobomb sheets of SMB3, SMB2, NSMB...):
        // mirrored while it moves left, like Enemy::flipX. It was mirrored moving right: walked backwards (Beta 5.1).
        // Knocked away (state 9, a fireball / a bump): upside down while it falls [I: the flipped picture].
        if (b.isKnockedAway()) enemyFrame(3022, "Walk", fi, b.x(), b.y(), b.vx() < 0, 180.0);
        else enemyFrame(3022, b.isIgnited() ? "Lit" : "Walk", fi, b.x(), b.y(), b.vx() < 0);
    }

    // Skewers (3045).
    for (const Skewer& sk : band(b3_.skewers, ObjBand::Low)) { const auto lerpHere = lerpScope(b3_.skewers, sk);
        // Demo 2.1 Skewer::vf55 FUN_00495bc0 @0x00495bc0 [C]: MapObject.sprite frames, not Enemy ones (0x75..0x77 on the Enemy sheet
        // are Bowser Jr.). The tip (0x77) sits at the pillar's end; the shaft is 0x76 / 0x75 alternating, one every 16 px behind it.
        const float ext = playing_ ? sk.extension() : 0.0f;
        const int dir = sk.direction();
        float dx = 0.0f, dy = 0.0f;
        Skewer::thrustVector(dir, dx, dy);
        const double ang = Skewer::angleDeg(dir);
        const float shiftY = Skewer::pictureShiftY(dir);
        auto piece = [&](int fi, float px, float py, bool flip) {
            const SpriteSheet* s = mo;
            SDL_Texture* t = moTex;
            // 2.1 mirrors the tip AFTER the turn (screen-horizontal); SDL mirrors before it, which for Left / Right points the cap
            // back at the body. Turning the mirrored picture a further 180 degrees gives the 2.1 result (Skewer only; drawFrame is shared).
            const double a = flip ? ang + 180.0 : ang;
            if (sheetWithFrame("MapObject", fi, s, t)) drawFrame(s, t, fi, px, py + shiftY, cx, cy, flip, a);
            else noteFallback("MISSING_ART", "MapObject 3045 Skewer (no MapObject frame " + std::to_string(fi) + ")");
        };
        float tipX = 0.0f, tipY = 0.0f;
        Skewer::tipAt(dir, sk.x(), sk.y(), ext, tipX, tipY);  // [C] 2.1 draw queue offsets, see Skewer.h
        const int pieces = Skewer::bodyPieces(ext + 48.0f);  // [C] 2.1 draw queue: 2 pieces at rest
        for (int i = 0; i < pieces; ++i) {  // 0x76 first, then 0x75 (local_11 starts at 1, ^= 1)
            const float back = Skewer::kSegmentStep * static_cast<float>(i + 1);
            piece((i & 1) ? Skewer::kBodyFrameA : Skewer::kBodyFrameB, tipX - dx * back, tipY - dy * back, false);
        }
        piece(Skewer::kTipFrame, tipX, tipY, Skewer::flipX(dir));
        // [C] 2.1's draw queue (FUN_00495f30 cases 1..3) draws the base plate 0x74 LAST: the shaft and tip sit BEHIND the pad.
        piece(Skewer::kPlateFrame, sk.x() + Skewer::plateOffsetX(dir), sk.y() + Skewer::plateOffsetY(dir), false);  // base plate, 0x74
    }

    // Bosses (3032 Bowser Jr., 3042 Boom Boom, 3082 Dry Bowser).
    // Blinks while hurt (placed by eye, as Bowser 3008); a defeated boss falls flipped until he leaves the level.
    for (const BowserJr& bj : band(b3_.bowserJrs, ObjBand::Enemy)) { const auto lerpHere = lerpScope(b3_.bowserJrs, bj);
        if (bj.gone() || (bj.flash() > 0 && (bj.flash() & 2))) continue;
        const bool spin = bj.state() == BowserJr::State::ShellSpin;
        const int fi = spin ? (0x70 + static_cast<int>((tick_ / 4) % 4)) : (0x6c + static_cast<int>((tick_ / 8) & 1));
        // Faces Mario: his art faces right (Enemy.sprite 0x6c / 0x6d, like every enemy: Enemy::flipX), so it is mirrored when
        // Mario is on his LEFT. It was mirrored when Mario was on his right: he always looked away (Anthony, "facing opposite ways").
        enemyFrame(3032, spin ? "Shell" : "Walk", fi, bj.x(), bj.y(), player_.x() < bj.x(), bj.flipY() ? 180.0 : 0.0);
    }
    for (const BoomBoom& bm : band(b3_.boomBooms, ObjBand::Enemy)) { const auto lerpHere = lerpScope(b3_.boomBooms, bm);
        if (bm.gone() || (bm.flash() > 0 && (bm.flash() & 2))) continue;
        const bool shell = bm.spiked();
        const int fi = shell ? 0xb1 : (0xa9 + static_cast<int>((tick_ / 6) % 4));
        enemyFrame(3042, shell ? "Shell" : "Walk", fi, bm.x(), bm.y(), player_.x() > bm.x(), bm.flipY() ? 180.0 : 0.0);
    }
    for (const Bowser& db : band(b3_.dryBowsers, ObjBand::Enemy)) { const auto lerpHere = lerpScope(b3_.dryBowsers, db);
        if (db.gone() || (db.flash() > 0 && (db.flash() & 2))) continue;
        enemyFrame(3082, "", db.frame(), db.x(), db.y(), db.facing() < 0, db.flipY() ? 180.0 : 0.0);  // Bowser's frames [guess]
    }
    for (const BowserFire& f : band(b3_.dryFlames, ObjBand::High)) { const auto lerpHere = lerpScope(b3_.dryFlames, f);
        const SpriteSheet* fx = nullptr;
        SDL_Texture* fxTex = nullptr;
        if (sheetWithFrame("Bullet", f.frame(), fx, fxTex)) drawFrame(fx, fxTex, f.frame(), f.x(), f.y(), cx, cy, f.dir() > 0, 0.0);
    }

    // Ghost House & Extended Enemies.
    // Boo / Eerie: 0x4b = 75, over the pipes (FUN_00487f10 [C]).
    for (const BooEnemy& boo : band(b3_.boos, ObjBand::Top)) { const auto lerpHere = lerpScope(b3_.boos, boo);
        // Frames (2019 Boo::vfunction223 @ 0x0057e680 [C]): chasing (state 0x43) = 0x7a, the tongue-out face; stopped and
        // shy (0x46) = 0x7b, hands over the face. They were swapped, so a Boo looked shy while it chased (Anthony, Beta 6).
        // Facing: Boo always turns toward Mario (+0xc0 face-left set while it is right of him, vf110 / vf115 [C]). The
        // classic Enemy.sprite Boo (frames 0x7a / 0x7b) and every E_Boo sheet both look right (checked in the installed build:
        // the SMB Boo looked away from Mario with the old per-sheet guess), so mirror when Mario is to the left.
        const bool marioRight = player_.x() > boo.x();
        enemyFrame(3033, boo.isHiding() ? "Shy" : "Idle", boo.isHiding() ? 0x7b : 0x7a, boo.x(), boo.y(), !marioRight);
    }
    for (const StretchEnemy& st : band(b3_.stretches, ObjBand::Enemy)) { const auto lerpHere = lerpScope(b3_.stretches, st);
        int frame = st.frame();  // 172 walk, 173..176 pop-up / sink [C]; -1 hidden
        if (frame < 0) {
            if (playing_) continue;
            frame = 172;  // the editor shows the hidden Stretch as its walk frame
        }
        enemyFrame(3044, "Idle", frame, st.x(), st.y(), player_.x() > st.x());
    }
    for (const EerieEnemy& ee : band(b3_.eeries, ObjBand::Top)) { const auto lerpHere = lerpScope(b3_.eeries, ee);
        enemyFrame(3085, "Walk", 0x7b, ee.x(), ee.y(), ee.facingRight());
    }
    // Frame numbers are the B3 walkers lookup (Enemy.sprite indices); "" skips the named animations. Placeholders [guess] for
    // the Wrench and the Magikoopa blast (their sprites are not mapped yet).
    for (const MontyMole& mm : band(b3_.montyMoles, ObjBand::Enemy)) { const auto lerpHere = lerpScope(b3_.montyMoles, mm);
        if (mm.gone()) continue;
        if (mm.winged() && !mm.squashed()) {  // the Winged mole's wing (E_Wing, the same sheet the Custom Enemy wings use) [I placement]
            if (const ESheet* ws = sharedSheet("E_Wing"); ws && !ws->sheet.frames.empty()) {
                const int n = static_cast<int>(ws->sheet.frames.size());
                const int fi = static_cast<int>(tick_ / (n > 4 ? 3 : 6)) % n;
                drawFrame(&ws->sheet, ws->tex, fi, mm.x() + (mm.facingRight() ? -5.0f : 5.0f), mm.y() - 10.0f, cx, cy, !mm.facingRight());
            }
        }
        enemyFrame(3035, "", mm.frame(), mm.x(), mm.y(), !mm.facingRight());  // the art looks right: mirror when going left (installed-build check: it moonwalked)
    }
    for (const RockyWrench& rw : band(b3_.rockyWrenches, ObjBand::Enemy)) { const auto lerpHere = lerpScope(b3_.rockyWrenches, rw);
        if (rw.gone()) continue;
        // In play the mole itself is drawn BEHIND the ground by drawBatch3Back (priority 14 [C]); here only the editor shows it.
        if (!playing_) enemyFrame(3036, "", rw.frame(), rw.x(), rw.y(), player_.x() > rw.x());
        // The Wrench is its own bullet object: BULLET frames 0x11..0x14, spinning (Wrench::vfunction223 @ 0x005bbee0 [C]). Enemy
        // frame 17 (drawn before) is a Koopa shell; frame 135 (before that) was a second Rocky Wrench body.
        const SpriteSheet* wsh = nullptr;
        SDL_Texture* wtx = nullptr;
        if (sheetWithFrame("Bullet", 0x11, wsh, wtx)) {
            if (playing_ && rw.holdingWrench())
                drawFrame(wsh, wtx, 0x11, rw.x() + (player_.x() < rw.x() ? -16.0f : 16.0f), rw.y() - 20.0f, cx, cy, player_.x() < rw.x());
            for (const EnemyShot& w : rw.wrenches()) {
                int wf = 0x11 + static_cast<int>((tick_ / 4) % 4);
                if (wf >= static_cast<int>(wsh->frames.size())) wf = 0x11;
                drawFrame(wsh, wtx, wf, w.x, w.y, cx, cy, w.vx > 0);
            }
        }
    }
    for (const Magikoopa& mk : band(b3_.magikoopas, ObjBand::Enemy)) { const auto lerpHere = lerpScope(b3_.magikoopas, mk);
        if (mk.gone() || (playing_ && !mk.visible())) continue;
        enemyFrame(3041, "", mk.frame(), mk.x(), mk.y(), player_.x() > mk.x());
        for (const EnemyShot& b : mk.blasts()) enemyFrame(3041, "", 152, b.x, b.y, b.vx > 0);
    }
    for (const FishBone& fb : band(b3_.fishBones, ObjBand::Enemy)) { const auto lerpHere = lerpScope(b3_.fishBones, fb);
        if (fb.gone()) continue;
        enemyFrame(3034, "Swim", 0x7c + static_cast<int>((tick_ / 8) & 1), fb.x(), fb.y(), fb.charging() && player_.x() > fb.x());
    }
    for (const RexEnemy& rx : band(b3_.rexes, ObjBand::Enemy)) { const auto lerpHere = lerpScope(b3_.rexes, rx);
        // Demo 2.1 Rex frame function FUN_004ac4e0 [C]: Enemy.sprite walk 233 / 234 by timer % 16 / 8, squished walk 235 / 236
        // by timer % 8 / 4, Stomped 237; named animations Walk / SquishedWalk / Stomped. Mirrored while facing left (every
        // enemy, Enemy::flipX). Before: the Red Koopa's 13 / 14 and its shell-with-feet 16, never mirrored, so in SMB a squashed
        // Rex looked like a red shell sliding back and forth "with its legs out" (shot 18, Forest of the Wild's Rex).
        // Which art (drawEnemyTypeFrame): a style's own E_Rex sheet first, then the style's Enemy.sprite when it has frames
        // 233-237, else the shared Demo 2.1 sheet (8-bit). Scan of the data (b6-smb1fix review): no style has an E_Rex sheet,
        // and only SMB (Demo 2.1) and SM64 (the same 244-frame layout) reach frame 233; Rex is a Demo 2.1 enemy (only its
        // decomp has SquishedWalk), the v7.25 / v7.8 / 2019 Enemy sheets stop at 173-216 frames. So every other style shows
        // the shared Rex: the only real Rex art there is.
        if (rx.defeated()) {
            if (rx.showingStomp()) enemyFrame(3083, "Stomped", 237, rx.x(), rx.y(), rx.faceLeft());
            continue;
        }
        if (rx.squashedOnce()) enemyFrame(3083, "SquishedWalk", 235 + static_cast<int>((tick_ % 8) / 4), rx.x(), rx.y(), rx.faceLeft());
        else enemyFrame(3083, "Walk", 233 + static_cast<int>((tick_ % 16) / 8), rx.x(), rx.y(), rx.faceLeft());
    }
    for (const ChargingChuck& cc : band(b3_.chucks, ObjBand::Enemy)) { const auto lerpHere = lerpScope(b3_.chucks, cc);
        if (cc.defeated()) continue;
        enemyFrame(3031, "Run", 0x5c + static_cast<int>((tick_ / 6) % 3), cc.x(), cc.y(), player_.x() > cc.x());
    }
    for (const RugbyBallEnemy& rb : band(b3_.rugbyBalls, ObjBand::Enemy)) { const auto lerpHere = lerpScope(b3_.rugbyBalls, rb);
        // The football is on the Chargin' Chuck sheet (E_CharginChuck frames 20, 21: animation "PassinBall"), the one the engine already maps
        // 3076 to (Enemy::sheetKey) [I]: the style's own sheet, else any shared one (Demo 2.1).
        const ESheet* es = enemySheet(3076);
        if (!es) es = sharedSheet("E_CharginChuck");
        const SpriteAnimation* a = es ? es->sheet.animation("PassinBall") : nullptr;
        if (a && !a->frames.empty()) drawFrame(&es->sheet, es->tex, a->frames[static_cast<size_t>((tick_ / 4) % a->frames.size())], rb.x(), rb.y(), cx, cy, false);
        else if (playing_) noteFallback("MISSING_ART", "Enemy 3076 Rugby Ball: no E_CharginChuck 'PassinBall' animation in the style or the data");
    }
    for (const BoulderEnemy& bl : band(b3_.boulders, ObjBand::Enemy)) { const auto lerpHere = lerpScope(b3_.boulders, bl);
        enemyFrame(3075, "Idle", 0xb5, bl.x(), bl.y(), false, std::fmod(tick_ * 6.0, 360.0));
    }
    for (const PokeyEnemy& pk : band(b3_.pokeys, ObjBand::Enemy)) { const auto lerpHere = lerpScope(b3_.pokeys, pk);
        if (pk.defeated()) continue;
        for (int s = 0; s < pk.segments(); ++s) {
            enemyFrame(3080, "Walk", 21 + ((static_cast<int>(tick_ / 8) + s) & 1), pk.x(), pk.y() - s * 16.0f, false);
        }
    }
    for (const std::vector<VariantEnemy>* list : {&b3_.variants, &tongueVariants_})  // the placed ones, then one on Yoshi's tongue
        for (const VariantEnemy& v : band(*list, ObjBand::Enemy)) {
            if (v.gone()) continue;
            // Goombrat / Goombud: their own Enemy.sprite frames (Demo 2.1 frame functions [C]: Goombrat FUN_00465660 walk 203 / 204
            // by timer / 16, Stomped 205; Goombud FUN_004949d0 walk 208 / 209), mirrored while facing left like every enemy
            // (Enemy::flipX). Before: the Galoomba's 168 / 169, never mirrored, so they slid back and forth facing one way.
            if (v.type == 3060 && v.stomped())
                enemyFrame(v.type, "Stomped", 205, v.x, v.drawY(), v.faceLeft());
            else if (v.type == 3074 && v.stomped())  // the Galoomba base's stunned look: 210 / 211, upside down (FUN_004949d0 [C] frames; pose [I])
                enemyFrame(v.type, "Walk", 210 + static_cast<int>((tick_ % 60) / 30), v.x, v.drawY(), !v.faceLeft(), 180.0);
            else if (v.type == 3060 || v.type == 3074)
                enemyFrame(v.type, "Walk", (v.type == 3060 ? 203 : 208) + static_cast<int>((tick_ / 16) & 1), v.x, v.drawY(), v.faceLeft());
            else if (v.type == 3051 || v.type == 3084) {
                // In play a placed plant is drawn behind the tiles (drawBatch3Back); the editor shows it fully out, on the
                // pipe mouth; one on Yoshi's tongue is drawn here, in front.
                if (playing_ && list == &b3_.variants) continue;
                enemyFrame(v.type, "Idle", 45 + static_cast<int>((tick_ / 8) & 1), v.x, playing_ ? v.drawY() : v.y, false);
            }
            else
                enemyFrame(3001, "Walk", static_cast<int>((tick_ / 16) & 1), v.x, v.y, false);
        }
    for (const CustomEnemy& ce : band(b3_.customEnemies, ObjBand::Enemy)) {  // 3068: the template's picture; the Goomba placeholder frame when there is none
        const auto lerpHere = lerpScope(b3_.customEnemies, ce);
        if (ce.gone()) continue;
        // No template and no picture at all (found == false): Demo 2.1's CustomEnemy is a PixelArtMetaEnemy (enemy factory
        // FUN_00461130 case 0xbfc [C]) that draws only its pixel-art lists, so with none it shows nothing [I]. The Goomba
        // placeholder stays in the editor (something to select). Beta 6, "Bowser's Snow Base": a template-less 3068 placed
        // 6 rows deep in solid snow (X 368, Y 7136 = tile 23, 445, tile 121) showed as a Goomba stuck in the ground.
        if (playing_ && !ce.inPlay()) continue;
        if (!drawCustomEnemyArt(ce, cx, cy)) enemyFrame(3001, "Walk", static_cast<int>((tick_ / 16) & 1), ce.x(), ce.y(), ce.flipX());
        drawCustomEnemyExtras(ce, cx, cy);
    }

    // Vehicles (8001, 8005, 8006, 8007, 8004, 8003) & Helmets (9001, 9002).
    const SpriteSheet* vehSheet = objectSheet("Vehicle");
    SDL_Texture* vehTex = vehSheet ? themedTexture("Vehicle", vehSheet) : nullptr;
    // Yoshi: 0x3d = 61, over the enemies (59) and under Mario (67) (FUN_0050b9c0 [C]); his tongue is drawn at 70 (drawYoshiTongues).
    for (const YoshiVehicle& yv : band(b3_.yoshis, ObjBand::Yoshi)) { const auto lerpHere = lerpScope(b3_.yoshis, yv);
        const SpriteSheet* s = vehSheet;
        SDL_Texture* t = vehTex;
        if (yv.gone()) continue;
        // The colour's own sheet and animation by state (Demo D:28702-28711 sheet names, FUN_0050aa70 animation names [C];
        // which state shows which animation here is [I]). A style without the sheet keeps the Vehicle frames.
        const char* sheetName = yv.color() == YoshiVehicle::Color::Red      ? "V_YoshiRed"
                                : yv.color() == YoshiVehicle::Color::Yellow ? "V_YoshiYellow"
                                : yv.color() == YoshiVehicle::Color::Blue   ? "V_YoshiBlue"
                                                                            : "V_Yoshi";
        // Which art: a V_Yoshi sheet in the style's own folder (custom styles, Demo-built ones); else the Vehicle sheet with
        // real Yoshi frames (the style's, its family's, the shared one: yoshiVehicleArt, drawn in two parts as v7.8 does);
        // else the shared Demo V_Yoshi sheets. Never Vehicle frames 0 / 1 (the cloud and the egg: Anthony, "why is Yoshi
        // a cloud?", ship 62).
        bool styleOwn = false;
        for (const std::string& d : styleSpriteDirs_) styleOwn = styleOwn || vfs::exists(std::filesystem::path(d) / (std::string(sheetName) + ".sprite"));
        styleOwn = styleOwn || nesYoshiStyle(level_.gameTheme) || nesYoshiStyle(catalog_.real(level_.gameTheme, level_.theme).style);  // SMB1 / NES: the shared 8-bit V_Yoshi is its own (nesYoshiStyle)
        const SpriteSheet* vs = nullptr;
        SDL_Texture* vt = nullptr;
        // Baby Yoshi still asks for the Vehicle frames 3 / 5 when the grown one uses the style's V_Yoshi (SMB styles' shared
        // 8-bit one has no baby frames): the review of a2971cdd, the baby lost its art there.
        const bool vehicleArt = (!styleOwn || yv.baby()) && yoshiVehicleArt(vs, vt);
        const bool twoPart = !styleOwn && vehicleArt;
        const SpriteSheet* ysh = twoPart ? nullptr : objectSheet(sheetName);
        SDL_Texture* ytex = ysh ? sheetTexture(sheetName, ysh) : nullptr;
        const bool ridden = yv.mounted() && yoshiMounted() && &yv == &b3_.yoshis[static_cast<size_t>(b3_.yoshiRider)];
        const float avx = ridden ? player_.vx() : yv.vx(), avy = ridden ? player_.vy() : yv.vy();
        const bool air = ridden ? !player_.onGround() : yv.vy() != 0.0f;
        std::string anim = yv.attackPose() ? (yv.tongueOut() ? "Attack" : "Spit")
                           : ridden && player_.crouching() ? "Crouch"
                           : air ? (avy < 0.0f ? "Jump" : "Fall")
                           : std::fabs(avx) > 0.05f ? "Walk" : ridden ? "Idle" : "IdleWait";
        // Demo FUN_0050aa70 [C]: with no rider (and nothing in the mouth) the walk / jump / fall frames are the "...Panic" ones, a
        // riderless Yoshi stands in "IdleWait" (his head bobs every 8 ticks); a full mouth or a swallow adds "SwallowN".
        const char* swallow = yv.swallowSuffix();
        if (!ridden && !*swallow && (anim == "Walk" || anim == "Jump" || anim == "Fall")) anim += "Panic";
        else if (*swallow && anim != "Attack" && anim != "Spit" && ysh && ysh->animation(anim + swallow)) anim += swallow;
        const SpriteAnimation* a = ysh ? ysh->animation(anim) : nullptr;
        if (ysh && ytex && !a) a = ysh->animation("Idle");
        if (yv.baby()) {
            // Baby Yoshi: one frame of a Vehicle sheet with real Yoshi art (Yoshi::vfunction238 [C]: 3 / 5 every 12 ticks, 5 while eating);
            // a style with only a V_Yoshi sheet shows its Idle at three quarters size [guess: those sheets have no baby frames].
            const bool left = yv.facing() < 0;
            if (vs && vt) drawFrame(vs, vt, yv.tongueOut() ? 5 : (tick_ % 24 < 12 ? 3 : 5), yv.x(), yv.y(), cx, cy, left);
            else if (ysh && ytex && a && !a->frames.empty()) drawFrame(ysh, ytex, a->frames.front(), yv.x(), yv.y(), cx, cy, left, 0.0, 0.75f);
            else if (playing_) noteFallback("PLACEHOLDER", "Baby Yoshi: no Yoshi art in this style, its family or the shared folders (nothing drawn)");
        } else if (twoPart) {
            const YoshiPose pose = ridden && player_.crouching() ? YoshiPose::Crouch
                                   : air ? (avy < 0.0f ? YoshiPose::Jump : YoshiPose::Fall)
                                   : std::fabs(avx) > 0.05f ? YoshiPose::Walk : YoshiPose::Idle;
            const YoshiParts p = yoshiParts(pose, ridden, static_cast<int>(tick_), static_cast<int>(tick_ / 6), yv.hasMouthItem(), yv.tongueOut());
            const bool left = yv.facing() < 0;
            drawFrame(vs, vt, p.body, yv.x(), yv.y(), cx, cy, left);
            drawFrame(vs, vt, p.head, yv.x() + (left ? -p.hx : p.hx), yv.y() + p.hy, cx, cy, left);
        } else if (ysh && ytex && a && !a->frames.empty()) {
            // Frame time (FUN_0050aa70 -> FUN_005a5c30: frame = (tick % (frames * time)) / time) [C]: IdleWait 8 ticks a frame, the walk
            // cycle 2 ticks a frame at any speed (no speed scaling), everything else is a single frame; a .sprite "Delay" wins.
            const int per = a->delay > 0 ? a->delay : anim.rfind("IdleWait", 0) == 0 ? 8 : anim.rfind("Walk", 0) == 0 ? 2 : 1;
            const int fi = a->frames[static_cast<size_t>((tick_ / per) % static_cast<int>(a->frames.size()))];
            drawFrame(ysh, ytex, fi, yv.x(), yv.y(), cx, cy, yv.facing() < 0);
        } else if (playing_) {
            noteFallback("PLACEHOLDER", "Yoshi: no Yoshi art in this style, its family or the shared folders (nothing drawn)");
        }
        (void)s;
        (void)t;
    }
    // Shoe / Clown Car / helmets: 0x45 = 69, over Mario (FUN_0059e880 [C]).
    for (const GoombaShoe& gs : band(b3_.shoes, ObjBand::High)) { const auto lerpHere = lerpScope(b3_.shoes, gs);
        if (gs.broken()) continue;
        const SpriteSheet* s = vehSheet;
        SDL_Texture* t = vehTex;
        if (sheetWithFrame("Vehicle", 0x20, s, t)) drawFrame(s, t, 0x20, gs.x(), gs.y(), cx, cy);
    }
    for (const ClownCar& cc : band(b3_.clownCars, ObjBand::High)) { const auto lerpHere = lerpScope(b3_.clownCars, cc);
        if (cc.broken()) continue;
        const SpriteSheet* s = vehSheet;
        SDL_Texture* t = vehTex;
        const int fi = 0x19 + static_cast<int>((tick_ / 6) % 4);
        if (sheetWithFrame("Vehicle", fi, s, t)) drawFrame(s, t, fi, cc.x(), cc.y(), cx, cy);
    }
    const SpriteSheet* helmSheet = objectSheet("Helmet");
    SDL_Texture* helmTex = helmSheet ? themedTexture("Helmet", helmSheet) : nullptr;
    for (const ShellHelmet& hm : band(b3_.helmets, ObjBand::High)) { const auto lerpHere = lerpScope(b3_.helmets, hm);
        if (hm.broken()) continue;
        const int fi = (hm.kind() == ShellHelmet::Kind::Spiny) ? 4
                     : (hm.kind() == ShellHelmet::Kind::Pumpkin) ? 8 : 0;
        const SpriteSheet* s = helmSheet;
        SDL_Texture* t = helmTex;
        if (hm.worn()) continue;  // drawn over the player (drawWornHelmet)
        if (sheetWithFrame("Helmet", fi, s, t)) drawFrame(s, t, fi, hm.x(), hm.y(), cx, cy);
    }

    // NPCs (6032, 6052) & Message Blocks (1022).
    for (const NonPlayerCharacter& npc : band(b3_.npcs, ObjBand::Low)) { const auto lerpHere = lerpScope(b3_.npcs, npc);
        const SpriteSheet* s = nullptr;
        SDL_Texture* t = nullptr;
        const int fi = std::clamp(npc.npcType(), 0, 10) * 5 + static_cast<int>((tick_ / 16) & 1);
        const bool flip = npc.flipped(player_.x());  // Facing Auto / When talking / Off; signs never flip (NonPlayerCharacter.h)
        // A 6052 draws its talk / idle picture; a talk list with no such pictures falls back to the idle one (NonPlayerCharacter.h).
        const bool drawnArt = npc.isPixelArt() && (drawPixelArtById(npc.pixelArtId(static_cast<int>(tick_)), npc.x(), npc.y(), cx, cy, flip) ||
                                                   (npc.isTalking() && drawPixelArtById(npc.pixelArtId(static_cast<int>(tick_), true), npc.x(), npc.y(), cx, cy, flip)));
        SDL_Texture* portrait = nullptr;  // the frame drawn, for the dialogue box's portrait (Beta 6 #29)
        SDL_Rect portraitSrc{0, 0, 0, 0};
        float npcTop = npc.y() - 32.0f;  // top of the drawn picture (the talk hint sits over it)
        if (!drawnArt) {
            int drawn = -1;
            // hdOnly: NSMBU / Wonder have no NPC sheet: the sibling NSMBWii one before the shared 8-bit Toad (Beta 6).
            if (sheetWithFrame("NPC", fi, s, t, true)) { drawFrame(s, t, fi, npc.x(), npc.y(), cx, cy, flip); drawn = fi; }
            else if (sheetWithFrame("MapObject", 3, s, t)) { drawFrame(s, t, 3, npc.x(), npc.y(), cx, cy); drawn = 3; }
            if (drawn >= 0 && s && t && drawn < static_cast<int>(s->frames.size())) {
                const SpriteFrame& f = s->frames[static_cast<size_t>(drawn)];
                portrait = t;
                portraitSrc = {f.x, f.y, f.w, f.h};
                npcTop = npc.y() - static_cast<float>(f.oy);
            }
        } else {
            const std::string& id = npc.pixelArtId(static_cast<int>(tick_));
            for (const PixelArtImage& im : b2_.images)
                if (im.id == id) { npcTop = npc.y() - static_cast<float>(im.height); break; }
        }
        // Talk hint (Demo 2.1): a dark bubble over an NPC that has something to say, shown while it is not talking, Mario near
        // or not. Etc.sprite frame 0x2b ("!!") for a press-Up NPC (Trigger 1), 0x2a ("....") for a walk-up one (Trigger 0)
        // [C art: Demo 2.1 Etc.png; which bubble per Trigger is measured: Beginner Brothers 1 / Mushroomlion (Trigger 1) show
        // "!!", Rolla Koopa Lane (Trigger 0) shows "...."]. Drawn at 160/255 alpha, centred on X, its bottom (offset 8,13) 3 px
        // over a picture NPC's top and 4 px over a sheet NPC's frame top, bobbing up by 2 * sin(0.2 * tick) [I: fitted to 466
        // first-frame Demo 2.1 draws at ticks 1-35 (E:/mvr_tmp/parity/draw2/orig): 0.397 / 0.779 / 1.129 / 1.435 / 1.971 px up
        // at ticks 1 / 2 / 3 / 4 / 7; the old 4 / 6 were read off captures at the top of the bob].
        // Ours: hidden exactly while our press-to-talk prompt is over this NPC (no two bubbles): when talkPrompt() wants it
        // (same test: not dying, no dialogue open) and while that prompt is still fading out (talkSmooth_, ~0.27 s).
        const int npcIdx = static_cast<int>(&npc - b3_.npcs.data());
        const bool promptWanted = dyingTicks_ == 0 && !dlg_.on && npc.inRange() && npc.waitsForPress(pressToTalk_);
        const bool promptShown = talkSmooth_.id == npcIdx && (talkSmooth_.want || talkSmooth_.a > 0.0f);
        if (playing_ && !npc.isTalking() && !npc.message().empty() && !promptWanted && !promptShown) {
            const int hint = npc.trigger() == NonPlayerCharacter::Trigger::UpButton ? 0x2b : 0x2a;
            const SpriteSheet* etc = objectSheet("Etc");
            SDL_Texture* etcTex = etc ? textures_->get(etc->image) : nullptr;
            if (etcTex && hint < static_cast<int>(etc->frames.size()) && etc->frames[static_cast<size_t>(hint)].w == 17 &&
                etc->frames[static_cast<size_t>(hint)].h == 13) {  // the Demo 2.1 sheet's layout only
                SDL_SetTextureAlphaMod(etcTex, 160);
                const float bob = 2.0f * std::sin(0.2f * static_cast<float>(tick_));
                drawFrame(etc, etcTex, hint, npc.x(), npcTop - (drawnArt ? 3.0f : 4.0f) - bob, cx, cy);
                SDL_SetTextureAlphaMod(etcTex, 255);
            }
        }
        if (npc.isTalking() && !npc.message().empty()) {
            if (!speechFontTried_) {
                speechFontTried_ = true;
                try { speechFont_ = BitmapFont::load((std::filesystem::path(dataDir_) / "Resources" / "Sprite").string(), true); } catch (...) {}
            }
            if (!npc.textOptions().proportional && !speechFontMonoTried_) {  // ProportionalPitch off: the fixed-width font
                speechFontMonoTried_ = true;
                try { speechFontMono_ = BitmapFont::load((std::filesystem::path(dataDir_) / "Resources" / "Sprite").string(), false); } catch (...) {}
            }
            // The dialogue box (kit, UI pass; Classic: the pixel box): typed out, paged, a tail to the NPC, its name plate.
            static const char* const kNpcNames[] = {"neoarc", "Toad", "Sign"};  // NpcType 0 / 1 / 2 (Demo 2.1's list [C])
            const bool sign = npc.npcType() == NonPlayerCharacter::kNpcSignBoard;
            const std::string name = npc.isPixelArt() ? std::string() : npc.npcType() >= 0 && npc.npcType() <= 2 ? kNpcNames[npc.npcType()] : std::string();
            drawLevelMessage(&npc, unescapeLevelText(npc.message()), static_cast<int>(npc.x()) - cx, static_cast<int>(npc.y()) - cy - 24, true,
                             sign ? DialogueView::Kind::Sign : DialogueView::Kind::Npc, name, true);
            pendingMsg_.textScale = npc.textScale();  // TextRendering (NonPlayerCharacter.h)
            pendingMsg_.wordWrap = npc.textOptions().wordWrap;
            pendingMsg_.effect = npc.textOptions().effect;
            pendingMsg_.proportional = npc.textOptions().proportional;
            pendingMsg_.portrait = portrait;
            pendingMsg_.portraitSrc = portraitSrc;
            pendingMsg_.portraitFlip = flip;
        }
    }
    for (const MessageBlock& mb : band(b3_.messageBlocks, ObjBand::Low)) {
        if (!mb.activePopup() || mb.message().empty()) continue;
        if (!speechFontTried_) {
            speechFontTried_ = true;
            try { speechFont_ = BitmapFont::load((std::filesystem::path(dataDir_) / "Resources" / "Sprite").string(), true); } catch (...) {}
        }
        drawLevelMessage(&mb, mb.message(), mb.tileX() * 16 + 8 - cx, mb.tileY() * 16 - cy, true);  // tail to the block
        pendingMsg_.effect = mb.effect();
    }

    // Stage Gizmos (6044, 6063, 6059, 6065, 6062).
    for (const StageGizmo& gz : band(b3_.gizmos, ObjBand::Low)) {
        if (!gz.active) continue;
        if (playing_ && (gz.type == 6053 || gz.type == 6061)) continue;  // invisible camera/tuner markers in play
        if (gz.type == 6044 || gz.type == 6063) {  // the picture itself is drawn by drawGizmoArt; placeholder only if it is missing
            bool found = false;
            const std::string& id = gz.currentId();  // the frame shown now, for both (a missing frame gets the placeholder)
            for (const PixelArtImage& im : b2_.images) found = found || im.id == id;
            if (found || playing_) continue;
        }
        if (gz.type == 6065) {
            // Crate, Demo 2.1 draw FUN_005015f0 [C]: Width x Height pieces of 16 px at scale 1 from Crate.png (16 frames a row),
            // a 9-slice: piece frame = base + row part (0 top, 16 middle, 32 bottom) + column part (0 left, 1 middle, 2 right).
            // Base by kind (FUN_00503e80): Wooden 0, Pumpkin 4, Metal 8; Ice 0x30 / Crystal 0x60, + 4 at HP 3-4 and + 8 at HP <= 2
            // (DamageState None / Less / More = HP 6 / 4 / 2). A Pumpkin also gets its stem, frame base + 3, on top of the
            // middle. It used to be one 48 px cell squeezed into 16 px, a tile low and half a tile right (Anthony).
            // What it holds is drawn first, behind it: the draw @005015f0 draws each content at crate position + its offset with the
            // crate's priority - 2 (crate 0x2e = 46, contents 44; items are 47, enemies 59) [C].
            {
                const size_t ci = static_cast<size_t>(&gz - b3_.gizmos.data());
                std::vector<Item> heldItems;
                for (const auto& h : b3_.crateItems)
                    if (h.crate == ci) heldItems.push_back(h.item);
                if (!heldItems.empty()) {
                    heldItems.swap(items_);  // drawItems draws items_ (like the tongue list below: no interpolation for this list)
                    drawItems(cx, cy, false);
                    heldItems.swap(items_);
                }
                std::vector<Enemy> heldEnemies;
                for (const auto& h : b3_.crateEnemies)
                    if (h.crate == ci) heldEnemies.push_back(h.enemy);
                if (!heldEnemies.empty()) {
                    heldEnemies.swap(enemies_);
                    for (DrawPass p : {DrawPass::Back, DrawPass::Mid, DrawPass::Front}) drawEnemies(cx, cy, p);
                    heldEnemies.swap(enemies_);
                }
            }
            SDL_Texture* ct = textures_ ? textures_->get("Crate") : nullptr;
            if (ct) {
                const int kind = std::clamp(gz.crateKind, 0, 4);
                const int base = kind <= 2 ? kind * 4 : (kind == 3 ? 0x30 : 0x60) + 4 * std::clamp(gz.crateDamage, 0, 2);
                auto piece = [&](int frame, float wx, float wy) {
                    const SDL_Rect src{(frame % 16) * 16, (frame / 16) * 16, 16, 16};
                    drawTexture(renderer_, ct, &src, worldDst(wx, wy, 16, 16, cx, cy));
                };
                const int w = std::max(1, gz.wTiles), h = std::max(1, gz.hTiles);
                for (int row = 0; row < h; ++row)
                    for (int col = 0; col < w; ++col) {
                        const int rowPart = row == 0 ? 0 : row == h - 1 ? 32 : 16;
                        const int colPart = col == 0 ? 0 : col == w - 1 ? 2 : 1;
                        piece(base + rowPart + colPart, gz.x + col * 16.0f, gz.y + row * 16.0f);
                    }
                if (kind == 1)  // the stem: bottom-centre at (X, Y - 44) for a 3 x 3 crate, i.e. 4 px into the top row
                    piece(base + 3, gz.x + w * 8.0f - 8.0f, gz.y - 12.0f);
            } else if (playing_) noteFallback("MISSING_ART", "EventObject 6065 Crate: no Crate.png in any data folder");
            continue;
        }
        if (gz.type == 6053) {  // editor only: outline of the area
            const WorldDst d = worldDst(gz.left(), gz.top(), gz.width(), gz.height(), cx, cy);
            SDL_Rect box{d.ix, d.iy, d.iw, d.ih};
            SDL_SetRenderDrawColor(renderer_, 255, 255, 0, 200);
            SDL_RenderDrawRect(renderer_, &box);
        }
        // Magnet 6059, Music Block Tuner 6061, On/Off Button 6062: no original art is known (Revival-only / no decomp
        // class), so they look like their palette icon, on their own cell (X - 8 .. X + 8, Y - 16 .. Y, like every
        // event object placed by the editor). They used to draw MapObject frame 0x4B (a 28 px white outline square) or
        // 0x4A (the POW block) at an offset: Anthony's stray white squares.
        // The rest (editor only: Camera Boundary 6053, a pixel-art gizmo whose picture is missing) also show their palette
        // icon; never the 0x4B outline frame.
        if (const PaletteEntry* e = paletteEntry(gz.type); !e || !drawPaletteIcon(e->icon, gz.x - 8.0, gz.y - 16.0, cx, cy)) {
            if (playing_) noteFallback("MISSING_ART", "EventObject " + std::to_string(gz.type) + ": no palette icon in this style");
        }
    }

    // Weather Rain (6039).
    // The original's drops: world-space Effect.sprite frames 0x7a / 0x7b (both lean down-left) moving down-left at their
    // own velocity, and 0x7c / 0x7d splashes on the ground (GizmosBatch4.h RainDrop, LevelViewer::stepRainDrops). In the
    // editor (no play ticks) the drops are stepped here, once a draw.
    if (inBand(ObjBand::Low) && !playing_ && !b3_.weather.rains.empty()) stepRainDrops();
    for (const RainDrop& d : band(b3_.weather.drops, ObjBand::Low)) {
        const SpriteSheet* s = nullptr;
        SDL_Texture* t = nullptr;
        if (sheetWithFrame("Effect", d.frame(), s, t)) {
            drawFrame(s, t, d.frame(), d.x, d.y, cx, cy);
        } else if (!d.splash) {  // no Effect frame in this style: a streak along the drop's own velocity, so it still points the way it falls
            SDL_SetRenderDrawColor(renderer_, 170, 205, 255, 160);
            const int x1 = static_cast<int>(d.x) - cx, y1 = static_cast<int>(d.y) - cy;
            SDL_RenderDrawLine(renderer_, static_cast<int>(x1 - d.vx * 1.5f), static_cast<int>(y1 - d.vy * 1.5f), x1, y1);
        }
    }
}

// Dark cave (ours): Environment 1 "Dark cave" and 6 "Dark cave (less)" (editor enum, confirmed) darken the play view,
// except for a lit disc round Mario and each Light Block (radius 96, confirmed). Strengths and Mario's radius [guess].
// Lighthouse (2) and the other environments are not drawn: the decomp has no lighthouse beam [C].
// A palette icon (the editor's DesignPalette cell, 32 x 32) drawn as a 16 x 16 world picture at (wx, wy). The sheet is
// found like Editor::paletteSheet: DesignPalette<Theme>, then DesignPalette, the style's folders first.
bool LevelViewer::drawPaletteIcon(int icon, double wx, double wy, int cx, int cy) {
    if (icon < 0) return false;
    SDL_Texture* sheet = paletteSheetSource_ ? paletteSheetSource_() : nullptr;
    if (!sheet) {
        std::string key = level_.theme;
        for (const auto& d : styleSpriteDirs_) key += "|" + d;
        if (!paletteTex_ || key != paletteTexKey_) {
            paletteTex_ = std::make_unique<TextureCache>(renderer_);
            std::vector<std::string> dirs = styleSpriteDirs_;
            for (const auto& d : spriteDirs_)
                if (std::find(dirs.begin(), dirs.end(), d) == dirs.end()) dirs.push_back(d);
            paletteTex_->setSearchPaths(dirs);
            paletteTexKey_ = key;
        }
        const std::string themed = "DesignPalette" + level_.theme;
        sheet = !level_.theme.empty() && paletteTex_->exists(themed) ? paletteTex_->get(themed) : paletteTex_->get("DesignPalette");
    }
    if (!sheet) return false;
    const SDL_Rect src{(icon % 16) * 32, (icon / 16) * 32, 32, 32};
    drawTexture(renderer_, sheet, &src, worldDst(wx, wy, 16, 16, cx, cy));
    return true;
}

// The worn helmet, over the player sprite, its anchor on the player frame's "Helmet" sub-position (Demo 2.1 player draw
// FUN_0061ca70: helmet x / y = player x / y + the point, x mirrored when facing left; the point is read by FUN_0061c450
// from the current frame [C]). Per frame, so small / big / crouch / every character have their own spot (MarioSmall
// mostly 0,-8; MarioBig 0,-21; LuigiBig 0,-23), and the same for every helmet type [C]. It used to sit 2 px above the
// box (floating) and behind Mario.
void LevelViewer::drawWornHelmet(int cx, int cy) {
    if (!playerSpriteDrawn_ || b3_.helmetWorn < 0 || b3_.helmetWorn >= static_cast<int>(b3_.helmets.size())) return;
    const ShellHelmet& hm = b3_.helmets[static_cast<size_t>(b3_.helmetWorn)];
    if (!hm.worn() || hm.broken()) return;
    const bool pumpkin = hm.kind() == ShellHelmet::Kind::Pumpkin;
    // Frames base + 0 Right, + 1 Back, + 2 Left, + 3 Front (Demo FUN_006084a0 / FUN_00608780 [C]): the facing side's frame.
    const int fi = (hm.kind() == ShellHelmet::Kind::Spiny ? 4 : pumpkin ? 8 : 0) + (player_.facing() < 0 ? 2 : 0);
    const SpriteSheet* s = nullptr;
    SDL_Texture* t = nullptr;
    if (sheetWithFrame("Helmet", fi, s, t)) drawFrame(s, t, fi, helmetAtX_, helmetAtY_, cx, cy);
}

void LevelViewer::drawDarkness(int cx, int cy) {
    if (!playing_ || scenery_ || !error_.empty()) return;  // the title background stays lit, as before (no Mario to light)
    const int env = level_.raw.value("Environment", 0);
    const int alpha = (env == 1 || env == 2 || env == 6) ? 1 : 0;  // 1 Dark cave, 2 Lighthouse, 6 Dark cave (less): the strength is darknessAlpha()
    if (alpha == 0) return;
    constexpr float kMarioRadius = 80.0f;  // [guess]
    std::vector<LightSource> lights;
    lights.push_back({static_cast<float>(player_.x() - cx), static_cast<float>(player_.y() - player_.height() * 0.5f - cy), kMarioRadius});
    // The eased light radius (LightBlock.h); 2.1's light pass skips a block whose radius is 0 (FUN_005840b0 [C]).
    for (const LightBlock& lb : b3_.lightBlocks)
        if (lb.lightRadius() > 0) lights.push_back({lb.x() - cx, lb.y() - cy, static_cast<float>(lb.lightRadius())});
    // 6040 Pixel Art with Brightness > 0 glows in dark environments (radius in pixels, confirmed from devlog).
    for (const PixelArt& pa : b2_.arts) {
        if (!pa.visible() || pa.brightness() <= 0) continue;
        float w = 16.0f, h = 16.0f;
        for (const PixelArtImage& im : b2_.images)
            if (im.id == pa.id()) { w = static_cast<float>(im.width * pa.drawScale()); h = static_cast<float>(im.height * pa.drawScale()); break; }
        lights.push_back({pa.x() + w * 0.5f - cx, pa.y() + h * 0.5f - cy, static_cast<float>(pa.brightness())});
    }
    const ScreenLayout& s = screenLayout();
    SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(renderer_, 0, 0, 0, static_cast<Uint8>(darknessAlpha(env, lights.size(), tick_)));
    for (int y = 0; y < s.worldH; ++y)
        for (const auto& [x0, x1] : darkSpans(y, s.worldW, lights)) {
            const SDL_Rect r{x0, y, x1 - x0, 1};
            SDL_RenderFillRect(renderer_, &r);
        }
}

}  // namespace mvr
