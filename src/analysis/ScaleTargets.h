#pragma once

#include "SongAnalyzer.h"

namespace shizuku
{

struct ScaleTargetSettings
{
    // Spread (semitones) of sung note centres around the notes they mean, once the singer's own offset is taken out.
    double spreadSemitones = 0.6;
    // Expected size of that offset (singing flat or sharp throughout).
    double offsetSpreadSemitones = 0.35;
    double outsideScaleCost = 4.0;
    // Melodies mostly move in small steps: cost per semitone between neighbouring notes, fading with the gap between them.
    double intervalCostPerSemitone = 0.25;
    double intervalGapSeconds = 0.5;
    int reachSemitones = 2; // targets considered on each side of the sung note
};

// Chooses the scale target (NoteWithKey::scaleMidi, also set as nearestScaleMidi) of all notes together, and the
// singer's offset (SongAnalysis::singingOffsetSemitones). Taking the nearest scale note one note at a time goes wrong
// for a singer who is flat throughout: every note that is more than half a step low is pulled further down.
// Without an accompaniment there is no key, and every semitone is allowed.
void chooseScaleTargets (SongAnalysis& analysis, const ScaleTargetSettings& settings = {});

// Target of a single new note (made by a hand split / merge) with the offset already known; the other notes keep theirs.
int scaleTargetFor (const SongAnalysis& analysis, const NoteWithKey& entry);

} // namespace shizuku
