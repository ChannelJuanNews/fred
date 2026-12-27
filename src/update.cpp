#include "update.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <sstream>
#include <thread>

#include <CommonCrypto/CommonDigest.h>
#include <monocypher.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/wait.h>

#include "process.hpp"

#ifndef FRED_UPDATES
#define FRED_UPDATES "https://raw.githubusercontent.com/ChannelJuanNews/fred/release"
#endif
#ifndef FRED_UPDATE_KEY
#define FRED_UPDATE_KEY "c3da1bf7ef58965c194330c9fbba23db0a2f7c0bd552c79387cae35d3ff41808"
#endif

namespace {
using namespace std::chrono_literals;
using Error = std::runtime_error;

// Everything a release replaces. VERSION is last, so an update cut short is simply done again.
const std::vector<std::string> PARTS = {"bin/fred", "bin/fred-texts", "bin/Fred.app", "public", "config.example.json", "VERSION"};

// Only a test copy may be pointed at other releases.
std::string setting(const char* name, const char* otherwise) {
    const char* set = std::getenv("FRED_DATA") ? std::getenv(name) : nullptr;
    return set ? set : otherwise;
}

bool run(const std::vector<std::string>& argv, int seconds) {
    pid_t pid = spawn_daemon(argv, "/", "/dev/null");
    int status = 0;
    for (int i = 0; i < seconds * 20; ++i) {
        if (waitpid(pid, &status, WNOHANG) == pid) return WIFEXITED(status) && WEXITSTATUS(status) == 0;
        std::this_thread::sleep_for(50ms);
    }
    kill(-pid, SIGKILL);
    waitpid(pid, &status, 0);
    return false;
}

void download(const std::string& url, const fs::path& to, long long most) {
    if (!run({"/usr/bin/curl", "--proto", url.rfind("file:", 0) == 0 ? "=file" : "=https", "-fsSL", "--connect-timeout", "15", "--max-time", "600", "--max-filesize", std::to_string(most), "-o", to.string(), url}, 620))
        throw Error("Could not download the update. Check the internet connection");
}

std::vector<uint8_t> bytes(const std::string& hex) {
    std::vector<uint8_t> out;
    if (hex.size() % 2 || hex.find_first_not_of("0123456789abcdef") != std::string::npos) return out;
    for (size_t i = 0; i < hex.size(); i += 2) out.push_back(static_cast<uint8_t>(std::stoi(hex.substr(i, 2), nullptr, 16)));
    return out;
}

std::string sha256(const std::string& text) {
    std::array<uint8_t, CC_SHA256_DIGEST_LENGTH> sum{};
    CC_SHA256(text.data(), static_cast<CC_LONG>(text.size()), sum.data());
    std::string out;
    for (uint8_t b : sum) {
        char two[3];
        std::snprintf(two, sizeof two, "%02x", b);
        out += two;
    }
    return out;
}

// Major, minor and patch, or nothing if it is not a version.
std::vector<int> numbers(const std::string& v) {
    std::vector<int> out;
    std::stringstream in(v);
    for (std::string part; std::getline(in, part, '.');) {
        if (part.empty() || part.size() > 6 || part.find_first_not_of("0123456789") != std::string::npos) return {};
        out.push_back(std::stoi(part));
    }
    out.resize(std::max<size_t>(out.size(), 3));
    return v.empty() || v.back() == '.' || out.size() != 3 ? std::vector<int>{} : out;
}

void replace(const fs::path& from, const fs::path& to) {
    fs::create_directories(to.parent_path());
    if (!fs::is_directory(from)) return fs::rename(from, to); // replaces a file in one step
    fs::remove_all(to);
    fs::rename(from, to);
}

void duplicate(const fs::path& from, const fs::path& to) {
    fs::create_directories(to.parent_path());
    if (!run({"/usr/bin/ditto", from.string(), to.string()}, 120)) throw Error("Could not copy " + from.string());
}
} // namespace

std::string release_version(const Config& config) { return strip(read_file(config.root / "VERSION").value_or("")); }
bool from_source(const Config& config) { return fs::exists(config.root / ".git") || fs::exists(config.root / "Makefile"); }

bool newer(const std::string& a, const std::string& b) {
    auto x = numbers(a), y = numbers(b);
    return !x.empty() && x > y;
}

json update_status(const Config& config) {
    json s = json::parse(read_file(config.data / "update.json").value_or("{}"), nullptr, false);
    if (!s.is_object()) return json::object();
    // One that was cut off, by a restart for example, is not still going
    if (std::string state = str(s, "state"); (state == "checking" || state == "installing") && std::llabs(std::time(nullptr) - s.value("state_at", 0LL)) > 15 * 60) s["state"] = "";
    return s;
}

