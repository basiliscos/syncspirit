// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2024-2026 Ivan Baidakou

#pragma once

#include <string_view>

namespace syncspirit::fltk::symbols {

extern std::string_view online_1;
extern std::string_view online_2;
extern std::string_view offline;
extern std::string_view connecting;
extern std::string_view discovering;
extern std::string_view scanning;
extern std::string_view synchronizing;

void initialize() noexcept;

std::string_view get_description(std::string_view symbol);

} // namespace syncspirit::fltk::symbols
