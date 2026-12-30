#include <juce_audio_utils/juce_audio_utils.h>
#include <array>
#include <vector>
using namespace juce;
using APVTS = AudioProcessorValueTreeState;
static const char* ids[] = {"tune","pitch","grit","thin","echo","verb"};
static const StringArray keys {"C","C#","D","D#","E","F","F#","G","G#","A","A#","B"};

static APVTS::ParameterLayout layout() {
    APVTS::ParameterLayout l;
    auto add = [&](const char* id, const char* name, float lo, float hi, float def) {
        l.add(std::make_unique<AudioParameterFloat>(ParameterID{id,1}, name, NormalisableRange<float>(lo,hi,1.f), def)); };
    add("tune","Tune",0,100,90); add("pitch","Pitch",-7,12,3); add("grit","Grit",0,100,45);
    add("thin","Thin",0,100,40); add("echo","Echo",0,100,25); add("verb","Reverb",0,100,20);
    l.add(std::make_unique<AudioParameterChoice>(ParameterID{"key",1}, "Key", keys, 0));
    l.add(std::make_unique<AudioParameterChoice>(ParameterID{"scale",1}, "Scale", StringArray{"Minor","Major"}, 0));
    l.add(std::make_unique<AudioParameterBool>(ParameterID{"on",1}, "Power", true));
    return l;
}

struct Proc : AudioProcessor {
    APVTS state {*this, nullptr, "s", layout()};
    static constexpr int N = 8192, W = 1024;
    std::array<float,N> line {}, echoL {};
    std::vector<float> echo;
    int pos = 0, epos = 0, count = 0;
    float phase = 0, ratio = 1, target = 1;
    double sr = 44100;
    IIRFilter hp, peak;
    Reverb rev;

