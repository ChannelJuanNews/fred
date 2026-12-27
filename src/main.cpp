// The fred command.
#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <thread>

#include <httplib.h>
#include <libproc.h>
#include <sys/wait.h>
#include <readpassphrase.h>
#include <unistd.h>

#include "process.hpp"
#include "server.hpp"
#include "util.hpp"

namespace {
using namespace std::chrono_literals;

const char* const USAGE = R"(Usage:
  fred ask "task" [folder] [engine]          hand Fred a job
  fred engines                               the AIs Fred can use, and how to get them
  fred use ENGINE                            make one the default, e.g. claude, codex, gemini, opencode
  fred key NAME                              save an API key, e.g. GEMINI_API_KEY
  fred status                                recent jobs
  fred delete F-7                            delete a job or chat and everything kept about it
  fred open                                  open his window
  fred routines                              jobs Fred starts himself
  fred routine add "when" "task" [folder]    when: "0 9 * * mon-fri" or "2027-01-31T09:00", local time
  fred routine run|pause|resume|remove R-1
  fred memory                                what Fred remembers
  fred memory show|forget NAME
  fred phone NUMBER | off                    text with Fred over iMessage, e.g. +15555550100
  fred network                               the Freds on your other Macs
  fred network add                           show a code for another Mac to join with
  fred network join CODE [address]           join, using the code the other Mac shows
  fred network remove NAME | leave
  fred network send NAME FILE                copy a file to that Mac
  fred start | stop
  fred install | uninstall                   start at login, and put fred on your PATH
  fred connect                               let your other Claude Code sessions reach Fred
  fred serve                                 run in the foreground
)";

const char* const LABEL = "com.fred.agent";
const char* const TEXTS = "com.fred.texts";

struct Failure : std::runtime_error {
    using std::runtime_error::runtime_error;
};

fs::path home() {
    const char* h = std::getenv("HOME");
    if (!h) throw Failure("HOME is not set");
    return h;
}

std::string domain() { return "gui/" + std::to_string(getuid()); }
std::string service(const char* label = LABEL) { return domain() + "/" + label; }
fs::path plist(const char* label = LABEL) { return home() / "Library/LaunchAgents" / (std::string(label) + ".plist"); }
fs::path link() { return home() / ".local/bin/fred"; }

// Titles and notes can come from other agents, so keep control codes away from the terminal.
std::string plain(const std::string& raw, bool lines = false) {
    std::string s = scrub(raw), out;
    for (size_t i = 0; i < s.size(); ++i) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        bool c1 = c == 0xC2 && i + 1 < s.size() && static_cast<unsigned char>(s[i + 1]) < 0xA0; // U+0080 to U+009F
        if (c1) ++i;
        out += c1 || ((c < 0x20 || c == 0x7F) && !(lines && (c == '\n' || c == '\t'))) ? ' ' : s[i];
    }
    return out;
}
std::string plain(const json& j, const char* key, bool lines = false) { return plain(str(j, key), lines); }

// Runs a command and returns its exit status. Its output is hidden unless `loud`.
int run(const std::vector<std::string>& argv, bool loud = false) {
    std::cout.flush();
    pid_t pid = fork();
    if (pid < 0) throw Failure("Could not start " + argv[0]);
    if (pid == 0) {
        if (!loud) {
            std::freopen("/dev/null", "w", stdout);
            std::freopen("/dev/null", "w", stderr);
        }
        std::vector<char*> args;
        for (const auto& s : argv) args.push_back(const_cast<char*>(s.c_str()));
        args.push_back(nullptr);
        execvp(args[0], args.data());
        _exit(127);
    }
    int status = 0;
    waitpid(pid, &status, 0);
    return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
}

class Cli {
public:
    explicit Cli(Config config) : config_(std::move(config)), url_("http://localhost:" + std::to_string(config_.port)),
                                  separate_(std::getenv("FRED_DATA") || std::getenv("FRED_PORT") || std::getenv("FRED_CONFIG")) {}

