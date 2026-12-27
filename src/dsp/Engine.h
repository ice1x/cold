#pragma once

// Framework-agnostic (no JUCE) polyphonic playback engine for one sample.
//
// Owns a pool of SampleVoices plus the allocator that assigns a voice to each
// incoming note — so a single sample can play chords. This is the M1 single-track
// engine; the 8-track architecture (M5) composes one of these per track. Loop
// mode / points and the assigned sample are shared configuration applied to every
// voice; each note gets its own read position and pitch.

#include "dsp/BitCrusher.h"
#include "dsp/Compressor.h"
#include "dsp/Lfo.h"
#include "dsp/ModMatrix.h"
#include "dsp/SampleVoice.h"
#include "dsp/Saturator.h"

#include <array>
#include <cstdint>
#include <vector>

namespace cold::dsp
{

class Engine
{
public:
    Engine();

    // Host sample rate; propagated to every voice.
    void prepare(double hostSampleRate);

    // Resize the voice pool. Clamped to at least 1 (1 = mono).
    void setPolyphony(int numVoices);

    // A non-owning reference to one decoded sample (channels/data must outlive
    // playback). The engine holds a list of these for sample-select modulation.
    struct SampleRef
    {
        const float* const* channels = nullptr;
        int numChannels = 0;
        int numFrames = 0;
        double sampleRate = 0.0;

        [[nodiscard]] bool valid() const
        {
            return channels != nullptr && numChannels > 0 && numFrames > 0;
        }
    };

    // Assign the single sample every voice reads from (the common case).
    void setSample(const float* const* channels, int numChannels, int numFrames,
                   double sourceSampleRate);

    // Assign a list of samples for sample-select modulation; note-on picks one by
    // index. Index 0 is the default; the LFO/mod offset shifts around baseIndex.
    void setSampleList(const std::vector<SampleRef>& sampleList);
    void setBaseSampleIndex(int index);
    // The part of the sample list a note picks from: the base index and every
    // LFO -> sample offset stay inside [first, first + count). Default: the whole
    // list. Lets a cell switch between its own layers and a sample pool held in
    // the same list without rebuilding it (real-time safe).
    void setSelectRange(int first, int count) noexcept;

    // How a note maps to the sample list.
    //   Select     — pick ONE sample per trig (LFO/mod -> sample-select; default).
    //   Stack      — trigger every enabled layer together (a drum from layers).
    //   RoundRobin — trigger ONE layer per trig, cycling the enabled layers in
    //                order (anti-machine-gun: consecutive hits use different takes).
    //   Velocity   — trigger ONE layer chosen by hit strength: velocity splits into
    //                equal bands over the enabled layers (layer 0 = softest).
    enum class LayerMode
    {
        Select,
        Stack,
        RoundRobin,
        Velocity
    };

    // One stacked layer: which sample it plays, plus per-layer gain (scales
    // velocity), tune (semitones, independent of pitch modulation) and pan (stereo
    // placement in [-1, 1]).
    struct Layer
    {
        int sampleIndex = 0;
        float gain = 1.0f;
        float tuneSemitones = 0.0f;
        bool enabled = true;
        float pan = 0.0f; // kept after enabled so existing 4-field initializers stay valid
        // Optional per-layer filter (overrides the track filter for this layer's
        // voice). Trailing fields so earlier initializers stay valid.
        bool filterOverride = false;
        float cutoffHz = 20000.0f;
        float resonance = 0.707f;
        float type = 0.0f;
        // Optional per-layer amp envelope — the essence of layering: a snappy click
        // layer + a long body layer sound on one note, each with its own DAHDSR.
        // When `ampOverride` is false the layer keeps the track's shared envelope.
        // Curves and velocity stay shared (set on the Engine). Trailing so earlier
        // initializers stay valid.
        bool ampOverride = false;
        float ampDelay = 0.0f;
        float ampAttack = 0.0f;
        float ampHold = 0.0f;
        float ampDecay = 0.0f;
        float ampSustain = 1.0f;
        float ampRelease = 0.0f;
        // Per-layer reverse playback (this layer plays backwards). Trailing so
        // earlier initializers stay valid.
        bool reversed = false;
        // Per-layer band filters (independent of the morph filter above): low-cut
        // (high-pass, removes lows) and high-cut (low-pass, removes highs) — so a
        // layer can be band-limited for layering. Trailing, off by default.
        bool lowCutOn = false;
        float lowCutHz = 20.0f;
        bool highCutOn = false;
        float highCutHz = 20000.0f;
    };

