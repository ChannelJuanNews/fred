// When a routine runs: a five-field cron line in local time, or one local date and time.
#pragma once
#include <bitset>
#include <ctime>
#include <optional>
#include <string>

class When {
public:
    // "0 9 * * mon-fri" or "2027-01-31T09:00". Throws BadRequest with an explanation.
    static When parse(const std::string& text);

    bool once() const { return once_.has_value(); }
    // The first run strictly after `after`, if there is one.
    std::optional<std::time_t> next(std::time_t after) const;
    // The shortest gap in seconds between upcoming runs, or nothing if it runs at most once.
    std::optional<std::time_t> shortest_gap(std::time_t from) const;

private:
    std::optional<std::time_t> once_;
    std::bitset<60> minutes_;
    std::bitset<24> hours_;
    std::bitset<32> days_;
    std::bitset<13> months_;
    std::bitset<8> weekdays_;
    bool any_day_ = false, any_weekday_ = false;
};
