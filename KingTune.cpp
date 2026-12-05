// =============================================================================
//  KING TUNE - JUCE plugin (processor + editor in one file)
//  DSP lives in KingTuneDSP.h
// =============================================================================
#include <juce_audio_utils/juce_audio_utils.h>
#include "KingTuneDSP.h"

using namespace juce;

//==============================================================================
static const Colour kRed (0xffe0101f);
static const char* const noteNames[12] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };

constexpr int bits (std::initializer_list<int> l) { int m = 0; for (int i : l) m |= 1 << i; return m; }

struct ScaleDef { const char* name; int intervals; };
static const ScaleDef scales[] = {
    { "Chromatic",        0xFFF },
    { "Major",            bits ({ 0, 2, 4, 5, 7, 9, 11 }) },
    { "Minor",            bits ({ 0, 2, 3, 5, 7, 8, 10 }) },
    { "Harmonic Minor",   bits ({ 0, 2, 3, 5, 7, 8, 11 }) },
    { "Minor Pentatonic", bits ({ 0, 3, 5, 7, 10 }) },
    { "Major Pentatonic", bits ({ 0, 2, 4, 7, 9 }) },
    { "Phrygian",         bits ({ 0, 1, 3, 5, 7, 8, 10 }) },
    { "Dorian",           bits ({ 0, 2, 3, 5, 7, 9, 10 }) },
};
constexpr int numScales = (int) (sizeof (scales) / sizeof (scales[0]));

static int absMask (int key, int scale)
{
    int m = 0;
    for (int i = 0; i < 12; ++i)
        if ((scales[scale].intervals >> i) & 1)
            m |= 1 << ((i + key) % 12);
    return m;
}

//==============================================================================
class KingTuneProcessor : public AudioProcessor
{
public:
    KingTuneProcessor()
        : AudioProcessor (BusesProperties()
                              .withInput  ("Input",  AudioChannelSet::stereo(), true)
                              .withOutput ("Output", AudioChannelSet::stereo(), true)),
          apvts (*this, nullptr, "KINGTUNE", createLayout())
    {
        retuneP = apvts.getRawParameterValue ("retune");
        amountP = apvts.getRawParameterValue ("amount");
        for (int i = 0; i < 12; ++i)
            noteP[i] = apvts.getRawParameterValue ("n" + String (i));
    }

    static AudioProcessorValueTreeState::ParameterLayout createLayout()
    {
        AudioProcessorValueTreeState::ParameterLayout layout;
        layout.add (std::make_unique<AudioParameterFloat> (ParameterID { "retune", 1 }, "Retune Speed",
                                                           NormalisableRange<float> (0.0f, 200.0f, 0.1f, 0.5f), 0.0f));
        layout.add (std::make_unique<AudioParameterFloat> (ParameterID { "amount", 1 }, "Amount",
                                                           NormalisableRange<float> (0.0f, 100.0f, 0.1f), 100.0f));

        StringArray keys (noteNames, 12), scaleNames;
        for (auto& s : scales) scaleNames.add (s.name);
        layout.add (std::make_unique<AudioParameterChoice> (ParameterID { "key", 1 },   "Key",   keys, 0));
        layout.add (std::make_unique<AudioParameterChoice> (ParameterID { "scale", 1 }, "Scale", scaleNames, 2));

        const int defMask = absMask (0, 2);                                   // C minor to start
        for (int i = 0; i < 12; ++i)
            layout.add (std::make_unique<AudioParameterBool> (ParameterID { "n" + String (i), 1 },
                                                              String ("Note ") + noteNames[i], ((defMask >> i) & 1) != 0));
        return layout;
    }

    //==========================================================================
    void prepareToPlay (double sampleRate, int) override { tuner.prepare (sampleRate); }
    void releaseResources() override {}

    bool isBusesLayoutSupported (const BusesLayout& l) const override
    {
        const auto in = l.getMainInputChannelSet(), out = l.getMainOutputChannelSet();
        return in == out && (in == AudioChannelSet::mono() || in == AudioChannelSet::stereo());
    }

