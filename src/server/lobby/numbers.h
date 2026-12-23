// Numbers the way Python prints and rounds them, and exact decimals (as
// Python's Decimal(str(x))) as scaled integers.
#pragma once

#include "common.h"

namespace promod {

// Python's repr() of a float: the shortest text that reads back the same.
std::string float_repr(double value);
// Python's round(value, digits) on a float.
double py_round(double value, int digits);
// Python's str() of a JSON value (True, None, repr of floats).
std::string python_str(const json& value);
// Python's repr() of a JSON value ([1, 'a'], {'k': None}; dict keys in json's order).
std::string python_repr(const json& value);

struct NotFinite : PromodError {
    using PromodError::PromodError;
};
// Decimal text -> value * 10^places, exactly. Throws NotFinite for
// inf/nan, PromodError for bad text, more decimals than places, or overflow.
long long parse_scaled(const std::string& text, int places);
// Decimal(str(value)) of a float, scaled.
long long scaled_float(double value, int places);

}  // namespace promod
