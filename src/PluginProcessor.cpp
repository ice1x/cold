#include "PluginProcessor.h"

#include "PluginEditor.h"

#include "dsp/Logger.h"
#include "dsp/SampleVoice.h"
#include "io/BatteryKit.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace cold
{

namespace
{
constexpr auto kGainId = "gain";
constexpr auto kPolyphonyId = "polyphony";
constexpr auto kLoopModeId = "loopMode";
constexpr auto kLoopStartId = "loopStart";
constexpr auto kLoopEndId = "loopEnd";
constexpr auto kRootNoteId = "rootNote";
constexpr auto kPitchBendRangeId = "pitchBendRange";
constexpr auto kModWheelToCutoffId = "modWheelToCutoff";
constexpr auto kAttackId = "ampAttack";
constexpr auto kDecayId = "ampDecay";
constexpr auto kSustainId = "ampSustain";
constexpr auto kReleaseId = "ampRelease";
constexpr auto kFilterCutoffId = "filterCutoff";
constexpr auto kFilterResonanceId = "filterResonance";
constexpr auto kFilterTypeId = "filterType";
// The single global LFO of older projects; only read to migrate them into the
// per-cell LFOs (migrateLegacyLfo).
constexpr auto kLegacyLfoShapeId = "lfoShape";
constexpr auto kLegacyLfoRateId = "lfoRate";
constexpr auto kLegacyLfoDepthId = "lfoDepth";
constexpr auto kLegacyLfoSyncId = "lfoSync";
constexpr auto kLegacyLfoDivisionId = "lfoDivision";
constexpr auto kLegacyLfoToCutoffId = "lfoToCutoff";
constexpr auto kLegacyLfoToTypeId = "lfoToType";
constexpr auto kLegacyLfoToPitchId = "lfoToPitch";
constexpr auto kLegacyLfoToSampleId = "lfoToSampleSelect";
constexpr auto kLegacyLfoTrigModeId = "lfoTrigMode";
constexpr auto kTrackId = "track";
constexpr auto kAmpDelayId = "ampDelay";
constexpr auto kAmpHoldId = "ampHold";
constexpr auto kAmpAtkCurveId = "ampAttackCurve";
constexpr auto kAmpDecCurveId = "ampDecayCurve";
constexpr auto kAmpRelCurveId = "ampReleaseCurve";
constexpr auto kAmpVelId = "ampVelocity";
constexpr auto kModAttackId = "modAttack";
constexpr auto kModDecayId = "modDecay";
constexpr auto kModSustainId = "modSustain";
constexpr auto kModReleaseId = "modRelease";
constexpr auto kModToCutoffId = "modToCutoff";
constexpr auto kModToTypeId = "modToType";
constexpr auto kPitchEnvAmtId = "pitchEnvAmount";
constexpr auto kPitchEnvDecayId = "pitchEnvDecay";
constexpr auto kVelToPitchId = "velToPitch";
constexpr auto kVelToCutoffId = "velToCutoff";
constexpr auto kHumanizePitchId = "humanizePitch";
constexpr auto kHumanizeLevelId = "humanizeLevel";
constexpr auto kCompOnId = "compOn";
constexpr auto kCompThreshId = "compThreshold";
constexpr auto kCompRatioId = "compRatio";
constexpr auto kCompAttackId = "compAttack";
constexpr auto kCompReleaseId = "compRelease";
constexpr auto kCompMakeupId = "compMakeup";
constexpr auto kSatOnId = "satOn";
constexpr auto kSatDriveId = "satDrive";
constexpr auto kSatMixId = "satMix";
constexpr auto kCrushOnId = "crushOn";
constexpr auto kCrushBitsId = "crushBits";
constexpr auto kCrushRateId = "crushRate";
constexpr auto kMidiAddressId = "midiAddressing";
constexpr auto kMapNoteId = "mapNote";
constexpr auto kDelayTimeId = "delayTime";
constexpr auto kDelayFeedbackId = "delayFeedback";
constexpr auto kDelayToneId = "delayTone";
constexpr auto kDelayReturnId = "delayReturn";
constexpr auto kDelaySyncId = "delaySync";
constexpr auto kDelayDivisionId = "delayDivision";
constexpr auto kReverbRoomId = "reverbRoom";
constexpr auto kReverbDampId = "reverbDamp";
constexpr auto kReverbReturnId = "reverbReturn";
constexpr auto kMasterTiltOnId = "masterTiltOn";
constexpr auto kMasterTiltId = "masterTilt";
constexpr auto kMasterTiltPivotId = "masterTiltPivot";
constexpr auto kMasterCompOnId = "masterCompOn";
constexpr auto kMasterCompThresholdId = "masterCompThreshold";
constexpr auto kMasterCompRatioId = "masterCompRatio";
constexpr auto kMasterCompAttackId = "masterCompAttack";
constexpr auto kMasterCompReleaseId = "masterCompRelease";
constexpr auto kMasterCompMakeupId = "masterCompMakeup";
constexpr auto kMasterWidthOnId = "masterWidthOn";
constexpr auto kMasterWidthId = "masterWidth";
constexpr auto kLimiterOnId = "limiterOn";
constexpr auto kLimiterCeilingId = "limiterCeiling";
constexpr auto kLimiterReleaseId = "limiterRelease";

// Each cell (track) owns kNumLayers dedicated sample slots for layering: cell t's
// layer l is slot (t * kNumLayers + l). The bank is these ranges laid end to end,
// so it is an internal store — there is no separate shared "sample bank" any more.
constexpr int kNumSlots = dsp::MultiEngine::kNumTracks * ColdAudioProcessor::kNumLayers;

// Bank slot backing cell `track`'s layer `layer`.
constexpr int slotForLayer(int track, int layer)
{
    return track * ColdAudioProcessor::kNumLayers + layer;
}

// Host-sync divisions (parallel to the lfoDivision choice list), in quarter-note
// beats per LFO cycle: "1/16" = 0.25 beats ... "4 bars" = 16 beats.
constexpr std::array<double, 7> kDivisionBeats{16.0, 8.0, 4.0, 2.0, 1.0, 0.5, 0.25};

// ---- per-cell LFOs: two per cell, eight parameters each -----------------------
constexpr int kNumCellLfos = 2;

// Speed x multiplier sets the rate (speed x multiplier = 128 is one cycle per bar).
// Choices 0..11 follow the host tempo; 12..23 are the same multipliers at a fixed
// 120 BPM.
constexpr std::array<double, 12> kLfoMultValues{1.0,  2.0,   4.0,   8.0,   16.0,   32.0,
                                                64.0, 128.0, 256.0, 512.0, 1024.0, 2048.0};
constexpr int kLfoFixedMultOffset = 12;

juce::StringArray lfoMultChoices()
{
    const juce::StringArray tempo{"1",  "2",   "4",   "8",   "16", "32",
                                  "64", "128", "256", "512", "1k", "2k"};
    juce::StringArray all(tempo);
    for (const auto& m : tempo)
        all.add(m + " (120)");
    return all;
}

// What an LFO modulates (DEST) and the amount its full depth (DEP 64) reaches.
struct LfoDestination
{
    const char* name = "";
    dsp::ModDestination destination = dsp::ModDestination::SampleSelect;
    float fullScale = 0.0f;
    int layer = 0; // for the Layer* destinations
};
// Saved projects store the index of the choice, so new entries go at the end.
constexpr std::array<LfoDestination, 30> kLfoDestinations{
    {{"Sample", dsp::ModDestination::SampleSelect, 8.0f},          // slots
     {"Pitch", dsp::ModDestination::Pitch, 24.0f},                 // semitones
     {"Cutoff", dsp::ModDestination::FilterCutoff, 4.0f},          // octaves
     {"Filter Type", dsp::ModDestination::FilterType, 1.0f},       // morph offset
     {"Reso", dsp::ModDestination::Resonance, 4.0f},               // Q
     {"Level", dsp::ModDestination::Level, 24.0f},                 // dB
     {"Pan", dsp::ModDestination::Pan, 1.0f},                      // full left / right
     {"Delay Send", dsp::ModDestination::DelaySend, 1.0f},         // send gain
     {"Reverb Send", dsp::ModDestination::ReverbSend, 1.0f},       // send gain
     {"LFO1 Speed", dsp::ModDestination::LfoSpeed, 2.0f},          // octaves of LFO 1 rate
     {"LFO1 Depth", dsp::ModDestination::LfoDepth, 1.0f},          // added to LFO 1 depth
     {"Layer 1 Level", dsp::ModDestination::LayerLevel, 24.0f, 0}, // dB
     {"Layer 1 Pan", dsp::ModDestination::LayerPan, 1.0f, 0},
     {"Layer 1 Tune", dsp::ModDestination::LayerTune, 24.0f, 0},   // semitones
     {"Layer 2 Level", dsp::ModDestination::LayerLevel, 24.0f, 1}, // dB
     {"Layer 2 Pan", dsp::ModDestination::LayerPan, 1.0f, 1},
     {"Layer 2 Tune", dsp::ModDestination::LayerTune, 24.0f, 1},   // semitones
     {"Layer 3 Level", dsp::ModDestination::LayerLevel, 24.0f, 2}, // dB
     {"Layer 3 Pan", dsp::ModDestination::LayerPan, 1.0f, 2},
     {"Layer 3 Tune", dsp::ModDestination::LayerTune, 24.0f, 2},   // semitones
     {"Layer 4 Level", dsp::ModDestination::LayerLevel, 24.0f, 3}, // dB
     {"Layer 4 Pan", dsp::ModDestination::LayerPan, 1.0f, 3},
     {"Layer 4 Tune", dsp::ModDestination::LayerTune, 24.0f, 3}, // semitones
     {"Amp Attack", dsp::ModDestination::AmpAttack, 1.0f},       // full knob travel
     {"Amp Hold", dsp::ModDestination::AmpHold, 1.0f},           // full knob travel
     {"Amp Decay", dsp::ModDestination::AmpDecay, 1.0f},         // full knob travel
     {"Amp Sustain", dsp::ModDestination::AmpSustain, 1.0f},     // full knob travel
     {"Amp Release", dsp::ModDestination::AmpRelease, 1.0f},     // full knob travel
     {"Loop Start", dsp::ModDestination::LoopStart, 1.0f},       // whole sample
     {"Loop End", dsp::ModDestination::LoopEnd, 1.0f}}};
static_assert(ColdAudioProcessor::kNumLayers == dsp::Engine::kModLayers);

// LFO 1 offers every destination except the ones that modulate LFO 1 itself.
bool lfoOffers(int lfo, const LfoDestination& d)
{
    return lfo != 0 || (d.destination != dsp::ModDestination::LfoSpeed &&
                        d.destination != dsp::ModDestination::LfoDepth);
}

// The destination behind choice `choice` of LFO `lfo`'s list; nullptr for Off.
const LfoDestination* lfoDestination(int lfo, int choice)
{
    int n = 0;
    for (const auto& d : kLfoDestinations)
        if (lfoOffers(lfo, d) && ++n == choice)
            return &d;
    return nullptr;
}
constexpr float kLfoDepthScale = 64.0f; // DEP is -64..63

// Per-cell LFO parameter base ids, e.g. lfoParamBase(0, "wave") -> "lfo1_wave".
juce::String lfoParamBase(int lfo, const char* name)
{
    return "lfo" + juce::String(lfo + 1) + "_" + name;
}

// A time range in seconds with a perceptual skew (more resolution near zero).
juce::NormalisableRange<float> timeRange(float maxSeconds)
{
    juce::NormalisableRange<float> range(0.0f, maxSeconds, 0.0001f);
    range.setSkewForCentre(dsp::Engine::kMidStageSeconds);
    return range;
}

// Per-track / per-layer parameter IDs: "t{track}_{base}" and "t{track}_lyr{layer}_{base}".
juce::String trackParamId(int track, const char* base)
{
    return "t" + juce::String(track) + "_" + base;
}
juce::String trackParamId(int track, const juce::String& base)
{
    return "t" + juce::String(track) + "_" + base;
}
juce::String layerParamId(int track, int layer, const char* base)
{
    return "t" + juce::String(track) + "_lyr" + juce::String(layer) + "_" + base;
}
} // namespace

juce::AudioProcessorValueTreeState::ParameterLayout ColdAudioProcessor::createParameterLayout()
{
    using juce::AudioParameterBool;
    using juce::AudioParameterChoice;
    using juce::AudioParameterFloat;
    using juce::AudioParameterInt;

    juce::AudioProcessorValueTreeState::ParameterLayout layout;

    layout.add(std::make_unique<AudioParameterFloat>(
        juce::ParameterID{kGainId, 1}, "Gain", juce::NormalisableRange<float>(-60.0f, 6.0f, 0.1f),
        0.0f));

    layout.add(std::make_unique<AudioParameterInt>(juce::ParameterID{kPolyphonyId, 1}, "Polyphony",
                                                   1, 16, 8));

    layout.add(std::make_unique<AudioParameterChoice>(
        juce::ParameterID{kLoopModeId, 1}, "Loop Mode",
        juce::StringArray{"One-Shot", "Forward", "Ping-Pong"}, 0));

    layout.add(std::make_unique<AudioParameterFloat>(juce::ParameterID{kLoopStartId, 1},
                                                     "Loop Start", 0.0f, 1.0f, 0.0f));
    layout.add(std::make_unique<AudioParameterFloat>(juce::ParameterID{kLoopEndId, 1}, "Loop End",
                                                     0.0f, 1.0f, 1.0f));

    layout.add(std::make_unique<AudioParameterInt>(juce::ParameterID{kRootNoteId, 1}, "Root Note",
                                                   0, 127, 60));

    // MIDI pitch-wheel range in semitones: the bend at full wheel deflection. 0
    // ignores the wheel; default 2 (the GM standard whole-tone range).
    layout.add(std::make_unique<AudioParameterInt>(juce::ParameterID{kPitchBendRangeId, 1},
                                                   "Pitch Bend Range", 0, 24, 2));

    // MIDI mod wheel (CC1) -> filter cutoff: octaves of cutoff offset at full wheel.
    // 0 ignores the wheel; signed so it can open (+) or close (-) the filter.
    layout.add(std::make_unique<AudioParameterFloat>(
        juce::ParameterID{kModWheelToCutoffId, 1}, "Mod Wheel to Cutoff",
        juce::NormalisableRange<float>(-8.0f, 8.0f, 0.1f), 0.0f));

    // Amp envelope and the morph filter (cutoff/resonance/type) are PER-TRACK (each
    // track/cell is an independent sound) — created in the per-track loop below.

    // The LFO designer: eight step levels forming the Custom waveform (shared by every
    // LFO whose wave is Custom). Defaults sample one sine cycle so Custom starts musical.
    constexpr std::array<float, kNumCustomSteps> kStepDefaults{0.0f, 0.707f,  1.0f,  0.707f,
                                                               0.0f, -0.707f, -1.0f, -0.707f};
    for (int i = 0; i < kNumCustomSteps; ++i)
        layout.add(std::make_unique<AudioParameterFloat>(
            juce::ParameterID{"lfoStep" + juce::String(i + 1), 1},
            "LFO Step " + juce::String(i + 1), -1.0f, 1.0f, kStepDefaults[static_cast<size_t>(i)]));

    // Shared delay send/return: time (ms), feedback, tone (feedback damping) and the
    // return level mixed back into the master. Each cell's send amount is per-track.
    juce::NormalisableRange<float> delayTimeRange(1.0f, 2000.0f, 1.0f);
    delayTimeRange.setSkewForCentre(300.0f);
    layout.add(std::make_unique<AudioParameterFloat>(juce::ParameterID{kDelayTimeId, 1},
                                                     "Delay Time", delayTimeRange, 300.0f));
    layout.add(std::make_unique<AudioParameterFloat>(juce::ParameterID{kDelayFeedbackId, 1},
                                                     "Delay Feedback", 0.0f, 0.95f, 0.35f));
    layout.add(std::make_unique<AudioParameterFloat>(juce::ParameterID{kDelayToneId, 1},
                                                     "Delay Tone", 0.0f, 1.0f, 0.3f));
    layout.add(std::make_unique<AudioParameterFloat>(juce::ParameterID{kDelayReturnId, 1},
                                                     "Delay Return", 0.0f, 1.0f, 1.0f));
    // Tempo sync: when on, the echo time is a musical division of the host tempo
    // (the Division below) instead of the free Time in ms.
    layout.add(std::make_unique<juce::AudioParameterBool>(juce::ParameterID{kDelaySyncId, 1},
                                                          "Delay Sync", false));
    layout.add(std::make_unique<AudioParameterChoice>(
        juce::ParameterID{kDelayDivisionId, 1}, "Delay Division",
        juce::StringArray{"4 bars", "2 bars", "1 bar", "1/2", "1/4", "1/8", "1/16"}, 5));

    // Shared reverb send/return: room size, damping and the return level.
    layout.add(std::make_unique<AudioParameterFloat>(juce::ParameterID{kReverbRoomId, 1},
                                                     "Reverb Room", 0.0f, 1.0f, 0.6f));
    layout.add(std::make_unique<AudioParameterFloat>(juce::ParameterID{kReverbDampId, 1},
                                                     "Reverb Damp", 0.0f, 1.0f, 0.4f));
    layout.add(std::make_unique<AudioParameterFloat>(juce::ParameterID{kReverbReturnId, 1},
                                                     "Reverb Return", 0.0f, 1.0f, 1.0f));

    // Master tilt EQ (tone): one knob tilts the spectrum around a pivot — positive
    // brightens (lifts highs, cuts lows), negative darkens, zero is flat. First in
    // the master chain (before the comp). Bypassed by default.
    layout.add(std::make_unique<AudioParameterBool>(juce::ParameterID{kMasterTiltOnId, 1},
                                                    "Master Tilt", false));
    layout.add(std::make_unique<AudioParameterFloat>(
        juce::ParameterID{kMasterTiltId, 1}, "Master Tilt Amount",
        juce::NormalisableRange<float>(-12.0f, 12.0f, 0.1f), 0.0f));
    layout.add(std::make_unique<AudioParameterFloat>(
        juce::ParameterID{kMasterTiltPivotId, 1}, "Master Tilt Pivot",
        juce::NormalisableRange<float>(100.0f, 4000.0f, 1.0f, 0.5f), 700.0f));

    // Master glue compressor on the summed mix (pre master gain): gentle bus
    // compression to glue a busy kit before the brickwall limiter. Reuses the
    // per-cell compressor DSP; bypassed by default. Attack/release in seconds.
    layout.add(std::make_unique<AudioParameterBool>(juce::ParameterID{kMasterCompOnId, 1},
                                                    "Master Comp", false));
    layout.add(std::make_unique<AudioParameterFloat>(
        juce::ParameterID{kMasterCompThresholdId, 1}, "Master Comp Threshold",
        juce::NormalisableRange<float>(-60.0f, 0.0f, 0.1f), -12.0f));
    layout.add(std::make_unique<AudioParameterFloat>(
        juce::ParameterID{kMasterCompRatioId, 1}, "Master Comp Ratio",
        juce::NormalisableRange<float>(1.0f, 20.0f, 0.01f, 0.5f), 2.0f));
    layout.add(std::make_unique<AudioParameterFloat>(
        juce::ParameterID{kMasterCompAttackId, 1}, "Master Comp Attack",
        juce::NormalisableRange<float>(0.0001f, 0.1f, 0.0001f, 0.4f), 0.01f));
    layout.add(std::make_unique<AudioParameterFloat>(
        juce::ParameterID{kMasterCompReleaseId, 1}, "Master Comp Release",
        juce::NormalisableRange<float>(0.005f, 1.0f, 0.001f, 0.4f), 0.15f));
    layout.add(std::make_unique<AudioParameterFloat>(
        juce::ParameterID{kMasterCompMakeupId, 1}, "Master Comp Makeup",
        juce::NormalisableRange<float>(0.0f, 24.0f, 0.1f), 0.0f));

    // Master stereo width (mid/side) on the output: 0 = mono, 1 = unchanged, 2 =
    // wide. Runs after the master gain, before the limiter. Bypassed by default.
    layout.add(std::make_unique<AudioParameterBool>(juce::ParameterID{kMasterWidthOnId, 1},
                                                    "Master Width", false));
    layout.add(std::make_unique<AudioParameterFloat>(
        juce::ParameterID{kMasterWidthId, 1}, "Master Width Amount",
        juce::NormalisableRange<float>(0.0f, 2.0f, 0.01f), 1.0f));

    // Master brickwall limiter on the final output (post master gain): catches
    // overs when many cells + FX returns sum past the ceiling. Bypassed by default
    // (matches the other FX); ceiling in dBFS, release in ms.
    layout.add(
        std::make_unique<AudioParameterBool>(juce::ParameterID{kLimiterOnId, 1}, "Limiter", false));
    layout.add(std::make_unique<AudioParameterFloat>(juce::ParameterID{kLimiterCeilingId, 1},
                                                     "Limiter Ceiling", -24.0f, 0.0f, -0.3f));
    layout.add(std::make_unique<AudioParameterFloat>(juce::ParameterID{kLimiterReleaseId, 1},
                                                     "Limiter Release", 1.0f, 500.0f, 100.0f));

    // Amp envelope extras (delay/hold, per-segment curves, velocity) are PER-TRACK
    // too — created in the per-track loop below.

    // Modulation envelope + its routing to the filter (env -> cutoff / type).
    layout.add(std::make_unique<AudioParameterFloat>(juce::ParameterID{kModAttackId, 1},
                                                     "Mod Attack", timeRange(5.0f), 0.0f));
    layout.add(std::make_unique<AudioParameterFloat>(juce::ParameterID{kModDecayId, 1}, "Mod Decay",
                                                     timeRange(5.0f), 0.2f));
    layout.add(std::make_unique<AudioParameterFloat>(juce::ParameterID{kModSustainId, 1},
                                                     "Mod Sustain", 0.0f, 1.0f, 0.0f));
    layout.add(std::make_unique<AudioParameterFloat>(juce::ParameterID{kModReleaseId, 1},
                                                     "Mod Release", timeRange(5.0f), 0.1f));
    layout.add(std::make_unique<AudioParameterFloat>(
        juce::ParameterID{kModToCutoffId, 1}, "Mod Env -> Cutoff",
        juce::NormalisableRange<float>(-6.0f, 6.0f, 0.01f), 0.0f));
    layout.add(std::make_unique<AudioParameterFloat>(
        juce::ParameterID{kModToTypeId, 1}, "Mod Env -> Filter Type",
        juce::NormalisableRange<float>(-1.0f, 1.0f, 0.01f), 0.0f));

    // Selected cell for editing / the Load buttons. All cells play; MIDI channel N
    // routes to cell N-1. Each cell plays its own layer slots.
    layout.add(std::make_unique<AudioParameterInt>(juce::ParameterID{kTrackId, 1}, "Track", 0,
                                                   dsp::MultiEngine::kNumTracks - 1, 0));

    // MIDI addressing: Channel (channel N -> track N-1) or Note Map (one channel,
    // note number picks the track like a GM drum map). In Note Map the sample
    // plays at its natural pitch; the base note maps to track 0.
    layout.add(std::make_unique<AudioParameterChoice>(juce::ParameterID{kMidiAddressId, 1},
                                                      "MIDI Addressing",
                                                      juce::StringArray{"Channel", "Note Map"}, 0));

    // Multilayer one-shot stacks: per track, a layer mode (Select = one sample per
    // trig; Stack = all layers together) plus kNumLayers layers. Each layer is a
    // bank slot (-1 = off) with per-layer gain and tune. Defaults keep track t on
    // its own slot t in layer 0 so Stack behaves like the single-sample case until
    // the user adds layers.
    for (int t = 0; t < dsp::MultiEngine::kNumTracks; ++t)
    {
        const auto tp = "T" + juce::String(t + 1) + " ";
        layout.add(std::make_unique<AudioParameterChoice>(
            juce::ParameterID{trackParamId(t, "layerMode"), 1}, tp + "Layer Mode",
            juce::StringArray{"Single", "Stack", "Round-Robin", "Velocity"}, 0));

        // Sample source: the cell's own layers, or one slot of the shared sample pool
        // (LFO -> Sample then walks the pool from that slot).
        layout.add(std::make_unique<AudioParameterChoice>(
            juce::ParameterID{trackParamId(t, "source"), 1}, tp + "Source",
            juce::StringArray{"Layers", "Pool"}, 0));
        layout.add(std::make_unique<AudioParameterInt>(
            juce::ParameterID{trackParamId(t, "poolSlot"), 1}, tp + "Pool Slot", 1, kPoolSize, 1));

        // Choke / mute group (0 = off, 1..8). Cells sharing a non-zero group cut each
        // other off: firing one releases every voice in the group (classic hi-hat
        // choke).
        layout.add(std::make_unique<AudioParameterInt>(
            juce::ParameterID{trackParamId(t, "chokeGroup"), 1}, tp + "Choke Group", 0, 8, 0));

        // Reverse playback is PER-LAYER (declared in the per-layer loop below), so a
        // stack can mix forward and reversed layers.

        // Per-cell output trim into the mix: level (dB) + pan (balance), so each cell
        // sits at its own level/position in the kit.
        layout.add(std::make_unique<AudioParameterFloat>(
            juce::ParameterID{trackParamId(t, "level"), 1}, tp + "Level",
            juce::NormalisableRange<float>(-60.0f, 6.0f, 0.1f), 0.0f));
        layout.add(std::make_unique<AudioParameterFloat>(
            juce::ParameterID{trackParamId(t, "pan"), 1}, tp + "Pan", -1.0f, 1.0f, 0.0f));
        layout.add(std::make_unique<AudioParameterFloat>(
            juce::ParameterID{trackParamId(t, "delaySend"), 1}, tp + "Delay Send", 0.0f, 1.0f,
            0.0f));
        layout.add(std::make_unique<AudioParameterFloat>(
            juce::ParameterID{trackParamId(t, "reverbSend"), 1}, tp + "Reverb Send", 0.0f, 1.0f,
            0.0f));

        // Per-track amp envelope (each track/cell is an independent sound).
        layout.add(
            std::make_unique<AudioParameterFloat>(juce::ParameterID{trackParamId(t, kAttackId), 1},
                                                  tp + "Amp Attack", timeRange(5.0f), 0.001f));
        layout.add(
            std::make_unique<AudioParameterFloat>(juce::ParameterID{trackParamId(t, kDecayId), 1},
                                                  tp + "Amp Decay", timeRange(5.0f), 0.0f));
        layout.add(
            std::make_unique<AudioParameterFloat>(juce::ParameterID{trackParamId(t, kSustainId), 1},
                                                  tp + "Amp Sustain", 0.0f, 1.0f, 1.0f));
        layout.add(
            std::make_unique<AudioParameterFloat>(juce::ParameterID{trackParamId(t, kReleaseId), 1},
                                                  tp + "Amp Release", timeRange(5.0f), 0.05f));
        layout.add(std::make_unique<AudioParameterFloat>(
            juce::ParameterID{trackParamId(t, kAmpDelayId), 1}, tp + "Amp Delay", timeRange(5.0f),
            0.0f));
        layout.add(
            std::make_unique<AudioParameterFloat>(juce::ParameterID{trackParamId(t, kAmpHoldId), 1},
                                                  tp + "Amp Hold", timeRange(5.0f), 0.0f));
        layout.add(std::make_unique<AudioParameterFloat>(
            juce::ParameterID{trackParamId(t, kAmpAtkCurveId), 1}, tp + "Amp Attack Curve", -1.0f,
            1.0f, 0.0f));
        layout.add(std::make_unique<AudioParameterFloat>(
            juce::ParameterID{trackParamId(t, kAmpDecCurveId), 1}, tp + "Amp Decay Curve", -1.0f,
            1.0f, 0.0f));
        layout.add(std::make_unique<AudioParameterFloat>(
            juce::ParameterID{trackParamId(t, kAmpRelCurveId), 1}, tp + "Amp Release Curve", -1.0f,
            1.0f, 0.0f));
        layout.add(
            std::make_unique<AudioParameterFloat>(juce::ParameterID{trackParamId(t, kAmpVelId), 1},
                                                  tp + "Amp Velocity", 0.0f, 1.0f, 0.0f));

        // Per-track morph filter: cutoff (log-ish skew), resonance/Q, LP->BP->HP->
        // Notch morph type. Cutoff defaults wide open so a fresh cell is bright.
        juce::NormalisableRange<float> cutoffRange(20.0f, 20000.0f, 1.0f);
        cutoffRange.setSkewForCentre(1000.0f);
        layout.add(std::make_unique<AudioParameterFloat>(
            juce::ParameterID{trackParamId(t, kFilterCutoffId), 1}, tp + "Filter Cutoff",
            cutoffRange, 20000.0f));
        layout.add(std::make_unique<AudioParameterFloat>(
            juce::ParameterID{trackParamId(t, kFilterResonanceId), 1}, tp + "Filter Resonance",
            juce::NormalisableRange<float>(0.1f, 20.0f, 0.01f, 0.5f), 0.707f));
        layout.add(std::make_unique<AudioParameterFloat>(
            juce::ParameterID{trackParamId(t, kFilterTypeId), 1}, tp + "Filter Type", 0.0f, 1.0f,
            0.0f));

        // Per-track pitch envelope (drum "blip"): semitone amount + decay time.
        layout.add(std::make_unique<AudioParameterFloat>(
            juce::ParameterID{trackParamId(t, kPitchEnvAmtId), 1}, tp + "Pitch Env Amount",
            juce::NormalisableRange<float>(-48.0f, 48.0f, 0.01f), 0.0f));
        layout.add(std::make_unique<AudioParameterFloat>(
            juce::ParameterID{trackParamId(t, kPitchEnvDecayId), 1}, tp + "Pitch Env Decay",
            timeRange(5.0f), 0.05f));

        // Per-track velocity -> pitch: semitones at full velocity.
        layout.add(std::make_unique<AudioParameterFloat>(
            juce::ParameterID{trackParamId(t, kVelToPitchId), 1}, tp + "Velocity to Pitch",
            juce::NormalisableRange<float>(-48.0f, 48.0f, 0.01f), 0.0f));
        // Per-track velocity -> filter cutoff: octaves at full velocity.
        layout.add(std::make_unique<AudioParameterFloat>(
            juce::ParameterID{trackParamId(t, kVelToCutoffId), 1}, tp + "Velocity to Cutoff",
            juce::NormalisableRange<float>(-6.0f, 6.0f, 0.01f), 0.0f));

        // Two LFOs per cell. Wave, speed x multiplier (tempo or fixed 120 BPM), fade,
        // destination + depth, start phase (slew for Random) and trig mode.
        for (int l = 0; l < kNumCellLfos; ++l)
        {
            const auto lp = tp + "LFO " + juce::String(l + 1) + " ";
            auto id = [&](const char* name) { return trackParamId(t, lfoParamBase(l, name)); };
            layout.add(std::make_unique<AudioParameterChoice>(
                juce::ParameterID{id("wave"), 1}, lp + "Wave",
                juce::StringArray{"Sine", "Triangle", "Saw Up", "Saw Down", "Square", "Random",
                                  "Custom", "Exponential", "Ramp"},
                0));
            layout.add(std::make_unique<AudioParameterFloat>(
                juce::ParameterID{id("speed"), 1}, lp + "Speed",
                juce::NormalisableRange<float>(-64.0f, 63.0f, 0.01f), 16.0f));
            layout.add(std::make_unique<AudioParameterChoice>(
                juce::ParameterID{id("mult"), 1}, lp + "Multiplier", lfoMultChoices(), 3));
            layout.add(std::make_unique<AudioParameterFloat>(
                juce::ParameterID{id("fade"), 1}, lp + "Fade",
                juce::NormalisableRange<float>(-64.0f, 63.0f, 1.0f), 0.0f));
            juce::StringArray dests{"Off"};
            for (const auto& d : kLfoDestinations)
                if (lfoOffers(l, d))
                    dests.add(d.name);
            layout.add(std::make_unique<AudioParameterChoice>(juce::ParameterID{id("dest"), 1},
                                                              lp + "Destination", dests, 0));
            layout.add(std::make_unique<AudioParameterFloat>(
                juce::ParameterID{id("phase"), 1}, lp + "Phase",
                juce::NormalisableRange<float>(0.0f, 127.0f, 1.0f), 0.0f));
            layout.add(std::make_unique<AudioParameterChoice>(
                juce::ParameterID{id("mode"), 1}, lp + "Trig Mode",
                juce::StringArray{"Free", "Trig", "Hold", "One-Shot", "Half"}, 0));
            layout.add(std::make_unique<AudioParameterFloat>(
                juce::ParameterID{id("depth"), 1}, lp + "Depth",
                juce::NormalisableRange<float>(-64.0f, 63.0f, 0.01f), 0.0f));
        }
        // Per-cell humanize: a random pitch (cents) and level (dB) offset per hit so
        // repeated triggers vary slightly. 0 = off (deterministic).
        layout.add(std::make_unique<AudioParameterFloat>(
            juce::ParameterID{trackParamId(t, kHumanizePitchId), 1}, tp + "Humanize Pitch",
            juce::NormalisableRange<float>(0.0f, 100.0f, 0.1f), 0.0f));
        layout.add(std::make_unique<AudioParameterFloat>(
            juce::ParameterID{trackParamId(t, kHumanizeLevelId), 1}, tp + "Humanize Level",
            juce::NormalisableRange<float>(0.0f, 12.0f, 0.1f), 0.0f));

        // Per-cell Note Map key: the MIDI note that triggers this cell (Note Map
        // mode). Default is a chromatic map from C1 (36) so cells are addressable
        // out of the box; a .kit import sets each cell's own rootKey (GM-drum style).
        layout.add(std::make_unique<AudioParameterInt>(
            juce::ParameterID{trackParamId(t, kMapNoteId), 1}, tp + "Note Map Key", 0, 127,
            juce::jmin(127, 36 + t)));

        // Per-track compressor (punch/glue on the cell's summed output).
        layout.add(std::make_unique<juce::AudioParameterBool>(
            juce::ParameterID{trackParamId(t, kCompOnId), 1}, tp + "Comp On", false));
        layout.add(std::make_unique<AudioParameterFloat>(
            juce::ParameterID{trackParamId(t, kCompThreshId), 1}, tp + "Comp Threshold",
            juce::NormalisableRange<float>(-60.0f, 0.0f, 0.1f), -12.0f));
        layout.add(std::make_unique<AudioParameterFloat>(
            juce::ParameterID{trackParamId(t, kCompRatioId), 1}, tp + "Comp Ratio",
            juce::NormalisableRange<float>(1.0f, 20.0f, 0.01f, 0.5f), 4.0f));
        layout.add(std::make_unique<AudioParameterFloat>(
            juce::ParameterID{trackParamId(t, kCompAttackId), 1}, tp + "Comp Attack",
            juce::NormalisableRange<float>(0.0001f, 0.1f, 0.0001f, 0.4f), 0.005f));
        layout.add(std::make_unique<AudioParameterFloat>(
            juce::ParameterID{trackParamId(t, kCompReleaseId), 1}, tp + "Comp Release",
            juce::NormalisableRange<float>(0.005f, 1.0f, 0.001f, 0.4f), 0.1f));
        layout.add(std::make_unique<AudioParameterFloat>(
            juce::ParameterID{trackParamId(t, kCompMakeupId), 1}, tp + "Comp Makeup",
            juce::NormalisableRange<float>(0.0f, 24.0f, 0.1f), 0.0f));

        // Per-track saturator (drive/warmth). Drive in dB of pre-gain into the tanh.
        layout.add(std::make_unique<juce::AudioParameterBool>(
            juce::ParameterID{trackParamId(t, kSatOnId), 1}, tp + "Sat On", false));
        layout.add(std::make_unique<AudioParameterFloat>(
            juce::ParameterID{trackParamId(t, kSatDriveId), 1}, tp + "Sat Drive",
            juce::NormalisableRange<float>(0.0f, 36.0f, 0.1f), 6.0f));
        layout.add(std::make_unique<AudioParameterFloat>(
            juce::ParameterID{trackParamId(t, kSatMixId), 1}, tp + "Sat Mix",
            juce::NormalisableRange<float>(0.0f, 1.0f, 0.01f), 1.0f));

        // Per-track lo-fi bit crusher / sample-rate reducer (vintage grit).
        layout.add(std::make_unique<AudioParameterBool>(
            juce::ParameterID{trackParamId(t, kCrushOnId), 1}, tp + "Crush On", false));
        layout.add(std::make_unique<AudioParameterFloat>(
            juce::ParameterID{trackParamId(t, kCrushBitsId), 1}, tp + "Crush Bits",
            juce::NormalisableRange<float>(1.0f, 16.0f, 0.1f), 16.0f));
        layout.add(std::make_unique<AudioParameterInt>(
            juce::ParameterID{trackParamId(t, kCrushRateId), 1}, tp + "Crush Rate", 1, 64, 1));

        for (int l = 0; l < kNumLayers; ++l)
        {
            const auto lp = tp + "L" + juce::String(l + 1) + " ";
            // A layer plays its own dedicated slot (slotForLayer(t, l)); it is loaded
            // via loadSampleToLayer, so there is no per-layer slot-select parameter.
            layout.add(std::make_unique<AudioParameterFloat>(
                juce::ParameterID{layerParamId(t, l, "gain"), 1}, lp + "Gain", 0.0f, 1.0f, 1.0f));
            layout.add(std::make_unique<AudioParameterFloat>(
                juce::ParameterID{layerParamId(t, l, "tune"), 1}, lp + "Tune",
                juce::NormalisableRange<float>(-24.0f, 24.0f, 0.01f), 0.0f));
            layout.add(std::make_unique<AudioParameterFloat>(
                juce::ParameterID{layerParamId(t, l, "pan"), 1}, lp + "Pan", -1.0f, 1.0f, 0.0f));
            // Optional per-layer filter (overrides the track filter for this layer).
            layout.add(std::make_unique<juce::AudioParameterBool>(
                juce::ParameterID{layerParamId(t, l, "filterOn"), 1}, lp + "Filter On", false));
            juce::NormalisableRange<float> layerCutoff(20.0f, 20000.0f, 1.0f);
            layerCutoff.setSkewForCentre(1000.0f);
            layout.add(std::make_unique<AudioParameterFloat>(
                juce::ParameterID{layerParamId(t, l, "cutoff"), 1}, lp + "Cutoff", layerCutoff,
                20000.0f));
            layout.add(std::make_unique<AudioParameterFloat>(
                juce::ParameterID{layerParamId(t, l, "ftype"), 1}, lp + "Filter Type", 0.0f, 1.0f,
                0.0f));
            // Optional per-layer amp envelope (the core of layering). Off = the layer
            // keeps the cell's shared envelope; on = its own DAHDSR. Defaults mirror
            // the cell envelope so turning it on is a neutral starting point.
            layout.add(std::make_unique<juce::AudioParameterBool>(
                juce::ParameterID{layerParamId(t, l, "ampOn"), 1}, lp + "Env On", false));
            layout.add(std::make_unique<AudioParameterFloat>(
                juce::ParameterID{layerParamId(t, l, "ampDelay"), 1}, lp + "Env Delay",
                timeRange(5.0f), 0.0f));
            layout.add(std::make_unique<AudioParameterFloat>(
                juce::ParameterID{layerParamId(t, l, "ampAttack"), 1}, lp + "Env Attack",
                timeRange(5.0f), 0.001f));
            layout.add(std::make_unique<AudioParameterFloat>(
                juce::ParameterID{layerParamId(t, l, "ampHold"), 1}, lp + "Env Hold",
                timeRange(5.0f), 0.0f));
            layout.add(std::make_unique<AudioParameterFloat>(
                juce::ParameterID{layerParamId(t, l, "ampDecay"), 1}, lp + "Env Decay",
                timeRange(5.0f), 0.0f));
            layout.add(std::make_unique<AudioParameterFloat>(
                juce::ParameterID{layerParamId(t, l, "ampSustain"), 1}, lp + "Env Sustain", 0.0f,
                1.0f, 1.0f));
            layout.add(std::make_unique<AudioParameterFloat>(
                juce::ParameterID{layerParamId(t, l, "ampRelease"), 1}, lp + "Env Release",
                timeRange(5.0f), 0.05f));
            // Per-layer mute / solo (stack mixing). Mute silences the layer; if any
            // layer in the cell is soloed, only soloed layers sound.
            layout.add(std::make_unique<juce::AudioParameterBool>(
                juce::ParameterID{layerParamId(t, l, "mute"), 1}, lp + "Mute", false));
            layout.add(std::make_unique<juce::AudioParameterBool>(
                juce::ParameterID{layerParamId(t, l, "solo"), 1}, lp + "Solo", false));
            // Per-layer reverse: this layer plays backwards (a stack can mix
            // forward + reversed layers). Single mode uses layer 1's flag.
            layout.add(std::make_unique<juce::AudioParameterBool>(
                juce::ParameterID{layerParamId(t, l, "reverse"), 1}, lp + "Reverse", false));
            // Per-layer band filters (independent of the morph filter): a low-cut
            // (high-pass) and a high-cut (low-pass) to band-limit the layer.
            juce::NormalisableRange<float> hpRange(20.0f, 2000.0f, 1.0f);
            hpRange.setSkewForCentre(200.0f);
            juce::NormalisableRange<float> lpRange(200.0f, 20000.0f, 1.0f);
            lpRange.setSkewForCentre(2000.0f);
            layout.add(std::make_unique<juce::AudioParameterBool>(
                juce::ParameterID{layerParamId(t, l, "hpOn"), 1}, lp + "Low Cut On", false));
            layout.add(std::make_unique<AudioParameterFloat>(
                juce::ParameterID{layerParamId(t, l, "hpCut"), 1}, lp + "Low Cut", hpRange, 20.0f));
            layout.add(std::make_unique<juce::AudioParameterBool>(
                juce::ParameterID{layerParamId(t, l, "lpOn"), 1}, lp + "High Cut On", false));
            layout.add(std::make_unique<AudioParameterFloat>(
                juce::ParameterID{layerParamId(t, l, "lpCut"), 1}, lp + "High Cut", lpRange,
                20000.0f));
        }
    }

    return layout;
}

ColdAudioProcessor::ColdAudioProcessor()
    : AudioProcessor(BusesProperties().withOutput("Output", juce::AudioChannelSet::stereo(), true)),
      apvts(*this, nullptr, "PARAMS", createParameterLayout()), bank(kNumSlots),
      pool(std::make_unique<io::SampleBank>(kPoolSize))
{
    gainParam = apvts.getRawParameterValue(kGainId);
    polyphonyParam = apvts.getRawParameterValue(kPolyphonyId);
    loopModeParam = apvts.getRawParameterValue(kLoopModeId);
    loopStartParam = apvts.getRawParameterValue(kLoopStartId);
    loopEndParam = apvts.getRawParameterValue(kLoopEndId);
    rootNoteParam = apvts.getRawParameterValue(kRootNoteId);
    pitchBendRangeParam = apvts.getRawParameterValue(kPitchBendRangeId);
    modWheelToCutoffParam = apvts.getRawParameterValue(kModWheelToCutoffId);
    for (int i = 0; i < kNumCustomSteps; ++i)
        lfoStepParams[static_cast<size_t>(i)] =
            apvts.getRawParameterValue("lfoStep" + juce::String(i + 1));
    trackParam = apvts.getRawParameterValue(kTrackId);

    // Each track is fed the whole bank as its sample-select list; size the shared
    // windowed-pointer storage to match.
    slotPtrs.resize(static_cast<size_t>(bank.numSlots()));
    slotNumFrames.assign(static_cast<size_t>(bank.numSlots()), 0);
    modAttackParam = apvts.getRawParameterValue(kModAttackId);
    modDecayParam = apvts.getRawParameterValue(kModDecayId);
    modSustainParam = apvts.getRawParameterValue(kModSustainId);
    modReleaseParam = apvts.getRawParameterValue(kModReleaseId);
    modToCutoffParam = apvts.getRawParameterValue(kModToCutoffId);
    modToTypeParam = apvts.getRawParameterValue(kModToTypeId);
    midiAddressParam = apvts.getRawParameterValue(kMidiAddressId);
    delayTimeParam = apvts.getRawParameterValue(kDelayTimeId);
    delayFeedbackParam = apvts.getRawParameterValue(kDelayFeedbackId);
    delayToneParam = apvts.getRawParameterValue(kDelayToneId);
    delayReturnParam = apvts.getRawParameterValue(kDelayReturnId);
    delaySyncParam = apvts.getRawParameterValue(kDelaySyncId);
    delayDivisionParam = apvts.getRawParameterValue(kDelayDivisionId);
    reverbRoomParam = apvts.getRawParameterValue(kReverbRoomId);
    reverbDampParam = apvts.getRawParameterValue(kReverbDampId);
    reverbReturnParam = apvts.getRawParameterValue(kReverbReturnId);
    masterTiltOnParam = apvts.getRawParameterValue(kMasterTiltOnId);
    masterTiltParam = apvts.getRawParameterValue(kMasterTiltId);
    masterTiltPivotParam = apvts.getRawParameterValue(kMasterTiltPivotId);
    masterCompOnParam = apvts.getRawParameterValue(kMasterCompOnId);
    masterCompThresholdParam = apvts.getRawParameterValue(kMasterCompThresholdId);
    masterCompRatioParam = apvts.getRawParameterValue(kMasterCompRatioId);
    masterCompAttackParam = apvts.getRawParameterValue(kMasterCompAttackId);
    masterCompReleaseParam = apvts.getRawParameterValue(kMasterCompReleaseId);
    masterCompMakeupParam = apvts.getRawParameterValue(kMasterCompMakeupId);
    masterWidthOnParam = apvts.getRawParameterValue(kMasterWidthOnId);
    masterWidthParam = apvts.getRawParameterValue(kMasterWidthId);
    limiterOnParam = apvts.getRawParameterValue(kLimiterOnId);
    limiterCeilingParam = apvts.getRawParameterValue(kLimiterCeilingId);
    limiterReleaseParam = apvts.getRawParameterValue(kLimiterReleaseId);

    for (int t = 0; t < dsp::MultiEngine::kNumTracks; ++t)
    {
        const auto tt = static_cast<size_t>(t);
        layerModeParam[tt] = apvts.getRawParameterValue(trackParamId(t, "layerMode"));
        sourceParam[tt] = apvts.getRawParameterValue(trackParamId(t, "source"));
        poolSlotParam[tt] = apvts.getRawParameterValue(trackParamId(t, "poolSlot"));
        chokeGroupParam[tt] = apvts.getRawParameterValue(trackParamId(t, "chokeGroup"));
        levelParam[tt] = apvts.getRawParameterValue(trackParamId(t, "level"));
        panParam[tt] = apvts.getRawParameterValue(trackParamId(t, "pan"));
        delaySendParam[tt] = apvts.getRawParameterValue(trackParamId(t, "delaySend"));
        reverbSendParam[tt] = apvts.getRawParameterValue(trackParamId(t, "reverbSend"));
        attackParam[tt] = apvts.getRawParameterValue(trackParamId(t, kAttackId));
        decayParam[tt] = apvts.getRawParameterValue(trackParamId(t, kDecayId));
        sustainParam[tt] = apvts.getRawParameterValue(trackParamId(t, kSustainId));
        releaseParam[tt] = apvts.getRawParameterValue(trackParamId(t, kReleaseId));
        ampDelayParam[tt] = apvts.getRawParameterValue(trackParamId(t, kAmpDelayId));
        ampHoldParam[tt] = apvts.getRawParameterValue(trackParamId(t, kAmpHoldId));
        ampAtkCurveParam[tt] = apvts.getRawParameterValue(trackParamId(t, kAmpAtkCurveId));
        ampDecCurveParam[tt] = apvts.getRawParameterValue(trackParamId(t, kAmpDecCurveId));
        ampRelCurveParam[tt] = apvts.getRawParameterValue(trackParamId(t, kAmpRelCurveId));
        ampVelParam[tt] = apvts.getRawParameterValue(trackParamId(t, kAmpVelId));
        filterCutoffParam[tt] = apvts.getRawParameterValue(trackParamId(t, kFilterCutoffId));
        filterResonanceParam[tt] = apvts.getRawParameterValue(trackParamId(t, kFilterResonanceId));
        filterTypeParam[tt] = apvts.getRawParameterValue(trackParamId(t, kFilterTypeId));
        pitchEnvAmtParam[tt] = apvts.getRawParameterValue(trackParamId(t, kPitchEnvAmtId));
        pitchEnvDecayParam[tt] = apvts.getRawParameterValue(trackParamId(t, kPitchEnvDecayId));
        velToPitchParam[tt] = apvts.getRawParameterValue(trackParamId(t, kVelToPitchId));
        velToCutoffParam[tt] = apvts.getRawParameterValue(trackParamId(t, kVelToCutoffId));
        for (int l = 0; l < kNumCellLfos; ++l)
        {
            auto& lp = cellLfoParams[static_cast<size_t>(l)];
            auto raw = [&](const char* name)
            { return apvts.getRawParameterValue(trackParamId(t, lfoParamBase(l, name))); };
            lp.wave[tt] = raw("wave");
            lp.speed[tt] = raw("speed");
            lp.mult[tt] = raw("mult");
            lp.fade[tt] = raw("fade");
            lp.dest[tt] = raw("dest");
            lp.phase[tt] = raw("phase");
            lp.mode[tt] = raw("mode");
            lp.depth[tt] = raw("depth");
        }
        humanizePitchParam[tt] = apvts.getRawParameterValue(trackParamId(t, kHumanizePitchId));
        humanizeLevelParam[tt] = apvts.getRawParameterValue(trackParamId(t, kHumanizeLevelId));
        mapNoteParam[tt] = apvts.getRawParameterValue(trackParamId(t, kMapNoteId));
        compOnParam[tt] = apvts.getRawParameterValue(trackParamId(t, kCompOnId));
        compThreshParam[tt] = apvts.getRawParameterValue(trackParamId(t, kCompThreshId));
        compRatioParam[tt] = apvts.getRawParameterValue(trackParamId(t, kCompRatioId));
        compAttackParam[tt] = apvts.getRawParameterValue(trackParamId(t, kCompAttackId));
        compReleaseParam[tt] = apvts.getRawParameterValue(trackParamId(t, kCompReleaseId));
        compMakeupParam[tt] = apvts.getRawParameterValue(trackParamId(t, kCompMakeupId));
        satOnParam[tt] = apvts.getRawParameterValue(trackParamId(t, kSatOnId));
        satDriveParam[tt] = apvts.getRawParameterValue(trackParamId(t, kSatDriveId));
        satMixParam[tt] = apvts.getRawParameterValue(trackParamId(t, kSatMixId));
        crushOnParam[tt] = apvts.getRawParameterValue(trackParamId(t, kCrushOnId));
        crushBitsParam[tt] = apvts.getRawParameterValue(trackParamId(t, kCrushBitsId));
        crushRateParam[tt] = apvts.getRawParameterValue(trackParamId(t, kCrushRateId));
        for (int l = 0; l < kNumLayers; ++l)
        {
            const auto ll = static_cast<size_t>(l);
            layerGainParam[tt][ll] = apvts.getRawParameterValue(layerParamId(t, l, "gain"));
            layerTuneParam[tt][ll] = apvts.getRawParameterValue(layerParamId(t, l, "tune"));
            layerPanParam[tt][ll] = apvts.getRawParameterValue(layerParamId(t, l, "pan"));
            layerFilterOnParam[tt][ll] = apvts.getRawParameterValue(layerParamId(t, l, "filterOn"));
            layerCutoffParam[tt][ll] = apvts.getRawParameterValue(layerParamId(t, l, "cutoff"));
            layerTypeParam[tt][ll] = apvts.getRawParameterValue(layerParamId(t, l, "ftype"));
            layerAmpOnParam[tt][ll] = apvts.getRawParameterValue(layerParamId(t, l, "ampOn"));
            layerAmpDelayParam[tt][ll] = apvts.getRawParameterValue(layerParamId(t, l, "ampDelay"));
            layerAmpAttackParam[tt][ll] =
                apvts.getRawParameterValue(layerParamId(t, l, "ampAttack"));
            layerAmpHoldParam[tt][ll] = apvts.getRawParameterValue(layerParamId(t, l, "ampHold"));
            layerAmpDecayParam[tt][ll] = apvts.getRawParameterValue(layerParamId(t, l, "ampDecay"));
            layerAmpSustainParam[tt][ll] =
                apvts.getRawParameterValue(layerParamId(t, l, "ampSustain"));
            layerAmpReleaseParam[tt][ll] =
                apvts.getRawParameterValue(layerParamId(t, l, "ampRelease"));
            layerMuteParam[tt][ll] = apvts.getRawParameterValue(layerParamId(t, l, "mute"));
            layerSoloParam[tt][ll] = apvts.getRawParameterValue(layerParamId(t, l, "solo"));
            layerReverseParam[tt][ll] = apvts.getRawParameterValue(layerParamId(t, l, "reverse"));
            layerHpOnParam[tt][ll] = apvts.getRawParameterValue(layerParamId(t, l, "hpOn"));
            layerHpCutParam[tt][ll] = apvts.getRawParameterValue(layerParamId(t, l, "hpCut"));
            layerLpOnParam[tt][ll] = apvts.getRawParameterValue(layerParamId(t, l, "lpOn"));
            layerLpCutParam[tt][ll] = apvts.getRawParameterValue(layerParamId(t, l, "lpCut"));
        }
    }
    layerScratch.reserve(static_cast<size_t>(kNumLayers));
}

void ColdAudioProcessor::prepareToPlay(double sampleRate, int)
{
    const juce::ScopedLock sl(engineLock);
    multi.prepare(sampleRate);
    delay.prepare(sampleRate, 2.0); // up to 2 s echo
    reverb.prepare(sampleRate);
    tiltEq.prepare(sampleRate);
    masterComp.prepare(sampleRate);
    limiter.prepare(sampleRate);
    lastPolyphony = -1; // force a re-apply of polyphony on the next block
    updateEngineParameters();
}

void ColdAudioProcessor::releaseResources() {}

bool ColdAudioProcessor::isBusesLayoutSupported(const BusesLayout& layouts) const
{
    const auto& out = layouts.getMainOutputChannelSet();
    return out == juce::AudioChannelSet::mono() || out == juce::AudioChannelSet::stereo();
}

void ColdAudioProcessor::applySharedParamsToTrack(int track, bool polyChanged)
{
    auto& e = multi.track(track);

    if (polyChanged)
        e.setPolyphony(static_cast<int>(polyphonyParam->load()));

    const auto mode =
        static_cast<dsp::SampleVoice::LoopMode>(static_cast<int>(loopModeParam->load()));
    e.setLoopMode(mode);
    // Single mode plays layer 1 via the shared path, so it uses layer 1's reverse
    // flag; the layering modes set reverse per layer in the layer list below.
    e.setReverse(layerReverseParam[static_cast<size_t>(track)][0]->load() > 0.5f);

    // Loop points are relative to the track's base slot (slot == track index).
    const int frames = slotNumFrames[static_cast<size_t>(track)];
    if (frames > 0)
    {
        const int start = static_cast<int>(loopStartParam->load() * static_cast<float>(frames));
        const int end = static_cast<int>(loopEndParam->load() * static_cast<float>(frames));
        if (end > start)
            e.setLoopPoints(start, end);
    }

    const auto tt = static_cast<size_t>(track);
    e.setAmpEnvelope(attackParam[tt]->load(), decayParam[tt]->load(), sustainParam[tt]->load(),
                     releaseParam[tt]->load());
    e.setAmpEnvelopeDAH(ampDelayParam[tt]->load(), ampHoldParam[tt]->load());
    e.setAmpCurves(ampAtkCurveParam[tt]->load(), ampDecCurveParam[tt]->load(),
                   ampRelCurveParam[tt]->load());
    e.setAmpVelocity(ampVelParam[tt]->load());
    e.setModEnvelope(modAttackParam->load(), modDecayParam->load(), modSustainParam->load(),
                     modReleaseParam->load());
    e.setModRouting(modToCutoffParam->load(), modToTypeParam->load());
    e.setPitchEnvelope(pitchEnvAmtParam[tt]->load(), pitchEnvDecayParam[tt]->load());
    e.setVelToPitch(velToPitchParam[tt]->load());
    e.setVelToCutoff(velToCutoffParam[tt]->load());
    e.setHumanize(humanizePitchParam[tt]->load(), humanizeLevelParam[tt]->load());
    e.setCompressor(compOnParam[tt]->load() > 0.5f, compThreshParam[tt]->load(),
                    compRatioParam[tt]->load(), compAttackParam[tt]->load(),
                    compReleaseParam[tt]->load(), compMakeupParam[tt]->load());
    e.setSaturator(satOnParam[tt]->load() > 0.5f,
                   std::pow(10.0f, satDriveParam[tt]->load() / 20.0f), // dB -> linear pre-gain
                   satMixParam[tt]->load());
    e.setBitCrusher(crushOnParam[tt]->load() > 0.5f, crushBitsParam[tt]->load(),
                    static_cast<int>(crushRateParam[tt]->load()));
    e.setOutput(juce::Decibels::decibelsToGain(levelParam[tt]->load(), -60.0f),
                panParam[tt]->load());
    multi.setSendGain(track, 0, delaySendParam[tt]->load());
    multi.setSendGain(track, 1, reverbSendParam[tt]->load());
    e.setFilter(filterCutoffParam[tt]->load(), filterResonanceParam[tt]->load(),
                filterTypeParam[tt]->load());

    // The cell's two LFOs: rate from speed x multiplier (host tempo, or a fixed 120
    // BPM for the "(120)" multipliers), one destination each, depth DEP -64..63.
    // Pool cells: the sample list's pool part, with LFO -> Sample depth in slots.
    const bool poolMode = sourceParam[tt]->load() > 0.5f;
    e.clearModRoutes();
    for (int l = 0; l < kNumCellLfos; ++l)
    {
        const auto& lp = cellLfoParams[static_cast<size_t>(l)];
        const auto wave = static_cast<dsp::LfoShape>(static_cast<int>(lp.wave[tt]->load()));
        const int multChoice =
            std::clamp(static_cast<int>(lp.mult[tt]->load()), 0, kLfoFixedMultOffset * 2 - 1);
        const double multiplier =
            kLfoMultValues[static_cast<size_t>(multChoice % kLfoFixedMultOffset)];
        const double bpm = multChoice < kLfoFixedMultOffset ? hostBpm : 120.0;
        const auto rateHz =
            static_cast<float>(dsp::Lfo::tempoRateHz(lp.speed[tt]->load(), multiplier, bpm));

        e.setLfo(l, wave, rateHz, 1.0f);
        e.setLfoTrigMode(l, static_cast<dsp::LfoTrigMode>(static_cast<int>(lp.mode[tt]->load())));
        e.setLfoFade(l, lp.fade[tt]->load() / kLfoDepthScale);
        // The phase knob is the start phase, or the slew when the wave is Random.
        const float phase = lp.phase[tt]->load();
        const bool random = wave == dsp::LfoShape::Random;
        e.setLfoPhase(l, random ? 0.0f : phase / 128.0f);
        e.setLfoSlew(l, random ? phase / 127.0f : 0.0f);
        // The Custom wave is the designer's step levels.
        if (wave == dsp::LfoShape::Custom)
        {
            std::array<float, kNumCustomSteps> steps{};
            for (int i = 0; i < kNumCustomSteps; ++i)
                steps[static_cast<size_t>(i)] = lfoStepParams[static_cast<size_t>(i)]->load();
            e.setLfoCustomShape(l, steps.data(), kNumCustomSteps);
        }

        const auto* d = lfoDestination(l, static_cast<int>(lp.dest[tt]->load()));
        const float depth = lp.depth[tt]->load() / kLfoDepthScale;
        if (d != nullptr && std::abs(depth) > 1.0e-4f)
        {
            const bool poolSample = poolMode && d->destination == dsp::ModDestination::SampleSelect;
            e.addModRoute(l, d->destination, depth * (poolSample ? kLfoDepthScale : d->fullScale),
                          d->layer);
        }
    }

    // Multilayer: Single (one sample per trig — layer 0, or LFO->sample roaming the
    // cell's loaded layers), Stack (all loaded layers at once), RoundRobin (one loaded
    // layer per trig, cycling) or Velocity (one loaded layer chosen by hit strength).
    // Each layer plays its own dedicated slot, so `sampleIndex` is the LOCAL index l
    // into the track's per-cell sample list built by rebuildTrackSamples. A layer with
    // no sample loaded contributes nothing.
    if (poolMode)
    {
        // One pool sample per note: Pool Slot (clamped to the loaded pool), moved by
        // LFO -> Sample inside the pool only. The layer modes do not apply.
        const int loaded = pool->loadedCount();
        const int slot =
            std::clamp(static_cast<int>(poolSlotParam[tt]->load()), 1, std::max(1, loaded));
        e.setSelectRange(kNumLayers, kPoolSize);
        e.setBaseSampleIndex(kNumLayers + slot - 1);
        e.setLayerMode(dsp::Engine::LayerMode::Select);
        return;
    }
    e.setSelectRange(0, kNumLayers);
    e.setBaseSampleIndex(0);

    const auto layerMode =
        static_cast<dsp::Engine::LayerMode>(static_cast<int>(layerModeParam[tt]->load()));
    e.setLayerMode(layerMode);

    const bool layeringMode = layerMode == dsp::Engine::LayerMode::Stack ||
                              layerMode == dsp::Engine::LayerMode::RoundRobin ||
                              layerMode == dsp::Engine::LayerMode::Velocity;

    // Solo / mute are stack-mixing controls. In Single the engine plays one layer via
    // a separate path that ignores them, so an active solo/mute would silently do
    // nothing. Promote Single to a filtered stack whenever a loaded layer is muted or
    // soloed, so solo/mute always take effect.
    bool anyMix = false;
    for (int l = 0; l < kNumLayers; ++l)
    {
        const auto ll = static_cast<size_t>(l);
        if (bank.isSlotLoaded(slotForLayer(track, l)) &&
            (layerMuteParam[tt][ll]->load() > 0.5f || layerSoloParam[tt][ll]->load() > 0.5f))
            anyMix = true;
    }

    if (layeringMode || anyMix)
    {
        // Solo takes priority: if any layer in the cell is soloed, only soloed layers
        // sound. Otherwise every non-muted loaded layer sounds.
        bool anySolo = false;
        for (int l = 0; l < kNumLayers; ++l)
            if (layerSoloParam[tt][static_cast<size_t>(l)]->load() > 0.5f)
                anySolo = true;

        layerScratch.clear();
        for (int l = 0; l < kNumLayers; ++l)
        {
            const auto ll = static_cast<size_t>(l);
            if (!bank.isSlotLoaded(slotForLayer(track, l)))
                continue; // empty layer -> silent
            const bool muted = layerMuteParam[tt][ll]->load() > 0.5f;
            const bool soloed = layerSoloParam[tt][ll]->load() > 0.5f;
            if (muted || (anySolo && !soloed))
                continue; // muted, or another layer is soloed -> excluded from the mix
            dsp::Engine::Layer layer;
            layer.sampleIndex = l;
            layer.gain = layerGainParam[tt][ll]->load();
            layer.tuneSemitones = layerTuneParam[tt][ll]->load();
            layer.enabled = true;
            layer.pan = layerPanParam[tt][ll]->load();
            layer.filterOverride = layerFilterOnParam[tt][ll]->load() > 0.5f;
            layer.cutoffHz = layerCutoffParam[tt][ll]->load();
            layer.resonance = 0.707f;
            layer.type = layerTypeParam[tt][ll]->load();
            // Per-layer amp envelope (core of layering): its own DAHDSR when Env On.
            layer.ampOverride = layerAmpOnParam[tt][ll]->load() > 0.5f;
            layer.ampDelay = layerAmpDelayParam[tt][ll]->load();
            layer.ampAttack = layerAmpAttackParam[tt][ll]->load();
            layer.ampHold = layerAmpHoldParam[tt][ll]->load();
            layer.ampDecay = layerAmpDecayParam[tt][ll]->load();
            layer.ampSustain = layerAmpSustainParam[tt][ll]->load();
            layer.ampRelease = layerAmpReleaseParam[tt][ll]->load();
            layer.reversed = layerReverseParam[tt][ll]->load() > 0.5f;
            layer.lowCutOn = layerHpOnParam[tt][ll]->load() > 0.5f;
            layer.lowCutHz = layerHpCutParam[tt][ll]->load();
            layer.highCutOn = layerLpOnParam[tt][ll]->load() > 0.5f;
            layer.highCutHz = layerLpCutParam[tt][ll]->load();
            layerScratch.push_back(layer);
        }
        if (!layeringMode)
        {
            // Single stays "one layer per note": solo/mute only choose WHICH layer,
            // so keep just the first that passed the filter (played via the stack
            // path as a one-element stack). Empty -> silent.
            if (layerScratch.size() > 1)
                layerScratch.resize(1);
            e.setLayerMode(dsp::Engine::LayerMode::Stack);
        }
        e.setLayers(layerScratch);
    }
}

void ColdAudioProcessor::updateEngineParameters()
{
    // Shared sound params drive every track (each keeps its own voice pool + filter
    // + LFO state). Polyphony is destructive (resets the pool) so it is guarded.
    const int poly = static_cast<int>(polyphonyParam->load());
    const bool polyChanged = poly != lastPolyphony;
    if (polyChanged)
        lastPolyphony = poly;

    for (int t = 0; t < dsp::MultiEngine::kNumTracks; ++t)
        applySharedParamsToTrack(t, polyChanged);
}

void ColdAudioProcessor::processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    juce::ScopedNoDenormals noDenormals;
    const juce::ScopedLock sl(engineLock);

    const int numChannels = buffer.getNumChannels();
    const int numSamples = buffer.getNumSamples();
    buffer.clear();

    // Capture the host tempo for LFO sync (falls back to the last known BPM).
    if (auto* ph = getPlayHead())
        if (auto pos = ph->getPosition())
            if (auto bpm = pos->getBpm())
                hostBpm = *bpm;

    updateEngineParameters();

    // Channel-pointer view for the engine (up to a normal stereo pair).
    float* channels[2] = {nullptr, nullptr};
    for (int ch = 0; ch < numChannels && ch < 2; ++ch)
        channels[ch] = buffer.getWritePointer(ch);
    const int engineChannels = juce::jmin(numChannels, 2);

    // Only route through the FX send path when at least one cell actually sends to
    // the delay or reverb; otherwise take the zero-cost dry path (a plain summed
    // render, no per-track scratch, no FX) so an untouched kit costs nothing extra.
    bool anySend = false;
    for (int t = 0; t < dsp::MultiEngine::kNumTracks && !anySend; ++t)
    {
        const auto tt = static_cast<size_t>(t);
        if (delaySendParam[tt]->load() > 0.0f || reverbSendParam[tt]->load() > 0.0f)
            anySend = true;
        // An LFO on a send can open it even when the send knob is at 0.
        for (int l = 0; l < kNumCellLfos && !anySend; ++l)
        {
            const auto& lp = cellLfoParams[static_cast<size_t>(l)];
            const auto* d = lfoDestination(l, static_cast<int>(lp.dest[tt]->load()));
            const bool sendDest =
                d != nullptr && (d->destination == dsp::ModDestination::DelaySend ||
                                 d->destination == dsp::ModDestination::ReverbSend);
            if (sendDest && std::abs(lp.depth[tt]->load()) > 1.0e-4f)
                anySend = true;
        }
    }

    // Send buses for the delay + reverb: cleared per block, filled (scaled by each
    // cell's sends) alongside the main render, then processed by each FX and mixed
    // back below. Only prepared on the FX path.
    const auto ec = static_cast<size_t>(engineChannels);
    auto prepareBus = [&](std::vector<std::vector<float>>& buf, std::vector<float*>& ptrs)
    {
        if (buf.size() < ec)
            buf.resize(ec);
        ptrs.clear();
        for (int ch = 0; ch < engineChannels; ++ch)
        {
            auto& row = buf[static_cast<size_t>(ch)];
            if (static_cast<int>(row.size()) < numSamples)
                row.resize(static_cast<size_t>(numSamples));
            std::fill_n(row.data(), numSamples, 0.0f);
            ptrs.push_back(row.data());
        }
    };
    if (anySend)
    {
        prepareBus(delayBuffer, delayPtrs);
        prepareBus(reverbBuffer, reverbPtrs);
    }
    float* const* delayOut = anySend ? delayPtrs.data() : nullptr;
    float* const* reverbOut = anySend ? reverbPtrs.data() : nullptr;

    const int rootNote = static_cast<int>(rootNoteParam->load());

    // Render in segments split on MIDI event boundaries for sample-accurate trigs.
    // Notes route to a track either by MIDI channel (channel N ->
    // track N-1) or, in Note Map mode, by note number like a GM drum map.
    const bool noteMap = midiAddressParam->load() > 0.5f;

    // Fire cell `t`, applying its choke / mute group first: if it belongs to a
    // non-zero group, release every voice in that group (itself included) so only one
    // sound in the group rings at a time — classic hi-hat choke.
    auto fireCell = [this](int t, int note, float vel, int root)
    {
        const int group = static_cast<int>(chokeGroupParam[static_cast<size_t>(t)]->load());
        if (group > 0)
            for (int tt = 0; tt < dsp::MultiEngine::kNumTracks; ++tt)
                if (static_cast<int>(chokeGroupParam[static_cast<size_t>(tt)]->load()) == group)
                    multi.stopAllNotes(tt);
        multi.noteOn(t, note, vel, root);
    };

    int pos = 0;
    for (const auto meta : midi)
    {
        const int eventTime = juce::jlimit(0, numSamples, meta.samplePosition);
        if (eventTime > pos)
        {
            multi.renderNextBlock(channels, delayOut, reverbOut, engineChannels, pos,
                                  eventTime - pos);
            pos = eventTime;
        }

        const auto msg = meta.getMessage();
        const bool isOn = msg.isNoteOn() && msg.getFloatVelocity() > 0.0f;
        const bool isOff = msg.isNoteOff() || msg.isNoteOn(); // note-on vel 0 is a note-off

        if (noteMap && (isOn || isOff))
        {
            // The note number triggers every cell whose Note Map key matches it, so
            // cells can sit on arbitrary (non-consecutive) notes like a GM drum map,
            // and several cells can share a note. Each plays at its natural pitch
            // (trigger at rootNote so the playback ratio is 1).
            const int note = msg.getNoteNumber();
            for (int t = 0; t < dsp::MultiEngine::kNumTracks; ++t)
            {
                if (static_cast<int>(mapNoteParam[static_cast<size_t>(t)]->load()) != note)
                    continue;
                if (isOn)
                    fireCell(t, rootNote, msg.getFloatVelocity(), rootNote);
                else
                    multi.noteOff(t, rootNote);
            }
        }
        else if (isOn)
        {
            const int t = dsp::MultiEngine::trackForChannel(msg.getChannel());
            if (t >= 0)
                fireCell(t, msg.getNoteNumber(), msg.getFloatVelocity(), rootNote);
        }
        else if (isOff)
            multi.routeNoteOff(msg.getChannel(), msg.getNoteNumber());
        else if (msg.isPitchWheel())
        {
            // Normalise the 14-bit wheel (0..16383, centre 8192) to [-1, 1] and scale
            // by the bend range; applied live to every track's sounding voices.
            const float norm = (static_cast<float>(msg.getPitchWheelValue()) - 8192.0f) / 8192.0f;
            multi.setPitchBend(norm * pitchBendRangeParam->load());
        }
        else if (msg.isController() && msg.getControllerNumber() == 1)
        {
            // Mod wheel (CC1): 0..127 -> [0, 1] scaled by the cutoff depth (octaves),
            // applied live to every track's filters.
            const float amt = static_cast<float>(msg.getControllerValue()) / 127.0f;
            multi.setWheelCutoff(amt * modWheelToCutoffParam->load());
        }
        else if (msg.isAllNotesOff() || msg.isAllSoundOff())
            multi.reset();
    }

    if (pos < numSamples)
        multi.renderNextBlock(channels, delayOut, reverbOut, engineChannels, pos, numSamples - pos);

    // Delay + reverb send/return: process each accumulated bus (in place -> wet) and
    // mix it back into the main output at its return level. Skipped entirely on the
    // dry path (no active sends), so it costs nothing when unused.
    if (anySend)
    {
        // Delay time: a musical division of the host tempo when synced, else free ms.
        float delaySeconds = delayTimeParam->load() * 0.001f;
        if (delaySyncParam->load() > 0.5f && hostBpm > 0.0)
        {
            const auto idx =
                static_cast<size_t>(std::clamp(static_cast<int>(delayDivisionParam->load()), 0,
                                               static_cast<int>(kDivisionBeats.size()) - 1));
            delaySeconds = static_cast<float>(kDivisionBeats[idx] * 60.0 / hostBpm);
        }
        delay.setParameters(delaySeconds, delayFeedbackParam->load(), delayToneParam->load());
        delay.processBlock(delayOut, engineChannels, numSamples);
        reverb.setParameters(reverbRoomParam->load(), reverbDampParam->load());
        reverb.processBlock(reverbOut, engineChannels, numSamples);
        sendsWereActive = true;

        const float delayRet = delayReturnParam->load();
        const float reverbRet = reverbReturnParam->load();
        for (int ch = 0; ch < engineChannels; ++ch)
        {
            const float* dw = delayPtrs[static_cast<size_t>(ch)];
            const float* rw = reverbPtrs[static_cast<size_t>(ch)];
            float* dst = channels[ch];
            for (int n = 0; n < numSamples; ++n)
                dst[n] += dw[n] * delayRet + rw[n] * reverbRet;
        }
    }
    else if (sendsWereActive)
    {
        // First dry block after the sends went silent: clear the FX tails once so
        // turning a send back on later starts clean (and to avoid clearing a 2 s
        // buffer every block).
        delay.reset();
        reverb.reset();
        sendsWereActive = false;
    }

    // Master tilt EQ first (tone): shape the overall balance before the dynamics.
    // No cost while disabled.
    tiltEq.setEnabled(masterTiltOnParam->load() > 0.5f);
    if (tiltEq.enabled())
    {
        tiltEq.setParameters(masterTiltParam->load(), masterTiltPivotParam->load());
        tiltEq.processBlock(channels, engineChannels, numSamples);
    }

    // Master glue compressor on the summed mix, before the master gain: glue a
    // busy kit together ahead of the brickwall limiter. No cost while disabled.
    masterComp.setEnabled(masterCompOnParam->load() > 0.5f);
    if (masterComp.enabled())
    {
        masterComp.setParameters(masterCompThresholdParam->load(), masterCompRatioParam->load(),
                                 masterCompAttackParam->load(), masterCompReleaseParam->load(),
                                 masterCompMakeupParam->load());
        masterComp.processBlock(channels, engineChannels, numSamples);
    }

    const float gainLinear = juce::Decibels::decibelsToGain(gainParam->load(), -60.0f);
    buffer.applyGain(gainLinear);

    // Master stereo width (mid/side) after the gain, before the limiter: narrow or
    // widen the whole image. No cost while disabled; needs a true stereo pair.
    stereoWidth.setEnabled(masterWidthOnParam->load() > 0.5f);
    if (stereoWidth.enabled())
    {
        stereoWidth.setWidth(masterWidthParam->load());
        stereoWidth.processBlock(channels, engineChannels, numSamples);
    }

    // Master brickwall limiter last: hold the final output at the ceiling so a
    // dense mix (many cells + FX returns) can't clip. No cost while disabled.
    limiter.setEnabled(limiterOnParam->load() > 0.5f);
    if (limiter.enabled())
    {
        limiter.setParameters(limiterCeilingParam->load(), limiterReleaseParam->load() * 0.001f);
        limiter.processBlock(channels, engineChannels, numSamples);
    }
}

