#include "when.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <sstream>
#include <vector>

#include "util.hpp"

namespace {
using Names = std::vector<std::string>;

int number(const std::string& s, int lo, int hi, const Names& names) {
    for (size_t i = 0; i < names.size(); ++i)
        if (s == names[i]) return static_cast<int>(i) + lo;
    if (s.empty() || s.size() > 3 || !std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isdigit(c); }))
        throw BadRequest("\"" + s + "\" is not valid in a schedule");
    int n = std::stoi(s);
    if (n < lo || n > hi)
        throw BadRequest(s + " is out of range in a schedule (" + std::to_string(lo) + " to " + std::to_string(hi) + ")");
    return n;
}

// One cron field: lists of *, n, a-b, each with an optional /step.
template <size_t N>
std::bitset<N> field(const std::string& text, int lo, int hi, const Names& names = {}) {
    std::bitset<N> out;
    std::stringstream list(text);
    if (text.empty() || text.back() == ',') throw BadRequest("\"" + text + "\" is not valid in a schedule");
    for (std::string part; std::getline(list, part, ',');) {
        int step = 1, from = lo, to = hi;
        size_t slash = part.find('/');
        std::string range = part.substr(0, slash);
        if (slash != std::string::npos) step = number(part.substr(slash + 1), 1, hi, {});
        if (range != "*") {
            size_t dash = range.find('-');
            from = number(range.substr(0, dash), lo, hi, names);
            if (dash != std::string::npos) to = number(range.substr(dash + 1), lo, hi, names);
            else if (slash == std::string::npos) to = from;
            if (to < from) throw BadRequest("\"" + range + "\" runs backwards in a schedule");
        }
        for (int i = from; i <= to; i += step) out.set(static_cast<size_t>(i));
    }
    return out;
}

std::time_t local(std::tm tm) {
    tm.tm_isdst = -1; // let the system decide whether daylight saving applies
    return std::mktime(&tm);
}
} // namespace

When When::parse(const std::string& raw) {
    std::string text = strip(raw);
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return std::tolower(c); });
    When w;
    int y, mo, d, h, mi, used = 0;
    if (std::sscanf(text.c_str(), "%4d-%2d-%2dt%2d:%2d%n", &y, &mo, &d, &h, &mi, &used) == 5 && static_cast<size_t>(used) == text.size()) {
        std::tm tm{};
        tm.tm_year = y - 1900, tm.tm_mon = mo - 1, tm.tm_mday = d, tm.tm_hour = h, tm.tm_min = mi;
        std::time_t t = local(tm);
        std::tm back{};
        localtime_r(&t, &back);
        if (back.tm_mon != mo - 1 || back.tm_mday != d || h > 23 || mi > 59) throw BadRequest(raw + " is not a real date and time");
        w.once_ = t;
        return w;
    }
    std::istringstream in(text);
    std::vector<std::string> f;
    for (std::string s; in >> s;) f.push_back(s);
    if (f.size() != 5)
        throw BadRequest("`when` must be five cron fields in local time, such as \"0 9 * * mon-fri\", or one local time, such as \"2027-01-31T09:00\"");
    w.minutes_ = field<60>(f[0], 0, 59);
    w.hours_ = field<24>(f[1], 0, 23);
    w.days_ = field<32>(f[2], 1, 31);
    w.months_ = field<13>(f[3], 1, 12, {"jan", "feb", "mar", "apr", "may", "jun", "jul", "aug", "sep", "oct", "nov", "dec"});
    w.weekdays_ = field<8>(f[4], 0, 7, {"sun", "mon", "tue", "wed", "thu", "fri", "sat"});
    if (w.weekdays_[7]) w.weekdays_.set(0); // cron allows 7 for Sunday
    w.any_day_ = f[2][0] == '*';
    w.any_weekday_ = f[4][0] == '*';
    return w;
}

std::optional<std::time_t> When::next(std::time_t after) const {
    if (once_) return *once_ > after ? once_ : std::nullopt;
    std::tm start{};
    localtime_r(&after, &start);
    // Nine years covers the longest wait a valid line can have: 29 February across 2100.
    for (int i = 0; i < 366 * 9; ++i) {
        std::tm day{};
        day.tm_year = start.tm_year, day.tm_mon = start.tm_mon, day.tm_mday = start.tm_mday + i, day.tm_hour = 12;
        std::time_t noon = local(day);
        localtime_r(&noon, &day);
        if (!months_[static_cast<size_t>(day.tm_mon + 1)]) continue;
        bool date = days_[static_cast<size_t>(day.tm_mday)], weekday = weekdays_[static_cast<size_t>(day.tm_wday)];
        // Cron's rule: when both the date and the weekday are restricted, either one is enough.
        if (any_day_ || any_weekday_ ? !(date && weekday) : !(date || weekday)) continue;
        for (size_t h = 0; h < 24; ++h) {
            if (!hours_[h]) continue;
            for (size_t m = 0; m < 60; ++m) {
                if (!minutes_[m]) continue;
                std::tm at{};
                at.tm_year = day.tm_year, at.tm_mon = day.tm_mon, at.tm_mday = day.tm_mday;
                at.tm_hour = static_cast<int>(h), at.tm_min = static_cast<int>(m);
                // A time skipped by daylight saving moves an hour later instead of being lost.
                if (std::time_t t = local(at); t > after) return t;
            }
        }
    }
    return std::nullopt;
}

std::optional<std::time_t> When::shortest_gap(std::time_t from) const {
    std::optional<std::time_t> gap, last = next(from);
    for (int i = 0; last && i < 100; ++i) {
        auto following = next(*last);
        if (!following) break;
        gap = std::min(gap.value_or(*following - *last), *following - *last);
        last = following;
    }
    return gap;
}
