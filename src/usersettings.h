#pragma once
#include <fstream>
#include <sstream>
#include <string>
#include <utility>
#include <vector>
#include "../shell/unicode.h"
#include "../shell/util.h"
#include "settings.h"

// The settings the user writes by hand: .usersettings next to window.txt, as JSON. All of it is optional.
//   { "prewarm": { "powershell": "cd \"{dir}\"" } }
// prewarm: commands kept running in the background, each with the line typed into it when it is used ({dir}: the tab's folder).
struct UserSettings {
    std::vector<std::pair<std::string, std::string>> prewarm;
    bool valid = true;

    static std::filesystem::path path() {
        std::filesystem::path p = WindowSettings::path();
        return p.empty() ? p : p.parent_path() / ".usersettings";
    }

    static UserSettings load() {
        UserSettings s;
        std::ifstream in(path(), std::ios::binary);
        if (!in) return s;
        std::stringstream all;
        all << in.rdbuf();
        std::string text = all.str();
        if (text.rfind("\xEF\xBB\xBF", 0) == 0) text.erase(0, 3);
        Json j{ text };
        s.valid = j.members([&](const std::string& key) {
            if (key != "prewarm") return j.skip();
            return j.members([&](const std::string& command) {
                std::string line;
                if (!j.string(line)) return false;
                s.prewarm.push_back({ command, line });
                return true;
            });
        }) && j.atEnd();
        if (!s.valid) s.prewarm.clear();
        return s;
    }

private:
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
