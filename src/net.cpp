#include "net.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <thread>

#include <dns_sd.h>
#include <httplib.h>
#include <sys/socket.h>
extern "C" {
#include <monocypher.h>
}

namespace {
using namespace std::chrono_literals;

constexpr size_t NONCE = 24, MAC = 16, KEY = 32, PIECE = 8 * 1024 * 1024;
constexpr uint64_t LARGEST_FILE = 2'000'000'000;
constexpr long long CODE_LASTS = 10 * 60 * 1000, CLOCKS_AGREE = 5 * 60 * 1000, ONLINE = 45 * 1000;
const char* const LETTERS = "0123456789ABCDEFGHJKMNPQRSTVWXYZ"; // no I, L, O or U

long long now_ms() { return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count(); }
const uint8_t* bytes(const std::string& s) { return reinterpret_cast<const uint8_t*>(s.data()); }
uint8_t* bytes(std::string& s) { return reinterpret_cast<uint8_t*>(s.data()); }
std::string text(const Net::Key& k) { return {reinterpret_cast<const char*>(k.data()), k.size()}; }

std::string random_bytes(size_t n) {
    std::string s(n, '\0');
    arc4random_buf(s.data(), n);
    return s;
}

std::string hex(const std::string& s) {
    std::string out;
    for (unsigned char c : s) out += "0123456789abcdef"[c >> 4], out += "0123456789abcdef"[c & 15];
    return out;
}

bool is_id(const std::string& s) { return s.size() == 2 * KEY && s.find_first_not_of("0123456789abcdef") == std::string::npos; }

std::string unhex(const std::string& s) {
    std::string out;
    for (size_t i = 0; i + 1 < s.size(); i += 2) out += static_cast<char>(std::stoi(s.substr(i, 2), nullptr, 16));
    return out;
}

// Nonce, tag, then the hidden text. `about` is not hidden, but opening fails unless it is the same on both sides.
std::string seal(const Net::Key& key, const std::string& about, const std::string& plain) {
    std::string out = random_bytes(NONCE) + std::string(MAC + plain.size(), '\0');
    crypto_aead_lock(bytes(out) + NONCE + MAC, bytes(out) + NONCE, key.data(), bytes(out), bytes(about), about.size(), bytes(plain), plain.size());
    return out;
}

std::optional<std::string> unseal(const Net::Key& key, const std::string& about, const std::string& box) {
    if (box.size() < NONCE + MAC) return std::nullopt;
    std::string out(box.size() - NONCE - MAC, '\0');
    if (crypto_aead_unlock(bytes(out), bytes(box) + NONCE, key.data(), bytes(box), bytes(about), about.size(), bytes(box) + NONCE + MAC, out.size()) != 0) return std::nullopt;
    return out;
}

// A JSON line, then any raw bytes
std::string pack(const json& head, const std::string& raw = "") { return dump(head) + "\n" + raw; }
json unpack(const std::string& plain, std::string* raw = nullptr) {
    size_t end = plain.find('\n');
    if (end == std::string::npos) return json();
    if (raw) *raw = plain.substr(end + 1);
    auto shallow = [](int depth, json::parse_event_t, json&) { return depth <= 64; };
    return json::parse(plain.begin(), plain.begin() + static_cast<long>(end), shallow, false);
}

std::string tidy_code(const std::string& typed) {
    std::string out;
    for (unsigned char c : typed) {
        c = static_cast<unsigned char>(std::toupper(c));
        if (c == 'O') c = '0';
        if (c == 'I' || c == 'L') c = '1';
        if (std::strchr(LETTERS, c) && c) out += static_cast<char>(c);
    }
    return out;
}

// Slow on purpose, so a recorded pairing cannot be used to work out the code.
Net::Key key_from_code(const std::string& code) {
    const std::string salt = "fred network pairing 1";
    std::vector<uint8_t> work(65536ull * 1024);
    Net::Key key;
    crypto_argon2_config how = {CRYPTO_ARGON2_ID, 65536, 3, 1};
    crypto_argon2_inputs what = {bytes(code), bytes(salt), static_cast<uint32_t>(code.size()), static_cast<uint32_t>(salt.size())};
    crypto_argon2(key.data(), KEY, work.data(), how, what, crypto_argon2_no_extras);
    return key;
}

std::string computer_name() {
    std::string out;
    if (FILE* p = popen("/usr/sbin/scutil --get ComputerName 2>/dev/null", "r")) {
        char buf[256];
        while (std::fgets(buf, sizeof buf, p)) out += buf;
        pclose(p);
    }
    out = clip(first_line(scrub(strip(out))), 40);
    return out.empty() ? "Mac" : out;
}

// "host", "host:port" or a bare IPv6 address
std::pair<std::string, int> split_address(const std::string& s, int otherwise) {
    size_t colon = s.rfind(':');
    if (colon == std::string::npos || s.find(':') != colon) return {s, otherwise};
    int port = std::atoi(s.c_str() + colon + 1);
    return {s.substr(0, colon), port > 0 && port < 65536 ? port : otherwise};
}

std::string post(const std::string& host, int port, const std::string& body, bool& reached, int& status, int patience = 45) {
    httplib::Client c(host, port);
    c.set_connection_timeout(3);
    c.set_read_timeout(patience);
    c.set_write_timeout(20);
    auto r = c.Post("/fred", body, "application/octet-stream");
    reached = r || (r.error() != httplib::Error::Connection && r.error() != httplib::Error::ConnectionTimeout);
    status = r ? r->status : 0;
    return r && r->status == 200 ? r->body : "";
}
} // namespace

