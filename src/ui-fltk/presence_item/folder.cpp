// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2024-2026 Ivan Baidakou

#include "folder.h"
#include "symbols.h"
#include "table_widget/checkbox.h"
#include "table_widget/choice.h"
#include "table_widget/input.h"
#include "table_widget/label.h"
#include "content/folder_widget.h"
#include "model/folder.h"
#include <FL/Fl_Tabs.H>
#include <FL/platform.H>

using namespace syncspirit;
using namespace model::diff;
using namespace syncspirit::fltk;
using namespace syncspirit::fltk::presence_item;

static constexpr int padding = 2;

namespace {

struct widget_t : content::folder_widget_t {
    using parent_t = content::folder_widget_t;
    using parent_t::parent_t;
};

} // namespace

folder_t::folder_t(model::folder_t &entity_, model::device_t &device_, app_supervisor_t &supervisor_,
                   Fl_Tree *tree_) noexcept
    : parent_t(entity_, device_, supervisor_, tree_) {
    populate_dummy_child();
}

folder_t::~folder_t() {
    if (auto p = parent(); p) {
        auto index = p->find_child(this);
        if (index >= 0) {
            if (is_selected()) {
                select_other();
            }
            p->deparent(index);
            if (auto ti = dynamic_cast<tree_item_t *>(p); ti) {
                ti->update_label();
            }
        }
    }
}

bool folder_t::on_select() {
    content = supervisor.replace_content([&](content_t *content) -> content_t * {
        using B = content::folder_widget_t::behavior_t;
        auto prev = content->get_widget();

        auto &fi = *static_cast<model::folder_info_t *>(presence);
        auto folder = fi.get_folder();
        auto is_local = fi.get_device() == folder->get_cluster()->get_device();

        int x = prev->x(), y = prev->y(), w = prev->w(), h = prev->h();
        auto b = is_local ? B::local : B::remote;
        auto widget = new widget_t(*this, b, x, y, w, h);
        widget->make_tabs(folder, &fi);
        return widget;
        std::abort();
    });
    return true;
}
