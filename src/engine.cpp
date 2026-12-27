#include "engine.hpp"

#include "process.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <map>
#include <sstream>

#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#include <uuid/uuid.h>

extern char** environ;

namespace {
const char* const SEND_EMAIL = "mcp__claude_ai_Gmail__send_message";
// Calendar changes too: they email every guest.
const char* const CHECKED = "mcp__claude_ai_Gmail__send_message|mcp__claude_ai_Google_Calendar__create_event|mcp__claude_ai_Google_Calendar__update_event";

std::string shell_quote(const std::string& s) {
    std::string out = "'";
    for (char c : s) out += c == '\'' ? "'\\''" : std::string(1, c);
    return out + "'";
}

std::string join(const std::vector<std::string>& v, const char* by) {
    std::string out;
    for (const auto& s : v) out += (out.empty() ? "" : by) + s;
    return out;
}

template <class T>
void append(std::vector<std::string>& to, const T& more) { to.insert(to.end(), std::begin(more), std::end(more)); }
void append(std::vector<std::string>& to, std::initializer_list<std::string> more) { to.insert(to.end(), more); }

// One line for the dashboard: the tool, and the most telling thing about the call.
std::string describe(const std::string& tool, const json& input) {
    std::string hint;
    for (const char* key : {"description", "file_path", "path", "filePath", "pattern", "query", "url", "command", "skill", "name", "title", "prompt"}) {
        hint = str(input, key);
        if (hint.empty()) continue;
        if (std::string(key).find("ath") != std::string::npos) hint = fs::path(hint).filename().string();
        break;
    }
    return clip(hint.empty() ? tool : tool + ": " + first_line(hint), 200);
}

double number(const json& j, const char* key) { return at(j, key).is_number() ? at(j, key).get<double>() : 0; }

// Reads a key saved with `fred key NAME` from the macOS keychain.
std::string saved_key(const std::string& name) {
    Child child = spawn_worker({"/usr/bin/security", "find-generic-password", "-a", "fred", "-s", "fred." + name, "-w"}, {std::string("HOME=") + std::getenv("HOME")}, "/", "/dev/null");
    child.in.close();
    std::string out;
    // It can stop to ask for the keychain password, with nobody there to give it.
    auto until = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    bool ended = false;
    while (!ended && std::chrono::steady_clock::now() < until) {
        pollfd p = {child.out.get(), POLLIN, 0};
        if (poll(&p, 1, 200) <= 0) continue;
        char buf[4096];
        ssize_t n = read(child.out.get(), buf, sizeof buf);
        if (n > 0) out.append(buf, static_cast<size_t>(n));
        else if (n == 0 || (errno != EAGAIN && errno != EINTR)) ended = true;
    }
    if (!ended) kill(-child.pid, SIGKILL);
    waitpid(child.pid, nullptr, 0);
    if (!ended) throw std::runtime_error("The macOS keychain did not hand over " + name + " in time. Unlock it and try again");
    return strip(out);
}

// Applies to every tool except Claude, which has its own reviewer for unattended work.
const char* const SANDBOX = R"((version 1)
(allow default)
(deny file-write*)
(allow file-write* (subpath (param "JOB")) (subpath (param "OWN")) (subpath (param "TMP")) (subpath (param "CACHE")) (subpath (param "TEMP"))
  (subpath (param "W0")) (subpath (param "W1")) (subpath (param "W2")) (subpath (param "W3"))
  (literal "/dev/null") (literal "/dev/zero") (literal "/dev/tty") (literal "/dev/ptmx") (regex #"^/dev/ttys[0-9]+$") (regex #"^/dev/fd/"))
; Fred himself, except the job's own folder and a folder inside his that the job was pointed at. The last matching rule wins.
(deny file-write* (subpath (param "FRED_ROOT")))
(allow file-write* (subpath (param "JOB_IN_ROOT")))
(deny file-write* (subpath (param "FRED_DATA")) (subpath (param "FRED_BIN")) (subpath (param "FRED_PUBLIC")) (literal (param "FRED_EXE"))
  (literal (param "FRED_CONFIG")) (literal (param "FRED_PERSONA")))
(allow file-write* (subpath (param "OWN")))
; Places that would run code later, outside this sandbox
(deny file-write* (subpath (string-append (param "HOME") "/Library/LaunchAgents")) (subpath (string-append (param "HOME") "/.ssh")) (subpath (string-append (param "HOME") "/.claude"))
  (literal (string-append (param "HOME") "/.claude.json")) (literal (string-append (param "HOME") "/.zshrc")) (literal (string-append (param "HOME") "/.zshenv"))
  (literal (string-append (param "HOME") "/.zprofile")) (literal (string-append (param "HOME") "/.bash_profile")) (literal (string-append (param "HOME") "/.bashrc"))
  (literal (string-append (param "HOME") "/.profile")) (literal (string-append (param "HOME") "/.gitconfig"))
  (literal (string-append (param "HOME") "/.codex/config.toml")) (literal (string-append (param "HOME") "/.codex/AGENTS.md"))
  (subpath (string-append (param "GIT") "/hooks")) (literal (string-append (param "GIT") "/config")))
; Renaming a folder above a protected file would get round all of that
(deny file-write-unlink (path-ancestors (param "FRED_DATA")) (path-ancestors (param "FRED_EXE")) (path-ancestors (param "FRED_CONFIG"))
  (path-ancestors (string-append (param "HOME") "/Library/LaunchAgents")) (path-ancestors (string-append (param "HOME") "/.codex/config.toml")) (literal (param "GIT")))
; Secrets, and files a downloaded project could use to send the owner's key somewhere else
(deny file-read* (subpath (string-append (param "HOME") "/.ssh")) (subpath (string-append (param "HOME") "/.aws")) (subpath (string-append (param "HOME") "/.gnupg"))
  (subpath (string-append (param "HOME") "/Library/Messages")) (subpath (string-append (param "JOB") "/.gemini")) (literal (string-append (param "FRED_DATA") "/phone")))
; Other jobs' keys to their tools. (Arguments and environments of running programs cannot be hidden, so a key worth more than this job's own is never put there.)
(deny file-read-data (subpath (string-append (param "FRED_DATA") "/engines")) (subpath (string-append (param "FRED_DATA") "/network")))
(allow file-read-data (subpath (param "OWN")))
; Fred's main port could start an unconfined job, and these could start an unconfined program
(deny network-outbound (remote ip (param "FRED_PORT")))
(deny process-exec (literal "/usr/bin/security") (literal "/usr/bin/osascript") (literal "/bin/launchctl") (literal "/usr/bin/open") (literal "/usr/bin/crontab") (literal "/usr/bin/at"))
(deny appleevent-send)
(deny lsopen)
(allow signal (target same-sandbox))
)";

// ---------------------------------------------------------------- Claude Code

class Claude : public Engine {
public:
    Claude(const Config& c, const EngineConfig& e) : Engine(c, e) {}

