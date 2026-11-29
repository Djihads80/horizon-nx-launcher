#include "content.hpp"

#include "util.hpp"

#include <json.hpp>

using nlohmann::json;

namespace launcher
{
namespace content
{
namespace
{

/// How the store groups kinds: the folder names the game itself uses, not the words on screen, so a
/// hand-edited file still reads the way the SD card is laid out.
const char* kindKey(Kind kind)
{
    switch (kind)
    {
        case Kind::Mod:
            return "mods";
        case Kind::ResourcePack:
            return "resourcepacks";
        case Kind::ShaderPack:
            return "shaderpacks";
        case Kind::DataPack:
            return "datapacks";
        default:
            return "";
    }
}

std::string storePath() { return path("content.json"); }

json load()
{
    std::string text;
    if (!readFile(storePath(), text))
        return json::object();

    json value = json::parse(text, nullptr, false);
    return value.is_object() ? value : json::object();
}

/// The records for one instance and kind: the file names. Data packs are per world, so they have one
/// level more.
const json* recordsAt(const json& store, Kind kind, const std::string& instanceId,
    const std::string& world)
{
    auto instance = store.find(instanceId);
    if (instance == store.end() || !instance->is_object())
        return nullptr;

    auto kindAt = instance->find(kindKey(kind));
    if (kindAt == instance->end() || !kindAt->is_object())
        return nullptr;

    if (kind != Kind::DataPack)
        return &*kindAt;

    auto worldAt = kindAt->find(world);
    return worldAt == kindAt->end() || !worldAt->is_object() ? nullptr : &*worldAt;
}

std::string stem(const std::string& file)
{
    const size_t dot = file.find_last_of('.');
    return dot == std::string::npos || dot == 0 ? file : file.substr(0, dot);
}

} // namespace

std::string folder(Kind kind, const std::string& instanceId, const std::string& world)
{
    if (instanceId.empty())
        return "";

    const std::string game = gameDirOf(instanceId);
    switch (kind)
    {
        case Kind::Mod:
            return game + "/mods";
        case Kind::ResourcePack:
            return game + "/resourcepacks";
        case Kind::ShaderPack:
            return game + "/shaderpacks";
        case Kind::DataPack:
            return world.empty() ? "" : game + "/saves/" + world + "/datapacks";
        default:
            return "";
    }
}

std::vector<Item> installed(Kind kind, const std::string& instanceId, const std::string& world)
{
    std::vector<Item> items;

    const std::string where = folder(kind, instanceId, world);
    if (where.empty() || !isDir(where))
        return items;

    const json store     = load();
    const json* records  = recordsAt(store, kind, instanceId, world);

    for (const std::string& name : listDir(where))
    {
        const std::string full = where + "/" + name;
        Item item;
        item.file = name;
        // A file whose size cannot be read is still a file: listing it is what matters, and the size
        // is only what a row shows on the right.
        if (isDir(full))
            continue;
        if (!fileSize(full, item.bytes))
            item.bytes = 0;

        if (records)
        {
            auto record = records->find(name);
            if (record != records->end() && record->is_object())
            {
                item.title   = record->value("title", std::string());
                item.author  = record->value("author", std::string());
                item.icon    = record->value("icon", std::string());
                item.project = record->value("id", std::string());
                item.known   = true;
            }
        }

        if (item.title.empty())
            item.title = stem(name);
        items.push_back(item);
    }

    log("content: %s holds %zu file(s)", where.c_str(), items.size());
    return items;
}

bool find(Kind kind, const std::string& instanceId, const std::string& world,
    const std::string& file, Item& item)
{
    const std::string where = folder(kind, instanceId, world);
    if (where.empty())
        return false;

    item.file = file;
    if (!fileSize(where + "/" + file, item.bytes))
        item.bytes = 0;

    const json store    = load();
    const json* records = recordsAt(store, kind, instanceId, world);
    if (!records)
        return false;

    auto record = records->find(file);
    if (record == records->end() || !record->is_object())
        return false;

    item.title   = record->value("title", std::string());
    item.author  = record->value("author", std::string());
    item.icon    = record->value("icon", std::string());
    item.project = record->value("id", std::string());
    item.known   = true;
    return true;
}

bool fromProject(Kind kind, const std::string& instanceId, const std::string& world,
    const std::string& project, Item& item)
{
    if (project.empty())
        return false;

    const std::vector<Item> there = installed(kind, instanceId, world);
    log("content: is %s in %zu file(s)?", project.c_str(), there.size());

    for (const Item& candidate : there)
    {
        Item found;
        if (!find(kind, instanceId, world, candidate.file, found))
            continue;
        if (found.project != project)
            continue;

        item = found;
        return true;
    }
    return false;
}

void learn(Kind kind, const std::string& instanceId, const std::string& world,
    const std::string& file, const std::string& project, const std::string& title,
    const std::string& iconUrl)
{
    if (instanceId.empty() || file.empty() || kindKey(kind)[0] == '\0')
        return;

    json store   = load();
    json record { { "title", title }, { "author", "" }, { "icon", iconUrl }, { "id", project } };

    if (kind == Kind::DataPack)
        store[instanceId][kindKey(kind)][world][file] = record;
    else
        store[instanceId][kindKey(kind)][file] = record;

    writeFileAtomic(storePath(), store.dump(2));
    log("content: %s turned out to be %s", file.c_str(), title.c_str());
}

void remember(Kind kind, const std::string& instanceId, const std::string& world,
    const std::string& file, const Hit& hit)
{
    if (instanceId.empty() || file.empty() || kindKey(kind)[0] == '\0')
        return;

    json store = load();
    json& kindAt = store[instanceId][kindKey(kind)];

    json record { { "title", hit.title }, { "author", hit.author }, { "icon", hit.iconUrl },
        { "id", hit.id } };

    if (kind == Kind::DataPack)
        kindAt[world][file] = record;
    else
        kindAt[file] = record;

    if (!writeFileAtomic(storePath(), store.dump(2)))
        log("content: could not write %s", storePath().c_str());
    else
        log("content: remembered %s as %s", file.c_str(), hit.title.c_str());
}

void forget(
    Kind kind, const std::string& instanceId, const std::string& world, const std::string& file)
{
    json store = load();

    auto instance = store.find(instanceId);
    if (instance == store.end() || !instance->is_object())
        return;

    auto kindAt = instance->find(kindKey(kind));
    if (kindAt == instance->end() || !kindAt->is_object())
        return;

    if (kind == Kind::DataPack)
    {
        auto worldAt = kindAt->find(world);
        if (worldAt != kindAt->end() && worldAt->is_object())
            worldAt->erase(file);
    }
    else
        kindAt->erase(file);

    writeFileAtomic(storePath(), store.dump(2));
}

} // namespace content
} // namespace launcher