    Proc() : AudioProcessor(BusesProperties().withInput("In",AudioChannelSet::stereo()).withOutput("Out",AudioChannelSet::stereo())) {}
    float get(const char* id) { return state.getRawParameterValue(id)->load(); }
    void prepareToPlay(double s, int) override {
        sr = s; line.fill(0); echo.assign((size_t)(sr*0.3125), 0.f); epos = 0;
        hp.reset(); peak.reset(); rev.setSampleRate(sr); rev.reset();
    }
    void releaseResources() override {}
    bool isBusesLayoutSupported(const BusesLayout& b) const override {
        auto o = b.getMainOutputChannelSet();
        return o == b.getMainInputChannelSet() && (o == AudioChannelSet::mono() || o == AudioChannelSet::stereo());
    }
    float past(int back) const { return line[(size_t)((pos - back + 2*N) % N)]; }
    void detect() {
        const int lo = (int)(sr/500), hi = jmin((int)(sr/70), N-1100);
        std::vector<float>& c = corr; c.assign((size_t)hi+1, 0.f);
        float best = 0;
        for (int l = lo; l <= hi; ++l) {
            float a=0,p=0,q=0;
            for (int i = 0; i < 1024; i += 2) { float u = past(i), v = past(i+l); a+=u*v; p+=u*u; q+=v*v; }
            c[(size_t)l] = a / std::sqrt(p*q + 1e-9f); best = jmax(best, c[(size_t)l]);
        }
        const float up = get("pitch");
        target = std::pow(2.f, up/12.f);
        if (best < 0.6f) return;
        for (int l = lo+1; l < hi; ++l) if (c[(size_t)l] > 0.9f*best && c[(size_t)l] >= c[(size_t)l+1]) {
            float m = 69.f + 12.f*std::log2((float)sr/l/440.f) + up, t = m, d = 99;
            const int key = (int)get("key");
            const int minor[] = {0,2,3,5,7,8,10}, major[] = {0,2,4,5,7,9,11};
            const int* sc = get("scale") < 0.5f ? minor : major;
            for (int n = (int)m-3; n <= (int)m+4; ++n)
                for (int k = 0; k < 7; ++k)
                    if ((n - key + 120) % 12 == sc[k] && std::abs(n-m) < d) { d = std::abs(n-m); t = (float)n; }
            target *= std::pow(2.f, (t-m)*get("tune")/100.f/12.f);
            break;
        }
    }
    std::vector<float> corr;
    void processBlock(AudioBuffer<float>& buf, MidiBuffer&) override {
        ScopedNoDenormals nd;
        if (get("on") < 0.5f) return;
        const int chs = buf.getNumChannels(), n = buf.getNumSamples();
        const float k = 1.f + get("grit")/6.f, eg = get("echo")/150.f;
        hp.setCoefficients(IIRCoefficients::makeHighPass(sr, 80.0 + get("thin")*4.0));
        peak.setCoefficients(IIRCoefficients::makePeakFilter(sr, 3200.0, 0.8, 1.8f));
        for (int i = 0; i < n; ++i) {
            float x = 0; for (int c = 0; c < chs; ++c) x += buf.getSample(c,i) / chs;
            pos = (pos+1) % N; line[(size_t)pos] = x;
            if (++count >= 512) { count = 0; detect(); }
            ratio += (target - ratio) * 0.01f;
            phase += (1.f - ratio) / W; phase -= std::floor(phase);
            float y = 0;
            for (int h = 0; h < 2; ++h) {
                float p = phase + h*0.5f; p -= std::floor(p);
                float d = p*W + 1; int di = (int)d; float f = d - di, g = std::sin(MathConstants<float>::pi*p);
                y += g*g*(past(di)*(1-f) + past(di+1)*f);
            }
            y = peak.processSingleSampleRaw(hp.processSingleSampleRaw(y));
            y = std::tanh(k*y) / std::tanh(k) * 0.7f;
            float e = echo[(size_t)epos]; echo[(size_t)epos] = y + e*0.35f; epos = (epos+1) % (int)echo.size();
            for (int c = 0; c < chs; ++c) buf.setSample(c, i, y + e*eg);
        }
        Reverb::Parameters rp; rp.roomSize = 0.6f; rp.wetLevel = get("verb")/250.f; rp.dryLevel = 0.5f; rev.setParameters(rp);
        if (chs > 1) rev.processStereo(buf.getWritePointer(0), buf.getWritePointer(1), n);
        else rev.processMono(buf.getWritePointer(0), n);
    }
    AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const String getName() const override { return "Drip Vox"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 3.0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const String getProgramName(int) override { return {}; }
    void changeProgramName(int, const String&) override {}
    void getStateInformation(MemoryBlock& m) override { if (auto x = state.copyState().createXml()) copyXmlToBinary(*x, m); }
    void setStateInformation(const void* d, int s) override { if (auto x = getXmlFromBinary(d, s)) state.replaceState(ValueTree::fromXml(*x)); }
};

struct Editor : AudioProcessorEditor, Timer {
    Proc& p;
    Slider s[6]; Label lab[6];
    ComboBox key, scale;
    ToggleButton power {"Power"};
    TextButton load {"Add photo"};
    std::unique_ptr<APVTS::SliderAttachment> sa[6];
    std::unique_ptr<APVTS::ComboBoxAttachment> ka, ca;
    std::unique_ptr<APVTS::ButtonAttachment> pa;
    std::unique_ptr<FileChooser> chooser;
    Image photo;
    float drop[40], len[40], wid[40], fall = 0;

