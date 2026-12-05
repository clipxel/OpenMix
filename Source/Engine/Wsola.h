#pragma once

#include <juce_core/juce_core.h>
#include <vector>
#include <cmath>

namespace om
{

/** Time-domain tempo change without pitch change (WSOLA), the way club players do "master tempo".
    The track is cut into overlapping 40 ms pieces taken at the new tempo; each piece is shifted by
    up to ±12 ms to where it lines up best with the end of the previous one, then crossfaded.
    The waveform itself is kept, so the peaks of a loud master stay where they were (a phase vocoder
    rebuilds the phases and can raise them by several dB). Used for key lock without key shift.

    Interface shaped like SignalsmithStretch where Deck uses it: outputSeek() primes it so that the
    first output sample is input[0]; process() then turns the input fed into exactly outCount samples.
    Never allocates after configure(). */
class Wsola
{
public:
    void configure (double sampleRate, int maxBlockIn)
    {
        frame = juce::jmax (256, (int) std::round (sampleRate * 0.040) & ~1);
        hop = frame / 2;
        search = (int) std::round (sampleRate * 0.012);
        window.resize ((size_t) frame);
        for (int i = 0; i < frame; ++i)                 // periodic Hann: two halves overlapping at 50 % sum to 1
            window[(size_t) i] = 0.5f - 0.5f * std::cos (juce::MathConstants<float>::twoPi * (float) i / (float) frame);
        capacity = 4 * (frame + 2 * search) + 4 * maxBlockIn + 8192;
        for (auto* v : { &inL, &inR }) v->assign ((size_t) capacity, 0.0f);
        for (auto* v : { &olaL, &olaR }) v->assign ((size_t) frame, 0.0f);
        fifoCap = 2 * frame + 4 * maxBlockIn + 64;
        for (auto* v : { &fifoL, &fifoR }) v->assign ((size_t) fifoCap, 0.0f);
        reset();
    }

    void reset()
    {
        inLen = 0; ana = 0.0; prevEnd = -1; fifoRead = fifoCount = 0;
        std::fill (olaL.begin(), olaL.end(), 0.0f);
        std::fill (olaR.begin(), olaR.end(), 0.0f);
    }

    void setTempo (double t) noexcept         { tempo = juce::jlimit (0.25, 4.0, t); }

    /** Input samples needed ahead of the first output sample. */
    int outputSeekLength (double t) const noexcept
    {
        return frame + 2 * search + (int) std::ceil (2.0 * hop * juce::jmax (1.0, t)) + 64;
    }

    void outputSeek (float* const* in, int len)
    {
        reset();
        push (in, len);
    }

    void process (float* const* in, int inCount, float* const* out, int outCount)
    {
        push (in, inCount);
        for (int i = 0; i < outCount; ++i)
        {
            if (fifoCount == 0) makeFrame();
            out[0][i] = fifoL[(size_t) fifoRead];
            out[1][i] = fifoR[(size_t) fifoRead];
            fifoRead = (fifoRead + 1) % fifoCap;
            --fifoCount;
        }
    }

private:
    int frame = 0, hop = 0, search = 0, capacity = 0, fifoCap = 0;
    std::vector<float> window, inL, inR, olaL, olaR, fifoL, fifoR;
    int inLen = 0;                // valid input samples in inL/inR (index 0 = oldest kept)
    double ana = 0.0;             // nominal start of the next piece, in the input buffer
    int prevEnd = -1;             // natural continuation of the last piece (-1: none yet)
    int fifoRead = 0, fifoCount = 0;
    double tempo = 1.0;

    void push (float* const* in, int n)
    {
        // Drop what no piece can reach any more (keeps the buffer bounded without allocating).
        const int keepFrom = juce::jmax (0, juce::jmin ((int) std::floor (ana) - search - 4, prevEnd < 0 ? (int) ana : prevEnd - 4));
        if (inLen + n > capacity && keepFrom > 0)
        {
            const int k = juce::jmin (keepFrom, inLen);
            std::move (inL.begin() + k, inL.begin() + inLen, inL.begin());
            std::move (inR.begin() + k, inR.begin() + inLen, inR.begin());
            inLen -= k; ana -= k;
            if (prevEnd >= 0) prevEnd -= k;
        }
        n = juce::jmin (n, capacity - inLen);
        if (n <= 0) return;
        std::copy (in[0], in[0] + n, inL.begin() + inLen);
        std::copy (in[1], in[1] + n, inR.begin() + inLen);
        inLen += n;
    }

    float monoAt (int i) const noexcept
    {
        return (i >= 0 && i < inLen) ? inL[(size_t) i] + inR[(size_t) i] : 0.0f;
    }

    /** Where the next piece starts: near ana, lined up with the continuation of the previous piece. */
    int chooseStart() const noexcept
    {
        const int nominal = (int) std::round (ana);
        if (prevEnd < 0) return nominal;
        const int lo = juce::jmax (0, nominal - search);
        const int hi = juce::jmax (lo, juce::jmin (nominal + search, inLen - hop));
        if (hi <= lo) return juce::jlimit (0, juce::jmax (0, inLen - 1), nominal);

        // Normalised cross-correlation over the overlap: coarse (every 4th sample and lag), then fine.
        auto score = [this] (int cand, int step)
        {
            double xy = 0.0, yy = 1.0e-9;
            for (int k = 0; k < hop; k += step)
            {
                const float x = monoAt (prevEnd + k), y = monoAt (cand + k);
                xy += (double) x * y;
                yy += (double) y * y;
            }
            return xy / std::sqrt (yy);
        };
        int best = juce::jlimit (lo, hi, nominal);
        double bestScore = -1.0e30;
        for (int c = lo; c <= hi; c += 4)
            if (const double s = score (c, 4); s > bestScore) { bestScore = s; best = c; }
        const int flo = juce::jmax (lo, best - 4), fhi = juce::jmin (hi, best + 4);
        bestScore = -1.0e30;
        int fine = best;
        for (int c = flo; c <= fhi; ++c)
            if (const double s = score (c, 1); s > bestScore) { bestScore = s; fine = c; }
        return fine;
    }

    void makeFrame()
    {
        const int start = chooseStart();
        const bool first = prevEnd < 0;
        for (int i = 0; i < frame; ++i)
        {
            const int j = start + i;
            const float w = (first && i < hop) ? 1.0f : window[(size_t) i];
            const float l = (j >= 0 && j < inLen) ? inL[(size_t) j] : 0.0f;
            const float r = (j >= 0 && j < inLen) ? inR[(size_t) j] : 0.0f;
            olaL[(size_t) i] += w * l;
            olaR[(size_t) i] += w * r;
        }
        // The first half is finished: hand it out and slide the overlap buffer.
        int wpos = (fifoRead + fifoCount) % fifoCap;
        for (int i = 0; i < hop; ++i)
        {
            fifoL[(size_t) wpos] = olaL[(size_t) i];
            fifoR[(size_t) wpos] = olaR[(size_t) i];
            wpos = (wpos + 1) % fifoCap;
        }
        fifoCount += hop;
        std::move (olaL.begin() + hop, olaL.end(), olaL.begin());
        std::move (olaR.begin() + hop, olaR.end(), olaR.begin());
        std::fill (olaL.begin() + (frame - hop), olaL.end(), 0.0f);
        std::fill (olaR.begin() + (frame - hop), olaR.end(), 0.0f);

        prevEnd = start + hop;
        ana += hop * tempo;
    }
};

} // namespace om
