#include "forget.hpp"

#include <algorithm>
#include <cstdlib>
#include <set>
#include <thread>

#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include "engine.hpp"
#include "process.hpp"

namespace {
using namespace std::chrono_literals;

// Ids become parts of paths that are deleted, so only ones that look exactly right are used.
bool sound(const std::string& id) {
    return id.size() >= 32 && id.size() <= 64 && std::all_of(id.begin(), id.end(), [](unsigned char c) { return std::isalnum(c) || c == '-' || c == '_'; });
}

std::vector<fs::path> entries(const fs::path& dir) {
    std::vector<fs::path> out;
    std::error_code err;
    for (fs::directory_iterator it(dir, err), end; !err && it != end; it.increment(err)) out.push_back(it->path());
    return out;
}

// The kinds of thing someone might have asked for: a picture, a film, a document, an archive, a repository.
bool worth_a_look(const fs::path& dir) {
    static const std::set<std::string> kinds = {".mp4", ".mov", ".m4v", ".mkv", ".webm", ".avi", ".gif", ".png", ".jpg", ".jpeg", ".heic", ".webp", ".svg", ".psd", ".mp3", ".wav", ".m4a", ".aiff",
                                                ".flac", ".pdf", ".docx", ".xlsx", ".pptx", ".key", ".pages", ".numbers", ".epub", ".zip", ".dmg", ".tar", ".tgz", ".gz", ".blend", ".stl", ".sqlite", ".db"};
    std::error_code err;
    int seen = 0;
    for (fs::recursive_directory_iterator it(dir, err), end; it != end; it.increment(err)) {
        if (err || ++seen > 20'000) return true; // could not look at everything, so keep it
        std::string name = it->path().filename().string(), kind = it->path().extension().string();
        std::transform(kind.begin(), kind.end(), kind.begin(), [](unsigned char c) { return std::tolower(c); });
        if (name == ".git" || kinds.count(kind)) return true;
    }
    return static_cast<bool>(err);
}

bool run(const std::vector<std::string>& argv) {
    pid_t pid = spawn_daemon(argv, "/", "/dev/null");
    int status = 0;
    for (int i = 0; i < 200; ++i) {
        if (waitpid(pid, &status, WNOHANG) == pid) return WIFEXITED(status) && WEXITSTATUS(status) == 0;
        std::this_thread::sleep_for(100ms);
    }
    kill(-pid, SIGKILL);
    waitpid(pid, &status, 0);
    return false;
}

void erase(const fs::path& path, Forgotten& out) {
    std::error_code err;
    fs::remove_all(path, err); // removes links, never what they point to
    if (err) out.trouble.push_back(path.string() + " could not be deleted: " + err.message());
}

void forget_claude(const fs::path& home, const std::string& id, Forgotten& out) {
    auto ours = [&](const fs::path& p) {
        std::string name = p.filename().string();
        return name == id || (name.rfind(id, 0) == 0 && (name[id.size()] == '.' || name[id.size()] == '-'));
    };
    std::vector<fs::path> places = entries(home / "projects"); // one folder for each place it has worked in
    for (const char* d : {"file-history", "session-env", "tasks", "todos", "debug"}) places.push_back(home / d);
    for (const auto& place : places)
        for (const auto& p : entries(place))
            if (ours(p)) erase(p, out);

    const char* set = std::getenv("CLAUDE_CODE_TMPDIR");
    for (const auto& place : entries(fs::path(set ? set : "/private/tmp") / ("claude-" + std::to_string(getuid())))) {
        fs::path p = place / id;
        std::error_code err;
        if (!fs::is_directory(fs::symlink_status(p, err))) continue;
        if (!worth_a_look(p)) {
            erase(p, out);
            continue;
        }
        const char* trash = std::getenv("FRED_TRASH"); // for tests
        if (run({trash ? trash : "/usr/bin/trash", p.string()})) ++out.trashed;
        else out.trouble.push_back(p.string() + " has files you may want, and could not be moved to the Trash, so it is still there");
    }
}
} // namespace

void forget_session(const Config& config, const std::string& engine, const std::string& type, const std::string& session, Forgotten& out) {
    if (!sound(session)) return; // nothing was ever started
    auto own = config.engines.find(engine);
    auto setting = [&](const char* name) -> std::string {
        if (own != config.engines.end() && own->second.env.contains(name)) return own->second.env.at(name);
        const char* set = std::getenv(name);
        return set ? set : "";
    };
    if (type == "claude") {
        std::string home = setting("CLAUDE_CONFIG_DIR");
        return forget_claude(expand(home.empty() ? "~/.claude" : home, "/"), session, out);
    }
    // These keep databases, so each is asked to do it. The others keep everything in the job's own folder.
    if (type != "codex" && type != "opencode") return;
    std::vector<std::string> argv = {"/usr/bin/env"};
    if (std::string home = setting("CODEX_HOME"); type == "codex" && !home.empty()) argv.push_back("CODEX_HOME=" + expand(home, "/").string());
    if (own != config.engines.end() && !own->second.command.empty()) argv.insert(argv.end(), own->second.command.begin(), own->second.command.end());
    else argv.push_back(find_program(type));
    if (argv.back().empty()) return out.trouble.push_back(type + " is no longer installed, so its own copy could not be deleted");
    if (type == "codex") argv.insert(argv.end(), {"delete", "--force", session});
    else argv.insert(argv.end(), {"session", "delete", "--standalone", session});
    if (!run(argv)) out.trouble.push_back(type + " could not delete its own copy");
}