    Editor(Proc& pr) : AudioProcessorEditor(pr), p(pr) {
        for (int i = 0; i < 6; ++i) {
            s[i].setSliderStyle(Slider::RotaryHorizontalVerticalDrag);
            s[i].setTextBoxStyle(Slider::TextBoxBelow, false, 60, 18);
            s[i].setColour(Slider::rotarySliderFillColourId, Colour(0xffd80f28));
            s[i].setColour(Slider::thumbColourId, Colours::white);
            addAndMakeVisible(s[i]);
            lab[i].setText(String(ids[i]).toUpperCase(), dontSendNotification);
            lab[i].setJustificationType(Justification::centred); addAndMakeVisible(lab[i]);
            sa[i] = std::make_unique<APVTS::SliderAttachment>(p.state, ids[i], s[i]);
        }
        key.addItemList(keys, 1); scale.addItemList({"Minor","Major"}, 1);
        for (Component* c : {(Component*)&key, (Component*)&scale, (Component*)&power, (Component*)&load}) addAndMakeVisible(c);
        ka = std::make_unique<APVTS::ComboBoxAttachment>(p.state, "key", key);
        ca = std::make_unique<APVTS::ComboBoxAttachment>(p.state, "scale", scale);
        pa = std::make_unique<APVTS::ButtonAttachment>(p.state, "on", power);
        photo = ImageFileFormat::loadFrom(File(p.state.state.getProperty("photo").toString()));
        load.onClick = [this] {
            chooser = std::make_unique<FileChooser>("Pick a photo", File(), "*.png;*.jpg;*.jpeg");
            chooser->launchAsync(FileBrowserComponent::openMode | FileBrowserComponent::canSelectFiles, [this](const FileChooser& fc) {
                auto f = fc.getResult(); if (!f.existsAsFile()) return;
                photo = ImageFileFormat::loadFrom(f);
                p.state.state.setProperty("photo", f.getFullPathName(), nullptr); repaint(); });
        };
        Random r(7);
        for (int i = 0; i < 40; ++i) { drop[i] = r.nextFloat(); len[i] = 20 + r.nextFloat()*r.nextFloat()*200; wid[i] = 4 + r.nextFloat()*11; }
        setSize(680, 440); startTimerHz(30);
    }
    void timerCallback() override {
        float goal = power.getToggleState() ? 1.f : 0.f;
        if (std::abs(goal - fall) > 0.001f) { fall += (goal - fall)*0.05f; repaint(); }
    }
    void paint(Graphics& g) override {
        g.setGradientFill(ColourGradient(Colour(0xff4a0c17), 500, 80, Colour(0xff100507), 0, 440, true)); g.fillAll();
        Rectangle<float> pic(16, 60, 180, 240);
        g.setColour(Colour(0xff2b1118)); g.fillRect(pic);
        if (photo.isValid()) g.drawImage(photo, pic, RectanglePlacement::centred);
        g.setColour(Colour(0xffa3182c)); g.drawRect(pic.expanded(3), 3.f);
        g.setColour(Colour(0xffd80f28)); g.setFont(Font(FontOptions(38.f, Font::bold)));
        g.drawText("DRIP VOX", 220, 30, 440, 44, Justification::centred);
    }
    void paintOverChildren(Graphics& g) override {
        g.setColour(Colour(0xffb3001b).withAlpha(0.92f));
        g.fillRect(0.f, 0.f, 680.f, 14.f*fall);
        for (int i = 0; i < 40; ++i) {
            float x = i*17.f + drop[i]*6, h = len[i]*fall*(x > 200 ? 0.35f : 1.f), w = wid[i];
            if (h < 2) continue;
            g.fillRoundedRectangle(x, 0, w, h, w/2);
            g.fillEllipse(x - 2, h - w, w + 4, w + 4);
        }
    }
    void resized() override {
        load.setBounds(16, 312, 180, 28); power.setBounds(16, 350, 180, 28);
        key.setBounds(260, 385, 140, 28); scale.setBounds(440, 385, 140, 28);
        for (int i = 0; i < 6; ++i) {
            int x = 220 + (i%3)*148, y = 100 + (i/3)*135;
            lab[i].setBounds(x, y, 130, 18); s[i].setBounds(x, y+18, 130, 105);
        }
    }
};
AudioProcessorEditor* Proc::createEditor() { return new Editor(*this); }
AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new Proc(); }
