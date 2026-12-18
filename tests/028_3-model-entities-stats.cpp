// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Baidakou

#include <catch2/catch_all.hpp>
#include "test-utils.h"
#include "model/file_info.h"
#include "model/misc/sequencer.h"
#include "model/misc/folder_info_iterator.h"

using namespace syncspirit;
using namespace syncspirit::model;
using namespace syncspirit::test;

using F = model::presence_t::features_t;
using FT = proto::FileInfoType;
using es_t = model::entity_stats_t;

using Catch::Matchers::Matches;

namespace Catch {
template <> struct StringMaker<es_t> {
    static std::string convert(const es_t &value) { return fmt::format("e: {}/{}", value.entities, value.size); }
};
template <> struct StringMaker<presence_stats_t> {
    static std::string convert(const presence_stats_t &value) {
        return fmt::format("p[{}{}{}] {}/{}, seq.: {}, cluster: {}, avail: {} ", (value.own_available_flag ? "A" : "-"),
                           (value.own_cluster_flag ? "C" : "-"), (value.own_outdated_flag ? "O" : "-"), value.size,
                           value.presences, value.max_sequence, value.cluster_presences, value.available_presences);
    }
};
} // namespace Catch

TEST_CASE("entities & best of presences", "[model]") {
    auto local_id = device_id_t::from_string("KHQNO2S-5QSILRK-YX4JZZ4-7L77APM-QNVGZJT-EKU7IFI-PNEPBMY-4MXFMQD").value();
    auto local_device = device_t::create(local_id, "my-device").value();
    auto peer_id = device_id_t::from_string("VUV42CZ-IQD5A37-RPEBPM4-VVQK6E4-6WSKC7B-PVJQHHD-4PZD44V-ENC6WAZ").value();
    auto peer_device = device_t::create(peer_id, "peer-device").value();

    auto cluster = cluster_ptr_t(new cluster_t(local_device, 1));
    auto sequencer = make_sequencer(4);

    cluster->get_devices().put(local_device);
    cluster->get_devices().put(peer_device);

    db::Folder db_folder;
    db::set_id(db_folder, "1234-5678");
    db::set_label(db_folder, "my-label");
    db::set_path(db_folder, "/my/path");

    auto uuid = sequencer->next_uuid();
    auto folder = folder_t::create(uuid, db_folder).value();
    folder->assign_cluster(cluster);
    cluster->get_folders().put(folder);

    db::FolderInfo db_folder_info(2, 3, {});
    auto local_folder = folder_info_t::create(sequencer->next_uuid(), db_folder_info, local_device, folder).value();
    auto peer_folder = folder_info_t::create(sequencer->next_uuid(), db_folder_info, peer_device, folder).value();
    auto sequence = std::int64_t{1};

    auto mk_proto = [&](std::string_view name = "a.bin", std::uint64_t value = 10) -> proto::FileInfo {
        proto::FileInfo pr;
        proto::set_name(pr, name);
        proto::set_sequence(pr, ++sequence);
        auto device_id = local_id.get_uint();
        proto::add_counters(proto::get_version(pr), proto::Counter(device_id, value));
        return pr;
    };
    auto mk_file = [&](model::folder_info_t &folder_info, std::string_view name = "a.bin",
                       std::uint64_t value = 10) -> model::file_info_ptr_t {
        proto::FileInfo pr = mk_proto(name, value);
        return file_info_t::create(sequencer->next_uuid(), pr, &folder_info).value();
    };

    SECTION("empty folder-info") {
        CHECK(folder->get_best() == nullptr);
        CHECK(folder->get_best() == nullptr);
    }

    auto local_file = mk_file(*local_folder);
    local_folder->add_file(*local_file);
    local_file->commit({});
    auto file_entity = local_file->get_entity();
    REQUIRE(file_entity);
    CHECK(file_entity->get_best() == local_file.get());

    SECTION("same peer file") {
        auto peer_file = mk_file(*peer_folder);
        peer_folder->add_file(*peer_file);
        peer_file->commit({});
        CHECK(file_entity->is_best(*local_file));
    }
    SECTION("worse peer file") {
        auto peer_file = mk_file(*peer_folder, "a.bin", 9);
        peer_folder->add_file(*peer_file);
        peer_file->commit({});
        CHECK(file_entity->is_best(*local_file));
    }
    SECTION("better peer file") {
        auto peer_file = mk_file(*peer_folder, "a.bin", 11);
        peer_folder->add_file(*peer_file);
        peer_file->commit({});
        CHECK(file_entity->get_best()->get_version().identical_to(peer_file->get_version()));
        CHECK(file_entity->is_best(*peer_file));

        SECTION("rm peer file") {
            peer_file->forget_presence();
            CHECK(file_entity->is_best(*local_file));

            // add again
            auto peer_file = mk_file(*peer_folder, "a.bin", 12);
            peer_folder->add_file(*peer_file);
            peer_file->commit({});
            CHECK(file_entity->is_best(*peer_file));
        }
    }
    SECTION("updated local") {
        auto peer_file = mk_file(*peer_folder, "a.bin", 11);
        peer_folder->add_file(*peer_file);
        peer_file->commit({});
        CHECK(file_entity->is_best(*peer_file));

        auto lf_proto_2 = mk_proto("a.bin", 12);
        bu::uuid uuid;
        assign(uuid, local_file->get_uuid());
        auto lf_file_2 = file_info_t::create(uuid, lf_proto_2, local_folder).value();
        local_file->update(*lf_file_2);
        local_file->commit({});
        CHECK(file_entity->is_best(*local_file));
    }
}

