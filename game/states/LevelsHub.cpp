#include "game/lan/Platform.h"
#include <unordered_set>
#include <thread>
#include "game/states/LevelsHub.h"
#include "game/profile/Profile.h"
#include "game/profile/Stats.h"
#include "engine/platform/Vfs.h"
#include "engine/ui/Loading.h"
#include <SDL.h>
#include <SDL_image.h>
#include <ctime>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <random>
#include <nlohmann/json.hpp>
#include "engine/assets/StyleCatalog.h"
#include "engine/platform/FileDialog.h"
#include "engine/platform/GamePad.h"
#include "engine/platform/Screen.h"
#include "engine/render/TextureCache.h"
#include "game/levels/LevelThumbnails.h"
#include "game/levels/NeoarcImport.h"
#include "game/levels/VerifiedLevels.h"
#include "game/ui/TitleLogos.h"
#include "engine/assets/Level.h"
#include "game/profile/Profile.h"

namespace mvr {

namespace fs = std::filesystem;

namespace {

using kit::FRect;
using kit::Icon;
constexpr float kSmall = 13.0f / 3, kBody = 14.0f / 3;
constexpr int kToastFrames = 180;
constexpr float kThumbAspect = 104.0f / 60.0f;  // LevelThumbnails::kW / kH

// The on-screen keyboard: rows of characters, then Space / Del / a-A / Next / OK / Cancel.
constexpr const char* kKeyChars = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.";
constexpr int kCharKeys = 39;
enum SpecialKey { kKeySpace = kCharKeys, kKeyDel, kKeyCase, kKeyNext, kKeyOk, kKeyCancel, kKeyTotal };
constexpr int kSpecialCount = kKeyTotal - kCharKeys;

void popUtf8(std::string& s) {
    while (!s.empty() && (static_cast<unsigned char>(s.back()) & 0xC0) == 0x80) s.pop_back();
    if (!s.empty()) s.pop_back();
}

std::string metaLine(const LevelInfo& lv) {
    if (!lv.metaLoaded) return "...";
    std::string s = std::to_string(lv.pagesW) + "x" + std::to_string(lv.pagesH) + " pages";
    s += "  " + formatDate(lv.mtime) + "  " + formatBytes(lv.bytes);
    return s;
}

std::string styleLabel(const std::string& style, const std::string& theme) {
    std::string s = style.empty() ? "?" : style;
    if (!theme.empty()) s += " / " + theme;
    return s;
}

std::string ratingText(double r) {
    char buf[16];
    SDL_snprintf(buf, sizeof buf, "%.1f", r);
    return buf;
}

// The kit accent of a game style as a chip dot (0 = none).
kit::Argb styleDot(const std::string& style) {
    const uint32_t seed = kit::styleSeed(style);
    return seed ? kit::argb(kit::clampAccent(seed)) : 0;
}

float chipW(std::string_view label, bool dot, float size = kSmall) {
    return (dot ? 8.0f / 3 : 4.0f) + (dot ? 8.0f : 0.0f) + kit::textW(label, size, kit::Weight::Bold) + 4;
}

// The verified-levels badge (game/levels/VerifiedLevels.h): "Looks right" + check (green), "Revival" + check (blue),
// "Differs from 2.1" + info (amber), "Not checked yet" + eye-off (grey), "Broken" + warning (red). markChipW is 0 for a
// mark with no badge.
float markChipW(VerifyMark m) {
    const char* t = verified::badgeText(m);
    return *t ? chipW(t, true, kSmall - 0.3f) + 6.0f : 0.0f;
}

void markChip(SDL_Renderer* r, float x, float y, VerifyMark m) {
    const char* t = verified::badgeText(m);
    if (!*t) return;
    const kit::Look& L = kit::look();
    kit::Argb c = kit::argb(0x2F7FE0);
    Icon ic = Icon::Check;
    switch (m) {
        case VerifyMark::Verified: c = L.ok; break;
        case VerifyMark::Differs: c = L.warn; ic = Icon::Info; break;
        case VerifyMark::Unchecked: c = L.textDim; ic = Icon::EyeOff; break;
        case VerifyMark::Broken: c = L.danger; ic = Icon::Warning; break;
        default: break;
    }
    const float w = kit::chip(r, x, y, t, c, kSmall - 0.3f);
    kit::icon(r, ic, x + w + 3.0f, y + 5.0f, 5.0f, c, true);
}

// Word wrap into at most `maxLines` lines (the last one is cut with "...").
std::vector<std::string> wrapText(const std::string& text, float size, float maxW, size_t maxLines, kit::Weight w = kit::Weight::Regular) {
    std::vector<std::string> out;
    std::string cur;
    size_t i = 0;
    while (i < text.size()) {
        size_t e = text.find(' ', i);
        if (e == std::string::npos) e = text.size();
        const std::string word = text.substr(i, e - i);
        const std::string trial = cur.empty() ? word : cur + " " + word;
        if (!cur.empty() && kit::textW(trial, size, w) > maxW) {
            out.push_back(cur);
            cur = word;
        } else {
            cur = trial;
        }
        i = e + 1;
    }
    if (!cur.empty()) out.push_back(cur);
    if (out.size() > maxLines) {
        out.resize(maxLines);
        out.back() = kit::fit(out.back() + "...", size, maxW, w);
    }
    for (std::string& l : out) l = kit::fit(l, size, maxW, w);
    return out;
}

Icon iconForAction(const std::string& label) {
    if (label.rfind("You need '", 0) == 0) return Icon::Lock;  // a locked stage (stageLockReason)
    if (label.find("Play") != std::string::npos) return Icon::Play;
    if (label == "Edit" || label == "Edit a copy") return Icon::Pencil;  // Open in Editor
    if (label == "Duplicate" || label == "Save to My Levels") return Icon::Plus;
    if (label == "Delete" || label == "Yes, delete it") return Icon::Trash;
    if (label == "Back" || label == "Back to stage list" || label == "No, keep it") return Icon::Left;
    if (label == "Rename") return Icon::Comment;
    if (label.find("code") != std::string::npos || label == "Paste code") return Icon::Mail;
    if (label.find("Export") != std::string::npos || label.find("Import") != std::string::npos || label.find("Upload") != std::string::npos ||
        label.find("Update online") != std::string::npos)
        return Icon::Cloud;
    if (label.find("Clear check") != std::string::npos) return Icon::Flag;
    if (label.find("Like") != std::string::npos) return Icon::Heart;
    if (label.find("Rate") != std::string::npos) return Icon::Star;
    if (label.find("Report") != std::string::npos) return Icon::Warning;
    if (label.find("Search stages") != std::string::npos) return Icon::Search;
    if (label.find("Save &") != std::string::npos) return Icon::Check;
    return Icon::None;
}

}  // namespace

LevelsHub::LevelsHub(std::string myDir, std::vector<std::string> dataDirs, std::shared_ptr<IStageService> service)
    : myDir_(std::move(myDir)), dataDirs_(std::move(dataDirs)), service_(std::move(service)) {
    meta_.load((fs::path(myDir_) / ".thumbs" / "meta.json").string());
}

LevelsHub::~LevelsHub() {
    meta_.save();
    for (auto& [file, tex] : pictureTex_)
        if (tex) SDL_DestroyTexture(tex);
}

void LevelsHub::loadArt(SDL_Renderer* r, const std::vector<std::string>& spriteDirs) {
    for (const std::string& dir : spriteDirs) {
        if (!vfs::exists(fs::path(dir) / "StageWorld.sprite")) continue;
        try {
            stageWorld_ = loadSprite(dir, "StageWorld");
            art_ = std::make_unique<TextureCache>(r);
            art_->setSearchPaths({dir});
            return;
        } catch (const std::exception&) {
            stageWorld_ = {};
        }
    }
}

// --- lists ---

std::vector<LevelInfo>& LevelsHub::list() { return tab_ == Tab::Game ? game_ : mine_; }
const std::vector<LevelInfo>& LevelsHub::list() const { return tab_ == Tab::Game ? game_ : mine_; }

void LevelsHub::rescanMine() {
    mine_ = scanMyLevels(myDir_);
    for (LevelInfo& lv : mine_) meta_.fill(lv);
}

void LevelsHub::ensureGame() {
    if (gameScanned_) return;
    gameScanned_ = true;
    game_ = scanGameLevels(dataDirs_);
    for (LevelInfo& lv : game_) meta_.fill(lv);
}

void LevelsHub::ensureOnline(bool force) {
    if (onlineFetched_ && !force) return;
    onlineFetched_ = true;
    if (tab_ == Tab::Online) shown_.clear();  // discard indices before the old list goes away
    online_.clear();
    onlineMark_.clear();
    onlinePreview_.clear();
    onlineError_.clear();
    const std::shared_ptr<IStageService> svc = listService();
    if (!svc) { onlineError_ = "No online service"; return; }
    if (listRemote()) {  // network: fetch on a worker thread, update() delivers the list
        onlineFetched_ = false;
        std::vector<UploadRecord> own = store_ && !onNeoarc() ? store_->uploads() : std::vector<UploadRecord>{};
        if (!job_) startJob(JobKind::List, [own](Job& j, IStageService& sv) {
            j.ok = sv.fetchList(j.list, j.error);
            if (!j.ok) return;
            for (const UploadRecord& u : own) {  // the player's uploads: marked "Yours"; ones still waiting for a moderator fetched by code
                bool found = false;
                for (StageMeta& s : j.list)
                    if (s.shareCode == u.shareCode) { s.mine = true; found = true; }
                if (found) continue;
                StageMeta s;
                std::string err;
                if (sv.findByCode(u.shareCode, s, err)) {
                    s.mine = true;
                    s.pending = true;
                    j.list.push_back(std::move(s));
                }
            }
        }, svc);
        return;
    }
    if (!svc->fetchList(online_, onlineError_)) return;
    for (const StageMeta& s : online_)
        onlinePreview_.push_back(s.previewFile.empty() ? LevelInfo{} : levelInfoFor(s.previewFile, LevelSource::Game, ""));
}

// How far the drawn list still is from where it is going (lines), or the finger's speed: the list is moving fast.
bool LevelsHub::scrollingFast() const {
    return std::fabs(static_cast<float>(first_) - scroll_) > 0.5f || (dragging_ && std::fabs(dragVel_) > 0.15f);
}

int LevelsHub::pictureBudget() const {
    const float behind = std::fabs(static_cast<float>(first_) - scroll_);
    if (behind > 2.0f || (dragging_ && std::fabs(dragVel_) > 0.6f)) return 0;  // flying past: these cards are gone next frame
    if (scrollingFast()) return (frame_ & 1) ? 1 : 0;                           // moving: one every other frame
    return 3;                                                                   // at rest: fill in quickly
}

bool LevelsHub::isSaved(const StageMeta& s) {
    if (const auto it = savedCache_.find(s.id); it != savedCache_.end()) return it->second;
    std::error_code ec;
    const bool have = fs::exists(downloadedPath((fs::path(myDir_) / "Downloaded").string(), s), ec);
    savedCache_.emplace(s.id, have);
    return have;
}

// Discord tab speed (Anthony: "way way way faster"): a list the service refreshed in the background replaces the shown one
// (from memory, focus kept), and a row looked at for a quarter of a second has its level file fetched so Play starts at once.
void LevelsHub::tickOnlineSpeed() {
    if (tab_ != Tab::Online) { prefetchId_.clear(); return; }
    const std::shared_ptr<IStageService> svc = listService();
    if (!svc) return;
    if (onlineFetched_ && !job_ && svc->takeListUpdated()) {
        const StageMeta* f = focusedStage();
        const std::string keep = f ? f->id : std::string();
        std::vector<StageMeta> list;
        std::string err;
        if (svc->fetchList(list, err)) {  // memory: no network on this thread
            shown_.clear();  // the refreshed list may be shorter or empty
            online_ = std::move(list);
            onlineMark_.clear();
            onlinePreview_.assign(online_.size(), LevelInfo{});
            applyFilter();
            for (size_t i = 0; i < shown_.size() && !keep.empty(); ++i)
                if (online_[shown_[i]].id == keep) { focus_ = static_cast<int>(i); clampView(); break; }
            if (popup_ == Popup::Detail && (!focusedStage() || focusedStage()->id != keep)) closePopup();
        }
        if (std::string n = svc->takeListNotice(); !n.empty()) showToast(n);
    }
    const StageMeta* s = popup_ == Popup::None || popup_ == Popup::Detail ? focusedStage() : nullptr;
    if (!s) { prefetchId_.clear(); return; }
    if (s->id != prefetchId_) { prefetchId_ = s->id; prefetchFrames_ = 0; return; }
    if (++prefetchFrames_ == 15) svc->prefetch(*s);
}

void LevelsHub::onlineServerChanged() {
    online_.clear();
    onlinePreview_.clear();
    iconCache_.clear();
    onlineError_.clear();
    onlineFetched_ = false;
    shown_.clear();
    if (tab_ == Tab::Online) onlineWait_ = 2;
}

// The ONLINE tab's two sources, as the footer's switch names them (Anthony, 2026-12-01).
const char* const LevelsHub::kSourceLabels[2] = {"Server", "Discord server"};

bool LevelsHub::remote() const { return service_ && service_->isRemote(); }
bool LevelsHub::listRemote() const { const auto s = listService(); return s && s->isRemote(); }
bool LevelsHub::listReadOnly() const { const auto s = listService(); return s && s->readOnly(); }

void LevelsHub::setOnlineSource(bool neoarc) {
    neoarc = neoarc && neoarc_;
    if (neoarc == onNeoarc_ || job_) return;  // a running request finishes on its own server first
    onNeoarc_ = neoarc;
    fallbackWhy_.clear();  // the player picked a source: the "fell back" note no longer applies
    filter_[static_cast<int>(Tab::Online)] = {};
    onlineSort_ = {};
    focusOf_[static_cast<int>(Tab::Online)] = firstOf_[static_cast<int>(Tab::Online)] = 0;
    if (tab_ == Tab::Online) { focus_ = 0; first_ = 0; scroll_ = 0; }
    onlineServerChanged();  // each service keeps its own list, so switching back is instant
    showToast(onNeoarc_ ? "Discord server: neoarc's Mario Multiverse community levels" : "Server: Revival levels");
}

void LevelsHub::showMyNeoarcLevels() {
    if (!onNeoarc()) return;
    LevelFilter& f = filter_[static_cast<int>(Tab::Online)];
    if (playerName_.empty()) { showToast("Set your name in Options > Profile first"); return; }
    f = {};
    f.creator = playerName_;
    applyFilter();
    showToast(shown_.empty() ? "No levels by '" + playerName_ + "' on the Discord server" : "Levels by '" + playerName_ + "': open one for \"These are mine\"");
}

void LevelsHub::importMine(const StageMeta& s) {
    if (job_) { showToast("Please wait, still working..."); return; }
    const std::string dlDir = (fs::path(myDir_) / "Downloaded").string(), myDir = myDir_, name = playerName_;
    closePopup();
    showToast("Importing your level...");
    startJob(JobKind::Import, [s, dlDir, myDir, name](Job& j, IStageService& svc) {
        std::string path = downloadedPath(dlDir, s);
        if (!fs::exists(path) && !svc.download(s, dlDir, path, j.error)) return;
        const NeoarcImportResult r = importAsMine(path, myDir, s.id, name);
        j.ok = r.ok;
        j.error = r.error;
        j.playPath = r.levelPath;
        j.message = "Imported to My levels" + std::string(r.enemies || r.pictures ? " (+" + std::to_string(r.enemies) + " custom enemies, " +
                                                                                   std::to_string(r.pictures) + " pixel art to your library)" : "");
    }, listService());
}

// ONLINE tab showing "can't connect": confirm asks the server again (on the worker thread, like the first try).
bool LevelsHub::retryOnline() {
    if (tab_ != Tab::Online || onlineError_.empty() || job_) return false;
    onlineError_.clear();
    onlineFetched_ = false;
    onlineWait_ = 2;
    sound_ = MenuSound::Confirm;
    return true;
}

void LevelsHub::startJob(JobKind kind, std::function<void(Job&, IStageService&)> work, std::shared_ptr<IStageService> svc) {
    if (!svc) svc = service_;
    if (!svc) return;
    auto job = std::make_shared<Job>();
    job_ = job;
    jobKind_ = kind;
    // b55: the corner spinner for as long as the server work runs (engine/ui/Loading.h; it only shows after 150 ms)
    const char* what = kind == JobKind::List ? "Loading stage list" : kind == JobKind::Download ? "Downloading level"
                       : kind == JobKind::Import ? "Importing level" : kind == JobKind::Upload ? "Sending level"
                       : kind == JobKind::Lookup ? "Finding level" : "Contacting server";
    const int waitId = LoadingIndicator::get().begin(what);
    std::thread([job, svc, waitId, work = std::move(work)] {
        try {
            work(*job, *svc);
        } catch (...) {
            job->ok = false;
            job->error = "Something went wrong talking to the server.";
        }
        LoadingIndicator::get().end(waitId);
        job->done = true;
    }).detach();
}

LevelsHub::Action LevelsHub::finishJob() {
    const std::shared_ptr<Job> job = std::move(job_);
    const JobKind kind = jobKind_;
    job_.reset();
    jobKind_ = JobKind::None;
    savedCache_.clear();  // a download (or delete) may have changed what is saved
    onlineMark_.clear();  // ... and which stages have a file to hash (applyFilter works the marks out again)
    switch (kind) {
        case JobKind::List:
            onlineFetched_ = true;
            online_.clear();
            onlinePreview_.clear();
            onlineError_.clear();
            if (job->ok) {
                online_ = std::move(job->list);
                if (store_)  // own levels in the public list are approved: the Pending pill goes
                    for (const StageMeta& s : online_)
                        if (s.mine && !s.pending) store_->markApproved(s.shareCode);
                onlinePreview_.assign(online_.size(), LevelInfo{});
                if (const auto svc = listService()) {
                    if (std::string n = svc->takeListNotice(); !n.empty()) showToast(n);
                }
            } else if (!onNeoarc() && neoarc_) {
                // The Revival server failed or timed out: show neoarc's Discord list instead, with a note saying so.
                const std::string& e = job->error;
                const bool timedOut = e.find("timed out") != std::string::npos || e.find("timeout") != std::string::npos;
                const bool problem = e.find("had a problem") != std::string::npos || e.find("unexpected") != std::string::npos;
                fallbackWhy_ = timedOut ? "Revival server timed out" : problem ? "Revival server had a problem" : "Revival server is not reachable";
                onNeoarc_ = true;
                filter_[static_cast<int>(Tab::Online)] = {};
                onlineSort_ = {};
                focusOf_[static_cast<int>(Tab::Online)] = firstOf_[static_cast<int>(Tab::Online)] = 0;
                if (tab_ == Tab::Online) { focus_ = 0; first_ = 0; scroll_ = 0; }
                shown_.clear();
                onlineFetched_ = false;
                if (tab_ == Tab::Online) onlineWait_ = 2;
                return Action::None;
            } else {
                onlineError_ = job->error.empty() ? "Could not load the stage list" : job->error;
            }
            applyFilter();
            return Action::None;
        case JobKind::Download:
            if (!job->ok) { showToast(job->error.empty() ? "Download failed" : job->error); return Action::None; }
            rescanMine();
            if (!playWhenDownloaded_) {  // the player left the hub meanwhile: saved, not started (b6-exithang)
                showToast("Downloaded: " + displayNameFor(fs::path(job->playPath).stem().string(), std::string()));  // no "[<id>]"
                applyFilter();
                return Action::None;
            }
            playWhenDownloaded_ = false;
            closePopup();
            chosen_ = job->playPath;
            return Action::Play;
        case JobKind::Like:
            if (!job->ok) { showToast(job->error.empty() ? "Like failed" : job->error); return Action::None; }
            for (StageMeta& s : online_)
                if (s.id == job->stageId) {
                    if (job->likes > s.likes) stats::bump(stats::StagesLiked);  // a repeat like does not count (the server keeps one per player)
                    s.likes = job->likes;
                }
            showToast("Liked! (" + std::to_string(job->likes) + ")");
            return Action::None;
        case JobKind::Import:
            if (!job->ok) { showToast(job->error.empty() ? "Import failed" : job->error); return Action::None; }
            rescanMine();
            showToast(job->message);
            return Action::None;
        case JobKind::Report:
            showToast(job->ok ? "Reported. Thank you, a moderator will look at it." : (job->error.empty() ? "Report failed" : job->error));
            return Action::None;
        case JobKind::Upload:
            if (job->ok) {
                if (!job->shareCode.empty()) SDL_SetClipboardText(job->shareCode.c_str());
                openUploadPopup("Uploaded!", job->message + (job->shareCode.empty() ? "" : " The code is copied."), {"OK", "See it online"});
                onlineFetched_ = false;  // ONLINE shows it ("Yours") next time it is opened
                if (tab_ == Tab::Online) onlineWait_ = 2;
            } else {
                openUploadPopup("Upload failed", job->message.empty() ? "The server did not answer. Check the connection and try again." : job->message,
                                {"Close", "Retry"});
            }
            return Action::None;
        case JobKind::Lookup: {
            if (!job->ok) { showToast(job->error.empty() ? "Level not available." : job->error); return Action::None; }
            size_t at = online_.size();
            for (size_t i = 0; i < online_.size(); ++i)
                if (online_[i].id == job->found.id) at = i;
            if (at == online_.size()) {
                online_.insert(online_.begin(), job->found);
                onlinePreview_.insert(onlinePreview_.begin(), LevelInfo{});
            } else {
                online_[at] = job->found;
            }
            onlineFetched_ = true;
            onlineError_.clear();
            filter_[static_cast<int>(Tab::Online)] = {};
            focus_ = 0;
            first_ = 0;
            applyFilter();
            for (size_t i = 0; i < shown_.size(); ++i)
                if (online_[shown_[i]].id == job->found.id) focus_ = static_cast<int>(i);
            clampView();
            openDetail();
            return Action::None;
        }
        default:
            return Action::None;
    }
}

void LevelsHub::open() {
    if (!stateLoaded_) loadState();
    if (!checkLoaded_) loadLevelCheck();
    if (!verifiedLoaded_) loadVerified();
    if (const std::string& n = profile::current().name; n != profile::kDefaultName) playerName_ = n;  // "My levels" on neoarc's server
    rescanMine();
    if (tab_ == Tab::Game) ensureGame();
    if (tab_ == Tab::Online && !onlineFetched_) onlineWait_ = 2;
    popup_ = Popup::None;
    zone_ = Zone::List;
    pending_ = Action::None;
    playWhenDownloaded_ = false;  // b6-exithang (see resume)
    chosen_.clear();
    applyFilter();
    sound_.clear();
    listAt_ = anim::now();
    scroll_ = static_cast<float>(first_);
    rim_.hide();
}

void LevelsHub::resume() {
    const LevelInfo* f = focusedLevel();
    const std::string keep = f ? f->path : chosen_;
    rescanMine();
    popup_ = Popup::None;
    pending_ = Action::None;
    playWhenDownloaded_ = false;  // b6-exithang: a download still running (or done meanwhile) does not start a stage now
    applyFilter();
    if (!keep.empty()) reselect(keep);
    sound_.clear();
}

// The upload pop-up (Beta 5: the 4 s toast was easy to miss and a pending level never showed in ONLINE, so "nothing
// happened"): Uploading..., then Uploaded! + the code (and the moderator wait), or the reason it failed + Retry.
void LevelsHub::openUploadPopup(const std::string& title, const std::string& msg, std::vector<std::string> buttons) {
    popTitle_ = title;
    uploadMsg_ = msg;
    popMenu_ = UiMenu{};
    popMenu_.columns = static_cast<int>(std::max<size_t>(1, buttons.size()));
    for (std::string& b : buttons) popMenu_.add(std::move(b));
    popMenu_.setFocus(static_cast<int>(popMenu_.items.size()) - 1);
    popup_ = Popup::Confirm;
    sound_ = MenuSound::Confirm;
}

void LevelsHub::setTab(Tab t) {
    const int old = static_cast<int>(tab_);
    focusOf_[old] = focus_;
    firstOf_[old] = first_;
    tab_ = t;
    if (t == Tab::Game) ensureGame();
    // The list is fetched after one frame showing "Loading stage list, Please wait." (2019 string, confirmed; the
    // original shows it while the server answers).
    if (t == Tab::Online && !onlineFetched_) onlineWait_ = 2;
    focus_ = focusOf_[static_cast<int>(t)];
    first_ = firstOf_[static_cast<int>(t)];
    zone_ = Zone::List;
    // shown_ still holds the old tab's rows: applyFilter() must not look them up in the new tab's list (GAME -> ONLINE
    // read past the end of an empty online_ and crashed).
    shown_.clear();
    applyFilter();
    listAt_ = anim::now();
    scroll_ = static_cast<float>(first_);
}

// --- ONLINE navigation ---
std::vector<std::string> LevelsHub::onlineSortNames() const {
    std::vector<std::string> v = {"Newest", "Oldest", "A-Z", "Creator", "Most liked"};
    if (!onNeoarc()) v.push_back("Most played");  // neoarc's list has no play counts
    v.push_back("Random");
    v.push_back("Game style");  // Beta 6 #28: grouped by game style, then title
    v.push_back("Theme");       // Beta 6 #28: grouped by theme, then title
    return v;
}

const char* LevelsHub::showName(int show) {
    static const char* const n[kShowCount] = {"All levels", "My uploads", "Favourites", "Not played yet", "Played", "Has picture"};
    return show >= 0 && show < kShowCount ? n[show] : n[0];
}

bool LevelsHub::isFavourite(const StageMeta& s) const {
    return favourites_.count((onNeoarc() ? "discord:" : "server:") + s.id) != 0;
}

void LevelsHub::toggleFavourite(const StageMeta& s) {
    const std::string key = (onNeoarc() ? "discord:" : "server:") + s.id;
    if (!favourites_.erase(key)) favourites_.insert(key);
    saveState();
}

// Kept between runs (Anthony: "remember state"): sort, Show filter, source, favourites. The scroll position and the other
// filters live as long as the game runs (the hub keeps them while other screens are up).
void LevelsHub::loadState() {
    stateLoaded_ = true;
    std::ifstream f(fs::path(myDir_) / ".levels_state.json", std::ios::binary);
    if (!f) return;
    const nlohmann::json j = nlohmann::json::parse(f, nullptr, false);
    if (!j.is_object()) return;
    onlineSortPick_ = std::max(0, j.value("sort", 0));
    onlineShow_ = std::clamp(j.value("show", 0), 0, kShowCount - 1);
    versionPick_ = std::clamp(j.value("version", 0), 0, static_cast<int>(versionNames().size()) - 1);
    checkPick_ = std::clamp(j.value("check", 0), 0, 2);
    gridView_ = j.value("grid", false);
    if (j.contains("favourites") && j["favourites"].is_array())
        for (const auto& k : j["favourites"])
            if (k.is_string()) favourites_.insert(k.get<std::string>());
}

void LevelsHub::saveState() const {
    nlohmann::json j = {{"sort", onlineSortPick_}, {"show", onlineShow_}, {"version", versionPick_}, {"check", checkPick_},
                        {"grid", gridView_}, {"favourites", nlohmann::json::array()}};
    for (const std::string& k : favourites_) j["favourites"].push_back(k);
    std::error_code ec;
    fs::create_directories(myDir_, ec);
    std::ofstream f(fs::path(myDir_) / ".levels_state.json", std::ios::binary | std::ios::trunc);
    if (f) f << j.dump(1);
}

const std::vector<std::string>& LevelsHub::versionNames() {
    static const std::vector<std::string> v = {"All", "Demo 1", "Demo 2", "Demo 2.1", "Full game", "Not downloaded yet"};
    return v;
}

std::string LevelsHub::stageFile(const StageMeta& s) const {
    std::error_code ec;
    const std::string dl = downloadedPath((fs::path(myDir_) / "Downloaded").string(), s);
    if (fs::exists(dl, ec)) return dl;
    if (const auto svc = listService()) return svc->localLevelFile(s);
    return {};
}

// Which game a level file was made for. The full game's levels are .map files; the demos write "Neoarc's Mario Map vX.Y":
// below v2 Demo 1, v2.0 - v2.3 Demo 2, v2.4 and up Demo 2.1 (Revival saves v2.4 too).
static std::string versionLabel(const std::string& path, const std::string& version) {
    std::string ext = fs::path(path).extension().string();
    for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (ext == ".map") return "Full game";
    const size_t v = version.rfind('v');
    if (v == std::string::npos || v + 1 >= version.size() || !std::isdigit(static_cast<unsigned char>(version[v + 1]))) return "Demo 2.1";
    const double n = std::strtod(version.c_str() + v + 1, nullptr);
    return n < 2.0 ? "Demo 1" : n < 2.35 ? "Demo 2" : "Demo 2.1";
}

std::string LevelsHub::versionOf(const StageMeta& s) {
    if (!versionsLoaded_) {
        versionsLoaded_ = true;
        std::ifstream f(fs::path(myDir_) / ".level_versions.json", std::ios::binary);
        const nlohmann::json j = f ? nlohmann::json::parse(f, nullptr, false) : nlohmann::json();
        if (j.is_object())
            for (const auto& [k, v] : j.items())
                if (v.is_object()) versionCache_[k] = {v.value("size", uintmax_t{0}), v.value("label", std::string())};
    }
    const std::string file = stageFile(s);
    if (file.empty()) return "Not downloaded yet";
    std::error_code ec;
    const uintmax_t size = fs::file_size(file, ec);
    if (auto it = versionCache_.find(file); it != versionCache_.end() && it->second.size == size && !it->second.label.empty())
        return it->second.label;
    if (versionQueued_.insert(file).second) versionQueue_.push_back(file);
    return {};
}

// One level file a frame (a file is decoded whole: the version sits inside the encrypted header), then the filter again.
void LevelsHub::tickVersions() {
    if (versionQueue_.empty()) return;
    const std::string file = versionQueue_.front();
    versionQueue_.erase(versionQueue_.begin());
    versionQueued_.erase(file);
    std::error_code ec;
    versionCache_[file] = {fs::file_size(file, ec), versionLabel(file, readLevelVersion(file))};
    versionsDirty_ = true;
    ++versionsReadSinceFilter_;
    if (versionQueue_.empty() || versionsReadSinceFilter_ >= 20) {
        versionsReadSinceFilter_ = 0;
        if (tab_ == Tab::Online && versionPick_ != 0) applyFilter();
        if (versionQueue_.empty()) saveVersions();
    }
}

void LevelsHub::saveVersions() {
    if (!versionsDirty_) return;
    versionsDirty_ = false;
    nlohmann::json j = nlohmann::json::object();
    for (const auto& [k, v] : versionCache_) j[k] = {{"size", v.size}, {"label", v.label}};
    std::error_code ec;
    fs::create_directories(myDir_, ec);
    std::ofstream f(fs::path(myDir_) / ".level_versions.json", std::ios::binary | std::ios::trunc);
    if (f) f << j.dump();
}

static std::string lowerText(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// QA's level check (tools/check_levels.ps1 results.json): MyLevels/.levelcheck.json. Dev only: MVR_LEVELCHECK=<results.json>
// (e.g. C:/mvr_tmp/levelcheck/results.json, the script's default output) is read instead.
void LevelsHub::loadLevelCheck() {
    checkLoaded_ = true;
    const char* dev = std::getenv("MVR_LEVELCHECK");
    for (const fs::path p : {dev && *dev ? fs::path(dev) : fs::path(myDir_) / ".levelcheck.json"}) {
        std::ifstream f(p, std::ios::binary);
        if (!f) continue;
        std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF) text.erase(0, 3);  // PowerShell writes a BOM
        const nlohmann::json j = nlohmann::json::parse(text, nullptr, false);
        if (!j.is_array()) continue;
        auto empty = [](const nlohmann::json& row, const char* k) {
            const auto it = row.find(k);
            return it == row.end() || it->is_null() || it->empty() || (it->is_string() && it->get<std::string>().empty());
        };
        for (const auto& row : j) {
            if (!row.is_object()) continue;
            const bool works = row.value("loadOk", false) && !row.value("crash", false) && !row.value("timedOut", false) &&
                               empty(row, "unknown") && empty(row, "unbuilt") && empty(row, "missingArt") && empty(row, "notInPalette");
            const int v = works ? 1 : 2;
            if (row.contains("source") && row["source"].is_string()) checkByKey_[lowerText(row["source"].get<std::string>())] = v;
            if (row.contains("file") && row["file"].is_string()) checkByKey_.emplace(lowerText(row["file"].get<std::string>()), v);
        }
        if (!checkByKey_.empty()) return;
    }
}

int LevelsHub::checkOf(const StageMeta& s) const {
    const std::string file = stageFile(s);
    if (file.empty()) return 0;
    if (auto it = checkByKey_.find(lowerText(file)); it != checkByKey_.end()) return it->second;
    if (auto it = checkByKey_.find(lowerText(fs::path(file).filename().string())); it != checkByKey_.end()) return it->second;
    return 0;
}

// --- verified levels (game/levels/VerifiedLevels.h) ---

// The verdict file ships in the ours folder (data/ours/parity/verified_levels.json; Ours/parity/... in packed releases).
// Dev: MVR_VERIFIED=<file> reads another one.
void LevelsHub::loadVerified() {
    verifiedLoaded_ = true;
    if (const char* dev = std::getenv("MVR_VERIFIED"); dev && *dev) {
        std::string text;
        if (vfs::readText(dev, text) && verified_.loadText(text)) return;
    }
    if (!verified_.loadFirst(titlelogo::pictureDirs(dataDirs_))) SDL_Log("Levels: no parity/verified_levels.json, lists are not filtered");
}

void LevelsHub::setOnlyReady(bool on) {
    if (onlyReady_ == on) return;
    onlyReady_ = on;
    if (filtersVerified()) applyFilter();
}

void LevelsHub::toggleOnlyReady() {
    onlyReady_ = !onlyReady_;
    applyFilter();
    showToast(onlyReady_ ? "Only Approved levels are listed (online lists)"
                         : "All levels: each one marked (broken ones stay hidden)");
    if (onOnlyReady_) onOnlyReady_(onlyReady_);
}

// ONLINE lists only (the GAME and MY LEVELS tabs are never filtered or badged). Worked out again only when the list or the
// downloads changed (onlineMark_ cleared). The Downloaded folder is listed once (no stat per stage); a stage with a
// downloaded copy is judged by that file's hash, any other by its Discord id in the verdict / approved file (no file I/O).
void LevelsHub::markLists() {
    if (verified_.empty() || tab_ != Tab::Online) return;
    if (onlineMark_.size() == online_.size()) return;
    onlineMark_.assign(online_.size(), VerifyMark::Unchecked);
    const fs::path dlDir = fs::path(myDir_) / "Downloaded";
    std::unordered_set<std::string> have;
    std::error_code ec;
    for (fs::directory_iterator it(dlDir, ec), end; !ec && it != end; it.increment(ec)) have.insert(it->path().filename().string());
    for (size_t i = 0; i < online_.size(); ++i) {
        const StageMeta& s = online_[i];
        if (s.mine) { onlineMark_[i] = VerifyMark::Listed; continue; }  // the player's own upload: never filtered
        const std::string dl = downloadedPath(dlDir.string(), s);
        const verified::Entry* e = nullptr;
        bool readable = true;
        if (have.count(fs::path(dl).filename().string())) {
            const std::string& sha = hashes_.hashOfFile(dl);
            readable = !sha.empty();
            e = verified_.find(sha);
        } else {
            e = verified_.findByOnlineId(s.id);
        }
        onlineMark_[i] = verified::classify(e, readable);  // a copy that cannot be read is broken
    }
}

VerifyMark LevelsHub::focusedMark() const {
    if (!filtersVerified()) return VerifyMark::Listed;
    if (tab_ == Tab::Online) {
        const int i = indexOfRow(focus_);
        if (i < 0) return VerifyMark::Listed;
        const size_t si = shown_[static_cast<size_t>(i)];
        return online_[si].mine ? VerifyMark::Listed : onlineMark(si);
    }
    if (tab_ != Tab::Game) return VerifyMark::Listed;
    for (size_t i = 0; i < game_.size(); ++i)  // the row the actions act on
        if (game_[i].path == actionPath_) return gameMark(i);
    return VerifyMark::Listed;
}

bool LevelsHub::askIfBroken(const std::string& playLabel) {
    if (brokenOk_ || focusedMark() != VerifyMark::Broken) return false;
    brokenPlay_ = playLabel;
    popTitle_ = kBrokenTitle;
    uploadMsg_ = kBrokenAsk;
    popMenu_ = UiMenu{};
    popMenu_.columns = 2;
    popMenu_.add("Back");
    popMenu_.add("Play anyway");
    popMenu_.setFocus(0);  // the safe answer
    popup_ = Popup::Confirm;
    sound_ = MenuSound::Confirm;
    return true;
}

void LevelsHub::liveSearch() {
    if (popup_ != Popup::Text || textPurpose_ != TextPurpose::Search) return;
    LevelFilter& f = filter_[static_cast<int>(tab_)];
    const std::string t = fields_.size() > 0 ? fields_[0].second : "", c = fields_.size() > 1 ? fields_[1].second : "";
    if (t == f.title && c == f.creator) return;
    f.title = t;
    f.creator = c;
    focus_ = first_ = 0;
    applyFilter();
}

void LevelsHub::applyFilter() {
    savedCache_.clear();
    // Keep the focused entry focused when it is still shown.
    std::string keepPath, keepId;
    if (const LevelInfo* lv = focusedLevel()) keepPath = lv->path;
    if (const StageMeta* s = focusedStage()) keepId = s->id;
    const LevelFilter& f = filter_[static_cast<int>(tab_)];
    if (tab_ == Tab::Online) {
        const std::vector<std::string> sorts = onlineSortNames();
        const std::string pick = sorts[static_cast<size_t>(std::clamp(onlineSortPick_, 0, static_cast<int>(sorts.size()) - 1))];
        StageSort base{StageSortKey::UploadedTime, pick != "Oldest"};
        if (pick == "Most liked") base = {StageSortKey::Likes, true};
        if (pick == "Most played") base = {StageSortKey::DownloadCount, true};
        shown_ = queryStages(online_, f.title, f.creator, f.style, base);
        if (!creatorIdFilter_.empty()) std::erase_if(shown_, [&](size_t i) { return online_[i].creatorId != creatorIdFilter_; });
        const std::string dl = (fs::path(myDir_) / "Downloaded").string();
        switch (onlineShow_) {
            case kShowMine: std::erase_if(shown_, [&](size_t i) { return !online_[i].mine; }); break;
            case kShowFavourites: std::erase_if(shown_, [&](size_t i) { return !isFavourite(online_[i]); }); break;
            case kShowPicture: std::erase_if(shown_, [&](size_t i) { return !online_[i].hasPicture; }); break;
            case kShowPlayed: case kShowNotPlayed: {
                const bool want = onlineShow_ == kShowPlayed;
                std::error_code ec;
                std::erase_if(shown_, [&](size_t i) { return fs::exists(downloadedPath(dl, online_[i]), ec) != want; });
                break;
            }
            default: break;
        }
        if (versionPick_ > 0) {
            const std::string& want = versionNames()[static_cast<size_t>(versionPick_)];
            std::erase_if(shown_, [&](size_t i) { return versionOf(online_[i]) != want; });  // not read yet: hidden until it is
        }
        if (checkPick_ > 0 && !checkByKey_.empty()) std::erase_if(shown_, [&](size_t i) { return checkOf(online_[i]) != checkPick_; });
        auto lower = [](std::string s) { for (char& ch : s) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch))); return s; };
        if (pick == "A-Z")
            std::stable_sort(shown_.begin(), shown_.end(), [&](size_t a, size_t b) { return lower(online_[a].title) < lower(online_[b].title); });
        if (pick == "Creator")
            std::stable_sort(shown_.begin(), shown_.end(), [&](size_t a, size_t b) {
                const std::string x = lower(online_[a].creator), y = lower(online_[b].creator);
                return x != y ? x < y : lower(online_[a].title) < lower(online_[b].title);
            });
        if (pick == "Random") std::shuffle(shown_.begin(), shown_.end(), std::mt19937(shuffleSeed_));
        // Beta 6 #28: the Theme / Theme type rows, and the two grouped sorts (an unknown style / theme goes last).
        if (!f.theme.empty()) std::erase_if(shown_, [&](size_t i) { return online_[i].theme != f.theme; });
        if (!f.themeType.empty())  // a stage with no theme in the list stays (as on the local tabs)
            std::erase_if(shown_, [&](size_t i) { return !online_[i].theme.empty() && themeTypeOf(online_[i].theme) != f.themeType; });
        if (pick == "Game style" || pick == "Theme") {
            const bool byStyle = pick == "Game style";
            std::stable_sort(shown_.begin(), shown_.end(), [&](size_t a, size_t b) {
                const std::string x = lower(byStyle ? online_[a].style : online_[a].theme), y = lower(byStyle ? online_[b].style : online_[b].theme);
                if (x.empty() != y.empty()) return y.empty();
                return x != y ? x < y : lower(online_[a].title) < lower(online_[b].title);
            });
        }
    } else {
        shown_ = filterLevels(list(), f);
        sortLevels(list(), shown_, localSort_[tab_ == Tab::Game ? 1 : 0]);
    }
    if (filtersVerified()) {  // verified levels: Looks right first; Broken hidden (a search still finds it); ready-only toggle
        markLists();
        auto markAt = [&](size_t i) { return tab_ == Tab::Online ? (online_[i].mine ? VerifyMark::Listed : onlineMark(i)) : gameMark(i); };
        const bool searching = !f.title.empty();
        if (onlyReady_) std::erase_if(shown_, [&](size_t i) { return !verified::shownWhenReadyOnly(markAt(i)); });
        else if (!searching) std::erase_if(shown_, [&](size_t i) { return !verified::shownByDefault(markAt(i)); });
        std::stable_sort(shown_.begin(), shown_.end(), [&](size_t a, size_t b) {
            return verified::sortRank(markAt(a)) < verified::sortRank(markAt(b));
        });
    }
    const int extra = tab_ == Tab::Mine ? 1 : 0;
    for (size_t i = 0; i < shown_.size(); ++i) {
        const bool hit = tab_ == Tab::Online ? (!keepId.empty() && online_[shown_[i]].id == keepId)
                                             : (!keepPath.empty() && list()[shown_[i]].path == keepPath);
        if (hit) { focus_ = static_cast<int>(i) + extra; break; }
    }
    clampView();
}

