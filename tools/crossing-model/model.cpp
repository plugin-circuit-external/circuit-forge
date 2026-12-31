/*
    States and values that pass each other between a module and its page (docs/own-page.md), in random orders: does the page show in the
    end what the module has? The rule itself is the kit's: protocol.h, page_queue.h, and for JUCE's page editor_bridge.h. What the
    layers and the other pages do with it is written here again in short, so a change there needs one here. The modules themselves are checked by
    tools/crossing-check.mjs, a real page by tools/web-check/together.mjs.

        c++ -std=c++20 -O2 -I tools/crossing-model -I modules/wclap_juce tools/crossing-model/model.cpp -o model && ./model [runs]

    The same orders every time. Host automation and a value of the page that pass each other can still leave the two apart: counted, not failed.
*/

#include <editor_bridge.h>
#include <page_queue.h>

#include <cstdio>
#include <cstdlib>
#include <deque>
#include <memory>
#include <random>

using namespace juce;
using namespace juce::webclap;
using Bytes = std::vector<uint8>;

namespace
{
enum class Layer { juce, others, nih };
constexpr const char* layerNames[] { "JUCE", "DPF, iPlug2, VST 3", "NIH-plug" };

enum Step { set, begin, end, frame, pageReads, moduleReads, audio, mainThread, load, automate, reload, reopen, numSteps };
constexpr const char* stepNames[] { "set", "begin", "end", "frame", "page reads", "module reads", "audio", "main thread", "load", "automate", "reload", "reopen" };

/** Every value once. */
struct Values
{
    float next() { return std::fmod (++count, 1000.0f) / 1024.0f; }
    float count = 1.0f;
};

struct Module
{
    struct Event
    {
        int type;
        uint32 index;
        float value;
        uint32 pageState;
        bool isValue() const { return true; }
    };

    explicit Module (Layer l) : layer (l) {}

    void send (const protocol::Writer& w) { toPage.push_back (w.bytes); }

    void sendState (bool isLoad)
    {
        const auto number = receipts.sending();
        if (layer == Layer::juce && isLoad)
        {
            tellPage.beforeState();
            protocol::Writer w (protocol::state, 0, number);
            w.f32 (value);
            return send (w);
        }
        tellPage = false;
        protocol::Writer w (protocol::snapshot, 0, number);
        w.u32 (1);
        w.u32 (id);
        w.f64 (value);
        w.u32 (sizeof (float));
        w.f32 (value);
        send (w);
    }

    void loadState (float v)
    {
        value = hostValue = v;
        if (layer == Layer::juce)
            tellPage = true;
        if (pageOpen)
            sendState (true);
    }

    void takeHostsEvents()
    {
        for (; ! fromHost.empty(); fromHost.pop_front())
        {
            value = hostValue = fromHost.front();
            tellPage = true;
        }
    }

    void runAudio()
    {
        for (Event e {}; pageEvents.pop (e);)
        {
            value = hostValue = e.value;
            if (receipts.hasSentMore (e.pageState))
                tellPage.sendBack();
        }
        takeHostsEvents();
    }

    void runMainThread()
    {
        pageEvents.pushWaiting();
        uint8 flags = 0;
        if (! pageOpen || ! tellPage.take (flags))
            return;
        protocol::Writer w (protocol::param, flags);
        w.u32 (id);
        w.f64 (layer == Layer::nih ? hostValue : value);
        send (w);
    }

    void read()
    {
        if (toModule.empty())
            return;
        const auto bytes = toModule.front();
        toModule.pop_front();
        protocol::Reader r (bytes.data(), bytes.size());
        const auto type = r.get<uint8>();
        r.get<uint8>();
        const auto number = r.get<uint16>();

        if (type == protocol::hello)
        {
            pageOpen = true;
            receipts.opened (r.get<uint32>());
            sendState (false);
        }
        else if (type == protocol::read)
        {
            receipts.read (number);
        }
        else if (type == protocol::param)
        {
            r.get<uint32>();
            const auto v = (float) r.get<double>();
            if (layer != Layer::juce)
                return pageEvents.push ({ 0, 0, v, receipts.stateOfPage (receipts.anyOnTheWay()) });
            if (value == v)
                return;
            value = v;
            if (receipts.anyOnTheWay())
                tellPage.sendBack();
        }
        else if (type == protocol::state && layer == Layer::juce)
        {
            std::memcpy (&value, r.p, sizeof (value));
        }
    }

