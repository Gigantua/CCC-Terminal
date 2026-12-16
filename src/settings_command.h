#pragma once
#include <algorithm>
#include <string>
#include "autostart.h"
#include "usersettings.h"

// The SETTINGS command: shows and changes .usersettings and "auto start on login", for every ccc that runs.
inline bool settingsCommand(const std::string& args, std::string& text) {
    // The first word, without its quotes, off the front of the rest.
    std::string rest = ccc::trim(args);
    auto word = [&] {
        size_t end = 0;
        for (bool quoted = false; end < rest.size() && (quoted || !strchr(" \t", rest[end])); ++end) quoted ^= rest[end] == '"';
        std::string w = ccc::unquote(rest.substr(0, end));
        rest = ccc::trim(rest.substr(end));
        return w;
    };
    auto fail = [&](const std::string& why) { text = why + "\n"; return false; };
    UserSettings s = UserSettings::load();
    std::string what = ccc::upper(word());
    if (what.empty()) {
        text = std::string("Auto start on login: ") + (!autostart::supported() ? "needs Windows 2000 or later" : autostart::program().empty() ? "off" : "on") + "\n";
        if (!s.readable) return fail(text + "Cannot read " + UserSettings::path().string());
        if (!s.valid) return fail(text + "Not valid JSON, so ignored: " + UserSettings::path().string());
        text += s.prewarm.empty() ? "Background programs: none\n" : "Background programs:\n";
        size_t width = 0;
        for (auto& p : s.prewarm) width = (std::max)(width, p.first.size());
        for (auto& p : s.prewarm) text += "  " + p.first + (p.second.empty() ? std::string() : std::string(width - p.first.size() + 2, ' ') + p.second) + "\n";
        text += "\nSETTINGS /? shows how to change them.\n";
        return true;
    }
    std::string name = word();
    // A path with spaces is typed in quotes, so it keeps them in the list; a command with arguments does not.
    std::string path = "\"" + name + "\"";
    auto same = std::find_if(s.prewarm.begin(), s.prewarm.end(), [&](const auto& p) { return ccc::ieq(p.first, name) || ccc::ieq(p.first, path); });
    if (name.find(' ') != std::string::npos && (ccc::isFile(name) || ccc::isFile(name + ".exe"))) name = path;
    if (what == "AUTOSTART" && rest.empty() && (ccc::ieq(name, "on") || ccc::ieq(name, "off"))) {
        if (!autostart::supported()) return fail("Auto start needs Windows 2000 or later.");
        bool on = ccc::ieq(name, "on");
        // Also makes the folder and the file, which the hidden ccc and the windows look at.
        if (s.valid && !s.save()) return fail("Cannot write " + UserSettings::path().string());
        if (!autostart::set(on)) return fail("Cannot change what starts on login.");
        if (!on) autostart::stop();
        else if (!autostart::running() && !autostart::start(autostart::program())) return fail("Cannot start the hidden ccc.");
        autostart::announce();
        return true;
    }
    if (what == "ADD" && !name.empty()) {
        if (same == s.prewarm.end()) s.prewarm.push_back({ name, rest });
        else same->second = rest;
    }
    else if (what == "REMOVE" && !name.empty() && rest.empty()) {
        if (same == s.prewarm.end()) return fail(name + " is not in the list.");
        s.prewarm.erase(same);
    }
    else return fail("The syntax of the command is incorrect. SETTINGS /? shows it.");
    if (!s.save()) return fail("Cannot write " + UserSettings::path().string());
    autostart::announce();
    return true;
}
