/*
    juce_webclap: the split-UI message protocol, shared by the UI side (juce_webclap_bridge.h) and the DSP side
    (juce_webclap_clap.cpp). See PLAN.md, "Message protocol".

    Frames are little endian: u8 type, u8 flags, u16 number (of a state, else 0), payload.

        hello     UI -> DSP   u32 protocol version: from 2 on the page answers every snapshot and state with read
        snapshot  DSP -> UI   u32 count, count * (u32 clapId, f64 value), u32 stateSize, state bytes
        param     both        u32 clapId, f64 value (normalised 0..1). With flagReturned: see there
        gesture   UI -> DSP   u32 clapId, u8 1 = begin, 0 = end
        state     both        opaque blob (AudioProcessor::getStateInformation)
        stream    DSP -> UI   u16 streamId, samples
        resize    UI -> DSP   u32 width, u32 height (logical pixels)
        midi      UI -> DSP   1 to 3 MIDI bytes (notes from the editor's keyboard), played in the next process
        show      UI -> DSP   no payload: the page (a device panel) asks for the plugin's window (clap.gui request_show)
        hover     UI -> DSP   u32 clapId of the parameter under the mouse, 0xffffffff for none (clap.param-hovered):
                              hosts offer their parameter menu (automation, MIDI learn) on a right click there
        text      UI -> DSP   u32 count, count * (u32 clapId, f64 value): the texts of these values (a page of its
                              own, such as an HTML device panel, shows values as the plugin writes them)
                  DSP -> UI   u32 count, count * (u32 clapId, f64 value, u16 length, UTF-8 bytes)
        programs  DSP -> UI   u32 height, u32 current, u32 count, count * (u16 length, UTF-8 bytes): the plugin's factory programs. The
                              page itself (webclap-ui.js) shows a menu of this height above the editor, and exchanges the choice
                              as the parameter programId, whose value is the program's number
        read      UI -> DSP   no payload, the number is that of a snapshot or state that has arrived: what comes next was done with it on
                              the page (ReadReceipts). One for each, also for one the page doesn't use. See docs/own-page.md

    Types from firstPluginType on are the port's own: what an editor needs beyond parameters and state
    (ports/ripplerx, through PageExtension and ProcessorBridge), or a whole protocol for plugins whose editor
    does not talk through AudioProcessor parameters (ports/six-sines). The header has no JUCE dependency, so DSP modules
    built without JUCE use it too.
*/

#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <set>
#include <vector>

namespace juce::webclap
{

namespace protocol
{
    using uint8 = std::uint8_t;
    using uint16 = std::uint16_t;
    using uint32 = std::uint32_t;

    enum Type : uint8
    {
        hello    = 1,
        snapshot = 2,
        param    = 3,
        gesture  = 4,
        state    = 5,
        stream   = 6,
        resize   = 7,
        midi     = 8,
        show     = 9,
        hover    = 10,
        text     = 11,
        programs = 12,
        read     = 13,

        // Only in modules/wclap_nih
        fields   = 48, // to the plugin: JSON of the persisted fields the editor changed
        file     = 49, // both ways: rust/wclap_page/src/files.rs
        pluginId = 50  // to the page, before the snapshot: a bundle can have several plugins with one page
    };

    constexpr uint8 firstPluginType = 64;

    constexpr uint32 version = 2;

    /** The parameter "Program" of a plugin with JUCE_WEBCLAP_PROGRAMS, 'prst' as in JUCE's VST3 wrapper. */
    constexpr uint32 programId = 0x70727374;

    /** Set on param/state frames the UI sends to seed a DSP side that has no values yet (empty snapshot). */
    constexpr uint8 flagSync = 1;

    /** Only in modules/wclap_nih, on param to the plugin: the editor set the value without telling the host. */
    constexpr uint8 flagQuiet = 2;

    /** On param to the page: its own value, sent back because a state may have replaced it there (ReadReceipts), or one from before the
        last state. The page ignores it if it has set the parameter since its last read: that value is newer, and on its way. */
    constexpr uint8 flagReturned = 4;

