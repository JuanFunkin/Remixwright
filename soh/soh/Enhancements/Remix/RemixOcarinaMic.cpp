#include "RemixOcarinaMic.h"

#include <algorithm>
#include <cmath>
#include <vector>

#ifdef __APPLE__
#include <SDL.h>
#else
#include <SDL2/SDL.h>
#endif

#include <libultraship/bridge/consolevariablebridge.h>

#include "soh/cvar_prefixes.h"

static SDL_AudioDeviceID sDevice = 0;
static int sSampleRate = 44100;
static std::vector<float> sSamples; // most recent samples, newest last

static int sNote = -1;       // note the game sees
static int sHeard = -1;      // note heard right now, before it is confirmed
static float sLevel = -1.0f;
static float sVolume = 0.0f;
static float sGate = 0.0f;   // loudness a sound needs, on the same scale as sVolume
static int sStatus = 0;
static Uint32 sLastSoundTicks = 0;
static Uint32 sNextOpenTry = 0;
static int sOpenedDevice = 0; // which CVar value the open device belongs to

// Detection state
static float sNoiseFloor = 0.002f;
static float sRecent[5];          // last pitches as MIDI numbers, to drop single wrong readings
static int sRecentCount = 0;
static int sCandidate = -1;
static Uint32 sCandidateSince = 0;
static Uint32 sHeldSince = 0;
static Uint32 sQuietSince = 0;
static float sPeak = 0.0f;        // loudest moment of the held note
static int sSpent = -1;           // note that was released and waits for a new attack before it sounds again
static float sSpentLow = 0.0f;    // quietest moment since then
static int sOctave = 0;           // how many octaves the player's voice is away from the ocarina
static bool sOctaveKnown = false;

static int WantedDevice() {
    return CVarGetInteger(CVAR_SETTING("RemixOcarinaMic.Device"), 0);
}

// MIDI numbers of the ocarina notes: D4, F4, A4, B4, D5
static const float kNoteMidi[5] = { 62.0f, 65.0f, 69.0f, 71.0f, 74.0f };

static const int kWindow = 2048;

// Times in milliseconds. A note must be steady to count (a slide from one note to another must not add notes), and
// no note is held for long: with speakers the microphone hears the game's own ocarina, which would never let go.
static const Uint32 kAttackMs = 55;
static const Uint32 kChangeMs = 85;
static const Uint32 kReleaseMs = 80;
static const Uint32 kMaxHoldMs = 900;

static bool Enabled() {
    return CVarGetInteger(CVAR_SETTING("RemixOcarinaMic.Enabled"), 0) != 0;
}

static void ResetDetection() {
    sNote = sHeard = sCandidate = sSpent = -1;
    sRecentCount = 0;
    sQuietSince = 0;
    sPeak = 0.0f;
    sOctaveKnown = false;
    sLevel = -1.0f;
    sVolume = 0.0f;
}

static void CloseDevice() {
    if (sDevice != 0) {
        SDL_CloseAudioDevice(sDevice);
        sDevice = 0;
    }
    sSamples.clear();
    ResetDetection();
    sStatus = 0;
}

static void OpenDevice() {
    if (sDevice != 0) {
        return;
    }
    // After a failure, try again every couple of seconds instead of every frame
    if (SDL_GetTicks() < sNextOpenTry) {
        return;
    }
    sNextOpenTry = SDL_GetTicks() + 2000;
    if (!SDL_WasInit(SDL_INIT_AUDIO) && SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
        return;
    }
    SDL_AudioSpec want;
    SDL_AudioSpec have;
    SDL_zero(want);
    SDL_zero(have);
    want.freq = 44100;
    want.format = AUDIO_F32SYS;
    want.channels = 1;
    want.samples = 1024;
    want.callback = nullptr; // queue mode, read with SDL_DequeueAudio
    // No changes allowed: SDL converts whatever the microphone gives into mono float at 44.1 kHz for us
    const int wanted = WantedDevice();
    const char* deviceName = nullptr;
    if (wanted > 0 && wanted <= SDL_GetNumAudioDevices(1)) {
        deviceName = SDL_GetAudioDeviceName(wanted - 1, 1);
    }
    sDevice = SDL_OpenAudioDevice(deviceName, 1, &want, &have, 0);
    sOpenedDevice = wanted;
    if (sDevice == 0) {
        sStatus = 1;
        return;
    }
    if (have.format != AUDIO_F32SYS || have.channels != 1) {
        // Not the format asked for, and nothing here knows how to read another one
        SDL_CloseAudioDevice(sDevice);
        sDevice = 0;
        sStatus = 1;
        return;
    }
    sSampleRate = have.freq;
    sStatus = 2;
    SDL_PauseAudioDevice(sDevice, 0);
}

