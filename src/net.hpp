// The network of Freds: how the ones on the owner's other computers are found, trusted and talked to.
//
// Every Fred has a key pair. Two become acquainted when the owner reads a one-time code off one and types it into
// the other; from then on each knows the other's public key, and introduces the Freds it already knew. Everything
// they say is encrypted and authenticated between those keys, so the network in between needs no trust. Nothing
// listens until the owner has asked for a code or joined.
#pragma once
#include <array>
#include <condition_variable>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>

#include "util.hpp"

namespace httplib { class Server; }

class Net {
public:
    using Key = std::array<uint8_t, 32>;
    struct Request {
        json head;       // "kind" says what it is about
        std::string raw; // bytes that go with it, such as part of a file
        std::string from_id, from;
    };
    using Answer = std::function<json(const Request&)>; // what this Fred does when asked; may throw BadRequest

    explicit Net(const Config& config);
    ~Net();
    void start(Answer answer, std::function<int()> busy); // busy: how many jobs are running
    void stop();

    json status() const;
    const fs::path& folder() const { return folder_; } // holds the key
    bool has_others() const;
    json open_door();  // a new code, good for ten minutes and one use
    void close_door();
    json join(const std::string& code, const std::string& address); // without an address, looks around the local network
    json remove(const std::string& id);
    void leave();

    // Asks another Fred, by id or name, and returns his answer. Throws BadRequest if he cannot be reached or refuses.
    json ask(const std::string& who, json head, const std::string& raw = "");
    json send_file(const std::string& who, const fs::path& path);

private:
    struct Member {
        std::string id, name;
        int port = 0;
        long long joined = 0; // milliseconds; compared with removals, so the later of the two wins
        std::vector<std::string> hosts; // the one that worked last comes first
        long long seen = 0;
        int busy = 0;
        bool refused = false; // he answered, but no longer knows us
    };
    struct Bonjour;
    using Lock = std::unique_lock<std::mutex>;

    const Config& config_;
    fs::path folder_;
    std::string name_, id_;
    Key secret_{}, public_{};
    Answer answer_;
    std::function<int()> busy_;

    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::map<std::string, Member> members_;
    std::map<std::string, long long> removed_;
    std::map<std::string, long long> heard_; // requests already acted on, so a recorded one cannot be played back
    std::string code_;
    Key code_key_{};
    long long code_until_ = 0;
    int bad_codes_ = 0;
    long long joined_ = 0; // when this Fred last became part of a network
    bool stopping_ = false, listening_ = false;
    std::unique_ptr<httplib::Server> http_;
    std::unique_ptr<Bonjour> bonjour_;

    void load();
    void save() const; // (locked)
    void listen();     // (locked) opens the port and announces this Fred, once
    void keep_in_touch();
    json card(bool introductions) const; // (locked) what this Fred tells others about himself and them
    void merge(const json& card);        // (locked)
    void add(Member m);                  // (locked)
    void remember_host(const std::string& id, const std::string& host); // (locked)
    Member find(const std::string& who) const; // (locked)
    Key shared(const std::string& id) const;
    std::string receive(const std::string& body, const std::string& address); // empty means refused
    std::string receive_join(const std::string& body, const std::string& address);
    json receive_file(const Request& request);
    json greet(const Member& m);
};
