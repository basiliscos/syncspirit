// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2025-2026 Ivan Baidakou

#pragma once

#include "file.h"

namespace syncspirit::fltk::tree_item {

struct missing_t final : file_t {
    using parent_t = file_t;

    missing_t(presence_item_t &host, model::entity_t &entity);
    ~missing_t();

    void on_delete() noexcept override;

    presence_item_t &host;
};

} // namespace syncspirit::fltk::tree_item
