// The editor of a plugin made with Steinberg's SDK in the page: its controller with the view, on vstgui_web.cpp. The component
// is in the module (plugin.cpp). page/webclap-vst3.js loads this and calls the exported functions. See docs/vst3.md.

#include "common.h"
#include "vstgui_web.h"

#include "pluginterfaces/gui/iplugview.h"

#include <emscripten.h>

#include <memory>

namespace wclap_vst3
{
namespace
{
protocol::SentValues sentValues;

void send (const protocol::Writer& w)
{
    sentValues.sending (w.bytes);
    EM_ASM ({ Module["toHost"] (HEAPU8.slice ($0, $0 + $1)) }, w.bytes.data(), w.bytes.size());
}

class Editor final : private U::ImplementsNonDestroyable<U::Directly<IComponentHandler, IComponentHandler2, IPlugFrame>>
{
public:
    /** Returns whether it was new. */
    bool load (const TUID classId, const std::vector<std::pair<ParamID, double>>& values, const Bytes& componentState, const Bytes& ownState)
    {
        const auto isNew = controller == nullptr;
        if (isNew)
        {
            ModuleEntry (this); // it only has to be something
            const auto factory = owned (GetPluginFactory());
            if (const auto factory3 = U::cast<IPluginFactory3> (factory))
                factory3->setHostContext (&hostContext());
            controller = create<IEditController> (*factory, classId);
            if (controller == nullptr || controller->initialize (&hostContext()) != kResultOk)
                throw std::runtime_error ("the plugin's controller doesn't start");
            controller->setComponentHandler (this);
            toComponent.receiver = [] (Message& m)
            {
                protocol::Writer w (message);
                m.write (w);
                send (w);
            };
            point = U::cast<IConnectionPoint> (controller);
            if (point != nullptr)
                point->connect (&toComponent);
        }
        if (const auto component = U::cast<IComponent> (controller)) // one object is both
            withStream (componentState, [&] (IBStream* s) { return component->setState (s); });
        else
            withStream (componentState, [&] (IBStream* s) { return controller->setComponentState (s); });
        if (! ownState.empty())
            withStream (ownState, [&] (IBStream* s) { return controller->setState (s); });
        for (const auto& [id, value] : values)
        {
            known[id] = value;
            if (controller->getParamNormalized (id) != value)
                controller->setParamNormalized (id, value);
        }
        lastState = stateOf (*controller);
        return isNew;
    }

    void open()
    {
        view = owned (controller->createView (ViewType::kEditor));
        if (view == nullptr)
            throw std::runtime_error ("the plugin has no editor");
        ViewRect r;
        view->getSize (&r);
        setViewSize (r.getWidth(), r.getHeight());
        view->setFrame (this);
        // The SDK takes WebAssembly for Linux. VSTGUI's web platform doesn't look at the window
        if (view->attached (this, kPlatformTypeX11EmbedWindowID) != kResultOk)
            throw std::runtime_error ("the plugin's editor doesn't open");
        isOpen = true;
        fit();
        // A host that has kept another size gets no wish, if the editor fits. One that can be resized has just taken what it can of it
        const auto fits = view->canResize() != kResultTrue && std::abs (pageWidth * viewHeight - pageHeight * viewWidth) < 0.02 * pageHeight * viewWidth;
        tellSize (fits ? pageWidth : viewWidth, fits ? pageHeight : viewHeight);
    }

    void param (ParamID id, double value)
    {
        known[id] = value;
        controller->setParamNormalized (id, value);
    }
    void notify (protocol::Reader& r)
    {
        if (const auto m = owned (new Message); m->read (r) && point != nullptr)
            point->notify (m);
    }

    /** In logical pixels of the page, and how many real ones each has. */
    void pageResized (double width, double height, double newDensity)
    {
        if (width == pageWidth && height == pageHeight && density == newDensity)
            return;
        pageWidth = width;
        pageHeight = height;
        density = newDensity;
        if (isOpen)
            fit();
    }

