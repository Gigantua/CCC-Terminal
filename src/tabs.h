#pragma once
#include <functional>
#include <memory>
#include "session.h"
#include "strip.h"
#include "tab.h"
#include "usersettings.h"

inline std::string quoteArg(const std::string& a) {
    if (!a.empty() && a.find_first_of(" \t\"") == std::string::npos) return a;
    std::string out = "\"";
    size_t slashes = 0;
    for (char c : a) {
        if (c == '\\') { ++slashes; continue; }
        out.append(c == '"' ? slashes * 2 + 1 : slashes, '\\');
        slashes = 0;
        out += c;
    }
    out.append(slashes * 2, '\\');
    return out + "\"";
}

struct TabRequests {
    bool font = false, bell = false, clipboardWanted = false, clipboardSet = false;
    std::string clipboard;
    std::vector<std::string> opens;
    std::vector<std::pair<std::string, std::string>> notifications;
    std::string family;
    float points = 0;
    int cols = 0, rows = 0;
    std::vector<std::string> prints;
    // A command typed in the tab that may wait in the background.
    std::string warm;
};

class Tab {
public:
    screen::View shown;
    std::atomic<bool> active{ false }, activity{ false }, exited{ false }, settled{ false };
    // This tab's program came from the background and covers the tab it was typed in, which returns when the program ends.
    std::unique_ptr<Tab> under;
    std::atomic<int> exitCode{ 0 }, progressState{ 0 }, progressValue{ 0 };

    // claude: the Claude Code session the tab reopens, kept as the tab's until Claude Code's hook reports one.
    bool start(const std::string& args, const std::string& dir, const std::string& claude = std::string()) {
        os::Handle childIn, childOut;
        if (!os::createPipe(childIn, channel.out, 1 << 16)) return false;
        if (!os::createPipe(channel.in, childOut, 1 << 20)) { os::close(childIn); return false; }
        claudeHint = claude;
        os::Spawn s;
        s.exe = os::selfPath();
        s.cmdline = quoteArg(s.exe) + " --tab" + args;
        if (!claude.empty()) s.cmdline += " --run " + quoteArg("claude --resume " + claude);
        s.dir = dir;
        cwdText = dir;
        s.in = childIn;
        s.out = childOut;
        s.hidden = true;
        s.noConsole = true;
        int error = 0;
        bool ok = os::spawn(s, process, error);
        os::close(childIn);
        os::close(childOut);
        if (!ok) return false;
        reader = os::Thread([this] { readLoop(); });
        return true;
    }

    // covered: under a program from the background, whose end this window reports to the tab.
    void adopt(const TabEnds& h, bool covered = false) {
        channel.in = h.in;
        channel.out = h.out;
        process = h.process;
        resume(covered);
    }

    void resume(bool covered = false) {
        if (reader.joinable()) reader.join();
        handedOff = false;
        activity = false;
        reader = os::Thread([this] { readLoop(); });
        Packet p(Msg::Attach);
        p.put(covered);
        channel.send(p);
    }

    bool parked() const { return handedOff; }

    bool detach(TabEnds& h) {
        Packet p(Msg::Detach);
        channel.send(p);
        if (reader.joinable()) reader.join();
        if (!handedOff) return false;
        h.in = channel.in;
        h.out = channel.out;
        h.process = process;
        channel.in = channel.out = os::NO_HANDLE;
        process = os::Process();
        return true;
    }

    ~Tab() {
        if (process != os::Process()) {
            close();
            if (!os::waitProcessFor(process, 5000)) os::killProcess(process);
        }
        if (reader.joinable()) reader.join();
        channel.close();
        os::closeProcess(process);
    }

