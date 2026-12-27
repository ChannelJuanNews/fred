// Stands in for the claude command in tests. The prompt says how to behave.
#include <csignal>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <sstream>
#include <iterator>
#include <string>
#include <vector>

#include <fcntl.h>
#include <unistd.h>

#include <nlohmann/json.hpp>
using json = nlohmann::ordered_json;

static void say(const json& j) { std::cout << j.dump() << std::endl; }

int main(int argc, char** argv) {
    std::vector<std::string> args(argv + 1, argv + argc);
    auto option = [&](const std::string& name) {
        for (size_t i = 0; i + 1 < args.size(); ++i)
            if (args[i] == name) return args[i + 1];
        return std::string();
    };
    std::string prompt{std::istreambuf_iterator<char>(std::cin), {}};
    auto asked = [&](const char* word) { return prompt.find(word) != std::string::npos; };
    if (const char* job = getenv("FRED_JOB")) std::ofstream(std::string("mcp-") + job) << std::ifstream(option("--mcp-config")).rdbuf(); // so tests can use the job's own tools
    if (asked("DIE_EARLY")) {
        std::cerr << "fake stderr detail" << std::endl;
        return 3;
    }
    if (asked("DIE_ONCE") && access("died", F_OK) != 0) {
        close(open("died", O_CREAT | O_WRONLY, 0600));
        std::cerr << "Not logged in" << std::endl;
        return 1;
    }
    say({{"type", "system"}, {"subtype", "init"}, {"model", "fake"}, {"session_id", "x"}});
    if (asked("STUBBORN")) signal(SIGTERM, SIG_IGN);
    if (asked("SLOW") || asked("STUBBORN")) sleep(60);
    if (asked("BRIEFLY")) usleep(1200 * 1000);
    if (asked("LEAVE_BACKGROUND") && fork() == 0) { // keeps stdout open after its parent has gone
        sleep(20);
        _exit(0);
    }
    if (asked("ODD_OUTPUT")) {
        std::cout << "not json\n[1,2]\n{\"type\":\"assistant\",\"message\":{\"content\":\"text\"}}\n{\"type\":\"user\",\"message\":7}\n"
                  << "{\"type\":\"assistant\",\"message\":{\"content\":[{\"type\":\"text\",\"text\":\"bad \xff byte\"},4,{\"type\":\"tool_use\"}]}}" << std::endl;
        say({{"type", "assistant"}, {"message", {{"content", json::array({{{"type", "text"}, {"text", std::string(3'000'000, 'x')}}})}}}});
    }
    if (asked("HELPER")) {
        say({{"type", "assistant"}, {"message", {{"content", json::array({{{"type", "tool_use"}, {"id", "t1"}, {"name", "Agent"}, {"input", {{"description", "Look things up"}}}}})}}}});
        say({{"type", "assistant"}, {"parent_tool_use_id", "t1"}, {"message", {{"content", json::array({{{"type", "tool_use"}, {"id", "t2"}, {"name", "Read"}, {"input", {{"file_path", "/a/b.txt"}}}}})}}}});
        say({{"type", "user"}, {"message", {{"content", json::array({{{"type", "tool_result"}, {"tool_use_id", "t1"}, {"content", "ok"}}})}}}});
    }
    json env = json::array();
    for (const char* name : {"CLAUDECODE", "CLAUDE_CODE_SESSION_ID", "CLAUDE_CONFIG_DIR", "FRED_JOB", "FRED_DATA"})
        if (getenv(name)) env.push_back(std::string(name) + "=" + getenv(name));
    int open_files = 0;
    for (int fd = 3; fd < 256; ++fd) open_files += fcntl(fd, 1) != -1; // 1 is F_GETFD
    json result = {{"resumed", !option("--resume").empty()}, {"budget", option("--max-budget-usd")}, {"system", option("--append-system-prompt")},
                   {"session", option("--session-id")}, {"blocked", option("--disallowedTools")}, {"mcp", (std::stringstream() << std::ifstream(option("--mcp-config")).rdbuf()).str()}, {"env", env}, {"open_files", open_files},
                   {"prompt_size", prompt.size()}, {"prompt", prompt.substr(0, 2000)}};
    say({{"type", "result"}, {"subtype", "success"}, {"is_error", asked("REPORT_ERROR")}, {"result", result.dump()}, {"total_cost_usd", 0.25}});
    if (asked("LINGER")) sleep(30);
}