    void processBlock (AudioBuffer<float>& buffer, MidiBuffer&) override
    {
        ScopedNoDenormals noDenormals;
        const int n = buffer.getNumSamples(), nch = buffer.getNumChannels();
        if (nch < 1) return;

        int mask = 0;
        for (int i = 0; i < 12; ++i)
            if (noteP[i]->load() > 0.5f) mask |= 1 << i;
        tuner.setParams (retuneP->load(), amountP->load() * 0.01f, mask);

        float* l = buffer.getWritePointer (0);
        float* r = nch > 1 ? buffer.getWritePointer (1) : l;
        for (int i = 0; i < n; ++i)
        {
            float oL, oR;
            tuner.process (l[i], r[i], oL, oR);
            l[i] = oL;
            if (nch > 1) r[i] = oR;
        }

        uiVoiced.store (tuner.isVoiced() ? 1.0f : 0.0f);
        uiTarget.store (tuner.targetMidi());
        uiShift.store  (tuner.shiftSemis());
    }

    //==========================================================================
    AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const String getName() const override { return "King Tune"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const String getProgramName (int) override { return {}; }
    void changeProgramName (int, const String&) override {}

    void getStateInformation (MemoryBlock& dest) override
    {
        if (auto xml = apvts.copyState().createXml())
            copyXmlToBinary (*xml, dest);
    }
    void setStateInformation (const void* data, int size) override
    {
        if (auto xml = getXmlFromBinary (data, size))
            if (xml->hasTagName (apvts.state.getType()))
                apvts.replaceState (ValueTree::fromXml (*xml));
    }

    //==========================================================================
    // UI helpers (message thread)
    bool noteOn (int pc) const { return noteP[pc]->load() > 0.5f; }

    void toggleNote (int pc)
    {
        if (auto* p = apvts.getParameter ("n" + String (pc)))
        {
            p->beginChangeGesture();
            p->setValueNotifyingHost (p->getValue() > 0.5f ? 0.0f : 1.0f);
            p->endChangeGesture();
        }
    }

    void applyScale (int key, int scale)
    {
        const int m = absMask (jlimit (0, 11, key), jlimit (0, numScales - 1, scale));
        for (int i = 0; i < 12; ++i)
            if (auto* p = apvts.getParameter ("n" + String (i)))
            {
                p->beginChangeGesture();
                p->setValueNotifyingHost (((m >> i) & 1) ? 1.0f : 0.0f);
                p->endChangeGesture();
            }
    }

    int activePitchClass() const
    {
        if (uiVoiced.load() < 0.5f) return -1;
        const int n = (int) std::lround (uiTarget.load());
        return ((n % 12) + 12) % 12;
    }

    String activeNoteName() const
    {
        if (uiVoiced.load() < 0.5f) return "-";
        const int n = (int) std::lround (uiTarget.load());
        return String (noteNames[((n % 12) + 12) % 12]) + String (n / 12 - 1);
    }

    AudioProcessorValueTreeState apvts;
    std::atomic<float> uiVoiced { 0.0f }, uiTarget { 0.0f }, uiShift { 0.0f };

private:
    kt::KingTune tuner;
    std::atomic<float>* retuneP = nullptr;
    std::atomic<float>* amountP = nullptr;
    std::atomic<float>* noteP[12] {};

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (KingTuneProcessor)
};

//==============================================================================
// Visual helpers
static Font fontOf (float h, bool bold = true)
{
    Font f (FontOptions{}.withHeight (h));
    return bold ? f.boldened() : f;
}

static float textWidth (const Font& f, const String& s)
{
    GlyphArrangement ga;
    ga.addLineOfText (f, s, 0.0f, 0.0f);
    return ga.getBoundingBox (0, -1, true).getWidth();
}

// Crown in a 100 x 80 box
static Path makeCrown()
{
    Path p;
    p.startNewSubPath (8.0f, 66.0f);
    p.lineTo (4.0f, 24.0f);
    p.lineTo (30.0f, 46.0f);
    p.lineTo (50.0f, 12.0f);
    p.lineTo (70.0f, 46.0f);
    p.lineTo (96.0f, 24.0f);
    p.lineTo (92.0f, 66.0f);
    p.closeSubPath();
    p.addRoundedRectangle (8.0f, 69.0f, 84.0f, 11.0f, 3.0f);
    p.addEllipse (-1.0f, 14.0f, 10.0f, 10.0f);
    p.addEllipse (44.0f, 0.0f, 12.0f, 12.0f);
    p.addEllipse (91.0f, 14.0f, 10.0f, 10.0f);
    return p;
}

struct KingLook : public LookAndFeel_V4
{
    KingLook()
    {
        setColour (ComboBox::backgroundColourId, Colours::black);
        setColour (ComboBox::textColourId, Colours::white);
        setColour (ComboBox::outlineColourId, kRed);
        setColour (ComboBox::arrowColourId, kRed);
        setColour (PopupMenu::backgroundColourId, Colours::black);
        setColour (PopupMenu::textColourId, Colours::white);
        setColour (PopupMenu::highlightedBackgroundColourId, kRed);
        setColour (PopupMenu::highlightedTextColourId, Colours::white);
        setColour (Slider::textBoxTextColourId, Colours::white);
        setColour (Slider::textBoxOutlineColourId, Colours::transparentBlack);
        setColour (Slider::textBoxBackgroundColourId, Colours::transparentBlack);
    }

