// The tools Claude sessions see, spoken as MCP over plain HTTP.
#pragma once
#include <optional>
#include <string>

#include "fred.hpp"
#include "net.hpp"

class Mcp {
public:
    Mcp(Fred& fred, Net& net) : fred_(fred), net_(net) {}

    // With no job, these are the tools other sessions use to hand Fred work. With a job id, they are
    // the tools Fred himself has while working on that job. Returns nothing for notifications.
    std::optional<json> handle(const json& msg, const std::string& job = "");

private:
    Fred& fred_;
    Net& net_;
    json call(const std::string& name, const json& args, const std::string& job);
    json for_others(const std::string& name, const json& args);
    json with_others(const std::string& name, const json& args, const json& job);
    json for_himself(const std::string& name, const json& args, const std::string& job);
};