    int main(const std::vector<std::string>& a) {
        auto arg = [&](size_t i) { return i < a.size() ? a[i] : std::string(); };
        std::string cmd = arg(0);
        std::string sub = arg(1);
        size_t most = cmd == "ask" || cmd == "network" ? 3 : cmd == "memory" ? 2 : cmd == "use" || cmd == "key" || cmd == "phone" || cmd == "delete" || cmd == "check-email" ? 1 : cmd != "routine" ? 0 : sub == "add" ? 4 : 2;
        if (sub == "--help" || sub == "-h" || (!a.empty() && a.size() - 1 > most)) {
            std::cout << USAGE;
            return sub == "--help" || sub == "-h" ? 0 : 2;
        }
        if (std::getenv("FRED_JOB") && cmd == "routine")
            throw Failure("Inside a job, use the create_routine, list_routines and remove_routine tools instead");
        if (std::getenv("FRED_JOB") && (cmd == "ask" || cmd == "delete" || cmd == "start" || cmd == "stop" || cmd == "install" || cmd == "uninstall" || cmd == "connect" || cmd == "network" || cmd == "phone" || cmd == "use" || cmd == "key"))
            throw Failure("Fred cannot use this command from inside his own job. Use subagents for parallel work");
        if (cmd == "check-email") return check_email(arg(1));
        if (cmd == "phone") return phone(arg(1));
        if (cmd == "serve") return serve(config_);
        if (cmd == "start") return start();
        if (cmd == "stop") return stop();
        if (cmd == "status") return status();
        if (cmd == "open") return run({"open", !separate_ && ours(app()) ? app().string() : url_}, true);
        if (cmd == "install") return install();
        if (cmd == "uninstall") return uninstall();
        if (cmd == "connect") return run({"claude", "mcp", "add", "--scope", "user", "--transport", "http", "fred", "http://127.0.0.1:" + std::to_string(config_.port) + "/mcp"}, true);
        if (cmd == "ask" && !arg(1).empty()) {
            json j = post("/api/jobs", {{"task", arg(1)}, {"cwd", folder(arg(2))}, {"engine", arg(3)}, {"from", "command line"}, {"via", "cli"}});
            std::cout << str(j, "id") << " accepted. Watch it at " << url_ << "/#" << str(j, "id") << "\n";
            return 0;
        }
        if (cmd == "engines") {
            for (const json& e : get("/api/engines")) {
                std::printf("%s %-12s %-24s %s\n", truthy(e, "default") ? "*" : " ", str(e, "name").c_str(), truthy(e, "ready") ? "installed" : "not installed", plain(e, "model").c_str());
                if (!truthy(e, "ready")) std::printf("               %s\n", str(e, "hint").c_str());
            }
            return 0;
        }
        if (cmd == "delete" && !arg(1).empty()) {
            if (arg(1).size() < 3 || arg(1).rfind("F-", 0) != 0 || arg(1).find_first_not_of("0123456789", 2) != std::string::npos) throw Failure("Give its number, such as F-7. fred status lists them");
            json r = post("/api/jobs/" + arg(1) + "/delete", json::object());
            std::cout << "Deleted " << arg(1) << "\n";
            if (at(r, "trashed").is_number() && r["trashed"].get<int>() > 0) std::cout << "Its temporary folder had files you may want, so that is in the Trash\n";
            if (at(r, "trouble").is_array())
                for (const json& t : r["trouble"]) std::cout << clip(scrub(t.is_string() ? t.get<std::string>() : ""), 400) << "\n";
            return 0;
        }
        if (cmd == "use" && !arg(1).empty()) {
            std::cout << "New jobs and conversation now use " << str(post("/api/engine", {{"engine", arg(1)}}), "engine") << "\n";
            return 0;
        }
        if (cmd == "key" && !arg(1).empty()) {
            if (arg(1).find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") != std::string::npos) throw Failure("Give the key's name, such as GEMINI_API_KEY. You are asked for the key itself next");
            return save_key(arg(1));
        }
        if (cmd == "network") return network(arg(1), arg(2), arg(3));
        if (cmd == "routines") return routines();
        if (cmd == "routine" && arg(1) == "add" && !arg(3).empty()) {
            json r = post("/api/routines", {{"when", arg(2)}, {"task", arg(3)}, {"cwd", folder(arg(4))}, {"via", "cli"}});
            std::cout << str(r, "id") << " added. Next run: " << local(r) << "\n";
            return 0;
        }
        if (cmd == "routine" && !arg(2).empty() && (arg(1) == "run" || arg(1) == "pause" || arg(1) == "resume" || arg(1) == "remove")) {
            json r = post("/api/routines/" + httplib::encode_uri_component(arg(2)) + "/" + arg(1), json::object());
            std::cout << (arg(1) == "run" ? "Started as " + str(r, "id") : arg(2) + " " + arg(1) + "d") << "\n";
            return 0;
        }
        if (cmd == "memory") return memory(arg(1), arg(2));
        std::cout << USAGE;
        return cmd.empty() || cmd == "help" || cmd == "--help" ? 0 : 2;
    }

private:
    Config config_;
    std::string url_;
    bool separate_; // a test copy, which must never touch the installed one

    std::string folder(const std::string& given) const { return expand(given.empty() ? "." : given, fs::current_path()).string(); }

    static std::string local(const json& routine) {
        if (truthy(routine, "paused")) return "paused";
        std::time_t t = at(routine, "next_due").get<std::time_t>();
        std::tm tm{};
        localtime_r(&t, &tm);
        char buf[64];
        std::strftime(buf, sizeof buf, "%a %e %b %H:%M", &tm);
        return buf;
    }

    static json answer(const httplib::Result& r) {
        if (!r) throw Failure("Fred is not running. Start him with: fred start");
        json j = json::parse(r->body, nullptr, false);
        if (r->status >= 400) throw Failure(str(j, "error").empty() ? "Fred answered with status " + std::to_string(r->status) : str(j, "error"));
        return j;
    }
    httplib::Client client() const {
        httplib::Client c("127.0.0.1", config_.port);
        c.set_connection_timeout(2);
        c.set_read_timeout(30);
        return c;
    }
    json get(const std::string& path) const { return answer(client().Get(path)); }
    json post(const std::string& path, const json& body) const { return answer(client().Post(path, dump(body), "application/json")); }
    bool answering() const {
        try {
            get("/api/state");
            return true;
        } catch (const Failure&) {
            return false;
        }
    }

    // The running Fred, or 0. Pids get reused, so confirm the pid is still Fred before trusting it.
    pid_t pid() const {
        pid_t id = std::atoi(read_file(config_.data / "fred.pid").value_or("0").c_str());
        if (id <= 0) return 0;
        char path[PROC_PIDPATHINFO_MAXSIZE] = {};
        if (proc_pidpath(id, path, sizeof path) > 0 && within(path, config_.root) && fs::path(path).filename().string().rfind("fred", 0) == 0) return id;
        std::string command;
        if (FILE* p = popen(("/bin/ps -p " + std::to_string(id) + " -o command=").c_str(), "r")) {
            char buf[1024];
            while (std::fgets(buf, sizeof buf, p)) command += buf;
            pclose(p);
        }
        // The Ruby version before this one
        return command.find((config_.root / "server.rb").string()) != std::string::npos ? id : 0;
    }

    bool installed() const { return !separate_ && fs::exists(plist()); }
    static bool loaded(const char* label = LABEL) { return run({"/bin/launchctl", "print", service(label)}) == 0; }
    fs::path log() const { return separate_ ? config_.data / "fred.log" : home() / "Library/Logs/Fred.log"; }

    void wait_until_up() const {
        for (int i = 0; i < 60; ++i) {
            std::this_thread::sleep_for(150ms);
            if (pid() && answering()) {
                std::cout << "Fred is up at " << url_ << "\n";
                return;
            }
        }
        throw Failure("Fred did not start. See " + log().string() +
                      "\nIf macOS is asking whether fred may use a folder, allow it. He starts by himself after that.");
    }

    void wait_until_down() const {
        for (int i = 0; i < 100 && pid(); ++i) std::this_thread::sleep_for(150ms);
        if (pid()) throw Failure("Fred is still shutting down");
    }

    // Runs before every email Fred sends. Exit status 2 refuses it.
    int network(const std::string& what, const std::string& a, const std::string& b) const {
        if (what == "add") {
            size_t before = get("/api/network")["freds"].size();
            std::cout << "On the other Mac, run:\n\n  fred network join " << str(post("/api/network/code", json::object()), "code") << "\n\nThe code works once, for ten minutes. Waiting for it to join, or press Control-C\n" << std::flush;
            for (int i = 0; i < 600; ++i) {
                std::this_thread::sleep_for(1s);
                json n = get("/api/network");
                if (n["freds"].size() > before) return network("", "", "");
                if (!n.contains("code")) break;
            }
            throw Failure("Nobody joined. Run it again for a new code");
        }
        if (what == "join" && !a.empty()) {
            std::cout << "Joined " << plain(post("/api/network/join", {{"code", a}, {"address", b}}), "joined") << "\n";
            return 0;
        }
        if (what == "remove" && !a.empty()) {
            std::cout << "Removed " << plain(post("/api/network/remove", {{"fred", a}}), "removed") << "\n";
            return 0;
        }
        if (what == "send" && !b.empty()) {
            std::cout << "Sent. It is in " << plain(post("/api/network/send", {{"fred", a}, {"path", fs::absolute(b).string()}}), "path_there") << " there\n";
            return 0;
        }
        if (what == "leave") {
            post("/api/network/leave", json::object());
            std::cout << "This Fred is on his own again\n";
            return 0;
        }
        if (!what.empty()) return std::cout << USAGE, 2;
        json n = get("/api/network");
        std::cout << plain(n, "name") << " (this Mac)\n";
        for (const json& f : n["freds"])
            std::printf("%-28s %s\n", plain(f, "name").c_str(), truthy(f, "online") ? "online" : truthy(f, "refused") ? "no longer knows this Mac" : "not answering");
        if (n["freds"].empty()) std::cout << "No others yet. To add one, run: fred network add\n";
        return 0;
    }

    // Reads the key here because `security` cuts what it is given at a prompt to 128 characters.
    static int save_key(const std::string& name) {
        std::vector<char> typed(8192);
        if (!readpassphrase(("Paste " + name + " (it is not shown): ").c_str(), typed.data(), typed.size(), RPP_ECHO_OFF)) throw Failure("Could not read the key");
        std::string key = strip(typed.data()), hex;
        if (key.empty()) throw Failure("Nothing was pasted, so nothing was saved");
        for (unsigned char c : key) {
            char two[3];
            std::snprintf(two, sizeof two, "%02x", c);
            hex += two;
        }
        // On its input, not in its arguments, which every program can read
        FILE* p = popen("/usr/bin/security -i >/dev/null", "w");
        if (!p) throw Failure("Could not open the keychain");
        std::fprintf(p, "add-generic-password -U -a fred -s fred.%s -X %s\n", name.c_str(), hex.c_str());
        pclose(p);
        std::string saved;
        if (FILE* q = popen(("/usr/bin/security find-generic-password -a fred -s fred." + name + " -w 2>/dev/null").c_str(), "r")) {
            char buf[1024];
            while (std::fgets(buf, sizeof buf, q)) saved += buf;
            pclose(q);
        }
        if (strip(saved) != key) throw Failure("The keychain did not keep the key. Unlock it and try again");
        std::cout << "Saved in your macOS keychain\n";
        return 0;
    }

    // Decides whether Fred may make this email or calendar call: only if nobody but the owner would hear of it.
    static int check_email(const std::string& owner) {
        auto owners = [&](const json& who) {
            std::string a = who.is_string() ? who.get<std::string>() : str(who, "email");
            return !owner.empty() && a.size() == owner.size() &&
                   std::equal(a.begin(), a.end(), owner.begin(), [](unsigned char x, unsigned char y) { return std::tolower(x) == std::tolower(y); });
        };
        std::string text{std::istreambuf_iterator<char>(std::cin), {}};
        json call = json::parse(text, nullptr, false);
        const json& input = at(call, "tool_input");
        bool ok = input.is_object();
        const json fields = ok ? input : json::object();
        if (str(call, "tool_name").find("Calendar") != std::string::npos) {
            bool update = str(call, "tool_name").find("update_event") != std::string::npos;
            for (const auto& [key, value] : fields.items()) {
                std::string k = key;
                std::transform(k.begin(), k.end(), k.begin(), [](unsigned char c) { return std::tolower(c); });
                if (k == "notification_level") ok = false;
                if (k.find("attendee") == std::string::npos || value.is_null() || value.is_boolean()) continue;
                ok = ok && value.is_array() && (value.empty() || k.find("remove") == std::string::npos) && std::all_of(value.begin(), value.end(), owners);
            }
            // An event may already have guests, who cannot be seen from here
            if (ok && (!update || str(input, "notificationLevel") == "NONE")) return 0;
            std::cerr << "Fred may not invite or notify anyone but the owner. Leave out guests, and when changing an event set notificationLevel to NONE." << std::endl;
            return 2;
        }
        size_t people = 0;
        for (const auto& [key, value] : fields.items()) {
            if (key == "to" || key == "cc" || key == "bcc") {
                if (value.is_null()) continue;
                ok = ok && value.is_array() && std::all_of(value.begin(), value.end(), owners);
                people += value.size();
            } else if (key != "subject" && key != "body" && key != "htmlBody" && key != "attachments" && key != "includeSignature" && key != "replyThreadId" && key != "replyToMessageId") {
                ok = false; // such as a draft, whose recipients cannot be seen here
            }
        }
        if (ok && people) return 0;
        std::cerr << "Fred may only send new email to the owner, " << owner << ". For anyone else, leave a draft and tell the owner." << std::endl;
        return 2;
    }

    int phone(const std::string& given) const {
        if (separate_) throw Failure("Unset FRED_DATA, FRED_PORT and FRED_CONFIG first");
        fs::path file = config_.data / "phone", helper = config_.root / "bin/fred-texts";
        if (given == "off") {
            if (loaded(TEXTS)) run({"/bin/launchctl", "bootout", service(TEXTS)});
            std::error_code err;
            fs::remove(plist(TEXTS), err);
            fs::remove(file, err);
            fs::remove(config_.data / "texts.last", err);
            std::cout << "Texting is off. You can also remove fred-texts from Full Disk Access in System Settings\n";
            return 0;
        }
        if (given.empty()) {
            json t = get("/api/texts/status");
            std::string trouble = str(t, "reading").empty() ? str(t, "sending") : str(t, "reading");
            std::cout << (!truthy(t, "set_up") ? "Texting is not set up. Run: fred phone +15555550100" : trouble.empty() ? "Texting is set up" : trouble) << "\n";
            return 0;
        }
        std::string number;
        for (char c : given)
            if (std::isdigit(static_cast<unsigned char>(c)) || (c == '+' && number.empty())) number += c;
            else if (!std::strchr(" ().-", c)) throw Failure("That does not look like a phone number");
        if (number.size() < 9 || number.size() > 16 || number[0] != '+') throw Failure("Include the country code, such as +15555550100");
        if (!installed()) throw Failure("Run fred install first");
        if (!fs::exists(helper)) throw Failure(helper.string() + " is missing. Run make install");
        if (loaded(TEXTS)) run({"/bin/launchctl", "bootout", service(TEXTS)});
        write_file(file, number);
        std::error_code err;
        fs::remove(config_.data / "texts.last", err);
        write_plist(TEXTS, {helper.string(), std::to_string(config_.port), config_.data.string()});
        load(TEXTS);
        std::cout << "Two things for you to do:\n"
                     "1. In the window that opens (Privacy & Security > Full Disk Access), press + and add this file, so Fred can see your texts:\n     " << helper.string() <<
                     "\n2. When Fred first texts you, macOS asks whether fred-texts may control Messages. Allow it.\n"
                     "Then text yourself at " << number << " from your phone to talk to him. Run fred phone to see how it is going\n";
        run({"open", "x-apple.systempreferences:com.apple.preference.security?Privacy_AllFiles"});
        run({"open", "-R", helper.string()});
        return 0;
    }

    void load(const char* label = LABEL) const {
        // launchd can need a moment to let go of a copy that was just stopped.
        for (int i = 0; i < 20; ++i) {
            if (run({"/bin/launchctl", "bootstrap", domain(), plist(label).string()}) == 0) return;
            std::this_thread::sleep_for(250ms);
        }
        throw Failure("launchd would not load " + plist(label).string());
    }

    int start() const {
        if (pid() && answering()) {
            std::cout << "Fred is already up at " << url_ << "\n";
            return 0;
        }
        if (installed()) {
            if (loaded()) run({"/bin/launchctl", "kickstart", service()});
            else load();
        } else {
            fs::create_directories(config_.data);
            fs::create_directories(log().parent_path());
            spawn_daemon({executable_path().string(), "serve"}, "/", log().string());
        }
        wait_until_up();
        return 0;
    }

    int stop() const {
        bool managed = installed() && loaded();
        pid_t id = pid();
        if (!managed && !id) throw Failure("Fred is not running");
        if (managed) run({"/bin/launchctl", "bootout", service()}); // otherwise launchd would bring him straight back
        else kill(id, SIGTERM);
        wait_until_down();
        std::cout << "Fred is stopped" << (managed ? " until you next log in or run: fred start" : "") << "\n";
        return 0;
    }

    void write_plist(const char* label, const std::vector<std::string>& argv) const {
        std::string arguments;
        for (const auto& s : argv) arguments += "<string>" + xml(s) + "</string>";
        fs::create_directories(plist(label).parent_path());
        fs::create_directories(log().parent_path());
        std::string h = home().string();
        std::ofstream(plist(label)) << R"(<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
  <key>Label</key><string>)" << label << R"(</string>
  <key>ProgramArguments</key>
  <array>)" << arguments << R"(</array>
  <key>RunAtLoad</key><true/>
  <key>KeepAlive</key><true/>
  <key>ThrottleInterval</key><integer>10</integer>
  <key>ExitTimeOut</key><integer>20</integer>
  <key>EnvironmentVariables</key>
  <dict><key>PATH</key><string>)" << xml(h + "/.local/bin:/opt/homebrew/bin:/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin") << R"(</string></dict>
  <key>StandardOutPath</key><string>)" << xml(log().string()) << R"(</string>
  <key>StandardErrorPath</key><string>)" << xml(log().string()) << R"(</string>
</dict>
</plist>
)";
    }