enum OwnFlags : std::uint32_t {
    none = 0,
    cluster = 1 << 0,
    available = 1 << 1,
};

TEST_CASE("entity/presense stats", "[model]") {
    using F = OwnFlags;
    auto local_id = device_id_t::from_string("KHQNO2S-5QSILRK-YX4JZZ4-7L77APM-QNVGZJT-EKU7IFI-PNEPBMY-4MXFMQD").value();
    auto local_device = device_t::create(local_id, "my-device").value();
    auto peer_id = device_id_t::from_string("VUV42CZ-IQD5A37-RPEBPM4-VVQK6E4-6WSKC7B-PVJQHHD-4PZD44V-ENC6WAZ").value();
    auto peer_device = device_t::create(peer_id, "peer-device").value();

    auto cluster = cluster_ptr_t(new cluster_t(local_device, 1));
    auto sequencer = make_sequencer(4);

    cluster->get_devices().put(local_device);
    cluster->get_devices().put(peer_device);

    auto &blocks_map = cluster->get_blocks();

    db::Folder db_folder;
    db::set_id(db_folder, "1234-5678");
    db::set_label(db_folder, "my-label");
    db::set_path(db_folder, "/my/path");

    auto uuid = sequencer->next_uuid();
    auto folder = folder_t::create(uuid, db_folder).value();
    folder->assign_cluster(cluster);
    cluster->get_folders().put(folder);

    db::FolderInfo db_folder_info(2, 3, {});
    auto local_folder = folder_info_t::create(sequencer->next_uuid(), db_folder_info, local_device, folder).value();
    auto peer_folder = folder_info_t::create(sequencer->next_uuid(), db_folder_info, peer_device, folder).value();
    auto sequence = std::int64_t{1};

    auto mk_proto = [&](std::string_view name, std::int64_t size = 0, FT type = FT::DIRECTORY) -> proto::FileInfo {
        proto::FileInfo pr;
        proto::set_name(pr, name);
        proto::set_sequence(pr, sequence++);
        proto::set_type(pr, type);
        if (size) {
            auto data = std::string(size, 'x');
            auto b = test::append_block(pr, data);
            auto bi = model::block_info_t::create(b).value();
            blocks_map.put(bi);
        }
        auto device_id = peer_id.get_uint();
        proto::add_counters(proto::get_version(pr), proto::Counter(device_id, sequence));
        return pr;
    };
    auto mk_file = [&](std::string_view name, model::folder_info_t &folder_info, std::int64_t size = 0,
                       FT type = FT::DIRECTORY, bool add = true) -> model::file_info_ptr_t {
        proto::FileInfo pr = mk_proto(name, size, type);
        auto f = file_info_t::create(sequencer->next_uuid(), pr, &folder_info).value();
        if (size) {
            auto &b = proto::get_blocks(pr, 0);
            auto h = proto::get_hash(b);
            auto bi = blocks_map.by_hash(h);
            f->assign_block(bi.get(), 0);
        }
        f->mark_local(false);
        if (add) {
            folder_info.add_file(*f);
            f->commit({});
        }
        return f;
    };
    auto mk_local_file = [&](std::string_view name, std::int64_t size = 0, FT type = FT::DIRECTORY,
                             bool add = true) -> model::file_info_ptr_t {
        return mk_file(name, *local_folder, size, type, add);
    };
    auto mk_peer_file = [&](std::string_view name, std::int64_t size = 0, FT type = FT::DIRECTORY,
                            bool add = true) -> model::file_info_ptr_t {
        return mk_file(name, *peer_folder, size, type, add);
    };
    auto mk_stats = [](std::int64_t size, std::int64_t max_sequence, std::int32_t entities,
                       std::int32_t cluster_entities, std::int32_t available_entities,
                       std::uint32_t flags = OwnFlags::cluster) -> presence_stats_t {
        auto ps = presence_stats_t{size, max_sequence, entities, cluster_entities, available_entities};
        if (flags & OwnFlags::cluster) {
            ps.own_cluster_flag = 1;
        }
        if (flags & OwnFlags::available) {
            ps.own_available_flag = 1;
        }
        if (flags) {
            ps.own_outdated_flag = 1;
        }
        return ps;
    };
    auto copy_file = [&](model::file_info_t &source, std::int64_t new_size) {
        auto type = model::file_info_t::as_type(source.get_type());
        auto &fi = *source.get_folder_info();
        proto::FileInfo pr = mk_proto(source.get_name()->get_full_name(), new_size, type);
        auto uuid = bu::uuid{};
        assign(uuid, source.get_uuid());
        auto f = file_info_t::create(uuid, pr, &fi).value();
        if (new_size) {
            auto &b = proto::get_blocks(pr, 0);
            auto h = proto::get_hash(b);
            auto bi = blocks_map.by_hash(h);
            f->assign_block(bi.get(), 0);
        }
        return f;
    };

    SECTION("local device") {
        auto dir_1 = mk_local_file("dir_1");
        REQUIRE(dir_1->get_entity()->get_best() == dir_1.get());
        REQUIRE(dir_1->get_stats() == mk_stats(0, 1, 1, 1, 0));
        REQUIRE(dir_1->get_entity()->get_stats() == es_t{0, 1});
        REQUIRE(local_folder->get_stats() == mk_stats(0, 1, 1, 1, 0, F::none));
        REQUIRE(local_folder->get_entity()->get_stats() == es_t{0, 1});

        auto f_11 = mk_local_file("dir_1/f11", 100, FT::FILE);
        REQUIRE(f_11->get_entity()->get_best() == f_11.get());
        REQUIRE(f_11->get_stats() == mk_stats(100, 2, 1, 1, 0));
        REQUIRE(f_11->get_entity()->get_stats() == es_t{100, 1});
        REQUIRE(dir_1->get_stats() == mk_stats(100, 2, 2, 2, 0));
        REQUIRE(dir_1->get_entity()->get_stats() == es_t{100, 2});
        REQUIRE(local_folder->get_stats() == mk_stats(100, 2, 2, 2, 0, F::none));
        REQUIRE(local_folder->get_entity()->get_stats() == es_t{100, 2});

        auto dir_2 = mk_local_file("dir_2");
        REQUIRE(dir_2->get_entity()->get_best() == dir_2.get());
        REQUIRE(f_11->get_stats() == mk_stats(100, 2, 1, 1, 0));
        REQUIRE(f_11->get_entity()->get_stats() == es_t{100, 1});
        REQUIRE(dir_1->get_stats() == mk_stats(100, 2, 2, 2, 0));
        REQUIRE(dir_1->get_entity()->get_stats() == es_t{100, 2});
        REQUIRE(dir_2->get_stats() == mk_stats(0, 3, 1, 1, 0));
        REQUIRE(dir_2->get_entity()->get_stats() == es_t{0, 1});
        REQUIRE(local_folder->get_stats() == mk_stats(100, 3, 3, 3, 0, F::none));
        REQUIRE(local_folder->get_entity()->get_stats() == es_t{100, 3});

        auto f_21 = mk_local_file("dir_2/f21", 10, FT::FILE);
        REQUIRE(f_21->get_entity()->get_best() == f_21.get());
        REQUIRE(f_11->get_stats() == mk_stats(100, 2, 1, 1, 0));
        REQUIRE(f_11->get_entity()->get_stats() == es_t{100, 1});
        REQUIRE(f_21->get_stats() == mk_stats(10, 4, 1, 1, 0));
        REQUIRE(f_21->get_entity()->get_stats() == es_t{10, 1});
        REQUIRE(dir_1->get_stats() == mk_stats(100, 2, 2, 2, 0));
        REQUIRE(dir_1->get_entity()->get_stats() == es_t{100, 2});
        REQUIRE(dir_2->get_stats() == mk_stats(10, 4, 2, 2, 0));
        REQUIRE(dir_2->get_entity()->get_stats() == es_t{10, 2});
        REQUIRE(local_folder->get_stats() == mk_stats(110, 4, 4, 4, 0, F::none));
        REQUIRE(local_folder->get_entity()->get_stats() == es_t{110, 4});

        auto f_12 = mk_local_file("dir_1/f12", 40, FT::FILE);
        REQUIRE(f_12->get_entity()->get_best() == f_12.get());
        REQUIRE(f_11->get_stats() == mk_stats(100, 2, 1, 1, 0));
        REQUIRE(f_11->get_entity()->get_stats() == es_t{100, 1});
        REQUIRE(f_12->get_stats() == mk_stats(40, 5, 1, 1, 0));
        REQUIRE(f_12->get_entity()->get_stats() == es_t{40, 1});
        REQUIRE(f_21->get_stats() == mk_stats(10, 4, 1, 1, 0));
        REQUIRE(f_21->get_entity()->get_stats() == es_t{10, 1});
        REQUIRE(dir_1->get_stats() == mk_stats(140, 5, 3, 3, 0));
        REQUIRE(dir_1->get_entity()->get_stats() == es_t{140, 3});
        REQUIRE(dir_2->get_stats() == mk_stats(10, 4, 2, 2, 0));
        REQUIRE(dir_2->get_entity()->get_stats() == es_t{10, 2});
        REQUIRE(local_folder->get_stats() == mk_stats(150, 5, 5, 5, 0, F::none));
        REQUIRE(local_folder->get_entity()->get_stats() == es_t{150, 5});

        auto f_12_new = copy_file(*f_12, 30);
        f_12->update(*f_12_new);
        f_12->commit({});
        REQUIRE(f_12->get_entity()->get_best() == f_12.get());
        REQUIRE(f_11->get_stats() == mk_stats(100, 2, 1, 1, 0));
        REQUIRE(f_11->get_entity()->get_stats() == es_t{100, 1});
        REQUIRE(f_12->get_stats() == mk_stats(30, 6, 1, 1, 0));
        REQUIRE(f_12->get_entity()->get_stats() == es_t{30, 1});
        REQUIRE(f_21->get_stats() == mk_stats(10, 4, 1, 1, 0));
        REQUIRE(f_21->get_entity()->get_stats() == es_t{10, 1});
        REQUIRE(dir_1->get_stats() == mk_stats(130, 6, 3, 3, 0));
        REQUIRE(dir_1->get_entity()->get_stats() == es_t{130, 3});
        REQUIRE(dir_2->get_stats() == mk_stats(10, 4, 2, 2, 0));
        REQUIRE(dir_2->get_entity()->get_stats() == es_t{10, 2});
        REQUIRE(local_folder->get_stats() == mk_stats(140, 6, 5, 5, 0, F::none));
        REQUIRE(local_folder->get_entity()->get_stats() == es_t{140, 5});

        f_12->mark_local_available(0);
        f_12->mark_local(true);
        f_12->commit({});
        REQUIRE(f_12->get_entity()->get_best() == f_12.get());
        REQUIRE(f_11->get_stats() == mk_stats(100, 2, 1, 1, 0));
        REQUIRE(f_11->get_entity()->get_stats() == es_t{100, 1});
        REQUIRE(f_12->get_stats() == mk_stats(30, 6, 1, 1, 1, F::available | F::cluster));
        REQUIRE(f_12->get_entity()->get_stats() == es_t{30, 1});
        REQUIRE(f_21->get_stats() == mk_stats(10, 4, 1, 1, 0));
        REQUIRE(f_21->get_entity()->get_stats() == es_t{10, 1});
        REQUIRE(dir_1->get_stats() == mk_stats(130, 6, 3, 3, 1));
        REQUIRE(dir_1->get_entity()->get_stats() == es_t{130, 3});
        REQUIRE(dir_2->get_stats() == mk_stats(10, 4, 2, 2, 0));
        REQUIRE(dir_2->get_entity()->get_stats() == es_t{10, 2});
        REQUIRE(local_folder->get_stats() == mk_stats(140, 6, 5, 5, 1, F::none));
        REQUIRE(local_folder->get_entity()->get_stats() == es_t{140, 5});
    }

    SECTION("idempotent") {
        auto f_11 = mk_local_file("f11", 100, FT::FILE);
        REQUIRE(f_11->get_entity()->get_best() == f_11.get());
        REQUIRE(f_11->get_stats() == mk_stats(100, 1, 1, 1, 0));
        REQUIRE(f_11->get_entity()->get_stats() == es_t{100, 1});
        REQUIRE(local_folder->get_stats() == mk_stats(100, 1, 1, 1, 0, F::none));
        REQUIRE(local_folder->get_entity()->get_stats() == es_t{100, 1});

        f_11->commit({});
        REQUIRE(f_11->get_entity()->get_best() == f_11.get());
        REQUIRE(f_11->get_stats() == mk_stats(100, 1, 1, 1, 0));
        REQUIRE(f_11->get_entity()->get_stats() == es_t{100, 1});
        REQUIRE(local_folder->get_stats() == mk_stats(100, 1, 1, 1, 0, F::none));
        REQUIRE(local_folder->get_entity()->get_stats() == es_t{100, 1});

        f_11->mark_local_available(0);
        f_11->mark_local(true);
        f_11->commit({});
        REQUIRE(f_11->get_entity()->get_best() == f_11.get());
        REQUIRE(f_11->get_stats() == mk_stats(100, 1, 1, 1, 1, F::available | F::cluster));
        REQUIRE(f_11->get_entity()->get_stats() == es_t{100, 1});
        REQUIRE(local_folder->get_stats() == mk_stats(100, 1, 1, 1, 1, F::none));
        REQUIRE(local_folder->get_entity()->get_stats() == es_t{100, 1});

        f_11->commit({});
        REQUIRE(f_11->get_entity()->get_best() == f_11.get());
        REQUIRE(f_11->get_stats() == mk_stats(100, 1, 1, 1, 1, F::available | F::cluster));
        REQUIRE(f_11->get_entity()->get_stats() == es_t{100, 1});
        REQUIRE(local_folder->get_stats() == mk_stats(100, 1, 1, 1, 1, F::none));
        REQUIRE(local_folder->get_entity()->get_stats() == es_t{100, 1});

        f_11->mark_local(false);
        f_11->commit({});
        REQUIRE(f_11->get_stats() == mk_stats(100, 1, 1, 1, 0));
        REQUIRE(f_11->get_entity()->get_stats() == es_t{100, 1});
        REQUIRE(local_folder->get_stats() == mk_stats(100, 1, 1, 1, 0, F::none));
        REQUIRE(local_folder->get_entity()->get_stats() == es_t{100, 1});

        f_11->commit({});
        REQUIRE(f_11->get_stats() == mk_stats(100, 1, 1, 1, 0));
        REQUIRE(f_11->get_entity()->get_stats() == es_t{100, 1});
        REQUIRE(local_folder->get_stats() == mk_stats(100, 1, 1, 1, 0, F::none));
        REQUIRE(local_folder->get_entity()->get_stats() == es_t{100, 1});
    }

    SECTION("local vs peer file") {
        auto folder_entity = local_folder->get_entity();
        auto fl_1 = mk_local_file("file.bin", 100, FT::FILE);
        auto file_entity = fl_1->get_entity();
        REQUIRE(file_entity->get_best() == fl_1.get());
        REQUIRE(file_entity->get_stats() == es_t{100, 1});
        REQUIRE(fl_1->get_stats() == mk_stats(100, 1, 1, 1, 0));
        REQUIRE(peer_folder->get_stats() == mk_stats(0, 0, 0, 0, 0, F::none));
        REQUIRE(local_folder->get_stats() == mk_stats(100, 1, 1, 1, 0, F::none));
        REQUIRE(folder_entity->get_stats() == es_t{100, 1});

        auto fp_1 = mk_peer_file("file.bin", 200, FT::FILE);
        REQUIRE(file_entity->get_best() == fp_1.get());
        REQUIRE(fp_1->get_stats() == mk_stats(200, 2, 1, 1, 0));
        REQUIRE(fp_1->get_entity()->get_stats() == es_t{200, 1});
        REQUIRE(peer_folder->get_stats() == mk_stats(200, 2, 1, 1, 0, F::none));
        REQUIRE(local_folder->get_stats() == mk_stats(100, 1, 1, 0, 0, F::none));
        REQUIRE(folder_entity->get_stats() == es_t{200, 1});

        auto fl_2 = copy_file(*fl_1, 130);
        fl_1->update(*fl_2);
        fl_1->commit({});
        REQUIRE(file_entity->is_best(*fl_1));
        REQUIRE(file_entity->get_stats() == es_t{130, 1});
        REQUIRE(fl_1->get_stats() == mk_stats(130, 3, 1, 1, 0));
        REQUIRE(peer_folder->get_stats() == mk_stats(200, 2, 1, 0, 0, F::none));
        REQUIRE(local_folder->get_stats() == mk_stats(130, 3, 1, 1, 0, F::none));
        REQUIRE(folder_entity->get_stats() == es_t{130, 1});

        auto fp_2 = copy_file(*fp_1, 220);
        fp_1->update(*fp_2);
        fp_1->commit({});
        REQUIRE(file_entity->get_best() == fp_1.get());
        REQUIRE(file_entity->get_stats() == es_t{220, 1});
        REQUIRE(fp_1->get_stats() == mk_stats(220, 4, 1, 1, 0));
        REQUIRE(peer_folder->get_stats() == mk_stats(220, 4, 1, 1, 0, F::none));
        REQUIRE(local_folder->get_stats() == mk_stats(130, 3, 1, 0, 0, F::none));
        REQUIRE(folder_entity->get_stats() == es_t{220, 1});

        fp_1->forget_presence();
        REQUIRE(file_entity->get_best() == fl_1.get());
        REQUIRE(file_entity->get_stats() == es_t{130, 1});
        REQUIRE(fl_1->get_stats() == mk_stats(130, 3, 1, 1, 0));
        REQUIRE(local_folder->get_stats() == mk_stats(130, 3, 1, 1, 0, F::none));
        REQUIRE(folder_entity->get_stats() == es_t{130, 1});
    }

    SECTION("peer vs local file (identical versions)") {
        auto folder_entity = local_folder->get_entity();

        auto fp_1 = mk_peer_file("file.bin", 200, FT::FILE);
        auto file_entity = fp_1->get_entity();
        REQUIRE(file_entity->get_best() == fp_1.get());
        REQUIRE(fp_1->get_stats() == mk_stats(200, 1, 1, 1, 0));
        REQUIRE(fp_1->get_entity()->get_stats() == es_t{200, 1});
        REQUIRE(peer_folder->get_stats() == mk_stats(200, 1, 1, 1, 0, F::none));
        REQUIRE(local_folder->get_stats() == mk_stats(0, 0, 0, 0, 0, F::none));
        REQUIRE(folder_entity->get_stats() == es_t{200, 1});

        auto fp_proto_1 = fp_1->as_proto(true);
        proto::set_sequence(fp_proto_1, sequence++);
        auto fl_1 = file_info_t::create(sequencer->next_uuid(), fp_proto_1, local_folder).value();
        auto bi = const_cast<model::block_info_t *>(fp_1->iterate_blocks(0).next());
        fl_1->assign_block(bi, 0);
        fl_1->mark_local(false);
        local_folder->add_file(*fl_1);
        fl_1->commit({});

        REQUIRE(file_entity->get_best()->get_version().identical_to(fl_1->get_version()));
        REQUIRE(file_entity->get_best()->get_version().identical_to(fp_1->get_version()));
        REQUIRE(file_entity->get_stats() == es_t{200, 1});
        REQUIRE(fl_1->get_stats() == mk_stats(200, 2, 1, 1, 0));
        REQUIRE(peer_folder->get_stats() == mk_stats(200, 1, 1, 1, 0, F::none));
        REQUIRE(local_folder->get_stats() == mk_stats(200, 2, 1, 1, 0, F::none));
        REQUIRE(folder_entity->get_stats() == es_t{200, 1});
    }

    SECTION("local availability") {
        auto dir_1 = mk_local_file("dir_1");
        REQUIRE(dir_1->get_entity()->get_best() == dir_1.get());
        REQUIRE(dir_1->get_stats() == mk_stats(0, 1, 1, 1, 0));
        REQUIRE(dir_1->get_entity()->get_stats() == es_t{0, 1});
        REQUIRE(local_folder->get_stats() == mk_stats(0, 1, 1, 1, 0, F::none));
        REQUIRE(local_folder->get_entity()->get_stats() == es_t{0, 1});

        dir_1->mark_local(true);
        dir_1->commit({});
        REQUIRE(dir_1->get_entity()->get_best() == dir_1.get());
        REQUIRE(dir_1->get_stats() == mk_stats(0, 1, 1, 1, 1, F::available | F::cluster));
        REQUIRE(dir_1->get_entity()->get_stats() == es_t{0, 1});
        REQUIRE(local_folder->get_stats() == mk_stats(0, 1, 1, 1, 1, F::none));
        REQUIRE(local_folder->get_entity()->get_stats() == es_t{0, 1});

        auto f_11 = mk_local_file("dir_1/f11", 100, FT::FILE);
        REQUIRE(f_11->get_entity()->get_best() == f_11.get());
        REQUIRE(f_11->get_stats() == mk_stats(100, 2, 1, 1, 0));
        REQUIRE(f_11->get_entity()->get_stats() == es_t{100, 1});
        REQUIRE(dir_1->get_stats() == mk_stats(100, 2, 2, 2, 1, F::available | F::cluster));
        REQUIRE(dir_1->get_entity()->get_stats() == es_t{100, 2});
        REQUIRE(local_folder->get_stats() == mk_stats(100, 2, 2, 2, 1, F::none));
        REQUIRE(local_folder->get_entity()->get_stats() == es_t{100, 2});

        f_11->mark_local_available(0);
        f_11->mark_local(true);
        f_11->commit({});
        REQUIRE(f_11->get_stats() == mk_stats(100, 2, 1, 1, 1, F::available | F::cluster));
        REQUIRE(f_11->get_entity()->get_stats() == es_t{100, 1});
        REQUIRE(dir_1->get_stats() == mk_stats(100, 2, 2, 2, 2, F::available | F::cluster));
        REQUIRE(dir_1->get_entity()->get_stats() == es_t{100, 2});
        REQUIRE(local_folder->get_stats() == mk_stats(100, 2, 2, 2, 2, F::none));
        REQUIRE(local_folder->get_entity()->get_stats() == es_t{100, 2});

        auto f_12 = mk_local_file("dir_1/f12", 150, FT::FILE);
        REQUIRE(f_12->get_entity()->get_best() == f_12.get());
        REQUIRE(f_12->get_stats() == mk_stats(150, 3, 1, 1, 0));
        REQUIRE(f_12->get_entity()->get_stats() == es_t{150, 1});
        REQUIRE(dir_1->get_stats() == mk_stats(250, 3, 3, 3, 2, F::available | F::cluster));
        REQUIRE(dir_1->get_entity()->get_stats() == es_t{250, 3});
        REQUIRE(local_folder->get_stats() == mk_stats(250, 3, 3, 3, 2, F::none));
        REQUIRE(local_folder->get_entity()->get_stats() == es_t{250, 3});

        f_12->mark_local_available(0);
        f_12->mark_local(true);
        f_12->commit({});
        REQUIRE(f_12->get_stats() == mk_stats(150, 3, 1, 1, 1, F::available | F::cluster));
        REQUIRE(f_12->get_entity()->get_stats() == es_t{150, 1});
        REQUIRE(dir_1->get_stats() == mk_stats(250, 3, 3, 3, 3, F::available | F::cluster));
        REQUIRE(dir_1->get_entity()->get_stats() == es_t{250, 3});
        REQUIRE(local_folder->get_stats() == mk_stats(250, 3, 3, 3, 3, F::none));
        REQUIRE(local_folder->get_entity()->get_stats() == es_t{250, 3});

        dir_1->mark_local(false);
        dir_1->commit({});
        REQUIRE(dir_1->get_entity()->get_best() == dir_1.get());
        REQUIRE(dir_1->get_stats() == mk_stats(250, 3, 3, 3, 2, F::cluster));
        REQUIRE(dir_1->get_entity()->get_stats() == es_t{250, 3});
        REQUIRE(local_folder->get_stats() == mk_stats(250, 3, 3, 3, 2, F::none));
        REQUIRE(local_folder->get_entity()->get_stats() == es_t{250, 3});
    }
    SECTION("removal (1)") {
        REQUIRE(local_folder->get_stats() == mk_stats(0, 0, 0, 0, 0, F::none));
        REQUIRE(local_folder->get_entity()->get_stats() == es_t{0, 0});

        auto d = mk_local_file("d");
        REQUIRE(d->get_entity()->get_best() == d.get());
        REQUIRE(d->get_stats() == mk_stats(0, 1, 1, 1, 0));
        REQUIRE(d->get_entity()->get_stats() == es_t{0, 1});
        REQUIRE(local_folder->get_stats() == mk_stats(0, 1, 1, 1, 0, F::none));
        REQUIRE(local_folder->get_entity()->get_stats() == es_t{0, 1});

        auto f = mk_local_file("d/f", 100, FT::FILE);
        REQUIRE(f->get_entity()->get_best() == f.get());
        REQUIRE(f->get_stats() == mk_stats(100, 2, 1, 1, 0));
        REQUIRE(f->get_entity()->get_stats() == es_t{100, 1});
        REQUIRE(d->get_stats() == mk_stats(100, 2, 2, 2, 0));
        REQUIRE(d->get_entity()->get_stats() == es_t{100, 2});
        REQUIRE(local_folder->get_stats() == mk_stats(100, 2, 2, 2, 0, F::none));
        REQUIRE(local_folder->get_entity()->get_stats() == es_t{100, 2});

        f->forget_presence();
        REQUIRE(d->get_entity()->get_best() == d.get());
        REQUIRE(d->get_stats() == mk_stats(0, 2, 1, 1, 0));
        REQUIRE(d->get_entity()->get_stats() == es_t{0, 1});
        REQUIRE(local_folder->get_stats() == mk_stats(0, 2, 1, 1, 0, F::none));
        REQUIRE(local_folder->get_entity()->get_stats() == es_t{0, 1});

        d->forget_presence();
        REQUIRE(local_folder->get_stats() == mk_stats(0, 2, 0, 0, 0, F::none));
        REQUIRE(local_folder->get_entity()->get_stats() == es_t{0, 0});
    }
    SECTION("removal (2)") {
        auto d_p = mk_peer_file("d");
        REQUIRE(d_p->get_entity()->get_best() == d_p.get());
        REQUIRE(d_p->get_stats() == mk_stats(0, 1, 1, 1, 0));
        REQUIRE(d_p->get_entity()->get_stats() == es_t{0, 1});
        REQUIRE(peer_folder->get_stats() == mk_stats(0, 1, 1, 1, 0, F::none));
        REQUIRE(peer_folder->get_entity()->get_stats() == es_t{0, 1});

        auto d_proto = d_p->as_proto(true);
        proto::set_sequence(d_proto, sequence++);
        auto d_l = file_info_t::create(sequencer->next_uuid(), d_proto, local_folder).value();
        local_folder->add_file(*d_l);
        d_l->commit({});
        REQUIRE(d_l->get_entity()->is_best(*d_p));
        REQUIRE(d_l->get_entity()->is_best(*d_l));
        REQUIRE(d_l->get_stats() == mk_stats(0, 2, 1, 1, 0));
        REQUIRE(d_l->get_entity()->get_stats() == es_t{0, 1});
        REQUIRE(local_folder->get_stats() == mk_stats(0, 2, 1, 1, 0, F::none));
        REQUIRE(peer_folder->get_stats() == mk_stats(0, 1, 1, 1, 0, F::none));
        REQUIRE(peer_folder->get_entity()->get_stats() == es_t{0, 1});

        SECTION("forget peer folder") {
            peer_folder->clear();
            REQUIRE(d_l->get_entity()->is_best(*d_l));
            REQUIRE(d_l->get_stats() == mk_stats(0, 2, 1, 1, 0));
            REQUIRE(d_l->get_entity()->get_stats() == es_t{0, 1});
            REQUIRE(local_folder->get_stats() == mk_stats(0, 2, 1, 1, 0, F::none));
            REQUIRE(local_folder->get_entity()->get_stats() == es_t{0, 1});
        }
        SECTION("forget local folder") {
            local_folder->clear();
            REQUIRE(d_p->get_entity()->get_best() == d_p.get());
            REQUIRE(d_p->get_stats() == mk_stats(0, 1, 1, 1, 0));
            REQUIRE(d_p->get_entity()->get_stats() == es_t{0, 1});
            REQUIRE(peer_folder->get_stats() == mk_stats(0, 1, 1, 1, 0, F::none));
            REQUIRE(peer_folder->get_entity()->get_stats() == es_t{0, 1});
        }
    }
}

int _init() {
    test::init_logging();
    return 1;
}

static int v = _init();