    void drawRotarySlider (Graphics& g, int x, int y, int w, int h, float pos,
                           float a0, float a1, Slider&) override
    {
        const auto b = Rectangle<float> ((float) x, (float) y, (float) w, (float) h).reduced (10.0f);
        const float r = jmin (b.getWidth(), b.getHeight()) * 0.5f;
        const auto c = b.getCentre();
        const float ang = a0 + pos * (a1 - a0);
        const PathStrokeType st (6.0f, PathStrokeType::curved, PathStrokeType::rounded);

        Path track;  track.addCentredArc (c.x, c.y, r, r, 0.0f, a0, a1, true);
        g.setColour (Colour (0xff2a2a2a));  g.strokePath (track, st);
        Path value;  value.addCentredArc (c.x, c.y, r, r, 0.0f, a0, ang, true);
        g.setColour (kRed);                 g.strokePath (value, st);

        const float rb = r * 0.68f;
        g.setColour (Colours::black);       g.fillEllipse (c.x - rb, c.y - rb, rb * 2.0f, rb * 2.0f);
        g.setColour (Colours::white);       g.drawEllipse (c.x - rb, c.y - rb, rb * 2.0f, rb * 2.0f, 2.0f);

        Path ptr;  ptr.addRoundedRectangle (-1.8f, -rb + 4.0f, 3.6f, rb * 0.42f, 1.5f);
        g.setColour (kRed);
        g.fillPath (ptr, AffineTransform::rotation (ang).translated (c.x, c.y));
    }
};

//==============================================================================
class KeyboardView : public Component
{
public:
    explicit KeyboardView (KingTuneProcessor& p) : proc (p) {}

    void paint (Graphics& g) override
    {
        const float kw = (float) getWidth() / 14.0f, kh = (float) getHeight();
        const int active = proc.activePitchClass();

        for (int i = 0; i < 14; ++i)
        {
            const int pc = whitePc[i % 7];
            const auto r = Rectangle<float> ((float) i * kw, 0.0f, kw, kh).reduced (1.5f);
            g.setColour (pc == active ? Colour (0xffff3040) : proc.noteOn (pc) ? kRed : Colours::white);
            g.fillRoundedRectangle (r, 4.0f);
            if (pc == active) { g.setColour (Colours::white); g.drawRoundedRectangle (r, 4.0f, 2.5f); }
        }
        for (int o = 0; o < 2; ++o)
            for (int j = 0; j < 5; ++j)
            {
                const int pc = blackPc[j];
                const auto r = blackRect (o, j, kw, kh);
                g.setColour (pc == active ? Colour (0xffff3040) : proc.noteOn (pc) ? Colour (0xffa00a16) : Colour (0xff101010));
                g.fillRoundedRectangle (r, 3.0f);
                g.setColour (pc == active ? Colours::white : Colours::black);
                g.drawRoundedRectangle (r, 3.0f, pc == active ? 2.5f : 2.0f);
            }
    }

