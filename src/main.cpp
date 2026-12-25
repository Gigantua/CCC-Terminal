#include "../shell/thunks9x.h"
#include "../shell/cli.h"
#include "glyphs.h"
#include "cpu_renderer.h"
#include "gpu_guard.h"
#include "headless.h"
#include "session.h"
#include "settings.h"
#include "tabs.h"
#include "window.h"
#include "handoff.h"
#include "background.h"
#include "settings_command.h"
#include <future>
#include <memory>

struct Options {
    bool vsync = true, exitAfterRun = false, lineWrap = true, fontGiven = false, sizeGiven = false, tab = false, warm = false, background = false, adopting = false, detached = false;
    std::string run, font, shot;
    float points = 12;
    unsigned long adoptPid = 0, restorePid = 0;
    int adoptX = 0, adoptY = 0;
    TabEnds adoptUnder;
};

static std::string tabArgs(const Options& opt, bool first) {
    std::string a;
    if (!opt.lineWrap) a += " --nowrap";
    if (first && !opt.run.empty()) a += " --run " + quoteArg(opt.run);
    if (first && opt.exitAfterRun) a += " --exit";
    return a;
}

struct FontChoice {
    std::string family;
    float points = 12;
};

// The font at a DPI, unless the glyph cache has it already: the render thread sets it before the window exists.
class FontSetter {
public:
    bool set(GlyphCache& glyphs, const FontChoice& font, unsigned dpi) {
        float pixels = font.points * dpi / 72.0f;
        if (font.family == family && pixels == size) return true;
        if (!glyphs.setFont(font.family, pixels)) return false;
        family = font.family;
        size = pixels;
        return true;
    }

private:
    std::string family;
    float size = 0;
};

static uint32_t atlasTiles(const GlyphCache& glyphs, const Renderer& renderer) {
    return (uint32_t)(renderer.atlasBytes() / ((size_t)glyphs.tileTexels() * 4));
}

static void attachAtlas(GlyphCache& glyphs, Renderer& renderer) {
    // Room for the empty tile and a few more, however large the font is.
    while (atlasTiles(glyphs, renderer) < 8 && renderer.growAtlas()) {}
    glyphs.attach(renderer.atlas(), atlasTiles(glyphs, renderer));
}

static void applyFont(const FontChoice& font, GlyphCache& glyphs, FontSetter& setter, Renderer& renderer, Tabs& tabs, Window& win, unsigned dpi) {
    renderer.waitIdle();
    if (!setter.set(glyphs, font, dpi)) return;
    attachAtlas(glyphs, renderer);
    renderer.invalidate();
    const FontMetrics& m = glyphs.metrics();
    int barWidth = Strip::scaled(12, dpi);
    win.cellW = m.cellW;
    win.cellH = m.cellH;
    win.scrollbarWidth = barWidth;
    tabs.broadcastMetrics(m, barWidth, glyphs.family(), font.points);
}

static void handleTabEvent(const InputEvent& e, Tabs& tabs, const Options& opt, Window& win) {
    switch (e.kind) {
    case InputEvent::TabMove: tabs.move(e.value, e.x); break;
    case InputEvent::TabTear: tearTab(tabs, win, e.value, e.x, e.y); break;
    case InputEvent::TabNew: tabs.open(tabArgs(opt, false)); break;
    case InputEvent::TabClose: tabs.close(e.value < 0 ? tabs.active : e.value); break;
    case InputEvent::TabCloseOthers: tabs.closeOthers(e.value); break;
    case InputEvent::TabCloseRight: tabs.closeRight(e.value); break;
    case InputEvent::TabReopen: if (!tabs.reopen(tabArgs(opt, false)) && e.value) tabs.open(tabArgs(opt, false)); break;
    case InputEvent::TabSelect: tabs.select(e.value); break;
    case InputEvent::TabCycle: tabs.cycle(e.value); break;
    case InputEvent::Focus: tabs.focus(e.value != 0); break;
    default: if (Tab* t = tabs.current()) t->input(e); break;
    }
}

