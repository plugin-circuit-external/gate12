/*
    What the editor (ui.wasm) and the engine (module.wasm) exchange beside parameters and whole states. Both sides hold a
    complete GATE12AudioProcessor. The editor's never plays: it is what the editor edits and shows.

        pattern    both           u64 index (100 and up: the paint tool's), its points. To the module whenever one is edited, so
                                  that it is heard at once; back only the paint tool's, when a page opens
        sequencer  UI -> module   SequencerHeader, the points of the pattern below it, the cells
        settings   UI -> module   Settings: what the state has beside parameters and patterns
        queue      UI -> module   u32 pattern, 1 to 12, that was clicked. The module changes to it, at once or in time
        view       both           ViewState: sizes and what is shown. Back once, when a page opens, as the last of what it gets then
        status     module -> UI   Status
        wave       module -> UI   u32 Display, one u16 per pixel
        spectrum   module -> UI   f32 samples for the band display, the new ones
*/

#pragma once

#include "PluginProcessor.h"

#include <wclap_juce/protocol.h>

#include <span>

namespace gate12_sync
{
enum Frame : uint8_t
{
    kPattern = juce::webclap::protocol::firstPluginType,
    kSequencer,
    kSettings,
    kQueue,
    kView,
    kStatus,
    kWave,
    kSpectrum
};

using Bytes = std::vector<uint8_t>;

template <typename T>
void put (Bytes& bytes, std::span<const T> values)
{
    static_assert (std::is_trivially_copyable_v<T>);
    const auto* data = reinterpret_cast<const uint8_t*> (values.data());
    bytes.insert (bytes.end(), data, data + values.size_bytes());
}

template <typename T>
void put (Bytes& bytes, const T& value) { put (bytes, std::span<const T> (&value, 1)); }

/** Reads one value, or as many as asked for. False if there are fewer. */
template <typename T>
bool take (std::span<const uint8_t>& bytes, T* values, size_t count = 1)
{
    if (bytes.size() / sizeof (T) < count)
        return false;
    if (count > 0)
        std::memcpy (values, bytes.data(), count * sizeof (T));
    bytes = bytes.subspan (count * sizeof (T));
    return true;
}

//==============================================================================
struct Point
{
    double x, y, tension;
    int64_t type;
};

inline void putPoints (Bytes& bytes, const std::vector<PPoint>& points)
{
    for (const auto& p : points)
        put (bytes, Point { p.x, p.y, p.tension, p.type });
}

/** Main thread. The ids start far above the ones the patterns give to points of their own. */
inline std::vector<PPoint> makePoints (const std::vector<Point>& points)
{
    static uint64_t id = uint64_t (1) << 32;
    std::vector<PPoint> result;
    result.reserve (points.size());
    for (const auto& p : points)
        result.push_back ({ ++id, p.x, p.y, p.tension, juce::jlimit (0, (int) HalfSine, (int) p.type) });
    return result;
}

inline Bytes writePattern (const Pattern& pattern)
{
    Bytes bytes;
    put (bytes, (uint64_t) pattern.index);
    putPoints (bytes, pattern.points);
    return bytes;
}

inline Pattern* findPattern (GATE12AudioProcessor& p, uint64_t index)
{
    return index < 12                                                         ? p.getPattern ((int) index)
         : index >= PAINT_PATS_IDX && index < PAINT_PATS_IDX + PAINT_PATS ? p.getPaintPatern ((int) index - PAINT_PATS_IDX)
                                                                            : nullptr;
}

/** Main thread. Returns the pattern, nullptr if the frame is damaged. */
inline Pattern* readPattern (GATE12AudioProcessor& p, std::span<const uint8_t> bytes)
{
    uint64_t index = 0;
    if (! take (bytes, &index))
        return nullptr;
    auto* pattern = findPattern (p, index);
    std::vector<Point> points (bytes.size() / sizeof (Point));
    if (pattern == nullptr || ! take (bytes, points.data(), points.size()))
        return nullptr;

    const auto value = [&p] (const char* id) { return (double) p.params.getRawParameterValue (id)->load(); };
    pattern->setPoints (makePoints (points));
    pattern->setTension (value ("tension"), value ("tensionatk"), value ("tensionrel"), p.dualTension);
    pattern->buildSegments();
    return pattern;
}

//==============================================================================
/** While the sequencer is open the pattern plays the sequence, and the state has the points from before. */
struct SequencerHeader
{
    int32_t isOpen, pattern;
    uint32_t numPoints, numCells;
};

struct PlainCell
{
    double minx, maxx, miny, maxy, tenatt, tenrel, skew;
    int32_t shape, lshape, ptool, invertx;
};

inline Bytes writeSequencer (const Sequencer& sequencer)
{
    Bytes bytes;
    const auto points = sequencer.isOpen ? sequencer.backup : std::vector<PPoint>();
    put (bytes, SequencerHeader { sequencer.isOpen, sequencer.isOpen ? sequencer.patternIdx : -1, (uint32_t) points.size(), (uint32_t) sequencer.cells.size() });
    putPoints (bytes, points);
    for (const auto& c : sequencer.cells)
        put (bytes, PlainCell { c.minx, c.maxx, c.miny, c.maxy, c.tenatt, c.tenrel, c.skew, c.shape, c.lshape, c.ptool, c.invertx });
    return bytes;
}

/** On the engine's side, main thread. */
inline bool readSequencer (GATE12AudioProcessor& p, std::span<const uint8_t> bytes)
{
    SequencerHeader header {};
    if (! take (bytes, &header) || header.numPoints > bytes.size() / sizeof (Point) || header.numCells > bytes.size() / sizeof (PlainCell))
        return false;
    std::vector<Point> points (header.numPoints);
    std::vector<PlainCell> plain (header.numCells);
    if (! take (bytes, points.data(), points.size()) || ! take (bytes, plain.data(), plain.size()))
        return false;

    auto& sequencer = *p.sequencer;
    sequencer.cells.clear();
    for (const auto& c : plain)
        sequencer.cells.push_back ({ (CellShape) juce::jlimit (0, (int) SSine, (int) c.shape), (CellShape) juce::jlimit (0, (int) SSine, (int) c.lshape),
            juce::jlimit (0, PAINT_PATS - 1, (int) c.ptool), c.invertx != 0, c.minx, c.maxx, c.miny, c.maxy, c.tenatt, c.tenrel, c.skew });

    auto backup = makePoints (points);
    const auto isOpen = header.isOpen != 0 && juce::isPositiveAndBelow (header.pattern, 12);
    if (isOpen != sequencer.isOpen || (isOpen && (sequencer.patternIdx != header.pattern || sequencer.backup.size() != backup.size()
            || ! std::equal (backup.begin(), backup.end(), sequencer.backup.begin(), [] (const auto& a, const auto& b)
               { return a.x == b.x && a.y == b.y && a.tension == b.tension && a.type == b.type; }))))
    {
        // The audio thread reads these when a note changes the pattern. Only for a click on Seq or Apply, and only for a swap.
        const juce::ScopedLock lock (p.getCallbackLock());
        sequencer.backup.swap (backup);
        sequencer.patternIdx = isOpen ? header.pattern : -1;
        sequencer.isOpen = isOpen;
    }
    return true;
}

//==============================================================================
/** Every setting of the state that isn't a parameter, by the state's names. */
struct Settings
{
    int32_t currentProgram, alwaysPlaying, dualSmooth, dualTension, triggerChn, midiTriggerChn, useMonitor, useSidechain, outputCC,
        outputCCChan, outputCV, outputATMIDI, bipolarCC, paintTool, paintPage, pointMode, audioIgnoreHitsWhilePlaying, linkSeqToGrid,
        antiClick, drawSidechain;

