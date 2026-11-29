#include "pages.hpp"

#include "content.hpp"

#include "markdown.hpp"
#include "icons.hpp"

#include "pictures.hpp"

#include "config.hpp"
#include "game.hpp"
#include "ui.hpp"
#include "util.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <map>
#include <memory>

namespace launcher
{

class ModDetailPage;

namespace
{

bool endsWith(const std::string& text, const std::string& suffix)
{
    return text.size() >= suffix.size() &&
        text.compare(text.size() - suffix.size(), suffix.size(), suffix) == 0;
}

std::string ellipsis(const std::string& text, size_t limit)
{
    if (text.size() <= limit)
        return text;
    return text.substr(0, limit - 1) + "…";
}

/// A list row that opens the keyboard and reports what was typed as it changes: InputListItem
/// alone only updates its own value, and nothing learns about it.
class Field : public brls::InputListItem
{
  public:
    Field(const std::string& label, const std::string& value, const std::string& help,
        const std::string& description, int maxLength, std::function<void(std::string)> changed)
        : brls::InputListItem(label, value, help, description, maxLength)
        , changed(std::move(changed))
    {
        this->setValue(value, false, false);
    }

    bool onClick() override
    {
        brls::Swkbd::openForText(
            [this](std::string text) {
                this->setValue(text, false, false);
                if (this->changed)
                    this->changed(text);
            },
            this->helpText, "", this->maxInputLength, this->getValue());
        return true;
    }

  private:
    std::function<void(std::string)> changed;
};

/// Rows come off the page but stay alive until it closes. The library animates them for a few frames
/// after they leave — a value change, a focus highlight — and those animations write into the row:
/// freeing it straight away is the heap-use-after-free that killed the app whenever the list was
/// rebuilt (a search starting, a kind changing). They are freed with the page.
void retire(brls::List* page, std::vector<brls::View*>& keep)
{
    brls::Application::giveFocus(nullptr);

    while (page->getViewsCount() > 0)
    {
        keep.push_back(page->getChild(0));
        page->removeView(0, false);
    }
}

/// Frees what retire() kept.
void release(std::vector<brls::View*>& keep)
{
    for (brls::View* view : keep)
        delete view;
    keep.clear();
}

/// Is the focus somewhere inside this page? Asked before a rebuild, which deletes the rows, so the
/// page can put the focus back on one that exists afterwards: a screen whose focused row was deleted
/// answers nothing at all.
bool holdsFocus(brls::View* page)
{
    for (brls::View* view = brls::Application::getCurrentFocus(); view; view = view->getParent())
        if (view == page)
            return true;
    return false;
}

/// What the game download is doing. The transfer runs on the worker, so these are the only things it
/// touches: a percentage and whether it is still going. The page reads them while it draws.
std::atomic<bool> installing { false };
std::atomic<int> installPercent { 0 };
std::string installError;

/// Downloads the game and puts it in place. `done` runs on the UI thread with what happened.
void installTheGame(std::function<void(bool, std::string)> done)
{
    if (installing.exchange(true))
        return;

    installPercent = 0;
    installError.clear();

    Worker::get().post(
        [] {
            GameRelease release;
            std::string error;
            bool ok = latestGameRelease(release, error);
            if (ok)
            {
                const uint64_t expected = release.bytes;
                ok = installGame(release, [expected](double part) {
                    installPercent = (int)(part * 100.0);
                    (void)expected;
                }, error);
            }
            installError = error;
            installing   = false;
        },
        [done] {
            const bool ok = installError.empty();
            const std::string error = installError;
            if (done)
                done(ok, error);
        });
}

/// Pictures by path, each loaded once. A path that fails is remembered as failed too: retrying a
/// missing or broken file in draw() on every frame is a freeze, which is exactly what a bad icon used
/// to look like — the app stopped instead of drawing nothing there.
std::map<std::string, int>& pictures()
{
    static std::map<std::string, int> cache;
    return cache;
}

int picture(NVGcontext* vg, const std::string& file)
{
    if (file.empty())
        return 0;

    auto& cache = pictures();
    auto found  = cache.find(file);
    if (found != cache.end())
        return found->second;

    const int image = nvgCreateImage(vg, file.c_str(), NVG_IMAGE_NEAREST);
    cache[file]     = image;
    // A console has no terminal: a picture that will not load says so here instead of appearing as
    // an empty tile with nothing to go on.
    if (image == 0)
        log("picture: %s did not load", file.c_str());
    return image;
}

/// The rows of a chooser ignore the button that opened the page for the first frames. The press is
/// still down when the page appears, and acting on it makes a chooser pick its first row and close in
/// the same frame it opened — which is exactly what the picture picker did.
class Gate
{
  public:
    /// True once the page has settled and nobody has chosen yet. A held button reaches a row more
    /// than once — two pops from one press took the chooser *and* the screen under it away, which is
    /// what left the app on a page with no focus.
    bool ready() const { return this->isOpen && !this->isUsed; }
    void use() { this->isUsed = true; }

  private:
    friend class ChooserPage;
    bool isOpen = false;
    bool isUsed = false;
};

/// A row with a picture: its name, a line under it, and what it is (in use, change). Drawn here
/// rather than as a list item because a list item sizes its picture from the row height (so it sits
/// off-centre and can spill past the focus ring) and draws its description outside that ring.
class Row : public brls::View
{
  public:
    /// `iconSide` and `letter`: a bigger picture than the pickers want (an installed pack's own), and
    /// what to draw in the tile when there is none — "+" for the row that adds one.
    Row(std::string file, std::string title, std::string detail, std::string value,
        std::function<void()> onClick, std::shared_ptr<Gate> gate = nullptr, unsigned iconSide = 0,
        std::string letter = "")
        : gate(gate)
        , iconFile(std::move(file))
        , title(std::move(title))
        , detail(std::move(detail))
        , value(std::move(value))
        , onClick(std::move(onClick))
        , iconSide(iconSide)
        , letter(std::move(letter))
    {
        this->setHeight(this->detail.empty() ? 56 : 96);
        // A row that does nothing when picked has no OK hint: an installed pack's row is there to show
        // what is installed, and X removes it.
        if (this->onClick)
            this->registerAction("OK", brls::Key::A, [this] {
                if (this->gate)
                {
                    if (!this->gate->ready())
                        return true; // still opening, or already chosen: one press, one choice
                    this->gate->use();
                }
                if (this->onClick)
                    this->onClick();
                return true;
            });
    }

    View* getDefaultFocus() override { return this; }

    /// The picture comes from the internet (a Modrinth project's icon): drawn once it has arrived, a
    /// letter tile until then.
    void setRemote(std::string url)
    {
        this->remote = std::move(url);
        pictures::request(this->remote);
    }

    /// The picture a row wears can be worked out later — a pack's own `pack.png`, a project's icon
    /// looked up by the file's hash. The slot fills in and the row draws it from then on.
    void setIconSlot(std::shared_ptr<icons::Slot> slot)
    {
        this->iconSlot = std::move(slot);
        this->invalidate();
    }

    /// What a row shows can change under it (a picture picked, a name edited): update it in place.
    void set(std::string file, std::string title, std::string detail, std::string value)
    {
        this->iconFile = std::move(file);
        this->title    = std::move(title);
        this->detail   = std::move(detail);
        this->value    = std::move(value);
        this->setHeight(this->detail.empty() ? 56 : 96);
        this->invalidate();
    }

    void draw(NVGcontext* vg, int x, int y, unsigned width, unsigned height, brls::Style* style,
        brls::FrameContext* ctx) override
    {
        // A row with one line of text needs less room: 56 with the picture inside it.
        const int iconSize = this->iconSide ? (int)this->iconSide : (this->detail.empty() ? 40 : 56);
        const int iconX    = x + 16;
        // Exactly centred in the row, whatever the row's height is.
        const int iconY = y + ((int)height - iconSize) / 2;

        // A picture that arrived later comes as a file on the card (a pack's own `pack.png`) or as an
        // address (a project's icon, in whatever format Modrinth served).
        const std::string fromSlot = this->iconSlot ? this->iconSlot->path : "";
        const std::string url      = this->iconSlot && !this->iconSlot->url.empty() ? this->iconSlot->url
                                                                                   : this->remote;
        const std::string local    = fromSlot.empty() ? this->iconFile : fromSlot;
        const int image            = local.empty() ? pictures::texture(url) : picture(vg, local);
        // The "+" of Browse Content has neither a picture nor an address, and still wants a tile.
        const bool tile = !this->letter.empty() || !this->remote.empty();
        nvgBeginPath(vg);
        nvgRect(vg, (float)iconX, (float)iconY, (float)iconSize, (float)iconSize);
        if (this->iconFile.empty() && !tile)
            nvgFillColor(vg, nvgRGBA(0, 0, 0, 0));
        else if (image != 0)
            nvgFillPaint(vg,
                nvgImagePattern(vg, (float)iconX, (float)iconY, (float)iconSize, (float)iconSize,
                    0.0f, image, 1.0f));
        else
            nvgFillColor(vg, nvgRGBA(0, 255, 204, 46));
        nvgFill(vg);

        if (image == 0 && tile)
        {
            // A letter where the picture will be, so the row still reads as the same project.
            nvgFontFaceId(vg, ctx->fontStash->regular);
            nvgFontSize(vg, (float)iconSize * 0.5f);
            nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
            nvgFillColor(vg, nvgRGBA(0, 255, 204, 150));
            const std::string letter = !this->letter.empty() ? this->letter
                : (this->title.empty() ? "?" : this->title.substr(0, 1));
            nvgText(vg, (float)(iconX + iconSize / 2), (float)(iconY + iconSize / 2), letter.c_str(),
                nullptr);
        }

        const float textX = (float)(iconX + iconSize + 18);
        nvgFontFaceId(vg, ctx->fontStash->regular);
        nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);

        nvgFontSize(vg, 26.0f);
        nvgFillColor(vg, ctx->theme->textColor);
        nvgText(vg, textX, this->detail.empty() ? (float)y + height / 2.0f : (float)y + height * 0.38f,
            this->title.c_str(), nullptr);

        if (!this->detail.empty())
        {
            nvgFontSize(vg, 19.0f);
            nvgFillColor(vg, ctx->theme->descriptionColor);
            nvgText(vg, textX, (float)y + height * 0.68f, this->detail.c_str(), nullptr);
        }

        if (!this->value.empty())
        {
            nvgFontSize(vg, 20.0f);
            nvgTextAlign(vg, NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
            nvgFillColor(vg, ctx->theme->listItemValueColor);
            nvgText(vg, (float)(x + width) - 24.0f, (float)y + height / 2.0f, this->value.c_str(),
                nullptr);
        }
    }

