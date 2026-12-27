#include "util.hpp"

#include <algorithm>
#include <cstdlib>
#include <ctime>
#include <cerrno>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>

#include <mach-o/dyld.h>
#include <unistd.h>

namespace {
// Length of the valid UTF-8 sequence starting at s[i], or 0 if it is invalid.
size_t sequence_length(const std::string& s, size_t i) {
    auto byte = [&](size_t k) { return static_cast<unsigned char>(s[k]); };
    unsigned char b = byte(i);
    size_t n;
    if (b < 0x80) return 1;
    else if (b >= 0xC2 && b <= 0xDF) n = 2;
    else if (b >= 0xE0 && b <= 0xEF) n = 3;
    else if (b >= 0xF0 && b <= 0xF4) n = 4;
    else return 0;
    if (i + n > s.size()) return 0;
    for (size_t k = 1; k < n; ++k)
        if ((byte(i + k) & 0xC0) != 0x80) return 0;
    unsigned char c = byte(i + 1);
    if ((b == 0xE0 && c < 0xA0) || (b == 0xED && c > 0x9F) || (b == 0xF0 && c < 0x90) || (b == 0xF4 && c > 0x8F)) return 0;
    return n;
}

bool continuation(char c) { return (static_cast<unsigned char>(c) & 0xC0) == 0x80; }
} // namespace

std::string scrub(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        if (size_t n = sequence_length(s, i)) {
            out.append(s, i, n);
            i += n;
        } else {
            out += "\xEF\xBF\xBD";
            ++i;
        }
    }
    return out;
}

std::string clip(const std::string& raw, size_t max_chars) {
    std::string s = scrub(raw);
    size_t chars = 0;
    for (size_t i = 0; i < s.size(); ++i)
        if (!continuation(s[i]) && ++chars > max_chars) return s.substr(0, i) + "…";
    return s;
}

std::string last_chars(const std::string& raw, size_t max_chars) {
    std::string s = scrub(raw);
    size_t chars = 0;
    for (size_t i = s.size(); i-- > 0;)
        if (!continuation(s[i]) && ++chars == max_chars) return s.substr(i);
    return s;
}

std::string strip(const std::string& s) {
    const char* space = " \t\r\n\v\f";
    size_t a = s.find_first_not_of(space);
    return a == std::string::npos ? "" : s.substr(a, s.find_last_not_of(space) - a + 1);
}

std::string first_line(const std::string& s) {
    std::string t = strip(s);
    return strip(t.substr(0, t.find('\n')));
}

std::string now_iso() { return iso(std::time(nullptr)); }

std::string iso(std::time_t t) {
    std::tm tm{};
    gmtime_r(&t, &tm);
    char buf[32];
    std::strftime(buf, sizeof buf, "%Y-%m-%dT%H:%M:%SZ", &tm);
    return buf;
}

const json& at(const json& j, const char* key) {
    static const json null;
    if (!j.is_object()) return null;
    auto it = j.find(key);
    return it == j.end() ? null : *it;
}

std::string str(const json& j, const char* key) {
    const json& v = at(j, key);
    return v.is_string() ? v.get<std::string>() : "";
}

bool truthy(const json& j, const char* key) {
    const json& v = at(j, key);
    return !v.is_null() && v != json(false);
}

json slice(const json& j, std::initializer_list<const char*> keys) {
    json out = json::object();
    for (const char* k : keys)
        if (j.contains(k)) out[k] = j[k];
    return out;
}

std::string dump(const json& j, int indent) {
    return j.dump(indent, ' ', false, json::error_handler_t::replace);
}

std::optional<std::string> read_file(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    if (!in) return std::nullopt;
    std::ostringstream out;
    out << in.rdbuf();
    return out.str();
}

bool write_file(const fs::path& p, const std::string& text) {
    fs::path tmp = p;
    tmp += ".tmp";
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    out << text;
    out.close();
    std::error_code err;
    if (out) fs::rename(tmp, p, err);
    if (out && !err) return true;
    std::cerr << now_iso() << " Could not write " << p.string() << std::endl;
    return false;
}

bool within(const fs::path& path, const fs::path& root) {
    auto [r, p] = std::mismatch(root.begin(), root.end(), path.begin(), path.end());
    return r == root.end();
}

fs::path expand(const std::string& path, const fs::path& base) {
    const char* home = std::getenv("HOME");
    if (home && (path == "~" || path.rfind("~/", 0) == 0)) return fs::path(home + path.substr(1)).lexically_normal();
    return (base / path).lexically_normal(); // an absolute path replaces the base
}

fs::path executable_path() {
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::string buf(size, '\0');
    if (_NSGetExecutablePath(buf.data(), &size) != 0) throw std::runtime_error("Cannot find Fred's own path");
    return fs::canonical(buf.c_str());
}

