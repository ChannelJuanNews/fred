// Starting child processes safely from a multithreaded program.
#pragma once
#include <string>
#include <utility>
#include <vector>

#include <sys/types.h>
#include <unistd.h>

// Owns one file descriptor.
class Fd {
public:
    Fd() = default;
    explicit Fd(int fd) : fd_(fd) {}
    Fd(Fd&& o) noexcept : fd_(std::exchange(o.fd_, -1)) {}
    Fd& operator=(Fd&& o) noexcept {
        if (this != &o) {
            close();
            fd_ = std::exchange(o.fd_, -1);
        }
        return *this;
    }
    ~Fd() { close(); }
    void close() {
        if (fd_ >= 0) ::close(fd_);
        fd_ = -1;
    }
    int get() const { return fd_; }
    bool open() const { return fd_ >= 0; }

private:
    int fd_ = -1;
};

struct Child {
    pid_t pid = 0;
    Fd in, out; // our non-blocking ends of its stdin and stdout
};

// Runs argv in its own process group. Throws std::runtime_error if it cannot start.
Child spawn_worker(const std::vector<std::string>& argv, const std::vector<std::string>& env,
                   const std::string& cwd, const std::string& stderr_path);

// When a process started, in microseconds, or 0 if it is gone. With the pid, this identifies a process for good.
long long started_at(pid_t pid);

// A process and everything under it, each with its start time. Tools often give their shell commands a group of
// their own, which signalling the tool's group does not reach.
std::vector<std::pair<pid_t, long long>> family(pid_t pid);

// Runs argv in its own session with output appended to a log file. Returns its pid.
pid_t spawn_daemon(const std::vector<std::string>& argv, const std::string& cwd, const std::string& log_path);