    Launch launch(const Task& t) override {
        json self = {{"mcpServers", {{"self", {{"type", "http"}, {"url", t.self_url}}}}}};
        // mcp__fred is how other sessions hand Fred work. He must not hand work to himself in a loop.
        fs::path tools = t.folder / "tools.json"; // a file, because any program can read another's arguments
        if (!write_file(tools, dump(self))) throw std::runtime_error("Could not write Claude's settings");
        std::vector<std::string> blocked = {"mcp__fred", "RemoteTrigger", "CronCreate", "ScheduleWakeup", "mcp__claude_ai_Google_Drive__request_access"};
        append(blocked, config_.disallowed_tools);
        std::string allowed = "mcp__self";
        if (config_.owner_email.empty()) blocked.push_back(SEND_EMAIL);
        else allowed += std::string(",") + SEND_EMAIL;
        // Every send is checked by a hook. A hook that breaks would be ignored, so any failure is turned into a refusal.
        std::string check = shell_quote(executable_path().string()) + " check-email " + shell_quote(config_.owner_email) + " || exit 2";
        json hook = {{"type", "command"}, {"command", check}};
        json settings = {{"hooks", {{"PreToolUse", json::array({{{"matcher", CHECKED}, {"hooks", json::array({hook})}}})}}}};
        Launch l;
        l.argv = program();
        append(l.argv, {"-p", "--output-format", "stream-json", "--verbose", "--name", "Fred " + t.id, "--permission-mode", config_.permission_mode,
                        "--permission-prompts", "none", "--mcp-config", tools.string(), "--settings", dump(settings), "--allowedTools", allowed,
                        "--disallowedTools", join(blocked, ","),
                        // Follow-ups must see current memories, not the prompt recorded on the first turn.
                        "--system-prompt-snapshot", "off", "--append-system-prompt", t.persona + "\n" + t.notes});
        if (t.quick) append(l.argv, {"--effort", "low"});
        if (!own_.model.empty()) append(l.argv, {"--model", own_.model});
        if (t.budget > 0) append(l.argv, {"--max-budget-usd", json(t.budget).dump()});
        append(l.argv, own_.args);
        append(l.argv, {t.resume ? "--resume" : "--session-id", t.session});
        l.env = environment(t, {}, {});
        l.input = t.prompt;
        return l;
    }