    void mouseDown (const MouseEvent& e) override
    {
        const float kw = (float) getWidth() / 14.0f, kh = (float) getHeight();
        for (int o = 0; o < 2; ++o)
            for (int j = 0; j < 5; ++j)
                if (blackRect (o, j, kw, kh).contains (e.position))
                {
                    proc.toggleNote (blackPc[j]);
                    repaint();
                    return;
                }
        proc.toggleNote (whitePc[jlimit (0, 13, (int) (e.position.x / kw)) % 7]);
        repaint();
    }

private:
    static Rectangle<float> blackRect (int o, int j, float kw, float kh)
    {
        const float bw = kw * 0.62f;
        return { (float) (o * 7 + blackAfter[j] + 1) * kw - bw * 0.5f, 0.0f, bw, kh * 0.62f };
    }

    static constexpr int whitePc[7]   = { 0, 2, 4, 5, 7, 9, 11 };
    static constexpr int blackAfter[5] = { 0, 1, 3, 4, 5 };
    static constexpr int blackPc[5]   = { 1, 3, 6, 8, 10 };

    KingTuneProcessor& proc;
};

//==============================================================================
class KingTuneEditor : public AudioProcessorEditor, private Timer
{
public:
    explicit KingTuneEditor (KingTuneProcessor& p) : AudioProcessorEditor (&p), proc (p), keys (p)
    {
        setLookAndFeel (&look);
        setSize (760, 520);

        for (auto* s : { &retune, &amount })
        {
            s->setSliderStyle (Slider::RotaryHorizontalVerticalDrag);
            s->setTextBoxStyle (Slider::TextBoxBelow, false, 90, 24);
            s->setRotaryParameters (MathConstants<float>::pi * 1.25f, MathConstants<float>::pi * 2.75f, true);
            addAndMakeVisible (*s);
        }
        retune.setTextValueSuffix (" ms");
        amount.setTextValueSuffix (" %");
        retune.setNumDecimalPlacesToDisplay (0);
        amount.setNumDecimalPlacesToDisplay (0);

        keyBox.addItemList (StringArray (noteNames, 12), 1);
        StringArray names;
        for (auto& s : scales) names.add (s.name);
        scaleBox.addItemList (names, 1);
        addAndMakeVisible (keyBox);
        addAndMakeVisible (scaleBox);
        addAndMakeVisible (keys);

        retuneAtt = std::make_unique<AudioProcessorValueTreeState::SliderAttachment> (p.apvts, "retune", retune);
        amountAtt = std::make_unique<AudioProcessorValueTreeState::SliderAttachment> (p.apvts, "amount", amount);
        keyAtt    = std::make_unique<AudioProcessorValueTreeState::ComboBoxAttachment> (p.apvts, "key", keyBox);
        scaleAtt  = std::make_unique<AudioProcessorValueTreeState::ComboBoxAttachment> (p.apvts, "scale", scaleBox);

        // picking a key / scale fills the keyboard; you can still click notes on/off afterwards
        auto apply = [this] { proc.applyScale (keyBox.getSelectedItemIndex(), scaleBox.getSelectedItemIndex()); };
        keyBox.onChange = apply;
        scaleBox.onChange = apply;

        startTimerHz (30);
    }

    ~KingTuneEditor() override { stopTimer(); setLookAndFeel (nullptr); }

    void resized() override
    {
        keyBox.setBounds (24, 28, 84, 28);
        scaleBox.setBounds (getWidth() - 24 - 150, 28, 150, 28);
        retune.setBounds (45, 132, 130, 150);
        amount.setBounds (getWidth() - 175, 132, 130, 150);
        keys.setBounds (40, 376, getWidth() - 80, 120);
    }

