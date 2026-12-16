// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2025-2026 Ivan Baidakou

#include "presence_item.h"
#include "presence_item/cluster.h"
#include "presence_item/missing.h"
#include "updates_monitor.h"
#include "symbols.h"

#include <fmt/format.h>
#include <memory_resource>
#include <cassert>
#include <iterator>
#include <algorithm>

using namespace syncspirit::model;
using namespace syncspirit::fltk;

using F = presence_t::features_t;

using entities_t = std::pmr::vector<entity_t *>;
using allocator_t = std::pmr::polymorphic_allocator<char>;

static entities_t make_sorted(const entity_t::children_t &entities, device_t &device,
                              const allocator_t &allocator) noexcept {
    auto r = entities_t(allocator);
    r.reserve(entities.size());
    for (auto &e : entities) {
        r.push_back(e.get());
    }
    auto comparator = [&device](entity_t *l, entity_t *r) -> bool {
        auto lp = l->get_presence(&device);
        if (!lp) {
            lp = l->get_best();
        }
        auto rp = r->get_presence(&device);
        if (!rp) {
            rp = r->get_best();
        }

        auto lf = lp->get_features();
        auto rf = rp->get_features();
        auto ld = lf & F::directory;
        auto rd = rf & F::directory;
        if (ld && !rd) {
            return true;
        } else if (!ld && rd) {
            return false;
        }
        auto l_name = l->get_path()->get_filename();
        auto r_name = r->get_path()->get_filename();
        return l_name < r_name;
    };
    std::sort(r.begin(), r.end(), comparator);
    return r;
}

inline static bool is_hidden(presence_t *presence, entity_t &entity, std::uint32_t hide_mask) {
    auto features = presence ? presence->get_features() : F::missing;
    auto hide = features & hide_mask;

    // don't show missing & deleted
    if (!hide && features & F::missing) {
        auto best = entity.get_best();
        if (best) {
            hide = best->get_features() & hide_mask;
        }
    }
    return hide;
}

static auto make_item(presence_item_t &parent, entity_t &entity, presence_t *presence) -> presence_item_ptr_t {
    if (presence) {
        if (auto &aug = presence->get_augmentation(); aug) {
            return static_cast<presence_item_t *>(aug.get());
        }
    }
    auto r = presence_item_ptr_t();
    if (presence) {
        auto f = presence->get_features();
        if (f & (F::directory | F::file | F::symlink)) {
            r = new tree_item::cluster_t(entity, parent.get_device(), parent.supervisor, parent.tree());
        }
    } else {
        r = new tree_item::missing_t(parent, entity);
    }
    return r;
}

presence_item_t::presence_item_t(model::entity_t &entity_, model::device_t &device_, app_supervisor_t &supervisor,
                                 Fl_Tree *tree) noexcept
    : parent_t(supervisor, tree, true), entity{entity_}, device{device_}, expanded{false} {
    presence = entity.get_presence(&device);
    if (presence) {
        assert(!presence->get_augmentation());
        presence->set_augmentation(*this);
    }
    auto entity_aug = static_cast<augmentation_proxy_t *>(entity.get_augmentation().get());
    if (!entity_aug) {
        entity_aug = new augmentation_proxy_t();
        entity.set_augmentation(entity_aug);
    }
    entity_aug->add(*augmentation);
}

presence_item_t::~presence_item_t() {
    auto p = parent();
    if (p) {
        auto self = do_hide();
        self.detach();
    }

    // will be de-allocated by augmentation, not by fltk
    while (children() > 0) {
        safe_detach(0);
    }
    if (!deleted) {
        auto entity_aug = static_cast<augmentation_proxy_t *>(entity.get_augmentation().get());
        if (entity_aug) {
            entity_aug->release(*augmentation);
        }
        if (presence) {
            presence->get_augmentation().detach();
        }
    }
}

void presence_item_t::on_open() {
    if (expanded || !children()) {
        return;
    }

    safe_detach(0);
    expanded = true;
    auto hide_mask = supervisor.mask_nodes();
    int position = 0;

    auto buffer = std::array<std::byte, 1024 * 32>();
    auto pool = std::pmr::monotonic_buffer_resource(buffer.data(), buffer.size());
    auto allocator = std::pmr::polymorphic_allocator<char>(&pool);
    auto sorted_childen = make_sorted(entity.get_children(), device, allocator);
    for (auto e : sorted_childen) {
        auto c = e->get_presence(&device);
        if (!is_hidden(c, *e, hide_mask)) {
            auto node = make_item(*this, *e, c);
            if (node) {
                node->update_label();
                insert_node(node, position++);
                node->show(hide_mask, false, false);
            }
        }
    }
    tree()->redraw();
}