void ColdAudioProcessor::rebuildTrackSamples()
{
    // Each cell owns kNumLayers dedicated slots: track t's sample list is exactly
    // its own layers [slotForLayer(t, 0) .. slotForLayer(t, kNumLayers-1)], so the
    // LOCAL sample index l is layer l. Base index 0 is layer 0 (what Single plays);
    // an LFO->sample-select roams the cell's loaded layers (round-robin). Each slot
    // carries its own [start, length) window; empty layers are invalid refs.
    // The pool follows the layers in every cell's list (indices kNumLayers..), shared
    // by all cells; a Pool cell's select range covers just that part.
    std::vector<dsp::Engine::SampleRef> poolRefs(static_cast<size_t>(kPoolSize));
    poolPtrs.resize(static_cast<size_t>(kPoolSize));
    for (int i = 0; i < kPoolSize; ++i)
    {
        const auto& s = pool->slot(i);
        auto& ptrs = poolPtrs[static_cast<size_t>(i)];
        ptrs.clear();
        if (!s.isLoaded())
            continue;
        for (const auto& ch : s.data.channels)
            ptrs.push_back(ch.data() + s.effectiveStart());
        poolRefs[static_cast<size_t>(i)] = {ptrs.data(), s.data.numChannels(), s.effectiveLength(),
                                            s.data.sampleRate};
    }

    for (int t = 0; t < dsp::MultiEngine::kNumTracks; ++t)
    {
        std::vector<dsp::Engine::SampleRef> refs(static_cast<size_t>(kNumLayers));
        refs.reserve(static_cast<size_t>(kNumLayers) + static_cast<size_t>(kPoolSize));
        for (int l = 0; l < kNumLayers; ++l)
        {
            const int k = slotForLayer(t, l);
            const auto& s = bank.slot(k);
            auto& ptrs = slotPtrs[static_cast<size_t>(k)];
            ptrs.clear();

            if (!s.isLoaded())
            {
                slotNumFrames[static_cast<size_t>(k)] = 0;
                continue; // leave refs[l] as a default (invalid) SampleRef
            }

            const int start = s.effectiveStart();
            const int length = s.effectiveLength();
            for (const auto& ch : s.data.channels)
                ptrs.push_back(ch.data() + start);
            slotNumFrames[static_cast<size_t>(k)] = length;

            refs[static_cast<size_t>(l)] = {ptrs.data(), s.data.numChannels(), length,
                                            s.data.sampleRate};
        }

        refs.insert(refs.end(), poolRefs.begin(), poolRefs.end());

        auto& e = multi.track(t);
        e.setSampleList(refs);
        e.setBaseSampleIndex(0); // layer 0 is the cell's primary sample
    }
    lastPolyphony = -1; // setSampleList reset the pools; force a param re-apply
}

