// memfs.h: wasi-libc's calls to the host (__wasi_*), answered in the module. The linker's --wrap puts the functions below
// in the place of wasi-libc's stubs, so no libc source changes. The console (descriptors 0 to 2) still goes to the host.
#include "memfs.h"

#include <wasi/wasip1.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <type_traits>
#include <vector>

namespace
{
constexpr __wasi_fd_t rootDescriptor = 3; // the one preopened folder, `/`

struct Node
{
    bool isFolder = false;
    __wasi_inode_t inode = 0;
    std::map<std::string, std::shared_ptr<Node>> children;
    const uint8_t* embedded = nullptr;
    size_t embeddedSize = 0;
    std::vector<uint8_t> bytes;

    const uint8_t* data() const { return embedded != nullptr ? embedded : bytes.data(); }
    size_t size() const { return embedded != nullptr ? embeddedSize : bytes.size(); }

    std::vector<uint8_t>& writable()
    {
        if (embedded != nullptr)
        {
            bytes.assign (embedded, embedded + embeddedSize);
            embedded = nullptr;
        }
        return bytes;
    }
};

using NodePtr = std::shared_ptr<Node>;

struct Descriptor
{
    NodePtr node;
    size_t position = 0;
    __wasi_fdflags_t flags = 0;
};

struct FileSystem
{
    std::mutex mutex;
    NodePtr root = make (true);
    std::vector<Descriptor> open; // index 0 is descriptor rootDescriptor
    __wasi_inode_t lastInode = 0;

    FileSystem()
    {
        open.push_back ({ root });
        root->children["tmp"] = make (true);
    }

    NodePtr make (bool isFolder)
    {
        auto node = std::make_shared<Node>();
        node->isFolder = isFolder;
        node->inode = ++lastInode;
        return node;
    }

    Descriptor* find (__wasi_fd_t fd)
    {
        const auto index = (size_t) (fd - rootDescriptor);
        return fd >= rootDescriptor && index < open.size() && open[index].node != nullptr ? &open[index] : nullptr;
    }

    struct Place
    {
        NodePtr parent; // null if a folder on the way is missing
        NodePtr node;   // null if there's nothing with this name
        std::string name;
        __wasi_errno_t error = __WASI_ERRNO_SUCCESS;
    };

    Place locate (__wasi_fd_t fd, const char* path)
    {
        const auto* from = find (fd);
        if (from == nullptr)
            return { nullptr, nullptr, {}, __WASI_ERRNO_BADF };

        std::vector<NodePtr> way { from->node };
        Place place { nullptr, from->node, {} };
        for (std::string_view rest (path); ! rest.empty();)
        {
            const auto end = std::min (rest.find ('/'), rest.size());
            const auto part = rest.substr (0, end);
            rest.remove_prefix (std::min (end + 1, rest.size()));
            if (part.empty() || part == ".")
                continue;
            if (part == "..")
            {
                if (way.size() > 1)
                    way.pop_back();
                place = { way.size() > 1 ? way[way.size() - 2] : nullptr, way.back(), {} };
                continue;
            }
            if (place.node == nullptr)
                return { nullptr, nullptr, {}, __WASI_ERRNO_NOENT };
            if (! place.node->isFolder)
                return { nullptr, nullptr, {}, __WASI_ERRNO_NOTDIR };
            const auto parent = place.node;
            const auto child = parent->children.find (std::string (part));
            place = { parent, child != parent->children.end() ? child->second : nullptr, std::string (part) };
            if (place.node != nullptr)
                way.push_back (place.node);
        }
        return place;
    }