    void setLayerMode(LayerMode mode);
    void setLayers(const std::vector<Layer>& newLayers);
    [[nodiscard]] LayerMode layerMode() const noexcept { return layerStackMode; }

    [[nodiscard]] int sampleCount() const noexcept { return static_cast<int>(samples.size()); }
    [[nodiscard]] int currentSampleIndex() const noexcept { return currentIndex; }

    void setLoopMode(SampleVoice::LoopMode mode);
    void setLoopPoints(int startFrame, int endFrame);

    // Reverse playback for every voice (classic reverse one-shot). Applied to new
    // notes; a currently-sounding note keeps its direction until retriggered.
    void setReverse(bool shouldReverse);

    // Amp ADSR shared by every voice (seconds; sustain in [0, 1]), plus the extra
    // DAHDSR stages, per-segment curves and velocity sensitivity.
    void setAmpEnvelope(float attackSeconds, float decaySeconds, float sustainLevel,
                        float releaseSeconds);
    // Travel of the envelope time knobs: 0 .. kMaxStageSeconds with kMidStageSeconds
    // at half travel. An LFO on an amp time moves it along this travel.
    static constexpr float kMaxStageSeconds = 5.0f;
    static constexpr float kMidStageSeconds = 0.2f;
    void setAmpEnvelopeDAH(float delaySeconds, float holdSeconds);
    void setAmpCurves(float attackCurve, float decayCurve, float releaseCurve);
    void setAmpVelocity(float sensitivity);

    // Second (modulation) envelope + its routing to the filter, shared by every
    // voice: env -> cutoff (octaves) and env -> morph type (offset).
    void setModEnvelope(float attackSeconds, float decaySeconds, float sustainLevel,
                        float releaseSeconds);
    void setModRouting(float toCutoffOctaves, float toTypeOffset);

    // Per-note pitch envelope shared by every voice: at each note the pitch is
    // offset by `amountSemitones` and decays back over `decaySeconds` (drum blip).
    void setPitchEnvelope(float amountSemitones, float decaySeconds);

    // Velocity -> pitch shared by every voice: each note's pitch is offset by
    // `semitones * velocity`. Harder hits play higher (negative = lower).
    void setVelToPitch(float semitones);

    // Velocity -> filter cutoff shared by every voice: each note's cutoff is shifted
    // by `octaves * velocity` (harder hits open the filter). No effect if the filter
    // is off.
    void setVelToCutoff(float octaves);

    // Humanize shared by every voice: each note draws a random pitch offset (up to
    // +/- `pitchCents` cents) and level offset (up to +/- `levelDb` dB), so repeated
    // hits vary slightly. Both 0 disables it.
    void setHumanize(float pitchCents, float levelDb);

    // Pitch-bend in semitones (MIDI pitch wheel), applied live to every voice —
    // sounding notes bend too. A separate channel from tune / pitch-mod; 0 = no bend.
    void setPitchBend(float semitones);

    // Live mod-wheel -> filter cutoff offset in octaves, applied to every voice (a
    // held note sweeps in real time). Stacks with the LFO / mod-env / velocity cutoff
    // terms; 0 = no offset. No effect where the filter is off.
    void setWheelCutoff(float octaves);

    // Per-track compressor on the summed track output (post voice mix). When
    // enabled, the track renders into a scratch buffer, compresses it, then sums
    // into the output — so each cell can have its own punch/glue. Disabled = the
    // voices render straight to the output (no scratch, no cost).
    void setCompressor(bool enabled, float thresholdDb, float ratio, float attackSeconds,
                       float releaseSeconds, float makeupDb);

    // Per-track saturator on the summed track output, applied BEFORE the compressor
    // (drive into the comp). `drive` is a linear pre-gain into the tanh shaper;
    // `mix` is dry/wet in [0, 1]. Shares the compressor's scratch-buffer render path.
    void setSaturator(bool enabled, float drive, float mix);

    // Per-track lo-fi bit crusher / sample-rate reducer on the summed track output,
    // applied FIRST in the FX chain (before saturator + compressor) so the crushed
    // signal is driven and glued. `bits` is the bit depth (1..16); `downsample` the
    // sample-and-hold factor (>= 1). Shares the compressor's scratch render path.
    void setBitCrusher(bool enabled, float bits, int downsample);

    // Per-track output trim into the mix: `gain` is a linear level for the whole
    // track (its summed voices, post FX) and `pan` a balance in [-1, 1] (0 = centre,
    // unity both sides). Lets each cell sit at its own level/position in the kit.
    void setOutput(float gain, float pan);