bool ColdAudioProcessor::loadSampleToSlot(int slot, const juce::File& file)
{
    const juce::ScopedLock sl(engineLock);
    if (!bank.loadSlot(slot, file))
        return false;
    // A slot belongs to one cell's layer set, so rebuild the tracks' sample views.
    rebuildTrackSamples();
    return true;
}

bool ColdAudioProcessor::loadSampleToLayer(int track, int layer, const juce::File& file)
{
    if (track < 0 || track >= dsp::MultiEngine::kNumTracks || layer < 0 || layer >= kNumLayers)
        return false;
    return loadSampleToSlot(slotForLayer(track, layer), file);
}

bool ColdAudioProcessor::loadSampleToTrack(int track, const juce::File& file)
{
    return loadSampleToLayer(track, 0, file); // the cell's primary sample (layer 0)
}

bool ColdAudioProcessor::loadSampleFile(const juce::File& file)
{
    return loadSampleToTrack(selectedTrack(), file);
}

int ColdAudioProcessor::loadFolder(const juce::File& directory)
{
    if (!directory.isDirectory())
        return 0;

    auto files = directory.findChildFiles(juce::File::findFiles, false, "*.wav;*.aiff;*.aif;*.mp3");
    files.sort();

    int loaded = 0;
    for (const auto& file : files)
    {
        if (loaded >= dsp::MultiEngine::kNumTracks)
            break; // one sample per cell (its layer 0)
        if (loadSampleToTrack(loaded, file))
            ++loaded;
    }
    return loaded;
}