// ---------------------------------------------------------------- finding each other

// Announces this Fred with Bonjour and keeps a list of the others on the local network. What it finds is only a
// hint about where to knock: who is really there is settled by the keys.
struct Net::Bonjour {
    struct Found {
        std::string host, id;
        int port = 0;
    };
    struct Look {
        Bonjour* owner;
        std::string name;
        DNSServiceRef ref = nullptr;
    };
    std::mutex mutex;
    std::map<std::string, Found> found;
    std::map<std::string, std::unique_ptr<Look>> looks;
    dispatch_queue_t queue = dispatch_queue_create("fred.bonjour", nullptr);
    DNSServiceRef announce = nullptr, browse = nullptr;

    Bonjour(const std::string& name, const std::string& id, int port) {
        TXTRecordRef txt;
        TXTRecordCreate(&txt, 0, nullptr);
        TXTRecordSetValue(&txt, "id", 16, id.data()); // enough to recognise, and not a secret
        if (DNSServiceRegister(&announce, 0, 0, name.c_str(), "_fred._tcp", nullptr, nullptr, htons(static_cast<uint16_t>(port)), TXTRecordGetLength(&txt), TXTRecordGetBytesPtr(&txt),
                               [](DNSServiceRef, DNSServiceFlags, DNSServiceErrorType, const char*, const char*, const char*, void*) {}, nullptr) == kDNSServiceErr_NoError)
            DNSServiceSetDispatchQueue(announce, queue);
        TXTRecordDeallocate(&txt);
        if (DNSServiceBrowse(&browse, 0, 0, "_fred._tcp", nullptr, &Bonjour::browsed, this) == kDNSServiceErr_NoError) DNSServiceSetDispatchQueue(browse, queue);
    }

    static void browsed(DNSServiceRef, DNSServiceFlags flags, uint32_t interface, DNSServiceErrorType error, const char* name, const char* type, const char* domain, void* self) {
        if (error) return;
        auto* b = static_cast<Bonjour*>(self);
        std::string key = std::string(name) + "/" + std::to_string(interface);
        if (!(flags & kDNSServiceFlagsAdd)) {
            if (auto it = b->looks.find(key); it != b->looks.end()) {
                if (it->second->ref) DNSServiceRefDeallocate(it->second->ref);
                b->looks.erase(it);
            }
            std::lock_guard lock(b->mutex);
            b->found.erase(key);
            return;
        }
        if (b->looks.count(key) || b->looks.size() > 200) return;
        auto look = std::make_unique<Look>(Look{b, key});
        if (DNSServiceResolve(&look->ref, 0, interface, name, type, domain, &Bonjour::resolved, look.get()) == kDNSServiceErr_NoError) DNSServiceSetDispatchQueue(look->ref, b->queue);
        b->looks[key] = std::move(look);
    }

