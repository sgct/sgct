/*****************************************************************************************
 * SGCT                                                                                  *
 * Simple Graphics Cluster Toolkit                                                       *
 *                                                                                       *
 * Copyright (c) 2012-2026                                                               *
 * For conditions of distribution and use, see copyright notice in LICENSE.md            *
 ****************************************************************************************/

#ifndef __SGCT__FMT__H__
#define __SGCT__FMT__H__

#include <filesystem>
#include <format>
#include <string>
#include <string_view>

template <>
struct std::formatter<std::filesystem::path> {
    constexpr auto parse(std::format_parse_context& ctx) {
        return ctx.begin();
    }

    auto format(const std::filesystem::path& path, std::format_context& ctx) const {
        // The path is written as UTF-8. On Windows, `path.string()` uses the ANSI code
        // page instead and throws for characters that do not exist in it
        const std::u8string str = path.u8string();
        return std::format_to(
            ctx.out(),
            "{}",
            std::string_view(reinterpret_cast<const char*>(str.data()), str.size())
        );
    }
};

#endif // __SGCT__FMT__H__
