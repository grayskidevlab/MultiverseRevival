#include "game/lan/Platform.h"
#if MVR_LAN
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif
#include "game/lan/Session.h"
#include "game/levels/LevelCode.h"
#include <SDL_timer.h>
#include <miniz.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <random>
#include <string_view>

namespace mvr::lan {
namespace {
constexpr char protocol[] = "MVR-LAN/2";
constexpr size_t maxPixels = 960 * 540;
constexpr size_t maxFrame = maxPixels * 2 + 4096;
constexpr size_t maxPacket = kMaxLevelCodeChars + 512;
constexpr uint64_t timeout = 10000;
using Bytes = std::string;
#ifdef _WIN32
using AddrLen = int;
constexpr int sendFlags = 0;
bool pending() { return WSAGetLastError() == WSAEWOULDBLOCK; }
bool nonblocking(SOCKET fd) {
    u_long yes = 1;
    return ioctlsocket(fd, FIONBIO, &yes) == 0;
}
#else
using SOCKET = int;
using AddrLen = socklen_t;
constexpr int INVALID_SOCKET = -1;
#ifdef MSG_NOSIGNAL
constexpr int sendFlags = MSG_NOSIGNAL;
#else
constexpr int sendFlags = 0;
#endif
bool pending() { return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINPROGRESS || errno == EINTR; }
bool nonblocking(SOCKET fd) {
    const int flags = fcntl(fd, F_GETFL);
    return flags >= 0 && fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0 && fcntl(fd, F_SETFD, FD_CLOEXEC) == 0;
}
#endif

struct Net {
    uint32_t ip, mask; // host byte order
    bool contains(uint32_t addr) const { return (addr & mask) == (ip & mask); }
};

bool privateIp(uint32_t ip) {
    return (ip >> 24) == 10 || (ip >> 20) == 0xac1 || (ip >> 16) == 0xc0a8 ||
           (ip >> 16) == 0xa9fe || ip == INADDR_LOOPBACK;
}

std::vector<Net> networks() {
    std::vector<Net> result{{INADDR_LOOPBACK, 0xffffffffu}};
#ifdef _WIN32
    ULONG size = 16384;
    std::vector<unsigned char> buffer(size);
    auto query = [&] {
        return GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
                                    nullptr, reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data()), &size);
    };
    ULONG rc = query();
    if (rc == ERROR_BUFFER_OVERFLOW) { buffer.resize(size); rc = query(); }
    if (rc != NO_ERROR) return result;
    for (auto a = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data()); a; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp ||
            (a->IfType != IF_TYPE_IEEE80211 && a->IfType != IF_TYPE_ETHERNET_CSMACD)) continue;
        for (auto u = a->FirstUnicastAddress; u; u = u->Next) {
            if (!u->Address.lpSockaddr || u->Address.lpSockaddr->sa_family != AF_INET) continue;
            uint32_t ip = ntohl(reinterpret_cast<sockaddr_in*>(u->Address.lpSockaddr)->sin_addr.s_addr);
            int prefix = u->OnLinkPrefixLength;
            if (privateIp(ip) && prefix >= 8 && prefix <= 30) result.push_back({ip, ~0u << (32 - prefix)});
        }
    }
#else
    ifaddrs* list = nullptr;
    if (getifaddrs(&list)) return result;
    for (auto* it = list; it; it = it->ifa_next) {
        if (!it->ifa_addr || !it->ifa_netmask || it->ifa_addr->sa_family != AF_INET ||
            !(it->ifa_flags & IFF_UP) || !(it->ifa_flags & IFF_BROADCAST)) continue;
        uint32_t ip = ntohl(reinterpret_cast<sockaddr_in*>(it->ifa_addr)->sin_addr.s_addr);
        uint32_t mask = ntohl(reinterpret_cast<sockaddr_in*>(it->ifa_netmask)->sin_addr.s_addr);
        if (privateIp(ip) && mask >= 0xff000000u && mask <= 0xfffffffcu) result.push_back({ip, mask});
    }
    freeifaddrs(list);
#endif
    return result;
}