    static void resolved(DNSServiceRef, DNSServiceFlags, uint32_t, DNSServiceErrorType error, const char*, const char* host, uint16_t port, uint16_t length, const unsigned char* txt, void* context) {
        if (error) return;
        auto* look = static_cast<Look*>(context);
        uint8_t size = 0;
        const void* id = TXTRecordGetValuePtr(length, txt, "id", &size);
        std::lock_guard lock(look->owner->mutex);
        look->owner->found[look->name] = {host, id ? std::string(static_cast<const char*>(id), size) : "", ntohs(port)};
    }

    std::vector<Found> list() {
        std::lock_guard lock(mutex);
        std::vector<Found> out;
        for (const auto& [name, f] : found) out.push_back(f);
        return out;
    }
};

// ---------------------------------------------------------------- who is who

Net::Net(const Config& config) : config_(config), folder_(config.data / "network"), name_(config.network_name.empty() ? computer_name() : config.network_name) {
    load();
}

Net::~Net() = default;

void Net::load() {
    fs::create_directories(folder_);
    fs::permissions(folder_, fs::perms::owner_all);
    std::string saved = strip(read_file(folder_ / "identity").value_or(""));
    if (!is_id(saved)) {
        if (fs::exists(folder_ / "identity")) throw std::runtime_error((folder_ / "identity").string() + " is damaged. Remove it to start a new network");
        saved = hex(random_bytes(KEY));
        if (!write_file(folder_ / "identity", saved)) throw std::runtime_error("Could not save this Fred's network identity");
        fs::permissions(folder_ / "identity", fs::perms::owner_read | fs::perms::owner_write);
    }
    std::string raw = unhex(saved);
    std::copy(raw.begin(), raw.end(), reinterpret_cast<char*>(secret_.data()));
    crypto_x25519_public_key(public_.data(), secret_.data());
    id_ = hex(text(public_));
    json saved_card = json::parse(read_file(folder_ / "members.json").value_or("{}"), nullptr, false);
    joined_ = at(saved_card, "joined").is_number_integer() ? saved_card["joined"].get<long long>() : 0;
    merge(saved_card);
    std::istringstream lines(read_file(folder_ / "heard").value_or(""));
    long long at = 0;
    for (std::string nonce; lines >> at >> nonce;)
        if (at > now_ms() - 2 * CLOCKS_AGREE) heard_[nonce] = at;
}

json Net::card(bool introductions) const {
    json out = {{"v", 1}, {"id", id_}, {"name", name_}, {"port", config_.network_port()}, {"busy", busy_ ? busy_() : 0}};
    if (!introductions) return out;
    out["members"] = json::array();
    for (const auto& [id, m] : members_) out["members"].push_back({{"id", id}, {"name", m.name}, {"port", m.port}, {"joined", m.joined}, {"hosts", m.hosts}});
    out["removed"] = removed_;
    return out;
}

void Net::save() const {
    json out = card(true);
    out.erase("busy");
    out["joined"] = joined_;
    write_file(folder_ / "members.json", dump(out, 2));
    fs::permissions(folder_ / "members.json", fs::perms::owner_read | fs::perms::owner_write);
}

void Net::add(Member m) {
    if (!is_id(m.id) || m.id == id_ || m.port <= 0 || m.port > 65535) return;
    if (auto gone = removed_.find(m.id); gone != removed_.end() && gone->second >= m.joined) return;
    if (!members_.count(m.id) && members_.size() >= 50) return;
    m.name = clip(first_line(scrub(m.name)), 40);
    if (m.name.empty()) m.name = "Fred";
    std::string plain = m.name;
    for (int i = 2; m.name == name_ || std::any_of(members_.begin(), members_.end(), [&](const auto& o) { return o.first != m.id && o.second.name == m.name; }); ++i) m.name = plain + " " + std::to_string(i);
    Member& own = members_[m.id];
    own.id = m.id, own.name = m.name, own.port = m.port, own.joined = std::max(own.joined, m.joined);
    for (const auto& h : m.hosts)
        if (own.hosts.size() < 6 && std::find(own.hosts.begin(), own.hosts.end(), h) == own.hosts.end()) own.hosts.push_back(h);
}

