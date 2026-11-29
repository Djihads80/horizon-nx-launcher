# Horizon Launcher: a map for agents

A homebrew **`.nro` for the Nintendo Switch** that starts [Horizon NX](../Horizon/horizon-nx) (the
Minecraft: Java Edition port) on the console itself: no PC, no companion app, no hekate. C++ on
[Borealis](https://github.com/natinusala/borealis) `legacy`, chainloading `horizon.nro` with
`envSetNextLoad`.

Read [README.md](README.md) for what a player sees and how to install it. This page is the map: what
the code is, why it is shaped that way, and what bites.

## What it must do

1. **Play** — hand over to `horizon.nro` with the chosen instance's game folder and arguments. The
   game is downloaded here if it isn't installed (release `horizon.nro`, checked against its SHA-256).
2. **Instances** — one game folder per instance, so worlds, packs and options are separate; name,
   picture, extra arguments, playtime.
3. **Mods** — browse Modrinth (resource packs, data packs, and the kinds a console can't run, each
   saying so), install with SHA-512 verification, and a page per project.
4. **Settings** — accounts, appearance, global and extra arguments, the sign-in client ID.
5. **Sign-in** — Microsoft's device code flow, writing `account.json` in the shape the game reads.

Non-goals: a Java runtime (there is none), running as an applet (too little memory), touch input
(Borealis has no touch handling at all — see *Known limits*), anything Mojang's art.

## Where things live

| File | Owns |
|---|---|
| `source/main.cpp` | Startup: applet guard, config, UI, worker, tabs, sign-in binding, hand-over cleanup, `HORIZON_SCREEN` (`instances`, `picture`, `search`, `detail`), `HORIZON_SHOT`, `HORIZON_INSTALL` hooks |
| `source/util.cpp` | SD paths, files, curl, the **worker** thread and the per-frame pump, SHA-256/512, base64, logging, hand-over flag |
| `source/config.cpp` | `launcher.json`: instances, accounts, settings, playtime, importing the desktop launcher's `accounts.json` |
| `source/auth.cpp` | Device code flow: `/devicecode`, token poll, XBL, XSTS, `/launcher/login`, entitlements, profile, `account.json`, the session the header shows |
| `source/registry.cpp` | Modrinth: `search()`, `project()`, `install()` with SHA-512, `plainText()` (Markdown+HTML → prose), `worlds()` |
| `source/content.cpp` | What is installed: the folder each kind lives in, the files in them, and `content.json` — the record of what came from where, so a list shows a project's name and picture instead of a file name |
| `source/pictures.cpp` | Pictures from the internet (project icons): download on the worker, WebP → pixels, texture on the render thread, cached on the SD card |
| `source/markdown.cpp` | Modrinth writes descriptions in Markdown: this is the little of it a console draws — headings, paragraphs, bullets, bold and italic, with HTML tags and pictures taken out |
| `source/icons.cpp` | Which picture an installed file wears: a resource pack's own `pack.png` out of its zip, else the project Modrinth knows from the file's SHA-512 (looked up in one batch, then remembered in `content.json`) |
| `source/pages.cpp` | Every screen: Play, Instances, Mods (four sub-tabs of installed content, L/R, and `BrowsePage`), `ModDetailPage`, Settings, SignIn, and the custom rows (`Row`, `ContentTabs`, `InstanceRow`, `ChooserPage`, `IconView`, `TextView`) |
| `source/frame.cpp` | The window frame and its header (account head, name, playtime) |
| `source/ui.cpp` | Dialogs, list rows, keyboard, theme, skin cache, `initStyle()` |
| `source/game.cpp` | The game itself: latest release, download, SHA-256 check |
| `source/selfshot.cpp` | Desktop only: photographs its own window (`HORIZON_SHOT=path.bmp`) |
| `source/qr.cpp` | The device-code QR, drawn with nanovg |
| `make-assets.py` | Generates the starter icons **only if `romfs/img/icons` is empty** |
| `desktop/` | The same `source/` built for Linux: `compat/switch.h`, `build-desktop.sh`, `x11.py`, `capture.sh` |
| `patches/` | Every change to Borealis, one file each (see below) |
| `tests/logic_test.cpp` | Host tests for instance/launch/account/playtime logic |

SD layout (all under `sdmc:/switch/horizon/`): `horizon.nro` the game, `launcher.json` settings,
`content.json` what each installed file came from,
`account.json` the game's account, `accounts/<uuid>.json` the launcher's list, `instances/<id>/home/`
one instance's game folder, `launcher-log.txt` the log, `cache/pictures/` the icons fetched from
Modrinth, `cache/icons/` the `pack.png` of an installed pack.

## Build and test

```sh
docker build -t horizon-launcher-toolchain:local -f Containerfile .   # once: devkitPro + switch-{glfw,mesa,glm,curl,zlib}
BOREALIS_PATH=../Horizon/borealis-legacy ./build.sh          # horizon-launcher.nro
BOREALIS_PATH=../Horizon/borealis-legacy desktop/build-desktop.sh   # the UI on this PC (needs glfw3, glm, curl, libwebp)
HORIZON_ASAN=1 desktop/build-desktop.sh              # the same, instrumented
# The host tests need one desktop build first (they link the UI library), and they write real files:
B=/path/to/borealis-legacy
g++ -std=c++17 -DHORIZON_DESKTOP -I third_party -I source -I desktop/compat \
    -I $B/library/include -I $B/library/include/borealis/extern \
    -I $B/library/lib/extern/fmt/include -DBOREALIS_RESOURCES='"romfs:/"' \
    tests/logic_test.cpp source/config.cpp source/util.cpp source/sha512.cpp \
    $(find desktop/scratch/borealis -name '*.o' ! -name '*example*') -o /tmp/logic_test \
    $(pkg-config --libs glfw3) -lcurl -lwebp -lpthread -ldl -lm
mkdir -p /tmp/testroot/switch/horizon
HORIZON_LAUNCHER_ROOT=/tmp/testroot/switch/horizon /tmp/logic_test
```

The desktop build is the cheap way to see a screen. It builds **the same `source/*.cpp`** against the
same Borealis, with `desktop/compat/switch.h` standing in for libnx. Run it from `desktop/scratch/card`
(that folder is the "SD card": `sdmc:`, `romfs:`, `resources` are symlinks):

```sh
cd desktop/scratch/card && HORIZON_SCREEN=search HORIZON_SHOT=$PWD/../shot.bmp ../horizon-launcher
magick ../shot.bmp ../shot.png        # HORIZON_SCREEN=instances|picture|search|detail
```

Never treat a green desktop run as proof: it has no console's GL, its joystick differs, and it has
already hidden two real bugs. It is for layout, crashes and logs.

## Decisions that shape the code

- **Borealis `legacy`, patched, not `main`.** `main` has no `List`/`ListItem`. Five patches in
  `patches/`, each with its reason in the file:
  - `borealis-press-once.patch` — a held button's repeat must not re-fire an action (it double-popped
    a page and left the screen dead).
  - `borealis-stick-as-dpad.patch` — the left stick moves the focus, read from *only* the axes the
    platform reports (the console reports two; reading four was a heap-buffer-overflow every frame).
  - `borealis-scroll-focus.patch` — a view with nothing focusable crashed the scroll code on a null
    focus.
  - `borealis-theme-variant.patch` — `Application::setThemeVariant`.
  - `borealis-libnx-swkbd.patch` — the software keyboard on the console.
