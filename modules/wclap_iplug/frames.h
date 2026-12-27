// The frames of iPlug2 ports beside those of protocol.h. `param` has 0..1, `snapshot` ends with the plugin's own state.
#pragma once

#include "../wclap_juce/protocol.h"

#include <string>

namespace wclap_iplug::frames
{
namespace protocol = juce::webclap::protocol;

enum Type : uint8_t
{
    message        = protocol::firstPluginType, // to the module: i32 msgTag, i32 ctrlTag, data (SendArbitraryMsgFromUI)
                                                // to the page: i32 msgTag, data (SendArbitraryMsgFromDelegate)
    controlMessage,                             // to the page: i32 ctrlTag, i32 msgTag, data (SendControlMsgFromDelegate)
    controlValue,                               // to the page: i32 ctrlTag, f64 value (SendControlValueFromDelegate)
    file                                        // both ways: u32 length of the path, the path, the contents
};

inline protocol::Writer makeFile (const std::string& path, const void* data, size_t size)
{
    protocol::Writer w (file);
    w.u32 ((uint32_t) path.size());
    w.put (path.data(), path.size());
    w.put (data, size);
    return w;
}

/** Afterwards the reader is at the contents. */
inline bool readFile (protocol::Reader& r, std::string& path)
{
    const auto length = r.get<uint32_t>();
    if (! r.ok || ! r.has (length))
        return false;
    path.assign (reinterpret_cast<const char*> (r.p), length);
    r.p += length;
    return true;
}
} // namespace wclap_iplug::frames
