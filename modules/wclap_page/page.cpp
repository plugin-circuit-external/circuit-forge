/*
    wclap_page: an interface for plugins that have none, as a page in the bundle (index.html).

    Works with any CLAP plugin, whatever it is made with: circuit_forge_page() renames the plugin's own clap_entry, and this file
    puts a layer around every plugin of its factory. The layer adds clap.gui and clap.webview, passes everything else through,
    and sees the events and the sound of each block on their way. It saves the parameters of a plugin that has no state.

    Extension functions get the layer's clap_plugin_t. It is a copy of the plugin's own with the same plugin_data, which is all
    that they may look at. Plugins that compare the pointer itself don't work with this.

    Threads: the page asks about 30 times a second and gets what has changed, on the main thread. So there are no timers, and
    nothing happens while no page is open. The audio thread takes no lock and allocates nothing.

    Messages, little endian, the first byte is the type.
        to the plugin   hello | poll | begin u32 id | set u32 id, f64 value | end u32 id | type u32 id, text
                        | note u8 key, u8 velocity (0 ends it)
        to the page     about JSON | values (u32 id, f64 value, u8 length, text)*
                        | sound f32 rate, u16 levels, (f32 in, f32 out)*, i16 (left, right, input)*
                        | events (u8 isOutput, 3 bytes of MIDI)*
*/

