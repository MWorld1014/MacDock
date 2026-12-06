#pragma once
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>
#include <algorithm>

namespace promo_audio {

static constexpr double PI = 3.14159265358979323846;
static constexpr int SR = 48000;

struct SfxEvent {
    enum Type { Click, Whoosh, Chime, Impact, Pop, Sparkle };
    double timeSec;
    Type type;
    float gain;
};

inline double midiToHz(double m) {
    return 440.0 * std::pow(2.0, (m - 69.0) / 12.0);
}

inline uint32_t xorshift32(uint32_t& state) {
    uint32_t x = state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    state = x;
    return x;
}

inline float randNoise(uint32_t& rng) {
    return (static_cast<float>(xorshift32(rng) & 0xFFFF) / 32768.0f) - 1.0f;
}

struct OnePoleLP {
    float z = 0.0f;
    float process(float in, float cutoffHz) {
        float rc = 1.0f / (2.0f * static_cast<float>(PI) * std::max(20.0f, std::min(cutoffHz, 20000.0f)));
        float dt = 1.0f / static_cast<float>(SR);
        float a = dt / (rc + dt);
        z += a * (in - z);
        return z;
    }
};

// Lush Concert-Hall Stereo Reverb (6-comb + 2-allpass warm hall)
struct StereoReverb {
    struct Comb {
        std::vector<float> buf;
        size_t idx = 0;
        float fb = 0.84f;
        float damp = 0.36f;
        float store = 0.0f;
        void init(size_t len, float feedback, float damping) {
            buf.assign(len, 0.0f);
            idx = 0;
            fb = feedback;
            damp = damping;
            store = 0.0f;
        }
        float process(float in) {
            float out = buf[idx];
            store = out * (1.0f - damp) + store * damp;
            buf[idx] = in + store * fb;
            if (++idx >= buf.size()) idx = 0;
            return out;
        }
    };
    struct Allpass {
        std::vector<float> buf;
        size_t idx = 0;
        void init(size_t len) { buf.assign(len, 0.0f); idx = 0; }
        float process(float in) {
            float bufout = buf[idx];
            float out = -in + bufout;
            buf[idx] = in + bufout * 0.5f;
            if (++idx >= buf.size()) idx = 0;
            return out;
        }
    };

    Comb combL[6], combR[6];
    Allpass apL[2], apR[2];

    StereoReverb() {
        const size_t lens[6] = { 1687, 1831, 1993, 2137, 2293, 2441 };
        for (int i = 0; i < 6; ++i) {
            combL[i].init(lens[i], 0.83f, 0.38f);
            combR[i].init(lens[i] + 43, 0.83f, 0.38f);
        }
        apL[0].init(263); apL[1].init(619);
        apR[0].init(293); apR[1].init(653);
    }

