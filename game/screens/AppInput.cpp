// The event loop and the pad / touch input (D1b: were main()'s pollEvents and its input lambdas).
#include <SDL.h>
#include <SDL_image.h>
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include <sys/stat.h>
#include "engine/audio/Audio.h"
#include "engine/core/GameLoop.h"
#include "engine/platform/GamePad.h"
#include "engine/platform/TouchControls.h"
#include "engine/platform/Window.h"
#include "engine/render/TextureCache.h"
#include "engine/ui/Kit.h"
#include "engine/ui/UiKit.h"
#include "engine/ui/Anim.h"
#include "game/abilities/AbilityCards.h"
#include "game/states/KitDemo.h"
#include "game/ui/OptionsPreview.h"
#include "game/states/StatsScreen.h"
#include "game/states/NavReturn.h"
#include "game/profile/Stats.h"
#include "game/editor/Editor.h"
#include "game/levels/LevelThumbnails.h"
#include "game/levels/PlayModes.h"
#include "game/levels/StageService.h"
#include "game/states/LevelViewer.h"
#include "game/states/RoadmapHub.h"
#include "engine/platform/Vfs.h"
#include "game/states/LevelsHub.h"
#include "game/editor/PixelArtEditor.h"
#include "game/profile/Profile.h"
#include "game/profile/AvatarPresets.h"
#include "game/states/GameConfig.h"
#include "game/levels/OnlineStageService.h"
#include "game/levels/ClearReplay.h"
#include "game/levels/OnlineLevelStore.h"
#include "game/levels/OnlineProbe.h"
#include "game/states/ServerScreen.h"
#include "game/states/UpdateScreen.h"
#include "game/levels/ServerList.h"
#include "game/ui/Changelog.h"
#include "game/update/UpdateCheck.h"
#include "game/levels/OnlineUploader.h"
#include <random>
#include "game/states/MenuScreens.h"
#include "game/states/PlayModeScreens.h"
#include "game/levels/Adventure.h"
#include "game/levels/Tutorial.h"
#include "game/states/AdventureScreens.h"
#include "game/states/WorldMapScreen.h"
#include "game/states/AvatarScreens.h"
#include "game/ui/Changelog.h"
#include "game/ui/Hud.h"
#include "game/ui/SceneTransition.h"
#include "app/Version.h"
#ifdef __3DS__
#include "platform/3ds/N3dsRender.h"
#include "platform/3ds/N3dsSystem.h"
#endif
#ifdef MVR_HAVE_BUILD_H
#include "mvr_build.h"  // MVR_BUILD, written by CMake from git
#endif
#include "game/screens/AppContext.h"