void Net::merge(const json& card) {
    if (at(card, "removed").is_object())
        for (const auto& [id, when] : card["removed"].items()) {
            if (!is_id(id) || !when.is_number_integer() || when.get<long long>() > now_ms() + CLOCKS_AGREE) continue;
            long long t = when.get<long long>();
            if (id == id_) continue; // handled by whoever was told
            if (removed_.size() < 500 || removed_.count(id)) removed_[id] = std::max(removed_[id], t);
            if (auto it = members_.find(id); it != members_.end() && it->second.joined <= t) members_.erase(it);
        }
    if (at(card, "members").is_array())
        for (const json& j : card["members"]) {
            Member m;
            m.id = str(j, "id"), m.name = str(j, "name");
            m.port = at(j, "port").is_number_integer() ? j["port"].get<int>() : 0;
            m.joined = at(j, "joined").is_number_integer() ? std::min(j["joined"].get<long long>(), now_ms() + CLOCKS_AGREE) : 0;
            if (at(j, "hosts").is_array())
                for (const json& h : j["hosts"])
                    if (h.is_string() && h.get<std::string>().size() < 200) m.hosts.push_back(h);
            add(m);
        }
}

void Net::remember_host(const std::string& id, const std::string& host) {
    auto it = members_.find(id);
    if (it == members_.end() || host.empty()) return;
    auto& hosts = it->second.hosts;
    if (!hosts.empty() && hosts.front() == host) return;
    std::erase(hosts, host);
    hosts.insert(hosts.begin(), host);
    if (hosts.size() > 6) hosts.resize(6);
}

Net::Member Net::find(const std::string& who) const {
    if (auto it = members_.find(who); it != members_.end()) return it->second;
    auto same = [](const std::string& a, const std::string& b) { return a.size() == b.size() && strncasecmp(a.c_str(), b.c_str(), a.size()) == 0; };
    std::string names;
    for (const auto& [id, m] : members_) {
        if (same(m.name, who)) return m;
        names += (names.empty() ? "" : ", ") + m.name;
    }
    throw BadRequest("There is no Fred called \"" + clip(who, 40) + "\" on your network. " + (names.empty() ? "There are no others yet" : "There is: " + names));
}

Net::Key Net::shared(const std::string& id) const {
    std::string theirs = unhex(id), mine = text(public_);
    Key raw, key;
    crypto_x25519(raw.data(), secret_.data(), bytes(theirs));
    if (raw == Key{}) throw BadRequest("That is not a usable key");
    std::string about = "fred network 1" + std::min(mine, theirs) + std::max(mine, theirs);
    crypto_blake2b_keyed(key.data(), KEY, raw.data(), KEY, bytes(about), about.size());
    crypto_wipe(raw.data(), KEY);
    return key;
}

json Net::status() const {
    Lock lock(mutex_);
    json out = {{"id", id_}, {"name", name_}, {"on", listening_}, {"port", config_.network_port()}, {"freds", json::array()}};
    for (const auto& [id, m] : members_)
        out["freds"].push_back({{"id", id}, {"name", m.name}, {"online", now_ms() - m.seen < ONLINE}, {"busy", m.busy}, {"refused", m.refused}, {"address", m.hosts.empty() ? "" : m.hosts.front()}});
    if (!code_.empty() && now_ms() < code_until_) out["code"] = code_, out["code_until"] = code_until_;
    return out;
}

bool Net::has_others() const {
    Lock lock(mutex_);
    return !members_.empty();
}

// ---------------------------------------------------------------- listening

void Net::start(Answer answer, std::function<int()> busy) {
    Lock lock(mutex_);
    answer_ = std::move(answer), busy_ = std::move(busy);
    std::thread(&Net::keep_in_touch, this).detach();
    if (members_.empty()) return;
    try {
        listen();
    } catch (const std::exception& e) { // Fred is still useful on his own
        std::cerr << now_iso() << " The network of Freds is off: " << e.what() << std::endl;
    }
}

void Net::stop() {
    Lock lock(mutex_);
    stopping_ = true;
    wake_.notify_all();
    if (http_) http_->stop();
}

