// New versions of Fred: finding one, checking that it is genuine, and putting it in place of this one.
//
// A release is a signed note and an archive, on a branch of the public repository. The note names the version, the
// archive and its checksum. The key that signs it never leaves the owner's Mac, so nobody else can publish an update.
#pragma once
#include "util.hpp"

struct Release {
    std::string version, file, sha256, macos; // macos: the oldest that can run it
};

std::string release_version(const Config& config); // of this copy
bool newer(const std::string& a, const std::string& b); // is version a later than b?
bool from_source(const Config& config); // built here by a developer, so there is nothing to download

json update_status(const Config& config);
void note_update(const Config& config, const json& changes); // merged into the status
bool auto_update(const Config& config);
void set_auto_update(const Config& config, bool on);

// These throw std::runtime_error, with a message for the owner.
Release latest_release(const Config& config);
fs::path fetch_release(const Config& config, const Release& release); // the unpacked folder
void put_in_place(const Config& config, const fs::path& from);        // keeps what it replaces
void put_back(const Config& config);