    void close() {
        Packet p(Msg::Close);
        channel.send(p);
        if (under) under->close();
    }
    // The commands that wait in the background, which the tab may ask for.
    void offerWarm(const std::vector<std::string>& commands) {
        Packet p(Msg::WarmList);
        p.put((uint32_t)commands.size());
        for (const std::string& c : commands) p.put(c);
        channel.send(p);
    }
    // Types a line into the program running in the tab.
    void use(const std::string& line) { Packet p(Msg::Use); p.put(line); channel.send(p); }
    // The answer to the tab's Warm request: the program ran and ended, or there is none and the tab starts it itself.
    void warmEnd(bool ran, int code) { Packet p(Msg::WarmEnd); p.put(ran).put((int32_t)code); channel.send(p); }
    void park() { Packet p(Msg::Detach); channel.send(p); }
    void focus(bool on) { input({ InputEvent::Focus, on ? 1 : 0 }); }
    void input(const InputEvent& e) { Packet p(Msg::Input); putInput(p, e); channel.send(p); }
    void size(int w, int h) { Packet p(Msg::Size); p.put((int32_t)w).put((int32_t)h); channel.send(p); }
    void metrics(const FontMetrics& m, int barWidth, const std::string& family, float points) {
        Packet p(Msg::Metrics);
        p.put(m).put((int32_t)barWidth).put(family).put(points);
        channel.send(p);
    }

    bool takeView() {
        {
            std::lock_guard<std::mutex> l(m);
            if (!fresh) return false;
            std::swap(shown, pending);
            fresh = false;
        }
        Packet p(Msg::Ready);
        channel.send(p);
        return true;
    }

    std::string title() { std::lock_guard<std::mutex> l(m); return titleText; }
    std::string cwd() { if (under) return under->cwd(); std::lock_guard<std::mutex> l(m); return cwdText; }

    // The Claude Code session running in the tab, or empty. Reads the hook's file at most once a second.
    std::string claude() {
        double now = secondsNow();
        if (now < claudeCheckedAt + 1) return claudeText;
        claudeCheckedAt = now;
        // The tab process's pid is its CCC_TAB, so a tab moved to another window keeps its session.
        std::filesystem::path f = Session::claudeFile(std::to_string(os::processId(process)));
        std::error_code ec;
        if (!f.empty() && std::filesystem::exists(f, ec)) {
            claudeText = Session::readText(f);
            claudeHint.clear();
            claudeSeen = true;
        }
        else claudeText = claudeSeen ? std::string() : claudeHint;
        return claudeText;
    }

    TabRequests takeRequests() { std::lock_guard<std::mutex> l(m); return std::exchange(requests, TabRequests()); }

private:
    Channel channel;
    os::Process process;
    os::Thread reader;
    std::mutex m;
    screen::View pending;
    bool fresh = false;
    std::atomic<bool> handedOff{ false };
    std::string titleText = "ccc", cwdText;
    TabRequests requests;
    BitmapCache bitmaps;
    std::string claudeHint, claudeText;
    double claudeCheckedAt = -10;
    bool claudeSeen = false;

    void readLoop() {
        Msg kind;
        std::vector<char> body;
        screen::View incoming;
        while (channel.receive(kind, body)) {
            Unpacker u(body);
            if (kind == Msg::Detached) { handedOff = true; return; }
            if (kind == Msg::Frame) {
                getView(u, incoming, bitmaps);
                std::lock_guard<std::mutex> l(m);
                std::swap(pending, incoming);
                fresh = true;
                if (!active) activity = true;
            }
            else {
                std::lock_guard<std::mutex> l(m);
                switch (kind) {
                case Msg::Title: titleText = u.text<std::string>(); break;
                case Msg::Cwd: cwdText = u.text<std::string>(); break;
                case Msg::Font: requests.font = true; requests.family = u.text<std::string>(); requests.points = u.get<float>(); break;
                case Msg::Resize: requests.cols = u.get<int32_t>(); requests.rows = u.get<int32_t>(); break;
                case Msg::Print: requests.prints.push_back(u.text<std::string>()); break;
                case Msg::Exit: exitCode = u.get<int32_t>(); break;
                case Msg::Bell: requests.bell = true; if (!active) activity = true; break;
                case Msg::Notify: { std::string t = u.text<std::string>(); requests.notifications.push_back({ t, u.text<std::string>() }); break; }
                case Msg::Progress: progressState = u.get<int32_t>(); progressValue = u.get<int32_t>(); break;
                case Msg::Image: { auto b = getBitmap(u); bitmaps[b->key] = b; break; }
                case Msg::ImageDrop: bitmaps.erase(u.get<uint64_t>()); break;
                case Msg::ClipboardSet: requests.clipboardSet = true; requests.clipboard = u.text<std::string>(); break;
                case Msg::ClipboardGet: requests.clipboardWanted = true; break;
                case Msg::Warm: requests.warm = u.text<std::string>(); break;
                case Msg::Settled: settled = true; break;
                case Msg::Open: requests.opens.push_back(u.text<std::string>()); break;
                default: break;
                }
            }
            requestFrame();
        }
        exited = true;
        requestFrame();
    }
};