int ColdAudioProcessor::setPoolFiles(const juce::Array<juce::File>& files)
{
    // Decode into a fresh pool first so the audio thread only waits for the swap.
    auto fresh = std::make_unique<io::SampleBank>(kPoolSize);
    int loaded = 0;
    for (const auto& file : files)
    {
        if (loaded >= kPoolSize)
            break;
        if (fresh->loadSlot(loaded, file))
            ++loaded;
    }
    {
        const juce::ScopedLock sl(engineLock);
        std::swap(pool, fresh);
        rebuildTrackSamples();
    }
    return loaded;
}

int ColdAudioProcessor::loadPoolFolder(const juce::File& directory)
{
    if (!directory.isDirectory())
        return 0;
    auto files = directory.findChildFiles(juce::File::findFiles, false, "*.wav;*.aiff;*.aif;*.mp3");
    files.sort();
    return setPoolFiles(files);
}

void ColdAudioProcessor::clearPool()
{
    setPoolFiles({});
}

int ColdAudioProcessor::poolSize() const
{
    return pool->loadedCount();
}

juce::String ColdAudioProcessor::poolSampleName(int index) const
{
    const auto& s = pool->slot(index);
    return s.isLoaded() ? s.name : juce::String();
}

int ColdAudioProcessor::importBatteryKit(const juce::File& kitFile, const juce::File& sampleFolder)
{
    const auto kit = io::parseBatteryKitFile(kitFile);
    if (!kit.valid())
        return 0;

    auto setParam = [this](const juce::String& id, float value)
    {
        if (auto* p = apvts.getParameter(id))
            p->setValueNotifyingHost(p->convertTo0to1(value));
    };

    // Resolve a Battery-stored sample name to a real file under the folder
    // (recursive). Handles exact and truncated names via io::bestKitSampleMatch —
    // Battery often truncates the stored name. Returns a non-existent File if
    // nothing matches. Enumerated once per call (kits hold a few dozen cells).
    auto resolveSample = [&sampleFolder](const juce::String& name) -> juce::File
    {
        if (name.isEmpty() || !sampleFolder.isDirectory())
            return {};
        const auto files = sampleFolder.findChildFiles(juce::File::findFiles, true, "*");
        juce::StringArray names;
        for (const auto& f : files)
            names.add(f.getFileName());
        const int idx = io::bestKitSampleMatch(name, names);
        return idx >= 0 ? files[idx] : juce::File{};
    };

    const int n = std::min(static_cast<int>(kit.cells.size()), dsp::MultiEngine::kNumTracks);
    bool mappedAnyKey = false;
    for (int t = 0; t < n; ++t)
    {
        const auto& cell = kit.cells[static_cast<size_t>(t)];

        if (const auto file = resolveSample(cell.file); file.existsAsFile())
            loadSampleToTrack(t, file); // the cell's primary sample (layer 0)

        // Per-track amp AHDSR (delay 0; curves left linear).
        setParam(trackParamId(t, kAmpDelayId), 0.0f);
        setParam(trackParamId(t, kAttackId), cell.attackSeconds());
        setParam(trackParamId(t, kAmpHoldId), cell.holdSeconds());
        setParam(trackParamId(t, kDecayId), cell.decaySeconds());
        setParam(trackParamId(t, kSustainId), cell.sustainLevel());
        setParam(trackParamId(t, kReleaseId), cell.releaseSeconds());

        // Cell tune / pan / volume land on the track's first layer.
        setParam(layerParamId(t, 0, "tune"), cell.tuneSemitones());
        setParam(layerParamId(t, 0, "pan"), cell.coldPan());
        setParam(layerParamId(t, 0, "gain"), cell.coldGain());

        // Each cell answers to its own root key (GM-drum style, non-consecutive).
        if (cell.rootKey >= 0)
        {
            setParam(trackParamId(t, kMapNoteId), static_cast<float>(cell.rootKey));
            mappedAnyKey = true;
        }
    }

    // If any cell carried a key, switch to Note Map so the kit plays by its keys.
    if (mappedAnyKey)
        setParam(kMidiAddressId, 1.0f);

    return n;
}