    static Settings of (const GATE12AudioProcessor& p)
    {
        return { p.currentProgram, p.alwaysPlaying, p.dualSmooth, p.dualTension, p.triggerChn, p.midiTriggerChn, p.useMonitor,
            p.useSidechain, p.outputCC, p.outputCCChan, p.outputCV, p.outputATMIDI, p.bipolarCC, p.paintTool, p.paintPage, p.pointMode,
            p.audioIgnoreHitsWhilePlaying, p.linkSeqToGrid, p.antiClick, p.drawSidechain };
    }

    /** On the engine's side, main thread, as the editor's menus do it. */
    void applyTo (GATE12AudioProcessor& p) const
    {
        p.currentProgram = juce::jlimit (-1, p.getNumPrograms() - 1, (int) currentProgram);
        p.alwaysPlaying = alwaysPlaying != 0;
        p.dualSmooth = dualSmooth != 0;
        p.triggerChn = juce::jlimit (-1, 16, (int) triggerChn);
        p.midiTriggerChn = juce::jlimit (-1, 16, (int) midiTriggerChn);
        p.useMonitor = useMonitor != 0;
        p.useSidechain = useSidechain != 0;
        p.outputCC = juce::jlimit (0, 128, (int) outputCC);
        p.outputCCChan = juce::jlimit (0, 15, (int) outputCCChan);
        p.outputCV = outputCV != 0;
        p.outputATMIDI = juce::jlimit (0, 128, (int) outputATMIDI);
        p.bipolarCC = bipolarCC != 0;
        p.paintTool = juce::jlimit (0, PAINT_PATS - 1, (int) paintTool);
        p.paintPage = juce::jlimit (0, PAINT_PATS / 8 - 1, (int) paintPage);
        p.pointMode = juce::jlimit (0, (int) HalfSine, (int) pointMode);
        p.audioIgnoreHitsWhilePlaying = audioIgnoreHitsWhilePlaying != 0;
        p.linkSeqToGrid = linkSeqToGrid != 0;
        p.drawSidechain = drawSidechain != 0;

        if (p.antiClick != antiClick)
            p.setAntiClick (juce::jlimit (0, 2, (int) antiClick));

        if (p.dualTension != (dualTension != 0))
        {
            p.dualTension = dualTension != 0;
            p.onTensionChange();
        }
    }

