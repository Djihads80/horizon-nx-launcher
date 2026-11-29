#include "icons.hpp"

#include "content.hpp"
#include "pictures.hpp"
#include "sha256.hpp"
#include "sha512.hpp"
#include "util.hpp"

#include <zlib.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <map>
#include <vector>

namespace launcher
{
namespace icons
{
namespace
{

/// A file's picture is looked up once per run, whatever the list rebuilds do.
std::map<std::string, std::shared_ptr<Slot>> slots;

std::string keyOf(
    Kind kind, const std::string& instanceId, const std::string& world, const std::string& file)
{
    return std::to_string((int)kind) + "|" + instanceId + "|" + world + "|" + file;
}

std::string cacheDir() { return path("cache/icons"); }

std::string cacheFile(const std::string& name)
{
    std::string stem = name;
    for (char& c : stem)
        if (!std::isalnum((unsigned char)c) && c != '-' && c != '_')
            c = '-';
    return cacheDir() + "/" + stem + ".png";
}

/// Reads `count` bytes at `at`.
bool readAt(FILE* file, long at, void* out, size_t count)
{
    if (::fseek(file, at, SEEK_SET) != 0)
        return false;
    return ::fread(out, 1, count, file) == count;
}

uint32_t le32(const unsigned char* p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

uint16_t le16(const unsigned char* p) { return (uint16_t)(p[0] | (p[1] << 8)); }

/// An entry's bytes, deflated or stored. Nil for a method the console does not read (or a file too big
/// to be a picture).
bool unzip(const std::string& archive, const std::string& name, std::string& out)
{
    constexpr size_t limit = 4 * 1024 * 1024; // a 4 MB icon is not an icon

    FILE* file = ::fopen(archive.c_str(), "rb");
    if (!file)
        return false;

    bool found = false;
    auto close = [&] { ::fclose(file); };

    ::fseek(file, 0, SEEK_END);
    const long size = ::ftell(file);
    if (size < 22)
    {
        close();
        return false;
    }

    // The end-of-central-directory record sits at the end, after a comment of up to 64 KB.
    const long tailSize  = std::min<long>(size, 22 + 0xFFFF);
    const long tailStart = size - tailSize;
    std::vector<unsigned char> tail((size_t)tailSize);
    if (!readAt(file, tailStart, tail.data(), tail.size()))
    {
        close();
        return false;
    }

    long central = -1;
    for (long i = (long)tail.size() - 22; i >= 0; i--)
    {
        if (le32(&tail[(size_t)i]) == 0x06054b50)
        {
            central = tailStart + i;
            break;
        }
    }
    if (central < 0)
    {
        close();
        return false;
    }

    unsigned char eocd[22];
    if (!readAt(file, central, eocd, sizeof(eocd)))
    {
        close();
        return false;
    }
    const unsigned entries = le16(eocd + 10);
    long at                = (long)le32(eocd + 16);

    for (unsigned i = 0; i < entries && !found; i++)
    {
        unsigned char head[46];
        if (!readAt(file, at, head, sizeof(head)) || le32(head) != 0x02014b50)
            break;

        const uint16_t method   = le16(head + 10);
        const uint32_t packed   = le32(head + 20);
        const uint32_t unpacked = le32(head + 24);
        const uint16_t nameLen  = le16(head + 28);
        const uint16_t extraLen = le16(head + 30);
        const uint16_t comment  = le16(head + 32);
        const long local        = (long)le32(head + 42);

        std::string entryName((size_t)nameLen, '\0');
        if (!readAt(file, at + 46, &entryName[0], entryName.size()))
            break;

        at += 46 + nameLen + extraLen + comment;

        if (entryName != name)
            continue;
        if (packed > limit || unpacked > limit || (method != 0 && method != 8))
            break;

        unsigned char localHead[30];
        if (!readAt(file, local, localHead, sizeof(localHead)) || le32(localHead) != 0x04034b50)
            break;

        const long data = local + 30 + le16(localHead + 26) + le16(localHead + 28);
        std::string packedBytes((size_t)packed, '\0');
        if (!readAt(file, data, &packedBytes[0], packedBytes.size()))
            break;

        if (method == 0)
        {
            out    = std::move(packedBytes);
            found  = true;
            break;
        }

        out.assign((size_t)unpacked, '\0');
        z_stream stream {};
        if (inflateInit2(&stream, -MAX_WBITS) != Z_OK)
            break;
        stream.next_in   = reinterpret_cast<Bytef*>(&packedBytes[0]);
        stream.avail_in  = (uInt)packedBytes.size();
        stream.next_out  = reinterpret_cast<Bytef*>(&out[0]);
        stream.avail_out = (uInt)out.size();
        const int result = inflate(&stream, Z_FINISH);
        inflateEnd(&stream);
        found = result == Z_STREAM_END;
    }

    close();
    return found;
}

/// The picture for one file, on the worker. A slot with neither a path nor an address when there is
/// none to be had.
Slot resolve(Kind kind, const std::string& instanceId, const std::string& world,
    const std::string& file)
{
    Slot slot;
    const std::string folder = content::folder(kind, instanceId, world);
    if (folder.empty())
        return slot;

    const std::string full = folder + "/" + file;
    if (!exists(full))
        return slot;

    std::string error;

    // A resource pack (or a data pack) is a zip and carries its own picture, which is the one the game
    // shows in its own packs screen.
    if (kind == Kind::ResourcePack || kind == Kind::DataPack)
    {
        std::string png;
        if (unzip(full, "pack.png", png) && !png.empty() && makeDirs(cacheDir()))
        {
            const std::string kept = cacheFile("pack-" + sha256Hex(file).substr(0, 16));
            if (!exists(kept) && writeFile(kept, png))
                log("icons: %s carries pack.png (%zu bytes)", file.c_str(), png.size());
            if (exists(kept))
            {
                slot.path = kept;
                return slot;
            }
        }
    }

    // Something the launcher installed knows its own address already.
    content::Item item;
    if (content::find(kind, instanceId, world, file, item) && !item.icon.empty())
    {
        slot.url = item.icon;
        return slot;
    }

    // Nobody knows it: ask Modrinth what the file is, by its content.
    const std::string digest = sha512FileHex(full);
    if (digest.empty())
        return slot;

    Owner owner;
    if (!ownerOf(digest, owner, error) || owner.project.empty())
    {
        if (!error.empty())
            log("icons: %s: %s", file.c_str(), error.c_str());
        return slot;
    }

    // Remembered, so the next run has the name and the address without asking again.
    content::learn(kind, instanceId, world, file, owner.project, owner.title, owner.iconUrl);

    slot.url = owner.iconUrl;
    return slot;
}

} // namespace

std::shared_ptr<Slot> request(
    Kind kind, const std::string& instanceId, const std::string& world, const std::string& file)
{
    const std::string key = keyOf(kind, instanceId, world, file);
    auto found            = slots.find(key);
    if (found != slots.end())
        return found->second;

    auto slot  = std::make_shared<Slot>();
    slots[key] = slot;

    // The work is the worker's: hashing a pack and fetching a picture both take time, and this is
    // called while a list is being built. The answer is handed over on the UI thread, which is the
    // only one that touches a slot the page is drawing.
    auto answer = std::make_shared<Slot>();
    Worker::get().post(
        [kind, instanceId, world, file, answer] {
            *answer = resolve(kind, instanceId, world, file);
        },
        [slot, answer] {
            slot->path = answer->path;
            slot->url  = answer->url;
            if (!slot->url.empty())
                pictures::request(slot->url); // decodes the WebP, and keeps it on the card
        });

    return slot;
}

} // namespace icons
} // namespace launcher