  private:
    // Held, not pointed at: the rows outlive the function that made the page, and a gate on its
    // stack was gone by the time the first frame asked whether it was open.
    std::shared_ptr<Gate> gate;
    std::string iconFile, remote, title, detail, value;
    std::function<void()> onClick;
    unsigned iconSide = 0;
    std::string letter;
    std::shared_ptr<icons::Slot> iconSlot;
};

/// A picture an instance can wear: none, one of the launcher's, or one from the SD card.
struct Choice
{
    std::string label;   // what the picker calls it
    std::string value;   // what the instance keeps, and what "in use" is compared with
    std::string picture; // the file to draw, empty for none
};

std::string capitalised(const std::string& text)
{
    std::string out = text;
    if (!out.empty())
        out[0] = (char)std::toupper((unsigned char)out[0]);
    return out;
}

/// A picture's name without its extension: "Ancient Debris.png" reads "Ancient Debris", and a
/// lowercase one is capitalised so the list does not start every row in lowercase.
std::string pictureName(const std::string& file)
{
    std::string name = file;
    if (endsWith(name, ".png"))
        name = name.substr(0, name.size() - 4);
    return capitalised(name);
}

/// The PNGs in a folder, in name order. Nothing is listed in the code: a file dropped into either
/// folder is offered the next time the picker opens.
std::vector<std::string> picturesIn(const std::string& folder)
{
    std::vector<std::string> names;
    for (const std::string& file : listDir(folder))
        if (endsWith(file, ".png"))
            names.push_back(file);

    std::sort(names.begin(), names.end(), [](const std::string& a, const std::string& b) {
        return lower(a) < lower(b);
    });
    return names;
}

/// The pictures on offer: the ones packed into the app first (`romfs/img/icons`), then the SD card's
/// `switch/horizon/icons`. PNG only: a picture dropped in as a phone photo is tens of megabytes
/// decoded, which the console takes seconds over — it reads as a freeze, so those are not offered.
std::vector<Choice> iconChoices()
{
    std::vector<Choice> choices;
    choices.push_back({ "None", "", "" });

    for (const std::string& file : picturesIn(asset("img/icons")))
        choices.push_back({ pictureName(file), file.substr(0, file.size() - 4),
            asset("img/icons/" + file) });

    for (const std::string& file : picturesIn(path("icons")))
        choices.push_back(
            { pictureName(file), path("icons") + "/" + file, path("icons") + "/" + file });

    return choices;
}

/// What the instance is wearing now, in words: "None", "Grass", "Ancient Debris".
std::string pictureLabel(const Instance& instance)
{
    if (instance.icon.empty())
        return "None";

    const bool fromCard = instance.icon.find('/') != std::string::npos
        || instance.icon.find(':') != std::string::npos;
    if (!fromCard)
        return capitalised(instance.icon);

    const size_t slash = instance.icon.find_last_of('/');
    return pictureName(slash == std::string::npos ? instance.icon : instance.icon.substr(slash + 1));
}

/// A list of rows to choose from. It takes the first choice and nothing else, and leaves itself a
/// frame later: one press reached more than one row (a held button is dispatched again), and two pops
/// from a single press took the chooser *and* the screen under it away, leaving the app with no focus.
class ChooserPage : public brls::List
{
  public:
    explicit ChooserPage(std::function<void(std::string)> done)
        : done(std::move(done))
    {
    }

    /// The rows ask this. Only the first call counts.
    void choose(const std::string& value)
    {
        if (this->chosen)
            return;
        this->chosen = true;
        this->value  = value;
    }

    /// Rows stay inert until the button that opened the page is released.
    std::shared_ptr<Gate> gate() const { return this->gateState; }

    void frame(brls::FrameContext* ctx) override
    {
        if (++this->frames > 2)
            this->gateState->isOpen = true;

        if (this->chosen && !this->leaving)
        {
            this->leaving = true;
            // The callback outlives this page: popView deletes it.
            std::function<void(std::string)> callback = this->done;
            const std::string chosen                  = this->value;
            brls::Application::popView(brls::ViewAnimation::FADE,
                [callback, chosen] {
                    if (callback)
                        callback(chosen);
                });
        }

        brls::List::frame(ctx);
    }

