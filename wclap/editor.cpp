/*
    GATE-12's editor as ui.wasm.

    The original editor runs on the original's processor, which never processes audio here. The kit's bridge carries the
    parameters and the states that the host loads. The rest is the glue in this file, once per frame, see sync.h:

      - followModule() brings what only happens when audio is processed: the pattern that plays, the position and the waves
      - sendEdits() finds what the user has edited beside parameters: patterns, the sequencer, the menus' settings

    The exports at the end are called from webclap-ui.js.
*/

#include <emscripten.h>

#include <wclap_juce/editor.h>
#include <wclap_juce/editor_bridge.h>

#include "PluginEditor.h"
#include "PluginProcessor.h"
#include "WebFonts.h"
#include "sync.h"

EM_JS (void, wclap_js_send, (const void* data, int size), {
    const host = Module["webclapHost"];
    if (host && host.send) host.send (HEAPU8.slice (data, data + size));
});

namespace
{
using namespace gate12_sync;

constexpr int numPatterns = 12 + PAINT_PATS;

Pattern& patternAt (GATE12AudioProcessor& p, int i) { return i < 12 ? *p.getPattern (i) : *p.getPaintPatern (i - 12); }

/** What the module has, beside parameters. */
struct Known
{
    std::array<std::vector<PPoint>, numPatterns> patterns;
    Bytes sequencer;
    Settings settings {};
    ViewState view {};