sockaddr_in address(uint32_t ip, uint16_t port) {
    sockaddr_in a{};
#ifdef __APPLE__
    a.sin_len = sizeof a;
#endif
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(ip);
    a.sin_port = htons(port);
    return a;
}
void drop(SOCKET& fd) {
    if (fd == INVALID_SOCKET) return;
#ifdef _WIN32
    closesocket(fd);
#else
    ::close(fd);
#endif
    fd = INVALID_SOCKET;
}
SOCKET openSocket(int type, uint16_t port, bool loopbackOnly) {
    SOCKET fd = socket(AF_INET, type, 0);
    if (fd == INVALID_SOCKET) return fd;
    int opt = 1;
    if (type == SOCK_DGRAM) setsockopt(fd, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<char*>(&opt), sizeof opt);
#ifdef _WIN32
    if (port) setsockopt(fd, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<char*>(&opt), sizeof opt);
#else
    if (port && type == SOCK_STREAM) setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof opt);
#endif
    auto a = address(loopbackOnly ? INADDR_LOOPBACK : INADDR_ANY, port);
    if (!nonblocking(fd) || bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a)) drop(fd);
    return fd;
}

std::string clean(std::string_view str, size_t limit) {
    std::string result;
    for (size_t i = 0; i < str.size();) {
        const unsigned char c = str[i];
        const size_t n = c < 128 ? 1 : c < 194 ? 0 : c < 224 ? 2 : c < 240 ? 3 : c < 245 ? 4 : 0;
        if (!n || i + n > str.size() || result.size() + n > limit) break;
        for (size_t j = 1; j < n; ++j)
            if ((str[i+j] & 0xc0) != 0x80) return "Player";
        if (n >= 3) {
            const unsigned char next = str[i+1];
            if ((c == 0xe0 && next < 0xa0) || (c == 0xed && next >= 0xa0) ||
                (c == 0xf0 && next < 0x90) || (c == 0xf4 && next >= 0x90)) return "Player";
        }
        if (c >= 32 && c != 127) result += str.substr(i, n);
        i += n;
    }
    return result.empty() ? "Player" : result;
}
std::string field(std::string_view& data, size_t limit) {
    size_t end = data.find('\n');
    if (end == std::string_view::npos || end > limit) return {};
    std::string value(data.substr(0, end));
    data.remove_prefix(end + 1);
    return value;
}
void append32(Bytes& out, uint32_t value) {
    value = htonl(value);
    out.append(reinterpret_cast<const char*>(&value), 4);
}
uint32_t read32(std::string_view bytes) {
    uint32_t value;
    std::memcpy(&value, bytes.data(), 4);
    return ntohl(value);
}
std::string fingerprint(const std::string& code) {
    return std::to_string(mz_crc32(0, reinterpret_cast<const unsigned char*>(code.data()), code.size())) +
           "-" + std::to_string(code.size());
}
} // namespace

struct Session::State {
    bool started = false, server = false, dialing = false, ready = false, paused = true;
    SOCKET udp = INVALID_SOCKET, listener = INVALID_SOCKET, peer = INVALID_SOCKET;
    std::vector<Net> nets;
    std::vector<Room> rooms;
    Stage stage;
    Frame latest;
    std::string name, other, id, message, cached, key;
    Bytes incoming, outgoing, audio;
    size_t sent = 0;
    uint64_t lastQuery = 0, lastRead = 0, lastInput = 0, lastSend = 0, lastFrame = 0, transfers = 0;
    uint8_t mask = 0, lastMask = 0;
    bool dirty = false;
    uint8_t finished = 0, votes = 0;
    uint32_t round = 0;
    uint32_t coins = 0, pendingCoins = 0, sentCoins = 0;
    bool changed = false, votePending = false;
    void resetRound() {
        ++round;
        finished = votes = 0;
        changed = true;
        votePending = false;
    }
    int announced = -1;

