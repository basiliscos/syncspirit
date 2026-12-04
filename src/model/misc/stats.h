// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2025-2026 Ivan Baidakou

#pragma once

#include <cstdint>
#include <algorithm>

namespace syncspirit::model {

struct file_diff_t {
    std::int64_t entity_diff = 0;
    std::int64_t presence_diff = 0;
    std::int64_t max_sequence = 0;
    bool entity_new = false;
    bool presence_new = false;
    bool best = false;
};

struct entity_stats_t {
    std::int64_t size = 0;
    std::int32_t entities = 0;

    bool operator==(const entity_stats_t &) const noexcept = default;

    inline void apply(const file_diff_t& diff) noexcept {
        size += diff.entity_diff;
        if (diff.entity_new) {
            ++entities;
        }
    }
};

struct presence_stats_t {
    std::int64_t local_size = 0;
    std::int32_t local_entries = 0;
    std::int64_t max_sequence = 0;
    std::int32_t cluster_entries = 0;

    bool operator==(const presence_stats_t &) const noexcept = default;

    inline void apply(const file_diff_t& diff) noexcept {
        local_size += diff.presence_diff;
        max_sequence = std::max(max_sequence, diff.max_sequence);
        if (diff.best) {
            ++cluster_entries;
        }
        if (diff.presence_new) {
            ++local_entries;
        }
    }
};


}; // namespace syncspirit::model
