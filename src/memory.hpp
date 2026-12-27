// Fred's long-term memory: one Markdown file per fact, which the owner can read and edit too.
#pragma once
#include <map>
#include <string>

#include "util.hpp"

// Not synchronized; Fred guards it with his own lock.
class Memory {
public:
    explicit Memory(fs::path dir);

    void reload(); // picks up files edited by hand
    void remember(const std::string& name, const std::string& description, const std::string& content, const std::string& source);
    json recall(const std::string& name) const;
    json search(const std::string& words) const; // every word must appear
    void forget(const std::string& name);
    json list() const;                            // newest first, without contents
    std::string index(size_t max_chars) const;    // the list as text for a prompt

private:
    struct Note {
        std::string description, source, updated_at, content;
    };
    fs::path dir_;
    std::map<std::string, Note> notes_;

    fs::path path(const std::string& name) const { return dir_ / (name + ".md"); }
    json brief(const std::string& name, const Note& n) const;
};