    std::vector<Heard> hear(const std::string& line) override {
        std::vector<Heard> out;
        json msg = json::parse(line, nullptr, false);
        std::string type = str(msg, "type"), parent = str(msg, "parent_tool_use_id");
        const json& content = at(at(msg, "message"), "content");
        if (type == "result") result_ = msg;
        if (type == "result" || type == "assistant") reported_ = type == "result";
        if (type == "system" && str(msg, "subtype") == "init") {
            out.push_back({Heard::Started, str(msg, "model"), ""});
        } else if (type == "system" && str(msg, "subtype") == "task_notification") {
            out.push_back({Heard::HelperEnded, "", str(msg, "tool_use_id"), str(msg, "status") == "completed"});
        } else if (type == "assistant" && content.is_array()) {
            for (const json& c : content) {
                std::string tool = str(c, "name");
                if (str(c, "type") == "text" && parent.empty()) out.push_back({Heard::Said, str(c, "text"), ""});
                else if (str(c, "type") != "tool_use") continue;
                else if (tool == "Task" || tool == "Agent") {
                    out.push_back({Heard::HelperStarted, str(at(c, "input"), "description"), str(c, "id")});
                    helpers_.push_back(str(c, "id"));
                } else out.push_back({Heard::Tool, describe(tool, at(c, "input")), parent});
            }
        } else if (type == "user" && content.is_array()) {
            const json& detail = at(msg, "tool_use_result");
            bool async = truthy(detail, "isAsync") || str(detail, "status") == "async_launched";
            for (const json& c : content) {
                if (str(c, "type") != "tool_result") continue;
                bool failed = truthy(c, "is_error");
                std::string id = str(c, "tool_use_id");
                if (std::find(helpers_.begin(), helpers_.end(), id) != helpers_.end() && !async) {
                    out.push_back({Heard::HelperEnded, "", id, !failed});
                } else if (failed) {
                    std::string body = str(c, "content");
                    if (at(c, "content").is_array())
                        for (const json& part : c["content"]) body += (body.empty() ? "" : "\n") + str(part, "text");
                    out.push_back({Heard::Trouble, body, ""});
                }
            }
        }
        return out;
    }

    Outcome outcome(bool) const override {
        Outcome o;
        o.ok = result_.is_object() && !truthy(result_, "is_error") && str(result_, "subtype") == "success";
        o.reported = reported_;
        o.text = str(result_, "result");
        if (!o.ok && o.text.empty() && at(result_, "errors").is_array())
            for (const json& e : result_["errors"]) o.text += (o.text.empty() ? "" : "\n") + (e.is_string() ? e.get<std::string>() : dump(e));
        if (at(result_, "total_cost_usd").is_number()) o.cost_usd = number(result_, "total_cost_usd");
        return o;
    }

private:
    json result_;
    bool reported_ = false;
    std::vector<std::string> helpers_;
};

// ---------------------------------------------------------------- OpenAI Codex

class Codex : public Engine {
public:
    Codex(const Config& c, const EngineConfig& e) : Engine(c, e) {}