    /** The plugin's side. A value the user sets on the page before a state has got there reaches the plugin after that state. The plugin
        keeps it, and then the page shows the state's: it has to hear of its own value again. How long a state is on its way depends
        on how busy the page is, so the page says when it has read it. */
    struct ReadReceipts
    {
        // main thread
        void opened (uint32 pageVersion)    { answers = pageVersion >= 2; unread = 0; }
        void closed()                       { unread = 0; }
        bool anyOnTheWay() const            { return unread > 0; }
        bool areGiven() const               { return answers; }

        /** Before the values for the state are read. Gives the number for its frame. */
        uint16 sending()
        {
            unread += answers ? 1 : 0;
            return (uint16) ++numSent;
        }

        /** The page has read the state with this number, and with it all before. One from before its hello says nothing about those since. */
        void read (uint16 number)
        {
            auto left = (uint32) (uint16) ((uint16) numSent.load() - number);
            if (unread > left)
                left += (unread - 1 - left) / 0x10000 * 0x10000; // numbers come again after 65536 states: the oldest of them
            if (left < unread)
                unread = left;
        }

        /** For a value that goes to the audio thread through a queue: the last state the page knew of, or surely another number. */
        uint32 stateOfPage (bool mayMissOne) const { return numSent.load() - (mayMissOne ? 1 : 0); }

        // any thread
        /** For that value when it is set: has the page got, or will it get, a state from before it? */
        bool hasSentMore (uint32 stateOfPage) const { return numSent.load() != stateOfPage; }

    private:
        bool answers = false; // a page of a port's own may not
        uint32 unread = 0;
        std::atomic<uint32> numSent { 0 };
    };

    /** The plugin's side: whether the page has to hear of a parameter, and why. Any thread. */
    struct TellPage
    {
        bool operator= (bool changed)
        {
            if (changed)
                reasons |= change;
            else
                reasons = 0;
            return changed;
        }

        void sendBack() { reasons |= own; }

        /** Main thread, before a state goes out: what the page sets once it has read that is newer than this change. */
        void beforeState()
        {
            if ((reasons.fetch_and ((uint8) ~change) & change) != 0)
                sendBack();
        }

        /** Then it is told, with these flags. */
        bool take (uint8& flags)
        {
            const auto was = reasons.exchange (0);
            flags = was == own ? flagReturned : (uint8) 0;
            return was != 0;
        }

    private:
        static constexpr uint8 change = 1, own = 2;
        std::atomic<uint8> reasons { 0 };
    };

    /** The page's side: what it has set since it last said read. */
    struct SentValues
    {
        /** Every frame to the plugin. */
        void sending (const std::vector<uint8>& frame)
        {
            if (frame[0] == read)
                ids.clear();
            else if (uint32 id = 0; frame[0] == param && frame.size() >= 8)
            {
                std::memcpy (&id, frame.data() + 4, sizeof (id));
                ids.insert (id);
            }
        }

        /** For a param frame from the plugin. */
        bool isOutdated (uint8 flags, uint32 id) const { return (flags & flagReturned) != 0 && ids.count (id) != 0; }

    private:
        std::set<uint32> ids;
    };

    struct Writer
    {
        explicit Writer (uint8 type, uint8 flags = 0, uint16 number = 0) { u8 (type); u8 (flags); u16 (number); }

        void u8 (uint8 v)   { bytes.push_back (v); }
        void u16 (uint16 v) { put (&v, sizeof (v)); }
        void u32 (uint32 v) { put (&v, sizeof (v)); }
        void f32 (float v)  { put (&v, sizeof (v)); }
        void f64 (double v) { put (&v, sizeof (v)); }

        // wasm is little endian, so memcpy produces the wire format
        void put (const void* data, size_t size)
        {
            const auto* p = static_cast<const uint8*> (data);
            bytes.insert (bytes.end(), p, p + size);
        }

        std::vector<uint8> bytes;
    };

    struct Reader
    {
        Reader (const void* data, size_t size) : p (static_cast<const uint8*> (data)), end (p + size) {}

        bool has (size_t n) const { return (size_t) (end - p) >= n; }

        template <typename T>
        T get()
        {
            T v {};

            if (has (sizeof (T)))
            {
                std::memcpy (&v, p, sizeof (T));
                p += sizeof (T);
            }
            else
            {
                p = end;
                ok = false;
            }

            return v;
        }

        const uint8* p;
        const uint8* end;
        bool ok = true;
    };
}

} // namespace juce::webclap