    __wasi_fd_t add (Descriptor d)
    {
        for (size_t i = 1; i < open.size(); ++i)
            if (open[i].node == nullptr)
            {
                open[i] = std::move (d);
                return rootDescriptor + (__wasi_fd_t) i;
            }
        open.push_back (std::move (d));
        return rootDescriptor + (__wasi_fd_t) open.size() - 1;
    }
};

FileSystem& fileSystem()
{
    static auto* fs = new FileSystem; // never destroyed: plugins close files while the module shuts down
    return *fs;
}

struct Locked
{
    FileSystem& fs = fileSystem();
    std::lock_guard<std::mutex> lock { fs.mutex };
};

void describe (const Node& node, __wasi_filestat_t* stat)
{
    *stat = {};
    stat->dev = 1;
    stat->ino = node.inode;
    stat->filetype = node.isFolder ? __WASI_FILETYPE_DIRECTORY : __WASI_FILETYPE_REGULAR_FILE;
    stat->nlink = 1;
    stat->size = node.size();
}

size_t readAt (const Node& node, size_t position, const __wasi_iovec_t* iovs, size_t count)
{
    size_t done = 0;
    for (size_t i = 0; i < count && position + done < node.size(); ++i)
    {
        const auto size = std::min ((size_t) iovs[i].buf_len, node.size() - position - done);
        if (size > 0)
            std::memcpy (iovs[i].buf, node.data() + position + done, size);
        done += size;
    }
    return done;
}

size_t writeAt (Node& node, size_t position, const __wasi_ciovec_t* iovs, size_t count)
{
    size_t size = 0;
    for (size_t i = 0; i < count; ++i)
        size += iovs[i].buf_len;
    auto& bytes = node.writable();
    if (position + size > bytes.size())
        bytes.resize (position + size);
    for (size_t i = 0, done = 0; i < count; done += iovs[i++].buf_len)
        if (iovs[i].buf_len > 0)
            std::memcpy (bytes.data() + position + done, iovs[i].buf, iovs[i].buf_len);
    return size;
}

bool isConsole (__wasi_fd_t fd) { return fd < rootDescriptor; }
} // namespace

void wclap_memfs::add (const char* path, const void* data, std::size_t size)
{
    Locked l;
    auto folder = l.fs.root;
    std::string_view rest (path);
    for (;;)
    {
        const auto end = rest.find ('/');
        const std::string part (rest.substr (0, end));
        if (end == std::string_view::npos)
        {
            auto file = l.fs.make (false);
            file->embedded = static_cast<const uint8_t*> (data);
            file->embeddedSize = size;
            folder->children[part] = std::move (file);
            return;
        }
        rest.remove_prefix (end + 1);
        if (part.empty())
            continue;
        auto& child = folder->children[part];
        if (child == nullptr)
            child = l.fs.make (true);
        folder = child;
    }
}

