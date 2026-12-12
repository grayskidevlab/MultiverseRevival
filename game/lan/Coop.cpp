#include "game/lan/Platform.h"
#if MVR_LAN
#include "game/lan/Coop.h"
#include "game/states/GameConfig.h"
#include "game/profile/Stats.h"
#include "game/states/LevelViewer.h"
#include "game/levels/ClearReplay.h"
#include "game/levels/LevelCode.h"
#include "engine/assets/LevelWriter.h"
#include "engine/platform/GamePad.h"
#include "engine/platform/Screen.h"
#include "engine/ui/Kit.h"
#include <algorithm>
#include <cmath>

namespace mvr::lan {
namespace {
using namespace kit;
constexpr Argb white = 0xfff6f9ff, muted = 0xffb5c7df, gold = 0xffffd659, blue = 0xff72dcff;
void line(SDL_Renderer* r, const std::string& s, float x, float top, float w, float size,
          Argb ink, Weight weight = Weight::Regular) {
    text(r, fit(s, size, std::max(w, 1.f), weight), x, top, size, ink, Align::Left, weight);
}
}

void Coop::resetDisplay() {
    if (image) SDL_DestroyTexture(image);
    image = nullptr;
    imageW = imageH = 0;
}
void Coop::shutdown() {
    audio.stop();
    resetDisplay();
    net.close();
}
void Coop::notify(std::string value) {
    notice = std::move(value);
    hintUntil = SDL_GetTicks64() + 3500;
}
void Coop::open(std::string name, bool canJoin) {
    if (active()) return;
    localName = std::move(name);
    canBrowse = canJoin;
    held = {};
    menu = true;
    selected = first = 0;
    hits = {};
    notice.clear();
    if (!hosting() && canBrowse && !net.browse()) notify(net.status());
}
void Coop::show(Panel page) {
    held = {};
    panel = page;
    selected = first = 0;
    hits = {};
    notice.clear();
}
// Keep two --pad-script walks in sync even when the two renderers run at different speeds.
const char* Coop::scriptScreen() const {
    if (panel == Panel::Pause) return "LanPause";
    if (panel == Panel::Finish) return "LanFinish";
    if (panel == Panel::Results) return net.votes() ? "LanVoted" : "LanResults";
    if (spectating) return "LanSpectate";
    if (menu) return net.rooms().empty() ? "LanMenu" : "LanRooms";
    if (net.playing()) return net.finished() ? "LanRunner" : "LanPlay";
    return "";
}
void Coop::pause() {
    show(Panel::Pause);
}
void Coop::leaveGame() {
    const bool results = panel == Panel::Results;
    show(Panel::None);
    spectating = false;
    seenFinish = 0;
    audio.stop();
    if (hosting()) {
        net.close();
        published = false;
        // At results, release the game's pending clear instead of forfeiting it.
        leave = !results;
        notify("LAN game closed");
    } else {
        net.kick();
        resetDisplay();
        menu = true;
        wasJoined = false;
        notify("Left the game");
    }
}
void Coop::back() {
    if (panel == Panel::Results) return; // require an explicit Replay or Leave
    if (panel == Panel::Pause || panel == Panel::Finish) { select(0); return; }
    if (spectating) { show(Panel::Finish); return; }
    if (net.joining()) {
        if (net.connected()) pause();
        else leaveGame();
        return;
    }
    held = {};
    notice.clear();
    menu = false;
    if (!hosting()) net.close();
}
void Coop::select(int index) {
    if (panel != Panel::None) {
        if (index == 1) leaveGame();
        else if (index == 0) {
            if (panel == Panel::Results) net.replay();
            else {
                spectating = panel == Panel::Finish;
                show(Panel::None);
            }
        }
        return;
    }
    if (net.joining() || spectating) return;
    if (index == -1) { back(); return; }
    if (index == 0) {
        if (hosting()) {
            net.close();
            published = false;
            if (canBrowse) net.browse();
            notify("Hosting stopped");
        } else {
            if (!net.host(localName)) { notify(net.status()); return; }
            published = false;
            notify("Hosting on. Start or resume a level.");
            menu = false;
        }
    } else if (hosting()) {
        if (net.connected()) net.kick();
    } else if (canBrowse && index <= int(net.rooms().size())) {
        Room room = net.rooms()[index - 1];
        if (room.full) { notify("This game already has two players"); return; }
        if (net.join(room, localName)) {
            menu = false;
            wasJoined = true;
            held = {};
            resetDisplay();
            notice.clear();
        } else notify("Cannot join this game");
    }
}
void Coop::navigate(int delta) {
    int last = panel != Panel::None ? 1 : hosting() ? int(net.connected()) : int(net.rooms().size());
    selected = std::clamp(selected + delta, 0, last);
    first = std::clamp(first, std::max(0, selected - 3), std::max(0, selected - 1));
}
void Coop::button(int action, bool down) {
    switch (action) {
    case GameConfig::kLeft: held.left = down; break;
    case GameConfig::kRight: held.right = down; break;
    case GameConfig::kDown: held.down = down; break;
    case GameConfig::kUp: held.up = down; break;
    case GameConfig::kRun: held.run = down; break;
    case GameConfig::kJump: held.jump = down; break;
    default: break;
    }
}
void Coop::pad(int action, bool down, int b) {
    using namespace mvr::PadButton;
    if (down && (b == Back || b == Start) && !menu) { back(); return; }
    if (panel == Panel::None && !menu) {
        if (!spectating) button(action, down);
        return;
    }
    if (!down) return;
    if (b == DpadUp || b == DpadLeft) navigate(-1);
    if (b == DpadDown || b == DpadRight) navigate(1);
    if (b == A) select(selected);
    if (b == B || b == Back) back();
}
void Coop::event(const SDL_Event& e, const GameConfig& config) {
    if (e.type == SDL_WINDOWEVENT && e.window.event == SDL_WINDOWEVENT_FOCUS_LOST) held = {};
    if (e.type == SDL_KEYDOWN || e.type == SDL_KEYUP) {
        const bool down = e.type == SDL_KEYDOWN;
        SDL_Keycode k = e.key.keysym.sym;
        if (down && !e.key.repeat && (k == SDLK_ESCAPE || k == SDLK_F9)) { back(); return; }
        if (net.joining() && down && !e.key.repeat && k == SDLK_F6) { saveCopy = true; return; }
        if (panel == Panel::None && !menu) {
            if (spectating) return;
            int action = config.actionForKey(k);
            if (action == GameConfig::kPause && down && !e.key.repeat) { back(); return; }
            if (action < 0 && k == SDLK_SPACE) action = GameConfig::kJump;
            if (action < 0 && (k == SDLK_LSHIFT || k == SDLK_RSHIFT)) action = GameConfig::kRun;
            button(action, down);
        } else if (down) {
            if (k == SDLK_UP || k == SDLK_LEFT) navigate(-1);
            if (k == SDLK_DOWN || k == SDLK_RIGHT) navigate(1);
            if (!e.key.repeat && (k == SDLK_RETURN || k == SDLK_KP_ENTER || k == SDLK_SPACE)) select(selected);
        }
    }
    if (!menu && panel == Panel::None) return;
    if (e.type == SDL_MOUSEWHEEL) navigate(e.wheel.y > 0 ? -1 : 1);
    if (e.type != SDL_MOUSEBUTTONDOWN && e.type != SDL_MOUSEMOTION) return;
    bool click = e.type == SDL_MOUSEBUTTONDOWN;
    if (click && e.button.button != SDL_BUTTON_LEFT) return;
    SDL_FPoint point{(click ? e.button.x : e.motion.x) / scale, (click ? e.button.y : e.motion.y) / scale};
    for (int i = 0; i < int(hits.size()); ++i) {
        if (!SDL_PointInFRect(&point, &hits[i])) continue;
        int index = i == 4 ? -1 : i == 0 ? 0 : i + first;
        if (index >= 0) selected = index;
        if (click) select(index);
        break;
    }
}

void Coop::tick(LevelViewer& v, bool live, const std::string& name, const std::string& saveDir, int volume) {
    if (!hosting()) {
        v.setPartner(false);
        wasPlaying = false;
        if (!active()) { audio.stop(); return; }
    }
    if (hosting()) {
        if (net.connected()) net.awardCoins(v.takeGuestCoins());
        if (live && !menu && panel != Panel::Pause) {
            if (!published || generation != v.levelGeneration() || location != v.currentFile()) {
                generation = v.levelGeneration();
                location = v.currentFile();
                published = true;
                localName = name;
                Stage level;
                level.title = v.worldTitle();
                if (level.title.empty()) level.title = "Untitled level";
                level.details = v.styleName() + "  /  " + v.level().theme + "  /  " +
                                std::to_string(v.level().widthTiles) + " x " + std::to_string(v.level().heightTiles) + " tiles";
                try { level.code = encodeLevelCode(encodeBJson(v.documentForSave()), 1); }
                catch (const std::exception&) { level.code.clear(); }
                if (level.code.empty() || level.code.size() > kMaxLevelCodeChars) {
                    notify("Level too large or unreadable. Hosting stopped.");
                    // Never advertise a previous stage if this one cannot be encoded.
                    audio.stop();
                    net.close();
                    v.setPartner(false);
                    return;
                }
                net.publish(std::move(level));
            }
            net.pause(false);
            net.setFinished(v.lanFinished());
        } else net.pause(true);
    } else if (net.joining()) net.input(panel == Panel::None && !spectating ? inputMask(held) : 0);
    audio.tick(net, volume);
    net.poll();
    // Only new awards for this connection. Lifetime totals and purchases never cross the LAN.
    if (const auto earned = net.takeCoins()) stats::bump(stats::Coins, int(earned));
    if (hosting()) {
        if (net.connected() != wasPlaying) {
            notify(net.connected() ? net.peerName() + " joined" : "Guest left");
            wasPlaying = net.connected();
        }
        if (!net.connected()) v.setPartner(false);
        else if (live) {
            v.setPartner(true, inputFromMask(net.buttons()));
            if (net.replayReady() && v.lanFinished() == 3) {
                v.replayLan();
                net.setFinished(0);
                notify("Both players chose Replay");
            }
        } else if (!v.playing() || !seenFinish) v.setPartner(false);
    } else if (wasJoined && !net.joining()) {
        wasJoined = false;
        menu = true;
        selected = first = 0;
        held = {};
        resetDisplay();
        notify("Host left or connection lost");
    }
    if (net.finished() != seenFinish || (!net.connected() && panel != Panel::None)) {
        seenFinish = net.finished();
        spectating = false;
        if (seenFinish == 3) show(Panel::Results);
        else if (seenFinish == (hosting() ? 1 : 2)) show(Panel::Finish);
        else if (panel != Panel::Pause || !net.connected()) {
            panel = Panel::None;
            held = {};
            hits = {};
            if (seenFinish) notify(net.peerName() + " finished");
        }
    }
    if (saveCopy) {
        saveCopy = false;
        if (net.playing() && !hosting()) {
            const auto result = saveDecodedLevel(decodeLevelCode(net.stage().code), saveDir);
            notify(result.ok ? "Saved a copy in My levels" : result.error);
        }
    }
    if (menu) navigate(0);
}

void Coop::capture(SDL_Renderer* r, const LevelViewer& v) {
    using namespace kit;
    if (!net.playing() || !hosting() || menu || panel == Panel::Pause) return;
    const auto& view = screenLayout();
    int w, h;
    if (SDL_GetRendererOutputSize(r, &w, &h) || view.worldW <= 0 || view.worldH <= 0) return;
    // Only the game's stage rectangle, before pause screens, notifications or other overlays.
    SDL_Rect rect{view.worldX, view.worldY, view.screenW, view.screenH};
    if (rect.w < 1 || rect.h < 1 || rect.x < 0 || rect.y < 0 || rect.x + rect.w > w || rect.y + rect.h > h) return;
    loadFonts(r);
    const auto cv = begin(r);
    auto tag = [&](const Player& p, std::string who, Argb ink, bool lift) {
        float x = (rect.x + (p.x() - v.cameraX()) * rect.w / view.worldW) / cv.scale;
        float y = (rect.y + (p.y() - p.height() - v.cameraY()) * rect.h / view.worldH) / cv.scale - 15;
        if (lift) y -= 13;
        who = fit(who, 6.6f, 100, Weight::Bold);
        float width = textW(who, 6.6f, Weight::Bold) + 10;
        x = std::clamp(x, width / 2, std::max(width / 2, cv.w - width / 2));
        y = std::clamp(y, 2.f, cv.h - 15);
        roundFill(r, {x - width / 2, y, width, 12}, 4, 0xec0d182a);
        roundFrame(r, {x - width / 2, y, width, 12}, 4, .65f, ink);
        textMid(r, who, x, y, 12, 6.6f, ink, Align::Center, Weight::Bold);
    };
    const bool guestLeads = v.lanFinished() == 1;
    tag(v.player(), guestLeads ? "2  " + net.peerName() : "1  " + localName, guestLeads ? blue : gold, false);
    if (const auto* buddy = v.partner())
        tag(*buddy, "2  " + net.peerName(), blue,
            std::abs(buddy->x() - v.playerX()) < 78 && std::abs(buddy->y() - v.playerY()) < 20);
    end(r);
    if (!net.wantsFrame() || int64_t(rect.w) * rect.h > 16777216) return;
    source.resize(size_t(rect.w) * rect.h);
    if (SDL_RenderReadPixels(r, &rect, SDL_PIXELFORMAT_ARGB8888, source.data(), rect.w * 4) != 0) return;
    const double ratio = std::min({1., 640. / rect.w, 360. / rect.h});
    frame.w = std::max(1, int(std::round(rect.w * ratio)));
    frame.h = std::max(1, int(std::round(rect.h * ratio)));
    frame.pixels.resize(frame.w * frame.h);
    for (int y = 0; y < frame.h; ++y) {
        const uint32_t* row = source.data() + ((2 * y + 1) * rect.h / (2 * frame.h)) * rect.w;
        for (int x = 0; x < frame.w; ++x) {
            const uint32_t c = row[(2 * x + 1) * rect.w / (2 * frame.w)];
            frame.pixels[y * frame.w + x] = uint16_t(((c >> 8) & 0xf800) | ((c >> 5) & 0x7e0) | ((c >> 3) & 31));
        }
    }
    net.sendFrame(frame);
}

void Coop::draw(SDL_Renderer* r) {
    using namespace kit;
    const bool toast = !notice.empty() && SDL_GetTicks64() < hintUntil;
    if (!active() && !toast) return;
    loadFonts(r);
    if (net.joining()) {
        SDL_SetRenderDrawColor(r, 8, 15, 30, 255);
        SDL_RenderClear(r);
        if (net.takeFrame(frame)) {
            if (imageW != frame.w || imageH != frame.h) {
                resetDisplay();
                image = SDL_CreateTexture(r, SDL_PIXELFORMAT_RGB565, SDL_TEXTUREACCESS_STREAMING, frame.w, frame.h);
                if (image) { imageW = frame.w; imageH = frame.h; }
            }
            if (image) SDL_UpdateTexture(image, nullptr, frame.pixels.data(), frame.w * 2);
        }
        if (image && net.playing()) {
            int w, h;
            SDL_GetRendererOutputSize(r, &w, &h);
            const double ratio = std::min(double(w) / imageW, double(h) / imageH);
            SDL_Rect dst{0, 0, int(imageW * ratio), int(imageH * ratio)};
            dst.x = (w - dst.w) / 2;
            dst.y = (h - dst.h) / 2;
            SDL_RenderCopy(r, image, nullptr, &dst);
        }
    }
    Canvas cv = begin(r);
    scale = cv.scale / screenLayout().uiScale; // input passed through Window::toUi, including Retina displays
    const float mid = cv.w / 2, center = cv.h / 2;
    if (panel != Panel::None) {
        hits = {};
        const bool results = panel == Panel::Results;
        const bool paused = panel == Panel::Pause;
        const float w = std::min(304.f, cv.w - 16), x = mid - w/2, y = center - 55;
        const bool voted = (net.votes() & (hosting() ? 1 : 2)) != 0;
        const int votes = (net.votes() & 1) + ((net.votes() >> 1) & 1);
        const std::string title = paused ? (hosting() ? "LAN game paused" : "LAN game") : results ? "Level complete!" : "You finished!";
        const std::string sub = paused ? (hosting() ? "Leaving closes the game for both players." : "The host keeps playing while this menu is open.") :
            results ? std::to_string(votes) + " / 2 voted to replay" : net.peerName() + " is still playing.";
        fill(r, {0, 0, cv.w, cv.h}, 0x86030918);
        roundFill(r, {x, y, w, 110}, 9, 0xff16263e);
        roundFrame(r, {x, y, w, 110}, 9, .8f, 0xff455a77);
        textMid(r, title, mid, y+8, 19, 12, gold, Align::Center, Weight::Heavy);
        textMid(r, fit(sub, 8, w-16), mid, y+29, 14, 8, white, Align::Center);
        for (int i = 0; i < 2; ++i) {
            const bool lit = selected == i;
            const float bw = (w-32)/2;
            FRect b{x+12+i*(bw+8), y+53, bw, 28};
            hits[i] = {b.x, b.y, b.w, b.h};
            roundFill(r, b, 5, lit ? 0xff215579 : 0xff293c58);
            if (lit) roundFrame(r, b, 5, 1, blue);
            const char* label = i ? "Leave LAN game" : paused ? "Resume" : results ? (voted ? "Voted" : "Replay") : "Spectate";
            textMid(r, label, b.cx(), b.y, b.h, 8.3f, white, Align::Center, Weight::Bold);
        }
        const char* tip = results ? "Replay starts when both players agree." :
            paused && hosting() ? "Esc   Resume" :
            hosting() ? "Leaving sends your guest back to LAN games." : "F6   Save a copy of this level";
        textMid(r, fit(tip, 7, w-16), mid, y+87, 12, 7, muted, Align::Center);
    } else if (menu) {
        hits = {};
        fill(r, {0, 0, cv.w, cv.h}, 0xef091223);
        const float w = std::min(418.f, cv.w - 16), x = mid - w / 2, y = center - 112;
        roundFill(r, {x, y, w, 224}, 9, 0xff16263e);
        roundFrame(r, {x, y, w, 224}, 9, .8f, 0xff455a77);
        line(r, "LAN games", x + 12, y + 8, w - 85, 13, white, Weight::Heavy);
        hits[4] = {x + w - 62, y + 7, 52, 17};
        roundFill(r, {x+w-62, y+7, 52, 17}, 6, 0xff314561);
        textMid(r, "Back", x + w - 36, y+7, 17, 7, white, Align::Center, Weight::Bold);
        line(r, "Two players   /   Shared screen   /   " + localName, x + 12, y+25, w-24, 6.6f, muted);
        auto row = [&](int i, float top, const std::string& title, const std::string& sub,
                       const std::string& label, bool lit) {
            float width = w - 20;
            FRect b{x + 10, top, width, 32};
            hits[i] = {b.x, b.y, b.w, b.h};
            roundFill(r, b, 5, lit ? 0xff214e76 : 0xff22354f);
            if (lit) roundFrame(r, b, 5, 1, blue);
            line(r, title, b.x + 8, top + 4, width - 90, 8, white, Weight::Bold);
            line(r, sub, b.x + 8, top + 17, width - 88, 6.4f, muted);
            textMid(r, label, b.r()-8, top, 32, 7.2f, lit ? gold : blue, Align::Right, Weight::Bold);
        };
        row(0, y+38, "LAN multiplayer", hosting() ? "Hosting until you turn it off or exit the game." :
            "Share your current level with one nearby player.", hosting() ? "Stop hosting" : "Enable host", selected == 0);
        line(r, hosting() ? "YOUR GAME" : "ON THIS NETWORK", x+12, y+76, w-24, 6.6f, blue, Weight::Bold);
        if (hosting() && net.connected()) {
            row(1, y+89, net.peerName(), net.stage().title, "Disconnect", selected == 1);
        } else if (hosting() || !canBrowse || net.rooms().empty()) {
            const char* prompt = hosting() ? "Ready for a guest" : canBrowse ? "Looking for games..." : "Resume your level to host";
            const char* tip = hosting() ? "Guests can join while you play a level." :
                canBrowse ? "On the other PC, enable hosting and play a level on the same Wi-Fi." :
                            "Join from the title screen or Levels after leaving this stage.";
            textMid(r, prompt, mid, y+107, 16, 10, white, Align::Center, Weight::Bold);
            textMid(r, fit(tip, 7, w-28), mid, y+126, 13, 7, muted, Align::Center);
        } else {
            for (int i = 0; i < 3 && first+i < int(net.rooms().size()); ++i) {
                const auto& room = net.rooms()[first+i];
                row(i+1, y+88+i*35, room.host + "  /  " + room.title, room.details + "  /  " + room.address,
                    room.full ? "Full  2/2" : "Join  1/2", selected == first+i+1);
            }
        }
        line(r, toast ? notice : "Trusted Wi-Fi only. Joining downloads the level and shares your player name.",
             x+12, y+195, w-24, 6.6f, toast ? gold : muted);
        line(r, "Up / Down   Select      Enter   Confirm      Esc   Back      F9   LAN games", x+12, y+208, w-24, 6.3f, blue);
    } else {
        if (net.joining() && (!image || !net.playing())) {
            textMid(r, !net.connected() ? "Joining..." : net.playing() ? "Loading level..." : "Waiting for the host",
                    mid, center-12, 24, 12, white, Align::Center, Weight::Bold);
        }
        if (net.joining() || spectating || toast) {
            const std::string tip = toast ? notice : spectating ? "Watching " + net.peerName() + "   /   Esc  Options"
                : "LAN   /   F6  Save level copy   /   Esc  Pause";
            const float w = std::min(textW(tip, 6.5f, Weight::Bold) + 15, cv.w - 8);
            roundFill(r, {mid-w/2, cv.h-17, w, 13}, 5, 0xde0b1b32);
            textMid(r, fit(tip, 6.5f, w-6, Weight::Bold), mid, cv.h-17, 13, 6.5f, white, Align::Center, Weight::Bold);
        }
    }
    end(r);
}
} // namespace mvr::lan
#endif
