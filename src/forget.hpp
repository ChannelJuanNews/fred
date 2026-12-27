// Removes what an AI tool keeps about a conversation: its transcript, its undo copies and its temporary files.
// Nothing here goes near the folder the work was done in.
#pragma once
#include "util.hpp"

struct Forgotten {
    int trashed = 0;                  // temporary folders moved to the Trash, because they held something worth a look
    std::vector<std::string> trouble; // what could not be removed, in words for the owner
};

// `engine` is a name from the configuration, `type` the tool it stood for at the time, `session` that tool's own id.
void forget_session(const Config& config, const std::string& engine, const std::string& type, const std::string& session, Forgotten& out);
