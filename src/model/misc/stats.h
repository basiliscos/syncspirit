// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2025-2026 Ivan Baidakou

#pragma once

#include <cstdint>
#include <algorithm>
#include <cassert>

namespace syncspirit::model {

struct file_info_t;

struct file_diff_t {
    std::int64_t entity_sz_diff = 0;
    std::int64_t presence_sz_diff = 0;
    std::int64_t max_sequence = 0;
    file_info_t *best_presence = nullptr;
    bool entity_new = false;
    bool presence_new = false;
    bool entity_new_best = false;
    int availability = 0;
};

struct entity_stats_t {
    std::int64_t size = 0;
    std::int32_t entities = 0;

    bool operator==(const entity_stats_t &) const noexcept = default;

    inline void apply(const file_diff_t &diff) noexcept {
        size += diff.entity_sz_diff;
        if (diff.entity_new) {
            ++entities;
        }
    }
};

struct presence_stats_t {
    std::uint64_t own_cluster_flag : 1 = 0;
    std::uint64_t own_available_flag : 1 = 0;
    std::uint64_t own_outdated_flag : 1 = 0;
    std::int64_t size : 61 = 0;
    std::int64_t max_sequence = 0;
    std::int32_t presences = 0;
    std::int32_t cluster_presences = 0;
    std::int32_t available_presences = 0;

    inline presence_stats_t() noexcept = default;
    inline presence_stats_t(std::int64_t size_, std::int64_t max_sequence_, std::int32_t presences_,
                            std::int32_t cluster_presences_, std::int32_t available_presences_) noexcept
        : size{size_}, max_sequence{max_sequence_}, presences{presences_}, cluster_presences{cluster_presences_},
          available_presences{available_presences_} {}
    inline presence_stats_t(const presence_stats_t &) noexcept = default;
    inline presence_stats_t(presence_stats_t &) noexcept = default;

    bool operator==(const presence_stats_t &) const noexcept = default;

    inline void apply(const file_diff_t &diff) noexcept {
        size += diff.presence_sz_diff;
        max_sequence = std::max(max_sequence, diff.max_sequence);
        if (diff.presence_new) {
            ++presences;
        }
        available_presences += diff.availability;
        assert(available_presences >= 0);
        assert(available_presences <= presences);
    }
};

}; // namespace syncspirit::model
