// The tick and the frame (D1b: were main()'s loop.run tick / render).
#include <SDL.h>
#include <SDL_image.h>
#include <SDL_mixer.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include <sys/stat.h>
#include "engine/assets/AbilityFlag.h"
#include "engine/audio/Audio.h"
#include "engine/core/GameLoop.h"
#include "engine/platform/GamePad.h"
#include "engine/platform/TouchControls.h"
#include "engine/platform/Window.h"
#include "engine/render/TextureCache.h"
#include "engine/ui/UiKit.h"
#include "engine/ui/Anim.h"
#include "engine/ui/Kit.h"
#include "engine/ui/Loading.h"
#include "game/screens/Screenshot.h"
#include "game/screens/BugReport.h"
#include <filesystem>
#include "game/profile/Shop.h"
#include "game/states/KitDemo.h"
#include "game/ui/OptionsPreview.h"
#include "game/states/StatsScreen.h"
#include "game/states/NavReturn.h"
#include "game/profile/Stats.h"
#include "game/editor/Editor.h"
#include "game/editor/EditorLook.h"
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
#include "engine/assets/StyleCatalog.h"

namespace mvr {

namespace fs = std::filesystem;

// The area each screen belongs to: its accent colour (design pass, area colours). Title / play / pause: the style's.
static mvr::kit::Area areaFor(mvr::ScreenId id) {
    using mvr::ScreenId;
    using A = mvr::kit::Area;
    switch (id) {
        case ScreenId::Adventure: case ScreenId::Worlds: case ScreenId::Map: return A::Adventure;
        case ScreenId::Levels: case ScreenId::MyLevels: case ScreenId::StageSelect: return A::Levels;
        case ScreenId::StagePack: return A::StagePack;
        case ScreenId::Challenge: case ScreenId::Planet: case ScreenId::Summary: return A::Challenge;
        case ScreenId::Editor: return A::Editor;
        case ScreenId::Options: case ScreenId::Controls: case ScreenId::Credits: case ScreenId::Server: case ScreenId::Music:
        case ScreenId::Mail: case ScreenId::Social: case ScreenId::Help: case ScreenId::Gallery: case ScreenId::Shop:
        case ScreenId::Profile: case ScreenId::Name: case ScreenId::PickIcon: case ScreenId::Changelog: case ScreenId::Update: return A::Options;
        default: return A::None;
    }
}

void AppContext::tick() {
    if (args.botWatch && screen == ScreenId::Editor && editor) {  // --bot-watch: "Watch bot play" at once, quit once it is over
        static int phase = 0, wait = 0, tries = 0;
        if (phase == 0 && ++wait > 30) {
            editor->watchBot();
            phase = editor->botBusy() ? 1 : 0;
            if (phase) wait = 0;
            else if (++tries >= 3) quit = true;  // the bot would not start (classic layout, not in Edit mode): give up
            else wait = 0;
        }
        else if (phase == 1 && !editor->botBusy() && ++wait > 90) {  // 1.5 s on the result, then stop
            quit = true;
            if (!args.botResultFile.empty())  // --bot-result <file>: the verdict for tools/levelbot_video.py
                if (FILE* f = std::fopen(args.botResultFile.c_str(), "w")) {
                    const auto& res = editor->botResult();
                    std::fprintf(f, "verdict=%s\ntries=%d\nticks=%d\ntext=%s\n", res.verdict == 1 ? "cleared" : res.verdict == 2 ? "not cleared" : "none",
                                 res.tries, res.ticks, res.text.c_str());
                    std::fclose(f);
                }
        }
    }
    if (padScript.active()) {  // --pad-script: one step a tick; the walk over -> quit
        const char* over = osk.active() ? "Keyboard" : workshop.active() ? "Workshop" : kitDemo.active() ? "KitDemo" : "";
#if MVR_LAN
        if (!*over) over = lanGame.scriptScreen();
#endif
        if (padScript.step(screen, over)) quit = true;
    }
#if MVR_LAN
    lanGame.tick(viewer, lanPlay(), profile::current().name, saveDir, std::max(config.volumeBGM, config.volumeSE));
    if (lanGame.takeLeave()) {
        ui = {};
        if (screen == ScreenId::Play) leavePlay();
        else if (screen == ScreenId::Editor && editor->playtesting()) {
            auto escape = keyEvent(SDLK_ESCAPE, true);
            current().event(escape);
        }
        return;
    }
    if (lanGame.suspended()) {
        ui = {};
        audio.pauseBGM(true);
        if (mvr::stats::takeDirty()) saveConfig();
        return;
    }
#endif
    // The touch overlay's ITEM button: only in a stage with the Item Box card (or while play-testing one in the editor).
    touch.setItemButton((screen == ScreenId::Play || (screen == ScreenId::Editor && editor->playtesting())) &&
                        viewer.hasAbility(mvr::ability::ItemBox));
    mvr::Audio::get().pump();  // a song waiting for its background decode starts here, on any screen
    if(int launch=workshop.takeLaunch();launch>=0){
        endRun();run=Run::None;fromHub=false;viewer.newGame();if(!openLevelOrToast((size_t)launch)){ui={};return;}workshop.started();viewer.setStopAtGoal(true);viewer.setPlaying(true);viewer.releaseInput();screen=ScreenId::Play;ui={};return;
    }
    if(workshop.active()){ui={};return;}
    if (osk.active()) { ui = {}; return; }  // the on-screen keyboard is up: the screen behind waits

    const mvr::UiInput in = ui;
    const ScreenId ticked = screen;  // the screen that gets this frame's update (its sound cue is read below)
    ui = {};
    if (fx.blocksInput() && fx.finished()) {  // covered: switch screens (no fade in follows unless asked)
        auto then = std::move(afterFx);
        afterFx = nullptr;
        fx.clear();
        if (then) then();
    }
    fx.tick();
    if (fx.blocksInput()) return;
    const bool overTitle = flags().overTitle;  // the demo keeps playing behind these screens (ScreenFlags.h)
    if (!overTitle && viewer.demo()) {  // a real stage / the editor took the viewer over: drop the demo's held keys
        viewer.setDemo(false);
        viewer.releaseInput();
    }
    // b6-exithang: the LEVELS hub covers the whole screen, so the title stage does not run (or rotate: each new title stage
    // is a full blocking level load) behind it. A screen that shows the title stage loads it first if a stage left it stale.
    if (overTitle && screen != ScreenId::Levels) {
        if (attractStale) openAttract();
        tickAttract();
    }
    if (mvr::update::Info found; updateChecker.poll(found)) {  // a newer version exists: say so on the title
        updateInfo = found;
        updateAvailable = true;
        title->setUpdateNotice("Update available: " + found.version + "  (U / tap)");
    }
    current().update(in);  // the screen's own update (game/screens/<Name>.cpp)
    // Menu sound cues: the screen updated this frame says which (MenuTok / MenuTak / ...).
    const mvr::MenuScreenBase* menu = screens.get(ticked)->menu();
    if (menu && !menu->sound().empty()) mvr::playSE(menu->sound());
    // Menu music (the play state picks its own in LevelViewer::updateMusic). Names confirmed from the v7.8
    // states: GameStateTitle "Title", GameStateWorldStage "StageList", GameStateCredits "CreditsMenu",
    // GameStateGameOver "GameOver". The stage intro card is silent (inferred).
    current().music();  // the screen's own (most screens: none)
    // The pause menu and what opens from it: Options > Sound > Music when paused. Lower fades the music to ~30% and back on
    // Continue; Off holds it where it is (Demo 2.1: FMOD Channel::setPaused, confirmed); Keep playing leaves it.
    pauseMusic.tick(config.pauseMusic, flags().pausesMusic, 1.0f / 60);
    audio.pauseBGM(pauseMusic.held);
    audio.setBgmGain(pauseMusic.gain);
}

// A frame: the world at 416x240 (scaled up whole-number sharp), then HUD / menus / editor on the UI canvas
// (engine/platform/Screen.h). Menus are laid out for 416x240 and drawn in the centred menu area; dims cover
// the whole canvas.
namespace {
// Testing (load-flash proof): MVR_FRAME_DUMP=<dir> writes every presented frame to <dir>/f_<n>.bmp, in order.
void dumpFrame(SDL_Renderer* r) {
    static const char* dir = std::getenv("MVR_FRAME_DUMP");
    if (!dir || !*dir) return;
    static int n = 0;
    int w = 0, h = 0;
    SDL_GetRendererOutputSize(r, &w, &h);
    if (SDL_Surface* s = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_ARGB8888)) {
        SDL_RenderReadPixels(r, nullptr, SDL_PIXELFORMAT_ARGB8888, s->pixels, s->pitch);
        char name[32];
        std::snprintf(name, sizeof name, "/f_%05d.bmp", ++n);
        SDL_SaveBMP(s, (std::string(dir) + name).c_str());
        SDL_FreeSurface(s);
    }
}
// --record <file.mp4> (ours, b6): every presented frame piped to ffmpeg as raw BGRA, 60 fps; the game loop runs in lockstep
// (one tick per frame) while recording, so the video plays at true game speed however slow the capture is. PC only.
// Sound (b6 level bot videos): SDL_mixer's final mix (Mix_SetPostMix: music + sound effects, whatever device or the dummy
// driver plays) is kept from the first frame on. The mixer runs in real time, so the frames are held to 60 a second while
// recording; at exit the video and a WAV of the mix are put together (the sound stretched by the tiny drift, if any).
#if defined(_WIN32) && !defined(__3DS__)
namespace rec {
struct Sound {
    SDL_mutex* lock = nullptr;
    std::vector<int16_t> pcm;
    int freq = 44100, channels = 2;
    bool on = false;
};
Sound* sound() { static Sound* s = new Sound; return s; }  // never freed: the audio thread may still call in at exit
void SDLCALL postMix(void*, Uint8* stream, int len) {
    Sound* s = sound();
    if (!s->on || !s->lock) return;
    SDL_LockMutex(s->lock);
    const int16_t* p = reinterpret_cast<const int16_t*>(stream);
    s->pcm.insert(s->pcm.end(), p, p + len / 2);
    SDL_UnlockMutex(s->lock);
}
std::string target, videoTmp;
long frames = 0;
void writeWav(const std::string& path, const std::vector<int16_t>& pcm, int freq, int ch) {
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return;
    const uint32_t data = static_cast<uint32_t>(pcm.size() * 2), riff = 36 + data, rate = static_cast<uint32_t>(freq * ch * 2), fmtLen = 16;
    const uint16_t pcmFmt = 1, chans = static_cast<uint16_t>(ch), align = static_cast<uint16_t>(ch * 2), bits = 16;
    const uint32_t sr = static_cast<uint32_t>(freq);
    std::fwrite("RIFF", 1, 4, f); std::fwrite(&riff, 4, 1, f); std::fwrite("WAVEfmt ", 1, 8, f);
    std::fwrite(&fmtLen, 4, 1, f); std::fwrite(&pcmFmt, 2, 1, f); std::fwrite(&chans, 2, 1, f); std::fwrite(&sr, 4, 1, f);
    std::fwrite(&rate, 4, 1, f); std::fwrite(&align, 2, 1, f); std::fwrite(&bits, 2, 1, f);
    std::fwrite("data", 1, 4, f); std::fwrite(&data, 4, 1, f);
    if (!pcm.empty()) std::fwrite(pcm.data(), 2, pcm.size(), f);
    std::fclose(f);
}
// After the video pipe is closed: join the sound to it into the asked-for file (no sound = the video as it is).
void finish() {
    Sound* s = sound();
    std::vector<int16_t> pcm;
    if (s->lock) { SDL_LockMutex(s->lock); s->on = false; pcm.swap(s->pcm); SDL_UnlockMutex(s->lock); }
    std::error_code ec;
    const double videoSec = frames / 60.0, audioSec = s->channels > 0 ? pcm.size() / static_cast<double>(s->freq * s->channels) : 0.0;
    if (pcm.empty() || videoSec <= 0.0) {
        std::filesystem::rename(videoTmp, target, ec);
        if (ec) { std::filesystem::copy_file(videoTmp, target, std::filesystem::copy_options::overwrite_existing, ec); std::filesystem::remove(videoTmp, ec); }
        return;
    }
    const std::string wav = target + ".wav";
    writeWav(wav, pcm, s->freq, s->channels);
    const double tempo = std::clamp(audioSec / videoSec, 0.5, 2.0);  // the sound's length made the video's
    char filter[64];
    std::snprintf(filter, sizeof filter, "atempo=%.6f", tempo);
    const std::string cmd = "ffmpeg -loglevel error -y -i \"" + videoTmp + "\" -i \"" + wav + "\" -filter:a " + filter +
                            " -c:v copy -c:a aac -b:a 192k -shortest \"" + target + "\"";
    if (std::system(cmd.c_str()) != 0) std::filesystem::copy_file(videoTmp, target, std::filesystem::copy_options::overwrite_existing, ec);
    std::filesystem::remove(videoTmp, ec);
    std::filesystem::remove(wav, ec);
}
}  // namespace rec
#endif
void recordFrame(SDL_Renderer* r, const std::string& file) {
#if defined(_WIN32) && !defined(__3DS__)
    static FILE* pipe = nullptr;
    static int pw = 0, ph = 0;
    static bool failed = false;
    static Uint64 t0 = 0;
    if (file.empty() || failed) return;
    int w = 0, h = 0;
    SDL_GetRendererOutputSize(r, &w, &h);
    w &= ~1; h &= ~1;  // yuv420p needs even sizes
    if (!pipe) {
        pw = w; ph = h;
        rec::target = file;
        rec::videoTmp = file + ".video.mp4";
        const std::string cmd = "ffmpeg -loglevel error -y -f rawvideo -pix_fmt bgra -s " + std::to_string(w) + "x" + std::to_string(h) +
                                " -r 60 -i - -c:v libx264 -preset veryfast -crf 18 -pix_fmt yuv420p -f mp4 \"" + rec::videoTmp + "\"";
        pipe = _popen(cmd.c_str(), "wb");
        if (!pipe) { failed = true; SDL_Log("record: cannot start ffmpeg (is it on PATH?)"); return; }
        std::atexit([] { if (pipe) { _pclose(pipe); pipe = nullptr; rec::finish(); } });
        rec::Sound* s = rec::sound();
        Uint16 fmt = 0;
        if (Mix_QuerySpec(&s->freq, &fmt, &s->channels) != 0 && fmt == AUDIO_S16SYS) {  // the mixer is open: keep its output
            s->lock = SDL_CreateMutex();
            s->on = true;
            Mix_SetPostMix(&rec::postMix, nullptr);
        }
        t0 = SDL_GetPerformanceCounter();
    }
    std::vector<Uint8> px(static_cast<size_t>(pw) * ph * 4);
    const SDL_Rect area{0, 0, pw, ph};
    if (SDL_RenderReadPixels(r, &area, SDL_PIXELFORMAT_ARGB8888, px.data(), pw * 4) == 0) {
        std::fwrite(px.data(), 1, px.size(), pipe);
        ++rec::frames;
    }
    // held to 60 frames a second (the mixer plays in real time): never ahead of the clock
    const double due = rec::frames / 60.0, now = static_cast<double>(SDL_GetPerformanceCounter() - t0) / static_cast<double>(SDL_GetPerformanceFrequency());
    if (due > now + 0.001) SDL_Delay(static_cast<Uint32>((due - now) * 1000.0));
#else
    (void)r; (void)file;
#endif
}
}  // namespace

