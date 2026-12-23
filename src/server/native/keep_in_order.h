// One pass over a vector that drops some elements and keeps the rest in
// their order. Erasing inside the loop moved every later element once per
// element dropped (each shell that landed, each ball launched).
#pragma once

#include <cstddef>
#include <utility>
#include <vector>

namespace naval {

// Calls visit(element) for each element, first to last; keeps those it
// returns true for, in order, and drops the others. visit must not add to
// or remove from `items` (the elements before the one it is given may be
// moved out already).
template <typename T, typename Visit>
void keep_in_order(std::vector<T>& items, Visit visit) {
    std::size_t kept = 0;
    const std::size_t count = items.size();
    for (std::size_t read = 0; read < count; ++read) {
        if (!visit(items[read])) continue;
        if (kept != read) items[kept] = std::move(items[read]);
        ++kept;
    }
    items.erase(items.begin() + static_cast<std::ptrdiff_t>(kept), items.end());
}

}  // namespace naval