void Net::listen() {
    if (listening_) return;
    auto http = std::make_unique<httplib::Server>();
    http->set_socket_options([](socket_t s) {
        int yes = 1;
        setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);
    });
    http->new_task_queue = [] { return new httplib::ThreadPool(24); };
    http->set_payload_max_length(PIECE + 64 * 1024);
    http->set_read_timeout(20);
    http->set_keep_alive_max_count(1);
    // The one door. Strangers get the same bare refusal whatever they send.
    http->Post("/fred", [this](const httplib::Request& req, httplib::Response& res) {
        std::string out;
        try {
            out = !req.body.empty() && req.body[0] == 'J' ? receive_join(req.body, req.remote_addr) : receive(req.body, req.remote_addr);
        } catch (const std::exception& e) {
            std::cerr << now_iso() << " network: " << e.what() << std::endl;
        }
        if (out.empty()) res.status = 403;
        else res.set_content(out, "application/octet-stream");
    });
    if (!http->bind_to_port(config_.network_address, config_.network_port())) throw BadRequest("Port " + std::to_string(config_.network_port()) + " is in use, so other Freds cannot reach this one");
    http_ = std::move(http);
    std::thread([this] { http_->listen_after_bind(); }).detach();
    if (config_.network_address.rfind("127.", 0) != 0 && config_.network_address != "::1") bonjour_ = std::make_unique<Bonjour>(name_, id_, config_.network_port());
    listening_ = true;
}

std::string Net::receive(const std::string& body, const std::string& address) {
    if (body.size() < 1 + KEY + NONCE + MAC || body[0] != 'M') return "";
    std::string sender = body.substr(1, KEY), id = hex(sender), box = body.substr(1 + KEY), nonce = hex(box.substr(0, NONCE));
    {
        Lock lock(mutex_);
        if (stopping_ || !members_.count(id)) return "";
    }
    Key key = shared(id);
    auto plain = unseal(key, "ask" + sender + text(public_), box);
    if (!plain) return "";
    Request request;
    request.head = unpack(*plain, &request.raw);
    request.from_id = id;
    std::string kind = str(request.head, "kind");
    json reply;
    try {
        long long sent = at(request.head, "at").is_number_integer() ? request.head["at"].get<long long>() : 0;
        if (std::abs(now_ms() - sent) > CLOCKS_AGREE) throw BadRequest("The clocks of these two Macs are more than five minutes apart. Set both to the right time");
        {
            Lock lock(mutex_);
            auto it = members_.find(id);
            if (it == members_.end()) return "";
            std::erase_if(heard_, [](const auto& h) { return h.second < now_ms() - 2 * CLOCKS_AGREE; });
            if (!heard_.emplace(nonce, now_ms()).second) return "";
            if (kind != "hello") { // a greeting does no harm if it is repeated after a restart
                std::string lines;
                for (const auto& [n, t] : heard_) lines += std::to_string(t) + " " + n + "\n";
                write_file(folder_ / "heard", lines);
            }
            it->second.seen = now_ms(), it->second.refused = false;
            remember_host(id, address);
            request.from = it->second.name;
        }
        if (kind == "goodbye") {
            Lock lock(mutex_);
            merge(at(request.head, "card"));
            save();
            reply = {{"ok", true}};
        } else if (kind == "hello") {
            Lock lock(mutex_);
            const json& card_ = at(request.head, "card");
            if (const json& gone = at(at(card_, "removed"), id_.c_str()); gone.is_number_integer() && gone.get<long long>() > joined_) {
                // The owner removed this Fred from the network, using another one
                members_.clear();
                save();
                return "";
            }
            size_t before = members_.size();
            auto it = members_.find(id);
            if (it == members_.end()) return "";
            if (at(card_, "busy").is_number_integer()) it->second.busy = card_["busy"];
            merge(card_);
            if (members_.size() != before) std::cerr << now_iso() << " The network now has " << members_.size() + 1 << " Freds" << std::endl;
            save();
            reply = card(true);
        } else if (kind == "file") {
            reply = receive_file(request);
        } else {
            reply = answer_(request);
        }
    } catch (const BadRequest& e) {
        reply = {{"error", e.what()}};
    }
    return seal(key, "answer" + nonce, pack(reply));
}