  private:
    std::shared_ptr<Gate> gateState = std::make_shared<Gate>();
    std::function<void(std::string)> done;
    std::string value;
    bool chosen   = false;
    bool leaving  = false;
    uint64_t frames = 0;
};

/// A page of rows to pick from, pushed over the screen that asked for it. `fill` adds the rows; they
/// ask `page->choose(value)`, and `done` is called with the first choice once the page has gone.
void pushChoices(const std::string& heading, const std::string& note,
    std::function<void(std::string)> done, std::function<void(ChooserPage*)> fill)
{
    ChooserPage* page = new ChooserPage(std::move(done));
    page->setMargins(24, 24, 24, 24);
    if (!heading.empty())
        page->addView(new brls::Header(heading));
    if (!note.empty())
        page->addView(ui::text(note, true, 16));

    fill(page);

    brls::Application::pushView(page);
    bindBack(page);
}

/// A page of plain choices — a kind to browse, a world, an account, a theme. It is the same page the
/// picture picker uses, so every list behaves alike and none of them is the framework's dropdown,
/// whose callback can outlive what it points at (that was the Mods kind switch crashing the app).
void pushTextChooser(const std::string& heading, const std::string& note,
    const std::vector<std::string>& items, unsigned current, std::function<void(unsigned)> pick)
{
    pushChoices(heading, note,
        [pick](std::string value) {
            if (pick)
                pick((unsigned)std::stoul(value));
        },
        [items, current](ChooserPage* page) {
            for (size_t i = 0; i < items.size(); i++)
            {
                const std::string index = std::to_string(i);
                page->addView(new Row("", items[i], "", i == current ? "Selected" : "",
                    [page, index] { page->choose(index); }, page->gate()));
            }
        });
}

/// The page of pictures an instance can wear, `current` marked "in use"; `pick` gets what was chosen.
void pushPictureChooser(const std::string& current, std::function<void(std::string)> pick)
{
    log("pictures: %zu on offer", iconChoices().size());

    pushChoices("Picture", "PNG files in sdmc:/switch/horizon/icons/ are listed too.", std::move(pick),
        [current](ChooserPage* page) {
            for (const Choice& choice : iconChoices())
            {
                const std::string value = choice.value;
                page->addView(new Row(choice.picture, choice.label, "",
                    value == current ? "In use" : "",
                    [page, value] { page->choose(value); }, page->gate()));
            }
        });
}

/// The page of instances to play, `current` marked; `pick` gets the instance's id.
void pushInstanceChooser(const std::string& current, std::function<void(std::string)> pick)
{
    pushChoices("Instance", "Which one Play starts.", std::move(pick),
        [current](ChooserPage* page) {
            for (const Instance& candidate : Config::get().instances)
            {
                const std::string id = candidate.id;
                page->addView(new Row(ui::iconPath(candidate), candidate.name,
                    ui::playtimeText(candidate.played), candidate.id == current ? "Playing" : "",
                    [page, id] { page->choose(id); }, page->gate()));
            }
        });
}

} // namespace

// The tabs are built once and kept alive, so a change made on one is invisible on the other until
// they are told: these are the two that show instance data.
namespace
{
PlayPage* livePlay           = nullptr;
InstancesPage* liveInstances = nullptr;
} // namespace

void refreshPages()
{
    if (livePlay)
        livePlay->refresh();
    if (liveInstances)
        liveInstances->refresh();
}

// ----- Play ----------------------------------------------------------------------------------

PlayPage::PlayPage()
{
    this->setMargins(24, 24, 24, 24);
    livePlay = this;
    this->rebuild();
}

PlayPage::~PlayPage()
{
    if (livePlay == this)
        livePlay = nullptr;
    this->alive->flag = false;
    release(this->retired);
}

void PlayPage::refresh()
{
    auto& config       = Config::get();
    Instance* instance = config.current();
    if (!instance || !this->pickerRow)
    {
        this->rebuild();
        return;
    }

    static_cast<Row*>(this->pickerRow)
        ->set(ui::iconPath(*instance), instance->name, ui::playtimeText(instance->played),
            config.instances.size() > 1 ? "Change" : "");
}

void PlayPage::rebuild()
{
    log("page: play");
    this->pickerRow        = nullptr;
    this->playButton       = nullptr;
    this->buttonIsProgress = false;
    retire(this, this->retired);

    auto& config = Config::get();
    Instance* instance = config.current();

    this->addView(new brls::Header("Play"));
    if (!instance)
    {
        this->addView(ui::text("There is no instance yet. Make one on the Instances tab."));
        return;
    }

    const std::string id = instance->id;

    // The instance this launcher would start: its picture, its name, how long it has been played.
    // Picking the row picks another, with the same pictures the Instances tab shows; changing them
    // is that tab's job.
    brls::View* picker = new Row(ui::iconPath(*instance), instance->name,
        ui::playtimeText(instance->played), config.instances.size() > 1 ? "Change" : "",
        [this, id] {
            pushInstanceChooser(id, [this](std::string chosen) {
                auto& config    = Config::get();
                config.selected = chosen;
                config.save();
                this->refresh();
            });
        });
    this->addView(picker);
    this->pickerRow = picker;

    // Play.
    brls::Button* play = new brls::Button(brls::ButtonStyle::PRIMARY);
    play->setLabel("Play");
    // A button in a list keeps no height of its own: without this it is a line.
    play->setHeight(96);
    // Which instance, read when the button is pressed: switching instance refreshes this page in
    // place, and a captured id would start the one that was selected before the switch.
    play->getClickEvent()->subscribe([this](brls::View*) { this->play(Config::get().selected); });
    this->addView(play);
    this->playButton = play;

    // The arguments every instance gets on top of its own.
    const std::string arguments = trim(config.globalArgs);
    this->addView(ui::item("Global arguments",
        arguments.empty() ? "None. Whatever goes here is added to every instance's command line."
                          : arguments,
        [this] { this->askArguments(); }));
}

void PlayPage::install(const std::string& instanceId)
{
    brls::Application::notify("Fetching the latest release…");

    installTheGame([this, instanceId](bool ok, std::string error) {
        if (!ok)
        {
            ui::alert("The game could not be installed: " + error);
            return;
        }

        brls::Application::notify("The game is installed");
        this->play(instanceId);
    });
}

void PlayPage::frame(brls::FrameContext* ctx)
{
    // While a download runs the Play button says how far it has got: the page is not rebuilt under it.
    if (this->playButton)
    {
        if (installing)
        {
            this->playButton->setLabel(
                "Downloading… " + std::to_string(installPercent.load()) + "%");
            this->buttonIsProgress = true;
        }
        else if (this->buttonIsProgress)
        {
            this->playButton->setLabel("Play");
            this->buttonIsProgress = false;
        }
    }

    brls::List::frame(ctx);
}

void PlayPage::play(const std::string& instanceId)
{
    auto& config = Config::get();
    Instance* instance = config.find(instanceId);
    if (!instance)
        return;

    // Nothing to start yet: the launcher is the installer too, so Play offers to fetch the game
    // rather than sending the player off to find an .nro.
    if (!gameInstalled())
    {
        ui::confirm(
            "The game isn't on this console yet.\n\nDownload the latest release (about 90 MB) and "
            "install it now?",
            [this, instanceId] { this->install(instanceId); }, "Download");
        return;
    }

    // Written down before the hand-over: the launcher isn't running while the game is, so this is
    // the only way its playtime gets counted.
    config.beginSession(instanceId);

    std::string error;
    if (!ui::launchGame(*instance, error))
    {
        config.endSession();
        ui::alert(error);
    }
}

void PlayPage::askArguments()
{
    auto& config = Config::get();
    ui::ask("Java Arguments", "Added to the game's command line", config.globalArgs, 256,
        [this](std::string text) {
            auto& config = Config::get();
            config.globalArgs = trim(text);
            config.save();
            this->rebuild();
        });
}

// ----- Instances -----------------------------------------------------------------------------

InstancesPage::InstancesPage()
{
    this->setMargins(24, 24, 24, 24);
    liveInstances = this;
    this->rebuild();
}

InstancesPage::~InstancesPage()
{
    if (liveInstances == this)
        liveInstances = nullptr;
    this->alive->flag = false;
    release(this->retired);
}

void InstancesPage::refresh()
{
    auto& config = Config::get();
    if (this->rows.size() != config.instances.size())
    {
        this->rebuild();
        return;
    }

    for (size_t i = 0; i < config.instances.size(); i++)
    {
        const Instance& instance = config.instances[i];
        static_cast<Row*>(this->rows[i])
            ->set(ui::iconPath(instance), instance.name, ui::playtimeText(instance.played),
                instance.id == config.selected ? "Selected" : "");
    }
}

void InstancesPage::rebuild()
{
    const bool hadFocus = holdsFocus(this);
    log("page: instances");
    this->rows.clear();
    retire(this, this->retired);

    auto& config = Config::get();

    this->addView(new brls::Header("Instances"));
    this->addView(ui::text(
        "Each instance keeps its own worlds, resource packs, shader packs, mods and arguments. The "
        "one marked Selected is what Play starts.",
        true, 18));

    for (const Instance& instance : config.instances)
    {
        const std::string id = instance.id;
        brls::View* row     = new Row(ui::iconPath(instance), instance.name,
                ui::playtimeText(instance.played), instance.id == config.selected ? "Selected" : "",
                [this, id] { this->edit(id); });
        this->addView(row);
        this->rows.push_back(row);
    }

    this->addView(ui::item("New instance…", "Another way to play, with its own folder.",
        [this] { this->create(); }));

    if (hadFocus)
        this->focusFirst();
}

void InstancesPage::create()
{
    ui::ask("New instance", "Its name", "", 48, [this](std::string name) {
        if (trim(name).empty())
            return;

        auto& config = Config::get();
        const std::string id = config.add(trim(name));
        config.selected = id;
        config.save();
        this->rebuild();
        // New rows: the old ones, and whatever had focus among them, are gone.
        this->focusFirst();
        brls::Application::notify("Instance created");
        refreshPages();
    });
}

void InstancesPage::select(const std::string& instanceId)
{
    auto& config = Config::get();
    config.selected = instanceId;
    config.save();
    refreshPages();
    brls::Application::notify("Play starts " + config.find(instanceId)->name);
}

void InstancesPage::edit(const std::string& instanceId)
{
    auto& config = Config::get();
    Instance* instance = config.find(instanceId);
    if (!instance)
        return;

    // The edit screen: its own list, pushed over the tabs.
    class Edit : public brls::List
    {
      public:
        explicit Edit(const std::string& id)
            : id(id)
        {
            auto& config = Config::get();
            Instance* instance = config.find(id);
            if (!instance)
                return;

            this->setMargins(24, 24, 24, 24);
            this->addView(new brls::Header(instance->name));

            name = new Field("Name", instance->name, "What this instance is called",
                "Shown here and on the Play tab.", 48, {});
            this->addView(name);

            // The picture: the launcher's own, one from the SD card's icons folder, or none. It opens
            // a page of the pictures themselves, so the choice is not a name read blind.
            picture = new Row(ui::iconPath(*instance), pictureLabel(*instance), "", "Choose",
                [this, id] { this->choosePicture(id); });
            this->addView(picture);

            arguments = new Field("Extra arguments", instance->args, "None",
                "Added after the global arguments on the Play tab.", 256, {});
            this->addView(arguments);

            this->addView(ui::text(ui::playtimeText(instance->played) + " · " +
                    gameDirOf(instance->id),
                true, 16));

            if (instance->id != config.selected)
                this->addView(ui::item("Use this instance", "Play starts it from now on.",
                    [this, id] {
                        this->apply(id);
                        Config::get().selected = id;
                        Config::get().save();
                        brls::Application::notify("That is the instance Play starts");
                        this->leave();
                    }));

            this->addView(ui::item("Done", "Keep these settings.", [this, id] {
                brls::Application::notify(this->apply(id) ? "Saved" : "The card would not take it");
                this->leave();
            }));

            if (config.instances.size() > 1)
                this->addView(ui::item("Delete this instance",
                    "Removes its worlds, packs and mods too.", [this, id] {
                        brls::Application::popView(brls::ViewAnimation::FADE, [id] {
                            if (InstancesPage* page = live())
                                page->remove(id);
                        });
                    }));
        }

        /// Writes what the fields hold, without leaving this screen. False when the card would not
        /// take it, so the screen can say so instead of claiming it is saved.
        bool apply(const std::string& instanceId)
        {
            auto& config = Config::get();
            Instance* instance = config.find(instanceId);
            if (!instance)
                return false;

            if (name && !trim(name->getValue()).empty())
                instance->name = trim(name->getValue());
            if (arguments)
                instance->args = trim(arguments->getValue());

            return config.save();
        }

        /// Leaves this screen and refreshes the pages behind it, once the pop has finished: rebuilding
        /// them while their focused row is being handed back leaves the console with nothing listening
        /// but Exit and the frame counter.
        void leave()
        {
            // A held button reaches this twice; the second pop would take the page underneath too.
            if (this->left)
                return;
            this->left = true;

            brls::Application::popView(brls::ViewAnimation::FADE, [] { refreshPages(); });
        }

        /// The pictures on offer, each drawn, so the choice is made by looking at it. Picking one
        /// saves it at once and the row behind shows it as soon as this page pops.
        void choosePicture(const std::string& instanceId)
        {
            const Instance* instance = Config::get().find(instanceId);
            if (!instance)
                return;
            const std::string current = instance->icon;

            pushPictureChooser(current, [this, instanceId](std::string value) {
                this->usePicture(instanceId, value);
            });
        }

        void usePicture(const std::string& instanceId, const std::string& value)
        {
            auto& config      = Config::get();
            Instance* instance = config.find(instanceId);
            if (!instance)
                return;

            instance->icon = value;
            if (!config.save())
                log("picture: %s could not be saved", instanceId.c_str());
            log("picture: %s now wears \"%s\"", instanceId.c_str(), value.c_str());
            log("picture: the file holds \"%s\"", config.storedPicture(instanceId).c_str());

            // The chooser has already popped itself: this only has to bring the row and the pages up
            // to date. Popping here took the editor away as well.
            if (this->picture)
                this->picture->set(ui::iconPath(*instance), pictureLabel(*instance), "", "Choose");

            refreshPages();
        }

        static InstancesPage*& live()
        {
            static InstancesPage* page = nullptr;
            return page;
        }

        std::string id;
        bool left         = false;
        Row* picture      = nullptr;
        Field* name       = nullptr;
        Field* arguments  = nullptr;
    };

    Edit::live() = this;
    Edit* edit = new Edit(instanceId);
    brls::Application::pushView(edit);
    bindSignIn(edit);
    bindBack(edit);
}

void InstancesPage::focusFirst() { brls::Application::giveFocus(this); }

void InstancesPage::remove(const std::string& instanceId)
{
    auto& config = Config::get();
    Instance* instance = config.find(instanceId);
    if (!instance)
        return;

    const std::string name   = instance->name;
    const std::string folder = gameDirOf(instanceId);

    ui::confirm("Delete \"" + name + "\"?\n\n" + folder + " and everything in it, worlds included.",
        [this, instanceId, name] {
            ui::confirm("Really delete \"" + name + "\"? This can't be undone.",
                [this, instanceId] {
                    if (Config::get().remove(instanceId))
                    {
                        this->rebuild();
                        refreshPages();
                        this->focusFirst();
                        brls::Application::notify("Deleted");
                    }
                    else
                        ui::alert("The last instance can't be deleted.");
                },
                "Delete");
        },
        "Continue");
}

// ----- Mods ----------------------------------------------------------------------------------

/// The words on a sub-tab, which are not the same as the prose's: the game's screens say "Resource
/// Packs" in a heading and "resource packs" in a sentence.
const char* tabLabel(Kind kind)
{
    switch (kind)
    {
        case Kind::Mod:
            return "Mods";
        case Kind::ResourcePack:
            return "Resource Packs";
        case Kind::ShaderPack:
            return "Shader Packs";
        case Kind::DataPack:
            return "Data Packs";
        default:
            return "";
    }
}

/// A "<" or ">" at the end of the tab bar: the button that walks the sub-tabs.
void chevron(NVGcontext* vg, float x, float middle, float size, bool left, NVGcolor color)
{
    const float tip = left ? -size * 0.5f : size * 0.5f;
    nvgBeginPath(vg);
    nvgMoveTo(vg, x - tip, middle - size);
    nvgLineTo(vg, x + tip, middle);
    nvgLineTo(vg, x - tip, middle + size);
    nvgStrokeWidth(vg, 2.5f);
    nvgStrokeColor(vg, color);
    nvgStroke(vg);
}

/// The sub-tabs across the top of the Mods tab, the way the console's own screens draw them: the four
/// names in a row with the one in use picked out in the accent colour and underlined, and a chevron at
/// each end for L and R. Drawn here rather than as list rows because a row is a whole line.
class ContentTabs : public brls::View
{
  public:
    ContentTabs(const std::vector<std::string>& labels, unsigned active)
        : labels(labels)
        , active(active)
    {
        this->setHeight(52);
    }

    void setActive(unsigned index)
    {
        if (index == this->active)
            return;
        this->active = index;
        this->invalidate(true);
    }

    void draw(NVGcontext* vg, int x, int y, unsigned width, unsigned height, brls::Style* style,
        brls::FrameContext* ctx) override
    {
        if (this->labels.empty() || width == 0)
            return;

        nvgFontFaceId(vg, ctx->fontStash->regular);
        nvgFontSize(vg, 21.0f);
        nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);

        // Measured, so the row of names sits centred whatever they say, and the underline is as wide
        // as the name above it.
        const float gap = 38.0f;
        std::vector<float> widths(this->labels.size(), 0.0f);
        float total = 0.0f;
        for (size_t i = 0; i < this->labels.size(); i++)
        {
            float bounds[4];
            nvgTextBounds(vg, 0.0f, 0.0f, this->labels[i].c_str(), nullptr, bounds);
            widths[i] = bounds[2] - bounds[0];
            total += widths[i];
        }
        total += gap * (float)(this->labels.size() - 1);

        float left = (float)x + ((float)width - total) / 2.0f;
        const float textY = (float)y + (float)height * 0.45f;
        const float lineY = (float)y + (float)height - 14.0f;

