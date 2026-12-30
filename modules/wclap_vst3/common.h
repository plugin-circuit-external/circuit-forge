// What both halves of a plugin with Steinberg's SDK need: the frames between them, the host's messages, streams and timers.
// See docs/vst3.md.
#pragma once

#include "../wclap_juce/protocol.h"

#include "base/source/timer.h"
#include "pluginterfaces/base/funknownimpl.h"
#include "pluginterfaces/base/ipluginbase.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "pluginterfaces/vst/ivsthostapplication.h"
#include "pluginterfaces/vst/ivstmessage.h"
#include "public.sdk/source/common/memorystream.h"
#include "public.sdk/source/vst/utility/stringconvert.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <variant>
#include <vector>

// The SDK's module entry (linuxmain.cpp) and the plugin's factory
extern "C" bool ModuleEntry (void*);
extern "C" bool ModuleExit();

namespace wclap_vst3
{
using namespace Steinberg;
using namespace Steinberg::Vst;
namespace protocol = juce::webclap::protocol;

using Bytes = std::vector<uint8_t>;

/** Beside those of protocol.h. There `param` has 0..1, and `snapshot` is: 16 bytes class id for the page to create, u32 count,
    count * (u32 id, f64 value), u32 size and state of the component, u32 size and state of the controller. */
enum Frame : uint8_t
{
    message = protocol::firstPluginType, // both ways: an IMessage between component and controller
    controllerState,                     // to the module: the controller's own state, when it has changed
    view,                                // to the module: u32 width, u32 height, u32 wanted width, u32 wanted height, u8 whether the plugin's view can be resized
    restart                              // to the module: i32 flags of restartComponent()
};

/** Also right with -ffast-math. */
inline bool isFinite (double value)
{
    uint64_t bits = 0;
    std::memcpy (&bits, &value, sizeof (bits));
    return (bits & 0x7ff0000000000000ull) != 0x7ff0000000000000ull;
}

//==============================================================================
class AttributeList final : public U::Implements<U::Directly<IAttributeList>>
{
public:
    using Value = std::variant<int64, double, std::u16string, Bytes>;

    tresult PLUGIN_API setInt (AttrID id, int64 value) override { return set (id, value); }
    tresult PLUGIN_API setFloat (AttrID id, double value) override { return set (id, value); }
    tresult PLUGIN_API setString (AttrID id, const TChar* text) override { return text == nullptr ? kInvalidArgument : set (id, std::u16string (text)); }
    tresult PLUGIN_API setBinary (AttrID id, const void* data, uint32 size) override
    {
        const auto* p = static_cast<const uint8_t*> (data);
        return p == nullptr && size > 0 ? kInvalidArgument : set (id, Bytes (p, p + size));
    }
    tresult PLUGIN_API getInt (AttrID id, int64& value) override { return get (id, value); }
    tresult PLUGIN_API getFloat (AttrID id, double& value) override { return get (id, value); }
    tresult PLUGIN_API getString (AttrID id, TChar* text, uint32 sizeInBytes) override
    {
        const auto* found = find<std::u16string> (id);
        const auto capacity = sizeInBytes / sizeof (TChar);
        if (found == nullptr || text == nullptr || capacity == 0)
            return kResultFalse;
        const auto length = std::min<size_t> (found->size(), capacity - 1);
        std::copy_n (found->data(), length, text);
        text[length] = 0;
        return kResultTrue;
    }
    tresult PLUGIN_API getBinary (AttrID id, const void*& data, uint32& size) override
    {
        const auto* found = find<Bytes> (id);
        if (found == nullptr)
            return kResultFalse;
        data = found->data();
        size = (uint32) found->size();
        return kResultTrue;
    }

    std::map<std::string, Value> values;

private:
    tresult set (AttrID id, Value value)
    {
        if (id == nullptr)
            return kInvalidArgument;
        values[id] = std::move (value);
        return kResultTrue;
    }
    template <typename T>
    const T* find (AttrID id) const
    {
        const auto found = id == nullptr ? values.end() : values.find (id);
        return found == values.end() ? nullptr : std::get_if<T> (&found->second);
    }
    template <typename T>
    tresult get (AttrID id, T& value) const
    {
        const auto* found = find<T> (id);
        if (found == nullptr)
            return kResultFalse;
        value = *found;
        return kResultTrue;
    }
};

class Message final : public U::Implements<U::Directly<IMessage>>
{
public:
    FIDString PLUGIN_API getMessageID() override { return id.c_str(); }
    void PLUGIN_API setMessageID (FIDString newId) override { id = newId == nullptr ? "" : newId; }
    IAttributeList* PLUGIN_API getAttributes() override { return attributes; }

    void write (protocol::Writer& w) const
    {
        const auto text = [&w] (const std::string& s)
        {
            w.u32 ((uint32_t) s.size());
            w.put (s.data(), s.size());
        };
        text (id);
        w.u32 ((uint32_t) attributes->values.size());
        for (const auto& [key, value] : attributes->values)
        {
            text (key);
            w.u8 ((uint8_t) value.index());
            std::visit ([&w] (const auto& v)
            {
                if constexpr (std::is_arithmetic_v<std::decay_t<decltype (v)>>)
                    w.put (&v, sizeof (v));
                else
                {
                    w.u32 ((uint32_t) v.size());
                    w.put (v.data(), v.size() * sizeof (v[0]));
                }
            }, value);
        }
    }

