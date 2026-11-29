// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Baidakou

#pragma once

#include "augmentation.h"
#include "model/entity.h"
#include <unordered_set>

namespace syncspirit::fltk {

struct tree_item_t;

struct updates_monitor_t {
    using delayed_augmentations_t = std::unordered_set<augmentation_ptr_t>;
    using delayed_entities_t = std::unordered_set<model::entity_ptr_t>;

    updates_monitor_t(delayed_augmentations_t &, delayed_entities_t &) noexcept;

    void on_update(augmentation_base_t &) noexcept;
    void on_update(model::entity_t &) noexcept;

  private:
    delayed_augmentations_t &delayed_augmentations;
    delayed_entities_t &delayed_entities;
};

} // namespace syncspirit::fltk