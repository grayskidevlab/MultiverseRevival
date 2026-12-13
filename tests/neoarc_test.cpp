// neoarc's server (docs/neoarc_server.md): the stage list parser, once-per-session fetching, the offline cache, the
// expired-link retry, credits, "These are mine" and the LEVELS hub's server switch. No network: a fake fetch answers.
// build/mvr_neoarc_tests
#define SDL_MAIN_HANDLED
#include <SDL.h>
#include <SDL_image.h>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include "engine/assets/Level.h"
#include "engine/assets/LevelWriter.h"
#include "game/levels/LevelLibrary.h"
#include "game/levels/LevelThumbnails.h"
#include "game/levels/LevelThumbnails.h"
#include "game/levels/NeoarcImport.h"
#include "game/levels/NeoarcStageService.h"
#include "game/levels/ServerList.h"
#include "game/levels/StageService.h"
#include "game/profile/NameFilter.h"
#include "game/states/LevelsHub.h"

using namespace mvr;
namespace fs = std::filesystem;
using nlohmann::json;

static int failures = 0;
#define CHECK(cond, msg)                                                                         \
    do {                                                                                         \
        if (!(cond)) { std::printf("FAIL: %s (%s:%d)\n", msg, __FILE__, __LINE__); ++failures; } \
        else std::printf("ok:   %s\n", msg);                                                     \
    } while (0)

static std::string readAll(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), {});
}

// A real 8x8 PNG (a picture the service can decode and shrink).
static std::string tinyPng(const fs::path& tmp) {
    SDL_Surface* s = SDL_CreateRGBSurfaceWithFormat(0, 8, 8, 32, SDL_PIXELFORMAT_ARGB8888);
    SDL_FillRect(s, nullptr, 0xFF3070C0);
    IMG_SavePNG(s, tmp.string().c_str());
    SDL_FreeSurface(s);
    return readAll(tmp);
}

// A tiny list like the live one (made-up values; ids are Discord snowflakes).
static std::string sampleList(const std::string& mapQuery) {
    json a = json::array();
    a.push_back({{"thread_id", "1500000000000000001"}, {"title", "Grassy Fun"}, {"description", "free text, never shown"},
                 {"author_id", "100"}, {"author_name", "Tester"}, {"author_avatar_url", "https://cdn.example/a.png"},
                 {"main_image_url", "https://cdn.example/1/pic.png?ex=1"}, {"main_map_file_url", "https://cdn.example/1/grassy.sfmb_map" + mapQuery},
                 {"reactions", "{\"jump\":3,\"\\ud83d\\udd25\":2}"}});  // the live list stores reactions as a JSON string
    a.push_back({{"thread_id", "1400000000000000002"}, {"title", "Visit www.example.com"}, {"author_id", "200"}, {"author_name", "Other"},
                 {"main_image_url", ""}, {"main_map_file_url", "https://cdn.example/2/b.sfmb_map"}, {"reactions", json{{"jump", 1}}}});
    a.push_back({{"thread_id", "1300000000000000003"}, {"title", "Post without a level"}, {"author_name", "Tester"},
                 {"main_image_url", ""}, {"main_map_file_url", ""}, {"reactions", "{}"}});
    a.push_back({{"thread_id", "not-a-number"}, {"title", "Broken"}, {"main_map_file_url", "https://cdn.example/x"}});
    return a.dump();
}

