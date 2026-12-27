#include "server.hpp"

#include <csignal>
#include <iostream>
#include <thread>

#include <httplib.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include "fred.hpp"
#include "mac.hpp"
#include "mcp.hpp"
#include "net.hpp"
#include "process.hpp"
#include "update.hpp"

namespace {
using httplib::Request;
using httplib::Response;

void send(Response& res, int code, const json& body) {
    res.status = code;
    res.set_header("Cache-Control", "no-store");
    res.set_content(dump(body), "application/json; charset=utf-8");
}

// Fred can run code, so web pages must not be able to reach him: check Host and Origin on everything.
bool from_this_computer(const Request& req, int port) {
    std::string a = "127.0.0.1:" + std::to_string(port), b = "localhost:" + std::to_string(port);
    std::string host = req.get_header_value("Host"), origin = req.get_header_value("Origin");
    if (req.get_header_value_count("Host") != 1 || (host != a && host != b)) return false;
    return !req.has_header("Origin") || origin == "http://" + a || origin == "http://" + b;
}

json body(const Request& req) {
    // Copying deeply nested JSON recurses, so refuse it before it can overflow the stack.
    auto shallow = [](int depth, json::parse_event_t, json&) {
        if (depth > 64) throw BadRequest("The JSON is nested too deeply");
        return true;
    };
    json j = json::parse(req.body, shallow, false);
    if (j.is_discarded()) throw BadRequest("Invalid JSON");
    return j;
}

std::string from(const json& b) { return str(b, "from").empty() ? "You" : str(b, "from"); }
std::string via(const json& b) { return str(b, "via") == "cli" ? "cli" : "dashboard"; }

// What both ports have in common.
void guard(httplib::Server& http, int port) {
    http.set_pre_routing_handler([port](const Request& req, Response& res) {
        if (!from_this_computer(req, port)) {
            send(res, 403, {{"error", "Fred only talks to this computer"}});
            return httplib::Server::HandlerResponse::Handled;
        }
        std::string type = req.get_header_value("Content-Type");
        if (req.method == "POST" && strip(type.substr(0, type.find(';'))) != "application/json") {
            send(res, 415, {{"error", "Send application/json"}});
            return httplib::Server::HandlerResponse::Handled;
        }
        return httplib::Server::HandlerResponse::Unhandled;
    });
    http.set_exception_handler([](const Request& req, Response& res, std::exception_ptr error) {
        try {
            std::rethrow_exception(error);
        } catch (const Busy& e) {
            send(res, 503, {{"error", e.what()}});
        } catch (const BadRequest& e) {
            send(res, 400, {{"error", e.what()}});
        } catch (const std::exception& e) {
            std::cerr << now_iso() << " " << req.method << " " << req.path << ": " << e.what() << std::endl;
            send(res, 500, {{"error", "Something went wrong inside Fred. See his log."}});
        }
    });
    http.set_error_handler([](const Request&, Response& res) {
        if (res.body.empty()) send(res, res.status, {{"error", res.status == 404 ? "Not found" : "Request refused"}});
    });

    // The library's default, SO_REUSEPORT, would let a second Fred share the port.
    http.set_socket_options([](socket_t s) {
        int yes = 1;
        setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);
    });
    http.new_task_queue = [] { return new httplib::ThreadPool(64); }; // waiting requests each hold a thread
    http.set_payload_max_length(4 * 1024 * 1024);
    http.set_tcp_nodelay(true);
    if (!http.bind_to_port("127.0.0.1", port)) throw std::runtime_error("Port " + std::to_string(port) + " is already in use");
}

void speak(Mcp& mcp, const Request& req, Response& res, const std::string& job) {
    if (auto reply = mcp.handle(body(req), job)) send(res, 200, *reply);
    else res.status = 202;
}

// MCP clients ask whether we also stream. We do not.
void no_stream(const Request&, Response& res) { send(res, 405, {{"error", "Method not allowed"}}); }

