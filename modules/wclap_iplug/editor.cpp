// The editor of an iPlug2 plugin in the page: the plugin itself, without sound, with IGraphicsWeb. See docs/iplug2.md.
// page/webclap-iplug.js loads this module and calls the exported functions.

#include "IPlug_include_in_plug_hdr.h"
#include "IGraphicsWeb.h"
#include "frames.h"

#include <emscripten.h>

#include <algorithm>
#include <cstdio>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <sys/stat.h>
#include <unistd.h>

namespace wclap_iplug
{
namespace
{
using namespace iplug;
using igraphics::IGraphicsWeb;
namespace protocol = juce::webclap::protocol;

protocol::SentValues sentValues;

void send (const protocol::Writer& w)
{
    sentValues.sending (w.bytes);
    EM_ASM ({ Module["toHost"] (HEAPU8.slice ($0, $0 + $1)) }, w.bytes.data(), w.bytes.size());
}

struct Link final : WebClapLink
{
    void gesture (int index, bool started)
    {
        protocol::Writer w (protocol::gesture);
        w.u32 ((uint32_t) index);
        w.u8 (started);
        send (w);
    }
    void beginGesture (int index) override { gesture (index, true); }
    void endGesture (int index) override { gesture (index, false); }
    void valueFromEditor (int index, double normalized) override
    {
        protocol::Writer w (protocol::param);
        w.u32 ((uint32_t) index);
        w.f64 (normalized);
        send (w);
    }
    void messageFromEditor (int msgTag, int ctrlTag, int size, const void* data) override
    {
        protocol::Writer w (frames::message);
        w.put (&msgTag, 4);
        w.put (&ctrlTag, 4);
        w.put (data, (size_t) size);
        send (w);
    }
    void midiFromEditor (const IMidiMsg& msg) override
    {
        protocol::Writer w (protocol::midi);
        w.u8 (msg.mStatus);
        w.u8 (msg.mData1);
        w.u8 (msg.mData2);
        send (w);
    }
    bool resize (int width, int height) override
    {
        protocol::Writer w (protocol::resize);
        w.u32 ((uint32_t) width);
        w.u32 ((uint32_t) height);
        if (isOpen) // while it opens it only says what the host knows
            send (w);
        return true;
    }