void note_update(const Config& config, const json& changes) {
    json s = update_status(config);
    s.update(changes);
    if (changes.contains("state")) s["state_at"] = std::time(nullptr);
    write_file(config.data / "update.json", dump(s));
}

bool auto_update(const Config& config) { return !from_source(config) && !fs::exists(config.data / "no-updates"); }

void set_auto_update(const Config& config, bool on) {
    std::error_code err;
    if (on) fs::remove(config.data / "no-updates", err);
    else write_file(config.data / "no-updates", "");
}

Release latest_release(const Config& config) {
    fs::path dir = config.root / "update";
    fs::remove_all(dir);
    fs::create_directories(dir);
    fs::permissions(dir, fs::perms::owner_all);
    download(setting("FRED_UPDATES", FRED_UPDATES) + "/latest", dir / "latest", 10'000);
    std::string note = read_file(dir / "latest").value_or("");
    size_t line = note.find('\n');
    const std::string start = "signature ";
    std::vector<uint8_t> signature, key = bytes(setting("FRED_UPDATE_KEY", FRED_UPDATE_KEY));
    if (line != std::string::npos && note.rfind(start, 0) == 0) signature = bytes(note.substr(start.size(), line - start.size()));
    std::string said = line == std::string::npos ? "" : note.substr(line + 1);
    if (signature.size() != 64 || key.size() != 32 || crypto_eddsa_check(signature.data(), key.data(), reinterpret_cast<const uint8_t*>(said.data()), said.size()) != 0)
        throw Error("The update was not signed by Fred's owner, so it was refused");
    std::map<std::string, std::string> say;
    std::stringstream in(said);
    for (std::string name, value; in >> name >> value;) say[name] = value;
    Release r{say["version"], say["file"], say["sha256"], say["macos"]};
    if (numbers(r.version).empty() || r.file != "fred-" + r.version + ".tar.gz" || r.sha256.size() != 64) throw Error("The update's description makes no sense");
    return r;
}

fs::path fetch_release(const Config& config, const Release& release) {
    char have[64] = {};
    size_t size = sizeof have;
    sysctlbyname("kern.osproductversion", have, &size, nullptr, 0);
    if (newer(release.macos, have)) throw Error("Fred " + release.version + " needs macOS " + release.macos + " or later");
    fs::path dir = config.root / "update", archive = dir / release.file, out = dir / "fred";
    download(setting("FRED_UPDATES", FRED_UPDATES) + "/" + release.file, archive, 200'000'000);
    if (sha256(read_file(archive).value_or("")) != release.sha256) throw Error("The download was damaged. Try again in a few minutes");
    if (!run({"/usr/bin/tar", "-xzf", archive.string(), "-C", dir.string()}, 120)) throw Error("Could not unpack the update. Is the disk full?");
    if (strip(read_file(out / "VERSION").value_or("")) != release.version || !fs::exists(out / "bin/fred")) throw Error("The update is incomplete");
    return out;
}

void put_in_place(const Config& config, const fs::path& from) {
    const fs::path& root = config.root;
    const fs::path old = root / "previous";
    fs::remove_all(old);
    for (const char* file : {"PERSONA.md", ".persona"}) // the second is as it was shipped
        if (fs::exists(root / file)) duplicate(root / file, old / file);
    for (const auto& part : PARTS)
        if (fs::exists(root / part)) duplicate(root / part, old / part);
    // His instructions are the owner's to change, so a changed copy stays
    if (auto fresh = read_file(from / "PERSONA.md")) {
        if (read_file(root / "PERSONA.md") == read_file(root / ".persona")) write_file(root / "PERSONA.md", *fresh);
        write_file(root / ".persona", *fresh);
    }
    for (const auto& part : PARTS) {
        if (!fs::exists(from / part)) continue;
        // The same program keeps its place, and with it any permission macOS gave it
        if (fs::is_regular_file(from / part) && read_file(from / part) == read_file(root / part)) continue;
        replace(from / part, root / part);
    }
}

void put_back(const Config& config) {
    const fs::path old = config.root / "previous";
    for (const char* file : {"PERSONA.md", ".persona"})
        if (fs::exists(old / file)) duplicate(old / file, config.root / file);
    for (const auto& part : PARTS)
        if (fs::exists(old / part)) replace(old / part, config.root / part);
}