- **No `ListItem` thumbnails, no `Dropdown`, for launcher-owned lists.** `Row`, `InstanceRow`,
  `ChooserPage` and `IconView` draw at fixed sizes with `NVG_IMAGE_NEAREST`, so layout never depends on
  a picture's resolution, and no framework dropdown exists whose callback can outlive its target.
- **Rows are retired, not freed, on a rebuild.** The library keeps animating a row for a few frames
  after it leaves the page (a value change, a focus highlight); freeing it there is the
  heap-use-after-free that crashed the app whenever a list rebuilt. `retire()` takes rows off the page
  and `release()` frees them with the page.
- **The focus is dropped before the rows are deleted.** `Application::giveFocus()` calls
  `onFocusLost()` on the view that held it. A page also puts the focus back after rebuilding
  (`focusFirst()` → `giveFocus(this)`), because a screen whose focused row was deleted answers nothing.
- **Rows come from folders, not from an index.** Any PNG in `romfs:/img/icons` or
  `sdmc:/switch/horizon/icons` is offered by the picture picker, sorted; nothing needs editing to add
  one.
- **Hand-over is not a shutdown.** The loader reads the next NRO into this process's heap, and the
  kernel refuses that while a page is locked — by a worker thread's stack or a service's transfer
  memory. So: stop and join the worker, close curl/romfs/sockets/nvdrv, then end with `_exit` instead
  of running destructors over it again (the port's `lifecycle.rs` documents the same rule for itself).
- **Every download is verified.** The game against the release's SHA-256; mod content against Modrinth's
  SHA-512.
- **Modrinth only.** Horizon's own index 404s; Modrinth's API is the one that works and is documented.
- **Pictures are made where they're drawn.** Downloads happen on the worker and land on the SD card;
  the texture is created on the render thread (`pictures::texture()`), WebP through the toolchain's
  decoder, everything else through the drawing library.

## Contracts with the game

- `account.json`: `name`, `uuid` (32 hex, no dashes), optional `xuid`, `refresh_token`,
  `minecraft_token`, `expires_at`. `accounts/<uuid>.json` needs only `name` and `uuid` for the
  launcher's own list.
- `--game-dir <folder>` is the game folder: saves, `options.txt`, packs, mods. One instance = one
  folder (`instances/<id>/home`); the default instance is `sdmc:/switch/horizon` itself.
- Launch arguments are passed as the game parses them: `horizon.nro --game-dir sdmc:/…` (plain, no
  quoting — quoting broke the loader).

## Known limits and open issues

- **Real Microsoft sign-in needs a Mojang-approved client ID.** With an unapproved one,
  `/launcher/login` answers 401/403 and the sign-in says so. Until then: a hand-written
  `account.json` (`expires_at: 9999999999`, dummy tokens) works for single player and LAN; public
  servers and Realms reject it.
- **Touch input doesn't exist** in Borealis (`View` has no hit test; click events are only on
  `ListItem`/`Button`). Not implemented on purpose.
