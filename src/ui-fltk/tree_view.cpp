// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2024-2026 Ivan Baidakou

#include "tree_view.h"
#include "tree_item/devices.h"
#include "tree_item/folders.h"
#include "tree_item/ignored_devices.h"
#include "tree_item/pending_devices.h"

#include <FL/Fl.H>

using namespace syncspirit::fltk;

static void tree_view_callback(Fl_Widget *w, void *) {
    auto tree = reinterpret_cast<tree_view_t *>(w);
    auto item = static_cast<tree_item_t *>(tree->callback_item());
    switch (tree->callback_reason()) {
    case FL_TREE_REASON_SELECTED:
        if (tree->current != item) {
            tree->current = item;
            item->on_select();
        }
        break;
    case FL_TREE_REASON_DESELECTED:
        item->on_deselect();
        tree->current = nullptr;
        break;
        /*
      case FL_TREE_REASON_RESELECTED: [..]
        */
    case FL_TREE_REASON_OPENED:
        item->on_open();
        break;
    case FL_TREE_REASON_CLOSED:
        item->on_close();
        break;
    default:
        /* NO-OP */;
    }
}

tree_view_t::tree_view_t(app_supervisor_t &supervisor_, int x, int y, int w, int h) noexcept
    : parent_t(x, y, w, h), supervisor{supervisor_}, current{nullptr} {
    resizable(this);
    ;
    showroot(false);
    auto folders_node = new tree_item::folders_t(supervisor, this);
    auto devices_node = new tree_item::devices_t(supervisor, this);
    auto pending_devices_node = new tree_item::pending_devices_t(supervisor, this);
    auto ignored_devices_node = new tree_item::ignored_devices_t(supervisor, this);

    using tree_items_t = std::initializer_list<tree_item_t *>;
    for (auto node : tree_items_t{folders_node, devices_node, pending_devices_node, ignored_devices_node}) {
        node->update_label();
    }

    add(folders_node->label(), folders_node);
    add(devices_node->label(), devices_node);
    add(pending_devices_node->label(), pending_devices_node);
    add(ignored_devices_node->label(), ignored_devices_node);

    callback(tree_view_callback);
}

int tree_view_t::handle(int event) {
    auto r = parent_t::handle(event);
    if (event == FL_KEYDOWN) {
        auto key = Fl::event_key();
        if ((key == FL_Up) || (key == FL_Down)) {
            auto node = get_item_focus();
            if (node) {
                select_only(node);
            }
        }
    }
    return r;
}