static void serveRequests(Tabs& tabs, Window& win, InputQueue& inputs, FontChoice& font, bool& fontDirty) {
    for (int i = 0; i < (int)tabs.list.size(); ++i) {
        auto& t = tabs.list[i];
        TabRequests r = t->takeRequests();
        if (r.font) {
            if (!r.family.empty()) font.family = r.family;
            font.points = std::clamp(r.points, WindowHost::MIN_POINTS, WindowHost::MAX_POINTS);
            fontDirty = true;
        }
        for (const std::string& s : r.prints) writeStdout(s);
        if (r.bell) win.bell();
        if (r.clipboardSet) win.setClipboard(r.clipboard);
        if (r.clipboardWanted) win.readClipboard([&inputs](const std::string& text) { InputEvent e{ InputEvent::Clipboard }; e.text = text; inputs.push(e); requestFrame(); });
        for (const std::string& uri : r.opens) win.openUri(uri);
        for (auto& n : r.notifications) win.notify(n.first, n.second);
        if (r.cols > 0 && r.rows > 0 && t.get() == tabs.current())
            win.resizeClient(r.cols * win.cellW + win.scrollbarWidth, r.rows * win.cellH + win.strip().height);
        if (!r.warm.empty()) tabs.cover(i, r.warm);
    }
}

static GpuConstants stripConstants(GpuConstants k, const Strip& strip, const screen::View& view, const Window& win, unsigned dpi, int tabCount) {
    k.topInset = strip.height;
    k.stripX = strip.x0;
    k.stripTextTop = strip.textTop;
    k.stripTabTop = strip.tabTop;
    k.stripColor = strip::barColor(view.bg);
    k.buttonsX = strip.height ? strip.buttonsX : 0xFFFFFFFF;
    k.buttonW = (std::max)(strip.buttonW, 1);
    k.buttonHover = win.hoverButton + 1;
    k.buttonPressed = win.pressedButton + 1;
    k.iconColor = strip::mix(view.bg & 0xFFFFFF, strip::contrast(view.bg), 0.92f);
    k.iconHalf = Strip::scaled(5, dpi);
    k.iconStroke = (std::max)(1, (int)(dpi / 96));
    k.maximized = win.maximized();
    k.closeColor = vt::rgb(196, 43, 28);
    k.tabShape = (uint32_t)strip.tabCols | (uint32_t)(std::min)(tabCount, 255) << 8 | (uint32_t)Strip::scaled(6, dpi) << 16;
    StripHover hover = win.stripHover();
    bool closeHot = hover.close && hover.tab >= 0 && hover.drop < 0 && hover.lifted < 0;
    k.closeHover = closeHot ? (uint32_t)(hover.tab * strip.tabCols + strip.tabCols - 3 + 1) : 0;
    k.closeHoverColor = strip::mix(view.bg & 0xFFFFFF, strip::contrast(view.bg), 0.26f);
    return k;
}

constexpr std::chrono::milliseconds QUIT_WAIT{ 3000 };

// Ends the process without running destructors or DLL detach: a detached thread may still be inside the driver, holding
// the loader lock or using the window it was given. Everything worth keeping is saved by then; the system frees the rest.
[[noreturn]] static void quitNow(int code) {
    trace("a thread is stuck in the GPU driver: ending the process");
    fflush(nullptr);
#ifdef _WIN32
    TerminateProcess(GetCurrentProcess(), (UINT)code);
#endif
    _exit(code);
}

// The window thread's request for a frame while the window is being shown. It waits for the render thread, so until the
// frame is done that thread must not call anything that sends the window a message (a title, the taskbar, the focus).
class Opening {
public:
    static constexpr std::chrono::milliseconds LIMIT{ 100 };

    // Window thread: returns when the frame is drawn, or after the limit.
    void draw() {
        std::unique_lock<std::mutex> l(m);
        state = ASKED;
        changed.notify_all();
        changed.wait_for(l, LIMIT, [&] { return state == DONE; });
    }

    // Window thread: the window exists, or never will. No request comes any more.
    void end() { set(DONE); }

    // Render thread: whether a frame is wanted.
    bool wanted() {
        std::unique_lock<std::mutex> l(m);
        changed.wait(l, [&] { return state != WAITING; });
        return state == ASKED;
    }
    void drawn() { set(DONE); }

private:
    enum { WAITING, ASKED, DONE } state = WAITING;
    std::mutex m;
    std::condition_variable changed;