    Launch launch(const Task& t) override {
        const char* set = std::getenv("CODEX_HOME");
        bool own = set || own_.env.contains("CODEX_HOME");
        fs::path home = expand(own_.env.contains("CODEX_HOME") ? own_.env.at("CODEX_HOME") : set ? set : "~/.codex", "/");
        fs::create_directories(home);
        Launch l;
        l.argv = sandboxed(t, {home});
        append(l.argv, program());
        // Its own sandbox is off because Fred's is around it: macOS does not nest them. The user's own settings are
        // skipped, since a trusted project could use them to loosen everything.
        append(l.argv, {"exec", "--json", "--ignore-user-config", "--skip-git-repo-check", "-C", t.cwd, "-s", "danger-full-access"});
        if (!own_.model.empty()) append(l.argv, {"-m", own_.model});
        if (t.quick) append(l.argv, {"--effort", "low"});
        for (const std::string& s : {std::string("approval_policy=\"never\""),
                 "mcp_servers.self={url=" + dump(t.self_url) + ",default_tools_approval_mode=\"approve\",required=true,tool_timeout_sec=60}",
                 std::string("features.code_mode={direct_only_tool_namespaces=[\"mcp__self\"]}"), "developer_instructions=" + toml(t.persona),
                 std::string("features.plugins=false"), std::string("features.apps=false"), std::string("features.statsig_gates=false"),
                 std::string("features.unbounded_connection_retries=false"), std::string("analytics.enabled=false"), std::string("feedback.enabled=false"),
                 std::string("otel.metrics_exporter=\"none\""), std::string("check_for_update_on_startup=false")})
            append(l.argv, {"-c", s});
        append(l.argv, own_.args);
        if (t.resume) append(l.argv, {"resume", t.session});
        l.argv.push_back("-");
        l.env = environment(t, {"CODEX_", "OPENAI_"}, {"CODEX_API_KEY"});
        std::erase_if(l.env, [](const std::string& e) { return e.rfind("CODEX_HOME=", 0) == 0; });
        if (own) l.env.push_back("CODEX_HOME=" + home.string());
        // A session keeps its first instructions for good, so current notes travel with the message.
        l.input = (t.notes_new ? "[Current notes from your harness, replacing any earlier ones]\n" + t.notes + "\n\n" : "") + t.prompt;
        return l;
    }

    std::vector<Heard> hear(const std::string& line) override {
        std::vector<Heard> out;
        json msg = json::parse(line, nullptr, false);
        std::string type = str(msg, "type");
        const json& item = at(msg, "item");
        std::string kind = str(item, "type"), id = str(item, "id");
        if (type == "thread.started") out.push_back({Heard::Started, own_.model, str(msg, "thread_id")});
        else if (type == "turn.completed") ok_ = reported_ = true;
        else if (type == "turn.failed") ok_ = false, trouble_ = str(at(msg, "error"), "message");
        else if (type == "item.started") {
            if (kind == "command_execution") out.push_back({Heard::Tool, clip("shell: " + first_line(str(item, "command")), 200), ""});
            else if (kind == "mcp_tool_call") out.push_back({Heard::Tool, describe(str(item, "tool"), at(item, "arguments")), ""});
            else if (kind == "web_search") out.push_back({Heard::Tool, describe("web search", item), ""});
        } else if (type == "item.completed") {
            if (kind == "agent_message") {
                answer_ = str(item, "text");
                reported_ = false;
                out.push_back({Heard::Said, answer_, ""});
            } else if (kind == "file_change" && at(item, "changes").is_array()) {
                for (const json& c : item["changes"]) out.push_back({Heard::Tool, describe("edit", c), ""});
            } else if (kind == "collab_tool_call" && str(item, "tool") == "spawn_agent") {
                out.push_back({Heard::HelperStarted, first_line(str(item, "prompt")), id}); // when it ends is only known once the run does
            } else if (str(item, "status") == "failed" && kind == "mcp_tool_call") {
                out.push_back({Heard::Trouble, str(item, "tool") + ": " + str(at(item, "error"), "message"), ""});
            }
        }
        return out;
    }

    Outcome outcome(bool) const override { return {ok_, reported_, ok_ ? answer_ : trouble_, std::nullopt}; }

private:
    bool ok_ = false, reported_ = false;
    std::string answer_, trouble_;

    // JSON escapes are valid in a TOML string, except that TOML wants DEL escaped and has no "\/".
    static std::string toml(const std::string& s) {
        std::string out;
        for (char c : dump(s)) out += c == 0x7F ? "\\u007F" : std::string(1, c);
        return out;
    }
};

// ---------------------------------------------------------------- Google Gemini CLI

class Gemini : public Engine {
public:
    Gemini(const Config& c, const EngineConfig& e) : Engine(c, e) {}

