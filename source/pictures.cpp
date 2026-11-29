#include "pictures.hpp"

#include "sha256.hpp"
#include "util.hpp"

#include <borealis.hpp>
#include <webp/decode.h>

#include <map>
#include <vector>

namespace launcher
{
namespace pictures
{
namespace
{

struct Entry
{
    bool asked   = false;
    bool arrived = false;
    int texture  = 0;
};

std::map<std::string, Entry> cache;

/// A file name for a picture: its address, hashed, so a long Modrinth URL is a short file.
std::string fileFor(const std::string& url)
{
    return path("cache/pictures/" + sha256Hex(url).substr(0, 24) + ".img");
}

} // namespace

void request(const std::string& url)
{
    if (url.empty())
        return;

    Entry& entry = cache[url];
    if (entry.asked)
        return;
    entry.asked = true;

    const std::string file = fileFor(url);
    if (exists(file))
    {
        entry.arrived = true;
        return;
    }

    // The download writes the file whole, so a half-arrived picture is never drawn.
    Worker::get().post(
        [url, file] {
            if (!makeDirs(path("cache/pictures")))
                return;

            std::string error;
            if (httpDownload(url, file, { "Accept: image/png,image/jpeg,image/webp" }, error))
                log("pictures: %s arrived", url.c_str());
            else
                log("pictures: %s failed: %s", url.c_str(), error.c_str());
        },
        [url] {
            const std::string file = fileFor(url);
            if (exists(file))
                cache[url].arrived = true;
        });
}

int texture(const std::string& url)
{
    if (url.empty())
        return 0;

    auto it = cache.find(url);
    if (it == cache.end())
        return 0;

    Entry& entry = it->second;
    if (entry.texture != 0)
        return entry.texture;
    if (!entry.arrived)
        return 0;

    // Made here, while drawing: the drawing library needs its own context, and this is the thread
    // that has it. Nearest-neighbour so a small icon stays crisp at any size the UI draws it.
    std::string bytes;
    if (!readFile(fileFor(url), bytes) || bytes.empty())
        return 0;

    NVGcontext* vg = brls::Application::getNVGContext();
    if (!vg)
        return 0;

    // Modrinth serves its icons as WebP, which the drawing library can't read (it knows PNG and JPEG),
    // so those are decoded to pixels first and handed over as a texture.
    const bool webp = bytes.size() > 12 && bytes.compare(0, 4, "RIFF") == 0
        && bytes.compare(8, 4, "WEBP") == 0;
    if (webp)
    {
        int width = 0, height = 0;
        uint8_t* pixels = WebPDecodeRGBA(reinterpret_cast<const uint8_t*>(bytes.data()),
            bytes.size(), &width, &height);
        if (!pixels)
        {
            log("pictures: %s is not a WebP the decoder reads", url.c_str());
            return 0;
        }

        const int texture = nvgCreateImageRGBA(vg, width, height, NVG_IMAGE_NEAREST, pixels);
        WebPFree(pixels);
        entry.texture = texture > 0 ? texture : 0;
        return entry.texture;
    }

    const int texture = nvgCreateImageMem(vg, NVG_IMAGE_NEAREST,
        reinterpret_cast<unsigned char*>(&bytes[0]), (int)bytes.size());
    entry.texture = texture > 0 ? texture : 0;
    return entry.texture;
}

std::string cachedPath(const std::string& url)
{
    if (url.empty())
        return "";

    const std::string file = fileFor(url);
    return exists(file) ? file : "";
}

bool arrived(const std::string& url)
{
    auto it = cache.find(url);
    return it != cache.end() && it->second.arrived && it->second.texture == 0;
}

} // namespace pictures
} // namespace launcher