- **Applet mode is refused** — hold **R** while starting a game to get the homebrew menu as an
  application. `HORIZON_ALLOW_APPLET=1` exists for emulators that lie about it.
- **The QR's payload** (`verification_uri_complete`) has not been re-checked since the auth changes;
  an early scan opened an unexpected page.
- **A session's memory**: retired rows are freed only when their page closes. Watch it if a page ever
  rebuilds in a loop.
- Instances were confirmed separate on hardware (`--game-dir …/instances/diddy/home` in the log), and
  the search/detail path was exercised under ASAN, but neither has had a long soak.

## Working rules here

- **Build the `.nro` on every change**, so one is always ready to test. The player asked for a build
  per change: don't hold one back waiting for a "yes, test it", and don't skip it because the emulator
  is up (say when you start one — it is minutes of CPU).
- **Prove it on the desktop first, under ASAN when it's a crash**: `HORIZON_ASAN=1` plus an
  instrumented Borealis (`ninja -C desktop/scratch-asan/borealis` after editing it) is what named both
  real crashes so far. Build Borealis itself with `-fsanitize=address` or a use-after-free inside it
  is invisible.
- **`desktop/build-desktop.sh` recompiles every file on purpose.** It used to check timestamps only;
  a header change then left objects of two different sizes for the same class, and the crash looked
  like a bug in a constructor.
- **`ninja` output is hidden in `build-desktop.sh`** (`>/dev/null`); when a link fails with missing
  symbols, build `desktop/scratch/borealis` by hand and read it.
- **The desktop session is Wayland**: capturing another window is its own problem, so the app
  photographs itself (`HORIZON_SHOT`). `WAYLAND_DISPLAY` must be set — an empty one makes GLFW fail
  with "the UI library could not start".
- One commit per change, message saying what broke and why the fix is the fix; push to
  `Djihads80/horizon-nx-launcher` (`master`).