    bool operator== (const Settings&) const = default;
};

//==============================================================================
/** What an editor that is opened again looks like, and which displays it wants. */
struct ViewState
{
    int32_t waveWidth, monitorWidth; // pixels
    int32_t mode, showBands, showAudioKnobs;
    int32_t width, height;
    float scale;

    static ViewState of (const GATE12AudioProcessor& p)
    {
        return { p.viewW, p.monW, p.sequencer->isOpen ? Seq : p.uimode, p.showBandsEditor, p.showAudioKnobs, p.plugWidth, p.plugHeight, p.scale };
    }

    void applyTo (GATE12AudioProcessor& p) const
    {
        // One less than the arrays have: the envelope's last position is the width itself
        p.viewW = juce::jlimit (1, MAX_PLUG_WIDTH - 1, (int) waveWidth);
        p.monW = juce::jlimit (1, MAX_PLUG_WIDTH - 1, (int) monitorWidth);
        p.uimode = (UIMode) juce::jlimit (0, (int) Seq, (int) mode);
        p.showBandsEditor = showBands != 0;
        p.showAudioKnobs = showAudioKnobs != 0;
        p.plugWidth = juce::jlimit (PLUG_WIDTH, MAX_PLUG_WIDTH, (int) width);
        p.plugHeight = juce::jlimit (PLUG_HEIGHT, MAX_PLUG_HEIGHT, (int) height);
        p.scale = juce::jlimit (1.0f, 2.0f, scale);
    }

    bool operator== (const ViewState&) const = default;
};

/** All in 32 bits: no gaps, so that it can be compared. */
struct Status
{
    uint32_t received;         // how many pattern clicks and sequencer frames the module has seen from this page
    int32_t pattern, queued;   // 0 to 11, and 1 to 12 or 0 for none
    int32_t sequencerIsOpen, playing, drawSeek, drawStereo;
    float x, y, x2, y2, monitorPosition, secondsPerBeat, sampleRate;

    bool operator== (const Status&) const = default;
};

//==============================================================================
enum Display : uint32_t
{
    kBefore,
    kAfter,
    kSidechain,
    kMonitor
};

inline std::vector<double>& getWave (GATE12AudioProcessor& p, uint32_t wave)
{
    return wave == kBefore ? p.preSamples : wave == kAfter ? p.postSamples : wave == kSidechain ? p.sideSamples : p.monSamples;
}

/** The editor shows 0 to 1. The monitor marks hits by adding 10, which is the top bit here. */
inline uint16_t packLevel (double level)
{
    const auto hit = level >= 10.0;
    return (uint16_t) (juce::roundToInt (juce::jlimit (0.0, 1.0, hit ? level - 10.0 : level) * 32767.0) | (hit ? 0x8000 : 0));
}

inline double unpackLevel (uint16_t level) { return (level & 0x7fff) / 32767.0 + ((level & 0x8000) != 0 ? 10.0 : 0.0); }
} // namespace gate12_sync
