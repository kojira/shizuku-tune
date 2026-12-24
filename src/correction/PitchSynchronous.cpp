#include "PitchSynchronous.h"

#include <algorithm>
#include <cmath>

namespace shizuku
{

namespace
{
constexpr double pi = 3.14159265358979323846;
constexpr double unvoicedMarkSeconds = 0.004;
constexpr double bridgeGapSeconds = 0.012; // unvoiced gaps up to this long inside a voiced run are single dropped frames
constexpr double searchFraction = 0.12;    // how far (in periods) a pulse may lie from where the pitch track puts it

struct Mark
{
    double position = 0.0; // input samples
    double period = 0.0;   // input samples; 0: unvoiced
};

struct VoicedRun
{
    double begin = 0.0, end = 0.0; // input samples
    size_t firstFrame = 0, lastFrame = 0;
};

class Renderer
{
public:
    Renderer (const std::vector<std::vector<float>>& inputIn, double sampleRateIn, const PitchTrack& pitchIn, double zero)
        : input (inputIn), sampleRate (sampleRateIn), pitch (pitchIn), sampleZeroSeconds (zero), length ((long) inputIn[0].size())
    {
    }

    std::vector<Mark> analysisMarks (double from, double to)
    {
        std::vector<Mark> marks;
        double position = from;
        const auto unvoicedUntil = [&] (double end)
        {
            const double span = end - position;
            const auto steps = std::max (1L, std::lround (span / (unvoicedMarkSeconds * sampleRate)));
            if (span <= 0.0)
                return;
            for (long i = 0; i < steps; ++i)
                marks.push_back ({ position + span * (double) i / (double) steps, 0.0 });
            position = end;
        };
        for (const auto& run : voicedRuns())
        {
            if (run.end <= from || run.begin >= to)
                continue;
            auto pulses = pulsesOf (run);
            if (pulses.empty())
                continue;
            unvoicedUntil (std::max (position, pulses.front().position));
            for (const auto& pulse : pulses)
                if (marks.empty() || pulse.position > marks.back().position)
                    marks.push_back (pulse);
            position = marks.back().position + pulses.back().period;
        }
        unvoicedUntil (std::max (position, to));
        marks.push_back ({ std::max (position, to), 0.0 });
        return marks;
    }

private:
    float mono (long index) const
    {
        if (index < 0 || index >= length)
            return 0.0f;
        float sum = 0.0f;
        for (const auto& channel : input)
            sum += channel[(size_t) index];
        return sum;
    }

    double sampleOf (size_t frame) const { return (pitch.frames[frame].timeSeconds - sampleZeroSeconds) * sampleRate; }

    std::vector<VoicedRun> voicedRuns() const
    {
        std::vector<VoicedRun> runs;
        const auto& frames = pitch.frames;
        const double half = 0.5 * pitch.hopSeconds * sampleRate;
        for (size_t f = 0; f < frames.size(); ++f)
        {
            if (! frames[f].voiced || sampleOf (f) < 0.0 || sampleOf (f) >= (double) length)
                continue; // (the input may be an excerpt of what was analysed)
            if (! runs.empty() && frames[f].timeSeconds - frames[runs.back().lastFrame].timeSeconds <= bridgeGapSeconds + pitch.hopSeconds)
            {
                runs.back().lastFrame = f;
                runs.back().end = sampleOf (f) + half;
            }
            else
                runs.push_back ({ sampleOf (f) - half, sampleOf (f) + half, f, f });
        }
        return runs;
    }

    double periodAt (const VoicedRun& run, double position) const
    {
        const auto& frames = pitch.frames;
        const double exact = (position / sampleRate + sampleZeroSeconds - frames.front().timeSeconds) / pitch.hopSeconds;
        long a = std::clamp ((long) std::floor (exact), (long) run.firstFrame, (long) run.lastFrame);
        long b = std::min (a + 1, (long) run.lastFrame);
        while (! frames[(size_t) a].voiced)
            --a;
        while (! frames[(size_t) b].voiced)
            ++b;
        const double fraction = b > a ? std::clamp ((exact - (double) a) / (double) (b - a), 0.0, 1.0) : 0.0;
        const double frequency = frames[(size_t) a].frequencyHz * std::pow (frames[(size_t) b].frequencyHz / frames[(size_t) a].frequencyHz, fraction);
        return sampleRate / frequency;
    }

