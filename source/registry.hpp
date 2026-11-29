//! The mod browser: Modrinth's public API, the five kinds the launcher's own browser has, and
//! what on a console can be installed and what can't.
//!
//! Horizon NX runs its own content mods (`.hmod`), resource packs and data packs; it has no Java
//! runtime, so a Java mod is a file it can't load, and its shader packs are Horizon's `.hshader`
//! format, not Iris's. Each result says which of these it is before anything is downloaded.
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace launcher
{

enum class Kind
{
    Mod,
    Modpack,
    ResourcePack,
    ShaderPack,
    DataPack,
};

/// The five kinds, in order.
const std::vector<Kind>& allKinds();
/// The four the Mods tab has a sub-tab for: what a console has folders for. Modpacks need a computer
/// to port them, so they are browsed nowhere and listed nowhere.
const std::vector<Kind>& contentKinds();
const char* kindLabel(Kind kind);
/// The folder inside an instance's game folder the kind installs into, `""` when it can't.
const char* kindTarget(Kind kind);
/// Whether the launcher can put this kind on the console at all (the pages still say why not).
bool canInstall(Kind kind);

struct Hit
{
    std::string id, slug, title, author, description;
    std::string iconUrl;    // the project's picture, on Modrinth's CDN
    std::string categories; // "Adventure, Mobs", as the project lists them
    uint64_t downloads = 0;
    std::string versions; // the last few game versions it is made for
    std::string verdict;  // "Works", "Partly", "Doesn't run"
    std::string note;     // why, in the game's own words
    bool installable = false;
};

/// One project's own page: the long description, its categories and its picture.
struct Project
{
    std::string title, body, iconUrl, categories;
};

/// What one file belongs to, as Modrinth knows it from the file's SHA-512.
struct Owner
{
    std::string project, title, iconUrl;
};

/// Asks Modrinth what a file is by its content: one request for any number of hashes. Blocking: call
/// it from the worker. `owner` keeps the project's id, name and picture, "" when nothing has it.
bool ownerOf(const std::string& sha512, Owner& owner, std::string& error);

/// The same for several hashes at once — one POST rather than one per file.
std::map<std::string, Owner> ownersOf(const std::vector<std::string>& sha512s);

/// Fetches a project's page. Blocking: call it from the worker.
Project project(const std::string& id, std::string& error);

/// Modrinth describes a project in Markdown; this is that text as a label can show it — pictures,
/// links and emphasis markers gone, one blank line between paragraphs.
std::string plainText(const std::string& markdown);

/// Searches Modrinth for one kind. Blocking: call it from the worker.
std::vector<Hit> search(Kind kind, const std::string& query, std::string& error);

/// Downloads a result's newest file, checks it against Modrinth's SHA-512 and puts it in
/// `folder` (created if missing). Blocking. `installed` is the file's name in that folder.
bool install(const Hit& hit, const std::string& folder, std::string& installed, std::string& error);

/// The worlds of one game folder (names under saves/ that hold a level.dat).
std::vector<std::string> worlds(const std::string& gameDir);

} // namespace launcher
