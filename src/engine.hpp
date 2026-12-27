// Engines: the AI command-line tools that do the work. Fred owns jobs, memory, routines and conversation;
// an engine only knows how to start one tool and how to read what it prints.
#pragma once
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "util.hpp"

// One run, described without reference to any particular tool.
struct Task {
    std::string id, session, cwd, prompt;
    std::string persona; // instructions that stay the same for the whole session
    std::string notes;   // memories, routines and recent jobs, which change between runs
    std::string self_url;
    bool resume = false;      // `session` already holds the earlier messages
    bool notes_new = true;    // the notes differ from the last run of this session
    bool quick = false;       // a fast answer matters more than a deep one
    double budget = 0;        // dollars, for tools that can enforce it; 0 means no limit
    fs::path folder, tmp;     // private to this job; `tmp` is emptied after each run
};

struct Launch {
    std::vector<std::string> argv, env;
    std::string input;
};

// Something the tool did, for the dashboard.
struct Heard {
    enum Kind { Started, Said, Tool, HelperStarted, HelperEnded, Trouble } kind;
    std::string text;   // the model, the words, or the activity
    std::string id;     // the session, or the helper this is about
    bool ok = true;
};

struct Outcome {
    bool ok = false, reported = false; // reported: its last word was a finished answer
    std::string text;                  // the answer, or what went wrong
    std::optional<double> cost_usd;    // nothing when the tool does not say
    bool worked = false;               // it may have spent something even if no session ever started
};

class Engine {
public:
    static std::unique_ptr<Engine> make(const Config& config, const std::string& name); // throws BadRequest

    virtual ~Engine() = default;
    virtual std::string new_session() const;
    virtual bool keeps_sessions() const { return true; }
    virtual Launch launch(const Task& task) = 0;
    virtual std::vector<Heard> hear(const std::string& line) = 0;
    virtual Outcome outcome(bool exited_well) const = 0;

protected:
    Engine(const Config& config, const EngineConfig& own) : config_(config), own_(own) {}
    const Config& config_;
    const EngineConfig own_;

    std::vector<std::string> program() const; // throws if it is not installed
    std::vector<std::string> environment(const Task& task, const std::vector<std::string>& drop, const std::vector<std::string>& keys) const;
    // Fred's own sandbox, for tools without a safe unattended mode: read most things, write only the job's folder.
    std::vector<std::string> sandboxed(const Task& task, const std::vector<fs::path>& writable) const;
};

// Name, whether it is installed, and how to get it.
json engine_list(const Config& config);
std::string find_program(const std::string& name);
const char* install_hint(const std::string& type);
