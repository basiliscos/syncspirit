// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2024-2026 Ivan Baidakou

#include "peer_folders.h"
#include "presence_item/folder.h"

using namespace syncspirit;
using namespace syncspirit::model::diff;
using namespace syncspirit::fltk;
using namespace syncspirit::fltk::tree_item;
using namespace syncspirit::fltk::presence_item;

peer_folders_t::peer_folders_t(model::device_t &peer_, app_supervisor_t &supervisor, Fl_Tree *tree)
    : parent_t(supervisor, tree, false), peer{peer_} {
    auto cluster = supervisor.get_cluster();
    auto &folders = cluster->get_folders();
    for (auto it : folders) {
        auto &f = *it.item;
        if (auto fi = f.is_shared_with(peer); fi) {
            auto &augmentation = f.get_augmentation();
            if (augmentation) {
                auto folder = new folder_t(f, peer, supervisor, tree);
                folder->update_label();
                insert_by_label(folder);
            }
        }
    }
    update_label();
    tree->close(this, 0);
}

void peer_folders_t::update_label() {
    auto l = fmt::format("folders ({})", children());
    this->label(l.data());
}

void peer_folders_t::add_folder(model::folder_info_t &f) noexcept {
    return within_tree([&]() {
        auto folder = new folder_t(*f.get_folder(), peer, supervisor, tree());
        folder->update_label();
        insert_by_label(folder);
        return;
    });
}

void peer_folders_t::remove_child(tree_item_t *item) {
    parent_t::remove_child(item);
    if (!children()) {
        static_cast<tree_item_t *>(parent())->remove_child(this);
    } else {
        update_label();
        tree()->redraw();
    }
}