    void set(decltype(state) s) {
        std::lock_guard<std::mutex> l(m);
        state = s;
        changed.notify_all();
    }
};

// Starts before the window: the glyph cache and the font take ~10 ms, done while the window and the tabs come up. go
// says whether the window and the shell started.
static void renderLoop(Window& win, Tabs& tabs, std::unique_ptr<Renderer>& current, GpuSupervisor* gpus, Opening& firstShow, std::shared_future<bool> go, Session& session, InputQueue& inputs, const Options& opt, FontChoice& font, const std::atomic<bool>& quit, int& exitCode) {
    GlyphCache glyphs;
    FontSetter setter;
    bool ready = glyphs.init();
    trace(ready ? "render thread: glyphs ready" : "render thread: no glyphs");
    if (ready) setter.set(glyphs, font, Window::systemDpi());
    trace("render thread: font set, waiting for the window");
    unsigned appliedDpi = 0;
    Console::Frame bar;
    // Builds and draws one frame; false if the renderer has no room for it. Sends the window no message.
    auto paint = [&](Renderer& gpu, const screen::View& view, const Strip& strip, int w, int termH, unsigned dpi, const std::string& shot) {
        bool blinkOn = blinkPhaseOn(secondsNow()), focused = win.focused;
        screen::Highlight highlight = view.highlight;
        highlight.hollowCursor = !focused;
        if (!blinkOn && focused) highlight.cursorRow = highlight.cursorCol = -1;
        strip::layout(bar, strip, tabs.stripTabs(), tabs.active, win.stripHover(), view.bg);
        size_t termCells = (size_t)view.frame.cols * view.frame.rows;
        GpuCell* cells = gpu.cells(termCells + bar.cols);
        if (!cells) return false;
        Menu menu = win.menuView();
        Console::Frame withMenu;
        if (menu.open) { withMenu = view.frame; menu.draw(withMenu); }
        const Console::Frame& shownFrame = menu.open ? withMenu : view.frame;
        auto build = [&] {
            return screen::buildCells(shownFrame, highlight, view.fg, view.bg, glyphs, cells) &&
                   screen::buildCells(bar, screen::Highlight(), view.fg, view.bg, glyphs, cells + termCells);
        };
        // The atlas is full: start over with what this frame needs, in a larger one if that alone nearly fills it.
        if (!build()) {
            gpu.waitIdle();
            glyphs.reset();
            gpu.invalidate();
            while ((!build() || glyphs.crowded()) && gpu.growAtlas()) glyphs.placeAtlas(gpu.atlas(), atlasTiles(glyphs, gpu));
        }
        GpuConstants k = stripConstants(screen::constants(view, glyphs.metrics(), w, termH, win.scrollbarWidth, blinkOn), strip, view, win, dpi, (int)tabs.list.size());
        k.stripOffset = (uint32_t)termCells;
        k.stripCols = bar.cols;
        k.pictureCount = screen::uploadPictures(view.frame, glyphs.metrics(), gpu);
        gpu.draw(k, opt.vsync, shot);
        return true;
    };
    // The window opens with the tab strip and an empty terminal; the shell's first screen follows when it comes.
    if (firstShow.wanted()) {
        if (ready && !tabs.list.empty()) {
            unsigned dpi = win.dpi;
            applyFont(font, glyphs, setter, *current, tabs, win, dpi);
            appliedDpi = dpi;
            win.tabCount = (int)tabs.list.size();
            Strip strip = win.strip();
            int w = win.width, h = win.height, termH = h - strip.height;
            if (w > win.scrollbarWidth && termH > 0) {
                tabs.broadcastSize(w, termH);
                screen::View empty;
                empty.fg = TERM_FG;
                empty.bg = TERM_BG;
                // One blank cell: the rest is margin, which has the same colour.
                empty.frame.cols = empty.frame.rows = 1;
                empty.frame.cells.assign(1, ' ');
                empty.frame.attrs.assign(1, vt::Attr());
                current->resize(w, h);
                paint(*current, empty, strip, w, termH, dpi, std::string());
            }
        }
        firstShow.drawn();
    }
    if (!go.get()) return;
    trace("render thread: go");
    if (!ready) {
        win.alert("Cannot load a font for the terminal.");
        win.requestClose();
        return;
    }
    bool warm = !opt.exitAfterRun && opt.shot.empty(), opening = true;
    bool blinking = true, firstFrame = true;
    std::string shownTitle;
    int shownProgress = 0;
    // The CPU renderer, kept until the GPU has drawn its first frame, so the window never goes blank in between.
    std::unique_ptr<Renderer> retired;
    bool afterLoss = false;
    while (!quit) {
        waitForChange(blinking, (std::min)(tabs.expireParked(), gpus ? gpus->waitMs() : NO_LIMIT));
        if (quit) break;
        // A driver reset, a removed GPU or a call that hangs: the CPU draws at once, and a new GPU context is tried later.
        if (current->lost()) {
            trace("gpu lost: the CPU draws");
            auto cpu = std::make_unique<CpuRenderer>(Window::showPixels, &win);
            // As much room as the glyphs in use take, so that they are drawn only once.
            while (atlasTiles(glyphs, *cpu) < 2 * glyphs.tilesUsed() && cpu->growAtlas()) {}
            // Before the GPU goes, and its atlas with it.
            attachAtlas(glyphs, *cpu);
            retired.reset();
            current = std::move(cpu);
            win.resumePixels();
            gpus->lost();
            afterLoss = true;
        }
        if (gpus) {
            if (std::unique_ptr<Renderer> next = gpus->poll()) {
                if (appliedDpi) glyphs.moveAtlas(next->atlas(), atlasTiles(glyphs, *next));
                retired = std::move(current);
                current = std::move(next);
                trace("handover to the GPU");
            }
            if (gpus->takeRepaint()) current->invalidate();
        }
        Renderer& gpu = *current;
        for (const TabHandoff& h : inputs.takeHandoffs()) tabs.adopt(h, h.index);
        for (const InputEvent& e : inputs.take()) handleTabEvent(e, tabs, opt, win);
        bool fontDirty = false;
        serveRequests(tabs, win, inputs, font, fontDirty);
        tabs.reap(exitCode);
        // After the first frame: the window and its shell come first.
        if (warm && !firstFrame) {
            if (autostart::announced()) userSettingsChanged = true;
            if (userSettingsChanged.exchange(false)) {
                UserSettings user = UserSettings::load();
                if (!user.valid) win.notify("ccc", ".usersettings is not valid JSON and is ignored.");
                bool shared = opt.lineWrap && background::usable(std::exchange(opening, false));
                trace(shared ? "background programs: from the hidden ccc" : "background programs: from this window");
                tabs.fromBackground = nullptr;
                if (shared) tabs.fromBackground = background::take;
                tabs.setWarm(user.prewarm);
            }
            tabs.keepWarm(tabArgs(opt, false));
        }
        if (tabs.list.empty()) { win.tabCount = 0; win.requestClose(); break; }
        session.save(tabs.sessionTabs(), tabs.active);
        unsigned dpi = win.dpi;
        if (dpi != appliedDpi) { appliedDpi = dpi; fontDirty = true; }
        if (fontDirty) applyFont(font, glyphs, setter, gpu, tabs, win, dpi);
        win.tabCount = (int)tabs.list.size();
        win.closedCount = (int)tabs.closed.size();
        Strip strip = win.strip();
        int w = win.width, h = win.height, termH = h - strip.height;
        if (w <= win.scrollbarWidth || termH <= 0) continue;
        tabs.broadcastSize(w, termH);
        Tab* tab = tabs.current();
        int progress = tab->progressState << 8 | tab->progressValue;
        if (progress != shownProgress) { shownProgress = progress; win.progress(tab->progressState, tab->progressValue); }
        tab->takeView();
        std::string title = tab->title();
        if (title != shownTitle) { win.setTitle(title); shownTitle = title; }
        const screen::View& view = tab->shown;
        if (!view.frame.cols) continue;
        // Minimized: nothing to draw, and no cursor blink to wake up for until the window is restored.
        if (win.minimized()) {
            blinking = false;
            continue;
        }
        win.setPointer(pointerNamed(view.frame.pointer));
        gpu.resize(w, h);
        gpu.beginFrame();
        if (gpu.lost()) { wakeFrame(); continue; }
        if (!paint(gpu, view, strip, w, termH, dpi, opt.shot)) { wakeFrame(); continue; }
        if (firstFrame) {
            firstFrame = false;
            trace("first frame shown");
            wakeFrame();
            win.activate();
            // The driver loads its libraries under the process's loader lock, which the window and the font need as well:
            // only now that the first frame is on screen.
            if (gpus) gpus->begin();
        }
        if (afterLoss && !gpu.gpu()) {
            afterLoss = false;
            trace("first CPU frame after the loss");
        }
        if (retired && gpu.presented() && !gpu.lost()) {
            win.stopPixels();
            retired.reset();
            trace("gpu: first frame shown");
        }
        if (gpu.lost()) wakeFrame();
        else if (opt.vsync && !gpu.pacesItself()) Window::waitForCompositor();
        blinking = (win.focused && view.highlight.cursorRow >= 0) || view.frame.blinking;
    }
    // Here, where the window still answers: a driver may send it messages while the swapchain goes.
    if (gpus) gpus->finish();
}