void presence_item_t::populate_dummy_child() {
    if (entity.get_children().size() > 0) {
        auto t = tree();
        add(prefs(), "[dummy]", new tree_item_t(supervisor, t, false));
        t->close(this, 0);
    }
}

auto presence_item_t::get_presence() -> presence_t * { return presence; }

auto presence_item_t::get_entity() -> entity_t & { return entity; }

auto presence_item_t::get_device() -> model::device_t & { return device; }

int presence_item_t::get_position(const entity_t &child, std::uint32_t cut_mask) {
    auto &container = entity.get_children();
    int position = 0;
    for (auto e : container) {
        if (e == &child) {
            break;
        }
        if (!is_hidden(e->get_presence(&device), *e, cut_mask)) {
            ++position;
        }
    }
    return position;
}

presence_item_ptr_t presence_item_t::do_hide() {
    auto host = parent();
    auto r = presence_item_ptr_t(this);
    if (host) {
        auto index = host->find_child(this);
        if (index >= 0) {
            if (is_selected()) {
                select_other();
            }
            if ((presence->get_features() & F::folder)) {
                host->deparent(index);
            } else {
                dynamic_cast<presence_item_t *>(host)->safe_detach(index);
            }
            host->tree()->redraw();
        }
    }
    return r;
}

bool presence_item_t::show(std::uint32_t hide_mask, bool refresh_labels, int32_t depth) {
    using nodes_storage_t = std::unordered_map<entity_t *, presence_item_ptr_t>;
    assert(depth >= 0);
    if (is_hidden(presence, entity, hide_mask)) {
        do_hide();
        return false;
    }
    if (refresh_labels) {
        update_label();
    }
    auto nodes = nodes_storage_t();
    auto buffer = std::array<std::byte, 1024 * 32>();
    auto pool = std::pmr::monotonic_buffer_resource(buffer.data(), buffer.size());
    auto allocator = std::pmr::polymorphic_allocator<char>(&pool);

    if (depth >= 1 && expanded) {
        while (children()) {
            auto node = safe_detach(0);
            nodes.emplace(&node->get_entity(), std::move(node));
        }
        auto get_or_create_child = [&](entity_t &entity, presence_t *presence) -> presence_item_ptr_t {
            auto it = nodes.find(&entity);
            if (it != nodes.end() && &it->second->entity == &entity) {
                auto node = std::move(it->second);
                nodes.erase(it);
                return node;
            }
            auto item = make_item(*this, entity, presence);
            item->update_label();
            return item;
        };

        int i = 0, j = 0;
        auto sorted_childen = make_sorted(entity.get_children(), device, allocator);
        for (auto &e : sorted_childen) {
            auto p = e->get_presence(&device);
            if (!is_hidden(p, *e, hide_mask)) {
                auto item = get_or_create_child(*e, p).detach();
                reparent(item, j++);
                item->show(hide_mask, refresh_labels, depth - 1);
            }
            ++i;
        }
    }
    tree()->redraw();
    return true;
}

void presence_item_t::show_child(model::entity_t &child_entity, std::uint32_t mask) {
    if (is_expanded()) {
        bool found = false;
        for (int i = 0; i < this->children(); ++i) {
            assert(dynamic_cast<presence_item_t *>(child(i)));
            auto c = static_cast<presence_item_t *>(child(i));
            if (&c->get_entity() == &child_entity) {
                auto p = c->get_presence();
                auto child_presence = child_entity.get_presence(&device);
                if (p != child_presence) {
                    auto child_holder = presence_item_ptr_t();
                    bool need_expand = c->is_expanded();
                    bool need_open = c->is_open();
                    if (!p) {
                        child_holder = safe_detach(i);
                    }
                    auto node = make_item(*this, c->get_entity(), child_presence);
                    for (int j = 0; child_holder && child_holder->children(); ++j) {
                        auto n = child_holder->deparent(0);
                        node->reparent(n, j);
                    }
                    insert_node(node, i);
                    node->show(mask, true, 0);
                    if (need_expand || need_open) {
                        node->open();
                        node->on_open();
                    }
                    if (!need_open) {
                        node->close();
                    }
                }
                found = true;
                break;
            }
        }
        if (!found) {
            show(mask, true, 1);
        }
    } else if (children() == 0) {
        populate_dummy_child();
    }
}