    // The pulse near expected whose surroundings (one period) look most like those of the pulse at known.
    double nextPulse (double known, double expected, double period) const
    {
        const long half = std::max (8L, std::lround (0.5 * period));
        const long reach = std::max (2L, std::lround (searchFraction * period));
        const long origin = std::lround (known), centre = std::lround (expected);
        std::vector<double> scores ((size_t) (2 * reach + 1));
        double knownEnergy = 1.0e-12;
        for (long k = -half; k <= half; ++k)
            knownEnergy += (double) mono (origin + k) * mono (origin + k);
        for (long d = -reach; d <= reach; ++d)
        {
            double cross = 0.0, energy = 1.0e-12;
            for (long k = -half; k <= half; ++k)
            {
                const double value = mono (centre + d + k);
                cross += value * mono (origin + k);
                energy += value * value;
            }
            const double away = (double) d / (double) reach;
            scores[(size_t) (d + reach)] = cross / std::sqrt (energy * knownEnergy) - 0.02 * away * away;
        }
        const auto best = (long) (std::max_element (scores.begin(), scores.end()) - scores.begin());
        if (scores[(size_t) best] < 0.3) // nothing similar there: trust the pitch track
            return expected;
        double offset = 0.0;
        if (best > 0 && best < 2 * reach)
        {
            const double a = scores[(size_t) best - 1], b = scores[(size_t) best], c = scores[(size_t) best + 1];
            const double curvature = a - 2.0 * b + c;
            if (curvature < 0.0)
                offset = std::clamp (0.5 * (a - c) / curvature, -0.5, 0.5);
        }
        // origin / centre were rounded: carry the fraction of the known pulse along.
        return (double) (centre + best - reach) + offset + (known - (double) origin);
    }

    // Pulses of one voiced run, tracked both ways from the loudest frame's strongest pulse.
    std::vector<Mark> pulsesOf (const VoicedRun& run) const
    {
        size_t loudest = run.firstFrame;
        for (size_t f = run.firstFrame; f <= run.lastFrame; ++f)
            if (pitch.frames[f].voiced && (pitch.frames[f].rmsDb > pitch.frames[loudest].rmsDb || ! pitch.frames[loudest].voiced))
                loudest = f;
        const double middle = std::clamp (sampleOf (loudest), run.begin, run.end);
        const double startPeriod = periodAt (run, middle);
        const long smooth = std::max (1L, std::lround (0.1 * startPeriod));
        double seed = middle, seedEnergy = -1.0;
        for (long i = std::lround (middle - 0.5 * startPeriod); i <= std::lround (middle + 0.5 * startPeriod); ++i)
        {
            double energy = 0.0;
            for (long k = -smooth; k <= smooth; ++k)
                energy += (double) mono (i + k) * mono (i + k);
            if (energy > seedEnergy)
            {
                seedEnergy = energy;
                seed = (double) i;
            }
        }
        std::vector<Mark> before, after { { seed, startPeriod } };
        for (double at = seed;;)
        {
            const double period = periodAt (run, at);
            const double next = nextPulse (at, at + period, period);
            if (next > run.end)
                break;
            after.push_back ({ next, periodAt (run, next) });
            at = next;
        }
        for (double at = seed;;)
        {
            const double period = periodAt (run, at);
            const double previous = nextPulse (at, at - period, period);
            if (previous < run.begin)
                break;
            before.push_back ({ previous, periodAt (run, previous) });
            at = previous;
        }
        std::reverse (before.begin(), before.end());
        before.insert (before.end(), after.begin(), after.end());
        return before;
    }

    const std::vector<std::vector<float>>& input;
    double sampleRate;
    const PitchTrack& pitch;
    double sampleZeroSeconds;
    long length;
};

// Band-limited value of the signal at a fractional position (exact at whole samples).
class Interpolator
{
public:
    explicit Interpolator (double offset) : whole ((long) std::floor (offset)), fraction (offset - std::floor (offset))
    {
        if (fraction < 1.0e-6 || fraction > 1.0 - 1.0e-6)
        {
            whole += fraction > 0.5 ? 1 : 0;
            fraction = 0.0;
            return;
        }
        double sum = 0.0;
        for (int k = 0; k < taps; ++k)
        {
            const double x = (double) (k - taps / 2 + 1) - fraction;
            const double window = 0.5 + 0.5 * std::cos (pi * x / (double) (taps / 2));
            weights[k] = std::sin (pi * x) / (pi * x) * window;
            sum += weights[k];
        }
        for (auto& weight : weights)
            weight /= sum;
    }

