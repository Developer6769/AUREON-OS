/*
 * lib/number/decimal.c - Decimal numbers with 15 digits. See decimal.h.
 *
 * Results are worked out to more digits than are kept, and what is past those is
 * cut off: rounding half away from zero needs only the first digit dropped.
 */
#include "lib/number/decimal.h"

#define LIMIT     1000000000000000ull   /* 10^15: digits are under it */
#define ENOUGH    100000000000000000ull /* 10^17: digits past the ones kept */
#define POWER_MAX 300

static const struct decimal no_number = {0, 0, true};

static struct decimal make(bool negative, uint64_t digits, int32_t power)
{
    uint64_t dropped = 0;
    while (digits >= LIMIT) {
        dropped = digits % 10;
        digits /= 10;
        power++;
    }
    digits += dropped >= 5; /* 10^15 at most, which loses its zeros below */
    while (digits != 0 && digits % 10 == 0) {
        digits /= 10;
        power++;
    }
    if (digits == 0 || power < -POWER_MAX) {
        return (struct decimal){0, 0, false};
    }
    if (power > POWER_MAX) {
        return no_number;
    }
    return (struct decimal){negative ? -(int64_t)digits : (int64_t)digits, power, false};
}

static uint64_t size_of(struct decimal a)
{
    return a.digits < 0 ? (uint64_t)-a.digits : (uint64_t)a.digits;
}

struct decimal decimal_from(int64_t value)
{
    return make(value < 0, value < 0 ? 0 - (uint64_t)value : (uint64_t)value, 0);
}

struct decimal decimal_add(struct decimal a, struct decimal b)
{
    if (a.wrong || b.wrong) {
        return no_number;
    }
    if (a.digits == 0 || b.digits == 0) {
        return a.digits == 0 ? b : a;
    }
    if (a.power < b.power) {
        const struct decimal other = a;
        a = b;
        b = other;
    }
    uint64_t large = size_of(a), little = size_of(b);
    int32_t power = a.power;
    for (; power > b.power && large < ENOUGH; power--) {
        large *= 10;
    }
    bool cut = false;
    for (int32_t p = b.power; p < power && little != 0; p++) {
        cut = cut || little % 10 != 0;
        little /= 10;
    }
    const bool negative = a.digits < 0;
    if (negative == (b.digits < 0)) {
        return make(negative, large + little, power);
    }
    little += cut; /* what is left is a little less than without the cut */
    return large >= little ? make(negative, large - little, power)
                           : make(!negative, little - large, power);
}

struct decimal decimal_subtract(struct decimal a, struct decimal b)
{
    b.digits = -b.digits;
    return decimal_add(a, b);
}

struct decimal decimal_multiply(struct decimal a, struct decimal b)
{
    if (a.wrong || b.wrong) {
        return no_number;
    }
    /* In halves of 8 digits; then as high * 10^16 + low. */
    const uint64_t half = 100000000u, whole = half * half;
    const uint64_t a1 = size_of(a) / half, a0 = size_of(a) % half;
    const uint64_t b1 = size_of(b) / half, b0 = size_of(b) % half;
    const uint64_t middle = a1 * b0 + a0 * b1;
    uint64_t low = middle % half * half + a0 * b0;
    uint64_t high = a1 * b1 + middle / half + low / whole;
    low %= whole;
    int32_t power = a.power + b.power + 16;
    for (int i = 0; i < 16 && high < ENOUGH; i++, power--) {
        high = high * 10 + low / (whole / 10);
        low = low % (whole / 10) * 10;
    }
    return make((a.digits < 0) != (b.digits < 0), high, power);
}

struct decimal decimal_divide(struct decimal a, struct decimal b)
{
    if (a.wrong || b.wrong || b.digits == 0) {
        return no_number;
    }
    const uint64_t by = size_of(b);
    uint64_t digits = size_of(a) / by, left = size_of(a) % by;
    int32_t power = a.power - b.power;
    for (; left != 0 && digits < ENOUGH; power--) {
        left *= 10;
        digits = digits * 10 + left / by;
        left %= by;
    }
    return make((a.digits < 0) != (b.digits < 0), digits, power);
}