// The port running jobs use for their own tools. Sandboxed jobs can reach this one but not the main one, and
// each job holds a key that opens only its own tools.
void self_routes(httplib::Server& http, Fred& fred, Mcp& mcp) {
    const char* path = R"(/self/(F-\d+)/([0-9a-f-]+))";
    http.Post(path, [&](const Request& req, Response& res) {
        if (!fred.holds_key(req.matches[1], req.matches[2])) return send(res, 403, {{"error", "Wrong key"}});
        speak(mcp, req, res, req.matches[1]);
    });
    http.Get(path, no_stream);
}

// What this Fred does for another one. A request of kind "owner" comes from the owner, sitting at that Fred's window, and
// may use everything this window can. One of kind "fred" comes from a job there, which may only hand over work and see how it went.
json answer(Fred& fred, const Config& config, const Net::Request& request) {
    const json& head = request.head;
    std::string kind = str(head, "kind"), from = "Fred on " + request.from;
    if (kind == "ask") {
        std::string engine = str(head, "engine");
        // A sandboxed job over there must not get an unsandboxed one here
        if (truthy(head, "confined") && !fred.confined(engine)) throw BadRequest("That needs the same sandboxed AI on this Mac");
        json j = fred.delegate(str(head, "task"), from, "fred", str(head, "title"), "", engine);
        return slice(j, {"id", "status"});
    }
    if (kind == "result") {
        json j = fred.job(str(head, "job"));
        if (str(j, "via") != "fred" || str(j, "from") != clip(from, 60)) throw BadRequest("That job came from someone else");
        return slice(j, {"id", "title", "status", "activity", "result"});
    }
    if (kind == "owner") {
        std::string path = str(head, "path"), method = str(head, "method");
        // No hopping on to a third, and nothing about this Mac's own network or texting
        for (const char* own : {"/api/freds", "/api/network", "/api/texts"})
            if (path.rfind(own, 0) == 0) throw BadRequest("Do that at that Mac");
        if (path.rfind("/api/", 0) != 0 || path.find("..") != std::string::npos || path.substr(0, path.find('?')).find('%') != std::string::npos) throw BadRequest("Not found");
        httplib::Client c("127.0.0.1", config.port);
        c.set_read_timeout(40);
        auto r = method == "POST" ? c.Post(path, dump(at(head, "body")), "application/json") : c.Get(path);
        if (!r) throw BadRequest("Fred is not ready there");
        return {{"status", r->status}, {"body", r->body}};
    }
    throw BadRequest("This Fred does not know how to do that. He may need an update");
}

void network_routes(httplib::Server& http, Net& net) {
    http.Get("/api/network", [&](const Request&, Response& res) { send(res, 200, net.status()); });
    http.Post("/api/network/code", [&](const Request&, Response& res) { send(res, 200, net.open_door()); });
    http.Post("/api/network/close", [&](const Request&, Response& res) { net.close_door(); send(res, 200, json::object()); });
    http.Post("/api/network/join", [&](const Request& req, Response& res) {
        json b = body(req);
        send(res, 200, net.join(str(b, "code"), str(b, "address")));
    });
    http.Post("/api/network/remove", [&](const Request& req, Response& res) { send(res, 200, net.remove(str(body(req), "fred"))); });
    http.Post("/api/network/send", [&](const Request& req, Response& res) {
        json b = body(req);
        send(res, 200, net.send_file(str(b, "fred"), str(b, "path")));
    });
    http.Post("/api/network/leave", [&](const Request&, Response& res) { net.leave(); send(res, 200, json::object()); });

    // Everything this window can do here, done by another Fred instead
    const char* path = R"(/api/freds/([0-9a-f]{64})(/.+))";
    auto pass = [&](const Request& req, Response& res) {
        json head = {{"kind", "owner"}, {"method", req.method}, {"path", "/api" + req.target.substr(std::string("/api/freds/").size() + 64)}};
        if (req.method == "POST") head["body"] = body(req);
        json out;
        try {
            out = net.ask(req.matches[1], head);
        } catch (const BadRequest& e) {
            return send(res, 502, {{"error", e.what()}});
        }
        res.status = at(out, "status").is_number_integer() ? out["status"].get<int>() : 502;
        res.set_header("Cache-Control", "no-store");
        res.set_content(str(out, "body"), "application/json; charset=utf-8");
    };
    http.Get(path, pass);
    http.Post(path, pass);
}