// --live <MyLevels dir>: the real server, gently (one list fetch, one picture, one download; neoarc's OK, docs/neoarc_server.md).
// Prints counts only. The level lands in <MyLevels>/Downloaded so the game's MY LEVELS shows it.
static int live(const fs::path& my) {
    NeoarcStageService svc(kNeoarcServer, (my / ".neoarc").string());
    std::vector<StageMeta> list;
    std::string err;
    CHECK(svc.fetchList(list, err), "Live: the list loads from neoarc's server");
    std::printf("info: %zu levels with a file\n", list.size());
    if (list.empty()) return 1;
    const auto newest = queryStages(list, "", "", "", StageSort{StageSortKey::UploadedTime, true});
    const auto liked = queryStages(list, "", "", "", StageSort{StageSortKey::Likes, true});
    const auto castles = queryStages(list, "castle", "", "", StageSort{});
    CHECK(newest.size() == list.size() && !liked.empty() && list[liked[0]].likes >= list[liked.back()].likes, "Live: sort by newest / likes");
    std::printf("info: search 'castle' -> %zu levels; most jump reactions: %d\n", castles.size(), list[liked[0]].likes);
    std::string pic;
    for (size_t k = 0; k < newest.size() && k < 5 && pic.empty(); ++k)
        for (int i = 0; i < 300 && pic.empty(); ++i) {
            pic = svc.picturePath(list[newest[k]]);
            if (pic.empty()) SDL_Delay(20);
        }
    CHECK(!pic.empty() && fs::file_size(pic) > 100, "Live: a picture loads");
    std::string path;
    const StageMeta& s = list[newest[0]];
    CHECK(svc.download(s, (my / "Downloaded").string(), path, err), "Live: the newest level downloads");
    if (!path.empty()) {
        const Level lv = loadLevel(path);
        CHECK(!lv.title.empty() || lv.widthTiles > 0, "Live: the downloaded level loads");
        LevelInfo li = levelInfoFor(path, LevelSource::Downloaded, "Downloaded");
        CHECK(loadMeta(li) && !li.creator.empty(), "Live: it is credited to its creator");
        std::printf("info: downloaded %lld bytes, %d x %d tiles\n", static_cast<long long>(fs::file_size(path)), lv.widthTiles, lv.heightTiles);
    }
    std::printf(failures ? "\n%d check(s) FAILED\n" : "\nall checks passed\n", failures);
    return failures ? 1 : 0;
}