json Net::receive_file(const Request& request) {
    // Only the last part of the name is used, so it cannot point outside the inbox
    std::string name = fs::path(scrub(str(request.head, "name"))).filename().string(), id = str(request.head, "transfer");
    std::erase(name, '/');
    while (!name.empty() && name[0] == '.') name.erase(0, 1);
    if (name.empty() || name.size() > 200) throw BadRequest("The file needs an ordinary name");
    if (id.size() != 32 || id.find_first_not_of("0123456789abcdef") != std::string::npos) throw BadRequest("Bad transfer");
    const json& offset = at(request.head, "offset");
    uint64_t start = offset.is_number_unsigned() ? offset.get<uint64_t>() : 0;
    std::string from = request.from;
    std::replace(from.begin(), from.end(), '/', '-');
    while (!from.empty() && from[0] == '.') from.erase(0, 1);
    fs::path folder = config_.data / "inbox" / (from.empty() ? "Fred" : from), part = folder / ("." + id + ".part");
    std::error_code err;
    fs::create_directories(folder, err);
    if (start > LARGEST_FILE || (start ? fs::file_size(part, err) : 0) != start) throw BadRequest("Part of the file went missing. Send it again");
    std::ofstream out(part, std::ios::binary | (start ? std::ios::app : std::ios::trunc));
    out << request.raw;
    out.close();
    if (!out) {
        fs::remove(part, err);
        throw BadRequest("The file could not be saved there. The disk may be full");
    }
    if (!truthy(request.head, "last")) return {{"ok", true}};
    fs::path stem = fs::path(name).stem(), extension = fs::path(name).extension(), to = folder / name;
    for (int i = 2; fs::exists(to); ++i) to = folder / (stem.string() + " " + std::to_string(i) + extension.string());
    fs::rename(part, to, err);
    if (err) throw BadRequest("The file could not be saved there");
    return {{"path", to.string()}};
}

// ---------------------------------------------------------------- asking

json Net::ask(const std::string& who, json head, const std::string& raw) {
    Member m;
    Bonjour* around = nullptr;
    {
        Lock lock(mutex_);
        m = find(who);
        around = bonjour_.get(); // never goes away once made
    }
    head["at"] = now_ms();
    Key key = shared(m.id);
    // Where Bonjour last saw him comes first after whatever worked last time
    std::vector<std::pair<std::string, int>> places;
    for (const auto& h : m.hosts) places.push_back(split_address(h, m.port));
    if (around)
        for (const auto& f : around->list())
            if (f.id == m.id.substr(0, 16)) places.insert(places.begin() + std::min<long>(1, static_cast<long>(places.size())), {f.host, f.port});
    for (const auto& [host, port] : places) {
        std::string body = "M" + text(public_) + seal(key, "ask" + text(public_) + unhex(m.id), pack(head, raw));
        bool reached = false;
        int status = 0;
        std::string answer = post(host, port, body, reached, status);
        if (!reached) continue;
        auto plain = answer.empty() ? std::nullopt : unseal(key, "answer" + hex(body.substr(1 + KEY, NONCE)), answer);
        if (!plain) {
            // Another machine may now have this address, so only a refusal from every place counts
            if (status == 0) throw BadRequest(m.name + " stopped answering partway. It may or may not have worked, so check before trying again");
            Lock lock(mutex_);
            if (auto it = members_.find(m.id); it != members_.end() && status == 403) it->second.refused = true;
            continue;
        }
        json out = unpack(*plain);
        {
            Lock lock(mutex_);
            if (auto it = members_.find(m.id); it != members_.end()) {
                it->second.seen = now_ms(), it->second.refused = false;
                remember_host(m.id, port == m.port ? host : host + ":" + std::to_string(port));
            }
        }
        if (at(out, "error").is_string() && !out.contains("status")) throw BadRequest(m.name + ": " + str(out, "error"));
        return out;
    }
    Lock lock(mutex_);
    auto it = members_.find(m.id);
    if (it != members_.end()) it->second.seen = 0;
    if (it != members_.end() && it->second.refused) throw BadRequest(m.name + " no longer has this Mac on its network. Remove it here and add it again");
    throw BadRequest(m.name + " is not answering. That Mac may be asleep, off or on another network");
}

