#pragma once
#include "game/lan/Platform.h"
#if MVR_LAN
#include <SDL_audio.h>
#include <mutex>

namespace mvr::lan {
class Session;

// SDL_mixer's final game mix only. Convert both ends to a single wire format
// so that e.g. a 48 kHz Mac can play with a 44.1 kHz Windows host.
class AudioLink {
public:
    ~AudioLink() { stop(); }
    void tick(Session& net, int volume);
    void stop();

private:
    static void SDLCALL process(int, void* pcm, int length, void* context);
    SDL_AudioStream* stream = nullptr;
    std::mutex guard;
    bool host = false;
    int gain = 0;
    int limit = 0;
};
} // namespace mvr::lan
#endif
