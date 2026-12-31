/*
 * runtime/axon_time.c - The clock, the calendar and time zones of `std/time`.
 *
 * A moment is a number of seconds since 1970 in UTC, and the nanoseconds after it. Where a date is
 * meant, it is in the calendar of today, also for the time before there was one. "Wall" seconds
 * are those of a clock on the wall somewhere: with the offset from UTC of that place added.
 */

#define _GNU_SOURCE
#include "axon_internal.h"

#include <stdarg.h>
#include <string.h>
#include <time.h>

static constexpr int64_t DAY = 86400;
static constexpr int64_t SECOND_NS = 1'000'000'000;

static const char *const MONTHS[12] = {"January",   "February", "March",    "April",
                                       "May",       "June",     "July",     "August",
                                       "September", "October",  "November", "December"};
static const char *const WEEKDAYS[7] = {"Monday", "Tuesday",  "Wednesday", "Thursday",
                                        "Friday", "Saturday", "Sunday"};

/* ---- Clocks ---- */

/* Time from a clock that only goes forward, in nanoseconds. */
int64_t axon_time_ns(void) {
    struct timespec t;
    (void)clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * SECOND_NS + t.tv_nsec;
}

/* Nanoseconds since 1970. */
int64_t axon_time_wall_ns(void) {
    struct timespec t;
    (void)clock_gettime(CLOCK_REALTIME, &t);
    return (int64_t)t.tv_sec * SECOND_NS + t.tv_nsec;
}

/* ---- Durations ---- */

int64_t axon_time_duration_ns(int64_t duration) {
    return duration;
}

/* `seconds` and `ns` as a duration, or the longest there is, of about 292 years. */
int64_t axon_time_duration(int64_t seconds, int64_t ns) {
    int64_t all = 0;
    if (__builtin_mul_overflow(seconds, SECOND_NS, &all) ||
        __builtin_add_overflow(all, ns, &all)) {
        return seconds < 0 ? -INT64_MAX : INT64_MAX;
    }
    return all;
}

/* ---- The calendar ---- */

static int64_t div_down(int64_t a, int64_t b) {
    return a / b - (a % b < 0);
}

typedef struct civil_t {
    int64_t year;
    int64_t month; /* from 1 */
    int64_t day;   /* from 1 */
    int64_t weekday; /* from 1, a Monday */
} civil_t;

/*
 * The date `days` after 1970-01-01. The year is counted from March here, so that the day that only
 * some have is its last. 400 years always have 146097 days, and within them this is the algorithm
 * of Neri and Schneider, "Euclidean affine functions and their application to calendar
 * algorithms", which has few divisions.
 */
static civil_t civil_of(int64_t days) {
    int64_t z = days + 719468; /* from 0000-03-01 */
    int64_t era = div_down(z, 146097);
    uint32_t in_era = 4 * (uint32_t)(z - era * 146097) + 3;
    uint32_t century = in_era / 146097;
    uint64_t in_century = 2939745ull * (in_era % 146097 / 4 * 4 + 3);
    uint32_t year = 100 * century + (uint32_t)(in_century >> 32);
    uint32_t of_year = (uint32_t)in_century / 2939745 / 4;
    uint32_t month = (2141 * of_year + 197913) >> 16;
    uint32_t day = ((2141 * of_year + 197913) & 0xFFFF) / 2141 + 1;
    bool next = of_year >= 306; /* January and February are of the next year */
    return (civil_t){.year = era * 400 + year + next,
                     .month = next ? month - 12 : month,
                     .day = day,
                     .weekday = days + 3 - div_down(days + 3, 7) * 7 + 1};
}

/* How many days after 1970-01-01 a date is. */
int64_t axon_time_days(int64_t year, int64_t month, int64_t day) {
    int64_t y = year - (month <= 2);
    int64_t era = div_down(y, 400);
    int64_t of_era = y - era * 400;
    int64_t of_year = (153 * (month > 2 ? month - 3 : month + 9) + 2) / 5 + day - 1;
    return era * 146097 + of_era * 365 + of_era / 4 - of_era / 100 + of_year - 719468;
}

/* The date of some wall seconds in one number: the year, and below it 4 bits for the month, 5 for
 * the day, and 3 for the weekday. */
