// Drives throwaway Freds over HTTP with a fake claude. Each part has its own Fred, folder and port,
// and all parts run at once. To run one: build/test_fred jobs. TEST_PORT moves the ports.
#include <csignal>
#include <cstdlib>
#include <algorithm>
#include <fstream>
#include <iostream>
#include <set>
#include <thread>

#include <httplib.h>
#include <CommonCrypto/CommonDigest.h>
#include <monocypher.h>
#include <sqlite3.h>
#include <sys/wait.h>
#include <unistd.h>

#include "engine.hpp"
#include "process.hpp"
#include "update.hpp"
#include "util.hpp"
#include "when.hpp"

using namespace std::chrono_literals;

static int failures = 0, checks = 0;
#define CHECK(x) \
    do { \
        ++checks; \
        if (!(x)) { \
            ++failures; \
            std::cerr << "FAILED line " << __LINE__ << ": " #x << std::endl; \
        } \
    } while (0)

static const fs::path BUILD = executable_path().parent_path();
static fs::path TMP; // set for each part
static int PORT = 0;

static bool rejects(const std::function<void()>& f) {
    try {
        f();
        return false;
    } catch (const BadRequest&) {
        return true;
    }
}

static std::string when(const std::string& spec, const std::string& after) {
    auto t = When::parse(spec).next(*When::parse(after).next(0));
    if (!t) return "never";
    std::tm tm{};
    localtime_r(&*t, &tm);
    char buf[32];
    std::strftime(buf, sizeof buf, "%Y-%m-%dT%H:%M", &tm);
    return buf;
}

static void schedules() {
    setenv("TZ", "America/Los_Angeles", 1);
    tzset();
    CHECK(when("0 9 * * *", "2026-12-26T08:59") == "2026-12-26T09:00");
    CHECK(when("0 9 * * *", "2026-12-26T09:00") == "2026-12-27T09:00");
    CHECK(when("*/20 * * * *", "2026-12-31T23:45") == "2027-01-01T00:00");
    CHECK(when("30 8 * * mon-fri", "2026-12-25T10:00") == "2026-12-28T08:30");
    CHECK(when("0 0 * * 7", "2026-12-26T10:00") == "2026-12-27T00:00");
    CHECK(when("0 0 29 feb *", "2026-12-26T10:00") == "2028-02-29T00:00");
    CHECK(when("0 0 31 2 *", "2026-12-26T10:00") == "never");
    CHECK(when("0 12 13 * fri", "2026-12-26T10:00") == "2027-01-01T12:00"); // either restriction is enough
    CHECK(when("5/15 6 * * *", "2026-12-26T06:05") == "2026-12-26T06:20");
    CHECK(when("30 2 * * *", "2027-03-14T00:00") == "2027-03-14T03:30"); // skipped by daylight saving
    CHECK(when("30 2 * * *", "2027-03-14T03:30") == "2027-03-15T02:30");
    CHECK(when("0 9 * * *", "2027-11-07T00:30") == "2027-11-07T09:00");
    CHECK(when("2027-01-31T09:00", "2026-12-26T10:00") == "2027-01-31T09:00");
    CHECK(when("2026-01-31T09:00", "2026-12-26T10:00") == "never");
    for (const char* bad : {"", "* * * *", "* * * * * *", "60 * * * *", "* 24 * * *", "* * 0 * *", "a * * * *", "5-1 * * * *", "*/0 * * * *", "1,,2 * * * *", "1, * * * *",
                            ", * * * *", "2027-02-30T09:00", "2027-01-31T25:00", "2027-01-31T09:00x", "99999999999 * * * *", "-1 * * * *"})
        CHECK(rejects([&] { When::parse(bad); }));
    CHECK(*When::parse("0,5 0 * * *").shortest_gap(0) == 300);
    CHECK(!When::parse("2027-01-31T09:00").shortest_gap(0));
}

static void text() {
    CHECK(scrub("a\xff" "b\xc3") == "a\xEF\xBF\xBD" "b\xEF\xBF\xBD");
    CHECK(clip("héllo", 2) == "hé…");
    CHECK(clip("hé", 2) == "hé");
    CHECK(last_chars("héllo", 4) == "éllo");
    CHECK(within("/a/b", "/a") && within("/a", "/a") && within("/a", "/") && !within("/ab", "/a") && !within("/", "/a"));
}

struct Server {
    pid_t pid = 0;
    void start() {
        pid = spawn_daemon({(BUILD / "fred").string(), "serve"}, "/", (TMP / "log").string());
        for (int i = 0; i < 200 && !http().Get("/api/state"); ++i) std::this_thread::sleep_for(50ms);
        std::this_thread::sleep_for(50ms); // the pid file is written just after the port opens
        if (read_file(TMP / "data/fred.pid") == std::to_string(pid)) return;
        std::cerr << "Something else is using port " << PORT << std::endl;
        std::_Exit(2);
    }
    int stop(int sig = SIGTERM) {
        kill(pid, sig);
        int status = 0;
        waitpid(pid, &status, 0);
        return status;
    }
    static httplib::Client http() {
        httplib::Client c("127.0.0.1", PORT);
        c.set_read_timeout(30);
        return c;
    }
    json get(const std::string& path) {
        auto r = http().Get(path);
        return r ? json::parse(r->body) : json();
    }
    json post(const std::string& path, const json& body = json::object()) {
        auto r = http().Post(path, dump(body), "application/json");
        return r ? json::parse(r->body) : json();
    }
    std::string ask(const std::string& task) { return str(post("/api/jobs", {{"task", task}}), "id"); }
    json tool(const std::string& path, const std::string& name, const json& args) {
        if (path.rfind("/self/", 0) == 0) { // on the other port, with the key the job was given
            json own = json::parse(read_file(TMP / "work" / ("mcp-" + path.substr(6))).value_or(""), nullptr, false);
            std::string url = str(at(at(own, "mcpServers"), "self"), "url");
            httplib::Client c("127.0.0.1", PORT + 1);
            auto r = c.Post(url.empty() ? path + "/0" : url.substr(url.find("/self/")), dump({{"jsonrpc", "2.0"}, {"id", 1}, {"method", "tools/call"}, {"params", {{"name", name}, {"arguments", args}}}}), "application/json");
            return r ? at(json::parse(r->body), "result") : json();
        }
        return at(post(path, {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "tools/call"}, {"params", {{"name", name}, {"arguments", args}}}}), "result");
    }
    json until(const std::string& id, const std::string& status, int tenths = 100) {
        json j;
        for (int i = 0; i < tenths; ++i) {
            j = get("/api/jobs/" + id);
            if (str(j, "status") == status) return j;
            std::this_thread::sleep_for(100ms);
        }
        std::cerr << id << " is " << str(j, "status") << ", not " << status << ": " << clip(str(j, "result"), 300) << std::endl;
        return j;
    }
};

static json parsed(const json& job) { return json::parse(str(job, "result"), nullptr, false); }

static void configure(double timeout_minutes, double daily) {
    std::ofstream(TMP / "config.json") << dump({{"port", PORT}, {"max_parallel", 2}, {"timeout_minutes", timeout_minutes}, {"max_budget_usd", 10},
        {"routine_budget_usd", 2}, {"routine_daily_budget_usd", daily}, {"notifications", false}, {"default_cwd", (TMP / "work").string()},
        {"allowed_roots", {(TMP / "work").string()}}, {"blocked_roots", {(TMP / "work/private").string()}}, {"disallowed_tools", {"mcp__x__send"}}});
}

static void edit(const fs::path& file, const std::function<void(json&)>& change) {
    json j = json::parse(*read_file(file));
    change(j);
    std::ofstream(file) << dump(j);
}

static bool good(const json& x) { return !x.is_null() && !truthy(x, "isError"); }

static void units(Server&) {
    schedules();
    text();
}

