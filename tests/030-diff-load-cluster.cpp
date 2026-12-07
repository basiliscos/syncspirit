// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2019-2026 Ivan Baidakou

#include "test-utils.h"
#include "model/cluster.h"
#include "model/misc/sequencer.h"
#include "model/diff/load/blocks.h"
#include "model/diff/load/devices.h"
#include "model/diff/load/ignored_devices.h"
#include "model/diff/load/ignored_folders.h"
#include "model/diff/load/file_infos.h"
#include "model/diff/load/folder_infos.h"
#include "model/diff/load/folders.h"
#include "model/diff/load/pending_devices.h"
#include "db/prefix.h"
#include <algorithm>

using namespace syncspirit;
using namespace syncspirit::model;
using namespace syncspirit::proto;
using namespace syncspirit::test;

TEST_CASE("loading cluster (base)", "[model]") {
    auto my_id = device_id_t::from_string("KHQNO2S-5QSILRK-YX4JZZ4-7L77APM-QNVGZJT-EKU7IFI-PNEPBMY-4MXFMQD").value();
    auto my_device = device_t::create(my_id, "my-device").value();
    auto cluster = cluster_ptr_t(new cluster_t(my_device, 1));
    auto controller = make_apply_controller(cluster);
    auto sequencer = make_sequencer(4);
    CHECK(cluster);

    auto self_key = my_device->get_key();
    auto self_data = my_device->serialize();

    SECTION("local device") {
        diff::load::container_t devices;
        devices.emplace_back(diff::load::pair_t{self_key, self_data});
        auto diff = diff::cluster_diff_ptr_t(new diff::load::devices_t(devices));
        REQUIRE(diff->apply(*controller, {}));
        auto &devices_map = cluster->get_devices();
        REQUIRE(devices_map.size() == 1);
        auto self = devices_map.by_key(self_key);
        auto self_2 = devices_map.by_sha256(my_id.get_sha256());
        REQUIRE(self);
        REQUIRE(self_2);
        CHECK(self == my_device);
        CHECK(self_2 == self);
    }

    SECTION("devices") {
        auto prefix = (char)db::prefix::device;
        auto device_id = test::device_id2sha256("KUEQE66-JJ7P6AD-BEHD4ZW-GPBNW6Q-Y4C3K4Y-X44WJWZ-DVPIDXS-UDRJMA7");
        auto key = utils::bytes_t(device_id.size() + 1);
        key[0] = prefix;
        std::copy(device_id.begin(), device_id.end(), &key[1]);
        db::Device db_device;
        db::set_cert_name(db_device, "cn");
        db::set_name(db_device, "peer-name");

        device_ptr_t peer;

        SECTION("directly") { peer = device_t::create(key, db_device).value(); }

        SECTION("via diff (+ local device)") {
            auto data = db::encode(db_device);
            diff::load::container_t devices;
            devices.emplace_back(diff::load::pair_t{key, data});
            devices.emplace_back(diff::load::pair_t{self_key, self_data});
            auto diff = diff::cluster_diff_ptr_t(new diff::load::devices_t(devices));
            REQUIRE(diff->apply(*controller, {}));
            auto &devices_map = cluster->get_devices();
            REQUIRE(devices_map.size() == 2);
            peer = devices_map.by_key(key);
            auto peer_2 = devices_map.by_sha256(device_id);
            CHECK(peer_2 == peer);

            auto self = devices_map.by_key(my_device->get_key());
            auto self_2 = devices_map.by_sha256(my_id.get_sha256());
            CHECK(self == my_device);
            CHECK(self_2 == self);
        }

        REQUIRE(peer);
        CHECK(peer->get_name() == "peer-name");
        CHECK(peer->get_cert_name());
        CHECK(peer->get_cert_name().value() == "cn");
    }

    SECTION("blocks") {
        auto hash = utils::sha256_digest(as_bytes("12345")).value();
        auto bi = proto::BlockInfo();
        proto::set_size(bi, 5);
        proto::set_hash(bi, hash);

        auto block = block_info_t::create(bi).assume_value();
        auto key = make_key(block);
        auto db_block = db::BlockInfo{block->get_size()};

        auto target_block = block_info_ptr_t();

        SECTION("via diff") {
            auto blocks = diff::load::blocks_t::container_t();
            blocks.emplace_back(key, db_block);
            auto diff = diff::cluster_diff_ptr_t(new diff::load::blocks_t(blocks));
            REQUIRE(diff->apply(*controller, {}));
            auto &blocks_map = cluster->get_blocks();
            REQUIRE(blocks_map.size() == 1);
            target_block = blocks_map.by_hash(hash);
        }

        REQUIRE(target_block);
        CHECK(target_block->get_hash() == block->get_hash());
        CHECK(target_block->get_size() == block->get_size());
    }

    SECTION("ignored_devices") {
        db::SomeDevice db_device;
        db::set_name(db_device, "my-label");
        db::set_address(db_device, "tcp://127.0.0.1");

        auto device_id =
            device_id_t::from_string("KUEQE66-JJ7P6AD-BEHD4ZW-GPBNW6Q-Y4C3K4Y-X44WJWZ-DVPIDXS-UDRJMA7").value();

        auto id = ignored_device_t::create(device_id, db_device).value();
        auto key = id->get_key();
        auto data = id->serialize();

        SECTION("via diff") {
            diff::load::container_t devices;
            devices.emplace_back(diff::load::pair_t{key, data});
            auto diff = diff::cluster_diff_ptr_t(new diff::load::ignored_devices_t(devices));
            REQUIRE(diff->apply(*controller, {}));
            auto &map = cluster->get_ignored_devices();
            REQUIRE(map.size() == 1);

            auto target = map.by_sha256(device_id.get_sha256());
            REQUIRE(target);
            CHECK(target->get_device_id() == id->get_device_id());
            CHECK(target->get_key() == id->get_key());
        }
    }

    SECTION("unknown_devices") {
        db::SomeDevice db_device;
        db::set_name(db_device, "my-label");
        db::set_address(db_device, "tcp://127.0.0.1");

        auto device_id =
            device_id_t::from_string("KUEQE66-JJ7P6AD-BEHD4ZW-GPBNW6Q-Y4C3K4Y-X44WJWZ-DVPIDXS-UDRJMA7").value();

        auto id = pending_device_t::create(device_id, db_device).value();
        auto key = id->get_key();
        auto data = id->serialize();

        SECTION("via diff") {
            diff::load::container_t devices;
            devices.emplace_back(diff::load::pair_t{key, data});
            auto diff = diff::cluster_diff_ptr_t(new diff::load::pending_devices_t(devices));
            REQUIRE(diff->apply(*controller, {}));
            auto &map = cluster->get_pending_devices();
            REQUIRE(map.size() == 1);

            auto target = map.by_sha256(device_id.get_sha256());
            REQUIRE(target);
            CHECK(target->get_device_id() == id->get_device_id());
            CHECK(target->get_key() == id->get_key());
        }
    }

    SECTION("folders") {
        db::Folder db_folder;
        db::set_id(db_folder, "1234-5678");
        db::set_label(db_folder, "my-label");
        db::set_path(db_folder, "/my/path");

        auto uuid = sequencer->next_uuid();
        auto id = std::string("1234-5678");

        auto folder = folder_t::create(uuid, db_folder).value();

        SECTION("via diff") {
            auto data = db::encode(db_folder);
            diff::load::container_t folders;
            auto key = folder->get_key();
            folders.emplace_back(diff::load::pair_t{key, data});
            auto diff = diff::cluster_diff_ptr_t(new diff::load::folders_t(folders));
            REQUIRE(diff->apply(*controller, {}));
            auto &map = cluster->get_folders();
            REQUIRE(map.size() == 1);
            auto f1 = map.begin()->item;
            folder = map.by_key(key);
            REQUIRE(folder);
            REQUIRE(folder == map.by_id(id));
            CHECK(folder->get_cluster() == cluster.get());
        }

        REQUIRE(folder);
        CHECK(folder->get_id() == id);
        CHECK(folder->get_label() == "my-label");
        CHECK(folder->get_path().get_full_name() == "/my/path");
    }

    SECTION("ignored folders") {
        db::IgnoredFolder db_folder;
        db::set_label(db_folder, "my-label");

        auto folder = ignored_folder_t::create("folder-id", "my-label").value();
        auto key = folder->get_key();
        auto data = folder->serialize();

        auto target = ignored_folder_ptr_t();

        SECTION("directly") { target = ignored_folder_t::create(key, data).value(); }

        SECTION("via diff") {
            diff::load::container_t folders;
            folders.emplace_back(diff::load::pair_t{key, data});
            auto diff = diff::cluster_diff_ptr_t(new diff::load::ignored_folders_t(folders));
            REQUIRE(diff->apply(*controller, {}));
            auto &map = cluster->get_ignored_folders();
            REQUIRE(map.size() == 1);
            target = map.by_key(folder->get_id());
        }

        REQUIRE(target);

        CHECK(target->get_id() == folder->get_id());
        CHECK(folder->get_key() == folder->get_key());
        CHECK(folder->get_label() == folder->get_label());
    }
}