// ccc --background: no window, only the user's background programs, for every window to take (background.h).
static int runBackground() {
    background::Server server;
    if (!server.claim()) return 0;
    WindowSettings saved;
    saved.load();
    unsigned dpi = Window::systemDpi();
    // In the size of the last window, so that a program seldom has to redraw when a window takes it.
    {
        GlyphCache glyphs;
        FontSetter setter;
        FontChoice font{ saved.font, saved.points > 0 ? std::clamp(saved.points, WindowHost::MIN_POINTS, WindowHost::MAX_POINTS) : 12 };
        if (!glyphs.init() || !setter.set(glyphs, font, dpi)) return 1;
        const FontMetrics& m = glyphs.metrics();
        int bar = Strip::scaled(12, dpi), w = 100 * m.cellW + bar, h = 30 * m.cellH;
        if (saved.hasRect) {
            w = saved.rect.right - saved.rect.left;
            h = saved.rect.bottom - saved.rect.top;
#ifdef _WIN32
            RECT frame = {};
            winx::adjustWindowRect(&frame, WS_OVERLAPPEDWINDOW, 0, dpi);
            w -= frame.right - frame.left;
            h -= frame.bottom;
#endif
            h -= Strip::make(w, dpi, m.cellW, m.cellH, 1).height;
        }
        server.tabs.broadcastMetrics(m, bar, glyphs.family(), font.points);
        server.tabs.broadcastSize((std::max)(w, 20 * m.cellW), (std::max)(h, 5 * m.cellH));
    }
    return server.run();
}

