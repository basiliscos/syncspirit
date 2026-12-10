// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2025-2026 Ivan Baidakou

#include "test-utils.h"
#include "diff-builder.h"

#include "model/cluster.h"

using namespace syncspirit;
using namespace syncspirit::model;
using namespace syncspirit::proto;
using namespace syncspirit::test;

TEST_CASE("remove folder", "[model]") {
    test::init_logging();

    auto buffer = std::array<std::byte, 1024 * 32>();
    auto pool = std::pmr::monotonic_buffer_resource(buffer.data(), buffer.size());
    auto allocator = std::pmr::polymorphic_allocator<char>(&pool);

    auto my_id = device_id_t::from_string("KHQNO2S-5QSILRK-YX4JZZ4-7L77APM-QNVGZJT-EKU7IFI-PNEPBMY-4MXFMQD").value();
    auto peer_id = device_id_t::from_string("VUV42CZ-IQD5A37-RPEBPM4-VVQK6E4-6WSKC7B-PVJQHHD-4PZD44V-ENC6WAZ").value();

    auto my_device = device_ptr_t{};
    my_device = new model::local_device_t(my_id, "my-device", "my-device");
    auto peer_device = device_t::create(peer_id, "peer-device").value();

    auto cluster = cluster_ptr_t(new cluster_t(my_device, 1));
    auto &blocks_map = cluster->get_blocks();
    auto sequencer = make_sequencer(4);
    auto &devices = cluster->get_devices();
    devices.put(my_device);
    devices.put(peer_device);

    auto path = utils::path_t::make_generic("a.txt");
    proto::FileInfo pr_fi;
    proto::set_name(pr_fi, "a.txt");
    proto::set_size(pr_fi, 5);
    proto::set_sequence(pr_fi, 5);
    auto &v = proto::get_version(pr_fi);
    proto::add_counters(v, proto::Counter(peer_device->device_id().get_uint(), 5));
    auto &b_1 = proto::add_blocks(pr_fi);
    proto::set_size(b_1, 5);
    proto::set_hash(b_1, utils::sha256_digest(as_bytes("12345")).value());

    auto b_2 = proto::BlockInfo();
    proto::set_size(b_2, 5);
    proto::set_hash(b_2, utils::sha256_digest(as_bytes("67890")).value());

    auto bi_1 = block_info_t::create(b_1).assume_value();
    blocks_map.put(bi_1);

    auto bi_2 = block_info_t::create(b_2).assume_value();
    blocks_map.put(bi_2);

    auto builder = diff_builder_t(*cluster);
    REQUIRE(builder.upsert_folder("f1", "some/path-1", "my-label-1").apply());
    REQUIRE(builder.share_folder(peer_id.get_sha256(), "f1").apply());

    auto folder = cluster->get_folders().by_id("f1");
    auto folder_peer = folder->get_folder_info(*peer_device);
    auto folder_local = folder->get_folder_info(*my_device);
    SECTION("with file-peer") {
        auto file_peer = file_info_t::create(sequencer->next_uuid(), pr_fi, folder_peer).value();
        file_peer->assign_block(bi_1.get(), 0);
        folder_peer->add_file(*file_peer);
        file_peer->commit({});

        SECTION("local update") {
            SECTION("content changes") {
                auto pr_local = pr_fi;
                SECTION("new content") {
                    proto::clear_blocks(pr_local);
                    proto::add_blocks(pr_local) = b_2;
                    REQUIRE(builder.local_update(folder->get_id(), pr_local).apply());
                    REQUIRE(folder_local->get_children().size() == 1);
                    auto f_local = folder_local->get_by_path(path);
                    CHECK(f_local->iterate_blocks(0).next() == bi_2);
                    CHECK(f_local->get_version().as_proto() != file_peer->get_version().as_proto());
                }
                SECTION("identical content (aka importing)") {
                    REQUIRE(builder.local_update(folder->get_id(), pr_local).apply());
                    REQUIRE(folder_local->get_children().size() == 1);
                    auto f_local = folder_local->get_by_path(path);
                    CHECK(f_local->iterate_blocks(0).next() == bi_1);
                    CHECK(f_local->get_version().as_proto() == file_peer->get_version().as_proto());
                }
                SECTION("after suspending") {
                    REQUIRE(builder.suspend(*folder).local_update(folder->get_id(), pr_local).apply());
                    REQUIRE(folder_local->get_children().size() == 0);
                }
                SECTION("after removing") {
                    auto fl = model::folder_info_ptr_t(folder_local);
                    REQUIRE(builder.remove_folder(*folder).local_update(folder->get_id(), pr_local).apply());
                    REQUIRE(fl->get_children().size() == 0);
                }
                SECTION("type change") {
                    proto::clear_blocks(pr_local);
                    auto pr_2 = pr_local;
                    proto::set_name(pr_2, "b.txt");
                    REQUIRE(
                        builder.local_update(folder->get_id(), pr_local).local_update(folder->get_id(), pr_2).apply());
                    auto children = &folder_local->get_children();
                    REQUIRE(children->size() == 2);
                    auto f_1 = static_cast<model::file_info_t *>(children->at(0));
                    auto f_2 = static_cast<model::file_info_t *>(children->at(1));
                    CHECK(f_1->get_name()->get_filename() == "a.txt");
                    CHECK(f_2->get_name()->get_filename() == "b.txt");

                    proto::set_type(pr_2, proto::FileInfoType::DIRECTORY);
                    REQUIRE(builder.local_update(folder->get_id(), pr_2).apply());
                    children = &folder_local->get_children();
                    CHECK(children->at(0) == f_2);
                    CHECK(children->at(1) == f_1);
                }
            }
        }

        SECTION("remote copy") {
            SECTION("all ok") {
                REQUIRE(builder.remote_copy(*file_peer, *folder_peer).apply());
                REQUIRE(folder_local->get_children().size() == 1);
            }
            SECTION("after unsharing") {
                REQUIRE(builder.unshare_folder(*folder_peer).remote_copy(*file_peer, *folder_peer).apply());
                REQUIRE(folder_local->get_children().size() == 0);
            }
            SECTION("after suspending") {
                REQUIRE(builder.suspend(*folder).remote_copy(*file_peer, *folder_peer).apply());
                REQUIRE(folder_local->get_children().size() == 0);
            }
            SECTION("after removing") {
                auto fl = model::folder_info_ptr_t(folder_local);
                REQUIRE(builder.remove_folder(*folder).remote_copy(*file_peer, *folder_peer).apply());
                REQUIRE(fl->get_children().size() == 0);
            }
        }
    }

    SECTION("remote win") {
        REQUIRE(builder.local_update(folder->get_id(), pr_fi).apply());
        auto file_local = folder_local->get_by_path(path);
        REQUIRE(file_local);

        auto pr_fi_remote = file_local->as_proto();
        auto &v_r = proto::get_version(pr_fi_remote);
        auto &c_r = proto::get_counters(v_r, 0);
        proto::set_value(c_r, 3);
        proto::set_id(c_r, proto::get_id(c_r) + 1);

        auto file_peer = file_info_t::create(sequencer->next_uuid(), pr_fi_remote, folder_peer).value();
        file_peer->assign_block(bi_1.get(), 0);
        folder_peer->add_file(*file_peer);
        file_peer->commit({});

        REQUIRE(folder_local->get_children().size() == 1);

        SECTION("all ok") {
            auto l1_uuid = utils::bytes_t(file_local->get_uuid());
            auto l1_seq = file_local->get_sequence();
            REQUIRE(builder.advance(*file_peer, *folder_peer).apply());
            REQUIRE(folder_local->get_children().size() == 2);

            auto l2_uuid = file_local->get_uuid();
            auto l2_seq = file_local->get_sequence();
            CHECK(l1_uuid == l2_uuid);
            CHECK(l1_seq < l2_seq);
            CHECK(file_local->get_version().identical_to(file_peer->get_version()));
            CHECK(*file_local->get_name() == path);

            auto path_new = file_peer->make_conflicting_name(allocator);
            auto l_new = folder_local->get_by_path(path_new);
            CHECK(l_new);
        }
        SECTION("after unsharing") {
            REQUIRE(builder.unshare_folder(*folder_peer).advance(*file_peer, *folder_peer).apply());
            CHECK(folder_local->get_children().size() == 1);
        }
        SECTION("after suspending") {
            REQUIRE(builder.suspend(*folder).advance(*file_peer, *folder_peer).apply());
            CHECK(folder_local->get_children().size() == 1);
        }
        SECTION("after removing") {
            auto fl = model::folder_info_ptr_t(folder_local);
            REQUIRE(builder.remove_folder(*folder).remote_copy(*file_peer, *folder_peer).apply());
            CHECK(fl->get_children().size() == 0);
        }
    }
}