void ColdAudioProcessor::selectTrack(int track)
{
    track = juce::jlimit(0, dsp::MultiEngine::kNumTracks - 1, track);
    if (auto* p = apvts.getParameter(kTrackId))
        p->setValueNotifyingHost(p->convertTo0to1(static_cast<float>(track)));
}

int ColdAudioProcessor::selectedTrack() const
{
    return trackParam != nullptr ? static_cast<int>(trackParam->load()) : 0;
}

void ColdAudioProcessor::auditionCell(int track)
{
    dsp::Logger::instance().log("auditionCell(track=" + std::to_string(track) + ")");
    if (track < 0 || track >= dsp::MultiEngine::kNumTracks)
        return;
    const juce::ScopedLock sl(engineLock);
    // Settle the engine parameters first so the pool is sized and configured — a
    // fresh load marks polyphony dirty, and the note must survive the next block's
    // param apply (which would otherwise reset the pool out from under it).
    updateEngineParameters();
    const int root = rootNoteParam != nullptr ? static_cast<int>(rootNoteParam->load()) : 60;
    multi.noteOn(track, root, 1.0f, root);
}

void ColdAudioProcessor::releaseCell(int track)
{
    if (track < 0 || track >= dsp::MultiEngine::kNumTracks)
        return;
    const juce::ScopedLock sl(engineLock);
    // One-shots ring out on their own (a quick click still plays the whole hit);
    // only sustaining (looping) cells are gated by releasing the note.
    const auto mode = static_cast<dsp::SampleVoice::LoopMode>(
        static_cast<int>(loopModeParam != nullptr ? loopModeParam->load() : 0.0f));
    if (mode == dsp::SampleVoice::LoopMode::OneShot)
        return;
    const int root = rootNoteParam != nullptr ? static_cast<int>(rootNoteParam->load()) : 60;
    multi.noteOff(track, root);
}

