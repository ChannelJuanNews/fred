// Fred: owns every job and routine, their history on disk, and the Claude processes doing the work.
#pragma once
#include <chrono>
#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "engine.hpp"
#include "memory.hpp"
#include "process.hpp"
#include "util.hpp"

class Fred {
public:
    explicit Fred(Config config);

    // Jobs
    json delegate(const std::string& task, const std::string& from, const std::string& via,
                  const std::string& title, const std::string& cwd, const std::string& engine = "");
    // Naming another engine moves the job to it, history included.
    json reply(const std::string& id, const std::string& message, const std::string& from, const std::string& via, const std::string& engine = "");
    json cancel(const std::string& id);
    json job(const std::string& id);
    json wait(const std::string& id, double seconds);
    json list(size_t limit = 20);
    // Everything the dashboard shows. Blocks until something is newer than `since`.
    json state(std::optional<unsigned long long> since, const std::string& selected);

    int working(); // how many jobs are running
    json engines();
    bool confined(const std::string& engine) const { auto e = config_.engines.find(engine); return e == config_.engines.end() || e->second.type != "claude"; }
    json use_engine(const std::string& name); // for new jobs and conversation, from now on
    // Whether this is the secret a running job was given to reach its own tools.
    bool holds_key(const std::string& job_id, const std::string& key);

    // Routines: jobs Fred starts himself
    json create_routine(const std::string& title, const std::string& task, const std::string& when,
                        const std::string& cwd, const std::string& created_by, const std::string& engine = "");
    json routines();
    json pause_routine(const std::string& id, bool paused);
    json run_routine(const std::string& id);
    json remove_routine(const std::string& id);

    // Memory
    json remember(const std::string& name, const std::string& description, const std::string& content, const std::string& source);
    json recall(const std::string& name, const std::string& query);
    json forget(const std::string& name);

    // Shows the owner a macOS notification on behalf of a running job.
    json notify_owner(const std::string& job_id, const std::string& message);

    // Runs a command as root, if the owner types their password into the box macOS shows. Waits up to 45 seconds;
    // after that, ask for the result by its number.
    json run_as_admin(const std::string& job_id, const std::string& command, const std::string& reason);
    json admin_result(const std::string& job_id, int number);

    // Conversation with the owner, by voice or text: one ongoing job, renewed after a long silence.
    // Goes on with the conversation `id`, or a "new" one, or with neither the latest if it is recent
    json talk(const std::string& message, const std::string& via, const std::string& id = "", const std::string& engine = "");

    // Deletes a job or conversation and everything kept about it, stopping it first. What it made in real folders stays.
    json remove(const std::string& id, bool memories = false);

    // Texts to the owner, collected and sent by fred-texts.
    json text_owner(const std::string& job_id, const std::string& message);
    json next_text();
    json texting(); // whether it is set up, and any trouble fred-texts reported
    void set_texting(const std::string& reading, const std::string& sending);

    // Stops all work, marks it interrupted, and waits briefly for it to settle.
    void shutdown();

private:
    using Clock = std::chrono::steady_clock;
    using Lock = std::unique_lock<std::mutex>;

    // A job that currently holds one of the parallel slots.
    struct Run {
        pid_t pid = 0; // 0 before the process exists and after it is reaped
        bool interrupting = false, timed_out = false, killed = false;
        std::vector<std::pair<pid_t, long long>> family; // as it was when stopping began
        int notices = 0;
        bool refused = false; // the owner said no to running something as root
        std::optional<Clock::time_point> stopping_since;
    };

    // One request to do something as root. There is never more than one box on screen.
    struct AdminAsk {
        int number = 0, job = 0;
        std::string command, state = "waiting", output;
    };

    const Config config_;
    std::mutex mutex_; // guards everything below; methods marked (locked) expect it held
    std::condition_variable changed_, wake_;
    unsigned long long version_ = 0;
    std::map<int, json> jobs_; // by number, so F-7 is jobs_[7]
    std::string release_; // the version running, which can differ from the one on disk during an update
    int next_ = 1;                // the next number, so that a deleted job's is never used again
    json spent_ = json::array();  // by routine jobs that were deleted, as it still counts towards the daily limit
    std::map<int, std::deque<json>> events_;
    std::map<int, Run> runs_;
    std::map<int, std::string> keys_; // never written to disk, where a job could read another's
    std::string engine_; // the default one
    std::map<int, json> routines_;
    json outbox_ = json::array();
    std::time_t heard_from_texts_ = std::time(nullptr);
    std::deque<std::time_t> texted_; // when recent texts were queued
    AdminAsk admin_;
    std::string reading_trouble_, sending_trouble_;
    Memory memory_;
    bool stopping_ = false;

    void load_jobs();
    json purge(int n, Lock& lock); // lets go of the lock while files are removed
    void load_routines();

    json& find(const std::string& id);         // (locked)
    json& find_routine(const std::string& id); // (locked)
    json brief(const json& job) const;
    json enqueue(const std::string& task, const std::string& from, const std::string& via, const std::string& title,
                 const std::string& cwd, const std::string& routine = ""); // (locked)
    void touch();                                                          // (locked) wakes everyone watching
    void save(json& job);                                                  // (locked)
    void save_routine(const json& routine);                                // (locked)
    void event(json& job, const char* kind, const std::string& text, json extra = json::object()); // (locked)
    void schedule();                                                       // (locked) fills free slots from the queue
    void terminate(int n);                                                 // (locked)
    void absorb(json& job, const Heard& heard);                            // (locked)
    void sweep(int n) const;                                               // (locked) kills what outlived a stopped run
    void settle(json& job, const std::vector<size_t>& turns, const std::string& state, const std::string& text); // (locked)
    void stop_orphans(const std::vector<pid_t>& orphans) const;
    void finish(int n, const std::vector<size_t>& turns, const Outcome& outcome, std::optional<int> status); // (locked)

    std::string phone() const;
    bool queue_text(const std::string& text); // (locked)
    void save_outbox() const;                 // (locked)

    void ask_owner(AdminAsk ask, const std::string& prompt); // the thread that waits for the password box
    json admin_state(Lock& lock, int job, int number);

    void keep_time();       // the thread that starts routines
    void start_due();       // (locked)
    bool busy(const json& routine);     // (locked) its last job has not ended
    double allowance(const json& job) const; // the most one run may spend; 0 means no limit
    double routine_spend();             // (locked) over the last 24 hours

    void run(int n, std::vector<size_t> turns);
    int pump(int n, Child& child, const std::string& prompt, Engine& engine);
    std::string check_cwd(const std::string& cwd) const;
    std::string check_engine(const std::string& name) const;
    Task prepare(json& job, const std::vector<size_t>& turns, const Engine& engine); // (locked)
    std::string prompt(const json& job, const std::vector<size_t>& turns, bool with_replies) const;
    std::string persona(const json& job) const;
    std::string notes(const json& job, bool email); // (locked)
    fs::path folder(const json& job) const { return config_.data / "engines" / str(job, "id"); }
    void notify(const std::string& title, const std::string& message) const;
    fs::path stderr_path(int n) const { return config_.data / ("F-" + std::to_string(n) + ".stderr"); }
};
