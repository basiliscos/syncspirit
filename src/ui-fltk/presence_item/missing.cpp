// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2025-2026 Ivan Baidakou

#include "missing.h"
#include <cassert>

using namespace syncspirit::fltk;
using namespace syncspirit::fltk::tree_item;

missing_t::missing_t(presence_item_t &host_, model::entity_t &entity_)
    : parent_t(entity_, host_.get_device(), host_.supervisor, host_.tree()), host{host_} {
    assert(!entity.get_presence(&device));
    if (entity.get_children().size()) {
        populate_dummy_child();
    }
}

missing_t::~missing_t() { deleted = true; }

void missing_t::on_delete() noexcept {
    select_other();
    if (auto p = parent(); p) {
        if (auto index = p->find_child(this); index >= 0) {
            auto holder = dynamic_cast<presence_item_t *>(p)->safe_detach(index);
            if (deleted) { // it is already in d-tor
                holder.detach();
            }
        }
    }
}