// Updating is done by a separate process, because it replaces and restarts this one.
void start_update(const Config& config, const char* how) {
    static std::mutex one;
    static pid_t last = 0;
    std::lock_guard hold(one);
    if (last && waitpid(last, nullptr, WNOHANG) == 0) return; // still at it
    last = spawn_daemon({executable_path().string(), "update", how}, "/", (config.data / "update.log").string());
}

void update_routes(httplib::Server& http, const Config& config) {
    http.Get("/api/update", [&, version = release_version(config)](const Request&, Response& res) {
        json s = update_status(config);
        s["version"] = version;
        s["source"] = from_source(config);
        s["auto"] = auto_update(config);
        send(res, 200, s);
    });
    http.Post("/api/update/auto", [&](const Request& req, Response& res) { set_auto_update(config, truthy(body(req), "on")); send(res, 200, json::object()); });
    http.Post("/api/update/now", [&](const Request&, Response& res) {
        if (from_source(config)) throw BadRequest("This Fred runs from his source code, so he does not download updates");
        note_update(config, {{"state", "checking"}, {"problem", ""}});
        start_update(config, "--window");
        send(res, 200, json::object());
    });
}

// Looks for a new version every six hours, and installs it when nothing is running.
void keep_up_to_date(const Config& config, Fred& fred) {
    if (!std::getenv("FRED_DATA")) std::this_thread::sleep_for(std::chrono::minutes(2)); // let him settle after starting
    std::time_t tried = 0;
    for (;; std::this_thread::sleep_for(std::chrono::seconds(30))) {
        const json s = update_status(config);
        const std::time_t now = std::time(nullptr), checked = at(s, "checked_at").is_number_integer() ? s["checked_at"].get<std::time_t>() : 0;
        bool waiting = str(s, "state") == "waiting", due = auto_update(config) && std::llabs(now - checked) >= 6 * 60 * 60;
        if (!(waiting || due) || fred.working() || std::llabs(now - tried) < 60) continue;
        tried = now;
        start_update(config, waiting && !auto_update(config) ? "--window" : "--auto");
    }
}

