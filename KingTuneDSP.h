// =============================================================================
//  KING TUNE - core DSP (pure C++17, no JUCE, so it can be tested on its own)
//
//   1. YIN pitch detector on a ~12 kHz decimated copy of the input
//   2. Nearest-note snapping against a 12-bit scale mask (tiny hysteresis)
//   3. Period-synchronous two-tap pitch shifter (delay line + Hermite interp)
//
//  Everything is allocation-free in process(), ~0.5% of one CPU core.
// =============================================================================
#pragma once
#include <algorithm>
#include <cmath>
#include <vector>

namespace kt
{
constexpr float kPi = 3.14159265358979f;

inline float hermite (float ym1, float y0, float y1, float y2, float t) noexcept
{
    const float c1 = 0.5f * (y1 - ym1);
    const float c2 = ym1 - 2.5f * y0 + 2.0f * y1 - 0.5f * y2;
    const float c3 = 0.5f * (y2 - ym1) + 1.5f * (y0 - y1);
    return ((c3 * t + c2) * t + c1) * t + y0;
}

//==============================================================================
class PitchDetector
{
public:
    void prepare (double sampleRate)
    {
        decim  = sampleRate > 66000.0 ? 8 : 4;
        dsr    = (float) (sampleRate / decim);
        minLag = std::max (2, (int) (dsr / 1000.0f));            // 1 kHz ceiling
        maxLag = std::min (kMaxLag, (int) (dsr / 70.0f));        // 70 Hz floor
        reset();
    }

    void reset()
    {
        std::fill_n (ring, kRing, 0.0f);
        wr = cnt = hop = 0;
        acc = f0 = 0.0f;
    }

    // Feed one sample. Returns true when a fresh estimate is ready (every ~5 ms).
    bool push (float s) noexcept
    {
        acc += s;
        if (++cnt < decim) return false;
        ring[wr] = acc / (float) decim;
        wr = (wr + 1) & (kRing - 1);
        acc = 0.0f;
        cnt = 0;
        if (++hop < kHop) return false;
        hop = 0;
        detect();
        return true;
    }

    float pitch() const noexcept { return f0; }   // Hz, 0 = unvoiced

private:
    static constexpr int   kWin = 256, kHop = 64, kMaxLag = 200, kRing = 1024;
    static constexpr float kThresh = 0.2f;

    void detect() noexcept
    {
        const int H = kWin + maxLag;
        for (int i = 0; i < H; ++i)
            x[i] = ring[(wr + kRing - H + i) & (kRing - 1)];

        float e = 0.0f;
        for (int i = maxLag; i < H; ++i) e += x[i] * x[i];
        if (e < 1.0e-5f * (float) kWin) { f0 = 0.0f; return; }      // below ~ -50 dBFS

        // YIN: difference function + cumulative mean normalisation
        const float* cur = x + maxLag;
        float run = 0.0f;
        cmnd[0] = 1.0f;
        for (int tau = 1; tau <= maxLag; ++tau)
        {
            const float* lag = cur - tau;
            float d = 0.0f;
            for (int j = 0; j < kWin; ++j) { const float t = cur[j] - lag[j]; d += t * t; }
            run += d;
            cmnd[tau] = run > 1.0e-12f ? d * (float) tau / run : 1.0f;
        }

        int best = 0;
        for (int tau = minLag; tau < maxLag; ++tau)
            if (cmnd[tau] < kThresh)
            {
                while (tau + 1 < maxLag && cmnd[tau + 1] < cmnd[tau]) ++tau;
                best = tau;
                break;
            }

        if (best == 0) { f0 = 0.0f; return; }

        float refined = (float) best;                                 // parabolic refine
        const float s0 = cmnd[best - 1], s1 = cmnd[best], s2 = cmnd[best + 1];
        const float den = s0 + s2 - 2.0f * s1;
        if (std::fabs (den) > 1.0e-9f) refined += 0.5f * (s0 - s2) / den;
        f0 = dsr / refined;
    }

    int   decim = 4, minLag = 12, maxLag = 170, wr = 0, cnt = 0, hop = 0;
    float dsr = 12000.0f, acc = 0.0f, f0 = 0.0f;
    float ring[kRing] {}, x[kWin + kMaxLag] {}, cmnd[kMaxLag + 2] {};
};

//==============================================================================
// Two Hann-windowed taps half a window apart. Window = 2 pitch periods, so the
// taps are always an integer number of periods apart and add in phase.
class Shifter
{
public:
    void prepare()
    {
        bufL.assign (kSize, 0.0f);
        bufR.assign (kSize, 0.0f);
        wr = 0;
        phase = 0.0f;
    }

    void process (float inL, float inR, float ratio, float width, float v,
                  float& outL, float& outR) noexcept
    {
        bufL[(size_t) wr] = inL;
        bufR[(size_t) wr] = inR;

        float wetL = 0.0f, wetR = 0.0f, dryL = 0.0f, dryR = 0.0f;

        if (v > 0.001f)
        {
            const float g1 = 0.5f - 0.5f * std::cos (2.0f * kPi * phase);
            const float g2 = 1.0f - g1;
            const float p2 = phase >= 0.5f ? phase - 0.5f : phase + 0.5f;
            const float d1 = kMinDelay + phase * width;
            const float d2 = kMinDelay + p2 * width;
            wetL = g1 * tap (bufL, d1) + g2 * tap (bufL, d2);
            wetR = g1 * tap (bufR, d1) + g2 * tap (bufR, d2);
        }

        if (v < 0.999f)      // unvoiced (s, t, breaths): pass the dry signal at matching delay
        {
            const float dd = kMinDelay + 0.5f * width;
            dryL = tap (bufL, dd);
            dryR = tap (bufR, dd);
        }

        outL = v * wetL + (1.0f - v) * dryL;
        outR = v * wetR + (1.0f - v) * dryR;

        // cancel the pitch error a changing window width would otherwise cause
        const float dW = width - lastWidth;
        lastWidth = width;
        phase += ((1.0f - ratio) - 0.5f * dW) / width;
        phase -= std::floor (phase);
        wr = (wr + 1) & kMask;
    }

private:
    static constexpr int   kSize = 1 << 14, kMask = kSize - 1;
    static constexpr float kMinDelay = 3.0f;