int ColdAudioProcessor::numSlots() const
{
    return bank.numSlots();
}

juce::String ColdAudioProcessor::loadedSampleName() const
{
    const auto tt = static_cast<size_t>(selectedTrack());
    if (sourceParam[tt]->load() > 0.5f) // a Pool cell: its pool slot
    {
        const int slot =
            std::clamp(static_cast<int>(poolSlotParam[tt]->load()), 1, std::max(1, poolSize()));
        const auto name = poolSampleName(slot - 1);
        return "Pool " + juce::String(slot) + ": " +
               (name.isNotEmpty() ? name : juce::String("(empty pool)"));
    }
    const auto& s = bank.slot(slotForLayer(selectedTrack(), 0)); // the cell's primary sample
    return s.isLoaded() ? s.name : juce::String("(no sample)");
}

juce::String ColdAudioProcessor::slotSampleName(int slot) const
{
    const auto& s = bank.slot(slot);
    return s.isLoaded() ? s.name : juce::String();
}

dsp::WaveformPeaks ColdAudioProcessor::slotWaveform(int slot, int numBins) const
{
    const auto& s = bank.slot(slot);
    if (!s.isLoaded())
        return {};

    const int numCh = s.data.numChannels();
    std::vector<const float*> ch(static_cast<size_t>(numCh));
    for (int c = 0; c < numCh; ++c)
        ch[static_cast<size_t>(c)] = s.data.channels[static_cast<size_t>(c)].data();

    return dsp::computeWaveformPeaks(ch.data(), numCh, 0, s.data.numFrames(), numBins);
}

