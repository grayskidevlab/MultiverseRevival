// Bubble Flower (power state 0x17, Demo 2.1 only): Run blows a bubble that catches an enemy and turns it into a coin.
// The rules and their addresses are in game/objects/Bubble.h; this file wires them into play.
#include "game/states/LevelViewer.h"
#include <algorithm>
#include <cmath>
#include <SDL.h>
#include "engine/audio/Audio.h"
#include "engine/platform/Screen.h"
#include "game/profile/Stats.h"

namespace mvr {

namespace {
constexpr int T = 16;

// Bubble class +0x46c, Demo 2.1 [C]: EnemyObjectBase answers yes (@00478e10, its +0x7c flag is 0 for a live enemy [I]),
// PiranhaPlant too except type 0xbcc (@0046ce70); Spiny, TurtleShell, Thwomp, Bowser... answer no (@0044e200). Our kinds:
// Goomba, Koopas and Buzzy while walking (a resting / sliding shell is the TurtleShell class: no), Bullet Bill, Piranha
// but the Muncher (Demo 0xbcc = our 3020). Spike Top is not a Demo class: like the Spiny (no) [I].
bool bubbleCatches(const Enemy& e) {
    if (e.isShell()) return false;
    switch (e.kind()) {
        case Enemy::Kind::Goomba: case Enemy::Kind::GreenKoopa: case Enemy::Kind::RedKoopa: case Enemy::Kind::Buzzy:
        case Enemy::Kind::BulletBill: return true;
        case Enemy::Kind::Piranha: return e.type() != 3020;
        default: return false;
    }
}
}  // namespace

// YoshiFire 0xfa5 (Demo 2.1) [C]: factory FUN_0044ca60 case 0xfa5 sets vx 1.0, vy 0, state 4; the spit (FUN_005091f0) makes
// one at the mouth and, when the rider's power state is 4 (Fire Mario), two more with shot params vx 1.0 / vy +0.4 and -0.4;
// spit state 0x69 (FUN_00454690) then sets the speed: 1.5 forward, 1.25 for the two with a vertical speed. The state-4 tick
// (FUN_00454770) only steers vy toward a target height that the spit never sets, so they fly straight; off screen ends them
// (vtable 0x3a4 / 0x3a8). An enemy touched gets attack kind 4 (FUN_004547c0 -> vtable 0x3f8(4), message 0x4a) and the fire flies
// on through it. Frames: Bullet.sprite 0xc + (t & 7) / 4 (FUN_00455350), anchored at the frame's offset.
// Demo 2.1 wins here (it has the behaviour; Demo 2.1 is the base). v7.8 differs: its spit FUN_005a7240 always makes ONE
// YoshiFire (FUN_005a7bf0 converts 0xbbc / 0xbbd / 0xbbf / 0xfa1 / 0xfa2, then a single FUN_00556f80, no rider check), vx 1.5
// (YoshiFire::vfunction53 @00436230).
void LevelViewer::spitYoshiFire(float x, float y, int dir, bool riderFire) {
    const float d = dir < 0 ? -1.0f : 1.0f;
    yoshiFires_.push_back({x, y, 1.5f * d, 0.0f});
    if (riderFire) {
        yoshiFires_.push_back({x, y, 1.25f * d, 0.4f});
        yoshiFires_.push_back({x, y, 1.25f * d, -0.4f});
    }
}

void LevelViewer::updateYoshiFires() {
    if (yoshiFires_.empty()) return;
    const float right = camX_ + screenLayout().worldW, bottom = camY_ + screenLayout().worldH;
    for (YoshiFireShot& f : yoshiFires_) {
        f.x += f.vx;
        f.y += f.vy;
        ++f.t;
        if (f.x < camX_ - T || f.x > right + T || f.y < camY_ - 2 * T || f.y > bottom + 2 * T) { f.alive = false; continue; }
        for (Enemy& e : enemies_) {  // attack kind 4: every kind here takes it [I], the fire goes on [C]
            if (e.state() == Enemy::State::Gone || e.state() == Enemy::State::KnockedAway || e.state() == Enemy::State::Squashed) continue;
            if (e.bubbled() || e.held()) continue;
            if (e.kind() == Enemy::Kind::Piranha && !e.harmful()) continue;
            // The fire's 16 x 16 frame hangs above (x, y) (offset 8, 16); its middle is 8 px up.
            if (std::fabs(e.x() - f.x) < e.halfWidth() + 6.0f && f.y - 8.0f > e.y() - e.height() - 6.0f && f.y - 8.0f < e.y() + 6.0f) {
                e.knockAway(f.x);
                awardKill(200);
                playSE("Kicked");
            }
        }
    }
    yoshiFires_.erase(std::remove_if(yoshiFires_.begin(), yoshiFires_.end(), [](const YoshiFireShot& f) { return !f.alive; }),
                      yoshiFires_.end());
}

void LevelViewer::updateBubbles(bool runPressed) {
    updateYoshiFires();
    if (bubbleHeat_ > 0) --bubbleHeat_;  // FUN_005d2330: -1 a tick
    if (form_ == powerup::Form::Bubble && runPressed && bubbleHeat_ <= Bubble::kHeatLimit && dyingTicks_ == 0 && !yoshiMounted()) {
        const int dir = player_.facing();
        // Start point: in front of Mario, the grown bubble's bottom just above his feet (vfunctions 0x518 / 0x660 give it;
        // not decoded) [I].
        bubbles_.push_back({Bubble(player_.x() + dir * 10.0f, player_.y() - 8.0f, dir, player_.vx()), -1});
        bubbleHeat_ += Bubble::kHeatPerShot;
        throwTicks_ = Bubble::kThrowPose;
        playSE("BubbleBlow");
    }
    if (bubbles_.empty()) return;

    auto solid = [this](float x, float y) {
        if (x < 0 || y < 0) return false;
        return collisionAt(static_cast<int>(x) / T, static_cast<int>(y) / T) == TileCollision::Solid;
    };
    const float right = camX_ + screenLayout().worldW, bottom = level_.heightTiles * static_cast<float>(T);
    float hl, ht, hr;
    hurtBox(hl, ht, hr);
    const float py = player_.y();
    for (BubbleShot& s : bubbles_) {
        Bubble& b = s.b;
        b.tick(bubbleRand(), bubbleRand(), solid);
        if (!b.popping() && (b.x() < camX_ - 2 * T || b.x() > right + 2 * T || b.y() < camY_ - 4 * T || b.y() > bottom + T)) {
            if (s.enemy >= 0 && s.enemy < static_cast<int>(enemies_.size())) enemies_[s.enemy].remove();
            s.enemy = -1;
            b.pop();
            continue;
        }
        Enemy* inside = s.enemy >= 0 && s.enemy < static_cast<int>(enemies_.size()) ? &enemies_[s.enemy] : nullptr;
        if (inside && (!inside->bubbled() || inside->state() == Enemy::State::Gone)) { inside = nullptr; s.enemy = -1; }
        // The enemy inside rides at the bubble's centre (FUN_0045f2c0 copies the bubble's x / y to it) [C]; its feet
        // a little under the centre so it sits in the circle [I].
        if (inside) inside->bubbleAt(b.cx(), b.cy() + inside->height() * 0.5f);
        // 20 ticks after the catch: the enemy is gone, a coin is inside (FUN_0045f410) [C].
        if (b.takeCoinNow() && inside) {
            inside->setBubbled(false);
            inside->remove();
            s.enemy = -1;
            inside = nullptr;
        }
        if (b.payNow()) {
            if (b.content() == Bubble::Content::Coin) {  // the coin is Mario's, wherever he is (player vtable +0x36c) [C]
                ++coins_;
                ++cc_.coins;
                creditShopCoin();
                score_ += 200;
                playSE("Coin");
                if (coins_ >= 100) { coins_ -= 100; ++lives_; playSE("1UP"); }
                spawnEffect(FxKind::Twinkle, b.cx(), b.cy());  // EffectCoin 0x138a [C class]; our twinkle stands in [I]
            } else if (inside) {  // still an enemy: let go (state 0x29) [C]
                inside->setBubbled(false);
                s.enemy = -1;
            }
        }
        if (b.popping()) continue;
        // Catch / pop on enemies while empty (FUN_0045fd90) [C].
        if (b.empty()) {
            for (Enemy& e : enemies_) {
                if (e.state() == Enemy::State::Gone || e.state() == Enemy::State::KnockedAway || e.state() == Enemy::State::Squashed) continue;
                if (e.bubbled() || e.held() || !e.active()) continue;
                if (e.kind() == Enemy::Kind::Piranha && !e.harmful()) continue;  // hidden in its pipe
                const float r = b.radius();
                if (e.x() + e.halfWidth() < b.cx() - r || e.x() - e.halfWidth() > b.cx() + r) continue;
                if (e.y() < b.cy() - r || e.y() - e.height() > b.cy() + r) continue;
                if (bubbleCatches(e)) {
                    e.setBubbled(true);
                    s.enemy = static_cast<int>(&e - enemies_.data());
                    b.catchEnemy();
                    e.bubbleAt(b.cx(), b.cy() + e.height() * 0.5f);
                } else {
                    b.pop();
                }
                break;
            }
        }
        if (b.popping()) continue;
        // Mario (FUN_0045f1b0: an armed bubble touching the player pops) [C call; group 2 = Mario I]. Landing on it from
        // above while falling bounces him off it like a stomp [I].
        if (b.armed() && dyingTicks_ == 0) {
            const float r = b.radius();
            if (hr > b.cx() - r && hl < b.cx() + r && py > b.cy() - r && ht < b.cy() + r) {
                if (player_.vy() > 0 && prevPY_ <= b.cy()) player_.bounce(input_.jump);
                b.pop();
            }
        }
    }
    // Every pop that began this tick (age, wall, enemy, Mario, off screen): "BubblePop" at its tick 0 [C].
    for (BubbleShot& s : bubbles_)
        if (s.b.takePopStart()) playSE("BubblePop");
    bubbles_.erase(std::remove_if(bubbles_.begin(), bubbles_.end(), [](const BubbleShot& s) { return s.b.done(); }), bubbles_.end());
}

// Effect.sprite frames 0x9b..0xa1 (Bubble.h); a coin inside is drawn with Item.sprite's coin frames [I: ThrownCoin frames].
void LevelViewer::drawBubbles(int cx, int cy) {
    if (!yoshiFires_.empty())
        if (const SpriteSheet* bullets = objectSheet("Bullet"))
            if (SDL_Texture* btex = textures_->get(bullets->image))
                for (const YoshiFireShot& f : yoshiFires_) {
                    const int fi = 0xc + (f.t & 7) / 4;
                    if (fi >= static_cast<int>(bullets->frames.size())) continue;
                    const SpriteFrame& fr = bullets->frames[fi];
                    SDL_Rect src{fr.x, fr.y, fr.w, fr.h};
                    const bool flip = f.vx < 0;
                    drawTextureEx(renderer_, btex, &src, worldDst(f.x - (flip ? fr.w - fr.ox : fr.ox), f.y - fr.oy, fr.w, fr.h, cx, cy), 0,
                                  flip ? static_cast<int>(SDL_FLIP_HORIZONTAL) : 0);
                }
    if (bubbles_.empty()) return;
    for (const BubbleShot& s : bubbles_) {
        const Bubble& b = s.b;
        if (b.content() == Bubble::Content::Coin && !b.popping()) {
            if (const SpriteSheet* items = objectSheet("Item"))
                if (SDL_Texture* itex = themedTexture("Item", items)) {
                    static const int spin[] = {1, 13, 14, 13};
                    const int fi = spin[(tick_ / 4) % 4];
                    if (fi < static_cast<int>(items->frames.size())) {
                        const SpriteFrame& f = items->frames[fi];
                        SDL_Rect src{f.x, f.y, f.w, f.h};
                        drawTexture(renderer_, itex, &src, worldDst(b.cx() - f.w / 2.0f, b.cy() - f.h / 2.0f, f.w, f.h, cx, cy));
                    }
                }
        }
        const SpriteSheet* fx = nullptr;
        SDL_Texture* tex = nullptr;
        const int fi = b.frame();
        if (!sheetWithFrame("Effect", fi, fx, tex)) continue;
        const SpriteFrame& f = fx->frames[fi];
        SDL_Rect src{f.x, f.y, f.w, f.h};
        drawTexture(renderer_, tex, &src, worldDst(b.x() - f.ox, b.y() - f.oy, f.w, f.h, cx, cy));
    }
}

}  // namespace mvr