void AppContext::render(double alpha) {
    SDL_Renderer* r = window.renderer();
    {  // b55: the loading spinner's one-frame paint for main-thread waits; set from the first loop frame on (never during boot)
        static bool presenterSet = false;
        if (!presenterSet) {
            presenterSet = true;
            mvr::loading::setPresenter([this] {
                SDL_Renderer* rr = window.renderer();
                // b6-loadfix: loading::pump() presents between the steps of a level load, so this frame puts the renderer's
                // state back as it found it (a loader may be part-way through its own drawing set-up).
                struct Keep {
                    SDL_Renderer* r;
                    SDL_Texture* target = SDL_GetRenderTarget(r);
                    float sx = 1, sy = 1;
                    SDL_Rect vp{}, clip{};
                    bool clipOn = false;
                    Uint8 c[4] = {0, 0, 0, 255};
                    SDL_BlendMode bm = SDL_BLENDMODE_NONE;
                    explicit Keep(SDL_Renderer* rr) : r(rr) {
                        SDL_RenderGetScale(r, &sx, &sy);
                        SDL_RenderGetViewport(r, &vp);
                        clipOn = SDL_RenderIsClipEnabled(r) == SDL_TRUE;
                        SDL_RenderGetClipRect(r, &clip);
                        SDL_GetRenderDrawColor(r, &c[0], &c[1], &c[2], &c[3]);
                        SDL_GetRenderDrawBlendMode(r, &bm);
                    }
                    ~Keep() {
                        SDL_SetRenderTarget(r, target);
                        SDL_RenderSetScale(r, sx, sy);
                        SDL_RenderSetViewport(r, &vp);
                        SDL_RenderSetClipRect(r, clipOn ? &clip : nullptr);
                        SDL_SetRenderDrawColor(r, c[0], c[1], c[2], c[3]);
                        SDL_SetRenderDrawBlendMode(r, bm);
                    }
                } keep(rr);
                window.repeatWorld();  // the last world picture (no menus), dimmed, with the panel on it
                if (mvr::loading::cleanBackdrop()) {  // a level load: plain black, never the attract stage / previous level
                    SDL_SetRenderDrawColor(rr, 0, 0, 0, 255);
                    SDL_RenderClear(rr);
                }
                mvr::loading::drawBlocking(rr);
#if !defined(__3DS__) && !defined(__WII__) && !defined(__WIIU__)  // consoles: no Mario sheet in memory, the plain card
                if (mvr::loading::cleanBackdrop()) {
                    // b6-loadfix (Anthony: "a line with Mario running across the screen for when the levels are loading"): the boot
                    // screen's running-Mario pill bar under the card, progress unknown (Mario runs across and loops).
                    if (!loadRunnerTried && menuTex) {
                        loadRunnerTried = true;
                        loadRunner = runbar::load(*menuTex, spriteDir);
                    }
                    const kit::Canvas cv = kit::begin(rr);
                    const float barW = std::min(200.0f, cv.w - 48), barH = 12.0f;
                    const float y = std::round(cv.h * 0.5f + 24 + 22);  // the card is 48 u tall, centred; ~20 u for Mario above
                    const float t = static_cast<float>(std::fmod(mvr::LoadingIndicator::nowSec(), 1000.0));
                    runbar::draw(rr, {std::round((cv.w - barW) * 0.5f), y, barW, barH}, -1.0f, t, loadRunner);
                    kit::end(rr);
                }
#endif
                if (const char* shotBase = std::getenv("MVR_LOADING_SHOT")) {  // testing: each blocking frame to <base>_<n>.bmp (proof shots)
                    static int n = 0;
                    int w = 0, h = 0;
                    SDL_GetRendererOutputSize(rr, &w, &h);
                    if (SDL_Surface* s = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_ARGB8888)) {
                        SDL_RenderReadPixels(rr, nullptr, SDL_PIXELFORMAT_ARGB8888, s->pixels, s->pitch);
                        SDL_SaveBMP(s, (std::string(shotBase) + "_" + std::to_string(++n) + ".bmp").c_str());
                        SDL_FreeSurface(s);
                    }
                }
                dumpFrame(rr);
                window.present();
            });
        }
    }
    {  // the UI motion clock (engine/ui/Anim.h): once per drawn frame, frame-rate independent
        static uint64_t lastCount = SDL_GetPerformanceCounter();
        const uint64_t count = SDL_GetPerformanceCounter();
        mvr::anim::tick(static_cast<float>(static_cast<double>(count - lastCount) / SDL_GetPerformanceFrequency()));
        lastCount = count;
    }
