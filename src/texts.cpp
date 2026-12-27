// fred-texts: carries iMessages between the owner's phone and Fred.
//
// It is a separate program because reading Messages needs Full Disk Access, and macOS would pass that on to
// every job Fred runs. This one only looks at the one-to-one iMessage chat with the owner's number, and only
// ever sends to that number. It shares no code with Fred, so rebuilding him does not reset its permission.
//
// Usage: fred-texts PORT DATA_FOLDER
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <iostream>
#include <map>
#include <string>
#include <thread>

#include <httplib.h>
#include <nlohmann/json.hpp>
#include <spawn.h>
#include <sqlite3.h>
#include <sys/wait.h>

using json = nlohmann::json;
extern char** environ;

namespace {
const std::string MARK = "🟢 Fred: "; // starts every text Fred sends, so he never answers himself

std::string slurp(const std::string& path) {
    std::ifstream in(path);
    std::string s;
    in >> s;
    return s;
}

std::string env(const char* name, const std::string& otherwise) {
    const char* v = std::getenv(name);
    return v ? v : otherwise;
}

// Newer versions of macOS leave `text` empty and store an archived NSAttributedString. Its string follows
// the class name as: five bytes, a length (one byte, or 0x81 and two, or 0x82 and four), then UTF-8.
std::string archived_text(const std::string& blob) {
    size_t i = blob.find("NSString");
    if (i == std::string::npos) return "";
    i += 8 + 5;
    auto byte = [&](size_t k) { return k < blob.size() ? static_cast<size_t>(static_cast<unsigned char>(blob[k])) : 0; };
    size_t n = byte(i), width = n == 0x81 ? 2 : n == 0x82 ? 4 : 0;
    ++i;
    if (width) {
        n = 0;
        for (size_t k = 0; k < width; ++k) n |= byte(i + k) << (8 * k);
        i += width;
    }
    return i + n <= blob.size() ? blob.substr(i, n) : "";
}

std::string trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n\v\f"), b = s.find_last_not_of(" \t\r\n\v\f");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

class Texts {
public:
    Texts(int port, std::string data) : port_(port), data_(std::move(data)) {}
    ~Texts() { sqlite3_close(db_); }

    void run() {
        while (true) {
            phone_ = slurp(data_ + "/phone");
            if (!phone_.empty()) {
                send_waiting();
                receive();
                report();
            }
            std::this_thread::sleep_for(std::chrono::seconds(2));
        }
    }

private:
    int port_;
    std::string data_, phone_, reading_, sending_, reported_;
    sqlite3* db_ = nullptr;
    std::time_t reported_at_ = 0;
    struct Seen {
        std::time_t at;
        bool from_me;
    };
    std::map<std::string, Seen> recent_;

    json post(const std::string& path, const json& body, bool& ok, int* status = nullptr) {
        httplib::Client c("127.0.0.1", port_);
        c.set_connection_timeout(2);
        c.set_read_timeout(10);
        auto r = c.Post(path, body.dump(-1, ' ', false, json::error_handler_t::replace), "application/json");
        ok = r && r->status < 300;
        if (status) *status = r ? r->status : 0;
        return ok ? json::parse(r->body, nullptr, false) : json();
    }

    // Fred forgets a text as he hands it over: losing one beats sending it again and again.
    void send_waiting() {
        for (int i = 0; i < 5; ++i) {
            bool ok = false;
            json next = post("/api/texts/next", json::object(), ok);
            if (!ok || !next.is_object() || !next.contains("text") || !next["text"].is_string()) return;
            sending_ = send(MARK + next["text"].get<std::string>()) ? "" : "Messages would not send. Check that it is signed in, and that fred-texts may control it";
        }
    }

    bool send(const std::string& text) {
        std::string tool = env("FRED_OSASCRIPT", "/usr/bin/osascript");
        // The number and text are arguments, never script source.
        std::vector<std::string> args = {tool, "-e", "on run argv", "-e", "tell application \"Messages\"",
            "-e", "set a to 1st account whose service type = iMessage and enabled is true",
            "-e", "send (item 2 of argv) to participant (item 1 of argv) of a", "-e", "end tell", "-e", "end run", "--", phone_, text};
        std::vector<char*> argv;
        for (auto& a : args) argv.push_back(a.data());
        argv.push_back(nullptr);
        pid_t pid = 0;
        int status = 0;
        if (posix_spawn(&pid, tool.c_str(), nullptr, nullptr, argv.data(), environ) != 0) return false;
        waitpid(pid, &status, 0);
        return WIFEXITED(status) && WEXITSTATUS(status) == 0;
    }