static int runWindow(const Options& opt) {
    // Before any thread starts or any shell is spawned: it may change the environment.
    if (!opt.adopting) Window::adoptLoginEnvironment(opt.detached);
    trace("window: environment");
    InputQueue inputs;
    WindowSettings saved;
    bool remember = !opt.exitAfterRun && opt.shot.empty();
    if (remember) saved.load();
    trace("window: settings loaded");
    FontChoice font{ opt.font, opt.points };
    if (!opt.fontGiven && !saved.font.empty()) font.family = saved.font;
    if (!opt.sizeGiven && saved.points > 0) font.points = std::clamp(saved.points, WindowHost::MIN_POINTS, WindowHost::MAX_POINTS);
    float pixels = font.points * Window::systemDpi() / 72.0f;
    int clientW = (int)(100 * pixels * 0.55f), clientH = (int)(30 * pixels * 1.3f);
    Session::Restored restored = remember && !opt.adopting ? Session::claimOrphans(opt.restorePid) : Session::Restored();
    // Restarted by Windows after a reboot for a window whose tabs another ccc already reopened.
    if (opt.restorePid && restored.tabs.empty()) return 0;
    TabHandoff adopted;
    if (opt.adopting) {
        adopted = adoptedHandoff(opt.adoptPid, opt.adoptX, opt.adoptY);
        adopted.under = opt.adoptUnder;
        int w = saved.hasRect ? saved.rect.right - saved.rect.left : clientW, h = saved.hasRect ? saved.rect.bottom - saved.rect.top : clientH;
        int left = opt.adoptX - Strip::scaled(90, Window::systemDpi()), top = opt.adoptY - Strip::scaled(18, Window::systemDpi());
        saved.rect = { left, top, left + w, top + h };
        saved.hasRect = true;
        saved.maximized = false;
    }
    // Declared before the renderers so it is destroyed after them: a swapchain may still talk to the display on destruction.
    Window win;
    trace("window: window object");
    // The CPU draws the first frames: it needs no driver, so the first frame is up as soon as the window and the shell
    // are. The GPU's driver takes 150+ ms to start; it takes over once it can present. Without a GPU the CPU keeps drawing.
    std::unique_ptr<Renderer> renderer = std::make_unique<CpuRenderer>(Window::showPixels, &win);
    trace("window: CPU renderer");
    Opening firstShow;
    std::promise<bool> started;
    std::shared_future<bool> go = started.get_future().share();
    std::atomic<bool> quit{ false };
    int exitCode = 0;
    Tabs tabs;
    Session session;
    // The thread says when it ends, so quitting can stop waiting for it.
    std::promise<void> renderEnded;
    std::future<void> renderDone = renderEnded.get_future();
    std::filesystem::path settingsFile = WindowSettings::path();
    std::filesystem::path pipelineCache = settingsFile.empty() ? settingsFile : settingsFile.parent_path() / "pipeline.bin";
    // CCC_GPU=0 keeps the CPU renderer: for broken drivers, and to test it.
    const char* gpuWanted = getenv("CCC_GPU");
    bool useGpu = !gpuWanted || strcmp(gpuWanted, "0") != 0;
    GpuSupervisor gpus([&win, &quit, pipelineCache](Gpu& g) {
        VulkanLibrary library = VulkanLibrary::system();
        bool ok = library && g.start(library, Window::surfaceExtensions(), pipelineCache, true) && !quit &&
                  g.attach(Window::makeSurface, &win, win.width, win.height);
        if (ok) trace("gpu ready");
        return ok;
    });
    trace("window: starting the render thread");
    os::Thread render([&] {
        trace("render thread: start");
        renderLoop(win, tabs, renderer, useGpu ? &gpus : nullptr, firstShow, go, session, inputs, opt, font, quit, exitCode);
        renderEnded.set_value();
        win.renderEnded();
    });
    auto stop = [&] {
        quit = true;
        requestFrame();
    };
    trace("window: threads started");
    bool shellStarted = true;
    if (opt.adopting) tabs.adopt(adopted, 0);
    else if (!restored.tabs.empty()) {
        for (const SessionTab& t : restored.tabs)
            if (!tabs.open(tabArgs(opt, true), t.folder, -1, t.claude)) tabs.open(tabArgs(opt, true), std::string(), -1);
        tabs.select(restored.active);
        shellStarted = !tabs.list.empty() || tabs.open(tabArgs(opt, true));
    }
    else shellStarted = tabs.open(tabArgs(opt, true));
    trace(shellStarted ? "window: tab process started" : "window: tab process failed");
    if (remember && session.begin()) Window::restartAfterReboot("--restore " + std::to_string(Session::processId()));
#ifdef _WIN32
    win.drawOpening = [&firstShow] { firstShow.draw(); };
#endif
    bool created = win.create(clientW, clientH, inputs, saved);
    trace(created ? "window created" : "window: create failed");
    firstShow.end();
    started.set_value(created && shellStarted);
    if (!created || !shellStarted) {
        stop();
        render.join();
        if (created) win.alert("Cannot start the shell process.");
        return 1;
    }
    trace("window: message loop");
    win.runMessageLoop();
    stop();
    // A thread stuck in the driver (an init that never returns, a hung GPU) must not keep ccc from closing.
    auto savePlacement = [&] {
        if (!remember || !win.savedPlacement(saved)) return;
        saved.font = font.family;
        saved.points = font.points;
        saved.save();
    };
    if (!win.finish(render, renderDone, QUIT_WAIT)) {
        savePlacement();
        quitNow(exitCode);
    }
    bool gpuStuck = !gpus.allEnded();
    renderer.reset();
    savePlacement();
    // Closed with tabs (the X, Alt+F4): they reopen with the next ccc. The last tab ended or moved away: nothing to reopen.
    if (tabs.list.empty()) session.end();
    else session.keep();
    tabs.closeAll();
    tabs.list.clear();
    tabs.closed.clear();
    if (gpuStuck) quitNow(exitCode);
    return exitCode;
}