struct ClosedTab {
    std::unique_ptr<Tab> live;
    std::string cwd;
    int index = 0;
    double closedAt = 0;
};

inline void endInBackground(std::unique_ptr<Tab> t) {
    if (!t) return;
    t->close();
    // The pooled thread ends the tab: its job, holding the only reference, is destroyed there.
    os::Thread([dying = std::shared_ptr<Tab>(std::move(t))] {}).detach();
}

class Tabs {
public:
    // Set while the hidden ccc (background.h) keeps the background commands for every window: takes one from it.
    std::function<bool(const std::string&, TabHandoff&)> fromBackground;

    // Starts the user's background commands, and each one again after a tab took it.
    void keepWarm(const std::string& args) {
        if (fromBackground) {
            for (Spare& s : spares) endInBackground(std::move(s.tab));
            return;
        }
        for (Spare& s : spares) {
            if (s.tab && s.tab->exited) {
                // Ended before it was ready (not found, or it does not wait for input): no second try.
                s.off = !s.tab->settled;
                trace(("background program ended: " + s.command).c_str());
                endInBackground(std::move(s.tab));
            }
            if (!s.tab && !s.off) {
                s.tab = std::make_unique<Tab>();
                if (!s.tab->start(args + " --warm " + quoteArg(s.command), homeFolder())) {
                    trace(("background program does not start: " + s.command).c_str());
                    s.tab.reset();
                    s.off = true;
                    continue;
                }
                fit(*s.tab);
            }
            if (s.tab) s.tab->takeView();
        }
    }

    void setWarm(const std::vector<std::pair<std::string, std::string>>& commands) {
        std::vector<Spare> old = std::exchange(spares, {});
        for (auto& [command, line] : commands) {
            spares.push_back({ command, line });
            // One that runs already stays.
            for (Spare& o : old)
                if (o.tab && ccc::ieq(o.command, command)) spares.back().tab = std::move(o.tab);
        }
        for (Spare& o : old) endInBackground(std::move(o.tab));
        for (auto& t : list) offer(*t);
    }

    // For the hidden ccc: gives a background command away to a window.
    bool giveWarm(const std::string& command, TabHandoff& h) {
        for (Spare& s : spares) {
            if (!ccc::ieq(s.command, command) || !s.tab || s.tab->exited || !s.tab->detach(h)) continue;
            s.tab.reset();
            return true;
        }
        return false;
    }

    // Puts the background command in the place of the tab it was typed in, also while it still loads, or tells the tab to
    // start it itself.
    void cover(int i, const std::string& command) {
        for (Spare& s : spares) {
            if (!ccc::ieq(s.command, command)) continue;
            if (fromBackground) {
                TabHandoff h;
                // The hidden ccc has gone or was replaced: look for it again, and else keep them here.
                if (!fromBackground(command, h)) { userSettingsChanged = true; break; }
                s.tab = std::make_unique<Tab>();
                s.tab->adopt(h);
                fit(*s.tab);
            }
            if (!s.tab || s.tab->exited) break;
            std::string line = s.line, dir = list[i]->cwd();
            for (size_t at = 0; (at = line.find("{dir}", at)) != std::string::npos; at += dir.size()) line.replace(at, 5, dir);
            std::unique_ptr<Tab> t = std::move(s.tab);
            t->takeRequests();
            if (!line.empty()) t->use(line);
            std::unique_ptr<Tab> covered = std::move(list[i]);
            replace(i, std::move(t), covered.get());
            list[i]->under = std::move(covered);
            return;
        }
        list[i]->warmEnd(false, 0);
    }

