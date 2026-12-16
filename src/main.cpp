#include "../shell/thunks9x.h"
#include "../shell/cli.h"
#include "glyphs.h"
#include "cpu_renderer.h"
#include "gpu_vulkan.h"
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

static void applyFont(const FontChoice& font, GlyphCache& glyphs, FontSetter& setter, Renderer& renderer, Tabs& tabs, Window& win, unsigned dpi) {
    renderer.waitIdle();
    if (!setter.set(glyphs, font, dpi)) return;
    glyphs.attach(renderer.atlas(), (uint32_t)(Renderer::ATLAS_BYTES / ((size_t)glyphs.tileTexels() * 4)));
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

// The GPU, started in the background while the CPU draws, waiting for the render thread to take it over.
class Handover {
public:
    void give(std::unique_ptr<Renderer> gpu) {
        {
            std::lock_guard<std::mutex> l(m);
            ready = std::move(gpu);
            waiting = true;
        }
        wakeFrame();
    }

    std::unique_ptr<Renderer> take() {
        if (!waiting) return nullptr;
        std::lock_guard<std::mutex> l(m);
        waiting = false;
        return std::move(ready);
    }

    // The first frame is on screen (or will never be: the window closed).
    void shown() {
        std::lock_guard<std::mutex> l(m);
        if (!shownSet) { shownSet = true; firstFrame.set_value(); }
    }

    void waitShown() { shownFuture.wait(); }

private:
    std::promise<void> firstFrame;
    std::shared_future<void> shownFuture = firstFrame.get_future().share();
    bool shownSet = false;
    std::mutex m;
    std::unique_ptr<Renderer> ready;
    std::atomic<bool> waiting{ false };
};

constexpr std::chrono::milliseconds QUIT_WAIT{ 3000 };

static bool joinWithin(os::Thread& t, std::future<void>& done) {
    if (done.wait_for(QUIT_WAIT) != std::future_status::ready) {
        t.detach();
        return false;
    }
    t.join();
    return true;
}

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

// Starts before the window: the glyph cache and the font take ~10 ms, done while the window and the tabs come up. go
// says whether the window and the shell started.
static void renderLoop(Window& win, Tabs& tabs, std::unique_ptr<Renderer>& current, Handover& handover, std::shared_future<bool> go, Session& session, InputQueue& inputs, const Options& opt, FontChoice& font, const std::atomic<bool>& quit, int& exitCode) {
    constexpr unsigned RECOVER_MS = 500, RETRY_MS = 2000;
    GlyphCache glyphs;
    FontSetter setter;
    bool ready = glyphs.init();
    trace(ready ? "render thread: glyphs ready" : "render thread: no glyphs");
    if (ready) setter.set(glyphs, font, Window::systemDpi());
    trace("render thread: font set, waiting for the window");
    if (!go.get()) return;
    trace("render thread: go");
    if (!ready) {
        win.alert("Cannot load a font for the terminal.");
        win.requestClose();
        return;
    }
    bool warm = !opt.exitAfterRun && opt.shot.empty(), opening = true;
    unsigned appliedDpi = 0;
    bool blinking = true, firstFrame = true;
    std::string shownTitle;
    Console::Frame bar;
    int shownProgress = 0;
    // The CPU renderer, kept until the GPU has drawn its first frame, so the window never goes blank in between.
    std::unique_ptr<Renderer> retired;
    // A GPU that could not be built again after a reset: the CPU draws while it is retried every few seconds.
    std::unique_ptr<Renderer> lostGpu;
    double retryAt = 0;
    while (!quit) {
        waitForChange(blinking, (std::min)(tabs.expireParked(), current->lost() ? RECOVER_MS : lostGpu ? RETRY_MS : NO_LIMIT));
        if (quit) break;
        if (std::unique_ptr<Renderer> next = handover.take()) {
            if (appliedDpi) glyphs.moveAtlas(next->atlas());
            retired = std::move(current);
            current = std::move(next);
            trace("handover to the GPU");
        }
        // A GPU driver reset kills every Vulkan object: build them again and refill the glyph atlas. While the driver is
        // gone (an update, a removed GPU) the CPU draws, so the window does not freeze.
        if (current->lost()) {
            appliedDpi = 0;
            if (!current->recover()) {
                trace("gpu lost: the CPU draws");
                lostGpu = std::move(current);
                retired.reset();
                current = std::make_unique<CpuRenderer>(Window::showPixels, &win);
                win.resumePixels();
                retryAt = secondsNow() + RETRY_MS / 1000.0;
            }
        }
        if (lostGpu && secondsNow() >= retryAt) {
            if (lostGpu->recover()) {
                trace("gpu back");
                retired = std::move(current);
                current = std::move(lostGpu);
                appliedDpi = 0;
            }
            else retryAt = secondsNow() + RETRY_MS / 1000.0;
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
        bool blinkOn = blinkPhaseOn(secondsNow()), focused = win.focused;
        screen::Highlight highlight = view.highlight;
        highlight.hollowCursor = !focused;
        if (!blinkOn && focused) highlight.cursorRow = highlight.cursorCol = -1;
        strip::layout(bar, strip, tabs.stripTabs(), tabs.active, win.stripHover(), view.bg);
        size_t termCells = (size_t)view.frame.cols * view.frame.rows;
        GpuCell* cells = gpu.cells(termCells + bar.cols);
        if (!cells) { wakeFrame(); continue; }
        Menu menu = win.menuView();
        Console::Frame withMenu;
        if (menu.open) { withMenu = view.frame; menu.draw(withMenu); }
        const Console::Frame& shownFrame = menu.open ? withMenu : view.frame;
        auto build = [&] {
            return screen::buildCells(shownFrame, highlight, view.fg, view.bg, glyphs, cells) &&
                   screen::buildCells(bar, screen::Highlight(), view.fg, view.bg, glyphs, cells + termCells);
        };
        if (!build()) {
            gpu.waitIdle();
            glyphs.reset();
            gpu.invalidate();
            build();
        }
        GpuConstants k = stripConstants(screen::constants(view, glyphs.metrics(), w, termH, win.scrollbarWidth, blinkOn), strip, view, win, dpi, (int)tabs.list.size());
        k.stripOffset = (uint32_t)termCells;
        k.stripCols = bar.cols;
        k.pictureCount = screen::uploadPictures(view.frame, glyphs.metrics(), gpu);
        gpu.draw(k, opt.vsync, opt.shot);
        if (firstFrame) {
            firstFrame = false;
            trace("first frame shown");
            wakeFrame();
            win.activate();
            handover.shown();
        }
        if (retired && gpu.presented() && !gpu.lost()) {
            win.stopPixels();
            retired.reset();
        }
        if (gpu.lost()) wakeFrame();
        else if (opt.vsync && !gpu.pacesItself()) Window::waitForCompositor();
        blinking = (focused && view.highlight.cursorRow >= 0) || view.frame.blinking;
    }
    current->waitIdle();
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
    Handover handover;
    std::promise<bool> started;
    std::shared_future<bool> go = started.get_future().share();
    std::atomic<bool> quit{ false };
    int exitCode = 0;
    Tabs tabs;
    Session session;
    // Each thread says when it ends, so quitting can stop waiting for one stuck in a driver call.
    std::promise<void> renderEnded, gpuEnded;
    std::future<void> renderDone = renderEnded.get_future(), gpuDone = gpuEnded.get_future();
    trace("window: starting the render thread");
    os::Thread render([&] {
        trace("render thread: start");
        renderLoop(win, tabs, renderer, handover, go, session, inputs, opt, font, quit, exitCode);
        renderEnded.set_value();
        win.renderEnded();
    });
    std::filesystem::path settingsFile = WindowSettings::path();
    std::filesystem::path pipelineCache = settingsFile.empty() ? settingsFile : settingsFile.parent_path() / "pipeline.bin";
    // CCC_GPU=0 keeps the CPU renderer: for broken drivers, and to test it.
    const char* gpuWanted = getenv("CCC_GPU");
    bool useGpu = !gpuWanted || strcmp(gpuWanted, "0") != 0;
    os::Thread gpuStart([&] {
        struct Ended {
            std::promise<void>& p;
            ~Ended() { p.set_value(); }
        } ended{ gpuEnded };
        // The driver loads its libraries under the process's loader lock, which the window and the font need as well:
        // start once the first frame is on screen.
        handover.waitShown();
        if (!go.get() || quit || !useGpu) return;
        VulkanLibrary library = VulkanLibrary::system();
        auto g = std::make_unique<Gpu>();
        bool ok = library && g->start(library, Window::surfaceExtensions(), pipelineCache, true) && !quit &&
                  g->attach(Window::makeSurface, &win, win.width, win.height);
        trace(ok ? "gpu ready" : "no gpu: the CPU keeps drawing");
        if (ok) handover.give(std::move(g));
    });
    auto stop = [&] {
        quit = true;
        handover.shown();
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
    bool created = win.create(clientW, clientH, inputs, saved);
    trace(created ? "window created" : "window: create failed");
    started.set_value(created && shellStarted);
    if (!created || !shellStarted) {
        stop();
        render.join();
        if (!joinWithin(gpuStart, gpuDone)) quitNow(1);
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
    bool gpuStuck = !joinWithin(gpuStart, gpuDone);
    renderer.reset();
    handover.take();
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
    trace("wmain");
    std::vector<std::string> args;
    for (int i = 0; i < argc; ++i) args.push_back(ccc::U(argv[i]));
    trace(("arguments: " + std::to_string(argc)).c_str());
    return run(args);
}
#else
int main(int argc, char** argv) { return run(std::vector<std::string>(argv, argv + argc)); }
#endif
