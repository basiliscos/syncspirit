// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2025-2026 Ivan Baidakou

#include "missing.h"
#include "augmentation.h"
#include <cassert>

using namespace syncspirit::fltk;
using namespace syncspirit::fltk::tree_item;

missing_t::missing_t(presence_item_t &host_, model::entity_t &entity_)
    : parent_t(entity_, host_.get_device(), host_.supervisor, host_.tree(), false), host{host_} {
    assert(!entity.get_presence(&device));
    augmentation = new fltk::augmentation_t(this);
    if (entity.get_children().size()) {
        populate_dummy_child();
    }
#if 0
    auto &p = static_cast<presentation::missing_file_presence_t &>(presence_);
    p.add(this);
#endif
}

missing_t::~missing_t() {
#if 0
    auto p = static_cast<presentation::missing_file_presence_t *>(presence);
    presence = {};
    p->remove(this);
#endif
}

void missing_t::on_delete() noexcept {
    select_other();
    if (auto p = parent(); p) {
        if (auto index = p->find_child(this); index >= 0) {
            auto holder = dynamic_cast<presence_item_t *>(p)->safe_detach(index);
            if (!presence) { // it is already in d-tor
                holder.detach();
            }
        }
    }
}
