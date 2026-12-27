// Small helpers shared by every part of Fred.
#pragma once
#include <ctime>
#include <filesystem>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace fs = std::filesystem;
using json = nlohmann::ordered_json; // keeps key order, so job files stay readable

// The caller asked for something invalid; the message is safe to show them.
struct BadRequest : std::runtime_error {
    using std::runtime_error::runtime_error;
};
struct Busy : BadRequest { // worth trying again shortly
    using BadRequest::BadRequest;
};

std::string scrub(const std::string& s);                  // replaces invalid UTF-8
std::string clip(const std::string& s, size_t max_chars); // counts code points, not bytes
std::string last_chars(const std::string& s, size_t max_chars);
std::string strip(const std::string& s);
std::string first_line(const std::string& s);
std::string iso(std::time_t t);
std::string now_iso();
bool within(const fs::path& path, const fs::path& root);

// Tolerant lookups: a missing key or a wrong type is just empty.
std::string str(const json& j, const char* key);
const json& at(const json& j, const char* key);
bool truthy(const json& j, const char* key);
json slice(const json& j, std::initializer_list<const char*> keys);
std::string dump(const json& j, int indent = -1);

std::optional<std::string> read_file(const fs::path& p);
bool write_file(const fs::path& p, const std::string& text); // atomic replace; logs and returns false on failure
fs::path expand(const std::string& path, const fs::path& base); // handles ~ and relative paths
fs::path executable_path();

// One entry under "engines" in config.json.
struct EngineConfig {
    std::string name, type, model;
    std::vector<std::string> command, args, keys; // keys: names saved with `fred key` that it may use
    std::map<std::string, std::string> env;
};

struct Config {
    fs::path root, data;
    int port = 4747;
    size_t max_parallel = 3;
    std::string owner_email; // the only address Fred may send email to; empty means none
    std::string permission_mode = "auto";
    double max_budget_usd = 0;            // per run; 0 means no limit
    double routine_budget_usd = 2;        // per run that Fred starts himself
    double routine_daily_budget_usd = 10; // all runs he starts himself, over 24 hours
    double timeout_minutes = 60;          // awake time; 0 means no limit
    bool notifications = true;
    std::vector<fs::path> allowed_roots, blocked_roots; // where a job may start; this is not a sandbox
    std::vector<std::string> disallowed_tools;
    fs::path default_cwd;
    std::map<std::string, EngineConfig> engines;
    std::string engine = "claude"; // the one used unless a job says otherwise
    std::string network_name;                 // what other Freds call this one; empty means the computer's name
    std::string network_address = "0.0.0.0"; // where other Freds may reach this one, once the owner sets up a network
    int network_port() const { return port + 2; }
    int self_port() const { return port + 1; } // where running jobs reach their own tools

    static Config load();
};
