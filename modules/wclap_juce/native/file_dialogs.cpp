/*
    juce_webclap: FileChooser through the page.

    Only the page can open a file picker, and only it can hand the user a file. The chosen files are copied into the
    editor's in-memory filesystem and the chooser returns those copies. To save, the chooser returns a file in a folder of
    its own, and whatever the callback has written there when it returns goes to the user as a download.

    launchAsync() only (there are no modal loops). Browsers open the picker only shortly after a click or a key press.

    Included by windowing.cpp.
*/

EM_JS (void, juce_webclap_js_pick_files, (const char* accept, int multiple, int folder), {
    const host = Module["webclapHost"];
    if (host && host.pickFiles) host.pickFiles (UTF8ToString (accept), !!multiple, !!folder);
});

EM_JS (void, juce_webclap_js_download, (const char* name, const void* data, int size), {
    const host = Module["webclapHost"];
    if (host && host.download) host.download (UTF8ToString (name), HEAPU8.slice (data, data + size));
});

namespace juce
{

static std::function<void (const StringArray&)> onFilesPicked; // the open chooser's

class FileChooser::Native final : public FileChooser::Pimpl
{
public:
    Native (FileChooser& c, int f) : owner (c), flags (f)
    {
        onFilesPicked = [this, alive = std::weak_ptr<int> (token)] (const StringArray& paths)
        {
            if (alive.lock() != nullptr)
                picked (paths);
        };
        getFolder().deleteRecursively();
        getFolder().createDirectory();
    }

    void launch() override
    {
        if ((flags & FileBrowserComponent::saveMode) != 0)
        {
            MessageManager::callAsync ([this, alive = std::weak_ptr<int> (token)]
            {
                if (alive.lock() != nullptr)
                    save();
            });
            return;
        }

        StringArray extensions;

        for (const auto& pattern : StringArray::fromTokens (owner.filters, ";,", "\"'"))
            if (const auto extension = pattern.fromLastOccurrenceOf (".", true, false).trim(); extension.length() > 1 && ! extension.containsChar ('*'))
                extensions.add (extension);

        juce_webclap_js_pick_files (extensions.joinIntoString (",").toRawUTF8(),
                                    (flags & FileBrowserComponent::canSelectMultipleItems) != 0,
                                    (flags & FileBrowserComponent::canSelectFiles) == 0);
    }

    void runModally() override { jassertfalse; }

private:
    void picked (const StringArray& paths)
    {
        Array<URL> results;

        for (const auto& path : paths)
            results.add (URL (File (path)));

        owner.finished (results); // deletes this
    }

    static File getFolder() { return File ("/picked"); }

    void save()
    {
        auto name = File::createLegalFileName (owner.startingFile.getFileName());

        if (name.isEmpty() || owner.startingFile.isDirectory())
            name = "Untitled";

        if (! name.containsChar ('.'))
            name << owner.filters.upToFirstOccurrenceOf (";", false, false).fromLastOccurrenceOf (".", true, false).removeCharacters ("*");

        owner.finished ({ URL (File (getFolder().getFullPathName() + "/" + name)) }); // deletes this

        for (const auto& file : getFolder().findChildFiles (File::findFiles, true))
        {
            MemoryBlock data;

            if (file.loadFileAsData (data))
                juce_webclap_js_download (file.getFileName().toRawUTF8(), data.getData(), (int) data.getSize());
        }
    }

    FileChooser& owner;
    const int flags;
    std::shared_ptr<int> token = std::make_shared<int>();
};

bool FileChooser::isPlatformDialogAvailable() { return true; }

std::shared_ptr<FileChooser::Pimpl> FileChooser::showPlatformDialog (FileChooser& chooser, int flags, FilePreviewComponent*)
{
    return std::make_shared<Native> (chooser, flags);
}

} // namespace juce

/** The worker has written the picked files (paths, one per line; none if the user cancelled). */
extern "C" EMSCRIPTEN_KEEPALIVE void webclap_files_picked (const char* paths)
{
    if (const auto callback = std::exchange (juce::onFilesPicked, nullptr))
        callback (juce::StringArray::fromLines (juce::String::fromUTF8 (paths).trimEnd()));
}