#ifdef __3DS__
    mvr::n3ds::mark(0);
#endif
    if (flags().makesThumbs && (thumbs->busy() || neoThumbs->busy())) {  // one level picture per frame, before the world pass
        // previewOnly: no level list, and opening a level never touches the game's music / sounds. A full viewer loaded each
        // style's SoundFont and sound folders on this (UI) thread for every picture: GAME LEVELS froze the game for seconds.
        if (!thumbViewer) thumbViewer = std::make_unique<mvr::LevelViewer>(r, args.dataDirs, /*previewOnly=*/true);
        if (thumbs->busy()) thumbs->work(*thumbViewer, 1);
        else neoThumbs->work(*thumbViewer, 1);  // the Discord list's previews for levels with no picture
    }
    viewer.setClassicDialogue(config.classicMenus);  // Options > Menu look: Classic keeps the Beta 4 pixel message box
    viewer.setPlayerName(mvr::profile::current().name);  // {UserName} in level text
    viewer.setPressToTalk(config.pressToTalk);           // Options > Game > Dialogue
    window.beginWorld();
    current().drawWorld(alpha);  // the level (AppScreen default); Intro / Result: black; Editor: its own
    if (flags().attractFade)
        attractFx.draw(r, mvr::screenLayout().worldW, mvr::screenLayout().worldH);  // attract loop fade (world only)
    window.endWorld();