int main(int argc, char** argv) {
    if (argc >= 3 && std::string(argv[1]) == "--live") return live(argv[2]);
    const fs::path root = fs::temp_directory_path() / "mvr_neoarc_test";
    fs::remove_all(root);
    fs::create_directories(root);
    const std::string pngBody = tinyPng(root / "tiny.png");

    // A real level file to serve: one of the offline sample stages.
    const fs::path seedDir = root / "seed";
    CHECK(MockStageService::seed(seedDir.string()), "Sample stages made");
    std::string levelFile;
    for (const auto& e : fs::directory_iterator(seedDir))
        if (e.path().extension() == ".sfmb_map" || e.path().extension() == ".map") levelFile = e.path().string();
    CHECK(!levelFile.empty(), "A sample level to serve");
    {  // give it a custom enemy and a picture, like a forum level
        Level lv = loadLevel(levelFile);
        lv.raw["CustomEnemyTemplate"] = json::array({{{"ID", "CustomEnemy00"}, {"WalkStyle", 2}}});
        lv.raw["Texture"] = json::array({{{"ID", "Image 1"}, {"DataType", "ZippedBase64"}, {"Width", 16}, {"Height", 16}, {"Data", "eJw="}}});
        lv.raw["Creator"] = "";  // forum levels often carry no Creator: the credit file names the author
        lv.creator.clear();
        saveLevel(lv, levelFile);
    }
    const std::string levelBytes = readAll(levelFile);

    // --- parser ---
    {
        std::vector<NeoarcStageService::Entry> list;
        CHECK(NeoarcStageService::parseList(sampleList(""), list), "The stage list parses");
        CHECK(list.size() == 2, "Posts without a level file or a numeric id are left out");
        CHECK(list.size() == 2 && list[0].meta.likes == 3 && list[1].meta.likes == 1, "Likes = the jump reaction (string or object)");
        CHECK(list.size() == 2 && list[0].meta.comment.empty(), "The free-text description is not kept");
        CHECK(list.size() == 2 && list[1].meta.title == "Untitled level", "A title with a link is not shown");
        CHECK(list.size() == 2 && list[0].meta.creator == "Tester" && list[0].authorId == "100", "Creator name and id");
        CHECK(list.size() == 2 && list[0].meta.updatedId > list[1].meta.updatedId, "Newer threads sort newer");
        CHECK(list.size() == 2 && list[0].meta.uploaded > 1420070400, "Post date from the snowflake");
        CHECK(!NeoarcStageService::parseList("<html>Forbidden</html>", list), "Not a list: refused");
        CHECK(NeoarcStageService::jumpCount(json()) == 0 && NeoarcStageService::jumpCount("{\"jump\":7}") == 7, "jumpCount");
        CHECK(NeoarcStageService::looksLikeLevel("Neoarc's bJson v0.1|xx") && NeoarcStageService::looksLikeLevel(" {\"a\":1}") &&
                  !NeoarcStageService::looksLikeLevel("<Error><Message>expired</Message></Error>"),
              "Level files are recognised; error pages are not");
        CHECK(namefilter::looksOffensive("see http://x") && !namefilter::looksOffensive("Bowser's Castle!"), "Text filter for other servers");
    }

    // --- servers.json ---
    CHECK(parseNeoarcServer("{\"NeoarcServer\": \"http://146.56.38.22:20000/\"}") == "http://146.56.38.22:20000", "servers.json NeoarcServer");
    CHECK(parseNeoarcServer("{\"Servers\": []}").empty(), "No NeoarcServer: empty (the built-in address is used)");
    CHECK(std::string(kNeoarcServer) == "http://146.56.38.22:20000", "Built-in address = Demo 2.1's");

    // --- fetching: once per session, offline cache, expired links ---
    std::atomic<int> listCalls{0}, mapCalls{0}, picCalls{0};
    std::atomic<bool> online{true}, linksExpired{true};
    auto fake = [&](const std::string& url, int) {
        net::HttpResponse r;
        if (!online) { r.error = "offline"; return r; }
        if (url == "http://srv/stages.json") {
            ++listCalls;
            r.status = 200;
            r.body = sampleList(linksExpired ? "?ex=old" : "?ex=new");
            linksExpired = false;  // the server refreshes the links
        } else if (url.find("grassy.sfmb_map") != std::string::npos) {
            ++mapCalls;
            if (url.find("ex=old") != std::string::npos) { r.status = 404; r.body = "This content is no longer available."; }
            else { r.status = 200; r.body = levelBytes; }
        } else if (url.find("pic.png") != std::string::npos) {
            ++picCalls;
            r.status = 200;
            r.body = pngBody;
        } else {
            r.status = 404;
        }
        return r;
    };
    const fs::path cache = root / "cache";
    {
        NeoarcStageService svc("http://srv/", cache.string(), fake, 1000);
        std::vector<StageMeta> out;
        std::string err;
        CHECK(svc.fetchList(out, err) && out.size() == 2, "The list loads");
        CHECK(svc.fetchList(out, err) && listCalls == 1, "Asked again in the same session: no second request");
        svc.forgetList();
        CHECK(svc.fetchList(out, err) && listCalls == 1, "A reload within a minute reuses the list (gentle)");
        CHECK(fs::exists(cache / "stages.json"), "The list is saved for offline use");
        CHECK(svc.readOnly() && svc.isRemote(), "Read-only network service");
        int likes = 0;
        CHECK(!svc.like(out[0], likes, err) && !err.empty(), "No liking on neoarc's server");

        // The first link is expired (404): the list is fetched again and the fresh link works.
        // The list in memory still has the first (old) link; the server now hands out fresh ones.
        std::string path;
        const fs::path dl = root / "my" / "Downloaded";
        const bool ok = svc.download(out[0], dl.string(), path, err);
        CHECK(ok, "Download works after an expired link");
        CHECK(listCalls == 2 && mapCalls == 2, "One refresh and one retry, no more");
        CHECK(ok && readAll(path) == levelBytes, "The saved file is the level");
        CHECK(ok && path == downloadedPath(dl.string(), out[0]), "Saved where the hub looks for it");
        CHECK(ok && creditedCreator(path) == "Tester", "The credit file names the creator");
        LevelInfo li = levelInfoFor(path, LevelSource::Downloaded, "Downloaded");
        CHECK(loadMeta(li) && li.creator == "Tester", "Downloaded levels show the forum author");

        // Pictures: asked once, fetched in the background, then a file.
        CHECK(svc.picturePath(out[0]).empty(), "No picture before it is fetched");
        std::string pic;
        for (int i = 0; i < 200 && pic.empty(); ++i) { SDL_Delay(10); pic = svc.picturePath(out[0]); }
        CHECK(!pic.empty() && picCalls == 1, "The picture arrives, fetched once");
        CHECK(svc.picturePath(out[1]).empty(), "No picture URL: no picture");
        svc.setPicturesEnabled(false);
        CHECK(svc.picturePath(out[0]).empty(), "Pictures off: none shown");
    }
    {
        online = false;  // a new session without network: the saved list
        NeoarcStageService svc("http://srv", cache.string(), fake, 1000);
        std::vector<StageMeta> out;
        std::string err;
        CHECK(svc.fetchList(out, err) && out.size() == 2, "Offline: the saved list loads (at once, from the disk cache)");
        CHECK(svc.takeListNotice().empty(), "A fresh saved list needs no server, so no offline notice");
        svc.forgetList();  // the player's reload: asks the server, which is offline -> the saved list + the notice
        CHECK(svc.fetchList(out, err) && out.size() == 2 && svc.takeListNotice().find("Offline") == 0 && svc.takeListNotice().empty(),
              "Reload while offline: the saved list and the offline notice, once");
        // An old saved list (over kCacheFreshSeconds): shown at once, refreshed on the worker thread.
        online = true;
        const int before = listCalls;
        fs::last_write_time(cache / "stages.json", fs::file_time_type::clock::now() - std::chrono::hours(2));
        NeoarcStageService stale("http://srv", cache.string(), fake, 1000);
        const Uint64 t0 = SDL_GetTicks64();
        CHECK(stale.fetchList(out, err) && out.size() == 2 && SDL_GetTicks64() - t0 < 200, "An old saved list still opens at once");
        bool updated = false;
        for (int i = 0; i < 200 && !updated; ++i) { SDL_Delay(10); updated = stale.takeListUpdated(); }
        CHECK(updated && listCalls == before + 1, "...and is refreshed in the background, once");
        CHECK(stale.fetchList(out, err) && out.size() == 2 && listCalls == before + 1, "The refreshed list comes from memory");
        online = false;
        NeoarcStageService none("http://srv", (root / "empty").string(), fake, 1000);
        CHECK(!none.fetchList(out, err) && !err.empty(), "Offline with nothing saved: a clear error");
        online = true;
    }

    // Discord availability: read the expiry locally, never download the catalogue's maps to test their links.
    const std::string attachment = "https://cdn.discordapp.com/attachments/123/456/";
    auto catalogue = [&](const std::vector<std::string>& links) {
        json rows = json::array();
        for (size_t i = 0; i < links.size(); ++i)
            rows.push_back({{"thread_id", std::to_string(101 + i)}, {"title", "Map " + std::to_string(i)},
                            {"main_map_file_url", links[i]}});
        return rows.dump();
    };
    const std::string expired = attachment + "map.sfmb_map?is=1&ex=1234abcd&hm=2";
    const std::string renewed = attachment + "map.sfmb_map?ex=FFFFFFFF&hm=3";
    {
        const fs::path my = root / "expiry", local = my / ".neoarc", dl = my / "Downloaded";
        fs::create_directories(local / "levels");
        fs::create_directories(dl);
        const auto data = catalogue({expired, expired, expired, expired, renewed, attachment + "a?ex=12xx",
                                     "https://example.org/map?ex=1", attachment + "b?index=1&hm=2"});
        std::vector<NeoarcStageService::Entry> entries;
        NeoarcStageService::parseList(data, entries);
        std::ofstream(local / "levels/102.level", std::ios::binary) << levelBytes;
        std::ofstream(downloadedPath(dl.string(), entries[2].meta), std::ios::binary) << levelBytes;
        std::ofstream(local / "levels/104.level", std::ios::binary) << "Neoarc's bJson v0.1|broken";
        int requests = 0;
        NeoarcStageService svc("http://srv", local.string(), [&](const std::string& url, int) {
            ++requests;
            return url == "http://srv/stages.json" ? net::HttpResponse{200, data, {}} : net::HttpResponse{};
        });
        std::vector<StageMeta> out;
        std::string err, path;
        CHECK(svc.fetchList(out, err) && out.size() == 6 && out[0].id == "102" && out[1].id == "103" && out[2].id == "105",
              "Expired attachments are hidden unless a readable cache or Downloaded copy exists");
        CHECK(requests == 1 && readAll(local / "stages.json") == data, "No attachment probes or edits to the saved catalogue");
        CHECK(svc.takeListNotice() == "6 available / 2 unavailable" && svc.takeListNotice().empty(), "Availability summary appears once");
        svc.forgetList();
        CHECK(svc.fetchList(out, err) && svc.takeListNotice() == "6 available / 2 unavailable" && requests == 1,
              "Reload during cooldown still reports the counts");
        CHECK(!out.empty() && svc.download(out[0], dl.string(), path, err) && readAll(path) == levelBytes && requests == 1,
              "An expired entry with a prefetched map still plays locally");
    }
    {
        const fs::path local = root / "renew" / ".neoarc";
        fs::create_directories(local);
        std::ofstream(local / "stages.json") << catalogue({expired});
        int lists = 0;
        NeoarcStageService svc("http://srv", local.string(), [&](const std::string&, int) {
            ++lists;
            return net::HttpResponse{200, catalogue({renewed}), {}};
        });
        std::vector<StageMeta> out;
        std::string err;
        CHECK(svc.fetchList(out, err) && out.empty() && lists == 0, "An entirely expired saved catalogue has no dead rows");
        svc.forgetList();
        CHECK(svc.fetchList(out, err) && out.size() == 1 && out[0].id == "101" && lists == 1 &&
                  svc.takeListNotice() == "1 available / 0 unavailable", "A renewed signature brings the same map back on reload");
    }
    {
        const fs::path my = root / "missing";
        int status = 404, lists = 0, files = 0;
        NeoarcStageService svc("http://srv", (my / ".neoarc").string(), [&](const std::string& url, int) {
            if (url == "http://srv/stages.json") {
                ++lists;
                return net::HttpResponse{200, catalogue({lists < 4 ? renewed : renewed + "4", attachment + "b"}), {}};
            }
            ++files;
            return net::HttpResponse{status, {}, {}};
        });
        std::vector<StageMeta> out;
        std::string err, path;
        const auto dl = (my / "Downloaded").string();
        CHECK(svc.fetchList(out, err) && out.size() == 2 && !svc.download(out[0], dl, path, err) && lists == 2 && files == 2,
              "A missing attachment gets its normal fresh-link retry");
        CHECK(svc.takeListUpdated() && svc.fetchList(out, err) && out.size() == 1 && out[0].id == "102",
              "Play removes a confirmed missing attachment from the visible list");
        status = 503;
        CHECK(!out.empty() && !svc.download(out[0], dl, path, err) && svc.fetchList(out, err) && out.size() == 1 && out[0].id == "102",
              "The unchanged missing URL stays hidden, a transient server failure stays visible");
        status = 0;
        CHECK(!out.empty() && !svc.download(out[0], dl, path, err) && svc.fetchList(out, err) && out.size() == 2,
              "A renewed URL clears a previous 404 and a network failure does not hide a level");
    }

    {
        const fs::path my = root / "recovered", local = my / ".neoarc";
        fs::create_directories(local / "levels");
        std::ofstream(local / "levels/101.level", std::ios::binary) << "Neoarc's bJson v0.1|broken";
        int lists = 0, files = 0;
        NeoarcStageService svc("http://srv", local.string(), [&](const std::string& url, int) {
            if (url == "http://srv/stages.json")
                return net::HttpResponse{200, catalogue({++lists == 1 ? renewed : expired}), {}};
            return ++files == 1 ? net::HttpResponse{404, {}, {}} : net::HttpResponse{200, levelBytes, {}};
        });
        std::vector<StageMeta> out;
        std::string err, path;
        CHECK(svc.fetchList(out, err) && !out.empty() && svc.download(out[0], (my / "Downloaded").string(), path, err) &&
                  files == 2 && readAll(path) == levelBytes, "A damaged cache cannot block recovery of the real map");
        CHECK(svc.takeListUpdated() && svc.fetchList(out, err) && out.size() == 1,
              "A successful retry keeps the local copy visible even if the new timestamp has passed");
    }

    // --- These are mine ---
    {
        CHECK(sameCreator(" tester ", "Tester") && !sameCreator("", "") && !sameCreator("Tester", "Other"), "sameCreator");
        const fs::path my = root / "mine";
        const NeoarcImportResult r = importAsMine(levelFile, my.string(), "1500000000000000001", "Tester");
        CHECK(r.ok && fs::exists(r.levelPath), "Imported into My levels");
        CHECK(r.enemies == 1 && r.pictures == 1, "Custom enemy and pixel art go to the library");
        const NeoarcImportResult again = importAsMine(levelFile, my.string(), "1500000000000000001", "Tester");
        CHECK(again.ok && again.enemies == 0 && again.pictures == 0 && again.levelPath != r.levelPath, "No duplicates in the library");
        const Level lv = loadLevel(r.levelPath);
        CHECK(lv.raw.value("MvrImportedFrom", "") == "neoarc:1500000000000000001" && lv.creator == "Tester", "Marked as the player's own");
        const json lib = json::parse(readAll(my / "Library" / "custom_enemies.json"), nullptr, false);
        CHECK(lib.is_object() && lib["Items"].size() == 1 && lib["Items"][0].value("Source", "") == "neoarc:1500000000000000001", "Library entry keeps its source");
    }

    {  // Levels with no picture get a preview: their level file is fetched (one at a time, visible cards only) and kept
        std::atomic<int> maps{0}, pics{0};
        std::atomic<int> inFlight{0}, maxInFlight{0};
        json a = json::array();
        auto post = [&](const char* id, const char* img, const char* map) {
            a.push_back({{"thread_id", id}, {"title", std::string("L") + id}, {"author_id", "1"}, {"author_name", "T"},
                         {"main_image_url", img}, {"main_map_file_url", map}, {"reactions", "{}"}});
        };
        post("1500000000000000011", "", "https://cdn.example/n/nopic.sfmb_map");             // no picture posted
        post("1500000000000000012", "https://cdn.example/n/ok.png", "https://cdn.example/n/haspic.sfmb_map");  // picture works
        post("1500000000000000013", "https://cdn.example/n/gone.png", "https://cdn.example/n/lostpic.sfmb_map");  // picture 404
        post("1500000000000000014", "", "https://cdn.example/n/dead.sfmb_map");              // level file 404 too
        post("1500000000000000015", "", "https://cdn.example/n/unseen.sfmb_map");           // never visible: never fetched
        post("1500000000000000016", "https://cdn.example/n/garbage.png", "https://cdn.example/n/garbagepic.sfmb_map");  // an error page sent as the picture
        const std::string listText = a.dump();
        auto fake2 = [&](const std::string& url, int) {
            net::HttpResponse r;
            const int now = ++inFlight;
            maxInFlight = std::max<int>(maxInFlight, now);
            SDL_Delay(2);
            if (url == "http://srv/stages.json") { r.status = 200; r.body = listText; }
            else if (url.find("ok.png") != std::string::npos) { ++pics; r.status = 200; r.body = pngBody; }
            else if (url.find("garbage.png") != std::string::npos) { ++pics; r.status = 200; r.body = "<html>Not a picture</html>"; }
            else if (url.find("gone.png") != std::string::npos) { ++pics; r.status = 404; }
            else if (url.find("dead.sfmb_map") != std::string::npos) { ++maps; r.status = 404; }
            else if (url.find(".sfmb_map") != std::string::npos) { ++maps; r.status = 200; r.body = levelBytes; }
            else r.status = 404;
            --inFlight;
            return r;
        };
        const fs::path c2 = root / "previewcache";
        NeoarcStageService svc("http://srv", c2.string(), fake2, 1000);
        std::vector<StageMeta> out;
        std::string err;
        CHECK(svc.fetchList(out, err) && out.size() == 6, "Preview: the list loads");
        auto wait = [&](const StageMeta& s) {
            std::string f;
            for (int i = 0; i < 100 && f.empty(); ++i) { f = svc.previewLevelFile(s, true); if (f.empty()) SDL_Delay(10); }
            return f;
        };
        CHECK(svc.previewLevelFile(out[0], false).empty() && maps == 0, "Preview: not visible (no request): nothing is downloaded");
        const std::string f0 = wait(out[0]);
        CHECK(!f0.empty() && fs::exists(f0) && readAll(f0) == levelBytes, "Preview: a level with no picture gets its level file");
        CHECK(svc.previewLevelFile(out[1], true).empty(), "Preview: a picture is still expected: the real one wins, no preview asked");
        for (int i = 0; i < 300 && pics < 2; ++i) { svc.picturePath(out[1]); svc.picturePath(out[2]); SDL_Delay(10); }
        const std::string f2 = wait(out[2]);
        CHECK(!f2.empty() && fs::exists(f2), "Preview: the picture download failed: a preview is made instead");
        std::string f1;
        for (int i = 0; i < 20; ++i) { f1 = svc.previewLevelFile(out[1], true); SDL_Delay(5); }
        CHECK(f1.empty(), "Preview: the level whose picture arrived never gets a preview");
        CHECK(wait(out[3]).empty(), "Preview: a dead level link gives no preview");
        const int deadTries = maps;
        for (int i = 0; i < 5; ++i) { svc.previewLevelFile(out[3], true); SDL_Delay(20); }
        CHECK(maps == deadTries, "Preview: the failure is remembered (negative cache), not asked again");
        CHECK(maxInFlight == 1, "Preview: one request at a time");
        // A picture that is not a picture (an error page sent with 200) does not count as one: the preview takes over.
        for (int i = 0; i < 300 && pics < 3; ++i) { svc.picturePath(out[5]); SDL_Delay(10); }
        const std::string f5 = wait(out[5]);
        CHECK(!f5.empty() && fs::exists(f5), "Preview: an undecodable picture (error page) gives a preview, not a blank card");
        CHECK(maps == 4 && !fs::exists(c2 / "levels" / (out[4].id + ".level")), "Preview: the level that was never visible was never downloaded");
        const int mapsNow = maps;
        CHECK(!svc.previewLevelFile(out[0], true).empty() && maps == mapsNow, "Preview: a ready level file is not fetched again");
        svc.setPicturesEnabled(false);
        CHECK(svc.previewLevelFile(out[2], true).empty(), "Preview: pictures off: none");
        // The generated picture is cached next to the server pictures, keyed by the cached level file.
        LevelInfo li = levelInfoFor(f0, LevelSource::Game, "");
        LevelThumbnails thumbs(nullptr, (c2 / "generated").string());
        CHECK(thumbs.cachePath(li).find("generated") != std::string::npos && LevelThumbnails::key(li).size() == 16,
              "Preview: the generated picture is cached under .neoarc/generated");
    }

    // --- the hub's server switch ---
    {
        SDL_Init(0);
        const fs::path my = root / "hubmy";
        fs::create_directories(my);
        auto neo = std::make_shared<NeoarcStageService>("http://srv", (root / "hubcache").string(), fake, 1000);
        LevelsHub hub(my.string(), {}, std::make_shared<MockStageService>((root / "mock").string()));
        hub.setNeoarcService(neo);
        hub.setPlayerName("Tester");
        hub.open();
        hub.setTab(LevelsHub::Tab::Online);
        for (int i = 0; i < 10; ++i) hub.update(UiInput{});
        const size_t mockCount = hub.onlineStages().size();
        hub.setOnlineSource(true);
        CHECK(hub.onNeoarc(), "Switched to neoarc's server");
        for (int i = 0; i < 400 && (hub.onlineBusy() || hub.onlineStages().empty()); ++i) { hub.update(UiInput{}); SDL_Delay(5); }
        CHECK(hub.onlineStages().size() == 2, "The hub lists neoarc's levels");
        hub.setOnlineSource(false);
        for (int i = 0; i < 20; ++i) hub.update(UiInput{});
        CHECK(!hub.onNeoarc() && hub.onlineStages().size() == mockCount, "Back to Revival levels");
    }

    // Exercise the actual Discord tab and its F5 path with a saved list about to reach the background refresh interval.
    {
        const fs::path my = root / "refreshhub", local = my / ".neoarc";
        fs::create_directories(local);
        std::ofstream(local / "stages.json") << catalogue({expired, renewed, renewed});
        fs::last_write_time(local / "stages.json", fs::file_time_type::clock::now() -
                            std::chrono::seconds(NeoarcStageService::kCacheFreshSeconds - 1));
        std::atomic<int> calls{0};
        auto neo = std::make_shared<NeoarcStageService>("http://srv", local.string(), [&](const std::string& url, int) {
            if (url != "http://srv/stages.json") return net::HttpResponse{503, {}, {}};
            ++calls;
            return net::HttpResponse{200, catalogue({renewed, expired, expired}), {}};
        });
        LevelsHub hub(my.string(), {}, std::make_shared<MockStageService>((root / "mock").string()));
        hub.setNeoarcService(neo);
        hub.open();
        hub.setTab(LevelsHub::Tab::Online);
        hub.setOnlineSource(true);
        for (int i = 0; i < 400 && hub.onlineStages().empty(); ++i) { hub.update(UiInput{}); SDL_Delay(5); }
        CHECK(hub.onlineStages().size() == 2 && hub.onlineStages()[0].id == "102", "Hub hides the expired saved link on first paint");
        for (int i = 0; i < 600 && hub.onlineStages().size() != 1; ++i) { hub.update(UiInput{}); SDL_Delay(5); }
        CHECK(calls == 1 && hub.onlineStages().size() == 1 && hub.onlineStages()[0].id == "101" &&
                  hub.toast() == "1 available / 2 unavailable", "Background refresh restores a renewed map and drops expired rows");
        SDL_Event event{};
        event.type = SDL_KEYDOWN;
        event.key.keysym.sym = SDLK_F5;
        CHECK(hub.handleEvent(event), "Discord tab accepts F5");
        for (int i = 0; i < 400 && hub.onlineBusy(); ++i) { hub.update(UiInput{}); SDL_Delay(5); }
        CHECK(calls == 1 && hub.onlineStages().size() == 1 && hub.toast() == "1 available / 2 unavailable",
              "The hub shows the summary again without requesting a second list during cooldown");
    }

    fs::remove_all(root);
    std::printf(failures ? "\n%d check(s) FAILED\n" : "\nall checks passed\n", failures);
    return failures ? 1 : 0;
}
