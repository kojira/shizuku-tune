#include "ShizukuDocumentController.h"
#include "AraDiagnostics.h"

#include "ShizukuPlaybackRenderer.h"

namespace shizuku
{

using namespace juce;

namespace
{
// One playback region of a track, copied on the message thread so jobs do not touch ARA model objects.
struct RegionReadPlan
{
    const ARAAudioSource* source = nullptr; // identity only
    double sourceSampleRate = 0.0;
    int64 startInSourceSamples = 0;
    int64 numSourceSamples = 0;
    double startInPlaybackSeconds = 0.0;
};

struct TrackReadPlan
{
    String name;
    std::vector<RegionReadPlan> regions;
};

// A source the job must read from the host (no in-memory copy yet). The reader is created and destroyed on
// the message thread together with the job.
struct SourceToLoad
{
    const ARAAudioSource* source = nullptr;
    std::unique_ptr<ARAAudioSourceReader> reader;
};

// Linear-interpolation resampling to the analysis rate (only used when sources differ in rate).
std::vector<float> resampleLinear (const std::vector<float>& input, double inputRate, double outputRate)
{
    if (juce::exactlyEqual (inputRate, outputRate) || input.empty())
        return input;
    const auto outputLength = (size_t) std::floor ((double) input.size() * outputRate / inputRate);
    std::vector<float> output (outputLength);
    for (size_t i = 0; i < outputLength; ++i)
    {
        const double position = (double) i * inputRate / outputRate;
        const auto index = (size_t) position;
        const auto fraction = (float) (position - (double) index);
        const float a = input[std::min (index, input.size() - 1)];
        const float b = input[std::min (index + 1, input.size() - 1)];
        output[i] = a + (b - a) * fraction;
    }
    return output;
}

constexpr const char* stateFormat = "shizuku-ara-state";

using LoadedSources = std::map<const ARAAudioSource*, std::shared_ptr<const SourceAudio>>;

// Reads every source in `toLoad` completely into memory.
bool readSources (std::vector<SourceToLoad>& toLoad, LoadedSources& loaded, const std::function<bool()>& shouldExit, String& error)
{
    constexpr int chunkSize = 1 << 16;
    for (auto& item : toLoad)
    {
        auto& reader = *item.reader;
        auto audio = std::make_shared<SourceAudio>();
        audio->sampleRate = reader.sampleRate;
        const auto numChannels = (int) reader.numChannels;
        const auto length = reader.lengthInSamples;
        audio->channels.assign ((size_t) numChannels, std::vector<float> ((size_t) length));
        AudioBuffer<float> chunk (numChannels, chunkSize);
        for (int64 done = 0; done < length; done += chunkSize)
        {
            if (shouldExit())
                return false;
            const auto count = (int) std::min<int64> (chunkSize, length - done);
            if (! reader.read (&chunk, 0, count, done, true, true))
            {
                error = String::fromUTF8 (u8"ホストから音を読めませんでした（音へのアクセスが使えません）。");
                return false;
            }
            for (int c = 0; c < numChannels; ++c)
                std::copy (chunk.getReadPointer (c), chunk.getReadPointer (c) + count, audio->channels[(size_t) c].begin() + done);
        }
        loaded[item.source] = std::move (audio);
    }
    return true;
}

std::vector<float> mixRegionsToTimeline (const TrackReadPlan& track, const LoadedSources& sources, double analysisRate,
                                         double timelineStart, double timelineEnd)
{
    if (track.regions.empty())
        return {};
    std::vector<float> timeline ((size_t) std::ceil ((timelineEnd - timelineStart) * analysisRate) + 1, 0.0f);
    for (const auto& region : track.regions)
    {
        const auto it = sources.find (region.source);
        if (it == sources.end())
            continue;
        const auto& audio = *it->second;
        std::vector<float> mono ((size_t) region.numSourceSamples, 0.0f);
        const auto numChannels = audio.channels.size();
        for (const auto& channel : audio.channels)
            for (int64 i = 0; i < region.numSourceSamples; ++i)
            {
                const auto index = region.startInSourceSamples + i;
                if (index >= 0 && index < (int64) channel.size())
                    mono[(size_t) i] += channel[(size_t) index] / (float) numChannels;
            }
        const auto resampled = resampleLinear (mono, region.sourceSampleRate, analysisRate);
        const auto offset = (int64) std::llround ((region.startInPlaybackSeconds - timelineStart) * analysisRate);
        for (size_t i = 0; i < resampled.size(); ++i)
        {
            const auto index = offset + (int64) i;
            if (index >= 0 && (size_t) index < timeline.size())
                timeline[(size_t) index] += resampled[i];
        }
    }
    return timeline;
}
} // namespace

//==============================================================================
struct ShizukuDocumentController::RegionTask
{
    const ARAPlaybackRegion* region = nullptr; // identity only
    std::shared_ptr<const SourceAudio> source;
    int64 startInSourceSamples = 0, numSourceSamples = 0;
    double startInAnalysisSeconds = 0.0;
    std::shared_ptr<const LayeredRender> previous; // last render of this region (unchanged parts are reused)
};

struct ShizukuDocumentController::RegionResult
{
    const ARAPlaybackRegion* region = nullptr;
    std::shared_ptr<const SourceAudio> audio;
    std::shared_ptr<const LayeredRender> layered;
};

std::vector<ShizukuDocumentController::RegionResult> ShizukuDocumentController::renderRegions (
    const std::vector<RegionTask>& tasks, double fundamentalHintHz, const std::shared_ptr<const CorrectionCurve>& automaticCurve,
    const std::shared_ptr<const CorrectionCurve>& curve, const std::function<bool()>& shouldExit)
{
    std::vector<RegionResult> results;
    for (const auto& task : tasks)
    {
        if (shouldExit())
            break;
        const auto& source = *task.source;
        const double rate = source.sampleRate;
        // Pad so that ramps at the region edges have context.
        const auto pad = (int64) std::lround (0.25 * rate);
        const auto first = std::max<int64> (0, task.startInSourceSamples - pad);
        const auto last = std::min<int64> (source.numSamples(), task.startInSourceSamples + task.numSourceSamples + pad);
        if (last <= first)
            continue;
        std::vector<std::vector<float>> excerpt;
        for (const auto& channel : source.channels)
            excerpt.emplace_back (channel.begin() + first, channel.begin() + last);
        const double sampleZeroSeconds = task.startInAnalysisSeconds + (double) (first - task.startInSourceSamples) / rate;

        auto layered = std::make_shared<const LayeredRender> (renderLayered (excerpt, rate, sampleZeroSeconds, fundamentalHintHz, automaticCurve, curve,
                                                                             task.previous.get()));
        auto corrected = std::make_shared<SourceAudio>();
        corrected->sampleRate = rate;
        corrected->firstSample = first;
        corrected->channels = layered->output();
        results.push_back ({ task.region, std::move (corrected), std::move (layered) });
    }
    return results;
}

//==============================================================================
// Loads sources that renderers need but that are not in memory yet.
class ShizukuDocumentController::SourceLoadJob final : public ThreadPoolJob
{
public:
    SourceLoadJob (ShizukuDocumentController& ownerIn, std::vector<SourceToLoad> toLoadIn)
        : ThreadPoolJob ("Shizuku Tune source load"), owner (ownerIn), toLoad (std::move (toLoadIn))
    {
    }

