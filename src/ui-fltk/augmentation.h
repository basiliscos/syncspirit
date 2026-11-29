// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2024-2026 Ivan Baidakou

#pragma once

#include "model/misc/augmentation.h"
#include <unordered_set>

namespace syncspirit::fltk {

struct tree_item_t;
struct dynamic_item_t;

struct augmentation_base_t : model::augmentation_t {
    virtual tree_item_t *get_owner() noexcept = 0;
    virtual void release_owner() noexcept = 0;
    virtual void do_update() noexcept = 0;
};

using augmentation_ptr_t = model::intrusive_ptr_t<augmentation_base_t>;

struct augmentation_t final : augmentation_base_t {
    augmentation_t(tree_item_t *owner);

    void on_update(void *) noexcept override;
    void on_delete() noexcept override;
    void release_owner() noexcept override;
    tree_item_t *get_owner() noexcept override;
    void do_update() noexcept override;

  protected:
    tree_item_t *owner;
};

struct augmentation_proxy_t final : augmentation_base_t {
    using augmentations_t = std::unordered_set<augmentation_ptr_t>;

    augmentation_proxy_t() noexcept = default;
    ~augmentation_proxy_t();

    void add(augmentation_base_t &) noexcept;
    void release(augmentation_base_t &) noexcept;

    void release_owner() noexcept override;
    tree_item_t *get_owner() noexcept override;

    void on_delete() noexcept override;
    void on_update(void *) noexcept override;
    void do_update() noexcept override;

    augmentations_t augs;
};

} // namespace syncspirit::fltk