    float tap (const std::vector<float>& b, float d) const noexcept
    {
        const int   di = (int) d;
        const float u  = 1.0f - (d - (float) di);
        const int   i1 = wr - di + kSize;
        return hermite (b[(size_t) ((i1 - 2) & kMask)], b[(size_t) ((i1 - 1) & kMask)],
                        b[(size_t) (i1 & kMask)],       b[(size_t) ((i1 + 1) & kMask)], u);
    }

    std::vector<float> bufL, bufR;
    int   wr = 0;
    float phase = 0.0f, lastWidth = 576.0f;
};

//==============================================================================
class KingTune
{
public:
    void prepare (double sampleRate)
    {
        sr = (float) sampleRate;
        det.prepare (sampleRate);
        shifter.prepare();
        widthCoeff  = 1.0f - std::exp (-1.0f / (0.010f * sr));
        voicedCoeff = 1.0f - std::exp (-1.0f / (0.008f * sr));
        reset();
        setParams (0.0f, 1.0f, 0xFFF);
    }

    void reset()
    {
        det.reset();
        shifter.prepare();
        width = widthTarget = 0.012f * sr;
        shiftNow = shiftTarget = voicedNow = 0.0f;
        unvoicedHops = 1000;
        voiced = false;
        lastNote = kNone;
        detMidi = tgtMidi = 0.0f;
    }

    // retuneMs: 0 = instant hard snap. amount: 0..1. mask: bit n = pitch class n allowed.
    void setParams (float retuneMs, float amount01, int mask) noexcept
    {
        amount = amount01;
        mask12 = mask & 0xFFF;
        shiftCoeff = retuneMs <= 0.05f ? 1.0f : 1.0f - std::exp (-1000.0f / (retuneMs * sr));
    }

    void process (float inL, float inR, float& outL, float& outR) noexcept
    {
        if (det.push (0.5f * (inL + inR)))
            onPitch();

        shiftNow  += shiftCoeff  * (shiftTarget - shiftNow);
        width     += widthCoeff  * (widthTarget - width);
        voicedNow += voicedCoeff * ((voiced ? 1.0f : 0.0f) - voicedNow);

        shifter.process (inL, inR, std::exp2 (shiftNow * (1.0f / 12.0f)), width, voicedNow, outL, outR);
    }

    // meters for the UI
    bool  isVoiced()  const noexcept { return voiced; }
    float targetMidi() const noexcept { return tgtMidi; }
    float shiftSemis() const noexcept { return shiftNow; }

private:
    static constexpr int kNone = -100000, kHold = 8;

    bool allowed (int n) const noexcept { return ((mask12 >> (((n % 12) + 12) % 12)) & 1) != 0; }

    float nearest (float m) noexcept
    {
        if (mask12 == 0) return m;
        const int base = (int) std::floor (m + 0.5f);
        int bestN = base;
        float bestD = 1.0e9f;
        for (int off = -7; off <= 7; ++off)
        {
            const int n = base + off;
            if (! allowed (n)) continue;
            const float d = std::fabs ((float) n - m);
            if (d < bestD) { bestD = d; bestN = n; }
        }
        if (lastNote != kNone && allowed (lastNote) && std::fabs ((float) lastNote - m) <= bestD + 0.15f)
            bestN = lastNote;                                         // hysteresis: no flutter on boundaries
        lastNote = bestN;
        return (float) bestN;
    }

    void onPitch() noexcept
    {
        const float f0 = det.pitch();
        if (f0 > 0.0f)
        {
            const float m = 69.0f + 12.0f * std::log2 (f0 * (1.0f / 440.0f));
            if (unvoicedHops > kHold) { h[0] = h[1] = h[2] = m; lastNote = kNone; }   // fresh onset
            else                      { h[0] = h[1]; h[1] = h[2]; h[2] = m; }
            unvoicedHops = 0;
            voiced = true;

            const float med = std::max (std::min (h[0], h[1]), std::min (std::max (h[0], h[1]), h[2]));
            const float tgt = nearest (med);
            detMidi = med;
            tgtMidi = tgt;
            shiftTarget = amount * (tgt - med);

            const float hz = 440.0f * std::exp2 ((med - 69.0f) / 12.0f);
            widthTarget = std::min (std::max (2.0f * sr / hz, 0.002f * sr), 0.0286f * sr);
        }
        else
        {
            if (unvoicedHops < 1000) ++unvoicedHops;
            if (unvoicedHops > kHold) { voiced = false; shiftTarget = 0.0f; }
        }
    }

    PitchDetector det;
    Shifter       shifter;

    float sr = 48000.0f, amount = 1.0f;
    float shiftCoeff = 1.0f, widthCoeff = 0.01f, voicedCoeff = 0.01f;
    float shiftNow = 0.0f, shiftTarget = 0.0f, width = 576.0f, widthTarget = 576.0f, voicedNow = 0.0f;
    float h[3] { 0.0f, 0.0f, 0.0f }, detMidi = 0.0f, tgtMidi = 0.0f;
    int   mask12 = 0xFFF, lastNote = kNone, unvoicedHops = 1000;
    bool  voiced = false;
};

} // namespace kt