    // Per-voice morph filter shared by every voice (cutoff Hz, resonance/Q, type
    // in [0, 1]). Enables the filter on the whole pool.
    void setFilter(float cutoffHz, float resonance, float type);

    // Two LFOs per track, each with its own routes; their modulation is summed.
    static constexpr int kNumLfos = 2;

    // LFO `index` (0 or 1): shape, rate in Hz (negative plays backwards) and depth
    // in [0, 1]. The overloads without an index address LFO 0.
    void setLfo(int index, LfoShape shape, float rateHz, float depth);
    void setLfo(LfoShape shape, float rateHz, float depth) { setLfo(0, shape, rateHz, depth); }

    // How LFO `index` reacts to a note trig (Free/Trig/Hold/OneShot/Half). The
    // engine calls every LFO's noteTrigger() on each note-on.
    void setLfoTrigMode(int index, LfoTrigMode mode);
    void setLfoTrigMode(LfoTrigMode mode) { setLfoTrigMode(0, mode); }

    // The LFO-designer waveform: `count` points in [-1, 1] over one cycle. Selects
    // the Custom shape (call after setLfo when the chosen shape is Custom).
    void setLfoCustomShape(int index, const float* points, int count);
    void setLfoCustomShape(const float* points, int count) { setLfoCustomShape(0, points, count); }

    // Start phase [0, 1], random slew [0, 1] and fade [-1, 1] of LFO `index`.
    void setLfoPhase(int index, float phase);
    void setLfoSlew(int index, float slew);
    void setLfoFade(int index, float fade);

    // Modulation routes of LFO `index`. Destinations include the filter morph type.
    // Modulation is applied block-rate to the per-voice filters / pitch; sample
    // select is read at each note. clearModRoutes() clears both LFOs.
    // `layer` picks the layer of the Layer* destinations: its number is its index in
    // the sample list (0 .. kModLayers - 1).
    static constexpr int kModLayers = 4;
    void addModRoute(int index, ModDestination destination, float amount, int layer = 0);
    void addModRoute(ModDestination destination, float amount)
    {
        addModRoute(0, destination, amount);
    }
    void clearModRoutes();

    // The LFO modulation of send `sendIndex` (0 = delay, 1 = reverb) in the block
    // just rendered, added by MultiEngine to the track's send gain.
    [[nodiscard]] float sendModulation(int sendIndex) const noexcept
    {
        return sendIndex >= 0 && sendIndex < 2 ? modSend[static_cast<size_t>(sendIndex)] : 0.0f;
    }

    // Trigger / release notes. rootNote is the MIDI note of native pitch.
    void noteOn(int midiNote, float velocity = 1.0f, int rootNote = 60);
    void noteOff(int midiNote);

    // Release every active voice (respecting the amp release). The processor uses
    // this for choke / mute groups: firing a cell silences its group.
    void stopAllNotes();

    // Free every voice immediately.
    void reset();

    // Add the whole pool's contribution into out[ch][startSample .. +numSamples).
    void renderNextBlock(float* const* out, int numOutChannels, int startSample, int numSamples);

    [[nodiscard]] int polyphony() const noexcept { return static_cast<int>(voices.size()); }
    [[nodiscard]] int activeVoiceCount() const;
    [[nodiscard]] bool isNotePlaying(int midiNote) const;

private:
    [[nodiscard]] int allocateVoice();
    void configureVoice(int voiceIndex, int sampleIndex);
    [[nodiscard]] bool layerPlayable(const Layer& layer) const;    // enabled + valid sample
    void triggerStack(int midiNote, float velocity, int rootNote); // Stack-mode note-on
    void triggerLayer(const Layer& layer, int midiNote, float velocity,
                      int rootNote); // fire one layer on its own voice
    // Apply a layer's own filter / amp envelope to a voice, or the track's shared
    // ones where the layer has none, and record which of the two the voice uses.
    void applyAmpEnvelope(size_t voiceIndex); // the voice's envelope + LFO offsets
    void readAmpModulation();                 // LFO -> amp envelope at a note's start
    void applyLayerSettings(size_t voiceIndex, const Layer& layer);
    void refreshLayerVoices(); // push edited layer settings to the sounding voices
    void triggerRoundRobin(int midiNote, float velocity, int rootNote); // RoundRobin note-on
    void triggerVelocity(int midiNote, float velocity, int rootNote);   // Velocity note-on
    [[nodiscard]] int selectSampleIndex() const; // note-time index from the LFO/mod