TEST_CASE("loading cluster (folder info)", "[model]") {
    auto my_id = device_id_t::from_string("KHQNO2S-5QSILRK-YX4JZZ4-7L77APM-QNVGZJT-EKU7IFI-PNEPBMY-4MXFMQD").value();
    auto my_device = device_t::create(my_id, "my-device").value();
    auto cluster = cluster_ptr_t(new cluster_t(my_device, 1));
    auto controller = make_apply_controller(cluster);
    auto sequencer = make_sequencer(4);
    CHECK(cluster);
    cluster->get_devices().put(my_device);

    db::Folder db_folder;
    db::set_id(db_folder, "1234-5678");
    db::set_label(db_folder, "my-label");
    db::set_path(db_folder, "/my/path");

    auto uuid = sequencer->next_uuid();
    auto folder = folder_t::create(uuid, db_folder).value();
    cluster->get_folders().put(folder);

    db::FolderInfo db_fi(2, 3, {});
    auto fi = folder_info_t::create(sequencer->next_uuid(), db_fi, my_device, folder).value();
    CHECK(fi);
    CHECK(fi->get_index() == 2ul);

    auto target = folder_info_ptr_t();

    SECTION("via diff") {
        auto folders = diff::load::folder_infos_t::container_t();
        auto key = fi->get_key();
        folders.emplace_back(fi->get_key(), db_fi);
        auto diff = diff::cluster_diff_ptr_t(new diff::load::folder_infos_t(std::move(folders)));
        REQUIRE(diff->apply(*controller, {}));
        auto &presences = folder->get_presences();
        REQUIRE(presences.size() == 2);
        target = static_cast<model::folder_info_t *>(presences.front().get());
        CHECK(target->get_uuid() == fi->get_uuid());
        CHECK(folder->get_folder_info(*my_device));
    }

    REQUIRE(target);
    CHECK(target->get_key() == fi->get_key());
    CHECK(target->get_uuid() == fi->get_uuid());
    CHECK(target->get_device() == fi->get_device());
    CHECK(target->get_folder() == fi->get_folder());
    CHECK(target->get_index() == fi->get_index());
    CHECK(target->get_max_sequence() == fi->get_max_sequence());
}