#ifdef __3DS__
    mvr::n3ds::mark(1);
#endif

    window.beginUi();
    mvr::kit::backFrameReset();  // the shared Back: what this frame draws is what the next click can hit
    {   // The UI theme: one list for the menus and the editor (Options > UI theme, or the editor's View > Theme).
        static int applied = -1;
        if (applied < 0 && config.uiTheme == 0 && mvr::edlook::index() != 0) {  // the editor's old theme, moved once (review)
            config.uiTheme = mvr::edlook::index();
            saveConfig();
        }
        if (applied >= 0 && mvr::edlook::index() != applied && config.uiTheme == applied) {
            config.uiTheme = mvr::edlook::index();  // the editor picked one: the menus follow and it is saved
            saveConfig();
        }
        if (config.uiTheme != applied) {
            mvr::edlook::set(config.uiTheme);
            mvr::edlook::applyToKit(config.uiTheme);
            applied = config.uiTheme;
        }
    }
    // The area's accent colour (design pass), once per frame: overlays count (two changes a frame would restart the fade).
    mvr::kit::setArea(workshop.active() ? mvr::kit::Area::Editor : areaFor(screen));
    // The played style's own letters for the headlines (Stage Clear, Pause, intro); cheap when the style is unchanged.
    headlineFonts.select(r, viewer.catalog(), args.dataDirs, viewer.styleName());
    const int uw = mvr::screenLayout().uiW, uh = mvr::screenLayout().uiH;
    if (flags().kitAccent)
        mvr::kit::setStyle(viewer.styleName(), 0, config.uiAccent);  // D13 kit screens: the accent follows the stage behind
    // A yes / no question (ScreenFlags::modal: Ask, Confirm) is the top layer: the closing menu's fade below goes under it
    // (b6-polish3: Options > Wonder 3D > "Restart now" had the fading Options drawn over the question).
    const bool modalTop = flags().modal;
    auto drawCurrent = [&] {
#ifdef __3DS__
        if (!display.menuOnBottom())  // 3DS (Beta 5): most menus are on the touch screen, the game stays up here
#endif
        current().drawUi(r, uw, uh);  // the screen's own drawing (game/screens/<Name>.cpp)
    };
    if (!modalTop) drawCurrent();
    {   // Close animation (b55, ours): the menu that was just left fades out over 0.15 s on top of what comes next. Visual only: it
        // is the old screen's own drawing at a falling opacity, never ticked, so input goes to the new screen at once.
        static ScreenId lastShown = screen, ghost = screen;
        static float ghostT0 = -1;
        if (screen != lastShown) {
            const bool menu = lastShown == ScreenId::Options || lastShown == ScreenId::Controls || lastShown == ScreenId::Credits ||
                              lastShown == ScreenId::Server || lastShown == ScreenId::Music || lastShown == ScreenId::Mail ||
                              lastShown == ScreenId::Social || lastShown == ScreenId::Help || lastShown == ScreenId::Gallery ||
                              lastShown == ScreenId::Shop || lastShown == ScreenId::Profile || lastShown == ScreenId::Changelog ||
                              lastShown == ScreenId::Update || lastShown == ScreenId::Adventure;
            if (menu && mvr::anim::menuAnimations() && !mvr::anim::reduceMotion() && !fx.active()) { ghost = lastShown; ghostT0 = mvr::anim::now(); }
            lastShown = screen;
        }
        if (ghostT0 >= 0) {
            const float p = (mvr::anim::now() - ghostT0) / mvr::anim::kMenuOpen;
            if (p >= 1 || screen == ghost) {
                ghostT0 = -1;
            } else {
                mvr::kit::Opacity op(1.0f - mvr::anim::kOut.at(p));
#ifdef __3DS__
                if (!display.menuOnBottom())  // as above: a bottom-screen menu never fades over the top screen
#endif
                screens.get(ghost)->drawUi(r, uw, uh);
            }
        }
    }
    if (modalTop) drawCurrent();  // over the fading menu (see above)
    fx.draw(r, uw, uh);  // transitions cover the whole canvas, menus included
    if(workshop.active()){mvr::kit::setStyle(viewer.styleName(),0,config.uiAccent);workshop.draw(r,skin);}  // D13: kit screen
    if (kitDemo.active()) kitDemo.draw(r, skin);
    if (osk.active()) osk.draw(r, skin);  // the on-screen keyboard over everything (3DS: also on the touch screen)
    if (flags().savesStats && mvr::stats::takeDirty()) saveConfig();  // the counters are saved between stages (D3)
    if (flags().savesStats && mvr::mail::takeDirty()) saveConfig();   // read / deleted mail
    if (flags().savesStats && mvr::shop::takeDirty()) saveConfig();   // coins spent, bought items
    window.endUi();