// Normalized autocorrelation pitch detector. Returns the frequency in Hz or 0 when there is no clear pitch.
static float DetectPitch(const float* x, int n, int rate) {
    const int minLag = std::max(2, rate / 2600); // about 2600 Hz, whistling goes high
    const int maxLag = std::min(n / 2, rate / 85); // about 85 Hz, a low hum
    if (maxLag <= minLag) {
        return 0.0f;
    }

    const int len = n - maxLag;
    std::vector<float> nsdf(maxLag + 1, 0.0f);
    for (int lag = 1; lag <= maxLag; lag++) {
        double acf = 0.0;
        double energy = 0.0;
        for (int i = 0; i < len; i++) {
            acf += static_cast<double>(x[i]) * x[i + lag];
            energy += static_cast<double>(x[i]) * x[i] + static_cast<double>(x[i + lag]) * x[i + lag];
        }
        nsdf[lag] = energy > 1e-9 ? static_cast<float>(2.0 * acf / energy) : 0.0f;
    }

    // Local maxima after the curve first goes below zero; take the first one close to the best one
    float best = 0.0f;
    std::vector<int> peaks;
    bool wasNegative = false;
    for (int lag = 2; lag < maxLag; lag++) {
        if (nsdf[lag] < 0.0f) {
            wasNegative = true;
        }
        if (wasNegative && lag >= minLag && nsdf[lag] > nsdf[lag - 1] && nsdf[lag] >= nsdf[lag + 1] && nsdf[lag] > 0.3f) {
            peaks.push_back(lag);
            best = std::max(best, nsdf[lag]);
        }
    }
    if (peaks.empty() || best < 0.8f) { // voices and whistles are very regular, noise is not
        return 0.0f;
    }
    int chosen = peaks[0];
    for (int lag : peaks) {
        if (nsdf[lag] >= 0.85f * best) {
            chosen = lag;
            break;
        }
    }

    // Parabolic interpolation for a finer lag
    float lagF = static_cast<float>(chosen);
    float a = nsdf[chosen - 1];
    float b = nsdf[chosen];
    float c = nsdf[chosen + 1];
    float denom = a - 2.0f * b + c;
    if (std::fabs(denom) > 1e-6f) {
        lagF += 0.5f * (a - c) / denom;
    }
    return static_cast<float>(rate) / lagF;
}

// Which of the five notes a pitch is, or -1. Any octave counts, so a low or a high voice works. Both ends of the
// ocarina are a D, so for that one the octave of the notes heard before says which D it is.
static int PitchToNote(float midi, int current) {
    static const int kClasses[4] = { 2, 5, 9, 11 }; // D F A B
    const float pitchClass = std::fmod(midi, 12.0f);
    int best = -1;
    float bestDist = 1.45f;
    for (int i = 0; i < 4; i++) {
        float dist = std::fabs(pitchClass - kClasses[i]);
        dist = std::min(dist, 12.0f - dist);
        // The note already sounding is a little sticky, so a wobbly voice does not flip between two
        const bool isCurrent = current >= 0 && (current % 4) == i;
        if (isCurrent) {
            dist -= 0.3f;
        }
        if (dist < bestDist) {
            bestDist = dist;
            best = i;
        }
    }
    if (best < 0) {
        return -1;
    }
    if (best > 0) {
        return best; // F, A and B are only there once
    }
    const float shifted = sOctaveKnown ? midi - 12.0f * sOctave : midi;
    return shifted >= 68.0f ? 4 : 0;
}

static void LearnOctave(float midi, int note) {
    sOctave = static_cast<int>(std::lround((midi - kNoteMidi[note]) / 12.0f));
    sOctaveKnown = true;
}

// Turns what was heard in this window into the note the game sees
static void Follow(float rms, float midi, Uint32 now) {
    const int sensitivity = std::clamp<int>(CVarGetInteger(CVAR_SETTING("RemixOcarinaMic.Sensitivity"), 5), 1, 10);
    const float minimum = 0.006f * std::pow(1.4f, static_cast<float>(5 - sensitivity));
    // The noise of the room sets how loud a sound must be to count
    if (rms < sNoiseFloor) {
        sNoiseFloor += (rms - sNoiseFloor) * 0.3f;
    } else if (midi < 0.0f) {
        sNoiseFloor += (rms - sNoiseFloor) * 0.01f;
    }
    const float gate = std::clamp(sNoiseFloor * 2.5f, minimum, 0.08f);
    sGate = std::min(1.0f, gate * 8.0f);

    if (rms > gate) {
        sLastSoundTicks = now;
    }

    // Median of the last readings
    float steady = -1.0f;
    if (rms > gate && midi >= 0.0f) {
        if (sRecentCount == 5) {
            std::copy(sRecent + 1, sRecent + 5, sRecent);
            sRecentCount--;
        }
        sRecent[sRecentCount++] = midi;
        float sorted[5];
        std::copy(sRecent, sRecent + sRecentCount, sorted);
        std::sort(sorted, sorted + sRecentCount);
        if (sRecentCount >= 3 && std::fabs(midi - sorted[sRecentCount / 2]) < 0.8f) {
            steady = sorted[sRecentCount / 2];
        }
    } else {
        sRecentCount = 0;
    }

    sHeard = steady >= 0.0f ? PitchToNote(steady, sNote) : -1;
    sLevel = sHeard >= 0 ? static_cast<float>(sHeard) : -1.0f;

    // A released note is ready again after a dip and a new attack, or once silent
    if (sSpent >= 0) {
        sSpentLow = std::min(sSpentLow, rms);
        if (rms <= gate || (rms > sSpentLow * 1.6f && sSpentLow < sPeak * 0.6f)) {
            sSpent = -1;
        }
    }

    if (sNote >= 0) {
        sPeak = std::max(sPeak, rms);
        // Let go on silence, or when the sound drops far below the note (the player stopped, only the echo is left)
        const bool quiet = rms <= gate || rms < sPeak * 0.35f;
        if (!quiet) {
            sQuietSince = 0;
        } else if (sQuietSince == 0) {
            sQuietSince = now;
        }
        if ((sQuietSince != 0 && now - sQuietSince >= kReleaseMs) || now - sHeldSince >= kMaxHoldMs) {
            sSpent = sNote;
            sSpentLow = rms;
            sNote = -1;
            sCandidate = -1;
            return;
        }
    }

    if (sHeard < 0 || sHeard == sNote || sHeard == sSpent) {
        sCandidate = -1;
        return;
    }
    if (sHeard != sCandidate) {
        sCandidate = sHeard;
        sCandidateSince = now;
    }
    if (now - sCandidateSince >= (sNote < 0 ? kAttackMs : kChangeMs)) {
        sNote = sCandidate;
        sHeldSince = now;
        sQuietSince = 0;
        sPeak = rms;
        sSpent = -1;
        sCandidate = -1;
        LearnOctave(steady, sNote);
    }
}

