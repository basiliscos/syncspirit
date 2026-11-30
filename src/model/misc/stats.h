// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2025-2026 Ivan Baidakou

#pragma once

#include <cstdint>
#include <algorithm>

namespace syncspirit::model {

struct entity_stats_t {
    std::int64_t size = 0;
    std::int32_t entities = 0;

    bool operator==(const entity_stats_t &) const noexcept = default;

    inline entity_stats_t &operator+=(const entity_stats_t &o) noexcept {
        size += o.size;
        entities += o.entities;
        return *this;
    }

    inline entity_stats_t &operator-=(const entity_stats_t &o) noexcept {
        size -= o.size;
        entities -= o.entities;
        return *this;
    }

    inline entity_stats_t operator-(const entity_stats_t &o) const noexcept {
        return {
            size - o.size,
            entities - o.entities,
        };
    }
    inline entity_stats_t operator-() const noexcept { return {-size, -entities}; }
};

struct presence_stats_t : entity_stats_t {
    std::int32_t cluster_entries = 0;
    std::int32_t local_entries = 0;
    std::int64_t max_sequence = 0;
    std::int64_t min_sequence = 0;

    bool operator==(const presence_stats_t &) const noexcept = default;

    inline presence_stats_t &operator+=(const presence_stats_t &o) noexcept {
        static_cast<entity_stats_t &>(*this) += o;
        cluster_entries += o.cluster_entries;
        local_entries += o.local_entries;
        max_sequence = std::max(max_sequence, o.max_sequence);
        min_sequence = std::min(min_sequence, o.min_sequence);
        return *this;
    }

    // inline presence_stats_t &operator-=(const presence_stats_t &o) noexcept {
    //     static_cast<entity_stats_t &>(*this) += o;
    //     cluster_entries -= o.cluster_entries;
    //     local_entries -= o.local_entries;
    //     return *this;
    // }

    inline presence_stats_t operator-(const presence_stats_t &o) const noexcept {
        auto &self = static_cast<const entity_stats_t &>(*this);
        return {
            {self - o},
            cluster_entries - o.cluster_entries,
            local_entries - o.local_entries,
            std::max(max_sequence, o.max_sequence),
            std::min(min_sequence, o.min_sequence),
        };
    }
    // inline presence_stats_t operator-() const noexcept {
    //     auto &self = static_cast<const entity_stats_t &>(*this);
    //     return {-self, -cluster_entries, -local_entries};
    // }
};

}; // namespace syncspirit::model
