// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2019-2025 Ivan Baidakou

#pragma once

#include <cstdint>
#include "misc/augmentation.h"
#include "device.h"
#include "file_info.h"
#include "proto/proto-fwd.hpp"
#include "syncspirit-export.h"
#include "utils/bytes.h"
#include <boost/outcome.hpp>

namespace syncspirit::model {

namespace outcome = boost::outcome_v2;

struct folder_t;
using folder_ptr_t = intrusive_ptr_t<folder_t>;

struct folder_info_t;
using folder_info_ptr_t = intrusive_ptr_t<folder_info_t>;

struct SYNCSPIRIT_API folder_info_t final : augmentable_t {

    struct decomposed_key_t {
        static constexpr size_t folder_data_length = uuid_length + 1;

        decomposed_key_t(utils::bytes_view_t reduced_key, utils::bytes_view_t folder_uuid,
                         utils::bytes_view_t folder_info_id);
        decomposed_key_t(const decomposed_key_t &) = default;
        decomposed_key_t(decomposed_key_t &&) = default;

        inline utils::bytes_view_t const device_key() {
            return utils::bytes_view_t(device_key_raw, device_id_t::data_length);
        }
        inline utils::bytes_view_t const folder_key() {
            return utils::bytes_view_t(folder_key_raw, folder_data_length);
        }

        utils::bytes_view_t folder_info_id;
        unsigned char device_key_raw[device_id_t::data_length];
        unsigned char folder_key_raw[folder_data_length];
    };

    static decomposed_key_t decompose_key(utils::bytes_view_t key);

    static outcome::result<folder_info_ptr_t> create(utils::bytes_view_t key, const db::FolderInfo &data,
                                                     const device_ptr_t &device_, const folder_ptr_t &folder_) noexcept;
    static outcome::result<folder_info_ptr_t> create(const bu::uuid &uuid, const db::FolderInfo &data,
                                                     const device_ptr_t &device_, const folder_ptr_t &folder_) noexcept;
    utils::bytes_view_t get_key() const noexcept;
    utils::bytes_view_t get_uuid() const noexcept;

    bool operator==(const folder_info_t &other) const noexcept;
    bool operator!=(const folder_info_t &other) const noexcept { return !(*this == other); }

    void add_relaxed(const file_info_ptr_t &file_info) noexcept;
    bool add_strict(const file_info_ptr_t &file_info) noexcept;
    void serialize(db::FolderInfo &storage) const noexcept;
    utils::bytes_t serialize() const noexcept;

    inline std::uint64_t get_index() const noexcept { return index; }
    void set_index(std::uint64_t value) noexcept;

    inline device_t *get_device() const noexcept { return device; }
    inline folder_t *get_folder() const noexcept { return folder; }
    inline std::int64_t get_max_sequence() const noexcept { return max_sequence; }
    inline file_infos_map_t &get_file_infos() noexcept { return file_infos; }
    inline const file_infos_map_t &get_file_infos() const noexcept { return file_infos; }

    bool is_introduced_by(const model::device_id_t &device) const noexcept;
    utils::bytes_view_t get_introducer_device_key() const noexcept;

    inline const utils::metadata_comparator_t &get_metadata_comparator() const noexcept { return metadata_comparator; }
    inline void set_metadata_comparator(utils::metadata_comparator_t &&value) noexcept {
        metadata_comparator = std::move(value);
    }
    bool is_unique(file_info_t &) const noexcept;

  private:
    folder_info_t(utils::bytes_view_t key, const device_ptr_t &device_, const folder_ptr_t &folder_) noexcept;
    folder_info_t(const bu::uuid &uuid, const device_ptr_t &device_, const folder_ptr_t &folder_) noexcept;
    void assign_fields(const db::FolderInfo &data) noexcept;

    static const constexpr auto data_length = uuid_length * 2 + device_id_t::digest_length + 1;

    unsigned char key[data_length];

    std::uint64_t index;
    std::int64_t max_sequence;
    utils::bytes_t introducer_device_key;
    device_t *device;
    folder_t *folder;
    file_infos_map_t file_infos;
    utils::metadata_comparator_t metadata_comparator;
};

using folder_info_ptr_t = intrusive_ptr_t<folder_info_t>;

struct SYNCSPIRIT_API folder_infos_map_t : public generic_map_t<folder_info_ptr_t, 3> {
    folder_info_ptr_t by_uuid(utils::bytes_view_t uuid) const noexcept;
    folder_info_ptr_t by_device(const device_t &device) const noexcept;
    folder_info_ptr_t by_device_id(utils::bytes_view_t device_id) const noexcept;
    folder_info_ptr_t by_device_key(utils::bytes_view_t device_id) const noexcept;
};

using uuid_folder_infos_map_t = std::unordered_map<utils::bytes_view_t, folder_info_t *>;

}; // namespace syncspirit::model
