// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2025-2026 Ivan Baidakou

#pragma once

#include "model/misc/stats.h"
#include "utils/path.h"
#include "model/device.h"
#include "syncspirit-export.h"

#include <string_view>
#include <set>
#include <type_traits>
#include <vector>
#include <memory.h>

namespace syncspirit::model {

struct entity_t;
using entity_ptr_t = model::intrusive_ptr_t<entity_t>;

struct presence_t;
struct file_info_t;
using presence_ptr_t = model::intrusive_ptr_t<presence_t>;
struct cluster_file_presence_t;

struct file_entity_t;

struct SYNCSPIRIT_API entities_monitor_t {
    virtual void on_update(const entity_t &entity) noexcept = 0;
    virtual void on_delete(entity_t &entity) noexcept = 0;
};

struct SYNCSPIRIT_API entity_t : model::augmentable_t {
    struct SYNCSPIRIT_API name_comparator_t {
        using is_transparent = std::true_type;
        bool operator()(const entity_ptr_t &lhs, const entity_ptr_t &rhs) const noexcept;
        bool operator()(const entity_ptr_t &lhs, const std::string_view rhs) const noexcept;
        bool operator()(const std::string_view lhs, const entity_ptr_t &rhs) const noexcept;
    };
    using children_t = std::set<entity_ptr_t, name_comparator_t>;
    using presences_t = std::vector<presence_ptr_t>;
    using outdated_devices_t = std::pmr::vector<const device_t *>;

    entity_t(utils::path_ptr_t path, entity_t *parent = nullptr) noexcept;
    virtual ~entity_t();

    const utils::path_ptr_t &get_path() const noexcept;

    presence_t *get_presence(const model::device_t *device) noexcept;

    children_t &get_children() noexcept;

    inline entity_t *get_parent() noexcept { return parent; }
    inline const entity_t *get_parent() const noexcept { return parent; }
    file_info_t *get_best() noexcept;

    void add_child(entity_t &child) noexcept;
    entity_t *get_or_create_child(std::string_view name) noexcept;
    void add_presense(presence_t &) noexcept;
    void remove_presense(presence_t &) noexcept;
    const entity_stats_t &get_stats() noexcept;
    const presences_t &get_presences() const noexcept;

  protected:
    friend struct bulk_loader_t;
    friend struct presence_t;
    friend struct file_info_t;
    friend struct file_entity_t;
    friend struct folder_entity_t;
    friend struct cluster_file_presence_t;

    void reset_best(file_info_t *candidate = nullptr) noexcept;
    void forget_parent() noexcept;
    void clear_children() noexcept;
    void set_parent(entity_t *parent) noexcept;
    void commit(const utils::path_t &path, const model::device_t *device) noexcept;
    cluster_t &get_cluster() noexcept;
    virtual entity_ptr_t create_child(std::string_view name) noexcept;
    void push_stats(const file_diff_t &diff, presence_t &presence, const outdated_devices_t &) noexcept;

    inline entities_monitor_t *get_monitor() noexcept {
        auto e = this;
        while (e->parent) {
            e = e->parent;
        }
        return e->entities_monitor;
    }

    entity_t *parent;
    presences_t presences;
    utils::path_ptr_t path;
    children_t children;
    entity_stats_t statistics;
    file_info_t *best{nullptr};
    entities_monitor_t *entities_monitor;
};

} // namespace syncspirit::model