    const Layer layer;
    uint32 id = 0;
    std::deque<Bytes> toPage, toModule;
    std::deque<float> fromHost;
    float value = 0.0f, hostValue = 0.0f;
    bool pageOpen = false;
    protocol::ReadReceipts receipts;
    protocol::TellPage tellPage;
    PageQueue<Event, 3> pageEvents; // full after three values without audio
};

struct Page
{
    virtual ~Page() = default;
    virtual void set (float) = 0;
    virtual void hold (bool) = 0;
    virtual void frame() {}
    virtual void read (const Bytes&) = 0;
    virtual float shown() const = 0;
};

struct OtherPage final : Page
{
    explicit OtherPage (Module& m) : module (m)
    {
        protocol::Writer w (protocol::hello);
        w.u32 (protocol::version);
        send (w);
    }

    void send (const protocol::Writer& w)
    {
        sentValues.sending (w.bytes);
        module.toModule.push_back (w.bytes);
    }

    void set (float v) override
    {
        if (! isOpen)
            return;
        value = v;
        protocol::Writer w (protocol::param);
        w.u32 (module.id);
        w.f64 (v);
        send (w);
    }

    void hold (bool shouldHold) override { isHeld = isOpen && shouldHold; }
    float shown() const override { return value; }

    void read (const Bytes& bytes) override
    {
        protocol::Reader r (bytes.data(), bytes.size());
        const auto type = r.get<uint8>(), flags = r.get<uint8>();
        const auto number = r.get<uint16>();
        if (type == protocol::snapshot)
        {
            r.get<uint32>();
            r.get<uint32>();
            value = (float) r.get<double>();
            isOpen = true;
            send (protocol::Writer (protocol::read, 0, number));
        }
        else if (type == protocol::param && isOpen)
        {
            const auto id = r.get<uint32>();
            const auto v = (float) r.get<double>();
            const auto isReturned = (flags & protocol::flagReturned) != 0;
            if (module.layer == Layer::nih && ! isReturned ? ! isHeld : ! sentValues.isOutdated (flags, id))
                value = v;
        }
    }

    Module& module;
    protocol::SentValues sentValues;
    float value = -1.0f;
    bool isOpen = false, isHeld = false;
};

struct JucePage final : Page
{
    explicit JucePage (Module& m) : module (m)
    {
        parameter.processor = &processor;
        processor.parameters = { &parameter };
        module.id = clapIdFor (parameter);
        bridge = std::make_unique<ProcessorBridge> (processor, [this] (const void* data, size_t size)
        {
            const auto* p = static_cast<const uint8*> (data);
            module.toModule.emplace_back (p, p + size);
        });
        bridge->sendHello();
    }

    bool isOpen() const { return bridge->getSnapshotsReceived() > 0; }

    void set (float v) override
    {
        if (! isOpen())
            return;
        reportUserInput();
        parameter.setValue (v);
        parameter.sendValueChangedMessageToListeners (v);
    }

    void hold (bool shouldHold) override
    {
        if (shouldHold == isHeld || ! isOpen())
            return;
        isHeld = shouldHold;
        reportUserInput();
        if (isHeld)
            processor.listener->audioProcessorParameterChangeGestureBegin (&processor, 0);
        else
            processor.listener->audioProcessorParameterChangeGestureEnd (&processor, 0);
    }

    void frame() override
    {
        Time::now += 16;
        bridge->flush();
    }

    void read (const Bytes& bytes) override { bridge->receive (bytes.data(), bytes.size()); }
    float shown() const override { return parameter.value; }

    Module& module;
    AudioProcessor processor;
    AudioProcessorParameter parameter;
    std::unique_ptr<ProcessorBridge> bridge;
    bool isHeld = false;
};

struct World
{
    explicit World (Layer layer) : module (layer)
    {
        openPage();
        settle();
    }

    void openPage()
    {
        module.toPage.clear();
        page.reset();
        if (module.layer == Layer::juce)
            page = std::make_unique<JucePage> (module);
        else
            page = std::make_unique<OtherPage> (module);
    }