    static fs::path app() { return home() / "Applications/Fred.app"; }
    static bool ours(const fs::path& app) { return read_file(app / "Contents/Info.plist").value_or("").find("com.fred.window") != std::string::npos; }

    // Outside Fred's folder, so opening the window needs no permission to read it.
    void install_app() const {
        fs::path from = config_.root / "bin/Fred.app";
        if (!ours(from)) return;
        if (fs::exists(app()) && !ours(app())) throw Failure(app().string() + " is a different app, so it was left alone");
        run({"/usr/bin/defaults", "write", "com.fred.window", "port", "-int", std::to_string(config_.port)});
        if (read_file(from / "Contents/MacOS/Fred") != read_file(app() / "Contents/MacOS/Fred")) { // a new copy has to ask for the microphone again
            std::error_code err;
            fs::create_directories(app().parent_path(), err);
            fs::remove_all(app(), err);
            if (run({"/usr/bin/ditto", from.string(), app().string()}) != 0) throw Failure("Could not put Fred in " + app().parent_path().string());
        }
        std::cout << "His window is " << app().string() << ". Open it from there, or run: fred open\n";
    }

    int install() const {
        if (separate_) throw Failure("Unset FRED_DATA, FRED_PORT and FRED_CONFIG first");
        const json state = pid() && answering() ? get("/api/state") : json::object();
        if (state.contains("jobs"))
            for (const json& j : state["jobs"])
                if (str(j, "status") == "running") throw Failure("Fred is busy with " + str(j, "id") + ". Try again when it ends");

        fs::create_directories(link().parent_path());
        std::error_code err;
        auto kind = fs::symlink_status(link(), err).type();
        if (kind != fs::file_type::not_found && kind != fs::file_type::symlink) throw Failure(link().string() + " exists and is not a link, so it was left alone");
        fs::remove(link(), err);
        fs::create_symlink(executable_path(), link());

        if (loaded()) run({"/bin/launchctl", "bootout", service()});
        else if (pid_t id = pid()) kill(id, SIGTERM);
        wait_until_down();

        write_plist(LABEL, {executable_path().string(), "serve"});
        load();
        wait_until_up();
        if (loaded(TEXTS)) run({"/bin/launchctl", "kickstart", "-k", service(TEXTS)}); // it may be a new version
        install_app();
        std::cout << "He starts at login and comes back if he crashes. Log: " << log().string() << "\n";
        std::string path = std::string(":") + (std::getenv("PATH") ? std::getenv("PATH") : "") + ":";
        if (path.find(":" + link().parent_path().string() + ":") == std::string::npos)
            std::cout << "Add " << link().parent_path().string() << " to your PATH to use the fred command\n";
        return 0;
    }

