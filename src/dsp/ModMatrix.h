#pragma once

// Framework-agnostic (no JUCE) modulation matrix.
//
// Routes a modulation source (an Lfo's bipolar output, or later an envelope) to
// filter destinations. The distinctive requirement (see TASKS.md / ARCHITECTURE):
// the filter **morph type** is a first-class destination, so an LFO can sweep the
// filter's character, not just its cutoff.
//
// Cutoff modulation is exponential (per-octave) so it tracks pitch/perception;
// type modulation is a linear offset in [0,1]. apply() is a pure transform of the
// base parameters given the current source value, which keeps it unit-testable.

#include <vector>

namespace cold::dsp
{

enum class ModDestination
{
    FilterCutoff, // amount is in octaves at full-scale source
    FilterType,   // amount is a linear offset added to the [0,1] morph type
    Pitch,        // amount is in semitones at full-scale source
    SampleSelect, // amount is a (fractional) slot/layer offset at full-scale source
    Resonance,    // amount is added to the filter resonance (Q)
    Level,        // amount is in dB on the track's output level
    Pan,          // amount is added to the track's pan (-1..1)
    DelaySend,    // amount is added to the track's delay send (0..1)
    ReverbSend,   // amount is added to the track's reverb send (0..1)
    LfoSpeed,     // (LFO 2 only) octaves on LFO 1's rate
    LfoDepth,     // (LFO 2 only) added to LFO 1's depth scale (1 = unchanged)
    LayerLevel,   // route index = layer; amount is in dB on that layer
    LayerPan,     // route index = layer; amount is added to the layer's pan (-1..1)
    LayerTune,    // route index = layer; amount is in semitones on that layer
    AmpAttack,    // amp envelope times: amount is in knob travel (1 = the full range)
    AmpHold,
    AmpDecay,
    AmpSustain, // amount is added to the sustain level (0..1)
    AmpRelease,
    LoopStart, // amount is a fraction of the sample's length
    LoopEnd
};

class ModMatrix
{
public:
    struct Route
    {
        ModDestination destination = ModDestination::FilterCutoff;
        float amount = 0.0f; // signed depth for this route
        int index = 0;       // which layer, for the Layer* destinations
    };

    // Modulated values for one source reading. cutoffHz/type feed the filter;
    // pitchSemitones offsets playback pitch; sampleOffset shifts the selected
    // slot/layer (rounded by the engine at trig time — LFO->sample-select).
    struct ModValues
    {
        float cutoffHz;
        float type;
        float pitchSemitones;
        float sampleOffset;
    };

    // Raw filter modulation deltas for one source reading: cutoff in octaves and a
    // linear type offset, unclamped and relative (no base). Lets a voice modulate
    // its own base filter (so stacked layers keep independent filters under a
    // shared LFO), unlike apply() which folds in a single absolute base.
    struct FilterMod
    {
        float cutoffOctaves;
        float typeOffset;
    };

    void addRoute(ModDestination destination, float amount, int index = 0);
    void clearRoutes();
    [[nodiscard]] bool hasRoutes() const noexcept { return !routes.empty(); }

    [[nodiscard]] FilterMod filterMod(float sourceValue) const;

    // Sum of every route to `destination` (and layer `index`), scaled by
    // `sourceValue` (0 if none).
    [[nodiscard]] float sum(ModDestination destination, float sourceValue, int index = 0) const;

    // Transform the base parameters by every route, given `sourceValue` (typically
    // an LFO or envelope output). cutoff is exponential (octaves) and kept
    // positive; type is a linear offset clamped to [0,1]; pitch is additive
    // semitones; sampleOffset is an additive slot/layer offset.
    [[nodiscard]] ModValues apply(float baseCutoffHz, float baseType, float sourceValue) const;

private:
    std::vector<Route> routes;
};

} // namespace cold::dsp
