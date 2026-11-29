#include "registry.hpp"

#include "sha512.hpp"
#include "util.hpp"

#include <algorithm>

#include <json.hpp>

using nlohmann::json;

namespace launcher
{

namespace
{

const char* API = "https://api.modrinth.com/v2";

std::string facet(Kind kind)
{
    switch (kind)
    {
        case Kind::Mod:
            return "mod";
        case Kind::Modpack:
            return "modpack";
        case Kind::ResourcePack:
            return "resourcepack";
        case Kind::ShaderPack:
            return "shader";
        case Kind::DataPack:
            return "datapack";
    }
    return "mod";
}

/// What each kind does on a console: the words the game's own screens use.
void explain(Kind kind, Hit& hit)
{
    switch (kind)
    {
        case Kind::ResourcePack:
            hit.verdict     = "Works";
            hit.note        = "A resource pack loads as it does in the game's Resource Packs screen.";
            hit.installable = true;
            break;
        case Kind::DataPack:
            hit.verdict     = "Partly";
            hit.note        = "Functions, function tags, predicates and item modifiers run; recipes, "
                              "loot tables and worldgen don't yet.";
            hit.installable = true;
            break;
        case Kind::Mod:
            hit.verdict     = "Doesn't run";
            hit.note        = "This is a Java mod: Horizon has no Java runtime. It only runs after "
                              "Horizon ports it on a computer.";
            break;
        case Kind::Modpack:
            hit.verdict     = "Doesn't run";
            hit.note        = "A modpack has to be imported and ported on a computer first.";
            break;
        case Kind::ShaderPack:
            hit.verdict     = "Doesn't run";
            hit.note        = "Horizon runs its own .hshader packs; this is Iris/OptiFine format.";
            break;
    }
}

/// A string field, or "" — Modrinth sends null for a field it has nothing for, and json::value()
/// throws when the type doesn't match what it was asked for.
std::string field(const json& item, const char* name)
{
    auto it = item.find(name);
    return it != item.end() && it->is_string() ? it->get<std::string>() : std::string();
}

/// A list of names ("Adventure, Mobs"), or "" — the same, for an array of strings.
std::string listField(const json& item, const char* name)
{
    auto it = item.find(name);
    if (it == item.end() || !it->is_array())
        return "";

    std::string out;
    for (const json& entry : *it)
    {
        if (!entry.is_string())
            continue;
        if (!out.empty())
            out += ", ";
        out += entry.get<std::string>();
    }
    return out;
}

std::string joinVersions(const json& value, Kind kind)
{
    if (!value.is_array())
        return "";

    // The newest few, as the row shows them.
    std::vector<std::string> seen;
    for (auto it = value.rbegin(); it != value.rend() && seen.size() < 3; ++it)
        if (it->is_string())
            seen.push_back(it->get<std::string>());

    std::string out;
    for (size_t i = seen.size(); i-- > 0;)
    {
        if (!out.empty())
            out += ", ";
        out += seen[i];
    }

    if (kind == Kind::Mod && !out.empty())
        out += " · Java";
    return out;
}

/// The newest version's main file, with the checksum Modrinth lists for it.
struct File
{
    std::string name, url, sha512;
    uint64_t size = 0;
};

bool newestFile(const std::string& id, File& file, std::string& error)
{
    HttpResult result = httpRequest("GET", std::string(API) + "/project/" + id + "/version", {}, "",
        { "Accept: application/json" });
    if (!result.error.empty())
    {
        error = result.error;
        return false;
    }
    if (!result.ok())
    {
        error = "Modrinth did not answer for this project.";
        return false;
    }

    json versions = json::parse(result.body, nullptr, false);
    if (versions.is_discarded() || !versions.is_array() || versions.empty())
    {
        error = "This project has no files.";
        return false;
    }

    // The newest by date; the API lists them newest first but doesn't promise it.
    const json* newest = nullptr;
    for (const json& version : versions)
    {
        if (newest == nullptr || version.value("date_published", "") > newest->value("date_published", ""))
            newest = &version;
    }

    const json& files = (*newest)["files"];
    if (!files.is_array() || files.empty())
    {
        error = "This project has no files.";
        return false;
    }

    const json* chosen = &files[0];
    for (const json& candidate : files)
        if (candidate.value("primary", false))
            chosen = &candidate;

    file.name = chosen->value("filename", "");
    file.url  = chosen->value("url", "");
    file.size = chosen->value("size", 0ULL);
    if (chosen->contains("hashes") && (*chosen)["hashes"].contains("sha512"))
        file.sha512 = (*chosen)["hashes"]["sha512"].get<std::string>();

    if (file.url.empty() || file.name.empty())
    {
        error = "This project has no file to download.";
        return false;
    }
    if (file.sha512.empty())
    {
        error = "Modrinth lists no checksum for this file, so it is not installed.";
        return false;
    }
    return true;
}

} // namespace

const std::vector<Kind>& allKinds()
{
    static const std::vector<Kind> kinds = { Kind::Mod, Kind::Modpack, Kind::ResourcePack,
        Kind::ShaderPack, Kind::DataPack };
    return kinds;
}

const std::vector<Kind>& contentKinds()
{
    static const std::vector<Kind> kinds = { Kind::Mod, Kind::ResourcePack, Kind::ShaderPack,
        Kind::DataPack };
    return kinds;
}

bool canInstall(Kind kind) { return kind == Kind::ResourcePack || kind == Kind::DataPack; }

const char* kindLabel(Kind kind)
{
    switch (kind)
    {
        case Kind::Mod:
            return "Mods";
        case Kind::Modpack:
            return "Modpacks";
        case Kind::ResourcePack:
            return "Resource packs";
        case Kind::ShaderPack:
            return "Shader packs";
        case Kind::DataPack:
            return "Data packs";
    }
    return "";
}

const char* kindTarget(Kind kind)
{
    switch (kind)
    {
        case Kind::ResourcePack:
            return "resourcepacks";
        case Kind::DataPack:
            return "datapacks";
        default:
            return "";
    }
}

std::vector<Hit> search(Kind kind, const std::string& query, std::string& error)
{
    std::vector<Hit> hits;

    std::string url = std::string(API) + "/search?limit=20&index=downloads&query=" +
        urlEncode(trim(query)) + "&facets=" + urlEncode("[[\"project_type:" + facet(kind) + "\"]]");

    HttpResult result = httpRequest("GET", url, {}, "", { "Accept: application/json" });
    if (!result.error.empty())
    {
        error = result.error;
        return hits;
    }
    if (!result.ok())
    {
        error = "Modrinth did not answer (" + std::to_string(result.status) + ").";
        return hits;
    }

    json value = json::parse(result.body, nullptr, false);
    if (value.is_discarded() || !value.contains("hits") || !value["hits"].is_array())
    {
        error = "Modrinth's answer could not be read.";
        return hits;
    }

    for (const json& item : value["hits"])
    {
        Hit hit;
        hit.id          = field(item, "project_id");
        hit.slug        = field(item, "slug");
        hit.title       = field(item, "title");
        hit.author      = field(item, "author");
        hit.description = field(item, "description");
        hit.iconUrl     = field(item, "icon_url");
        hit.categories  = listField(item, "categories");
        if (item.contains("downloads") && item["downloads"].is_number_unsigned())
            hit.downloads = item["downloads"].get<uint64_t>();
        if (item.contains("versions"))
            hit.versions = joinVersions(item["versions"], kind);
        if (hit.id.empty() || hit.title.empty())
            continue;

        explain(kind, hit);
        hits.push_back(hit);
    }

    if (hits.empty() && error.empty())
        error = "Nothing found.";
    return hits;
}

bool install(const Hit& hit, const std::string& folder, std::string& installed, std::string& error)
{
    if (!hit.installable)
    {
        error = "This kind can't be installed on the console.";
        return false;
    }

    File file;
    if (!newestFile(hit.id, file, error))
        return false;

    if (!makeDirs(folder))
    {
        error = "Could not create " + folder + ".";
        return false;
    }

    std::string part = folder + "/" + file.name + ".part";
    if (!httpDownload(file.url, part, { "Accept: application/octet-stream" }, error))
        return false;

    uint64_t size = 0;
    if (!fileSize(part, size) || (file.size != 0 && size != file.size))
    {
        removeTree(part);
        error = "The download was incomplete.";
        return false;
    }

    std::string digest = sha512FileHex(part);
    if (lower(digest) != lower(file.sha512))
    {
        removeTree(part);
        log("mods: %s hashed %s, Modrinth lists %s", file.name.c_str(), digest.c_str(),
            file.sha512.c_str());
        error = "The file did not match its checksum.";
        return false;
    }

    std::string target = folder + "/" + file.name;
    removeTree(target);
    if (::rename(part.c_str(), target.c_str()) != 0)
    {
        removeTree(part);
        error = "Could not save the file.";
        return false;
    }

    log("mods: installed %s", target.c_str());
    installed = file.name;
    return true;
}

namespace
{

/// The projects behind a list of versions: one request for all the ids, so a list of files costs two
/// requests and not two per file.
std::map<std::string, Owner> projectsFor(const std::vector<std::string>& ids)
{
    std::map<std::string, Owner> owners;
    if (ids.empty())
        return owners;

    std::string list;
    for (const std::string& id : ids)
    {
        if (!list.empty())
            list += ",";
        list += "\"" + id + "\"";
    }

    HttpResult result = httpRequest("GET",
        std::string(API) + "/projects?ids=[" + urlEncode(list) + "]", {}, "",
        { "Accept: application/json" });
    if (!result.ok())
    {
        log("mods: /projects said %ld", result.status);
        return owners;
    }

    json value = json::parse(result.body, nullptr, false);
    if (value.is_discarded() || !value.is_array())
        return owners;

    for (const json& item : value)
    {
        Owner owner;
        owner.project = field(item, "id");
        owner.title   = field(item, "title");
        owner.iconUrl = field(item, "icon_url");
        if (!owner.project.empty())
            owners[owner.project] = owner;
    }
    return owners;
}

} // namespace

std::map<std::string, Owner> ownersOf(const std::vector<std::string>& sha512s)
{
    std::map<std::string, Owner> owners;
    if (sha512s.empty())
        return owners;

    std::string hashes;
    for (const std::string& hash : sha512s)
    {
        if (!hashes.empty())
            hashes += ",";
        hashes += "\"" + lower(hash) + "\"";
    }

    HttpResult result = httpRequest("POST", std::string(API) + "/version_files", {},
        "{\"hashes\":[" + hashes + "],\"algorithm\":\"sha512\"}", { "Accept: application/json" });
    if (!result.ok())
    {
        log("mods: /version_files said %ld", result.status);
        return owners;
    }

    json value = json::parse(result.body, nullptr, false);
    if (value.is_discarded() || !value.is_object())
        return owners;

    // hash -> version -> project id, then the projects in one request.
    std::map<std::string, std::string> projects;
    std::vector<std::string> ids;
    for (auto it = value.begin(); it != value.end(); ++it)
    {
        if (!it->is_object())
            continue;
        const std::string project = field(*it, "project_id");
        if (project.empty())
            continue;
        projects[lower(it.key())] = project;
        if (std::find(ids.begin(), ids.end(), project) == ids.end())
            ids.push_back(project);
    }

    const std::map<std::string, Owner> found = projectsFor(ids);
    for (const auto& entry : projects)
    {
        auto owner = found.find(entry.second);
        if (owner != found.end())
            owners[entry.first] = owner->second;
    }
    return owners;
}

bool ownerOf(const std::string& sha512, Owner& owner, std::string& error)
{
    const std::map<std::string, Owner> owners = ownersOf({ sha512 });
    auto found = owners.find(lower(sha512));
    if (found == owners.end())
    {
        error = "Modrinth does not know this file.";
        return false;
    }

    owner = found->second;
    return true;
}

Project project(const std::string& id, std::string& error)
{
    Project page;

    HttpResult result =
        httpRequest("GET", std::string(API) + "/project/" + urlEncode(id), {}, "",
            { "Accept: application/json" });
    if (!result.error.empty())
    {
        error = result.error;
        return page;
    }
    if (!result.ok())
    {
        error = "Modrinth did not answer (" + std::to_string(result.status) + ").";
        return page;
    }

    json value = json::parse(result.body, nullptr, false);
    if (value.is_discarded() || !value.is_object())
    {
        error = "Modrinth's answer could not be read.";
        return page;
    }

    page.title      = field(value, "title");
    page.iconUrl    = field(value, "icon_url");
    page.categories = listField(value, "categories");
    page.body       = plainText(field(value, "body"));
    if (page.title.empty())
        error = "That project's page came back empty.";
    return page;
}

namespace
{

/// One pass: pictures dropped, links kept by their words, markup and HTML tags gone.
std::string stripOnce(const std::string& markdown);

} // namespace

std::string plainText(const std::string& markdown)
{
    // Markdown nests — a picture inside a link inside a link — so this runs until nothing changes,
    // which takes two or three passes at most.
    std::string text = stripOnce(markdown);
    for (int pass = 0; pass < 3; pass++)
    {
        std::string next = stripOnce(text);
        if (next == text)
            break;
        text = std::move(next);
    }
    return text;
}

namespace
{

std::string stripOnce(const std::string& markdown)
{
    std::string text;
    text.reserve(markdown.size());

    for (size_t i = 0; i < markdown.size(); i++)
    {
        const char c = markdown[i];

        // A picture or a link: keep what it says, drop where it points.
        if (c == '[' || (c == '!' && i + 1 < markdown.size() && markdown[i + 1] == '['))
        {
            const bool picture = c == '!';
            const size_t open  = picture ? i + 1 : i;
            const size_t close = markdown.find(']', open);
            const size_t paren = close == std::string::npos ? std::string::npos
                                                           : markdown.find('(', close);
            if (close != std::string::npos && paren == close + 1)
            {
                const size_t end = markdown.find(')', paren);
                if (end != std::string::npos)
                {
                    if (!picture)
                        text += markdown.substr(open + 1, close - open - 1);
                    i = end;
                    continue;
                }
            }
        }

        // A horizontal rule is a line of nothing but punctuation: the whole line goes.
        if ((c == '-' || c == '*' || c == '_' || c == '=') && (i == 0 || markdown[i - 1] == '\n'))
        {
            size_t end = markdown.find('\n', i);
            if (end == std::string::npos)
                end = markdown.size();

            bool rule = end - i >= 3;
            for (size_t at = i; rule && at < end; at++)
                if (markdown[at] != c && markdown[at] != ' ' && markdown[at] != '\r')
                    rule = false;

            if (rule)
            {
                i = end;
                continue;
            }
        }

        // A backslash escapes what follows it: the star after it is a star, not emphasis.
        if (c == 92 && i + 1 < markdown.size())
        {
            text += markdown[i + 1];
            i++;
            continue;
        }

        // An HTML tag, which Modrinth's descriptions are full of: gone with its attributes, comments
        // included. Nothing in prose compares with < or >, so a bare one goes too.
        if (c == '<')
        {
            const size_t end = markdown.find('>', i);
            if (end != std::string::npos && end - i < 400)
            {
                const bool block = markdown.compare(i, 2, "<p") == 0
                    || markdown.compare(i, 4, "<cen") == 0 || markdown.compare(i, 5, "</cen") == 0
                    || markdown.compare(i, 2, "<h") == 0 || markdown.compare(i, 3, "</p") == 0;

                if (block || text.empty() || text.back() == '\n')
                    text += '\n';
                else if (text.back() != ' ')
                    text += ' ';
                i = end;
                continue;
            }
        }

        // Emphasis, code and heading markers: noise around the words.
        if (c == '*' || c == '_' || c == '`' || c == '>' || c == '#')
            continue;

        // A run of line breaks and indentation becomes one line break, and never more than one empty
        // line between paragraphs.
        if (c == '\n')
        {
            while (!text.empty() && (text.back() == ' ' || text.back() == '\t'))
                text.pop_back();

            const bool emptyLine = text.size() >= 2 && text[text.size() - 1] == '\n'
                && text[text.size() - 2] == '\n';
            if (!emptyLine)
                text += '\n';

            while (i + 1 < markdown.size()
                && (markdown[i + 1] == '\n' || markdown[i + 1] == ' ' || markdown[i + 1] == '\t'))
                i++;
            continue;
        }

        // Tabs are indentation, not text.
        if (c == '\t')
        {
            text += ' ';
            continue;
        }

        text += c;
    }

    return trim(text);
}

} // namespace

std::vector<std::string> worlds(const std::string& gameDir)
{
    std::vector<std::string> names;
    for (const std::string& name : listDir(gameDir + "/saves"))
        if (exists(gameDir + "/saves/" + name + "/level.dat"))
            names.push_back(name);
    return names;
}

} // namespace launcher