    void process(float inL, float inR, float& outL, float& outR) {
        float sL = 0.0f, sR = 0.0f;
        float mL = inL * 0.75f + inR * 0.25f;
        float mR = inR * 0.75f + inL * 0.25f;
        for (int i = 0; i < 6; ++i) {
            sL += combL[i].process(mL);
            sR += combR[i].process(mR);
        }
        sL *= 0.18f; sR *= 0.18f;
        outL = apL[1].process(apL[0].process(sL));
        outR = apR[1].process(apR[0].process(sR));
    }
};

// Warm Intimate Felt Piano Note (Apple Cupertino Film Score Signature Tone)
inline void addFeltPianoNote(std::vector<float>& dryL, std::vector<float>& dryR,
                             std::vector<float>& revL, std::vector<float>& revR,
                             double startSec, double durSec, int midi, float velocity, float pan) {
    const int total = static_cast<int>(dryL.size());
    const int s0 = static_cast<int>(std::round(startSec * SR));
    const int nSamp = static_cast<int>(std::round(durSec * SR));
    const double f0 = midiToHz(midi);
    uint32_t rng = static_cast<uint32_t>((s0 + 17) * 2246822519u + midi * 3266489917u);
    if (rng == 0) rng = 1234567u;

    OnePoleLP feltLp, hammerLp;
    const float baseCut = static_cast<float>(std::min(5200.0, f0 * (3.6 + 3.2 * velocity)));
    const double partialGain[6] = { 1.00, 0.44, 0.20, 0.09, 0.04, 0.02 };

    for (int i = 0; i < nSamp; ++i) {
        int p = s0 + i;
        if (p < 0 || p >= total) continue;
        double t = static_cast<double>(i) / SR;

        // Soft felt-hammer attack (6ms) + natural dual-stage piano soundboard decay
        double att = 1.0 - std::exp(-t / 0.0055);
        double dec = 0.68 * std::exp(-t * 1.15) + 0.32 * std::exp(-t * 0.38);
        double rel = (t > durSec - 0.18) ? std::max(0.0, (durSec - t) / 0.18) : 1.0;
        double env = att * dec * rel;

        // Subtle piano string inharmonicity + warm unison chorus pair
        double sum = 0.0;
        for (int k = 1; k <= 6; ++k) {
            double fk = f0 * k * std::sqrt(1.0 + 0.00028 * k * k);
            if (fk > 13500.0) break;
            double pDecay = std::exp(-t * (0.75 * (k - 1)));
            double phA = 2.0 * PI * fk * t;
            double phB = 2.0 * PI * (fk * 1.0007) * t + 0.35 * k;
            sum += (std::sin(phA) * 0.58 + std::sin(phB) * 0.42) * partialGain[k - 1] * pDecay;
        }

        // Delicate felt hammer wooden thump during first 24ms
        float hammer = 0.0f;
        if (t < 0.028) {
            float n = hammerLp.process(randNoise(rng), 420.0f);
            hammer = n * static_cast<float>(std::exp(-t * 145.0) * 0.14 * velocity);
        }

        float cutoff = baseCut * static_cast<float>(0.52 + 0.48 * std::exp(-t * 2.2));
        float sig = feltLp.process(static_cast<float>(sum * env * velocity * 0.115) + hammer, cutoff);

        float gL = std::cos(pan * static_cast<float>(PI) * 0.5f);
        float gR = std::sin(pan * static_cast<float>(PI) * 0.5f);
        dryL[p] += sig * gL;
        dryR[p] += sig * gR;
        revL[p] += sig * (0.58f * gR + 0.25f * gL);
        revR[p] += sig * (0.58f * gL + 0.25f * gR);
    }
}

// Velvet Studio Cello & Viola Ensemble Pad
inline void addWarmStringVoice(std::vector<float>& dryL, std::vector<float>& dryR,
                               std::vector<float>& revL, std::vector<float>& revR,
                               double startSec, double durSec, int midi, float gain, float pan) {
    const int total = static_cast<int>(dryL.size());
    const int s0 = static_cast<int>(std::round(startSec * SR));
    const int nSamp = static_cast<int>(std::round(durSec * SR));
    const double f0 = midiToHz(midi);
    OnePoleLP bowLp;

    double ph1 = 0.0, ph2 = 1.1, ph3 = 2.4;
    for (int i = 0; i < nSamp; ++i) {
        int p = s0 + i;
        if (p < 0 || p >= total) continue;
        double t = static_cast<double>(i) / SR;

        // Expressive slow bow swell + gentle vibrato
        double uIn = std::min(1.0, t / 0.65);
        double uOut = (t > durSec - 0.75) ? std::max(0.0, (durSec - t) / 0.75) : 1.0;
        double swell = (uIn * uIn * (3.0 - 2.0 * uIn)) * (uOut * uOut * (3.0 - 2.0 * uOut));

        double vib = 1.0 + 0.0022 * std::sin(2.0 * PI * 4.8 * t) * std::min(1.0, t / 0.8);
        ph1 += 2.0 * PI * (f0 * vib) / SR;
        ph2 += 2.0 * PI * (f0 * 1.0038 * vib) / SR;
        ph3 += 2.0 * PI * (f0 * 0.9964 * vib) / SR;

        // Rich warm bowed string waveform (softened saw-like odd/even harmonics)
        auto softBow = [](double ph) -> double {
            return std::sin(ph) * 0.66 + std::sin(2.0 * ph) * 0.22 + std::sin(3.0 * ph) * 0.09 + std::sin(4.0 * ph) * 0.03;
        };
        float raw = static_cast<float>((softBow(ph1) + softBow(ph2) + softBow(ph3)) * (1.0 / 3.0) * swell * gain);
        float warm = bowLp.process(raw, static_cast<float>(950.0 + 750.0 * swell));

        float gL = std::cos(pan * static_cast<float>(PI) * 0.5f);
        float gR = std::sin(pan * static_cast<float>(PI) * 0.5f);
        dryL[p] += warm * gL * 0.72f;
        dryR[p] += warm * gR * 0.72f;
        revL[p] += warm * gL * 0.82f;
        revR[p] += warm * gR * 0.82f;
    }
}

inline void addSfx(std::vector<float>& L, std::vector<float>& R, const SfxEvent& ev) {
    int startIdx = static_cast<int>(std::round((ev.timeSec - 0.014) * SR));
    int total = static_cast<int>(L.size());
    uint32_t rng = static_cast<uint32_t>(startIdx * 2654435761u + 54321u);
    if (rng == 0) rng = 98765u;

    if (ev.type == SfxEvent::Click) {
        // Subtle Apple Force-Touch Taptic micro-tap (~32ms)
        int len = static_cast<int>(0.032 * SR);
        for (int i = 0; i < len; ++i) {
            int p = startIdx + i;
            if (p < 0 || p >= total) continue;
            double t = static_cast<double>(i) / SR;
            double env = std::exp(-t * 185.0);
            double freq = 920.0 * std::exp(-t * 55.0) + 290.0;
            float s = static_cast<float>(std::sin(2.0 * PI * freq * t) * env) * ev.gain * 0.75f;
            L[p] += s * 0.96f;
            R[p] += s * 1.04f;
        }
    } else if (ev.type == SfxEvent::Pop) {
        // Warm wooden/glass dock settle (~80ms)
        int len = static_cast<int>(0.080 * SR);
        double phase = 0.0;
        for (int i = 0; i < len; ++i) {
            int p = startIdx + i;
            if (p < 0 || p >= total) continue;
            double t = static_cast<double>(i) / SR;
            double env = std::sin(std::min(1.0, t / 0.005) * PI * 0.5) * std::exp(-t * 44.0);
            double freq = 220.0 + 340.0 * std::exp(-t * 32.0);
            phase += 2.0 * PI * freq / SR;
            float s = static_cast<float>(std::sin(phase) * env) * ev.gain * 0.80f;
            L[p] += s;
            R[p] += s;
        }
    } else if (ev.type == SfxEvent::Whoosh) {
        // Whisper-quiet aerodynamic silk breath (~0.52s)
        int len = static_cast<int>(0.52 * SR);
        OnePoleLP lp1, lp2;
        for (int i = 0; i < len; ++i) {
            int p = startIdx + i;
            if (p < 0 || p >= total) continue;
            double u = static_cast<double>(i) / len;
            double env = std::pow(std::sin(u * PI), 1.5);
            float n = randNoise(rng);
            float air = lp1.process(n, static_cast<float>(380.0 + 2400.0 * std::sin(u * PI))) -
                        lp2.process(n, static_cast<float>(180.0 + 420.0 * u));
            float s = air * static_cast<float>(env) * ev.gain * 0.72f;
            float pan = static_cast<float>(0.5 + 0.25 * std::cos(u * PI));
            L[p] += s * (1.0f - pan * 0.4f);
            R[p] += s * (0.6f + pan * 0.4f);
        }
    } else if (ev.type == SfxEvent::Chime) {
        // Warm macOS Sonoma glass notification chord (A5 -> E6 -> F#6)
        const double notes[3] = { midiToHz(81), midiToHz(88), midiToHz(90) };
        const double offsets[3] = { 0.0, 0.065, 0.130 };
        for (int k = 0; k < 3; ++k) {
            int nStart = startIdx + static_cast<int>(offsets[k] * SR);
            int len = static_cast<int>(0.72 * SR);
            double f = notes[k];
            for (int i = 0; i < len; ++i) {
                int p = nStart + i;
                if (p < 0 || p >= total) continue;
                double t = static_cast<double>(i) / SR;
                double env = std::min(1.0, t / 0.006) * std::exp(-t * 5.8);
                float s = static_cast<float>((std::sin(2.0 * PI * f * t) * 0.76 +
                                              std::sin(2.0 * PI * f * 2.0 * t) * 0.16 * std::exp(-t * 12.0)) * env) * ev.gain * 0.65f;
                L[p] += s * (0.88f + 0.08f * k);
                R[p] += s * (1.08f - 0.08f * k);
            }
        }
    } else if (ev.type == SfxEvent::Impact) {
        // Deep warm cinema sub-bloom (~1.1s)
        int len = static_cast<int>(1.10 * SR);
        double phase = 0.0;
        for (int i = 0; i < len; ++i) {
            int p = startIdx + i;
            if (p < 0 || p >= total) continue;
            double t = static_cast<double>(i) / SR;
            double env = std::min(1.0, t / 0.012) * std::exp(-t * 3.1);
            double freq = 38.0 + 64.0 * std::exp(-t * 18.0);
            phase += 2.0 * PI * freq / SR;
            float s = static_cast<float>(std::sin(phase) * env) * ev.gain * 0.78f;
            L[p] += s;
            R[p] += s;
        }
    } else if (ev.type == SfxEvent::Sparkle) {
        // Soft sunlit harmonic shimmer (D6 + A6)
        int len = static_cast<int>(0.36 * SR);
        const double f1 = midiToHz(86), f2 = midiToHz(93);
        for (int i = 0; i < len; ++i) {
            int p = startIdx + i;
            if (p < 0 || p >= total) continue;
            double t = static_cast<double>(i) / SR;
            double env = std::min(1.0, t / 0.020) * std::exp(-t * 8.5);
            float s = static_cast<float>((std::sin(2.0 * PI * f1 * t) * 0.55 +
                                          std::sin(2.0 * PI * f2 * t) * 0.45) * env) * ev.gain * 0.52f;
            L[p] += s * 0.92f;
            R[p] += s * 1.08f;
        }
    }
}

// =========================================================================
// Apple Cupertino Daylight Cinema Soundtrack Generator
// Style: 92 BPM Intimate Felt Piano + Warm Cello Swell + Organic Neo-Soul Pocket
// Key: D Major / Lydian (Dmaj9 -> Bm11 -> Gmaj9 -> A13sus4 -> Dmaj9 Finale)
// =========================================================================
inline bool generateSoundtrackWav(
    const std::string& wavPath,
    double durationSec,
    double dropSilenceStart,
    double peakRevealTime,
    double outroCalmTime,
    const std::vector<SfxEvent>& sfxEvents)
{
    (void)dropSilenceStart;
    (void)peakRevealTime;
    const int totalSamples = static_cast<int>(std::ceil(durationSec * SR));
    std::vector<float> dryL(totalSamples, 0.0f), dryR(totalSamples, 0.0f);
    std::vector<float> revInL(totalSamples, 0.0f), revInR(totalSamples, 0.0f);
    std::vector<float> sfxL(totalSamples, 0.0f), sfxR(totalSamples, 0.0f);

    const double bpm = 92.0;
    const double beatSec = 60.0 / bpm;     // ~0.6522s per beat
    const double barSec  = beatSec * 4.0;  // ~2.6087s per bar
    const int totalBars  = static_cast<int>(std::ceil(durationSec / barSec)) + 1;

    // Warm Cupertino Cinema Voicings:
    // Bar 0: Dmaj9   (D3, A3,E4,F#4,A4,C#5)
    // Bar 1: Bm11    (B2, F#3,A3,D4,E4,F#4)
    // Bar 2: Gmaj9   (G2, D3,A3,B3,D4,F#4)
    // Bar 3: A13sus4 (A2, E3,G3,B3,D4,F#4)
    const int chordVoicings[4][5] = {
        { 57, 64, 66, 69, 73 }, // A3, E4, F#4, A4, C#5
        { 54, 57, 62, 64, 66 }, // F#3, A3, D4, E4, F#4
        { 50, 57, 59, 62, 66 }, // D3, A3, B3, D4, F#4
        { 52, 55, 59, 62, 66 }  // E3, G3, B3, D4, F#4
    };
    const int bassRoots[4]  = { 38, 35, 43, 45 }; // D2, B1, G2, A2
    const int celloNotes[4] = { 50, 47, 55, 57 }; // D3, B2, G3, A3

    // Lyrical upper-register felt-piano melody motifs (beat offset within bar, midi, vel)
    struct MotifNote { double beatOff; int midi; float vel; double durBeats; };
    const MotifNote barMotifs[4][4] = {
        { { 0.5, 74, 0.68f, 1.5 }, { 1.5, 76, 0.62f, 1.2 }, { 2.5, 78, 0.74f, 1.8 }, { 3.5, 73, 0.56f, 1.2 } },
        { { 0.5, 74, 0.64f, 1.5 }, { 2.0, 69, 0.60f, 1.5 }, { 3.0, 71, 0.66f, 1.4 }, { 3.5, 74, 0.58f, 1.2 } },
        { { 0.5, 71, 0.68f, 1.5 }, { 1.5, 74, 0.65f, 1.4 }, { 2.5, 78, 0.76f, 1.8 }, { 3.5, 81, 0.70f, 1.6 } },
        { { 0.5, 76, 0.68f, 1.6 }, { 2.0, 74, 0.64f, 1.5 }, { 3.0, 73, 0.62f, 1.5 }, { -1.0, 0, 0.0f, 0.0 } }
    };

    for (int bar = 0; bar < totalBars; ++bar) {
        double tBar = bar * barSec;
        if (tBar >= durationSec - 0.3) break;
        int cIdx = bar % 4;
        bool isOutro = (tBar >= outroCalmTime - 0.25);

        if (isOutro) {
            // Radiant resolving Dmaj9(add6) chord sustained cleanly to the end
            const int finChord[6] = { 50, 57, 62, 66, 73, 74 }; // D3 A3 D4 F#4 C#5 D5
            double rem = std::max(1.2, durationSec - tBar);
            for (int k = 0; k < 6; ++k) {
                float pan = 0.28f + 0.44f * (k / 5.0f);
                addFeltPianoNote(dryL, dryR, revInL, revInR, tBar + k * 0.042, rem, finChord[k], 0.72f, pan);
            }
            addWarmStringVoice(dryL, dryR, revInL, revInR, tBar, rem, 50, 0.055f, 0.42f);
            addWarmStringVoice(dryL, dryR, revInL, revInR, tBar, rem, 66, 0.040f, 0.58f);
            break;
        }

        // 1. Rolled Felt Piano Chord on Beat 1 (humanized 34ms upward harp-like roll)
        for (int k = 0; k < 5; ++k) {
            float pan = 0.30f + 0.40f * (static_cast<float>(k) / 4.0f);
            float vel = 0.62f + 0.05f * k;
            addFeltPianoNote(dryL, dryR, revInL, revInR, tBar + k * 0.034, barSec * 1.05,
                             chordVoicings[cIdx][k], vel, pan);
        }
        // Gentle secondary inner-chord pulse on Beat 2.5
        if (bar >= 1) {
            addFeltPianoNote(dryL, dryR, revInL, revInR, tBar + beatSec * 2.5, beatSec * 1.6,
                             chordVoicings[cIdx][1], 0.46f, 0.38f);
            addFeltPianoNote(dryL, dryR, revInL, revInR, tBar + beatSec * 2.5 + 0.022, beatSec * 1.6,
                             chordVoicings[cIdx][3], 0.50f, 0.62f);
        }

        // 2. Expressive Right-Hand Coastal Felt-Piano Melody
        for (int m = 0; m < 4; ++m) {
            const auto& mn = barMotifs[cIdx][m];
            if (mn.beatOff < 0.0) continue;
            double tm = tBar + mn.beatOff * beatSec;
            if (tm < durationSec - 0.5) {
                float pan = 0.54f + 0.14f * std::sin(m * 1.7f + bar);
                addFeltPianoNote(dryL, dryR, revInL, revInR, tm, mn.durBeats * beatSec, mn.midi, mn.vel, pan);
            }
        }

        // 3. Warm Studio Cello & Viola Pad Swell
        float strGain = (bar == 0) ? 0.038f : 0.052f;
        addWarmStringVoice(dryL, dryR, revInL, revInR, tBar, barSec + 0.25, celloNotes[cIdx], strGain, 0.36f);
        addWarmStringVoice(dryL, dryR, revInL, revInR, tBar, barSec + 0.25, chordVoicings[cIdx][2], strGain * 0.68f, 0.64f);

        // 4. Warm Upright / Fretless Fingered Bass
        {
            const double bassHits[2] = { 0.0, 2.5 };
            const double bassLens[2] = { 2.35, 1.45 };
            for (int bh = 0; bh < 2; ++bh) {
                if (bar == 0 && bh == 1) continue;
                double tb = tBar + bassHits[bh] * beatSec;
                double durB = bassLens[bh] * beatSec;
                int s0 = static_cast<int>(tb * SR);
                int nS = static_cast<int>(durB * SR);
                double fb = midiToHz(bassRoots[cIdx]);
                OnePoleLP bassLp;
                for (int i = 0; i < nS; ++i) {
                    int p = s0 + i;
                    if (p < 0 || p >= totalSamples) continue;
                    double tl = static_cast<double>(i) / SR;
                    double env = std::min(1.0, tl / 0.022) * std::exp(-tl * 1.15);
                    if (tl > durB - 0.08) env *= std::max(0.0, (durB - tl) / 0.08);
                    float raw = static_cast<float>((std::sin(2.0 * PI * fb * tl) * 0.82 +
                                                    std::sin(4.0 * PI * fb * tl) * 0.18) * env * 0.165);
                    float warm = bassLp.process(raw, 240.0f);
                    dryL[p] += warm;
                    dryR[p] += warm;
                }
            }
        }
    }

    // 5. Organic Neo-Soul Studio Pocket Groove (enters gently at Bar 2 = ~5.2s, zero EDM 4-on-floor!)
    uint32_t rng = 0x7E3A91C5u;
    for (int bar = 2; bar < totalBars; ++bar) {
        double tBar = bar * barSec;
        if (tBar >= outroCalmTime - 0.25) break;

        // Warm muted acoustic kick on Beat 0.0 and Beat 2.5 (relaxed neo-soul pocket)
        for (double kb : { 0.0, 2.5 }) {
            double tk = tBar + kb * beatSec;
            if (tk >= outroCalmTime) continue;
            int s0 = static_cast<int>(tk * SR);
            int len = static_cast<int>(0.16 * SR);
            double ph = 0.0;
            for (int i = 0; i < len; ++i) {
                int p = s0 + i;
                if (p < 0 || p >= totalSamples) continue;
                double tl = static_cast<double>(i) / SR;
                double fk = 48.0 + 78.0 * std::exp(-tl * 48.0);
                ph += 2.0 * PI * fk / SR;
                double env = std::min(1.0, tl / 0.003) * std::exp(-tl * 19.0);
                float s = static_cast<float>(std::sin(ph) * env) * 0.22f;
                dryL[p] += s;
                dryR[p] += s;
            }
        }

        // Crisp warm wooden cross-stick rim on Beats 1.0 and 3.0
        for (double rb : { 1.0, 3.0 }) {
            double tr = tBar + rb * beatSec;
            if (tr >= outroCalmTime) continue;
            int s0 = static_cast<int>(tr * SR);
            int len = static_cast<int>(0.065 * SR);
            OnePoleLP lp1, lp2;
            for (int i = 0; i < len; ++i) {
                int p = s0 + i;
                if (p < 0 || p >= totalSamples) continue;
                double tl = static_cast<double>(i) / SR;
                float n = randNoise(rng);
                float bp = lp1.process(n, 3200.0f) - lp2.process(n, 950.0f);
                float wood = static_cast<float>(std::sin(2.0 * PI * 760.0 * tl) * std::exp(-tl * 165.0) * 0.55);
                float s = (bp * 0.85f + wood) * static_cast<float>(std::exp(-tl * 68.0)) * 0.12f;
                dryL[p] += s * 0.94f;
                dryR[p] += s * 1.06f;
                revInL[p] += s * 0.42f;
                revInR[p] += s * 0.42f;
            }
        }

        // Silky brushed studio shaker on 8th notes with swing
        for (int eighth = 0; eighth < 8; ++eighth) {
            double swing = (eighth % 2 == 1) ? 0.04 : 0.0;
            double ts = tBar + (eighth * 0.5 + swing) * beatSec;
            if (ts >= outroCalmTime) continue;
            int s0 = static_cast<int>(ts * SR);
            int len = static_cast<int>(0.042 * SR);
            OnePoleLP hp;
            float g = (eighth % 2 == 1) ? 0.048f : 0.028f;
            for (int i = 0; i < len; ++i) {
                int p = s0 + i;
                if (p < 0 || p >= totalSamples) continue;
                double tl = static_cast<double>(i) / SR;
                float n = randNoise(rng);
                float hi = n - hp.process(n, 6400.0f);
                float env = static_cast<float>(std::sin(std::min(1.0, tl / 0.008) * PI * 0.5) * std::exp(-tl * 88.0));
                float s = hi * env * g;
                dryL[p] += s * 1.06f;
                dryR[p] += s * 0.94f;
            }
        }
    }

    // 6. Frame-Synced Acoustic UI Foley
    for (const auto& ev : sfxEvents) {
        addSfx(sfxL, sfxR, ev);
    }

    // 7. Concert Hall Reverb Mix + Smooth Master Curve + Mastering Soft Clipper
    StereoReverb reverb;
    std::vector<float> mixL(totalSamples), mixR(totalSamples);
    double sumSq = 0.0;
    for (int i = 0; i < totalSamples; ++i) {
        double t = static_cast<double>(i) / SR;
        float rL = 0.0f, rR = 0.0f;
        reverb.process(revInL[i] + sfxL[i] * 0.20f, revInR[i] + sfxR[i] * 0.20f, rL, rR);

        float l = dryL[i] + rL * 0.48f + sfxL[i];
        float r = dryR[i] + rR * 0.48f + sfxR[i];

        double masterEnv = 1.0;
        if (t < 0.25) masterEnv = t / 0.25;
        if (t > durationSec - 1.6) masterEnv = std::max(0.0, (durationSec - t) / 1.6);
        masterEnv = masterEnv * masterEnv * (3.0 - 2.0 * masterEnv);

        l *= static_cast<float>(masterEnv);
        r *= static_cast<float>(masterEnv);
        mixL[i] = l;
        mixR[i] = r;
        sumSq += static_cast<double>(l) * l + static_cast<double>(r) * r;
    }

    double rms = std::sqrt(sumSq / std::max(1, totalSamples * 2));
    float normGain = (rms > 1e-6) ? static_cast<float>(0.20 / rms) : 1.0f;
    normGain = std::min(normGain, 2.8f);

    std::vector<int16_t> pcm(totalSamples * 2);
    for (int i = 0; i < totalSamples; ++i) {
        auto limit = [](float x) -> int16_t {
            float y = 0.90f * std::tanh(x / 0.90f);
            int v = static_cast<int>(std::round(y * 32767.0f));
            return static_cast<int16_t>(std::max(-32768, std::min(32767, v)));
        };
        pcm[i * 2 + 0] = limit(mixL[i] * normGain);
        pcm[i * 2 + 1] = limit(mixR[i] * normGain);
    }

    FILE* f = nullptr;
    fopen_s(&f, wavPath.c_str(), "wb");
    if (!f) return false;
    uint32_t dataBytes = static_cast<uint32_t>(pcm.size() * sizeof(int16_t));
    uint32_t riffSize = 36 + dataBytes;
    uint16_t audioFmt = 1, numCh = 2, bitsPerSample = 16;
    uint32_t sampleRate = SR;
    uint32_t byteRate = SR * numCh * (bitsPerSample / 8);
    uint16_t blockAlign = numCh * (bitsPerSample / 8);
    uint32_t fmtSize = 16;

    fwrite("RIFF", 1, 4, f);
    fwrite(&riffSize, 4, 1, f);
    fwrite("WAVEfmt ", 1, 8, f);
    fwrite(&fmtSize, 4, 1, f);
    fwrite(&audioFmt, 2, 1, f);
    fwrite(&numCh, 2, 1, f);
    fwrite(&sampleRate, 4, 1, f);
    fwrite(&byteRate, 4, 1, f);
    fwrite(&blockAlign, 2, 1, f);
    fwrite(&bitsPerSample, 2, 1, f);
    fwrite("data", 1, 4, f);
    fwrite(&dataBytes, 4, 1, f);
    fwrite(pcm.data(), 1, dataBytes, f);
    fclose(f);
    return true;
}

} // namespace promo_audio