    void tick (bool draw)
    {
        TickTimer::tick();
        VSTGUI::Web::tick (draw);
        if (const auto now = emscripten_get_now(); controller != nullptr && now >= nextStateCheck)
        {
            nextStateCheck = now + 500.0;
            if (auto state = stateOf (*controller); state != lastState && U::cast<IComponent> (controller) == nullptr)
            {
                protocol::Writer w (controllerState);
                w.put (state.data(), state.size());
                send (w);
                lastState = std::move (state);
            }
        }
    }

    double scale() const { return zoom; }

private:
    void setViewSize (double width, double height)
    {
        viewWidth = std::max (1.0, width);
        viewHeight = std::max (1.0, height);
    }

    /** A view that can't be resized gets as large as the page has room for it. */
    void fit()
    {
        zoom = 1.0;
        if (view->canResize() == kResultTrue)
        {
            ViewRect r (0, 0, (int32) pageWidth, (int32) pageHeight);
            view->checkSizeConstraint (&r);
            if (r.getWidth() != (int32) viewWidth || r.getHeight() != (int32) viewHeight)
                view->onSize (&r);
            setViewSize (r.getWidth(), r.getHeight());
        }
        zoom = std::max (0.1, std::min (pageWidth / viewWidth, pageHeight / viewHeight));
        EM_ASM ({ Module["sized"] ($0, $1, $2) }, viewWidth * zoom, viewHeight * zoom, density);
        VSTGUI::Web::setScale (zoom * density);
    }

    void tellSize (double wantedWidth, double wantedHeight)
    {
        protocol::Writer w (wclap_vst3::view);
        for (const auto v : { viewWidth, viewHeight, wantedWidth, wantedHeight })
            w.u32 ((uint32_t) std::lround (v));
        w.u8 (view->canResize() == kResultTrue);
        send (w);
    }

    // the plugin's view
    tresult PLUGIN_API resizeView (IPlugView* v, ViewRect* r) override
    {
        if (r == nullptr || r->getWidth() <= 0 || r->getHeight() <= 0)
            return kInvalidArgument;
        const auto changes = r->getWidth() != (int32) viewWidth || r->getHeight() != (int32) viewHeight;
        const auto before = zoom;
        setViewSize (r->getWidth(), r->getHeight());
        if (! changes || ! isOpen)
            return kResultTrue;
        v->onSize (r);
        const auto wasResizable = view->canResize() == kResultTrue;
        tellSize (viewWidth * (wasResizable ? 1.0 : before), viewHeight * (wasResizable ? 1.0 : before));
        if (! wasResizable)
            fit(); // until the page has its new size
        return kResultTrue;
    }

    // the controller
    static void gesture (ParamID id, bool begins)
    {
        protocol::Writer w (protocol::gesture);
        w.u32 (id);
        w.u8 (begins);
        send (w);
    }
    void value (ParamID id, double v)
    {
        known[id] = v;
        protocol::Writer w (protocol::param);
        w.u32 (id);
        w.f64 (v);
        send (w);
    }
    tresult PLUGIN_API beginEdit (ParamID id) override
    {
        gesture (id, true);
        return kResultTrue;
    }
    tresult PLUGIN_API performEdit (ParamID id, ParamValue v) override
    {
        value (id, v);
        return kResultTrue;
    }
    tresult PLUGIN_API endEdit (ParamID id) override
    {
        gesture (id, false);
        return kResultTrue;
    }
    tresult PLUGIN_API restartComponent (int32 flags) override
    {
        if ((flags & kParamValuesChanged) != 0)
            for (int32 i = 0; i < controller->getParameterCount(); ++i)
                if (ParameterInfo info {}; controller->getParameterInfo (i, info) == kResultOk && (info.flags & ParameterInfo::kIsReadOnly) == 0)
                    if (const auto now = controller->getParamNormalized (info.id); now != known[info.id])
                        value (info.id, now);
        protocol::Writer w (restart);
        w.put (&flags, 4);
        send (w);
        return kResultTrue;
    }
    tresult PLUGIN_API setDirty (TBool) override
    {
        nextStateCheck = 0.0;
        return kResultTrue;
    }
    tresult PLUGIN_API requestOpenEditor (FIDString) override { return isOpen ? kResultTrue : kResultFalse; }
    tresult PLUGIN_API startGroupEdit() override { return kResultTrue; }
    tresult PLUGIN_API finishGroupEdit() override { return kResultTrue; }

