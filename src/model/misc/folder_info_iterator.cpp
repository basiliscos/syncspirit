// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Baidakou

#include "folder_info_iterator.h"
#include "model/folder_info.h"
#include <algorithm>
#include <cassert>

using namespace syncspirit::model;

static presence_t *next_sibling(presence_t *current) noexcept {
    auto parent = current->get_parent();
    if (parent) {
        auto &children = parent->get_children();
        auto b = children.begin();
        auto e = children.end();
        auto it = std::lower_bound(b, e, current, presence_t::child_comparator_t{});
        assert(it != e);
        ++it;
        if (it != e) {
            return *it;
        }
    }
    return nullptr;
}

folder_info_iterator_t::folder_info_iterator_t(folder_info_ptr_t fi_) noexcept : fi{std::move(fi_)} { reset(); }

folder_info_t *folder_info_iterator_t::get_folder_info() noexcept { return fi.get(); }

bool folder_info_iterator_t::is_finished() const noexcept {
    return current == nullptr && seen_sequence >= fi->get_max_sequence();
}

void folder_info_iterator_t::reset() noexcept {
    current = fi.get();
    seen_sequence = 0;
    min_sequence = 0;
    max_sequence = fi->get_max_sequence();
}

void folder_info_iterator_t::set_min_sequence(std::int64_t value) noexcept { min_sequence = value; }

file_info_t *folder_info_iterator_t::next() noexcept {
    if (current) {
        for (auto file = advance(); file; file = advance()) {
            auto seq = file->get_sequence();
            if (seq > max_sequence) {
                continue;
            }
            if (seq < min_sequence) {
                continue;
            }
            if (seen_sequence < seq) {
                seen_sequence = seq;
            }
            return file;
        }
        min_sequence = seen_sequence + 1;
    }
    if (!current) {
        auto seq = fi->get_max_sequence();
        if (seen_sequence < seq && seq != max_sequence) {
            current = fi.get();
            max_sequence = fi->get_max_sequence();
            return next();
        }
    }
    return nullptr;
}

file_info_t *folder_info_iterator_t::advance() noexcept {
    if (current) {
        auto children = &current->get_children();
        auto children_sz = children->size();
        auto child_idx = std::size_t{0};
    REDO_OUTER:
        if (child_idx < children_sz) {
            current = (*children)[child_idx++];
        } else if (current->parent) {
        REDO_INNER:
            if (auto sibling = next_sibling(current); sibling) {
                current = sibling;
            } else {
                current = current->parent;
                if (current) {
                    goto REDO_INNER;
                }
            }
        } else {
            current = nullptr;
        }
        if (current) {
            if (current->get_stats().max_sequence < min_sequence) {
                goto REDO_OUTER;
            }
        }
    }
    if (current) {
        return static_cast<model::file_info_t *>(current);
    }
    return nullptr;
}
