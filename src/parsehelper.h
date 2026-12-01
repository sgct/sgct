/*****************************************************************************************
 * SGCT                                                                                  *
 * Simple Graphics Cluster Toolkit                                                       *
 *                                                                                       *
 * Copyright (c) 2012-2026                                                               *
 * For conditions of distribution and use, see copyright notice in LICENSE.md            *
 ****************************************************************************************/

#ifndef __SGCT__PARSEHELPER__H__
#define __SGCT__PARSEHELPER__H__

// This header is internal to SGCT and is not installed

#include <scn/scan.h>
#include <algorithm>
#include <cctype>
#include <optional>
#include <string_view>

namespace sgct {

/**
 * Parses the entire string as a number of type `T`. Leading and trailing whitespace is
 * ignored, but any other character makes the value invalid. For example, `" 12 "` is
 * parsed as 12, but `"12abc"` and, for integer types, `"1.5"` are invalid.
 *
 * \param value The string that is parsed
 * \return The parsed number, or `std::nullopt` if the string is not a valid number or the
 *         number does not fit into `T`
 */
template <typename T>
std::optional<T> parseNumber(std::string_view value) {
    const auto result = scn::scan_value<T>(value);
    if (!result) {
        return std::nullopt;
    }
    const bool onlyWhitespace = std::ranges::all_of(
        result->range(),
        [](char c) { return std::isspace(static_cast<unsigned char>(c)) != 0; }
    );
    return onlyWhitespace ? std::optional<T>(result->value()) : std::nullopt;
}

} // namespace sgct

#endif // __SGCT__PARSEHELPER__H__