struct decimal decimal_root(struct decimal a)
{
    if (a.wrong || a.digits < 0) {
        return no_number;
    }
    /* By hand: two digits of the number for each of the root. */
    const bool odd = a.power % 2 != 0;
    const uint64_t number = size_of(a) * (odd ? 10 : 1);
    int32_t power = (a.power - odd) / 2;
    uint64_t root = 0, left = 0, unit = LIMIT / 10; /* 10^14: 8 pairs */
    while (unit != 0 || (left != 0 && root < LIMIT)) {
        left = left * 100 + (unit != 0 ? number / unit % 100 : 0);
        power -= unit == 0;
        unit /= 100;
        uint64_t digit = 9;
        while ((20 * root + digit) * digit > left) {
            digit--;
        }
        left -= (20 * root + digit) * digit;
        root = root * 10 + digit;
    }
    return make(false, root, power);
}

struct decimal decimal_round(struct decimal a, int places)
{
    if (a.wrong || places >= -a.power) {
        return a;
    }
    if (places < -a.power - 16) {
        return decimal_from(0);
    }
    uint64_t unit = 1;
    for (int32_t p = a.power; p < -places; p++) {
        unit *= 10;
    }
    return make(a.digits < 0, (size_of(a) + unit / 2) / unit, -places);
}

int decimal_compare(struct decimal a, struct decimal b)
{
    const struct decimal more = decimal_subtract(a, b);
    return (more.digits > 0) - (more.digits < 0);
}

static bool is_digit(char c)
{
    return c >= '0' && c <= '9';
}

size_t decimal_parse(const char *text, struct decimal *out)
{
    size_t i = text[0] == '-' || text[0] == '+';
    uint64_t digits = 0;
    int32_t power = 0;
    bool any = false, point = false;
    for (; is_digit(text[i]) || (text[i] == '.' && !point); i++) {
        if (text[i] == '.') {
            point = true;
            continue;
        }
        any = true;
        if (digits < ENOUGH) {
            digits = digits * 10 + (uint64_t)(text[i] - '0');
            power -= point;
        } else if (power < 10 * POWER_MAX) {
            power += !point;
        }
    }
    if (!any) {
        return 0;
    }
    if (text[i] == 'e' || text[i] == 'E') {
        const size_t sign = i + 1, first = sign + (text[sign] == '-' || text[sign] == '+');
        int32_t exponent = 0;
        size_t end = first;
        for (; is_digit(text[end]); end++) {
            exponent = exponent < 10000 ? exponent * 10 + (text[end] - '0') : exponent;
        }
        if (end > first) { /* else the e is not the number's */
            power += text[sign] == '-' ? -exponent : exponent;
            i = end;
        }
    }
    *out = make(text[0] == '-', digits, power);
    return i;
}

void decimal_format(struct decimal a, char out[DECIMAL_TEXT_SIZE])
{
    if (a.wrong) {
        for (size_t i = 0; i < sizeof "Error"; i++) {
            out[i] = "Error"[i];
        }
        return;
    }
    char digits[DECIMAL_DIGITS + 1];
    int count = 0;
    for (uint64_t left = size_of(a); left != 0 || count == 0; left /= 10) {
        digits[count++] = (char)('0' + left % 10); /* the last one first */
    }
    size_t n = 0;
    if (a.digits < 0) {
        out[n++] = '-';
    }
    int first = count - 1 + a.power; /* the power of ten of the first digit */
    const bool long_form = first > DECIMAL_DIGITS || first < -6;
    const int shown = long_form ? 0 : first; /* the first digit's place in the text */
    for (int place = shown > 0 ? shown : 0, last = shown - (count - 1); place >= 0 || place >= last;
         place--) {
        const int i = count - 1 - (shown - place);
        if (place == -1) {
            out[n++] = '.';
        }
        out[n++] = i >= 0 && i < count ? digits[i] : '0';
    }
    if (long_form) {
        out[n++] = 'e';
        out[n++] = first < 0 ? '-' : '+';
        first = first < 0 ? -first : first;
        if (first >= 100) {
            out[n++] = (char)('0' + first / 100);
        }
        out[n++] = (char)('0' + first / 10 % 10);
        out[n++] = (char)('0' + first % 10);
    }
    out[n] = '\0';
}
