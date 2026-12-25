/*
    The user's files (presets, banks, tunings) in both halves of a port: the editor writes them into its folder in memory, the
    module keeps them, in the folder the host gives it or, without one, for as long as the plugin lives. Both have a FileSync for
    the same folder and pass its frames on in a frame of the port's own type. Any name inside the folder is fine.

        editor, once per frame:   files.sendChanges ([&] (const auto& frame) { bridge->sendPluginFrame (kFile, frame.data(), frame.size()); }, 4 << 20);
        module, opened():         files.forget(), then sendChanges (..., 1 << 20) in update() until it returns true
        both, a kFile arrives:    files.receive (payload, size)

    Main thread only. Frame: u32 length of the path, the path below the folder in UTF-8, the contents. Empty contents delete it.
*/

#pragma once

#include <juce_core/juce_core.h>

#include "protocol.h"

#include <sys/stat.h>

#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace wclap_juce
{

class FileSync
{
public:
    using Send = std::function<void (const std::vector<uint8_t>&)>;
    using Entry = std::pair<juce::int64, juce::int64>; // size, time of the last change

    explicit FileSync (juce::File folder) : root (std::move (folder)) {}

    const juce::File& getRoot() const noexcept { return root; }

    /** What is there now comes with the plugin and is not the user's, unless it changes. */
    void setShipped()
    {
        shipped.clear();
        shipped = list();
    }

    /** Every file of the user, by its path in the folder. */
    std::map<std::string, Entry> list() const
    {
        std::map<std::string, Entry> files;
        for (const auto& found : juce::RangedDirectoryIterator (root, true, "*", juce::File::findFiles))
        {
            const auto file = found.getFile();
            const auto path = file.getRelativePathFrom (root).toStdString();
            const auto entry = describe (file);
            if (const auto known = shipped.find (path); known == shipped.end() || known->second != entry)
                files[path] = entry;
        }
        for (const auto& [path, contents] : kept)
            files[path] = {};
        return files;
    }

    juce::MemoryBlock load (const std::string& path) const
    {
        if (const auto known = kept.find (path); known != kept.end())
            return known->second;
        juce::MemoryBlock contents;
        getFile (juce::String::fromUTF8 (path.data(), (int) path.size())).loadFileAsData (contents);
        return contents;
    }

    /** Sends new, changed and deleted files until about maxBytes have gone out. Returns whether that was all. */
    bool sendChanges (const Send& send, size_t maxBytes)
    {
        const auto now = list();
        size_t sent = 0;
        for (const auto& [path, entry] : now)
        {
            if (const auto before = known.find (path); before != known.end() && before->second == entry)
                continue;
            if (sent > maxBytes)
                return false;

            const auto contents = load (path);
            sendFile (send, path, contents);
            sent += contents.getSize();
            known[path] = entry;
        }

        for (auto it = known.begin(); it != known.end();)
        {
            if (now.count (it->first) == 0)
            {
                sendFile (send, it->first, {});
                it = known.erase (it);
            }
            else
            {
                ++it;
            }
        }
        return true;
    }

    /** Everything counts as unsent again: a new page has none of it. */
    void forget() { known.clear(); }

    /** Returns the path below the folder of the file that was written or deleted, empty if the frame was refused. */
    juce::String receive (const void* data, size_t size)
    {
        juce::webclap::protocol::Reader reader (data, size);
        const auto length = reader.get<uint32_t>();
        if (! reader.ok || length > 4096 || ! reader.has (length))
            return {};

        const auto name = juce::String::fromUTF8 (reinterpret_cast<const char*> (reader.p), (int) length);
        if (const auto parts = juce::StringArray::fromTokens (name, "/", {}); parts.contains ("..") || parts.contains (".") || parts.contains (""))
            return {}; // never leaves the folder
        const auto file = getFile (name);
        if (! file.isAChildOf (root))
            return {};
        const auto path = file.getRelativePathFrom (root).toStdString();

        const auto* contents = reader.p + length;
        const auto numBytes = (size_t) (reader.end - contents);
        if (numBytes == 0)
        {
            file.deleteFile();
            kept.erase (path);
            known.erase (path);
        }
        else if (file.getParentDirectory().createDirectory().wasOk() && file.replaceWithData (contents, numBytes))
        {
            kept.erase (path);
            known[path] = describe (file);
        }
        else
        {
            kept[path] = juce::MemoryBlock (contents, numBytes);
            known[path] = {};
        }
        return juce::String::fromUTF8 (path.data(), (int) path.size());
    }

private:
    // getChildFile() takes a name that starts with "~" for an absolute path
    juce::File getFile (const juce::String& path) const { return juce::File (root.getFullPathName() + "/" + path); }

    static Entry describe (const juce::File& file)
    {
       #if defined (__wasm__)
        // JUCE gives the time in whole seconds here: a second change within one that keeps the size would be missed
        struct stat info {};
        if (stat (file.getFullPathName().toRawUTF8(), &info) != 0)
            return {};
        return { (juce::int64) info.st_size, (juce::int64) info.st_mtim.tv_sec * 1000000000 + info.st_mtim.tv_nsec };
       #else
        return { file.getSize(), file.getLastModificationTime().toMilliseconds() };
       #endif
    }

    static void sendFile (const Send& send, const std::string& path, const juce::MemoryBlock& contents)
    {
        std::vector<uint8_t> frame (sizeof (uint32_t));
        const auto length = (uint32_t) path.size();
        std::memcpy (frame.data(), &length, sizeof (length));
        frame.insert (frame.end(), path.begin(), path.end());
        const auto* bytes = static_cast<const uint8_t*> (contents.getData());
        frame.insert (frame.end(), bytes, bytes + contents.getSize());
        send (frame);
    }

    const juce::File root;
    std::map<std::string, Entry> known, shipped;     // known: what the other side has
    std::map<std::string, juce::MemoryBlock> kept;   // where the file system takes nothing
};

} // namespace wclap_juce