void LevelsHub::reselect(const std::string& path) {
    for (size_t i = 0; i < shown_.size(); ++i)
        if (tab_ != Tab::Online && list()[shown_[i]].path == path) {
            focus_ = static_cast<int>(i) + (tab_ == Tab::Mine ? 1 : 0);
            break;
        }
    clampView();
}

size_t LevelsHub::shownCount() const { return shown_.size(); }

size_t LevelsHub::totalCount() const { return tab_ == Tab::Online ? online_.size() : list().size(); }

int LevelsHub::rowCount() const { return static_cast<int>(shown_.size()) + (tab_ == Tab::Mine ? 1 : 0); }

int LevelsHub::indexOfRow(int row) const {
    const int i = row - (tab_ == Tab::Mine ? 1 : 0);
    return i >= 0 && i < static_cast<int>(shown_.size()) ? i : -1;
}

const LevelInfo* LevelsHub::focusedLevel() const {
    if (tab_ == Tab::Online) return nullptr;
    const int i = indexOfRow(focus_);
    return i < 0 ? nullptr : &list()[shown_[i]];
}

const StageMeta* LevelsHub::focusedStage() const {
    if (tab_ != Tab::Online) return nullptr;
    const int i = indexOfRow(focus_);
    return i < 0 ? nullptr : &online_[shown_[i]];
}

void LevelsHub::setFocusRow(int row) {
    focus_ = row;
    clampView();
}

void LevelsHub::clampView() {
    const int n = rowCount();
    focus_ = std::clamp(focus_, 0, std::max(0, n - 1));
    const int line = focus_ / std::max(1, cols_);
    if (line < first_) first_ = line;
    if (line >= first_ + visRows_) first_ = line - visRows_ + 1;
    first_ = std::clamp(first_, 0, std::max(0, lineCount() - visRows_));
}

void LevelsHub::moveFocus(int delta) {
    const int before = focus_;
    focus_ = std::clamp(focus_ + delta, 0, std::max(0, rowCount() - 1));
    clampView();
    if (focus_ != before) sound_ = MenuSound::Move;
}

std::string LevelsHub::newLevelName() const {
    int n = 1;
    while (fs::exists(fs::path(myDir_) / ("New level " + std::to_string(n) + ".sfmb_map"))) ++n;
    return "New level " + std::to_string(n);
}

// Metadata (style, creator, size) is read a little each frame: the rows on screen first, then the rest, so search and
// the style filter work on all 600+ levels without a pause. Results go to the cache file.
void LevelsHub::tickMeta() {
    if (tab_ == Tab::Online) return;
    std::vector<LevelInfo>& l = list();
    auto loadOne = [&](LevelInfo& lv) {
        if (lv.metaLoaded) return false;
        if (!meta_.fill(lv)) {
            loadMeta(lv);
            meta_.store(lv);
        }
        metaDirty_ = true;
        return true;
    };
    for (int v = 0; v <= visRows_; ++v)
        if (const int i = indexOfRow(first_ + v); i >= 0) loadOne(l[shown_[i]]);
    const auto start = std::chrono::steady_clock::now();
    for (LevelInfo& lv : l) {
        if (std::chrono::steady_clock::now() - start > std::chrono::milliseconds(3)) break;
        loadOne(lv);
    }
    // Filters that read metadata are re-run now and then while it comes in.
    const LevelFilter& f = filter_[static_cast<int>(tab_)];
    if (metaDirty_ && (++metaFrames_ % 20 == 0 || std::all_of(l.begin(), l.end(), [](const LevelInfo& x) { return x.metaLoaded; }))) {
        metaDirty_ = false;
        if (!f.style.empty() || !f.creator.empty() || !f.title.empty() || !f.theme.empty() || !f.themeType.empty() ||
            localSort_[tab_ == Tab::Game ? 1 : 0].by != 0)
            applyFilter();
        meta_.save();
    }
}

void LevelsHub::loadMetaNow(size_t maxCount) {
    if (tab_ == Tab::Online) return;
    for (LevelInfo& lv : list()) {
        if (maxCount == 0) break;
        if (lv.metaLoaded) continue;
        if (!meta_.fill(lv)) {
            loadMeta(lv);
            meta_.store(lv);
        }
        --maxCount;
    }
    applyFilter();
}

void LevelsHub::showToast(std::string t) {
    toast_ = std::move(t);
    toastFrames_ = kToastFrames;
    toasts_.push(toast_);
}

// --- update ---

LevelsHub::Action LevelsHub::update(const UiInput& in) {
    sound_.clear();
    ++frame_;
    if (toastFrames_ > 0 && --toastFrames_ == 0) toast_.clear();
    tickMeta();
    if (job_ && job_->done) {
        const Action a = finishJob();
        if (a != Action::None) return a;
    }
    if (onlineWait_ > 0 && --onlineWait_ == 0 && tab_ == Tab::Online) {
        ensureOnline();
        applyFilter();
    }
    tickOnlineSpeed();
    liveSearch();
    tickVersions();
    if (pending_ != Action::None) {
        const Action a = pending_;
        pending_ = Action::None;
        return a;
    }
    if (popup_ != Popup::None) return updatePopup(in);
    if (zone_ == Zone::Bar) {
        auto step = [&](int d) {  // skip buttons not shown right now (the Server switch outside ONLINE)
            for (int n = 0; n < kBarCount; ++n) {
                barFocus_ = (barFocus_ + d + kBarCount) % kBarCount;
                if (barRects_[barFocus_].w > 0) break;
            }
            sound_ = MenuSound::Move;
        };
        if (in.left) step(-1);
        if (in.right) step(1);
        if (in.up) { zone_ = Zone::List; sound_ = MenuSound::Move; }
        if (in.confirm) { sound_ = MenuSound::Confirm; return activateBar(barFocus_); }
        if (in.cancel) return Action::Back;
        return Action::None;
    }
    if (in.up) moveFocus(-cols_);
    if (in.down) {
        if (focus_ / cols_ >= lineCount() - 1) { zone_ = Zone::Bar; sound_ = MenuSound::Move; }
        else moveFocus(cols_);
    }
    if (cols_ > 1) {  // grid: left / right move along the line
        if (in.left) moveFocus(-1);
        if (in.right) moveFocus(1);
    } else {
        if (in.left) moveFocus(-visRows_);
        if (in.right) moveFocus(visRows_);
    }
    if (in.confirm && retryOnline()) return Action::None;  // ONLINE offline: Retry (online-nohang)
    if (in.confirm) return openRow(focus_);
    if (in.cancel) return Action::Back;
    return Action::None;
}

