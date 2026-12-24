#include "ScaleTargets.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace shizuku
{

void chooseScaleTargets (SongAnalysis& analysis, const ScaleTargetSettings& settings)
{
    auto& notes = analysis.notes;
    analysis.singingOffsetSemitones = 0.0;
    if (notes.empty())
        return;

    const size_t count = notes.size(), choices = (size_t) (2 * settings.reachSemitones + 1);
    const double variance = settings.spreadSemitones * settings.spreadSemitones;
    const double offsetVariance = settings.offsetSpreadSemitones * settings.offsetSpreadSemitones;
    const auto targetAt = [&] (size_t i, size_t k) { return (int) std::lround (notes[i].note.centreMidi) - settings.reachSemitones + (int) k; };
    std::vector<double> weight (count); // longer notes say more about what was meant
    for (size_t i = 0; i < count; ++i)
        weight[i] = std::clamp ((notes[i].note.endSeconds - notes[i].note.startSeconds) / 0.2, 0.3, 1.5);

    // Cheapest sequence of targets for a given offset (Viterbi).
    const auto bestTargets = [&] (double offset, std::vector<int>& targets)
    {
        std::vector<double> total (count * choices);
        std::vector<size_t> from (count * choices, 0);
        for (size_t i = 0; i < count; ++i)
        {
            const double gap = i > 0 ? std::max (0.0, notes[i].note.startSeconds - notes[i - 1].note.endSeconds) : 0.0;
            const double intervalCost = settings.intervalCostPerSemitone * std::exp (-gap / settings.intervalGapSeconds);
            for (size_t k = 0; k < choices; ++k)
            {
                const int target = targetAt (i, k);
                const double distance = notes[i].note.centreMidi - offset - target;
                double cost = weight[i] * distance * distance / (2.0 * variance);
                if (analysis.hasAccompaniment && ! isScaleDegree (notes[i].keyAtNote, ((target % 12) + 12) % 12))
                    cost += settings.outsideScaleCost;
                if (i > 0)
                {
                    double best = std::numeric_limits<double>::infinity();
                    for (size_t p = 0; p < choices; ++p)
                    {
                        const double candidate = total[(i - 1) * choices + p] + intervalCost * std::abs (target - targetAt (i - 1, p));
                        if (candidate < best)
                        {
                            best = candidate;
                            from[i * choices + k] = p;
                        }
                    }
                    cost += best;
                }
                total[i * choices + k] = cost;
            }
        }
        const auto lastRow = total.end() - (long) choices;
        const auto cheapest = std::min_element (lastRow, total.end());
        auto k = (size_t) (cheapest - lastRow);
        targets.resize (count);
        for (size_t i = count; i-- > 0;)
        {
            targets[i] = targetAt (i, k);
            k = from[i * choices + k];
        }
        return *cheapest;
    };

    // Targets and offset depend on each other: alternate between them, from several starting offsets.
    double bestCost = std::numeric_limits<double>::infinity();
    std::vector<int> targets, bestSequence;
    for (const double start : { 0.0, -0.2, -0.4, -0.6, 0.2, 0.4, 0.6 })
    {
        double offset = start, cost = 0.0;
        for (int iteration = 0; iteration < 8; ++iteration)
        {
            bestTargets (offset, targets);
            double sum = 0.0, weights = variance / offsetVariance;
            for (size_t i = 0; i < count; ++i)
            {
                sum += weight[i] * std::clamp (notes[i].note.centreMidi - targets[i], -1.2, 1.2);
                weights += weight[i];
            }
            offset = sum / weights;
        }
        cost = bestTargets (offset, targets) + offset * offset / (2.0 * offsetVariance);
        if (cost < bestCost)
        {
            bestCost = cost;
            bestSequence = targets;
            analysis.singingOffsetSemitones = offset;
        }
    }
    for (size_t i = 0; i < count; ++i)
        notes[i].scaleMidi = notes[i].nearestScaleMidi = bestSequence[i];
}

int scaleTargetFor (const SongAnalysis& analysis, const NoteWithKey& entry)
{
    const double meant = entry.note.centreMidi - analysis.singingOffsetSemitones;
    return analysis.hasAccompaniment ? nearestScaleMidiNote (entry.keyAtNote, meant) : (int) std::lround (meant);
}

} // namespace shizuku