json Net::send_file(const std::string& who, const fs::path& path) {
    std::error_code err;
    if (!fs::is_regular_file(path, err)) throw BadRequest(path.string() + " is not a file. To send a folder, zip it first");
    uint64_t size = fs::file_size(path, err);
    if (err || size > LARGEST_FILE) throw BadRequest("Files can be up to 2 GB");
    std::ifstream in(path, std::ios::binary);
    if (!in) throw BadRequest("Could not read " + path.string());
    std::string transfer = hex(random_bytes(16));
    json reply;
    uint64_t sent = 0;
    do {
        std::string piece(static_cast<size_t>(std::min<uint64_t>(PIECE, size - sent)), '\0');
        in.read(piece.data(), static_cast<std::streamsize>(piece.size()));
        if (static_cast<size_t>(in.gcount()) != piece.size()) throw BadRequest("The file changed while it was being sent. Try again");
        json head = {{"kind", "file"}, {"name", path.filename().string()}, {"transfer", transfer}, {"offset", sent}, {"last", sent + piece.size() == size}};
        reply = ask(who, head, piece);
        sent += piece.size();
    } while (sent < size);
    return {{"sent", path.string()}, {"bytes", size}, {"path_there", str(reply, "path")}};
}

json Net::greet(const Member& m) {
    json mine;
    {
        Lock lock(mutex_);
        mine = card(true);
    }
    json theirs = ask(m.id, {{"kind", "hello"}, {"card", mine}});
    Lock lock(mutex_);
    if (auto it = members_.find(m.id); it != members_.end() && at(theirs, "busy").is_number_integer()) it->second.busy = theirs["busy"];
    merge(theirs);
    save();
    return theirs;
}

void Net::keep_in_touch() {
    while (true) {
        std::vector<Member> all;
        {
            Lock lock(mutex_);
            if (stopping_) return;
            for (const auto& [id, m] : members_) all.push_back(m);
        }
        std::vector<std::thread> calls;
        for (const Member& m : all)
            calls.emplace_back([this, m] {
                try {
                    greet(m);
                } catch (const std::exception&) {
                } // shown as offline
            });
        for (auto& t : calls) t.join();
        Lock lock(mutex_);
        wake_.wait_for(lock, 15s);
    }
}

// ---------------------------------------------------------------- joining and leaving

json Net::open_door() {
    std::string code;
    for (int i = 0; i < 12; ++i) code += LETTERS[arc4random_uniform(32)]; // 60 bits
    Key key = key_from_code(code);
    Lock lock(mutex_);
    listen();
    code_ = code.substr(0, 4) + "-" + code.substr(4, 4) + "-" + code.substr(8);
    code_key_ = key, code_until_ = now_ms() + CODE_LASTS, bad_codes_ = 0;
    return {{"code", code_}, {"code_until", code_until_}};
}

void Net::close_door() {
    Lock lock(mutex_);
    code_.clear();
    code_until_ = 0;
}

// The one who joins proves he knows the code, and so does the answer. Both carry the public keys to be trusted.
std::string Net::receive_join(const std::string& body, const std::string& address) {
    if (body.size() < 1 + KEY + NONCE + MAC) return "";
    std::string sender = body.substr(1, KEY), box = body.substr(1 + KEY);
    Lock lock(mutex_);
    if (stopping_ || code_.empty() || now_ms() > code_until_) return "";
    auto plain = unseal(code_key_, "join" + sender, box);
    if (!plain) {
        if (++bad_codes_ >= 100) code_.clear();
        return "";
    }
    json theirs = unpack(*plain);
    Member m;
    m.id = hex(sender), m.name = str(theirs, "name"), m.joined = now_ms(), m.hosts = {address};
    m.port = at(theirs, "port").is_number_integer() ? theirs["port"].get<int>() : 0;
    shared(m.id); // refuses a useless key
    removed_.erase(m.id);
    add(m);
    if (!members_.count(m.id)) return "";
    members_[m.id].seen = now_ms();
    code_.clear(); // one use only
    joined_ = now_ms();
    save();
    std::cerr << now_iso() << " " << members_[m.id].name << " joined the network" << std::endl;
    json mine = card(true);
    std::string out = seal(code_key_, "welcome" + hex(box.substr(0, NONCE)), pack(mine));
    crypto_wipe(code_key_.data(), KEY);
    wake_.notify_all(); // introduce him to the others now
    return out;
}