    double at (const std::vector<float>& signal, long index) const
    {
        const long base = index + whole, size = (long) signal.size();
        if (fraction == 0.0)
            return base >= 0 && base < size ? signal[(size_t) base] : 0.0;
        double value = 0.0;
        for (int k = 0; k < taps; ++k)
        {
            const long i = base + k - taps / 2 + 1;
            if (i >= 0 && i < size)
                value += weights[k] * signal[(size_t) i];
        }
        return value;
    }

private:
    static constexpr int taps = 32;
    long whole;
    double fraction;
    double weights[taps] {};
};
} // namespace

void renderPitchSynchronous (const std::vector<std::vector<float>>& input, std::vector<std::vector<float>>& output, double sampleRate,
                             const PitchTrack& pitch, const CorrectionCurve& curve, double sampleZeroSeconds, long firstNeeded,
                             long lastNeeded)
{
    if (pitch.frames.empty() || pitch.hopSeconds <= 0.0 || firstNeeded >= lastNeeded)
        return;
    Renderer renderer (input, sampleRate, pitch, sampleZeroSeconds);
    const double margin = 0.03 * sampleRate;
    const auto marks = renderer.analysisMarks ((double) firstNeeded - margin, (double) lastNeeded + margin);

    // Output marks: each voiced run is laid out from its first pulse with the shifted period, every output mark taking
    // the nearest pulse; unvoiced marks stay where they are.
    struct Grain
    {
        double at, source;
    };
    std::vector<Grain> grains;
    for (size_t i = 0; i < marks.size();)
    {
        if (marks[i].period <= 0.0)
        {
            grains.push_back ({ marks[i].position, marks[i].position });
            ++i;
            continue;
        }
        size_t last = i;
        while (last + 1 < marks.size() && marks[last + 1].period > 0.0 && marks[last + 1].position - marks[last].position < 1.6 * marks[last].period)
            ++last;
        size_t nearest = i;
        double at = marks[i].position;
        const double end = marks[last].position + 0.5 * marks[last].period;
        while (at < end)
        {
            while (nearest < last && std::abs (marks[nearest + 1].position - at) <= std::abs (marks[nearest].position - at))
                ++nearest;
            grains.push_back ({ at, marks[nearest].position });
            // The spacing of the pulses themselves (not the pitch track) keeps the voice's fine irregularity.
            const double spacing = nearest < last ? marks[nearest + 1].position - marks[nearest].position : marks[nearest].period;
            // Shifts of an earlier region do not count: this one starts out as the input.
            const double shift = at < (double) firstNeeded ? 0.0 : curve.shiftAt (sampleZeroSeconds + (at + 0.5 * spacing) / sampleRate);
            at += spacing * std::pow (2.0, -shift / 12.0);
        }
        i = last + 1;
        while (! grains.empty() && i < marks.size() && grains.back().at >= marks[i].position)
            grains.pop_back();
    }

    const size_t channels = input.size();
    std::vector<std::vector<double>> sum (channels, std::vector<double> ((size_t) (lastNeeded - firstNeeded), 0.0));
    for (size_t g = 0; g < grains.size(); ++g)
    {
        const double at = grains[g].at;
        const double left = g > 0 ? grains[g - 1].at : at - 1.0, right = g + 1 < grains.size() ? grains[g + 1].at : at + 1.0;
        const long first = std::max (firstNeeded, (long) std::ceil (left)), stop = std::min (lastNeeded - 1, (long) std::floor (right));
        if (first > stop)
            continue;
        const Interpolator interpolate (grains[g].source - at);
        for (long i = first; i <= stop; ++i)
        {
            const double x = (double) i <= at ? (at - (double) i) / (at - left) : ((double) i - at) / (right - at);
            const double window = x >= 1.0 ? 0.0 : 0.5 + 0.5 * std::cos (pi * x);
            if (window > 0.0)
                for (size_t c = 0; c < channels; ++c)
                    sum[c][(size_t) (i - firstNeeded)] += window * interpolate.at (input[c], i);
        }
    }
    for (long i = firstNeeded; i < lastNeeded; ++i)
    {
        const double wet = curve.wetAt (sampleZeroSeconds + (double) i / sampleRate);
        if (wet <= 0.0)
            continue;
        for (size_t c = 0; c < channels; ++c)
        {
            const double dry = input[c][(size_t) i];
            output[c][(size_t) i] = (float) (dry + (sum[c][(size_t) (i - firstNeeded)] - dry) * wet);
        }
    }
}

} // namespace shizuku