// __real_X is wasi-libc's stub, __wrap_X what everything else calls. The signature check keeps both the same.
#define WASI_CALL(name, ...)                                                                                  \
    extern "C" __wasi_errno_t __real___wasi_##name (__VA_ARGS__);                                             \
    extern "C" __wasi_errno_t __wrap___wasi_##name (__VA_ARGS__);                                             \
    static_assert (std::is_same_v<decltype (__wrap___wasi_##name), decltype (__wasi_##name)>);                \
    extern "C" __wasi_errno_t __wrap___wasi_##name (__VA_ARGS__)

WASI_CALL (fd_prestat_get, __wasi_fd_t fd, __wasi_prestat_t* out)
{
    if (fd != rootDescriptor)
        return __WASI_ERRNO_BADF;
    out->tag = __WASI_PREOPENTYPE_DIR;
    out->u.dir.pr_name_len = 1;
    return __WASI_ERRNO_SUCCESS;
}

WASI_CALL (fd_prestat_dir_name, __wasi_fd_t fd, uint8_t* path, __wasi_size_t size)
{
    if (fd != rootDescriptor)
        return __WASI_ERRNO_BADF;
    if (size < 1)
        return __WASI_ERRNO_NAMETOOLONG;
    path[0] = '/';
    return __WASI_ERRNO_SUCCESS;
}

WASI_CALL (fd_fdstat_get, __wasi_fd_t fd, __wasi_fdstat_t* out)
{
    if (isConsole (fd))
        return __real___wasi_fd_fdstat_get (fd, out);
    Locked l;
    const auto* d = l.fs.find (fd);
    if (d == nullptr)
        return __WASI_ERRNO_BADF;
    *out = {};
    out->fs_filetype = d->node->isFolder ? __WASI_FILETYPE_DIRECTORY : __WASI_FILETYPE_REGULAR_FILE;
    out->fs_flags = d->flags;
    out->fs_rights_base = out->fs_rights_inheriting = ~(__wasi_rights_t) 0;
    return __WASI_ERRNO_SUCCESS;
}

WASI_CALL (fd_fdstat_set_flags, __wasi_fd_t fd, __wasi_fdflags_t flags)
{
    if (isConsole (fd))
        return __real___wasi_fd_fdstat_set_flags (fd, flags);
    Locked l;
    auto* d = l.fs.find (fd);
    if (d == nullptr)
        return __WASI_ERRNO_BADF;
    d->flags = flags;
    return __WASI_ERRNO_SUCCESS;
}

WASI_CALL (fd_filestat_get, __wasi_fd_t fd, __wasi_filestat_t* out)
{
    if (isConsole (fd))
        return __real___wasi_fd_filestat_get (fd, out);
    Locked l;
    const auto* d = l.fs.find (fd);
    if (d == nullptr)
        return __WASI_ERRNO_BADF;
    describe (*d->node, out);
    return __WASI_ERRNO_SUCCESS;
}

WASI_CALL (fd_filestat_set_size, __wasi_fd_t fd, __wasi_filesize_t size)
{
    Locked l;
    auto* d = l.fs.find (fd);
    if (d == nullptr)
        return __WASI_ERRNO_BADF;
    if (d->node->isFolder)
        return __WASI_ERRNO_ISDIR;
    d->node->writable().resize ((size_t) size);
    return __WASI_ERRNO_SUCCESS;
}

WASI_CALL (fd_filestat_set_times, __wasi_fd_t fd, __wasi_timestamp_t, __wasi_timestamp_t, __wasi_fstflags_t)
{
    Locked l;
    return l.fs.find (fd) != nullptr ? __WASI_ERRNO_SUCCESS : __WASI_ERRNO_BADF;
}

WASI_CALL (fd_sync, __wasi_fd_t fd)
{
    Locked l;
    return isConsole (fd) || l.fs.find (fd) != nullptr ? __WASI_ERRNO_SUCCESS : __WASI_ERRNO_BADF;
}

WASI_CALL (fd_datasync, __wasi_fd_t fd)
{
    Locked l;
    return isConsole (fd) || l.fs.find (fd) != nullptr ? __WASI_ERRNO_SUCCESS : __WASI_ERRNO_BADF;
}

WASI_CALL (fd_close, __wasi_fd_t fd)
{
    if (isConsole (fd))
        return __real___wasi_fd_close (fd);
    Locked l;
    auto* d = l.fs.find (fd);
    if (d == nullptr || fd == rootDescriptor)
        return __WASI_ERRNO_BADF;
    *d = {};
    return __WASI_ERRNO_SUCCESS;
}

WASI_CALL (fd_seek, __wasi_fd_t fd, __wasi_filedelta_t offset, __wasi_whence_t whence, __wasi_filesize_t* out)
{
    if (isConsole (fd))
        return __real___wasi_fd_seek (fd, offset, whence, out);
    Locked l;
    auto* d = l.fs.find (fd);
    if (d == nullptr)
        return __WASI_ERRNO_BADF;
    const auto base = whence == __WASI_WHENCE_SET ? 0 : whence == __WASI_WHENCE_CUR ? (int64_t) d->position : (int64_t) d->node->size();
    if (base + offset < 0)
        return __WASI_ERRNO_INVAL;
    d->position = (size_t) (base + offset);
    *out = d->position;
    return __WASI_ERRNO_SUCCESS;
}

WASI_CALL (fd_tell, __wasi_fd_t fd, __wasi_filesize_t* out)
{
    Locked l;
    const auto* d = l.fs.find (fd);
    if (d == nullptr)
        return __WASI_ERRNO_BADF;
    *out = d->position;
    return __WASI_ERRNO_SUCCESS;
}

WASI_CALL (fd_read, __wasi_fd_t fd, const __wasi_iovec_t* iovs, size_t count, __wasi_size_t* done)
{
    if (isConsole (fd))
        return __real___wasi_fd_read (fd, iovs, count, done);
    Locked l;
    auto* d = l.fs.find (fd);
    if (d == nullptr)
        return __WASI_ERRNO_BADF;
    if (d->node->isFolder)
        return __WASI_ERRNO_ISDIR;
    *done = readAt (*d->node, d->position, iovs, count);
    d->position += *done;
    return __WASI_ERRNO_SUCCESS;
}

WASI_CALL (fd_pread, __wasi_fd_t fd, const __wasi_iovec_t* iovs, size_t count, __wasi_filesize_t offset, __wasi_size_t* done)
{
    Locked l;
    const auto* d = l.fs.find (fd);
    if (d == nullptr)
        return __WASI_ERRNO_BADF;
    if (d->node->isFolder)
        return __WASI_ERRNO_ISDIR;
    *done = readAt (*d->node, (size_t) offset, iovs, count);
    return __WASI_ERRNO_SUCCESS;
}

WASI_CALL (fd_write, __wasi_fd_t fd, const __wasi_ciovec_t* iovs, size_t count, __wasi_size_t* done)
{
    if (isConsole (fd))
        return __real___wasi_fd_write (fd, iovs, count, done);
    Locked l;
    auto* d = l.fs.find (fd);
    if (d == nullptr)
        return __WASI_ERRNO_BADF;
    if (d->node->isFolder)
        return __WASI_ERRNO_ISDIR;
    if ((d->flags & __WASI_FDFLAGS_APPEND) != 0)
        d->position = d->node->size();
    *done = writeAt (*d->node, d->position, iovs, count);
    d->position += *done;
    return __WASI_ERRNO_SUCCESS;
}

WASI_CALL (fd_pwrite, __wasi_fd_t fd, const __wasi_ciovec_t* iovs, size_t count, __wasi_filesize_t offset, __wasi_size_t* done)
{
    Locked l;
    auto* d = l.fs.find (fd);
    if (d == nullptr)
        return __WASI_ERRNO_BADF;
    if (d->node->isFolder)
        return __WASI_ERRNO_ISDIR;
    *done = writeAt (*d->node, (size_t) offset, iovs, count);
    return __WASI_ERRNO_SUCCESS;
}

WASI_CALL (fd_readdir, __wasi_fd_t fd, uint8_t* buffer, __wasi_size_t size, __wasi_dircookie_t cookie, __wasi_size_t* used)
{
    Locked l;
    const auto* d = l.fs.find (fd);
    if (d == nullptr)
        return __WASI_ERRNO_BADF;
    if (! d->node->isFolder)
        return __WASI_ERRNO_NOTDIR;

    // A cut last entry tells wasi-libc that there is more
    *used = 0;
    const auto put = [&] (const void* data, size_t length)
    {
        const auto fits = std::min (length, (size_t) (size - *used));
        std::memcpy (buffer + *used, data, fits);
        *used += (__wasi_size_t) fits;
    };
    __wasi_dircookie_t next = 0;
    const auto entry = [&] (const std::string& name, const Node& node)
    {
        if (next++ < cookie || *used == size)
            return;
        __wasi_dirent_t header {};
        header.d_next = next;
        header.d_ino = node.inode;
        header.d_namlen = (__wasi_dirnamlen_t) name.size();
        header.d_type = node.isFolder ? __WASI_FILETYPE_DIRECTORY : __WASI_FILETYPE_REGULAR_FILE;
        put (&header, sizeof (header));
        put (name.data(), name.size());
    };
    entry (".", *d->node);
    entry ("..", *d->node);
    for (const auto& [name, child] : d->node->children)
        entry (name, *child);
    return __WASI_ERRNO_SUCCESS;
}

WASI_CALL (path_open, __wasi_fd_t fd, __wasi_lookupflags_t, const char* path, __wasi_oflags_t oflags, __wasi_rights_t,
           __wasi_rights_t, __wasi_fdflags_t flags, __wasi_fd_t* out)
{
    Locked l;
    auto place = l.fs.locate (fd, path);
    if (place.error != __WASI_ERRNO_SUCCESS)
        return place.error;
    if (place.node == nullptr)
    {
        if ((oflags & __WASI_OFLAGS_CREAT) == 0)
            return __WASI_ERRNO_NOENT;
        place.node = place.parent->children[place.name] = l.fs.make (false);
    }
    else if ((oflags & __WASI_OFLAGS_CREAT) != 0 && (oflags & __WASI_OFLAGS_EXCL) != 0)
    {
        return __WASI_ERRNO_EXIST;
    }
    if ((oflags & __WASI_OFLAGS_DIRECTORY) != 0 && ! place.node->isFolder)
        return __WASI_ERRNO_NOTDIR;
    if ((oflags & __WASI_OFLAGS_TRUNC) != 0)
    {
        if (place.node->isFolder)
            return __WASI_ERRNO_ISDIR;
        place.node->embedded = nullptr;
        place.node->bytes.clear();
    }
    *out = l.fs.add ({ place.node, 0, flags });
    return __WASI_ERRNO_SUCCESS;
}

WASI_CALL (path_filestat_get, __wasi_fd_t fd, __wasi_lookupflags_t, const char* path, __wasi_filestat_t* out)
{
    Locked l;
    const auto place = l.fs.locate (fd, path);
    if (place.error != __WASI_ERRNO_SUCCESS)
        return place.error;
    if (place.node == nullptr)
        return __WASI_ERRNO_NOENT;
    describe (*place.node, out);
    return __WASI_ERRNO_SUCCESS;
}

WASI_CALL (path_filestat_set_times, __wasi_fd_t fd, __wasi_lookupflags_t, const char* path, __wasi_timestamp_t, __wasi_timestamp_t,
           __wasi_fstflags_t)
{
    Locked l;
    const auto place = l.fs.locate (fd, path);
    return place.error != __WASI_ERRNO_SUCCESS ? place.error : place.node == nullptr ? __WASI_ERRNO_NOENT : __WASI_ERRNO_SUCCESS;
}

WASI_CALL (path_create_directory, __wasi_fd_t fd, const char* path)
{
    Locked l;
    const auto place = l.fs.locate (fd, path);
    if (place.error != __WASI_ERRNO_SUCCESS)
        return place.error;
    if (place.node != nullptr)
        return __WASI_ERRNO_EXIST;
    place.parent->children[place.name] = l.fs.make (true);
    return __WASI_ERRNO_SUCCESS;
}

static __wasi_errno_t removeEntry (__wasi_fd_t fd, const char* path, bool folder)
{
    Locked l;
    const auto place = l.fs.locate (fd, path);
    if (place.error != __WASI_ERRNO_SUCCESS)
        return place.error;
    if (place.node == nullptr)
        return __WASI_ERRNO_NOENT;
    if (place.node->isFolder != folder)
        return folder ? __WASI_ERRNO_NOTDIR : __WASI_ERRNO_ISDIR;
    if (! place.node->children.empty())
        return __WASI_ERRNO_NOTEMPTY;
    if (place.parent == nullptr || place.name.empty())
        return __WASI_ERRNO_BUSY;
    place.parent->children.erase (place.name);
    return __WASI_ERRNO_SUCCESS;
}

WASI_CALL (path_remove_directory, __wasi_fd_t fd, const char* path) { return removeEntry (fd, path, true); }
WASI_CALL (path_unlink_file, __wasi_fd_t fd, const char* path) { return removeEntry (fd, path, false); }

WASI_CALL (path_rename, __wasi_fd_t fd, const char* path, __wasi_fd_t newFd, const char* newPath)
{
    Locked l;
    const auto from = l.fs.locate (fd, path), to = l.fs.locate (newFd, newPath);
    if (from.error != __WASI_ERRNO_SUCCESS || to.error != __WASI_ERRNO_SUCCESS)
        return from.error != __WASI_ERRNO_SUCCESS ? from.error : to.error;
    if (from.node == nullptr)
        return __WASI_ERRNO_NOENT;
    if (from.parent == nullptr || from.name.empty() || to.parent == nullptr || to.name.empty())
        return __WASI_ERRNO_BUSY;
    if (from.node == to.node)
        return __WASI_ERRNO_SUCCESS;
    if (to.node != nullptr && to.node->isFolder && ! to.node->children.empty())
        return __WASI_ERRNO_NOTEMPTY;
    from.parent->children.erase (from.name);
    to.parent->children[to.name] = from.node;
    return __WASI_ERRNO_SUCCESS;
}

// No links
WASI_CALL (path_readlink, __wasi_fd_t, const char*, uint8_t*, __wasi_size_t, __wasi_size_t*) { return __WASI_ERRNO_INVAL; }
WASI_CALL (path_symlink, const char*, __wasi_fd_t, const char*) { return __WASI_ERRNO_NOTSUP; }
WASI_CALL (path_link, __wasi_fd_t, __wasi_lookupflags_t, const char*, __wasi_fd_t, const char*) { return __WASI_ERRNO_NOTSUP; }
