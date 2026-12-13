#pragma once
#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <set>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#include <nlohmann/json.hpp>
#include "engine/net/Http.h"
#include "game/levels/StageService.h"

namespace mvr {

// neoarc's level server, as Demo 2.1 uses it (docs/neoarc_server.md): one plain GET of <base>/stages.json, a JSON array of
// the level-sharing forum's threads (thread_id, title, author_name, author_id, author_avatar_url, description,
// main_image_url, main_map_file_url, reactions), confirmed from Demo 2.1 (DemoServerRpc::GetDemoStageList 0x00648600,
// DemoStageMetaInfo 0x00438600) and one read-only live check. The level files and pictures are Discord CDN links that expire
// after about a day (confirmed): a failed download fetches the list again once and retries with the fresh link.
//
// Read-only by design (neoarc's OK covers downloading only): no like, rate, report, upload or codes. Gentle on his server:
// the list is refreshed every ten minutes while browsing (manual reload at most once a minute), kept on disk for offline use,
// and pictures load one at a time from Discord's CDN, never from his server. Generic User-Agent, nothing about the player.
//
// Shown text: title and creator name only (through namefilter::looksOffensive); the description and reaction emoji are not
// shown (preset-message rule). Likes = the "jump" reaction count (Anthony / neoarc, 2026-12-01).
class NeoarcStageService : public IStageService {
public:
    using Fetch = std::function<net::HttpResponse(const std::string& url, int timeoutMs)>;
    static constexpr size_t kMaxLevelBytes = 1u << 20;     // ours: a level file is ~8 KB; anything over 1 MB is not one
    static constexpr size_t kMaxPictureBytes = 2u << 20;   // ours
    static constexpr int kMinRefreshSeconds = 60;          // ours: a reload sooner than this reuses the list in memory

    // `baseUrl` e.g. "http://146.56.38.22:20000" (ServerList: servers.json "NeoarcServer"); `cacheDir` keeps stages.json and
    // the pictures (MyLevels/.neoarc). `fetch` defaults to net::httpRequest (tests pass a fake).
    NeoarcStageService(std::string baseUrl, std::string cacheDir, Fetch fetch = {}, int timeoutMs = 20000);
    ~NeoarcStageService() override;

    std::string name() const override { return "Discord server"; }
    bool isRemote() const override { return true; }
    bool readOnly() const override { return true; }
    bool fetchList(std::vector<StageMeta>& out, std::string& error) override;
    bool download(const StageMeta& stage, const std::string& destDir, std::string& outPath, std::string& error) override;
    bool like(const StageMeta&, int&, std::string& error) override;
    bool rate(const StageMeta&, int, double&, std::string& error) override;
    void forgetList() override;
    std::string takeListNotice() override;
    // The level's picture as a local file once it is cached; "" until then (the first call queues it when pictures are on).
    std::string picturePath(const StageMeta& stage) override;
    bool takeListUpdated() override;
    void prefetch(const StageMeta& stage) override;
    // Levels with no (working) picture: the cached level file the hub renders a preview from (see StageService.h). The real
    // picture always wins: nothing is asked while a picture is still expected.
    std::string previewLevelFile(const StageMeta& stage, bool request) override;
    static constexpr size_t kMaxPreviewQueue = 24;  // ours: only the cards looked at last
    static constexpr int kCacheFreshSeconds = 600;  // ours: a saved list younger than this is used without asking the server
    static constexpr int kThumbW = 256, kThumbH = 144;  // ours: pictures are shrunk to this on the worker thread
    void setPicturesEnabled(bool on) { pictures_ = on; }
    bool picturesEnabled() const { return pictures_; }

    // Pure helpers (tests).
    struct Entry {
        StageMeta meta;
        std::string mapUrl, pictureUrl, authorId;
        bool unavailable = false;  // hidden from the hub, still kept for link renewal
    };
    // stages.json -> entries (levels without a map file are dropped). False when the text is not the expected array.
    static bool parseList(const std::string& text, std::vector<Entry>& out);
    // The "jump" count of a reactions value (a JSON object, or a JSON object written as a string). 0 when absent.
    static int jumpCount(const nlohmann::json& reactions);
    // True when the bytes look like a level file (bJson or the 2019 JSON text).
    static bool looksLikeLevel(const std::string& bytes);
    // Where a downloaded level's credit sits: "<level path>.credit.json" ({source, thread_id, title, author_name,
    // author_id, downloaded}). LevelLibrary reads the creator from it when the level has none.
    static std::string creditPath(const std::string& levelPath);

private:
    void checkAvailability(std::vector<Entry>& list) const;  // worker only, before publishing a list
    bool hasLocalCopy(const StageMeta& stage) const;
    void visibleStages(std::vector<StageMeta>& out) const;   // caller holds mu_
    std::string summary() const;                             // caller holds mu_
    bool loadList(std::vector<Entry>& out, std::string& error, bool& fromCache);
    bool entryFor(const std::string& id, Entry& out);
    void pictureWorker();
    void setList(std::vector<Entry> list);           // caller holds mu_
    std::string thumbPath(const std::string& id) const;
    std::string levelCachePath(const std::string& id) const;
public:
    std::string localLevelFile(const StageMeta& stage) const override;
private:
    bool makeThumb(const std::string& bytes, const std::string& thumb);  // decode + shrink + save (worker thread)

    std::string base_, cacheDir_;
    Fetch fetch_;
    int timeoutMs_;
    std::atomic<bool> pictures_{true};
    mutable std::mutex mu_;
    std::vector<Entry> list_;            // the last list (the session's)
    std::map<std::string, size_t> byId_;  // thread_id -> index into list_
    int64_t fetchedAt_ = 0;               // steady seconds of the last network fetch (0 = never)
    int64_t refreshAt_ = 0;               // checked only while the Discord tab is active
    std::string notice_;                  // for the hub's toast once ("Offline: showing the saved list")
    // One worker, one request at a time, in this order: the list refresh, level prefetches, pictures.
    struct PicJob { std::string id, url, big, thumb; };      // url "" = shrink the picture already saved at `big`
    std::deque<PicJob> queue_;
    std::map<std::string, bool> asked_;                      // id -> queued or failed (asked once per session)
    std::set<std::string> ready_;                            // ids whose small picture is on disk (no disk check per frame)
    struct LevelJob { std::string id, url, file; };
    std::deque<LevelJob> levelQueue_;
    std::set<std::string> levelAsked_;
    // Preview level files (lowest priority, after pictures): asked once per session, a failure is remembered (negative cache).
    std::deque<LevelJob> previewQueue_;
    std::set<std::string> previewAsked_, previewReady_, picFailed_;
    bool wantRefresh_ = false, refreshing_ = false;          // a cached list is being refreshed from the server
    bool reload_ = false;                                    // forgetList(): the next fetchList asks the server
    bool savedFresh_ = false;                                // the list came from a saved list younger than kCacheFreshSeconds
    bool listUpdated_ = false;  // protected by mu_
    std::condition_variable cv_;
    bool stop_ = false;
    std::thread worker_;
};

}  // namespace mvr