    bool isOpen = false;
};

Link link;
std::unique_ptr<IPlugWebClap> plugin;

bool read (const std::string& path, std::vector<uint8_t>& contents)
{
    auto* f = std::fopen (path.c_str(), "rb");
    if (f == nullptr)
        return false;
    std::fseek (f, 0, SEEK_END);
    contents.resize ((size_t) std::ftell (f));
    std::fseek (f, 0, SEEK_SET);
    contents.resize (std::fread (contents.data(), 1, contents.size(), f));
    std::fclose (f);
    return true;
}

/** The module's files come right before each snapshot, all of them: what it has forgotten goes here, too. */
std::set<std::string> filesHere, filesFromModule;

void write (const std::string& path, const uint8_t* data, size_t size)
{
    for (auto slash = path.find ('/', 1); slash != std::string::npos; slash = path.find ('/', slash + 1))
        mkdir (path.substr (0, slash).c_str(), 0777);
    if (auto* f = std::fopen (path.c_str(), "wb"))
    {
        std::fwrite (data, 1, size, f);
        std::fclose (f);
        filesHere.insert (path);
    }
}

void forgetOldFiles()
{
    for (const auto& path : filesHere)
        if (filesFromModule.count (path) == 0)
            unlink (path.c_str());
    filesHere = std::exchange (filesFromModule, {});
}

//==============================================================================
/** Files the user has chosen or dropped, until the last of them is here. */
struct Chosen
{
    std::string name;
    std::vector<uint8_t> contents;
};
std::vector<Chosen> chosen;

/** Writes them into a folder where none of them replaces another file of its name, and sends them to the module. */
std::vector<std::string> keepChosen (std::string& folder)
{
    const auto differs = [] (const std::string& path, const Chosen& file)
    {
        std::vector<uint8_t> before;
        return read (path, before) && before != file.contents;
    };
    folder = IPlugWebClap::kFileFolder;
    for (int number = 2; std::any_of (chosen.begin(), chosen.end(), [&] (const Chosen& f) { return differs (folder + f.name, f); }); ++number)
        folder = IPlugWebClap::kFileFolder + std::to_string (number) + "/";

    std::vector<std::string> paths;
    for (const auto& file : chosen)
    {
        paths.push_back (folder + file.name);
        write (paths.back(), file.contents.data(), file.contents.size());
        send (frames::makeFile (paths.back(), file.contents.data(), file.contents.size()));
    }
    chosen.clear();
    return paths;
}

void open()
{
    plugin->OpenWindow (nullptr);
    link.isOpen = true;
    EM_ASM ({ Module["uiCreated"]() });
}
} // namespace

extern "C"
{
EMSCRIPTEN_KEEPALIVE void wclap_iplug_start()
{
    protocol::Writer w (protocol::hello);
    w.u32 (protocol::version);
    send (w);
}

EMSCRIPTEN_KEEPALIVE void wclap_iplug_receive (const uint8_t* data, size_t size)
{
    protocol::Reader r (data, size);
    const auto type = r.get<uint8_t>(), flags = r.get<uint8_t>();
    const auto number = r.get<uint16_t>();
    if (! r.ok)
        return;

    if (type == frames::file)
    {
        if (std::string path; frames::readFile (r, path))
        {
            write (path, r.p, (size_t) (r.end - r.p));
            filesFromModule.insert (path);
        }
        return;
    }
    if (type == protocol::snapshot)
    {
        forgetOldFiles();
        const auto isNew = plugin == nullptr;
        if (isNew)
        {
            plugin.reset (MakePlug (InstanceInfo { &link }));
            plugin->SetHost ("www", 0);
        }
        std::vector<std::pair<int, double>> values;
        for (auto count = r.get<uint32_t>(); count > 0 && r.ok; --count)
        {
            const auto index = (int) r.get<uint32_t>();
            values.emplace_back (index, r.get<double>());
        }
        const auto stateSize = r.get<uint32_t>();
        if (! r.ok || ! r.has (stateSize))
            return;
        IByteChunk chunk;
        chunk.PutBytes (r.p, (int) stateSize);
        try
        {
            plugin->UnserializeState (chunk, 0);
        }
        catch (const std::exception& e)
        {
            std::fprintf (stderr, "state: %s\n", e.what());
        }
        for (const auto& [index, value] : values)
            if (index < plugin->NParams() && std::abs (plugin->GetParam (index)->GetNormalized() - value) > 1e-9)
            {
                plugin->GetParam (index)->SetNormalized (value);
                plugin->OnParamChange (index, kPresetRecall);
            }
        isNew ? open() : plugin->OnRestoreState();
        send (protocol::Writer (protocol::read, 0, number));
        return;
    }
    if (plugin == nullptr)
        return;

    switch (type)
    {
        case protocol::param:
        {
            const auto index = (int) r.get<uint32_t>();
            const auto value = r.get<double>();
            if (! r.ok || index < 0 || index >= plugin->NParams() || sentValues.isOutdated (flags, (uint32_t) index))
                break;
            plugin->GetParam (index)->SetNormalized (value);
            plugin->OnParamChange (index, kHost);
            plugin->SendParameterValueFromDelegate (index, value, true);
            break;
        }
        case frames::controlValue:
        {
            const auto ctrlTag = r.get<int32_t>();
            const auto value = r.get<double>();
            if (r.ok)
                plugin->SendControlValueFromDelegate (ctrlTag, value);
            break;
        }
        case frames::controlMessage:
        case frames::message:
        {
            const auto first = r.get<int32_t>(), second = type == frames::controlMessage ? r.get<int32_t>() : 0;
            if (! r.ok)
                break;
            std::vector<uint8_t> copy (r.p, r.end); // aligned
            copy.push_back (0); // plugins send texts without their end
            type == frames::controlMessage ? plugin->SendControlMsgFromDelegate (first, second, (int) copy.size() - 1, copy.data())
                                           : plugin->SendArbitraryMsgFromDelegate (first, (int) copy.size() - 1, copy.data());
            break;
        }
        default:
            break;
    }
}

/** draw is false while the page is hidden. */
EMSCRIPTEN_KEEPALIVE void wclap_iplug_frame (bool draw)
{
    if (plugin == nullptr)
        return;
    WebClapAccess { *plugin }.idle();
    if (draw && IGraphicsWeb::current != nullptr)
        IGraphicsWeb::current->frame();
}

EMSCRIPTEN_KEEPALIVE void wclap_iplug_resized (int width, int height)
{
    if (auto* g = IGraphicsWeb::current)
        g->pageResized (width, height);
}

/** mods: 1 left, 2 right, 4 shift, 8 control or command, 16 alt */
EMSCRIPTEN_KEEPALIVE void wclap_iplug_pointer (int type, float x, float y, int mods, int touch)
{
    if (auto* g = IGraphicsWeb::current)
        g->pointer ((IGraphicsWeb::Pointer) type, x, y, (mods & 1) != 0, (mods & 2) != 0, (mods & 4) != 0, (mods & 8) != 0, (mods & 16) != 0, (igraphics::ITouchID) touch);
}

EMSCRIPTEN_KEEPALIVE void wclap_iplug_wheel (float x, float y, int mods, float notches)
{
    if (auto* g = IGraphicsWeb::current)
        g->wheel (x, y, (mods & 4) != 0, (mods & 8) != 0, (mods & 16) != 0, notches);
}

EMSCRIPTEN_KEEPALIVE bool wclap_iplug_key (bool isDown, const char* text, int code, int mods)
{
    auto* g = IGraphicsWeb::current;
    return g != nullptr && g->key (isDown, text, code, (mods & 4) != 0, (mods & 8) != 0, (mods & 16) != 0);
}

EMSCRIPTEN_KEEPALIVE void wclap_iplug_paste (const char* text)
{
    if (auto* g = IGraphicsWeb::current)
        g->paste (text);
}

EMSCRIPTEN_KEEPALIVE void wclap_iplug_file (const char* name, const uint8_t* data, size_t size)
{
    // iPlug2 compares extensions as they are
    std::string text = name;
    if (const auto dot = text.rfind ('.'); dot != std::string::npos)
        std::transform (text.begin() + (std::ptrdiff_t) dot, text.end(), text.begin() + (std::ptrdiff_t) dot, [] (unsigned char c) { return c < 128 ? (char) std::tolower (c) : (char) c; });
    chosen.push_back ({ std::move (text), { data, data + size } });
}

/** After the last file. Without one the dialog was cancelled. */
EMSCRIPTEN_KEEPALIVE void wclap_iplug_files_done (bool dropped, float x, float y)
{
    auto* g = IGraphicsWeb::current;
    if (g == nullptr)
        return;
    std::string folder;
    const auto paths = chosen.empty() ? std::vector<std::string>() : keepChosen (folder);
    dropped ? g->dropped (paths, x, y) : g->filesChosen (paths, folder);
}

EMSCRIPTEN_KEEPALIVE void wclap_iplug_message_closed (int result)
{
    if (auto* g = IGraphicsWeb::current)
        g->messageBoxClosed (result);
}
}
} // namespace wclap_iplug