int64_t axon_time_civil(int64_t wall) {
    civil_t c = civil_of(div_down(wall, DAY));
    return (int64_t)((uint64_t)c.year << 12) | c.month << 8 | c.day << 3 | c.weekday;
}

static int64_t days_in(int64_t year, int64_t month) {
    if (month == 2) {
        return year % 4 == 0 && (year % 100 != 0 || year % 400 == 0) ? 29 : 28;
    }
    return month == 4 || month == 6 || month == 9 || month == 11 ? 30 : 31;
}

/* ---- The local time zone ---- */

static int64_t ask_offset(int64_t seconds) {
    time_t t = (time_t)seconds;
    struct tm tm;
    return localtime_r(&t, &tm) != nullptr ? tm.tm_gmtoff : 0;
}

/*
 * How many seconds the local clocks are ahead of UTC at a moment. localtime_r() takes a lock and
 * works out a whole date, so each thread keeps what it learned about spans of 4 days. Clocks were
 * never changed twice in less than 7 days, anywhere: a span has one offset, or two and the second
 * from which on the other one counts.
 */
int64_t axon_time_offset(int64_t seconds) {
    static constexpr int64_t SPAN = 4 * DAY;
    static constexpr int64_t NSPANS = 128;
    static _Thread_local struct {
        bool known;
        int64_t start;
        int64_t change;
        int64_t before;
        int64_t after;
    } spans[NSPANS];
    int64_t number = div_down(seconds, SPAN);
    int64_t start = number * SPAN;
    typeof(&spans[0]) span = &spans[number & (NSPANS - 1)];
    if (!span->known || span->start != start) {
        int64_t low = start;
        int64_t high = start + SPAN - 1;
        span->known = true;
        span->start = start;
        span->before = ask_offset(low);
        span->after = ask_offset(high);
        while (span->before != span->after && high - low > 1) {
            int64_t middle = low + (high - low) / 2;
            *(ask_offset(middle) == span->before ? &low : &high) = middle;
        }
        span->change = high;
    }
    return seconds < span->change ? span->before : span->after;
}

/*
 * The moment at which local clocks show `wall`. If they do so twice, as clocks are set back, it is
 * the first. If they never do, as they are set forward, it is as long after the change as `wall`
 * is after the time of the change.
 */
int64_t axon_time_from_wall(int64_t wall) {
    int64_t before = wall - axon_time_offset(wall - DAY);
    if (wall - axon_time_offset(before) == before) {
        return before;
    }
    int64_t after = wall - axon_time_offset(wall + DAY);
    return wall - axon_time_offset(after) == after ? after : before;
}

/* ---- Writing ---- */

/* `n` with zeros before it up to `width` digits. */
static void add_padded(axon_strbuf_t *sb, int64_t n, int64_t width) {
    if (n >= 0 && n < 100 && width == 2) {
        char *to = axon_strbuf_room(sb, 2);
        to[0] = (char)('0' + n / 10);
        to[1] = (char)('0' + n % 10);
        sb->len += 2;
        return;
    }
    if (n < 0) {
        axon_strbuf_bytes(sb, "-", 1);
    }
    uint64_t left = n < 0 ? -(uint64_t)n : (uint64_t)n;
    char digits[20];
    size_t at = sizeof digits;
    do {
        digits[--at] = (char)('0' + left % 10);
        left /= 10;
    } while (left > 0);
    for (int64_t have = (int64_t)(sizeof digits - at); have < width; have++) {
        axon_strbuf_bytes(sb, "0", 1);
    }
    axon_strbuf_bytes(sb, digits + at, (int64_t)(sizeof digits - at));
}

static void add_name(axon_strbuf_t *sb, const char *name, bool full) {
    axon_strbuf_bytes(sb, name, full ? (int64_t)strlen(name) : 3);
}

static void add_offset(axon_strbuf_t *sb, int64_t offset) {
    if (offset == 0) {
        axon_strbuf_bytes(sb, "Z", 1);
        return;
    }
    int64_t minutes = (offset < 0 ? -offset : offset) / 60;
    axon_strbuf_bytes(sb, offset < 0 ? "-" : "+", 1);
    add_padded(sb, minutes / 60, 2);
    axon_strbuf_bytes(sb, ":", 1);
    add_padded(sb, minutes % 60, 2);
}

