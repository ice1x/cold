#include "dsp/Engine.h"

#include <algorithm>
#include <cmath>

namespace cold::dsp
{

Engine::Engine()
{
    setPolyphony(8);
}

void Engine::prepare(double newHostSampleRate)
{
    if (newHostSampleRate > 0.0)
        hostSampleRate = newHostSampleRate;

    for (auto& l : lfos)
        l.setSampleRate(hostSampleRate);
    bitCrusher.prepare(hostSampleRate);
    saturator.prepare(hostSampleRate);
    compressor.prepare(hostSampleRate);

    for (int i = 0; i < polyphony(); ++i)
        configureVoice(i, currentIndex);
}

void Engine::setPolyphony(int numVoices)
{
    const auto count = static_cast<size_t>(std::max(1, numVoices));
    voices.resize(count);
    voiceNote.resize(count, -1);
    voiceAge.resize(count, 0);
    voiceLayers.resize(count);

    for (size_t i = 0; i < count; ++i)
        configureVoice(static_cast<int>(i), currentIndex);
}

void Engine::setSample(const float* const* channels, int numChannels, int numFrames,
                       double newSourceSampleRate)
{
    setSampleList({SampleRef{channels, numChannels, numFrames, newSourceSampleRate}});
}

void Engine::setSampleList(const std::vector<SampleRef>& sampleList)
{
    samples = sampleList;
    baseSampleIndex = std::clamp(baseSampleIndex, 0, std::max(0, sampleCount() - 1));
    currentIndex = baseSampleIndex;

    // A new sample set invalidates the loop window and every in-flight note.
    loopStartFrame = 0;
    loopEndFrame = 0;
    reset();

    for (int i = 0; i < polyphony(); ++i)
        configureVoice(i, currentIndex);
}

void Engine::setBaseSampleIndex(int index)
{
    baseSampleIndex = std::clamp(index, 0, std::max(0, sampleCount() - 1));
}

void Engine::setSelectRange(int first, int count) noexcept
{
    selectFirst = std::max(0, first);
    selectCount = count;
}

void Engine::setLayerMode(LayerMode newMode)
{
    layerStackMode = newMode;
}

void Engine::setLayers(const std::vector<Layer>& newLayers)
{
    layers = newLayers;
    refreshLayerVoices();
}

void Engine::refreshLayerVoices()
{
    for (size_t i = 0; i < voices.size(); ++i)
    {
        const auto playing = voiceLayers[i];
        if (playing.position < 0 || !voices[i].isActive())
            continue;
        // The list can shrink (mute / solo), so fall back to a search by sample. A
        // layer that left the list keeps the settings it was triggered with.
        const auto matches = [&playing](const Layer& l)
        { return l.sampleIndex == playing.sampleIndex; };
        const auto position = static_cast<size_t>(playing.position);
        if (position < layers.size() && matches(layers[position]))
            applyLayerSettings(i, layers[position]);
        else if (const auto it = std::find_if(layers.begin(), layers.end(), matches);
                 it != layers.end())
            applyLayerSettings(i, *it);
    }
}

void Engine::applyLayerSettings(size_t voiceIndex, const Layer& layer)
{
    auto& voice = voices[voiceIndex];
    auto& state = voiceLayers[voiceIndex];

    if (layer.filterOverride)
        voice.setFilter(layer.cutoffHz, layer.resonance, layer.type);
    else if (state.ownFilter)
    {
        voice.setFilterEnabled(filterEnabled);
        if (filterEnabled)
            voice.setFilter(filterCutoff, filterResonance, filterType);
    }
    state.ownFilter = layer.filterOverride;

    // Curves and velocity stay shared.
    state.ownAmp = layer.ampOverride;
    state.amp = {layer.ampDelay, layer.ampAttack,  layer.ampHold,
                 layer.ampDecay, layer.ampSustain, layer.ampRelease};
    applyAmpEnvelope(voiceIndex);
}

namespace
{
// Move an envelope time along its knob: `travel` = 1 is the whole range.
float moveStageTime(float seconds, float travel)
{
    if (travel == 0.0f)
        return seconds;
    const float skew =
        std::log(0.5f) / std::log(Engine::kMidStageSeconds / Engine::kMaxStageSeconds);
    const float knob = std::pow(std::max(0.0f, seconds) / Engine::kMaxStageSeconds, skew);
    return Engine::kMaxStageSeconds * std::pow(std::clamp(knob + travel, 0.0f, 1.0f), 1.0f / skew);
}

constexpr std::array<ModDestination, 5> kAmpDestinations{
    ModDestination::AmpAttack, ModDestination::AmpHold, ModDestination::AmpDecay,
    ModDestination::AmpSustain, ModDestination::AmpRelease};
} // namespace

void Engine::applyAmpEnvelope(size_t voiceIndex)
{
    const auto& state = voiceLayers[voiceIndex];
    const AmpShape amp = state.ownAmp ? state.amp : AmpShape{ampDelay, ampAttack,  ampHold,
                                                             ampDecay, ampSustain, ampRelease};
    auto& voice = voices[voiceIndex];
    voice.setAmpEnvelope(moveStageTime(amp.attack, ampMod[0]), moveStageTime(amp.decay, ampMod[2]),
                         std::clamp(amp.sustain + ampMod[3], 0.0f, 1.0f),
                         moveStageTime(amp.release, ampMod[4]));
    voice.setAmpEnvelopeDAH(amp.delay, moveStageTime(amp.hold, ampMod[1]));
}

void Engine::readAmpModulation()
{
    ampMod.fill(0.0f);
    for (size_t l = 0; l < modMatrices.size(); ++l)
        if (modMatrices[l].hasRoutes())
        {
            const float source = lfos[l].peek() * (l == 0 ? lfo1DepthScale : 1.0f);
            for (size_t d = 0; d < ampMod.size(); ++d)
                ampMod[d] += modMatrices[l].sum(kAmpDestinations[d], source);
        }
}

void Engine::setLoopMode(SampleVoice::LoopMode mode)
{
    loopMode = mode;
    for (int i = 0; i < polyphony(); ++i)
        voices[static_cast<size_t>(i)].setLoopMode(mode);
}

void Engine::setReverse(bool shouldReverse)
{
    reversePlayback = shouldReverse;
    for (int i = 0; i < polyphony(); ++i)
        voices[static_cast<size_t>(i)].setReversed(shouldReverse);
}

void Engine::setLoopPoints(int startFrame, int endFrame)
{
    loopStartFrame = startFrame;
    loopEndFrame = endFrame;
    for (int i = 0; i < polyphony(); ++i)
        voices[static_cast<size_t>(i)].setLoopPoints(startFrame, endFrame);
}

void Engine::setAmpEnvelope(float attackSeconds, float decaySeconds, float sustainLevel,
                            float releaseSeconds)
{
    ampAttack = attackSeconds;
    ampDecay = decaySeconds;
    ampSustain = sustainLevel;
    ampRelease = releaseSeconds;
    for (size_t i = 0; i < voices.size(); ++i)
        if (!voiceLayers[i].ownAmp)
            applyAmpEnvelope(i);
}

void Engine::setAmpEnvelopeDAH(float delaySeconds, float holdSeconds)
{
    ampDelay = delaySeconds;
    ampHold = holdSeconds;
    for (size_t i = 0; i < voices.size(); ++i)
        if (!voiceLayers[i].ownAmp)
            applyAmpEnvelope(i);
}

void Engine::setAmpCurves(float attackCurve, float decayCurve, float releaseCurve)
{
    ampAttackCurve = attackCurve;
    ampDecayCurve = decayCurve;
    ampReleaseCurve = releaseCurve;
    for (int i = 0; i < polyphony(); ++i)
        voices[static_cast<size_t>(i)].setAmpCurves(ampAttackCurve, ampDecayCurve, ampReleaseCurve);
}

void Engine::setAmpVelocity(float sensitivity)
{
    ampVelocity = sensitivity;
    for (int i = 0; i < polyphony(); ++i)
        voices[static_cast<size_t>(i)].setAmpVelocity(ampVelocity);
}

void Engine::setFilter(float cutoffHz, float resonance, float type)
{
    filterEnabled = true;
    filterCutoff = cutoffHz;
    filterResonance = resonance;
    filterType = type;
    for (size_t i = 0; i < voices.size(); ++i)
        if (!voiceLayers[i].ownFilter)
            voices[i].setFilter(cutoffHz, resonance, type);
}

namespace
{
[[nodiscard]] bool validLfo(int index)
{
    return index >= 0 && index < Engine::kNumLfos;
}
} // namespace

void Engine::setLfo(int index, LfoShape shape, float rateHz, float depth)
{
    if (!validLfo(index))
        return;
    auto& l = lfos[static_cast<size_t>(index)];
    l.setShape(shape);
    l.setRate(rateHz);
    l.setDepth(depth);
    lfoBaseRate[static_cast<size_t>(index)] = rateHz;
}

void Engine::setLfoTrigMode(int index, LfoTrigMode mode)
{
    if (validLfo(index))
        lfos[static_cast<size_t>(index)].setTrigMode(mode);
}

void Engine::setLfoCustomShape(int index, const float* points, int count)
{
    if (validLfo(index))
        lfos[static_cast<size_t>(index)].setCustomShape(points, count);
}

void Engine::setLfoPhase(int index, float phase)
{
    if (validLfo(index))
        lfos[static_cast<size_t>(index)].setPhaseOffset(phase);
}

void Engine::setLfoSlew(int index, float slew)
{
    if (validLfo(index))
        lfos[static_cast<size_t>(index)].setSlew(slew);
}

void Engine::setLfoFade(int index, float fade)
{
    if (validLfo(index))
        lfos[static_cast<size_t>(index)].setFade(fade);
}

void Engine::addModRoute(int index, ModDestination destination, float amount, int layer)
{
    if (!validLfo(index))
        return;
    modMatrices[static_cast<size_t>(index)].addRoute(destination, amount, layer);
    if (destination == ModDestination::SampleSelect)
        lfoToSampleSelect[static_cast<size_t>(index)] = amount; // read at note time
}

void Engine::clearModRoutes()
{
    for (auto& m : modMatrices)
        m.clearRoutes();
    lfoToSampleSelect.fill(0.0f);
}

void Engine::setModEnvelope(float attackSeconds, float decaySeconds, float sustainLevel,
                            float releaseSeconds)
{
    modAttack = attackSeconds;
    modDecay = decaySeconds;
    modSustain = sustainLevel;
    modRelease = releaseSeconds;
    for (int i = 0; i < polyphony(); ++i)
        voices[static_cast<size_t>(i)].setModEnvelope(modAttack, modDecay, modSustain, modRelease);
}

void Engine::setModRouting(float toCutoffOctaves, float toTypeOffset)
{
    modToCutoff = toCutoffOctaves;
    modToType = toTypeOffset;
    for (int i = 0; i < polyphony(); ++i)
        voices[static_cast<size_t>(i)].setModRouting(modToCutoff, modToType);
}

void Engine::setPitchEnvelope(float amountSemitones, float decaySeconds)
{
    pitchEnvAmount = amountSemitones;
    pitchEnvDecay = decaySeconds;
    for (int i = 0; i < polyphony(); ++i)
        voices[static_cast<size_t>(i)].setPitchEnvelope(pitchEnvAmount, pitchEnvDecay);
}

void Engine::setVelToPitch(float semitones)
{
    velToPitch = semitones;
    for (int i = 0; i < polyphony(); ++i)
        voices[static_cast<size_t>(i)].setVelToPitch(velToPitch);
}

void Engine::setVelToCutoff(float octaves)
{
    velToCutoff = octaves;
    for (int i = 0; i < polyphony(); ++i)
        voices[static_cast<size_t>(i)].setVelToCutoff(velToCutoff);
}

void Engine::setHumanize(float pitchCents, float levelDb)
{
    humanizePitch = pitchCents;
    humanizeLevel = levelDb;
    for (int i = 0; i < polyphony(); ++i)
        voices[static_cast<size_t>(i)].setHumanize(humanizePitch, humanizeLevel);
}

void Engine::setPitchBend(float semitones)
{
    pitchBend = semitones;
    for (int i = 0; i < polyphony(); ++i)
        voices[static_cast<size_t>(i)].setBendSemitones(pitchBend);
}

void Engine::setWheelCutoff(float octaves)
{
    wheelCutoff = octaves;
    for (int i = 0; i < polyphony(); ++i)
        voices[static_cast<size_t>(i)].setWheelCutoff(wheelCutoff);
}

void Engine::setCompressor(bool enabled, float thresholdDb, float ratio, float attackSeconds,
                           float releaseSeconds, float makeupDb)
{
    compressor.setParameters(thresholdDb, ratio, attackSeconds, releaseSeconds, makeupDb);
    compressor.setEnabled(enabled);
}

void Engine::setSaturator(bool enabled, float drive, float mix)
{
    saturator.setParameters(drive, mix);
    saturator.setEnabled(enabled);
}

void Engine::setBitCrusher(bool enabled, float bits, int downsample)
{
    bitCrusher.setParameters(bits, downsample);
    bitCrusher.setEnabled(enabled);
}

void Engine::setOutput(float gain, float pan)
{
    outGain = gain;
    outPan = std::clamp(pan, -1.0f, 1.0f);
}

void Engine::configureVoice(int voiceIndex, int sampleIndex)
{
    auto& voice = voices[static_cast<size_t>(voiceIndex)];
    voiceLayers[static_cast<size_t>(voiceIndex)] = {};
    voice.prepare(hostSampleRate);

    if (sampleIndex >= 0 && sampleIndex < sampleCount() &&
        samples[static_cast<size_t>(sampleIndex)].valid())
    {
        const auto& s = samples[static_cast<size_t>(sampleIndex)];
        voice.setSample(s.channels, s.numChannels, s.numFrames, s.sampleRate);
    }
    voice.setLoopMode(loopMode);
    voice.setReversed(reversePlayback);
    if (loopEndFrame > loopStartFrame)
        voice.setLoopPoints(loopStartFrame, loopEndFrame);
    applyAmpEnvelope(static_cast<size_t>(voiceIndex));
    voice.setAmpCurves(ampAttackCurve, ampDecayCurve, ampReleaseCurve);
    voice.setAmpVelocity(ampVelocity);
    voice.setModEnvelope(modAttack, modDecay, modSustain, modRelease);
    voice.setPitchEnvelope(pitchEnvAmount, pitchEnvDecay);
    voice.setVelToPitch(velToPitch);
    voice.setVelToCutoff(velToCutoff);
    voice.setHumanize(humanizePitch, humanizeLevel);
    voice.setBendSemitones(pitchBend);
    voice.setWheelCutoff(wheelCutoff);
    // A distinct non-zero seed per voice so the pool's humanize sequences diverge.
    voice.seedHumanize(0x9E3779B9u + static_cast<unsigned int>(voiceIndex) * 0x85EBCA6Bu + 1u);
    voice.setModRouting(modToCutoff, modToType);
    voice.setFilterEnabled(filterEnabled);
    if (filterEnabled)
        voice.setFilter(filterCutoff, filterResonance, filterType);
    // No per-layer band filter by default; triggerLayer re-enables it per layer, and
    // the Single/Select path leaves it off (so a reused voice never keeps a stale band).
    voice.setLowCut(false, 20.0f);
    voice.setHighCut(false, 20000.0f);
}

int Engine::selectSampleIndex() const
{
    // The select range: the whole list, or the part set by setSelectRange.
    const int first = std::clamp(selectFirst, 0, std::max(0, sampleCount() - 1));
    const int end =
        selectCount < 0 ? sampleCount() : std::clamp(first + selectCount, first, sampleCount());
    const int base = std::clamp(baseSampleIndex, first, std::max(first, end - 1));
    // Sum of every LFO's sample-select offset at this note.
    float offsetSum = 0.0f;
    bool routed = false;
    for (int i = 0; i < kNumLfos; ++i)
    {
        const float amount = lfoToSampleSelect[static_cast<size_t>(i)];
        if (std::abs(amount) < 1.0e-6f)
            continue;
        routed = true;
        const float scale = i == 0 ? lfo1DepthScale : 1.0f;
        offsetSum += lfos[static_cast<size_t>(i)].peek() * scale * amount;
    }
    if (end - first <= 1 || !routed)
        return base;

    // Read the LFO at the trig and step that many LOADED samples away from the base
    // (LFO -> sample slot). Empty slots are skipped, so an offset never
    // lands on a hole and silences the hit. Two passes, no allocation (audio thread).
    int loaded = 0;
    int baseRank = 0; // rank of the base (or the nearest loaded slot below it)
    for (int i = first; i < end; ++i)
        if (samples[static_cast<size_t>(i)].valid())
        {
            if (i <= base)
                baseRank = loaded;
            ++loaded;
        }
    if (loaded == 0)
        return base;

    const int offset = static_cast<int>(std::lround(offsetSum));
    const int rank = std::clamp(baseRank + offset, 0, loaded - 1);
    for (int i = first, r = 0; i < end; ++i)
        if (samples[static_cast<size_t>(i)].valid())
        {
            if (r == rank)
                return i;
            ++r;
        }
    return base;
}

int Engine::allocateVoice()
{
    // Prefer an idle voice.
    for (int i = 0; i < polyphony(); ++i)
        if (!voices[static_cast<size_t>(i)].isActive())
            return i;

    // Otherwise steal the oldest-started voice.
    int oldest = 0;
    for (int i = 1; i < polyphony(); ++i)
        if (voiceAge[static_cast<size_t>(i)] < voiceAge[static_cast<size_t>(oldest)])
            oldest = i;
    return oldest;
}

void Engine::noteOn(int midiNote, float velocity, int rootNote)
{
    if (samples.empty())
        return;

    // Apply the LFO's trig-mode reaction to this note before anything reads it, so
    // Trig/Hold/OneShot affect the sample-select peek and the block modulation.
    for (auto& l : lfos)
        l.noteTrigger();
    readAmpModulation(); // the first envelope stage starts with the note

    if (layerStackMode == LayerMode::Stack && !layers.empty())
    {
        triggerStack(midiNote, velocity, rootNote);
        return;
    }
    if (layerStackMode == LayerMode::RoundRobin && !layers.empty())
    {
        triggerRoundRobin(midiNote, velocity, rootNote);
        return;
    }
    if (layerStackMode == LayerMode::Velocity && !layers.empty())
    {
        triggerVelocity(midiNote, velocity, rootNote);
        return;
    }

    // Select mode: pick the sample for this trig (LFO/mod -> sample-select) and
    // hand it to the allocated voice, re-applying the voice config for the chosen
    // sample. Gate on the *selected* slot (not slot 0): with layering, a track is
    // fed the whole bank and earlier slots may be empty, but its base slot loaded.
    currentIndex = selectSampleIndex();
    if (currentIndex < 0 || currentIndex >= sampleCount() ||
        !samples[static_cast<size_t>(currentIndex)].valid())
        return;

    const int index = allocateVoice();
    configureVoice(index, currentIndex);
    voiceLayers[static_cast<size_t>(index)].sampleIndex = currentIndex;
    voiceNote[static_cast<size_t>(index)] = midiNote;
    voiceAge[static_cast<size_t>(index)] = ++noteCounter;
    auto& voice = voices[static_cast<size_t>(index)];
    voice.setTuneSemitones(0.0f); // Select: no per-layer tune
    voice.setPan(0.0f);           // Select: centred (unity fan-out)
    voice.startNote(midiNote, velocity, rootNote);
}

bool Engine::layerPlayable(const Layer& layer) const
{
    return layer.enabled && layer.sampleIndex >= 0 && layer.sampleIndex < sampleCount() &&
           samples[static_cast<size_t>(layer.sampleIndex)].valid();
}

void Engine::triggerLayer(const Layer& layer, int midiNote, float velocity, int rootNote)
{
    // Fire one layer on its own voice: its sample, per-layer gain (scales velocity),
    // per-layer tune (semitones, independent of the pitch mod channel) and pan.
    const int index = allocateVoice();
    configureVoice(index, layer.sampleIndex);
    voiceNote[static_cast<size_t>(index)] = midiNote;
    voiceAge[static_cast<size_t>(index)] = ++noteCounter;

    auto& voice = voices[static_cast<size_t>(index)];
    voice.setTuneSemitones(layer.tuneSemitones);
    voice.setPan(layer.pan);
    voiceLayers[static_cast<size_t>(index)] = {static_cast<int>(&layer - layers.data()),
                                               layer.sampleIndex};
    applyLayerSettings(static_cast<size_t>(index), layer);
    voice.setReversed(layer.reversed); // per-layer reverse (overrides the shared flag)
    voice.setLowCut(layer.lowCutOn, layer.lowCutHz);
    voice.setHighCut(layer.highCutOn, layer.highCutHz);
    voice.startNote(midiNote, std::clamp(velocity * layer.gain, 0.0f, 1.0f), rootNote);
    currentIndex = layer.sampleIndex; // last sounding layer, for queries
}

void Engine::triggerStack(int midiNote, float velocity, int rootNote)
{
    // Trigger every enabled, valid layer together (a drum built from layers).
    for (const auto& layer : layers)
        if (layerPlayable(layer))
            triggerLayer(layer, midiNote, velocity, rootNote);
}

void Engine::triggerRoundRobin(int midiNote, float velocity, int rootNote)
{
    // Trigger ONE playable layer per trig, advancing round-robin over the enabled,
    // valid layers so consecutive hits alternate takes (anti-machine-gun). Disabled
    // / out-of-range layers are skipped without consuming a step.
    const int count = static_cast<int>(layers.size());
    for (int step = 0; step < count; ++step)
    {
        const int idx = ((roundRobinCursor % count) + count) % count;
        roundRobinCursor = idx + 1;
        const auto& layer = layers[static_cast<size_t>(idx)];
        if (layerPlayable(layer))
        {
            triggerLayer(layer, midiNote, velocity, rootNote);
            return;
        }
    }
}

void Engine::triggerVelocity(int midiNote, float velocity, int rootNote)
{
    // Trigger ONE layer chosen by hit strength. Gather the playable layers in order
    // (layer 0 = softest), then split [0, 1] into equal velocity bands over them and
    // fire the band the velocity falls into. Full velocity clamps to the last layer.
    std::vector<const Layer*> playable;
    playable.reserve(layers.size());
    for (const auto& layer : layers)
        if (layerPlayable(layer))
            playable.push_back(&layer);
    if (playable.empty())
        return;

    const int count = static_cast<int>(playable.size());
    const float v = std::clamp(velocity, 0.0f, 1.0f);
    int band = static_cast<int>(v * static_cast<float>(count));
    band = std::clamp(band, 0, count - 1);
    triggerLayer(*playable[static_cast<size_t>(band)], midiNote, velocity, rootNote);
}

void Engine::noteOff(int midiNote)
{
    for (int i = 0; i < polyphony(); ++i)
    {
        if (voiceNote[static_cast<size_t>(i)] == midiNote &&
            voices[static_cast<size_t>(i)].isActive())
        {
            voices[static_cast<size_t>(i)].stopNote();
            voiceNote[static_cast<size_t>(i)] = -1;
        }
    }
}

void Engine::stopAllNotes()
{
    for (int i = 0; i < polyphony(); ++i)
    {
        auto& voice = voices[static_cast<size_t>(i)];
        if (voice.isActive())
        {
            voice.stopNote();
            if (!voice.isActive())
                voiceNote[static_cast<size_t>(i)] = -1;
        }
    }
}

void Engine::reset()
{
    for (int i = 0; i < polyphony(); ++i)
    {
        voices[static_cast<size_t>(i)].reset();
        voiceNote[static_cast<size_t>(i)] = -1;
        voiceAge[static_cast<size_t>(i)] = 0;
    }
    noteCounter = 0;
    roundRobinCursor = 0;
}

void Engine::renderNextBlock(float* const* out, int numOutChannels, int startSample, int numSamples)
{
    // Advance every LFO that has routes (so sample-select's note-time peek keeps
    // moving) and sum their modulation. LFO 2 is read first because it can change
    // LFO 1's speed and depth for this block.
    bool anyRoutes = false;
    float pitchSemitones = 0.0f;
    float cutoffOctaves = 0.0f;
    float typeOffset = 0.0f;
    float resonanceOffset = 0.0f;
    float levelDb = 0.0f;
    float pan = 0.0f;
    std::array<float, 2> send{};
    std::array<float, kModLayers> layerDb{};
    std::array<float, kModLayers> layerPan{};
    std::array<float, kModLayers> layerTune{};
    float loopStart = 0.0f;
    float loopEnd = 0.0f;
    ampMod.fill(0.0f);
    float lfo1SpeedOctaves = 0.0f;
    float lfo1DepthOffset = 0.0f;
    for (int l = kNumLfos - 1; l >= 0; --l)
    {
        const auto& matrix = modMatrices[static_cast<size_t>(l)];
        if (!matrix.hasRoutes())
            continue;
        anyRoutes = true;
        auto& lfo = lfos[static_cast<size_t>(l)];
        float source = 0.0f;
        if (l == 0)
        {
            lfo.setRate(lfoBaseRate[0] * std::pow(2.0f, lfo1SpeedOctaves));
            lfo1DepthScale = std::clamp(1.0f + lfo1DepthOffset, 0.0f, 2.0f);
            source = lfo.advance(numSamples) * lfo1DepthScale;
        }
        else
        {
            source = lfo.advance(numSamples);
            lfo1SpeedOctaves += matrix.sum(ModDestination::LfoSpeed, source);
            lfo1DepthOffset += matrix.sum(ModDestination::LfoDepth, source);
        }
        pitchSemitones += matrix.apply(filterCutoff, filterType, source).pitchSemitones;
        const auto fmod = matrix.filterMod(source); // relative filter deltas
        cutoffOctaves += fmod.cutoffOctaves;
        typeOffset += fmod.typeOffset;
        resonanceOffset += matrix.sum(ModDestination::Resonance, source);
        levelDb += matrix.sum(ModDestination::Level, source);
        pan += matrix.sum(ModDestination::Pan, source);
        for (int layer = 0; layer < kModLayers; ++layer)
        {
            const auto n = static_cast<size_t>(layer);
            layerDb[n] += matrix.sum(ModDestination::LayerLevel, source, layer);
            layerPan[n] += matrix.sum(ModDestination::LayerPan, source, layer);
            layerTune[n] += matrix.sum(ModDestination::LayerTune, source, layer);
        }
        for (size_t d = 0; d < ampMod.size(); ++d)
            ampMod[d] += matrix.sum(kAmpDestinations[d], source);
        loopStart += matrix.sum(ModDestination::LoopStart, source);
        loopEnd += matrix.sum(ModDestination::LoopEnd, source);
        send[0] += matrix.sum(ModDestination::DelaySend, source);
        send[1] += matrix.sum(ModDestination::ReverbSend, source);
    }
    if (!modMatrices[1].hasRoutes())
        lfo1DepthScale = 1.0f;
    modLevelDb = levelDb;
    modPan = pan;
    modSend = send;
    // One more pass after the last route is removed puts the voices back.
    if (anyRoutes || voicesModulated)
    {
        for (int i = 0; i < polyphony(); ++i)
        {
            auto& voice = voices[static_cast<size_t>(i)];
            const int layer = voiceLayers[static_cast<size_t>(i)].sampleIndex;
            const bool isLayer = layer >= 0 && layer < kModLayers;
            const auto n = static_cast<size_t>(isLayer ? layer : 0);
            voice.setPitchModSemitones(pitchSemitones + (isLayer ? layerTune[n] : 0.0f));
            voice.setLevelPanMod(isLayer ? std::pow(10.0f, layerDb[n] / 20.0f) : 1.0f,
                                 isLayer ? layerPan[n] : 0.0f);
            voice.setLoopMod(loopStart, loopEnd);
            applyAmpEnvelope(static_cast<size_t>(i));
            // Modulate each voice around its OWN base filter, so stacked layers with
            // independent filters stay independent under the shared track LFOs.
            voice.setFilterLfoMod(cutoffOctaves, typeOffset, resonanceOffset);
        }
    }
    voicesModulated = anyRoutes;

    // The output level / pan this block, including any LFO modulation.
    const float gainNow = outGain * std::pow(10.0f, modLevelDb / 20.0f);
    const float panNow = std::clamp(outPan + modPan, -1.0f, 1.0f);
    const bool outputTrim = gainNow != 1.0f || panNow != 0.0f;
    if (!compressor.enabled() && !saturator.enabled() && !bitCrusher.enabled() && !outputTrim)
    {
        // Fast path: voices sum straight into the output, no scratch buffer.
        for (auto& voice : voices)
            voice.renderNextBlock(out, numOutChannels, startSample, numSamples);
        return;
    }

    // FX path: render the whole track into a cleared scratch buffer, run the
    // per-track bit crusher, then saturator, then compressor over it (each a no-op if
    // disabled), then sum the result into the output.
    const auto ch = static_cast<size_t>(numOutChannels);
    if (compBuffer.size() < ch)
        compBuffer.resize(ch);
    compPtrs.clear();
    for (int c = 0; c < numOutChannels; ++c)
    {
        auto& row = compBuffer[static_cast<size_t>(c)];
        if (static_cast<int>(row.size()) < numSamples)
            row.resize(static_cast<size_t>(numSamples));
        std::fill_n(row.data(), numSamples, 0.0f);
        compPtrs.push_back(row.data());
    }

    for (auto& voice : voices)
        voice.renderNextBlock(compPtrs.data(), numOutChannels, 0, numSamples);

    bitCrusher.processBlock(compPtrs.data(), numOutChannels, numSamples);
    saturator.processBlock(compPtrs.data(), numOutChannels, numSamples);
    compressor.processBlock(compPtrs.data(), numOutChannels, numSamples);

    // Sum into the output, applying the per-track output level + balance (same law as
    // the per-voice pan: centre keeps both sides at unity).
    const float panL = panNow > 0.0f ? 1.0f - panNow : 1.0f;
    const float panR = panNow < 0.0f ? 1.0f + panNow : 1.0f;
    for (int c = 0; c < numOutChannels; ++c)
    {
        const float g = gainNow * (c == 0 ? panL : (c == 1 ? panR : 1.0f));
        for (int n = 0; n < numSamples; ++n)
            out[c][startSample + n] += compPtrs[static_cast<size_t>(c)][n] * g;
    }
}

int Engine::activeVoiceCount() const
{
    int count = 0;
    for (const auto& voice : voices)
        if (voice.isActive())
            ++count;
    return count;
}

bool Engine::isNotePlaying(int midiNote) const
{
    for (int i = 0; i < polyphony(); ++i)
        if (voiceNote[static_cast<size_t>(i)] == midiNote &&
            voices[static_cast<size_t>(i)].isActive())
            return true;
    return false;
}

} // namespace cold::dsp