    int uninstall() const {
        if (separate_) throw Failure("Unset FRED_DATA, FRED_PORT and FRED_CONFIG first");
        if (loaded()) run({"/bin/launchctl", "bootout", service()});
        wait_until_down();
        std::error_code err;
        if (loaded(TEXTS)) run({"/bin/launchctl", "bootout", service(TEXTS)});
        fs::remove(plist(TEXTS), err);
        for (const char* f : {"phone", "texts.last", "outbox.json"}) fs::remove(config_.data / f, err);
        fs::remove(plist(), err);
        if (ours(app())) fs::remove_all(app(), err);
        if (fs::is_symlink(link(), err)) fs::remove(link(), err);
        std::cout << "Fred no longer starts at login. His files are still in " << config_.root.string() << "\n";
        return 0;
    }

    static std::string xml(const std::string& s) {
        std::string out;
        for (char c : s) out += c == '&' ? "&amp;" : c == '<' ? "&lt;" : c == '>' ? "&gt;" : std::string(1, c);
        return out;
    }

    int status() const {
        json s = get("/api/state");
        std::cout << "Fred is up at " << url_ << "\n";
        size_t shown = 0;
        for (const json& j : s["jobs"]) {
            if (++shown > 15) break;
            std::printf("%-6s %-11s %-18s %s\n", str(j, "id").c_str(), str(j, "status").c_str(), clip(plain(j, "from"), 17).c_str(), plain(j, "title").c_str());
        }
        return 0;
    }

