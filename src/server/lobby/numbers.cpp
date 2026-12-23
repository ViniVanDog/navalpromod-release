#include "numbers.h"

#include "unicode.h"

#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace promod {

std::string float_repr(double value) {
    if (std::isnan(value)) return "nan";
    if (std::isinf(value)) return value > 0 ? "inf" : "-inf";
    if (value == 0) return std::signbit(value) ? "-0.0" : "0.0";
    char buffer[40];
    int precision = 1;
    for (; precision <= 17; ++precision) {
        std::snprintf(buffer, sizeof buffer, "%.*e", precision - 1, value);
        if (std::strtod(buffer, nullptr) == value) break;
    }
    // buffer: [-]d.ddde[+-]XX with `precision` significant digits.
    std::string text = buffer;
    const bool negative = text[0] == '-';
    if (negative) text.erase(0, 1);
    const std::size_t e = text.find('e');
    const int exponent = std::atoi(text.c_str() + e + 1);
    std::string digits;
    for (std::size_t i = 0; i < e; ++i)
        if (text[i] != '.') digits += text[i];
    while (digits.size() > 1 && digits.back() == '0') digits.pop_back();
    std::string out;
    if (exponent >= -4 && exponent < 16) {
        if (exponent < 0) {
            out = "0." + std::string(static_cast<std::size_t>(-exponent - 1), '0') + digits;
        } else if (static_cast<int>(digits.size()) <= exponent + 1) {
            out = digits + std::string(static_cast<std::size_t>(exponent + 1) - digits.size(), '0') + ".0";
        } else {
            out = digits.substr(0, static_cast<std::size_t>(exponent + 1)) + "." +
                  digits.substr(static_cast<std::size_t>(exponent + 1));
        }
    } else {
        out = digits.substr(0, 1);
        if (digits.size() > 1) out += "." + digits.substr(1);
        char exp[16];
        std::snprintf(exp, sizeof exp, "e%c%02d", exponent < 0 ? '-' : '+', std::abs(exponent));
        out += exp;
    }
    return negative ? "-" + out : out;
}

double py_round(double value, int digits) {
    if (!std::isfinite(value)) return value;
    char buffer[400];
    std::snprintf(buffer, sizeof buffer, "%.*f", digits, value);  // correctly rounded, half to even
    return std::strtod(buffer, nullptr);
}

std::string python_str(const json& value) {
    if (value.is_string()) return value.get<std::string>();
    if (value.is_boolean()) return value.get<bool>() ? "True" : "False";
    if (value.is_number_float()) return float_repr(value.get<double>());
    if (value.is_null()) return "None";
    if (value.is_array() || value.is_object()) return python_repr(value);
    return value.dump();
}

std::string python_repr(const json& value) {
    if (value.is_string()) return py_repr(value.get<std::string>());
    if (value.is_array() || value.is_object()) {
        std::string out(1, value.is_array() ? '[' : '{');
        bool first = true;
        for (auto it = value.begin(); it != value.end(); ++it) {
            out += first ? "" : ", ";
            first = false;
            if (value.is_object()) out += py_repr(it.key()) + ": ";
            out += python_repr(*it);
        }
        return out + (value.is_array() ? ']' : '}');
    }
    return python_str(value);
}

long long parse_scaled(const std::string& raw, int places) {
    const std::string text = trim(raw);
    const std::string lowered = lower(text);
    const std::string bare = (!lowered.empty() && (lowered[0] == '+' || lowered[0] == '-')) ? lowered.substr(1) : lowered;
    if (bare == "inf" || bare == "infinity" || bare == "nan" || bare == "snan") throw NotFinite("not a finite number");
    std::size_t i = 0;
    bool negative = false;
    if (i < text.size() && (text[i] == '+' || text[i] == '-')) negative = text[i++] == '-';
    std::string whole, fraction;
    while (i < text.size() && std::isdigit(static_cast<unsigned char>(text[i]))) whole += text[i++];
    if (i < text.size() && text[i] == '.') {
        ++i;
        while (i < text.size() && std::isdigit(static_cast<unsigned char>(text[i]))) fraction += text[i++];
    }
    long long exponent = 0;
    if (i < text.size() && (text[i] == 'e' || text[i] == 'E')) {
        ++i;
        std::string digits;
        bool minus = false;
        if (i < text.size() && (text[i] == '+' || text[i] == '-')) minus = text[i++] == '-';
        while (i < text.size() && std::isdigit(static_cast<unsigned char>(text[i]))) digits += text[i++];
        if (digits.empty() || digits.size() > 6) throw PromodError("invalid decimal " + text);
        exponent = std::stoll(digits) * (minus ? -1 : 1);
    }
    if (i != text.size() || (whole.empty() && fraction.empty())) throw PromodError("invalid decimal " + text);
    std::string digits = whole + fraction;
    const long long shift = exponent - static_cast<long long>(fraction.size()) + places;
    digits.erase(0, std::min(digits.find_first_not_of('0'), digits.size()));
    if (shift < 0) {
        const std::size_t cut = static_cast<std::size_t>(-shift);
        const std::string dropped = cut >= digits.size() ? digits : digits.substr(digits.size() - cut);
        if (dropped.find_first_not_of('0') != std::string::npos)
            throw PromodError(text + " has more than " + std::to_string(places) + " decimals");
        digits = cut >= digits.size() ? "" : digits.substr(0, digits.size() - cut);
    } else if (!digits.empty()) {
        if (shift > 18) throw PromodError(text + " is too large");
        digits += std::string(static_cast<std::size_t>(shift), '0');
    }
    if (digits.empty()) return 0;
    if (digits.size() > 18) throw PromodError(text + " is too large");
    const long long value = std::stoll(digits);
    return negative ? -value : value;
}

long long scaled_float(double value, int places) { return parse_scaled(float_repr(value), places); }

}  // namespace promod