/* The first `width` digits of the fraction of a second. */
static void add_fraction(axon_strbuf_t *sb, int64_t ns, int64_t width) {
    int64_t unit = SECOND_NS / 10;
    for (int64_t i = 0; i < width; i++, unit /= 10) {
        char digit = unit > 0 ? (char)('0' + ns / unit % 10) : '0';
        axon_strbuf_bytes(sb, &digit, 1);
    }
}

/* std/time.xo says what the letters of a pattern stand for. */
void axon_time_format(const char *pattern, int64_t len, int64_t seconds, int64_t ns,
                      int64_t offset, axon_str_t *out) {
    int64_t wall = seconds + offset;
    int64_t days = div_down(wall, DAY);
    civil_t c = civil_of(days);
    int64_t of_day = wall - days * DAY;
    int64_t hour = of_day / 3600;
    axon_strbuf_room_t text;
    axon_strbuf_t *sb = &text.sb;
    *sb = (axon_strbuf_t){.data = text.room, .cap = AXON_STRBUF_ROOM};
    for (int64_t i = 0; i < len;) {
        char letter = pattern[i];
        int64_t n = 1;
        if (letter == '\'') {
            /* Up to the next quote as it is. Two quotes are one, also in there. */
            if (i + 1 < len && pattern[i + 1] == '\'') {
                axon_strbuf_bytes(sb, "'", 1);
                i += 2;
                continue;
            }
            for (i++; i < len; i += n) {
                bool quote = pattern[i] == '\'';
                bool two = quote && i + 1 < len && pattern[i + 1] == '\'';
                n = two ? 2 : 1;
                if (quote && !two) {
                    i++;
                    break;
                }
                axon_strbuf_bytes(sb, pattern + i, 1);
            }
            continue;
        }
        while (i + n < len && pattern[i + n] == letter) {
            n++;
        }
        switch (letter) {
        case 'y':
            if (n == 2) {
                add_padded(sb, c.year - div_down(c.year, 100) * 100, 2);
            } else {
                add_padded(sb, c.year, n);
            }
            break;
        case 'M':
            if (n <= 2) {
                add_padded(sb, c.month, n);
            } else {
                add_name(sb, MONTHS[c.month - 1], n > 3);
            }
            break;
        case 'd': add_padded(sb, c.day, n); break;
        case 'E': add_name(sb, WEEKDAYS[c.weekday - 1], n > 3); break;
        case 'H': add_padded(sb, hour, n); break;
        case 'h': add_padded(sb, (hour + 11) % 12 + 1, n); break;
        case 'm': add_padded(sb, of_day / 60 % 60, n); break;
        case 's': add_padded(sb, of_day % 60, n); break;
        case 'S': add_fraction(sb, ns, n); break;
        case 'a': axon_strbuf_bytes(sb, hour < 12 ? "AM" : "PM", 2); break;
        case 'Z': add_offset(sb, offset); break;
        default:
            for (int64_t k = 0; k < n; k++) {
                *axon_strbuf_room(sb, 1) = letter;
                sb->len++;
            }
            break;
        }
        i += n;
    }
    int64_t size = 0;
    char *done = axon_strbuf_finish_rc(sb, &size);
    *out = (axon_str_t){.ptr = done, .len = size, .owner = done};
}

/* ---- Reading ---- */

typedef struct reader_t {
    const char *ptr;
    int64_t len;
    int64_t at;
    bool ok;
} reader_t;

static bool is_digit(char c) {
    return c >= '0' && c <= '9';
}

/* The next `n` characters, which have to be digits. */
static int64_t digits(reader_t *r, int64_t n) {
    int64_t value = 0;
    for (int64_t i = 0; i < n; i++, r->at++) {
        if (r->at >= r->len || !is_digit(r->ptr[r->at])) {
            r->ok = false;
            return 0;
        }
        value = value * 10 + (r->ptr[r->at] - '0');
    }
    return value;
}

/* Passes the next character if it is `c`. */
static bool passes(reader_t *r, char c) {
    bool is = r->at < r->len && r->ptr[r->at] == c;
    r->at += is;
    return is;
}

static void needs(reader_t *r, char c) {
    r->ok = passes(r, c) && r->ok;
}