    std::vector<SampleVoice> voices;
    std::vector<int> voiceNote;          // MIDI note each voice was triggered with (-1 idle)
    std::vector<std::uint64_t> voiceAge; // start order, for oldest-first stealing

    // Which layer a voice plays and which shared settings that layer replaces. The
    // shared setters skip the replaced ones, so a layer keeps its own filter and
    // envelope for the whole note.
    struct AmpShape
    {
        float delay = 0.0f;
        float attack = 0.0f;
        float hold = 0.0f;
        float decay = 0.0f;
        float sustain = 1.0f;
        float release = 0.0f;
    };
    struct VoiceLayer
    {
        int position = -1; // in `layers`; -1 = not a layer voice
        int sampleIndex = -1;
        bool ownFilter = false;
        bool ownAmp = false;
        AmpShape amp{}; // the layer's envelope when ownAmp
    };
    std::vector<VoiceLayer> voiceLayers;

    std::uint64_t noteCounter = 0;

    // Shared configuration applied to each voice.
    double hostSampleRate = 44100.0;
    std::vector<SampleRef> samples; // sample-select set; index 0 is the primary
    int baseSampleIndex = 0;
    int selectFirst = 0;
    int selectCount = -1; // -1 = to the end of the list
    int currentIndex = 0;
    LayerMode layerStackMode = LayerMode::Select;    // Select (one) / Stack (all) / RoundRobin
    std::vector<Layer> layers;                       // active layers in Stack / RoundRobin mode
    int roundRobinCursor = 0;                        // next layer index for RoundRobin trigs
    std::array<float, kNumLfos> lfoToSampleSelect{}; // SampleSelect amount per LFO, for note-time
    std::array<float, kNumLfos> lfoBaseRate{};       // rate set by setLfo (LFO 2 may scale LFO 1's)
    float lfo1DepthScale = 1.0f;                     // LFO 2 -> LFO 1 depth, also used at note time
    // Per-block LFO modulation of the track output and sends (read by MultiEngine).
    float modLevelDb = 0.0f;
    float modPan = 0.0f;
    std::array<float, 2> modSend{};
    SampleVoice::LoopMode loopMode = SampleVoice::LoopMode::OneShot;
    bool reversePlayback = false;
    int loopStartFrame = 0;
    int loopEndFrame = 0; // 0 => leave voice default (whole sample)

    float ampAttack = 0.0f;
    float ampDecay = 0.0f;
    float ampSustain = 1.0f;
    float ampRelease = 0.0f;
    float ampDelay = 0.0f;
    float ampHold = 0.0f;
    float ampAttackCurve = 0.0f;
    float ampDecayCurve = 0.0f;
    float ampReleaseCurve = 0.0f;
    float ampVelocity = 0.0f;

    float modAttack = 0.0f;
    float modDecay = 0.0f;
    float modSustain = 1.0f;
    float modRelease = 0.0f;
    float modToCutoff = 0.0f;
    float modToType = 0.0f;

    float pitchEnvAmount = 0.0f;
    float pitchEnvDecay = 0.0f;

    float velToPitch = 0.0f;  // velocity -> pitch, semitones at full velocity
    float velToCutoff = 0.0f; // velocity -> filter cutoff, octaves at full velocity

    float humanizePitch = 0.0f; // humanize random pitch range, cents
    float humanizeLevel = 0.0f; // humanize random level range, dB
    float pitchBend = 0.0f;     // live pitch-wheel bend, semitones
    float wheelCutoff = 0.0f;   // live mod-wheel -> cutoff offset, octaves

    float outGain = 1.0f; // per-track output level into the mix
    float outPan = 0.0f;  // per-track output balance [-1, 1]

    bool filterEnabled = false;
    float filterCutoff = 20000.0f;
    float filterResonance = 0.707f;
    float filterType = 0.0f;

    std::array<Lfo, kNumLfos> lfos;
    std::array<ModMatrix, kNumLfos> modMatrices;
    std::array<float, 5> ampMod{}; // LFO offsets: attack, hold, decay, sustain, release
    bool voicesModulated = false;  // the last block left LFO offsets on the voices

    BitCrusher bitCrusher;                      // per-track lo-fi, applied first in the FX chain
    Saturator saturator;                        // per-track drive, applied pre-compressor
    Compressor compressor;                      // per-track dynamics on the summed mix
    std::vector<std::vector<float>> compBuffer; // scratch: [channel][sample], grown as needed
    std::vector<float*> compPtrs;               // channel pointers into compBuffer
};

} // namespace cold::dsp