    static Known of (GATE12AudioProcessor& p)
    {
        Known known;
        for (int i = 0; i < numPatterns; ++i)
            known.patterns[(size_t) i] = patternAt (p, i).points;
        known.sequencer = writeSequencer (*p.sequencer);
        known.settings = Settings::of (p);
        known.view = ViewState::of (p);
        return known;
    }
};

struct App
{
    std::unique_ptr<juce::ScopedJuceInitialiser_GUI> juce;
    std::unique_ptr<GATE12AudioProcessor> processor;
    std::unique_ptr<juce::webclap::ProcessorBridge> bridge;
    std::unique_ptr<juce::AudioProcessorEditor> editor;
    Known known;
    Status status {};
    int knownQueue = 0;  // the queued pattern that the module knows of
    uint32_t sent = 0;   // counted like Status::received
    bool viewReceived = false, statusReceived = false;
    bool outdated = false; // the editor must be made again
    bool statusIsOld = false; // from before the state that was loaded
    int waitingFor = 0, timesAsked = 0; // the queued pattern, and how often the module has not answered
    double now = 0.0, waitingSince = 0.0, lastStatus = 0.0; // ms, of the page's frames
    int shownPointMode = 0;
    float scale = 1.0f;
    int width = 0, height = 0; // of the editor, without the scale
    juce::Rectangle<int> windowSize;
    double pixelRatio = 1.0, startTime = -1.0;
};

App* app = nullptr;

void sendToHost (const void* data, size_t size) { wclap_js_send (data, (int) size); }

void sendBytes (uint8_t type, const Bytes& bytes) { app->bridge->sendPluginFrame (type, bytes.data(), bytes.size()); }

//==============================================================================
void reportSize()
{
    app->width = app->editor->getWidth();
    app->height = app->editor->getHeight();

    // With the UI scale
    if (const auto size = app->editor->getPeer()->getBounds().withZeroOrigin(); size != app->windowSize)
    {
        app->windowSize = size;
        app->bridge->sendResize (size.getWidth(), size.getHeight());
    }
}

void createEditor()
{
    auto& p = *app->processor;

    if (app->editor != nullptr)
    {
        p.editorBeingDeleted (app->editor.get()); // as a plugin wrapper does
        app->editor.reset();
    }

    p.saveSettings(); // the editor loads them when it is made
    app->editor.reset (p.createEditorIfNeeded());
    for (int i = 12; i < numPatterns; ++i)
        app->known.patterns[(size_t) i] = patternAt (p, i).points; // rounded by the file, not edited
    app->editor->setResizable (true, true); // with a corner to drag, the page has no window frame
    app->editor->setTopLeftPosition (0, 0);
    app->scale = p.scale;
    juce::webclap::setDesktop (juce::roundToInt ((float) app->editor->getWidth() * p.scale),
                               juce::roundToInt ((float) app->editor->getHeight() * p.scale), app->pixelRatio);

    app->editor->addToDesktop (0);
    app->editor->setVisible (true);
    app->windowSize = {};
    reportSize();
}

void followSize()
{
    if (app->processor->scale != app->scale)
    {
        // JUCE has kept the window's size and changed the editor's. It is the other way round in a plugin
        app->scale = app->processor->scale;
        app->editor->setSize (app->width, app->height);
        app->editor->getPeer()->updateBounds();
    }

    reportSize();
}

//==============================================================================
void receiveFrame (juce::uint8 type, const juce::uint8* payload, size_t size)
{
    auto& p = *app->processor;
    std::span<const uint8_t> bytes (payload, size);

    if (type == kPattern && ! app->viewReceived)
    {
        readPattern (p, bytes);
    }
    else if (type == kView && ! app->viewReceived)
    {
        if (ViewState view {}; take (bytes, &view))
        {
            view.applyTo (p);
            p.uimode = Normal;
            if (view.mode != Normal)
                p.setUIMode ((UIMode) view.mode);
            app->viewReceived = true;

            // It came late: the host has only now started the module
            if (app->editor != nullptr)
            {
                app->known.view = ViewState::of (p);
                app->outdated = true;
            }
        }
    }
    else if (type == kStatus)
    {
        app->statusReceived |= take (bytes, &app->status);
        app->statusIsOld = false;
        app->lastStatus = app->now;
    }
    else if (type == kWave)
    {
        uint32_t wave = 0;
        std::array<uint16_t, MAX_PLUG_WIDTH> levels;
        const auto count = juce::jmin (levels.size(), (size - juce::jmin (size, sizeof (wave))) / sizeof (uint16_t));

        if (take (bytes, &wave) && wave <= kMonitor && take (bytes, levels.data(), count))
            std::transform (levels.begin(), levels.begin() + (std::ptrdiff_t) count, getWave (p, wave).begin(), unpackLevel);
    }
    else if (type == kSpectrum)
    {
        for (float sample; take (bytes, &sample);)
        {
            p.bandsFFTBuffer[p.bandsFFTWriteIndex] = sample;
            p.bandsFFTWriteIndex = (p.bandsFFTWriteIndex + 1) % p.bandsFFTBuffer.size();
        }
        p.bandsFFTReady = true;
    }
}

/** What processBlock does when it is time for the queued pattern. */
void switchPattern (int index)
{
    auto& p = *app->processor;

    if (p.sequencer->isOpen)
    {
        p.sequencer->close();
        p.setUIMode (Normal);
    }

    p.pattern = p.getPattern (juce::jlimit (0, 11, index));
    p.viewPattern = p.pattern;
    p.onTensionChange();
    p.sendChangeMessage();
}

void followModule()
{
    auto& p = *app->processor;
    const auto& s = app->status;

    // The host doesn't run the module yet, so nothing plays that the pattern of a loaded state would have to wait for
    if (! app->statusReceived)
    {
        if (p.queuedPattern != 0)
            switchPattern (p.queuedPattern - 1);
        p.queuedPattern = 0;
        app->knownQueue = 0;
        return;
    }

    if (s.sampleRate != p.srate)
        p.prepareToPlay (s.sampleRate, 512);

    p.xenv = s.x;
    p.yenv = s.y;
    p.xenv2 = s.x2;
    p.yenv2 = s.y2;
    p.drawSeek = s.drawSeek != 0;
    p.drawStereo = s.drawStereo != 0;
    p.monpos = s.monitorPosition;
    p.secondsPerBeat = s.secondsPerBeat;

    if (p.playing && s.playing == 0)
        p.onStop();
    p.playing = s.playing != 0;

    // The module hasn't seen our last click yet, or we have a newer state
    if (s.received != app->sent || app->statusIsOld)
        return;

    if (s.pattern != p.pattern->index || (p.queuedPattern != 0 && s.queued == 0) || (p.sequencer->isOpen && s.sequencerIsOpen == 0))
        switchPattern (s.pattern);

    p.queuedPattern = s.queued;
    app->knownQueue = s.queued;
}

void sendEdits()
{
    auto& p = *app->processor;
    auto& known = app->known;

    if (const auto settings = Settings::of (p); settings != known.settings)
    {
        known.settings = settings;
        app->bridge->sendPluginFrame (kSettings, &settings, sizeof (settings));
    }

    const auto sendSequencer = [&]
    {
        if (auto sequencer = writeSequencer (*p.sequencer); sequencer != known.sequencer)
        {
            sendBytes (kSequencer, sequencer);
            known.sequencer = std::move (sequencer);
            ++app->sent;
        }
    };

    // A pattern has the sequence only while the module knows that the sequencer is open: it would save the sequence as the pattern
    if (p.sequencer->isOpen)
        sendSequencer();

    // Without the module's paint patterns ours are the defaults, which must not replace them
    for (int i = 0; i < (app->viewReceived ? numPatterns : 12); ++i)
    {
        auto& pattern = patternAt (p, i);
        if (! Pattern::comparePoints (pattern.points, known.patterns[(size_t) i]))
        {
            known.patterns[(size_t) i] = pattern.points;
            sendBytes (kPattern, writePattern (pattern));
        }
    }

    if (! p.sequencer->isOpen)
        sendSequencer();

    const auto sendQueue = [&]
    {
        const auto queued = (uint32_t) p.queuedPattern;
        app->bridge->sendPluginFrame (kQueue, &queued, sizeof (queued));
        app->knownQueue = p.queuedPattern;
        ++app->sent;
    };

    if (p.queuedPattern != 0 && p.queuedPattern != app->knownQueue)
        sendQueue();

    if (p.queuedPattern != app->waitingFor)
    {
        app->waitingFor = p.queuedPattern;
        app->waitingSince = app->now;
        app->timesAsked = 0;
    }

    // The module reports all the time while a pattern waits. If it doesn't, the host runs neither audio nor its main thread: it
    // only acts when a message arrives, and knows from the second one that no audio runs
    if (p.queuedPattern != 0 && app->now - juce::jmax (app->waitingSince, app->lastStatus) > 500.0)
    {
        sendQueue();
        app->waitingSince = app->now;

        if (++app->timesAsked == 2)
        {
            switchPattern (p.queuedPattern - 1);
            p.queuedPattern = app->knownQueue = app->waitingFor = 0;
        }
    }

    if (const auto view = ViewState::of (p); app->viewReceived && view != known.view)
    {
        known.view = view;
        app->bridge->sendPluginFrame (kView, &view, sizeof (view));
    }
}
} // namespace

