#include "process.hpp"

#include <cerrno>
#include <csignal>
#include <cstring>
#include <stdexcept>

#include <fcntl.h>
#include <libproc.h>
#include <spawn.h>

extern char** environ;

namespace {
void check(int err, const std::string& what) {
    if (err) throw std::runtime_error(what + ": " + std::strerror(err));
}

struct Actions {
    posix_spawn_file_actions_t raw;
    Actions() { check(posix_spawn_file_actions_init(&raw), "spawn setup"); }
    ~Actions() { posix_spawn_file_actions_destroy(&raw); }
};

struct Attributes {
    posix_spawnattr_t raw;
    Attributes() { check(posix_spawnattr_init(&raw), "spawn setup"); }
    ~Attributes() { posix_spawnattr_destroy(&raw); }
};

std::vector<char*> pointers(const std::vector<std::string>& v) {
    std::vector<char*> out;
    for (const auto& s : v) out.push_back(const_cast<char*>(s.c_str()));
    out.push_back(nullptr);
    return out;
}

pid_t spawn(const std::vector<std::string>& argv, char* const* env, const std::string& cwd, Actions& actions, short group_flag) {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    check(posix_spawn_file_actions_addchdir_np(&actions.raw, cwd.c_str()), "spawn setup");
#pragma clang diagnostic pop
    Attributes attr;
    // The server blocks and ignores some signals. The child must start with a clean slate.
    sigset_t none, all;
    sigemptyset(&none);
    sigfillset(&all);
    check(posix_spawnattr_setsigmask(&attr.raw, &none), "spawn setup");
    check(posix_spawnattr_setsigdefault(&attr.raw, &all), "spawn setup");
    // CLOEXEC_DEFAULT: the child gets only the descriptors named in `actions`, never our sockets or other jobs' pipes.
    check(posix_spawnattr_setflags(&attr.raw, static_cast<short>(POSIX_SPAWN_CLOEXEC_DEFAULT | POSIX_SPAWN_SETSIGMASK |
                                                                 POSIX_SPAWN_SETSIGDEF | group_flag)), "spawn setup");
    pid_t pid = 0;
    auto args = pointers(argv);
    check(posix_spawnp(&pid, args[0], &actions.raw, &attr.raw, args.data(), env), "Cannot start " + argv[0]);
    return pid;
}

void make_pipe(Fd& read_end, Fd& write_end) {
    int p[2];
    if (pipe(p) != 0) check(errno, "pipe");
    read_end = Fd(p[0]);
    write_end = Fd(p[1]);
}
} // namespace

Child spawn_worker(const std::vector<std::string>& argv, const std::vector<std::string>& env,
                   const std::string& cwd, const std::string& stderr_path) {
    Fd in_read, in_write, out_read, out_write;
    make_pipe(in_read, in_write);
    make_pipe(out_read, out_write);
    Actions actions;
    check(posix_spawn_file_actions_adddup2(&actions.raw, in_read.get(), 0), "spawn setup");
    check(posix_spawn_file_actions_adddup2(&actions.raw, out_write.get(), 1), "spawn setup");
    check(posix_spawn_file_actions_addopen(&actions.raw, 2, stderr_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600), "spawn setup");
    auto envp = pointers(env);
    Child child;
    child.pid = spawn(argv, envp.data(), cwd, actions, POSIX_SPAWN_SETPGROUP);
    fcntl(in_write.get(), F_SETFL, O_NONBLOCK);
    fcntl(out_read.get(), F_SETFL, O_NONBLOCK);
    child.in = std::move(in_write);
    child.out = std::move(out_read);
    return child;
}

long long started_at(pid_t pid) {
    proc_bsdinfo info{};
    if (proc_pidinfo(pid, PROC_PIDTBSDINFO, 0, &info, sizeof info) != static_cast<int>(sizeof info)) return 0;
    return static_cast<long long>(info.pbi_start_tvsec) * 1'000'000 + static_cast<long long>(info.pbi_start_tvusec);
}

std::vector<std::pair<pid_t, long long>> family(pid_t pid) {
    std::vector<std::pair<pid_t, long long>> out = {{pid, started_at(pid)}};
    for (size_t i = 0; i < out.size() && out.size() < 500; ++i) {
        pid_t children[512];
        int count = proc_listchildpids(out[i].first, children, sizeof children);
        for (int k = 0; k < count && k < 512; ++k) out.emplace_back(children[k], started_at(children[k]));
    }
    return out;
}

pid_t spawn_daemon(const std::vector<std::string>& argv, const std::string& cwd, const std::string& log_path) {
    Actions actions;
    check(posix_spawn_file_actions_addopen(&actions.raw, 0, "/dev/null", O_RDONLY, 0), "spawn setup");
    check(posix_spawn_file_actions_addopen(&actions.raw, 1, log_path.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0600), "spawn setup");
    check(posix_spawn_file_actions_adddup2(&actions.raw, 1, 2), "spawn setup");
    return spawn(argv, environ, cwd, actions, POSIX_SPAWN_SETSID);
}
