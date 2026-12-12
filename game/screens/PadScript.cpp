#include <algorithm>
#include <cctype>
#include "game/screens/PadScript.h"
#include <fstream>
#include <sstream>
#include "engine/platform/Screen.h"

namespace mvr {

namespace {
// Script name -> SDL controller button (>= 0) or trigger axis (-1 left, -2 right).
int buttonOf(const std::string& n) {
    struct B { const char* name; int id; };
    static const B kButtons[] = {
        {"A", SDL_CONTROLLER_BUTTON_A}, {"B", SDL_CONTROLLER_BUTTON_B}, {"X", SDL_CONTROLLER_BUTTON_X}, {"Y", SDL_CONTROLLER_BUTTON_Y},
        {"Back", SDL_CONTROLLER_BUTTON_BACK}, {"Start", SDL_CONTROLLER_BUTTON_START}, {"LB", SDL_CONTROLLER_BUTTON_LEFTSHOULDER},
        {"RB", SDL_CONTROLLER_BUTTON_RIGHTSHOULDER}, {"LS", SDL_CONTROLLER_BUTTON_LEFTSTICK}, {"RS", SDL_CONTROLLER_BUTTON_RIGHTSTICK},
        {"Up", SDL_CONTROLLER_BUTTON_DPAD_UP}, {"Down", SDL_CONTROLLER_BUTTON_DPAD_DOWN}, {"Left", SDL_CONTROLLER_BUTTON_DPAD_LEFT},
        {"Right", SDL_CONTROLLER_BUTTON_DPAD_RIGHT}, {"LT", -1}, {"RT", -2}};
    for (const B& b : kButtons)
        if (n == b.name) return b.id;
    return -100;
}
}  // namespace

const char* PadScript::screenName(ScreenId s) {
    static const char* const kNames[kScreenCount] = {
        "Title", "StageSelect", "Levels", "Options", "Controls", "Credits", "Intro", "Play", "Pause", "Confirm", "Result", "Editor",
        "StagePack", "Challenge", "Planet", "Summary", "Profile", "Avatar", "Adventure", "Worlds", "Changelog", "Ask", "Update", "Map",
        "PickIcon", "Name", "Server", "Music", "Social", "Mail", "Help", "Gallery", "Shop", "MyLevels", "StageClear"};
    static_assert(static_cast<int>(ScreenId::StageClear) == kScreenCount - 1, "a new ScreenId needs its name here");
    const int i = static_cast<int>(s);
    return i >= 0 && i < kScreenCount ? kNames[i] : "?";
}

bool PadScript::load(const std::string& path) {
    std::ifstream f(path);
    if (!f) return false;
    for (std::string line; std::getline(f, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const size_t a = line.find_first_not_of(" \t");
        if (a == std::string::npos || line[a] == '#') continue;
        lines_.push_back(line.substr(a));
    }
    path_ = path;
    log_ = std::fopen((path + ".log").c_str(), "w");
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");  // the window need not have focus
    return !lines_.empty();
}

void PadScript::say(const std::string& s) {
    std::printf("%s\n", s.c_str());
    if (log_) { std::fprintf(log_, "%s\n", s.c_str()); std::fflush(log_); }
}

void PadScript::attach() {
    SDL_VirtualJoystickDesc d{};
    d.version = SDL_VIRTUAL_JOYSTICK_DESC_VERSION;
    d.type = SDL_JOYSTICK_TYPE_GAMECONTROLLER;
    d.naxes = SDL_CONTROLLER_AXIS_MAX;
    d.nbuttons = SDL_CONTROLLER_BUTTON_MAX;
    d.name = "MVR pad script";
    index_ = SDL_JoystickAttachVirtualEx(&d);
    if (index_ >= 0) js_ = SDL_JoystickOpen(index_);
    say(js_ ? "pad script: virtual pad attached" : std::string("pad script: no virtual pad: ") + SDL_GetError());
}

void PadScript::setButton(int b, bool down) {
    if (!js_) return;
    if (b >= 0) SDL_JoystickSetVirtualButton(js_, b, down ? 1 : 0);
    else SDL_JoystickSetVirtualAxis(js_, b == -1 ? SDL_CONTROLLER_AXIS_TRIGGERLEFT : SDL_CONTROLLER_AXIS_TRIGGERRIGHT, down ? 32767 : 0);
    // A slow render can run several script ticks before the next event pump. Preserve both edges.
    SDL_JoystickUpdate();
}

bool PadScript::step(ScreenId current, const char* overlay) {
    ++frame_;
    const std::string here = overlay && *overlay ? overlay : screenName(current);  // what the player sees
    {  // "maxgap": wall time between two ticks (a stall on the main thread shows as one long gap)
        const Uint64 now = SDL_GetPerformanceCounter();
        if (lastTick_ != 0) {
            const double ms = static_cast<double>(now - lastTick_) * 1000.0 / static_cast<double>(SDL_GetPerformanceFrequency());
            maxGapMs_ = std::max(maxGapMs_, ms);
            if (ms > 500.0) say("  slow  tick took " + std::to_string(static_cast<int>(ms)) + " ms (now on " + here + ")");
        }
        lastTick_ = now;
    }
    if (!js_) { attach(); wait_ = 30; return false; }  // let the pad connect (SDL_CONTROLLERDEVICEADDED)
    if (release_ != -100 && releaseIn_ > 0 && --releaseIn_ == 0) { setButton(release_, false); release_ = -100; wait_ = std::max(wait_, 8); }
    if (stickOn_ && --stickLeft_ <= 0) {
        SDL_JoystickSetVirtualAxis(js_, SDL_CONTROLLER_AXIS_LEFTX, 0);
        SDL_JoystickSetVirtualAxis(js_, SDL_CONTROLLER_AXIS_LEFTY, 0);
        stickOn_ = false;
    }
    if (!untilScreen_.empty()) {
        if (untilScreen_ == here || untilScreen_ == screenName(current)) {
            ++passed_;
            say("  ok    reached " + untilScreen_);
            untilScreen_.clear();
        } else if (--untilLeft_ <= 0) {
            ++failed_;
            say("  FAIL  never reached " + untilScreen_ + " (on " + here + ")");
            untilScreen_.clear();
        }
        return false;
    }
    if (wait_ > 0) { --wait_; return false; }
    if (releaseIn_ > 0 || stickOn_) return false;
    if (at_ >= lines_.size()) {
        say("pad script: " + std::to_string(passed_) + " passed, " + std::to_string(failed_) + " failed");
        if (log_) { std::fclose(log_); log_ = nullptr; }
        return true;
    }
    if (modsHeld_) { SDL_SetModState(KMOD_NONE); modsHeld_ = false; }  // "key ctrl+..." let go once its press was handled
    const std::string line = lines_[at_++];
    std::istringstream in(line);
    std::string cmd;
    in >> cmd;
    if (cmd == "press" || cmd == "hold") {
        std::string name;
        int frames = cmd == "press" ? 4 : 30;
        in >> name >> frames;
        const int b = buttonOf(name);
        if (b == -100) { ++failed_; say("  FAIL  unknown button " + name); return false; }
        setButton(b, true);
        release_ = b;
        releaseIn_ = std::max(1, frames);
        say(std::string("[") + here + "] " + line);
    } else if (cmd == "stick") {
        float x = 0, y = 0;
        int frames = 30;
        in >> x >> y >> frames;
        SDL_JoystickSetVirtualAxis(js_, SDL_CONTROLLER_AXIS_LEFTX, static_cast<Sint16>(x * 32767));
        SDL_JoystickSetVirtualAxis(js_, SDL_CONTROLLER_AXIS_LEFTY, static_cast<Sint16>(y * 32767));
        stickOn_ = true;
        stickLeft_ = std::max(1, frames);
        say(std::string("[") + here + "] " + line);
    } else if (cmd == "wait") {
        in >> wait_;
    } else if (cmd == "expect") {
        std::string want;
        in >> want;
        if (want == here || want == screenName(current)) { ++passed_; say("  ok    on " + want); }
        else { ++failed_; say("  FAIL  expected " + want + ", on " + here); }
    } else if (cmd == "until") {
        in >> untilScreen_ >> untilLeft_;
        if (untilLeft_ <= 0) untilLeft_ = 120;
    } else if (cmd == "shot") {
        std::string name;
        in >> name;
        shot_ = path_ + "." + name + ".bmp";
        say(std::string("[") + here + "] shot " + shot_);
        wait_ = 2;
    } else if (cmd == "tap") {  // tap <x> <y>: a stylus tap at that pixel of a 320x240 screen (the 3DS touch screen)
        float x = 0, y = 0;
        in >> x >> y;
        for (const Uint32 type : {static_cast<Uint32>(SDL_FINGERDOWN), static_cast<Uint32>(SDL_FINGERUP)}) {
            SDL_Event e{};
            e.type = type;
            e.tfinger.x = x / 320.0f;
            e.tfinger.y = y / 240.0f;
            SDL_PushEvent(&e);
        }
        say(std::string("[") + here + "] " + line);
        wait_ = 8;
    } else if (cmd == "key") {  // key <letter or Escape|Return>: a keyboard press (down + up), for editor shortcuts (ours, b55)
        std::string k;
        in >> k;
        int mods = KMOD_NONE;  // "ctrl+shift+s": modifiers held for this press (the editor reads SDL_GetModState)
        for (size_t plus; (plus = k.find('+')) != std::string::npos && plus + 1 < k.size(); k = k.substr(plus + 1)) {
            const std::string m = k.substr(0, plus);
            mods |= m == "ctrl" ? KMOD_LCTRL : m == "shift" ? KMOD_LSHIFT : m == "alt" ? KMOD_LALT : KMOD_NONE;
        }
        if (mods) { SDL_SetModState(static_cast<SDL_Keymod>(mods)); modsHeld_ = true; }
        const SDL_Keycode sym = SDL_GetKeyFromName(k.c_str());
        for (const Uint32 type : {static_cast<Uint32>(SDL_KEYDOWN), static_cast<Uint32>(SDL_KEYUP)}) {
            SDL_Event e{};
            e.type = type;
            e.key.keysym.sym = sym;
            e.key.keysym.scancode = SDL_GetScancodeFromKey(sym);
            e.key.keysym.mod = static_cast<Uint16>(mods);
            e.key.state = type == SDL_KEYDOWN ? SDL_PRESSED : SDL_RELEASED;
            SDL_PushEvent(&e);
        }
        say(std::string("[") + here + "] " + line);
        wait_ = 8;
    } else if (cmd == "click" || cmd == "hover" || cmd == "mousedown" || cmd == "mouseup") {
        // click / hover / mousedown / mouseup <x> <y>: the mouse at that point in UI units (ours, b6); mousedown, hovers, then
        // mouseup make a drag (the left button stays down in between)
        float x = 0, y = 0;
        in >> x >> y;
        SDL_Window* w = SDL_GetKeyboardFocus() ? SDL_GetKeyboardFocus() : SDL_GetWindowFromID(1);
        SDL_Renderer* r = w ? SDL_GetRenderer(w) : nullptr;
        int ww = 1, wh = 1, ow = 1, oh = 1;
        if (w) SDL_GetWindowSize(w, &ww, &wh);
        if (r) SDL_GetRendererOutputSize(r, &ow, &oh);
        const double u = screenLayout().uiScale;  // the inverse of Window::toUi
        const Sint32 px = static_cast<Sint32>(x * u * ww / std::max(1, ow)), py = static_cast<Sint32>(y * u * wh / std::max(1, oh));
        std::vector<Uint32> types{static_cast<Uint32>(SDL_MOUSEMOTION)};
        if (cmd == "click" || cmd == "mousedown") types.push_back(SDL_MOUSEBUTTONDOWN);
        if (cmd == "click" || cmd == "mouseup") types.push_back(SDL_MOUSEBUTTONUP);
        if (cmd == "mousedown") padMouseHeld_ = true;
        if (cmd == "mouseup") padMouseHeld_ = false;
        for (const Uint32 type : types) {
            SDL_Event e{};
            e.type = type;
            if (type == SDL_MOUSEMOTION) {
                e.motion.windowID = w ? SDL_GetWindowID(w) : 0;
                e.motion.x = px;
                e.motion.y = py;
                e.motion.state = padMouseHeld_ ? SDL_BUTTON_LMASK : 0;
            }
            else {
                e.button.windowID = w ? SDL_GetWindowID(w) : 0;
                e.button.button = SDL_BUTTON_LEFT;
                e.button.state = type == SDL_MOUSEBUTTONDOWN ? SDL_PRESSED : SDL_RELEASED;
                e.button.clicks = 1;
                e.button.x = px;
                e.button.y = py;
            }
            SDL_PushEvent(&e);
        }
        say(std::string("[") + here + "] " + line);
        wait_ = 8;
    } else if (cmd == "remember" || cmd == "same") {
        std::string what;
        in >> what;
        const std::string now = probe_ ? probe_(what) : std::string();
        if (cmd == "remember") {
            remembered_[what] = now;
            say("-- remember " + what + " = " + now);
        } else if (remembered_.count(what) && remembered_[what] == now) {
            ++passed_;
            say("  ok    same " + what + " (" + now + ")");
        } else {
            ++failed_;
            say("  FAIL  " + what + " changed: was '" + remembered_[what] + "', now '" + now + "'");
        }
    } else if (cmd == "maxgap") {
        int ms = 0;
        in >> ms;
        const int worst = static_cast<int>(maxGapMs_);
        if (ms < 0) {}  // "maxgap -1": only starts a new measurement
        else if (worst <= ms) { ++passed_; say("  ok    longest tick " + std::to_string(worst) + " ms (max " + std::to_string(ms) + ")"); }
        else { ++failed_; say("  FAIL  longest tick " + std::to_string(worst) + " ms (max " + std::to_string(ms) + ")"); }
        maxGapMs_ = 0;
    } else if (cmd == "log") {
        say("-- " + line.substr(4));
    } else {
        ++failed_;
        say("  FAIL  unknown command: " + line);
    }
    return false;
}

}  // namespace mvr