        for (size_t i = 0; i < this->labels.size(); i++)
        {
            const bool on = i == this->active;
            const NVGcolor ink = on ? ctx->theme->activeTabColor : ctx->theme->descriptionColor;

            nvgFillColor(vg, ink);
            nvgText(vg, left, textY, this->labels[i].c_str(), nullptr);

            if (on)
            {
                nvgBeginPath(vg);
                nvgRoundedRect(vg, left - 6.0f, lineY, widths[i] + 12.0f, 3.5f, 1.75f);
                nvgFillColor(vg, ink);
                nvgFill(vg);
            }

            left += widths[i] + gap;
        }

        // The buttons at either end, greyed: the hints at the bottom say what they are for.
        const NVGcolor dim = ctx->theme->descriptionColor;
        chevron(vg, (float)x + 18.0f, textY, 6.0f, true, dim);
        chevron(vg, (float)x + (float)width - 18.0f, textY, 6.0f, false, dim);
    }

  private:
    std::vector<std::string> labels;
    unsigned active = 0;
};

/// Asks, then installs on the worker and remembers what the file came from, so the installed list can
/// show the project's name and picture instead of a file name. `done` runs on the UI thread with the
/// error, "" when it worked.
/// `done` runs on the UI thread with the error ("" when it worked) and the name of the file that
/// landed, so the page that asked can say so without reading the folder back.
void installHit(Kind kind, const std::string& instanceId, const std::string& world, const Hit& hit,
    AlivePtr alive, std::function<void(std::string, std::string)> done,
    const Version* version = nullptr)
{
    if (!hit.installable || !canInstall(kind))
    {
        ui::alert(hit.title + "\n\n" + hit.note);
        return;
    }

    const std::string folder = content::folder(kind, instanceId, world);
    if (folder.empty())
    {
        ui::alert(kind == Kind::DataPack ? "Pick a world first: a data pack goes into one."
                                         : "This kind can't be installed on the console.");
        return;
    }

    auto error = std::make_shared<std::string>();
    auto file  = std::make_shared<std::string>();

    const Version chosen = version ? *version : Version();
    const bool one       = version != nullptr;

    ui::confirm("Install \"" + hit.title + "\" into\n" + folder + "?",
        [hit, kind, instanceId, world, folder, alive, done, error, file, chosen, one] {
            Worker::get().post(
                [hit, kind, instanceId, world, folder, error, file, chosen, one] {
                    const bool ok = one ? launcher::installFile(chosen, folder, *file, *error)
                                        : launcher::install(hit, folder, *file, *error);
                    if (ok)
                        content::remember(kind, instanceId, world, *file, hit);
                },
                [hit, alive, done, error, file] {
                    if (!alive->ok())
                        return;

                    if (error->empty())
                        brls::Application::notify("Installed " + hit.title);
                    else
                        brls::Application::notify(hit.title + ": " + *error);

                    if (done)
                        done(*error, *file);
                });
        },
        "Install");
}

ModsPage::ModsPage()
    : brls::BoxLayout(brls::BoxLayoutOrientation::VERTICAL)
{
    this->setMargins(24, 24, 24, 24);

    std::vector<std::string> labels;
    for (Kind kind : contentKinds())
        labels.push_back(tabLabel(kind));

    this->bar = new ContentTabs(labels, this->active);
    this->addView(this->bar);

    this->list = new brls::List();
    this->list->setMargins(12, 0, 24, 0);
    this->addView(this->list, true);

    // L and R move between the sub-tabs. Nothing else in the launcher wants those two buttons: the
    // tabs down the side are switched by walking onto them.
    this->registerAction("Previous", brls::Key::L, [this] {
        this->step(-1);
        return true;
    });
    this->registerAction("Next", brls::Key::R, [this] {
        this->step(+1);
        return true;
    });

    // Y is multi-select: from there A picks rows, X deletes the picks, Y again puts it away.
    this->registerAction("Select", brls::Key::Y, [this] {
        this->selecting(!this->selecting_mode);
        return true;
    });

    this->rebuild();
}

ModsPage::~ModsPage()
{
    release(this->retired);
}

Kind ModsPage::kind() const { return contentKinds()[std::min(this->active, (unsigned)contentKinds().size() - 1)]; }

void ModsPage::willAppear(bool resetState)
{
    brls::BoxLayout::willAppear(resetState);

    // Browse Content installs into the folder this page lists, and a pop restores whatever had the
    // focus before the push — a row this rebuild replaces. Boring as it is, a page that has just
    // appeared starts again at the top of its list.
    this->rebuild();
    this->focusFirst();
}

void ModsPage::step(int direction)
{
    const int count = (int)contentKinds().size();
    const int next  = ((int)this->active + direction + count) % count;

    this->active = (unsigned)next;
    this->world.clear(); // a world is only a data pack's business

    if (ContentTabs* bar = dynamic_cast<ContentTabs*>(this->bar))
        bar->setActive(this->active);

    this->rebuild();
    this->focusFirst();
}

void ModsPage::focusFirst()
{
    // The list's own default focus is its content view, which draws a highlight around the whole
    // list: ask that for its first row instead.
    brls::View* focus = this->list ? this->list->getDefaultFocus() : nullptr;
    if (focus)
        focus = focus->getDefaultFocus();
    brls::Application::giveFocus(focus ? focus : this->list);
}

#ifdef HORIZON_DESKTOP
void ModsPage::selectForTest(size_t count)
{
    this->selecting_mode = true;
    this->selected.clear();
    for (size_t i = 0; i < count && i < this->items.size(); i++)
        this->selected.insert(this->items[i].file);
    this->rebuild();
    this->focusFirst();
}

void ModsPage::tabForTest(unsigned index)
{
    this->active = std::min(index, (unsigned)contentKinds().size() - 1);
    if (ContentTabs* bar = dynamic_cast<ContentTabs*>(this->bar))
        bar->setActive(this->active);
    this->rebuild();
    this->focusFirst();
}
#endif

void ModsPage::rebuild()
{
    log("page: mods, %s", tabLabel(this->kind()));
    retire(this->list, this->retired);

    Instance* instance   = Config::get().current();
    const std::string id = instance ? instance->id : "";
    const Kind kind      = this->kind();

    // Data packs go into one of the instance's worlds, so that tab picks one before it lists or
    // installs anything — the row above Browse Content, which installs into the world it names.
    bool worldMissing = false;
    if (kind == Kind::DataPack)
    {
        const std::vector<std::string> names = instance ? worlds(gameDirOf(id))
                                                        : std::vector<std::string>();
        if (names.empty())
            worldMissing = true;
        else
        {
            if (std::find(names.begin(), names.end(), this->world) == names.end())
                this->world = names.front();

            this->list->addView(ui::item("World", "Data packs go into " + this->world + ".",
                [this, names] { this->pickWorld(names); }, this->world));
        }
    }

    // Browse Content: on a tab with nothing installed it is the only useful row, so it sits first —
    // under the world on the tab where the world decides where it installs.
    std::string browseNote = "Search Modrinth for " + std::string(kindLabel(kind)) + " and add one.";
    if (kind == Kind::DataPack && !this->world.empty())
        browseNote = "Search Modrinth for data packs; they go into " + this->world + ".";

    this->list->addView(new Row("", "Browse Content", browseNote, "",
        [this] { this->openBrowse(); }, nullptr, 56, "+"));

    this->list->addView(new brls::Header(this->selecting_mode
            ? "Installed — A picks, X deletes"
            : "Installed"));

    this->items =
        instance ? content::installed(kind, id, this->world) : std::vector<content::Item>();
    const std::vector<content::Item>& items = this->items;
    this->rows.clear();

    log("page: mods, %s: %zu installed", tabLabel(kind), items.size());

    if (worldMissing)
        this->list->addView(ui::text("Play a world once, then come back: a data pack goes into one.",
            true, 17));
    else if (items.empty())
        this->list->addView(
            ui::text("Nothing installed yet. Browse Content adds the first one.", true, 17));

    for (const content::Item& item : items)
    {
        // A picture when the launcher knows the project, its first letter when it doesn't; the file
        // name under it, because two versions of one pack look the same otherwise.
        auto* row = new Row("", item.title, ellipsis(item.file, 52), marker(item, this->selected),
            nullptr, nullptr, 64, item.title.empty() ? "?" : item.title.substr(0, 1));
        row->setIconSlot(icons::request(kind, id, this->world, item.file));

        const std::string file  = item.file;
        const std::string title = item.title;
        row->registerAction("OK", brls::Key::A, [this, file] {
            this->toggle(file);
            return true;
        });
        row->registerAction("Delete", brls::Key::X, [this, file, title] {
            this->remove(file, title);
            return true;
        });

        this->rows[file] = row;
        this->list->addView(row);
    }
}

/// What a row shows on its right: whether it is picked, or how big it is.
std::string ModsPage::marker(const content::Item& item, const std::set<std::string>& selected)
{
    if (selected.count(item.file) > 0)
        return "Selected";
    return item.bytes != 0 ? humanSize(item.bytes) : "";
}

void ModsPage::toggle(const std::string& file)
{
    // Picking a row is what multi-select is: Y is for starting and stopping it explicitly.
    this->selecting_mode = true;
    if (!this->selected.erase(file))
        this->selected.insert(file);

    for (const content::Item& item : this->items)
    {
        auto found = this->rows.find(item.file);
        if (found == this->rows.end())
            continue;

        if (Row* row = dynamic_cast<Row*>(found->second))
            row->set("", item.title, ellipsis(item.file, 52), marker(item, this->selected));
    }
}

void ModsPage::selecting(bool on)
{
    this->selecting_mode = on;
    if (!on)
        this->selected.clear();

    this->rebuild();
    this->focusFirst();
}

void ModsPage::pickWorld(const std::vector<std::string>& names)
{
    unsigned at = 0;
    for (size_t i = 0; i < names.size(); i++)
        if (names[i] == this->world)
            at = (unsigned)i;

    pushTextChooser("World", "Which world the data packs go into.", names, at,
        [this, names](unsigned index) {
            this->world = names[index];
            this->rebuild();
            this->focusFirst();
        });
}

void ModsPage::remove(const std::string& file, const std::string& title)
{
    Instance* instance = Config::get().current();
    if (!instance)
        return;

    const Kind kind          = this->kind();
    const std::string id     = instance->id;
    const std::string world  = this->world;
    const std::string folder = content::folder(kind, id, world);
    if (folder.empty())
        return;

    // X on a picked row deletes the picks; otherwise just the row it is on.
    std::vector<std::string> files;
    if (this->selecting_mode && !this->selected.empty())
        files.assign(this->selected.begin(), this->selected.end());
    else
        files.push_back(file);

    std::string question = files.size() == 1
        ? "Delete \"" + title + "\"?\n\n" + file + " leaves " + folder + "."
        : "Delete " + std::to_string(files.size()) + " files?";
    for (size_t i = 1; i < files.size(); i++)
        question += "\n" + files[i];

    ui::confirm(question,
        [this, kind, id, world, files, folder] {
            size_t gone = 0;
            for (const std::string& name : files)
            {
                if (!removeTree(folder + "/" + name))
                    continue;
                content::forget(kind, id, world, name);
                this->selected.erase(name);
                gone++;
            }

            if (gone == 0)
            {
                ui::alert("Could not delete those files.");
                return;
            }
            if (this->selected.empty())
                this->selecting_mode = false;

            brls::Application::notify(gone == 1 ? "Deleted"
                                               : "Deleted " + std::to_string(gone) + " files");
            this->rebuild();
            this->focusFirst();
        },
        "Delete");
}

