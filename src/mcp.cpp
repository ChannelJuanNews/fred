#include "mcp.hpp"

#include "mac.hpp"

namespace {
json text(const char* description) { return {{"type", "string"}, {"description", description}}; }

json tool(const char* name, const char* description, json properties, json required, bool read_only = false) {
    return {{"name", name},
            {"description", description},
            {"annotations", {{"readOnlyHint", read_only}}},
            {"inputSchema", {{"type", "object"}, {"properties", std::move(properties)}, {"required", std::move(required)}}}};
}

const json FROM = text("Your own session or agent name, so Fred knows who asked.");
const json ENGINE = text("Which AI does the work, such as claude, codex, gemini or opencode. Leave it out for the owner's default.");
const json ID = text("Job id, such as F-12.");
const json ROUTINE = text("Routine id, such as R-2.");
const json NAME = text("Short name in lowercase letters, digits and hyphens, such as owner-prefers-metric.");

const json& tools_for_others() {
    static const json tools = json::array({
        tool("fred_delegate",
             "Hand Fred a job. He runs it in his own session, can use subagents, and returns a job id at once. Fred cannot see your conversation, so include all the context he needs.",
             {{"task", text("Complete, self-contained instructions, including what \"done\" looks like.")}, {"from", FROM},
              {"title", text("Short label for the job.")}, {"cwd", text("Absolute path of the folder to work in.")}, {"engine", ENGINE}},
             json::array({"task", "from"})),
        tool("fred_wait", "Wait up to 50 seconds for a job to end and return its state and result. Call again if it is still running.",
             {{"id", ID}, {"seconds", {{"type", "number"}, {"description", "How long to wait, 1 to 50."}}}}, json::array({"id"}), true),
        tool("fred_status", "With an id, show that job. Without one, list recent jobs.", {{"id", ID}}, json::array(), true),
        tool("fred_reply", "Send Fred a follow-up on a job. He continues with that job's context. If he is mid-job, he reads it when the current run ends.",
             {{"id", ID}, {"message", text("The follow-up.")}, {"from", FROM}, {"engine", ENGINE}}, json::array({"id", "message", "from"})),
        tool("fred_cancel", "Stop a queued or running job.", {{"id", ID}}, json::array({"id"})),
    });
    return tools;
}

const json& tools_for_himself() {
    static const json tools = json::array({
        tool("remember", "Save one fact to your long-term memory, or replace the memory with that name. Every later job sees its name and description.",
             {{"name", NAME}, {"description", text("One line, up to 200 characters, that tells a later job whether to open it.")},
              {"content", text("The fact itself, why it matters, and where it came from.")}},
             json::array({"name", "description", "content"})),
        tool("recall", "Open a memory by name, or find memories containing every word of a query. With neither, list them all.",
             {{"name", NAME}, {"query", text("Words to look for.")}}, json::array(), true),
        tool("forget", "Delete a memory that is wrong or no longer useful.", {{"name", NAME}}, json::array({"name"})),
        tool("list_routines", "List your routines: the jobs you start yourself on a schedule.", json::object(), json::array(), true),
        tool("create_routine", "Schedule a job for yourself. Each run is a new session that sees only the task text and your memories, and it costs money.",
             {{"title", text("Short label.")}, {"task", text("Complete, self-contained instructions, including what \"done\" looks like.")},
              {"when", text("Local time. Five cron fields, such as \"0 9 * * mon-fri\", or one date and time, such as \"2027-01-31T09:00\", to run once.")},
              {"cwd", text("Absolute path of the folder to work in.")}},
             json::array({"title", "task", "when"})),
        tool("remove_routine", "Delete a routine. Only remove one the owner created if the owner asks.", {{"id", ROUTINE}}, json::array({"id"})),
        tool("mac_status", "How this Mac is doing: free disk space, memory, load, battery, uptime, and the busiest programs.", json::object(), json::array(), true),
        tool("run_as_admin", "Run one shell command as root on this Mac. macOS shows the owner the command and your reason and asks for their password, so only use it when root is really needed, and ask for one clear step at a time.",
             {{"command", text("One line for /bin/sh, up to 400 characters, with full paths. The owner must be able to tell from this line alone what it does, so never hide steps in a script.")},
              {"reason", text("One plain sentence saying why.")}},
             json::array({"command", "reason"})),
        tool("admin_result", "Wait for a run_as_admin request that had not finished.", {{"request", {{"type", "integer"}, {"description", "Its request number."}}}}, json::array({"request"}), true),
        tool("notify_owner", "Show the owner a notification on this Mac. Use it only for something they need to know or decide soon.",
             {{"message", text("One or two plain sentences, up to 240 characters.")}}, json::array({"message"})),
        tool("text_owner", "Text the owner's phone. Use it when the owner asked for a text, or needs to know something soon and may be away from this Mac.",
             {{"message", text("Plain text, short, no markdown.")}}, json::array({"message"})),
    });
    return tools;
}

// Only in conversation, so ordinary jobs cannot multiply.
const json& start_job() {
    static const json one = tool("start_job", "Start a separate background job for something the owner just asked for that takes a while. It cannot see this conversation, and nobody relays its result, so if the owner wants to hear the outcome, say in the task to use text_owner, email or notify_owner.",
                                 {{"title", text("Short label.")}, {"task", text("Complete, self-contained instructions, including what \"done\" looks like.")},
                                  {"cwd", text("Absolute path of the folder to work in.")}},
                                 json::array({"title", "task"}));
    return one;
}

// Marks the name as another agent's, so nobody can pass as "You", the owner.
std::string agent(const json& args) {
    std::string from = strip(str(args, "from"));
    return from.empty() ? "" : "agent " + from;
}

json report(const json& job) {
    json out = slice(job, {"id", "title", "status", "activity", "cwd", "result", "cost_usd"});
    out["subagents"] = json::array();
    for (const json& s : job["subagents"]) out["subagents"].push_back(slice(s, {"name", "status"}));
    return out;
}
} // namespace

