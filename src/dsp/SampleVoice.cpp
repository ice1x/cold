#include "dsp/SampleVoice.h"

#include <algorithm>
#include <cmath>

namespace cold::dsp
{

namespace
{
constexpr int kMinModulatedLoop = 64; // frames
} // namespace

double SampleVoice::noteToRatio(int midiNote, int rootNote)
{
    return std::pow(2.0, static_cast<double>(midiNote - rootNote) / 12.0);
}

void SampleVoice::prepare(double newHostSampleRate)
{
    if (newHostSampleRate > 0.0)
        hostSampleRate = newHostSampleRate;
    ampEnv.setSampleRate(hostSampleRate);
    modEnv.setSampleRate(hostSampleRate);
    pitchEnv.setSampleRate(hostSampleRate);
    for (auto& f : filters)
        f.prepare(hostSampleRate);
    for (auto& f : lowCutFilters)
        f.prepare(hostSampleRate);
    for (auto& f : highCutFilters)
        f.prepare(hostSampleRate);
}

void SampleVoice::setAmpEnvelope(float attackSeconds, float decaySeconds, float sustainLevel,
                                 float releaseSeconds)
{
    ampAttack = attackSeconds;
    ampDecay = decaySeconds;
    ampSustain = sustainLevel;
    ampRelease = releaseSeconds;
    ampEnv.setParameters(ampDelay, ampAttack, ampHold, ampDecay, ampSustain, ampRelease);
}

void SampleVoice::setAmpEnvelopeDAH(float delaySeconds, float holdSeconds)
{
    ampDelay = delaySeconds;
    ampHold = holdSeconds;
    ampEnv.setParameters(ampDelay, ampAttack, ampHold, ampDecay, ampSustain, ampRelease);
}

void SampleVoice::setAmpCurves(float attackCurve, float decayCurve, float releaseCurve)
{
    ampEnv.setCurves(attackCurve, decayCurve, releaseCurve);
}

void SampleVoice::setAmpVelocity(float sensitivity)
{
    ampEnv.setVelocitySensitivity(sensitivity);
}

void SampleVoice::setModEnvelope(float attackSeconds, float decaySeconds, float sustainLevel,
                                 float releaseSeconds)
{
    modEnv.setParameters(0.0f, attackSeconds, 0.0f, decaySeconds, sustainLevel, releaseSeconds);
}

void SampleVoice::setPitchEnvelope(float amountSemitones, float decaySeconds)
{
    pitchEnvAmount = amountSemitones;
    usePitchEnv = std::abs(amountSemitones) > 1.0e-4f;
    // Instant attack to full, then decay to zero over decaySeconds and stay there:
    // a one-shot decay envelope the amount rides on.
    pitchEnv.setParameters(0.0f, 0.0f, 0.0f, std::max(0.0f, decaySeconds), 0.0f, 0.0f);
}

void SampleVoice::setModRouting(float toCutoffOctaves, float toTypeOffset)
{
    modToCutoff = toCutoffOctaves;
    modToType = toTypeOffset;
    useModEnv = std::abs(modToCutoff) > 1.0e-6f || std::abs(modToType) > 1.0e-6f;
}

void SampleVoice::setPitchModSemitones(float semitones)
{
    pitchMod = semitones;
    updateStep();
}

void SampleVoice::setTuneSemitones(float semitones)
{
    tuneMod = semitones;
    updateStep();
}

void SampleVoice::setBendSemitones(float semitones)
{
    bendMod = semitones;
    updateStep();
}

void SampleVoice::setVelToPitch(float semitones)
{
    // Amount only; the actual per-note offset is captured from velocity at note-on.
    velToPitchAmount = semitones;
}

void SampleVoice::setVelToCutoff(float octaves)
{
    velToCutoffAmount = octaves;
}

void SampleVoice::setWheelCutoff(float octaves)
{
    wheelCutoffOct = octaves;
    if (useFilter)
        applyFilter(); // a held note responds live
}

void SampleVoice::setHumanize(float pitchCents, float levelDb)
{
    humanizePitchCents = std::max(0.0f, pitchCents);
    humanizeLevelDb = std::max(0.0f, levelDb);
}

void SampleVoice::seedHumanize(unsigned int seed)
{
    rngState = seed != 0u ? seed : 0x9E3779B9u; // xorshift needs a non-zero state
}

namespace
{
// A cheap per-voice xorshift32; advances `state` and returns a uniform in [-1, 1].
float nextBipolar(unsigned int& state)
{
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return static_cast<float>(state) / 2147483647.5f - 1.0f;
}
} // namespace

void SampleVoice::setPan(float pan)
{
    basePan = pan;
    updatePan();
}

void SampleVoice::setLevelPanMod(float levelGain, float panOffset)
{
    levelMod = levelGain;
    panMod = panOffset;
    updatePan();
}

void SampleVoice::setLoopMod(float startOffset, float endOffset)
{
    loopStartMod = startOffset;
    loopEndMod = endOffset;
}

void SampleVoice::updatePan()
{
    // Linear balance law: centre leaves both channels at unity; panning attenuates
    // only the opposite channel, reaching silence at a hard side.
    const float p = std::clamp(basePan + panMod, -1.0f, 1.0f);
    panLeft = p > 0.0f ? 1.0f - p : 1.0f;
    panRight = p < 0.0f ? 1.0f + p : 1.0f;
}

void SampleVoice::updateStep()
{
    // Both the block-rate pitch mod and the static per-note tune ride on the note's
    // captured base step (magnitude), summed in semitones.
    const double semis = static_cast<double>(pitchMod) + static_cast<double>(tuneMod) +
                         static_cast<double>(bendMod) + static_cast<double>(velPitchMod) +
                         static_cast<double>(humanizePitchMod);
    step = baseStep * std::pow(2.0, semis / 12.0);
}

void SampleVoice::setFilter(float cutoffHz, float resonance, float type)
{
    baseCutoff = cutoffHz;
    baseResonance = resonance;
    baseType = type;
    useFilter = true;
    applyFilter();
}

void SampleVoice::applyFilter()
{
    // The base plus every block-rate / per-note offset. The mod envelope, when used,
    // adds its own per-sample term in renderNextBlock.
    const float cutoff = baseCutoff * std::pow(2.0f, lfoCutoffOct + velCutoffMod + wheelCutoffOct);
    const float type = std::clamp(baseType + lfoTypeOff, 0.0f, 1.0f);
    const float resonance = std::clamp(baseResonance + lfoResonanceOff, 0.1f, 20.0f);
    for (auto& f : filters)
    {
        f.setCutoff(cutoff);
        f.setFilterType(type);
        f.setResonance(resonance);
    }
}

void SampleVoice::setFilterEnabled(bool enabled)
{
    useFilter = enabled;
}

void SampleVoice::setLowCut(bool enabled, float cutoffHz)
{
    useLowCut = enabled;
    if (enabled)
        for (auto& f : lowCutFilters)
            f.setCutoff(cutoffHz);
}

void SampleVoice::setHighCut(bool enabled, float cutoffHz)
{
    useHighCut = enabled;
    if (enabled)
        for (auto& f : highCutFilters)
            f.setCutoff(cutoffHz);
}

void SampleVoice::setFilterLfoMod(float cutoffOctaves, float typeOffset, float resonanceOffset)
{
    lfoCutoffOct = cutoffOctaves;
    lfoTypeOff = typeOffset;
    lfoResonanceOff = resonanceOffset;
    if (useFilter)
        applyFilter();
}

void SampleVoice::setSample(const float* const* channels, int numChannels, int numFrames,
                            double newSourceSampleRate)
{
    sourceChannels = channels;
    sourceNumChannels = std::max(0, numChannels);
    sourceNumFrames = std::max(0, numFrames);
    sourceSampleRate = newSourceSampleRate > 0.0 ? newSourceSampleRate : hostSampleRate;
    // Default the loop region to the whole sample; the caller can narrow it.
    loopStartFrame = 0;
    loopEndFrame = sourceNumFrames;
    reset();
}

void SampleVoice::clearSample()
{
    reset();
    sourceChannels = nullptr;
    sourceNumChannels = 0;
    sourceNumFrames = 0;
    sourceSampleRate = 0.0;
    loopStartFrame = 0;
    loopEndFrame = 0;
}

void SampleVoice::setLoopMode(LoopMode newMode)
{
    mode = newMode;
}

void SampleVoice::setReversed(bool shouldReverse)
{
    playReversed = shouldReverse;
}

void SampleVoice::setLoopPoints(int startFrame, int endFrame)
{
    const int start = std::clamp(startFrame, 0, sourceNumFrames);
    const int end = std::clamp(endFrame, 0, sourceNumFrames);
    if (end > start)
    {
        loopStartFrame = start;
        loopEndFrame = end;
    }
}

void SampleVoice::startNote(int newMidiNote, float velocity, int rootNote)
{
    if (sourceChannels == nullptr || sourceNumChannels == 0 || sourceNumFrames == 0)
    {
        active = false;
        return;
    }

    midiNote = newMidiNote;
    gain = std::clamp(velocity, 0.0f, 1.0f);

    // Humanize: draw a fresh random pitch (cents) and level (dB) offset for this
    // note so repeated hits differ slightly. Drawn only when enabled so an
    // un-humanized voice stays deterministic.
    humanizePitchMod = 0.0f;
    humanizeGain = 1.0f;
    if (humanizePitchCents > 0.0f)
        humanizePitchMod = nextBipolar(rngState) * humanizePitchCents / 100.0f;
    if (humanizeLevelDb > 0.0f)
        humanizeGain = std::pow(10.0f, (nextBipolar(rngState) * humanizeLevelDb) / 20.0f);
    gain *= humanizeGain;
    // Reverse starts at the last frame of the playable region and reads downward; a
    // one-shot then frees itself when the position falls below zero.
    position = playReversed ? static_cast<double>(sourceNumFrames - 1) : 0.0;
    direction = playReversed ? -1 : 1;

    // Velocity -> pitch / cutoff: harder hits ride higher / open the filter, captured
    // once for this note.
    velPitchMod = velToPitchAmount * gain;
    velCutoffMod = velToCutoffAmount * gain;

    const double rateCorrection = sourceSampleRate / hostSampleRate;
    baseStep = noteToRatio(newMidiNote, rootNote) * rateCorrection;
    updateStep();

    ampEnv.noteOn(gain);
    if (useModEnv)
        modEnv.noteOn(gain);
    if (usePitchEnv)
        pitchEnv.noteOn(1.0f); // full-scale; the amount scales it
    // Clear filter state so a new note doesn't inherit the previous one's ring.
    for (auto& f : filters)
        f.reset();
    for (auto& f : lowCutFilters)
        f.reset();
    for (auto& f : highCutFilters)
        f.reset();
    // Pick up this note's velocity -> cutoff offset.
    if (useFilter)
        applyFilter();
    active = true;
}

void SampleVoice::stopNote()
{
    // Enter the amp release; a zero-length release frees the voice at once.
    ampEnv.noteOff();
    modEnv.noteOff();
    if (!ampEnv.isActive())
        active = false;
}

void SampleVoice::reset()
{
    active = false;
    midiNote = -1;
    position = 0.0;
    baseStep = 1.0;
    step = 1.0;
    direction = 1;
    ampEnv.reset();
    modEnv.reset();
    pitchEnv.reset();
}

float SampleVoice::readInterpolated(int channel, double pos) const
{
    const float* data = sourceChannels[channel];
    const int i0 = static_cast<int>(pos);
    const auto frac = static_cast<float>(pos - static_cast<double>(i0));

    // Interior: 4-point, 3rd-order Hermite interpolation (exact for signals up to
    // cubic, so it reproduces ramps/parabolas exactly while adding far less
    // aliasing than linear on repitch). Falls back to 2-point linear at the first
    // and last frames, where the 4-point neighbourhood would run off the sample.
    if (i0 >= 1 && i0 + 2 < sourceNumFrames)
    {
        const float ym1 = data[i0 - 1];
        const float y0 = data[i0];
        const float y1 = data[i0 + 1];
        const float y2 = data[i0 + 2];
        const float c0 = y0;
        const float c1 = 0.5f * (y1 - ym1);
        const float c2 = ym1 - 2.5f * y0 + 2.0f * y1 - 0.5f * y2;
        const float c3 = 0.5f * (y2 - ym1) + 1.5f * (y0 - y1);
        return ((c3 * frac + c2) * frac + c1) * frac + c0;
    }

    const int j1 = std::min(i0 + 1, sourceNumFrames - 1);
    return data[i0] * (1.0f - frac) + data[j1] * frac;
}

void SampleVoice::renderNextBlock(float* const* out, int numOutChannels, int startSample,
                                  int numSamples)
{
    if (!active)
        return;

    // The loop for this block: the loop points plus any LFO offset.
    int loopFrom = loopStartFrame;
    int loopTo = loopEndFrame;
    if (loopStartMod != 0.0f || loopEndMod != 0.0f)
    {
        const auto shifted = [this](int frame, float offset)
        {
            const auto delta = std::lround(offset * static_cast<float>(sourceNumFrames));
            return std::clamp(frame + static_cast<int>(delta), 0, sourceNumFrames);
        };
        const int shortest = std::min(kMinModulatedLoop, sourceNumFrames);
        loopFrom = std::min(shifted(loopStartFrame, loopStartMod), sourceNumFrames - shortest);
        loopTo = std::max(shifted(loopEndFrame, loopEndMod), loopFrom + shortest);
    }
    const double loopLen = static_cast<double>(loopTo - loopFrom);
    const bool looping = mode != LoopMode::OneShot && loopLen > 0.0;

    // Ping-pong turns at the last frame at the latest: a position at the sample's end
    // would stop the voice.
    const auto turnFrom = static_cast<double>(loopFrom);
    const auto turnTo = static_cast<double>(std::min(loopTo, sourceNumFrames - 1));

    // The loop can move away from under a playing voice: bring the position back in
    // one step (the per-sample wrap below would take one pass per loop length).
    if (looping && mode == LoopMode::PingPong)
    {
        if (direction > 0)
            position = std::min(position, std::max(turnFrom, turnTo));
        else
            position = std::max(position, turnFrom);
    }
    else if (looping && direction > 0 && position > static_cast<double>(loopTo))
        position = loopFrom + std::fmod(position - static_cast<double>(loopFrom), loopLen);
    else if (looping && direction < 0 && position < static_cast<double>(loopFrom))
        position = loopTo - std::fmod(static_cast<double>(loopTo) - position, loopLen);

    for (int n = 0; n < numSamples; ++n)
    {
        if (position >= static_cast<double>(sourceNumFrames) || position < 0.0)
        {
            active = false;
            break;
        }

        const float envGain = ampEnv.getNextSample();
        const float voiceGain = gain * levelMod * envGain;

        // Per-sample mod envelope steers this voice's filter, composed additively
        // with the block-rate LFO mod — both are relative deltas around the base.
        if (useFilter && useModEnv)
        {
            const float m = modEnv.getNextSample();
            const float modCutoff = baseCutoff * std::pow(2.0f, lfoCutoffOct + modToCutoff * m +
                                                                    velCutoffMod + wheelCutoffOct);
            const float modType = std::clamp(baseType + lfoTypeOff + modToType * m, 0.0f, 1.0f);
            for (auto& f : filters)
            {
                f.setCutoff(modCutoff);
                f.setFilterType(modType);
            }
        }

        const int dest = startSample + n;
        for (int ch = 0; ch < numOutChannels; ++ch)
        {
            // Mono source fans out; otherwise map 1:1 and drop extra source channels.
            const int srcCh = sourceNumChannels == 1 ? 0 : ch;
            if (srcCh >= sourceNumChannels)
                continue;

            float value = voiceGain * readInterpolated(srcCh, position);
            if (useFilter && ch < static_cast<int>(filters.size()))
                value = filters[static_cast<size_t>(ch)].process(value);
            // Dedicated band filters: low-cut (pure high-pass) then high-cut (pure
            // low-pass), read from the SVF's own HP/LP taps.
            if (ch < 2)
            {
                if (useLowCut)
                    value = lowCutFilters[static_cast<size_t>(ch)].processAll(value).hp;
                if (useHighCut)
                    value = highCutFilters[static_cast<size_t>(ch)].processAll(value).lp;
            }

            // Stereo placement: L/R gains from the pan; other channels unaffected.
            const float panGain = ch == 0 ? panLeft : (ch == 1 ? panRight : 1.0f);
            out[ch][dest] += value * panGain;
        }

        // A finished amp release frees the voice (a transparent env never idles
        // on its own; it is ended by stopNote or by the one-shot running out).
        if (!ampEnv.isActive())
        {
            active = false;
            break;
        }

        // Pitch envelope rides on top of the cached (block-rate) step: recompute the
        // advance per sample only while it is active, then it returns to `step`.
        double advance = step;
        if (usePitchEnv)
        {
            const float pe = pitchEnv.getNextSample();
            advance =
                baseStep *
                std::pow(2.0, (static_cast<double>(pitchMod) + static_cast<double>(tuneMod) +
                               static_cast<double>(bendMod) + static_cast<double>(velPitchMod) +
                               static_cast<double>(humanizePitchMod) +
                               static_cast<double>(pitchEnvAmount) * pe) /
                                  12.0);
        }
        position += static_cast<double>(direction) * advance;

        if (!looping)
            continue;

        if (mode == LoopMode::Forward)
        {
            // Wrap forward; a while-loop covers steps larger than the loop length.
            while (position >= static_cast<double>(loopTo))
                position -= loopLen;
            // Reverse playback wraps at the bottom so a looped voice keeps cycling.
            // Guarded to the reverse direction so the forward lead-in (position below
            // loopStart before the first wrap) is not disturbed.
            while (direction < 0 && position < static_cast<double>(loopFrom))
                position += loopLen;
        }
        else if (turnTo <= turnFrom)
            position = turnFrom; // a one-frame loop has nowhere to turn
        else                     // PingPong: reflect off each boundary, flipping direction.
        {
            bool bounced = true;
            while (bounced)
            {
                bounced = false;
                if (direction > 0 && position > turnTo)
                {
                    position = 2.0 * turnTo - position;
                    direction = -1;
                    bounced = true;
                }
                else if (direction < 0 && position < turnFrom)
                {
                    position = 2.0 * turnFrom - position;
                    direction = 1;
                    bounced = true;
                }
            }
        }
    }
}

} // namespace cold::dsp