void routes(httplib::Server& http, Fred& fred, Mcp& mcp, const Config& config) {
    http.Get("/", [page = config.root / "public" / "index.html"](const Request&, Response& res) {
        auto html = read_file(page);
        if (!html) throw std::runtime_error("public/index.html is missing");
        res.set_header("Cache-Control", "no-store");
        res.set_header("Content-Security-Policy", "default-src 'none'; style-src 'unsafe-inline'; script-src 'self' 'unsafe-inline'; connect-src 'self'; img-src data:; "
                                                  "frame-ancestors 'none'; base-uri 'none'; form-action 'none'");
        res.set_content(*html, "text/html; charset=utf-8");
    });
    http.Get("/fred.js", [script = config.root / "public" / "fred.js"](const Request&, Response& res) {
        res.set_header("Cache-Control", "no-store");
        res.set_content(read_file(script).value_or(""), "text/javascript; charset=utf-8");
    });

    http.Get("/api/state", [&](const Request& req, Response& res) {
        std::optional<unsigned long long> since;
        std::string s = req.get_param_value("since");
        if (!s.empty() && s.size() < 19 && s.find_first_not_of("0123456789") == std::string::npos) since = std::stoull(s);
        send(res, 200, fred.state(since, req.get_param_value("job")));
    });
    http.Post("/api/jobs", [&](const Request& req, Response& res) {
        json b = body(req);
        send(res, 201, fred.delegate(str(b, "task"), from(b), via(b), str(b, "title"), str(b, "cwd"), str(b, "engine")));
    });
    http.Get(R"(/api/jobs/(F-\d+))", [&](const Request& req, Response& res) { send(res, 200, fred.job(req.matches[1])); });
    http.Post(R"(/api/jobs/(F-\d+)/cancel)", [&](const Request& req, Response& res) { send(res, 200, fred.cancel(req.matches[1])); });
    http.Post(R"(/api/jobs/(F-\d+)/delete)", [&](const Request& req, Response& res) { send(res, 200, fred.remove(req.matches[1], truthy(body(req), "memories"))); });
    http.Post(R"(/api/jobs/(F-\d+)/reply)", [&](const Request& req, Response& res) {
        json b = body(req);
        send(res, 200, fred.reply(req.matches[1], str(b, "message"), from(b), via(b), str(b, "engine")));
    });
    http.Get("/api/mac", [](const Request&, Response& res) { send(res, 200, mac_status(false)); });
    http.Get("/api/engines", [&](const Request&, Response& res) { send(res, 200, fred.engines()); });
    http.Post("/api/engine", [&](const Request& req, Response& res) { send(res, 200, fred.use_engine(str(body(req), "engine"))); });

    http.Post("/api/talk", [&](const Request& req, Response& res) { 
        json b = body(req);
        send(res, 200, fred.talk(str(b, "message"), truthy(b, "typed") ? "chat" : "voice", str(b, "id"), str(b, "engine")));
    });
    http.Post("/api/texts", [&](const Request& req, Response& res) { send(res, 200, slice(fred.talk(str(body(req), "message"), "text"), {"id"})); });
    http.Post("/api/texts/next", [&](const Request&, Response& res) { send(res, 200, fred.next_text()); });
    http.Get("/api/texts/status", [&](const Request&, Response& res) { send(res, 200, fred.texting()); });
    http.Post("/api/texts/status", [&](const Request& req, Response& res) {
        json b = body(req);
        fred.set_texting(str(b, "reading"), str(b, "sending"));
        send(res, 200, json::object());
    });

    http.Post("/api/routines", [&](const Request& req, Response& res) {
        json b = body(req);
        send(res, 201, fred.create_routine(str(b, "title"), str(b, "task"), str(b, "when"), str(b, "cwd"), via(b) == "cli" ? "command line" : "You"));
    });
    http.Post(R"(/api/routines/(R-\d+)/(pause|resume|run|remove))", [&](const Request& req, Response& res) {
        std::string id = req.matches[1], action = req.matches[2];
        send(res, 200, action == "run" ? fred.run_routine(id) : action == "remove" ? fred.remove_routine(id) : fred.pause_routine(id, action == "pause"));
    });

    http.Get(R"(/api/memory/([a-z0-9-]+))", [&](const Request& req, Response& res) { send(res, 200, fred.recall(req.matches[1], "")); });
    http.Post(R"(/api/memory/([a-z0-9-]+)/forget)", [&](const Request& req, Response& res) { send(res, 200, fred.forget(req.matches[1])); });

    http.Post("/mcp", [&](const Request& req, Response& res) { speak(mcp, req, res, ""); });
    http.Get("/mcp", no_stream);
}
} // namespace

int serve(const Config& config) {
    signal(SIGPIPE, SIG_IGN);
    sigset_t stop;
    sigemptyset(&stop);
    sigaddset(&stop, SIGTERM);
    sigaddset(&stop, SIGINT);
    pthread_sigmask(SIG_BLOCK, &stop, nullptr); // before any thread starts, so only the one below sees them

    httplib::Server http, self;
    guard(http, config.port);
    guard(self, config.self_port());

    Fred fred(config); // after the port is bound, so a second copy exits before touching any jobs
    Net net(config);
    Mcp mcp(fred, net);
    network_routes(http, net);
    net.start([&](const Net::Request& r) { return answer(fred, config, r); }, [&] { return fred.working(); });
    routes(http, fred, mcp, config);
    update_routes(http, config);
    self_routes(self, fred, mcp);
    const fs::path pidfile = config.data / "fred.pid";
    write_file(pidfile, std::to_string(getpid()));
    std::thread([&] {
        int sig = 0;
        sigwait(&stop, &sig);
        net.stop();
        fred.shutdown();
        self.stop();
        http.stop();
    }).detach();
    std::thread([&] { self.listen_after_bind(); }).detach();
    if (!from_source(config)) std::thread([&] { keep_up_to_date(config, fred); }).detach();

    std::cout << now_iso() << " Fred is at http://localhost:" << config.port << std::endl;
    bool ok = http.listen_after_bind();
    std::error_code ignored;
    fs::remove(pidfile, ignored);
    std::cout << now_iso() << " Fred has stopped" << std::endl;
    std::_Exit(ok ? 0 : 1); // worker threads may still be unwinding, so skip destructors
}