int ColdAudioProcessor::slotTotalFrames(int slot) const
{
    return bank.slot(slot).numFrames();
}

int ColdAudioProcessor::slotWindowStart(int slot) const
{
    return bank.slot(slot).effectiveStart();
}

int ColdAudioProcessor::slotWindowLength(int slot) const
{
    return bank.slot(slot).effectiveLength();
}

double ColdAudioProcessor::slotSampleRate(int slot) const
{
    const auto& s = bank.slot(slot);
    return s.isLoaded() ? s.data.sampleRate : 0.0;
}

void ColdAudioProcessor::setSlotStartFrames(int slot, int startFrames)
{
    const juce::ScopedLock sl(engineLock);
    bank.setSlotStart(slot, startFrames);
    rebuildTrackSamples(); // re-offset the tracks' sample views to the new window
}

void ColdAudioProcessor::setSlotLengthFrames(int slot, int lengthFrames)
{
    const juce::ScopedLock sl(engineLock);
    bank.setSlotLength(slot, lengthFrames);
    rebuildTrackSamples();
}

juce::AudioProcessorEditor* ColdAudioProcessor::createEditor()
{
    return new ColdAudioProcessorEditor(*this);
}

void ColdAudioProcessor::getStateInformation(juce::MemoryBlock& destData)
{
    // Wrapper: the APVTS params and the bank live as sibling children so the bank
    // never leaks into (and duplicates within) the parameter tree across saves.
    juce::ValueTree root("ColdState");
    root.appendChild(apvts.copyState(), nullptr);

    juce::ValueTree bankTree("bank");
    for (int i = 0; i < bank.numSlots(); ++i)
    {
        const auto& s = bank.slot(i);
        if (!s.isLoaded() || s.path.isEmpty())
            continue;
        juce::ValueTree slotTree("slot");
        slotTree.setProperty("index", i, nullptr);
        slotTree.setProperty("path", s.path, nullptr);
        slotTree.setProperty("start", s.start, nullptr);
        slotTree.setProperty("length", s.length, nullptr);
        bankTree.appendChild(slotTree, nullptr);
    }
    root.appendChild(bankTree, nullptr);

    juce::ValueTree poolTree("pool");
    for (int i = 0; i < kPoolSize; ++i)
    {
        const auto& s = pool->slot(i);
        if (!s.isLoaded() || s.path.isEmpty())
            continue;
        juce::ValueTree sampleTree("sample");
        sampleTree.setProperty("path", s.path, nullptr);
        poolTree.appendChild(sampleTree, nullptr);
    }
    root.appendChild(poolTree, nullptr);

    if (auto xml = root.createXml())
        copyXmlToBinary(*xml, destData);
}