    JobStatus runJob() override
    {
        readSources (toLoad, loaded, [this] { return shouldExit(); }, errorText);
        finished = true;
        owner.triggerAsyncUpdate();
        return jobHasFinished;
    }

    std::atomic<bool> finished { false };
    LoadedSources loaded;
    String errorText;

private:
    ShizukuDocumentController& owner;
    std::vector<SourceToLoad> toLoad;
};

//==============================================================================
// Analyses the tracks and goes straight on to the correction, with the settings as they were when it was started.
class ShizukuDocumentController::AnalysisJob final : public ThreadPoolJob
{
public:
    struct CorrectionInputs
    {
        int revision = 0;
        CorrectionSettings settings;
        ReferenceSet references;
        int referenceChoice = referenceAuto;
        NoteEditDocument edits;
        std::vector<VocalRegion> regions;
    };

    AnalysisJob (ShizukuDocumentController& ownerIn, TrackReadPlan vocalIn, TrackReadPlan accompanimentIn,
                 std::vector<SourceToLoad> toLoadIn, LoadedSources alreadyLoadedIn, double analysisRateIn,
                 double timelineStartIn, double timelineEndIn, CorrectionInputs correctionIn)
        : ThreadPoolJob ("Shizuku Tune analysis"),
          correction (std::move (correctionIn)),
          owner (ownerIn),
          vocal (std::move (vocalIn)),
          accompaniment (std::move (accompanimentIn)),
          toLoad (std::move (toLoadIn)),
          sources (std::move (alreadyLoadedIn)),
          analysisRate (analysisRateIn),
          timelineStart (timelineStartIn),
          timelineEnd (timelineEndIn)
    {
    }

    JobStatus runJob() override
    {
        const ScopeGuard published { [this] { --owner.unpublishedJobs; } };
        String error;
        LoadedSources newlyLoaded;
        if (readSources (toLoad, newlyLoaded, [this] { return shouldExit(); }, error))
        {
            loadedSources = newlyLoaded;
            sources.insert (newlyLoaded.begin(), newlyLoaded.end());
            const auto vocalMono = mixRegionsToTimeline (vocal, sources, analysisRate, timelineStart, timelineEnd);
            const auto accompanimentMono = mixRegionsToTimeline (accompaniment, sources, analysisRate, timelineStart, timelineEnd);
            if (! shouldExit())
            {
                auto output = std::make_shared<TrackAnalysisResult>();
                output->vocalTrackName = vocal.name;
                output->accompanimentTrackName = accompaniment.name;
                output->timelineStartSeconds = timelineStart;
                output->timelineEndSeconds = timelineEnd;
                output->analysis = analyseSong (vocalMono, analysisRate, accompanimentMono, analysisRate);
                result = std::move (output);
                if (result->analysis.hasVocal)
                    correct();
            }
        }
        errorText = error;
        finished = true;
        owner.triggerAsyncUpdate();
        return jobHasFinished;
    }

    std::atomic<bool> finished { false };
    std::shared_ptr<const TrackAnalysisResult> result; // scale targets only (no reference applied)
    LoadedSources loadedSources;                        // sources read from the host by this job
    String errorText;

