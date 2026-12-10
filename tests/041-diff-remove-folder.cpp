// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2024-2026 Ivan Baidakou

#include "test-utils.h"
#include "diff-builder.h"

#include "model/cluster.h"

using namespace syncspirit;
using namespace syncspirit::model;
using namespace syncspirit::proto;
using namespace syncspirit::test;

TEST_CASE("remove folder", "[model]") {
    test::init_logging();

    auto my_id = device_id_t::from_string("KHQNO2S-5QSILRK-YX4JZZ4-7L77APM-QNVGZJT-EKU7IFI-PNEPBMY-4MXFMQD").value();
    auto peer_id = device_id_t::from_string("VUV42CZ-IQD5A37-RPEBPM4-VVQK6E4-6WSKC7B-PVJQHHD-4PZD44V-ENC6WAZ").value();

    auto my_device = device_ptr_t{};
    my_device = new model::local_device_t(my_id, "my-device", "my-device");
    auto peer_device = device_t::create(peer_id, "peer-device").value();

    auto cluster = cluster_ptr_t(new cluster_t(my_device, 1));
    auto sequencer = make_sequencer(4);
    auto &devices = cluster->get_devices();
    devices.put(my_device);
    devices.put(peer_device);

    auto builder = diff_builder_t(*cluster);
    SECTION("files & blocks removal") {
        REQUIRE(builder.upsert_folder("f1", "some/path-1", "my-label-1")
                    .upsert_folder("f2", "some/path-2", "my-label-2")
                    .apply());
        REQUIRE(builder.share_folder(peer_id.get_sha256(), "f1").apply());

        auto &blocks_map = cluster->get_blocks();
        auto b1 = [&]() {
            auto bi = proto::BlockInfo();
            proto::set_hash(bi, utils::sha256_digest(as_bytes("1")).value());
            proto::set_size(bi, 5);
            auto block = block_info_t::create(bi).assume_value();
            blocks_map.put(block);
            return block;
        }();
        auto b2 = [&]() {
            auto bi = proto::BlockInfo();
            proto::set_hash(bi, utils::sha256_digest(as_bytes("2")).value());
            proto::set_size(bi, 5);
            auto block = block_info_t::create(bi).assume_value();
            blocks_map.put(block);
            return block;
        }();
        auto b3 = [&]() {
            auto bi = proto::BlockInfo();
            proto::set_hash(bi, utils::sha256_digest(as_bytes("3")).value());
            proto::set_size(bi, 5);
            auto block = block_info_t::create(bi).assume_value();
            blocks_map.put(block);
            return block;
        }();

        auto f1 = cluster->get_folders().by_id("f1");
        auto f2 = cluster->get_folders().by_id("f2");
        auto fi_1_peer = f1->get_folder_info(*peer_device);
        auto fi_1_mine = f1->get_folder_info(*my_device);
        auto fi_2_mine = f2->get_folder_info(*my_device);

        auto file_1 = [&]() {
            proto::FileInfo pr_fi;
            proto::set_name(pr_fi, "a.txt");
            proto::set_block_size(pr_fi, 5ul);
            proto::set_size(pr_fi, 5ul);
            proto::set_sequence(pr_fi, 15ul);
            auto &v = proto::get_version(pr_fi);
            proto::add_counters(v, proto::Counter(peer_device->device_id().get_uint(), 0));

            auto b_hash = utils::sha256_digest(as_bytes("1")).value();
            auto &b = proto::add_blocks(pr_fi);
            proto::set_hash(b, b_hash);
            proto::set_size(b, 5);

            auto fi = file_info_t::create(sequencer->next_uuid(), pr_fi, fi_1_peer).value();
            fi->assign_block(b1.get(), 0);
            fi_1_peer->add_file(*fi);
            fi->commit({});
            return fi;
        }();

        auto file_2 = [&]() {
            proto::FileInfo pr_fi;
            proto::set_name(pr_fi, "b.txt");
            proto::set_block_size(pr_fi, 5ul);
            proto::set_size(pr_fi, 5ul);
            auto &v = proto::get_version(pr_fi);
            proto::set_sequence(pr_fi, 15ul);
            proto::add_counters(v, proto::Counter(peer_device->device_id().get_uint(), 0));

            auto b_hash = utils::sha256_digest(as_bytes("2")).value();
            auto &b = proto::add_blocks(pr_fi);
            proto::set_hash(b, b_hash);
            proto::set_size(b, 5);

            auto fi = file_info_t::create(sequencer->next_uuid(), pr_fi, fi_1_mine).value();
            fi->assign_block(b2.get(), 0);
            fi_1_mine->add_file(*fi);
            fi->commit({});
            return fi;
        }();

        auto file_3 = [&]() {
            proto::FileInfo pr_fi;
            proto::set_name(pr_fi, "c.txt");
            proto::set_block_size(pr_fi, 5ul);
            proto::set_size(pr_fi, 5ul);
            proto::set_sequence(pr_fi, 15ul);
            auto &v = proto::get_version(pr_fi);
            proto::add_counters(v, proto::Counter(peer_device->device_id().get_uint(), 0));

            auto b_hash = utils::sha256_digest(as_bytes("3")).value();
            auto &b = proto::add_blocks(pr_fi);
            proto::set_hash(b, b_hash);
            proto::set_size(b, 5);

            auto fi = file_info_t::create(sequencer->next_uuid(), pr_fi, fi_2_mine).value();
            fi->assign_block(b3.get(), 0);
            fi_2_mine->add_file(*fi);
            fi->commit({});
            return fi;
        }();

        REQUIRE(cluster->get_blocks().size() == 3);
        REQUIRE(cluster->get_devices().size() == 2);
        REQUIRE(cluster->get_folders().size() == 2);

        SECTION("never exchanged info with a peer (index == 0") {
            REQUIRE(builder.remove_folder(*f1).remove_folder(*f2).apply());
            CHECK(cluster->get_pending_folders().size() == 0);
            CHECK(cluster->get_blocks().size() == 0);
            CHECK(cluster->get_folders().size() == 0);
        }

        SECTION("peer has seen the folder (index != 0)") {
            fi_1_peer->set_index(123);
            fi_1_peer->add_file(*file_1);
            file_1->commit({});
            REQUIRE(builder.remove_folder(*f1).remove_folder(*f2).apply());
            CHECK(cluster->get_pending_folders().size() == 1);
            CHECK(cluster->get_blocks().size() == 0);
            CHECK(cluster->get_folders().size() == 0);
        }
    }

    SECTION("hierarchy removal") {
        REQUIRE(builder.upsert_folder("f1", "some/path-1", "my-label-1").apply());
        auto folder = cluster->get_folders().by_id("f1");
        auto local_folder = folder->get_folder_info(*cluster->get_device());
        auto sequence = local_folder->get_max_sequence();
        auto mk_dir = [&](std::string_view name) -> test::diff_builder_t {
            proto::FileInfo pr;
            proto::set_name(pr, name);
            proto::set_type(pr, proto::FileInfoType::DIRECTORY);
            auto &v = proto::get_version(pr);
            proto::add_counters(v, proto::Counter(peer_device->device_id().get_uint(), 0));
            return builder.local_update("f1", pr);
        };
        auto names = {"a", "a/02", "a/01", "a/03"};
        for (auto &name : names) {
            mk_dir(name);
        }
        REQUIRE(builder.apply());
        CHECK(test::count_children(*local_folder) == 4);

        auto ref = model::presence_ptr_t(local_folder);
        REQUIRE(builder.remove_folder(*folder).apply());
        CHECK(test::count_children(*local_folder) == 0);
    }
}
