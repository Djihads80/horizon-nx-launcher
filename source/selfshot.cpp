//! Photographs the app's own window: HORIZON_SHOT=/path/shot.bmp, a desktop-build aid. The frame is
//! read back with glReadPixels once it has been drawn and written as a BMP — a format that needs no
//! encoder, so this costs the launcher nothing.
#include "selfshot.hpp"

#include "util.hpp"

#include <borealis.hpp>
#include <glad/glad.h>

#include <cstdio>
#include <cstdlib>
#include <vector>

namespace launcher
{
namespace
{

/// Writes a bottom-up 24-bit BMP, which any image viewer reads.
bool writeBmp(const std::string& path, int width, int height, const std::vector<unsigned char>& rgba)
{
    const int rowBytes = (width * 3 + 3) & ~3;
    const unsigned dataSize = (unsigned)(rowBytes * height);
    const unsigned fileSize = 54 + dataSize;

    std::vector<unsigned char> file(fileSize, 0);
    file[0] = 'B';
    file[1] = 'M';
    file[2] = (unsigned char)(fileSize);
    file[3] = (unsigned char)(fileSize >> 8);
    file[4] = (unsigned char)(fileSize >> 16);
    file[5] = (unsigned char)(fileSize >> 24);
    file[10] = 54; // pixels start here
    file[14] = 40; // header size
    file[18] = (unsigned char)(width);
    file[19] = (unsigned char)(width >> 8);
    file[20] = (unsigned char)(width >> 16);
    file[21] = (unsigned char)(width >> 24);
    file[22] = (unsigned char)(height);
    file[23] = (unsigned char)(height >> 8);
    file[24] = (unsigned char)(height >> 16);
    file[25] = (unsigned char)(height >> 24);
    file[26] = 1; // planes
    file[28] = 24; // bits per pixel
    file[34] = (unsigned char)(dataSize);
    file[35] = (unsigned char)(dataSize >> 8);
    file[36] = (unsigned char)(dataSize >> 16);
    file[37] = (unsigned char)(dataSize >> 24);

    for (int y = 0; y < height; y++)
    {
        // glReadPixels hands the rows back bottom-first, which is the order a BMP stores them in.
        const int source = y * width * 4;
        for (int x = 0; x < width; x++)
        {
            unsigned char* pixel = &file[54 + y * rowBytes + x * 3];
            pixel[0] = rgba[source + x * 4 + 2]; // blue
            pixel[1] = rgba[source + x * 4 + 1]; // green
            pixel[2] = rgba[source + x * 4 + 0]; // red
        }
    }

    FILE* out = ::fopen(path.c_str(), "wb");
    if (!out)
        return false;
    const bool ok = ::fwrite(file.data(), 1, file.size(), out) == file.size();
    ::fclose(out);
    return ok;
}

/// Runs once a frame: waits for the UI to settle, reads the frame back, writes it, closes.
class SelfShot : public brls::RepeatingTask
{
  public:
    SelfShot(std::string path, long frames)
        : brls::RepeatingTask(16)
        , path(std::move(path))
        , frames(frames)
    {
    }

    void run(long currentTime) override
    {
        if (++this->seen < this->frames)
            return;

        // The frame buffer as it was drawn into: whatever the window's scale, this is what to read.
        int viewport[4] = { 0, 0, 0, 0 };
        glGetIntegerv(GL_VIEWPORT, viewport);
        const int width  = viewport[2];
        const int height = viewport[3];
        std::vector<unsigned char> rgba((size_t)width * height * 4, 0);
        glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());

        if (writeBmp(this->path, width, height, rgba))
            log("shot: %s, %dx%d", this->path.c_str(), width, height);
        else
            log("shot: could not write %s", this->path.c_str());

        brls::Application::quit();
        brls::RepeatingTask::run(currentTime);
    }

  private:
    std::string path;
    long frames;
    long seen = 0;
};

} // namespace

void startSelfCapture(const std::string& path)
{
    // Enough frames for the first screen, and for anything it fetches to arrive: a picture that is
    // still downloading is what a shot is least useful for. HORIZON_SHOT_FRAMES lets a test wait.
    long frames = 40;
    if (const char* wanted = std::getenv("HORIZON_SHOT_FRAMES"))
        frames = std::atol(wanted);

    // It registers itself, and a task only runs once it has been started.
    auto* shot = new SelfShot(path, frames);
    shot->start();
}

} // namespace launcher
