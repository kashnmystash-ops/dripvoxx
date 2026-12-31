#include <juce_audio_utils/juce_audio_utils.h>
#include <array>
#include <vector>
using namespace juce;
using APVTS = AudioProcessorValueTreeState;
static const char* ids[] = {"tune","pitch","grit","thin","echo","verb","chorus","flanger","crush"};
struct Mode { const char* name; float v[9]; };
static const Mode modes[] = {
 {"ALUCARD",{100,5,70,45,20,15,10,45,20}},
 {"DEPRESSION",{85,3,30,30,45,60,45,10,5}},
 {"CRYN COUPE",{100,9,45,55,25,25,35,15,10}},
 {"MONEY / DRUGS",{95,4,55,35,35,30,55,25,30}}};
static const StringArray keys {"C","C#","D","D#","E","F","F#","G","G#","A","A#","B"};

static APVTS::ParameterLayout layout() {
    APVTS::ParameterLayout l;
    auto add = [&](const char* id, const char* name, float lo, float hi, float def) {
        l.add(std::make_unique<AudioParameterFloat>(ParameterID{id,1}, name, NormalisableRange<float>(lo,hi,1.f), def)); };
    add("tune","Tune",0,100,90); add("pitch","Pitch",-7,12,3); add("grit","Grit",0,100,45);
    add("thin","Thin",0,100,40); add("echo","Echo",0,100,25); add("verb","Reverb",0,100,20);
    add("chorus","Chorus",0,100,25); add("flanger","Flanger",0,100,20); add("crush","Crush",0,100,10);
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
    std::array<float,8192> mod {};
    int mpos = 0, hold = 0;
    float held = 0, lfoC = 0, lfoF = 0, fbk = 0;
    float tap(float d) const { int di = (int)d; float f = d - di; return mod[(size_t)((mpos - di + 16384) % 8192)]*(1-f) + mod[(size_t)((mpos - di - 1 + 16384) % 8192)]*f; }
    Reverb rev;

    Proc() : AudioProcessor(BusesProperties().withInput("In",AudioChannelSet::stereo()).withOutput("Out",AudioChannelSet::stereo())) {}
    float get(const char* id) { return state.getRawParameterValue(id)->load(); }
    void prepareToPlay(double s, int) override {
        sr = s; line.fill(0); mod.fill(0); fbk = held = 0; hold = 0; echo.assign((size_t)(sr*0.3125), 0.f); epos = 0;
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
            const float cr = get("crush")/100.f;
            if (--hold <= 0) { hold = 1 + (int)(cr*8); const float steps = std::pow(2.f, 15.f - cr*10.f); held = std::round(y*steps)/steps; }
            if (cr > 0) y = held;
            const float tp = MathConstants<float>::twoPi, ms = (float)sr/1000.f;
            lfoC += 0.8f/(float)sr; lfoC -= std::floor(lfoC); lfoF += 0.25f/(float)sr; lfoF -= std::floor(lfoF);
            const float fl = get("flanger")/100.f;
            mpos = (mpos+1) % 8192; mod[(size_t)mpos] = y + fbk*0.7f*fl;
            fbk = tap((1.f + 3.f*(0.5f + 0.5f*std::sin(tp*lfoF)))*ms);
            const float ch = tap((18.f + 6.f*std::sin(tp*lfoC))*ms);
            y = (y + fbk*fl*0.8f + ch*get("chorus")/130.f) / (1.f + fl*0.5f + get("chorus")/260.f);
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
    Slider s[9]; Label lab[9];
    TextButton mode[4];
    ComboBox key, scale;
    ToggleButton power {"Power"};
    TextButton load {"Add photo"};
    std::unique_ptr<APVTS::SliderAttachment> sa[9];
    std::unique_ptr<APVTS::ComboBoxAttachment> ka, ca;
    std::unique_ptr<APVTS::ButtonAttachment> pa;
    std::unique_ptr<FileChooser> chooser;
    Image photo;
    float drop[40], len[40], wid[40], fall = 0;

    Editor(Proc& pr) : AudioProcessorEditor(pr), p(pr) {
        for (int i = 0; i < 9; ++i) {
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
        for (int i = 0; i < 4; ++i) {
            mode[i].setButtonText(modes[i].name);
            mode[i].setColour(TextButton::buttonColourId, Colour(0xff3a0a12));
            mode[i].onClick = [this, i] {
                for (int j = 0; j < 9; ++j) {
                    auto* prm = p.state.getParameter(ids[j]);
                    prm->beginChangeGesture(); prm->setValueNotifyingHost(prm->convertTo0to1(modes[i].v[j])); prm->endChangeGesture();
                }
            };
            addAndMakeVisible(mode[i]);
        }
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
        setSize(700, 610); startTimerHz(30);
    }
    void timerCallback() override {
        float goal = power.getToggleState() ? 1.f : 0.f;
        if (std::abs(goal - fall) > 0.001f) { fall += (goal - fall)*0.05f; repaint(); }
    }
    void paint(Graphics& g) override {
        g.setGradientFill(ColourGradient(Colour(0xff4a0c17), 500, 80, Colour(0xff100507), 0, 610, true)); g.fillAll();
        Random r(3);
        g.setColour(Colour(0x66a00018));
        for (int i = 0; i < 160; ++i) { float d = 2 + std::pow(r.nextFloat(), 4.f)*30; g.fillEllipse(r.nextFloat()*700, r.nextFloat()*610, d, d*(0.7f + r.nextFloat()*0.6f)); }
        g.setColour(Colour(0x55000000));
        for (int i = 0; i < 9; ++i) g.fillRoundedRectangle(220.f + (i%3)*155, 96.f + (i/3)*135, 146.f, 128.f, 8.f);
        for (float x : {8.f, 678.f}) for (float y : {28.f, 588.f}) { g.setColour(Colour(0xff999999)); g.fillEllipse(x, y, 14, 14); g.setColour(Colours::black); g.drawLine(x+3, y+11, x+11, y+3, 2.f); }
        Rectangle<float> pic(16, 60, 180, 240);
        g.setColour(Colour(0xff2b1118)); g.fillRect(pic);
        if (photo.isValid()) g.drawImage(photo, pic, RectanglePlacement::centred);
        g.setColour(Colour(0xffa3182c)); g.drawRect(pic.expanded(3), 3.f);
        g.setColour(Colour(0xffd80f28)); g.setFont(Font(FontOptions(38.f, Font::bold)));
        g.drawText("DRIP VOX", 220, 30, 440, 44, Justification::centred);
    }
    void paintOverChildren(Graphics& g) override {
        g.setColour(Colour(0xffb3001b).withAlpha(0.92f));
        g.fillRect(0.f, 0.f, 700.f, 14.f*fall);
        for (int i = 0; i < 40; ++i) {
            float x = i*17.5f + drop[i]*6, h = len[i]*fall*(x > 200 ? 0.35f : 1.f), w = wid[i];
            if (h < 2) continue;
            g.fillRoundedRectangle(x, 0, w, h, w/2);
            g.fillEllipse(x - 2, h - w, w + 4, w + 4);
        }
    }
    void resized() override {
        load.setBounds(16, 312, 180, 28); power.setBounds(16, 350, 180, 28);
        key.setBounds(16, 390, 180, 28); scale.setBounds(16, 428, 180, 28);
        for (int i = 0; i < 4; ++i) mode[i].setBounds(16 + i*168, 520, 162, 40);
        for (int i = 0; i < 9; ++i) {
            int x = 228 + (i%3)*155, y = 100 + (i/3)*135;
            lab[i].setBounds(x, y, 130, 18); s[i].setBounds(x, y+18, 130, 105);
        }
    }
};
AudioProcessorEditor* Proc::createEditor() { return new Editor(*this); }
AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new Proc(); }
