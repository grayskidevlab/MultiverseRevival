#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace mvr::lan {

// One trusted, on-link peer. No relay or account. The host owns all game state.
// Every socket is nonblocking. poll() is called even if the stage is paused.
struct Room {
    std::string address, host, title, details, id;
    bool full = false;
    uint64_t seen = 0;
};

struct Frame {
    int w = 0, h = 0;
    std::vector<uint16_t> pixels; // RGB565, game viewport only
};

struct Stage {
    std::string title, details, code; // MVR1, including sub-stages and embedded images
};

class Session {
public:
    static constexpr int port = 41761;
    explicit Session(bool loopbackOnly = false);
    ~Session();
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;

    bool host(std::string name);
    bool browse();
    bool join(const Room& room, std::string name);
    void close();
    void kick();
    void poll();
    void publish(Stage stage);
    void pause(bool paused);
    void input(uint8_t mask);
    // Bits 0/1 identify host and guest. Only the host can end or restart a round.
    void setFinished(uint8_t mask);
    uint8_t finished() const;
    uint8_t votes() const;
    void replay();
    bool replayReady() const;
    void awardCoins(uint32_t coins);
    uint32_t takeCoins();
    bool wantsFrame() const;
    void sendFrame(const Frame& frame);
    bool takeFrame(Frame& frame);
    void sendAudio(std::string_view pcm);
    std::string takeAudio();

    bool hosting() const;
    bool connected() const;
    bool joining() const;
    bool playing() const;
    uint8_t buttons() const;
    const std::vector<Room>& rooms() const;
    const std::string& peerName() const;
    const std::string& status() const;
    const Stage& stage() const;
    uint64_t downloads() const;

private:
    const bool loopbackOnly;
    struct State;
    std::unique_ptr<State> s;
};

} // namespace mvr::lan