extern "C" void RemixOcarinaMic_Update(int ocarinaOut) {
    if (!ocarinaOut || !Enabled()) {
        if (sDevice != 0) {
            CloseDevice();
        }
        return;
    }

    // The player picked another microphone: close this one, the next call opens the new one
    if (sDevice != 0 && sOpenedDevice != WantedDevice()) {
        CloseDevice();
        sNextOpenTry = 0;
    }
    OpenDevice();
    if (sDevice == 0) {
        sStatus = 1;
        return;
    }

    // Take what the microphone heard since the last frame
    Uint32 queued = SDL_GetQueuedAudioSize(sDevice);
    if (queued < sizeof(float) * 256) {
        return; // not enough new sound to say anything new
    }
    size_t count = queued / sizeof(float);
    std::vector<float> chunk(count);
    SDL_DequeueAudio(sDevice, chunk.data(), static_cast<Uint32>(count * sizeof(float)));
    sSamples.insert(sSamples.end(), chunk.begin(), chunk.end());
    if (sSamples.size() > static_cast<size_t>(kWindow)) {
        sSamples.erase(sSamples.begin(), sSamples.end() - kWindow);
    }
    if (sSamples.size() < static_cast<size_t>(kWindow)) {
        return;
    }

    // Without the constant offset some microphones add
    double mean = 0.0;
    for (float s : sSamples) {
        mean += s;
    }
    mean /= sSamples.size();
    std::vector<float> window(sSamples.size());
    double sum = 0.0;
    for (size_t i = 0; i < window.size(); i++) {
        window[i] = sSamples[i] - static_cast<float>(mean);
        sum += static_cast<double>(window[i]) * window[i];
    }
    const float rms = static_cast<float>(std::sqrt(sum / window.size()));
    sVolume = std::min(1.0f, rms * 8.0f);

    float midi = -1.0f;
    if (rms > 0.0015f) {
        const float freq = DetectPitch(window.data(), kWindow, sSampleRate);
        if (freq > 80.0f && freq < 2700.0f) {
            midi = 69.0f + 12.0f * std::log2(freq / 440.0f);
        }
    }

    const Uint32 now = SDL_GetTicks();
    Follow(rms, midi, now);
    sStatus = (sLastSoundTicks != 0 && now - sLastSoundTicks < 400) ? 3 : 2;
}

extern "C" int RemixOcarinaMic_IsListening(void) {
    return (sDevice != 0 && Enabled()) ? 1 : 0;
}

extern "C" int RemixOcarinaMic_GetStatus(void) {
    return sStatus;
}

extern "C" int RemixOcarinaMic_GetNote(void) {
    return sNote;
}

extern "C" int RemixOcarinaMic_GetHeardNote(void) {
    return sNote >= 0 ? sNote : sHeard;
}

extern "C" float RemixOcarinaMic_GetGate(void) {
    return sGate;
}

extern "C" float RemixOcarinaMic_GetPitchLevel(void) {
    return sLevel;
}

extern "C" float RemixOcarinaMic_GetVolume(void) {
    return sVolume;
}

extern "C" int RemixOcarinaMic_GetDeviceCount(void) {
    if (!SDL_WasInit(SDL_INIT_AUDIO) && SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
        return 0;
    }
    return std::max(0, SDL_GetNumAudioDevices(1));
}

extern "C" const char* RemixOcarinaMic_GetDeviceName(int index) {
    const char* name = SDL_GetAudioDeviceName(index, 1);
    return name != nullptr ? name : "Unknown microphone";
}
