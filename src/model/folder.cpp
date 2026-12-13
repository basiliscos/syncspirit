// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2019-2026 Ivan Baidakou

#include "folder.h"
#include "db/utils.h"
#include "db/prefix.h"
#include "proto/proto-helpers.h"
#include "misc/error_code.h"
#include "utils/format.hpp"
#include "utils/log.h"

namespace syncspirit::model {

static const constexpr char prefix = (char)(db::prefix::folder);

outcome::result<folder_ptr_t> folder_t::create(utils::bytes_view_t key, const db::Folder &folder) noexcept {
    if (key.size() != data_length) {
        return make_error_code(error_code_t::invalid_folder_key_length);
    }
    if (key[0] != prefix) {
        return make_error_code(error_code_t::invalid_folder_prefix);
    }

    auto ptr = folder_ptr_t();
    ptr = new folder_t(key);
    ptr->assign_fields(folder);
    return outcome::success(std::move(ptr));
}

outcome::result<folder_ptr_t> folder_t::create(const bu::uuid &uuid, const db::Folder &folder) noexcept {
    auto ptr = folder_ptr_t();
    ptr = new folder_t(uuid);
    ptr->assign_fields(folder);
    return outcome::success(std::move(ptr));
}

folder_t::folder_t(utils::bytes_view_t key_) noexcept
    : entity_t(new utils::path_t()), synchronizing{false}, suspended{false} {
    std::copy(key_.begin(), key_.end(), key);
}

folder_t::folder_t(const bu::uuid &uuid) noexcept
    : entity_t(new utils::path_t()), synchronizing{false}, suspended{false} {
    key[0] = prefix;
    std::copy(uuid.begin(), uuid.end(), key + 1);
}

void folder_t::assign_fields(const db::Folder &item) noexcept {
    folder_data_t::assign_fields(item);

    auto matchers_sz = db::get_file_matcher_size(item);
    file_matchers.clear();
    file_matchers.reserve(matchers_sz);

    for (std::size_t i = 0; i < matchers_sz; ++i) {
        auto &db = db::get_file_matcher(item, i);
        auto pattern = db::get_pattern(db);
        auto fm = file_matcher_t(std::string(pattern), db::get_mode(db), db::get_ignore_case(db));
        auto compile_err = fm.compile();
        if (compile_err.code) {
            spdlog::warn("({}) file matcher {} '{}' compilation error at {}: {}", label, i + 1, fm.get_pattern(),
                         compile_err.error_offset, compile_err.code);
        }
        file_matchers.push_back(std::move(fm));
    }
}

utils::bytes_view_t folder_t::get_uuid() const noexcept { return utils::bytes_view_t(key + 1, uuid_length); }

void folder_t::assign_cluster(const cluster_ptr_t &cluster_) noexcept { cluster = cluster_.get(); }

utils::bytes_t folder_t::serialize() noexcept {
    auto r = db::Folder();
    serialize(r);
    return db::encode(r);
}

void folder_t::serialize(syncspirit::db::Folder &dest) const noexcept {
    folder_data_t::serialize_data(dest);
    for (std::size_t i = 0; i < file_matchers.size(); ++i) {
        auto &fm = file_matchers[i];
        auto db = db::FileMatcher();
        db::set_pattern(db, std::string(fm.get_pattern()));
        db::set_mode(db, fm.get_mode());
        db::set_ignore_case(db, fm.get_ignore_case());
        db::add_file_matcher(dest, std::move(db));
    }
}

auto folder_t::is_shared_with(const model::device_t &device) const noexcept -> folder_info_t * {
    for (auto p : presences) {
        if (p->get_device()->device_id() == device.device_id()) {
            return static_cast<folder_info_t *>(p.get());
        }
    }

    return {};
}

std::optional<proto::Folder> folder_t::generate(const model::device_t &device) const noexcept {
    if (!is_shared_with(device)) {
        return {};
    }

    proto::Folder r;
    proto::set_id(r, id);
    proto::set_label(r, label);
    proto::set_read_only(r, folder_type == db::FolderType::send);
    proto::set_ignore_permissions(r, ignore_permissions);
    proto::set_ignore_delete(r, ignore_delete);
    proto::set_disable_temp_indexes(r, true);
    proto::set_paused(r, paused);

    for (auto p : presences) {
        auto &fi = *static_cast<folder_info_t *>(p.get());
        auto &d = *fi.get_device();
        auto introducer = d.is_introducer();
        auto &pd = proto::add_devices(r);
        proto::set_id(pd, d.device_id().get_sha256());
        proto::set_name(pd, d.get_name());
        proto::set_compression(pd, d.get_compression());
        if (auto cn = d.get_cert_name(); cn) {
            proto::set_cert_name(pd, cn.value());
        }
        std::int64_t max_seq = fi.get_max_sequence();
        proto::set_max_sequence(pd, max_seq);
        proto::set_index_id(pd, fi.get_index());
        proto::set_introducer(pd, introducer);
        proto::set_skip_introduction_removals(pd, d.get_skip_introduction_removals());
        spdlog::trace(
            "folder_t::generate (==>), folder = {} (index = 0x{:x}), device = {} (introducer: {}), max_seq = {}", label,
            fi.get_index(), d.device_id(), introducer, max_seq);
    }
    return r;
}

const pt::ptime &folder_t::get_scan_start() const noexcept { return scan_start; }
void folder_t::set_scan_start(const pt::ptime &value) noexcept { scan_start = value; }
const pt::ptime &folder_t::get_scan_finish() const noexcept { return scan_finish; }
void folder_t::set_scan_finish(const pt::ptime &value) noexcept {
    assert(!scan_start.is_not_a_date_time());
    assert(scan_start <= value);
    scan_finish = value;
}

bool folder_t::is_scanning() const noexcept {
    if (scan_start.is_not_a_date_time()) {
        return false;
    }
    if (scan_finish.is_not_a_date_time()) {
        return true;
    }
    return scan_start > scan_finish;
}

bool folder_t::is_synchronizing() const noexcept { return synchronizing > 0; }

void folder_t::adjust_synchronization(std::int_fast32_t delta) noexcept {
    synchronizing += delta;
    assert(synchronizing >= 0);
}

void folder_t::mark_suspended(bool value, const std::error_code &ec) noexcept {
    suspended = value;
    suspend_reason = ec;
    assert(!(!value && ec));
}

bool folder_t::is_suspended() const noexcept { return suspended; }

auto folder_t::get_suspend_reason() const noexcept -> const std::error_code & { return suspend_reason; }

file_matchers_t &folder_t::get_file_matchers() noexcept { return file_matchers; }

bool folder_t::accept(std::string_view relative_path) const noexcept {
    for (auto &fm : file_matchers) {
        auto mode = fm.match(relative_path);
        if (mode == file_match_t::accept) {
            return true;
        } else if (mode == file_match_t::ignore) {
            return false;
        }
    }
    return false;
}

folder_info_t *folder_t::get_folder_info(const device_t &device) noexcept {
    auto p = get_presence(&device);
    return static_cast<folder_info_t *>(p);
}

folder_info_t *folder_t::get_folder_info(utils::bytes_view_t device_sha256) noexcept {
    for (auto p : presences) {
        if (auto d = p->get_device(); d) {
            if (d->device_id().get_sha256() == device_sha256) {
                return static_cast<folder_info_t *>(p.get());
            }
        }
    }
    return nullptr;
}

folder_info_t *folder_t::get_folder_info_by_uuid(utils::bytes_view_t uuid) noexcept {
    for (auto p : presences) {
        auto fi = static_cast<folder_info_t *>(p.get());
        if (fi->get_uuid() == uuid) {
            return fi;
        }
    }
    return nullptr;
}

template <> SYNCSPIRIT_API utils::bytes_view_t get_index<0>(const folder_ptr_t &item) noexcept {
    return item->get_key();
}
template <> SYNCSPIRIT_API utils::bytes_view_t get_index<1>(const folder_ptr_t &item) noexcept {
    auto id = item->get_id();
    auto ptr = (unsigned char *)id.data();
    return {ptr, id.size()};
}

folder_ptr_t folders_map_t::by_id(std::string_view id) const noexcept {
    auto ptr = (unsigned char *)id.data();
    auto view = utils::bytes_view_t(ptr, id.size());
    return get<1>(view);
}

folder_ptr_t folders_map_t::by_key(utils::bytes_view_t key) const noexcept { return get<0>(key); }

} // namespace syncspirit::model