std::optional<json> Mcp::handle(const json& msg, const std::string& job) {
    if (!msg.is_object()) throw BadRequest("Expected one JSON-RPC message");
    std::string method = str(msg, "method");
    if (!msg.contains("id") || method.empty()) return std::nullopt;
    const json& params = at(msg, "params");
    json out = {{"jsonrpc", "2.0"}, {"id", msg["id"]}};
    if (method == "initialize") {
        std::string version = str(params, "protocolVersion");
        out["result"] = {{"protocolVersion", version.empty() ? "2025-06-18" : version},
                         {"capabilities", {{"tools", json::object()}}},
                         {"serverInfo", {{"name", job.empty() ? "fred" : "self"}, {"version", "2.0.0"}}},
                         {"instructions", job.empty() ? "Fred is the main agent on this machine. Delegate a self-contained job with fred_delegate, then use fred_wait for the result."
                                                      : "Your own memory, routines and notifications."}};
    } else if (method == "ping") {
        out["result"] = json::object();
    } else if (method == "tools/list") {
        json tools = job.empty() ? tools_for_others() : tools_for_himself();
        if (!job.empty() && truthy(fred_.job(job), "talk")) tools.push_back(start_job());
        out["result"] = {{"tools", tools}};
    } else if (method == "tools/call") {
        out["result"] = call(str(params, "name"), at(params, "arguments"), job);
    } else {
        out["error"] = {{"code", -32601}, {"message", "Method not found"}};
    }
    return out;
}

json Mcp::call(const std::string& name, const json& args, const std::string& job) {
    try {
        json out = job.empty() ? for_others(name, args) : for_himself(name, args, job);
        return {{"content", json::array({{{"type", "text"}, {"text", dump(out, 2)}}})}};
    } catch (const BadRequest& e) {
        return {{"content", json::array({{{"type", "text"}, {"text", e.what()}}})}, {"isError", true}};
    }
}

json Mcp::for_others(const std::string& name, const json& a) {
    if (name == "fred_delegate") return report(fred_.delegate(str(a, "task"), agent(a), "mcp", str(a, "title"), str(a, "cwd"), str(a, "engine")));
    if (name == "fred_wait") return report(fred_.wait(str(a, "id"), at(a, "seconds").is_number() ? a["seconds"].get<double>() : 50));
    if (name == "fred_reply") return report(fred_.reply(str(a, "id"), str(a, "message"), agent(a), "mcp", str(a, "engine")));
    if (name == "fred_cancel") return report(fred_.cancel(str(a, "id")));
    if (name == "fred_status") {
        if (!str(a, "id").empty()) return report(fred_.job(str(a, "id")));
        json out = json::array();
        for (const json& j : fred_.list()) out.push_back(slice(j, {"id", "title", "from", "status", "activity"}));
        return out;
    }
    throw BadRequest("Unknown tool: " + clip(name, 60));
}

json Mcp::for_himself(const std::string& name, const json& a, const std::string& id) {
    json job = fred_.job(id); // also confirms the job exists
    std::string source = id + " for " + str(job, "from");
    if (name == "remember") return slice(fred_.remember(str(a, "name"), str(a, "description"), str(a, "content"), source), {"name", "description"});
    if (name == "recall") return fred_.recall(str(a, "name"), str(a, "query"));
    if (name == "forget") return slice(fred_.forget(str(a, "name")), {"name"});
    if (name == "list_routines") return fred_.routines();
    // A sandboxed job must not be able to have an unsandboxed one run for it later.
    bool confined = fred_.confined(str(job, "engine"));
    if (name == "create_routine") return fred_.create_routine(str(a, "title"), str(a, "task"), str(a, "when"), str(a, "cwd"), "Fred, " + source, confined ? str(job, "engine") : "");
    if (name == "remove_routine") return slice(fred_.remove_routine(str(a, "id")), {"id", "title"});
    if (name == "text_owner") return fred_.text_owner(id, str(a, "message"));
    if (name == "start_job" && truthy(job, "talk")) return report(fred_.delegate(str(a, "task"), "Fred, for you", "talk", str(a, "title"), str(a, "cwd"), str(job, "engine")));
    if (name == "mac_status") return mac_status(true);
    if (name == "run_as_admin") return fred_.run_as_admin(id, str(a, "command"), str(a, "reason"));
    if (name == "admin_result") return fred_.admin_result(id, at(a, "request").is_number_integer() ? a["request"].get<int>() : 0);
    if (name == "notify_owner") return fred_.notify_owner(id, str(a, "message"));
    throw BadRequest("Unknown tool: " + clip(name, 60));
}