    void start(bool loopbackOnly) {
        if (started) return;
#ifdef _WIN32
        WSADATA ws{};
        started = WSAStartup(MAKEWORD(2, 2), &ws) == 0;
#else
        started = true;
#endif
        if (started) nets = loopbackOnly ? std::vector<Net>{{INADDR_LOOPBACK, 0xffffffffu}} : networks();
    }
    ~State() {
        drop(peer); drop(listener); drop(udp);
#ifdef _WIN32
        if (started) WSACleanup();
#endif
    }
    bool local(const sockaddr_in& remote) const {
        uint32_t ip = ntohl(remote.sin_addr.s_addr);
        return privateIp(ip) && std::any_of(nets.begin(), nets.end(), [ip](Net n) { return n.contains(ip); });
    }
    void disconnect(std::string why) {
        drop(peer);
        ready = dialing = false;
        incoming.clear(); outgoing.clear(); audio.clear(); sent = 0;
        latest = {};
        mask = lastMask = 0;
        coins = sentCoins = 0;
        resetRound();
        lastInput = lastSend = 0;
        other.clear();
        if (!server) {
            paused = true;
            // Do not offer a closed or previously full room until it replies again.
            rooms.clear();
            lastQuery = 0;
        }
        message = std::move(why);
    }
    void setupPeer() {
        int opt = 1;
#ifdef SO_NOSIGPIPE
        setsockopt(peer, SOL_SOCKET, SO_NOSIGPIPE, &opt, sizeof opt);
#endif
        setsockopt(peer, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<char*>(&opt), sizeof opt);
        lastRead = SDL_GetTicks64();
        announced = -1;
    }
    void discover(uint64_t now) {
        if (udp == INVALID_SOCKET) return;
        if (!server && peer == INVALID_SOCKET && (!lastQuery || now - lastQuery >= 1000)) {
            lastQuery = now;
            for (auto net : nets) {
                auto to = address(net.ip | ~net.mask, port);
                sendto(udp, protocol, sizeof(protocol) - 1, 0, reinterpret_cast<sockaddr*>(&to), sizeof to);
            }
            std::erase_if(rooms, [now](const Room& r) { return now - r.seen > 3500; });
        }
        for (int i = 0; i < 16; ++i) {
            sockaddr_in from{};
            AddrLen size = sizeof from;
            char data[512];
            int n = recvfrom(udp, data, sizeof data, 0, reinterpret_cast<sockaddr*>(&from), &size);
            if (n <= 0) break;
            if (!local(from)) continue;
            std::string_view b(data, n);
            if (server) {
                if (b != protocol || paused || stage.code.empty()) continue;
                const std::string ad = std::string(protocol) + "\n" + id + "\n" + name + "\n" + stage.title + "\n" +
                                       stage.details + "\n" + (ready ? "2" : "1");
                sendto(udp, ad.data(), int(ad.size()), 0, reinterpret_cast<sockaddr*>(&from), size);
            } else {
                if (peer != INVALID_SOCKET || from.sin_port != htons(port) || field(b, 16) != protocol) continue;
                Room room;
                room.id = field(b, 32);
                auto host = field(b, 64), title = field(b, 96), details = field(b, 120);
                if (room.id.empty() || host.empty() || title.empty() || details.empty() || (b != "1" && b != "2")) continue;
                room.host = clean(host, 64); room.title = clean(title, 96); room.details = clean(details, 120);
                room.seen = now; room.full = b == "2";
                char ip[INET_ADDRSTRLEN]{};
                inet_ntop(AF_INET, &from.sin_addr, ip, sizeof ip);
                room.address = ip;
                auto found = std::find_if(rooms.begin(), rooms.end(), [&](const Room& r) { return r.id == room.id; });
                if (found != rooms.end()) {
                    if (room.address != "127.0.0.1" || found->address == room.address) *found = room;
                } else if (rooms.size() < 32) rooms.push_back(room);
            }
        }
    }
    void queue(char type, std::string_view body) {
        append32(outgoing, uint32_t(body.size() + 1));
        outgoing.push_back(type);
        outgoing.append(body);
        lastSend = SDL_GetTicks64();
    }
    bool receive(char type, std::string_view body, uint64_t now) {
        if (server) {
            if (!ready) {
                if (type != 'H' || field(body, 16) != protocol || field(body, 32) != id || paused) return false;
                cached = field(body, 32);
                if (body.empty() || body.size() > 64) return false;
                other = clean(body, 64);
                ready = dirty = true;
                resetRound();
                message = other + " joined";
                return true;
            }
            if (type == 'V' && body.size() == 4) {
                if (finished == 3 && read32(body) == round && !(votes & 2)) {
                    votes |= 2;
                    changed = true;
                }
                return true;
            }
            if (type != 'I' || body.size() != 1) return false;
            mask = paused ? 0 : static_cast<uint8_t>(body[0]);
            lastInput = now;
            return true;
        }
        if (type == 'L') {
            if (field(body, 16) != protocol || field(body, 32) != id) return false;
            std::string host = field(body, 64), title = field(body, 96), details = field(body, 120), digest = field(body, 32);
            if (title.empty() || host.empty() || details.empty() || digest.empty() || body.size() > kMaxLevelCodeChars) return false;
            if (!body.empty()) {
                if (!body.starts_with("MVR1-") || fingerprint(std::string(body)) != digest) return false;
                // Validate through the existing level-code importer. No remote filename or disk writes.
                auto decoded = decodeLevelCode(body);
                if (!decoded.ok) return false;
                stage.code.assign(body);
                cached = digest;
                ++transfers;
            } else if (cached != digest || stage.code.empty()) return false;
            other = clean(host, 64); stage.title = clean(title, 96); stage.details = clean(details, 120);
            ready = true;
            latest = {};
            audio.clear();
            message = "Joined " + other;
            return true;
        }
        if (!ready) return false;
        if (type == 'C' && body.size() == 4) {
            const uint32_t total = read32(body);
            if (total < coins || total - coins > 10000 || total > 10000000) return false;
            pendingCoins += total - coins;
            coins = total;
            return true;
        }
        if (type == 'R' && body.size() == 6) {
            finished = static_cast<uint8_t>(body[0]);
            votes = static_cast<uint8_t>(body[1]);
            if (finished > 3 || votes > 3 || (finished != 3 && votes)) return false;
            round = read32(body.substr(2));
            if (finished != 3 || (votes & 2)) votePending = false;
            return true;
        }
        if (type == 'P' && (body == "0" || body == "1")) {
            paused = body == "1";
            if (paused) { mask = 0; audio.clear(); latest = {}; }
            return true;
        }
        if (type == 'A') {
            if (paused || body.empty() || body.size() > 16384 || body.size() % 2) return false;
            if (audio.size() + body.size() > 16384) audio.clear();
            audio.append(body);
            return true;
        }
        if (type != 'F' || paused || body.size() <= 8 || body.size() > maxFrame) return false;
        unsigned w = read32(body), h = read32(body.substr(4));
        if (!w || !h || w > 960 || h > 540) return false;
        latest.pixels.resize(w * h);
        mz_ulong len = w * h * 2;
        if (mz_uncompress(reinterpret_cast<unsigned char*>(latest.pixels.data()), &len,
                          reinterpret_cast<const unsigned char*>(body.data() + 8), body.size() - 8) != MZ_OK ||
            len != w * h * 2) return false;
        latest.w = int(w); latest.h = int(h);
        return true;
    }
    void pump() {
        const uint64_t now = SDL_GetTicks64();
        discover(now);
        if (server) {
            sockaddr_in from{};
            AddrLen size = sizeof from;
            SOCKET fd = accept(listener, reinterpret_cast<sockaddr*>(&from), &size);
            if (fd != INVALID_SOCKET) {
                if (peer != INVALID_SOCKET || paused || !local(from) || !nonblocking(fd)) drop(fd);
                else { peer = fd; setupPeer(); }
            }
        }
        if (peer == INVALID_SOCKET) return;
        if (now > lastRead + (ready ? timeout : 5000)) return disconnect("Connection timed out");
        if (dialing) {
#ifdef _WIN32
            fd_set write, fail;
            FD_ZERO(&write); FD_ZERO(&fail);
            FD_SET(peer, &write); FD_SET(peer, &fail);
            timeval zero{};
            if (select(0, nullptr, &write, &fail, &zero) < 0 || FD_ISSET(peer, &fail)) return disconnect("Host unavailable");
            if (!FD_ISSET(peer, &write)) return;
#else
            pollfd fd{peer, POLLOUT, 0};
            const int result = ::poll(&fd, 1, 0);
            if (!result || (result < 0 && errno == EINTR)) return;
            int error = 0;
            socklen_t size = sizeof error;
            if (result < 0 || getsockopt(peer, SOL_SOCKET, SO_ERROR, &error, &size) || error)
                return disconnect("Host unavailable");
#endif
            dialing = false;
            queue('H', std::string(protocol) + "\n" + id + "\n" + cached + "\n" + name);
        }
        char chunk[16384];
        for (int i = 0; i < (server ? 1 : 40); ++i) {
            int n = recv(peer, chunk, sizeof chunk, 0);
            if (n < 0 && pending()) break;
            if (n <= 0) return disconnect("Connection closed");
            incoming.append(chunk, n);
            if (incoming.size() > (server ? 8192 : maxPacket + 655360)) return disconnect("Message too large");
        }
        size_t pos = 0;
        for (int count = 0; count < 32 && incoming.size() - pos >= 4; ++count) {
            auto p = std::string_view(incoming).substr(pos);
            size_t len = read32(p);
            if (len == 0 || len > (server ? 160 : maxPacket)) return disconnect("Invalid packet");
            if (len + 4 > p.size()) break;
            if (!receive(p[4], p.substr(5, len - 1), now)) return disconnect("Incompatible LAN game");
            lastRead = now;
            pos += len + 4;
        }
        if (pos) incoming.erase(0, pos);
        // A new frame / mix queued on this tick must not starve votes or pause messages.
        if (ready && (outgoing.empty() || (server && !sent))) {
            if (server) {
                if (dirty && !paused) {
                    std::string meta = std::string(protocol) + "\n" + id + "\n" + name + "\n" + stage.title +
                                       "\n" + stage.details + "\n" + key + "\n";
                    if (cached != key) meta += stage.code;
                    queue('L', meta);
                    cached = key;
                    dirty = false;
                    announced = -1;
                }
                if (announced != int(paused) || now > lastSend + 1000) {
                    queue('P', paused ? "1" : "0");
                    announced = paused;
                }
                if (coins != sentCoins) {
                    Bytes count;
                    sentCoins += std::min(coins - sentCoins, 10000u);
                    append32(count, sentCoins);
                    queue('C', count);
                }
                if (changed) {
                    Bytes state{char(finished), char(votes)};
                    append32(state, round);
                    queue('R', state);
                    changed = false;
                }
            } else if (votePending) {
                Bytes vote;
                append32(vote, round);
                queue('V', vote);
                votePending = false;
            } else if (mask != lastMask || now - lastSend >= 75) {
                queue('I', std::string(1, char(mask)));
                lastMask = mask;
            }
        }
        while (sent < outgoing.size()) {
            int n = send(peer, outgoing.data() + sent, int(outgoing.size() - sent), sendFlags);
            if (n < 0 && pending()) return;
            if (n <= 0) return disconnect("Connection closed");
            sent += n;
        }
        outgoing.clear();
        sent = 0;
    }
};

