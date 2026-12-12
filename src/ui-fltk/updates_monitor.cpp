// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Baidakou

#include "updates_monitor.h"

using namespace syncspirit::fltk;

updates_monitor_t::updates_monitor_t(delayed_augmentations_t &delayed_augmentations_,
                                     delayed_entities_t &delayed_entities_) noexcept
    : delayed_augmentations{delayed_augmentations_}, delayed_entities{delayed_entities_} {}

void updates_monitor_t::on_update(augmentation_base_t &aug) noexcept { delayed_augmentations.emplace(&aug); }

void updates_monitor_t::on_update(model::entity_t &source) noexcept {
    auto entity = &source;
    while (entity) {
        delayed_entities.emplace(entity);
        entity = entity->get_parent();
    }
}
