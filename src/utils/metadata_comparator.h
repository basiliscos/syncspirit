// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Baidakou

#pragma once

#include "syncspirit-export.h"
#include "utils/timestamp.h"
#include "utils/permissions.h"
#include <compare>

namespace syncspirit::utils {

struct SYNCSPIRIT_API metadata_comparator_t {
    using ordening_t = std::strong_ordering;

    constexpr metadata_comparator_t(std::int32_t timestamp_precision_s_, bool permissions_supported_,
                                    bool symlinks_supported_, bool case_sensitive_, bool junctions_supported_) noexcept
        : timestamp_precision_s{timestamp_precision_s_}, permissions_supported{permissions_supported_},
          symlinks_supported{symlinks_supported_}, case_sensitive{case_sensitive_},
          junctions_supported{junctions_supported_} {}

    metadata_comparator_t(metadata_comparator_t &&) = default;
    metadata_comparator_t(const metadata_comparator_t &) = delete;

    metadata_comparator_t &operator=(metadata_comparator_t &&other) noexcept;
    metadata_comparator_t clone() const noexcept;

    bool equal(const utils::timestamp_t &lhs, const utils::timestamp_t &rhs) const noexcept;
    bool equal(const utils::timestamp_t &lhs, std::int64_t) const noexcept;
    bool equal(const utils::permissions_t &lhs, const utils::permissions_t &rhs) const noexcept;
    bool equal(const utils::permissions_t &lhs, std::uint32_t) const noexcept;
    ordening_t compare(const utils::timestamp_t &lhs, const utils::timestamp_t &rhs) const noexcept;

    std::int32_t timestamp_precision_s = 0;
    bool permissions_supported = true;
    bool symlinks_supported = true;
    bool case_sensitive = true;
    bool junctions_supported = false;
};

extern constinit metadata_comparator_t default_comparator;

}; // namespace syncspirit::utils