#if MVR_LAN
    if (lanGame.hosting() && lanPlay()) lanGame.capture(r, viewer);
    lanGame.draw(r);
#endif
#ifdef __3DS__
    mvr::n3ds::mark(2);
#endif
    display.drawTouchOverlay(r, flags());  // the on-screen touch controls (game/screens/Display.cpp)
    display.drawSecondary(r, flags());     // the 3DS bottom screen
#ifdef __WII__
    if (wiiInput.takeShot()) screenshotQueued = true;  // wii_script.txt (platform/wii/WiiScript.h)
#endif
    if (screenshotQueued) {  // F12: this finished frame, before it is presented
        screenshotQueued = false;
        const std::string shot = mvr::saveScreenshot(r);
        SDL_Log("Screenshot: %s", shot.empty() ? "could not be saved" : shot.c_str());
        if (!shot.empty()) mvr::anim::cue(mvr::UiSfx::Pop);
        gameToasts.push(shot.empty() ? "The screenshot could not be saved" : "Saved to Gallery", shot.empty());  // from the next frame on
    }
    if (bugReportQueued) {  // Shift+F12 / Pause > Report a bug: this finished frame + the level + the log, one zip (game/screens/BugReport.h)
        bugReportQueued = false;
#ifdef MVR_BUILD
        const std::string build = std::string(MVR_VERSION MVR_PRERELEASE " build ") + MVR_BUILD;
#else
        const std::string build = MVR_VERSION MVR_PRERELEASE;
#endif
        const std::string zip = mvr::bugreport::save(r, viewer, build, workshop.active() ? "editor" : viewer.playing() ? "play" : "menu");
        if (zip.empty()) {
            gameToasts.push("The bug report could not be saved", true);
        } else {
            mvr::anim::cue(mvr::UiSfx::Pop);
            const std::filesystem::path p(zip);
            gameToasts.push("Saved " + p.filename().string() + " in BugReports: send this file to AntonRetro", false);
            const std::string url = "file:///" + p.parent_path().generic_string();  // opens the folder (the toast's "Open folder")
            SDL_OpenURL(url.c_str());
        }
    }
    if (const std::string hop = viewer.takeHopNotice(); !hop.empty()) gameToasts.push(hop, true);  // a skipped stage hop (b6-polish3)
    for (const std::string& name : mvr::vfs::takeRecovered())  // save safety: a damaged file was opened from its .bak
        gameToasts.push("Recovered " + name + " from its backup (the last save was damaged)", true);
    {  // Options > FPS overlay (Beta 5.5): frames a second and the smoothed frame time, top-left, over everything
        static Uint64 last = 0;
        static double avgMs = 16.7;
        const Uint64 now = SDL_GetPerformanceCounter();
        if (last) {
            const double ms = static_cast<double>(now - last) * 1000.0 / static_cast<double>(SDL_GetPerformanceFrequency());
            avgMs += (std::min(ms, 250.0) - avgMs) * 0.05;
        }
        last = now;
        if (config.showFps) {
            char buf[48];
            std::snprintf(buf, sizeof buf, "%.0f FPS  %.1f ms", 1000.0 / std::max(0.1, avgMs), avgMs);
            mvr::kit::loadFonts(r);
            const mvr::kit::Canvas cv = mvr::kit::begin(r);
            mvr::kit::fill(r, {3.0f, 3.0f, mvr::kit::textW(buf, 9.0f, mvr::kit::Weight::Bold) + 6.0f, 13.0f}, mvr::kit::argb(0x000000, 160));
            mvr::kit::text(r, buf, 6.0f, 4.5f, 9.0f, mvr::kit::argb(0xFFFFFF), mvr::kit::Align::Left, mvr::kit::Weight::Bold);
            mvr::kit::end(r);
            (void)cv;
        }
    }
