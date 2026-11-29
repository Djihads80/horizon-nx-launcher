//! The picture an installed file should wear.
//!
//! A resource pack carries its own, as `pack.png` in the zip's root: that one is what the game itself
//! shows, so it wins. Everything else is looked up by content — the file's SHA-512 is asked of
//! Modrinth, and the project's icon is downloaded once and kept on the SD card. Anything the launcher
//! knows about already (it installed the file) has its address in `content.json`, which saves the
//! lookup.
//!
//! All of it happens on the worker: a pack can be large, and hashing one on the UI thread would freeze
//! the list it is meant to decorate. The page gets a Slot straight away, draws the file's letter until
//! `path` fills in, and asks for one of these per row.
#pragma once

#include <memory>
#include <string>

#include "registry.hpp"

namespace launcher
{
namespace icons
{

/// Where one file's picture ended up, filled in on the UI thread once. Shared with the row that draws
/// it. `path` is a picture already on the card that the drawing library reads (a pack's own `pack.png`);
/// `url` is an address to hand to pictures.cpp, which knows the one format the drawing library cannot
/// read (Modrinth serves WebP).
struct Slot
{
    std::string path;
    std::string url;
};

/// Asks for one file's picture. Cheap and safe to call for every row a page builds; the work happens
/// once per file.
std::shared_ptr<Slot> request(
    Kind kind, const std::string& instanceId, const std::string& world, const std::string& file);

} // namespace icons
} // namespace launcher