static int run(const std::vector<std::string>& args) {
    trace("main");
    ccc::Shell::settings = settingsCommand;
    bool windowSwitch = false, shellSwitch = false;
    Options opt;
    for (size_t i = 1; i < args.size(); ++i) {
        const std::string& a = args[i];
        if (a.empty()) continue;
        auto next = [&] { return i + 1 < args.size() ? args[++i] : std::string(); };
        if (a == "--vsync") { opt.vsync = next() != "0"; windowSwitch = true; }
        else if (a == "--run") { opt.run = next(); windowSwitch = true; }
        else if (a == "--exit") { opt.exitAfterRun = true; windowSwitch = true; }
        else if (a == "--font") { opt.font = next(); opt.fontGiven = windowSwitch = true; }
        else if (a == "--size") { opt.points = (float)atof(next().c_str()); opt.sizeGiven = windowSwitch = true; }
        else if (a == "--nowrap") { opt.lineWrap = false; windowSwitch = true; }
        else if (a == "--shot") { opt.shot = next(); windowSwitch = true; }
        else if (a == "--tab") opt.tab = true;
        else if (a == "--warm") { opt.warm = true; opt.run = next(); }
        else if (a == "--restore") { opt.restorePid = strtoul(next().c_str(), nullptr, 10); windowSwitch = true; }
        else if (a == "--background") opt.background = windowSwitch = true;
        else if (a == "--claude-hook") return Session::claudeHook();
        else if (a == "--adopt") {
            opt.adoptPid = strtoul(next().c_str(), nullptr, 10);
            opt.adoptX = atoi(next().c_str());
            opt.adoptY = atoi(next().c_str());
            opt.adopting = windowSwitch = true;
        }
        else if (a == "--adopt-under") {
            opt.adoptUnder.process = os::openProcess(strtoul(next().c_str(), nullptr, 10));
            opt.adoptUnder.in = os::takePassedHandle(next());
            opt.adoptUnder.out = os::takePassedHandle(next());
        }
        else if (a == "--headless") {
#ifndef _WIN32
            signal(SIGPIPE, SIG_IGN);
#endif
            return Headless().run(next());
        }
        else if (a[0] == '/' && a.size() > 1 && strchr("cCkK?", a[1])) shellSwitch = true;
    }
    if (opt.tab) {
        trace("tab process");
        os::ignoreConsoleInterrupts();
        // CCC_TAB: the tab, for Claude Code's hook (ccc --claude-hook) in the programs it runs. A file a killed tab with
        // the same pid left behind is not this tab's.
        std::string tabId = std::to_string(Session::processId());
        std::error_code ec;
        std::filesystem::remove(Session::claudeFile(tabId), ec);
#ifdef _WIN32
        _putenv_s("CCC_TAB", tabId.c_str());
#else
        setenv("CCC_TAB", tabId.c_str(), 1);
#endif
        TabOptions t;
        t.in = os::takeStdHandle(0);
        t.out = os::takeStdHandle(1);
        t.lineWrap = opt.lineWrap;
        t.exitAfterRun = opt.exitAfterRun;
        t.run = opt.run;
        t.warm = opt.warm;
        // Ends without destructors: the console server's thread serves console programs for the life of the process
        // and would otherwise run on into the freed server. Everything the window needs was sent before run returns.
        int code = (new TabProcess)->run(t);
        std::fflush(nullptr);
        _exit(code);
    }
    // A desktop launcher or systemd starts ccc with stdin on /dev/null and stdout on the journal: open the window.
    opt.detached = os::detachedStart();
    if (!windowSwitch && (shellSwitch || (os::stdRedirected() && !opt.detached))) return ccc::cliMain();
    trace("window mode");
    os::releaseOwnConsole();
    trace("console released");
    os::ignoreConsoleInterrupts();
    if (opt.background) return runBackground();
    return runWindow(opt);
}

#ifdef _WIN32
int wmain(int argc, wchar_t** argv) {
    os::keepWhenMemoryRunsOut();
    trace("wmain");
    std::vector<std::string> args;
    for (int i = 0; i < argc; ++i) args.push_back(ccc::U(argv[i]));
    trace(("arguments: " + std::to_string(argc)).c_str());
    return run(args);
}
#else
int main(int argc, char** argv) { return run(std::vector<std::string>(argv, argv + argc)); }
#endif