LevelsHub::Action LevelsHub::openRow(int row) {
    if (row < 0 || row >= rowCount()) return Action::None;
    focus_ = row;
    clampView();
    sound_ = MenuSound::Confirm;
    if (newRow(row)) return Action::NewLevel;
    if (tab_ == Tab::Online) openDetail();
    else openActions();
    return Action::None;
}

LevelsHub::Action LevelsHub::activateBar(int item) {
    switch (item) {
        case kBarLan: return Action::LanGames;
        case kBarBack: return Action::Back;
        case kBarRandom: return pickRandom();
        case kBarReset:
            filter_[static_cast<int>(tab_)] = {};
            if (tab_ == Tab::Online) {
                onlineSort_ = {};
                onlineSortPick_ = 0;
                onlineShow_ = kShowAll;
                versionPick_ = checkPick_ = 0;
                creatorIdFilter_.clear();
                creatorIdName_.clear();
                saveState();
            }
            else localSort_[tab_ == Tab::Game ? 1 : 0] = tab_ == Tab::Game ? LevelSort{false, false} : LevelSort{true, true};
            if (tab_ == Tab::Online) {  // on Online the button is "Reload": the list comes again too (was F5 only; Anthony)
                if (const auto svc = listService()) svc->forgetList();
                ensureOnline(true);
                applyFilter();
                showToast(listRemote() ? "Reloading the online list..." : "Stage list reloaded");
                return Action::None;
            }
            applyFilter();
            showToast("Search options reset");
            return Action::None;
        case kBarFilter: openFilter(); return Action::None;
        case kBarSearch: openSearch(); return Action::None;
        case kBarReady:
            if (filtersVerified()) toggleOnlyReady();
            return Action::None;
        case kBarShare:
            if (tab_ == Tab::Online && onNeoarc()) showMyNeoarcLevels();  // neoarc's server has no codes: "My levels" instead
            else openShare();
            return Action::None;
        case kBarSource: {  // a click picks the half under the pointer; a key or pad press switches to the other one
            const FRect b = barRects_[kBarSource];
            if (b.contains(hoverX_, hoverY_)) setOnlineSource(hoverX_ >= b.x + segSplit_);
            else setOnlineSource(!onNeoarc_);
            return Action::None;
        }
        default: return Action::None;
    }
}

// The detail panel's three buttons: the main action, the second one, and "More" (the full action list).
LevelsHub::Action LevelsHub::detailButton(int k) {
    sound_ = MenuSound::Confirm;
    if (tab_ == Tab::Mine && newRow(focus_)) return openRow(focus_);
    if (const LevelInfo* lv = focusedLevel()) {
        actionPath_ = lv->path;
        if (k == 0) return runAction("Play");
        if (k == 1) return runAction(lv->source == LevelSource::Mine ? "Edit" : "Edit a copy");
        openActions();
        return Action::None;
    }
    if (const StageMeta* s = focusedStage()) {
        const bool have = fs::exists(downloadedPath((fs::path(myDir_) / "Downloaded").string(), *s));
        if (k == 0) return runAction(have ? "Play stage" : "Download & Play stage");
        if (k == 1) {
            if (!listReadOnly()) return runAction("Like this stage");
            if (sameCreator(playerName_, s->creator)) return runAction("These are mine: import");
            if (!s->creator.empty()) return runAction("Search stages made by '" + s->creator + "'");
            return Action::None;
        }
        openDetail();
    }
    return Action::None;
}

LevelsHub::Action LevelsHub::pickRandom() {
    if (shown_.empty()) { showToast("No results"); return Action::None; }
    const int i = std::rand() % static_cast<int>(shown_.size());
    focus_ = i + (tab_ == Tab::Mine ? 1 : 0);
    clampView();
    if (tab_ == Tab::Online) return askIfBroken("Play stage") ? Action::None : playStage(online_[shown_[i]]);
    actionPath_ = list()[shown_[i]].path;
    if (askIfBroken("Play")) return Action::None;  // a broken level (listed by a search) asks first
    chosen_ = actionPath_;
    return Action::Play;
}

// Locked stage (devlog screenshot online_stage-locked-needs-yoshiisland-theme.png [doc]): a stage whose game theme (style) is not
// installed cannot be played; its page shows a lock with "You need '<style>' game theme to play this stage" (the original's
// wording). Installed = the style has a folder in a data folder or a pack (StyleCatalog::styleFolders). "" = playable.
std::string LevelsHub::stageLockReason(const std::vector<std::string>& dataDirs, const std::string& style) {
    if (style.empty() || !StyleCatalog::styleFolders(dataDirs, style).empty()) return {};
    return "You need '" + style + "' game theme to play this stage";
}

LevelsHub::Action LevelsHub::playStage(const StageMeta& s) {
    if (const std::string lock = stageLockReason(dataDirs_, s.style); !lock.empty()) {  // never fall back to another style's art
        showToast(lock);
        return Action::None;
    }
    const std::string dlDir = (fs::path(myDir_) / "Downloaded").string();
    const std::string path = downloadedPath(dlDir, s);
    if (!fs::exists(path) && listRemote()) {
        if (job_) { showToast("Please wait, still working..."); return Action::None; }
        showToast("Downloading...");
        playWhenDownloaded_ = true;
        const StageMeta stage = s;
        startJob(JobKind::Download, [stage, dlDir](Job& j, IStageService& svc) { j.ok = svc.download(stage, dlDir, j.playPath, j.error); }, listService());
        return Action::None;
    }
    if (!fs::exists(path)) {  // download once, play forever
        std::string out, error;
        const auto svc = listService();
        if (!svc || !svc->download(s, dlDir, out, error)) {
            showToast(error.empty() ? "Download failed" : error);
            return Action::None;
        }
        rescanMine();
        onlineMark_.clear();  // the new copy is hashed for its verdict on the next filter
    }
    closePopup();
    chosen_ = path;
    return Action::Play;
}

// --- pop-ups ---

// Long button lists go in two columns when the canvas is wide (the arrows then move by columns, as UiMenu does).
void LevelsHub::setColumns(int moreThan) {
    popMenu_.columns = static_cast<int>(popMenu_.items.size()) > moreThan && canvasW_ >= 300 ? 2 : 1;
}

void LevelsHub::closePopup() {
    if (popup_ == Popup::Text) SDL_StopTextInput();
    popup_ = Popup::None;
}

void LevelsHub::openActions() {
    const LevelInfo* lv = focusedLevel();
    if (!lv) return;
    actionPath_ = lv->path;
    popTitle_ = lv->name;
    popMenu_ = UiMenu{};
    popMenu_.add("Play");
    if (lv->source == LevelSource::Mine) {
        popMenu_.add("Edit");
        popMenu_.add("Rename");
        popMenu_.add("Duplicate");
        popMenu_.add("Delete");
    } else {
        popMenu_.add("Edit a copy");
        // Downloaded files keep their "<Title> [<ID>]" name: that is how ONLINE knows it has them.
        if (lv->source == LevelSource::Downloaded) popMenu_.add("Delete");
    }
    popMenu_.add("Copy level code");
    if (remote() && lv->source == LevelSource::Mine) {
        std::string code, err;
        const bool cleared = store_ && levelFileToCode(lv->path, code, err, kLatestLevelCodeVersion, profile::uploadName()) && store_->proof(levelCodeCrc(code)).has_value();
        const auto rec = store_ ? store_->upload(fs::path(lv->path).filename().string()) : std::nullopt;
        popMenu_.add(cleared ? "Clear check (done, play again)" : "Clear check (unlocks upload)");
        popMenu_.add(!cleared ? "Upload online (clear it first)" : rec ? "Update online" : "Upload online");
        if (rec && !rec->shareCode.empty()) popMenu_.add("Copy online code");
    }
    popMenu_.add("Export level file");
    popMenu_.add("Back");
    setColumns(6);
    popup_ = Popup::Actions;
}

void LevelsHub::openReport() {
    popTitle_ = "Report this stage";
    popMenu_ = UiMenu{};
    popMenu_.add("Report: it cannot be beaten");
    popMenu_.add("Report: not appropriate");
    popMenu_.add("Report: something else");
    popMenu_.add("Back to stage list");
    popup_ = Popup::Actions;
    sound_ = MenuSound::Confirm;
}

void LevelsHub::openOnlineCode() {
    fields_ = {{"Level code: ", ""}};
    textPurpose_ = TextPurpose::OnlineCode;
    popTitle_ = "Enter online level code";
    field_ = 0;
    key_ = kKeyOk;
    popup_ = Popup::Text;
    SDL_StartTextInput();
}

void LevelsHub::openDetail() {
    const StageMeta* s = focusedStage();
    if (!s) return;
    actionPath_ = s->id;
    popTitle_ = s->title;
    const bool have = fs::exists(downloadedPath((fs::path(myDir_) / "Downloaded").string(), *s));
    popMenu_ = UiMenu{};
    const std::string lock = stageLockReason(dataDirs_, s->style);
    popMenu_.add(!lock.empty() ? lock : have ? "Play stage" : "Download & Play stage");  // a locked stage shows the lock instead of Play
    if (listReadOnly()) {  // neoarc's server: browse and download only (likes are its forum reactions)
        if (!s->creator.empty()) popMenu_.add("Search stages made by '" + s->creator + "'");
        popMenu_.add(isFavourite(*s) ? "Remove from favourites" : "Add to favourites");
        if (sameCreator(playerName_, s->creator)) popMenu_.add("These are mine: import");
        popMenu_.add("Back to stage list");
        setColumns(4);
        popup_ = Popup::Detail;
        return;
    }
    popMenu_.add("Like this stage");
    if (!listRemote()) popMenu_.add("Rate this stage");  // the online server has likes, not ratings
    if (listRemote() && !s->shareCode.empty()) popMenu_.add("Copy level code");
    popMenu_.add("Search stages made by '" + s->creator + "'");
    popMenu_.add(isFavourite(*s) ? "Remove from favourites" : "Add to favourites");
    if (listRemote()) popMenu_.add("Report this stage...");
    popMenu_.add("Back to stage list");
    setColumns(4);
    popup_ = Popup::Detail;
}

void LevelsHub::openSearch() {
    const LevelFilter& f = filter_[static_cast<int>(tab_)];
    fields_ = {{"Stage Title: ", f.title}, {"Stage Creator: ", f.creator}};
    textPurpose_ = TextPurpose::Search;
    popTitle_ = "Search stage";
    field_ = 0;
    key_ = kKeyOk;
    popup_ = Popup::Text;
    SDL_StartTextInput();
}

void LevelsHub::openRename() {
    const fs::path p(actionPath_);
    fields_ = {{"Name: ", p.stem().string()}};
    textPurpose_ = TextPurpose::Rename;
    popTitle_ = "Rename";
    field_ = 0;
    key_ = kKeyOk;
    popup_ = Popup::Text;
    SDL_StartTextInput();
}

std::vector<std::string> LevelsHub::filterRows() const {
    const LevelFilter& f = filter_[static_cast<int>(tab_)];
    std::vector<std::string> rows;
    if (tab_ != Tab::Online) rows.push_back("Pack: " + (f.group.empty() ? std::string("All") : f.group));
    else rows.push_back(std::string("Show: ") + showName(onlineShow_));
    // Beta 6 #28: game style, theme and theme type each have a row (the old "Theme" row was the game style).
    rows.push_back("Game style: " + (f.style.empty() ? std::string("All") : f.style));
    rows.push_back("Theme: " + (f.theme.empty() ? std::string("All") : f.theme));
    rows.push_back("Theme type: " + (f.themeType.empty() ? std::string("All") : f.themeType));
    if (tab_ == Tab::Online) {
        const std::vector<std::string> sorts = onlineSortNames();
        rows.push_back("Sort by " + sorts[static_cast<size_t>(std::clamp(onlineSortPick_, 0, static_cast<int>(sorts.size()) - 1))]);
        rows.push_back("Jump to: A-Z");  // short: "Jump to letter" ran into its arrow in pixel mode (ship 57)
        rows.push_back("Version: " + versionNames()[static_cast<size_t>(std::clamp(versionPick_, 0, static_cast<int>(versionNames().size()) - 1))]);
        if (!checkByKey_.empty())
            rows.push_back(std::string("Check: ") + (checkPick_ == 1 ? "Works in Revival" : checkPick_ == 2 ? "Has missing objects" : "All"));
        rows.push_back(std::string("View: ") + (gridView_ ? "Grid" : "List"));
    } else {
        rows.push_back("Sort by " + levelSortLabel(localSort_[tab_ == Tab::Game ? 1 : 0]));
    }
    rows.push_back("Reset search options");
    rows.push_back("Back");
    return rows;
}

void LevelsHub::openFilter() {
    popTitle_ = "Configure stage filters";
    popMenu_ = UiMenu{};
    for (std::string& row : filterRows()) popMenu_.add(std::move(row));
    popup_ = Popup::Filter;
}

// Left / right (or confirm = right) on a filter row. Returns None; Back / Reset close or reset.
LevelsHub::Action LevelsHub::filterChange(int row, int dir) {
    LevelFilter& f = filter_[static_cast<int>(tab_)];
    const std::vector<std::string> rowLabels = filterRows();
    const std::string lab = row >= 0 && row < static_cast<int>(rowLabels.size()) ? rowLabels[static_cast<size_t>(row)] : std::string();
    if (lab.rfind("Show: ", 0) == 0) {  // All levels / My uploads (Server) / Favourites / Not played yet / Played / Has picture
        do {
            onlineShow_ = ((onlineShow_ + dir) % kShowCount + kShowCount) % kShowCount;
        } while (onlineShow_ == kShowMine && onNeoarc());  // no uploads on neoarc's server
        focus_ = first_ = 0;
        applyFilter();
        saveState();
        return Action::None;
    }
    if (lab.rfind("Sort by ", 0) == 0 && tab_ == Tab::Online) {
        const int n = static_cast<int>(onlineSortNames().size());
        onlineSortPick_ = ((onlineSortPick_ + dir) % n + n) % n;
        if (onlineSortNames()[static_cast<size_t>(onlineSortPick_)] == "Random") shuffleSeed_ = SDL_GetTicks() | 1u;
        focus_ = first_ = 0;
        applyFilter();
        saveState();
        return Action::None;
    }
    if (lab.rfind("Version: ", 0) == 0) {
        const int n = static_cast<int>(versionNames().size());
        versionPick_ = ((versionPick_ + dir) % n + n) % n;
        focus_ = first_ = 0;
        applyFilter();
        saveState();
        return Action::None;
    }
    if (lab.rfind("Check: ", 0) == 0) {
        checkPick_ = ((checkPick_ + dir) % 3 + 3) % 3;
        focus_ = first_ = 0;
        applyFilter();
        saveState();
        return Action::None;
    }
    if (lab.rfind("View: ", 0) == 0) {
        gridView_ = !gridView_;
        first_ = 0;  // layout() sets the columns next frame; clampView brings the focused card back into view
        scroll_ = 0;
        saveState();
        return Action::None;
    }
    if (lab.rfind("Jump to: ", 0) == 0) {  // A-Z: sort by title, then each press moves on to the next letter
        if (onlineSortNames()[static_cast<size_t>(std::clamp(onlineSortPick_, 0, static_cast<int>(onlineSortNames().size()) - 1))] != "A-Z") {
            onlineSortPick_ = 2;
            applyFilter();
            saveState();
        }
        auto first = [&](size_t i) { const std::string& t = online_[shown_[i]].title; return t.empty() ? '#' : static_cast<char>(std::toupper(static_cast<unsigned char>(t[0]))); };
        if (shown_.empty()) return Action::None;
        const char now = first(static_cast<size_t>(std::clamp(indexOfRow(focus_), 0, static_cast<int>(shown_.size()) - 1)));
        size_t at = 0;
        bool found = false;
        if (dir > 0) {
            for (size_t i = 0; i < shown_.size() && !found; ++i)
                if (first(i) > now) { at = i; found = true; }
        } else {
            for (size_t i = shown_.size(); i-- > 0 && !found;)
                if (first(i) < now) { at = i; found = true; }
            if (found)  // the first row of that letter
                while (at > 0 && first(at - 1) == first(at)) --at;
        }
        if (!found) at = dir > 0 ? 0 : shown_.size() - 1;
        focus_ = static_cast<int>(at);
        clampView();
        showToast(std::string("Letter ") + first(at));
        return Action::None;
    }
    const int r = lab.rfind("Pack: ", 0) == 0 ? 0 : lab.rfind("Game style: ", 0) == 0 ? 1 : lab.rfind("Sort by ", 0) == 0 ? 2
                : lab == "Reset search options" ? 3 : lab.rfind("Theme: ", 0) == 0 ? 5 : lab.rfind("Theme type: ", 0) == 0 ? 6 : 4;
    auto cycle = [&](std::string& value, const std::vector<std::string>& options) {
        // "" (All) then each option.
        int i = 0;
        for (size_t k = 0; k < options.size(); ++k)
            if (options[k] == value) i = static_cast<int>(k) + 1;
        const int n = static_cast<int>(options.size()) + 1;
        i = ((i + dir) % n + n) % n;
        value = i == 0 ? std::string() : options[i - 1];
    };
    // The themes the Theme row offers: those of the levels in the chosen pack (local tabs) and game style ("" = all).
    auto themesHere = [&] {
        std::vector<std::string> themes;
        if (tab_ == Tab::Online) {
            for (const StageMeta& s : online_)
                if (!s.theme.empty() && (f.style.empty() || s.style == f.style) && std::find(themes.begin(), themes.end(), s.theme) == themes.end())
                    themes.push_back(s.theme);
            std::sort(themes.begin(), themes.end());
        } else {
            std::vector<LevelInfo> inPack;
            for (const LevelInfo& lv : list())
                if (f.group.empty() || lv.group == f.group) inPack.push_back(lv);
            themes = distinctThemes(inPack, f.style);
        }
        return themes;
    };
    // A theme no level of the chosen pack / style has would hide everything: a Pack or Game style change drops it.
    auto dropStaleTheme = [&] {
        if (f.theme.empty()) return;
        const std::vector<std::string> themes = themesHere();
        if (std::find(themes.begin(), themes.end(), f.theme) == themes.end()) f.theme.clear();
    };
    switch (r) {
        case 0: cycle(f.group, distinctGroups(list())); dropStaleTheme(); break;
        case 1: {
            std::vector<std::string> styles;
            if (tab_ == Tab::Online) {
                for (const StageMeta& s : online_)
                    if (!s.style.empty() && std::find(styles.begin(), styles.end(), s.style) == styles.end()) styles.push_back(s.style);
                std::sort(styles.begin(), styles.end());
            } else {
                styles = distinctStyles(list());
            }
            cycle(f.style, styles);
            dropStaleTheme();
            break;
        }
        case 5:  // Theme: the themes of the chosen pack's / game style's levels (all of them when both are All)
            cycle(f.theme, themesHere());
            break;
        case 6: {  // Theme type: the kinds of place (themeTypeOf) in kThemeTypes order
            std::vector<std::string> types;
            for (const char* t : kThemeTypes) types.emplace_back(t);
            cycle(f.themeType, types);
            break;
        }
        case 2:
            if (tab_ == Tab::Online) onlineSort_ = stepStageSort(onlineSort_, dir);
            else { LevelSort& s = localSort_[tab_ == Tab::Game ? 1 : 0]; s = stepLevelSort(s, dir); }
            break;
        case 3: return activateBar(kBarReset);
        default: closePopup(); return Action::None;
    }
    applyFilter();
    return Action::None;
}

LevelsHub::Action LevelsHub::runAction(const std::string& label) {
    sound_ = MenuSound::Confirm;
    const std::string name = stripOnlineId(fs::path(actionPath_).stem().string());  // for "Delete <name>?": never the "[online id]"
    Action shareResult = Action::None;
    if (runShareAction(label, shareResult)) return shareResult;
    if (label == "Back" || label == "Back to stage list" || label == "No, keep it") { closePopup(); return Action::None; }
    if (label == "Play anyway") {  // the broken-level question: run the play action it held
        closePopup();
        brokenOk_ = true;
        const Action a = runAction(brokenPlay_);
        brokenOk_ = false;
        return a;
    }
    if (label == "Play" && askIfBroken(label)) return Action::None;
    if (label == "Play" || label == "Edit") {
        closePopup();
        chosen_ = actionPath_;
        return label == "Play" ? Action::Play : Action::Edit;
    }
    if (label == "Edit a copy") {  // the caller (AppContext::openInEditor) writes the marked "<name> (copy)" into MyLevels
        closePopup();
        chosen_ = actionPath_;
        return Action::Edit;
    }
    if (label == "Rename") { openRename(); return Action::None; }
    if (label == "Duplicate") {
        const FileResult r = duplicateLevel(actionPath_);
        closePopup();
        if (!r.ok) { showToast(r.error); return Action::None; }
        rescanMine();
        applyFilter();
        reselect(r.path);
        showToast("Made " + fs::path(r.path).stem().string());
        return Action::None;
    }
    if (label == "Delete") {
        uploadMsg_.clear();  // the yes / no pop-up shows Delete's own line
        popTitle_ = "Delete " + name + "?";
        popMenu_ = UiMenu{};
        popMenu_.columns = 2;
        popMenu_.add("No, keep it");
        popMenu_.add("Yes, delete it");
        popMenu_.setFocus(0);  // the safe answer
        popup_ = Popup::Confirm;
        return Action::None;
    }
    if (label == "Yes, delete it") {
        const FileResult r = deleteLevel(actionPath_, (fs::path(myDir_) / ".trash").string());
        closePopup();
        if (!r.ok) { showToast(r.error); return Action::None; }
        rescanMine();
        applyFilter();
        showToast("Deleted " + name + " (kept in MyLevels/.trash)");
        return Action::None;
    }
    // Online detail
    const StageMeta* s = focusedStage();
    if (!s) { closePopup(); return Action::None; }
    if (label == "Play stage" || label == "Download & Play stage") return askIfBroken(label) ? Action::None : playStage(*s);
    if (label.rfind("You need '", 0) == 0) { showToast(label); return Action::None; }  // the lock: says why, plays nothing
    if (label == "Report this stage...") { openReport(); return Action::None; }
    if (label == "These are mine: import") { importMine(*s); return Action::None; }
    if (label == "Copy level code") {
        SDL_SetClipboardText(s->shareCode.c_str());
        showToast("Level code " + s->shareCode + " copied");
        return Action::None;
    }
    if (label == "Report: it cannot be beaten" || label == "Report: not appropriate" || label == "Report: something else") {
        if (job_) { showToast("Please wait, still working..."); return Action::None; }
        closePopup();
        showToast("Sending report...");
        const StageMeta stage = *s;
        const std::string kind = label == "Report: it cannot be beaten" ? "impossible" : label == "Report: not appropriate" ? "inappropriate" : "other";
        startJob(JobKind::Report, [stage, kind](Job& j, IStageService& svc) { j.ok = svc.report(stage, kind, "Reported from the game", j.error); }, listService());
        return Action::None;
    }
    if (label == "Like this stage" && listRemote()) {
        if (job_) { showToast("Please wait, still working..."); return Action::None; }
        const StageMeta stage = *s;
        startJob(JobKind::Like, [stage](Job& j, IStageService& svc) {
            j.stageId = stage.id;
            j.ok = svc.like(stage, j.likes, j.error);
        }, listService());
        return Action::None;
    }
    if (label == "Like this stage") {
        int count = 0;
        std::string error;
        if (const auto svc = listService(); svc && svc->like(*s, count, error)) {
            if (count > online_[shown_[indexOfRow(focus_)]].likes) stats::bump(stats::StagesLiked);
            online_[shown_[indexOfRow(focus_)]].likes = count;
            showToast("Liked! (" + std::to_string(count) + ")");
        } else {
            showToast(error.empty() ? "Like failed" : error);
        }
        return Action::None;
    }
    if (label == "Rate this stage") { rateStars_ = 3; popup_ = Popup::Rate; return Action::None; }
    if (label.rfind("Search stages made by", 0) == 0) {  // the creator page: all of one author's levels (by id, names change)
        LevelFilter& f = filter_[static_cast<int>(tab_)];
        f = {};
        creatorIdFilter_ = s->creatorId;
        creatorIdName_ = s->creator;
        if (creatorIdFilter_.empty()) f.creator = s->creator;  // a server without author ids: by name
        closePopup();
        focus_ = first_ = 0;
        applyFilter();
        showToast("Levels by " + s->creator + " (" + std::to_string(shown_.size()) + ")");
        return Action::None;
    }
    if (label == "Add to favourites" || label == "Remove from favourites") {
        toggleFavourite(*s);
        closePopup();
        showToast(isFavourite(*s) ? "Added to favourites" : "Removed from favourites");
        if (onlineShow_ == kShowFavourites) applyFilter();
        return Action::None;
    }
    return Action::None;
}