    Launch launch(const Task& t) override {
        // A private home for each job, so simultaneous jobs do not overwrite each other's instructions
        // and nothing in the owner's own settings can change how the job runs.
        fs::path home = t.folder / "home", dot = home / ".gemini";
        fs::create_directories(dot);
        fs::create_directories(home / ".cache/.gemini");
        std::string key = saved_key("GEMINI_API_KEY");
        fs::path login = expand("~/.gemini/oauth_creds.json", "/");
        bool google = key.empty() && !own_.env.contains("GEMINI_API_KEY") && !std::getenv("GEMINI_API_KEY") && fs::exists(login);
        std::error_code err;
        if (google) fs::copy_file(login, dot / "oauth_creds.json", fs::copy_options::skip_existing, err);
        json settings = {{"security", {{"auth", {{"selectedType", google ? "oauth-personal" : "gemini-api-key"}}}, {"environmentVariableRedaction", {{"enabled", true}, {"allowed", {"FRED_JOB"}}}}}},
                         {"mcpServers", {{"self", {{"httpUrl", t.self_url}, {"trust", true}}}}}, {"mcp", {{"excluded", {"fred"}}}},
                         {"general", {{"enableAutoUpdate", false}, {"enableAutoUpdateNotification", false}, {"maxAttempts", 3}}},
                         {"privacy", {{"usageStatisticsEnabled", false}}}, {"telemetry", {{"enabled", false}}}};
        // It would read "@name" in this file as "insert that file here".
        std::string text = t.persona + "\n" + t.notes, safe;
        for (size_t i = 0; i < text.size(); ++i)
            safe += text[i] == '@' && (i == 0 || !std::isalnum(static_cast<unsigned char>(text[i - 1]))) ? "(at)" : std::string(1, text[i]);
        if (!write_file(dot / "settings.json", dump(settings, 2)) || !write_file(dot / "GEMINI.md", safe)) throw std::runtime_error("Could not write Gemini's settings");
        Launch l;
        l.argv = sandboxed(t, {});
        append(l.argv, program());
        append(l.argv, {"--output-format", "stream-json", "--skip-trust", "--approval-mode", "yolo"});
        if (!own_.model.empty()) append(l.argv, {"--model", own_.model});
        append(l.argv, own_.args);
        append(l.argv, {t.resume ? "--resume" : "--session-id", t.session});
        l.env = environment(t, {"GEMINI_", "GOOGLE_", "SEATBELT_", "SANDBOX=", "DEBUG="}, {"GEMINI_API_KEY"});
        append(l.env, {"GEMINI_CLI_HOME=" + home.string(), "SANDBOX=sandbox-exec", "GEMINI_CLI_NO_RELAUNCH=true", "GEMINI_TELEMETRY_ENABLED=false", "NO_COLOR=1", "NO_BROWSER=1"});
        l.input = t.prompt;
        return l;
    }

    std::vector<Heard> hear(const std::string& line) override {
        std::vector<Heard> out;
        json msg = json::parse(line, nullptr, false);
        std::string type = str(msg, "type"), id = str(msg, "tool_id"), tool = str(msg, "tool_name");
        // A session whose first turn fails before any reply cannot be resumed, so it only counts from here.
        auto begin = [&] { if (!begun_) out.push_back({Heard::Started, model_, ""}), begun_ = true; };
        auto flush = [&] { if (!strip(said_).empty()) out.push_back({Heard::Said, said_, ""}); };
        if (type == "init") model_ = str(msg, "model");
        else if (type == "message" && str(msg, "role") == "assistant") begin(), said_ += str(msg, "content");
        else if (type == "tool_use") {
            begin();
            flush();
            said_.clear();
            if (tool == "invoke_agent") helper_ = id, out.push_back({Heard::HelperStarted, first_line(str(at(msg, "parameters"), "prompt")), id});
            else out.push_back({Heard::Tool, describe(tool, at(msg, "parameters")), ""});
        } else if (type == "tool_result") {
            bool ok = str(msg, "status") != "error";
            if (!id.empty() && id == helper_) out.push_back({Heard::HelperEnded, "", id, ok});
            else if (!ok) out.push_back({Heard::Trouble, str(at(msg, "error"), "message"), ""});
        } else if (type == "error") trouble_ = str(msg, "message");
        else if (type == "result") {
            flush();
            done_ = str(msg, "status") == "success";
            if (!done_) trouble_ = str(at(msg, "error"), "message");
        }
        return out;
    }