    int routines() const {
        json s = get("/api/state");
        if (s["routines"].empty()) std::cout << "No routines yet\n";
        for (const json& r : s["routines"]) {
            std::printf("%-5s %-18s next: %-18s %s\n", str(r, "id").c_str(), plain(r, "when").c_str(), local(r).c_str(), plain(r, "title").c_str());
            if (!str(r, "note").empty()) std::printf("      %s\n", plain(r, "note").c_str());
        }
        return 0;
    }

    int memory(const std::string& action, const std::string& name) const {
        if (action.empty()) {
            json s = get("/api/state");
            if (s["memories"].empty()) std::cout << "Nothing yet\n";
            for (const json& m : s["memories"]) std::cout << str(m, "name") << ": " << plain(m, "description") << "\n";
            return 0;
        }
        if (name.empty() || (action != "show" && action != "forget")) throw Failure("Usage: fred memory [show|forget NAME]");
        std::string path = "/api/memory/" + httplib::encode_uri_component(name);
        if (action == "forget") {
            post(path + "/forget", json::object());
            std::cout << "Forgotten: " << name << "\n";
        } else {
            json m = get(path);
            std::cout << plain(m, "description") << "\nFrom " << plain(m, "source") << ", " << plain(m, "updated_at") << "\n\n" << plain(m, "content", true) << "\n";
        }
        return 0;
    }
};
} // namespace

int main(int argc, char** argv) {
    try {
        return Cli(Config::load()).main({argv + 1, argv + argc});
    } catch (const std::exception& e) {
        std::cerr << e.what() << std::endl;
        return 1;
    }
}
