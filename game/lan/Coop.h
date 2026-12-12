#pragma once
#include "game/lan/Platform.h"
#if MVR_LAN
#include "game/lan/Session.h"
#include "game/lan/AudioLink.h"
#include "game/player/Player.h"
#include <SDL.h>
#include <array>

namespace mvr {
class LevelViewer;
struct GameConfig;
namespace lan {

// Owns the LAN menu, host capture and guest display. Lives for one app session.
// A guest's underlying screen stays suspended and never loads a remote save.
class Coop {
public:
    void open(std::string name, bool canJoin);
    bool active() const { return menu || net.joining() || panel != Panel::None || spectating; }
    bool suspended() const { return menu || net.joining() || panel == Panel::Pause || panel == Panel::Results; }
    bool connected() const { return net.connected(); }
    void pause();
    const char* scriptScreen() const;
    bool takeLeave() { bool value = leave; leave = false; return value; }
    bool hosting() const { return net.hosting(); }
    void tick(LevelViewer& viewer, bool live, const std::string& name, const std::string& saveDir, int volume);
    void event(const SDL_Event& e, const GameConfig& config);
    void pad(int action, bool down, int button);
    void draw(SDL_Renderer* r);
    void capture(SDL_Renderer* r, const LevelViewer& viewer);
    void resetDisplay();
    void shutdown();

private:
    enum class Panel { None, Pause, Finish, Results };
    Panel panel = Panel::None;
    bool spectating = false, leave = false;
    uint8_t seenFinish = 0;
    void show(Panel page);
    void leaveGame();
    Session net;
    AudioLink audio;
    std::string localName, notice, location;
    uint64_t generation = 0, hintUntil = 0;
    bool menu = false, canBrowse = true, wasJoined = false, saveCopy = false, published = false;
    bool wasPlaying = false;
    int selected = 0, first = 0;
    std::array<SDL_FRect, 5> hits{};
    float scale = 1;
    PlayerInput held;
    SDL_Texture* image = nullptr;
    int imageW = 0, imageH = 0;
    Frame frame;
    std::vector<uint32_t> source;
    void back();
    void select(int index);
    void navigate(int delta);
    void button(int action, bool down);
    void notify(std::string text);
};
} // namespace lan
} // namespace mvr
#endif