namespace mvr {

namespace fs = std::filesystem;

// Game pad -> the game's own keys, like the original's DirectInput joystick (see the top of this file).
SDL_Event AppContext::keyEvent(SDL_Keycode sym, bool down) {
    SDL_Event k{};
    k.type = down ? SDL_KEYDOWN : SDL_KEYUP;
    k.key.state = down ? SDL_PRESSED : SDL_RELEASED;
    k.key.keysym.sym = sym;
    return k;
}

void AppContext::padMouse(Uint32 type, Uint8 button) {
    SDL_Event m{};
    m.type = type;
    if (type == SDL_MOUSEMOTION) {
        m.motion.x = static_cast<Sint32>(padCursorX);
        m.motion.y = static_cast<Sint32>(padCursorY);
    } else {
        m.button.button = button;
        m.button.state = type == SDL_MOUSEBUTTONDOWN ? SDL_PRESSED : SDL_RELEASED;
        m.button.clicks = 1;
        if (button == SDL_BUTTON_LEFT) {  // two A presses close together are a double-click (popover, panel float, ...)
            constexpr uint32_t kPadDoubleMs = 400;  // ours, like Windows' default
            const uint32_t now = SDL_GetTicks();
            const bool near = std::abs(padCursorX - padClickX) < 3 && std::abs(padCursorY - padClickY) < 3;
            if (type == SDL_MOUSEBUTTONDOWN) {
                const bool twice = near && now - padClickMs <= kPadDoubleMs;
                m.button.clicks = twice ? 2 : 1;
                padClickMs = twice ? 0 : now;  // a third press starts over
                padClickX = padCursorX;
                padClickY = padCursorY;
            }
        }
        m.button.x = static_cast<Sint32>(padCursorX);
        m.button.y = static_cast<Sint32>(padCursorY);
    }
    editor->handleEvent(m);
}

SDL_Keycode AppContext::padDirKey(int button) {
    switch (button) {
        case mvr::PadButton::DpadLeft: return SDLK_LEFT;
        case mvr::PadButton::DpadRight: return SDLK_RIGHT;
        case mvr::PadButton::DpadUp: return SDLK_UP;
        case mvr::PadButton::DpadDown: return SDLK_DOWN;
        default: return SDLK_UNKNOWN;
    }
}

void AppContext::onEditorPad(const mvr::PadEvent& p) {
    using namespace mvr::PadButton;
    if (editor->playtesting()) {
        const int action = config.actionForPad(p.button);
        if (action == mvr::GameConfig::kPause) {
            if (p.down) editor->handleEvent(keyEvent(SDLK_ESCAPE, true));
        } else if (action >= 0) {
            editor->handleEvent(keyEvent(defaultKeys[action], p.down));
        }
        return;
    }
    auto stopScroll = [this] {  // a pop-up / the inventory / the popover takes the d-pad: the view stops (its release may go there)
        padScrollDir[0] = padScrollDir[1] = 0;
        editor->padScroll(0, 0);
    };
    const bool botPanel = editor->botSettingsOpen();  // Play > Bot settings takes the d-pad like a pop-up (arrows move, A presses)
    if (!editor->editing() || botPanel || editor->inventoryOpen() || editor->popoverOpen()) stopScroll();
    if (!editor->editing() || botPanel) {  // pop-ups: their own pad mapping (pixel art, enemy template, music), else menu keys
        if (editor->padPopup(p.button, p.down)) return;
        SDL_Keycode k = padDirKey(p.button);
        if (p.button == A) k = SDLK_RETURN;
        if (p.button == B || p.button == Back || p.button == Start) k = SDLK_ESCAPE;
        if (p.button == LeftShoulder) k = SDLK_PAGEUP;     // tabs (the theme picker's Styles / Experimental)
        if (p.button == RightShoulder) k = SDLK_PAGEDOWN;
        if (k != SDLK_UNKNOWN && p.down) editor->handleEvent(keyEvent(k, true));
        return;
    }
    if (editor->inventoryOpen()) {  // the inventory has its own pad focus: d-pad moves it, A puts the item in the hotbar
        if (!p.down) return;
        SDL_Keycode k = padDirKey(p.button);
        switch (p.button) {
            case A: k = SDLK_RETURN; break;
            case LeftShoulder: k = SDLK_PAGEUP; break;   // category
            case RightShoulder: k = SDLK_PAGEDOWN; break;
            case X: k = SDLK_f; break;                   // favourite
            case B: case Back: case Start: case Y: case RightStick: k = SDLK_ESCAPE; break;
            default: break;
        }
        if (k != SDLK_UNKNOWN) editor->handleEvent(keyEvent(k, true));
        return;
    }
    if (padDirKey(p.button) != SDLK_UNKNOWN && !editor->popoverOpen()) {  // d-pad scrolls the view (even with a selection)
        const int v = p.down ? 1 : 0;
        if (p.button == DpadLeft) padScrollDir[0] = p.down ? -1 : (padScrollDir[0] < 0 ? 0 : padScrollDir[0]);
        if (p.button == DpadRight) padScrollDir[0] = v ? 1 : (padScrollDir[0] > 0 ? 0 : padScrollDir[0]);
        if (p.button == DpadUp) padScrollDir[1] = p.down ? -1 : (padScrollDir[1] < 0 ? 0 : padScrollDir[1]);
        if (p.button == DpadDown) padScrollDir[1] = v ? 1 : (padScrollDir[1] > 0 ? 0 : padScrollDir[1]);
        editor->padScroll(padScrollDir[0], padScrollDir[1]);
        return;
    }
    if (SDL_Keycode k = padDirKey(p.button); k != SDLK_UNKNOWN) {  // popover: the d-pad moves its rows
        if (p.down) editor->handleEvent(keyEvent(k, true));
        return;
    }
    switch (p.button) {
        case A: padMouse(p.down ? SDL_MOUSEBUTTONDOWN : SDL_MOUSEBUTTONUP, SDL_BUTTON_LEFT); break;
        case B: padMouse(p.down ? SDL_MOUSEBUTTONDOWN : SDL_MOUSEBUTTONUP, SDL_BUTTON_RIGHT); break;
        case LeftStick: padMouse(p.down ? SDL_MOUSEBUTTONDOWN : SDL_MOUSEBUTTONUP, SDL_BUTTON_MIDDLE); break;  // pick
        case LeftShoulder: if (p.down) editor->hotbarCycle(-1); break;   // hotbar slots (ribbon tabs in the classic layout)
        case RightShoulder: if (p.down) editor->hotbarCycle(1); break;
        case X: if (p.down) { editor->popoverAtMouse(); stopScroll(); } break;
        case RightStick: if (p.down) { editor->toggleInventory(); stopScroll(); } break;
        case Y: if (p.down) editor->handleEvent(keyEvent(SDLK_F5, true)); break;
        case LeftTrigger: case RightTrigger:  // LT zoom out, RT zoom in (ours; wheel scrolls, Ctrl+wheel zooms)
            if (p.down) editor->stepZoom(mvr::editorPadZoom(p.button));
            break;
        case Back:  // box select in the modern layout; the menu in the classic one
            if (!p.down) break;
            if (editor->classicLayout()) editor->handleEvent(keyEvent(SDLK_ESCAPE, true));
            else editor->padSelectToggle();
            break;
        case Start: if (p.down) editor->handleEvent(keyEvent(SDLK_ESCAPE, true)); break;
        default: break;
    }
}

void AppContext::onPad(const mvr::PadEvent& p) {
    if (!config.usePad) return;
#if MVR_LAN
    if (lanGame.active()) {
        lanGame.pad(config.actionForPad(p.button), p.down, p.button);
        return;
    }
#endif
    using namespace mvr::PadButton;
    if (p.down) {
        mvr::PadPrompts::active = true;
        mvr::PadPrompts::style = pads.style();
    }
    if (osk.active()) {  // the on-screen keyboard takes the pad while it is open
        if (p.down) osk.pad(p.button);
        return;
    }
    if (workshop.active()) {
        if(p.down){SDL_Keycode key=padDirKey(p.button);if(p.button==A)key=SDLK_RETURN;if(p.button==B||p.button==Back)key=SDLK_ESCAPE;if(p.button==LeftShoulder)key=SDLK_1;if(p.button==RightShoulder)key=SDLK_3;if(key!=SDLK_UNKNOWN)workshop.key(key);}return;
    }
    if (current().pad(p)) return;  // the screen's own pad handling
    if (!p.down) return;
    ui.any = true;
    switch (p.button) {
        case DpadUp: ui.up = true; break;
        case DpadDown: ui.down = true; break;
        case DpadLeft: ui.left = true; break;
        case DpadRight: ui.right = true; break;
        case A: ui.confirm = true; break;
        case B: case Back: ui.cancel = true; break;
        case Start: (flags().startCancels ? ui.cancel : ui.confirm) = true; break;  // Start resumes, like Esc
        case LeftShoulder: ui.prevTab = true; break;  // tabbed screens (Options, D1)
        case RightShoulder: ui.nextTab = true; break;
        default: break;
    }
}
// Once per tick in the editor: the left stick moves the cursor, the right stick scrolls.
void AppContext::tickDpadCursor() {
    const bool left = dpadCursor[0], right = dpadCursor[1], up = dpadCursor[2], down = dpadCursor[3];
    const double maxX = mvr::screenLayout().uiW - 1.0, maxY = mvr::screenLayout().uiH - 1.0;
    if (left || right || up || down) {
        ++dpadTicks;
        // Starts at 1 UI px per tick for aiming, reaches 6 after about half a second held (ours).
        const double speed = std::min(6.0, 1.0 + dpadTicks / 6.0);
        const double nx = std::clamp(padCursorX + ((right ? 1 : 0) - (left ? 1 : 0)) * speed, 0.0, maxX);
        const double ny = std::clamp(padCursorY + ((down ? 1 : 0) - (up ? 1 : 0)) * speed, 0.0, maxY);
        if (nx != padCursorX || ny != padCursorY) {
            padCursorX = nx;
            padCursorY = ny;
            padMouse(SDL_MOUSEMOTION, 0);
        }
        mvr::PadPrompts::active = true;
    } else {
        dpadTicks = 0;
    }
    // Held against an edge: scroll that way (the editor's arrow-key scroll).
    const bool want[4] = {left && padCursorX <= 0.0, right && padCursorX >= maxX, up && padCursorY <= 0.0, down && padCursorY >= maxY};
    const SDL_Keycode keys[4] = {SDLK_LEFT, SDLK_RIGHT, SDLK_UP, SDLK_DOWN};
    for (int i = 0; i < 4; ++i)
        if (want[i] != edgeScroll[i]) {
            edgeScroll[i] = want[i];
            editor->handleEvent(keyEvent(keys[i], want[i]));
        }
}

void AppContext::tickEditorPad() {
    if (!editor->editing()) {  // a pop-up or the play-test: let go of the d-pad cursor
        for (bool& d : dpadCursor) d = false;
        dpadTicks = 0;
        return;
    }
    if (editor->searchActive() || SDL_IsTextInputActive())  // a text box has the arrows: let go of the d-pad cursor
        for (bool& d : dpadCursor) d = false;
    tickDpadCursor();  // with nothing held it also lets go of any edge scroll
    if (!config.usePad || pads.count() == 0) return;
    const double sx = pads.stickX(0), sy = pads.stickY(0);
    if (sx != 0 || sy != 0) {
        constexpr double kCursorSpeed = 4.0;  // UI px per tick at full tilt; ours
        padCursorX = std::clamp(padCursorX + sx * kCursorSpeed, 0.0, mvr::screenLayout().uiW - 1.0);
        padCursorY = std::clamp(padCursorY + sy * kCursorSpeed, 0.0, mvr::screenLayout().uiH - 1.0);
        padMouse(SDL_MOUSEMOTION, 0);
        mvr::PadPrompts::active = true;
    }
    const float rx = pads.stickX(1), ry = pads.stickY(1);
    const bool want[4] = {rx < -0.5f, rx > 0.5f, ry < -0.5f, ry > 0.5f};
    bool changed = false;
    for (int i = 0; i < 4; ++i)
        if (want[i] != rightScroll[i]) { rightScroll[i] = want[i]; changed = true; }
    if (changed && !editor->inventoryOpen() && !editor->popoverOpen()) {  // the right stick scrolls like the d-pad
        const int dx = rightScroll[0] ? -1 : rightScroll[1] ? 1 : padScrollDir[0];
        const int dy = rightScroll[2] ? -1 : rightScroll[3] ? 1 : padScrollDir[1];
        editor->padScroll(dx, dy);
    }
}

void AppContext::onTouch(const mvr::TouchEdge& t) {
    using mvr::TouchButton;
    using mvr::GameConfig;
    if (current().touch(t)) return;  // the screen's own touch handling
    if (!t.down) return;
    using namespace mvr::PadButton;
    ui.any = true;
    switch (t.button) {
        case TouchButton::Left: ui.left = true; break;
        case TouchButton::Right: ui.right = true; break;
        case TouchButton::Up: ui.up = true; break;
        case TouchButton::Down: ui.down = true; break;
        case TouchButton::Jump: ui.confirm = true; break;
        case TouchButton::Run:
        case TouchButton::Back: ui.cancel = true; break;
        case TouchButton::Start: (flags().startCancels ? ui.cancel : ui.confirm) = true; break;  // like the pad
        default: break;
    }
}

void AppContext::touchFinger(const SDL_Event& e) {
    const int64_t id = static_cast<int64_t>(e.tfinger.fingerId);
    touchEdges.clear();
    if (e.type == SDL_FINGERDOWN) touch.fingerDown(id, e.tfinger.x, e.tfinger.y, SDL_GetTicks(), touchEdges);
    else if (e.type == SDL_FINGERMOTION) touch.fingerMotion(id, e.tfinger.x, e.tfinger.y, touchEdges);
    else touch.fingerUp(id, touchEdges);
    for (const mvr::TouchEdge& t : touchEdges) onTouch(t);
    touchEdges.clear();
}

void AppContext::releaseTouch() {
    using mvr::TouchButton;
    using mvr::GameConfig;
    touchEdges.clear();
    touch.releaseAll(touchEdges);
    for (const mvr::TouchEdge& t : touchEdges) {
        int k = -1;
        switch (t.button) {
            case TouchButton::Left: k = GameConfig::kLeft; break;
            case TouchButton::Right: k = GameConfig::kRight; break;
            case TouchButton::Up: k = GameConfig::kUp; break;
            case TouchButton::Down: k = GameConfig::kDown; break;
            case TouchButton::Jump: k = GameConfig::kJump; break;
            case TouchButton::Run: k = GameConfig::kRun; break;
            default: break;
        }
        if (k >= 0) viewer.handleEvent(keyEvent(defaultKeys[k], false));
    }
    touchEdges.clear();
}

void AppContext::enterBackground() {
    releaseTouch();
    if (screen == ScreenId::Play) openPause();  // back from HOME on the pause menu, not mid-jump
    if (editor && editor->autoSaveNow()) SDL_Log("background: editor auto-save written");
    saveConfig();  // settings, profile and the stats counters
}

// The shared Back's hit test: the click in UI units -> output pixels -> the rect kit::backButton drew last frame.
bool AppContext::backClicked(const SDL_Event& e) const {
    if (!mvr::kit::backShown()) return false;
    SDL_Event h = e;
    window.toUi(h);
    const float s = static_cast<float>(mvr::screenLayout().uiScale);
    return mvr::kit::backHit(h.button.x * s, h.button.y * s);
}

// Turns the click into an Esc press (down now, up queued), the one way every screen and overlay already goes back.
void AppContext::backEsc(SDL_Event& e) {
    backPressArmed = true;
    SDL_Event k{};
    k.type = SDL_KEYDOWN;
    k.key.state = SDL_PRESSED;
    k.key.keysym.sym = SDLK_ESCAPE;
    k.key.keysym.scancode = SDL_SCANCODE_ESCAPE;
    e = k;
    SDL_Event up = k;
    up.type = SDL_KEYUP;
    up.key.state = SDL_RELEASED;
    SDL_PushEvent(&up);
    mvr::PadPrompts::active = false;
}

bool AppContext::pollEvents() {
    if (quitNow) return false;
    SDL_Event e;
#ifdef __3DS__
    {
        static unsigned polls = 0;
        mvr::n3ds::pumpTestInput(++polls);  // args.txt --tap / --key (emulator tests)
    }
#endif
#ifdef __WII__
    {  // Wii controllers: pad buttons go the pad's way; the pointer arrives below as SDL mouse events (menus, editor)
        const bool playing = screen == ScreenId::Play || (screen == ScreenId::Editor && editor->playtesting());
        bool quit = false;
        wiiInput.poll(window.sdlWindow(), window.renderer(), !playing, padEvents, quit);
        if (quit) return false;
        if (!padEvents.empty()) pads.setStyle(wiiInput.style());
        for (const mvr::PadEvent& p : padEvents) {
            padRepeat.onEvent(p, SDL_GetTicks());  // hold-repeat in menus, like the other pads
            onPad(p);
        }
        padEvents.clear();
    }
#endif
    while (SDL_PollEvent(&e)) {
        if (e.type == SDL_QUIT) {
            // Closing the window with unsaved editor changes asks Save / Don't save / Cancel first (a second close
            // while it asks quits; the edits are auto-saved either way).
            if (screen == ScreenId::Editor && editor && editor->hasUnsaved() && !editor->askOpen()) {
                editor->askLeave([this] { quitNow = true; });
                continue;
            }
            return false;
        }
#if MVR_LAN
        if (e.type == SDL_RENDER_DEVICE_RESET) lanGame.resetDisplay();
        if (lanGame.active() && e.type != SDL_RENDER_TARGETS_RESET && e.type != SDL_RENDER_DEVICE_RESET) {
            if (pads.handleEvent(e, padEvents)) {
                for (const auto& p : padEvents) onPad(p);
                padEvents.clear();
            } else {
                if (e.type == SDL_MOUSEMOTION || e.type == SDL_MOUSEBUTTONDOWN) window.toUi(e);
                lanGame.event(e, config);
            }
            continue;
        }
        if (e.type == SDL_KEYDOWN && !e.key.repeat && e.key.keysym.sym == SDLK_ESCAPE &&
            lanGame.connected() && lanPlay() && screen == ScreenId::Editor) {
            viewer.releaseInput();
            lanGame.pause();
            continue;
        }
        if (e.type == SDL_KEYDOWN && !e.key.repeat && e.key.keysym.sym == SDLK_F9 &&
            !fx.blocksInput() && !workshop.active() && !kitDemo.active() && !osk.active() &&
            (lanPlay() || screen == ScreenId::Title || screen == ScreenId::Levels ||
             screen == ScreenId::Pause || screen == ScreenId::Options)) {
            openLan();
            continue;
        }
#endif
        if (e.type == SDL_APP_WILLENTERBACKGROUND) {  // Android: SDL keeps pumping until this has been read, then blocks
            enterBackground();
            continue;
        }
        if (e.type == SDL_RENDER_TARGETS_RESET || e.type == SDL_RENDER_DEVICE_RESET) {  // Direct3D: cached card pictures rebuilt
            mvr::abilities::forgetCardTextures();
            // Device lost (every texture gone): the viewers and the editor make theirs again. A targets reset (D3D9
            // resize / alt-tab) keeps ordinary textures, so the style caches stay.
            if (e.type == SDL_RENDER_DEVICE_RESET) LevelViewer::renderReset();
            continue;
        }
        // A pad (or, on Android, a TV remote / handheld key) hides the touch overlay until the next touch. Not the phone's own
        // Back key, and not a PC keyboard: there "TouchControls": true keeps the overlay up while typing.
#ifdef __ANDROID__
        const bool padKey = e.type == SDL_KEYDOWN && e.key.keysym.sym != SDLK_AC_BACK;
#else
        constexpr bool padKey = false;
#endif
        if (padKey || e.type == SDL_CONTROLLERBUTTONDOWN) lastPadMs = SDL_GetTicks();
#ifdef __3DS__
        // 3DS: the stylus on the bottom screen is the mouse for every screen (Beta 5): SDL's 3DS port sends touch with no
        // window, so there are no synthetic mouse events. The editor keeps its 80% mirror (below).
        if (e.type == SDL_CONTROLLERDEVICEADDED || e.type == SDL_JOYDEVICEADDED)  // test runs: which pads arrived (log.txt)
            mvr::n3ds::logLine(std::string(e.type == SDL_JOYDEVICEADDED ? "joy added " : "pad added ") + std::to_string(e.cdevice.which) +
                               (SDL_IsGameController(e.cdevice.which) ? " (controller)" : ""));
        if (e.type == SDL_CONTROLLERBUTTONDOWN && mvr::n3ds::showStats())
            mvr::n3ds::logLine("pad " + std::to_string(e.cbutton.which) + " button " + std::to_string(e.cbutton.button));
        const bool fromTouch = e.type == SDL_FINGERDOWN || e.type == SDL_FINGERUP || e.type == SDL_FINGERMOTION;
        if (screen != ScreenId::Editor && mvr::n3ds::touchToMouse(e, display.touchMap()) && e.type == SDL_FIRSTEVENT) continue;
        struct LayoutSwap {  // a tap on a bottom-screen menu is handled in that menu's own layout (as it was drawn)
            bool on;
            mvr::ScreenLayout saved;
            LayoutSwap(bool swap, const mvr::ScreenLayout& with) : on(swap), saved(mvr::screenLayout()) {
                if (on) mvr::screenLayout() = with;
            }
            ~LayoutSwap() {
                if (on) mvr::screenLayout() = saved;
            }
        } layoutSwap(fromTouch && screen != ScreenId::Editor && display.menuOnBottom(), display.bottomLayout(display.bottomMode()));
#endif
        // The shared Back (kit::backButton, design pass sheet c): a left click / tap on it, or the mouse's back button,
        // is the Esc key on every screen, so overlays and screens all take it through their one cancel path.
        if (e.type == SDL_MOUSEBUTTONDOWN &&
            (e.button.button == SDL_BUTTON_X1 || (e.button.button == SDL_BUTTON_LEFT && backClicked(e)))) {
            backEsc(e);
        } else if (e.type == SDL_MOUSEBUTTONUP && (e.button.button == SDL_BUTTON_X1 || backPressArmed)) {
            backPressArmed = false;
            continue;  // the click became Esc on the way down: its release belongs to nobody
        }
        if (e.type == SDL_KEYDOWN && !e.key.repeat && e.key.keysym.sym == SDLK_F12 && (e.key.keysym.mod & KMOD_SHIFT)) {  // Shift+F12: a bug report, anywhere
            bugReportQueued = true;
            continue;
        }
        if (e.type == SDL_KEYDOWN && !e.key.repeat && e.key.keysym.sym == SDLK_F12) {  // a screenshot of the next frame, anywhere (the Gallery lists them)
            screenshotQueued = true;
            continue;
        }
#ifndef __ANDROID__
        // F11 or Alt+Enter: toggle full screen anywhere, saved like Options > Full screen (Anthony, 2026-11-29).
        if (e.type == SDL_KEYDOWN && !e.key.repeat &&
            (e.key.keysym.sym == SDLK_F11 ||
             ((e.key.keysym.sym == SDLK_RETURN || e.key.keysym.sym == SDLK_KP_ENTER) && (e.key.keysym.mod & KMOD_ALT)))) {
            config.fullscreen = !config.fullscreen;
            applyWindow();
            saveConfig();
            continue;
        }
#endif
        if (e.type == SDL_KEYDOWN && !e.key.repeat && e.key.keysym.sym == SDLK_F7 && !fx.blocksInput() && !workshop.active() &&
            flags().allowsDevOverlays) {  // UI kit demo (D1)
            if (kitDemo.active()) kitDemo.key(SDLK_F7);
            else kitDemo.open();
            continue;
        }
        if (e.type == SDL_KEYDOWN && !e.key.repeat && e.key.keysym.sym == SDLK_F8 && !fx.blocksInput() && !workshop.active() && !kitDemo.active() &&
            flags().allowsDevOverlays && screen == ScreenId::Title) {  // hidden shortcut: Profile on the Stats tab
            openStats();
            continue;
        }
        if (kitDemo.active()) {
            if (e.type == SDL_KEYDOWN && !e.key.repeat) kitDemo.key(e.key.keysym.sym);
            if (e.type == SDL_MOUSEMOTION || e.type == SDL_MOUSEBUTTONDOWN || e.type == SDL_MOUSEBUTTONUP) {
                SDL_Event h = e;
                window.toUi(h);
                const bool motion = e.type == SDL_MOUSEMOTION;
                kitDemo.pointer(motion ? h.motion.x : h.button.x, motion ? h.motion.y : h.button.y,
                                e.type == SDL_MOUSEBUTTONDOWN, e.type == SDL_MOUSEBUTTONUP);
            }
            if (e.type == SDL_CONTROLLERBUTTONDOWN &&
                (e.cbutton.button == SDL_CONTROLLER_BUTTON_B || e.cbutton.button == SDL_CONTROLLER_BUTTON_BACK))
                kitDemo.key(SDLK_ESCAPE);
            continue;
        }
        if (osk.active()) {  // the on-screen keyboard owns all input while it is open
            oskEvent(e);
            continue;
        }
        if (current().earlyEvent(e)) continue;  // before F6 / the workshop (Options' text boxes)
        if(e.type==SDL_KEYDOWN && !e.key.repeat && e.key.keysym.sym==SDLK_F6 && !fx.blocksInput()){
            if(workshop.active())workshop.key(SDLK_F6);
            else if(flags().allowsWorkshop&&flags().allowsDevOverlays)workshop.open();  // dev tool: hidden F6 only
            continue;
        }
        if(workshop.active()){
            if(e.type==SDL_KEYDOWN&&!e.key.repeat)workshop.key(e.key.keysym.sym);
            if(e.type==SDL_MOUSEMOTION||e.type==SDL_MOUSEBUTTONDOWN){SDL_Event h=e;window.toUi(h);const bool mo=e.type==SDL_MOUSEMOTION;workshop.pointer(mo?h.motion.x:h.button.x,mo?h.motion.y:h.button.y,!mo&&h.button.button==SDL_BUTTON_LEFT);}  // D13
            if(e.type==SDL_MOUSEWHEEL)workshop.wheel(e.wheel.y);
            // Keep controller events flowing through the existing pad mapper.
            if(e.type!=SDL_CONTROLLERBUTTONDOWN&&e.type!=SDL_CONTROLLERBUTTONUP&&e.type!=SDL_CONTROLLERAXISMOTION&&e.type!=SDL_CONTROLLERDEVICEADDED&&e.type!=SDL_CONTROLLERDEVICEREMOVED)continue;
        }
#ifdef __ANDROID__
        // TV remote in the editor (Beta 5): arrows move the cursor (tickDpadCursor), OK = click, Menu = right-click.
        // Not while a text box takes the keys (search, property search, names...): there the arrows move the caret.
        if (screen == ScreenId::Editor && editor && editor->editing() && !editor->inventoryOpen() && !editor->popoverOpen() &&
            !editor->searchActive() && !SDL_IsTextInputActive() && (e.type == SDL_KEYDOWN || e.type == SDL_KEYUP)) {
            const bool down = e.type == SDL_KEYDOWN;
            const SDL_Keycode s = e.key.keysym.sym;
            const int dir = s == SDLK_LEFT ? 0 : s == SDLK_RIGHT ? 1 : s == SDLK_UP ? 2 : s == SDLK_DOWN ? 3 : -1;
            if (dir >= 0) { dpadCursor[dir] = down; continue; }
            if (s == SDLK_SELECT || s == SDLK_KP_ENTER || s == SDLK_MENU) {
                if (!e.key.repeat) padMouse(down ? SDL_MOUSEBUTTONDOWN : SDL_MOUSEBUTTONUP, s == SDLK_MENU ? SDL_BUTTON_RIGHT : SDL_BUTTON_LEFT);
                continue;
            }
        }
        // TV remote: Back = Esc; OK (d-pad centre) = Enter in menus, Jump while playing; Menu / Play = Enter.
        if ((e.type == SDL_KEYDOWN || e.type == SDL_KEYUP) && e.key.keysym.sym == SDLK_AC_BACK)
            e.key.keysym.sym = SDLK_ESCAPE, e.key.keysym.scancode = SDL_SCANCODE_ESCAPE;
        if ((e.type == SDL_KEYDOWN || e.type == SDL_KEYUP) &&
            (e.key.keysym.sym == SDLK_SELECT || e.key.keysym.sym == SDLK_KP_ENTER)) {
            const bool playing = screen == ScreenId::Play || (screen == ScreenId::Editor && editor->playtesting());
            e.key.keysym.sym = playing ? defaultKeys[mvr::GameConfig::kJump] : SDLK_RETURN;
            e.key.keysym.scancode = SDL_GetScancodeFromKey(e.key.keysym.sym);
        }
        if ((e.type == SDL_KEYDOWN || e.type == SDL_KEYUP) &&
            (e.key.keysym.sym == SDLK_MENU || e.key.keysym.sym == SDLK_AUDIOPLAY))
            e.key.keysym.sym = SDLK_RETURN, e.key.keysym.scancode = SDL_SCANCODE_RETURN;
#endif
#ifdef __3DS__
        // 3DS editor: the stylus on the bottom screen's copy of the top screen is the mouse (platform/3ds/N3dsSystem.h).
        if (screen == ScreenId::Editor && mvr::n3ds::stylusToMouse(e) && e.type == SDL_FIRSTEVENT) continue;
#endif
        // Touch: fingers drive the overlay. SDL's synthetic mouse events from a finger that is on a control are
        // dropped, so one press is not also a click (a tap elsewhere still clicks a menu row).
        if (e.type == SDL_FINGERDOWN || e.type == SDL_FINGERMOTION || e.type == SDL_FINGERUP) {
            if (flags().touchOverlay && !mvr::Window::hasBottomScreen()) touchFinger(e);  // 3DS: real buttons
            else if (touch.controlFingers() > 0) releaseTouch();  // the overlay went away under a finger
            continue;
        }
        if ((e.type == SDL_MOUSEBUTTONDOWN || e.type == SDL_MOUSEBUTTONUP || e.type == SDL_MOUSEMOTION) &&
            e.button.which == SDL_TOUCH_MOUSEID && touch.controlFingers() > 0)
            continue;
        if (pads.handleEvent(e, padEvents)) {
            for (const mvr::PadEvent& p : padEvents) {
                padRepeat.onEvent(p, SDL_GetTicks());
                onPad(p);
            }
            padEvents.clear();
            continue;
        }
        // A key or click switches the hints to keyboard words; a lone modifier (Win / Alt / Shift / Ctrl) or Print Screen
        // does not: an OS screenshot (Win+Shift+S, Game Bar) taken while playing on a pad kept showing "Enter" (Anthony).
        if (e.type == SDL_MOUSEBUTTONDOWN ||
            (e.type == SDL_KEYDOWN && !(e.key.keysym.sym >= SDLK_LCTRL && e.key.keysym.sym <= SDLK_RGUI) &&
             e.key.keysym.sym != SDLK_PRINTSCREEN))
            mvr::PadPrompts::keyboardUsed();
        if (current().event(e)) continue;  // the screen's own input (game/screens/<Name>.cpp)
        if (e.type != SDL_KEYDOWN && e.type != SDL_KEYUP) continue;
        const SDL_Keycode sym = e.key.keysym.sym;
        const int action = config.actionForKey(sym);
        if (e.type == SDL_KEYDOWN && !e.key.repeat) {
            ui.any = true;
            if (sym == SDLK_UP || action == mvr::GameConfig::kUp) ui.up = true;
            if (sym == SDLK_DOWN || action == mvr::GameConfig::kDown) ui.down = true;
            if (sym == SDLK_LEFT || action == mvr::GameConfig::kLeft) ui.left = true;
            if (sym == SDLK_RIGHT || action == mvr::GameConfig::kRight) ui.right = true;
            if (sym == SDLK_RETURN || sym == SDLK_z || sym == SDLK_SPACE || (action == mvr::GameConfig::kJump && sym != SDLK_x))  // X is Back in menus (and Jump by default)
                ui.confirm = true;
            if (sym == SDLK_ESCAPE || sym == SDLK_x || sym == SDLK_BACKSPACE) ui.cancel = true;
            if (sym == SDLK_q || sym == SDLK_PAGEUP) ui.prevTab = true;  // tabbed screens (Options, D1)
            if (sym == SDLK_e || sym == SDLK_PAGEDOWN) ui.nextTab = true;
        }
        current().key(e, action);  // keys left after the menu input (Play: pause, keys to the level)
    }
    pollPadRepeat();
    return !quit;
}

bool AppContext::wantsOsk() {
#if defined(__ANDROID__) || defined(__3DS__) || defined(__WIIU__) || defined(__WII__)
    return true;  // TV boxes, handhelds and consoles: no keyboard to count on
#else
    return mvr::PadPrompts::active;
#endif
}

void AppContext::oskEvent(const SDL_Event& e) {
    if (e.type == SDL_TEXTINPUT) { osk.typeText(e.text.text); return; }
    if (e.type == SDL_KEYDOWN) {
        mvr::PadPrompts::keyboardUsed();
        osk.key(e.key.keysym.sym, (e.key.keysym.mod & KMOD_CTRL) != 0);
        return;
    }
    if (e.type == SDL_MOUSEMOTION || e.type == SDL_MOUSEBUTTONDOWN) {
        const bool motion = e.type == SDL_MOUSEMOTION;
        float x = 0, y = 0;
#ifdef __3DS__
        x = static_cast<float>(motion ? e.motion.x : e.button.x);  // the stylus: bottom-screen pixels
        y = static_cast<float>(motion ? e.motion.y : e.button.y);
#else
        SDL_Event h = e;
        window.toUi(h);
        const float k = static_cast<float>(mvr::screenLayout().uiScale) / std::max(0.01f, osk.drawScale());  // UI units -> kit units
        x = static_cast<float>(motion ? h.motion.x : h.button.x) * k;
        y = static_cast<float>(motion ? h.motion.y : h.button.y) * k;
#endif
        osk.pointer(x, y, !motion && e.button.button == SDL_BUTTON_LEFT);
        return;
    }
    if (pads.handleEvent(e, padEvents)) {
        for (const mvr::PadEvent& p : padEvents) {
            padRepeat.onEvent(p, SDL_GetTicks());
            onPad(p);  // -> osk.pad
        }
        padEvents.clear();
    }
}

void AppContext::pollPadRepeat() {
    // Not while playing (the level reads held keys) or on the editor canvas (arrow keys are already held there).
    const bool inGame = screen == ScreenId::Play ||
                        (screen == ScreenId::Editor && (editor->playtesting() ||
                                                        (editor->editing() && !editor->inventoryOpen() && !editor->popoverOpen())));
    if (inGame || !config.usePad || kitDemo.active()) { padRepeat.clear(); return; }
    std::vector<mvr::PadEvent> due;
    padRepeat.poll(SDL_GetTicks(), due);
    for (const mvr::PadEvent& p : due) onPad(p);
}

}  // namespace mvr