    static constexpr int MAX_CLOSED = 10, MAX_PARKED = 5;
    static constexpr double PARK_SECONDS = 15;
    std::vector<std::unique_ptr<Tab>> list;
    std::vector<ClosedTab> closed;
    int active = 0;

    Tab* current() { return list.empty() ? nullptr : list[active].get(); }

    bool open(const std::string& args) { return open(args, current() ? current()->cwd() : std::string(), (int)list.size()); }

    bool open(const std::string& args, const std::string& dir, int index, const std::string& claude = std::string()) {
        auto t = std::make_unique<Tab>();
        if (!t->start(args, dir, claude)) return false;
        insert(std::move(t), index);
        return true;
    }

    bool reopen(const std::string& args) {
        if (closed.empty()) return false;
        ClosedTab c = std::move(closed.back());
        closed.pop_back();
        if (!c.live) return open(args, c.cwd, c.index);
        c.live->resume();
        insert(std::move(c.live), c.index);
        return true;
    }

    void closeOthers(int keep) {
        for (int i = 0; i < (int)list.size(); ++i)
            if (i != keep) close(i);
    }

    void closeRight(int from) {
        for (int i = from + 1; i < (int)list.size(); ++i) close(i);
    }

    void adopt(const TabHandoff& h, int index) {
        auto t = std::make_unique<Tab>();
        t->adopt(h);
        if (h.covers()) {
            t->under = std::make_unique<Tab>();
            t->under->adopt(h.under, true);
        }
        insert(std::move(t), index);
    }

    void insert(std::unique_ptr<Tab> t, int index) {
        fit(*t);
        index = index < 0 || index > (int)list.size() ? (int)list.size() : index;
        if (index <= active && !list.empty()) ++active;
        list.insert(list.begin() + index, std::move(t));
        select(index);
    }

    bool take(int i, TabHandoff& h) {
        if (i < 0 || i >= (int)list.size() || !list[i]->detach(h)) return false;
        // One that has ended stays behind.
        if (list[i]->under && !list[i]->under->detach(h.under)) endInBackground(std::move(list[i]->under));
        list[i]->active = false;
        list.erase(list.begin() + i);
        if (active > i || active >= (int)list.size()) active = (std::max)(0, active - 1);
        if (!list.empty()) select(active);
        return true;
    }

    void move(int from, int to) {
        if (from < 0 || from >= (int)list.size() || to < 0 || to >= (int)list.size() || from == to) return;
        Tab* shownTab = current();
        auto t = std::move(list[from]);
        list.erase(list.begin() + from);
        list.insert(list.begin() + to, std::move(t));
        for (int i = 0; i < (int)list.size(); ++i)
            if (list[i].get() == shownTab) active = i;
    }

    void select(int i) {
        if (i < 0 || i >= (int)list.size()) return;
        Tab* old = current();
        if (old) old->active = false;
        active = i;
        list[i]->active = true;
        list[i]->activity = false;
        if (focused && old != list[i].get()) {
            if (old) old->focus(false);
            list[i]->focus(true);
        }
    }

    void focus(bool on) {
        focused = on;
        if (Tab* t = current()) t->focus(on);
    }

    void cycle(int step) { if (!list.empty()) select((active + step + (int)list.size()) % (int)list.size()); }

    void close(int i) { if (i >= 0 && i < (int)list.size()) list[i]->park(); }

    void closeAll() {
        for (auto& t : list) t->close();
        for (auto& c : closed)
            if (c.live) c.live->close();
        for (Spare& s : spares)
            if (s.tab) s.tab->close();
    }

    bool reap(int& lastExitCode) {
        bool removed = false;
        for (int i = (int)list.size() - 1; i >= 0; --i) {
            bool parked = list[i]->parked();
            if (!parked && !list[i]->exited) continue;
            if (!parked && list[i]->under) { uncover(i, list[i]->exitCode); continue; }
            if (!parked) lastExitCode = list[i]->exitCode;
            list[i]->active = false;
            ClosedTab c{ nullptr, list[i]->cwd(), i, secondsNow() };
            if (parked) c.live = std::move(list[i]);
            closed.push_back(std::move(c));
            list.erase(list.begin() + i);
            if (active > i || active >= (int)list.size()) active = (std::max)(0, active - 1);
            removed = true;
        }
        if (removed) trimClosed();
        if (removed && !list.empty()) select(active);
        return removed;
    }