#undef clap_entry
#define clap_entry circuit_forge_wrapped_entry
#include <clap/clap.h>
#undef clap_entry
#include <clap/ext/draft/webview.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bitset>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace
{
enum ToPlugin : uint8_t { hello = 1, poll, begin, set, end, type, note, loaded }; // loaded: from a state, not from the page
enum ToPage : uint8_t { about = 1, values, sound, events };

template <typename T, uint32_t size>
struct Ring
{
    bool push (const T& item)
    {
        const auto w = written.load (std::memory_order_relaxed);
        if (w - read.load (std::memory_order_acquire) == size)
            return false;
        items[w % size] = item;
        written.store (w + 1, std::memory_order_release);
        return true;
    }

    bool pop (T& item)
    {
        const auto r = read.load (std::memory_order_relaxed);
        if (r == written.load (std::memory_order_acquire))
            return false;
        item = items[r % size];
        read.store (r + 1, std::memory_order_release);
        return true;
    }

    /** For the thread that pushes. */
    uint32_t numFree() const { return size - (written.load (std::memory_order_relaxed) - read.load (std::memory_order_acquire)); }

    std::array<T, size> items {};
    std::atomic<uint32_t> written { 0 }, read { 0 };
};

struct Edit
{
    uint8_t what;
    clap_id id; // or the key
    double value;
};

struct Level { float in, out; };
struct Midi { uint8_t isOutput, bytes[3]; };

union Event
{
    clap_event_header_t header;
    clap_event_param_value_t value;
    clap_event_param_gesture_t gesture;
    clap_event_note_t note;
    clap_event_midi_t midi;
};

struct Choice { double value; std::string text; };

struct Param
{
    clap_param_info_t info {};
    std::string name, group;
    std::vector<Choice> choices;
    double sent = 0.0, loadedValue = 0.0;
    double late = 0.0; // the last value that found the queue full
    bool isLate = false;
    bool isAwaited = false; // the page has set it and wants to know what became of that
    uint32_t editedAt = 0;
    std::string sentText;
};

void append (std::vector<uint8_t>& bytes, const void* data, size_t size)
{
    const auto* p = static_cast<const uint8_t*> (data);
    bytes.insert (bytes.end(), p, p + size);
}

template <typename T>
void append (std::vector<uint8_t>& bytes, T value) { append (bytes, &value, sizeof (value)); }

std::string quoted (const char* text)
{
    std::string result = "\"";
    for (; text != nullptr && *text != 0; ++text)
    {
        if (const auto c = (unsigned char) *text; c < 0x20 || c == '"' || c == '\\')
        {
            char escape[8];
            std::snprintf (escape, sizeof (escape), "\\u%04x", c);
            result += escape;
        }
        else
            result += *text;
    }
    return result + "\"";
}

std::string number (double value)
{
    char text[40];
    std::snprintf (text, sizeof (text), "%.17g", std::isfinite (value) ? value : 0.0);
    return text;
}

struct Layer
{
    static constexpr uint32_t soundSize = 2048, blockEvents = 512, manyParams = 16; // samples of a picture, edits of a block

    clap_plugin_t plugin {}; // first: the host's pointer is ours
    const clap_plugin_t* inner = nullptr;
    const clap_host_t* host = nullptr;
    const clap_plugin_params_t* params = nullptr;
    clap_plugin_params_t ownParams {};
    const clap_host_params_t* hostParams = nullptr;
    const clap_host_webview_t* hostWebview = nullptr;

    std::vector<Param> list;
    bool keepsOwn = false; // beside plugins without an editor, one that has its own: everything only passes through
    bool hasAudioIn = false, hasAudioOut = false, hasNotesIn = false, hasNotesOut = false, onlyMidi = false;
    uint32_t width = 640, height = 400;
    std::bitset<128> keys;
    std::vector<clap_id> held;

    static constexpr uint32_t reserved = 256; // of the queue, for beginnings and ends
    Ring<Edit, 1024> edits;
    Ring<Edit, 512> notes; // apart: only process() takes them, many plugins ignore notes in a flush
    Ring<Level, 512> levels;
    Ring<Midi, 512> midi;
    std::array<std::array<std::atomic<float>, soundSize>, 3> picture {}; // left, right, input
    std::atomic<uint32_t> pictureAt { 0 };
    std::atomic<int> watched { 0 }; // samples until the audio thread stops drawing for a page that doesn't ask any more
    std::atomic<float> rate { 48000.0f };
    uint32_t pictureSent = 0;
    std::atomic<uint32_t> applied { 0 }; // how many edits the plugin has had
    uint32_t loadedUntil = 0;

    // audio thread, or the main thread while that doesn't run
    std::array<Event, blockEvents> own {};
    uint32_t numOwn = 0;
    const clap_input_events_t* hostEvents = nullptr;
    const clap_output_events_t* hostOut = nullptr;
    Level level {};
    int levelSamples = 0;

    static Layer& self (const clap_plugin_t* p) { return *reinterpret_cast<Layer*> (const_cast<clap_plugin_t*> (p)); }

    //==============================================================================
    /** The page's edits as events: to the plugin before the host's own, and those of parameters to the host, too. */
    void takeEdits (const clap_output_events_t* out, bool withNotes)
    {
        numOwn = 0;
        for (Edit edit; numOwn < own.size() && (edits.pop (edit) || (withNotes && notes.pop (edit)));)
        {
            auto& e = own[numOwn++];
            e = {};
            if (edit.what == note)
            {
                const auto isOn = edit.value > 0.0;
                if (onlyMidi)
                {
                    e.midi.header = { sizeof (e.midi), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_MIDI, CLAP_EVENT_IS_LIVE };
                    e.midi.data[0] = isOn ? 0x90 : 0x80;
                    e.midi.data[1] = (uint8_t) edit.id;
                    e.midi.data[2] = (uint8_t) std::lround (edit.value * 127.0);
                    continue;
                }
                e.note.header = { sizeof (e.note), 0, CLAP_CORE_EVENT_SPACE_ID, (uint16_t) (isOn ? CLAP_EVENT_NOTE_ON : CLAP_EVENT_NOTE_OFF), CLAP_EVENT_IS_LIVE };
                e.note.note_id = -1;
                e.note.key = (int16_t) edit.id;
                e.note.velocity = edit.value;
                continue;
            }
            if (edit.what == set || edit.what == loaded)
            {
                e.value.header = { sizeof (e.value), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, CLAP_EVENT_IS_LIVE };
                e.value.param_id = edit.id;
                e.value.note_id = -1;
                e.value.port_index = e.value.channel = e.value.key = -1;
                e.value.value = edit.value;
            }
            else
            {
                const auto kind = edit.what == begin ? CLAP_EVENT_PARAM_GESTURE_BEGIN : CLAP_EVENT_PARAM_GESTURE_END;
                e.gesture.header = { sizeof (e.gesture), 0, CLAP_CORE_EVENT_SPACE_ID, (uint16_t) kind, CLAP_EVENT_IS_LIVE };
                e.gesture.param_id = edit.id;
            }
            if (out != nullptr && edit.what != loaded)
                out->try_push (out, &e.header);
        }
    }

    clap_input_events_t merged { this,
        [] (const clap_input_events_t* list)
        {
            const auto& s = *static_cast<const Layer*> (list->ctx);
            return s.numOwn + (s.hostEvents != nullptr ? s.hostEvents->size (s.hostEvents) : 0);
        },
        [] (const clap_input_events_t* list, uint32_t index) -> const clap_event_header_t*
        {
            const auto& s = *static_cast<const Layer*> (list->ctx);
            return index < s.numOwn ? &s.own[index].header : s.hostEvents->get (s.hostEvents, index - s.numOwn);
        } };

    clap_output_events_t watchedOut { this, [] (const clap_output_events_t* list, const clap_event_header_t* event)
        {
            auto& s = *static_cast<Layer*> (list->ctx);
            s.see (*event, true);
            return s.hostOut->try_push (s.hostOut, event);
        } };

    void see (const clap_event_header_t& event, bool isOutput)
    {
        if (event.space_id != CLAP_CORE_EVENT_SPACE_ID)
            return;
        if (event.type == CLAP_EVENT_MIDI)
        {
            const auto& m = reinterpret_cast<const clap_event_midi_t&> (event);
            if (m.data[0] >= 0x80 && m.data[0] < 0xf0)
                midi.push ({ isOutput, { m.data[0], m.data[1], m.data[2] } });
        }
        else if (event.type == CLAP_EVENT_NOTE_ON || event.type == CLAP_EVENT_NOTE_OFF)
        {
            const auto& n = reinterpret_cast<const clap_event_note_t&> (event);
            if (n.key < 0 || n.key > 127)
                return;
            const auto isOn = event.type == CLAP_EVENT_NOTE_ON;
            const auto channel = (uint8_t) std::max<int> (0, n.channel & 15);
            midi.push ({ isOutput, { (uint8_t) ((isOn ? 0x90 : 0x80) | channel), (uint8_t) n.key, (uint8_t) std::clamp (std::lround (n.velocity * 127.0), isOn ? 1l : 0l, 127l) } });
        }
    }

    static const clap_audio_buffer_t* sounding (const clap_audio_buffer_t* buffers, uint32_t count)
    {
        return count > 0 && buffers[0].channel_count > 0 && (buffers[0].data32 != nullptr || buffers[0].data64 != nullptr) ? buffers : nullptr;
    }

    static float sample (const clap_audio_buffer_t* buffer, uint32_t channel, uint32_t i)
    {
        if (buffer == nullptr)
            return 0.0f;
        channel = std::min (channel, buffer->channel_count - 1);
        const auto x = buffer->data32 != nullptr ? buffer->data32[channel][i] : (float) buffer->data64[channel][i];
        return std::isfinite (x) ? x : 0.0f;
    }

    /** Before the plugin runs, which may write over its input. */
    void drawInput (const clap_process_t& p)
    {
        const auto* in = sounding (p.audio_inputs, p.audio_inputs_count);
        const auto at = pictureAt.load (std::memory_order_relaxed);
        for (uint32_t i = p.frames_count > soundSize ? p.frames_count - soundSize : 0; i < p.frames_count; ++i)
            picture[2][(at + i) % soundSize].store (0.5f * (sample (in, 0, i) + sample (in, 1, i)), std::memory_order_relaxed);
    }

    void drawOutput (const clap_process_t& p)
    {
        const auto* out = sounding (p.audio_outputs, p.audio_outputs_count);
        const auto at = pictureAt.load (std::memory_order_relaxed);
        const auto perLevel = std::max (1, (int) (rate.load (std::memory_order_relaxed) * 0.01f));
        for (uint32_t i = 0; i < p.frames_count; ++i)
        {
            const auto slot = (at + i) % soundSize;
            const auto left = sample (out, 0, i), right = sample (out, 1, i);
            picture[0][slot].store (left, std::memory_order_relaxed);
            picture[1][slot].store (right, std::memory_order_relaxed);
            level.out = std::max ({ level.out, std::abs (left), std::abs (right) });
            if (p.frames_count <= soundSize)
                level.in = std::max (level.in, std::abs (picture[2][slot].load (std::memory_order_relaxed)));
            if (++levelSamples >= perLevel)
            {
                levels.push (level);
                level = {};
                levelSamples = 0;
            }
        }
        pictureAt.store (at + p.frames_count, std::memory_order_release);
    }

    clap_process_status process (const clap_process_t& given)
    {
        if (keepsOwn)
            return inner->process (inner, &given);
        takeEdits (given.out_events, true);
        const auto status = processRest (given);
        applied.store (edits.read.load (std::memory_order_relaxed), std::memory_order_release);
        return status;
    }

    clap_process_status processRest (const clap_process_t& given)
    {
        const auto isWatched = watched.load (std::memory_order_relaxed) > 0;
        if (numOwn == 0 && ! isWatched)
            return inner->process (inner, &given);

        auto p = given;
        hostEvents = given.in_events;
        hostOut = given.out_events;
        if (numOwn > 0)
            p.in_events = &merged;
        if (! isWatched)
            return inner->process (inner, &p);

        watched.fetch_sub ((int) p.frames_count, std::memory_order_relaxed);
        if (p.in_events != nullptr)
            for (uint32_t i = 0, n = p.in_events->size (p.in_events); i < n; ++i)
                if (const auto* event = p.in_events->get (p.in_events, i))
                    see (*event, false);
        if (hostOut != nullptr)
            p.out_events = &watchedOut;
        drawInput (p);
        const auto status = inner->process (inner, &p);
        drawOutput (p);
        return status;
    }

    //==============================================================================
    std::string textOf (clap_id id, double value) const
    {
        char text[128] {};
        if (! params->value_to_text (&plugin, id, value, text, sizeof (text)))
            std::snprintf (text, sizeof (text), "%.2f", value);
        text[sizeof (text) - 1] = 0;
        return text;
    }

    static bool startsAsNumber (const std::string& text)
    {
        const auto i = text.find_first_not_of (" +-.");
        return i != std::string::npos && text[i] >= '0' && text[i] <= '9';
    }

    /** Few values with names, such as the kind of a filter. JUCE plugins don't say which parameters are of that kind: their
        texts do, they stay the same over a whole part of the range. */
    void findChoices (Param& p) const
    {
        const auto& info = p.info;
        const auto range = info.max_value - info.min_value;
        const auto stepped = (info.flags & CLAP_PARAM_IS_STEPPED) != 0;
        if (! (range > 0.0) || (stepped && range > 255.0))
            return;

        const auto steps = stepped ? (int) std::lround (range) : 512;
        struct Part { int first, last; std::string text; };
        std::vector<Part> parts;
        for (int i = 0; i <= steps; ++i)
        {
            auto text = textOf (info.id, info.min_value + range * i / steps);
            if (parts.empty() || parts.back().text != text)
                parts.push_back ({ i, i, std::move (text) });
            parts.back().last = i;
            if (! stepped && parts.size() > 16)
                return;
        }

        const auto numbers = std::count_if (parts.begin(), parts.end(), [] (const auto& part) { return startsAsNumber (part.text); });
        if (parts.size() < 2 || (size_t) numbers == parts.size())
            return;
        if (! stepped) // "off" and then numbers is a range, one narrow part among wide ones isn't a choice
            for (const auto& part : parts)
                if ((part.last - part.first + 2) * 4 < steps / (int) parts.size())
                    return;

        for (size_t i = 0; i < parts.size(); ++i)
        {
            const auto at = i == 0 ? 0.0 : i + 1 == parts.size() ? (double) steps : stepped ? parts[i].first : 0.5 * (parts[i].first + parts[i].last);
            p.choices.push_back ({ info.min_value + range * at / steps, parts[i].text });
        }
    }

    bool init()
    {
        if (! inner->init (inner))
            return false;
        plugin.plugin_data = inner->plugin_data; // some set it only now
#if CIRCUIT_FORGE_PAGE_FOR_SOME
        keepsOwn = inner->get_extension (inner, CLAP_EXT_WEBVIEW) != nullptr;
        if (keepsOwn)
            return true;
#endif
        hostParams = static_cast<const clap_host_params_t*> (host->get_extension (host, CLAP_EXT_PARAMS));
        hostWebview = static_cast<const clap_host_webview_t*> (host->get_extension (host, CLAP_EXT_WEBVIEW));
        params = static_cast<const clap_plugin_params_t*> (inner->get_extension (inner, CLAP_EXT_PARAMS));
        if (params != nullptr)
        {
            ownParams = *params;
            ownParams.flush = [] (const clap_plugin_t* p, const clap_input_events_t* in, const clap_output_events_t* out)
            {
                auto& s = self (p);
                s.takeEdits (out, false);
                s.hostEvents = in;
                s.params->flush (p, &s.merged, out);
                s.applied.store (s.edits.read.load (std::memory_order_relaxed), std::memory_order_release);
            };
            ownParams.get_value = [] (const clap_plugin_t* p, clap_id id, double* value) { return self (p).getValue (id, value); };
        }

        if (const auto* ports = static_cast<const clap_plugin_audio_ports_t*> (inner->get_extension (inner, CLAP_EXT_AUDIO_PORTS)))
        {
            hasAudioIn = ports->count (inner, true) > 0;
            hasAudioOut = ports->count (inner, false) > 0;
        }
        if (const auto* ports = static_cast<const clap_plugin_note_ports_t*> (inner->get_extension (inner, CLAP_EXT_NOTE_PORTS)))
        {
            clap_note_port_info_t info {};
            hasNotesIn = ports->count (inner, true) > 0;
            onlyMidi = hasNotesIn && ports->get (inner, 0, true, &info) && (info.supported_dialects & CLAP_NOTE_DIALECT_CLAP) == 0;
            hasNotesOut = ports->count (inner, false) > 0;
        }
        readParams();
        chooseSize();
        return true;
    }

    void readParams()
    {
        const auto before = std::move (list);
        list.clear();
        for (uint32_t i = 0, n = params != nullptr ? params->count (&plugin) : 0; i < n; ++i)
        {
            Param p;
            if (params->get_info (&plugin, i, &p.info) && (p.info.flags & CLAP_PARAM_IS_HIDDEN) == 0)
            {
                p.name = p.info.name;
                for (const auto& old : before)
                    if (old.info.id == p.info.id)
                        p.loadedValue = old.loadedValue;
                list.push_back (std::move (p));
            }
        }
        // The factory programs are what one looks for first (JUCE_WEBCLAP_PROGRAMS puts them last)
        std::stable_partition (list.begin(), list.end(), [] (const auto& p) { return p.name == "Program" && (p.info.flags & CLAP_PARAM_IS_ENUM) != 0; });
        if (list.size() > manyParams)
            findGroups();
    }

    static std::string groupOf (const char* module, bool withoutLast)
    {
        std::string path (module);
        while (! path.empty() && path.back() == '/')
            path.pop_back();
        path.erase (0, path.find_first_not_of ('/'));
        if (withoutLast)
            path.resize (path.find ('/') == std::string::npos ? 0 : path.rfind ('/'));
        for (size_t at; (at = path.find ('/')) != std::string::npos;)
            path.replace (at, 1, ", ");
        return path;
    }

    /** The plugin's own groups, or neighbours whose names begin with the same word, "VCF Freq", "VCF Reso", or end in the same
        number, "Freq 1", "Decay 1", "Pan 1". */
    void findGroups()
    {
        if (std::any_of (list.begin(), list.end(), [] (const auto& p) { return p.info.module[0] != 0; }))
        {
            // DPF puts each parameter's own symbol at the end
            auto alone = true;
            for (size_t i = 1; i < list.size() && alone; ++i)
                for (size_t k = 0; k < i && alone; ++k)
                    alone = list[i].info.module[0] == 0 || std::strcmp (list[i].info.module, list[k].info.module) != 0;
            for (auto& p : list)
                p.group = groupOf (p.info.module, alone);
            for (auto from = list.begin(); from != list.end();)
                from = std::stable_partition (from, list.end(), [group = from->group] (const auto& p) { return p.group == group; });
            return;
        }

        const auto firstWord = [] (const std::string& name)
        {
            const auto length = name.find (' ');
            return length == std::string::npos || length < 2 || name.find_first_not_of (' ', length) == std::string::npos ? std::string() : name.substr (0, length);
        };
        const auto lastNumber = [] (const std::string& name)
        {
            const auto space = name.find_last_of (' ');
            return space == std::string::npos || space == 0 || space + 1 == name.size() || name.find_first_not_of ("0123456789", space + 1) != std::string::npos
                     ? std::string() : name.substr (space + 1);
        };
        for (size_t i = 0; i < list.size();)
        {
            const auto numbered = lastNumber (list[i].name);
            auto end = i + 1;
            while (end < list.size() && ! numbered.empty() && lastNumber (list[end].name) == numbered)
                ++end;
            if (end - i > 2)
            {
                for (; i < end; ++i)
                {
                    list[i].group = numbered;
                    list[i].name.erase (list[i].name.find_last_of (' '));
                }
                continue;
            }
            const auto word = firstWord (list[i].name);
            auto next = i + 1;
            while (next < list.size() && ! word.empty() && firstWord (list[next].name) == word)
                ++next;
            for (auto k = i; k < next && next - i > 1; ++k)
            {
                list[k].group = word;
                list[k].name.erase (0, list[k].name.find_first_not_of (' ', word.size()));
            }
            i = next;
        }
    }

    //==============================================================================
    // A plugin without a state of its own: the values of its parameters are one

    /** What a state has brought counts from then on, also before the audio thread has passed it to the plugin. */
    bool getValue (clap_id id, double* value) const
    {
        if ((int32_t) (applied.load (std::memory_order_acquire) - loadedUntil) < 0)
            for (const auto& p : list)
                if (p.info.id == id)
                    return *value = p.loadedValue, true;
        return params->get_value (&plugin, id, value);
    }

    static constexpr uint32_t stateMagic = 0x31504643; // "CFP1", then u32 count, (u32 id, f64 value)*

    bool saveState (const clap_ostream_t& stream) const
    {
        std::vector<uint8_t> bytes;
        append (bytes, stateMagic);
        append (bytes, (uint32_t) list.size());
        for (const auto& p : list)
        {
            double value = 0.0;
            if (! getValue (p.info.id, &value))
                return false;
            append (bytes, (uint32_t) p.info.id);
            append (bytes, value);
        }
        for (size_t at = 0; at < bytes.size();)
        {
            const auto written = stream.write (&stream, bytes.data() + at, bytes.size() - at);
            if (written <= 0)
                return false;
            at += (size_t) written;
        }
        return true;
    }

    bool loadState (const clap_istream_t& stream)
    {
        std::vector<uint8_t> bytes;
        uint8_t part[512];
        for (;;)
        {
            const auto length = stream.read (&stream, part, sizeof (part));
            if (length < 0 || bytes.size() > 65536)
                return false;
            if (length == 0)
                break;
            append (bytes, part, (size_t) length);
        }
        uint32_t head[2] {};
        if (bytes.size() < sizeof (head))
            return false;
        std::memcpy (head, bytes.data(), sizeof (head));
        const auto rest = bytes.size() - sizeof (head);
        if (head[0] != stateMagic || rest % 12 != 0 || rest / 12 != head[1] || edits.numFree() < list.size())
            return false;
        for (auto& p : list) // one that the state doesn't know gets its default
        {
            p.loadedValue = p.info.default_value;
            p.isLate = false;
        }
        for (size_t at = sizeof (head); at < bytes.size(); at += 12)
        {
            uint32_t id = 0;
            double value = 0.0;
            std::memcpy (&id, bytes.data() + at, sizeof (id));
            std::memcpy (&value, bytes.data() + at + 4, sizeof (value));
            for (auto& p : list)
                if (p.info.id == id && std::isfinite (value))
                    p.loadedValue = std::clamp (value, p.info.min_value, p.info.max_value);
        }
        for (const auto& p : list)
            edits.push ({ loaded, p.info.id, p.loadedValue });
        loadedUntil = edits.written.load (std::memory_order_relaxed);
        if (hostParams != nullptr)
        {
            hostParams->rescan (host, CLAP_PARAM_RESCAN_VALUES);
            hostParams->request_flush (host);
        }
        return true;
    }

    bool is (const char* feature) const
    {
        for (auto* const* f = plugin.desc->features; f != nullptr && *f != nullptr; ++f)
            if (std::strcmp (*f, feature) == 0)
                return true;
        return false;
    }

    /** The page lays itself out for the size it gets: this is the one it starts with. The numbers belong to index.html. */
    void chooseSize()
    {
        const auto n = (uint32_t) list.size();
        const auto keyboard = is (CLAP_PLUGIN_FEATURE_INSTRUMENT) ? 84u : 0u;
        if (n <= 2)
            width = 480, height = 300;
        else if (n <= 6)
            width = std::max (440u, 60u + 100u * n), height = 400;
        else if (n <= manyParams)
            width = 640, height = 220 + 46 * ((n + 2) / 3);
        else
        {
            uint32_t rows = 0, gaps = 0;
            for (size_t i = 0, next = 0; i < list.size(); i = next, ++gaps)
            {
                while (next < list.size() && list[next].group == list[i].group)
                    ++next;
                rows += (uint32_t) (next - i + 3) / 4;
            }
            width = 880, height = std::min (760u, 204 + 40 * rows + 6 * gaps);
        }
        height += keyboard;
    }

    //==============================================================================
    void send (const std::vector<uint8_t>& bytes) const
    {
        if (hostWebview != nullptr)
            hostWebview->send (host, bytes.data(), (uint32_t) bytes.size());
    }

    void sendAbout()
    {
        readParams(); // names may have changed
        std::string json = "{\"name\":" + quoted (plugin.desc->name) + ",\"vendor\":" + quoted (plugin.desc->vendor) + ",\"features\":[";
        for (auto* const* f = plugin.desc->features; f != nullptr && *f != nullptr; ++f)
            json += (f == plugin.desc->features ? "" : ",") + quoted (*f);
        const auto flag = [] (bool b) { return b ? "true" : "false"; };
        json += std::string ("],\"audioIn\":") + flag (hasAudioIn) + ",\"audioOut\":" + flag (hasAudioOut) + ",\"notesIn\":" + flag (hasNotesIn)
              + ",\"notesOut\":" + flag (hasNotesOut) + ",\"params\":[";
        for (auto& p : list)
        {
            findChoices (p);
            json += (&p == list.data() ? "" : ",") + std::string ("{\"id\":") + std::to_string (p.info.id) + ",\"name\":" + quoted (p.name.c_str())
                  + ",\"group\":" + quoted (p.group.c_str()) + ",\"min\":" + number (p.info.min_value) + ",\"max\":" + number (p.info.max_value)
                  + ",\"default\":" + number (p.info.default_value) + ",\"stepped\":" + flag ((p.info.flags & CLAP_PARAM_IS_STEPPED) != 0)
                  + ",\"readonly\":" + flag ((p.info.flags & CLAP_PARAM_IS_READONLY) != 0) + ",\"choices\":[";
            for (auto& c : p.choices)
                json += (&c == p.choices.data() ? "[" : ",[") + number (c.value) + "," + quoted (c.text.c_str()) + "]";
            json += "]}";
        }
        json += "]}";
        std::vector<uint8_t> bytes { about };
        append (bytes, json.data(), json.size());
        send (bytes);
    }

    void sendValues (bool all)
    {
        std::vector<uint8_t> bytes { values };
        const auto isApplied = applied.load (std::memory_order_acquire); // before the values are read
        for (auto& p : list)
        {
            double value = 0.0;
            if (! getValue (p.info.id, &value))
                continue;
            // The text of one can depend on another, such as a time on "sync"
            auto text = textOf (p.info.id, value);
            text.resize (std::min<size_t> (text.size(), 255));
            // A plugin may refuse the page's value or put a trigger back at once: then nothing has changed, but the page is wrong
            const auto isAnswer = p.isAwaited && (int32_t) (isApplied - p.editedAt) >= 0;
            if (! all && ! isAnswer && value == p.sent && text == p.sentText)
                continue;
            if (isAnswer)
                p.isAwaited = false;
            append (bytes, (uint32_t) p.info.id);
            append (bytes, value);
            append (bytes, (uint8_t) text.size());
            append (bytes, text.data(), text.size());
            p.sent = value;
            p.sentText = std::move (text);
        }
        if (bytes.size() > 1)
            send (bytes);
    }

    void sendSound()
    {
        const auto at = pictureAt.load (std::memory_order_acquire);
        if (at == pictureSent)
            return;
        pictureSent = at;
        std::vector<uint8_t> bytes { sound };
        append (bytes, rate.load (std::memory_order_relaxed));
        const auto countAt = bytes.size();
        append (bytes, (uint16_t) 0);
        uint16_t count = 0;
        for (Level l; levels.pop (l); ++count)
            append (bytes, l);
        std::memcpy (bytes.data() + countAt, &count, sizeof (count));
        for (uint32_t i = 0; i < soundSize; ++i)
            for (const auto& channel : picture)
                append (bytes, (int16_t) std::lround (std::clamp (channel[(at + i) % soundSize].load (std::memory_order_relaxed), -1.0f, 1.0f) * 32767.0f));
        send (bytes);
    }

    void sendEvents()
    {
        std::vector<uint8_t> bytes { events };
        for (Midi m; midi.pop (m);)
            append (bytes, m);
        if (bytes.size() > 1)
            send (bytes);
    }

    void edit (uint8_t what, clap_id id, double value = 0.0)
    {
        edits.push ({ what, id, value });
        if (hostParams != nullptr)
            hostParams->request_flush (host); // while there is no sound
    }

    /** While nothing takes the edits, the queue fills up: then only a parameter's last value counts. */
    void setValue (Param& p, double value)
    {
        p.isLate = edits.numFree() <= reserved;
        p.late = value;
        if (! p.isLate)
            sendValue (p);
    }

    void sendValue (Param& p)
    {
        edit (set, p.info.id, p.late);
        p.isAwaited = true;
        p.editedAt = edits.written.load (std::memory_order_relaxed);
    }

    void sendLate (Param& p, uint32_t needed = reserved)
    {
        if (! p.isLate || edits.numFree() <= needed)
            return;
        p.isLate = false;
        sendValue (p);
    }

    void playNote (uint8_t key, uint8_t velocity)
    {
        if (velocity > 0 ? notes.numFree() <= keys.size() : ! keys[key]) // the rest is for the ends of all keys
            return;
        keys[key] = velocity > 0;
        notes.push ({ note, key, velocity / 127.0 });
    }

    Param* find (clap_id id)
    {
        const auto p = std::find_if (list.begin(), list.end(), [id] (const auto& param) { return param.info.id == id; });
        return p != list.end() && (p->info.flags & CLAP_PARAM_IS_READONLY) == 0 ? &*p : nullptr;
    }

    bool receive (const uint8_t* data, uint32_t size)
    {
        if (data == nullptr || size == 0)
            return false;
        const auto what = data[0];
        if (what == hello || what == poll)
        {
            watched.store ((int) rate.load (std::memory_order_relaxed), std::memory_order_relaxed); // a second
            if (what == hello)
            {
                letGo(); // a page that was reloaded can't end what it held
                for (Level l; levels.pop (l);) {} // what a page before this one has left
                for (Midi m; midi.pop (m);) {}
                sendAbout();
            }
            for (auto& p : list)
                sendLate (p);
            sendValues (what == hello);
            sendSound();
            sendEvents();
            return true;
        }
        if (what == note && size == 3 && data[1] < 128 && data[2] < 128)
        {
            playNote (data[1], data[2]);
            return true;
        }
        clap_id id = 0;
        if (size < 5)
            return false;
        std::memcpy (&id, data + 1, sizeof (id));
        auto* p = find (id);
        if (p == nullptr)
            return false;
        const auto isHeld = std::find (held.begin(), held.end(), id);
        double value = 0.0;
        if (what == begin && size == 5 && isHeld == held.end())
        {
            held.push_back (id);
            edit (begin, id);
        }
        else if (what == end && size == 5 && isHeld != held.end())
        {
            held.erase (isHeld);
            sendLate (*p, 1);
            edit (end, id);
        }
        else if (what == set && size == 13)
        {
            std::memcpy (&value, data + 5, sizeof (value));
            if (! std::isfinite (value))
                return false;
            setValue (*p, std::clamp (value, p->info.min_value, p->info.max_value));
        }
        else if (what == type && size > 5 && size < 200)
        {
            const std::string text (reinterpret_cast<const char*> (data) + 5, size - 5);
            if (! params->text_to_value (&plugin, id, text.c_str(), &value) || ! std::isfinite (value))
                return false;
            edit (begin, id);
            setValue (*p, std::clamp (value, p->info.min_value, p->info.max_value));
            sendLate (*p, 1);
            edit (end, id);
        }
        else
            return false;
        return true;
    }

    /** The page is gone: nothing it held may stay held. */
    void letGo()
    {
        for (const auto id : held)
        {
            if (auto* p = find (id))
                sendLate (*p, 1);
            edit (end, id);
        }
        held.clear();
        for (size_t key = 0; key < keys.size(); ++key)
            if (keys[key])
                playNote ((uint8_t) key, 0);
    }

    void close()
    {
        watched.store (0, std::memory_order_relaxed);
        letGo();
    }

    const void* extension (const char* id)
    {
        if (keepsOwn)
            return inner->get_extension (inner, id);
        if (std::strcmp (id, CLAP_EXT_GUI) == 0)
            return &gui;
        if (std::strcmp (id, CLAP_EXT_WEBVIEW) == 0)
            return &webview;
        if (std::strcmp (id, CLAP_EXT_PARAMS) == 0 && params != nullptr)
            return &ownParams;
        const auto* own = inner->get_extension (inner, id);
        return own == nullptr && params != nullptr && std::strcmp (id, CLAP_EXT_STATE) == 0 ? &state : own;
    }

    static bool isWebview (const char* api, bool isFloating) { return ! isFloating && api != nullptr && std::strcmp (api, CLAP_WINDOW_API_WEBVIEW) == 0; }

    static constexpr uint32_t minWidth = 360, minHeight = 260, maxSize = 4000;

    static const clap_plugin_state_t state;
    static const clap_plugin_webview_t webview;
    static const clap_plugin_gui_t gui;
};

const clap_plugin_state_t Layer::state {
    [] (const clap_plugin_t* p, const clap_ostream_t* stream) { return self (p).saveState (*stream); },
    [] (const clap_plugin_t* p, const clap_istream_t* stream) { return self (p).loadState (*stream); }
};

const clap_plugin_webview_t Layer::webview {
    [] (const clap_plugin_t*, char* uri, uint32_t capacity)
    {
        static constexpr char page[] = CIRCUIT_FORGE_PAGE;
        if (uri != nullptr && capacity > 0)
            std::snprintf (uri, capacity, "%s", page);
        return (int32_t) sizeof (page);
    },
    [] (const clap_plugin_t*, const char*, char*, uint32_t, const clap_ostream_t*) { return false; }, // the host serves the bundle
    [] (const clap_plugin_t* p, const void* data, uint32_t size) { return self (p).receive (static_cast<const uint8_t*> (data), size); }
};

const clap_plugin_gui_t Layer::gui {
    [] (const clap_plugin_t*, const char* api, bool isFloating) { return isWebview (api, isFloating); },
    [] (const clap_plugin_t*, const char** api, bool* isFloating)
    {
        *api = CLAP_WINDOW_API_WEBVIEW;
        *isFloating = false;
        return true;
    },
    [] (const clap_plugin_t*, const char* api, bool isFloating) { return isWebview (api, isFloating); },
    [] (const clap_plugin_t* p) { self (p).close(); },
    [] (const clap_plugin_t*, double) { return false; },
    [] (const clap_plugin_t* p, uint32_t* width, uint32_t* height)
    {
        *width = self (p).width;
        *height = self (p).height;
        return true;
    },
    [] (const clap_plugin_t*) { return true; },
    [] (const clap_plugin_t*, clap_gui_resize_hints_t* hints)
    {
        *hints = { true, true, false, 0, 0 };
        return true;
    },
    [] (const clap_plugin_t*, uint32_t* width, uint32_t* height)
    {
        *width = std::clamp (*width, minWidth, maxSize);
        *height = std::clamp (*height, minHeight, maxSize);
        return true;
    },
    [] (const clap_plugin_t* p, uint32_t width, uint32_t height)
    {
        if (width < minWidth || height < minHeight || width > maxSize || height > maxSize)
            return false;
        self (p).width = width;
        self (p).height = height;
        return true;
    },
    [] (const clap_plugin_t*, const clap_window_t*) { return true; },
    [] (const clap_plugin_t*, const clap_window_t*) { return false; },
    [] (const clap_plugin_t*, const char*) {},
    [] (const clap_plugin_t*) { return true; },
    [] (const clap_plugin_t*) { return true; }
};

//==============================================================================
const clap_plugin_factory_t* innerFactory()
{
    return static_cast<const clap_plugin_factory_t*> (circuit_forge_wrapped_entry.get_factory (CLAP_PLUGIN_FACTORY_ID));
}

const clap_plugin_factory_t factory {
    [] (const clap_plugin_factory_t*) { return innerFactory()->get_plugin_count (innerFactory()); },
    [] (const clap_plugin_factory_t*, uint32_t index) { return innerFactory()->get_plugin_descriptor (innerFactory(), index); },
    [] (const clap_plugin_factory_t*, const clap_host_t* host, const char* id) -> const clap_plugin_t*
    {
        const auto* inner = innerFactory()->create_plugin (innerFactory(), host, id);
        if (inner == nullptr)
            return nullptr;
        auto* layer = new Layer();
        layer->inner = inner;
        layer->host = host;
        layer->plugin = *inner;
        auto& p = layer->plugin;
        p.init = [] (const clap_plugin_t* p) { return Layer::self (p).init(); };
        p.destroy = [] (const clap_plugin_t* p)
        {
            auto& s = Layer::self (p);
            s.inner->destroy (s.inner);
            delete &s;
        };
        p.activate = [] (const clap_plugin_t* p, double rate, uint32_t min, uint32_t max)
        {
            auto& s = Layer::self (p);
            s.rate = (float) rate;
            return s.inner->activate (s.inner, rate, min, max);
        };
        p.deactivate = [] (const clap_plugin_t* p) { Layer::self (p).inner->deactivate (Layer::self (p).inner); };
        p.start_processing = [] (const clap_plugin_t* p) { return Layer::self (p).inner->start_processing (Layer::self (p).inner); };
        p.stop_processing = [] (const clap_plugin_t* p) { Layer::self (p).inner->stop_processing (Layer::self (p).inner); };
        p.reset = [] (const clap_plugin_t* p) { Layer::self (p).inner->reset (Layer::self (p).inner); };
        p.process = [] (const clap_plugin_t* p, const clap_process_t* process) { return Layer::self (p).process (*process); };
        p.get_extension = [] (const clap_plugin_t* p, const char* id) { return Layer::self (p).extension (id); };
        p.on_main_thread = [] (const clap_plugin_t* p) { Layer::self (p).inner->on_main_thread (Layer::self (p).inner); };
        return &p;
    }
};
} // namespace

extern "C" const clap_plugin_entry_t clap_entry {
    CLAP_VERSION_INIT,
    [] (const char* path) { return circuit_forge_wrapped_entry.init (path); },
    [] { circuit_forge_wrapped_entry.deinit(); },
    [] (const char* id) -> const void*
    {
        if (std::strcmp (id, CLAP_PLUGIN_FACTORY_ID) == 0)
            return innerFactory() != nullptr ? &factory : nullptr;
        return circuit_forge_wrapped_entry.get_factory (id);
    }
};