    bool read (protocol::Reader& r)
    {
        const auto list = [&r] (auto& result)
        {
            const auto size = r.get<uint32_t>();
            const auto bytes = (uint64_t) size * sizeof (result[0]);
            if (! r.ok || bytes > (uint64_t) (r.end - r.p))
                return r.ok = false;
            result.resize (size);
            std::memcpy (result.data(), r.p, (size_t) bytes);
            r.p += bytes;
            return true;
        };
        list (id);
        for (auto count = r.get<uint32_t>(); count > 0 && r.ok; --count)
        {
            std::string key;
            list (key);
            auto& value = attributes->values[key];
            switch (r.get<uint8_t>())
            {
                case 0: value = r.get<int64>(); break;
                case 1: value = r.get<double>(); break;
                case 2: list (value.emplace<std::u16string>()); break;
                case 3: list (value.emplace<Bytes>()); break;
                default: r.ok = false; break;
            }
        }
        return r.ok;
    }

    std::string id;
    IPtr<AttributeList> attributes = owned (new AttributeList);
};

//==============================================================================
/** The context for initialize(). */
class HostContext final : public U::ImplementsNonDestroyable<U::Directly<IHostApplication>>
{
public:
    tresult PLUGIN_API getName (String128 name) override { return StringConvert::convert ("WebCLAP", name) ? kResultTrue : kResultFalse; }
    tresult PLUGIN_API createInstance (TUID classId, TUID interfaceId, void** object) override
    {
        const auto wanted = FUID::fromTUID (classId);
        *object = nullptr;
        if (wanted == IMessage::iid)
            return owned (static_cast<IMessage*> (new Message))->queryInterface (interfaceId, object);
        if (wanted == IAttributeList::iid)
            return owned (static_cast<IAttributeList*> (new AttributeList))->queryInterface (interfaceId, object);
        return kNoInterface;
    }
};

inline HostContext& hostContext()
{
    static HostContext context;
    return context;
}

/** The other end that a component or controller sends its messages to. */
class Connection final : public U::ImplementsNonDestroyable<U::Directly<IConnectionPoint>>
{
public:
    tresult PLUGIN_API connect (IConnectionPoint*) override { return kResultTrue; }
    tresult PLUGIN_API disconnect (IConnectionPoint*) override { return kResultTrue; }
    tresult PLUGIN_API notify (IMessage* m) override
    {
        const auto known = U::cast<IMessage> (m); // always ours: plugins get them from the HostContext
        if (known == nullptr || receiver == nullptr)
            return kResultFalse;
        receiver (*static_cast<Message*> (known.get()));
        return kResultTrue;
    }

    std::function<void (Message&)> receiver;
};

//==============================================================================
template <typename Object>
Bytes stateOf (Object& object)
{
    MemoryStream stream;
    if (object.getState (&stream) != kResultOk)
        return {};
    const auto* p = reinterpret_cast<const uint8_t*> (stream.getData());
    return { p, p + stream.getSize() };
}

/** Calls set (stream) with these bytes. */
template <typename Set>
tresult withStream (const Bytes& bytes, Set&& set)
{
    MemoryStream stream (const_cast<uint8_t*> (bytes.data()), (TSize) bytes.size());
    return set (&stream);
}

template <typename Interface>
IPtr<Interface> create (IPluginFactory& factory, const TUID classId)
{
    Interface* object = nullptr;
    return factory.createInstance (classId, Interface::iid, reinterpret_cast<void**> (&object)) == kResultOk ? owned (object) : nullptr;
}

//==============================================================================
/** Steinberg::Timer, called by whoever calls tick() on the main thread. */
class TickTimer final : public Timer
{
public:
    using Clock = std::chrono::steady_clock;

    static void install()
    {
        InjectCreateTimerFunction ([] (ITimerCallback* callback, uint32 milliseconds) -> Timer* { return new TickTimer (callback, milliseconds); });
    }
    static void tick()
    {
        const auto now = Clock::now();
        const auto due = all(); // a callback may add or stop timers
        for (auto* timer : due)
            if (std::find (all().begin(), all().end(), timer) != all().end() && now >= timer->next)
            {
                timer->next = now + timer->interval;
                timer->callback->onTimer (timer);
            }
    }

    TickTimer (ITimerCallback* c, uint32 milliseconds) : callback (c), interval (milliseconds), next (Clock::now() + interval) { all().push_back (this); }
    ~TickTimer() override { stop(); }
    void stop() override { all().erase (std::remove (all().begin(), all().end(), this), all().end()); }

private:
    static std::vector<TickTimer*>& all()
    {
        static std::vector<TickTimer*> timers;
        return timers;
    }
    ITimerCallback* callback;
    std::chrono::milliseconds interval;
    Clock::time_point next;
};
} // namespace wclap_vst3
