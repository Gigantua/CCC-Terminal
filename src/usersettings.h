#pragma once
#include <atomic>
#include <fstream>
#include <sstream>
#include <string>
#include <utility>
#include <vector>
#include "../shell/unicode.h"
#include "../shell/util.h"
#include "settings.h"

// Read them (again) at the next chance: at the start, and when the SETTINGS command or the hidden ccc says so.
inline std::atomic<bool> userSettingsChanged{ true };

// The user's settings, written by hand or by the SETTINGS command: .usersettings next to window.txt, as JSON. All of it is
// optional.
//   { "prewarm": { "powershell": "cd \"{dir}\"" } }
// prewarm: commands kept running in the background, each with the line typed into it when it is used ({dir}: the tab's folder).
struct UserSettings {
    std::vector<std::pair<std::string, std::string>> prewarm;
    // Keys this ccc does not know, with their JSON: kept when it writes the file.
    std::vector<std::pair<std::string, std::string>> others;
    bool valid = true;
    // False: the file is there but cannot be read now. It is then not written either.
    bool readable = true;

    static std::filesystem::path path() {
        std::filesystem::path p = WindowSettings::path();
#ifdef _WIN32
        // Windows 95 sets no APPDATA.
        const char* windows = std::getenv("windir");
        if (p.empty() && windows) p = std::filesystem::path(windows) / "Application Data" / "ccc" / "window.txt";
#endif
        return p.empty() ? p : p.parent_path() / ".usersettings";
    }

    static UserSettings load() {
        UserSettings s;
        std::ifstream in(path(), std::ios::binary);
        if (!in) {
            std::error_code ec;
            s.readable = std::filesystem::status(path(), ec).type() == std::filesystem::file_type::not_found;
            return s;
        }
        std::stringstream all;
        all << in.rdbuf();
        std::string text = all.str();
        if (text.rfind("\xEF\xBB\xBF", 0) == 0) text.erase(0, 3);
        Json j{ text };
        s.valid = j.members([&](const std::string& key) {
            if (key != "prewarm") {
                j.peek();
                size_t from = j.at;
                if (!j.skip()) return false;
                s.others.push_back({ key, text.substr(from, j.at - from) });
                return true;
            }
            return j.members([&](const std::string& command) {
                std::string line;
                if (!j.string(line)) return false;
                s.prewarm.push_back({ command, line });
                return true;
            });
        }) && j.atEnd();
        if (!s.valid) { s.prewarm.clear(); s.others.clear(); }
        return s;
    }

    // Through a second file, so that a failed write leaves the old one. A file that is not valid JSON stays as
    // .usersettings.old.
    bool save() const {
        std::filesystem::path to = path();
        if (to.empty() || !readable) return false;
        std::error_code ec;
        // A link (into a folder of dotfiles, say) stays one.
        if (std::filesystem::is_symlink(to, ec)) {
            std::filesystem::path target = std::filesystem::canonical(to, ec);
            if (ec) return false;
            to = target;
        }
        std::filesystem::path tmp = to, old = to;
        tmp += ".tmp";
        old += ".old";
        std::filesystem::create_directories(to.parent_path(), ec);
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        out << "{\n  \"prewarm\": {";
        const char* separator = "\n";
        for (auto& [command, line] : prewarm) {
            out << separator << "    " << quoted(command) << ": " << quoted(line);
            separator = ",\n";
        }
        out << (prewarm.empty() ? "}" : "\n  }");
        for (auto& [key, json] : others) out << ",\n  " << quoted(key) << ": " << json;
        out << "\n}\n";
        out.close();
        if (!out) return false;
#ifndef _WIN32
        std::filesystem::file_status before = std::filesystem::status(to, ec);
        if (std::filesystem::exists(before)) std::filesystem::permissions(tmp, before.permissions(), ec);
#endif
        if (!valid) std::filesystem::rename(to, old, ec);
        std::filesystem::rename(tmp, to, ec);
        return !ec;
    }

private:
    static std::string quoted(const std::string& s) {
        std::string out = "\"";
        for (char c : s) {
            char code[8];
            if ((unsigned char)c < 0x20) { snprintf(code, sizeof code, "\\u%04x", c); out += code; continue; }
            if (c == '"' || c == '\\') out += '\\';
            out += c;
        }
        return out + "\"";
    }

    struct Json {
        const std::string& s;
        size_t at = 0;

        char peek() {
            while (at < s.size() && strchr(" \t\r\n", s[at])) ++at;
            return at < s.size() ? s[at] : 0;
        }
        bool eat(char c) { if (peek() != c) return false; ++at; return true; }
        bool atEnd() { return !peek() && at == s.size(); }

        template <class F> bool members(F member) {
            if (!eat('{')) return false;
            if (eat('}')) return true;
            do {
                std::string key;
                if (!string(key) || !eat(':') || !member(key)) return false;
            } while (eat(','));
            return eat('}');
        }

        bool hex4(uint32_t& v) {
            if (at + 4 > s.size() || s.find_first_not_of("0123456789abcdefABCDEF", at) < at + 4) return false;
            v = (uint32_t)strtoul(s.substr(at, 4).c_str(), nullptr, 16);
            at += 4;
            return true;
        }

        bool string(std::string& out) {
            if (!eat('"')) return false;
            while (at < s.size()) {
                char c = s[at++];
                if (c == '"') return true;
                if (c != '\\') { out += c; continue; }
                if (at == s.size()) return false;
                c = s[at++];
                if (c == 'u') {
                    uint32_t cp, low;
                    if (!hex4(cp)) return false;
                    if (cp >= 0xD800 && cp < 0xDC00 && s.compare(at, 2, "\\u") == 0) {
                        at += 2;
                        if (!hex4(low)) return false;
                        cp = 0x10000 + ((cp - 0xD800) << 10) + ((low - 0xDC00) & 0x3FF);
                    }
                    unicode::appendUtf8(out, cp);
                }
                else if (const char* e = strchr("n\nt\tr\rb\bf\f\"\"\\\\//", c)) out += e[1];
                else return false;
            }
            return false;
        }

        // Any value of a key this ccc does not know.
        bool skip() {
            char c = peek();
            std::string ignored;
            if (c == '"') return string(ignored);
            if (c == '{') return members([&](const std::string&) { return skip(); });
            if (c == '[') {
                ++at;
                if (eat(']')) return true;
                do if (!skip()) return false; while (eat(','));
                return eat(']');
            }
            size_t from = at;
            while (at < s.size() && (isalnum((unsigned char)s[at]) || strchr("+-.", s[at]))) ++at;
            return at > from;
        }
    };
};