    void run (Step step)
    {
        switch (step)
        {
            case set:         return page->set (values.next());
            case begin:       return page->hold (true);
            case end:         return page->hold (false);
            case frame:       return page->frame();
            case moduleReads: return module.read();
            case audio:       return module.runAudio();
            case mainThread:  return module.runMainThread();
            case load:        return module.loadState (values.next());
            case automate:    return module.fromHost.push_back (values.next());
            case reload:      return openPage();
            case pageReads:
                if (! module.toPage.empty())
                {
                    const auto bytes = module.toPage.front();
                    module.toPage.pop_front();
                    page->read (bytes);
                }
                return;
            case reopen:
                module.pageOpen = false;
                module.receipts.closed();
                return openPage();
            case numSteps: return;
        }
    }

    /** Until nothing is on its way, and JUCE's page takes no more changes for the plugin's reaction to a state. */
    void settle()
    {
        page->hold (false);
        for (int i = 0; i < 60; ++i)
        {
            page->frame();
            while (! module.toModule.empty())
                module.read();
            module.runAudio();
            module.runMainThread();
            while (! module.toPage.empty())
                run (pageReads);
        }
    }

    bool isRight() const { return std::abs (page->shown() - module.value) < 1e-6f; }

    Values values;
    Module module;
    std::unique_ptr<Page> page;
};

bool isRight (Layer layer, const std::vector<Step>& steps)
{
    World world (layer);
    for (const auto step : steps)
        world.run (step);
    world.settle();
    return world.isRight();
}

/** Leaves out what isn't needed for the fault. */
std::vector<Step> shortest (Layer layer, std::vector<Step> steps)
{
    for (size_t i = 0; i < steps.size();)
    {
        auto fewer = steps;
        fewer.erase (fewer.begin() + (std::ptrdiff_t) i);
        if (isRight (layer, fewer))
        {
            ++i;
            continue;
        }
        steps = fewer;
        i = 0;
    }
    return steps;
}

/** Numbers come again after 65536 states, and one from before the page's hello counts for nothing. */
bool checkNumbers()
{
    for (const uint32 unread : { 1u, 2u, 65535u, 65536u, 65537u, 200000u })
    {
        protocol::ReadReceipts receipts;
        std::deque<uint16> numbers;
        receipts.opened (2);
        for (uint32 i = 0; i < 65530; ++i)
            receipts.read (receipts.sending());
        const auto old = receipts.sending();
        receipts.opened (2);
        for (uint32 i = 0; i < unread; ++i)
            numbers.push_back (receipts.sending());
        if (unread < 65536) // later it is a number that has come again
            receipts.read (old);
        for (; ! numbers.empty(); numbers.pop_front())
        {
            if (! receipts.anyOnTheWay())
                return false;
            receipts.read (numbers.front());
        }
        if (receipts.anyOnTheWay())
            return false;
    }
    return true;
}
} // namespace

int main (int argc, char** argv)
{
    const auto runs = argc > 1 ? std::atoi (argv[1]) : 100000;
    struct Case
    {
        const char* name;
        std::vector<Step> without;
        bool isKnown;
    };
    const Case cases[] {
        { "states and values", { automate, reload, reopen, begin, end }, false },
        { "with a held knob", { automate, reload, reopen }, false },
        { "with a held knob, page loaded anew or closed", { automate }, false },
        { "with automation (known)", {}, true },
        { "automation without any state (known)", { load, reload, reopen }, true },
    };

    auto failed = ! checkNumbers();
    std::printf ("%s numbers of states\n", failed ? "FAIL" : "ok  ");
    for (const auto layer : { Layer::juce, Layer::others, Layer::nih })
        for (const auto& c : cases)
        {
            std::mt19937 random (5);
            int numWrong = 0;
            std::vector<Step> example;
            for (int run = 0; run < runs; ++run)
            {
                std::vector<Step> steps (3 + random() % 28);
                for (auto& step : steps)
                    do
                        step = (Step) (random() % numSteps);
                    while (std::find (c.without.begin(), c.without.end(), step) != c.without.end());
                if (isRight (layer, steps))
                    continue;
                if (++numWrong == 1)
                    example = shortest (layer, steps);
            }
            const auto isFault = numWrong > 0 && ! c.isKnown;
            failed |= isFault;
            std::printf ("%s %s, %s: the page shows another value after %d of %d orders", isFault ? "FAIL" : "ok  ", layerNames[(int) layer], c.name, numWrong, runs);
            for (size_t i = 0; i < example.size(); ++i)
                std::printf ("%s%s", i == 0 ? ", such as " : ", ", stepNames[example[i]]);
            std::puts ("");
        }
    return failed ? 1 : 0;
}