    CorrectionInputs correction;
    std::shared_ptr<const ReferenceTargets> targets; // null: no vocal
    std::shared_ptr<const CorrectionCurve> automaticCurve;
    std::shared_ptr<const std::vector<NoteWithKey>> automaticNotes;
    EditedCorrection edited;
    std::vector<RegionResult> renders;

private:
    void correct()
    {
        targets = std::make_shared<ReferenceTargets> (correction.references.applyTo (*result, correction.referenceChoice));
        automaticCurve = std::make_shared<CorrectionCurve> (planCorrection (targets->analysis, correction.settings));
        automaticNotes = std::make_shared<std::vector<NoteWithKey>> (targets->analysis.notes);
        edited = planEditedCorrection (*targets, correction.settings, correction.edits, result->timelineStartSeconds, automaticCurve, automaticNotes);
        std::vector<RegionTask> tasks;
        for (const auto& region : correction.regions)
            if (const auto it = sources.find (region.source); it != sources.end())
                tasks.push_back ({ region.region, it->second, region.startInSourceSamples, region.numSourceSamples, region.startInAnalysisSeconds, nullptr });
        renders = renderRegions (tasks, medianVoicedFrequency (targets->analysis.pitch), automaticCurve, edited.curve, [this] { return shouldExit(); });
        if (! shouldExit())
            owner.publishCorrected (renders);
    }

    ShizukuDocumentController& owner;
    TrackReadPlan vocal, accompaniment;
    std::vector<SourceToLoad> toLoad;
    LoadedSources sources;
    double analysisRate, timelineStart, timelineEnd;
};

//==============================================================================
// Renders the corrected vocal for every vocal region from the in-memory sources.
class ShizukuDocumentController::CorrectionJob final : public ThreadPoolJob
{
public:
    CorrectionJob (ShizukuDocumentController& ownerIn, std::shared_ptr<const CorrectionCurve> automaticCurveIn,
                   std::shared_ptr<const CorrectionCurve> curveIn, double fundamentalHintHzIn, std::vector<RegionTask> tasksIn)
        : ThreadPoolJob ("Shizuku Tune correction"),
          automaticCurve (std::move (automaticCurveIn)),
          curve (std::move (curveIn)),
          owner (ownerIn),
          fundamentalHintHz (fundamentalHintHzIn),
          tasks (std::move (tasksIn))
    {
    }

    JobStatus runJob() override
    {
        const ScopeGuard published { [this] { --owner.unpublishedJobs; } };
        const auto exit = [this] { return shouldExit() || cancelled.load(); };
        results = renderRegions (tasks, fundamentalHintHz, automaticCurve, curve, exit);
        if (! exit())
            owner.publishCorrected (results);
        finished = true;
        owner.triggerAsyncUpdate();
        return jobHasFinished;
    }