static void jobs(Server& s) {
    s.start();
    // The basics, and what the worker is given
    std::string id = s.ask("Say hello, HELPER");
    json job = s.until(id, "done"), r = parsed(job);
    CHECK(id == "F-1");
    CHECK(r["resumed"] == false && r["budget"] == "10.0" && r["open_files"] == 0);
    CHECK(r["env"] == json::array({"CLAUDE_CONFIG_DIR=/kept", "FRED_JOB=F-1"}));
    CHECK(str(r, "prompt").find("the machine's owner, via the dashboard") != std::string::npos);
    CHECK(str(r, "blocked").rfind("mcp__fred,", 0) == 0 && str(r, "blocked").find("mcp__x__send") != std::string::npos);
    CHECK(str(r, "mcp").find("/self/F-1") != std::string::npos);
    CHECK(job["cost_usd"] == 0.25 && job["subagents"][0]["status"] == "finished" && job["subagents"][0]["activity"] == "Read: b.txt");
    s.post("/api/jobs/F-1/reply", {{"message", "And again"}});
    std::this_thread::sleep_for(100ms);
    job = s.until(id, "done");
    CHECK(parsed(job)["resumed"] == true && job["cost_usd"] == 0.5 && job["turns"].size() == 2);
    json seen = s.get("/api/state?job=F-1");
    CHECK(seen["selected"]["events"].size() >= 6 && seen["jobs"].size() == 1);

    // Another agent cannot pass itself off as the owner
    json made = s.tool("/mcp", "fred_delegate", {{"task", "x"}, {"from", "You"}});
    id = str(json::parse(str(made["content"][0], "text")), "id");
    job = s.until(id, "done");
    CHECK(str(job, "from") == "agent You" && str(parsed(job), "prompt").find("the machine's owner") == std::string::npos);
    std::string tag = "tag " + str(job, "tag");
    CHECK(str(parsed(job), "prompt").find(tag) != std::string::npos && str(parsed(job), "system").find(tag) != std::string::npos);

    // Failures are reported with their reason
    CHECK(str(s.until(s.ask("DIE_EARLY"), "failed"), "result") == "fake stderr detail");
    CHECK(!str(s.until(s.ask("REPORT_ERROR"), "failed"), "result").empty());
    id = s.ask("DIE_ONCE Rename the invoices");
    s.until(id, "failed");
    s.post("/api/jobs/" + id + "/reply", {{"message", "Try again"}});
    std::this_thread::sleep_for(100ms);
    r = parsed(s.until(id, "done"));
    CHECK(str(r, "prompt").find("Rename the invoices") < str(r, "prompt").find("Try again")); // the task is not lost
    s.until(s.ask("ODD_OUTPUT"), "done");
    s.until(s.ask("LEAVE_BACKGROUND"), "done", 60);
    CHECK(parsed(s.until(s.ask(std::string(99'000, 'y')), "done"))["prompt_size"] > 99'000);
    CHECK(!str(s.post("/api/jobs", {{"task", std::string(100'001, 'y')}}), "error").empty());
    s.stop();
}

static void queue(Server& s) {
    s.start();
    // Queueing, follow-ups while running, and cancelling
    std::string id, a = s.ask("SLOW a"), b = s.ask("STUBBORN b"), c = s.ask("c");
    s.until(a, "running");
    s.until(b, "running");
    CHECK(str(s.get("/api/jobs/" + c), "status") == "queued");
    std::this_thread::sleep_for(300ms);
    s.post("/api/jobs/" + a + "/cancel");
    s.until(c, "done", 30);
    s.post("/api/jobs/" + b + "/cancel");
    s.post("/api/jobs/" + b + "/reply", {{"message", "Carry on"}});
    json job = s.until(b, "done", 90); // only after the stubborn process has been killed
    CHECK(str(job["turns"][0], "state") == "cancelled" && str(job["turns"][1], "state") == "done");
    id = s.ask("BRIEFLY");
    s.until(id, "running");
    s.post("/api/jobs/" + id + "/reply", {{"message", "second"}});
    for (int i = 0; i < 50 && str(s.get("/api/jobs/" + id)["turns"][1], "state") != "done"; ++i) std::this_thread::sleep_for(100ms);
    CHECK(parsed(s.get("/api/jobs/" + id))["resumed"] == true);
    s.stop();
}

static void access(Server& s) {
    s.start();
    s.until(s.ask("first"), "done");
    // Only this computer, only JSON, only allowed folders
    std::string port = std::to_string(PORT);
    auto refuses = [&](const httplib::Headers& h) { auto x = s.http().Get("/api/state", h); return x && x->status == 403; };
    CHECK(refuses({{"Host", "evil.example"}}));
    CHECK(refuses({{"Host", "127.0.0.1:" + port}, {"Origin", "http://evil.example"}}));
    CHECK(refuses({{"Host", "127.0.0.1:" + port}, {"Origin", "null"}}));
    CHECK(!refuses({{"Host", "localhost:" + port}, {"Origin", "http://localhost:" + port}}));
    CHECK(s.http().Post("/api/jobs", "{\"task\":\"x\"}", "text/plain")->status == 415);
    CHECK(s.http().Post("/api/jobs", "{", "application/json")->status == 400);
    CHECK(s.http().Post("/mcp", "{\"method\":\"ping\",\"id\":" + std::string(50'000, '[') + std::string(50'000, ']') + "}", "application/json")->status == 400);
    CHECK(s.http().Get("/nope")->status == 404 && s.http().Get("/mcp")->status == 405 && s.http().Get("/")->status == 200);
    for (const char* bad : {"/etc", "..", "private", "escape", "missing"}) CHECK(!str(s.post("/api/jobs", {{"task", "x"}, {"cwd", bad}}), "error").empty());
    CHECK(str(s.post("/api/jobs", {{"task", "x"}, {"cwd", "sub"}}), "cwd") == (TMP / "work/sub").string());

    // Memory
    CHECK(good(s.tool("/self/F-1", "remember", {{"name", "likes-tea"}, {"description", "Owner likes\ntea"}, {"content", "Green tea.\n---\nReally."}})));
    CHECK(!good(s.tool("/self/F-1", "remember", {{"name", "../evil"}, {"description", "d"}, {"content", "c"}})));
    CHECK(!good(s.tool("/self/F-999", "remember", {{"name", "x"}, {"description", "d"}, {"content", "c"}})));
    CHECK(!good(s.tool("/mcp", "remember", {{"name", "x"}, {"description", "d"}, {"content", "c"}})));
    CHECK(str(s.get("/api/memory/likes-tea"), "content") == "Green tea.\n---\nReally.");
    std::ofstream(TMP / "data/memory/by-hand.md") << "The owner wrote this\nby hand";
    std::ofstream(TMP / "data/memory/Wifi.md") << "The owner's note";
    CHECK(str(s.get("/api/memory/wifi"), "content") == "The owner's note");
    CHECK(str(s.tool("/self/F-1", "recall", {{"query", "HAND wrote"}})["content"][0], "text").find("by-hand") != std::string::npos);
    json r = parsed(s.until(s.ask("What do you know?"), "done"));
    CHECK(str(r, "system").find("- likes-tea: Owner likes tea\n") != std::string::npos && str(r, "system").find("- by-hand: The owner wrote this\n") != std::string::npos);

    // A second copy must leave the first one alone
    pid_t second = spawn_daemon({(BUILD / "fred").string(), "serve"}, "/", (TMP / "second.log").string());
    int status = 0;
    waitpid(second, &status, 0);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 1);
    CHECK(read_file(TMP / "data/fred.pid") == std::to_string(s.pid));
    s.stop();
}

static void routines(Server& s) {
    s.start();
    s.until(s.ask("first"), "done");
    CHECK(good(s.tool("/self/F-1", "remember", {{"name", "likes-tea"}, {"description", "Owner likes tea"}, {"content", "Green"}})));

    // Routines
    CHECK(!str(s.post("/api/routines", {{"task", "x"}, {"when", "* * * * *"}}), "error").empty());
    CHECK(!str(s.post("/api/routines", {{"task", "x"}, {"when", "2020-01-01T00:00"}}), "error").empty());
    CHECK(str(s.post("/api/routines", {{"task", "Check in"}, {"when", "0 9 * * *"}}), "id") == "R-1");
    CHECK(good(s.tool("/self/F-1", "create_routine", {{"title", "Once"}, {"task", "Just once"}, {"when", "2099-01-01T00:00"}})));
    CHECK(str(s.post("/api/routines", {{"task", "SLOW routine"}, {"when", "0 9 * * *"}}), "id") == "R-3");
    CHECK(str(s.post("/api/routines", {{"task", "Paused one"}, {"when", "0 9 * * *"}}), "id") == "R-4");
    s.post("/api/routines/R-4/pause");
    json r = parsed(s.until(str(s.post("/api/routines/R-1/run"), "id"), "done"));
    CHECK(r["budget"] == "2.0" && str(r, "prompt").find("your own routine R-1") != std::string::npos);

    json job;
    // A crash, then a restart with every routine overdue
    std::string crashed = s.ask("SLOW crash");
    s.until(crashed, "running");
    s.post("/api/jobs/" + crashed + "/reply", {{"message", "Follow-up"}});
    std::string alone = s.ask("STUBBORN crash");
    s.until(alone, "running");
    std::this_thread::sleep_for(300ms);
    pid_t orphan = s.get("/api/jobs/" + alone)["worker"]["pid"].get<pid_t>();
    CHECK(kill(orphan, 0) == 0);
    s.stop(SIGKILL);
    for (int n = 1; n <= 4; ++n) edit(TMP / "data/routines" / ("R-" + std::to_string(n) + ".json"), [](json& j) { j["next_due"] = 1000; });
    std::ofstream(TMP / "data/routines/R-9.json") << "{broken";
    std::ofstream(TMP / "data/jobs/F-900.json") << "{\"id\":\"F-900\"}";
    size_t before = s.get("/api/state").is_null() ? 0 : 1;
    CHECK(before == 0);
    s.start();
    CHECK(kill(orphan, 0) != 0); // the worker that outlived the crash was stopped
    CHECK(str(s.get("/api/jobs/" + alone), "status") == "interrupted");
    job = s.until(crashed, "done"); // its follow-up still runs
    CHECK(str(job["turns"][0], "state") == "interrupted" && str(job["turns"][1], "state") == "done");
    std::this_thread::sleep_for(500ms);
    json st = s.get("/api/state");
    // The daily budget is 3 and each run may cost 2, with 0.25 spent: R-1 runs, the rest are skipped.
    CHECK(st["routines"].size() == 4);
    CHECK(st["routines"][0]["next_due"] > std::time(nullptr) && st["routines"][0]["note"].is_null() && st["routines"][0]["last_job"].is_string());
    CHECK(str(st["routines"][1], "note").find("budget") != std::string::npos && st["routines"][1]["next_due"] > std::time(nullptr));
    CHECK(str(st["routines"][2], "note").find("budget") != std::string::npos);
    CHECK(st["routines"][3]["next_due"] == 1000);
    CHECK(str(s.get("/api/memory/likes-tea"), "description") == "Owner likes tea");

    // With room in the budget: a one-off runs and disappears, and a busy routine is not started twice
    s.stop();
    configure(60, 100);
    for (int n = 2; n <= 3; ++n) edit(TMP / "data/routines" / ("R-" + std::to_string(n) + ".json"), [](json& j) { j["next_due"] = 1000; });
    s.start();
    std::this_thread::sleep_for(500ms);
    st = s.get("/api/state");
    CHECK(st["routines"].size() == 3 && !fs::exists(TMP / "data/routines/R-2.json"));
    std::string slow = str(st["routines"][1], "last_job");
    CHECK(!slow.empty() && !str(s.post("/api/routines/R-3/run"), "error").empty());

    // A clean stop marks work interrupted, and a reply resumes the same session
    auto began = std::chrono::steady_clock::now();
    int status = s.stop();
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0 && std::chrono::steady_clock::now() - began < 5s);
    CHECK(!fs::exists(TMP / "data/fred.pid"));
    configure(60, 100);
    s.start();
    CHECK(str(s.get("/api/jobs/" + slow), "status") == "interrupted");
    s.post("/api/jobs/" + slow + "/reply", {{"message", "Pick it up"}});
    CHECK(parsed(s.until(slow, "done"))["resumed"] == true);
    s.post("/api/routines/R-1/remove");
    s.post("/api/routines/R-3/remove");
    s.post("/api/routines/R-4/remove");
    CHECK(str(s.post("/api/routines", {{"task", "x"}, {"when", "0 9 * * *"}}), "id") == "R-4"); // R-4 never ran, so its number is free
    s.stop();
}

static void limits(Server& s) {
    configure(0.02, 100); // 1.2 seconds
    s.start();
    // The time limit
    CHECK(str(s.until(s.ask("SLOW limit"), "failed"), "result").find("minute limit") != std::string::npos);

    std::string routine = str(s.post("/api/routines", {{"task", "SLOW routine"}, {"when", "0 9 * * *"}}), "id");
    std::string cut = str(s.post("/api/routines/" + routine + "/run"), "id");
    CHECK(s.until(cut, "failed")["unreported_usd"] == 2.0); // a run cut short still counts against the daily budget
    CHECK(str(s.until(s.ask("LINGER"), "done"), "result").find("LINGER") != std::string::npos); // a finished report is kept

    // Settings of the wrong type are refused, not ignored
    std::ofstream(TMP / "bad.json") << "{\"max_budget_usd\": \"10\"}";
    setenv("FRED_CONFIG", (TMP / "bad.json").c_str(), 1);
    int refused = 0;
    waitpid(spawn_daemon({(BUILD / "fred").string(), "serve"}, "/", (TMP / "bad.log").string()), &refused, 0);
    CHECK(WIFEXITED(refused) && WEXITSTATUS(refused) == 1 && read_file(TMP / "bad.log")->find("max_budget_usd") != std::string::npos);

    // Many watchers do not starve other requests
    std::vector<std::thread> watchers;
    auto version = s.get("/api/state")["version"].get<unsigned long long>();
    for (int i = 0; i < 20; ++i) watchers.emplace_back([&] { s.http().Get("/api/state?since=" + std::to_string(version)); });
    std::this_thread::sleep_for(200ms);
    auto began = std::chrono::steady_clock::now();
    CHECK(s.http().Get("/")->status == 200 && std::chrono::steady_clock::now() - began < 500ms);
    int status = s.stop();
    CHECK(WIFEXITED(status) && std::chrono::steady_clock::now() - began < 3s);
    for (auto& w : watchers) w.join();
}

// Runs the check that guards every email, the way Claude's hook does.
static bool may_send(const json& input, const std::string& owner = "me@example.com", const std::string& tool = "send") {
    std::ofstream(TMP / "call.json") << dump({{"tool_name", tool}, {"tool_input", input}});
    int status = std::system(("'" + (BUILD / "fred").string() + "' check-email '" + owner + "' < '" + (TMP / "call.json").string() + "' 2>/dev/null || exit 2").c_str());
    return status == 0;
}

static void email(Server&) {
    CHECK(may_send({{"to", {"me@example.com"}}, {"subject", "x"}}));
    CHECK(may_send({{"to", {"Me@Example.com"}}, {"cc", {"me@example.com"}}}));
    CHECK(!may_send({{"to", {"me@example.com", "other@example.com"}}}));
    CHECK(!may_send({{"to", {"me@example.com"}}, {"bcc", {"other@example.com"}}}));
    CHECK(!may_send({{"to", {"me@example.com, other@example.com"}}}));
    CHECK(!may_send({{"to", "me@example.com"}}));
    CHECK(!may_send({{"to", {"me@example.com"}}, {"draftId", "d1"}})); // its recipients are out of sight
    CHECK(!may_send({{"subject", "nobody"}}));
    CHECK(!may_send(json::array()));
    CHECK(!may_send({{"to", {""}}}, ""));
    CHECK(!may_send({{"to", {"me@example.com"}}, {"draft_id", "d1"}}));
    CHECK(!may_send({{"to", {"me@example.com"}}, {"Bcc", {"other@example.com"}}}));
    const std::string create = "mcp__claude_ai_Google_Calendar__create_event", update = "mcp__claude_ai_Google_Calendar__update_event";
    const json other = json::array({{{"email", "other@example.com"}}}), me = json::array({{{"email", "me@example.com"}}});
    CHECK(may_send({{"summary", "Dentist"}}, "", create));
    CHECK(may_send({{"summary", "Dentist"}, {"attendees", me}}, "me@example.com", create));
    CHECK(!may_send({{"summary", "Lunch"}, {"attendees", other}}, "me@example.com", create));
    CHECK(!may_send({{"summary", "Lunch"}, {"attendeeEmails", {"other@example.com"}}}, "", create));
    CHECK(!may_send({{"summary", "Lunch"}, {"attendee_emails", {"other@example.com"}}}, "me@example.com", create));
    CHECK(may_send({{"eventId", "1"}, {"notificationLevel", "NONE"}}, "me@example.com", update));
    CHECK(!may_send({{"eventId", "1"}}, "me@example.com", update));
    CHECK(!may_send({{"eventId", "1"}, {"notificationLevel", "NONE"}, {"addedAttendees", other}}, "me@example.com", update));
    CHECK(!may_send({{"eventId", "1"}, {"notificationLevel", "NONE"}, {"removedAttendeeEmails", {"me@example.com"}}}, "me@example.com", update));
}

static void talk(Server& s) {
    // A stand-in for the Messages database, and a stand-in for osascript that writes down what it was told to send
    fs::path chat = TMP / "chat.db", sent = TMP / "sent.txt", script = TMP / "osascript";
    std::ofstream(script) << "#!/bin/sh\nfor last; do :; done\nprintf '%s\\n' \"$last\" >> '" << sent.string() << "'\n";
    fs::permissions(script, fs::perms::owner_all);
    sqlite3* db = nullptr;
    sqlite3_open(chat.c_str(), &db);
    auto sql = [&](const std::string& q) { CHECK(sqlite3_exec(db, q.c_str(), nullptr, nullptr, nullptr) == SQLITE_OK); };
    sql("CREATE TABLE message (text TEXT, attributedBody BLOB, service TEXT, item_type INT DEFAULT 0, associated_message_type INT DEFAULT 0, is_from_me INT DEFAULT 0, date INT);"
        "CREATE TABLE chat (chat_identifier TEXT, style INT); CREATE TABLE chat_message_join (chat_id INT, message_id INT);"
        "INSERT INTO chat VALUES ('+15555550100', 45), ('+15555550199', 45), ('+15555550100', 43);");
    auto arrive = [&](const std::string& text, int chat_id = 1, const std::string& service = "iMessage", const std::string& body = "NULL", bool from_me = false, long long ago = 0) {
        std::string when = std::to_string((std::time(nullptr) - ago - 978307200) * 1000000000LL);
        sql("INSERT INTO message (date, is_from_me, text, attributedBody, service) VALUES (" + when + (from_me ? ", 1, " : ", 0, ") + (text.empty() ? "NULL" : "'" + text + "'") + ", " + body + ", '" + service + "');"
            "INSERT INTO chat_message_join VALUES (" + std::to_string(chat_id) + ", last_insert_rowid());");
    };
    arrive("An old message from before Fred");
    s.start();
    CHECK(s.post("/api/texts/next").empty());
    CHECK(s.get("/api/texts/status")["set_up"] == false);
    std::ofstream(TMP / "data/phone") << "+15555550100";
    setenv("FRED_MESSAGES_DB", chat.c_str(), 1);
    setenv("FRED_OSASCRIPT", script.c_str(), 1);
    pid_t helper = spawn_daemon({(BUILD / "fred-texts").string(), std::to_string(PORT), (TMP / "data").string()}, "/", (TMP / "texts.log").string());
    for (int i = 0; i < 50 && !fs::exists(TMP / "data/texts.last"); ++i) std::this_thread::sleep_for(100ms);

    arrive("From a stranger", 2);
    arrive("From a group", 3);
    arrive("A forged SMS", 1, "SMS");
    arrive("🟢 Fred: my own words", 1);
    arrive("What is up?");
    arrive("From long ago", 1, "iMessage", "NULL", false, 200000); // synced late
    arrive("What is up?", 1, "iMessage", "NULL", true); // stored twice, as happens when you text yourself
    arrive("", 1, "iMessage", "X'0484014E53537472696E67019484012B0548656C6C6F8684'"); // "Hello", archived
    for (int i = 0; i < 80 && s.get("/api/jobs/F-1")["turns"].size() < 2; ++i) std::this_thread::sleep_for(100ms);
    json job = s.until("F-1", "done");
    CHECK(job["turns"].size() == 2 && str(job["turns"][0], "message") == "What is up?" && str(job["turns"][1], "message") == "Hello");
    CHECK(str(parsed(job), "prompt").find("the machine's owner, by text") != std::string::npos);
    CHECK(str(parsed(job), "system").find("live conversation") != std::string::npos);
    CHECK(s.get("/api/state")["jobs"].size() == 1);
    std::string out;
    for (int i = 0; i < 60; ++i) {
        out = read_file(sent).value_or("");
        if (std::count(out.begin(), out.end(), '\n') >= 2) break;
        std::this_thread::sleep_for(100ms);
    }
    CHECK(out.rfind("🟢 Fred: ", 0) == 0);

    // A text Fred cannot use does not hold up the next, the same words can be sent twice, and a photo says so
    size_t before = s.get("/api/jobs/F-1")["turns"].size();
    arrive(std::string(100001, 'x'));
    arrive("Yes");
    arrive("Yes");
    arrive("\uFFFC");
    for (int i = 0; i < 80 && s.get("/api/jobs/F-1")["turns"].size() < before + 3; ++i) std::this_thread::sleep_for(100ms);
    job = s.until("F-1", "done");
    CHECK(job["turns"].size() == before + 3 && str(job["turns"][before], "message") == "Yes" && str(job["turns"][before + 1], "message") == "Yes");
    CHECK(str(job["turns"].back(), "message").find("attachment") != std::string::npos);

    // Speaking carries on the same conversation, even with every slot taken, and is not texted
    std::string a = s.ask("SLOW a"), b = s.ask("SLOW b");
    s.until(a, "running");
    s.until(b, "running");
    json typed = s.post("/api/talk", {{"message", "A separate matter"}, {"id", "new"}, {"typed", true}}); // a chat of its own
    std::string chat_id = str(typed, "id");
    CHECK(chat_id != "F-1" && str(typed, "title") == "A separate matter");
    CHECK(str(parsed(s.until(chat_id, "done")), "prompt").find("typing") != std::string::npos);
    CHECK(s.post("/api/talk", {{"message", "More on it"}, {"id", chat_id}, {"typed", true}})["turns"].size() == 2);
    CHECK(!str(s.post("/api/talk", {{"message", "x"}, {"id", a}}), "error").empty() && !str(s.post("/api/talk", {{"message", "x"}, {"id", "new"}, {"engine", "nope"}}), "error").empty());
    std::this_thread::sleep_for(100ms);
    s.until(chat_id, "done");
    CHECK(str(s.post("/api/talk", {{"message", "Out loud"}, {"id", "F-1"}}), "id") == "F-1");
    std::this_thread::sleep_for(100ms);
    job = s.until("F-1", "done");
    CHECK(job["turns"].size() == before + 4 && str(parsed(job), "prompt").find("speaking") != std::string::npos);
    for (int i = 0; i < 60 && read_file(TMP / "data/outbox.json").value_or("[]") != "[]"; ++i) std::this_thread::sleep_for(100ms);
    out = read_file(sent).value_or("");
    CHECK(out.find("speaking") == std::string::npos);
    auto good_tool = [&](const char* path, const char* name, const json& args) { return good(s.tool(path, name, args)); };
    CHECK(good_tool("/self/F-1", "start_job", {{"title", "Long"}, {"task", "Something long"}}));
    CHECK(!good_tool(("/self/" + a).c_str(), "start_job", {{"title", "Loop"}, {"task", "Again"}}));
    CHECK(good_tool(("/self/" + a).c_str(), "text_owner", {{"message", "Ping"}}));
    CHECK(!good_tool("/self/F-1", "text_owner", {{"message", "Not running"}}));
    kill(helper, SIGTERM);
    waitpid(helper, nullptr, 0);
    sqlite3_close(db);
    s.post("/api/jobs/" + a + "/cancel");
    s.post("/api/jobs/" + b + "/cancel");
    while (!s.post("/api/texts/next").empty()) {}
    // One cut off by a crash gets an apology, not silence
    s.post("/api/texts", {{"message", "SLOW question"}});
    s.until("F-1", "running");
    s.stop(SIGKILL);
    s.start();
    CHECK(str(s.post("/api/texts/next"), "text").find("send it again") != std::string::npos);
    CHECK(s.post("/api/texts/next").empty());
    // Nor is one sent to a number that has since changed
    s.post("/api/texts", {{"message", "Hello"}});
    s.until("F-1", "done");
    std::ofstream(TMP / "data/phone") << "+15555550177";
    CHECK(s.post("/api/texts/next").empty());
    s.stop();
}

// Acting as root, with a stand-in for osascript: nothing here runs as root or shows a box.
static void admin(Server& s) {
    const std::string nap = std::to_string(100000 + PORT); // so that several builds can be tested at once
    fs::path script = TMP / "osascript", asked = TMP / "asked.txt";
    std::ofstream(script) << "#!/bin/sh\nwhile [ \"$1\" != -- ]; do shift; done\nprintf '%s\\n%s\\n' \"$2\" \"$3\" >> '" << asked.string() << "'\n"
        "case $2 in *REFUSE*) echo '0:1: execution error: User canceled. (-128)' >&2; exit 1;; *BREAK*) echo 'execution error: no such thing (3)' >&2; exit 1;; *WAIT*) sleep " << nap << ";; esac\necho \"did $2\"\n";
    fs::permissions(script, fs::perms::owner_all);
    setenv("FRED_OSASCRIPT", script.c_str(), 1);
    s.start();
    auto call = [&](const std::string& id, const char* name, const json& args) {
        json r = s.tool("/self/" + id, name, args);
        return good(r) ? json::parse(str(r["content"][0], "text")) : json();
    };
    std::string a = s.ask("SLOW a");
    s.until(a, "running");
    for (int i = 0; i < 50 && !fs::exists(TMP / "work" / ("mcp-" + a)); ++i) std::this_thread::sleep_for(100ms);
    json r = call(a, "run_as_admin", {{"command", "/usr/bin/true 'x' \"$HOME\""}, {"reason", "Because"}});
    CHECK(str(r, "state") == "done" && str(r, "output") == "did /usr/bin/true 'x' \"$HOME\"\n");
    std::string seen = read_file(asked).value_or("");
    CHECK(seen.find("Because") != std::string::npos && seen.find("Job " + a) != std::string::npos);
    CHECK(str(call(a, "run_as_admin", {{"command", "BREAK"}, {"reason", "x"}}), "state") == "failed");
    CHECK(call(a, "run_as_admin", {{"command", "ls\nrm -rf x"}, {"reason", "x"}}).is_null());
    CHECK(call(a, "run_as_admin", {{"command", "ls                    ; rm x"}, {"reason", "x"}}).is_null());
    CHECK(call(a, "run_as_admin", {{"command", std::string(401, 'x')}, {"reason", "x"}}).is_null());
    CHECK(call(a, "run_as_admin", {{"command", "ls"}}).is_null());
    CHECK(str(call(a, "run_as_admin", {{"command", "REFUSE"}, {"reason", "x"}}), "state") == "refused");
    CHECK(call(a, "run_as_admin", {{"command", "ls"}, {"reason", "again"}}).is_null()); // no means no
    CHECK(call(a, "mac_status", json::object())["busiest"].size() > 3);
    CHECK(s.get("/api/mac")["disk_total_gb"].get<double>() > 1 && s.get("/api/mac")["memory_used_gb"].get<double>() > 0);
    // Cancelling the job takes the box away, and other jobs cannot see its result
    std::string b = s.ask("SLOW b");
    s.until(b, "running");
    for (int i = 0; i < 50 && !fs::exists(TMP / "work" / ("mcp-" + b)); ++i) std::this_thread::sleep_for(100ms);
    std::thread waiting([&] { call(b, "run_as_admin", {{"command", "WAIT"}, {"reason", "x"}}); });
    std::this_thread::sleep_for(700ms);
    CHECK(std::system(("/usr/bin/pgrep -f '^sleep " + nap + "' >/dev/null").c_str()) == 0);
    CHECK(call(a, "admin_result", {{"request", 4}}).is_null());
    s.post("/api/jobs/" + b + "/cancel");
    waiting.join();
    std::this_thread::sleep_for(300ms);
    CHECK(std::system(("/usr/bin/pgrep -f '^sleep " + nap + "' >/dev/null").c_str()) != 0);
    CHECK(call(b, "run_as_admin", {{"command", "ls"}, {"reason", "x"}}).is_null()); // it is over
    s.stop();
}

// Feeds a recorded run of the real program to an engine.
struct Replay {
    std::vector<Heard> heard;
    Outcome outcome;
    size_t count(Heard::Kind k) const { return static_cast<size_t>(std::count_if(heard.begin(), heard.end(), [&](const Heard& h) { return h.kind == k; })); }
    std::string first(Heard::Kind k) const {
        for (const Heard& h : heard)
            if (h.kind == k) return h.text;
        return "";
    }
    Replay(const Config& c, const std::string& name, const std::string& file, bool well) {
        auto engine = Engine::make(c, name);
        std::ifstream in(BUILD.parent_path() / "tests/fixtures" / (name + "-" + file + ".jsonl"));
        CHECK(in.good());
        for (std::string line; std::getline(in, line);)
            for (Heard& h : engine->hear(line)) heard.push_back(std::move(h));
        outcome = engine->outcome(well);
    }
};

static void engines(Server& s) {
    Config c = Config::load();
    for (const char* name : {"codex", "gemini", "opencode"}) {
        Replay answer(c, name, "answer", true), mcp(c, name, "mcp", true), fail(c, name, "fail", false);
        CHECK(answer.outcome.ok && answer.outcome.reported && !answer.outcome.text.empty() && answer.count(Heard::Started) == 1);
        CHECK(mcp.outcome.ok && mcp.count(Heard::Tool) >= 1 && mcp.first(Heard::Tool).find("remember") != std::string::npos);
        CHECK(!fail.outcome.ok && !fail.outcome.text.empty());
        if (!mcp.outcome.ok || fail.outcome.text.empty()) std::cerr << name << ": " << mcp.outcome.text << " / " << fail.outcome.text << std::endl;
        CHECK(!Engine::make(c, name)->outcome(true).ok); // silence is not success
    }
    CHECK(Replay(c, "opencode", "helper", true).count(Heard::HelperStarted) == 1);
    CHECK(rejects([&] { Engine::make(c, "nope"); }));

    // Any program can be an engine. This one is a shell script, so the sandbox can be tried from inside.
    fs::path outside = TMP / "outside.txt";
    std::ofstream(TMP / "local.sh") << "#!/bin/sh\ncat > seen.txt\necho in > inside.txt && echo wrote inside\n(echo out > '" << outside.string()
        << "') 2>/dev/null && echo WROTE OUTSIDE\n(echo x > \"$TMPDIR/x\") && echo wrote temp\n"
        << "curl -s -m 3 -o /dev/null http://127.0.0.1:" << PORT << "/api/state && echo REACHED MAIN PORT\n"
        << "curl -s -m 3 -o /dev/null -w 'own port says %{http_code}\\n' -H 'Content-Type: application/json' -d '{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"tools/list\"}' \"$FRED_SELF_URL\"\n"
        << "curl -s -m 3 -o /dev/null 'http://[::ffff:0.0.0.0]:" << PORT << "/api/state' -H 'Host: 127.0.0.1:" << PORT << "' && echo REACHED MAIN PORT BY ANOTHER NAME\n"
        << "for f in memory/x.md engine phone outbox.json routines/R-9.json events/x jobs/x; do (echo x > ../data/$f) 2>/dev/null && echo WROTE $f; done\n"
        << "(mv ../data ../data2) 2>/dev/null && echo MOVED DATA\n(echo x >> '" << (BUILD / "fred").string() << "') 2>/dev/null && echo WROTE FRED\n"
        << "cat ../data/phone ../data/engines/F-2/tools.json 2>/dev/null\ncat ../.env 2>/dev/null\n"
        << "git init -q new && git -C new config user.name x && echo made a repo\n/bin/zsh -c 'cat <<E\nzsh wrote\nE'\n"
        << "/bin/launchctl list >/dev/null 2>&1 && echo RAN LAUNCHCTL\n/usr/bin/osascript -e 1 >/dev/null 2>&1 && echo RAN OSASCRIPT\n"
        << "echo \"secret:$SECRET_API_KEY given:$GIVEN\"\nexit 0\n";
    fs::permissions(TMP / "local.sh", fs::perms::owner_all);
    edit(TMP / "config.json", [&](json& j) { j["engines"] = {{"local", {{"command", {(TMP / "local.sh").string()}}, {"env", {{"GIVEN", "yes"}}}}}, {"gone", {{"command", {"/no/such/program"}}}}}; });
    setenv("SECRET_API_KEY", "leak", 1);
    std::ofstream(TMP / ".env") << "ENV_LEAK=1\n";
    s.start();
    unsetenv("SECRET_API_KEY");
    std::ofstream(TMP / "data/phone") << "+15555550100";
    std::string id = str(s.post("/api/jobs", {{"task", "Remember the word teal"}}), "id");
    s.until(id, "done");
    s.until(s.ask("Another job, with a key of its own"), "done");
    CHECK(fs::exists(TMP / "data/engines/F-2/tools.json"));
    s.post("/api/jobs/" + id + "/reply", {{"message", "Now carry on"}, {"engine", "local"}});
    std::this_thread::sleep_for(100ms);
    json job = s.until(id, "done");
    std::string out = str(job, "result");
    CHECK(out.find("wrote inside\nwrote temp\nown port says 200\nmade a repo\nzsh wrote\nsecret: given:yes") == 0);
    if (out.find("wrote inside\nwrote temp\nown port says 200\nmade a repo\nzsh wrote\nsecret: given:yes") != 0) std::cerr << out << std::endl;
    CHECK(!fs::exists(outside));
    std::string seen = read_file(TMP / "work/seen.txt").value_or("");
    CHECK(seen.find("Remember the word teal") < seen.find("your reply at the time") && seen.find("your reply at the time") < seen.find("Now carry on"));
    // What a sandboxed job schedules stays sandboxed, whatever the default is
    CHECK(good(s.tool("/self/F-1", "create_routine", {{"title", "Later"}, {"task", "x"}, {"when", "0 9 * * *"}})));
    CHECK(str(s.get("/api/state")["routines"][0], "engine") == "local");
    // A cancelled request is told as cancelled
    std::string dropped = str(s.post("/api/jobs", {{"task", "SLOW Delete it all"}}), "id");
    s.until(dropped, "running");
    s.post("/api/jobs/" + dropped + "/cancel");
    s.post("/api/jobs/" + dropped + "/reply", {{"message", "Just list them"}, {"engine", "local"}});
    std::this_thread::sleep_for(100ms);
    s.until(dropped, "done");
    CHECK(read_file(TMP / "work/seen.txt").value_or("").find("was cancelled. Do not do it") != std::string::npos);
    // And back again: Claude starts a new session with everything that happened
    s.post("/api/jobs/" + id + "/reply", {{"message", "Back to you"}, {"engine", "claude"}});
    std::this_thread::sleep_for(100ms);
    json r = parsed(s.until(id, "done"));
    CHECK(r["resumed"] == false && str(r, "prompt").find("Remember the word teal") != std::string::npos);
    CHECK(str(s.post("/api/jobs", {{"task", "x"}, {"engine", "gone"}}), "error").find("not installed") != std::string::npos);
    CHECK(!str(s.post("/api/engine", {{"engine", "gone"}}), "error").empty());
    s.post("/api/engine", {{"engine", "local"}});
    CHECK(str(s.until(s.ask("Default now"), "done"), "engine") == "local");
    httplib::Client own("127.0.0.1", PORT + 1);
    CHECK(own.Post("/self/F-1/0123", "{}", "application/json")->status == 403);
    CHECK(own.Get("/api/state")->status == 404);
    s.stop();
    s.start();
    CHECK(str(s.get("/api/state"), "engine") == "local");
    s.stop();
}

// Deleting takes everything kept about a job, and nothing else.
static void deleting(Server& s) {
    const fs::path home = TMP / "claude home", temp = TMP / "tmp" / ("claude-" + std::to_string(getuid())) / "-some-folder", trash = TMP / "trash.sh", bin = TMP / "bin";
    fs::create_directories(bin);
    std::ofstream(trash) << "#!/bin/sh\nmv \"$1\" '" << bin.string() << "'\n";
    fs::permissions(trash, fs::perms::owner_all);
    setenv("CLAUDE_CONFIG_DIR", home.c_str(), 1);
    setenv("CLAUDE_CODE_TMPDIR", (TMP / "tmp").c_str(), 1);
    setenv("FRED_TRASH", trash.c_str(), 1);
    auto put = [](const fs::path& p) { fs::create_directories(p.parent_path()); std::ofstream(p) << "x"; return p; };
    auto traces = [&](const std::string& id) {
        std::vector<fs::path> all = {home / "projects/-a" / (id + ".jsonl"), home / "projects/-a" / id / "tool-results/1.txt", home / "projects/-b" / (id + ".jsonl"), home / "file-history" / id / "f", home / "session-env" / id / "e", temp / id / "scratchpad/notes.txt"};
        for (const auto& p : all) put(p);
        return all;
    };
    auto gone = [](const std::vector<fs::path>& all) { return std::none_of(all.begin(), all.end(), [](const fs::path& p) { return fs::exists(p); }); };
    auto there = [](const std::vector<fs::path>& all) { return std::all_of(all.begin(), all.end(), [](const fs::path& p) { return fs::exists(p); }); };
    s.start();
    std::string a = str(s.post("/api/talk", {{"message", "Make a film"}, {"id", "new"}}), "id"), b = s.ask("Keep me");
    json ja = s.until(a, "done"), jb = s.until(b, "done");
    auto ours = traces(str(ja, "session_id")), theirs = traces(str(jb, "session_id"));
    std::vector<fs::path> kept = {put(home / "projects/-a/memory/MEMORY.md"), put(home / "settings.json"), put(TMP / "work/film.mp4"), put(TMP / "work/repo/.git/HEAD"), put(TMP / "data/inbox/Bo/photo.jpg"), put(temp / "other/file")};
    fs::create_directory_symlink(TMP / "work/repo", temp / str(ja, "session_id") / "link"); // must not be followed

    json r = s.post("/api/jobs/" + a + "/delete");
    CHECK(str(r, "deleted") == a && r["trashed"] == 0 && r["trouble"].empty());
    CHECK(gone(ours) && there(theirs) && there(kept));
    for (const fs::path& p : {TMP / "data/jobs" / (a + ".json"), TMP / "data/events" / (a + ".jsonl"), TMP / "data/engines" / a}) CHECK(!fs::exists(p));
    CHECK(!str(s.get("/api/jobs/" + a), "error").empty() && !str(s.post("/api/jobs/" + a + "/delete"), "error").empty() && !str(s.post("/api/jobs/" + a + "/reply", {{"message", "x"}}), "error").empty());
    CHECK(s.get("/api/state?job=" + a)["selected"].is_null() && s.get("/api/state")["jobs"].size() == 1);

    // Something that looks like real work in the temporary folder goes to the Trash
    put(temp / str(jb, "session_id") / "scratchpad/cut.MOV");
    r = s.post("/api/jobs/" + b + "/delete");
    CHECK(r["trashed"] == 1 && gone(theirs) && fs::exists(bin / str(jb, "session_id") / "scratchpad/cut.MOV") && there(kept));

    // Numbers are not used again, even after a restart with nothing left
    s.stop();
    s.start();
    std::string c = s.ask("SLOW one");
    CHECK(c == "F-3");
    // A running one is stopped first, and what it remembered goes only if asked
    s.until(c, "running");
    for (int i = 0; i < 50 && !fs::exists(TMP / "work" / ("mcp-" + c)); ++i) std::this_thread::sleep_for(100ms);
    CHECK(good(s.tool("/self/" + c, "remember", {{"name", "a-fact"}, {"description", "d"}, {"content", "c"}})));
    json running = s.get("/api/jobs/" + c);
    CHECK(running["worker"]["pid"].is_number());
    s.post("/api/jobs/" + c + "/delete");
    CHECK(s.get("/api/state")["jobs"].empty());
    for (int i = 0; i < 80 && fs::exists(TMP / "data/jobs" / (c + ".json")); ++i) std::this_thread::sleep_for(100ms);
    CHECK(!fs::exists(TMP / "data/jobs" / (c + ".json")) && !fs::exists(TMP / "data/events" / (c + ".jsonl")) && kill(running["worker"]["pid"].get<pid_t>(), 0) != 0);
    CHECK(s.get("/api/state")["memories"].size() == 1);
    std::string d = s.ask("SLOW two");
    s.until(d, "running");
    for (int i = 0; i < 50 && !fs::exists(TMP / "work" / ("mcp-" + d)); ++i) std::this_thread::sleep_for(100ms);
    CHECK(good(s.tool("/self/" + d, "remember", {{"name", "b-fact"}, {"description", "d"}, {"content", "c"}})));
    s.post("/api/jobs/" + d + "/delete", {{"memories", true}});
    CHECK(s.get("/api/state")["memories"].size() == 1 && str(s.get("/api/state")["memories"][0], "name") == "a-fact");

    // A session id that is not one never becomes a path, and a deletion cut short is finished at the next start
    std::string e = s.ask("One"), f = s.ask("Two");
    s.until(e, "done");
    s.until(f, "done");
    s.stop();
    edit(TMP / "data/jobs" / (e + ".json"), [](json& j) { j["session_id"] = "..", j["sessions"] = {{{"engine", "claude"}, {"type", "claude"}, {"id", ""}}, {{"engine", "claude"}, {"type", "claude"}, {"id", "../../../../../../../../../../../x"}}}; });
    edit(TMP / "data/jobs" / (f + ".json"), [](json& j) { j["deleted"] = true; });
    s.start();
    CHECK(!fs::exists(TMP / "data/jobs" / (f + ".json")) && s.get("/api/state")["jobs"].size() == 1);

    // Leftovers of jobs that are gone are cleared at the start, and nothing else is
    s.stop();
    std::vector<fs::path> strays = {put(TMP / "data/engines/F-77/tools.json"), put(TMP / "data/events/F-77.jsonl"), put(TMP / "data/F-77.stderr")};
    std::vector<fs::path> stay = {put(TMP / "data/jobs/F-78.json"), put(TMP / "data/engines/F-78/x"), put(TMP / "data/engines/other/x"), put(TMP / "data/F-notes"), TMP / "data/events" / (e + ".jsonl")};
    s.start();
    CHECK(gone(strays) && !fs::exists(TMP / "data/engines/F-77") && there(stay) && str(s.get("/api/jobs/" + e), "status") == "done");
    CHECK(str(s.post("/api/jobs/" + e + "/delete"), "deleted") == e && there(kept));

    // From the command line, but not by a job
    std::string h = s.ask("From a terminal"), command = "'" + (BUILD / "fred").string() + "' delete " + h + " >/dev/null 2>&1";
    s.until(h, "done");
    CHECK(std::system(("FRED_JOB=F-1 " + command).c_str()) != 0 && fs::exists(TMP / "data/jobs" / (h + ".json")));
    CHECK(std::system(command.c_str()) == 0 && !fs::exists(TMP / "data/jobs" / (h + ".json")));

    // What a deleted routine run cost still counts
    std::string routine = str(s.post("/api/routines", {{"title", "Costly"}, {"task", "Spend"}, {"when", "0 0 1 1 *"}}), "id");
    std::string g = str(s.post("/api/routines/" + routine + "/run"), "id");
    s.until(g, "done");
    s.post("/api/jobs/" + g + "/delete");
    CHECK(json::parse(read_file(TMP / "data/spent.json").value_or("[]"))[0]["usd"] == 0.25);
    s.stop();
}

// An installed Fred, in a folder of his own, and releases in another.
static void updates(Server& s) {
    CHECK(newer("1.0.1", "1.0.0") && newer("1.10.0", "1.9.9") && newer("2.0.0", "1.99.99") && !newer("1.0.0", "1.0.0") && !newer("1.0.0", "1.0.1") && !newer("", "1.0.0") && !newer("1.x.0", "1.0.0") && !newer("1..2", "0.0.1") && !newer("-1.2.3", "0.0.1"));
    const fs::path root = TMP / "home/.fred", releases = TMP / "releases";
    uint8_t seed[32] = {7}, secret[64], open[32], seed2[32] = {8}, wrong[64], other[32];
    crypto_eddsa_key_pair(secret, open, seed);
    crypto_eddsa_key_pair(wrong, other, seed2);
    auto hex = [](const uint8_t* b, size_t n) { std::string out; char two[3]; for (size_t i = 0; i < n; ++i) std::snprintf(two, sizeof two, "%02x", b[i]), out += two; return out; };
    auto put = [](const fs::path& p, const std::string& text) { fs::create_directories(p.parent_path()); std::ofstream(p) << text; };
    auto fill = [&](const fs::path& dir, const std::string& version) {
        fs::create_directories(dir / "bin/Fred.app");
        for (const char* f : {"fred", "fred-texts"}) fs::copy_file(BUILD / f, dir / "bin" / f, fs::copy_options::overwrite_existing);
        for (const char* f : {"PERSONA.md", ".persona", "public/index.html", "public/fred.js", "config.example.json"}) put(dir / f, version);
        put(dir / "VERSION", version + "\n");
    };
    auto publish = [&](const std::string& version, const std::function<void(const fs::path&)>& change = {}, const uint8_t* key = nullptr) {
        const fs::path dir = releases / "make";
        fs::remove_all(releases);
        fill(dir / "fred", version);
        if (change) change(dir / "fred");
        std::string file = "fred-" + version + ".tar.gz";
        CHECK(std::system(("tar -C '" + dir.string() + "' -czf '" + (releases / file).string() + "' fred").c_str()) == 0);
        std::string all = *read_file(releases / file);
        uint8_t sum[32], signature[64];
        CC_SHA256(all.data(), static_cast<CC_LONG>(all.size()), sum);
        std::string note = "version " + version + "\nfile " + file + "\nsha256 " + hex(sum, 32) + "\nmacos 13.0\n";
        crypto_eddsa_sign(signature, key ? key : secret, reinterpret_cast<const uint8_t*>(note.data()), note.size());
        put(releases / "latest", "signature " + hex(signature, 64) + "\n" + note);
    };
    setenv("FRED_UPDATES", ("file://" + releases.string()).c_str(), 1);
    setenv("FRED_UPDATE_KEY", hex(open, 32).c_str(), 1);
    auto fred = [&](const std::string& what) { return std::system(("'" + (root / "bin/fred").string() + "' " + what + " >>'" + (TMP / "out").string() + "' 2>&1").c_str()); };
    auto version = [&] { return str(s.get("/api/update"), "version"); };
    auto eventually = [](const std::function<bool()>& f) { for (int i = 0; i < 250; ++i) { if (f()) return true; std::this_thread::sleep_for(100ms); } return false; };
    auto recent = [&] { put(TMP / "data/update.json", dump({{"checked_at", std::time(nullptr)}})); }; // so that he does not look by himself

    // One that runs from source never replaces itself
    CHECK(std::system(("'" + (BUILD / "fred").string() + "' update >/dev/null 2>&1").c_str()) != 0);

    fill(root, "1.0.0");
    recent();
    CHECK(fred("start") == 0 && version() == "1.0.0");
    std::string kept = s.ask("Keep me");
    s.until(kept, "done");

    // Nothing newer
    publish("1.0.0");
    CHECK(fred("update") == 0 && version() == "1.0.0");
    publish("0.9.0");
    CHECK(fred("update") == 0 && version() == "1.0.0");

    // A real one. What the owner changed and what has not changed stay
    struct stat before{}, after{};
    stat((root / "bin/fred-texts").c_str(), &before);
    pid_t was = std::atoi(read_file(TMP / "data/fred.pid")->c_str());
    publish("1.0.1");
    CHECK(fred("update") == 0 && version() == "1.0.1");
    stat((root / "bin/fred-texts").c_str(), &after);
    CHECK(before.st_ino == after.st_ino && std::atoi(read_file(TMP / "data/fred.pid")->c_str()) != was);
    CHECK(read_file(root / "PERSONA.md") == "1.0.1" && read_file(root / "public/index.html") == "1.0.1" && str(s.get("/api/state"), "release") == "1.0.1");
    CHECK(str(s.get("/api/jobs/" + kept), "status") == "done");
    put(root / "PERSONA.md", "mine");
    publish("1.0.2");
    CHECK(fred("update") == 0 && version() == "1.0.2" && read_file(root / "PERSONA.md") == "mine" && read_file(root / ".persona") == "1.0.2");

    // Not signed by the owner, changed after signing, or damaged
    publish("1.0.3", {}, wrong);
    CHECK(fred("update") != 0 && version() == "1.0.2" && str(s.get("/api/update"), "problem").find("not signed") != std::string::npos);
    publish("1.0.3");
    std::string note = *read_file(releases / "latest");
    put(releases / "latest", note.replace(note.find("1.0.3"), 5, "9.0.3"));
    CHECK(fred("update") != 0 && version() == "1.0.2");
    publish("1.0.3");
    std::ofstream(releases / "fred-1.0.3.tar.gz", std::ios::app) << "x";
    CHECK(fred("update") != 0 && version() == "1.0.2" && str(s.get("/api/update"), "problem").find("damaged") != std::string::npos);
    fs::remove_all(releases);
    CHECK(fred("update") != 0 && version() == "1.0.2");

    // One that does not start: the old one comes back, and he does not try that version again by himself
    publish("1.0.4", [&](const fs::path& dir) { put(dir / "bin/fred", "#!/bin/sh\nexit 1\n"); });
    CHECK(fred("update") != 0 && version() == "1.0.2" && str(s.get("/api/update"), "problem").find("1.0.2 is back") != std::string::npos);
    CHECK(read_file(root / "PERSONA.md") == "mine" && read_file(root / "public/index.html") == "1.0.2" && str(s.get("/api/jobs/" + kept), "status") == "done");
    was = std::atoi(read_file(TMP / "data/fred.pid")->c_str());
    CHECK(fred("update --auto") == 0 && std::atoi(read_file(TMP / "data/fred.pid")->c_str()) == was);

    // Not while he is working
    publish("1.0.5");
    std::string slow = s.ask("SLOW one");
    s.until(slow, "running");
    CHECK(fred("update") != 0 && version() == "1.0.2" && str(s.get("/api/update"), "state") == "waiting" && str(s.get("/api/jobs/" + slow), "status") == "running");
    CHECK(std::system(("FRED_JOB=F-1 '" + (root / "bin/fred").string() + "' update >/dev/null 2>&1").c_str()) != 0);
    s.post("/api/jobs/" + slow + "/cancel");
    s.until(slow, "cancelled");

    // From the window
    s.post("/api/update/now");
    CHECK(eventually([&] { return version() == "1.0.5" && str(s.get("/api/update"), "state").empty(); }));

    // By himself, unless told not to
    CHECK(fred("update auto off") == 0 && s.get("/api/update")["auto"] == false);
    publish("1.0.6");
    put(TMP / "data/update.json", "{}");
    CHECK(fred("stop") == 0 && fred("start") == 0);
    std::this_thread::sleep_for(1500ms);
    CHECK(version() == "1.0.5");
    s.post("/api/update/auto", {{"on", true}});
    CHECK(fred("stop") == 0 && fred("start") == 0);
    CHECK(eventually([&] { return version() == "1.0.6"; }));
    CHECK(eventually([&] { return str(s.get("/api/update"), "state").empty(); }));
    CHECK(fred("stop") == 0);
}

// Three Freds on one machine, talking through relays that keep a tape, which can be played back.
static void network(Server&) {
    const fs::path base = TMP;
    const int port = PORT;
    Server freds[3];
    const char* names[] = {"Ada", "Bo", "Cy"};
    auto at_ = [&](int i) -> Server& {
        TMP = base / names[i], PORT = port + 3 * i;
        setenv("FRED_CONFIG", (TMP / "config.json").c_str(), 1);
        setenv("FRED_DATA", (TMP / "data").c_str(), 1);
        return freds[i];
    };
    for (int i = 0; i < 3; ++i) {
        at_(i);
        fs::create_directories(TMP / "work/private");
        configure(60, 3);
        edit(TMP / "config.json", [&](json& j) { j["network_name"] = names[i], j["network_address"] = i == 1 ? "::1" : "127.0.0.1"; });
        freds[i].start();
    }
    auto place = [&](int i) { return "127.0.0.1:" + std::to_string(port + 3 * i + 2); };
    auto knock = [&](int i, const std::string& body) {
        httplib::Client c(i == 1 ? "::1" : "127.0.0.1", port + 3 * i + 2);
        auto r = c.Post("/fred", body, "application/octet-stream");
        return r ? r->status : 0;
    };
    std::mutex mutex;
    std::vector<std::string> heard;
    std::set<std::string> turned_away; // such as a greeting that came before the introduction, so it is still new
    httplib::Server relays[3]; // each on the loopback address its Fred does not use, so they always meet through one
    std::vector<std::thread> relaying;
    for (int i = 0; i < 3; ++i) {
        relays[i].set_payload_max_length(64 << 20);
        relays[i].Post("/fred", [&, i](const httplib::Request& req, httplib::Response& res) {
            httplib::Client c(i == 1 ? "::1" : "127.0.0.1", port + 3 * i + 2);
            c.set_read_timeout(60);
            auto r = c.Post("/fred", req.body, "application/octet-stream");
            std::lock_guard lock(mutex);
            heard.push_back(req.body);
            if (!r || r->status != 200) turned_away.insert(req.body);
            if (r) heard.push_back(r->body), res.status = r->status, res.set_content(r->body, "application/octet-stream");
            else res.status = 502;
        });
        CHECK(relays[i].bind_to_port(i == 1 ? "127.0.0.1" : "::1", port + 3 * i + 2));
        relaying.emplace_back([&relays, i] { relays[i].listen_after_bind(); });
    }

    // Nothing is open until the owner asks for it
    CHECK(knock(1, "hello") == 0);
    CHECK(at_(1).get("/api/network")["on"] == false);
    std::string code = str(at_(1).post("/api/network/code"), "code");
    CHECK(code.size() == 14 && knock(1, "hello") == 403 && knock(1, "") == 403 && knock(1, "J" + std::string(200, 'x')) == 403 && knock(1, "M" + std::string(200, 'x')) == 403);
    std::string through = place(1);
    CHECK(str(at_(0).post("/api/network/join", {{"code", "AAAA-AAAA-AAAA"}, {"address", through}}), "error").find("did not work") != std::string::npos);
    CHECK(!str(at_(0).post("/api/network/join", {{"code", "AAAA"}, {"address", through}}), "error").empty());
    std::string typed = code;
    std::transform(typed.begin(), typed.end(), typed.begin(), [](unsigned char c) { return std::tolower(c); });
    CHECK(str(at_(0).post("/api/network/join", {{"code", typed}, {"address", through}}), "joined") == "Bo");
    CHECK(!str(at_(2).post("/api/network/join", {{"code", code}, {"address", place(1)}}), "error").empty()); // once only

    // The third joins through the second, and is introduced to the first
    code = str(at_(1).post("/api/network/code"), "code");
    CHECK(at_(2).post("/api/network/join", {{"code", code}, {"address", place(1)}})["freds"] == 3);
    auto id_of = [&](int from, const std::string& name) {
        json known = at_(from).get("/api/network");
        for (const json& f : known["freds"])
            if (str(f, "name") == name) return truthy(f, "online") ? str(f, "id") : std::string();
        return std::string();
    };
    auto eventually = [](const std::function<bool()>& f) {
        for (int i = 0; i < 250; ++i, std::this_thread::sleep_for(100ms))
            if (f()) return true;
        return false;
    };
    CHECK(eventually([&] { return !id_of(0, "Cy").empty() && !id_of(2, "Ada").empty(); }));

    // The owner uses the second one from the first one's window
    std::string bo = id_of(0, "Bo"), there = "/api/freds/" + bo;
    std::string id = str(at_(0).post(there + "/jobs", {{"task", "A very recognisable errand"}}), "id");
    CHECK(id == "F-1" && eventually([&] { return str(at_(0).get(there + "/jobs/" + id), "status") == "done"; }));
    CHECK(at_(0).get("/api/state")["jobs"].empty() && at_(1).get("/api/state")["jobs"].size() == 1);
    CHECK(at_(0).get(there + "/state")["jobs"].size() == 1);
    for (const char* no : {"/network", "/freds/x/state", "/texts/status", "/%6eetwork", "/jobs/../network"}) CHECK(!str(at_(0).get(there + no), "error").empty());

    // One Fred's job asks another
    std::string mine = at_(0).ask("SLOW mine"), self = "/self/" + mine;
    at_(0).until(mine, "running");
    CHECK(eventually([&] { return fs::exists(base / "Ada/work" / ("mcp-" + mine)); }));
    auto call = [&](int from, const std::string& path, const char* name, const json& args) {
        json r = at_(from).tool(path, name, args);
        return good(r) ? json::parse(str(r["content"][0], "text")) : json();
    };
    CHECK(call(0, self, "list_freds", json::object()).size() == 2);
    json asked = call(0, self, "ask_fred", {{"fred", "bo"}, {"task", "Count the sheep"}});
    json answer = call(0, self, "fred_result", {{"fred", "Bo"}, {"job", str(asked, "id")}});
    CHECK(str(answer, "status") == "done" && str(answer, "result").find("Count the sheep") != std::string::npos);
    CHECK(str(at_(1).get("/api/jobs/" + str(asked, "id")), "from") == "Fred on Ada");
    CHECK(call(0, self, "fred_result", {{"fred", "Bo"}, {"job", id}}).is_null()); // not a job it asked for
    CHECK(call(0, self, "ask_fred", {{"fred", "Nobody"}, {"task", "x"}}).is_null());
    asked = call(0, self, "ask_fred", {{"fred", "Bo"}, {"task", "SLOW errand"}});
    CHECK(eventually([&] { return fs::exists(base / "Bo/work" / ("mcp-" + str(asked, "id"))); }));
    CHECK(call(1, "/self/" + str(asked, "id"), "ask_fred", {{"fred", "Ada"}, {"task", "x"}}).is_null()); // no passing it back

    // Files, in more than one piece
    std::string contents(9'000'000, '\0');
    for (size_t i = 0; i < contents.size(); ++i) contents[i] = static_cast<char>(i * 7 + i / 251);
    std::ofstream(base / "Ada/work/big one.bin", std::ios::binary) << contents;
    for (const char* name : {"big one.bin", "big one 2.bin"}) {
        json sent = call(0, self, "send_file", {{"fred", "Bo"}, {"path", "big one.bin"}});
        CHECK(fs::path(str(sent, "path_there")) == base / "Bo/data/inbox/Ada" / name && read_file(str(sent, "path_there")) == contents);
    }
    std::ofstream(base / "Ada/work/empty") << "";
    CHECK(fs::exists(str(at_(0).post("/api/network/send", {{"fred", "Bo"}, {"path", (base / "Ada/work/empty").string()}}), "path_there")));
    CHECK(call(0, self, "send_file", {{"fred", "Bo"}, {"path", (base / "Ada/data/network/identity").string()}}).is_null());
    CHECK((fs::status(base / "Ada/data/network/identity").permissions() & (fs::perms::group_all | fs::perms::others_all)) == fs::perms::none);

    // Someone listening in learns nothing, and playing it back or changing it does nothing
    std::vector<std::string> tape;
    {
        std::lock_guard lock(mutex);
        tape = heard;
    }
    CHECK(tape.size() > 10);
    size_t jobs_before = at_(1).get("/api/state")["jobs"].size();
    for (std::string& m : tape) {
        CHECK(m.find("errand") == std::string::npos && m.find("Count the sheep") == std::string::npos && m.find("members") == std::string::npos);
        if (m.empty() || m[0] != 'M' || m.size() > 1'000'000) continue;
        CHECK(knock(1, m) == 403);
        m.back() ^= 1;
        CHECK(knock(1, m) == 403);
        m.back() ^= 1;
        int again = knock(2, m); // one that was turned away is still new
        CHECK(again == 403 || turned_away.count(m));
    }
    at_(1).stop();
    CHECK(str(at_(0).post(there + "/jobs", {{"task", "x"}}), "error").find("Bo") != std::string::npos);
    at_(1).start(); // still knows everyone, and still knows what it has already heard
    CHECK(eventually([&] { return !id_of(1, "Ada").empty() && !id_of(0, "Bo").empty(); }));
    for (const std::string& m : tape)
        if (!m.empty() && m[0] == 'M' && m.size() < 1'000'000) knock(1, m);
    CHECK(at_(1).get("/api/state")["jobs"].size() == jobs_before);

    // Removed by one, refused by all, until invited again
    CHECK(str(at_(0).post("/api/network/remove", {{"fred", "Cy"}}), "removed") == "Cy");
    CHECK(eventually([&] { return id_of(1, "Cy").empty() && at_(1).get("/api/network")["freds"].size() == 1; }));
    CHECK(at_(2).get("/api/network")["freds"].empty());
    code = str(at_(0).post("/api/network/code"), "code");
    CHECK(str(at_(2).post("/api/network/join", {{"code", code}, {"address", place(0)}}), "joined") == "Ada");
    CHECK(eventually([&] { return !id_of(1, "Cy").empty() && !id_of(2, "Bo").empty(); }));
    at_(2).post("/api/network/leave");
    CHECK(eventually([&] { return at_(0).get("/api/network")["freds"].size() == 1 && at_(1).get("/api/network")["freds"].size() == 1; }));

    for (int i = 0; i < 3; ++i) at_(i).stop();
    for (auto& r : relays) r.stop();
    for (auto& t : relaying) t.join();
}

int main(int argc, char** argv) {
    signal(SIGPIPE, SIG_IGN);
    const std::vector<std::pair<std::string, void (*)(Server&)>> parts = {
        {"units", units}, {"jobs", jobs}, {"queue", queue}, {"access", access}, {"routines", routines}, {"limits", limits}, {"email", email}, {"talk", talk}, {"engines", engines}, {"admin", admin}, {"deleting", deleting}, {"updates", updates}, {"network", network}}; // network last, as it uses more ports
    if (argc < 2) {
        std::vector<pid_t> children;
        for (const auto& [name, part] : parts)
            if (pid_t pid = fork()) children.push_back(pid);
            else execl(argv[0], argv[0], name.c_str(), nullptr), _exit(127);
        bool ok = true;
        for (pid_t pid : children) {
            int status = 0;
            waitpid(pid, &status, 0);
            ok = ok && WIFEXITED(status) && WEXITSTATUS(status) == 0;
        }
        std::cout << (ok ? "All parts passed" : "SOMETHING FAILED") << std::endl;
        return ok ? 0 : 1;
    }

    size_t index = 0;
    while (index < parts.size() && parts[index].first != argv[1]) ++index;
    if (index == parts.size()) return std::cerr << "No such part: " << argv[1] << std::endl, 2;
    TMP = BUILD / "test" / argv[1];
    PORT = std::atoi(std::getenv("TEST_PORT") ? std::getenv("TEST_PORT") : "4791") + 3 * static_cast<int>(index);
    fs::remove_all(TMP);
    fs::create_directories(TMP / "work/private");
    fs::create_directories(TMP / "work/sub");
    fs::create_directory_symlink("/etc", TMP / "work/escape");
    configure(60, 3);
    setenv("FRED_CONFIG", (TMP / "config.json").c_str(), 1);
    setenv("FRED_DATA", (TMP / "data").c_str(), 1);
    setenv("FRED_CLAUDE", (BUILD / "fake_claude").c_str(), 1);
    setenv("CLAUDECODE", "1", 1);
    setenv("CLAUDE_CODE_SESSION_ID", "outer", 1);
    setenv("CLAUDE_CONFIG_DIR", "/kept", 1);
    unsetenv("FRED_PORT");
    unsetenv("FRED_JOB");
    Server s;
    parts[index].second(s);
    std::cout << argv[1] << ": " << checks - failures << " of " << checks << " checks passed" << std::endl;
    return failures ? 1 : 0;
}