Session::Session(bool loopback)
    : loopbackOnly(loopback || SDL_getenv("MVR_LAN_LOOPBACK_ONLY") != nullptr), s(std::make_unique<State>()) {}
Session::~Session() = default;
void Session::close() { s = std::make_unique<State>(); }
bool Session::host(std::string name) {
    close();
    s->start(loopbackOnly);
    s->listener = openSocket(SOCK_STREAM, port, loopbackOnly);
    s->udp = openSocket(SOCK_DGRAM, port, loopbackOnly);
    if (s->udp == INVALID_SOCKET || s->listener == INVALID_SOCKET || listen(s->listener, 2)) {
        close();
        s->message = "Cannot open LAN port 41761";
        return false;
    }
    s->server = true;
    s->name = clean(name, 64);
    s->id = std::to_string(std::random_device{}()) + std::to_string(std::random_device{}());
    s->message = "Hosting enabled";
    return true;
}
bool Session::browse() {
    if (s->server) return false;
    s->start(loopbackOnly);
    if (s->udp == INVALID_SOCKET) s->udp = openSocket(SOCK_DGRAM, 0, loopbackOnly);
    if (s->udp == INVALID_SOCKET) { s->message = "LAN discovery unavailable"; return false; }
    return true;
}
bool Session::join(const Room& room, std::string name) {
    if (s->server || room.full || s->peer != INVALID_SOCKET || room.id.empty() || room.id.size() > 32) return false;
    s->start(loopbackOnly);
    sockaddr_in remote = address(0, port);
    if (inet_pton(AF_INET, room.address.c_str(), &remote.sin_addr) != 1 || !s->local(remote)) return false;
    s->peer = openSocket(SOCK_STREAM, 0, loopbackOnly);
    if (s->peer == INVALID_SOCKET) return false;
    s->setupPeer();
    if (connect(s->peer, reinterpret_cast<sockaddr*>(&remote), sizeof remote) && !pending()) {
        s->disconnect("Connection failed");
        return false;
    }
    s->id = room.id;
    s->name = clean(name, 64);
    s->dialing = true;
    s->message = "Joining " + room.host;
    return true;
}
void Session::kick() { s->disconnect("Disconnected"); }
void Session::publish(Stage stage) {
    if (!s->server || !stage.code.starts_with("MVR1-") || stage.code.size() > kMaxLevelCodeChars) return;
    stage.title = clean(stage.title, 96);
    stage.details = clean(stage.details, 120);
    s->stage = std::move(stage);
    s->resetRound();
    s->key = fingerprint(s->stage.code);
    s->dirty = true;
    pause(false);
}
void Session::pause(bool paused) {
    s->paused = paused || s->stage.code.empty();
    if (s->paused) s->mask = 0;
}
void Session::input(uint8_t mask) { if (!s->server && playing()) s->mask = mask; }
void Session::setFinished(uint8_t mask) {
    if (!s->server || !s->ready || mask > 3 || mask == s->finished) return;
    if (!mask) s->resetRound();
    s->finished = mask;
    s->changed = true;
}
uint8_t Session::finished() const { return s->finished; }
uint8_t Session::votes() const { return s->votes; }
void Session::replay() {
    if (!playing() || s->finished != 3) return;
    if (s->server) {
        s->votes |= 1;
        s->changed = true;
    } else if (!(s->votes & 2)) s->votePending = true;
}
bool Session::replayReady() const { return s->server && playing() && s->finished == 3 && s->votes == 3; }
void Session::awardCoins(uint32_t coins) {
    if (s->server && s->ready) s->coins += std::min(coins, 10000000u - s->coins);
}
uint32_t Session::takeCoins() {
    const auto result = s->pendingCoins;
    s->pendingCoins = 0;
    return result;
}
void Session::poll() { s->pump(); }
bool Session::wantsFrame() const {
    return s->server && playing() && !s->dirty && s->announced == 0 && s->outgoing.empty() &&
           SDL_GetTicks64() - s->lastFrame >= 29;
}
void Session::sendFrame(const Frame& frame) {
    if (!wantsFrame() || frame.w <= 0 || frame.w > 960 || frame.h <= 0 || frame.h > 540 ||
        frame.pixels.size() != size_t(frame.w * frame.h)) return;
    Bytes b;
    append32(b, frame.w); append32(b, frame.h);
    mz_ulong len = mz_compressBound(frame.pixels.size() * 2);
    b.resize(len + 8);
    if (mz_compress2(reinterpret_cast<unsigned char*>(b.data() + 8), &len,
                     reinterpret_cast<const unsigned char*>(frame.pixels.data()), frame.pixels.size() * 2, 1) == MZ_OK &&
        len + 8 <= maxFrame) {
        b.resize(len + 8);
        s->queue('F', b);
        s->lastFrame = SDL_GetTicks64();
    }
}
bool Session::takeFrame(Frame& frame) {
    if (!s->latest.w) return false;
    std::swap(frame, s->latest);
    s->latest.w = 0;
    return true;
}
void Session::sendAudio(std::string_view pcm) {
    // If TCP is already behind, drop this chunk instead of building a playback backlog.
    if (s->server && playing() && !s->dirty && s->announced == 0 && !s->sent && s->outgoing.size() <= maxFrame + 5 &&
        !pcm.empty() && pcm.size() <= 16384 && !(pcm.size() % 2)) s->queue('A', pcm);
}
std::string Session::takeAudio() {
    std::string pcm;
    pcm.swap(s->audio);
    return pcm;
}
bool Session::hosting() const { return s->server; }
bool Session::connected() const { return s->ready; }
bool Session::joining() const { return !s->server && s->peer != INVALID_SOCKET; }
bool Session::playing() const { return s->ready && !s->paused; }
uint8_t Session::buttons() const { return playing() && SDL_GetTicks64() - s->lastInput < 350 ? s->mask : 0; }
const std::vector<Room>& Session::rooms() const { return s->rooms; }
const std::string& Session::peerName() const { return s->other; }
const std::string& Session::status() const { return s->message; }
const Stage& Session::stage() const { return s->stage; }
uint64_t Session::downloads() const { return s->transfers; }

} // namespace mvr::lan
#endif