    void paint (Graphics& g) override
    {
        g.fillAll (Colours::black);
        const Point<float> c ((float) getWidth() * 0.5f, 214.0f);
        const float R = 142.0f;

        // red haze behind the crown, breathes with the correction
        g.setGradientFill (ColourGradient (kRed.withAlpha (0.08f + 0.30f * activity), c.x, c.y,
                                           Colours::transparentBlack, c.x + R * 1.6f, c.y, true));
        g.fillRect (getLocalBounds());

        drawTitle (g, Rectangle<float> (0.0f, 10.0f, (float) getWidth(), 50.0f));

        // ring + correction arc (+-1 semitone = quarter turn)
        g.setColour (Colours::white.withAlpha (0.35f));
        g.drawEllipse (c.x - R, c.y - R, R * 2.0f, R * 2.0f, 1.5f);
        const float a = jlimit (-1.0f, 1.0f, proc.uiShift.load()) * MathConstants<float>::halfPi;
        if (std::abs (a) > 0.01f && activity > 0.05f)
        {
            Path arc;
            arc.addCentredArc (c.x, c.y, R, R, 0.0f, jmin (0.0f, a), jmax (0.0f, a), true);
            g.setColour (kRed);
            g.strokePath (arc, PathStrokeType (5.0f, PathStrokeType::curved, PathStrokeType::rounded));
        }

        // big crown
        Path crown = makeCrown();
        crown.applyTransform (crown.getTransformToScaleToFit (Rectangle<float> (c.x - 100.0f, c.y - 98.0f, 200.0f, 160.0f), true));
        for (int i = 6; i >= 1; --i)
        {
            g.setColour (kRed.withAlpha ((0.015f + 0.05f * activity) * (float) (7 - i)));
            g.strokePath (crown, PathStrokeType (3.0f * (float) i, PathStrokeType::curved, PathStrokeType::rounded));
        }
        g.setColour (kRed.withAlpha (0.28f + 0.72f * activity));
        g.fillPath (crown);
        g.setColour (Colours::white);
        g.strokePath (crown, PathStrokeType (3.0f, PathStrokeType::curved, PathStrokeType::rounded));

        // note readout
        g.setFont (fontOf (30.0f));
        g.drawText (proc.activeNoteName(), Rectangle<float> (c.x - 80.0f, c.y + 72.0f, 160.0f, 40.0f), Justification::centred, false);

        // labels
        g.setFont (fontOf (14.0f));
        g.drawText ("RETUNE", retune.getX(), retune.getY() - 20, retune.getWidth(), 20, Justification::centred);
        g.drawText ("AMOUNT", amount.getX(), amount.getY() - 20, amount.getWidth(), 20, Justification::centred);
        g.setColour (kRed);
        g.setFont (fontOf (11.0f));
        g.drawText ("KEY",   keyBox.getX(),   keyBox.getY() - 16,   keyBox.getWidth(),   14, Justification::centredLeft);
        g.drawText ("SCALE", scaleBox.getX(), scaleBox.getY() - 16, scaleBox.getWidth(), 14, Justification::centredLeft);
    }

private:
    // "K" + crown instead of the I + "NG TUNE"
    void drawTitle (Graphics& g, Rectangle<float> area)
    {
        const Font f = fontOf (36.0f);
        const float wK = textWidth (f, "K") + 3.0f, wRest = textWidth (f, "NG TUNE") + 4.0f;
        const float cw = 32.0f, gap = 2.0f;
        float x = area.getCentreX() - (wK + gap + cw + gap + wRest) * 0.5f;

        g.setFont (f);
        g.setColour (Colours::white);
        g.drawText ("K", Rectangle<float> (x, area.getY(), wK, area.getHeight()), Justification::centredLeft, false);
        x += wK + gap;

        Path c = makeCrown();
        c.applyTransform (c.getTransformToScaleToFit (Rectangle<float> (x, area.getCentreY() - 15.0f, cw, 26.0f), true));
        g.setColour (kRed);               g.fillPath (c);
        g.setColour (Colours::white);     g.strokePath (c, PathStrokeType (1.5f));
        x += cw + gap;

        g.drawText ("NG TUNE", Rectangle<float> (x, area.getY(), wRest, area.getHeight()), Justification::centredLeft, false);
    }

    void timerCallback() override
    {
        const bool v = proc.uiVoiced.load() > 0.5f;
        const float target = v ? jlimit (0.0f, 1.0f, 0.4f + std::abs (proc.uiShift.load()) * 0.6f) : 0.0f;
        activity += (target - activity) * 0.35f;
        repaint();
    }

    KingTuneProcessor& proc;
    KingLook look;
    Slider retune, amount;
    ComboBox keyBox, scaleBox;
    KeyboardView keys;
    std::unique_ptr<AudioProcessorValueTreeState::SliderAttachment> retuneAtt, amountAtt;
    std::unique_ptr<AudioProcessorValueTreeState::ComboBoxAttachment> keyAtt, scaleAtt;
    float activity = 0.0f;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (KingTuneEditor)
};

AudioProcessorEditor* KingTuneProcessor::createEditor() { return new KingTuneEditor (*this); }

AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new KingTuneProcessor(); }