void presence_item_t::update_label() {
    using allocator_t = std::pmr::polymorphic_allocator<char>;
    using string_t = std::basic_string<char, std::char_traits<char>, allocator_t>;
    auto buffer = std::array<std::byte, 1024 * 32>();
    auto pool = std::pmr::monotonic_buffer_resource(buffer.data(), buffer.size());
    auto allocator = allocator_t(&pool);

    auto color = get_color();
    auto node_label = string_t(allocator);
    auto it = std::back_inserter(node_label);
    if (!entity.get_parent()) { // F::folder
        auto folder_presence = static_cast<model::folder_info_t *>(presence);
        auto folder = folder_presence->get_folder();
        auto folder_label = folder->get_label();
        node_label = folder_label;
        if (supervisor.get_app_config().fltk_config.display_folder_id) {
            auto folder_id = folder->get_id();
            fmt::format_to(it, ", {}", folder_id);
        }
    } else {
        auto name = entity.get_path()->get_filename();
        node_label = string_t(name, allocator);
    }

    auto is_folder = !entity.get_parent();
    auto has_children = entity.get_children().size() > 0;
    // if (features & (F::directory | F::folder)) {
    if (is_folder || has_children) {
        auto p = presence ? presence : entity.get_best();
        auto &ps = p->get_stats();
        auto &es = entity.get_stats();
        auto has_size = ps.size || is_folder;
        if (es.entities && has_size && (ps.cluster_presences != es.entities)) {
            double share = (100.0 * ps.cluster_presences) / es.entities;
            fmt::format_to(it, " ({}{:.2f}%)", symbols::synchronizing, share);
        }
        if ((ps.available_presences != ps.presences) && (&device == supervisor.get_cluster()->get_device())) {
            double share = (100.0 * ps.available_presences) / ps.presences;
            fmt::format_to(it, " ({}{:.2f}%)", symbols::scanning, share);
        }
    }

    labelfgcolor(color);
    label(node_label.data());
}

Fl_Color presence_item_t::get_color() const {
    auto &cfg = supervisor.get_app_config().fltk_config;
    if (cfg.display_colorized) {
        if (!presence) {
            return FL_DARK_RED; // F::missing
        }
        auto f = presence->get_features();
        if (f & F::deleted) {
            return FL_DARK1;
        } else if (f & F::symlink) {
            return FL_DARK_BLUE;
        } else if (f & F::unreachable) {
            return FL_RED;
        }
        if (f & F::folder) {
            auto fi = static_cast<folder_info_t *>(presence);
            if (fi->get_folder()->is_suspended()) {
                return FL_RED;
            }
        }
        auto &ps = presence->get_stats();
        auto &s = presence->get_entity()->get_stats();
        auto in_sync = ps.cluster_presences == s.entities;
        if (in_sync) {
            return FL_DARK_GREEN;
        }
    }
    return FL_BLACK;
}

presence_item_ptr_t presence_item_t::safe_detach(int child_index) {
    auto item = presence_item_ptr_t();
    auto child = deparent(child_index);
    if (child) {
        auto presence_item = dynamic_cast<presence_item_t *>(child);
        if (!presence_item) {
            delete child;
        }
        item = presence_item_ptr_t(presence_item, false);
    }
    return item;
}

void presence_item_t::insert_node(presence_item_ptr_t node, int position) {
    auto tmp_node = insert(prefs(), "", position);
    auto ptr = node.detach();
    auto e = &ptr->entity;
    if (e->get_children().size() && ptr->children() == 0 && !ptr->is_expanded()) {
        if (e->get_children().size() > 0) {
            ptr->populate_dummy_child();
        }
    }
    replace_child(tmp_node, ptr);
}

bool presence_item_t::is_expanded() const { return expanded; }

void presence_item_t::on_delete() noexcept {
    presence = {};
    deleted = true;
}

void presence_item_t::on_update() noexcept {
    if (presence) {
        if (presence->get_features() & F::directory && children() == 0 && !is_expanded()) {
            if (presence->get_children().size() > 0) {
                populate_dummy_child();
            }
        }
    }
    parent_t::on_update();
}

void presence_item_t::on_model_update(updates_monitor_t &monitor) noexcept { monitor.on_update(entity); }
