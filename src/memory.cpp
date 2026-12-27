#include "memory.hpp"

#include <algorithm>
#include <sstream>

namespace {
constexpr size_t MAX_NOTES = 500, MAX_DESCRIPTION = 200, MAX_CONTENT = 20'000;

// Names become file names, so this check is also what keeps them inside the folder.
bool valid_name(const std::string& s) {
    return !s.empty() && s.size() <= 60 && s[0] != '-' &&
           std::all_of(s.begin(), s.end(), [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-'; });
}

std::string one_line(std::string s) {
    std::replace_if(s.begin(), s.end(), [](unsigned char c) { return c < 0x20; }, ' ');
    return strip(s);
}

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return c < 0x80 ? static_cast<char>(std::tolower(c)) : static_cast<char>(c); });
    return s;
}
} // namespace

Memory::Memory(fs::path dir) : dir_(std::move(dir)) {
    fs::create_directories(dir_);
    reload();
}

void Memory::reload() {
    std::map<std::string, Note> found;
    std::error_code err;
    for (const auto& entry : fs::directory_iterator(dir_, err)) {
        std::string name = lower(entry.path().stem().string()); // the disk ignores case, so Wifi.md is wifi
        if (entry.path().extension() != ".md" || !valid_name(name)) continue;
        auto text = read_file(entry.path());
        if (!text) continue;
        Note n;
        std::istringstream in(scrub(*text));
        std::string line;
        std::ostringstream body;
        bool header = std::getline(in, line) && line == "---";
        if (!header) body << line << '\n';
        while (std::getline(in, line)) {
            if (!header) body << line << '\n';
            else if (line == "---") header = false;
            else if (line.rfind("description: ", 0) == 0) n.description = line.substr(13);
            else if (line.rfind("source: ", 0) == 0) n.source = line.substr(8);
            else if (line.rfind("updated: ", 0) == 0) n.updated_at = line.substr(9);
        }
        n.content = strip(body.str());
        // A note the owner wrote by hand may have no header.
        if (n.description.empty()) n.description = clip(first_line(n.content), MAX_DESCRIPTION);
        found[name] = std::move(n);
    }
    if (!err) notes_ = std::move(found);
}

void Memory::remember(const std::string& name, const std::string& description, const std::string& content, const std::string& source) {
    if (!valid_name(name)) throw BadRequest("`name` must be 1 to 60 lowercase letters, digits or hyphens");
    Note n{one_line(scrub(description)), one_line(scrub(source)), now_iso(), strip(scrub(content))};
    if (n.description.empty()) throw BadRequest("`description` is required");
    if (n.content.empty()) throw BadRequest("`content` is required");
    if (clip(n.description, MAX_DESCRIPTION) != n.description) throw BadRequest("`description` must be 200 characters or fewer");
    if (n.content.size() > MAX_CONTENT) throw BadRequest("`content` is too long. Keep a memory to one fact, under 20,000 bytes");
    if (!notes_.count(name) && notes_.size() >= MAX_NOTES) throw BadRequest("Memory is full. Forget or merge something first");
    std::string text = "---\ndescription: " + n.description + "\nsource: " + n.source + "\nupdated: " + n.updated_at + "\n---\n\n" + n.content + "\n";
    if (!write_file(path(name), text)) throw BadRequest("The memory could not be saved to disk");
    notes_[name] = std::move(n);
}

json Memory::brief(const std::string& name, const Note& n) const {
    return {{"name", name}, {"description", n.description}, {"source", n.source}, {"updated_at", n.updated_at}};
}

json Memory::recall(const std::string& name) const {
    auto it = notes_.find(name);
    if (it == notes_.end()) throw BadRequest("No memory called \"" + name + "\"");
    json out = brief(name, it->second);
    out["content"] = it->second.content;
    return out;
}

json Memory::search(const std::string& words) const {
    std::istringstream in(lower(words));
    std::vector<std::string> wanted;
    for (std::string w; in >> w;) wanted.push_back(w);
    json out = json::array();
    if (wanted.empty()) return out;
    for (const auto& [name, n] : notes_) {
        std::string all = lower(name + "\n" + n.description + "\n" + n.content);
        if (std::all_of(wanted.begin(), wanted.end(), [&](const auto& w) { return all.find(w) != std::string::npos; }))
            out.push_back(brief(name, n));
    }
    return out;
}

void Memory::forget(const std::string& name) {
    if (!notes_.count(name)) throw BadRequest("No memory called \"" + name + "\"");
    std::error_code err;
    fs::remove(path(name), err);
    if (err) throw BadRequest("The memory could not be deleted: " + err.message());
    notes_.erase(name);
}

json Memory::list() const {
    std::vector<json> all;
    for (const auto& [name, n] : notes_) all.push_back(brief(name, n));
    std::stable_sort(all.begin(), all.end(), [](const json& a, const json& b) { return str(a, "updated_at") > str(b, "updated_at"); });
    return all;
}

std::string Memory::index(size_t max_chars) const {
    std::string out;
    size_t shown = 0;
    for (const json& n : list()) {
        std::string line = "- " + str(n, "name") + ": " + str(n, "description") + "\n";
        if (out.size() + line.size() > max_chars) break;
        out += line;
        ++shown;
    }
    if (notes_.empty()) return "- nothing yet\n";
    if (shown < notes_.size()) out += "- and " + std::to_string(notes_.size() - shown) + " older ones; search with recall\n";
    return out;
}