    IPtr<IEditController> controller;
    IPtr<IConnectionPoint> point;
    IPtr<IPlugView> view;
    Connection toComponent;
    std::map<ParamID, double> known; // what the module has
    Bytes lastState;
    double nextStateCheck = 0.0;
    double viewWidth = 1.0, viewHeight = 1.0, pageWidth = 1.0, pageHeight = 1.0, density = 1.0, zoom = 1.0;
    bool isOpen = false;
};

Editor& editor()
{
    static auto* e = new Editor; // the page never closes it
    return *e;
}
bool isLoaded = false;
} // namespace

extern "C"
{
EMSCRIPTEN_KEEPALIVE void wclap_vst3_start()
{
    TickTimer::install();
    protocol::Writer w (protocol::hello);
    w.u32 (protocol::version);
    send (w);
}

EMSCRIPTEN_KEEPALIVE void wclap_vst3_receive (const uint8_t* data, size_t size)
{
    protocol::Reader r (data, size);
    const auto type = r.get<uint8_t>(), flags = r.get<uint8_t>();
    const auto number = r.get<uint16_t>();
    if (! r.ok || (! isLoaded && type != protocol::snapshot))
        return;

    if (type == protocol::snapshot)
    {
        TUID classId;
        for (auto& byte : classId)
            byte = r.get<char>();
        std::vector<std::pair<ParamID, double>> values;
        for (auto count = r.get<uint32_t>(); count > 0 && r.ok; --count)
        {
            const auto id = r.get<uint32_t>();
            values.emplace_back (id, r.get<double>());
        }
        Bytes states[2];
        for (auto& state : states)
        {
            const auto length = r.get<uint32_t>();
            if (! r.ok || ! r.has (length))
                return;
            state.assign (r.p, r.p + length);
            r.p += length;
        }
        const auto isNew = editor().load (classId, values, states[0], states[1]);
        isLoaded = true;
        if (isNew)
        {
            editor().open();
            EM_ASM ({ Module["uiCreated"]() });
        }
        send (protocol::Writer (protocol::read, 0, number));
    }
    else if (type == protocol::param)
    {
        const auto id = r.get<uint32_t>();
        const auto value = r.get<double>();
        if (r.ok && ! sentValues.isOutdated (flags, id))
            editor().param (id, value);
    }
    else if (type == message)
        editor().notify (r);
}

/** draw is false while the page is hidden. */
EMSCRIPTEN_KEEPALIVE void wclap_vst3_frame (bool draw) { editor().tick (draw); }
EMSCRIPTEN_KEEPALIVE void wclap_vst3_resized (double width, double height, double density) { editor().pageResized (width, height, density); }

// Places in logical pixels of the page
EMSCRIPTEN_KEEPALIVE bool wclap_vst3_pointer (int type, double x, double y, uint32_t buttons, uint32_t modifiers, uint32_t clicks)
{
    return VSTGUI::Web::pointer (static_cast<VSTGUI::Web::Pointer> (type), x / editor().scale(), y / editor().scale(), buttons, modifiers, clicks);
}
EMSCRIPTEN_KEEPALIVE bool wclap_vst3_wheel (double x, double y, double deltaX, double deltaY, uint32_t modifiers)
{
    return VSTGUI::Web::wheel (x / editor().scale(), y / editor().scale(), deltaX, deltaY, modifiers);
}
EMSCRIPTEN_KEEPALIVE bool wclap_vst3_key (bool isDown, const char* text, uint32_t virtualKey, uint32_t modifiers, bool isRepeat) { return VSTGUI::Web::key (isDown, text, virtualKey, modifiers, isRepeat); }
EMSCRIPTEN_KEEPALIVE void wclap_vst3_pasted (const char* text) { VSTGUI::Web::setPasted (text); }
EMSCRIPTEN_KEEPALIVE void wclap_vst3_focus (bool hasFocus) { VSTGUI::Web::focus (hasFocus); }
EMSCRIPTEN_KEEPALIVE double wclap_vst3_scale() { return editor().scale(); }
}
} // namespace wclap_vst3