TEST_CASE("loading cluster (file info + block)", "[model]") {
    auto my_id = device_id_t::from_string("KHQNO2S-5QSILRK-YX4JZZ4-7L77APM-QNVGZJT-EKU7IFI-PNEPBMY-4MXFMQD").value();
    auto peer_id = device_id_t::from_string("VUV42CZ-IQD5A37-RPEBPM4-VVQK6E4-6WSKC7B-PVJQHHD-4PZD44V-ENC6WAZ").value();
    auto my_device = device_t::create(my_id, "my-device").value();
    auto peer_device = device_t::create(peer_id, "peer-device").value();
    auto cluster = cluster_ptr_t(new cluster_t(my_device, 1));
    auto controller = make_apply_controller(cluster);
    auto sequencer = make_sequencer(4);
    CHECK(cluster);
    cluster->get_devices().put(my_device);
    cluster->get_devices().put(peer_device);

    auto hash = utils::sha256_digest(as_bytes("12345")).value();
    auto bi = proto::BlockInfo();
    proto::set_size(bi, 5);
    proto::set_hash(bi, hash);
    auto block = block_info_t::create(bi).assume_value();
    auto &blocks_map = cluster->get_blocks();
    blocks_map.put(block);

    db::Folder db_folder;
    db::set_id(db_folder, "1234-5678");
    db::set_label(db_folder, "my-label");
    db::set_path(db_folder, "/my/path");

    auto uuid = sequencer->next_uuid();
    auto folder = folder_t::create(uuid, db_folder).value();
    folder->assign_cluster(cluster);
    cluster->get_folders().put(folder);

    db::FolderInfo db_folder_info(2, 3, {});
    auto folder_info = folder_info_t::create(sequencer->next_uuid(), db_folder_info, my_device, folder).value();
    CHECK(folder_info);
    CHECK(folder_info->get_index() == 2ul);

    SECTION("single file") {
        proto::FileInfo pr_fi;
        proto::set_name(pr_fi, "a.txt");
        proto::set_size(pr_fi, 55ul);
        proto::set_block_size(pr_fi, 5ul);
        proto::set_sequence(pr_fi, 5ul);
        auto &version = proto::get_version(pr_fi);
        proto::add_counters(version, proto::Counter(my_device->device_id().get_uint(), 0));
        for (size_t i = 0; i < 11; ++i) {
            proto::add_blocks(pr_fi, bi);
        }

        auto fi = file_info_t::create(sequencer->next_uuid(), pr_fi, folder_info).value();
        CHECK(fi);
        for (size_t i = 0; i < 11; ++i) {
            fi->assign_block(block.get(), i);
        }

        auto target = file_info_ptr_t();

        SECTION("directly") {
            auto data = fi->serialize(true);
            auto file_info_db = db::FileInfo();
            REQUIRE(db::decode(data, file_info_db) == 0);
            auto v = db::get_version(file_info_db);
            auto id = fi->get_full_id();
            auto key = utils::bytes_t(id.size() + 1);
            key[0] = db::prefix::file_info;
            std::copy(id.begin(), id.end(), key.data() + 1);
            target = file_info_t::create(key, file_info_db, std::move(folder_info)).value();
            REQUIRE(target);
            for (size_t i = 0; i < 11; ++i) {
                target->assign_block(block.get(), i);
            }
            CHECK(target->get_block_size() == 5ul);
            CHECK(target->iterate_blocks().get_total() == 11ul);
            CHECK(target->get_size() == 55ul);
            folder_info->add_file(*fi);
            fi->commit({});
        }

        SECTION("via diff") {
            diff::load::file_infos_t::container_t container;
            using item_t = decltype(container)::value_type;
            auto db = fi->as_db(true);
            auto id = fi->get_full_id();
            auto key = utils::bytes_t(id.size() + 1);
            key[0] = db::prefix::file_info;
            std::copy(id.begin(), id.end(), key.data() + 1);
            container.emplace_back(item_t{key, std::move(db)});
            auto diff = diff::cluster_diff_ptr_t(new diff::load::file_infos_t(std::move(container)));
            REQUIRE(diff->apply(*controller, {}));
            auto &presences = folder_info->get_children();
            REQUIRE(presences.size() == 1);
            target = static_cast<model::file_info_t *>(presences.front());
            REQUIRE(target);
            REQUIRE(target->iterate_blocks().get_total() == 11);
            REQUIRE(target->iterate_blocks().next()->get_hash() == block->get_hash());
        }

        CHECK(target->get_uuid() == fi->get_uuid());
        CHECK(target->get_name() == fi->get_name());
        CHECK(folder_info->get_max_sequence() == 5ul);
    }
    SECTION("file + dir") {
        proto::FileInfo pr_dir;
        proto::set_name(pr_dir, "dir");
        proto::set_type(pr_dir, proto::FileInfoType::DIRECTORY);
        proto::add_counters(proto::get_version(pr_dir), proto::Counter(my_device->device_id().get_uint(), 0));
        auto fi_dir = file_info_t::create(sequencer->next_uuid(), pr_dir, folder_info).value();

        proto::FileInfo pr_file;
        proto::set_name(pr_file, "dir/file");
        proto::set_type(pr_file, proto::FileInfoType::FILE);
        proto::add_counters(proto::get_version(pr_file), proto::Counter(my_device->device_id().get_uint(), 1));
        auto fi_file = file_info_t::create(sequencer->next_uuid(), pr_file, folder_info).value();

        diff::load::file_infos_t::container_t container;
        using item_t = decltype(container)::value_type;

        auto db_d = fi_dir->as_db(true);
        auto id_dir = fi_dir->get_full_id();
        auto key_dir = utils::bytes_t(id_dir.size() + 1);
        key_dir[0] = db::prefix::file_info;
        std::copy(id_dir.begin(), id_dir.end(), key_dir.data() + 1);

        auto db_file = fi_file->as_db(true);
        auto id_file = fi_file->get_full_id();
        auto key_file = utils::bytes_t(id_file.size() + 1);
        key_file[0] = db::prefix::file_info;
        std::copy(id_file.begin(), id_file.end(), key_file.data() + 1);

        SECTION("dir first") {
            container.emplace_back(item_t{key_dir, std::move(db_d)});
            container.emplace_back(item_t{key_file, std::move(db_file)});
        }
        SECTION("file first") {
            container.emplace_back(item_t{key_file, std::move(db_file)});
            container.emplace_back(item_t{key_dir, std::move(db_d)});
        }

        auto comparator = [](auto &a, auto &b) { return db::get_name(a.second) < db::get_name(b.second); };
        std::sort(container.begin(), container.end(), comparator);
        auto diff = diff::cluster_diff_ptr_t(new diff::load::file_infos_t(std::move(container)));
        REQUIRE(diff->apply(*controller, {}));

        auto path_dir = utils::path_t::make_generic("dir");
        auto path_file = utils::path_t::make_generic("dir/file");
        auto p_dir = folder_info->get_by_path(path_dir);
        auto p_file = folder_info->get_by_path(path_file);
        REQUIRE(p_dir);
        REQUIRE(p_file);
        CHECK(*p_dir->get_name() == path_dir);
        CHECK(*p_file->get_name() == path_file);
        CHECK(p_file->get_parent() == p_dir);
        CHECK(p_file->get_parent() == p_dir);
        CHECK(p_dir->get_parent() == folder_info);
        CHECK(p_dir->get_parent() == folder_info);
    }
}
