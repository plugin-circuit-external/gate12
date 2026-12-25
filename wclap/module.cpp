/*
    GATE-12 as module.wasm: the original's processor, wrapped by the kit's plugin.cpp. GATE12_HEADLESS leaves out the editor,
    which is ui.wasm (editor.cpp). sync.h lists what the two exchange beside parameters and states.
*/

#include "sync.h"

#include <wclap_juce/plugin.h>

#include <clap/plugin-features.h>

#include <atomic>

namespace
{
using namespace gate12_sync;

/** Runs on the main thread, while the audio thread may be processing. */
struct Page final : wclap_juce::PageExtension
{
    void receive (juce::AudioProcessor& processor, std::uint8_t type, const void* payload, std::size_t size) override
    {
        auto& p = static_cast<GATE12AudioProcessor&> (processor);
        std::span<const uint8_t> bytes (static_cast<const uint8_t*> (payload), size);

        if (type == kPattern)
        {
            if (const auto* pattern = readPattern (p, bytes))
            {
                const auto isPaintPattern = pattern->index >= PAINT_PATS_IDX;
                pageEditedState = ! isPaintPattern; // those aren't in the state, but in the settings
                saveSettings |= isPaintPattern;
            }
        }
        else if (type == kSequencer)
        {
            ++received;
            pageEditedState = readSequencer (p, bytes);
        }
        else if (type == kSettings)
        {
            if (Settings settings {}; take (bytes, &settings) && settings != Settings::of (p))
            {
                settings.applyTo (p);
                pageEditedState = true;
            }
        }
        else if (type == kQueue)
        {
            ++received;
            if (uint32_t pattern = 0; take (bytes, &pattern) && pattern >= 1 && pattern <= 12)
            {
                if ((int) pattern != p.queuedPattern) // the page asks again when it gets no answer
                    p.queuePattern ((int) pattern);
                switchWhileStopped (p);
                pageEditedState = true;
            }
        }
        else if (type == kView)
        {
            if (ViewState view {}; take (bytes, &view))
            {
                const auto before = ViewState::of (p);
                view.applyTo (p);
                saveSettings |= view.width != before.width || view.height != before.height || view.scale != before.scale;
            }
        }

        lastReceived = juce::Time::getMillisecondCounter();
    }

    void opened() override
    {
        justOpened = true;
        received = 0;
    }

    void update (juce::AudioProcessor& processor, const Sender& send) override
    {
        auto& p = static_cast<GATE12AudioProcessor&> (processor);

        if (std::exchange (justOpened, false))
        {
            for (auto& wave : sentWaves)
                wave.clear();
            spectrumPosition = p.bandsFFTWriteIndex % p.bandsFFTBuffer.size();

            for (int i = 0; i < PAINT_PATS; ++i)
                sendBytes (send, kPattern, writePattern (*p.getPaintPatern (i)));
            const auto view = ViewState::of (p);
            send (kView, &view, sizeof (view));
        }

        const Status status { received, p.pattern->index, p.queuedPattern, p.sequencer->isOpen, p.playing, p.drawSeek, p.drawStereo,
            (float) p.xenv, (float) p.yenv, (float) p.xenv2, (float) p.yenv2, (float) p.monpos, (float) p.secondsPerBeat, p.srate };
        send (kStatus, &status, sizeof (status)); // also unchanged: the page has to know that somebody is there

        if (p.uimode == Normal || p.uimode == Seq)
            for (const auto wave : { kBefore, kAfter, kSidechain })
                sendWave (p, wave, p.viewW, send);
        if (p.showAudioKnobs)
            sendWave (p, kMonitor, p.monW, send);
        if (p.showBandsEditor)
            sendSpectrum (p, send);
    }

    bool needsMainThread (juce::AudioProcessor&) const noexcept override
    {
        ++numBlocks;
        return false;
    }