extern "C"
{
EMSCRIPTEN_KEEPALIVE void wclap_ui_set_screen (int width, int height)
{
    juce::webclap::setScreenSize (width, height);
}

EMSCRIPTEN_KEEPALIVE int wclap_ui_init (double pixelRatio)
{
    if (app != nullptr)
        return 1;

    app = new App();
    app->pixelRatio = pixelRatio;

    juce::webclap::registerFont (WebFonts::DejaVuSans_ttf, (size_t) WebFonts::DejaVuSans_ttfSize, true);
    juce::webclap::registerFont (WebFonts::DejaVuSansBold_ttf, (size_t) WebFonts::DejaVuSansBold_ttfSize);
    juce::webclap::setDesktop (16, 16, pixelRatio);

    app->juce = std::make_unique<juce::ScopedJuceInitialiser_GUI>();
    app->processor = std::make_unique<GATE12AudioProcessor>();
    app->processor->prepareToPlay (48000.0, 512);
    app->bridge = std::make_unique<juce::webclap::ProcessorBridge> (*app->processor, sendToHost);
    app->bridge->onRemoteState = []
    {
        app->known = Known::of (*app->processor);
        app->statusIsOld = true;
    };
    app->bridge->onPluginFrame = receiveFrame;
    app->bridge->sendHello();
    return 1;
}

/** Returns the number of dirty rectangles to copy to the canvas. */
EMSCRIPTEN_KEEPALIVE int wclap_ui_frame (double timeMs)
{
    if (app == nullptr)
        return 0;

    app->now = timeMs;
    if (app->startTime < 0)
        app->startTime = timeMs;

    // Without an answer from the module after a second, it shows the defaults
    if (app->editor == nullptr)
    {
        if ((app->bridge->getSnapshotsReceived() > 0 && app->viewReceived) || timeMs - app->startTime > 1000.0)
        {
            app->known = Known::of (*app->processor);
            app->known.sequencer.clear(); // the module may still have it open from the page before: it gets ours
            createEditor();
        }
    }
    else if (std::exchange (app->outdated, false) || app->processor->pointMode != app->shownPointMode)
    {
        createEditor(); // a loaded state has another one, which the menu reads only when it is made
    }

    if (app->editor != nullptr)
        followModule();

    const auto changed = juce::webclap::tick (timeMs);
    app->shownPointMode = app->processor->pointMode;

    if (app->editor != nullptr)
    {
        app->processor->onSlider(); // the original does it when it plays: tension, times, and what a trigger mode switches off
        followSize();
        sendEdits();
    }

    app->bridge->flush();
    return changed ? (int) juce::webclap::getDirtyRects().size() : 0;
}

EMSCRIPTEN_KEEPALIVE void wclap_ui_set_desktop (int width, int height, double pixelRatio)
{
    if (app != nullptr)
        app->pixelRatio = pixelRatio;

    juce::webclap::setDesktop (width, height, pixelRatio);
}

EMSCRIPTEN_KEEPALIVE const uint8_t* wclap_ui_framebuffer() { return juce::webclap::getFramebuffer(); }
EMSCRIPTEN_KEEPALIVE int wclap_ui_framebuffer_width()      { return juce::webclap::getFramebufferWidth(); }
EMSCRIPTEN_KEEPALIVE int wclap_ui_framebuffer_height()     { return juce::webclap::getFramebufferHeight(); }

/** x, y, width, height per rectangle, physical pixels. */
EMSCRIPTEN_KEEPALIVE const int* wclap_ui_dirty_rects()
{
    return reinterpret_cast<const int*> (juce::webclap::getDirtyRects().data());
}

EMSCRIPTEN_KEEPALIVE void wclap_ui_mouse (int type, float x, float y, int buttons, int modifiers)
{
    juce::webclap::mouse ((juce::webclap::MouseEventType) type, x, y, buttons, modifiers);
}

EMSCRIPTEN_KEEPALIVE int wclap_ui_wheel (float x, float y, float deltaX, float deltaY, int isSmooth, int modifiers)
{
    return juce::webclap::wheel (x, y, deltaX, deltaY, isSmooth != 0, modifiers) ? 1 : 0;
}

EMSCRIPTEN_KEEPALIVE int wclap_ui_key (int isDown, int keyCode, int textCharacter, int modifiers)
{
    return juce::webclap::key (isDown != 0, keyCode, (juce::juce_wchar) textCharacter, modifiers) ? 1 : 0;
}

EMSCRIPTEN_KEEPALIVE void wclap_ui_focus (int hasFocus) { juce::webclap::focus (hasFocus != 0); }

EMSCRIPTEN_KEEPALIVE void wclap_ui_clipboard (const char* utf8)
{
    juce::webclap::setClipboardText (juce::String::fromUTF8 (utf8));
}

/** A protocol frame from the DSP side (relayed by the host). */
EMSCRIPTEN_KEEPALIVE void wclap_ui_receive (const uint8_t* data, int size)
{
    if (app == nullptr)
        return;

    const auto queued = app->processor->queuedPattern;
    app->bridge->receive (data, (size_t) size);

    // The module has queued the pattern of a changed parameter or a loaded state itself
    if (app->processor->queuedPattern != queued)
        app->knownQueue = app->processor->queuedPattern;
}

/** Parameter list as JSON, for test hosts that have no DSP module to ask. Not part of the protocol. */
EMSCRIPTEN_KEEPALIVE const char* wclap_ui_describe()
{
    static std::string json;

    if (app == nullptr)
        return "[]";

    juce::Array<juce::var> list;

    for (auto* parameter : app->processor->getParameters())
    {
        auto* object = new juce::DynamicObject();
        object->setProperty ("id", (juce::int64) juce::webclap::ProcessorBridge::clapIdFor (*parameter));
        object->setProperty ("name", parameter->getName (64));
        object->setProperty ("value", parameter->getValue());
        object->setProperty ("text", parameter->getCurrentValueAsText());
        list.add (juce::var (object));
    }

    json = juce::JSON::toString (juce::var (list), true).toStdString();
    return json.c_str();
}

/** Display text for a normalised value, for the same test hosts. */
EMSCRIPTEN_KEEPALIVE const char* wclap_ui_value_text (uint32_t clapId, double value)
{
    static std::string text;

    if (app == nullptr)
        return "";

    if (auto* parameter = app->bridge->findParameter (clapId))
        text = parameter->getText ((float) value, 32).toStdString();
    else
        text.clear();

    return text.c_str();
}
}