namespace
{
// Older projects stored ONE global LFO (wave, rate in Hz or a tempo division, depth,
// trig mode and four "->" depth knobs). Move it onto every cell: the first two
// non-zero routes (in the order sample, pitch, cutoff, filter type) become LFO 1 and
// LFO 2, so a saved project keeps its modulation. No-op for newer projects.
void migrateLegacyLfo(juce::ValueTree& params)
{
    auto legacy = [&params](const char* id, float fallback)
    {
        const auto node = params.getChildWithProperty("id", id);
        return node.isValid() ? static_cast<float>(node.getProperty("value")) : fallback;
    };
    if (!params.getChildWithProperty("id", kLegacyLfoShapeId).isValid())
        return; // saved by a version with per-cell LFOs

    struct Route
    {
        int dest; // index into the destination choices (1 = Sample ...)
        float amount;
    };
    std::vector<Route> routes;
    const float legacyDepth = legacy(kLegacyLfoDepthId, 1.0f);
    const std::array<std::pair<const char*, int>, 4> order{{{kLegacyLfoToSampleId, 1},
                                                            {kLegacyLfoToPitchId, 2},
                                                            {kLegacyLfoToCutoffId, 3},
                                                            {kLegacyLfoToTypeId, 4}}};
    for (const auto& [id, dest] : order)
        if (const float amount = legacy(id, 0.0f) * legacyDepth; std::abs(amount) > 1.0e-4f)
            routes.push_back({dest, amount});
    if (routes.empty())
        return;

    // Rate -> speed x multiplier: a tempo division keeps following the tempo; a free
    // rate in Hz maps onto the fixed-120-BPM multipliers. Pick the smallest
    // multiplier that keeps the speed within its 63 limit.
    double product = 0.0;
    int multOffset = 0;
    if (legacy(kLegacyLfoSyncId, 0.0f) > 0.5f)
    {
        const int div = std::clamp(static_cast<int>(legacy(kLegacyLfoDivisionId, 4.0f)), 0,
                                   static_cast<int>(kDivisionBeats.size()) - 1);
        product = 512.0 / kDivisionBeats[static_cast<size_t>(div)]; // 128 = one cycle per bar
    }
    else
    {
        product = static_cast<double>(legacy(kLegacyLfoRateId, 2.0f)) * 256.0; // Hz at 120 BPM
        multOffset = kLfoFixedMultOffset;
    }
    int multIndex = static_cast<int>(kLfoMultValues.size()) - 1;
    for (int i = 0; i < static_cast<int>(kLfoMultValues.size()); ++i)
        if (product / kLfoMultValues[static_cast<size_t>(i)] <= 63.0)
        {
            multIndex = i;
            break;
        }
    const auto speed = static_cast<float>(
        std::clamp(product / kLfoMultValues[static_cast<size_t>(multIndex)], -64.0, 63.0));

    auto set = [&params](const juce::String& id, float value)
    {
        auto node = params.getChildWithProperty("id", id);
        if (!node.isValid())
        {
            node = juce::ValueTree("PARAM");
            node.setProperty("id", id, nullptr);
            params.appendChild(node, nullptr);
        }
        node.setProperty("value", value, nullptr);
    };
    const float wave = legacy(kLegacyLfoShapeId, 0.0f);
    const float mode = legacy(kLegacyLfoTrigModeId, 0.0f);
    for (int t = 0; t < dsp::MultiEngine::kNumTracks; ++t)
        for (int l = 0; l < kNumCellLfos && l < static_cast<int>(routes.size()); ++l)
        {
            const auto& r = routes[static_cast<size_t>(l)];
            const float fullScale = lfoDestination(l, r.dest)->fullScale;
            auto id = [&](const char* name) { return trackParamId(t, lfoParamBase(l, name)); };
            set(id("wave"), wave);
            set(id("mode"), mode);
            set(id("speed"), speed);
            set(id("mult"), static_cast<float>(multIndex + multOffset));
            set(id("dest"), static_cast<float>(r.dest));
            set(id("depth"),
                std::clamp(r.amount / fullScale * kLfoDepthScale, -kLfoDepthScale, 63.0f));
        }
}
} // namespace

void ColdAudioProcessor::setStateInformation(const void* data, int sizeInBytes)
{
    auto xml = getXmlFromBinary(data, sizeInBytes);
    if (xml == nullptr)
        return;

    auto root = juce::ValueTree::fromXml(*xml);
    if (!root.isValid())
        return;

    if (auto params = root.getChildWithName(apvts.state.getType()); params.isValid())
    {
        migrateLegacyLfo(params);
        apvts.replaceState(params);
    }

    if (auto bankTree = root.getChildWithName("bank"); bankTree.isValid())
    {
        for (int c = 0; c < bankTree.getNumChildren(); ++c)
        {
            const auto slotTree = bankTree.getChild(c);
            const int index = slotTree.getProperty("index", -1);
            const juce::String path = slotTree.getProperty("path", juce::String()).toString();
            if (index < 0 || path.isEmpty())
                continue;
            if (bank.loadSlot(index, juce::File(path)))
            {
                bank.setSlotStart(index, slotTree.getProperty("start", 0));
                bank.setSlotLength(index, slotTree.getProperty("length", 0));
            }
        }
    }

    // The pool, in its saved order (setPoolFiles rebuilds the sample lists).
    juce::Array<juce::File> poolFiles;
    if (auto poolTree = root.getChildWithName("pool"); poolTree.isValid())
        for (int c = 0; c < poolTree.getNumChildren(); ++c)
        {
            const juce::String path = poolTree.getChild(c).getProperty("path", "").toString();
            if (path.isNotEmpty())
                poolFiles.add(juce::File(path));
        }
    setPoolFiles(poolFiles);
}

} // namespace cold

// Entry point used by all plugin formats.
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new cold::ColdAudioProcessor();
}
