// From the repository root: build/mvr_lan_tests. No pack, second PC or network access required.
#define SDL_MAIN_HANDLED
#include <SDL.h>
#include "game/lan/Session.h"
#include "game/levels/ClearReplay.h"
#include "game/levels/LevelCode.h"
#include "game/states/LevelViewer.h"
#include "game/profile/Stats.h"
#include <cstdio>
#include <stdexcept>

using namespace mvr;
using namespace mvr::lan;

namespace {
void require(bool condition, const char* description) {
    if (!condition) throw std::runtime_error(description);
    std::printf("  PASS  %s\n", description);
}

void simulate(SDL_Renderer* renderer, uint8_t buttons) {
    LevelViewer world(renderer, {"data/ours"});
    world.newLevel("LAN test", false);
    world.setItemAt(10, 12, 2001); // free coin three tiles to the right
    world.startPlaytest(120, 208);
    for (int i = 0; i < 10; ++i) world.tick();
    require(!world.partner(), "a local game has one player");
    const float x = world.playerX();
    const int coins = world.coins();
    world.setPartner(true, inputFromMask(buttons));
    for (int i = 0; i < 50 && world.coins() == coins; ++i) world.tick();
    require(world.partner() && world.partner()->x() > x + 20 && world.playerX() == x,
            "remote input moves only the guest");
    require(world.coins() == coins + 1, "guest collects a shared coin");
    PlayerInput jump{};
    jump.jump = true;
    world.setPartner(true, jump);
    for (int i = 0; i < 5; ++i) world.tick();
    require(world.partner()->y() < world.playerY() - 4, "guest independently jumps");
    world.setPartner(false);
    world.tick();
    require(!world.partner() && world.coins() == coins + 1, "guest leaves without resetting the stage");

    world.newLevel("Doors", false);
    world.levelData()["EventObject"] = nlohmann::json::array({
        {{"Type", 6023}, {"X", 100.0}, {"Y", 208.0}, {"PairIndex", 1}},
        {{"Type", 6023}, {"X", 300.0}, {"Y", 208.0}, {"PairIndex", 1}}});
    world.objectsChanged();
    world.startPlaytest(100, 208);
    world.setPartner(true);
    world.setTestInput({});
    world.tick();
    PlayerInput up{};
    up.up = true;
    world.setTestInput(up);
    world.tick();
    world.tick();
    require(world.playerX() == 300 && world.partner() && world.partner()->x() == 300,
            "a same-room door moves both players");
}

void finishAndReplay(SDL_Renderer* renderer, bool guestFirst) {
    LevelViewer world(renderer, {"data/ours"});
    world.newLevel("Race", false);
    world.levelData()["EventObject"] = nlohmann::json::array({
        {{"Type", 6001}, {"X", 200}, {"Y", 208}},
        {{"Type", 6002}, {"X", 240}, {"Y", 208}}});
    world.applySettings();
    world.setItemAt(10, 12, 2037); // 10-coin on the way to the flag
    world.startPlaytest(120, 208);
    PlayerInput right{};
    right.right = true;
    const auto balance = stats::get(stats::Coins);
    world.setPartner(true);
    world.tick();
    world.setPartner(true, guestFirst ? right : PlayerInput{});
    world.setTestInput(guestFirst ? PlayerInput{} : right);
    for (int i = 0; i < 120 && !world.lanFinished(); ++i) world.tick();
    require(world.lanFinished() == (guestFirst ? 2 : 1), guestFirst ? "guest finishes first" : "host finishes first");
    require(world.coins() == 10 && world.takeGuestCoins() == (guestFirst ? 10u : 0u) &&
            stats::get(stats::Coins) == balance + (guestFirst ? 0u : 10u), "only the collector earns the ten Shop coins");
    require(!world.partner() && world.playerX() < 140, "second runner stays in place");
    world.setTestInput(guestFirst ? right : PlayerInput{});
    world.setPartner(true, guestFirst ? PlayerInput{} : right);
    for (int i = 0; i < 1500 && world.lanFinished() != 3; ++i) world.tick();
    require(world.lanFinished() == 3 && world.takeEvent() == LevelViewer::Event::None,
            "both finish and wait on the result screen");
    world.replayLan();
    world.tick();
    require(world.partner() && !world.lanFinished() && world.coins() == 0 && !world.takeGuestCoins(),
            "fresh stage and both runners after replay");
}

void exercise(SDL_Renderer* renderer) {
    Session host(true), guest(true), third(true);
    auto until = [&](auto condition, int timeout = 2500) {
        const uint64_t start = SDL_GetTicks64();
        do {
            guest.poll();
            host.poll();
            third.poll();
            if (condition()) return true;
            SDL_Delay(2);
        } while (SDL_GetTicks64() - start < uint64_t(timeout));
        return false;
    };
    require(host.host("Sam") && guest.browse(), "start isolated local host and browser");
    require(!until([&] { return !guest.rooms().empty(); }, 40), "no listing until a level starts");
    std::string code, error;
    const char* path = "data/ours/Tutorial/Tutorial.map";
    require(levelFileToCode(path, code, error, 1), "encode real tutorial level");
    host.publish({"Tutorial", "SMB / Overworld", code});
    require(until([&] { return guest.rooms().size() == 1; }), "discover via UDP");
    Room room = guest.rooms().front();
    require(room.host == "Sam" && room.title == "Tutorial" && room.details == "SMB / Overworld" &&
            !room.full && room.address == "127.0.0.1", "listing carries level and host details");
    Room invalid = room;
    invalid.address = "203.0.113.1";
    require(!guest.join(invalid, "Sam"), "reject nonlocal endpoints");
    require(guest.join(room, "Sam") && until([&] { return guest.playing() && host.playing(); }),
            "two players with the same name can join");
    require(guest.stage().code == code && guest.downloads() == 1 && guest.peerName() == host.peerName(),
            "validated level arrives in memory");
    require(third.browse() && until([&] { return !third.rooms().empty() && third.rooms()[0].full; }) &&
            !third.join(third.rooms()[0], "Third"), "third player sees full room");
    require(third.join(room, "Third") && until([&] { return !third.joining(); }) && host.playing(),
            "stale listing cannot displace the guest");
    PlayerInput right{};
    right.right = true;
    guest.input(inputMask(right));
    require(until([&] { return host.buttons() == inputMask(right); }), "guest input reaches host");
    simulate(renderer, host.buttons());
    finishAndReplay(renderer, true);
    finishAndReplay(renderer, false);
    SDL_Delay(360);
    require(host.buttons() == 0, "stale input expires");
    Frame src{320, 180, {}}, dst;
    for (int i = 0; i < src.w * src.h; ++i) src.pixels.push_back(uint16_t(i * 421));
    require(until([&] { return host.wantsFrame(); }), "ready to stream");
    host.sendFrame(src);
    require(until([&] { return guest.takeFrame(dst); }) && dst.pixels == src.pixels &&
            dst.w == src.w && dst.h == src.h, "gameplay pixels survive compressed TCP transfer");
    const std::string pcm(4096, char(45));
    host.sendAudio(pcm);
    require(until([&] { return guest.takeAudio() == pcm; }), "send game audio");
    host.awardCoins(30);
    require(until([&] { return guest.takeCoins() == 30; }) && guest.takeCoins() == 0,
            "receive only the guest's new Shop credit once");
    host.setFinished(1);
    require(until([&] { return guest.finished() == 1; }), "guest knows host is spectating");
    guest.replay();
    host.replay();
    require(!host.replayReady() && !host.votes(), "no replay during play");
    host.setFinished(3);
    require(until([&] { return guest.finished() == 3; }), "publish results");
    guest.replay();
    guest.replay();
    require(until([&] { return guest.votes() == 2; }) && !host.replayReady(), "one player cannot vote twice");
    host.replay();
    require(host.replayReady(), "both votes required");
    host.setFinished(0);
    require(until([&] { return !guest.finished() && !guest.votes(); }) && !host.replayReady(), "replay resets votes");
    host.pause(true);
    require(until([&] { return guest.connected() && !guest.playing(); }) && !host.buttons() && !host.wantsFrame(),
            "menu pauses both input and picture");
    require(levelFileToCode(path, code, error, 1, "Second author"), "encode changed stage");
    host.publish({"Next stage", "Updated", code});
    require(until([&] { return guest.playing() && guest.stage().title == "Next stage"; }) &&
            guest.stage().code == code && guest.downloads() == 2, "level change keeps the connection");
    guest.kick();
    require(until([&] { return !host.connected(); }) && !host.buttons(), "guest leave clears input");
    require(guest.join(room, "Guest") && until([&] { return guest.playing(); }) && guest.downloads() == 2,
            "rejoin reuses the matching level");
    require(guest.takeCoins() == 0, "no duplicate Shop credit on reconnect");
    host.kick();
    require(until([&] { return !guest.joining(); }), "host can disconnect the guest");
    host.publish({"Bad", "Invalid level", "MVR1-not-a-level"});
    require(guest.join(room, "Guest") && until([&] { return !guest.joining(); }) &&
            guest.downloads() == 2 && guest.stage().code == code, "bad download cannot replace a valid level");
    require(until([&] { return !guest.rooms().empty(); }), "rediscover after disconnect");
    host.close();
    require(until([&] { return guest.rooms().empty(); }, 5200), "closed host expires from the browser");
}
} // namespace

int main() {
    SDL_SetMainReady();
    SDL_setenv("SDL_VIDEODRIVER", "dummy", 1);
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER)) return 1;
    SDL_Window* w = SDL_CreateWindow("LAN", 0, 0, 416, 240, SDL_WINDOW_HIDDEN);
    SDL_Renderer* r = w ? SDL_CreateRenderer(w, -1, SDL_RENDERER_SOFTWARE) : nullptr;
    int result = 0;
    try {
        require(r != nullptr, "initialize headless game renderer");
        exercise(r);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "FAIL  %s\n", e.what());
        result = 1;
    }
    SDL_DestroyRenderer(r);
    SDL_DestroyWindow(w);
    SDL_Quit();
    return result;
}