Config Config::load() {
    Config c;
    c.root = executable_path().parent_path().parent_path(); // fred/bin/fred or fred/build/fred
    const char* file = std::getenv("FRED_CONFIG");
    fs::path path = file ? fs::path(file) : c.root / "config.json";
    auto text = read_file(path);
    if (!text) throw std::runtime_error("Cannot read " + path.string() + ": " + std::strerror(errno));
    json j = json::parse(*text);

    const char* data = std::getenv("FRED_DATA");
    c.data = data ? fs::absolute(data) : c.root / "data";
    // A value of the wrong type must not quietly switch off a limit, so refuse it by name.
    auto given = [&](const char* key, bool ok, const char* want) {
        if (at(j, key).is_null()) return false;
        if (!ok) throw std::runtime_error(path.string() + ": \"" + key + "\" must be " + want);
        return true;
    };
    auto number = [&](const char* key, double& into) {
        const json& v = at(j, key);
        if (given(key, v.is_number() && v.get<double>() >= 0, "a number, 0 or more")) into = v.get<double>();
    };
    auto word = [&](const char* key, std::string& into) {
        if (given(key, at(j, key).is_string(), "text in quotes")) into = str(j, key);
    };
    auto words = [&](const char* key, std::vector<std::string> otherwise) {
        const json& v = at(j, key);
        bool ok = v.is_array() && std::all_of(v.begin(), v.end(), [](const json& x) { return x.is_string(); });
        return given(key, ok, "a list of texts in quotes") ? v.get<std::vector<std::string>>() : otherwise;
    };
    double port = c.port, parallel = static_cast<double>(c.max_parallel);
    number("port", port);
    number("max_parallel", parallel);
    c.port = port <= 65535 ? static_cast<int>(port) : 0;
    c.max_parallel = static_cast<size_t>(std::clamp(parallel, 1.0, 32.0));
    if (const char* p = std::getenv("FRED_PORT")) c.port = std::atoi(p);
    if (c.port < 1 || c.port > 65535) throw std::runtime_error("The port must be between 1 and 65535");
    number("timeout_minutes", c.timeout_minutes);
    number("max_budget_usd", c.max_budget_usd);
    number("routine_budget_usd", c.routine_budget_usd);
    number("routine_daily_budget_usd", c.routine_daily_budget_usd);
    if (given("notifications", at(j, "notifications").is_boolean(), "true or false")) c.notifications = j["notifications"].get<bool>();
    word("owner_email", c.owner_email);
    auto plain = [](unsigned char x) { return std::isalnum(x) || std::strchr("@.+-_", x); };
    if (!c.owner_email.empty() && (std::count(c.owner_email.begin(), c.owner_email.end(), '@') != 1 || !std::all_of(c.owner_email.begin(), c.owner_email.end(), plain)))
        throw std::runtime_error(path.string() + ": \"owner_email\" must be one plain email address");
    word("engine", c.engine);
    word("network_name", c.network_name);
    word("network_address", c.network_address);
    for (const char* name : {"claude", "codex", "gemini", "opencode"}) c.engines[name] = {name, name, "", {name}, {}, {}, {}};
    word("model", c.engines["claude"].model); // from before there were other engines
    if (given("engines", at(j, "engines").is_object(), "a list of engines by name"))
        for (const auto& [name, e] : j["engines"].items()) {
            auto wrong = [&, n = name](const std::string& what) { return std::runtime_error(path.string() + ": engine \"" + n + "\" " + what); };
            if (!e.is_object()) throw wrong("must be a group of settings");
            EngineConfig& own = c.engines[name];
            own.name = name;
            auto texts = [&](const char* key, std::vector<std::string>& into) {
                const json& v = at(e, key);
                if (v.is_null()) return;
                if (!v.is_array() || !std::all_of(v.begin(), v.end(), [](const json& x) { return x.is_string(); })) throw wrong(std::string("needs \"") + key + "\" to be a list of texts");
                into = v.get<std::vector<std::string>>();
            };
            for (const char* k : {"type", "model"})
                if (!at(e, k).is_null() && !at(e, k).is_string()) throw wrong(std::string("needs \"") + k + "\" to be text in quotes");
            if (!at(e, "env").is_null() && !at(e, "env").is_object()) throw wrong("needs \"env\" to be a group of names and texts");
            if (std::string type = str(e, "type"); !type.empty() && type != own.type) {
                own.type = type;
                own.command.clear(); // the program and model of the old type
                own.model.clear();
            }
            if (own.type.empty()) own.type = "command";
            if (own.type != "claude" && own.type != "codex" && own.type != "gemini" && own.type != "opencode" && own.type != "command")
                throw wrong("has an unknown type: " + own.type);
            if (own.command.empty() && own.type != "command") own.command = {own.type};
            if (!str(e, "model").empty()) own.model = str(e, "model");
            texts("command", own.command);
            texts("args", own.args);
            texts("keys", own.keys);
            if (at(e, "env").is_object())
                for (const auto& [k, v] : e["env"].items()) {
                    if (!v.is_string()) throw wrong("needs text for " + k);
                    own.env[k] = v.get<std::string>();
                }
            if (own.command.empty()) throw wrong("needs a \"command\"");
        }
    if (const char* own = std::getenv("FRED_CLAUDE")) c.engines["claude"].command = {own};
    // `fred use` remembers its choice here
    if (std::string chosen = strip(read_file(c.data / "engine").value_or("")); c.engines.count(chosen)) c.engine = chosen;
    if (!c.engines.count(c.engine)) throw std::runtime_error(path.string() + ": there is no engine called \"" + c.engine + "\"");
    word("permission_mode", c.permission_mode);
    for (const auto& r : words("allowed_roots", {".."})) c.allowed_roots.push_back(fs::canonical(expand(r, c.root)));
    for (const auto& r : words("blocked_roots", {})) c.blocked_roots.push_back(fs::weakly_canonical(expand(r, c.root)));
    c.disallowed_tools = words("disallowed_tools", {});
    std::string cwd;
    word("default_cwd", cwd);
    c.default_cwd = fs::canonical(expand(cwd.empty() ? ".." : cwd, c.root));

    return c;
}