    bool open() {
        if (db_) return true;
        std::string path = env("FRED_MESSAGES_DB", env("HOME", "") + "/Library/Messages/chat.db");
        if (sqlite3_open_v2(path.c_str(), &db_, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK &&
            sqlite3_exec(db_, "SELECT 1 FROM message LIMIT 1", nullptr, nullptr, nullptr) == SQLITE_OK) {
            sqlite3_busy_timeout(db_, 1000);
            return true;
        }
        sqlite3_close(db_);
        db_ = nullptr;
        return false;
    }

    long long newest() {
        long long id = -1;
        sqlite3_stmt* q = nullptr;
        if (sqlite3_prepare_v2(db_, "SELECT IFNULL(MAX(ROWID), 0) FROM message", -1, &q, nullptr) == SQLITE_OK && sqlite3_step(q) == SQLITE_ROW) id = sqlite3_column_int64(q, 0);
        sqlite3_finalize(q);
        return id;
    }

    void receive() {
        if (!open()) {
            reading_ = "fred-texts needs Full Disk Access to see your texts";
            return;
        }
        reading_ = "";
        std::string file = data_ + "/texts.last", saved = slurp(file);
        if (saved.empty()) { // first run: start from now, not from years of history
            if (long long id = newest(); id >= 0) std::ofstream(file) << id;
            return;
        }
        // Only iMessage: the sender of an ordinary SMS can be forged.
        const char* sql = "SELECT m.ROWID, m.text, m.attributedBody, m.date, m.is_from_me FROM message m JOIN chat_message_join j ON j.message_id = m.ROWID "
                          "JOIN chat c ON c.ROWID = j.chat_id WHERE m.ROWID > ? AND c.chat_identifier = ? AND c.style = 45 "
                          "AND m.service = 'iMessage' AND m.item_type = 0 AND m.associated_message_type = 0 ORDER BY m.ROWID LIMIT 20";
        sqlite3_stmt* q = nullptr;
        if (sqlite3_prepare_v2(db_, sql, -1, &q, nullptr) != SQLITE_OK) {
            reading_ = std::string("Messages has changed its format: ") + sqlite3_errmsg(db_);
            return;
        }
        sqlite3_bind_int64(q, 1, std::atoll(saved.c_str()));
        sqlite3_bind_text(q, 2, phone_.c_str(), -1, SQLITE_TRANSIENT);
        while (sqlite3_step(q) == SQLITE_ROW) {
            auto column = [&](int i) {
                const void* p = sqlite3_column_blob(q, i);
                return p ? std::string(static_cast<const char*>(p), static_cast<size_t>(sqlite3_column_bytes(q, i))) : std::string();
            };
            std::string text = trim(column(1));
            if (text.empty()) text = trim(archived_text(column(2)));
            const std::string attachment = "\xEF\xBF\xBC"; // stands in for a photo or file
            bool attached = false;
            for (size_t i; (i = text.find(attachment)) != std::string::npos; attached = true) text.erase(i, attachment.size());
            text = trim(text);
            if (text.empty() && attached) text = "[The owner sent an attachment, which you cannot see]";
            std::time_t now = std::time(nullptr);
            // iCloud can add old messages late, and an old request is not a new one. Dates count from 2001, in nanoseconds.
            bool old = now - (sqlite3_column_int64(q, 3) / 1'000'000'000 + 978307200) > 86400, from_me = sqlite3_column_int(q, 4) != 0;
            // Texting yourself can store a message twice, once as sent and once as received.
            auto twin = recent_.find(text);
            bool copy = twin != recent_.end() && now - twin->second.at < 20 && twin->second.from_me != from_me;
            if (copy) recent_.erase(twin);
            bool skip = old || copy || text.empty() || text.rfind(trim(MARK), 0) == 0;
            if (!skip) {
                bool ok = false;
                int status = 0;
                post("/api/texts", {{"message", text}}, ok, &status);
                if (!ok && status != 400) break; // Fred is away or busy; try this one again shortly
                if (!ok) std::cerr << "Fred refused a text, so it was skipped" << std::endl;
                recent_[text] = {now, from_me};
            }
            std::ofstream(file) << sqlite3_column_int64(q, 0);
        }
        sqlite3_finalize(q);
        std::erase_if(recent_, [](const auto& r) { return std::time(nullptr) - r.second.at > 60; });
    }

    void report() {
        std::string now = reading_ + "|" + sending_;
        if (now == reported_ && std::time(nullptr) - reported_at_ < 30) return;
        bool ok = false;
        post("/api/texts/status", {{"reading", reading_}, {"sending", sending_}}, ok);
        if (ok) reported_ = now, reported_at_ = std::time(nullptr);
    }
};
} // namespace

int main(int argc, char** argv) {
    if (argc != 3) return std::cerr << "Usage: fred-texts PORT DATA_FOLDER" << std::endl, 2;
    Texts(std::atoi(argv[1]), argv[2]).run();
}
