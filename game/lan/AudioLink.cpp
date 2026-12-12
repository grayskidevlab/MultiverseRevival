#include "game/lan/AudioLink.h"
#if MVR_LAN
#include "game/lan/Session.h"
#include <SDL_mixer.h>
#include <algorithm>
#include <array>
#include <cstring>

namespace mvr::lan {
namespace {
constexpr int rate = 44100;
constexpr int channels = 1;
constexpr Uint16 format = AUDIO_S16LSB;
}

void AudioLink::stop() {
    if (!stream) return;
    // SDL_mixer removes this callback under the audio device lock.
    Mix_UnregisterEffect(MIX_CHANNEL_POST, process);
    SDL_FreeAudioStream(stream);
    stream = nullptr;
}

void SDLCALL AudioLink::process(int, void* pcm, int length, void* context) {
    auto& audio = *static_cast<AudioLink*>(context);
    // Never wait for the main thread or touch a socket in the audio callback.
    std::unique_lock lock(audio.guard, std::try_to_lock);
    if (audio.host) {
        if (!lock) return;
        if (SDL_AudioStreamAvailable(audio.stream) > audio.limit) SDL_AudioStreamClear(audio.stream);
        SDL_AudioStreamPut(audio.stream, pcm, length);
    } else {
        std::memset(pcm, 0, length);
        if (!lock) return;
        const int bytes = SDL_AudioStreamGet(audio.stream, pcm, length);
        auto* samples = static_cast<int16_t*>(pcm);
        for (int i = 0; i < bytes / 2; ++i) samples[i] = int(samples[i]) * audio.gain / 100;
    }
}

void AudioLink::tick(Session& net, int volume) {
    if (!net.playing() || host != net.hosting()) stop();
    if (!net.playing()) return;
    if (!stream) {
        int freq = 0, count = 0;
        Uint16 fmt = 0;
        if (!Mix_QuerySpec(&freq, &fmt, &count) || fmt != AUDIO_S16SYS || count < 1 || count > 2) return;
        host = net.hosting();
        limit = (host ? rate * channels : freq * count) * 2 / 5; // cap buffered audio at 200 ms
        stream = host ? SDL_NewAudioStream(fmt, count, freq, format, channels, rate)
                      : SDL_NewAudioStream(format, channels, rate, fmt, count, freq);
        if (!stream) return;
        if (!Mix_RegisterEffect(MIX_CHANNEL_POST, process, nullptr, this)) {
            SDL_FreeAudioStream(stream);
            stream = nullptr;
            return;
        }
    }
    if (host) {
        std::array<char, 16384> pcm;
        int bytes;
        {
            std::lock_guard lock(guard);
            bytes = SDL_AudioStreamGet(stream, pcm.data(), int(pcm.size()));
        }
        if (bytes > 0) net.sendAudio({pcm.data(), size_t(bytes)});
    } else {
        const auto pcm = net.takeAudio();
        std::lock_guard lock(guard);
        gain = std::clamp(volume, 0, 100);
        if (SDL_AudioStreamAvailable(stream) > limit) SDL_AudioStreamClear(stream);
        if (!pcm.empty()) SDL_AudioStreamPut(stream, pcm.data(), int(pcm.size()));
    }
}
} // namespace mvr::lan
#endif
