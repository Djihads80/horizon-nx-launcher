//! What is installed in an instance: the folder each kind lives in, the files in them, and what the
//! launcher remembers about each one (the project's name, author and picture) so a list can show a
//! picture and a title instead of `sodium-fabric-0.6.13.jar`.
//!
//! The record is written when the launcher installs something and kept in `content.json` beside the
//! launcher's own settings. A file nobody installed has none and is listed by its name: dropping a
//! pack into the folder by hand is a thing players do, and it must still appear.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "registry.hpp"

namespace launcher
{
namespace content
{

/// One installed file, as a list shows it.
struct Item
{
    std::string file;   // the name on the SD card
    std::string title;  // the project's name, or the file's when the launcher doesn't know it
    std::string author;
    std::string icon;    // Modrinth's picture for it, "" when unknown
    std::string project; // Modrinth's project id, "" when unknown
    uint64_t bytes = 0;
    bool known = false; // the launcher knows where this file came from
};

/// The folder one kind lives in inside an instance's game folder: "" when the console has nowhere to
/// put it — a data pack needs a world, and a modpack needs a computer to port it.
std::string folder(Kind kind, const std::string& instanceId, const std::string& world);

/// Every file installed for one kind, sorted by name, with what is remembered about each.
std::vector<Item> installed(Kind kind, const std::string& instanceId, const std::string& world);

/// One file's record, when the launcher has one.
bool find(Kind kind, const std::string& instanceId, const std::string& world,
    const std::string& file, Item& item);

/// The installed file that came from one project, when the launcher has it — so a project's page can
/// say "Uninstall" rather than "Install" for something that is already there.
bool fromProject(Kind kind, const std::string& instanceId, const std::string& world,
    const std::string& project, Item& item);

/// Records what a file turned out to be, found by its content rather than by installing it: used when
/// Modrinth is asked what a file nobody installed came from.
void learn(Kind kind, const std::string& instanceId, const std::string& world,
    const std::string& file, const std::string& project, const std::string& title,
    const std::string& iconUrl);

/// Remembers what an installed file came from.
void remember(Kind kind, const std::string& instanceId, const std::string& world,
    const std::string& file, const Hit& hit);

/// Forgets a file that was removed.
void forget(
    Kind kind, const std::string& instanceId, const std::string& world, const std::string& file);

} // namespace content
} // namespace launcher