    std::atomic<bool> cancelled { false };
    std::atomic<bool> finished { false };
    std::shared_ptr<const CorrectionCurve> automaticCurve, curve;
    std::vector<RegionResult> results;

private:
    ShizukuDocumentController& owner;
    double fundamentalHintHz;
    std::vector<RegionTask> tasks;
};

//==============================================================================
ShizukuDocumentController::ShizukuDocumentController (const ARA::PlugIn::PlugInEntry* entry,
                                                      const ARA::ARADocumentControllerHostInstance* instance)
    : ARADocumentControllerSpecialisation (entry, instance)
{
    araNote ("documentControllerCreated");
    startTimer (100);
}

ShizukuDocumentController::~ShizukuDocumentController()
{
    stopTimer();
    cancelPendingUpdate();
    jobPool.removeAllJobs (true, -1);
    analysisJob.reset();
    correctionJob.reset();
    sourceLoadJob.reset();
}

std::vector<ARARegionSequence*> ShizukuDocumentController::getTracks()
{
    std::vector<ARARegionSequence*> tracks;
    if (auto* document = getDocument())
        for (auto* sequence : document->getRegionSequences<ARARegionSequence>())
            tracks.push_back (sequence);
    return tracks;
}

String ShizukuDocumentController::getTrackName (ARARegionSequence& track)
{
    if (const auto& name = track.getName())
        return String::fromUTF8 (name);
    return String::fromUTF8 (u8"トラック ") + String (track.getOrderIndex() + 1);
}

bool ShizukuDocumentController::looksLikeAccompaniment (const String& trackName)
{
    for (const auto* keyword : { u8"伴奏", "inst", "karaoke", "backing", u8"オケ" })
        if (trackName.containsIgnoreCase (String::fromUTF8 (keyword)))
            return true;
    return false;
}

void ShizukuDocumentController::setAccompanimentTrack (ARARegionSequence* track)
{
    accompanimentTrack = track;
    accompanimentChosenByUser = true;
    sendChangeMessage();
}

void ShizukuDocumentController::setVocalTrack (ARARegionSequence* track)
{
    vocalTrack = track;
    vocalChosenByUser = true;
    sendChangeMessage();
}

void ShizukuDocumentController::chooseDefaultTracks()
{
    const auto tracks = getTracks();
    const auto contains = [&tracks] (ARARegionSequence* track)
    { return std::find (tracks.begin(), tracks.end(), track) != tracks.end(); };

    if (! contains (accompanimentTrack))
        accompanimentTrack = nullptr;
    if (! contains (vocalTrack))
        vocalTrack = nullptr;

    if (accompanimentTrack == nullptr && ! accompanimentChosenByUser)
        for (auto* track : tracks)
            if (looksLikeAccompaniment (getTrackName (*track)))
            {
                accompanimentTrack = track;
                break;
            }

    if (vocalTrack == nullptr && ! vocalChosenByUser)
        for (auto* track : tracks)
            if (track != accompanimentTrack && ! looksLikeAccompaniment (getTrackName (*track)))
            {
                vocalTrack = track;
                break;
            }
}

//==============================================================================
String ShizukuDocumentController::startAnalysis()
{
    if (analysisJob != nullptr)
        return String::fromUTF8 (u8"解析中です。");
    if (vocalTrack == nullptr && accompanimentTrack == nullptr)
        return String::fromUTF8 (u8"先に歌か伴奏のトラックを選んでください。");

    const auto snapshot = getPlaybackData();
    std::vector<SourceToLoad> toLoad;
    LoadedSources alreadyLoaded;
    double analysisRate = 0.0;
    double timelineStart = std::numeric_limits<double>::max();
    double timelineEnd = std::numeric_limits<double>::lowest();
    std::vector<VocalRegion> newVocalRegions;

    const auto planTrack = [&] (ARARegionSequence* sequence, TrackReadPlan& plan, bool isVocal) -> String
    {
        if (sequence == nullptr)
            return {};
        plan.name = getTrackName (*sequence);
        for (auto* region : sequence->getPlaybackRegions<ARAPlaybackRegion>())
        {
            auto* source = region->getAudioModification()->getAudioSource();
            const auto cached = snapshot->sources.find (source);
            if (cached != snapshot->sources.end())
            {
                alreadyLoaded[source] = cached->second;
            }
            else if (alreadyLoaded.count (source) == 0
                     && std::none_of (toLoad.begin(), toLoad.end(), [source] (const SourceToLoad& item) { return item.source == source; }))
            {
                if (! source->isSampleAccessEnabled())
                    return String::fromUTF8 (u8"ホストがトラック「") + plan.name + String::fromUTF8 (u8"」の音を読ませてくれません。");
                toLoad.push_back ({ source, std::make_unique<ARAAudioSourceReader> (source) });
            }

            RegionReadPlan regionPlan;
            regionPlan.source = source;
            regionPlan.sourceSampleRate = source->getSampleRate();
            regionPlan.startInSourceSamples = region->getStartInAudioModificationSamples();
            regionPlan.numSourceSamples = region->getEndInAudioModificationSamples() - regionPlan.startInSourceSamples;
            regionPlan.startInPlaybackSeconds = region->getStartInPlaybackTime();
            plan.regions.push_back (regionPlan);
            if (isVocal)
                newVocalRegions.push_back ({ region, source, regionPlan.startInSourceSamples, regionPlan.numSourceSamples,
                                             regionPlan.sourceSampleRate, regionPlan.startInPlaybackSeconds });

            if (analysisRate <= 0.0)
                analysisRate = source->getSampleRate();
            timelineStart = std::min (timelineStart, region->getStartInPlaybackTime());
            timelineEnd = std::max (timelineEnd, region->getEndInPlaybackTime());
        }
        return {};
    };

    TrackReadPlan vocalPlan, accompanimentPlan;
    for (const auto& error : { planTrack (vocalTrack, vocalPlan, true), planTrack (accompanimentTrack, accompanimentPlan, false) })
        if (error.isNotEmpty())
            return error;
    if (vocalPlan.regions.empty() && accompanimentPlan.regions.empty())
        return String::fromUTF8 (u8"選んだトラックにリージョンがありません。");

    for (auto& region : newVocalRegions)
        region.startInAnalysisSeconds -= timelineStart; // playback time -> analysis time
    vocalRegions = std::move (newVocalRegions);
    {
        const ScopedLock lock (playbackDataWriteLock);
        publishableRegions.clear();
        for (const auto& region : vocalRegions)
            publishableRegions.insert (region.region);
    }

    analysisJob = std::make_unique<AnalysisJob> (*this, std::move (vocalPlan), std::move (accompanimentPlan), std::move (toLoad),
                                                 std::move (alreadyLoaded), analysisRate, timelineStart, timelineEnd,
                                                 AnalysisJob::CorrectionInputs { correctionRevision, correctionSettings, references,
                                                                                 getReferenceChoice(), getNoteEdits(), vocalRegions });
    ++unpublishedJobs;
    updateBusy();
    jobPool.addJob (analysisJob.get(), false);
    {
        const ScopedLock lock (resultLock);
        statusText = String::fromUTF8 (u8"解析中…");
    }
    sendChangeMessage();
    return {};
}

void ShizukuDocumentController::setCorrectionSettings (const CorrectionSettings& newSettings)
{
    correctionSettings = newSettings;
    startCorrection();
}

String ShizukuDocumentController::addReferenceMelody (const File& file)
{
    const auto error = references.add (file);
    if (error.isEmpty())
        startCorrection();
    return error;
}

void ShizukuDocumentController::clearReferenceMelodies()
{
    references.clear();
    latestReferenceTargets.reset();
    startCorrection();
}

int ShizukuDocumentController::getReferenceChoice() const
{
    const auto it = referenceChoiceByTrack.find (vocalTrack);
    return it == referenceChoiceByTrack.end() ? referenceAuto : it->second;
}

void ShizukuDocumentController::setReferenceChoice (int choice)
{
    if (vocalTrack == nullptr)
        return;
    referenceChoiceByTrack[vocalTrack] = choice;
    startCorrection();
}

std::vector<ReferenceCandidateInfo> ShizukuDocumentController::getReferenceCandidates() const
{
    return latestReferenceTargets != nullptr ? latestReferenceTargets->candidates : std::vector<ReferenceCandidateInfo> {};
}

String ShizukuDocumentController::getReferenceDescription() const
{
    return references.describe (latestReferenceTargets.get(), getReferenceChoice(), true);
}

// Applies the reference (if any) to the analysed notes and plans the automatic correction, then renders.
void ShizukuDocumentController::startCorrection()
{
    ++correctionRevision;
    updateBusy();
    std::shared_ptr<const TrackAnalysisResult> base;
    {
        const ScopedLock lock (resultLock);
        base = latestResult;
    }
    if (base == nullptr || ! base->analysis.hasVocal)
    {
        sendChangeMessage();
        return;
    }
    // Reference targets on a copy of the analysis (the stored result keeps the key-scale targets).
    auto targets = std::make_shared<ReferenceTargets> (references.applyTo (*base, getReferenceChoice()));
    latestReferenceTargets = targets;
    {
        const ScopedLock lock (resultLock);
        automaticCorrection = std::make_shared<CorrectionCurve> (planCorrection (targets->analysis, correctionSettings));
        automaticTargets = std::make_shared<std::vector<NoteWithKey>> (targets->analysis.notes);
    }
    startRender();
}

// Plans the hand edits on top of the automatic correction and starts rendering the vocal regions.
void ShizukuDocumentController::startRender()
{
    ++correctionRevision;
    updateBusy();
    std::shared_ptr<const TrackAnalysisResult> base;
    {
        const ScopedLock lock (resultLock);
        base = latestResult;
    }
    if (base == nullptr || latestReferenceTargets == nullptr || automaticCorrection == nullptr)
    {
        sendChangeMessage();
        return;
    }
    const auto& analysis = latestReferenceTargets->analysis;
    const auto edited = planEditedCorrection (*latestReferenceTargets, correctionSettings, getNoteEdits(), base->timelineStartSeconds,
                                              automaticCorrection, automaticTargets);
    {
        const ScopedLock lock (resultLock);
        latestCorrection = edited.curve;
        latestTargets = edited.notes;
    }
    if (correctionJob != nullptr)
    {
        correctionJob->cancelled = true; // not signalJobShouldExit: the pool drops a job that is still queued without running it
        correctionPending = true; // restarted when the running job finishes
        updateBusy();
        sendChangeMessage();
        return;
    }
    correctionPending = false;

    const auto snapshot = getPlaybackData();
    std::vector<RegionTask> tasks;
    for (const auto& region : vocalRegions)
    {
        const auto it = snapshot->sources.find (region.source);
        if (it == snapshot->sources.end())
            continue;
        const auto previous = regionRenders.find (region.region);
        tasks.push_back ({ region.region, it->second, region.startInSourceSamples, region.numSourceSamples, region.startInAnalysisSeconds,
                           previous != regionRenders.end() ? previous->second : nullptr });
    }
    correctionJob = std::make_unique<CorrectionJob> (*this, automaticCorrection, edited.curve, medianVoicedFrequency (analysis.pitch), std::move (tasks));
    ++unpublishedJobs;
    updateBusy();
    jobPool.addJob (correctionJob.get(), false);
    {
        const ScopedLock lock (resultLock);
        statusText = String::fromUTF8 (u8"補正した歌を作っています…");
    }
    sendChangeMessage();
}

void ShizukuDocumentController::noteEditsChanged()
{
    startRender();
}

std::shared_ptr<const CorrectionCurve> ShizukuDocumentController::getAutomaticCorrection() const
{
    const ScopedLock lock (resultLock);
    return automaticCorrection;
}

std::shared_ptr<const std::vector<NoteWithKey>> ShizukuDocumentController::getAutomaticTargets() const
{
    const ScopedLock lock (resultLock);
    return automaticTargets;
}

bool ShizukuDocumentController::getAuditionAudio (double startSeconds, double endSeconds, bool corrected, AuditionAudio& audio) const
{
    const auto snapshot = getPlaybackData();
    double timelineStart = 0.0;
    {
        const ScopedLock lock (resultLock);
        if (latestResult == nullptr)
            return false;
        timelineStart = latestResult->timelineStartSeconds;
    }
    for (const auto& region : vocalRegions)
    {
        const double regionStart = timelineStart + region.startInAnalysisSeconds;
        const double rate = region.sourceSampleRate;
        const double regionEnd = regionStart + (double) region.numSourceSamples / rate;
        if (startSeconds >= regionEnd || endSeconds <= regionStart)
            continue;
        const auto sourceIt = snapshot->sources.find (region.source);
        if (sourceIt == snapshot->sources.end())
            return false;
        const SourceAudio* excerpt = nullptr;
        if (corrected)
            if (const auto it = snapshot->corrected.find (region.region); it != snapshot->corrected.end())
                excerpt = it->second.get();
        const auto& original = *sourceIt->second;
        const auto first = region.startInSourceSamples + (int64) std::floor ((jmax (startSeconds, regionStart) - regionStart) * rate);
        const auto last = region.startInSourceSamples + (int64) std::ceil ((jmin (endSeconds, regionEnd) - regionStart) * rate);
        audio.sampleRate = rate;
        audio.channels.assign (original.channels.size(), {});
        for (size_t c = 0; c < original.channels.size(); ++c)
            for (auto i = first; i < last; ++i)
            {
                const SourceAudio& from = excerpt != nullptr && i >= excerpt->firstSample && i < excerpt->firstSample + excerpt->numSamples() ? *excerpt : original;
                const auto local = i - from.firstSample;
                audio.channels[c].push_back (local >= 0 && local < from.numSamples() ? from.channels[c][(size_t) local] : 0.0f);
            }
        return last > first;
    }
    return false;
}

//==============================================================================
void ShizukuDocumentController::updatePlaybackData (const std::function<void (PlaybackData&)>& modify)
{
    const ScopedLock lock (playbackDataWriteLock);
    auto next = std::make_shared<PlaybackData> (*playbackData);
    modify (*next);
    retiredPlaybackData.push_back (playbackData);
    std::atomic_store (&playbackData, std::shared_ptr<const PlaybackData> (std::move (next)));
}

void ShizukuDocumentController::loadSourcesNow (const std::vector<ARAAudioSource*>& sources)
{
    const auto snapshot = getPlaybackData();
    std::vector<SourceToLoad> toLoad;
    for (auto* source : sources)
        if (snapshot->sources.count (source) == 0 && source->isSampleAccessEnabled()
            && std::none_of (toLoad.begin(), toLoad.end(), [source] (const SourceToLoad& item) { return item.source == source; }))
            toLoad.push_back ({ source, std::make_unique<ARAAudioSourceReader> (source) });
    if (toLoad.empty())
        return;

    LoadedSources loaded;
    String error;
    readSources (toLoad, loaded, [] { return false; }, error);
    if (! loaded.empty())
        updatePlaybackData ([&loaded] (PlaybackData& data) { data.sources.insert (loaded.begin(), loaded.end()); });
    if (loaded.size() < toLoad.size())
        missingSourcesRequested = true; // retry in the background
}

void ShizukuDocumentController::requestMissingSources() noexcept
{
    missingSourcesRequested = true;
}

void ShizukuDocumentController::startLoadingMissingSources()
{
    if (sourceLoadJob != nullptr || getDocument() == nullptr)
        return;
    const auto snapshot = getPlaybackData();
    std::vector<SourceToLoad> toLoad;
    for (auto* source : getDocument()->getAudioSources<ARAAudioSource>())
        if (snapshot->sources.count (source) == 0 && source->isSampleAccessEnabled() && ! source->getAudioModifications().empty())
            toLoad.push_back ({ source, std::make_unique<ARAAudioSourceReader> (source) });
    if (toLoad.empty())
        return;
    sourceLoadJob = std::make_unique<SourceLoadJob> (*this, std::move (toLoad));
    jobPool.addJob (sourceLoadJob.get(), false);
}

void ShizukuDocumentController::timerCallback()
{
    lastTimerMs = Time::getMillisecondCounter();
    if (missingSourcesRequested.exchange (false))
        startLoadingMissingSources();
    if (restoring)
        continueRestoring();
    // Test hook for hosts driven by a script: analyse as if the button had been pressed.
    if (! analysedFromEnvironment && editingDepth == 0 && ! getTracks().empty()
        && SystemStats::getEnvironmentVariable ("SHIZUKU_TUNE_ARA_ANALYSE_ON_START", {}) == "1")
        analysedFromEnvironment = startAnalysis().isEmpty();

    // Free retired snapshots no renderer holds any more (so the audio thread never frees memory).
    const ScopedLock lock (playbackDataWriteLock);
    retiredPlaybackData.erase (std::remove_if (retiredPlaybackData.begin(), retiredPlaybackData.end(),
                                               [] (const std::shared_ptr<const PlaybackData>& data) { return data.use_count() == 1; }),
                               retiredPlaybackData.end());
}

void ShizukuDocumentController::handleAsyncUpdate()
{
    const auto liveSources = [this]
    {
        std::set<const ARAAudioSource*> live;
        if (auto* document = getDocument())
            for (auto* source : document->getAudioSources<ARAAudioSource>())
                live.insert (source);
        return live;
    };
    const auto publishSources = [&] (const LoadedSources& loaded)
    {
        const auto live = liveSources();
        updatePlaybackData ([&] (PlaybackData& data)
                            {
                                for (const auto& [source, audio] : loaded)
                                    if (live.count (source) != 0)
                                        data.sources[source] = audio;
                            });
    };

    if (sourceLoadJob != nullptr && sourceLoadJob->finished)
    {
        jobPool.waitForJobToFinish (sourceLoadJob.get(), -1);
        if (! sourceLoadJob->loaded.empty())
            publishSources (sourceLoadJob->loaded);
        sourceLoadJob.reset();
    }

    if (analysisJob != nullptr && analysisJob->finished)
    {
        jobPool.waitForJobToFinish (analysisJob.get(), -1);
        if (! analysisJob->loadedSources.empty())
            publishSources (analysisJob->loadedSources);
        bool analysed = false;
        {
            const ScopedLock lock (resultLock);
            if (analysisJob->result != nullptr)
            {
                latestResult = analysisJob->result;
                const auto& analysis = latestResult->analysis;
                statusText = String::fromUTF8 (u8"解析しました: ") + String ((int) analysis.notes.size()) + String::fromUTF8 (u8" 音")
                             + (analysis.hasAccompaniment ? String::fromUTF8 (u8"、キー ") + String (keyName (analysis.key.globalKey)) : String());
                analysed = true;
            }
            else
            {
                statusText = analysisJob->errorText.isNotEmpty() ? analysisJob->errorText : String::fromUTF8 (u8"解析を中止しました。");
            }
        }
        const auto job = std::move (analysisJob);
        if (analysed && job->targets != nullptr && job->correction.revision == correctionRevision && correctionJob == nullptr)
        {
            // Nothing changed meanwhile: the job's own correction is the current one.
            references = job->correction.references; // with the alignments found
            latestReferenceTargets = job->targets;
            {
                const ScopedLock lock (resultLock);
                automaticCorrection = job->automaticCurve;
                automaticTargets = job->automaticNotes;
                latestCorrection = job->edited.curve;
                latestTargets = job->edited.notes;
            }
            adoptRenders (job->renders, *job->edited.curve);
        }
        else if (analysed)
        {
            startCorrection();
        }
    }

    if (correctionJob != nullptr && correctionJob->finished)
    {
        jobPool.waitForJobToFinish (correctionJob.get(), -1);
        if (! correctionPending)
        {
            adoptRenders (correctionJob->results, *correctionJob->curve);
        }
        correctionJob.reset();
        if (correctionPending)
            startRender();
    }
    updateBusy();
    sendChangeMessage();
}

void ShizukuDocumentController::publishCorrected (const std::vector<RegionResult>& results)
{
    updatePlaybackData ([&] (PlaybackData& data)
                        {
                            data.corrected.clear();
                            for (const auto& result : results)
                                if (publishableRegions.count (result.region) != 0)
                                    data.corrected[result.region] = result.audio;
                        });
}

void ShizukuDocumentController::adoptRenders (const std::vector<RegionResult>& results, const CorrectionCurve& curve)
{
    regionRenders.clear();
    for (const auto& result : results)
        if (std::any_of (vocalRegions.begin(), vocalRegions.end(), [&result] (const VocalRegion& region) { return region.region == result.region; }))
            regionRenders[result.region] = result.layered;
    size_t numCorrected = 0, numEdited = 0;
    for (const auto& note : curve.notes)
    {
        numCorrected += note.corrected ? 1 : 0;
        numEdited += note.edited ? 1 : 0;
    }
    const ScopedLock lock (resultLock);
    statusText = String ((int) numCorrected) + " / " + String ((int) curve.notes.size())
                 + String::fromUTF8 (u8" 音を補正（強さ ") + String (roundToInt (correctionSettings.strength * 100.0)) + String::fromUTF8 (u8"%、しきい値 ")
                 + String (roundToInt (correctionSettings.thresholdCents)) + String::fromUTF8 (u8" セント）");
    if (numEdited > 0)
        statusText << String::fromUTF8 (u8"、手直し ") << (int) numEdited << String::fromUTF8 (u8" 音");
}

void ShizukuDocumentController::updateBusy()
{
    needsMessageThread = restoring || correctionPending
                         || (analysisJob != nullptr && analysisJob->correction.revision != correctionRevision);
}

void ShizukuDocumentController::waitForCorrection() const
{
    constexpr uint32 messageThreadTimeoutMs = 2000;
    if (MessageManager::existsAndIsCurrentThread())
        return;
    while (unpublishedJobs.load() > 0
           || (needsMessageThread.load() && Time::getMillisecondCounter() - lastTimerMs.load() < messageThreadTimeoutMs))
        Thread::sleep (5);
}

String ShizukuDocumentController::getStatusText() const
{
    const ScopedLock lock (resultLock);
    return statusText;
}

std::shared_ptr<const TrackAnalysisResult> ShizukuDocumentController::getLatestResult() const
{
    const ScopedLock lock (resultLock);
    return latestResult;
}

std::shared_ptr<const CorrectionCurve> ShizukuDocumentController::getLatestCorrection() const
{
    const ScopedLock lock (resultLock);
    return latestCorrection;
}

std::shared_ptr<const std::vector<NoteWithKey>> ShizukuDocumentController::getLatestTargets() const
{
    const ScopedLock lock (resultLock);
    return latestTargets;
}

//==============================================================================
void ShizukuDocumentController::willBeginEditing (ARADocument*)
{
    ++editingDepth;
    processBlockLock.enterWrite();
}

void ShizukuDocumentController::didEndEditing (ARADocument*)
{
    processBlockLock.exitWrite();
    --editingDepth;
    chooseDefaultTracks();
    missingSourcesRequested = true;
    if (restoring)
        continueRestoring(); // at once: a bounce may start before the first timer callback
    sendChangeMessage();
}

void ShizukuDocumentController::willDestroyRegionSequence (ARARegionSequence* sequence)
{
    if (accompanimentTrack == sequence)
        accompanimentTrack = nullptr;
    if (vocalTrack == sequence)
        vocalTrack = nullptr;
    referenceChoiceByTrack.erase (sequence);
}

void ShizukuDocumentController::didEnableAudioSourceSamplesAccess (ARAAudioSource*, bool enable)
{
    if (enable)
        missingSourcesRequested = true;
}

void ShizukuDocumentController::doUpdateAudioSourceContent (ARAAudioSource* source, ARAContentUpdateScopes scopeFlags)
{
    if (scopeFlags.affectSamples())
    {
        updatePlaybackData ([source] (PlaybackData& data) { data.sources.erase (source); });
        missingSourcesRequested = true;
    }
}

void ShizukuDocumentController::willDestroyAudioSource (ARAAudioSource* source)
{
    updatePlaybackData ([source] (PlaybackData& data) { data.sources.erase (source); });
    vocalRegions.erase (std::remove_if (vocalRegions.begin(), vocalRegions.end(),
                                        [source] (const VocalRegion& region) { return region.source == source; }),
                        vocalRegions.end());
}

void ShizukuDocumentController::willDestroyPlaybackRegion (ARAPlaybackRegion* region)
{
    regionRenders.erase (region);
    updatePlaybackData ([this, region] (PlaybackData& data)
                        {
                            publishableRegions.erase (region);
                            data.corrected.erase (region);
                        });
    vocalRegions.erase (std::remove_if (vocalRegions.begin(), vocalRegions.end(),
                                        [region] (const VocalRegion& entry) { return entry.region == region; }),
                        vocalRegions.end());
}

ARAPlaybackRenderer* ShizukuDocumentController::doCreatePlaybackRenderer() noexcept
{
    return new ShizukuPlaybackRenderer (getDocumentController(), *this);
}

//==============================================================================
String ShizukuDocumentController::stateToJson()
{
    const auto tracks = getTracks();
    const auto describe = [&tracks] (ARARegionSequence* track) -> var
    {
        const auto it = std::find (tracks.begin(), tracks.end(), track);
        if (it == tracks.end())
            return {};
        auto object = std::make_unique<DynamicObject>();
        object->setProperty ("index", (int) (it - tracks.begin()));
        object->setProperty ("name", getTrackName (*track));
        return var (object.release());
    };
    auto object = std::make_unique<DynamicObject>();
    object->setProperty ("format", stateFormat);
    object->setProperty ("formatVersion", 1);
    object->setProperty ("strength", correctionSettings.strength);
    object->setProperty ("thresholdCents", correctionSettings.thresholdCents);
    Array<var> paths, choices;
    for (const auto& path : references.getPaths())
        paths.add (path);
    object->setProperty ("references", paths);
    if (restoring) // saved again before the tracks could be found: keep what the project had
    {
        for (const auto* name : { "vocalTrack", "accompanimentTrack", "referenceChoices" })
            object->setProperty (name, restoredState[name]);
    }
    else
    {
        object->setProperty ("vocalTrack", describe (vocalTrack));
        object->setProperty ("accompanimentTrack", describe (accompanimentTrack));
        for (auto* track : tracks)
            if (const auto it = referenceChoiceByTrack.find (track); it != referenceChoiceByTrack.end())
            {
                auto choice = describe (track);
                choice.getDynamicObject()->setProperty ("choice", it->second);
                choices.add (choice);
            }
        object->setProperty ("referenceChoices", choices);
    }
    object->setProperty ("edits", String::fromUTF8 (toJson (getNoteEdits()).c_str()));
    return JSON::toString (var (object.release()));
}

void ShizukuDocumentController::restoreStateFromJson (const String& text)
{
    const auto state = JSON::parse (text);
    const bool complete = state["format"].toString() == stateFormat; // else: hand edits only (written by 0.1)
    const auto edits = complete ? state["edits"].toString() : text;
    try
    {
        noteEditHistory.reset (edits.trim().isEmpty() ? NoteEditDocument {} : parseNoteEdits (edits.toStdString()));
    }
    catch (const std::exception& error)
    {
        araDiagnostic ("could not read the saved hand edits: " + String (error.what()));
        noteEditHistory.reset ({});
    }
    restoredState = var();
    if (complete)
    {
        restoredState = state;
        correctionSettings.strength = state.getProperty ("strength", correctionSettings.strength);
        correctionSettings.thresholdCents = state.getProperty ("thresholdCents", correctionSettings.thresholdCents);
        references.clear();
        latestReferenceTargets.reset();
        if (const auto* paths = state["references"].getArray())
            for (const auto& path : *paths)
                if (const auto error = references.add (File (path.toString())); error.isNotEmpty())
                    araDiagnostic ("could not read a saved reference: " + error);
    }
    restoring = complete || hasNoteEdits (getNoteEdits());
    lastTimerMs = Time::getMillisecondCounter();
    updateBusy();
}

ARARegionSequence* ShizukuDocumentController::findTrack (const var& description)
{
    if (! description.isObject())
        return nullptr;
    const auto tracks = getTracks();
    const auto name = description["name"].toString();
    const int index = description["index"];
    if (isPositiveAndBelow (index, (int) tracks.size()) && getTrackName (*tracks[(size_t) index]) == name)
        return tracks[(size_t) index];
    for (auto* track : tracks)
        if (getTrackName (*track) == name)
            return track;
    return nullptr;
}

// At the end of the host's editing, then retried from the timer until the host has set up the tracks and lets us read their samples.
void ShizukuDocumentController::continueRestoring()
{
    if (editingDepth > 0 || analysisJob != nullptr || getTracks().empty())
        return;
    if (restoredState.isObject())
    {
        if (auto* track = findTrack (restoredState["vocalTrack"]))
            vocalTrack = track;
        vocalChosenByUser = true;
        accompanimentTrack = findTrack (restoredState["accompanimentTrack"]);
        accompanimentChosenByUser = true;
        if (const auto* choices = restoredState["referenceChoices"].getArray())
            for (const auto& choice : *choices)
                if (auto* track = findTrack (choice))
                    referenceChoiceByTrack[track] = choice["choice"];
    }
    if (startAnalysis().isNotEmpty())
        return;
    restoring = false;
    restoredState = var();
    updateBusy();
}

bool ShizukuDocumentController::doRestoreObjectsFromStream (ARAInputStream& input, const ARARestoreObjectsFilter* filter) noexcept
{
    const auto text = input.readEntireStreamAsString();
    araDiagnostic ("restore: " + String (text.length()) + " characters, document data: " + String ((int) filter->shouldRestoreDocumentData()));
    if (input.failed())
        return false;
    if (text.trim().isNotEmpty())
        restoreStateFromJson (text);
    return true;
}

bool ShizukuDocumentController::doStoreObjectsToStream (ARAOutputStream& output, const ARAStoreObjectsFilter* filter) noexcept
{
    const bool used = restoring || analysisJob != nullptr || getLatestResult() != nullptr || hasNoteEdits (getNoteEdits());
    araDiagnostic ("store: in use: " + String ((int) used) + ", document data: " + String ((int) filter->shouldStoreDocumentData())
                   + ", modifications: " + String ((int) filter->getAudioModificationsToStore().size()));
    return ! used || output.writeText (stateToJson(), false, false, nullptr);
}

} // namespace shizuku