// ----- One project, up close ------------------------------------------------------------------

/// A project's picture, with a letter on a tile until it arrives — or when it has none.
class IconView : public brls::View
{
  public:
    IconView(std::string url, std::string letter, unsigned side)
        : url(std::move(url))
        , letter(std::move(letter))
    {
        this->setWidth(side);
        this->setHeight(side);
        pictures::request(this->url);
    }

    void draw(NVGcontext* vg, int x, int y, unsigned width, unsigned height, brls::Style* style,
        brls::FrameContext* ctx) override
    {
        const float side  = (float)std::min(width, height);
        const int picture = pictures::texture(this->url);

        nvgBeginPath(vg);
        nvgRect(vg, (float)x, (float)y, side, side);

        if (picture != 0)
            nvgFillPaint(vg, nvgImagePattern(vg, (float)x, (float)y, side, side, 0.0f, picture, 1.0f));
        else
            nvgFillColor(vg, nvgRGBA(0, 255, 204, 46));
        nvgFill(vg);

        if (picture == 0)
        {
            nvgFontFaceId(vg, ctx->fontStash->regular);
            nvgFontSize(vg, side * 0.42f);
            nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
            nvgFillColor(vg, nvgRGBA(0, 255, 204, 150));
            nvgText(vg, (float)x + side / 2, (float)y + side / 2, this->letter.c_str(), nullptr);
        }
    }

  private:
    std::string url, letter;
};

/// A project's description drawn the way a console can draw it: headings bigger, bold and italic where
/// the Markdown says so, bullets of their own, paragraphs wrapped to the box. It scrolls itself — the
/// page sends Up and Down — and glides to where it was sent instead of jumping there.
class RichText : public brls::View
{
  public:
    explicit RichText(std::string value)
        : markdown(std::move(value))
    {
        this->blocks = markdownBlocks(this->markdown);
    }

    void setText(std::string value)
    {
        this->markdown  = std::move(value);
        this->blocks    = markdownBlocks(this->markdown);
        this->laidWidth = 0.0f;
        this->target    = 0.0f;
        this->offset    = 0.0f;
        this->content   = 0.0f;
        this->invalidate();
    }

    /// Down is positive: the text moves up by `delta` pixels, and animates there.
    void scroll(float delta)
    {
        const float limit = std::max(0.0f, this->content - (float)this->getHeight());
        this->target      = std::min(std::max(0.0f, this->target + delta), limit);
    }

    /// One press: half a screen, so a long description is a few presses rather than twenty.
    float page() { return std::max(60.0f, (float)this->getHeight() * 0.5f); }

    void draw(NVGcontext* vg, int x, int y, unsigned width, unsigned height, brls::Style* style,
        brls::FrameContext* ctx) override
    {
        if (this->blocks.empty() || width == 0 || height == 0)
            return;

        // The text glides: every frame it closes part of the distance to where it was sent.
        if (this->offset != this->target)
        {
            const float step = (this->target - this->offset) * 0.28f;
            this->offset += std::fabs(step) < 0.5f ? (this->target - this->offset) : step;
        }

        this->layoutFor(vg, ctx->fontStash, (float)width);

        // A shorter description than the box, or one that changed under the reader.
        this->target = std::min(this->target, std::max(0.0f, this->content - (float)height));
        this->offset = std::min(this->offset, std::max(0.0f, this->content - (float)height));

        nvgSave(vg);
        nvgFontFaceId(vg, ctx->fontStash->regular);
        nvgTextAlign(vg, NVG_ALIGN_LEFT);
        nvgFillColor(vg, ctx->theme->textColor);
        nvgScissor(vg, (float)x, (float)y, (float)width, (float)height);

        for (const Piece& piece : this->pieces)
        {
            const float at = (float)y + piece.y - this->offset;
            if (at < (float)y - piece.size * 2.0f || at > (float)y + (float)height + piece.size * 2.0f)
                continue; // off the box: nothing to draw

            nvgFontSize(vg, piece.size);
            nvgFillColor(vg, piece.heading ? ctx->theme->textColor : ctx->theme->textColor);

            if (piece.italic)
            {
                // Italic without an italic face: the same glyphs, sheared about their own baseline.
                nvgSave(vg);
                nvgTranslate(vg, (float)x + piece.x, at);
                nvgSkewX(vg, -0.22f);
                nvgText(vg, 0.0f, 0.0f, piece.text.c_str(), nullptr);
                nvgRestore(vg);
            }
            else
            {
                nvgText(vg, (float)x + piece.x, at, piece.text.c_str(), nullptr);
                if (piece.bold)
                    nvgText(vg, (float)x + piece.x + 0.7f, at, piece.text.c_str(), nullptr);
            }
        }

        for (const Piece& mark : this->bullets)
        {
            nvgFontSize(vg, mark.size);
            nvgFillColor(vg, ctx->theme->descriptionColor);
            nvgText(vg, (float)x + mark.x, (float)y + mark.y - this->offset, "\u2022", nullptr);
        }

        nvgRestore(vg);
    }

  private:
    struct Piece
    {
        std::string text;
        float x = 0.0f, y = 0.0f, size = 19.0f;
        bool bold = false, italic = false, heading = false;
    };

    static float sizeOf(BlockKind kind)
    {
        switch (kind)
        {
            case BlockKind::Heading1:
                return 27.0f;
            case BlockKind::Heading2:
                return 23.0f;
            case BlockKind::Heading3:
                return 20.0f;
            default:
                return 19.0f;
        }
    }

    /// Lays the blocks out for a width: one pass, cached, because it does not change between frames.
    void layoutFor(NVGcontext* vg, brls::FontStash* fonts, float width)
    {
        if (this->laidWidth == width && !this->pieces.empty())
            return;

        this->laidWidth = width;
        this->pieces.clear();
        this->bullets.clear();

        nvgFontFaceId(vg, fonts->regular);
        nvgTextAlign(vg, NVG_ALIGN_LEFT);

        float baseline = 0.0f;
        const auto measure = [&](const std::string& word, float size, bool bold) {
            nvgFontSize(vg, size);
            float bounds[4];
            nvgTextBounds(vg, 0.0f, 0.0f, word.c_str(), nullptr, bounds);
            return bounds[2] - bounds[0] + (bold ? 0.7f : 0.0f);
        };
        // A space is not a glyph a font has to report: its width is taken from the type size.
        const auto spaceFor = [](float size) { return size * 0.29f; };

        for (const Block& block : this->blocks)
        {
            const bool heading = block.kind == BlockKind::Heading1 || block.kind == BlockKind::Heading2
                || block.kind == BlockKind::Heading3;
            const bool bullet  = block.kind == BlockKind::Bullet;
            const float size   = sizeOf(block.kind);
            const float indent = bullet ? 30.0f : 0.0f;

            // Room above a heading, so a section reads as a section.
            if (heading)
                baseline += size * 0.55f;

            baseline += size; // the first line's baseline
            float x = indent;

            for (const Span& span : block.spans)
            {
                // Words, so the wrap happens between them and not in the middle of one.
                std::string word;
                for (size_t i = 0; i <= span.text.size(); i++)
                {
                    const bool end = i == span.text.size() || span.text[i] == ' ';
                    if (!end)
                    {
                        word += span.text[i];
                        continue;
                    }
                    if (word.empty())
                        continue;

                    const float wordWidth = measure(word, size, span.bold);
                    if (x + wordWidth > width - indent && x > indent)
                    {
                        baseline += size * 1.35f;
                        x = indent;
                    }

                    Piece piece;
                    piece.text    = word;
                    piece.x       = x;
                    piece.y       = baseline;
                    piece.size    = size;
                    piece.bold    = span.bold;
                    piece.italic  = span.italic;
                    piece.heading = heading;
                    this->pieces.push_back(piece);

                    x += wordWidth + spaceFor(size);
                    word.clear();
                }
            }

            if (bullet)
            {
                Piece mark;
                mark.x    = 6.0f;
                mark.y    = baseline;
                mark.size = size;
                this->bullets.push_back(mark);
            }

            baseline += size * (block.kind == BlockKind::Paragraph ? 1.1f : 0.9f);
        }

        this->content = baseline;
    }

    std::string markdown;
    std::vector<Block> blocks;
    std::vector<Piece> pieces;
    std::vector<Piece> bullets;
    float laidWidth = 0.0f;
    float content   = 0.0f;
    float offset    = 0.0f; // where the text is
    float target    = 0.0f; // where it was sent
};

/// A round picture: a Modrinth user's avatar, or their name's first letter until it arrives.
class Avatar : public brls::View
{
  public:
    explicit Avatar(unsigned side)
    {
        this->setWidth(side);
        this->setHeight(side);
    }

    void setPicture(std::string url)
    {
        this->url = std::move(url);
        pictures::request(this->url);
        this->invalidate();
    }

    void setLetter(std::string value) { this->letter = std::move(value); }

    void draw(NVGcontext* vg, int x, int y, unsigned width, unsigned height, brls::Style* style,
        brls::FrameContext* ctx) override
    {
        const float side = (float)std::min(width, height);
        const int image  = pictures::texture(this->url);

        nvgBeginPath(vg);
        nvgCircle(vg, (float)x + side / 2.0f, (float)y + side / 2.0f, side / 2.0f);
        if (image != 0)
            nvgFillPaint(vg,
                nvgImagePattern(vg, (float)x, (float)y, side, side, 0.0f, image, 1.0f));
        else
            nvgFillColor(vg, nvgRGBA(0, 255, 204, 46));
        nvgFill(vg);

        if (image == 0 && !this->letter.empty())
        {
            nvgFontFaceId(vg, ctx->fontStash->regular);
            nvgFontSize(vg, side * 0.45f);
            nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
            nvgFillColor(vg, nvgRGBA(0, 255, 204, 150));
            nvgText(vg, (float)x + side / 2.0f, (float)y + side / 2.0f, this->letter.c_str(), nullptr);
        }
    }

  private:
    std::string url, letter;
};

/// One of the screenshots Modrinth shows on a project's page: the picture across the row, its caption
/// under it. Focusable so the list scrolls to it, like any other row.
class ShotView : public brls::View
{
  public:
    explicit ShotView(const Shot& shot)
        : url(shot.url)
        , caption(shot.title.empty() ? shot.description
                                     : (shot.description.empty() ? shot.title
                                                                 : shot.title + " — " + shot.description))
    {
        this->setHeight(300);
        pictures::request(this->url);
    }

    View* getDefaultFocus() override { return this; }