// --- level codes and files ---

void LevelsHub::openMine(const std::string& path) {
    open();
    if (tab_ != Tab::Mine) setTab(Tab::Mine);
    if (!path.empty()) reselect(path);
    else setFocusRow(0);  // the big "New level" card
}

void LevelsHub::openShare() {
    popTitle_ = tab_ == Tab::Mine ? "Import levels" : "Level codes and files";
    popMenu_ = UiMenu{};
    if (listRemote() && !listReadOnly() && tab_ == Tab::Online) popMenu_.add("Enter online level code");
    popMenu_.add("Enter level code");
    popMenu_.add("Import level file");
    if (tab_ == Tab::Mine) popMenu_.add("Import from an older version");  // was MY LEVELS screen's Import button (B3d)
    popMenu_.add("Back");
    popup_ = Popup::Actions;
    sound_ = MenuSound::Confirm;
}

void LevelsHub::openCodeEntry() {
    shared_ = DecodedLevelCode{};
    popTitle_ = "Enter level code";
    popup_ = Popup::Code;
    popMenu_ = UiMenu{};
    popMenu_.add("Type code");
    popMenu_.add("Paste code");
    popMenu_.add("Back");
    char* clip = SDL_GetClipboardText();  // a code already on the clipboard is read right away
    const bool has = clip && std::string(clip).find("MVR") != std::string::npos;
    if (clip) SDL_free(clip);
    if (has) pasteCode();
}

void LevelsHub::pasteCode() {
    char* clip = SDL_GetClipboardText();
    const std::string text = clip ? clip : "";
    if (clip) SDL_free(clip);
    useCode(text);
}

void LevelsHub::useCode(const std::string& text) {
    shared_ = decodeLevelCode(text);
    popMenu_ = UiMenu{};
    if (shared_.ok) {
        popMenu_.add("Save & Play");
        popMenu_.add("Save & Edit");
        popMenu_.add("Save to My Levels");
    }
    popMenu_.add("Type code");
    popMenu_.add("Paste code");
    popMenu_.add("Back");
    setColumns(3);
    sound_ = shared_.ok ? MenuSound::Confirm : MenuSound::Move;
}

// Share pop-up and Code window buttons, plus the row actions for codes / files. True when `label` was one of them.
bool LevelsHub::runShareAction(const std::string& label, Action& result) {
    result = Action::None;
    if (label == "Enter level code") { openCodeEntry(); return true; }
    if (label == "Paste code") { pasteCode(); return true; }
    if (label == "Type code") { typeCodeRequested_ = true; return true; }
    if (label == "Import from an older version") {
        closePopup();
        result = Action::ImportOld;  // the caller picks the old game and copies its levels (game/levels/ImportOld.h)
        return true;
    }
    if (label == "Import level file") {
        closePopup();
        const std::string src = openFileDialog("Import a Multiverse level",
                                               "Multiverse levels (*.map;*.sfmb_map)\0*.map;*.sfmb_map\0All files (*.*)\0*.*\0", myDir_);
        if (src.empty()) return true;
        const FileResult r = importLevelFile(src, myDir_);
        if (!r.ok) { showToast(r.error); return true; }
        setTab(Tab::Mine);
        rescanMine();
        applyFilter();
        reselect(r.path);
        showToast("Imported " + fs::path(r.path).stem().string());
        return true;
    }
    if (label == "Save & Play" || label == "Save & Edit" || label == "Save to My Levels") {
        const FileResult r = saveDecodedLevel(shared_, myDir_);
        closePopup();
        if (!r.ok) { showToast(r.error); return true; }
        setTab(Tab::Mine);
        rescanMine();
        applyFilter();
        reselect(r.path);
        showToast("Saved " + fs::path(r.path).stem().string() + " to My Levels");
        chosen_ = r.path;
        if (label == "Save & Play") result = Action::Play;
        else if (label == "Save & Edit") result = Action::Edit;
        return true;
    }
    if (label == "Copy level code") {
        std::string code, error;
        closePopup();
        if (!levelFileToCode(actionPath_, code, error)) { showToast(error); return true; }
        SDL_SetClipboardText(code.c_str());
        showToast("Level code copied (" + std::to_string(code.size()) + " characters)");
        return true;
    }
    if (label == "Clear check (unlocks upload)" || label == "Clear check (done, play again)") {
        closePopup();
        chosen_ = actionPath_;
        result = Action::ClearCheck;
        return true;
    }
    if (label == "Upload online (clear it first)") {
        closePopup();
        showToast("Beat your level first: choose Clear check. Any edit locks this again.");
        return true;
    }
    if (label == "Hide" || label == "OK") { closePopup(); return true; }
    if (label == "Close" && popTitle_ == "Upload failed") { closePopup(); return true; }
    if (label == "Retry" && !uploadLabel_.empty()) return runShareAction(uploadLabel_, result);
    if (label == "See it online") {
        closePopup();
        onlineShow_ = kShowMine;
        setTab(Tab::Online);
        onlineFetched_ = false;
        onlineWait_ = 2;
        return true;
    }
    if (label == "Copy online code") {
        closePopup();
        const auto rec = store_ ? store_->upload(fs::path(actionPath_).filename().string()) : std::nullopt;
        if (rec && !rec->shareCode.empty()) {
            SDL_SetClipboardText(rec->shareCode.c_str());
            showToast("Online code " + rec->shareCode + " copied");
        }
        return true;
    }
    if (label == "Upload online" || label == "Update online") {
        closePopup();
        if (job_) { showToast("Please wait, still working..."); return true; }
        std::string code, error;
        if (!store_ || !levelFileToCode(actionPath_, code, error, kLatestLevelCodeVersion, profile::uploadName())) { showToast(store_ ? error : "Online upload is not available here"); return true; }
        uploadLabel_ = label;
        openUploadPopup(label == "Update online" ? "Updating" : "Uploading", "Sending your level to the server...", {"Hide"});
        const std::shared_ptr<OnlineLevelStore> store = store_;
        const std::string key = fs::path(actionPath_).filename().string();
        std::string thumbFile;
        if (thumbs_)
            for (const LevelInfo& m : mine_)
                if (m.path == actionPath_) thumbFile = thumbs_->cachePath(m);
        startJob(JobKind::Upload, [store, key, code, thumbFile](Job& j, IStageService& svc) {
            UploadResult r;
            j.ok = runUpload(svc, *store, key, code, r, thumbFile);
            j.message = r.message;
            j.shareCode = r.shareCode;
            if (j.shareCode.empty() && j.ok)
                if (const auto rec = store->upload(key)) j.shareCode = rec->shareCode;
        });
        return true;
    }
    if (label == "Enter online level code") { openOnlineCode(); return true; }
    if (label == "Export level file") {
        closePopup();
        const std::string dst = saveFileDialog("Export level", "Binary level (*.sfmb_map)\0*.sfmb_map\0",
                                               fs::path(actionPath_).stem().string() + ".sfmb_map", myDir_);
        if (dst.empty()) return true;
        std::string error;
        if (!exportLevelFile(actionPath_, dst, error)) showToast("Export failed: " + error);
        else showToast("Exported " + fs::path(dst).filename().string());
        return true;
    }
    return false;
}

void LevelsHub::typeText(const std::string& text) {
    if (popup_ != Popup::Text || fields_.empty()) return;
    std::string& v = fields_[field_].second;
    for (char c : text)
        if (static_cast<unsigned char>(c) >= 32 && v.size() < 64) v += c;
}

std::string LevelsHub::textFieldLabel(int i) const {
    if (i < 0 || i >= textFieldCount()) return popTitle_;
    std::string l = fields_[static_cast<size_t>(i)].first;  // "Stage Title: " -> "Stage Title"
    while (!l.empty() && (l.back() == ' ' || l.back() == ':')) l.pop_back();
    return textFieldCount() > 1 ? popTitle_ + ": " + l : l;
}

void LevelsHub::cancelText() {
    if (popup_ == Popup::Text) closePopup();
}

LevelsHub::Action LevelsHub::submitText() {
    if (popup_ != Popup::Text) return Action::None;
    sound_ = MenuSound::Confirm;
    if (textPurpose_ == TextPurpose::Search) {
        LevelFilter& f = filter_[static_cast<int>(tab_)];
        f.title = fields_.size() > 0 ? fields_[0].second : "";
        f.creator = fields_.size() > 1 ? fields_[1].second : "";
        closePopup();
        focus_ = 0;
        first_ = 0;
        applyFilter();
        return Action::None;
    }
    if (textPurpose_ == TextPurpose::OnlineCode) {
        const std::string code = fields_.empty() ? "" : fields_[0].second;
        if (job_) { showToast("Please wait, still working..."); return Action::None; }
        closePopup();
        showToast("Looking for the level...");
        startJob(JobKind::Lookup, [code](Job& j, IStageService& svc) { j.ok = svc.findByCode(code, j.found, j.error); }, listService());
        return Action::None;
    }
    const std::string oldFile = fs::path(actionPath_).filename().string();
    const FileResult r = renameLevel(actionPath_, fields_.empty() ? "" : fields_[0].second);
    if (!r.ok) { showToast(r.error); return Action::None; }  // stays open to fix the name
    if (store_) store_->renameLevel(oldFile, fs::path(r.path).filename().string());  // the edit key follows the level
    closePopup();
    rescanMine();
    applyFilter();
    reselect(r.path);
    showToast("Renamed to " + fs::path(r.path).stem().string());
    return Action::None;
}

int LevelsHub::keyCount() const { return kKeyTotal; }