    /** Also saves the settings, which the original does when the editor closes: nobody tells the module. */
    void runMainThread (juce::AudioProcessor& processor) override
    {
        switchWhileStopped (static_cast<GATE12AudioProcessor&> (processor));

        if (saveSettings && juce::Time::getMillisecondCounter() - lastReceived > 1000)
        {
            saveSettings = false;
            static_cast<GATE12AudioProcessor&> (processor).saveSettings();
        }
    }

private:
    /** processBlock switches to a queued pattern, at once or in time. While the host doesn't process, nobody would. */
    void switchWhileStopped (GATE12AudioProcessor& p)
    {
        const auto now = juce::Time::getMillisecondCounter();
        if (const auto blocks = numBlocks.load(); blocks != lastBlocks || p.queuedPattern == 0)
        {
            lastBlocks = blocks;
            lastBlockTime = now;
        }
        if (p.queuedPattern == 0 || now - lastBlockTime < 300)
            return;

        // A block that starts now is silent instead of waiting. One that has just ended may have switched
        const juce::ScopedLock lock (p.getCallbackLock());
        if (p.queuedPattern == 0 || numBlocks.load() != lastBlocks)
            return;

        if (p.sequencer->isOpen)
        {
            p.sequencer->close();
            p.setUIMode (Normal);
        }
        p.pattern = p.getPattern (p.queuedPattern - 1);
        p.viewPattern = p.pattern;
        p.onTensionChange();
        p.queuedPattern = 0;
        if (std::exchange (p.queuedMidiTrigger, false))
            p.startMidiTrigger();
    }

    static void sendBytes (const Sender& send, uint8_t type, const Bytes& bytes) { send (type, bytes.data(), bytes.size()); }

    void sendWave (GATE12AudioProcessor& p, Display wave, int width, const Sender& send)
    {
        const auto& samples = getWave (p, wave);
        levels.resize ((size_t) width);
        std::transform (samples.begin(), samples.begin() + width, levels.begin(), packLevel);
        if (levels == sentWaves[wave])
            return;

        sentWaves[wave] = levels;
        Bytes bytes;
        put (bytes, (uint32_t) wave);
        put (bytes, std::span<const uint16_t> (levels));
        sendBytes (send, kWave, bytes);
    }

    void sendSpectrum (GATE12AudioProcessor& p, const Sender& send)
    {
        std::vector<float> samples;
        // The audio thread adds one first and wraps after that: unwrapped, the end would never come
        for (const auto end = p.bandsFFTWriteIndex % p.bandsFFTBuffer.size(); spectrumPosition != end; spectrumPosition = (spectrumPosition + 1) % p.bandsFFTBuffer.size())
            samples.push_back (p.bandsFFTBuffer[spectrumPosition]);
        if (! samples.empty())
            send (kSpectrum, samples.data(), samples.size() * sizeof (float));
    }

    std::array<std::vector<uint16_t>, 4> sentWaves;
    std::vector<uint16_t> levels;
    size_t spectrumPosition = 0;
    mutable std::atomic<uint32_t> numBlocks { 0 }; // counted by the audio thread
    uint32_t lastBlocks = 0;
    juce::uint32 lastBlockTime = 0;
    uint32_t received = 0;
    juce::uint32 lastReceived = 0;
    bool justOpened = false, saveSettings = false;
};
} // namespace

std::unique_ptr<wclap_juce::PageExtension> wclap_juce::createPageExtension() { return std::make_unique<Page>(); }

const wclap_juce::PluginInfo& wclap_juce::getPluginInfo()
{
    static const char* const features[] = { CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, CLAP_PLUGIN_FEATURE_GATE, CLAP_PLUGIN_FEATURE_TREMOLO, nullptr };

    static const PluginInfo info {
        "com.tilr.gate12", // the original's bundle id, it has no CLAP
        "GATE-12",
        "Tilr",
        "https://github.com/tiagolr/gate12",
        JucePlugin_VersionString,
        "Gate and volume envelopes drawn as patterns, with a sequencer",
        features,
        "/ui/index.html",
        PLUG_WIDTH,
        PLUG_HEIGHT
    };

    return info;
}
