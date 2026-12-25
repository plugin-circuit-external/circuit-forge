/*
    juce_webclap: juce_core natives for wasm that JUCE's wasm target does not provide.

    Files: the WCLAP preopens in a DSP module, Emscripten's in-memory filesystem in an editor.
    Threads: wasi threads in the threaded DSP build. Elsewhere Thread::startThread fails, and code that needs a
    background thread has to be driven from the message loop instead.

    Included at the end of juce_core_wasm.cpp, inside the juce_core translation unit.
*/

#include <cwchar>
#include <ctime>
#include <dirent.h>
#include <fnmatch.h>
#include <sys/stat.h>

#if defined (__EMSCRIPTEN__)
#include <emscripten.h>

EM_JS (void, juce_webclap_js_open_link, (const char* link), {
    const host = Module["webclapHost"];
    if (host && host.openLink) host.openLink (UTF8ToString (link));
});
#endif

namespace juce
{

#if defined (__wasi__)
// The WCLAP preopens: the bundle (read-only) and the plugin's folders on the host.
static constexpr const char* userRoot = "/presets";
static constexpr const char* factoryRoot = "/plugin.wclap";
static constexpr const char* tempRoot = "/cache";
#else
// Emscripten's in-memory filesystem.
static constexpr const char* userRoot = "/user";
static constexpr const char* factoryRoot = "/factory";
static constexpr const char* tempRoot = "/tmp";
#endif

File File::getSpecialLocation (const SpecialLocationType type)
{
    switch (type)
    {
        case userHomeDirectory:
        case userDocumentsDirectory:
        case userMusicDirectory:
        case userMoviesDirectory:
        case userPicturesDirectory:
        case userDesktopDirectory:
        case userApplicationDataDirectory:
            return File (userRoot);

        case commonDocumentsDirectory:
        case commonApplicationDataDirectory:
        case globalApplicationsDirectory:
            return File (factoryRoot);

        case tempDirectory:
            return File (tempRoot);

        case currentExecutableFile:
        case currentApplicationFile:
        case invokedExecutableFile:
        case hostApplicationPath:
            return File ("/ui.wasm");

        default:
            return {};
    }
}

bool File::copyInternal (const File& dest) const
{
    FileInputStream in (*this);

    if (! dest.deleteFile())
        return false;

    {
        FileOutputStream out (dest);

        if (! out.failedToOpen() && out.writeFromInputStream (in, -1) == getSize())
            return true;
    }

    dest.deleteFile();
    return false;
}

void File::findFileSystemRoots (Array<File>& destArray)    { destArray.add (File ("/")); }
bool File::isHidden() const                                 { return getFileName().startsWithChar ('.'); }
bool File::isSymbolicLink() const                           { return getNativeLinkedTarget().isNotEmpty(); }

String File::getNativeLinkedTarget() const
{
    char buffer[4096];
    const auto numBytes = (int) readlink (getFullPathName().toRawUTF8(), buffer, sizeof (buffer) - 1);
    return String::fromUTF8 (buffer, jmax (0, numBytes));
}

//==============================================================================
class DirectoryIterator::NativeIterator::Pimpl
{
public:
    Pimpl (const File& directory, const String& wc)
        : parentDir (File::addTrailingSeparator (directory.getFullPathName())),
          wildCard (wc),
          dir (opendir (directory.getFullPathName().toRawUTF8()))
    {
    }

    ~Pimpl()
    {
        if (dir != nullptr)
            closedir (dir);
    }

    bool next (String& filenameFound, bool* isDir, bool* isHidden, int64* fileSize,
               Time* modTime, Time* creationTime, bool* isReadOnly)
    {
        if (dir == nullptr)
            return false;

        while (auto* entry = readdir (dir))
        {
            if (fnmatch (wildCard.toRawUTF8(), entry->d_name, 0) != 0)
                continue;

            filenameFound = String::fromUTF8 (entry->d_name);

            struct stat info {};
            const auto ok = stat ((parentDir + filenameFound).toRawUTF8(), &info) == 0;

            if (isDir != nullptr)        *isDir = ok && S_ISDIR (info.st_mode);
            if (isHidden != nullptr)     *isHidden = filenameFound.startsWithChar ('.');
            if (fileSize != nullptr)     *fileSize = ok ? (int64) info.st_size : 0;
            if (modTime != nullptr)      *modTime = Time (ok ? (int64) info.st_mtime * 1000 : 0);
            if (creationTime != nullptr) *creationTime = Time (ok ? (int64) info.st_ctime * 1000 : 0);
            if (isReadOnly != nullptr)   *isReadOnly = ok && (info.st_mode & S_IWUSR) == 0;

            return true;
        }

        return false;
    }

private:
    String parentDir, wildCard;
    DIR* dir;