#ifdef __3DS__
    if (!display.loadingOnBottom())  // 3DS: the spinner goes to the touch screen when the menu is there (Display::drawSecondary)
#endif
    mvr::loading::drawOverlay(r);  // b55: the "Loading ..." spinner while anything makes the player wait (engine/ui/Loading.h)
    if (gameToasts.size() > 0) {  // the game's toasts, over everything (the screenshot above never shows them)
        mvr::kit::loadFonts(r);
        const mvr::kit::Canvas cv = mvr::kit::begin(r);
        gameToasts.update(1.0f / 60);
        gameToasts.draw(r, cv.w - 8, cv.h - 8);
        mvr::kit::end(r);
    }
    if (const std::string shot = padScript.takeShot(); !shot.empty()) {  // --pad-script "shot": this frame to a BMP
#ifdef __3DS__
        mvr::n3ds::saveScreens(shot);  // both screens, as last shown (the 3DS framebuffers)
#else
        int w = 0, h = 0;
        SDL_GetRendererOutputSize(r, &w, &h);
        if (SDL_Surface* s = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_ARGB8888)) {
            SDL_RenderReadPixels(r, nullptr, SDL_PIXELFORMAT_ARGB8888, s->pixels, s->pitch);
            SDL_SaveBMP(s, shot.c_str());
            SDL_FreeSurface(s);
        }
#endif
    }
    dumpFrame(r);  // testing: MVR_FRAME_DUMP=<dir> saves every presented frame
    recordFrame(r, args.recordFile);  // --record <file.mp4>: the frame into the video
    window.present();
}

}  // namespace mvr