    void draw(NVGcontext* vg, int x, int y, unsigned width, unsigned height, brls::Style* style,
        brls::FrameContext* ctx) override
    {
        const float picture = (float)height - 44.0f;
        const int image     = pictures::texture(this->url);

        if (image != 0)
        {
            // Fit, not fill: the whole picture at its own proportions, however wide or tall it is.
            int imageWidth = 0, imageHeight = 0;
            nvgImageSize(vg, image, &imageWidth, &imageHeight);
            const float scale = imageWidth > 0 && imageHeight > 0
                ? std::min((float)width / (float)imageWidth, picture / (float)imageHeight)
                : 1.0f;
            const float drawWidth  = (float)imageWidth * scale;
            const float drawHeight = (float)imageHeight * scale;

            nvgBeginPath(vg);
            nvgRect(vg, (float)x + ((float)width - drawWidth) / 2.0f,
                (float)y + (picture - drawHeight) / 2.0f, drawWidth, drawHeight);
            nvgFillPaint(vg,
                nvgImagePattern(vg, (float)x + ((float)width - drawWidth) / 2.0f,
                    (float)y + (picture - drawHeight) / 2.0f, drawWidth, drawHeight, 0.0f, image,
                    1.0f));
            nvgFill(vg);
        }
        else
        {
            nvgBeginPath(vg);
            nvgRect(vg, (float)x, (float)y, (float)width, picture);
            nvgFillColor(vg, nvgRGBA(0, 255, 204, 46));
            nvgFill(vg);
        }

        if (!this->caption.empty())
        {
            nvgFontFaceId(vg, ctx->fontStash->regular);
            nvgFontSize(vg, 17.0f);
            nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
            nvgFillColor(vg, ctx->theme->descriptionColor);
            nvgText(vg, (float)x + 4.0f, (float)y + picture + 22.0f,
                ellipsis(this->caption, 78).c_str(), nullptr);
        }
    }

  private:
    std::string url, caption;
};

/// One project, up close: picture, name, short description, categories and the author's own picture
/// down the left; down the right, a row of tabs — the description with the install button above it, the
/// screenshots Modrinth shows, and every version that can be downloaded.
class ModDetailPage : public brls::BoxLayout
{
  public:
#ifdef HORIZON_DESKTOP
    /// The desktop harness opens a tab of this page without a controller.
    void tabForTest(unsigned index)
    {
        this->tab = std::min(index, 2u);
        if (this->bar)
            this->bar->setActive(this->tab);
        this->showTab();
        this->focusFirst();
    }
#endif

    ModDetailPage(const Hit& hit, Kind kind, std::string world)
        : brls::BoxLayout(brls::BoxLayoutOrientation::HORIZONTAL)
        , hit(hit)
        , kind(kind)
        , world(std::move(world))
    {
        this->setMargins(24, 32, 24, 32);

        // ----- Left: what the project is ------------------------------------------------------
        auto* left = new brls::BoxLayout(brls::BoxLayoutOrientation::VERTICAL);
        left->setWidth(400);
        left->setMargins(0, 28, 0, 0);
        left->setSpacing(14);
        left->addView(new IconView(hit.iconUrl,
            hit.title.empty() ? "?" : hit.title.substr(0, 1), 220));
        left->addView(ui::text(hit.title, true, 26));
        if (!hit.description.empty())
            left->addView(ui::text(hit.description, true, 18));

        // A gap, so the categories are a block of their own rather than another line of the summary.
        left->addView(space(10));
        if (!hit.categories.empty())
            left->addView(ui::text("Categories\n" + hit.categories, true, 17));

        left->addView(space(10));
        if (!hit.author.empty())
        {
            auto* by = new brls::BoxLayout(brls::BoxLayoutOrientation::HORIZONTAL);
            by->setHeight(44);
            by->setSpacing(12);
            this->avatar = new Avatar(44);
            this->avatar->setLetter(hit.author.substr(0, 1));
            by->addView(this->avatar);
            by->addView(ui::text("by " + hit.author, true, 17), true);
            left->addView(by);
        }
        this->addView(left);

        // ----- Right: the tabs, and whatever the tab shows ------------------------------------
        auto* right = new brls::BoxLayout(brls::BoxLayoutOrientation::VERTICAL);
        right->setMargins(0, 12, 0, 12);
        right->setSpacing(10);

        this->bar = new ContentTabs({ "Description", "Gallery", "Files" }, 0);
        right->addView(this->bar);

        this->list = new brls::List();
        this->list->setMargins(8, 0, 0, 0);
        right->addView(this->list, true);
        this->addView(right, true);

        // L and R walk the tabs, as they do on the Mods tab.
        this->registerAction("Previous", brls::Key::L, [this] {
            this->step(-1);
            return true;
        });
        this->registerAction("Next", brls::Key::R, [this] {
            this->step(+1);
            return true;
        });

        // The description is the only thing here longer than the box it sits in: Up and Down page it
        // rather than move a focus that has nowhere to go.
        this->registerAction("Down", brls::Key::DDOWN, [this] {
            if (!this->body)
                return false; // another tab: the focus moves instead
            this->body->scroll(this->body->page());
            return true;
        });
        this->registerAction("Up", brls::Key::DUP, [this] {
            if (!this->body)
                return false;
            this->body->scroll(-this->body->page());
            return true;
        });

        this->showTab();

        // The page's own text and pictures arrive from Modrinth once the tab is already up.
        auto page  = std::make_shared<Project>();
        auto error = std::make_shared<std::string>();
        const std::string id = hit.id;
        AlivePtr alive       = this->alive;

        Worker::get().post([id, page, error] { *page = project(id, *error); },
            [this, alive, page, error] {
                if (!alive->ok())
                    return;

                this->shots = page->shots;
                if (!error->empty())
                    this->bodyText = *error;
                else if (!page->raw.empty())
                    this->bodyText = page->raw;
                else if (!page->shots.empty())
                    this->bodyText = "Modrinth's description for this one is pictures only: see the "
                                     "Gallery tab.";
                else
                    this->bodyText = "Modrinth has no description for this one.";
                log("mods: description of %s, %zu characters, %zu screenshot(s)",
                    this->hit.title.c_str(), page->body.size(), page->shots.size());

                // The description tab may be the one showing; the others rebuild when they are opened.
                if (this->tab == 0)
                {
                    if (this->body)
                        this->body->setText(this->bodyText);
                }
                if (this->tab == 1)
                    this->showTab();
            });

        // The author's own picture, from their profile.
        auto avatar = std::make_shared<std::string>();
        auto why    = std::make_shared<std::string>();
        const std::string author = hit.author;
        Worker::get().post([author, avatar, why] { *avatar = userAvatar(author, *why); },
            [this, alive, avatar] {
                if (!alive->ok() || avatar->empty())
                    return;
                if (this->avatar)
                    this->avatar->setPicture(*avatar);
            });
    }

    ~ModDetailPage() override
    {
        this->alive->flag = false;
        release(this->retired);
    }

  private:
    /// A transparent block of `height` pixels: space between two things that would otherwise sit on
    /// each other.
    brls::View* space(unsigned height)
    {
        auto* gap = new brls::Rectangle(nvgRGBA(0, 0, 0, 0));
        gap->setHeight(height);
        return gap;
    }

    bool installed(content::Item& item)
    {
        Instance* instance = Config::get().current();
        return instance && content::fromProject(this->kind, instance->id, this->world, this->hit.id, item);
    }

    void step(int direction)
    {
        const int next = ((int)this->tab + direction + 3) % 3;
        if (next == (int)this->tab)
            return;

        this->tab = (unsigned)next;
        if (this->bar)
            this->bar->setActive(this->tab);
        this->showTab();
        this->focusFirst();
    }

    void focusFirst()
    {
        brls::View* focus = this->list ? this->list->getDefaultFocus() : nullptr;
        if (focus)
            focus = focus->getDefaultFocus();
        brls::Application::giveFocus(focus ? focus : this->list);
    }

    /// Fills the right-hand list for the tab in use. Only the list's own children change: a box layout
    /// is not safe to take children out of.
    void showTab()
    {
        retire(this->list, this->retired);
        this->body = nullptr;

        if (this->tab == 0)
        {
            Instance* instance = Config::get().current();
            content::Item item;
            // What this page installed itself is the truth even if the folder read says otherwise.
            const bool there = !this->installedFile.empty()
                || (instance && this->installed(item));

            // A console cannot run every kind, so a kind it cannot run has no button at all.
            if (there)
            {
                auto* button = new brls::Button(brls::ButtonStyle::REGULAR);
                button->setLabel("Uninstall");
                button->setHeight(70);
                button->getClickEvent()->subscribe([this](brls::View*) { this->uninstall(); });
                this->list->addView(button);
            }
            else if (canInstall(this->kind) && this->hit.installable)
            {
                auto* button = new brls::Button(brls::ButtonStyle::PRIMARY);
                button->setLabel("Install");
                button->setHeight(70);
                button->getClickEvent()->subscribe([this](brls::View*) { this->install(); });
                this->list->addView(button);
            }
            else
            {
                // A kind this console cannot run still gets a button: pressing it says why, which is
                // what the player wants to know. Plain, like Uninstall.
                auto* button = new brls::Button(brls::ButtonStyle::REGULAR);
                button->setLabel("Unsupported");
                button->setHeight(70);
                button->getClickEvent()->subscribe([this](brls::View*) {
                    ui::alert(this->hit.title + "\n\n" + this->hit.note);
                });
                this->list->addView(button);
            }

            this->body = new RichText(this->bodyText.empty() ? "Reading Modrinth's description…"
                                                             : this->bodyText);
            // The list gives a child its own height, and text has none of its own: as tall as what is
            // left of the screen under the tabs and the button.
            const int room = (int)brls::Application::contentHeight - 200;
            this->body->setHeight((unsigned)std::max(160, room));
            this->list->addView(this->body);
            return;
        }

        if (this->tab == 1)
        {
            if (this->shots.empty())
            {
                this->list->addView(
                    ui::text("Modrinth has no screenshots for this one yet.", true, 17));
                return;
            }

            for (const Shot& shot : this->shots)
                this->list->addView(new ShotView(shot));
            return;
        }

        // Files: every version Modrinth has, newest first.
        if (this->published.empty())
        {
            this->list->addView(ui::text(this->versionsStatus.empty()
                                             ? "Reading the versions Modrinth has…"
                                             : this->versionsStatus,
                true, 17));
            if (this->versionsStatus.empty())
                this->loadVersions();
            return;
        }

        if (this->published.size() >= 40)
            this->list->addView(ui::text("The newest 40. Every older release is on modrinth.com.",
                true, 16));

        for (size_t i = 0; i < this->published.size(); i++)
        {
            const Version& version = this->published[i];
            std::string detail     = version.fileName;
            if (!version.gameVersions.empty())
                detail += " · " + version.gameVersions;
            if (version.size != 0)
                detail += " · " + humanSize(version.size);

            this->list->addView(ui::item(
                (version.number.empty() ? version.name : version.number) +
                    (version.channel.empty() ? "" : " · " + version.channel),
                detail, [this, i] { this->installVersion(i); }, version.date.substr(0, 10)));
        }
    }

    void loadVersions()
    {
        auto list  = std::make_shared<std::vector<Version>>();
        auto error = std::make_shared<std::string>();
        const std::string id = this->hit.id;
        AlivePtr alive       = this->alive;

        Worker::get().post([id, list, error] { *list = versions(id, *error); },
            [this, alive, list, error] {
                if (!alive->ok())
                    return;

                this->published      = std::move(*list);
                this->versionsStatus = error->empty()
                    ? (this->published.empty() ? "This project lists no files." : "")
                    : *error;
                log("mods: %s has %zu version(s)%s%s", this->hit.title.c_str(), this->published.size(),
                    error->empty() ? "" : ", ", error->c_str());
                if (this->tab == 2)
                    this->showTab();
            });
    }

