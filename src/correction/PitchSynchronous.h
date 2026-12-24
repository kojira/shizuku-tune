#pragma once

#include "PitchCorrection.h"

#include <vector>

namespace shizuku
{

// Pitch-synchronous overlap-add over output samples [firstNeeded, lastNeeded) (one processed region).
//
// The voiced parts are cut into grains of about two periods centred on the voice's own pulses and laid out again at
// the shifted period; formants stay where they are because each grain keeps its waveform. Unvoiced parts (consonants,
// breaths) are laid out exactly where they were, so they come out as the input samples. The windows span from one
// output mark to the next and always add up to 1: where the shift has been 0 since the last unvoiced part, the output
// is the input.
//
// pitch is the analysis of the same voice; curve and pitch are in curve time, sample 0 is at sampleZeroSeconds.
void renderPitchSynchronous (const std::vector<std::vector<float>>& input, std::vector<std::vector<float>>& output, double sampleRate,
                             const PitchTrack& pitch, const CorrectionCurve& curve, double sampleZeroSeconds, long firstNeeded,
                             long lastNeeded);

} // namespace shizuku