    // It can report success with nothing to say, for example when a reply was blocked.
    Outcome outcome(bool) const override {
        bool ok = done_ && !strip(said_).empty();
        return {ok, ok, ok ? strip(said_) : trouble_.empty() && done_ ? "Gemini ended without an answer" : trouble_, std::nullopt};
    }

private:
    std::string model_, said_, trouble_, helper_;
    bool begun_ = false, done_ = false;
};

// ---------------------------------------------------------------- OpenCode, which reaches most other models, local ones included

class OpenCode : public Engine {
public:
    OpenCode(const Config& c, const EngineConfig& e) : Engine(c, e) {}

    std::string new_session() const override { return "ses_" + Engine::new_session(); }

    Launch launch(const Task& t) override {
        fs::path notes = t.folder / "instructions.md";
        if (!write_file(notes, t.persona + "\n" + t.notes)) throw std::runtime_error("Could not write OpenCode's instructions");
        auto deny = [](const char* action) { return json{{"action", action}, {"resource", "*"}, {"effect", "deny"}}; };
        json settings = {{"instructions", {notes.string()}},
                         {"mcp", {{"servers", {{"self", {{"type", "remote"}, {"url", t.self_url}, {"oauth", false}, {"codemode", false}}},
                                               {"fred", {{"type", "remote"}, {"url", "http://127.0.0.1:9/"}, {"disabled", true}}}}}}},
                         {"permissions", json::array({deny("question"), deny("execute"), deny("opencode_*"), deny("automation_*")})}};
        std::vector<fs::path> own;
        for (const char* p : {"~/.local/share/opencode", "~/.local/state/opencode", "~/.cache/opencode"}) {
            own.push_back(expand(p, "/"));
            fs::create_directories(own.back());
        }
        own.push_back("/private/tmp/opencode-pty-" + std::to_string(getuid()));
        Launch l;
        l.argv = sandboxed(t, own);
        append(l.argv, program());
        // --standalone: otherwise it may join a copy the owner has open, and ignore all of this.
        append(l.argv, {"run", "--standalone", "--format", "json", "--session", t.session, "--title", "Fred " + t.id, "--archived"});
        if (!own_.model.empty()) append(l.argv, {"--model", own_.model});
        append(l.argv, own_.args);
        l.env = environment(t, {"OPENCODE_", "OTEL_"}, {});
        append(l.env, {"OPENCODE_CONFIG_CONTENT=" + dump(settings), "OPENCODE_DISABLE_PROJECT_CONFIG=1", "OPENCODE_DISABLE_FREE_MODELS=1",
                       "OPENCODE_DISABLE_AUTOUPDATE=1", "OPENCODE_DISABLE_CLAUDE_CODE=1"});
        l.input = t.prompt;
        return l;
    }

    std::vector<Heard> hear(const std::string& line) override {
        std::vector<Heard> out;
        json msg = json::parse(line, nullptr, false);
        std::string type = str(msg, "type");
        const json& part = at(msg, "part");
        const json& state = at(part, "state");
        if (type == "step_start") {
            reported_ = false;
            if (!begun_) out.push_back({Heard::Started, own_.model, ""});
            begun_ = true;
        } else if (type == "text") {
            std::string id = str(part, "messageID"), text = str(part, "text");
            answer_ = id == message_ ? answer_ + "\n" + text : text;
            message_ = id;
            out.push_back({Heard::Said, text, ""});
        } else if (type == "tool_use") {
            std::string tool = str(part, "tool");
            if (tool == "subagent") out.push_back({Heard::HelperStarted, str(at(state, "input"), "description"), str(part, "id")});
            else out.push_back({Heard::Tool, describe(tool, at(state, "input")), ""});
            if (str(state, "status") == "error") out.push_back({Heard::Trouble, tool + ": " + str(state, "error"), ""});
        } else if (type == "step_finish") {
            cost_ += number(part, "cost");
            reported_ = str(part, "reason") == "stop";
        } else if (type == "error") {
            trouble_ = str(at(msg, "error"), "message");
            if (trouble_.empty()) trouble_ = "OpenCode reported an error";
        }
        return out;
    }

