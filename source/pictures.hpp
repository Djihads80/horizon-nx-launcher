//! Pictures from the internet: a Modrinth project's icon. The download runs on the worker thread and
//! the file is kept on the SD card, so a picture is fetched once; the drawing library's texture is
//! made where the drawing context lives, on the thread that draws.
#pragma once

#include <string>

namespace launcher
{
namespace pictures
{

/// Asks for the picture at `url`. The same address twice is one download.
void request(const std::string& url);

/// The handle to draw it with — 0 while it is on its way, or if it never came. Call it where you
/// draw: it makes the texture the first time it is asked.
int texture(const std::string& url);

/// Whether it has arrived but no texture has been made yet (something should draw, so it can be).
bool arrived(const std::string& url);

/// The file the picture for `url` is kept in, or "" when it has not been fetched. The icon cache
/// reuses it rather than downloading a project's picture twice.
std::string cachedPath(const std::string& url);

} // namespace pictures
} // namespace launcher