std::string LevelsHub::keyLabel(int key) const {
    if (key < kCharKeys) {
        char c = kKeyChars[key];
        if (!upper_ && c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        return std::string(1, c);
    }
    switch (key) {
        case kKeySpace: return "Space";
        case kKeyDel: return "Del";
        case kKeyCase: return upper_ ? "abc" : "ABC";
        case kKeyNext: return "Next";
        case kKeyOk: return "OK";
        default: return "Back";
    }
}

void LevelsHub::keyPressed(int key) {
    if (fields_.empty()) return;
    std::string& v = fields_[field_].second;
    sound_ = MenuSound::Confirm;
    if (key < kCharKeys) typeText(keyLabel(key));
    else if (key == kKeySpace) typeText(" ");
    else if (key == kKeyDel) popUtf8(v);
    else if (key == kKeyCase) upper_ = !upper_;
    else if (key == kKeyNext) field_ = (field_ + 1) % static_cast<int>(fields_.size());
    else if (key == kKeyOk) pending_ = submitText();
    else closePopup();
}

// Key `key` in `area` (its width sets the key size): characters in keyCols_ columns, then the special keys in one row.
FRect LevelsHub::keyRect(int key, FRect area) const {
    const float gap = 2, kh = pixel_ ? 12.0f : 13.0f;
    const float kw = (area.w + gap) / static_cast<float>(keyCols_) - gap;
    if (key < kCharKeys)
        return {area.x + static_cast<float>(key % keyCols_) * (kw + gap), area.y + static_cast<float>(key / keyCols_) * (kh + gap), kw, kh};
    const int charRows = (kCharKeys + keyCols_ - 1) / keyCols_;
    const float w = (area.w - (kSpecialCount - 1) * gap) / kSpecialCount;
    return {area.x + static_cast<float>(key - kCharKeys) * (w + gap), area.y + static_cast<float>(charRows) * (kh + gap), w, kh};
}

LevelsHub::Action LevelsHub::updatePopup(const UiInput& in) {
    switch (popup_) {
        case Popup::Text: {
            // Pad: move on the on-screen keyboard. Rows: the character rows, then the special keys.
            const FRect area{0, 0, static_cast<float>(keyCols_) * 16.0f, 0};
            const FRect cur = keyRect(key_, area);
            const int charRows = (kCharKeys + keyCols_ - 1) / keyCols_, rows = charRows + 1;
            auto nearestInRow = [&](int row) {
                int best = 0;
                float bestD = 1e9f;
                const int lo = row < charRows ? row * keyCols_ : kCharKeys, hi = row < charRows ? std::min(kCharKeys, lo + keyCols_) : kKeyTotal;
                for (int k = lo; k < hi; ++k) {
                    const FRect rc = keyRect(k, area);
                    const float d = std::fabs(rc.cx() - cur.cx());
                    if (d < bestD) { bestD = d; best = k; }
                }
                return best;
            };
            const int row = key_ < kCharKeys ? key_ / keyCols_ : charRows;
            if (in.up) { key_ = nearestInRow((row + rows - 1) % rows); sound_ = MenuSound::Move; }
            if (in.down) { key_ = nearestInRow((row + 1) % rows); sound_ = MenuSound::Move; }
            if (in.left || in.right) {
                const int lo = row < charRows ? row * keyCols_ : kCharKeys;
                const int n = row < charRows ? std::min(keyCols_, kCharKeys - lo) : kSpecialCount;
                key_ = lo + ((key_ - lo + (in.right ? 1 : n - 1)) % n);
                sound_ = MenuSound::Move;
            }
            if (in.confirm) keyPressed(key_);
            if (in.cancel) closePopup();
            break;
        }
        case Popup::Rate:
            if (in.left && rateStars_ > 1) { --rateStars_; sound_ = MenuSound::Move; }
            if (in.right && rateStars_ < 5) { ++rateStars_; sound_ = MenuSound::Move; }
            if (in.cancel) popup_ = Popup::Detail;
            if (in.confirm) {
                sound_ = MenuSound::Confirm;
                double rating = 0;
                std::string error;
                const StageMeta* s = focusedStage();
                if (const auto svc = listService(); s && svc && svc->rate(*s, rateStars_, rating, error)) {
                    online_[shown_[indexOfRow(focus_)]].rating = rating;
                    showToast("Rated " + std::to_string(rateStars_) + " (now " + ratingText(rating) + ")");
                } else {
                    showToast(error.empty() ? "Rating failed" : error);
                }
                popup_ = Popup::Detail;
            }
            break;
        case Popup::Filter: {
            if ((in.left || in.right) && popMenu_.focus() < static_cast<int>(popMenu_.items.size()) - 2) {
                filterChange(popMenu_.focus(), in.right ? 1 : -1);
                sound_ = MenuSound::Move;
                break;
            }
            const UiMenu::Event e = popMenu_.update(in);
            cue(e);
            if (e == UiMenu::Event::Cancelled) closePopup();
            else if (e == UiMenu::Event::Activated) filterChange(popMenu_.focus(), 1);
            break;
        }
        default: {
            const UiMenu::Event e = popMenu_.update(in);
            cue(e);
            if (e == UiMenu::Event::Cancelled) {
                closePopup();
            } else if (e == UiMenu::Event::Activated) {
                return runAction(popMenu_.items[popMenu_.focus()].label);
            }
            break;
        }
    }
    if (popup_ == Popup::Filter) {  // labels follow the values
        const std::vector<std::string> rows = filterRows();
        for (size_t i = 0; i < rows.size() && i < popMenu_.items.size(); ++i) popMenu_.items[i].label = rows[i];
    }
    if (pending_ != Action::None) {
        const Action a = pending_;
        pending_ = Action::None;
        return a;
    }
    return Action::None;
}

bool LevelsHub::wantsText() const { return popup_ == Popup::Text; }

bool LevelsHub::padButton(int button) {
    if (popup_ == Popup::Text) {
        if (button == PadButton::Start) { pending_ = submitText(); return true; }
        if (button == PadButton::X) { keyPressed(kKeyDel); return true; }
        if (button == PadButton::Y) { keyPressed(kKeySpace); return true; }
        return false;
    }
    if (popup_ != Popup::None) return false;
    switch (button) {
        case PadButton::LeftShoulder: setTab(static_cast<Tab>((static_cast<int>(tab_) + kTabCount - 1) % kTabCount)); sound_ = MenuSound::Move; return true;
        case PadButton::RightShoulder: setTab(static_cast<Tab>((static_cast<int>(tab_) + 1) % kTabCount)); sound_ = MenuSound::Move; return true;
        case PadButton::X: openSearch(); return true;
        case PadButton::Y: openFilter(); return true;
        case PadButton::RightStick:  // "Only show ready levels" (its badge shows this button)
            if (!filtersVerified()) return false;
            toggleOnlyReady();
            sound_ = MenuSound::Confirm;
            return true;
        case PadButton::LeftTrigger: zone_ = Zone::List; moveFocus(-std::max(1, visRows_) * cols_); return true;   // a page up
        case PadButton::RightTrigger: zone_ = Zone::List; moveFocus(std::max(1, visRows_) * cols_); return true;   // a page down
        case PadButton::Back:  // reload the Online list (F5)
            if (tab_ != Tab::Online) return false;
            if (const auto svc = listService()) svc->forgetList();
            ensureOnline(true);
            applyFilter();
            sound_ = MenuSound::Confirm;
            return true;
        default: return false;
    }
}

bool LevelsHub::handleEvent(const SDL_Event& e) {
    // A lost mouse-up (the window lost focus, or the button was let go outside it) must not leave the press stuck: hover
    // would stay dead (review fix).
    if (e.type == SDL_WINDOWEVENT && (e.window.event == SDL_WINDOWEVENT_FOCUS_LOST || e.window.event == SDL_WINDOWEVENT_LEAVE))
        pressDown_ = dragging_ = false;
    if (e.type == SDL_MOUSEMOTION && pressDown_ && (SDL_GetMouseState(nullptr, nullptr) & SDL_BUTTON_LMASK) == 0)
        pressDown_ = dragging_ = false;
    if (popup_ == Popup::Code && e.type == SDL_KEYDOWN && (e.key.keysym.mod & KMOD_CTRL) && e.key.keysym.sym == SDLK_v) {
        pasteCode();
        return true;
    }
    // Text pop-up: every key is ours.
    if (popup_ == Popup::Text) {
        if (e.type == SDL_TEXTINPUT) {
            if (!swallowText_) typeText(e.text.text);
            swallowText_ = false;
            return true;
        }
        if (e.type == SDL_KEYDOWN) {
            switch (e.key.keysym.sym) {
                case SDLK_BACKSPACE: popUtf8(fields_[field_].second); break;
                case SDLK_RETURN: case SDLK_KP_ENTER: pending_ = submitText(); break;
                case SDLK_ESCAPE: closePopup(); break;
                case SDLK_TAB: case SDLK_DOWN: case SDLK_UP:
                    field_ = (field_ + 1) % static_cast<int>(fields_.size());
                    break;
                default: break;
            }
            return true;
        }
        if (e.type == SDL_KEYUP) return true;
    }
    if (e.type == SDL_MOUSEMOTION || e.type == SDL_MOUSEBUTTONDOWN || e.type == SDL_MOUSEBUTTONUP || e.type == SDL_MOUSEWHEEL) {
        if (e.type == SDL_MOUSEWHEEL) {
            if (popup_ != Popup::None) return true;
            first_ = std::clamp(first_ - e.wheel.y, 0, std::max(0, lineCount() - visRows_));
            focus_ = std::clamp(focus_, first_ * cols_, (first_ + visRows_) * cols_ - 1);
            focus_ = std::clamp(focus_, 0, std::max(0, rowCount() - 1));
            return true;
        }
        int ux = 0, uy = 0;
        if (e.type == SDL_MOUSEMOTION) { ux = e.motion.x; uy = e.motion.y; }
        else if (e.type == SDL_MOUSEBUTTONDOWN) { ux = e.button.x; uy = e.button.y; }
        else { ux = e.button.x; uy = e.button.y; }
        float mx = 0, my = 0;
        toKit(ux, uy, mx, my);
        hoverX_ = mx;
        hoverY_ = my;
        auto rowAt = [&](float x, float y) {
            if (!listR_.contains(x, y)) return -1;
            for (const auto& hr : hitRows_)
                if (hr.second.contains(x, y)) return hr.first;
            return -1;
        };
        if (e.type == SDL_MOUSEMOTION) {
            // A resting cursor (the window opening under it) must not steal focus from the keys / pad: hover only
            // counts once the mouse has really moved.
            const bool moved = lastMouseX_ != INT32_MIN && (ux != lastMouseX_ || uy != lastMouseY_);
            lastMouseX_ = ux;
            lastMouseY_ = uy;
            if (!moved) return true;
            if (pressDown_ && popup_ == Popup::None) {  // dragging the list (touch swipe, or the mouse held)
                const float dy = my - pressY_;
                if (!dragging_ && pressInList_ && std::fabs(dy) > 4.0f) dragging_ = true;
                if (dragging_) {
                    const float maxFirst = static_cast<float>(std::max(0, lineCount() - visRows_));
                    scroll_ = std::clamp(pressScroll_ - dy / rowPitch_, 0.0f, maxFirst);
                    first_ = static_cast<int>(std::lround(scroll_));
                    dragVel_ = 0.6f * dragVel_ + 0.4f * (lastDragY_ - my) / rowPitch_;
                    lastDragY_ = my;
                    focus_ = std::clamp(focus_, first_ * cols_, std::max(first_ * cols_, (first_ + visRows_) * cols_ - 1));
                    focus_ = std::clamp(focus_, 0, std::max(0, rowCount() - 1));
                }
                return true;
            }
            if (popup_ == Popup::Text) {
                for (int k = 0; k < kKeyTotal && k < static_cast<int>(keyRects_.size()); ++k)
                    if (keyRects_[static_cast<size_t>(k)].contains(mx, my)) key_ = k;
                return true;
            }
            if (popup_ == Popup::Rate) return true;
            if (popup_ != Popup::None) {
                if (const int hit = popHit(mx, my); hit >= 0 && hit != popMenu_.focus()) { popMenu_.setFocus(hit); sound_ = MenuSound::Move; }
                return true;
            }
            for (int b = 0; b < kBarCount; ++b)
                if (barRects_[b].w > 0 && barRects_[b].contains(mx, my)) {
                    if (zone_ != Zone::Bar || barFocus_ != b) sound_ = MenuSound::Move;
                    zone_ = Zone::Bar;
                    barFocus_ = b;
                    return true;
                }
            if (const int row = rowAt(mx, my); row >= 0) {
                if (zone_ != Zone::List || focus_ != row) sound_ = MenuSound::Move;
                zone_ = Zone::List;
                focus_ = row;
                return true;
            }
            return true;
        }
        if (e.type == SDL_MOUSEBUTTONDOWN && e.button.button == SDL_BUTTON_RIGHT) {
            if (popup_ == Popup::Rate) popup_ = Popup::Detail;
            else if (popup_ != Popup::None) closePopup();
            return true;
        }
        if (e.button.button != SDL_BUTTON_LEFT) return true;
        if (e.type == SDL_MOUSEBUTTONDOWN) {
            pressDown_ = true;
            dragging_ = false;
            pressX_ = mx;
            pressY_ = my;
            lastDragY_ = my;
            dragVel_ = 0;
            pressScroll_ = scroll_;
            pressRow_ = pressBar_ = pressTab_ = pressDetail_ = pressPop_ = -1;
            pressRetry_ = pressInList_ = false;
            if (popup_ == Popup::Text) {
                for (int k = 0; k < kKeyTotal && k < static_cast<int>(keyRects_.size()); ++k)
                    if (keyRects_[static_cast<size_t>(k)].contains(mx, my)) { pressPop_ = k; key_ = k; }
                for (int i = 0; i < static_cast<int>(fieldRects_.size()); ++i)
                    if (fieldRects_[static_cast<size_t>(i)].contains(mx, my)) pressPop_ = 1000 + i;
            } else if (popup_ == Popup::Rate) {
                for (int i = 0; i < static_cast<int>(starRects_.size()); ++i)
                    if (starRects_[static_cast<size_t>(i)].contains(mx, my)) { pressPop_ = 2000 + i; rateStars_ = i + 1; }
            } else if (popup_ != Popup::None) {
                pressPop_ = popHit(mx, my);
            } else {
                for (int t = 0; t < kTabCount; ++t)
                    if (tabRects_[t].w > 0 && tabRects_[t].contains(mx, my)) pressTab_ = t;
                for (int b = 0; b < kBarCount; ++b)
                    if (barRects_[b].w > 0 && barRects_[b].contains(mx, my)) pressBar_ = b;
                for (int d = 0; d < 3; ++d)
                    if (detailBtn_[d].w > 0 && detailBtn_[d].contains(mx, my)) pressDetail_ = d;
                pressRetry_ = retryR_.w > 0 && retryR_.contains(mx, my);
                pressRow_ = rowAt(mx, my);
                pressInList_ = listR_.contains(mx, my) && pressTab_ < 0;
            }
            return true;
        }
        // Button up: the thing that was pressed fires when the pointer is still on it (and was not dragged).
        const bool wasDown = pressDown_, wasDrag = dragging_;
        pressDown_ = dragging_ = false;
        if (!wasDown) return true;
        if (popup_ != Popup::None) {
            if (popup_ == Popup::Text) {
                if (pressPop_ >= 0 && pressPop_ < kKeyTotal && pressPop_ < static_cast<int>(keyRects_.size()) &&
                    keyRects_[static_cast<size_t>(pressPop_)].contains(mx, my)) {
                    key_ = pressPop_;
                    keyPressed(pressPop_);
                } else if (pressPop_ >= 1000 && pressPop_ < 2000 && pressPop_ - 1000 < static_cast<int>(fieldRects_.size()) &&
                           fieldRects_[static_cast<size_t>(pressPop_ - 1000)].contains(mx, my)) {
                    field_ = pressPop_ - 1000;
                }
            } else if (popup_ == Popup::Rate) {
                if (pressPop_ < 0 && !popWin_.contains(mx, my)) popup_ = Popup::Detail;
            } else if (const int hit = popHit(mx, my); hit >= 0 && hit == pressPop_) {
                popMenu_.setFocus(hit);
                if (popup_ == Popup::Filter) {
                    const FRect rc = popRects_[static_cast<size_t>(hit)];
                    const int values = static_cast<int>(popMenu_.items.size()) - 2;
                    const bool left = hit < values && mx > rc.r() - rc.w * 0.5f - 2 && mx < rc.r() - rc.w * 0.25f;
                    filterChange(hit, left ? -1 : 1);
                    const std::vector<std::string> rows = filterRows();
                    for (size_t i = 0; i < rows.size() && i < popMenu_.items.size(); ++i) popMenu_.items[i].label = rows[i];
                    sound_ = MenuSound::Confirm;
                } else {
                    pending_ = runAction(popMenu_.items[static_cast<size_t>(hit)].label);
                }
            } else if (hit < 0 && pressPop_ < 0 && !popWin_.contains(mx, my) && popup_ != Popup::Text) {
                closePopup();  // a click outside the window cancels it
            }
            return true;
        }
        if (wasDrag) {  // a flick keeps going a little
            const int maxFirst = std::max(0, lineCount() - visRows_);
            first_ = std::clamp(first_ + static_cast<int>(std::lround(dragVel_ * 6.0f)), 0, maxFirst);
            focus_ = std::clamp(focus_, first_ * cols_, std::max(first_ * cols_, (first_ + visRows_) * cols_ - 1));
            focus_ = std::clamp(focus_, 0, std::max(0, rowCount() - 1));
            return true;
        }
        if (pressTab_ >= 0 && tabRects_[pressTab_].contains(mx, my)) {
            if (static_cast<int>(tab_) != pressTab_) { setTab(static_cast<Tab>(pressTab_)); sound_ = MenuSound::Move; }
            return true;
        }
        if (pressBar_ >= 0 && barRects_[pressBar_].contains(mx, my)) {
            zone_ = Zone::Bar;
            barFocus_ = pressBar_;
            sound_ = MenuSound::Confirm;
            pending_ = activateBar(pressBar_);
            return true;
        }
        if (pressDetail_ >= 0 && detailBtn_[pressDetail_].contains(mx, my)) {
            pending_ = detailButton(pressDetail_);
            return true;
        }
        if (pressRetry_ && retryR_.contains(mx, my)) {
            if (!retryOnline()) {  // offline: ask again on the worker thread (online-nohang); else a plain reload
                ensureOnline(true);
                applyFilter();
            }
            sound_ = MenuSound::Confirm;
            return true;
        }
        if (pressRow_ >= 0 && rowAt(mx, my) == pressRow_) {
            zone_ = Zone::List;
            focus_ = pressRow_;
            pending_ = openRow(focus_);
        }
        return true;
    }
    if (e.type != SDL_KEYDOWN || popup_ != Popup::None) return false;
    const SDL_Keycode k = e.key.keysym.sym;
    const bool ctrl = (e.key.keysym.mod & KMOD_CTRL) != 0;
    const int t = static_cast<int>(tab_);
    if (k == SDLK_q || (k == SDLK_TAB && (e.key.keysym.mod & KMOD_SHIFT))) { setTab(static_cast<Tab>((t + kTabCount - 1) % kTabCount)); sound_ = MenuSound::Move; return true; }
    if (k == SDLK_e || k == SDLK_TAB) { setTab(static_cast<Tab>((t + 1) % kTabCount)); sound_ = MenuSound::Move; return true; }
    if (k == SDLK_SLASH || (ctrl && k == SDLK_f)) {
        openSearch();
        swallowText_ = k == SDLK_SLASH;  // the '/' also arrives as text: not part of the search
        return true;
    }
    if (k == SDLK_F3) { openFilter(); return true; }
    if (k == SDLK_v && !ctrl && filtersVerified()) { toggleOnlyReady(); sound_ = MenuSound::Confirm; return true; }  // the button's badge key
    if (k == SDLK_PAGEUP) { moveFocus(-visRows_ * cols_); return true; }
    if (k == SDLK_PAGEDOWN) { moveFocus(visRows_ * cols_); return true; }
    if (k == SDLK_HOME) { moveFocus(-rowCount()); return true; }
    if (k == SDLK_END) { moveFocus(rowCount()); return true; }
    if (k == SDLK_F5 && tab_ == Tab::Online) {
        if (const auto svc = listService()) svc->forgetList();
        ensureOnline(true);
        applyFilter();
        showToast(listRemote() ? "Reloading the online list..." : "Stage list reloaded");
        return true;
    }
    const LevelInfo* lv = focusedLevel();
    if (lv && lv->source != LevelSource::Game && (k == SDLK_F2 || k == SDLK_DELETE)) {
        actionPath_ = lv->path;
        if (k == SDLK_F2 && lv->source == LevelSource::Mine) openRename();
        else if (k == SDLK_F2) return true;
        else pending_ = runAction("Delete");
        return true;
    }
    return false;
}

// --- drawing (kit units) ---

std::string LevelsHub::summary() const {
    const LevelFilter& f = filter_[static_cast<int>(tab_)];
    std::string s;
    if (tab_ == Tab::Online) {
        const std::vector<std::string> sorts = onlineSortNames();
        s = "Sort by " + sorts[static_cast<size_t>(std::clamp(onlineSortPick_, 0, static_cast<int>(sorts.size()) - 1))];
        if (onlineShow_ != kShowAll) s += "  " + std::string(showName(onlineShow_));
        // a remembered filter that hides most of the list says so (ship 57: "Works in Revival" alone showed "No results")
        if (versionPick_ > 0) s += "  " + versionNames()[static_cast<size_t>(std::clamp(versionPick_, 0, static_cast<int>(versionNames().size()) - 1))];
        if (checkPick_ > 0 && !checkByKey_.empty()) s += checkPick_ == 1 ? "  Works in Revival" : "  Has missing objects";
        if (!creatorIdName_.empty()) s += "  Levels by " + creatorIdName_;
    } else {
        s = "Sort by " + levelSortLabel(localSort_[tab_ == Tab::Game ? 1 : 0]);
    }
    if (!f.title.empty()) s += "  Title '" + f.title + "'";
    if (!f.creator.empty()) s += "  By '" + f.creator + "'";
    if (!f.style.empty()) s += "  " + f.style;
    if (!f.theme.empty()) s += "  " + f.theme;
    if (!f.themeType.empty()) s += "  " + f.themeType + " themes";
    if (!f.group.empty()) s += "  " + f.group;
    return s;
}


void LevelsHub::toKit(int ux, int uy, float& kx, float& ky) const {
    kx = static_cast<float>(ux) * kitPerUi_;
    ky = static_cast<float>(uy) * kitPerUi_;
}

FRect LevelsHub::rowRect(int row) const {
    const float w = listR_.w - (lineCount() > visRows_ ? 7.0f : 0.0f);  // room for the scroll bar
    if (cols_ > 1) {  // grid: cols_ cards a line
        const float gap = pixel_ ? 3.0f : 4.0f, cw = (w - gap * static_cast<float>(cols_ - 1)) / static_cast<float>(cols_);
        const int line = row / cols_, col = row % cols_;
        return {listR_.x + static_cast<float>(col) * (cw + gap), listR_.y + (static_cast<float>(line) - scroll_) * rowPitch_, cw, rowH_};
    }
    return {listR_.x, listR_.y + (static_cast<float>(row) - scroll_) * rowPitch_, w, rowH_};
}

// Everything that depends on the canvas: strips, the two columns, how many rows fit, the header / footer buttons.
void LevelsHub::layout(float W, float H, bool pixel) {
    canvasW_ = W;
    canvasH_ = H;
    pixel_ = pixel;
    wide_ = W >= 300;
    compact_ = W < 260;
    const float mx = pixel ? 6.0f : 10.0f, gap = pixel ? 6.0f : 8.0f;
    // The header holds the shared Back (design pass): tall enough to centre its 44 px pill (32 / 28 px from the corner).
    const float hh = (pixel ? 24.0f : std::max(28.0f, 2 * kit::kBackY + kit::kBackH)) + safe_.t, fh = (pixel ? 22.0f : 26.0f) + safe_.b;
    headerR_ = {0, 0, W, hh};
    footerR_ = {0, H - fh, W, fh};
    const float bodyY = hh + (pixel ? 4.0f : 6.0f), bodyB = H - fh - (pixel ? 4.0f : 6.0f);
    const float left = safe_.l + mx, right = W - safe_.r - mx;
    const float listW = wide_ ? std::round((right - left - gap) * 0.6f) : right - left;
    listR_ = {std::round(left), std::round(bodyY), listW, std::round(bodyB - bodyY)};
    detailR_ = wide_ ? FRect{listR_.r() + gap, listR_.y, right - listR_.r() - gap, listR_.h} : FRect{};
    rowH_ = compact_ ? 30.0f : (pixel ? 31.0f : 32.0f);
    rowPitch_ = rowH_ + (pixel ? 2.0f : 3.0f);
    cols_ = 1;
    if (gridView_ && tab_ == Tab::Online && onlineFetched_) {  // grid: a 16:9 picture with the title and creator under it
        cols_ = listW >= 230 ? 3 : 2;
        const float gap = pixel ? 3.0f : 4.0f, cw = (listW - 7.0f - gap * static_cast<float>(cols_ - 1)) / static_cast<float>(cols_);
        rowH_ = std::round(cw * 9.0f / 16.0f) + (pixel ? 18.0f : 20.0f);
        rowPitch_ = rowH_ + gap;
    }
    visRows_ = std::max(1, static_cast<int>(std::floor((listR_.h + (pixel ? 2.0f : 3.0f)) / rowPitch_)));
    // Header buttons.
    const float ib = pixel ? 16.0f : 18.0f, cy = safe_.t + (hh - safe_.t) / 2;
    barRects_[kBarBack] = kit::backRect(compact_);  // the shared Back (focus and clicks use it)
    barRects_[kBarFilter] = {right - ib, cy - ib / 2, ib, ib};
    if (compact_) {
        barRects_[kBarSearch] = {barRects_[kBarFilter].x - 4 - ib, cy - ib / 2, ib, ib};
    } else {
        const float sw = wide_ ? 112.0f : 90.0f;
        barRects_[kBarSearch] = {barRects_[kBarFilter].x - 4 - sw, cy - (pixel ? 7.0f : 8.0f), sw, pixel ? 14.0f : 16.0f};
    }
    searchR_ = barRects_[kBarSearch];
    // Footer buttons (right to left): Reset, Codes, Random. Icon buttons when narrow.
    const float bh = pixel ? 14.0f : 15.0f, fcy = footerR_.y + (fh - safe_.b) / 2;
    float x = right;
    const bool source = tab_ == Tab::Online && neoarc_;
    const int order[4] = {kBarReset, kBarShare, kBarRandom, kBarSource};
    const char* labels[4] = {"Reload", tab_ == Tab::Online && onNeoarc() ? "My levels" : "Codes", "Surprise me", ""};  // widths: "Reload" is wider
    barRects_[kBarSource] = {};
    for (int i = 0; i < (source ? 4 : 3); ++i) {
        float w = compact_ ? ib : kit::textW(labels[i], kBody, kit::Weight::Bold) + 12 + kBody * 1.15f + 2.7f;
        if (order[i] == kBarSource)  // two segments side by side: "Server" (ours) | "Discord server" (neoarc's)
            w = compact_ ? ib * 2 + 2 : kit::textW(kSourceLabels[0], kBody, kit::Weight::Bold) + kit::textW(kSourceLabels[1], kBody, kit::Weight::Bold) + 26;
        x -= w;
        barRects_[order[i]] = compact_ ? FRect{x, fcy - ib / 2, ib, ib} : FRect{x, fcy - bh / 2, w, bh};
        x -= 4;
    }
    // "Only show ready levels" (verified levels): left of the others, GAME / ONLINE only, when a verdict file loaded. A kit
    // button with the label and an on/off switch; its key (V / R3) is a small badge on its corner, never the only way in.
    barRects_[kBarReady] = {};
    if (filtersVerified()) {
        const float w = compact_ ? ib : kit::textW(kReadyLabel, kBody, kit::Weight::Bold) + 6 + kit::kSwitchW + 12;
        x -= w;
        barRects_[kBarReady] = compact_ ? FRect{x, fcy - ib / 2, ib, ib} : FRect{x, fcy - bh / 2, w, bh};
    }
}

void LevelsHub::drawBackground(SDL_Renderer*, const UiSkin&, int, int) const {}

void LevelsHub::drawAvatar(SDL_Renderer* r, const std::string& id, const std::string& icon, uint32_t bg, float cx, float cy, float rad) {
    const kit::Look& L = kit::look();
    kit::circle(r, cx, cy, rad + 0.8f, L.rim);
    kit::circle(r, cx, cy, rad, bg ? bg : L.panelAlt);
    if (icon.empty()) return;
    auto it = iconCache_.find(id);
    if (it == iconCache_.end()) {
        const auto bmp = pixelart::decode(16, 16, icon);
        it = iconCache_.emplace(id, bmp ? *bmp : pixelart::Bitmap{}).first;
    }
    const pixelart::Bitmap& b = it->second;
    if (b.w != 16) return;
    const float cell = rad * 2 / 16.0f * 0.94f, ox = cx - cell * 8, oy = cy - cell * 8;
    for (int py = 0; py < b.h; ++py)
        for (int px = 0; px < b.w; ++px) {
            const pixelart::Colour c = b.get(px, py);
            if (pixelart::channel(c, 3) == 0) continue;
            const float mxp = ox + (px + 0.5f) * cell - cx, myp = oy + (py + 0.5f) * cell - cy;
            if (mxp * mxp + myp * myp > rad * rad) continue;
            const uint32_t rgb = (pixelart::channel(c, 0) << 16) | (pixelart::channel(c, 1) << 8) | pixelart::channel(c, 2);
            kit::fill(r, {ox + px * cell, oy + py * cell, cell + 0.02f, cell + 0.02f}, kit::argb(rgb));
        }
}

// A level's picture (LevelThumbnails, a real render of its start) in a rounded frame; a shimmer while it is made.
// `styleTile` (online levels with no picture yet): the game style's name on its accent, which is real information.
void LevelsHub::drawThumb(SDL_Renderer* r, const LevelInfo* lv, FRect rc, float round, const std::string& styleTile) {
    const kit::Look& L = kit::look();
    kit::roundFill(r, rc, round, kit::argb(0x05060A));
    SDL_Texture* t = lv && !lv->path.empty() && thumbs_ ? thumbs_->get(*lv) : nullptr;
    if (t) {
        SDL_SetTextureScaleMode(t, SDL_ScaleModeLinear);
        const FRect in = rc.inset(0.5f);
        const SDL_FRect dst{in.x, in.y, in.w, in.h};
        SDL_RenderCopyF(r, t, nullptr, &dst);
    } else if (lv && !lv->path.empty() && (lv->broken || (thumbs_ && thumbs_->failed(*lv)))) {
        kit::icon(r, Icon::Warning, rc.cx(), rc.cy(), std::min(rc.w, rc.h) * 0.45f, L.danger);
    } else if (!styleTile.empty() && (!lv || lv->path.empty())) {
        const kit::Argb d = styleDot(styleTile);
        kit::roundGradient(r, rc.inset(0.5f), round, kit::mix(d ? d : L.accent, kit::argb(0x000000), 0.35f), kit::mix(d ? d : L.accent, kit::argb(0x000000), 0.7f));
        const float sz = std::clamp(rc.h * 0.3f, 4.0f, 9.0f);
        kit::textMid(r, kit::fit(styleTile, sz, rc.w - 4, kit::Weight::Heavy), rc.cx(), rc.y, rc.h, sz, kit::argb(0xFFFFFF), kit::Align::Center, kit::Weight::Heavy);
    } else {
        const float a = 0.5f + 0.5f * std::sin(anim::now() * 4.0f + rc.x * 0.05f);
        kit::roundFill(r, rc.inset(0.5f), round, kit::withAlpha(L.panelAlt, 0.5f + 0.35f * a));
    }
    kit::roundFrame(r, rc, round, 0.5f, kit::argb(0x000000, 160));
}

// A picture from the list's server (neoarc's server: the forum post's image), cropped to fill `rc`. False when there is none
// (yet: the service fetches it in the background and the next frames pick it up).
bool LevelsHub::drawPicture(SDL_Renderer* r, const StageMeta& s, FRect rc, float round) {
    const std::shared_ptr<IStageService> svc = listService();
    if (!svc) return false;
    const std::string file = svc->picturePath(s);
    if (file.empty()) return false;
    SDL_Texture* t = nullptr;
    if (auto it = pictureTex_.find(file); it != pictureTex_.end()) {
        t = it->second;
    } else {
        // Speed: the service hands over small pictures (256x144, shrunk on its worker thread); still only a few are read per
        // frame so a fast scroll never stalls, and the least recently drawn go first past the cap (was: all 96 dropped at once).
        if (pictureLoadFrame_ != frame_) { pictureLoadFrame_ = frame_; pictureLoads_ = 0; }
        if (pictureLoads_ >= pictureBudget()) return false;  // next frame (none while the list flies past)
        ++pictureLoads_;
        if (pictureTex_.size() >= 160) {
            std::string oldest;
            int when = INT32_MAX;
            for (const auto& [f, used] : pictureUsed_)
                if (used < when) { when = used; oldest = f; }
            if (auto o = pictureTex_.find(oldest); o != pictureTex_.end()) {
                if (o->second) SDL_DestroyTexture(o->second);
                pictureTex_.erase(o);
            }
            pictureUsed_.erase(oldest);
        }
        if (SDL_Surface* sf = IMG_Load(file.c_str())) {
            t = SDL_CreateTextureFromSurface(r, sf);
            SDL_FreeSurface(sf);
        }
        pictureTex_[file] = t;  // a broken file stays null: not loaded again every frame
    }
    pictureUsed_[file] = frame_;
    if (!t) return false;
    int tw = 0, th = 0;
    SDL_QueryTexture(t, nullptr, nullptr, &tw, &th);
    if (tw <= 0 || th <= 0) return false;
    const FRect in = rc.inset(0.5f);
    const float want = in.w / in.h, have = static_cast<float>(tw) / static_cast<float>(th);
    SDL_Rect src{0, 0, tw, th};
    if (have > want) { src.w = static_cast<int>(static_cast<float>(th) * want); src.x = (tw - src.w) / 2; }
    else { src.h = static_cast<int>(static_cast<float>(tw) / want); src.y = (th - src.h) / 2; }
    kit::roundFill(r, rc, round, kit::argb(0x05060A));
    SDL_SetTextureScaleMode(t, SDL_ScaleModeLinear);
    const SDL_FRect dst{in.x, in.y, in.w, in.h};
    SDL_RenderCopyF(r, t, &src, &dst);
    kit::roundFrame(r, rc, round, 0.5f, kit::argb(0x000000, 160));
    return true;
}

// A level with no server picture: the level file is fetched by the service (one at a time, only for cards drawn here, never
// while the list flies past) and rendered by LevelThumbnails like a local level's picture, cached in MyLevels/.neoarc/generated.
// False while it is not ready (the caller draws its placeholder); a real picture always wins (drawPicture comes first).
bool LevelsHub::drawGenerated(SDL_Renderer* r, const StageMeta& s, FRect rc, float round) {
    const std::shared_ptr<IStageService> svc = listService();
    if (!svc || !neoThumbs_) return false;
    const std::string file = svc->previewLevelFile(s, !scrollingFast());
    if (file.empty()) return false;
    auto it = neoPreview_.find(s.id);
    if (it == neoPreview_.end()) it = neoPreview_.emplace(s.id, levelInfoFor(file, LevelSource::Game, "")).first;
    if (pictureLoadFrame_ != frame_) { pictureLoadFrame_ = frame_; pictureLoads_ = 0; }
    const int before = neoThumbs_->loadsThisFrame();
    SDL_Texture* t = neoThumbs_->get(it->second, std::max(0, before + pictureBudget() - pictureLoads_));
    pictureLoads_ += neoThumbs_->loadsThisFrame() - before;  // a PNG read counts in the same per-frame budget as pictures
    if (!t) return false;
    int tw = 0, th = 0;
    SDL_QueryTexture(t, nullptr, nullptr, &tw, &th);
    if (tw <= 0 || th <= 0) return false;
    const FRect in = rc.inset(0.5f);
    const float want = in.w / in.h, have = static_cast<float>(tw) / static_cast<float>(th);
    SDL_Rect src{0, 0, tw, th};
    if (have > want) { src.w = static_cast<int>(static_cast<float>(th) * want); src.x = (tw - src.w) / 2; }
    else { src.h = static_cast<int>(static_cast<float>(tw) / want); src.y = (th - src.h) / 2; }
    kit::roundFill(r, rc, round, kit::argb(0x05060A));
    SDL_SetTextureScaleMode(t, SDL_ScaleModeLinear);
    const SDL_FRect dst{in.x, in.y, in.w, in.h};
    SDL_RenderCopyF(r, t, &src, &dst);
    kit::roundFrame(r, rc, round, 0.5f, kit::argb(0x000000, 160));
    return true;
}

namespace {
// "2026-11-30" for a unix time (the post date of a level on neoarc's server), "-" when unknown.
std::string dateText(int64_t t) {
    if (t <= 0) return "-";
    const std::time_t tt = static_cast<std::time_t>(t);
    std::tm tm{};
#ifdef _WIN32
    gmtime_s(&tm, &tt);
#else
    gmtime_r(&tt, &tm);
#endif
    char buf[16];
    std::strftime(buf, sizeof buf, "%Y-%m-%d", &tm);
    return buf;
}
}  // namespace

// One level card. Local levels: title, creator, then style / size / date. Online: title, creator + avatar, then the
// stats with icons. `press` > 0 squashes the card a little.
// Grid view (ONLINE): the picture fills the card's top, title and creator under it; Saved / Yours / Favourite as small chips.
void LevelsHub::drawTile(SDL_Renderer* r, int row, FRect base, bool focused, bool hover, float press) {
    const kit::Look& L = kit::look();
    const int i = indexOfRow(row);
    if (i < 0 || tab_ != Tab::Online) return;
    const size_t si = shown_[static_cast<size_t>(i)];
    const StageMeta& s = online_[si];
    const float sc = anim::ease(anim::id("lv.row.sc", static_cast<uint32_t>(row & 63)), press > 0 ? 0.985f : 1.0f, anim::kBouncy);
    const FRect rc = base.scaled(sc);
    const float hv = anim::fade(anim::id("lv.row.hv", static_cast<uint32_t>(row & 63)), focused || hover ? 1.0f : 0.0f, anim::tHover);
    kit::card(r, rc, hv, L.accent);  // the shared card look (engine/ui/Kit.h)
    const float textH = pixel_ ? 18.0f : 20.0f;
    const FRect pic{rc.x + 2.5f, rc.y + 2.5f, rc.w - 5, rc.h - textH - 2.5f};
    const bool neo = onNeoarc();
    if (!(neo && (drawPicture(r, s, pic, 2.0f) || drawGenerated(r, s, pic, 2.0f)))) {
        if (neo) {
            kit::roundFill(r, pic, 2.0f, kit::withAlpha(L.panelAlt, 0.7f));
            kit::icon(r, Icon::Picture, pic.cx(), pic.cy(), pic.h * 0.4f, L.textDim);
        } else {
            drawThumb(r, si < onlinePreview_.size() ? &onlinePreview_[si] : nullptr, pic, 2.0f, s.style);
        }
    }
    // chips over the picture's top corner
    float cx = pic.r() - 2;
    auto corner = [&](const char* tag, kit::Argb dot) {
        const float w = chipW(tag, dot != 0, kSmall - 0.3f);
        if (cx - w < pic.x + 2) return;
        kit::chip(r, cx - w, pic.y + 2, tag, dot, kSmall - 0.3f);
        cx -= w + 3;
    };
    if (isSaved(s)) corner("Saved", L.ok);
    if (s.mine) corner(s.pending ? "Waiting" : "Yours", kit::argb(0x2F7FE0));
    if (isFavourite(s)) corner("Favourite", kit::argb(0xF2B705));
    if (!s.mine && filtersVerified())
        if (const float w = markChipW(onlineMark(si)); w > 0 && cx - w >= pic.x + 2) {
            markChip(r, cx - w, pic.y + 2, onlineMark(si));
            cx -= w + 3;
        }
    const float sT = pixel_ ? 5.0f : 5.6f, bh = textH / 2;
    const float tx = rc.x + 4, right = rc.r() - 4, ty = pic.b() + 1;
    kit::textMid(r, kit::fit(s.title, sT, right - tx, kit::Weight::Bold), tx, ty, bh, sT, L.text, kit::Align::Left, kit::Weight::Bold);
    kit::textMid(r, kit::fit("by " + s.creator, kSmall, right - tx), tx, ty + bh, bh, kSmall, L.textSoft);
}

void LevelsHub::drawRow(SDL_Renderer* r, int row, FRect base, bool focused, bool hover, float press) {
    const kit::Look& L = kit::look();
    const float sc = anim::ease(anim::id("lv.row.sc", static_cast<uint32_t>(row & 63)), press > 0 ? 0.985f : 1.0f, anim::kBouncy);
    const FRect rc = base.scaled(sc);
    const float hv = anim::fade(anim::id("lv.row.hv", static_cast<uint32_t>(row & 63)), focused || hover ? 1.0f : 0.0f, anim::tHover);
    kit::card(r, rc, hv, L.accent);  // the shared card look (engine/ui/Kit.h)
    const float th = rc.h - 5, tw = th * kThumbAspect;
    const FRect thumb{rc.x + 2.5f, rc.y + 2.5f, tw, th};
    const float tx = thumb.r() + 6, right = rc.r() - 6;
    const float bh = (rc.h - 4) / 3.0f;
    const float sT = pixel_ ? 5.0f : 5.6f;
    auto band = [&](int i) { return rc.y + 2 + bh * static_cast<float>(i); };
    if (newRow(row)) {
        kit::roundFill(r, thumb, 2.0f, kit::mix(L.panelAlt, L.accent, 0.25f));
        kit::roundFrame(r, thumb, 2.0f, 0.5f, kit::withAlpha(L.accent, 0.8f));
        kit::icon(r, Icon::Plus, thumb.cx(), thumb.cy(), thumb.h * 0.62f, L.accent, true);
        kit::textMid(r, "New level", tx, band(0), bh * 1.5f, sT + 0.4f, L.accent, kit::Align::Left, kit::Weight::Heavy);
        kit::textMid(r, kit::fit("Start an empty level in the editor", kSmall, right - tx), tx, band(1) + bh * 0.5f, bh * 1.2f, kSmall, L.textDim);
        return;
    }
    const int i = indexOfRow(row);
    if (i < 0) return;
    if (tab_ == Tab::Online) {
        const size_t si = shown_[static_cast<size_t>(i)];
        const StageMeta& s = online_[si];
        const bool neo = onNeoarc();
        if (!(neo && (drawPicture(r, s, thumb, 2.0f) || drawGenerated(r, s, thumb, 2.0f)))) {
            if (neo) {  // no picture (yet, or pictures off): a calm placeholder, not the loading shimmer
                kit::roundFill(r, thumb, 2.0f, kit::withAlpha(L.panelAlt, 0.7f));
                kit::icon(r, Icon::Picture, thumb.cx(), thumb.cy(), thumb.h * 0.45f, L.textDim);
            } else {
                drawThumb(r, si < onlinePreview_.size() ? &onlinePreview_[si] : nullptr, thumb, 2.0f, s.style);
            }
        }
        const bool have = isSaved(s);
        float tr = right;
        if (have) {
            const float w = chipW("Saved", true, kSmall - 0.3f);
            kit::chip(r, tr - w, band(0) + (bh - 10) / 2, "Saved", L.ok, kSmall - 0.3f);
            tr -= w + 4;
        }
        if (s.mine) {  // the player's own upload (Beta 5); "Waiting for approval" until a moderator lets it into the public list
            const char* tag = s.pending ? "Yours - waiting for approval" : "Yours";
            const float w = chipW(tag, true, kSmall - 0.3f);
            kit::chip(r, tr - w, band(0) + (bh - 10) / 2, tag, kit::argb(0x2F7FE0), kSmall - 0.3f);
            tr -= w + 4;
        }
        if (!s.mine && filtersVerified())  // Looks right / Revival / Differs / Not checked yet / Broken (never on the player's own upload)
            if (const float w = markChipW(onlineMark(si)); w > 0) {
                markChip(r, tr - w, band(0) + (bh - 10) / 2, onlineMark(si));
                tr -= w + 4;
            }
        kit::textMid(r, kit::fit(s.title, sT, tr - tx, kit::Weight::Bold), tx, band(0), bh, sT, L.text, kit::Align::Left, kit::Weight::Bold);
        float cx = tx;
        if (!s.creatorIcon.empty()) {
            drawAvatar(r, s.id, s.creatorIcon, s.creatorBg, tx + 3.4f, band(1) + bh / 2, 3.4f);
            cx += 9.0f;
        }
        kit::textMid(r, kit::fit("by " + s.creator, kSmall, right - cx), cx, band(1), bh, kSmall, L.textSoft);
        const double cr = clearRate(s);
        const std::string clr = cr < 0 ? "-" : std::to_string(static_cast<int>(cr * 100 + 0.5)) + "%";
        struct Stat { Icon ic; std::string v; };
        const Stat stats[4] = {{Icon::Heart, std::to_string(s.likes)}, {Icon::Cloud, std::to_string(s.downloads)}, {Icon::Flag, clr},
                               {Icon::Star, ratingText(s.rating)}};
        const Stat neoStats[2] = {{Icon::Heart, std::to_string(s.likes)}, {Icon::Info, dateText(s.uploaded)}};  // likes = "jump" reactions
        float x = tx;
        const float is = pixel_ ? 6.0f : 5.0f;
        for (const Stat& st : neo ? std::vector<Stat>(neoStats, neoStats + 2) : std::vector<Stat>(stats, stats + 4)) {
            kit::icon(r, st.ic, x + is / 2, band(2) + bh / 2, is, st.ic == Icon::Heart ? L.danger : L.textDim, st.ic == Icon::Heart);
            kit::textMid(r, st.v, x + is + 1.5f, band(2), bh, kSmall, L.textSoft, kit::Align::Left, kit::Weight::Bold);
            x += is + 1.5f + kit::textW(st.v, kSmall, kit::Weight::Bold) + 6;
        }
        const std::string sl = neo && s.style.empty() ? std::string() : styleLabel(s.style, s.theme);
        const float w = kit::textW(sl, kSmall) + 8;
        if (!sl.empty() && x + w < right) {
            if (const kit::Argb d = styleDot(s.style)) kit::circle(r, right - w + 1.5f, band(2) + bh / 2, 1.8f, d);
            kit::textMid(r, sl, right, band(2), bh, kSmall, L.textDim, kit::Align::Right);
        }
        return;
    }
    const LevelInfo& lv = list()[shown_[static_cast<size_t>(i)]];
    drawThumb(r, &lv, thumb, 2.0f);
    std::string tag;
    kit::Argb dot = 0;
    if (lv.source == LevelSource::Downloaded) { tag = "Downloaded"; dot = L.ok; }
    else if (tab_ == Tab::Game) tag = kit::fit(lv.group, kSmall - 0.3f, 96, kit::Weight::Bold);
    float tr = right;
    if (tab_ == Tab::Game && filtersVerified())  // Looks right / Revival / Differs / Not checked yet / Broken (never on MY LEVELS)
        if (const VerifyMark m = gameMark(shown_[static_cast<size_t>(i)]); markChipW(m) > 0) {
            const float w = markChipW(m);
            markChip(r, tr - w, band(0) + (bh - 10) / 2, m);
            tr -= w + 4;
        }
    if (!tag.empty()) {
        const float w = chipW(tag, dot != 0, kSmall - 0.3f);
        kit::chip(r, tr - w, band(0) + (bh - 10) / 2, tag, dot, kSmall - 0.3f);
        tr -= w + 4;
    }
    kit::textMid(r, kit::fit(displayName(lv), sT, tr - tx, kit::Weight::Bold), tx, band(0), bh, sT, L.text, kit::Align::Left, kit::Weight::Bold);
    if (lv.broken) {
        kit::icon(r, Icon::Warning, tx + 3, band(1) + bh / 2, 5, L.danger);
        kit::textMid(r, "Can't read this file", tx + 9, band(1), bh, kSmall, L.danger);
        return;
    }
    if (!lv.creator.empty()) kit::textMid(r, kit::fit("by " + lv.creator, kSmall, right - tx), tx, band(1), bh, kSmall, L.textSoft);
    else if (const std::string file = stripOnlineId(lv.name); displayName(lv) != file)  // the file name, never its "[online id]"
        kit::textMid(r, kit::fit(file, kSmall, right - tx), tx, band(1), bh, kSmall, L.textSoft);
    float x = tx;
    if (lv.metaLoaded && !lv.style.empty()) {
        if (const kit::Argb d = styleDot(lv.style)) { kit::circle(r, x + 2.0f, band(2) + bh / 2, 2.0f, d); x += 6; }
        const std::string sl = styleLabel(lv.style, lv.theme);
        kit::textMid(r, sl, x, band(2), bh, kSmall, L.text, kit::Align::Left, kit::Weight::Bold);
        x += kit::textW(sl, kSmall, kit::Weight::Bold) + 6;
    }
    kit::textMid(r, kit::fit(metaLine(lv), kSmall, right - x), x, band(2), bh, kSmall, L.textDim);
}

void LevelsHub::drawList(SDL_Renderer* r) {
    const kit::Look& L = kit::look();
    const int n = rowCount();
    const float now = anim::now();
    const SDL_Rect clip{static_cast<int>(std::floor(listR_.x - 5)), static_cast<int>(std::floor(listR_.y - 3)),
                        static_cast<int>(std::ceil(listR_.w + 10)), static_cast<int>(std::ceil(listR_.h + 6))};
    SDL_RenderSetClipRect(r, &clip);
    const bool loading = tab_ == Tab::Online && !onlineFetched_;
    if (loading) {
        // Skeleton cards (docs 11.7): the real rows follow when the list arrives.
        for (int v = 0; v < visRows_ + 1; ++v) {
            const FRect rc{listR_.x, listR_.y + static_cast<float>(v) * rowPitch_, listR_.w, rowH_};
            kit::roundFill(r, rc, kit::rCard, kit::withAlpha(L.panel, 0.9f));
            const float a = 0.10f + 0.10f * (0.5f + 0.5f * std::sin(now * 4.0f - static_cast<float>(v) * 0.7f));
            const float th = rc.h - 5;
            kit::roundFill(r, {rc.x + 2.5f, rc.y + 2.5f, th * kThumbAspect, th}, 2, kit::withAlpha(L.textBright, a));
            const float tx = rc.x + th * kThumbAspect + 9;
            kit::roundFill(r, {tx, rc.y + 6, std::min(110.0f, rc.w - tx - 20), 5}, 2, kit::withAlpha(L.textBright, a));
            kit::roundFill(r, {tx, rc.y + 15, std::min(70.0f, rc.w - tx - 20), 4}, 2, kit::withAlpha(L.textBright, a * 0.8f));
            kit::roundFill(r, {tx, rc.y + 23, std::min(90.0f, rc.w - tx - 20), 4}, 2, kit::withAlpha(L.textBright, a * 0.6f));
        }
        SDL_RenderSetClipRect(r, nullptr);
        const std::string msg = "Loading stage list, Please wait.";
        const float w = kit::textW(msg, kBody, kit::Weight::Bold) + 20;
        const FRect pill{listR_.cx() - w / 2, listR_.cy() - 8, w, 16};
        kit::shadow(r, pill, 8, 2);
        kit::roundFill(r, pill, 8, L.window);
        kit::roundFrame(r, pill, 8, 0.4f, L.rim);
        kit::textMid(r, msg, pill.cx(), pill.y, pill.h, kBody, L.text, kit::Align::Center, kit::Weight::Bold);
        return;
    }
    const float listT = now - listAt_;
    const int v0 = std::max(0, static_cast<int>(std::floor(scroll_))) * cols_;
    for (int v = v0; v < n && v < v0 + (visRows_ + 2) * cols_; ++v) {
        FRect rc = rowRect(v);
        if (rc.y > listR_.b() + 2) break;
        const int vi = (v - v0) / cols_;
        const float delay = anim::reduceMotion() ? 0.0f : anim::stagger(vi, 0.03f, 8);
        const float a = anim::reduceMotion() ? 1.0f : anim::kOut.at(std::clamp((listT - delay) / 0.2f, 0.0f, 1.0f));
        if (a <= 0.01f) continue;
        kit::Opacity op(a);
        rc = rc.moved(0, (1 - a) * 6);
        hitRows_.push_back({v, rc});
        const bool foc = popup_ == Popup::None && zone_ == Zone::List && v == focus_;
        const bool hov = popup_ == Popup::None && hoverRow_ == v;
        if (cols_ > 1) drawTile(r, v, rc, foc, hov, pressDown_ && !dragging_ && pressRow_ == v ? 1.0f : 0.0f);
        else drawRow(r, v, rc, foc, hov, pressDown_ && !dragging_ && pressRow_ == v ? 1.0f : 0.0f);
        if (v == focus_) rimTarget_ = rc;
    }
    // One page ahead: the service starts fetching those pictures now, so they are there when the player scrolls on.
    if (tab_ == Tab::Online && onNeoarc() && !scrollingFast())
        if (const auto svc = listService())
            for (int v = v0 + (visRows_ + 2) * cols_; v < n && v <= v0 + (2 * visRows_ + 2) * cols_; ++v)
                if (const int i = indexOfRow(v); i >= 0) svc->picturePath(online_[shown_[static_cast<size_t>(i)]]);
    // Soft edges where more cards wait, then the scroll bar.
    if (lineCount() > visRows_) {
        const float maxFirst = static_cast<float>(lineCount() - visRows_);
        const float fh = 8;
        if (scroll_ < maxFirst - 0.05f) kit::roundGradient(r, {listR_.x, listR_.b() - fh, listR_.w, fh + 2}, 0, kit::withAlpha(L.bg, 0), kit::withAlpha(L.bg, 0.85f));
        if (scroll_ > 0.05f) kit::roundGradient(r, {listR_.x, listR_.y - 2, listR_.w, fh}, 0, kit::withAlpha(L.bg, 0.85f), kit::withAlpha(L.bg, 0));
        const FRect track{listR_.r() - 2.5f, listR_.y, 2.0f, listR_.h};
        kit::roundFill(r, track, 1, kit::withAlpha(L.border, 0.6f));
        const float th = std::max(10.0f, track.h * static_cast<float>(visRows_) / static_cast<float>(lineCount()));
        const float ty = track.y + (track.h - th) * std::clamp(scroll_ / maxFirst, 0.0f, 1.0f);
        kit::roundFill(r, {track.x, ty, track.w, th}, 1, kit::withAlpha(L.textDim, 0.8f));
    }
    SDL_RenderSetClipRect(r, nullptr);
    // The Revival server failed: this is the Discord list. Two short lines in a pill over the bottom of the list.
    if (tab_ == Tab::Online && onNeoarc() && !fallbackWhy_.empty() && onlineError_.empty()) {
        const std::string l1 = "Showing Discord levels", l2 = fallbackWhy_ + ", switched to Discord";
        const float w = std::min(listR_.w - 8, std::max(kit::textW(l1, kBody, kit::Weight::Bold), kit::textW(l2, kSmall)) + 20);
        const FRect pill{listR_.cx() - w / 2, listR_.b() - 26, w, 22};
        kit::shadow(r, pill, 8, 2);
        kit::roundFill(r, pill, 8, L.window);
        kit::roundFrame(r, pill, 8, 0.4f, L.rim);
        kit::textMid(r, kit::fit(l1, kBody, w - 12, kit::Weight::Bold), pill.cx(), pill.y + 1, 10, kBody, L.text, kit::Align::Center, kit::Weight::Bold);
        kit::textMid(r, kit::fit(l2, kSmall, w - 12), pill.cx(), pill.y + 11, 9, kSmall, L.textDim, kit::Align::Center);
    }
    // States that replace the list.
    retryR_ = {};
    if (tab_ == Tab::Online && !onlineError_.empty()) {
        const FRect card{listR_.cx() - 100, listR_.cy() - 38, 200, 76};
        kit::panel(r, card);
        kit::icon(r, Icon::Warning, card.cx(), card.y + 14, 14, L.danger, true);
        kit::textMid(r, kit::fit(onlineError_, kBody, card.w - 16, kit::Weight::Bold), card.cx(), card.y + 24, 10, kBody, L.text, kit::Align::Center, kit::Weight::Bold);
        retryR_ = {card.cx() - 28, card.b() - 24, 56, 16};
        const bool h = retryR_.contains(hoverX_, hoverY_);
        kit::button(r, anim::id("lv.retry"), retryR_, "Retry", true, {h, pressDown_ && pressRetry_ && h, false, false}, Icon::Reset, kSmall);
    } else if (shown_.empty() && tab_ != Tab::Mine) {
        kit::icon(r, Icon::Search, listR_.cx(), listR_.cy() - 18, 20, L.textDim);
        kit::textMid(r, "No results", listR_.cx(), listR_.cy() - 4, 12, 7.0f, L.text, kit::Align::Center, kit::Weight::Heavy);
        kit::textMid(r, onlyReady_ && filtersVerified() ? kit::fit("To see all levels, turn off \"Only show ready levels\" below", kBody, listR_.w - 12) : std::string("Sadly!"),
                     listR_.cx(), listR_.cy() + 8, 9, kBody, L.textDim, kit::Align::Center);
    }
}

// The selected level: a big picture, its facts and the main buttons (docs 21 "List + detail").
void LevelsHub::drawDetailPanel(SDL_Renderer* r) {
    const kit::Look& L = kit::look();
    for (FRect& b : detailBtn_) b = {};
    kit::panel(r, detailR_);
    const FRect in = detailR_.inset(8, 8);
    const LevelInfo* lv = focusedLevel();
    const StageMeta* st = focusedStage();
    const bool isNew = tab_ == Tab::Mine && newRow(focus_);
    const bool loading = tab_ == Tab::Online && !onlineFetched_;
    // Buttons first (bottom): [primary] [second] [More]
    const float bh = pixel_ ? 15.0f : 16.0f;
    std::string l0, l1, l2 = "More";
    Icon i0 = Icon::Play, i1 = Icon::None, i2 = Icon::Right;
    if (isNew) { l0 = "Start"; i0 = Icon::Build; l2.clear(); }
    else if (lv) {
        l0 = "Play";
        l1 = lv->source == LevelSource::Mine ? "Edit" : "Edit a copy";
        i1 = Icon::Build;
        if (lv->source != LevelSource::Mine && detailR_.w < 170) l1 = "Copy";
    } else if (st) {
        const bool have = fs::exists(downloadedPath((fs::path(myDir_) / "Downloaded").string(), *st));
        l0 = have ? "Play" : "Download";
        i0 = have ? Icon::Play : Icon::Cloud;
        if (listReadOnly()) {  // Discord server: no likes here; mine -> import, else the creator's other levels
            const bool mine = sameCreator(playerName_, st->creator);
            l1 = mine ? "These are mine" : st->creator.empty() ? "" : "Creator";
            i1 = mine ? Icon::Import : Icon::Search;
        } else {
            l1 = "Like";
            i1 = Icon::Heart;
        }
    } else {
        l2.clear();
    }
    const FRect btnRow{in.x, in.b() - bh, in.w, bh};
    if (!l0.empty() && !loading) {
        const bool three = !l1.empty() && !l2.empty();
        const float g = 4;
        const float w0 = three ? (in.w - 2 * g) * 0.4f : (l1.empty() && l2.empty() ? in.w : (in.w - g) * 0.55f);
        const float w1 = three ? (in.w - 2 * g) * 0.3f : in.w - w0 - g;
        detailBtn_[0] = {btnRow.x, btnRow.y, w0, bh};
        float x = btnRow.x + w0 + g;
        if (!l1.empty()) { detailBtn_[1] = {x, btnRow.y, w1, bh}; x += w1 + g; }
        if (!l2.empty()) detailBtn_[2] = {x, btnRow.y, btnRow.r() - x, bh};
        const std::string* labs[3] = {&l0, &l1, &l2};
        const Icon ics[3] = {i0, i1, i2};
        for (int k = 0; k < 3; ++k) {
            if (detailBtn_[k].w <= 0) continue;
            const bool h = popup_ == Popup::None && detailBtn_[k].contains(hoverX_, hoverY_);
            const bool pr = pressDown_ && pressDetail_ == k && h;
            const Icon ic = detailBtn_[k].w < 44 ? Icon::None : ics[k];
            kit::button(r, anim::id("lv.detbtn", static_cast<uint32_t>(k) + 1), detailBtn_[k],
                        kit::fit(*labs[k], kSmall, detailBtn_[k].w - 14, kit::Weight::Bold), k == 0, {h, pr, false, false}, ic, kSmall);
        }
    }
    const float bottom = btnRow.y - 5;
    // Picture
    const float availH = bottom - in.y - (pixel_ ? 60.0f : 64.0f);
    const float pw = std::min(in.w, std::max(36.0f * kThumbAspect, availH * kThumbAspect));
    const FRect pic{in.x + (in.w - pw) / 2, in.y, pw, pw / kThumbAspect};
    float y = pic.b() + 5;
    if (loading) {
        const float a = 0.10f + 0.08f * (0.5f + 0.5f * std::sin(anim::now() * 4.0f));
        kit::roundFill(r, pic, 3, kit::withAlpha(L.textBright, a));
        return;
    }
    if (isNew) {
        kit::roundFill(r, pic, 3, kit::mix(L.panelAlt, L.accent, 0.2f));
        kit::icon(r, Icon::Plus, pic.cx(), pic.cy(), pic.h * 0.5f, L.accent, true);
        kit::textMid(r, "New level", in.x, y, 12, 8.0f, L.text, kit::Align::Left, kit::Weight::Heavy);
        y += 14;
        for (const std::string& ln : wrapText("Opens the editor with an empty level. It is saved in MyLevels next to the game.", kBody, in.w, 3)) {
            kit::text(r, ln, in.x, y, kBody, L.textSoft);
            y += kit::lineH(kBody) + 0.5f;
        }
        return;
    }
    if (!lv && !st) {
        kit::roundFill(r, pic, 3, kit::withAlpha(L.panelAlt, 0.5f));
        kit::icon(r, tab_ == Tab::Online ? Icon::Cloud : Icon::Gallery, pic.cx(), pic.cy(), pic.h * 0.4f, L.textDim);
        kit::textMid(r, "Nothing selected", in.x, y, 10, kBody, L.textDim);
        return;
    }
    if (lv) {
        drawThumb(r, lv, pic, 3.0f);
    } else {
        const size_t si = shown_[static_cast<size_t>(indexOfRow(focus_))];
        if (!(onNeoarc() && (drawPicture(r, *st, pic, 3.0f) || drawGenerated(r, *st, pic, 3.0f)))) {
            if (onNeoarc()) {
                kit::roundFill(r, pic, 3, kit::withAlpha(L.panelAlt, 0.6f));
                kit::icon(r, Icon::Picture, pic.cx(), pic.cy(), pic.h * 0.4f, L.textDim);
            } else {
                drawThumb(r, si < onlinePreview_.size() ? &onlinePreview_[si] : nullptr, pic, 3.0f, st->style);
            }
        }
    }
    const std::string title = lv ? displayName(*lv) : st->title;
    kit::textMid(r, kit::fit(title, 8.0f, in.w, kit::Weight::Heavy), in.x, y, 12, 8.0f, L.text, kit::Align::Left, kit::Weight::Heavy);
    y += 13;
    if (st) {
        float cx = in.x;
        if (!st->creatorIcon.empty()) { drawAvatar(r, st->id, st->creatorIcon, st->creatorBg, in.x + 4.5f, y + 4.5f, 4.5f); cx += 12; }
        kit::textMid(r, kit::fit("by " + st->creator, kBody, in.r() - cx), cx, y, 9, kBody, L.textSoft);
        y += 11;
    } else if (!lv->creator.empty()) {
        kit::textMid(r, kit::fit("by " + lv->creator, kBody, in.w), in.x, y, 9, kBody, L.textSoft);
        y += 11;
    }
    if (lv && lv->source == LevelSource::Mine && store_) {  // uploaded: "Online" + its code (Beta 5)
        if (const auto rec = store_->upload(fs::path(lv->path).filename().string()); rec && !rec->shareCode.empty() && y + 10 <= bottom) {
            const std::string t = (rec->pending ? "Pending  " : "Online  ") + rec->shareCode;  // yellow until a moderator approves it
            kit::chip(r, in.x, y, t, rec->pending ? kit::argb(0xE0B020) : kit::argb(0x2F7FE0));
            y += 13;
        }
    }
    auto chips = [&](const std::vector<std::pair<std::string, kit::Argb>>& cs) {
        float x = in.x;
        for (const auto& c : cs) {
            const std::string t = kit::fit(c.first, kSmall, in.w - 8, kit::Weight::Bold);
            const float w = chipW(t, c.second != 0);
            if (x + w > in.r() && x > in.x) { x = in.x; y += 12; }
            if (y + 10 > bottom) return;
            kit::chip(r, x, y, t, c.second);
            x += w + 3;
        }
        y += 13;
    };
    if (st) {
        std::vector<std::pair<std::string, kit::Argb>> cs;
        if (onNeoarc()) cs = {{"Discord server", kit::look().accent}, {"Posted " + dateText(st->uploaded), 0}};
        else cs = {{styleLabel(st->style, st->theme), styleDot(st->style)}};
        if (!st->shareCode.empty()) cs.push_back({"Code " + st->shareCode, 0});
        chips(cs);
        const double cr = clearRate(*st);
        const std::string clr = cr < 0 ? "-" : std::to_string(static_cast<int>(cr * 100 + 0.5)) + "%";
        struct Stat { Icon ic; std::string v, name; };
        const Stat stats[4] = {{Icon::Heart, std::to_string(st->likes), "likes"}, {Icon::Cloud, std::to_string(st->downloads), "downloads"},
                               {Icon::Flag, clr, "cleared"}, {Icon::Star, ratingText(st->rating), "rating"}};
        if (y + 19 <= bottom) {
            const int nStats = onNeoarc() ? 1 : 4;  // neoarc's server: likes only (no downloads, clears or ratings there)
            const float cw = in.w / static_cast<float>(nStats);
            for (int k = 0; k < nStats; ++k) {
                const float cx = in.x + cw * (static_cast<float>(k) + 0.5f);
                const float vw = kit::textW(stats[k].v, kBody, kit::Weight::Bold);
                kit::icon(r, stats[k].ic, cx - vw / 2 - 3.5f, y + 4, 5.5f, stats[k].ic == Icon::Heart ? L.danger : L.textDim, stats[k].ic == Icon::Heart);
                kit::textMid(r, stats[k].v, cx + 3 - vw / 2, y, 8, kBody, L.text, kit::Align::Left, kit::Weight::Bold);
                kit::textMid(r, stats[k].name, cx, y + 9, 6, 3.4f, L.textDim, kit::Align::Center);
            }
            y += 18;
        }
        if (!st->comment.empty() && y + 10 <= bottom) {
            kit::fill(r, {in.x, y + 1, 1.5f, 9}, L.accent);
            kit::textMid(r, kit::fit(st->comment, kSmall, in.w - 6), in.x + 4, y, 11, kSmall, L.textSoft);
            y += 13;
        }
        if (!st->tags.empty() && y + 10 <= bottom) {
            std::vector<std::pair<std::string, kit::Argb>> cs2;
            for (const std::string& t : st->tags) cs2.push_back({t, 0});
            chips(cs2);
        }
    } else {
        std::vector<std::pair<std::string, kit::Argb>> cs;
        if (lv->metaLoaded) cs.push_back({styleLabel(lv->style, lv->theme), styleDot(lv->style)});
        if (lv->source == LevelSource::Downloaded) cs.push_back({"Downloaded", L.ok});
        else if (tab_ == Tab::Game) cs.push_back({lv->group, 0});
        else cs.push_back({"My level", 0});
        chips(cs);
        if (lv->broken) {
            kit::icon(r, Icon::Warning, in.x + 3, y + 4, 6, L.danger);
            kit::textMid(r, "Can't read this file", in.x + 10, y, 8, kBody, L.danger);
        } else {
            if (lv->metaLoaded && y + 9 <= bottom) {
                kit::textMid(r, std::to_string(lv->pagesW) + " x " + std::to_string(lv->pagesH) + " pages, " + formatBytes(lv->bytes), in.x, y, 9, kBody, L.textSoft);
                y += 10;
            }
            if (lv->mtime > 0 && y + 9 <= bottom)
                kit::textMid(r, (lv->source == LevelSource::Game ? "Made " : "Saved ") + formatDate(lv->mtime), in.x, y, 9, kBody, L.textDim);
        }
    }
}

void LevelsHub::drawHeader(SDL_Renderer* r) {
    const kit::Look& L = kit::look();
    {   // The header is a warp pipe lying on its side (design pass, sheet b): Levels' pipe green, a light shine along
        // the top, a darker band and rim at the bottom edge. The tabs and search sit on it.
        const kit::Argb pipe = kit::look().accent;  // the Levels area colour
        const FRect hr = headerR_;
        kit::stripedHeader(r, hr, pipe);  // solid + slow darker diagonal stripes (b55)
        kit::fill(r, {hr.x, hr.b() - 2.2f, hr.w, 2.2f}, kit::mix(pipe, kit::argb(0x000000), 0.55f));  // the pipe's lip
        kit::fill(r, {hr.x, hr.b() - 0.6f, hr.w, 0.6f}, kit::argb(0x0D3D14, 0xE0));
    }
    const float cy = safe_.t + (headerR_.h - safe_.t) / 2;
    {
        const FRect b = barRects_[kBarBack];
        const bool h = popup_ == Popup::None && b.contains(hoverX_, hoverY_);
        kit::backButton(r, {h, pressDown_ && pressBar_ == kBarBack && h, false, false}, compact_);  // focus: the hub's rim
    }
    float x = barRects_[kBarBack].r() + (pixel_ ? 5.0f : 7.0f);
    if (!compact_) {
        kit::icon(r, Icon::Gallery, x + kit::kHeaderTitleIcon / 2, cy, kit::kHeaderTitleIcon, kit::argb(0xFFFFFF), true);
        x += kit::kHeaderTitleIcon + 4;
        kit::displayText(r, "Levels", x, safe_.t, headerR_.h - safe_.t, kit::kHeaderTitle);  // the menu header look
        x += kit::textW("Levels", kit::kHeaderTitle, kit::Weight::Display) + (pixel_ ? 6.0f : 9.0f);
    }
    static const char* const kTabNames[kTabCount] = {"My levels", "Game levels", "Online"};
    static const Icon kTabIcons[kTabCount] = {Icon::Build, Icon::Gallery, Icon::Cloud};
    std::vector<kit::TabItem> items;
    for (int t = 0; t < kTabCount; ++t) items.push_back({kTabNames[t], kTabIcons[t]});
    const float avail = std::max(0.0f, barRects_[kBarSearch].x - 5 - x);  // narrow HD canvases: the bigger title can eat it all
    const bool iconsOnly = kit::tabsWidth(items, kBody, false) > avail;
    const float tw = std::min(avail, kit::tabsWidth(items, kBody, iconsOnly));
    const float tabsH = pixel_ ? 14.0f : 15.0f;
    std::vector<FRect> rects;
    kit::tabs(r, anim::id("lv.tabs"), {x, cy - tabsH / 2, tw, tabsH}, items, static_cast<int>(tab_), hoverTab_, &rects, kBody, iconsOnly);
    for (int t = 0; t < kTabCount; ++t) tabRects_[t] = t < static_cast<int>(rects.size()) ? rects[static_cast<size_t>(t)] : FRect{};
    const LevelFilter& f = filter_[static_cast<int>(tab_)];
    std::string q = f.title;
    if (!f.creator.empty()) q += (q.empty() ? "" : "  ") + std::string("by ") + f.creator;
    if (compact_) {
        const FRect b = barRects_[kBarSearch];
        const bool h = popup_ == Popup::None && b.contains(hoverX_, hoverY_);
        kit::iconButton(r, anim::id("lv.search"), b, Icon::Search, {h, pressDown_ && pressBar_ == kBarSearch && h, false, false}, !q.empty());
    } else {
        kit::searchField(r, anim::id("lv.search"), searchR_, q, pixel_ ? "Search" : "Search stage", false,
                         popup_ == Popup::None && searchR_.contains(hoverX_, hoverY_));
    }
    {
        const FRect b = barRects_[kBarFilter];
        const bool active = !f.style.empty() || !f.group.empty() || !f.theme.empty() || !f.themeType.empty();
        const bool h = popup_ == Popup::None && b.contains(hoverX_, hoverY_);
        kit::iconButton(r, anim::id("lv.filter"), b, Icon::Gear, {h, pressDown_ && pressBar_ == kBarFilter && h, false, false}, active);
        if (active) kit::dot(r, b.r() - 1, b.y + 1, 2);
    }
    static const char* const kBarNames[kBarCount] = {"Back to Title", "Pick random stage", "Reset search options",
                                                     "Configure stage filters", "Search stage", "Level codes and files", "Server",
                                                     kReadyLabel};
    const int tipItems[2] = {kBarFilter, kBarSearch};  // the shared Back says what it is
    for (int it : tipItems) {
        if (it == kBarSearch && !compact_) continue;
        const bool show = popup_ == Popup::None && ((zone_ == Zone::Bar && barFocus_ == it) || barRects_[it].contains(hoverX_, hoverY_));
        kit::tooltip(r, anim::id("lv.tip", static_cast<uint32_t>(it) + 1), barRects_[it], kBarNames[it], false, show);
    }
}

void LevelsHub::drawFooter(SDL_Renderer* r) {
    const kit::Look& L = kit::look();
    kit::fill(r, footerR_, kit::withAlpha(L.panel, 0.95f));
    kit::fill(r, {0, footerR_.y, canvasW_, 0.4f}, L.border);
    const bool neo = tab_ == Tab::Online && onNeoarc();
    const char* const kLabels[4] = {"Surprise me", neo ? "My levels" : tab_ == Tab::Mine ? "Import" : "Codes", tab_ == Tab::Online ? "Reload" : "Reset", ""};  // Online: Reload (was F5 only)
    static const int kItems[4] = {kBarRandom, kBarShare, kBarReset, kBarSource};
    const Icon kIcons[4] = {Icon::Egg, neo ? Icon::Search : tab_ == Tab::Mine ? Icon::Import : Icon::Mail, Icon::Reset, Icon::Cloud};
    const char* const kBarNames[kBarCount] = {"Back to Title", "Pick random stage", "Reset search options",
                                              "Configure stage filters", "Search stage",
                                              neo ? "Find my levels (by your profile name)" : "Level codes and files",
                                              "Server: Revival levels.  Discord server: neoarc's Mario Multiverse community levels",
                                              kReadyLabel};
    for (int k = 0; k < 4; ++k) {
        const FRect b = barRects_[kItems[k]];
        if (b.w <= 0) continue;
        const bool h = popup_ == Popup::None && b.contains(hoverX_, hoverY_);
        const bool pr = pressDown_ && pressBar_ == kItems[k] && h;
        if (kItems[k] == kBarSource) {  // the two-part switch: the active source is the primary (filled) half
            const float split = compact_ ? b.w / 2 : kit::textW(kSourceLabels[0], kBody, kit::Weight::Bold) + 12;
            segSplit_ = split;
            const FRect a{b.x, b.y, split - 1, b.h}, d{b.x + split + 1, b.y, b.w - split - 1, b.h};
            for (int seg = 0; seg < 2; ++seg) {
                const FRect sr = seg ? d : a;
                const bool sh = popup_ == Popup::None && sr.contains(hoverX_, hoverY_);
                const uint32_t id = anim::id("lv.src", static_cast<uint32_t>(seg) + 1);
                if (compact_) kit::iconButton(r, id, sr, seg ? Icon::Friends : Icon::Cloud, {sh, pr && sh, false, false}, onNeoarc() == (seg == 1));
                else kit::button(r, id, sr, kSourceLabels[seg], onNeoarc() == (seg == 1), {sh, pr && sh, false, false}, Icon::None, kBody);
            }
            const bool show = popup_ == Popup::None && ((zone_ == Zone::Bar && barFocus_ == kBarSource) || h);
            kit::tooltip(r, anim::id("lv.tipf", 4), b, kBarNames[kBarSource], true, show);
            continue;
        }
        if (compact_) kit::iconButton(r, anim::id("lv.foot", static_cast<uint32_t>(k) + 1), b, kIcons[k], {h, pr, false, false});
        else kit::button(r, anim::id("lv.foot", static_cast<uint32_t>(k) + 1), b, kLabels[k], false, {h, pr, false, false}, kIcons[k], kBody);
        const bool show = popup_ == Popup::None && ((zone_ == Zone::Bar && barFocus_ == kItems[k]) || (h && compact_));
        kit::tooltip(r, anim::id("lv.tipf", static_cast<uint32_t>(k) + 1), b, kBarNames[kItems[k]], true, show);
    }
    float left = safe_.l + (pixel_ ? 6.0f : 10.0f);
    float leftBtn = barRects_[kBarSource].w > 0 ? std::min(barRects_[kBarSource].x, barRects_[kBarRandom].x) : barRects_[kBarRandom].x;
    if (const FRect b = barRects_[kBarReady]; b.w > 0) {  // "Only show ready levels": label + on/off switch
        leftBtn = std::min(leftBtn, b.x);
        const bool h = popup_ == Popup::None && b.contains(hoverX_, hoverY_);
        const bool pr = pressDown_ && pressBar_ == kBarReady && h;
        const uint32_t id = anim::id("lv.foot", 9);
        if (compact_) kit::iconButton(r, id, b, onlyReady_ ? Icon::Check : Icon::List, {h, pr, false, false}, onlyReady_);
        else {
            kit::button(r, id, b, "", false, {h, pr, false, false}, Icon::None, kBody);  // the pill (hover / press look)
            kit::textMid(r, kReadyLabel, b.x + 6, b.y, b.h, kBody, L.text, kit::Align::Left, kit::Weight::Bold);
            kit::toggle(r, anim::id("lv.foot", 10), b.r() - 6 - kit::kSwitchW, b.cy() - kit::kSwitchH / 2, onlyReady_);
        }
        {  // the shortcut (V on a keyboard, R3 / the right stick click on a pad), as a badge only
            const std::string key = PadPrompts::active ? std::string(padButtonLabel(PadButton::RightStick, PadPrompts::style)) : std::string("V");
            const float kw = std::max(6.0f, kit::textW(key, 11.0f / 3, kit::Weight::Heavy) + 3.0f);
            const FRect kb{b.r() - kw + 1.5f, b.y - 2.5f, kw, 5.5f};
            kit::badge(r, kb, key, kit::withAlpha(L.panelAlt, 0.95f), L.textSoft);
        }
        const bool show = popup_ == Popup::None && ((zone_ == Zone::Bar && barFocus_ == kBarReady) || h);
        kit::tooltip(r, anim::id("lv.tipf", 9), b,
                     onlyReady_ ? "On: only Approved levels in the online lists"
                                : "Off: every level, each marked (Looks right / Differs from 2.1 / Not checked yet)",
                     true, show);
    }
#if MVR_LAN
    barRects_[kBarLan] = {};
    if (tab_ == Tab::Online) {
        const FRect ref = barRects_[kBarRandom];
        const float avail = leftBtn - left - 4;
        const bool small = avail < 60;
        const FRect b{left, ref.y, small ? ref.h : 58.0f, ref.h};
        barRects_[kBarLan] = b;
        const bool hover = popup_ == Popup::None && b.contains(hoverX_, hoverY_);
        const bool focus = zone_ == Zone::Bar && barFocus_ == kBarLan;
        kit::button(r, anim::id("lv.lan"), b, small ? "" : "LAN games", true,
                    {hover || focus, pressDown_ && pressBar_ == kBarLan, false, false}, Icon::Friends, kBody);
        kit::tooltip(r, anim::id("lv.lan.tip"), b, "LAN games (F9)", true, hover || focus);
        left += b.w + 4;
    }
#endif
    const float maxW = leftBtn - 6 - left;
    const int shown = static_cast<int>(shown_.size()), at = indexOfRow(focus_);
    // "12 / 384" only on a stage row (not on "New level" or an empty list: was "- / 0"; pad-parity-2).
    std::string pos;
    if (at >= 0 && shown > 0) {
        pos = std::to_string(at + 1) + " / " + std::to_string(shown);
        if (shown != static_cast<int>(totalCount())) pos += " of " + std::to_string(totalCount());
        const int per = std::max(1, visRows_ * cols_);  // grid: cards, not lines
        if (shown > per) pos += "   Page " + std::to_string(at / per + 1) + " of " + std::to_string((shown + per - 1) / per);
    }
    if (tab_ == Tab::Online) pos += onNeoarc() ? "  Discord server" : listRemote() ? "  Online" : "  Local test list";
    const float fcy = footerR_.y + (footerR_.h - safe_.b) / 2;
    const float lh = pixel_ ? 9.0f : 9.5f;
    if (maxW > 40) {
        kit::textMid(r, kit::fit((pos.empty() ? std::string() : pos + "   ") + summary(), kSmall, maxW, kit::Weight::Bold), left, fcy - lh, lh, kSmall, L.textSoft, kit::Align::Left, kit::Weight::Bold);
        std::string hint = PadPrompts::active  // device-aware glyphs (pad parity 3/6)
                               ? Prompt::label(Prompt::Confirm) + " open   " + Prompt::label(Prompt::Alt) + " search   " + Prompt::label(Prompt::Alt2) +
                                     " filter   " + (tab_ == Tab::Online ? std::string(padButtonLabel(PadButton::Back, PadPrompts::style)) + " reload   " : std::string()) +
                                     Prompt::tabs() + " tabs   " + Prompt::label(Prompt::Back) + " back"
                               : std::string("Enter open   / search   F3 filter   Q/E tabs   Esc back");
        if (tab_ == Tab::Online && !PadPrompts::active) hint = "Enter open   / search   F3 filter   F5 reload   Q/E tabs";
        if (!compact_) kit::textMid(r, kit::fit(hint, 3.8f, maxW, kit::Weight::Bold), left, fcy, lh, 3.8f, L.textDim, kit::Align::Left, kit::Weight::Bold);
    }
}

void LevelsHub::draw(SDL_Renderer* r, const UiSkin& skin) {
    if (thumbs_) thumbs_->beginFrame();
    if (neoThumbs_) neoThumbs_->beginFrame();
    kit::loadFonts(r);
    kit::setPixelFont(&skin);
    const kit::Canvas cv = kit::begin(r);
    const kit::Look& L = kit::look();
    kitPerUi_ = static_cast<float>(screenLayout().uiScale) / cv.scale;
    layout(cv.w, cv.h, cv.pixel);
    clampView();
    const float dt = anim::lastDt();
    if (!dragging_) {
        if (anim::reduceMotion()) scroll_ = static_cast<float>(first_);
        else scroll_ += (static_cast<float>(first_) - scroll_) * (1.0f - std::exp(-dt * 16.0f));
        if (std::fabs(static_cast<float>(first_) - scroll_) < 0.003f) scroll_ = static_cast<float>(first_);
    }
    const int popNow = popup_ == Popup::None ? 0 : static_cast<int>(popup_) + 1;
    if (popNow != 0 && popupWas_ == 0) anim::snapId(anim::id("lv.pop"), 0);
    popupWas_ = popNow;
    hoverTab_ = -1;
    if (popup_ == Popup::None && hoverX_ >= 0)
        for (int t = 0; t < kTabCount; ++t)
            if (tabRects_[t].w > 0 && tabRects_[t].contains(hoverX_, hoverY_)) hoverTab_ = t;
    hoverRow_ = -1;
    if (popup_ == Popup::None && hoverX_ >= 0 && !dragging_)
        for (const auto& hr : hitRows_)
            if (listR_.contains(hoverX_, hoverY_) && hr.second.contains(hoverX_, hoverY_)) hoverRow_ = hr.first;
    hitRows_.clear();
    rimTarget_ = {};

    kit::fill(r, {0, 0, cv.w, cv.h}, L.bg);
    kit::roundGradient(r, {0, 0, cv.w, cv.h * 0.7f}, 0, kit::withAlpha(L.accent, 0.09f), kit::withAlpha(L.accent, 0.0f));
    drawList(r);
    if (wide_) drawDetailPanel(r);
    drawHeader(r);
    drawFooter(r);

    // The one focus rim: glides between rows and buttons.
    FRect target{};
    float rad = kit::rCard;
    if (popup_ == Popup::None) {
        if (zone_ == Zone::List && rimTarget_.w > 0) target = rimTarget_;
        else if (zone_ == Zone::Bar) {
            target = barRects_[barFocus_];
            rad = barFocus_ == kBarSearch && !compact_ ? target.h / 2 : kit::pressR(target);  // pills / circles (design pass)
        }
    }
    if (popup_ != Popup::None) {
        drawPopup(r);
    } else if (target.w > 0) {
        rim_.to(target.inset(-0.5f), !rim_.shown());
        if (zone_ == Zone::List) {
            const SDL_Rect clip{static_cast<int>(std::floor(listR_.x - 5)), static_cast<int>(std::floor(listR_.y - 4)),
                                static_cast<int>(std::ceil(listR_.w + 10)), static_cast<int>(std::ceil(listR_.h + 8))};
            SDL_RenderSetClipRect(r, &clip);
            rim_.draw(r, rad + 1, cv.pixel);
            SDL_RenderSetClipRect(r, nullptr);
        } else {
            rim_.draw(r, rad, cv.pixel);
        }
    } else {
        rim_.hide();
    }
    toasts_.update(dt);
    toasts_.draw(r, cv.w - 8, footerR_.y - 4);
    kit::end(r);
}

int LevelsHub::popHit(float x, float y) const {
    for (size_t i = 0; i < popRects_.size() && i < popMenu_.items.size(); ++i)
        if (popMenu_.items[i].enabled && popRects_[i].contains(x, y)) return static_cast<int>(i);
    return -1;
}

// The pop-up's buttons in a grid (1 or 2 columns, UiMenu's order) inside `area`; fills popRects_.
void LevelsHub::drawButtonList(SDL_Renderer* r, FRect area, float btnH) {
    const kit::Look& L = kit::look();
    const int n = static_cast<int>(popMenu_.items.size());
    const int cols = std::max(1, popMenu_.columns);
    const float gap = 3;
    const float w = (area.w - static_cast<float>(cols - 1) * gap) / static_cast<float>(cols);
    popRects_.assign(static_cast<size_t>(n), FRect{});
    for (int i = 0; i < n; ++i) {
        const FRect rc{area.x + static_cast<float>(i % cols) * (w + gap), area.y + static_cast<float>(i / cols) * (btnH + gap), w, btnH};
        popRects_[static_cast<size_t>(i)] = rc;
        const std::string& label = popMenu_.items[static_cast<size_t>(i)].label;
        const bool h = hoverX_ >= 0 && rc.contains(hoverX_, hoverY_);
        const bool pr = pressDown_ && pressPop_ == i && h;
        const bool danger = label == "Delete" || label == "Yes, delete it";
        const bool primary = (label.find("Play") != std::string::npos || label == "Start") && popup_ != Popup::Confirm;
        const Icon ic = iconForAction(label);
        const std::string shown = kit::fit(label, kSmall + 0.3f, w - 22, kit::Weight::Bold);
        if (danger) {
            const float hv = anim::fade(anim::id("lv.pb", static_cast<uint32_t>(i) + 100), h ? 1.0f : 0.0f, anim::tHover);
            const FRect b = rc.scaled(pr ? 0.96f : 1.0f);
            // The skin's button shape (pill), as every kit::button beside it and the focus ring (Anthony, ship 67: "why is the
            // delete a square button?" - it was the small card radius).
            kit::roundFill(r, b, kit::pressR(b), kit::mix(kit::withAlpha(L.danger, 0.8f), L.danger, hv));
            const float tw = kit::textW(shown, kSmall + 0.3f, kit::Weight::Bold) + (ic != Icon::None ? 9.0f : 0.0f);
            float x = b.cx() - tw / 2;
            if (ic != Icon::None) { kit::icon(r, ic, x + 3.5f, b.cy(), 6.5f, kit::argb(0xFFFFFF)); x += 9; }
            kit::textMid(r, shown, x, b.y, b.h, kSmall + 0.3f, kit::argb(0xFFFFFF), kit::Align::Left, kit::Weight::Bold);
        } else {
            kit::button(r, anim::id("lv.pb", static_cast<uint32_t>(i) + 1), rc, shown, primary, {h, pr, false, false}, ic, kSmall + 0.3f);
        }
    }
}

void LevelsHub::drawKeyboard(SDL_Renderer* r, FRect area) {
    const kit::Look& L = kit::look();
    keyRects_.assign(kKeyTotal, FRect{});
    for (int k = 0; k < kKeyTotal; ++k) {
        const FRect rc = keyRect(k, area);
        keyRects_[static_cast<size_t>(k)] = rc;
        const bool on = k == key_;
        const bool h = hoverX_ >= 0 && rc.contains(hoverX_, hoverY_);
        const bool pr = pressDown_ && pressPop_ == k && h;
        const bool ok = k == kKeyOk;
        const float hv = anim::fade(anim::id("lv.key", static_cast<uint32_t>(k) + 1), on || h ? 1.0f : 0.0f, anim::tFast);
        const FRect b = rc.scaled(pr ? 0.92f : 1.0f);
        kit::roundFill(r, b, kit::rSmall, ok ? kit::mix(kit::withAlpha(L.accent, 0.85f), L.accent, hv) : on ? L.accent : kit::mix(L.button, L.hover, hv));
        if (!ok && !on) kit::roundFrame(r, b, kit::rSmall, 0.4f, L.rim);
        kit::textMid(r, keyLabel(k), b.cx(), b.y, b.h, kSmall, ok || on ? L.accentText : L.text, kit::Align::Center, kit::Weight::Bold);
    }
}

// Pop-ups: kit windows on a scrim (docs 21 "Modal / Confirm / Form modal").
void LevelsHub::drawPopup(SDL_Renderer* r) {
    const kit::Look& L = kit::look();
    const float W = canvasW_, H = canvasH_;
    const float open = std::clamp(anim::ease(anim::id("lv.pop"), 1.0f, anim::kGentle), 0.0f, 1.0f);
    kit::scrim(r, 0.55f * open);
    const float topH = pixel_ ? 16.0f : 18.0f, pad = 8, btnH = pixel_ ? 14.0f : 15.0f;
    const float margin = pixel_ ? 6.0f : 10.0f;
    popRects_.clear();
    keyRects_.clear();
    fieldRects_.clear();
    starRects_.clear();
    FRect rimR{};
    float rimRad = kit::rSmall;
    // Window frame: a title strip with an icon, then the body.
    auto frame = [&](FRect win, const std::string& title, Icon ic) {
        popWin_ = win;
        kit::window(r, win, open);
        kit::Opacity op(open);
        kit::roundFill(r, {win.x, win.y, win.w, topH + kit::windowR()}, kit::windowR(), L.panelAlt);
        kit::fill(r, {win.x, win.y + topH, win.w, win.h - topH - kit::windowR()}, L.window);
        kit::roundFill(r, {win.x, win.b() - kit::windowR() * 2, win.w, kit::windowR() * 2}, kit::windowR(), L.window);
        kit::fill(r, {win.x, win.y + topH - 0.4f, win.w, 0.4f}, L.border);
        float x = win.x + 8;
        if (ic != Icon::None) { kit::icon(r, ic, x + 3.5f, win.y + topH / 2, 7.5f, L.accent, true); x += 11; }
        kit::textMid(r, kit::fit(title, 6.2f, win.r() - x - 8, kit::Weight::Heavy), x, win.y, topH, 6.2f, L.text, kit::Align::Left, kit::Weight::Heavy);
        kit::roundFrame(r, win, kit::windowR(), 0.4f, L.rim);
    };
    auto center = [&](float w, float h) {
        h = std::min(h, H - 2 * margin);
        return FRect{std::round((W - w) / 2), std::round((H - h) / 2), w, h};
    };
    switch (popup_) {
        case Popup::Actions: case Popup::Confirm: {
            const int n = static_cast<int>(popMenu_.items.size());
            const int cols = std::max(1, popMenu_.columns);
            const int rows = (n + cols - 1) / cols;
            const float w = std::min(W - 2 * margin, popup_ == Popup::Confirm ? 190.0f : cols == 2 ? 224.0f : 150.0f);
            const float msgH = popup_ != Popup::Confirm ? 0.0f : uploadMsg_.empty() ? 26.0f : 36.0f;
            const float bh = std::clamp((H - 2 * margin - topH - 2 * pad - msgH) / static_cast<float>(rows) - 3, 11.0f, btnH);
            const float bodyH = static_cast<float>(rows) * (bh + 3) - 3;
            const FRect win = center(w, topH + pad * 2 + bodyH + msgH);
            frame(win, popTitle_, popup_ != Popup::Confirm ? Icon::Gallery
                                  : popTitle_ == "Upload failed" || popTitle_ == kBrokenTitle ? Icon::Warning
                                  : uploadMsg_.empty()             ? Icon::Trash
                                                                   : Icon::Cloud);
            kit::Opacity op(open);
            float y = win.y + topH + pad;
            if (popup_ == Popup::Confirm) {
                std::string line = uploadMsg_.empty() ? "The file moves to MyLevels/.trash, so it can still be got back." : uploadMsg_;
                if (job_ && jobKind_ == JobKind::Upload) line += std::string(static_cast<size_t>(frame_ / 20 % 4), '.');  // still sending
                for (const std::string& ln : wrapText(line, kBody, win.w - 2 * pad, 3)) {
                    kit::text(r, ln, win.x + pad, y, kBody, L.textSoft);
                    y += kit::lineH(kBody) + 0.5f;
                }
                y = win.y + topH + pad + msgH;
            }
            drawButtonList(r, {win.x + pad, y, win.w - 2 * pad, bodyH}, bh);
            if (const int f = popMenu_.focus(); f >= 0 && f < static_cast<int>(popRects_.size())) rimR = popRects_[static_cast<size_t>(f)];
            break;
        }
        case Popup::Filter: {
            const int n = static_cast<int>(popMenu_.items.size());
            const int values = n - 2;
            // Rows shrink to fit a short screen (Beta 6 #28 added Theme / Theme type: ONLINE has up to 10 value rows). When even
            // 11 u rows do not fit (a big UI size on a 240-line screen), the value rows go into two columns in a wider window.
            const float fixedH = topH + 2 * pad + 2 + 2 * (btnH + 3) - 3;
            const float room = H - 2 * margin - fixedH;
            const int cols = static_cast<float>(values) * (11.0f + 2) <= room || W - 2 * margin < 300.0f ? 1 : 2;
            const int perCol = (values + cols - 1) / cols;
            const float rowH = std::clamp(room / static_cast<float>(std::max(1, perCol)) - 2, 11.0f, pixel_ ? 15.0f : 17.0f);
            const float w = std::min(W - 2 * margin, cols == 2 ? 2 * 230.0f : 230.0f);
            const float bodyH = static_cast<float>(perCol) * (rowH + 2) + 2 + 2 * (btnH + 3) - 3;
            const FRect win = center(w, topH + 2 * pad + bodyH);
            frame(win, popTitle_, Icon::Gear);
            kit::Opacity op(open);
            popRects_.assign(static_cast<size_t>(n), FRect{});
            const float colW = (win.w - 2 * pad - (cols - 1) * 4.0f) / static_cast<float>(cols);
            const float top = win.y + topH + pad;
            float y = top;
            for (int i = 0; i < values; ++i) {
                const int col = i / perCol;
                const FRect rc{win.x + pad + static_cast<float>(col) * (colW + 4.0f), top + static_cast<float>(i % perCol) * (rowH + 2), colW, rowH};
                popRects_[static_cast<size_t>(i)] = rc;
                const std::string& lab = popMenu_.items[static_cast<size_t>(i)].label;
                std::string name = lab, val;
                if (const size_t c = lab.find(": "); c != std::string::npos) { name = lab.substr(0, c); val = lab.substr(c + 2); }
                else if (lab.rfind("Sort by ", 0) == 0) { name = "Sort by"; val = lab.substr(8); }
                const bool h = hoverX_ >= 0 && rc.contains(hoverX_, hoverY_);
                kit::propRow(r, anim::id("lv.fr", static_cast<uint32_t>(i) + 1), rc, {h, false, false, false});
                kit::textMid(r, name, rc.x + 6, rc.y, rc.h, kBody, L.textSoft);
                const FRect st{rc.r() - rc.w * 0.5f - 2, rc.y + 1.5f, rc.w * 0.5f, rc.h - 3};
                kit::stepper(r, anim::id("lv.fs", static_cast<uint32_t>(i) + 1), st, kit::fit(val, kSmall, st.w - 18, kit::Weight::Bold), i == popMenu_.focus());
            }
            y = top + static_cast<float>(perCol) * (rowH + 2) + 2;
            for (int k = 0; k < 2; ++k) {
                const int i = values + k;
                const FRect rc{win.x + pad, y, win.w - 2 * pad, btnH};
                popRects_[static_cast<size_t>(i)] = rc;
                const std::string& lab = popMenu_.items[static_cast<size_t>(i)].label;
                const bool h = hoverX_ >= 0 && rc.contains(hoverX_, hoverY_);
                kit::button(r, anim::id("lv.fb", static_cast<uint32_t>(k) + 1), rc, lab, false, {h, pressDown_ && pressPop_ == i && h, false, false},
                            k == 0 ? Icon::Reset : Icon::Left, kSmall + 0.3f);
                y += btnH + 3;
            }
            if (const int f = popMenu_.focus(); f >= 0 && f < n) { rimR = popRects_[static_cast<size_t>(f)]; rimRad = f < values ? kit::rCard : kit::rSmall; }
            break;
        }
        case Popup::Text: {
            const int nf = static_cast<int>(fields_.size());
            const float usable = std::min(W - 2 * margin - 2 * pad, 13 * 19.0f);
            keyCols_ = usable >= 13 * 15.0f ? 13 : usable >= 8 * 15.0f ? 8 : 6;
            const int charRows = (kCharKeys + keyCols_ - 1) / keyCols_;
            const float kh = pixel_ ? 12.0f : 13.0f;
            const float kbH = static_cast<float>(charRows + 1) * (kh + 2) - 2;
            const float fh = pixel_ ? 13.0f : 15.0f;
            const float w = std::min(W - 2 * margin, 13 * 19.0f + 2 * pad);
            const float hintH = 10;
            const FRect win = center(w, topH + pad + static_cast<float>(nf) * (fh + 3) + 1 + kbH + 4 + hintH + pad);
            frame(win, popTitle_, textPurpose_ == TextPurpose::Rename ? Icon::Comment : Icon::Search);
            kit::Opacity op(open);
            float y = win.y + topH + pad;
            fieldRects_.assign(static_cast<size_t>(nf), FRect{});
            for (int i = 0; i < nf; ++i) {
                const FRect rc{win.x + pad, y, win.w - 2 * pad, fh};
                fieldRects_[static_cast<size_t>(i)] = rc;
                const bool act = i == field_;
                kit::roundFill(r, rc, rc.h / 2, L.bg);
                kit::roundFrame(r, rc, rc.h / 2, act ? 0.8f : 0.4f, act ? L.accent : L.border);
                const float lw = kit::textW(fields_[static_cast<size_t>(i)].first, kBody) + 2;
                kit::textMid(r, fields_[static_cast<size_t>(i)].first, rc.x + 7, rc.y, rc.h, kBody, L.textDim);
                std::string v = fields_[static_cast<size_t>(i)].second;
                const float maxW = rc.w - lw - 18;
                while (!v.empty() && kit::textW(v, kBody) > maxW) v.erase(v.begin());  // long text shows its end
                kit::textMid(r, v, rc.x + 7 + lw, rc.y, rc.h, kBody, L.text);
                if (act && std::fmod(anim::now(), 1.0f) < 0.6f)
                    kit::fill(r, {rc.x + 7 + lw + kit::textW(v, kBody) + 0.5f, rc.cy() - 3.2f, 0.9f, 6.4f}, L.accent);
                y += fh + 3;
            }
            y += 1;
            drawKeyboard(r, {win.x + pad, y, win.w - 2 * pad, kbH});
            kit::textMid(r, PadPrompts::active ? Prompt::label(Prompt::Confirm) + " key   " + Prompt::label(Prompt::Alt) + " del   " + Prompt::label(Prompt::Alt2) + " space   " + Prompt::label(Prompt::Menu) + " done   " + Prompt::label(Prompt::Back) + " cancel" : std::string("Type, Enter = done, Esc = cancel"),
                         win.cx(), win.b() - pad - hintH + 2, hintH, 3.8f, L.textDim, kit::Align::Center, kit::Weight::Bold);
            break;
        }
        case Popup::Code: {
            const float w = std::min(W - 2 * margin, 250.0f);
            const int n = static_cast<int>(popMenu_.items.size());
            const int cols = std::max(1, popMenu_.columns);
            const int rows = (n + cols - 1) / cols;
            const float bodyTop = 44;
            const float bh = std::clamp((H - 2 * margin - topH - 2 * pad - bodyTop - pad) / static_cast<float>(rows) - 3, 11.0f, btnH);
            const float listH = static_cast<float>(rows) * (bh + 3) - 3;
            const FRect win = center(w, topH + pad + bodyTop + listH + pad);
            frame(win, popTitle_, Icon::Mail);
            kit::Opacity op(open);
            float y = win.y + topH + pad;
            const float tw = win.w - 2 * pad;
            if (shared_.ok) {
                const LevelCodeInfo& in = shared_.info;
                kit::textMid(r, kit::fit(in.title.empty() ? "(no name)" : in.title, 7.0f, tw, kit::Weight::Heavy), win.x + pad, y, 11, 7.0f, L.text, kit::Align::Left, kit::Weight::Heavy);
                y += 12;
                if (!in.creator.empty()) {
                    kit::textMid(r, kit::fit("by " + in.creator, kBody, tw), win.x + pad, y, 9, kBody, L.textSoft);
                    y += 10;
                }
                const std::string sl = styleLabel(in.style, in.theme);
                const float cw = kit::chip(r, win.x + pad, y, sl, styleDot(in.style));
                kit::chip(r, win.x + pad + cw + 3, y,
                          std::to_string(in.pagesW) + " x " + std::to_string(in.pagesH) + " pages" +
                              (in.subStages > 0 ? ", " + std::to_string(in.subStages) + " sub-stage(s)" : std::string()),
                          0);
            } else if (!shared_.error.empty()) {
                kit::icon(r, Icon::Warning, win.x + pad + 4, y + 4, 8, L.danger, true);
                for (const std::string& ln : wrapText(shared_.error, kBody, tw - 14, 2)) {
                    kit::text(r, ln, win.x + pad + 13, y, kBody, L.danger);
                    y += kit::lineH(kBody) + 0.5f;
                }
                y += 2;
                kit::text(r, kit::fit("Copy the code again, then choose Paste code.", kSmall, tw), win.x + pad, y, kSmall, L.textDim);
            } else {
                for (const std::string& ln : wrapText(PadPrompts::active ? "Choose Type code to enter a level code (MVR2-...), or Paste code." : "Copy a level code (MVR2-...) from a chat, then choose Paste code or press Ctrl+V.", kBody, tw, 3)) {
                    kit::text(r, ln, win.x + pad, y, kBody, L.textSoft);
                    y += kit::lineH(kBody) + 0.5f;
                }
            }
            drawButtonList(r, {win.x + pad, win.y + topH + pad + bodyTop, win.w - 2 * pad, listH}, bh);
            if (const int f = popMenu_.focus(); f >= 0 && f < static_cast<int>(popRects_.size())) rimR = popRects_[static_cast<size_t>(f)];
            break;
        }
        case Popup::Detail: case Popup::Rate: {
            const StageMeta* s = focusedStage();
            if (!s) break;
            const int n = static_cast<int>(popMenu_.items.size());
            const int cols = std::max(1, popMenu_.columns);
            const int rows = (n + cols - 1) / cols;
            const float w = std::min(W - 2 * margin, 270.0f);
            const bool side = w >= 200;
            const float inW = w - 2 * pad;
            const float tw = side ? std::min(104.0f, inW * 0.42f) : inW, th = tw / kThumbAspect;
            const float headH = side ? th : th + 40;
            const float bodyH = headH + 6 + 25 + (s->comment.empty() ? 0.0f : 12.0f) + (s->tags.empty() ? 0.0f : 13.0f);
            const float bh = std::clamp((H - 2 * margin - topH - 3 * pad - bodyH) / static_cast<float>(rows) - 3, 11.0f, btnH);
            const float listH = static_cast<float>(rows) * (bh + 3) - 3;
            const FRect win = center(w, topH + pad + bodyH + 6 + listH + pad);
            frame(win, "Stage World", Icon::Cloud);
            kit::Opacity op(open);
            const size_t si = shown_[static_cast<size_t>(indexOfRow(focus_))];
            float y = win.y + topH + pad;
            const FRect pic{win.x + pad, y, tw, th};
            drawThumb(r, si < onlinePreview_.size() ? &onlinePreview_[si] : nullptr, pic, 3.0f, s->style);
            const float tx = side ? pic.r() + 8 : win.x + pad;
            float ty = side ? y : pic.b() + 5;
            const float rw = win.r() - pad - tx;
            kit::textMid(r, kit::fit(s->title, 7.2f, rw, kit::Weight::Heavy), tx, ty, 11, 7.2f, L.text, kit::Align::Left, kit::Weight::Heavy);
            ty += 12;
            float cx = tx;
            if (!s->creatorIcon.empty()) {
                drawAvatar(r, s->id, s->creatorIcon, s->creatorBg, tx + 4, ty + 4.5f, 4);
                cx += 11;
            }
            kit::textMid(r, kit::fit("by " + s->creator, kBody, win.r() - pad - cx), cx, ty, 9, kBody, L.textSoft);
            ty += 11;
            kit::chip(r, tx, ty, kit::fit(styleLabel(s->style, s->theme), kSmall, rw - 12, kit::Weight::Bold), styleDot(s->style));
            ty += 12;
            if (side) {
                kit::textMid(r, "Version " + std::to_string(s->revision) + "   Uploaded " + formatDate(s->uploaded), tx, ty, 8, kSmall, L.textDim);
                ty += 9;
                if (!s->shareCode.empty()) kit::textMid(r, "Code " + s->shareCode, tx, ty, 8, kSmall, L.accent, kit::Align::Left, kit::Weight::Bold);
            }
            y = std::max(pic.b(), ty) + 6;
            const double cr = clearRate(*s);
            const std::string clr = (cr < 0 ? std::string("-") : std::to_string(static_cast<int>(cr * 100 + 0.5)) + "%") +
                                    " (W" + std::to_string(s->cleared) + "/L" + std::to_string(s->failed) + ")";
            struct Stat { Icon ic; std::string v, name; };
            const Stat stats[4] = {{Icon::Heart, std::to_string(s->likes), "likes"}, {Icon::Cloud, std::to_string(s->downloads), "downloads"},
                                   {Icon::Flag, clr, "clear rate"}, {Icon::Star, ratingText(s->rating) + " (" + std::to_string(s->ratingCount) + ")", "rating"}};
            const float cw = inW / 4;
            for (int k = 0; k < 4; ++k) {
                const float x = win.x + pad + cw * (static_cast<float>(k) + 0.5f);
                const std::string v = kit::fit(stats[k].v, kBody - 0.4f, cw - 8, kit::Weight::Bold);
                const float vw = kit::textW(v, kBody - 0.4f, kit::Weight::Bold);
                kit::icon(r, stats[k].ic, x - vw / 2 - 3, y + 4.3f, 5.5f, stats[k].ic == Icon::Heart ? L.danger : L.textDim, stats[k].ic == Icon::Heart);
                kit::textMid(r, v, x + 3 - vw / 2, y, 9, kBody - 0.4f, L.text, kit::Align::Left, kit::Weight::Bold);
                kit::textMid(r, stats[k].name, x, y + 10, 7, 3.4f, L.textDim, kit::Align::Center);
            }
            y += 25;
            if (!s->comment.empty()) {
                kit::fill(r, {win.x + pad, y + 1, 1.5f, 9}, L.accent);
                kit::textMid(r, kit::fit(s->comment, kSmall, inW - 6), win.x + pad + 4, y, 11, kSmall, L.textSoft);
                y += 12;
            }
            if (!s->tags.empty()) {
                float x = win.x + pad;
                for (const std::string& t : s->tags) {
                    const float cwid = chipW(t, false);
                    if (x + cwid > win.r() - pad) break;
                    kit::chip(r, x, y, t, 0);
                    x += cwid + 3;
                }
            }
            drawButtonList(r, {win.x + pad, win.b() - pad - listH, win.w - 2 * pad, listH}, bh);
            if (const int f = popMenu_.focus(); f >= 0 && f < static_cast<int>(popRects_.size()) && popup_ == Popup::Detail) rimR = popRects_[static_cast<size_t>(f)];
            if (popup_ == Popup::Rate) {
                kit::scrim(r, 0.5f);
                const FRect rw2 = center(std::min(W - 2 * margin, 170.0f), topH + 2 * pad + 30);
                frame(rw2, "Rate this stage", Icon::Star);
                starRects_.assign(5, FRect{});
                const float sx = rw2.cx() - 2.5f * 20;
                for (int i = 0; i < 5; ++i) {
                    const FRect sr{sx + static_cast<float>(i) * 20, rw2.y + topH + pad, 20, 16};
                    starRects_[static_cast<size_t>(i)] = sr;
                    const bool on = i < rateStars_;
                    kit::icon(r, Icon::Star, sr.cx(), sr.cy(), 13, on ? kit::argb(0xF0B232) : L.iconOff, on);
                }
                kit::textMid(r, std::to_string(rateStars_) + " / 5", rw2.cx(), rw2.y + topH + pad + 17, 10, kBody, L.textSoft, kit::Align::Center, kit::Weight::Bold);
            }
            break;
        }
        default: break;
    }
    if (rimR.w > 0) {
        rim_.to(rimR.inset(-0.5f), !rim_.shown());
        rim_.draw(r, rimRad, pixel_);
    } else {
        rim_.hide();
    }
}

}  // namespace mvr
