// LEVELS hub (title > Levels): My levels, game levels by pack, online levels.
// D1b: was the `Levels` code of app/main.cpp (tick, frame, event loop).
#include "game/screens/AppContext.h"
#include "game/screens/Screens.h"
#include "engine/platform/GamePad.h"
#include "engine/platform/TouchControls.h"
#include "engine/ui/Kit.h"
#include <filesystem>

namespace mvr::screens {

namespace fs = std::filesystem;

bool Levels::event(SDL_Event& e) {
    {  // mouse, typing and hot keys; the rest becomes menu input
        SDL_Event h = e;
        a.window.toUi(h);
        if (a.levelsHub->handleEvent(h) || a.levelsHub->wantsText()) return true;
    }
    return false;
}

bool Levels::pad(const PadEvent& p) {
    return p.down && a.levelsHub->padButton(p.button);
}

bool Levels::touch(const TouchEdge& t) {
    if (!t.down) return false;
    using namespace mvr::PadButton;
    int pad = -1;  // the levels hub takes pad buttons
    switch (t.button) {
        case TouchButton::Left: pad = DpadLeft; break;
        case TouchButton::Right: pad = DpadRight; break;
        case TouchButton::Up: pad = DpadUp; break;
        case TouchButton::Down: pad = DpadDown; break;
        case TouchButton::Jump: pad = A; break;
        case TouchButton::Run:
        case TouchButton::Back: pad = B; break;
        case TouchButton::Start: pad = Start; break;
        default: break;
    }
    return pad >= 0 && a.levelsHub->padButton(pad);
}

void Levels::textField(int i) {  // the text window's fields one after another on the shared keyboard, then submit
    mvr::LevelsHub* hub = a.levelsHub.get();
    if (i >= hub->textFieldCount()) { hub->submitTextNow(); return; }
    a.osk.open(hub->textFieldLabel(i), hub->textFieldValue(i), 64,
               hub->textIsCode() ? mvr::OnScreenKeyboard::Kind::Code : mvr::OnScreenKeyboard::Kind::Text,
               [this, hub, i](const std::string& t) { hub->setTextField(i, t); textField(i + 1); }, [hub] { hub->cancelText(); });
}

void Levels::update(const UiInput& in) {
    if (a.levelsHub->takeTypeCodeRequest())  // "Type code": the shared on-screen keyboard (a level code is long: paste still works)
        a.osk.open("Level code (MVR2-...)", "", 4096, mvr::OnScreenKeyboard::Kind::Code,
                   [this](const std::string& t) { a.levelsHub->useCode(t); });
    if (a.levelsHub->wantsText() && a.wantsOsk() && !a.osk.active()) textField(0);  // search / rename / online code: shared keyboard
    switch (a.levelsHub->update(in)) {
#if MVR_LAN
        case mvr::LevelsHub::Action::LanGames: a.openLan(); break;
#endif
        case mvr::LevelsHub::Action::Back:
            if (a.attractStale) {  // b6-exithang: a stage was left for the hub; the title stage loads behind a fade (its loading card)
                a.fadeThrough([&] { a.openAttract(); a.title->showMenu(); a.screen = ScreenId::Title; });
            } else {
                a.title->showMenu();
                a.screen = ScreenId::Title;
            }
            break;
        case mvr::LevelsHub::Action::ImportOld: a.importOldLevels(); break;
        case mvr::LevelsHub::Action::ClearCheck:
            a.fromHub = true;
            a.playFrom = AppContext::PlayFrom::Levels;
            a.clearCheck = true;
            a.clearCheckFile = fs::path(a.levelsHub->chosenPath()).string();
            a.startFromTitle(a.viewer.addLevelFile(a.levelsHub->chosenPath()));
            break;
        case mvr::LevelsHub::Action::Play:
            a.fromHub = true;
            a.playFrom = AppContext::PlayFrom::Levels;
            a.clearCheck = false;
            a.startFromTitle(a.viewer.addLevelFile(a.levelsHub->chosenPath()));
            break;
        case mvr::LevelsHub::Action::Edit:  // Edit (own level) or Edit a copy (any other): one place decides (Open in Editor)
            a.openInEditor(a.levelsHub->chosenPath(), true);
            break;
        case mvr::LevelsHub::Action::NewLevel:
            a.fadeThrough([&] {
                a.fromHub = true;
                a.viewer.newLevel(a.levelsHub->newLevelName());
                a.editor->open();
                a.screen = ScreenId::Editor;
            });
            break;
        default: break;
    }
}

void Levels::music() {
    a.audio.playBGM(mvr::LevelsHub::kBgm);
}

const MenuScreenBase* Levels::menu() {
    return a.levelsHub.get();
}

void Levels::drawUi(SDL_Renderer* r, [[maybe_unused]] int uw, [[maybe_unused]] int uh) {
    // D13: the kit list + detail screen over the whole canvas (the pointer comes in UI units, no menu offset).
    mvr::kit::setStyle(a.viewer.styleName(), 0, a.config.uiAccent);
    a.levelsHub->draw(r, a.skin);
}

}  // namespace mvr::screens