    void trimClosed() {
        while ((int)closed.size() > MAX_CLOSED) {
            endInBackground(std::move(closed.front().live));
            closed.erase(closed.begin());
        }
        int live = 0;
        for (int i = (int)closed.size() - 1; i >= 0; --i)
            if (closed[i].live && ++live > MAX_PARKED) endInBackground(std::move(closed[i].live));
    }

    unsigned expireParked() {
        double now = secondsNow(), next = -1;
        for (ClosedTab& c : closed) {
            if (!c.live) continue;
            double left = c.closedAt + PARK_SECONDS - now;
            if (left <= 0) endInBackground(std::move(c.live));
            else if (next < 0 || left < next) next = left;
        }
        return next < 0 ? NO_LIMIT : (unsigned)(next * 1000) + 1;
    }

    void broadcastMetrics(const FontMetrics& m, int bar, const std::string& fam, float pts) {
        metrics = m;
        barWidth = bar;
        family = fam;
        points = pts;
        hasMetrics = true;
        for (auto& t : list) t->metrics(m, bar, fam, pts);
        for (Spare& s : spares)
            if (s.tab) s.tab->metrics(m, bar, fam, pts);
    }

    void broadcastSize(int w, int h) {
        if (w == width && h == height) return;
        width = w;
        height = h;
        for (auto& t : list) t->size(w, h);
        for (Spare& s : spares)
            if (s.tab) s.tab->size(w, h);
    }

    std::vector<SessionTab> sessionTabs() {
        std::vector<SessionTab> out;
        for (auto& t : list) out.push_back({ t->cwd(), t->claude() });
        return out;
    }

    std::vector<StripTab> stripTabs() {
        std::vector<StripTab> out;
        for (auto& t : list) out.push_back({ strip::codepoints(t->title()), t->activity.load() });
        return out;
    }

private:
    struct Spare {
        std::string command, line;
        std::unique_ptr<Tab> tab;
        bool off = false;
    };
    std::vector<Spare> spares;
    bool offered = false;

    static std::string homeFolder() {
        for (const std::string& e : os::environment())
#ifdef _WIN32
            if (ccc::ieq(e.substr(0, 12), "USERPROFILE=")) return e.substr(12);
#else
            if (e.rfind("HOME=", 0) == 0) return e.substr(5);
#endif
        return std::string();
    }

    void offer(Tab& t) {
        std::vector<std::string> commands;
        for (Spare& s : spares) commands.push_back(s.command);
        // An empty list only to take back an earlier one.
        if (!commands.empty() || offered) t.offerWarm(commands);
        offered |= !commands.empty();
    }

    // The window's font, size and background commands, for a tab that is new to it.
    void fit(Tab& t) {
        offer(t);
        if (hasMetrics) t.metrics(metrics, barWidth, family, points);
        if (width > 0) t.size(width, height);
    }

    void replace(int i, std::unique_ptr<Tab> t, Tab* old) {
        list[i] = std::move(t);
        bool front = i == active;
        if (old) old->active = false;
        list[i]->active = front;
        list[i]->activity = false;
        if (!front || !focused) return;
        if (old) old->focus(false);
        list[i]->focus(true);
    }

    void uncover(int i, int code) {
        std::unique_ptr<Tab> over = std::move(list[i]);
        std::unique_ptr<Tab> t = std::move(over->under);
        fit(*t);
        // Ended while it loaded: the tab starts it itself and shows what it says.
        t->warmEnd(over->settled, code);
        replace(i, std::move(t), nullptr);
        endInBackground(std::move(over));
    }

    FontMetrics metrics;
    int barWidth = 12;
    std::string family;
    float points = 12;
    bool hasMetrics = false, focused = true;
    int width = 0, height = 0;
};
