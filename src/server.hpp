#pragma once
#include "util.hpp"

// Runs Fred in the foreground until SIGTERM or SIGINT. Returns the exit status.
int serve(const Config& config);