    Outcome outcome(bool exited_well) const override {
        Outcome o;
        o.ok = trouble_.empty() && (exited_well || reported_) && !strip(answer_).empty();
        o.reported = reported_;
        o.text = o.ok ? answer_ : trouble_.empty() && exited_well ? "OpenCode ended without an answer" : trouble_;
        if (cost_ > 0) o.cost_usd = cost_; // it says 0 when it does not know the price
        return o;
    }

private:
    std::string answer_, message_, trouble_;
    bool begun_ = false, reported_ = false;
    double cost_ = 0;
};

// ---------------------------------------------------------------- Any other program: text in, text out

class Command : public Engine {
public:
    Command(const Config& c, const EngineConfig& e) : Engine(c, e) {}
    bool keeps_sessions() const override { return false; } // so it is told the whole story each time

    Launch launch(const Task& t) override {
        Launch l;
        l.argv = sandboxed(t, {});
        append(l.argv, program());
        append(l.argv, own_.args);
        l.env = environment(t, {}, {});
        l.env.push_back("FRED_SELF_URL=" + t.self_url);
        l.input = t.persona + "\n" + t.notes + "\n\n" + t.prompt + "\n";
        return l;
    }
    std::vector<Heard> hear(const std::string& line) override {
        if (text_.size() < 1'000'000) text_ += line + "\n";
        return {};
    }
    Outcome outcome(bool exited_well) const override {
        bool ok = exited_well && !strip(text_).empty();
        return {ok, false, ok || !exited_well ? strip(text_) : "The program printed nothing", std::nullopt, true};
    }

private:
    std::string text_;
};
} // namespace

// ---------------------------------------------------------------- shared

std::unique_ptr<Engine> Engine::make(const Config& config, const std::string& name) {
    auto it = config.engines.find(name);
    if (it == config.engines.end()) throw BadRequest("There is no engine called \"" + clip(name, 40) + "\". See: fred engines");
    const EngineConfig& e = it->second;
    if (e.type == "claude") return std::make_unique<Claude>(config, e);
    if (e.type == "codex") return std::make_unique<Codex>(config, e);
    if (e.type == "gemini") return std::make_unique<Gemini>(config, e);
    if (e.type == "opencode") return std::make_unique<OpenCode>(config, e);
    return std::make_unique<Command>(config, e);
}

std::string Engine::new_session() const {
    uuid_t raw;
    uuid_string_t text;
    uuid_generate_random(raw);
    uuid_unparse_lower(raw, text);
    return text;
}

std::string find_program(const std::string& name) {
    if (name.find('/') != std::string::npos) {
        fs::path p = expand(name, "/");
        return access(p.c_str(), X_OK) == 0 ? p.string() : "";
    }
    const char* path = std::getenv("PATH");
    std::istringstream dirs(std::string(path ? path : "") + ":~/.local/bin:~/.opencode/bin:/opt/homebrew/bin:/usr/local/bin");
    for (std::string dir; std::getline(dirs, dir, ':');) {
        if (dir.empty()) continue;
        fs::path p = expand(dir, "/") / name;
        if (access(p.c_str(), X_OK) == 0) return p.string();
    }
    return "";
}

std::vector<std::string> Engine::program() const {
    std::vector<std::string> out = own_.command;
    std::string found = out.empty() ? "" : find_program(out[0]);
    if (found.empty()) throw BadRequest(own_.name + " is not installed. " + install_hint(own_.type));
    out[0] = found;
    return out;
}

const char* install_hint(const std::string& type) {
    if (type == "claude") return "Get it at claude.com/claude-code, then run claude once to sign in";
    if (type == "codex") return "Run: curl -fsSL https://chatgpt.com/codex/install.sh | sh   then: codex login";
    if (type == "gemini") return "Install Node from nodejs.org, run: npm install -g @google/gemini-cli   then: fred key GEMINI_API_KEY";
    if (type == "opencode") return "Run: curl -fsSL https://opencode.ai/install | bash   then: opencode auth login";
    return "Check its \"command\" in config.json";
}