json Net::join(const std::string& typed, const std::string& address) {
    std::string code = tidy_code(typed);
    if (code.size() != 12) throw BadRequest("The code has 12 letters and digits, such as K7QF-2M9X-WD4T");
    std::vector<std::pair<std::string, int>> places;
    Bonjour* around = nullptr;
    {
        Lock lock(mutex_);
        listen(); // so the other can reach this one, and to look around
        around = bonjour_.get();
    }
    if (!strip(address).empty()) places.push_back(split_address(strip(address), config_.network_port()));
    else if (around) {
        for (int i = 0; i < 30 && places.empty(); ++i) { // Bonjour needs a moment
            std::this_thread::sleep_for(200ms);
            if (i < 5) continue;
            for (const auto& f : around->list())
                if (f.id != id_.substr(0, 16)) places.emplace_back(f.host, f.port);
        }
    }
    if (places.empty()) throw BadRequest("No other Fred was found on this network. Check that both Macs are on the same Wi-Fi, or give the other one's address");
    Key key = key_from_code(code);
    json mine;
    {
        Lock lock(mutex_);
        mine = card(false);
    }
    bool any = false;
    for (const auto& [host, port] : places) {
        std::string body = "J" + text(public_) + seal(key, "join" + text(public_), pack(mine));
        bool reached = false;
        int status = 0;
        std::string answer = post(host, port, body, reached, status, 15);
        any = any || status;
        auto plain = answer.empty() ? std::nullopt : unseal(key, "welcome" + hex(body.substr(1 + KEY, NONCE)), answer);
        if (!plain) continue;
        json theirs = unpack(*plain);
        if (!is_id(str(theirs, "id")) || str(theirs, "id") == id_) break;
        Member m;
        m.id = str(theirs, "id"), m.name = str(theirs, "name"), m.joined = now_ms(), m.hosts = {port == config_.network_port() ? host : host + ":" + std::to_string(port)};
        m.port = at(theirs, "port").is_number_integer() ? theirs["port"].get<int>() : port;
        Lock lock(mutex_);
        joined_ = now_ms();
        removed_.erase(m.id);
        add(m);
        if (!members_.count(m.id)) throw BadRequest("A network can have up to 51 Freds");
        members_[m.id].seen = now_ms();
        merge(theirs);
        save();
        wake_.notify_all();
        return {{"joined", members_[m.id].name}, {"freds", members_.size() + 1}};
    }
    throw BadRequest(any ? "That code did not work. It lasts ten minutes and works once, so get a new one from the other Fred" : "The other Mac could not be reached. If macOS asks whether fred may find devices on your network, allow it on both Macs");
}

json Net::remove(const std::string& who) {
    Member m;
    std::vector<Member> all;
    json farewell;
    {
        Lock lock(mutex_);
        m = find(who);
        for (const auto& [id, o] : members_) all.push_back(o);
        removed_[m.id] = now_ms();
        farewell = {{"kind", "hello"}, {"card", card(true)}};
    }
    // Tell him first, while he is still known here. If he is away, the others still refuse him from now on.
    try {
        ask(m.id, farewell);
    } catch (const BadRequest&) {
    }
    Lock lock(mutex_);
    members_.erase(m.id);
    save();
    wake_.notify_all();
    return {{"removed", m.name}};
}

void Net::leave() {
    std::vector<Member> all;
    json farewell;
    {
        Lock lock(mutex_);
        for (const auto& [id, m] : members_) all.push_back(m);
        json mine = card(true);
        mine["removed"][id_] = now_ms();
        farewell = {{"kind", "goodbye"}, {"card", mine}};
    }
    for (const Member& m : all) try {
            ask(m.id, farewell);
        } catch (const BadRequest&) {
        }
    Lock lock(mutex_);
    members_.clear();
    save();
}