    void install()
    {
        Instance* instance = Config::get().current();
        if (!instance)
            return;

        // The same path the browse list takes: ask, install on the worker, and let the installed list
        // remember what this file was.
        installHit(this->kind, instance->id, this->world, this->hit, this->alive,
            [this](std::string error, std::string file) {
                if (error.empty())
                    this->installedFile = file;
                this->showTab(); // the button is now Uninstall
            });
    }

    void installVersion(size_t index)
    {
        if (index >= this->published.size())
            return;

        Instance* instance = Config::get().current();
        if (!instance)
            return;

        const Version version = this->published[index];
        installHit(this->kind, instance->id, this->world, this->hit, this->alive,
            [this](std::string error, std::string file) {
                if (error.empty())
                    this->installedFile = file;
                this->showTab();
            },
            &version);
    }

    void uninstall()
    {
        Instance* instance = Config::get().current();
        if (!instance)
            return;

        content::Item item;
        if (!this->installed(item))
            return;

        const Kind kind         = this->kind;
        const std::string id    = instance->id;
        const std::string world = this->world;
        const std::string file  = item.file;
        const std::string folder = content::folder(kind, id, world);

        ui::confirm("Uninstall \"" + item.title + "\"?\n\n" + file + " leaves " + folder + ".",
            [this, kind, id, world, file, folder] {
                if (!removeTree(folder + "/" + file))
                {
                    ui::alert("Could not remove " + file + ".");
                    return;
                }

                content::forget(kind, id, world, file);
                brls::Application::notify("Uninstalled");
                this->showTab();
                this->focusFirst();
            },
            "Uninstall");
    }

    Hit hit;
    Kind kind;
    std::string world;
    unsigned tab      = 0;
    ContentTabs* bar  = nullptr;
    brls::List* list  = nullptr;
    RichText* body    = nullptr;
    Avatar* avatar    = nullptr;
    std::string bodyText;
    std::vector<Shot> shots;
    std::vector<Version> published;
    std::string versionsStatus;
    std::string installedFile; // set when this page installed something
    std::vector<brls::View*> retired;
    AlivePtr alive = std::make_shared<Alive>();
};

// ----- Browse Content -------------------------------------------------------------------------

/// What Browse Content opens: the search bar and Modrinth's results for one kind, full screen over the
/// page that lists what is installed. A pushed page, so it binds B itself.
class BrowsePage : public brls::List
{
  public:
    BrowsePage(Kind kind, std::string world)
        : kind(kind)
        , world(std::move(world))
    {
        this->setMargins(24, 24, 24, 24);
        this->status = "The most downloaded right now: pick one, or search.";
        this->rebuild();

        // Before anything is typed, Modrinth's top results for this kind: a list to look at instead of
        // an empty page.
        this->search("");
    }

    ~BrowsePage() override
    {
        this->alive->flag = false;
        release(this->retired);
    }

    /// Coming back from a result's own page: the list is still here, so put the focus back on a row
    /// rather than leaving it wherever the pop put it.
    void willAppear(bool resetState = false) override
    {
        brls::List::willAppear(resetState);
        this->focusRow(this->firstResult ? this->firstResult : this->searchRow);
    }

    void search(const std::string& words);
    void rebuild();

  private:
    void askSearch();
    /// Opens one result's own page: picture, categories, author and Modrinth's long description.
    void openDetail(size_t index);
    /// Puts the focus on a row: the list's own default focus is its content view, which has nothing to
    /// navigate and answers no button but Back.
    void focusRow(brls::View* row);

    Kind kind;
    std::string world;
    std::string status = "Type what to look for: the results come from Modrinth.";
    std::vector<Hit> results;
    brls::View* firstResult = nullptr; // so a finished search lands on what it found
    brls::View* searchRow   = nullptr; // and so the search row keeps the focus while it waits
    std::vector<brls::View*> retired;
    AlivePtr alive = std::make_shared<Alive>();
};

void BrowsePage::rebuild()
{
    const bool hadFocus = holdsFocus(this);
    retire(this, this->retired);
    this->firstResult = nullptr;
    this->searchRow   = nullptr;

    this->addView(new brls::Header(tabLabel(this->kind)));
    this->searchRow = ui::item("Search…", this->status, [this] { this->askSearch(); });
    this->addView(this->searchRow);

    if (!this->results.empty())
    {
        for (size_t i = 0; i < this->results.size(); i++)
        {
            const Hit& hit = this->results[i];

            // A picture, then what it is and whether a console can run it: a row holds one line of
            // each, so the description is cut to fit.
            std::string detail = ellipsis(hit.description, 68);
            if (!hit.categories.empty())
                detail += " · " + ellipsis(hit.categories, 32);

            auto* row = new Row("", hit.title, detail, hit.verdict, [this, i] { this->openDetail(i); });
            row->setRemote(hit.iconUrl);
            this->addView(row);

            if (!this->firstResult)
                this->firstResult = row;
        }
    }

    this->addView(ui::text("Downloads are checked against Modrinth's SHA-512 before they are "
                           "installed.",
        true, 16));

    // A rebuild replaces the row the focus was on; without this the focus falls to the list itself,
    // which has nothing to navigate and answers no button but Back.
    if (hadFocus)
        this->focusRow(this->firstResult);
}

void BrowsePage::focusRow(brls::View* row)
{
    brls::Application::giveFocus(row ? row : this->searchRow);
}

void BrowsePage::askSearch()
{
    ui::ask("Search " + std::string(kindLabel(this->kind)), "Words to look for", "", 64,
        [this](std::string words) {
            if (!trim(words).empty())
                this->search(trim(words));
        });
}

void BrowsePage::search(const std::string& words)
{
    const Kind searchKind = this->kind;
    this->status          = "Searching Modrinth…";
    this->results.clear();
    log("mods: searching Modrinth for \"%s\"", words.c_str());
    this->rebuild();

    AlivePtr alive = this->alive;
    auto found     = std::make_shared<std::vector<Hit>>();
    auto error     = std::make_shared<std::string>();

    Worker::get().post(
        [searchKind, words, found, error] { *found = launcher::search(searchKind, words, *error); },
        [this, alive, found, error, words] {
            if (!alive->ok())
                return;

            this->results = std::move(*found);
            this->status  = error->empty() ? std::to_string(this->results.size()) + " results"
                                           : *error;
            log("mods: \"%s\" gave %zu result(s)%s%s", words.c_str(), this->results.size(),
                error->empty() ? "" : ", ", error->c_str());
            this->rebuild();
            this->focusRow(this->firstResult);
        });
}

void ModsPage::openBrowse()
{
    Instance* instance = Config::get().current();
    if (!instance)
        return;

    if (this->kind() == Kind::DataPack && this->world.empty())
    {
        ui::alert("Play a world once, then come back: a data pack goes into one.");
        return;
    }

    BrowsePage* page = new BrowsePage(this->kind(), this->world);
    brls::Application::pushView(page);
    bindBack(page);
}

void BrowsePage::openDetail(size_t index)
{
    if (index >= this->results.size())
        return;

    ModDetailPage* page = new ModDetailPage(this->results[index], this->kind, this->world);
    brls::Application::pushView(page);
    bindBack(page);
}

// ----- Settings ------------------------------------------------------------------------------

SettingsPage::SettingsPage()
{
    this->setMargins(24, 24, 24, 24);
    this->rebuild();
}

SettingsPage::~SettingsPage()
{
    this->alive->flag = false;
    release(this->retired);
}

void SettingsPage::focusFirst() { brls::Application::giveFocus(this); }

void SettingsPage::rebuild()
{
    const bool hadFocus = holdsFocus(this);
    log("page: settings");
    retire(this, this->retired);
    auto& config = Config::get();
    config.refreshAccounts();

    // Account.
    this->addView(new brls::Header("Account"));

    std::vector<std::string> names;
    unsigned selected = 0;
    for (size_t i = 0; i < config.accounts.size(); i++)
    {
        names.push_back(config.accounts[i].name);
        if (config.accounts[i].uuid == config.account)
            selected = (unsigned)i;
    }

    if (names.empty())
    {
        this->addView(ui::item("Sign in", "Use a QR code or a code typed at microsoft.com/link.",
            [] { pushSignIn(); }, "Not signed in"));
    }
    else
    {
        const unsigned current = selected;
        this->addView(ui::item("Account",
            "The game plays as " + names[selected] + ".",
            [this, names, current] {
                pushTextChooser("Account", "Which account the game plays as.", names, current,
                    [this](unsigned index) { this->switchAccount((int)index); });
            },
            "Change"));

        this->addView(ui::item("Sign in another account",
            "Press Minus at any time to come straight here.",
            [] { pushSignIn(); }, "Minus"));

        this->addView(ui::item("Sign out of \"" + names[selected] + "\"",
            "Deletes its saved sign-in from this console.", [this] { this->signOut(); }));
    }

    // Appearance.
    this->addView(new brls::Header("Appearance"));
    std::vector<std::string> themes = { "System", "Dark", "Light" };
    unsigned theme = config.theme == "dark" ? 1 : (config.theme == "light" ? 2 : 0);
    this->addView(ui::item("Theme", "System follows the console's own light or dark setting.",
        [this, themes, theme] {
            pushTextChooser("Theme", "System follows the console's own light or dark setting.", themes,
                theme, [this](unsigned index) {
                    auto& config = Config::get();
                    config.theme = index == 1 ? "dark" : (index == 2 ? "light" : "system");
                    config.save();
                    ui::applyTheme(config.theme);
                    this->rebuild();
                });
        },
        themes[theme]));

    // The game: installed here, or fetched from its release.
    this->addView(new brls::Header("Game"));
    this->addView(ui::item(gameInstalled() ? "The game is installed" : "The game is not installed",
        gameInstalled() ? "horizon.nro, in " + root() + "."
                        : "Download the latest release from inside the launcher.",
        [this] {
            installTheGame([this](bool ok, std::string error) {
                brls::Application::notify(ok ? "The game is installed"
                                             : "Not installed: " + error);
                this->rebuild();
            });
        },
        gameInstalled() ? "Reinstall" : "Download"));

    // What the launcher does.
    this->addView(new brls::Header("Launch"));
    brls::ToggleListItem* fps =
        new brls::ToggleListItem("Show frame rate", config.showFps, "A counter in the corner.");
    fps->getClickEvent()->subscribe([](brls::View*) {
        auto& config = Config::get();
        config.showFps = !config.showFps;
        config.save();
        brls::Application::setDisplayFramerate(config.showFps);
    });
    this->addView(fps);

    // The sign-in needs an Azure app; this is where a console that has none of its own gets one.
    this->addView(new brls::Header("Sign-in"));
    this->addView(new Field("Microsoft client ID", config.clientId,
        "The Azure app's client ID", "Same value as HORIZON_MSA_CLIENT_ID in the game's env.txt.",
        64,
        [](std::string text) {
            auto& config = Config::get();
            config.clientId = trim(text);
            config.save();
            brls::Application::notify("Client ID saved: open the sign-in again");
        }));

    // About.
    this->addView(new brls::Header("About"));
    this->addView(ui::text("Horizon Launcher 1.0.0\n"
                           "Starts the game with the instance's folder, opens Microsoft sign-in and "
                           "browses resource packs and data packs.\n\n"
                           "Files live in " +
            root() + ".",
        true, 18));

    if (hadFocus)
        this->focusFirst();
}