[[gnu::format(printf, 4, 5)]]
static uint8_t cannot_read(const char *ptr, int64_t len, axon_str_t *err, const char *why, ...) {
    char reason[160];
    va_list args;
    va_start(args, why);
    (void)vsnprintf(reason, sizeof reason, why, args);
    va_end(args);
    int64_t shown = len <= 60 ? len : 60;
    while (shown < len && shown > 0 && ((uint8_t)ptr[shown] & 0xC0) == 0x80) {
        shown--; /* not in the middle of a character */
    }
    axon_strbuf_t sb;
    axon_strbuf_init(&sb);
    axon_strbuf_str(&sb, "cannot read '");
    axon_strbuf_bytes(&sb, ptr, shown);
    axon_strbuf_str(&sb, shown < len ? "..' as a date: " : "' as a date: ");
    axon_strbuf_str(&sb, reason);
    int64_t size = 0;
    char *text = axon_strbuf_finish_rc(&sb, &size);
    *err = (axon_str_t){.ptr = text, .len = size, .owner = text};
    return 0;
}

/* Reads `yyyy-MM-dd`, and maybe a time after it, and maybe the offset from UTC after that. Gives
 * the seconds, the nanoseconds, the offset, and 1 if that is the one of the local time zone. */
uint8_t axon_time_parse(const char *ptr, int64_t len, void (*drop_fn)(void *payload),
                        axon_list_t **out, axon_str_t *err) {
    reader_t r = {.ptr = ptr, .len = len, .ok = true};
    int64_t year = digits(&r, 4);
    needs(&r, '-');
    int64_t month = digits(&r, 2);
    needs(&r, '-');
    int64_t day = digits(&r, 2);
    int64_t hour = 0;
    int64_t minute = 0;
    int64_t second = 0;
    int64_t ns = 0;
    int64_t offset = 0;
    int64_t zone_hours = 0;
    int64_t zone_minutes = 0;
    bool local = true;
    if (r.ok && r.at < len) {
        r.ok = passes(&r, 'T') || passes(&r, ' ');
        hour = digits(&r, 2);
        needs(&r, ':');
        minute = digits(&r, 2);
        if (passes(&r, ':')) {
            second = digits(&r, 2);
            if (passes(&r, '.')) {
                r.ok = r.ok && r.at < len && is_digit(ptr[r.at]);
                /* What is finer than a nanosecond is dropped. */
                for (int64_t unit = SECOND_NS / 10; r.at < len && is_digit(ptr[r.at]); r.at++) {
                    ns += (ptr[r.at] - '0') * unit;
                    unit /= 10;
                }
            }
        }
        bool west = r.at < len && ptr[r.at] == '-';
        if (passes(&r, 'Z')) {
            local = false;
        } else if (passes(&r, '+') || passes(&r, '-')) {
            local = false;
            zone_hours = digits(&r, 2);
            (void)passes(&r, ':');
            zone_minutes = digits(&r, 2);
            offset = (zone_hours * 3600 + zone_minutes * 60) * (west ? -1 : 1);
        }
    }
    if (!r.ok || r.at != len) {
        return cannot_read(ptr, len, err, "it has to look like 2027-01-15, 2027-01-15 09:30, "
                                          "or 2027-01-15T09:30:00Z");
    }
    if (month < 1 || month > 12) {
        return cannot_read(ptr, len, err, "there is no month %d", (int)month);
    }
    if (day < 1 || day > days_in(year, month)) {
        return cannot_read(ptr, len, err, "%s %d has %d days", MONTHS[month - 1], (int)year,
                           (int)days_in(year, month));
    }
    if (hour > 23 || minute > 59 || second > 59) {
        return cannot_read(ptr, len, err, "the time goes from 00:00:00 to 23:59:59");
    }
    if (zone_hours > 23 || zone_minutes > 59) {
        return cannot_read(ptr, len, err, "the offset from UTC goes from -23:59 to +23:59");
    }
    int64_t wall = axon_time_days(year, month, day) * DAY + hour * 3600 + minute * 60 + second;
    int64_t seconds = local ? axon_time_from_wall(wall) : wall - offset;
    axon_list_t *list = axon_list_new_rc(4, sizeof(int64_t), alignof(int64_t), drop_fn);
    const int64_t values[4] = {seconds, ns, local ? axon_time_offset(seconds) : offset, local};
    memcpy(list->data, values, sizeof values);
    list->len = 4;
    *out = list;
    return 1;
}
