// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2024-2026 Ivan Baidakou

#include "augmentation.h"
#include "tree_item.h"
#include "updates_monitor.h"
#include "model/messages.h"

namespace syncspirit::fltk {

augmentation_t::augmentation_t(tree_item_t *owner_) : owner{owner_} {}

void augmentation_t::on_update(void *custom) noexcept {
    if (owner && custom) {
        auto ctx = static_cast<model::payload::apply_context_t *>(custom);
        auto monitor = static_cast<updates_monitor_t *>(ctx->custom_payload);
        if (monitor) {
            owner->on_model_update(*monitor);
        }
    }
}

void augmentation_t::on_delete() noexcept {
    if (owner) {
        owner->on_delete();
    }
}

void augmentation_t::release_owner() noexcept { owner = nullptr; }

tree_item_t *augmentation_t::get_owner() noexcept { return owner; }

void augmentation_t::do_update() noexcept {
    if (owner) {
        owner->on_update();
    }
}

augmentation_proxy_t::~augmentation_proxy_t() { on_delete(); }

void augmentation_proxy_t::release_owner() noexcept {}

tree_item_t *augmentation_proxy_t::get_owner() noexcept { return {}; }

void augmentation_proxy_t::add(augmentation_base_t &aug) noexcept {
    auto ptr = augmentation_ptr_t(&aug);
    augs.insert(std::move(ptr));
}

void augmentation_proxy_t::release(augmentation_base_t &aug) noexcept { augs.erase(&aug); }

void augmentation_proxy_t::on_delete() noexcept {
    for (auto &aug : augs) {
        aug->on_delete();
    }
    augs.clear();
}

void augmentation_proxy_t::on_update(void *custom) noexcept {
    for (auto &aug : augs) {
        aug->on_update(custom);
    }
}

void augmentation_proxy_t::do_update() noexcept {
    for (auto &aug : augs) {
        aug->do_update();
    }
}

} // namespace syncspirit::fltk