void SettingsPage::switchAccount(int index)
{
    auto& config = Config::get();
    if (index < 0 || index >= (int)config.accounts.size())
        return;

    const std::string uuid = config.accounts[(size_t)index].uuid;
    if (config.activateAccount(uuid))
    {
        brls::Application::notify("Now playing as " + config.accounts[(size_t)index].name);
        this->rebuild();
    }
    else if (!config.hasSession(uuid))
        ui::alert("That account has no sign-in on this console yet. Sign in with it (Minus) and it "
                  "will play as it is selected.");
    else
        ui::alert("That account's saved sign-in could not be read.");
}

void SettingsPage::signOut()
{
    auto& config = Config::get();
    std::string uuid = config.account;
    if (uuid.empty())
        return;

    ui::confirm("Sign out?\n\nThe saved sign-in is deleted from this console. The Microsoft "
                "account itself is untouched.",
        [this, uuid] {
            Config::get().forgetAccount(uuid);
            this->rebuild();
            brls::Application::notify("Signed out");
        },
        "Sign out");
}

// ----- Sign-in -------------------------------------------------------------------------------

namespace
{

/// Polls the sign-in on the UI thread. It belongs to the app, not to the screen, so closing the
/// screen mid-sign-in can't leave a task pointing at freed memory.
class SignInPoller : public brls::RepeatingTask
{
  public:
    SignInPoller()
        : brls::RepeatingTask(200)
    {
    }

    void run(retro_time_t currentTime) override
    {
        if (SignInPage* page = SignInPage::live())
            page->refresh();
        brls::RepeatingTask::run(currentTime);
    }
};

SignInPage*& current()
{
    static SignInPage* page = nullptr;
    return page;
}

} // namespace

SignInPage* SignInPage::live() { return current(); }

SignInPage::SignInPage()
    : brls::BoxLayout(brls::BoxLayoutOrientation::VERTICAL)
{
    this->setMargins(24, 24, 24, 24);
    this->setSpacing(12);
    current() = this;

    static bool polling = false;
    if (!polling)
    {
        polling = true;
        SignInPoller* poller = new SignInPoller();
        poller->start();
    }

    // Two columns: the code to scan on the left, what to do with it on the right. Explicit sizes,
    // because a box does not measure its children: nothing here scrolls, so the QR code is always
    // where the player can point a phone at it.
    brls::BoxLayout* columns = new brls::BoxLayout(brls::BoxLayoutOrientation::HORIZONTAL);
    columns->setSpacing(20);
    columns->setHeight(340);

    this->qr = new QRView("https://www.microsoft.com/link");
    this->qr->setWidth(320);
    this->qr->setHeight(320);
    columns->addView(this->qr);

    brls::BoxLayout* details = new brls::BoxLayout(brls::BoxLayoutOrientation::VERTICAL);
    details->setSpacing(8);
    details->setWidth(560);
    details->setHeight(340);

    this->status = ui::text("Asking Microsoft for a code…", true, 26);
    this->status->setWidth(560);
    this->status->setHeight(60);
    details->addView(this->status);

    this->code = ui::text("· · · · · · · ·", false, 50, NVG_ALIGN_LEFT);
    this->code->setWidth(560);
    this->code->setHeight(80);
    details->addView(this->code);

    brls::Label* steps = ui::text(
        "1. Scan the code, or open www.microsoft.com/link on a phone or a computer.\n"
        "2. Type the code shown here.\n"
        "3. Sign in with the Microsoft account that owns Minecraft: Java Edition.\n\n"
        "This screen finishes on its own. The sign-in is kept on the SD card in "
        "switch/horizon/account.json, so anyone with the card can use it until you sign out.",
        true, 17);
    steps->setWidth(560);
    steps->setHeight(190);
    details->addView(steps);

    columns->addView(details);
    this->addView(columns);

    brls::ListItem* cancel = ui::item("Cancel", "Stop signing in.", [this] {
        if (this->state)
            this->state->cancelled = true;
        brls::Application::popView();
    });
    cancel->setHeight(64);
    this->addView(cancel);

    // A sign-in that can't be made says so at once instead of waiting for a code that never comes.
    if (auth::clientId().empty())
    {
        this->status->setText("No Microsoft client ID: add HORIZON_MSA_CLIENT_ID to "
                              "switch/horizon/env.txt, or set it in Settings (Sign-in).");
        return;
    }
    if (!Worker::get().hasThread())
    {
        this->status->setText("The background worker could not start, and signing in would freeze "
                              "this screen. See switch/horizon/launcher-log.txt.");
        return;
    }

    this->state = auth::start();
}

SignInPage::~SignInPage()
{
    if (current() == this)
        current() = nullptr;
    if (this->state)
        this->state->cancelled = true;
}

void SignInPage::refresh()
{
    if (!this->state || this->reported)
        return;

    switch (this->state->getPhase())
    {
        case auth::Phase::Contacting:
            this->status->setText("Asking Microsoft for a code…");
            break;

        case auth::Phase::Code:
        {
            const std::string code = this->state->getCode();
            const std::string url  = this->state->getUrl();

            // The plain address, not a `?otc=` deep link: Microsoft answers a prefilled first-party
            // app with "we're unable to complete your request" (invalid_request), and the code is
            // written out beside the code anyway.
            if (url != this->shown)
            {
                this->shown = url;
                this->qr->setPayload(url);
            }

            this->status->setText("Scan the code, or open " + url + ", and type:");
            this->code->setText(code);
            break;
        }

        case auth::Phase::Finishing:
            this->status->setText("Signed in. Checking Xbox Live and Minecraft…");
            break;

        case auth::Phase::SignedIn:
            this->reported = true;
            Config::get().refreshAccounts();
            Config::get().save();
            brls::Application::notify("Signed in as " + this->state->getName());
            brls::Application::popView();
            break;

        case auth::Phase::Failed:
            this->reported = true;
            this->status->setText(this->state->getError());
            break;
    }
}

void bindSignIn(brls::View* view)
{
    if (!view)
        return;
    view->registerAction("Sign in", brls::Key::MINUS, [] {
        pushSignIn();
        return true;
    });
}

void bindBack(brls::View* view)
{
    if (!view)
        return;
    view->registerAction("Back", brls::Key::B, [] {
        brls::Application::popView();
        return true;
    });
}

void pushSignIn()
{
    if (SignInPage::live())
        return;

    SignInPage* page = new SignInPage();
    brls::Application::pushView(page);
    // pushView binds Minus to its frame-rate counter on the view it just pushed; take it back.
    page->registerAction("Cancel", brls::Key::MINUS, [] {
        brls::Application::popView();
        return true;
    });
    bindBack(page);
}

#ifdef HORIZON_DESKTOP
void installGameForTest(std::function<void(bool, std::string)> done)
{
    installTheGame(std::move(done));
}

/// Opens a screen by name, for the desktop build: a PC has no controller wired to the harness, so a
/// page three presses deep is opened at once with HORIZON_SCREEN=instances|picture.
void openScreenForTest(const std::string& name)
{
    auto& config = Config::get();
    const Instance* instance = config.find(config.selected);
    const std::string icon   = instance ? instance->icon : "";

    if (name == "detail")
    {
        // A real project, so the page has a description to fetch and a picture to draw.
        Hit hit;
        hit.id          = "sodium";
        hit.title       = "Sodium";
        hit.description = "A modern rendering engine for Minecraft that greatly improves performance.";
        hit.categories  = "Optimization";
        hit.author      = "jellysquid3";
        hit.verdict     = "Doesn't run";
        hit.note        = "A Java mod: Horizon has no Java runtime.";
        hit.iconUrl =
            "https://cdn.modrinth.com/data/AANobbMI/295862f4724dc3f78df3447ad6072b2dcd3ef0c9_96.webp";
        ModDetailPage* page = new ModDetailPage(hit, Kind::Mod, "");
        brls::Application::pushView(page);
        if (const char* tab = std::getenv("HORIZON_TAB"))
            page->tabForTest((unsigned)std::atoi(tab));
        bindBack(page);
        return;
    }

    if (name == "pack")
    {
        // An installable kind, so the page shows the button the console gets for a resource pack.
        Hit hit;
        hit.id          = "r4GILswZ";
        hit.title       = "Faithful 64x";
        hit.description = "A 64x resolution resource pack: the vanilla look, drawn at four times the "
                          "detail.";
        hit.categories  = "64x, Decoration, Vanilla-like";
        hit.author      = "Faithful Team";
        hit.verdict     = "Works";
        hit.note        = "A resource pack loads as it does in the game's Resource Packs screen.";
        hit.installable = true;
        hit.iconUrl     = "https://cdn.modrinth.com/data/r4GILswZ/9ff7d3c66d6a263c158c2ef034b0361fdfbf354b.png";

        ModDetailPage* page = new ModDetailPage(hit, Kind::ResourcePack, "");
        brls::Application::pushView(page);
        if (const char* tab = std::getenv("HORIZON_TAB"))
            page->tabForTest((unsigned)std::atoi(tab));
        bindBack(page);
        return;
    }

    if (name == "fabric")
    {
        // The project with more than a thousand releases, to see that the list stays small.
        Hit hit;
        hit.id          = "P7dR8mSH";
        hit.title       = "Fabric API";
        hit.description = "Lightweight and modular API providing common hooks and intercompatibility "
                          "measures to mods.";
        hit.categories  = "Library";
        hit.author      = "modmuss50";
        hit.verdict     = "Doesn't run";
        hit.note        = "This is a Java mod: Horizon has no Java runtime.";

        ModDetailPage* page = new ModDetailPage(hit, Kind::Mod, "");
        brls::Application::pushView(page);
        if (const char* tab = std::getenv("HORIZON_TAB"))
            page->tabForTest((unsigned)std::atoi(tab));
        bindBack(page);
        return;
    }

    if (name == "mods")
    {
        ModsPage* page = new ModsPage();
        brls::Application::pushView(page);
        if (const char* tab = std::getenv("HORIZON_TAB"))
            page->tabForTest((unsigned)std::atoi(tab));
        if (const char* picks = std::getenv("HORIZON_PICKS"))
            page->selectForTest((size_t)std::atoi(picks));
        bindBack(page);
        return;
    }

    if (name == "browse")
    {
        BrowsePage* page = new BrowsePage(Kind::ResourcePack, "");
        brls::Application::pushView(page);
        page->search("smooth");
        bindBack(page);
        return;
    }

    if (name == "picture")
        pushPictureChooser(icon, [](std::string value) { log("test: picture %s", value.c_str()); });
    else if (name == "instances")
        pushInstanceChooser(config.selected,
            [](std::string id) { log("test: instance %s", id.c_str()); });
    else
        log("test: no screen called %s", name.c_str());
}
#endif

} // namespace launcher