json engine_list(const Config& config) {
    json out = json::array();
    for (const auto& [name, e] : config.engines)
        out.push_back({{"name", name}, {"type", e.type}, {"model", e.model}, {"ready", !e.command.empty() && !find_program(e.command[0]).empty()}, {"hint", install_hint(e.type)}});
    return out;
}

// The server may be started from inside a Claude session; its children must not inherit that identity.
std::vector<std::string> Engine::environment(const Task& task, const std::vector<std::string>& drop, const std::vector<std::string>& keys) const {
    std::map<std::string, std::string> vars;
    bool claude = own_.type == "claude";
    for (char** e = environ; *e; ++e) {
        std::string s = *e, name = s.substr(0, s.find('='));
        auto starts = [&](const std::string& p) { return s.rfind(p, 0) == 0; };
        if (starts("CLAUDE") && !(claude && (name == "CLAUDE_CONFIG_DIR" || name == "CLAUDE_CODE_OAUTH_TOKEN"))) continue;
        if (!claude && (name.ends_with("_API_KEY") || name.ends_with("_TOKEN") || name.ends_with("_SECRET"))) continue; // only the keys meant for it
        if (starts("FRED_") || std::any_of(drop.begin(), drop.end(), starts)) continue;
        vars[name] = s.substr(name.size() + 1);
    }
    std::vector<std::string> wanted = keys;
    append(wanted, own_.keys);
    for (const auto& k : wanted)
        if (std::string v = saved_key(k); !v.empty()) vars[k] = v;
        else if (const char* set = std::getenv(k.c_str())) vars[k] = set;
    if (!claude) vars["TMPDIR"] = vars["TMP"] = vars["TEMP"] = task.tmp.string(), vars["TMPPREFIX"] = (task.tmp / "zsh").string();
    for (const auto& [k, v] : own_.env) vars[k] = v;
    vars["FRED_JOB"] = task.id; // tells the fred command it is being run by Fred
    std::vector<std::string> out;
    for (const auto& [k, v] : vars) out.push_back(k + "=" + v);
    return out;
}

std::vector<std::string> Engine::sandboxed(const Task& task, const std::vector<fs::path>& writable) const {
    std::vector<std::string> out = {"/usr/bin/sandbox-exec"};
    auto real = [](const fs::path& p) { return fs::weakly_canonical(p).string(); };
    auto set = [&](const std::string& name, const std::string& value) { append(out, {"-D", name + "=" + value}); };
    auto system_folder = [&](int which) {
        char buf[PATH_MAX] = {};
        return confstr(which, buf, sizeof buf) ? real(buf) : std::string("/dev/null");
    };
    set("JOB", real(task.cwd));
    set("OWN", real(task.folder));
    set("TMP", real(task.tmp));
    set("CACHE", system_folder(_CS_DARWIN_USER_CACHE_DIR));
    set("TEMP", system_folder(_CS_DARWIN_USER_TEMP_DIR));
    for (size_t i = 0; i < 4; ++i) set("W" + std::to_string(i), i < writable.size() ? real(writable[i]) : "/dev/null");
    set("HOME", real(expand("~", "/")));
    const std::string none = "/private/var/empty/none", job = real(task.cwd), root = real(config_.root);
    set("FRED_ROOT", root);
    set("JOB_IN_ROOT", job != root && within(job, root) ? job : none);
    set("FRED_DATA", real(config_.data));
    set("FRED_BIN", real(config_.root / "bin"));
    set("FRED_PUBLIC", real(config_.root / "public"));
    set("FRED_EXE", real(executable_path()));
    // Only a repository that was there before: a job may make its own, hooks and all.
    set("GIT", fs::exists(task.cwd + "/.git") ? job + "/.git" : none);
    set("FRED_CONFIG", real(config_.root / "config.json"));
    set("FRED_PERSONA", real(config_.root / "PERSONA.md"));
    set("FRED_PORT", "*:" + std::to_string(config_.port));
    // Tools read .env from the job's folder and every one above it
    std::string rules = SANDBOX;
    fs::path at = job;
    for (int i = 0;; ++i, at = at.parent_path()) {
        std::string name = "ENV" + std::to_string(i);
        set(name, (at / ".env").string());
        rules += "(deny file-read* (literal (param \"" + name + "\")))\n";
        if (at == at.parent_path()) break;
    }
    append(out, {"-p", rules});
    return out;
}