    JUCE_DECLARE_NON_COPYABLE (Pimpl)
};

DirectoryIterator::NativeIterator::NativeIterator (const File& directory, const String& wildCardStr)
    : pimpl (new Pimpl (directory, wildCardStr))
{
}

DirectoryIterator::NativeIterator::~NativeIterator() {}

bool DirectoryIterator::NativeIterator::next (String& filenameFound, bool* isDir, bool* isHidden, int64* fileSize,
                                              Time* modTime, Time* creationTime, bool* isReadOnly)
{
    return pimpl->next (filenameFound, isDir, isHidden, fileSize, modTime, creationTime, isReadOnly);
}

//==============================================================================
bool File::isOnCDRomDrive() const       { return false; }
bool File::isOnHardDisk() const         { return true; }
bool File::isOnRemovableDrive() const   { return false; }
String File::getVersion() const         { return {}; }
bool File::moveToTrash() const          { return deleteRecursively(); }
void File::revealToUser() const         {}

// An editor opens web links in a new tab, through the page. There is nothing to open files with.
bool JUCE_CALLTYPE Process::openDocument (const String& name, [[maybe_unused]] const String& parameters)
{
   #if defined (__EMSCRIPTEN__)
    if (name.startsWithIgnoreCase ("https://") || name.startsWithIgnoreCase ("http://") || name.startsWithIgnoreCase ("mailto:"))
    {
        juce_webclap_js_open_link (name.toRawUTF8());
        return true;
    }
   #else
    ignoreUnused (name);
   #endif
    return false;
}

#if defined (__wasi__) && defined (_REENTRANT)

// Threaded build: a JUCE thread is a wasi thread. The host schedules it, so the priority is ignored.
bool Thread::createNativeThread (Priority)
{
    PosixThreadAttribute attributes { threadStackSize == 0 ? (size_t) 1024 * 1024 : threadStackSize };
    threadId = threadHandle = makeThreadHandle (attributes, this, [] (void* userData) -> void*
    {
        juce_threadEntryPoint (userData);
        return nullptr;
    });
    return threadId != nullptr;
}

#else

// No threads: report failure, so Thread::startThread returns false and nothing waits on a thread that never runs.
bool Thread::createNativeThread (Priority)  { return false; }

#endif

void Thread::killThread()                   {} // wasm threads can't be killed: they must watch threadShouldExit()

//==============================================================================
// No network: JUCE leaves its sockets out of wasm, but plugins with OSC still link them. Every attempt to use one fails.
DatagramSocket::DatagramSocket (bool, const SocketOptions& optionsIn) : options { optionsIn } {}
DatagramSocket::~DatagramSocket() {}
bool DatagramSocket::bindToPort (int)                                       { return false; }
bool DatagramSocket::bindToPort (int, const String&)                        { return false; }
int DatagramSocket::getBoundPort() const noexcept                           { return -1; }
int DatagramSocket::waitUntilReady (bool, int)                              { return -1; }
int DatagramSocket::read (void*, int, bool)                                 { return -1; }
int DatagramSocket::read (void*, int, bool, String&, int&)                  { return -1; }
int DatagramSocket::write (const String&, int, const void*, int)            { return -1; }
bool DatagramSocket::joinMulticast (const String&)                          { return false; }
bool DatagramSocket::leaveMulticast (const String&)                         { return false; }
bool DatagramSocket::setMulticastLoopbackEnabled (bool)                     { return false; }
bool DatagramSocket::setEnablePortReuse (bool)                              { return false; }
void DatagramSocket::shutdown()                                             {}

//==============================================================================
// No mmap: a read-only mapping is a copy of the file's range in memory. Writable mappings fail (address stays
// null), which callers already handle as "cannot map" (audio format readers fall back to reading the stream).

void MemoryMappedFile::openInternal (const File& file, AccessMode mode, bool)
{
    const auto length = (size_t) range.getLength();
    FileInputStream in (file);

    if (mode == readOnly && in.openedOk() && in.setPosition (range.getStart()))
    {
        if (auto* data = std::malloc (length))
        {
            if (in.read (data, (int) length) == (int) length)
            {
                address = data;
                return;
            }

            std::free (data);
        }
    }

    range = {};
}

MemoryMappedFile::~MemoryMappedFile()
{
    std::free (address);
}

} // namespace juce

// Emscripten's libc has no wcsftime. JUCE's Time::formatted uses it, so format narrow and widen.
extern "C" size_t wcsftime (wchar_t* out, size_t maxSize, const wchar_t* format, const struct tm* time)
{
    if (maxSize == 0)
        return 0;

    const auto narrowFormat = juce::String (juce::CharPointer_UTF32 (reinterpret_cast<const juce::juce_wchar*> (format))).toStdString();
    std::vector<char> buffer (maxSize * 4 + 1);
    const auto length = std::strftime (buffer.data(), buffer.size(), narrowFormat.c_str(), time);

    const auto wide = juce::String::fromUTF8 (buffer.data(), (int) length);
    const auto* p = wide.toUTF32().getAddress();
    size_t n = 0;

    while (p[n] != 0 && n < maxSize - 1)
    {
        out[n] = (wchar_t) p[n];
        ++n;
    }

    out[n] = 0;
    return p[n] == 0 ? n : 0;
}
