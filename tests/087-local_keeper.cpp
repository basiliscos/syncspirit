// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2025-2026 Ivan Baidakou

#include "access.h"
#include "diff-builder.h"
#include "config/fs.h"
#include "hasher/hasher_plugin.h"
#include "constants.h"
#include "fs/fs_proxy.h"
#include "fs/fs_slave.h"
#include "fs/messages.h"
#include "fs/updates_mediator.h"
#include "managed_hasher.h"
#include "model/cluster.h"
#include "model/diff/advance/local_update.h"
#include "model/diff/local/file_availability.h"
#include "model/diff/load/interrupt.h"
#include "net/local_keeper.h"
#include "net/names.h"
#include "test-utils.h"
#include "test_supervisor.h"
#include "access.h"
#include "utils/platform.h"
#include "utils/format.hpp"
#include "utils/path_view.hpp"
#include "utils/path_utils.h"
#include <chrono>
#include <boost/nowide/convert.hpp>
#include <catch2/generators/catch_generators.hpp>

#ifndef SYNCSPIRIT_WIN
#include <sys/types.h>
#include <sys/stat.h>
#endif

using namespace syncspirit;
using namespace syncspirit::test;
using namespace syncspirit::model;
using namespace syncspirit::net;
using namespace syncspirit::fs;
using namespace syncspirit::hasher;
using boost::nowide::narrow;
// using boost::nowide::widen;

using task_processor_t = std::function<void(fs::fs_slave_t *)>;

struct executor_t : r::actor_base_t {
    using parent_t = r::actor_base_t;
    using parent_t::parent_t;

    // clang-format off
    using plugins_list_t = std::tuple<
        r::plugin::address_maker_plugin_t,
        r::plugin::lifetime_plugin_t,
        r::plugin::init_shutdown_plugin_t,
        r::plugin::link_server_plugin_t,
        r::plugin::link_client_plugin_t,
        hasher::hasher_plugin_t,
        r::plugin::resources_plugin_t,
        r::plugin::starter_plugin_t
    >;
    // clang-format on

    void configure(r::plugin::plugin_base_t &plugin) noexcept {
        r::actor_base_t::configure(plugin);
        plugin.with_casted<hasher::hasher_plugin_t>([&](auto &p) {
            hasher = &p;
            p.configure_hashers(1);
        });
    }

    hasher_plugin_t *hasher;
};

using executor_ptr_t = r::intrusive_ptr_t<executor_t>;

struct fixture_t;

struct my_supervisort_t : supervisor_t {
    using parent_t = supervisor_t;
    using parent_t::parent_t;

    fixture_t *fixture = nullptr;

    void on_model_update(model::message::model_update_t &) noexcept override;
    outcome::result<void> operator()(const model::diff::advance::local_update_t &, void *) noexcept override;
    outcome::result<void> operator()(const model::diff::local::file_availability_t &, void *) noexcept override;
    outcome::result<void> operator()(const model::diff::local::update_metadata_t &, void *) noexcept override;
};

struct fixture_t {
    using target_ptr_t = r::intrusive_ptr_t<net::local_keeper_t>;
    using builder_ptr_t = std::unique_ptr<diff_builder_t>;

    fixture_t(bool auto_launch_ = true) noexcept
        : path_guard{unique_path()}, auto_launch{auto_launch_}, metadata_comparator(0, true, true, true) {
        mediator = new fs::updates_mediator_t(pt::microseconds{1});
    }

    virtual std::uint32_t get_hash_limit() { return 1; }

    bool execute_slave(fs::payload::foreign_executor_t &slave) {
        static constexpr auto retension = pt::milliseconds{1};
        auto deadline = pt::microsec_clock::local_time() + retension;
        auto fs_proxy = fs_proxy_t(*mediator, deadline);
        auto ctx = execution_context_t();
        ctx.fs_proxy = &fs_proxy;
        ctx.plugin = executor->hasher;
        return slave.exec(ctx);
    }

    virtual void execute(fs::message::foreign_executor_t &req) noexcept {
        auto slave = static_cast<fs::fs_slave_t *>(req.payload.get());
        slave->ec = {};
        sup->log->info("executing foreign task: {}", execute_slave(*req.payload));
    }

    virtual void create_dir(fs::message::create_dir_t &req) noexcept {
        auto &path = req.payload;
        sup->log->info("on_create_dir, '{}'", static_cast<utils::path_t &>(path));
        auto buffer = std::array<std::byte, 1024 * 32>();
        auto pool = std::pmr::monotonic_buffer_resource(buffer.data(), buffer.size());
        auto allocator = std::pmr::polymorphic_allocator<char>(&pool);
        utils::create_directories(path.get_view(allocator), req.payload.ec);
    }

    virtual void launch_hasher() noexcept {
        hasher = sup->create_actor<managed_hasher_t>().index(1).auto_reply(true).timeout(timeout).finish().get();
    }

    virtual void on_diff(const model::diff::advance::local_update_t &) noexcept {}
    virtual void on_diff(const model::diff::local::file_availability_t &) noexcept {}
    virtual void on_diff(const model::diff::local::update_metadata_t &) noexcept { ++metadata_comparator_updates; }
    virtual void on_model_update(model::message::model_update_t &) noexcept {}

    void run() noexcept {
        sequencer = make_sequencer(1234);
        auto my_hash = "KHQNO2S-5QSILRK-YX4JZZ4-7L77APM-QNVGZJT-EKU7IFI-PNEPBMY-4MXFMQD";
        auto my_id = device_id_t::from_string(my_hash).value();
        my_device = device_t::create(my_id, "my-device").value();

        auto peer_hash = "VUV42CZ-IQD5A37-RPEBPM4-VVQK6E4-6WSKC7B-PVJQHHD-4PZD44V-ENC6WAZ";
        auto peer_id = device_id_t::from_string(peer_hash).value();
        peer_device = device_t::create(peer_id, "peer-device").value();

        cluster = new cluster_t(my_device, 1);

        cluster->get_devices().put(my_device);
        cluster->get_devices().put(peer_device);

        r::system_context_t ctx;
        sup = ctx.create_supervisor<my_supervisort_t>()
                  .make_presentation(true)
                  .timeout(timeout)
                  .create_registry()
                  .finish();
        sup->cluster = cluster;
        static_cast<my_supervisort_t *>(sup.get())->fixture = this;
        sup->configure_callback = [&](r::plugin::plugin_base_t &plugin) {
            plugin.template with_casted<r::plugin::registry_plugin_t>(
                [&](auto &p) { p.register_name(net::names::fs_actor, sup->get_address()); });
            plugin.template with_casted<r::plugin::starter_plugin_t>([&](auto &p) {
                using exec_msg_t = fs::message::foreign_executor_t;
                using create_dir_msg_t = fs::message::create_dir_t;

                p.subscribe_actor(r::lambda<exec_msg_t>([&](exec_msg_t &req) { execute(req); }));
                p.subscribe_actor(r::lambda<create_dir_msg_t>([&](create_dir_msg_t &req) { create_dir(req); }));
            });
        };

        auto folder_id = "1234-5678";
        auto buffer = std::array<std::byte, 1024 * 32>();
        auto pool = std::pmr::monotonic_buffer_resource(buffer.data(), buffer.size());
        auto allocator = std::pmr::polymorphic_allocator<char>(&pool);
        auto path_view = path_guard.get_view(allocator);
        metadata_comparator = fs::get_comparator(path_view);

        sup->start();
        sup->do_process();
        builder = std::make_unique<diff_builder_t>(*cluster);
        builder->upsert_folder(folder_id, path_guard.get_full_name())
            .apply(*sup)
            .share_folder(peer_id.get_sha256(), folder_id)
            .apply(*sup);

        folder = cluster->get_folders().by_id(folder_id);
        local_folder = folder->get_folder_info(*my_device);
        local_folder->set_metadata_comparator(metadata_comparator.clone());
        peer_folder = folder->get_folder_info(*peer_device);

        CHECK(static_cast<r::actor_base_t *>(sup.get())->access<to::state>() == r::state_t::OPERATIONAL);

        executor = sup->create_actor<executor_t>().timeout(timeout).finish();
        launch_hasher();
        sup->do_process();

        auto fs_config = config::fs_config_t{3600, 10};

        if (auto_launch) {
            launch_target();
        }

        main(allocator);

        sup->do_process();
        sup->shutdown();
        sup->do_process();

        CHECK(static_cast<r::actor_base_t *>(sup.get())->access<to::state>() == r::state_t::SHUT_DOWN);
    }

    void launch_target() {
        target = sup->create_actor<net::local_keeper_t>()
                     .timeout(timeout)
                     .sequencer(sequencer)
                     .concurrent_hashes(get_hash_limit())
                     .finish();
        sup->do_process();

        sup->send<syncspirit::model::payload::thread_ready_t>(sup->get_address(), cluster, std::this_thread::get_id());
        sup->do_process();
    }

    virtual void main(const utils::allocator_t &) noexcept {}

    std::int64_t files_scan_iteration_limit = 100;
    builder_ptr_t builder;
    r::pt::time_duration timeout = r::pt::millisec{10};
    r::intrusive_ptr_t<supervisor_t> sup;
    executor_ptr_t executor;
    managed_hasher_t *hasher;
    cluster_ptr_t cluster;
    device_ptr_t my_device;
    test::path_guard_t path_guard;
    utils::metadata_comparator_t metadata_comparator;
    std::size_t metadata_comparator_updates{0};
    target_ptr_t target;
    updates_mediator_ptr_t mediator;
    model::folder_ptr_t folder;
    model::folder_info_ptr_t local_folder;
    model::folder_info_ptr_t peer_folder;
    model::device_ptr_t peer_device;
    model::sequencer_ptr_t sequencer;
    bool auto_launch;
};

auto my_supervisort_t::operator()(const model::diff::advance::local_update_t &diff, void *custom) noexcept
    -> outcome::result<void> {
    fixture->on_diff(diff);
    return parent_t::operator()(diff, custom);
}

auto my_supervisort_t::operator()(const model::diff::local::file_availability_t &diff, void *custom) noexcept
    -> outcome::result<void> {
    fixture->on_diff(diff);
    return parent_t::operator()(diff, custom);
}

auto my_supervisort_t::operator()(const model::diff::local::update_metadata_t &diff, void *custom) noexcept
    -> outcome::result<void> {
    fixture->on_diff(diff);
    return parent_t::operator()(diff, custom);
}

void my_supervisort_t::on_model_update(model::message::model_update_t &diff) noexcept {
    fixture->on_model_update(diff);
    return parent_t::on_model_update(diff);
}

void test_simple() {
    struct F : fixture_t {
        std::uint32_t get_hash_limit() override { return 2; }

        void main(const utils::allocator_t &allocator) noexcept override {
            sys::error_code ec;
            auto &blocks = cluster->get_blocks();
            auto my_short_id = my_device->device_id().get_uint();
            SECTION("root folder errors") {
                auto dir_path = path_guard.get_view(allocator) / "some-dir";
                folder->set_path(dir_path.detach());
                builder->scan_start(folder->get_id()).apply(*sup);
                REQUIRE(folder->is_suspended());
                REQUIRE(folder->get_suspend_reason().message() != "");
                SECTION("scan on created again") {
                    create_directories(dir_path);
                    builder->scan_start(folder->get_id()).apply(*sup);
                    REQUIRE(!folder->is_suspended());
                    REQUIRE(!folder->get_suspend_reason());
                }
                CHECK(!folder->is_scanning());
                CHECK(folder->get_scan_finish() >= folder->get_scan_start());
            }
            SECTION("emtpy root dir") {
                auto dir_path = path_guard.get_view(allocator) / "some-dir";
                create_directories(dir_path);
                folder->set_path(dir_path.detach());
                builder->scan_start(folder->get_id()).apply(*sup);
                CHECK(!folder->is_scanning());
                CHECK(folder->get_scan_finish() >= folder->get_scan_start());
            }
            SECTION("new items") {
                SECTION("new dir") {
                    auto dir_path = path_guard.get_view(allocator) / "some-dir";
                    create_directories(dir_path);
                    builder->scan_start(folder->get_id()).apply(*sup);

                    auto file = local_folder->get_by_path("some-dir");
                    REQUIRE(file);
                    CHECK(file->is_locally_available());
                    CHECK(file->is_dir());
                    CHECK(!file->is_link());
                    CHECK(file->get_block_size() == 0);
                    CHECK(file->get_size() == 0);
                    CHECK(cluster->get_blocks().size() == 0);
                    REQUIRE(folder->get_scan_finish() >= folder->get_scan_start());
                }
                SECTION("new dir inside a new ir") {
                    auto name_1 = utils::make_native_view(L"п1", allocator);
                    auto name_2 = name_1 / L"п2";
                    auto dir_path = path_guard.get_view(allocator) / name_2;
                    create_directories(dir_path);
                    builder->scan_start(folder->get_id()).apply(*sup);

                    REQUIRE(cluster->get_blocks().size() == 0);

                    auto f_1 = local_folder->get_by_path(name_1.get_full_name());
                    REQUIRE(f_1);
                    CHECK(f_1->is_locally_available());
                    CHECK(f_1->is_dir());

                    auto f_2 = local_folder->get_by_path(name_2.get_full_name());
                    REQUIRE(f_2);
                    CHECK(f_2->is_locally_available());
                    CHECK(f_2->is_dir());
                    REQUIRE(folder->get_scan_finish() >= folder->get_scan_start());
                }
                SECTION("empty file") {
                    auto root_path = path_guard.get_view(allocator);
                    CHECK(create_directories(root_path / "abc"));
                    auto file_path = root_path / "abc" / "empty.file";
                    write_file(file_path, "");
                    auto ingore_perms = GENERATE(0, 1);
                    auto folder_data = static_cast<model::folder_data_t *>(folder.get());
                    folder_data->access<test::to::ignore_permissions>() = (bool)ingore_perms;

                    builder->scan_start(folder->get_id()).apply(*sup);

                    auto file = local_folder->get_by_path("abc/empty.file");
                    REQUIRE(file);
                    CHECK(file->is_locally_available());
                    CHECK(!file->is_link());
                    CHECK(file->is_file());
                    CHECK(file->get_block_size() == 0);
                    CHECK(file->get_size() == 0);
                    CHECK(blocks.size() == 0);
                    REQUIRE(folder->get_scan_finish() >= folder->get_scan_start());
                    auto expected_perms = ingore_perms ? 0666 : permissions(file_path);
                    CHECK(metadata_comparator.equal(file->get_permissions(), expected_perms));
                }
                if (metadata_comparator.symlinks_supported) {
                    SECTION("new symlink") {
                        auto file_path = path_guard.get_view(allocator) / "symlink";
                        auto target = utils::make_native_view("/some/where", allocator);
                        create_symlink(target, file_path);
                        REQUIRE(!ec);
                        builder->scan_start(folder->get_id()).apply(*sup);

                        auto file = local_folder->get_by_path("symlink");
                        REQUIRE(file);
                        CHECK(file->is_locally_available());
                        CHECK(!file->is_file());
                        CHECK(file->is_link());
                        CHECK(file->get_block_size() == 0);
                        CHECK(file->get_size() == 0);
                        CHECK(file->get_link_target() == target.get_full_name());
                        CHECK(file->get_permissions().absent);
                        CHECK(blocks.size() == 0);
                        REQUIRE(folder->get_scan_finish() >= folder->get_scan_start());
                    }
                }
                SECTION("small non-emtpy file") {
                    auto dir_path = path_guard.get_view(allocator) / L"папка";
                    CHECK(create_directories(dir_path));
                    auto part_path = utils::make_native_view(L"папка/файл.bin", allocator);
                    auto file_path = dir_path.get_parent() / part_path;
                    write_file(file_path, "12345");
                    builder->scan_start(folder->get_id()).apply(*sup);

                    auto file = local_folder->get_by_path(part_path.get_full_name());
                    REQUIRE(file);
                    CHECK(file->is_locally_available());
                    CHECK(!file->is_link());
                    CHECK(file->is_file());
                    CHECK(file->get_block_size() == 5);
                    CHECK(file->get_size() == 5);
                    CHECK(blocks.size() == 1);
                    REQUIRE(folder->get_scan_finish() >= folder->get_scan_start());
                }
                SECTION("2 blocks file") {
                    auto dir_path = path_guard.get_view(allocator) / L"папка";
                    CHECK(create_directories(dir_path));
                    auto part_path = utils::make_native_view(L"папка/файл.bin", allocator);
                    auto file_path = path_guard.get_view(allocator) / part_path;
                    auto block_sz = fs::block_sizes[0];
                    auto b1 = std::string(block_sz, '0');
                    auto b2 = std::string(block_sz, '1');
                    write_file(file_path, b1 + b2);
                    builder->scan_start(folder->get_id()).apply(*sup);

                    auto file = local_folder->get_by_path(part_path.get_full_name());
                    REQUIRE(file);
                    CHECK(file->is_locally_available());
                    CHECK(!file->is_link());
                    CHECK(file->is_file());
                    CHECK(file->get_block_size() == block_sz);
                    CHECK(file->get_size() == block_sz * 2);
                    CHECK(blocks.size() == 2);
                    REQUIRE(folder->get_scan_finish() >= folder->get_scan_start());
                }
                SECTION("2 blocks + 1 byte file") {
                    auto dir_path = path_guard.get_view(allocator) / L"папка";
                    CHECK(create_directories(dir_path));
                    auto part_path = utils::make_native_view(L"папка/файл.bin", allocator);
                    auto file_path = path_guard.get_view(allocator) / part_path;
                    auto block_sz = fs::block_sizes[0];
                    auto b1 = std::string(block_sz, '0');
                    auto b2 = std::string(block_sz, '1');
                    auto b3 = std::string(1, '2');
                    write_file(file_path, b1 + b2 + b3);
                    builder->scan_start(folder->get_id()).apply(*sup);

                    auto file = local_folder->get_by_path(part_path.get_full_name());
                    REQUIRE(file);
                    CHECK(file->is_locally_available());
                    CHECK(!file->is_link());
                    CHECK(file->is_file());
                    CHECK(file->get_block_size() == block_sz);
                    CHECK(file->get_size() == block_sz * 2 + 1);
                    CHECK(blocks.size() == 3);
                    REQUIRE(folder->get_scan_finish() >= folder->get_scan_start());
                }
            }
        }
    };
    F().run();
}

void test_startup() {
    struct F : fixture_t {
        void main(const utils::allocator_t &allocator) noexcept override {
            CHECK(metadata_comparator_updates == 0);
            sup->send<syncspirit::model::payload::local_ready_t>(sup->get_address());
            sup->do_process();
            CHECK(metadata_comparator_updates == 1);
        }
    };
    F().run();
}

void test_create_dir() {
    struct F : fixture_t {
        void main(const utils::allocator_t &allocator) noexcept override {
            auto folder_id = std::string(folder->get_id());
            auto root_path = path_guard.get_view(allocator);

            builder->remove_folder(*folder).apply(*sup);
            remove_all(root_path);
            REQUIRE(!exists(root_path));

            SECTION("success") {
                CHECK(metadata_comparator_updates == 0);
                builder->upsert_folder(folder_id, root_path.get_full_name()).apply(*sup);
                CHECK(exists(root_path));
                auto f = cluster->get_folders().by_id(folder_id);
                REQUIRE(f);
                REQUIRE(!f->is_suspended());
                CHECK(!f->get_scan_finish().is_not_a_date_time());
                CHECK(metadata_comparator_updates == 1);
            }
            SECTION("fail & suspend") {
                auto sub_path = root_path / "a" / "dir";
                write_file(sub_path.get_parent(), "");
                builder->upsert_folder(folder_id, sub_path.get_full_name()).apply(*sup);
                CHECK(!exists(sub_path));

                auto f = cluster->get_folders().by_id(folder_id);
                REQUIRE(f);
                REQUIRE(f->is_suspended());
                CHECK(f->get_suspend_reason());
                CHECK(f->get_scan_finish().is_not_a_date_time());
            }
        }
    };
    F().run();
}

void test_no_changes() {
    struct F : fixture_t {
        std::uint32_t get_hash_limit() override { return 2; }

        void main(const utils::allocator_t &allocator) noexcept override {
            sys::error_code ec;
            auto &blocks = cluster->get_blocks();
            auto my_short_id = my_device->device_id().get_uint();
            auto folder_id = folder->get_id();

            auto v = proto::Vector();
            auto &counter = proto::add_counters(v);
            proto::set_id(counter, 1);
            proto::set_value(counter, 1);

            auto root_path = path_guard.get_view(allocator);

            SECTION("single item") {
                auto pr_file = proto::FileInfo{};
                auto file_name = utils::make_native_view(L"неизменное.bin", allocator);
                proto::set_name(pr_file, file_name.get_full_name());
                proto::set_sequence(pr_file, 4);
                proto::set_version(pr_file, v);

                SECTION("dir") {
                    auto dir = root_path / file_name;
                    create_directories(dir);
                    auto modified = last_write_time(dir);
                    auto perms = permissions(dir);

                    proto::set_type(pr_file, proto::FileInfoType::DIRECTORY);
                    proto::set_permissions(pr_file, perms);
                    proto::set_modified_s(pr_file, modified);

                    builder->local_update(folder_id, pr_file).apply(*sup);
                    REQUIRE(local_folder->get_children().size() == 1);
                    auto file_1 = local_folder->get_by_path(file_name.get_full_name());
                    file_1->mark_local(false);
                    CHECK(!file_1->is_local());

                    builder->scan_start(folder_id).apply(*sup);
                    REQUIRE(folder->get_scan_finish() >= folder->get_scan_start());
                    REQUIRE(local_folder->get_children().size() == 1);

                    auto file_2 = local_folder->get_by_path(file_name.get_full_name());
                    CHECK(file_1 == file_2);
                    CHECK(file_1->is_local());
                }
                SECTION("regular file") {
                    auto path = root_path / file_name;
                    auto data = std::string("12345");
                    write_file(path, data);
                    auto modified = last_write_time(path);
                    auto perms = permissions(path);

                    proto::set_permissions(pr_file, perms);
                    proto::set_modified_s(pr_file, modified);
                    proto::set_size(pr_file, 5);
                    proto::set_block_size(pr_file, 5);
                    auto b = proto::BlockInfo();
                    proto::set_size(b, 5);
                    proto::set_hash(b, utils::sha256_digest(as_bytes(data)).value());
                    proto::add_blocks(pr_file, b);

                    builder->local_update(folder_id, pr_file).apply(*sup);
                    REQUIRE(local_folder->get_children().size() == 1);
                    REQUIRE(blocks.size() == 1);
                    auto file_1 = local_folder->get_by_path(file_name.get_full_name());
                    file_1->mark_local(false);
                    CHECK(!file_1->is_local());

                    builder->scan_start(folder_id).apply(*sup);
                    REQUIRE(folder->get_scan_finish() >= folder->get_scan_start());
                    REQUIRE(local_folder->get_children().size() == 1);

                    auto file_2 = local_folder->get_by_path(file_name.get_full_name());
                    CHECK(file_1 == file_2);
                    CHECK(file_1->is_local());
                    REQUIRE(blocks.size() == 1);

                    if (metadata_comparator.permissions_supported) {
                        SECTION("changes on permissions are ignored") {
                            proto::set_permissions(pr_file, perms - 1);
                            proto::set_no_permissions(pr_file, true);
                            builder->local_update(folder_id, pr_file).apply(*sup);
                            auto seq_1 = file_1->get_sequence();
                            builder->scan_start(folder_id).apply(*sup);
                            chmod(path, 0);
                            REQUIRE(folder->get_scan_finish() >= folder->get_scan_start());
                            auto seq_2 = file_1->get_sequence();
                            CHECK(seq_1 == seq_2);
                        }
                    }
                }

                if (metadata_comparator.symlinks_supported) {
                    SECTION("symlink") {
                        auto file_path = root_path / file_name;
                        auto target = utils::make_native_view(L"/куда-то/where", allocator);
                        create_symlink(target, file_path);
                        auto perms = permissions(file_path);

                        proto::set_symlink_target(pr_file, target.get_full_name());
                        proto::set_type(pr_file, proto::FileInfoType::SYMLINK);
                        proto::set_permissions(pr_file, perms);

                        builder->local_update(folder_id, pr_file).apply(*sup);
                        REQUIRE(local_folder->get_children().size() == 1);
                        auto file_1 = local_folder->get_by_path(file_name.get_full_name());
                        file_1->mark_local(false);
                        REQUIRE(file_1->is_link());
                        REQUIRE(file_1->get_link_target() == target.get_full_name());
                        CHECK(!file_1->is_local());

                        builder->scan_start(folder_id).apply(*sup);
                        REQUIRE(folder->get_scan_finish() >= folder->get_scan_start());
                        REQUIRE(local_folder->get_children().size() == 1);

                        auto file_2 = local_folder->get_by_path(file_name.get_full_name());
                        CHECK(file_1 == file_2);
                        CHECK(file_1->is_local());
                    }
                }
            }
            SECTION("dir & file") {
                auto file_name_1 = utils::make_native_view(L"b-dir", allocator);
                auto dir = root_path / file_name_1;
                create_directories(dir);

                auto modified_1 = last_write_time(dir);
                auto perms_1 = permissions(dir);

                auto pr_file_1 = proto::FileInfo{};
                proto::set_name(pr_file_1, file_name_1.get_full_name());
                proto::set_version(pr_file_1, v);
                proto::set_type(pr_file_1, proto::FileInfoType::DIRECTORY);
                proto::set_permissions(pr_file_1, perms_1);
                proto::set_modified_s(pr_file_1, modified_1);

                auto file_name_2 = utils::make_native_view(L"a-file", allocator);
                auto file = root_path / file_name_2;
                write_file(file, "");

                auto modified_2 = last_write_time(file);
                auto perms_2 = permissions(file);

                auto pr_file_2 = proto::FileInfo{};
                proto::set_name(pr_file_2, file_name_2.get_full_name());
                proto::set_version(pr_file_2, v);
                proto::set_type(pr_file_2, proto::FileInfoType::FILE);
                proto::set_permissions(pr_file_2, perms_2);
                proto::set_modified_s(pr_file_2, modified_2);

                builder->local_update(folder_id, pr_file_1).local_update(folder_id, pr_file_2).apply(*sup);
                REQUIRE(local_folder->get_children().size() == 2);

                auto sequence = local_folder->get_max_sequence();
                builder->scan_start(folder_id).apply(*sup);
                CHECK(local_folder->get_max_sequence() == sequence);
            }
        }
    };
    F().run();
}

void test_deleted() {
    struct F : fixture_t {
        using paths_t = std::vector<std::string>;

        void on_diff(const model::diff::advance::local_update_t &diff) noexcept override {
            auto name = proto::get_name(diff.proto_local);
            paths.emplace_back(std::string(name));
        }
        void on_diff(const model::diff::local::file_availability_t &diff) noexcept override {
            available.emplace_back(std::string(diff.path.get_full_name()));
        }

        void main(const utils::allocator_t &allocator) noexcept override {

            auto root_path = path_guard.get_view(allocator);
            sys::error_code ec;
            auto &blocks = cluster->get_blocks();
            auto my_short_id = my_device->device_id().get_uint();

            auto v = proto::Vector();
            auto &counter = proto::add_counters(v);
            proto::set_id(counter, my_short_id);
            proto::set_value(counter, 1);

            SECTION("single items") {
                auto pr_file = proto::FileInfo{};
                auto file_name = utils::make_native_view(L"неизменное.bin", allocator);
                proto::set_name(pr_file, file_name.get_full_name());
                proto::set_sequence(pr_file, 4);
                proto::set_version(pr_file, v);

                SECTION("regular file") {
                    proto::set_type(pr_file, proto::FileInfoType::FILE);
                    builder->local_update(folder->get_id(), pr_file).apply(*sup);
                }
#ifndef SYNCSPIRIT_WIN
                SECTION("symlink") {
                    proto::set_symlink_target(pr_file, "does/not/matter");
                    proto::set_type(pr_file, proto::FileInfoType::SYMLINK);
                    builder->local_update(folder->get_id(), pr_file).apply(*sup);
                }
#endif
                SECTION("regular dir") {
                    proto::set_type(pr_file, proto::FileInfoType::DIRECTORY);
                    builder->local_update(folder->get_id(), pr_file).apply(*sup);
                }

                REQUIRE(test::count_children(*local_folder) == 1);

                auto file_1 = local_folder->get_by_path(file_name.get_full_name());
                file_1->mark_local(false);
                CHECK(!file_1->is_local());

                builder->scan_start(folder->get_id()).apply(*sup);
                REQUIRE(folder->get_scan_finish() >= folder->get_scan_start());
                REQUIRE(test::count_children(*local_folder) == 1);

                auto file_2 = local_folder->get_by_path(file_name.get_full_name());
                CHECK(file_1 == file_2);
                CHECK(file_1->is_local());
                REQUIRE(file_1->is_deleted());
                CHECK(file_info_t::as_type(file_1->get_type()) == proto::get_type(pr_file));
            }
            SECTION("deleted hierarchy of dirs") {
                auto pr_file = proto::FileInfo{};
                proto::set_type(pr_file, proto::FileInfoType::DIRECTORY);
                proto::set_deleted(pr_file, false);
                proto::set_sequence(pr_file, 4);
                proto::set_version(pr_file, v);

                for (auto &name : {"a", "a/bb", "a/cc", "a/bb/ddd"}) {
                    proto::set_name(pr_file, name);
                    builder->local_update(folder->get_id(), pr_file);
                }
                builder->apply(*sup);
                REQUIRE(test::count_children(*local_folder) == 4);
                test::apply_children(*local_folder, [](model::file_info_t &f) { f.mark_local(false); });

                SECTION("whole hierarchy removal") {
                    builder->scan_start(folder->get_id()).apply(*sup);
                    REQUIRE(folder->get_scan_finish() >= folder->get_scan_start());
                    REQUIRE(test::count_children(*local_folder) == 4);
                    test::apply_children(*local_folder, [](model::file_info_t &f) {
                        CHECK(f.is_local());
                        CHECK(f.is_deleted());
                    });
                }
                SECTION("sub hierarchy removal") {
                    create_directories(root_path / "a" / "cc");
                    builder->scan_start(folder->get_id()).apply(*sup);
                    REQUIRE(folder->get_scan_finish() >= folder->get_scan_start());
                    REQUIRE(test::count_children(*local_folder) == 4);

                    auto dir_a = local_folder->get_by_path("a");
                    REQUIRE(dir_a);
                    CHECK(dir_a->is_local());
                    CHECK(!dir_a->is_deleted());

                    auto dir_cc = local_folder->get_by_path("a/cc");
                    REQUIRE(dir_cc);
                    CHECK(dir_cc->is_local());
                    CHECK(!dir_cc->is_deleted());

                    auto dir_bb = local_folder->get_by_path("a/bb");
                    REQUIRE(dir_bb);
                    CHECK(dir_bb->is_local());
                    CHECK(dir_bb->is_deleted());

                    auto dir_dd = local_folder->get_by_path("a/bb/ddd");
                    REQUIRE(dir_dd);
                    CHECK(dir_dd->is_local());
                    CHECK(dir_dd->is_deleted());
                }
            }
            SECTION("order of deletion (1)") {
                auto file_type = GENERATE(0, 1);

                auto pr_file = proto::FileInfo{};
                proto::set_type(pr_file, static_cast<proto::FileInfoType>(file_type));
                proto::set_deleted(pr_file, false);
                proto::set_sequence(pr_file, 4);
                proto::set_version(pr_file, v);

                for (auto &name : {"a", "b", "c", "d"}) {
                    proto::set_name(pr_file, name);
                    builder->local_update(folder->get_id(), pr_file);
                }
                builder->apply(*sup);
                REQUIRE(test::count_children(*local_folder) == 4);
                test::apply_children(*local_folder, [](model::file_info_t &f) { f.mark_local(false); });
                paths = {};
                builder->scan_start(folder->get_id()).apply(*sup);

                auto expected = paths_t{
                    "a",
                    "b",
                    "c",
                    "d",
                };
                CHECK(paths == expected);

                builder->scan_start(folder->get_id()).apply(*sup);
                CHECK(paths == expected);
            }
            SECTION("order of deletion (2)") {
                auto file_type = GENERATE(0, 1);

                auto pr_file = proto::FileInfo{};
                proto::set_type(pr_file, proto::FileInfoType::DIRECTORY);
                proto::set_deleted(pr_file, false);
                proto::set_sequence(pr_file, 4);
                proto::set_version(pr_file, v);

                for (auto &name : {"a", "a/1", "a/2", "a/3", "b", "b/1", "b/2", "b/3", "a/2/xx", "a/2/yy"}) {
                    proto::set_name(pr_file, name);
                    builder->local_update(folder->get_id(), pr_file);
                }
                builder->apply(*sup);
                REQUIRE(test::count_children(*local_folder) == 10);
                test::apply_children(*local_folder, [](model::file_info_t &f) { f.mark_local(false); });
                paths = {};
                builder->scan_start(folder->get_id()).apply(*sup);

                // clang-format off
                auto expected_rm = paths_t{
                    "a/1",
                    "a/2/xx",
                    "a/2/yy",
                    "a/2",
                    "a/3",
                    "a",
                    "b/1",
                    "b/2",
                    "b/3",
                    "b",
                };
                // clang-format on
                auto expected_avail = paths_t{
                    "a", "a/1", "a/2", "a/2/xx", "a/2/yy", "a/3", "b", "b/1", "b/2", "b/3",
                };
                // clang-format on
                CHECK(paths == expected_rm);

                available = {};
                builder->scan_start(folder->get_id()).apply(*sup);
                CHECK(paths == expected_rm);
                CHECK(available == expected_avail);
            }
        }

        paths_t paths;
        paths_t available;
    };
    F().run();
}

void test_changed() {
    struct F : fixture_t {
        void main(const utils::allocator_t &allocator) noexcept override {
            auto root_path = path_guard.get_view(allocator);

            sys::error_code ec;
            auto &blocks = cluster->get_blocks();
            auto my_short_id = my_device->device_id().get_uint();

            auto v = proto::Vector();
            auto &counter = proto::add_counters(v);
            proto::set_id(counter, my_short_id);
            proto::set_value(counter, 1);

            SECTION("change all content of a small file") {
                auto data_1 = as_owned_bytes("12345");
                auto data_2 = as_owned_bytes("67890");
                auto data_x = as_owned_bytes("5432109876");

                auto hash_1 = utils::sha256_digest(data_1).value();
                auto hash_2 = utils::sha256_digest(data_2).value();
                auto hash_4 = utils::sha256_digest(data_x).value();

                auto pr_file = proto::FileInfo{};
                auto file_name = utils::make_native_view(L"файлик.bin", allocator);
                auto file_path = root_path / file_name;

                proto::set_name(pr_file, file_name.get_full_name());
                proto::set_sequence(pr_file, 4);
                proto::set_version(pr_file, v);

                auto b_1 = proto::BlockInfo();
                proto::set_hash(b_1, hash_1);
                proto::set_size(b_1, data_1.size());

                auto b_2 = proto::BlockInfo();
                proto::set_hash(b_2, hash_2);
                proto::set_offset(b_2, data_1.size());
                proto::set_size(b_2, data_2.size());

                proto::add_blocks(pr_file, b_1);
                proto::add_blocks(pr_file, b_2);
                proto::set_size(pr_file, data_1.size() + data_2.size());

                builder->local_update(folder->get_id(), pr_file).apply(*sup);
                REQUIRE(test::count_children(*local_folder) == 1);
                REQUIRE(blocks.size() == 2);

                write_file(file_path, "5432109876");

                auto file_1 = local_folder->get_by_path(file_name.get_full_name());
                file_1->mark_local(false);
                auto seq_1 = file_1->get_sequence();

                builder->scan_start(folder->get_id()).apply(*sup);
                REQUIRE(folder->get_scan_finish() >= folder->get_scan_start());

                CHECK(test::count_children(*local_folder) == 1);
                CHECK(blocks.size() == 1);
                auto file_2 = local_folder->get_by_path(file_name.get_full_name());
                CHECK(file_2->is_local());
                REQUIRE(file_2->iterate_blocks().get_total() == 1);
                CHECK(file_2->iterate_blocks().next()->get_hash() == hash_4);
                auto seq_2 = file_2->get_sequence();
                CHECK(seq_2 > seq_1);
            }
            SECTION("file meta changed") {
                auto data_1_str = std::string("12345");
                auto data_1 = as_owned_bytes(data_1_str);
                auto hash_1 = utils::sha256_digest(data_1).value();

                auto pr_file = proto::FileInfo{};
                auto file_name = utils::make_native_view(L"файлик.bin", allocator);
                auto file_path = root_path / file_name;

                proto::set_name(pr_file, file_name.get_full_name());
                proto::set_sequence(pr_file, 4);
                proto::set_version(pr_file, v);

                auto b_1 = proto::BlockInfo();
                proto::set_hash(b_1, hash_1);
                proto::set_size(b_1, data_1.size());

                proto::add_blocks(pr_file, b_1);
                proto::set_size(pr_file, data_1.size());

                write_file(file_path, data_1_str);

                auto modified = last_write_time(file_path);
                auto perms = static_cast<uint32_t>(0444);
                bool perms_changed = false;

                SECTION("modification time changed") {
                    proto::set_permissions(pr_file, perms);
                    proto::set_modified_s(pr_file, modified - 10);
                }
                SECTION("permissions changed") {
                    proto::set_permissions(pr_file, perms - 1);
                    proto::set_modified_s(pr_file, modified);
                    perms_changed = true;
                }

                builder->local_update(folder->get_id(), pr_file).apply(*sup);
                REQUIRE(test::count_children(*local_folder) == 1);
                REQUIRE(blocks.size() == 1);

                auto file_1 = local_folder->get_by_path(file_name.get_full_name());
                file_1->mark_local(false);
                auto seq_1 = file_1->get_sequence();

                builder->scan_start(folder->get_id()).apply(*sup);
                REQUIRE(folder->get_scan_finish() >= folder->get_scan_start());

                CHECK(test::count_children(*local_folder) == 1);
                auto file_2 = local_folder->get_by_path(file_name.get_full_name());
                CHECK(file_2->is_local());
                REQUIRE(file_2->iterate_blocks().get_total() == 1);
                CHECK(file_2->iterate_blocks().next()->get_hash() == hash_1);
                auto seq_2 = file_2->get_sequence();

                if (!perms_changed || metadata_comparator.permissions_supported) {
                    CHECK(seq_2 > seq_1);
                } else {
                    CHECK(seq_2 == seq_1);
                }
            }
            SECTION("dir meta changed") {
                auto pr_file = proto::FileInfo{};
                auto file_name = utils::make_native_view(L"папка", allocator);
                auto file_path = root_path / file_name;

                create_directories(file_path);

                auto modified = last_write_time(file_path);
                auto perms = permissions(file_path);
                bool perms_changed = false;

                proto::set_name(pr_file, file_name.get_full_name());
                proto::set_sequence(pr_file, 4);
                proto::set_version(pr_file, v);
                proto::set_type(pr_file, proto::FileInfoType::DIRECTORY);

                SECTION("modification time changed") {
                    proto::set_permissions(pr_file, perms);
                    proto::set_modified_s(pr_file, modified - 10);
                }
                SECTION("permissions changed") {
                    proto::set_permissions(pr_file, perms - 1);
                    proto::set_modified_s(pr_file, modified);
                    perms_changed = true;
                }

                builder->local_update(folder->get_id(), pr_file).apply(*sup);
                REQUIRE(test::count_children(*local_folder) == 1);

                auto file_1 = local_folder->get_by_path(file_name.get_full_name());
                file_1->mark_local(false);
                auto seq_1 = file_1->get_sequence();

                builder->scan_start(folder->get_id()).apply(*sup);
                REQUIRE(folder->get_scan_finish() >= folder->get_scan_start());

                CHECK(test::count_children(*local_folder) == 1);
                auto file_2 = local_folder->get_by_path(file_name.get_full_name());
                CHECK(file_2->is_local());
                auto seq_2 = file_2->get_sequence();

                if (perms_changed && metadata_comparator.permissions_supported) {
                    CHECK(seq_2 > seq_1);
                } else {
                    CHECK(seq_2 == seq_1);
                }
            }
            if (metadata_comparator.symlinks_supported) {
                SECTION("symlink target changed") {
                    auto file_path = root_path / "symlink";
                    auto target_1 = utils::make_native_view("/some/where", allocator);
                    create_symlink(target_1, file_path, ec);
                    builder->scan_start(folder->get_id()).apply(*sup);
                    REQUIRE(test::count_children(*local_folder) == 1);
                    auto file_1 = local_folder->get_by_path(file_path.get_filename());
                    REQUIRE(file_1);
                    auto seq_1 = file_1->get_sequence();

                    builder->scan_start(folder->get_id()).apply(*sup);
                    REQUIRE(folder->get_scan_finish() >= folder->get_scan_start());

                    remove_all(file_path);
                    auto target_2 = utils::make_native_view("/some/where/2", allocator);
                    create_symlink(target_2, file_path);
                    builder->scan_start(folder->get_id()).apply(*sup);

                    auto file_2 = local_folder->get_by_path(file_path.get_filename());
                    REQUIRE(file_2);
                    auto seq_2 = file_2->get_sequence();
                    CHECK(seq_2 > seq_1);
                }
            }
            SECTION("append new block") {
                auto block_sz = fs::block_sizes[0];
                auto b1 = std::string(block_sz, '0');
                auto b2 = std::string(block_sz, '1');
                auto b3 = std::string(block_sz, '2');

                auto data_1 = as_owned_bytes(b1);
                auto data_2 = as_owned_bytes(b2);
                auto data_3 = as_owned_bytes(b3);

                auto hash_1 = utils::sha256_digest(data_1).value();
                auto hash_2 = utils::sha256_digest(data_2).value();
                auto hash_3 = utils::sha256_digest(data_3).value();

                auto pr_file = proto::FileInfo{};
                auto file_name = utils::make_native_view(L"файлик.bin", allocator);
                auto file_path = root_path / file_name;

                proto::set_name(pr_file, file_name.get_full_name());
                proto::set_sequence(pr_file, 4);
                proto::set_version(pr_file, v);

                auto b_1 = proto::BlockInfo();
                proto::set_hash(b_1, hash_1);
                proto::set_size(b_1, data_1.size());

                auto b_2 = proto::BlockInfo();
                proto::set_hash(b_2, hash_2);
                proto::set_offset(b_2, data_1.size());
                proto::set_size(b_2, data_2.size());

                proto::add_blocks(pr_file, b_1);
                proto::add_blocks(pr_file, b_2);
                proto::set_size(pr_file, data_1.size() + data_2.size());

                builder->local_update(folder->get_id(), pr_file).apply(*sup);
                REQUIRE(test::count_children(*local_folder) == 1);
                REQUIRE(blocks.size() == 2);

                write_file(file_path, b1 + b2 + b3);

                auto file_1 = local_folder->get_by_path(file_name.get_full_name());
                file_1->mark_local(false);
                auto seq_1 = file_1->get_sequence();

                builder->scan_start(folder->get_id()).apply(*sup);
                REQUIRE(folder->get_scan_finish() >= folder->get_scan_start());

                CHECK(test::count_children(*local_folder) == 1);
                CHECK(blocks.size() == 3);
                auto file_2 = local_folder->get_by_path(file_name.get_full_name());
                CHECK(file_2->is_local());
                REQUIRE(file_2->iterate_blocks().get_total() == 3);
                REQUIRE(file_2->iterate_blocks(2).next()->get_hash() == hash_3);
                REQUIRE(file_2->get_size() == block_sz * 3);
                auto seq_2 = file_2->get_sequence();
                CHECK(seq_2 > seq_1);
            }
        }
    };
    F().run();
}

void test_type_change() {
    struct F : fixture_t {
        void main(const utils::allocator_t &allocator) noexcept override {
            auto root_path = path_guard.get_view(allocator);
            auto my_short_id = my_device->device_id().get_uint();
            auto pr_file = proto::FileInfo{};
            auto file_name = utils::make_native_view(L"файлик.bin", allocator);
            proto::set_name(pr_file, file_name.get_full_name());
            proto::set_sequence(pr_file, 4);
            auto &v = proto::get_version(pr_file);
            auto &counter = proto::add_counters(v);
            proto::set_id(counter, my_short_id);
            proto::set_value(counter, 1);
            auto file_path = root_path / file_name;

            SECTION("has been dir") {
                proto::set_type(pr_file, proto::FileInfoType::DIRECTORY);
                builder->local_update(folder->get_id(), pr_file).apply(*sup);
                auto file_1 = local_folder->get_by_path(file_name.get_full_name());
                REQUIRE(file_1->is_dir());
                auto seq_1 = file_1->get_sequence();

                SECTION(" -> regular file") {
                    write_file(file_path, "");
                    builder->scan_start(folder->get_id()).apply(*sup);
                    REQUIRE(folder->get_scan_finish() >= folder->get_scan_start());
                    auto file_2 = local_folder->get_by_path(file_name.get_full_name());
                    REQUIRE(file_2->is_file());
                    auto seq_2 = file_2->get_sequence();
                    CHECK(seq_2 > seq_1);
                }
                if (metadata_comparator.symlinks_supported) {
                    SECTION(" -> symlink") {
                        create_symlink(utils::make_native_view("/some/where", allocator), file_path);
                        builder->scan_start(folder->get_id()).apply(*sup);
                        REQUIRE(folder->get_scan_finish() >= folder->get_scan_start());
                        auto file_2 = local_folder->get_by_path(file_name.get_full_name());
                        REQUIRE(file_2->is_link());
                        auto seq_2 = file_2->get_sequence();
                        CHECK(seq_2 > seq_1);
                    }
                }
            }
            SECTION("has been regular file") {
                proto::set_type(pr_file, proto::FileInfoType::FILE);
                builder->local_update(folder->get_id(), pr_file).apply(*sup);
                auto file_1 = local_folder->get_by_path(file_name.get_full_name());
                REQUIRE(file_1->is_file());
                auto seq_1 = file_1->get_sequence();
                SECTION(" -> dir") {
                    create_directories(file_path);
                    builder->scan_start(folder->get_id()).apply(*sup);
                    REQUIRE(folder->get_scan_finish() >= folder->get_scan_start());
                    auto file_2 = local_folder->get_by_path(file_name.get_full_name());
                    REQUIRE(file_2->is_dir());
                    auto seq_2 = file_2->get_sequence();
                    CHECK(seq_2 > seq_1);
                }
                if (metadata_comparator.symlinks_supported) {
                    SECTION(" -> symlink") {
                        create_symlink(utils::make_native_view("/some/where", allocator), file_path);
                        builder->scan_start(folder->get_id()).apply(*sup);
                        REQUIRE(folder->get_scan_finish() >= folder->get_scan_start());
                        auto file_2 = local_folder->get_by_path(file_name.get_full_name());
                        REQUIRE(file_2->is_link());
                        auto seq_2 = file_2->get_sequence();
                        CHECK(seq_2 > seq_1);
                    }
                }
            }
            if (metadata_comparator.symlinks_supported) {
                SECTION("has been symlink") {
                    proto::set_type(pr_file, proto::FileInfoType::SYMLINK);
                    builder->local_update(folder->get_id(), pr_file).apply(*sup);
                    auto file_1 = local_folder->get_by_path(file_name.get_full_name());
                    REQUIRE(file_1->is_link());
                    auto seq_1 = file_1->get_sequence();
                    SECTION(" -> dir") {
                        create_directories(file_path);
                        builder->scan_start(folder->get_id()).apply(*sup);
                        REQUIRE(folder->get_scan_finish() >= folder->get_scan_start());
                        auto file_2 = local_folder->get_by_path(file_name.get_full_name());
                        REQUIRE(file_2->is_dir());
                        auto seq_2 = file_2->get_sequence();
                        CHECK(seq_2 > seq_1);
                    }
                    SECTION(" -> regular file") {
                        write_file(file_path, "");
                        builder->scan_start(folder->get_id()).apply(*sup);
                        REQUIRE(folder->get_scan_finish() >= folder->get_scan_start());
                        auto file_2 = local_folder->get_by_path(file_name.get_full_name());
                        REQUIRE(file_2->is_file());
                        auto seq_2 = file_2->get_sequence();
                        CHECK(seq_2 > seq_1);
                    }
                }
            }
        }
    };
    F().run();
}

void test_resurrection() {
    struct F : fixture_t {
        void main(const utils::allocator_t &allocator) noexcept override {
            auto root_path = path_guard.get_view(allocator);
            create_directories(root_path / L"a/b/c");
            write_file(root_path / "a/b/c/file.bin", "12345");

            builder->scan_start(folder->get_id()).apply(*sup);
            REQUIRE(test::count_children(*local_folder) == 4);

            auto dir_a = local_folder->get_by_path("a");
            auto dir_b = local_folder->get_by_path("a/b");
            auto dir_c = local_folder->get_by_path("a/b/c");
            auto file = local_folder->get_by_path("a/b/c/file.bin");

            REQUIRE(dir_a);
            REQUIRE(dir_b);
            REQUIRE(dir_c);
            REQUIRE(file);
            REQUIRE(file->get_size() == 5);

            CHECK(!dir_a->is_deleted());
            CHECK(!dir_b->is_deleted());
            CHECK(!dir_c->is_deleted());
            CHECK(!file->is_deleted());

            remove_all(root_path / L"a");
            builder->scan_start(folder->get_id()).apply(*sup);

            CHECK(dir_a->is_deleted());
            CHECK(dir_b->is_deleted());
            CHECK(dir_c->is_deleted());
            CHECK(file->is_deleted());

            create_directories(root_path / L"a/b/c");
            write_file(root_path / "a/b/c/file.bin", "12345");

            builder->scan_start(folder->get_id()).apply(*sup);

            CHECK(!dir_a->is_deleted());
            CHECK(!dir_b->is_deleted());
            CHECK(!dir_c->is_deleted());
            CHECK(!file->is_deleted());
            REQUIRE(file->get_size() == 5);
        }
    };
    F().run();
}

void test_partial_scan() {
    struct F : fixture_t {
        void main(const utils::allocator_t &allocator) noexcept override {
            auto root_path = path_guard.get_view(allocator);
            auto my_short_id = my_device->device_id().get_uint();
            auto dir_1 = root_path / L"а/б/в";
            auto dir_2 = root_path / L"x/y/z";
            auto file_1 = dir_1 / L"файл-1.bin";
            auto file_2 = dir_2 / L"файл-2.bin";

            create_directories(dir_1);
            create_directories(dir_2);
            write_file(file_1, "12345");
            write_file(file_2, "67890");
            builder->scan_start(folder->get_id()).apply(*sup);
            REQUIRE(test::count_children(*local_folder) == 6 + 2);

            auto f_1 = local_folder->get_by_path(narrow(L"а/б/в/файл-1.bin"));
            auto f_2 = local_folder->get_by_path(narrow(L"x/y/z/файл-2.bin"));

            REQUIRE(f_1);
            REQUIRE(f_2);

            auto seq_1 = f_1->get_sequence();
            auto seq_2 = f_2->get_sequence();

            write_file(file_1, "1234567890");
            write_file(file_2, "6789012345");
            SECTION("existing dir") {
                auto subdir = GENERATE(L"а", L"а/б", L"а/б/в");
                auto path = utils::path_t::make_generic(narrow(subdir));
                builder->scan_start(folder->get_id(), std::move(path)).apply(*sup);
                CHECK(subdir != std::wstring_view());
                REQUIRE(test::count_children(*local_folder) == 6 + 2);
                CHECK(f_1->get_sequence() != seq_1);
                CHECK(f_2->get_sequence() == seq_2);
            }
            SECTION("non-existing dir") {
                builder->scan_start(folder->get_id()).apply(*sup);
                // auto subdir = narrow(GENERATE(L"а", L"а/б", L"а/б/в"));
                auto subdir = narrow(GENERATE(L"а"));
                remove_all(root_path / subdir);
                INFO("subdir: " << subdir);
                CHECK(subdir != std::string_view{});
                auto path = utils::path_t::make_generic(narrow(L"а/б/в"));
                builder->scan_start(folder->get_id(), std::move(path)).apply(*sup);
                auto dir = local_folder->get_by_path(narrow(L"а/б/в"));
                REQUIRE(dir);
#if 0
                auto aug = folder->get_augmentation().get();
                auto folder_entity = static_cast<presentation::folder_entity_t *>(aug);
                auto &a_entity = *folder_entity->get_children().begin();
                auto &b_entity = *a_entity->get_children().begin();
                auto &c_entity = *b_entity->get_children().begin();
                auto presence = c_entity->get_presence(my_device.get());
                auto &entity_stats = c_entity->get_stats();
                auto &presence_stats = presence->get_stats();
                CHECK(entity_stats.entities == 2);
                CHECK(entity_stats.entities == presence_stats.local_entries);
#endif
                CHECK(!folder->is_suspended());
            }
            SECTION("resurrection") {
                remove_all(root_path / L"а");
                auto dir_a = local_folder->get_by_path(narrow(L"а"));
                auto dir_x = local_folder->get_by_path("x");
                auto dir_b = local_folder->get_by_path(narrow(L"а/б"));
                auto dir_c = local_folder->get_by_path(narrow(L"а/б/в"));
                auto path = utils::path_t::make_generic(narrow(L"а/б"));
                builder->scan_start(folder->get_id(), path.clone()).apply(*sup);

                REQUIRE(dir_a->is_deleted());
                REQUIRE(dir_b->is_deleted());
                REQUIRE(dir_c->is_deleted());
                CHECK(!dir_x->is_deleted());

                create_directories(root_path / L"а/б/в");
                builder->scan_start(folder->get_id(), path.clone()).apply(*sup);

                CHECK(!dir_a->is_deleted());
                CHECK(!dir_b->is_deleted());
                CHECK(!dir_c->is_deleted());
                CHECK(!dir_x->is_deleted());
            }
        }
    };
    F().run();
}

void test_scan_errors() {
    struct F : fixture_t {
        F() {
            processor = [&](fs::fs_slave_t *slave) {
                slave->ec = {};
                sup->log->info("executing foreign task: {}", execute_slave(*slave));
            };
        }

        std::uint32_t get_hash_limit() override { return 100; }

        void execute(fs::message::foreign_executor_t &req) noexcept override {
            ++exec_attempts;
            if (exec_pool) {
                sup->log->info("processing foreign task (left = {})", exec_pool);
                auto slave = static_cast<fs::fs_slave_t *>(req.payload.get());
                processor(slave);
                --exec_pool;
            } else {
                sup->log->info("ignoring foreign task execution");
            }
        }

        void main(const utils::allocator_t &allocator) noexcept override {
            auto root_path = path_guard.get_view(allocator);
            SECTION("missing start dir (in model)") {
                auto path = utils::path_t::make_generic("non-existing-dir");
                builder->scan_start(folder->get_id(), path.clone()).apply(*sup);
                CHECK(!folder->is_scanning());
                CHECK(folder->get_scan_finish() >= folder->get_scan_start());
                CHECK(exec_attempts == 0);
            }
            if (metadata_comparator.permissions_supported) {
                SECTION("root dir errors") {
                    SECTION("missing root dir") { folder->set_path((root_path / "some-dir").detach()); }
                    SECTION("no permissions to read outer dir") {
                        folder->set_path((root_path / "some-dir").detach());
                        chmod(root_path, 0);
                    }
                    builder->scan_start(folder->get_id()).apply(*sup);
                    REQUIRE(folder->is_suspended());
                    REQUIRE(folder->get_suspend_reason().message() != "");
                    CHECK(!folder->is_scanning());
                    CHECK(folder->get_scan_finish() >= folder->get_scan_start());
                    chmod(root_path, 0777);
                    CHECK(exec_attempts == 1);
                }
                SECTION("non-root errors (non-win32)") {
                    auto dir_path = root_path / "d1" / "d2";
                    auto d1_path = dir_path.get_parent();
                    create_directories(dir_path);

                    auto perms = permissions(d1_path);
                    chmod(d1_path, 0);

                    builder->scan_start(folder->get_id()).apply(*sup);

                    auto ec = sys::error_code{};
                    create_directories(d1_path / L"авось", ec);
                    chmod(d1_path, 0777);

                    if (ec) {
                        REQUIRE(!folder->is_suspended());
                        CHECK(!folder->is_scanning());
                        CHECK(folder->get_scan_finish() >= folder->get_scan_start());
                        CHECK(test::count_children(*local_folder) == 0);
                    } else {
                        INFO("Skipping due to unability to prohibit directories creation");
                    }
                }
#ifndef SYNCSPIRIT_WIN
                SECTION("non-sync'able entity (named fifo file)") {
                    auto fifo_path = root_path / "fifo";
                    REQUIRE(mknod(fifo_path.get_full_name().data(), S_IFIFO | 0666, 0) == 0);
                    builder->scan_start(folder->get_id()).apply(*sup);
                    CHECK(!folder->is_scanning());
                    CHECK(folder->get_scan_finish() >= folder->get_scan_start());
                    CHECK(test::count_children(*local_folder) == 0);
                }
#endif
            }
            SECTION("generic task error") {
                exec_pool = 1;
                auto dir_path = root_path / "d1" / "d2";
                auto d1_path = dir_path.get_parent();
                create_directories(dir_path);

                builder->scan_start(folder->get_id()).apply(*sup);
                CHECK(!folder->is_scanning());
                CHECK(folder->get_scan_finish() >= folder->get_scan_start());
                CHECK(test::count_children(*local_folder) == 0);
            }
            SECTION("scan dir errors") {
                int mocked = 0;
                auto generator_type = GENERATE(0, 1);
                auto do_mock = [&](const utils::poly_path_view_t &dir_path) {
                    processor = [&, dir_path = std::string(dir_path.get_full_name())](fs::fs_slave_t *slave) {
                        slave->ec = {};
                        bool do_exec = true;
                        if (!slave->tasks_in.empty()) {
                            auto task = &slave->tasks_in.front();
                            auto scan_task = std::get_if<fs::task::scan_dir_t>(task);
                            if (scan_task) {
                                if (scan_task->path.get_full_name() == dir_path) {
                                    ++mocked;
                                    do_exec = false;
                                    auto ec = r::make_error_code(r::error_code_t::cancelled);
                                    sup->log->info("mocking result {}", generator_type);
                                    if (generator_type == 0) {
                                        scan_task->ec = {};
                                        auto info = fs::task::child_info_t();
                                        auto view = scan_task->path.get_view(allocator);
                                        info.path = (view / "xx").detach();
                                        info.ec = ec;
                                        scan_task->child_infos.emplace_back(std::move(info));
                                    } else {
                                        scan_task->ec = ec;
                                    }
                                    slave->tasks_out.emplace_back(std::move(*task));
                                    slave->tasks_in.pop_front();
                                }
                            }
                        }
                        if (do_exec) {
                            sup->log->info("executing foreign task: {}", execute_slave(*slave));
                        }
                    };
                };

                auto my_short_id = my_device->device_id().get_uint();
                auto dir_path = root_path / "d1";
                auto d1_path = dir_path.get_parent();
                create_directories(dir_path);

                auto pr_dir = proto::FileInfo{};
                proto::set_name(pr_dir, "d1");
                proto::set_sequence(pr_dir, 4);
                proto::set_type(pr_dir, proto::FileInfoType::DIRECTORY);
                auto &v = proto::get_version(pr_dir);
                auto &counter = proto::add_counters(v);
                proto::set_id(counter, my_short_id);
                proto::set_value(counter, 1);
                builder->local_update(folder->get_id(), pr_dir).apply(*sup);
                REQUIRE(test::count_children(*local_folder) == 1);
                auto dir_file = static_cast<model::file_info_t *>(*local_folder->get_children().begin());

                SECTION("new file") {
                    do_mock(dir_path);
                    builder->scan_start(folder->get_id()).apply(*sup);
                    CHECK(test::count_children(*local_folder) == 1);
                }
                SECTION("existing file") {
                    auto pr_file = proto::FileInfo{};
                    proto::set_name(pr_file, "d1/xx");
                    proto::set_sequence(pr_file, 5);
                    auto &v = proto::get_version(pr_file);
                    auto &counter = proto::add_counters(v);
                    proto::set_id(counter, my_short_id);
                    proto::set_value(counter, 1);
                    builder->local_update(folder->get_id(), pr_file).apply(*sup);

                    do_mock(dir_path);
                    builder->scan_start(folder->get_id()).apply(*sup);
                    CHECK(test::count_children(*local_folder) == 2);

                    auto file = local_folder->get_by_path("d1/xx");
                    CHECK(file->is_locally_available());
                }

                CHECK(dir_file->is_locally_available());
                CHECK(mocked == 1);
                CHECK(!folder->is_scanning());
                CHECK(folder->get_scan_finish() >= folder->get_scan_start());
            }
        }

        std::uint32_t exec_pool = 5;
        std::uint32_t exec_attempts = 0;
        task_processor_t processor;
    };
    F().run();
}

void test_read_errors() {
    struct F : fixture_t {
        F() : fixture_t{false} {
            processor = [&](fs::fs_slave_t *slave) {
                slave->ec = {};
                sup->log->info("executing foreign task: {}", execute_slave(*slave));
            };
        }

        std::uint32_t get_hash_limit() override { return hash_limit; }

        void execute(fs::message::foreign_executor_t &req) noexcept override {
            if (exec_pool) {
                sup->log->info("processing foreign task (left = {})", exec_pool);
                auto slave = static_cast<fs::fs_slave_t *>(req.payload.get());
                processor(slave);
                --exec_pool;
            } else {
                sup->log->info("ignoring foreign task execution");
            }
        }

        void main(const utils::allocator_t &allocator) noexcept override {
            auto root_path = path_guard.get_view(allocator);
            if (metadata_comparator.permissions_supported) {
                SECTION("small unknown/new file") {
                    launch_target();
                    auto file_path = root_path / "file.bin";
                    write_file(file_path, "12345");
                    chmod(file_path, 0);

                    if (read_file(file_path) == "") {
                        builder->scan_start(folder->get_id()).apply(*sup);
                        CHECK(!folder->is_scanning());
                        CHECK(folder->get_scan_finish() >= folder->get_scan_start());
                        CHECK(test::count_children(*local_folder) == 0);
                    }
                }
                SECTION("small known file") {
                    launch_target();
                    auto file_path = root_path / "file.bin";
                    write_file(file_path, "12345");

                    builder->scan_start(folder->get_id()).apply(*sup);
                    CHECK(!folder->is_scanning());
                    CHECK(folder->get_scan_finish() >= folder->get_scan_start());
                    REQUIRE(test::count_children(*local_folder) == 1);

                    auto file_1 = static_cast<model::file_info_t *>(*local_folder->get_children().begin());
                    CHECK(!file_1->is_unreachable());
                    CHECK(file_1->is_locally_available());

                    auto max_seq = local_folder->get_max_sequence();

                    chmod(file_path, 0);
                    if (read_file(file_path) == "") {
                        builder->scan_start(folder->get_id()).apply(*sup);
                        CHECK(!folder->is_scanning());
                        CHECK(folder->get_scan_finish() >= folder->get_scan_start());
                        REQUIRE(test::count_children(*local_folder) == 1);

                        CHECK(file_1->is_unreachable());
                        CHECK(!file_1->is_locally_available());
                        CHECK(local_folder->get_max_sequence() == max_seq);
                    }
                }
            }
            SECTION("large unknown file") {
                auto file_path = root_path / "file.bin";
                auto block_sz = fs::block_sizes[0];
                auto count = std::uint32_t{5};
                auto b = std::string(block_sz * count, 'x');
                write_file(file_path, b);

                auto do_mock = [&](std::int32_t block_index) {
                    processor = [&, count, block_index](fs::fs_slave_t *slave) {
                        slave->ec = {};
                        bool do_exec = true;
                        if (!slave->tasks_in.empty()) {
                            auto task = &slave->tasks_in.front();
                            auto iterator = std::get_if<fs::task::segment_iterator_t>(task);
                            if (iterator) {
                                if (iterator->block_index == block_index) {
                                    do_exec = false;
                                    auto ec = r::make_error_code(r::error_code_t::cancelled);
                                    iterator->ec = ec;
                                    sup->log->info("mocking result {} block", block_index);
                                    slave->tasks_out.emplace_back(std::move(*task));
                                    slave->tasks_in.pop_front();
                                }
                            }
                        }
                        if (do_exec) {
                            sup->log->info("executing foreign task: {}", execute_slave(*slave));
                        }
                    };
                };

                using pair_t = std::tuple<std::int32_t, std::int32_t>;
                // clang-format off
                auto pair = GENERATE(table<std::int32_t, std::int32_t>({
                    pair_t{0, 1},
                    pair_t{1, 1},
                    pair_t{2, 1},
                    pair_t{3, 1},
                    pair_t{4, 1},
                    pair_t{2, 2},
                }));
                // clang-format on

                std::int32_t block_index;
                std::tie(block_index, hash_limit) = pair;

                do_mock(block_index);
                launch_target();

                INFO("block index = " << block_index << ", hash limit = " << hash_limit);
                builder->scan_start(folder->get_id()).apply(*sup);
                CHECK(!folder->is_scanning());
                CHECK(folder->get_scan_finish() >= folder->get_scan_start());
                CHECK(test::count_children(*local_folder) == 0);
                CHECK(hasher->digested_blocks <= block_index + hash_limit);
            }
            if (metadata_comparator.permissions_supported) {
                SECTION("cannot read existing dir") {
                    launch_target();
                    auto dir_path = root_path / L"папка";
                    auto subdir_path = dir_path / L"подпапка";
                    auto file_path = subdir_path / "файл.bin";
                    create_directories(subdir_path);
                    write_file(file_path, "12345");
                    builder->scan_start(folder->get_id()).apply(*sup);
                    CHECK(!folder->is_scanning());
                    CHECK(folder->get_scan_finish() >= folder->get_scan_start());
                    CHECK(test::count_children(*local_folder) == 3);

                    auto file_1 = local_folder->get_by_path(utils::path_t::make_generic(L"папка"));
                    auto file_2 = local_folder->get_by_path(utils::path_t::make_generic(L"папка/подпапка"));
                    auto file_3 = local_folder->get_by_path(utils::path_t::make_generic(L"папка/подпапка/файл.bin"));
                    REQUIRE(file_1);
                    REQUIRE(file_2);
                    REQUIRE(file_3);

                    auto max_seq = local_folder->get_max_sequence();

                    auto perms = permissions(dir_path);
                    chmod(dir_path, 0);

                    auto ec = sys::error_code{};
                    create_directories(dir_path / L"авось", ec);
                    if (ec) {
                        builder->scan_start(folder->get_id()).apply(*sup);
                        chmod(dir_path, perms);

                        CHECK(!folder->is_scanning());
                        CHECK(folder->get_scan_finish() >= folder->get_scan_start());
                        CHECK(test::count_children(*local_folder) == 3);
                        CHECK(local_folder->get_max_sequence() == max_seq);

                        CHECK(file_1->is_unreachable());
                        CHECK(file_2->is_unreachable());
                        CHECK(file_3->is_unreachable());

                        builder->scan_start(folder->get_id()).apply(*sup);
                        CHECK(folder->get_scan_finish() >= folder->get_scan_start());
                        CHECK(test::count_children(*local_folder) == 3);
                        CHECK(local_folder->get_max_sequence() == max_seq);

                        CHECK(!file_1->is_unreachable());
                        CHECK(!file_2->is_unreachable());
                        CHECK(!file_3->is_unreachable());
                    }
                }
            }
        }
        std::uint32_t exec_pool = 10;
        task_processor_t processor;
        std::uint32_t hash_limit = 10;
    };
    F().run();
}

void test_leaks() {
    struct F : fixture_t {
        void launch_hasher() noexcept override {
            hasher = sup->create_actor<managed_hasher_t>().index(1).auto_reply(false).timeout(timeout).finish().get();
        }
        void main(const utils::allocator_t &allocator) noexcept override {
            auto root_path = path_guard.get_view(allocator);
            write_file(root_path / "file-1.bin", "12345");
            write_file(root_path / "file-2.bin", "12345");
            builder->scan_start(folder->get_id()).apply(*sup);
            CHECK(folder->is_scanning());

            target->do_shutdown();
            sup->do_process();
            CHECK(test::count_children(*local_folder) == 0);

            hasher->process_requests();
            sup->do_process();
        }
    };
    F().run();
}

void test_hashing_fail() {
    struct F : fixture_t {
        std::uint32_t get_hash_limit() override { return 2; }
        void launch_hasher() noexcept override {
            hasher = sup->create_actor<managed_hasher_t>().index(1).subscribe(false).timeout(timeout).finish().get();
        }
        void main(const utils::allocator_t &allocator) noexcept override {
            auto root_path = path_guard.get_view(allocator);
            auto block_sz = fs::block_sizes[0];
            auto b = std::string(block_sz * 5, 'x');
            write_file(root_path / "file.bin", b);
            builder->scan_start(folder->get_id()).apply(*sup);

            sup->do_process();
            CHECK(!folder->get_scan_start().is_special());
            CHECK(!folder->get_scan_finish().is_special());
            CHECK(folder->get_scan_finish() >= folder->get_scan_start());
            CHECK(test::count_children(*local_folder) == 0);
        }
    };
    F().run();
}

void test_incomplete() {
    struct F : fixture_t {
        void main(const utils::allocator_t &allocator) noexcept override {
            using clock_t = std::chrono::system_clock;

            auto root_path = path_guard.get_view(allocator);
            auto sha256 = peer_device->device_id().get_sha256();
            auto block_sz = fs::block_sizes[0];
            auto path = root_path / L"файл.syncspirit-tmp";

            auto pr_file = proto::FileInfo{};
            auto file_name = narrow(L"файл");
            proto::set_name(pr_file, file_name);
            proto::set_sequence(pr_file, 4);
            auto &v = proto::get_version(pr_file);
            auto &counter = proto::add_counters(v);
            proto::set_id(counter, 55);
            proto::set_value(counter, 2);
            proto::set_modified_s(pr_file, 1234567890);

            auto data_1 = as_owned_bytes("12345");
            auto data_2 = as_owned_bytes("67890");
            auto hash_1 = utils::sha256_digest(data_1).value();
            auto hash_2 = utils::sha256_digest(data_2).value();
            auto b_1 = proto::BlockInfo();
            proto::set_hash(b_1, hash_1);
            proto::set_size(b_1, data_1.size());
            auto b_2 = proto::BlockInfo();
            proto::set_hash(b_2, hash_2);
            proto::set_offset(b_2, data_1.size());
            proto::set_size(b_2, data_2.size());
            auto m_time = clock_t::to_time_t(clock_t::now()) - (constants::tmp_min_age * 2);

            SECTION("no in model => remove") {
                write_file(path, "");
                last_write_time(path, m_time);
                builder->scan_start(folder->get_id()).apply(*sup);

                CHECK(test::count_children(*local_folder) == 0);
                CHECK(!exists(path));
            }
            SECTION("exists only in my model => remove") {
                write_file(path, "");
                last_write_time(path, m_time);
                builder->local_update(folder->get_id(), pr_file)
                    .apply(*sup)
                    .then()
                    .scan_start(folder->get_id())
                    .apply(*sup);

                CHECK(test::count_children(*local_folder) == 1);
                CHECK(!exists(path));
            }
            SECTION("found in peer model, remove") {
                auto should_not_exist = true;
                SECTION("size mise mismatch") {
                    proto::add_blocks(pr_file, b_1);
                    proto::set_size(pr_file, data_1.size());
                    builder->make_index(sha256, folder->get_id()).add(pr_file, peer_device).finish().apply(*sup);

                    builder->scan_start(folder->get_id()).apply(*sup);

                    write_file(path, "");
                    last_write_time(path, m_time);

                    builder->scan_start(folder->get_id()).apply(*sup);

                    CHECK(test::count_children(*local_folder) == 0);
                }
                if (metadata_comparator.permissions_supported) {
                    SECTION("cannot read tmp file") {
                        write_file(path, "12345");
                        last_write_time(path, m_time);
                        auto perms = permissions(path);

                        proto::add_blocks(pr_file, b_1);
                        proto::set_size(pr_file, data_1.size());
                        proto::set_permissions(pr_file, perms);
                        proto::set_modified_s(pr_file, last_write_time(path));

                        builder->make_index(sha256, folder->get_id()).add(pr_file, peer_device).finish().apply(*sup);

                        chmod(path, 0);
                        if (read_file(path) == "") {
                            builder->scan_start(folder->get_id()).apply(*sup);
                            CHECK(test::count_children(*local_folder) == 0);
                        } else {
                            builder->scan_start(folder->get_id()).apply(*sup);
                            should_not_exist = false;
                        }
                    }
                }
                SECTION("local version is better than remote (local file does exists)") {
                    write_file(path, "1234");
                    last_write_time(path, m_time);
                    auto p = root_path / file_name;

                    write_file(p, "12345");
                    last_write_time(path, m_time);
                    auto perms = permissions(path);

                    proto::add_blocks(pr_file, b_1);
                    proto::set_size(pr_file, data_1.size());
                    proto::set_permissions(pr_file, perms);
                    proto::set_modified_s(pr_file, last_write_time(p));

                    builder->local_update(folder->get_id(), pr_file).apply(*sup);

                    REQUIRE(test::count_children(*local_folder) == 1);
                    auto seq_1 = local_folder->get_max_sequence();

                    proto::set_value(counter, 1);
                    builder->make_index(sha256, folder->get_id()).add(pr_file, peer_device).finish().apply(*sup);
                    builder->scan_start(folder->get_id()).apply(*sup);

                    auto seq_2 = local_folder->get_max_sequence();
                    REQUIRE(seq_1 == seq_2);
                }
                if (should_not_exist) {
                    CHECK(!exists(path));
                }
            }
            SECTION("2 blocks peer file") {
                proto::add_blocks(pr_file, b_1);
                proto::add_blocks(pr_file, b_2);
                proto::set_size(pr_file, data_1.size() + data_2.size());
                proto::set_no_permissions(pr_file, !metadata_comparator.permissions_supported);

                auto model_path = root_path / file_name;
                SECTION("all blocks match => rename & add into model") {
                    write_file(path, "1234567890");
                    last_write_time(path, m_time);
                    auto perms = permissions(path);

                    proto::set_permissions(pr_file, perms);
                    builder->make_index(sha256, folder->get_id()).add(pr_file, peer_device).finish().apply(*sup);

                    auto max_seq = local_folder->get_max_sequence();
                    builder->scan_start(folder->get_id()).apply(*sup);

                    CHECK(!exists(path));
                    CHECK(exists(model_path));
                    CHECK(read_file(model_path) == "1234567890");
                    CHECK(test::count_children(*local_folder) == 1);
                    auto f = local_folder->get_by_path(file_name);
                    REQUIRE(f);
                    CHECK(f->get_size() == 10);
                    REQUIRE(f->iterate_blocks().get_total() == 2);
                    CHECK(f->iterate_blocks(0).next()->get_hash() == hash_1);
                    CHECK(f->iterate_blocks(1).next()->get_hash() == hash_2);
                    CHECK(local_folder->get_max_sequence() == max_seq + 1);

                    builder->scan_start(folder->get_id()).apply(*sup);
                    auto f2 = local_folder->get_by_path(file_name);
                    CHECK(f2 == f);
                    REQUIRE(f2->iterate_blocks().get_total() == 2);
                    CHECK(local_folder->get_max_sequence() == max_seq + 1);
                }
                SECTION("1st block match") {
                    write_file(path, "1234500000");
                    last_write_time(path, m_time);
                    auto perms = permissions(path);

                    proto::set_permissions(pr_file, perms);
                    builder->make_index(sha256, folder->get_id()).add(pr_file, peer_device).finish().apply(*sup);

                    builder->scan_start(folder->get_id()).apply(*sup);
                    CHECK(exists(path));
                    CHECK(!exists(model_path));
                    CHECK(test::count_children(*local_folder) == 0);

                    auto peer_file = peer_folder->get_by_path(file_name);
                    CHECK(peer_file->iterate_blocks(0).current().first->local_file());
                    CHECK(!peer_file->iterate_blocks(1).current().first->local_file());
                }
                SECTION("2nd block match") {
                    write_file(path, "0000067890");
                    last_write_time(path, m_time);
                    auto perms = permissions(path);

                    proto::set_permissions(pr_file, perms);
                    builder->make_index(sha256, folder->get_id()).add(pr_file, peer_device).finish().apply(*sup);

                    builder->scan_start(folder->get_id()).apply(*sup);
                    CHECK(exists(path));
                    CHECK(!exists(model_path));
                    CHECK(test::count_children(*local_folder) == 0);

                    auto peer_file = peer_folder->get_by_path(file_name);
                    CHECK(!peer_file->iterate_blocks(0).current().first->local_file());
                    CHECK(peer_file->iterate_blocks(1).current().first->local_file());
                }
                SECTION("no block match") {
                    write_file(path, "0000000000");
                    last_write_time(path, m_time);
                    auto perms = permissions(path);

                    proto::set_permissions(pr_file, perms);
                    builder->make_index(sha256, folder->get_id()).add(pr_file, peer_device).finish().apply(*sup);

                    builder->scan_start(folder->get_id()).apply(*sup);
                    CHECK(!exists(path));
                    CHECK(!exists(model_path));
                    CHECK(test::count_children(*local_folder) == 0);
                }
                SECTION("synchronization lock => ignored") {
                    write_file(path, "0000000000");
                    last_write_time(path, m_time);
                    auto perms = permissions(path);
                    proto::set_permissions(pr_file, perms);
                    builder->make_index(sha256, folder->get_id()).add(pr_file, peer_device).finish().apply(*sup);

                    auto f = peer_folder->get_by_path(file_name);
                    REQUIRE(f);
                    f->synchronizing_lock();

                    builder->scan_start(folder->get_id()).apply(*sup);
                    CHECK(exists(path));
                    CHECK(!exists(model_path));

                    f->synchronizing_unlock();
                    builder->scan_start(folder->get_id()).apply(*sup);
                    CHECK(!exists(path));
                    CHECK(!exists(model_path));
                    CHECK(test::count_children(*local_folder) == 0);
                }
            }

            CHECK(!folder->get_scan_start().is_special());
            CHECK(!folder->get_scan_finish().is_special());
            CHECK(folder->get_scan_finish() >= folder->get_scan_start());
        }
    };
    F().run();
}

void test_traversal() {
    struct F : fixture_t {
        using paths_t = std::vector<std::string>;

        void on_diff(const model::diff::advance::local_update_t &diff) noexcept override {
            auto name = proto::get_name(diff.proto_source);
            paths.push_back(std::string(name));
        }

        void main(const utils::allocator_t &allocator) noexcept override {
            auto root_path = path_guard.get_view(allocator);
            create_directories(root_path / "a");
            create_directories(root_path / "a" / "c");
            create_directories(root_path / "b");
            create_directories(root_path / "d");
            create_directories(root_path / "d" / "d1");
            create_directories(root_path / "d" / "d2");
            write_file(root_path / "x.bin", "");
            write_file(root_path / "y.bin", "");
            write_file(root_path / "a/file.bin", "");
            write_file(root_path / "a/c/file_2.bin", "");
            write_file(root_path / "d/d1/file_3.bin", "");

            builder->scan_start(folder->get_id()).apply(*sup);
            REQUIRE(test::count_children(*local_folder) == 11);
            REQUIRE(paths.size() == 11);

            // clang-format off
            auto expected = paths_t{
                "a",
                "a/c",
                "a/c/file_2.bin",
                "a/file.bin",
                "b",
                "d",
                "d/d1",
                "d/d1/file_3.bin",
                "d/d2",
                "x.bin",
                "y.bin",
            };
            // clang-format on
            CHECK(paths == expected);
        }
        paths_t paths;
    };
    F().run();
}

void test_importing() {
    struct F : fixture_t {
        void main(const utils::allocator_t &allocator) noexcept override {
            auto root_path = path_guard.get_view(allocator);
            auto peer_short_id = my_device->device_id().get_uint();
            auto modified_s = std::int64_t{1234567890};
            auto sha256 = peer_device->device_id().get_sha256();
            SECTION("regular file") {
                auto block_sz = fs::block_sizes[0];
                auto path = root_path / L"файл";

                auto pr_file = proto::FileInfo{};
                auto file_name = narrow(L"файл");
                proto::set_name(pr_file, file_name);
                proto::set_sequence(pr_file, 4);
                auto &v = proto::get_version(pr_file);
                auto &counter = proto::add_counters(v);
                proto::set_id(counter, 55);
                proto::set_value(counter, peer_short_id);
                proto::set_modified_s(pr_file, modified_s);

                auto data_1 = as_owned_bytes("12345");
                auto data_2 = as_owned_bytes("67890");
                auto hash_1 = utils::sha256_digest(data_1).value();
                auto hash_2 = utils::sha256_digest(data_2).value();
                auto b_1 = proto::BlockInfo();
                proto::set_hash(b_1, hash_1);
                proto::set_size(b_1, data_1.size());
                auto b_2 = proto::BlockInfo();
                proto::set_hash(b_2, hash_2);
                proto::set_offset(b_2, data_1.size());
                proto::set_size(b_2, data_2.size());
                SECTION("one block file") {
                    proto::add_blocks(pr_file, b_1);
                    proto::set_size(pr_file, 5);
                    proto::set_block_size(pr_file, 5);

                    write_file(path, "12345");
                    last_write_time(path, modified_s);

                    proto::set_permissions(pr_file, permissions(path));
                    builder->make_index(sha256, folder->get_id()).add(pr_file, peer_device).finish().apply(*sup);

                    builder->scan_start(folder->get_id()).apply(*sup);
                    REQUIRE(test::count_children(*local_folder) == 1);

                    auto f = static_cast<model::file_info_t *>(*local_folder->get_children().begin());
                    REQUIRE(f);
                    CHECK(f->get_size() == proto::get_size(pr_file));
                    REQUIRE(f->get_version().as_proto() == v);
                }
                SECTION("two blocks file (non-standard size)") {
                    proto::add_blocks(pr_file, b_1);
                    proto::add_blocks(pr_file, b_2);
                    proto::set_size(pr_file, 10);
                    proto::set_block_size(pr_file, 5);

                    write_file(path, "1234567890");
                    last_write_time(path, modified_s);

                    proto::set_permissions(pr_file, permissions(path));
                    builder->make_index(sha256, folder->get_id()).add(pr_file, peer_device).finish().apply(*sup);

                    builder->scan_start(folder->get_id()).apply(*sup);
                    REQUIRE(test::count_children(*local_folder) == 1);

                    auto f = local_folder->get_by_path(file_name);
                    REQUIRE(f);
                    CHECK(f->get_size() == proto::get_size(pr_file));
                    REQUIRE(f->get_version().as_proto() == v);
                }
            }
            SECTION("directory") {
                auto path = root_path / L"папка";

                auto pr_file = proto::FileInfo{};
                auto file_name = narrow(L"папка");
                proto::set_name(pr_file, file_name);
                proto::set_sequence(pr_file, 4);
                proto::set_type(pr_file, proto::FileInfoType::DIRECTORY);
                auto &v = proto::get_version(pr_file);
                auto &counter = proto::add_counters(v);
                proto::set_id(counter, 55);
                proto::set_value(counter, peer_short_id);
                proto::set_modified_s(pr_file, modified_s);
#ifdef SYNCSPIRIT_WIN
                proto::set_no_permissions(pr_file, true);
#endif

                create_directories(path);
                proto::set_permissions(pr_file, permissions(path));

                builder->make_index(sha256, folder->get_id()).add(pr_file, peer_device).finish().apply(*sup);

                builder->scan_start(folder->get_id()).apply(*sup);
                REQUIRE(test::count_children(*local_folder) == 1);

                auto f = local_folder->get_by_path(file_name);
                REQUIRE(f);
                CHECK(f->get_size() == proto::get_size(pr_file));
                REQUIRE(f->get_version().as_proto() == v);
            }
            SECTION("deleted") {
                SECTION("single deleted file") {
                    auto model_path = utils::path_t::make_generic(L"файл.bin");
                    auto path = root_path / model_path;
                    auto pr_file = proto::FileInfo();
                    proto::set_name(pr_file, path.get_filename());
                    proto::set_sequence(pr_file, 4);
                    proto::set_type(pr_file, proto::FileInfoType::FILE);
                    proto::set_deleted(pr_file, true);

                    auto &v = proto::get_version(pr_file);
                    auto &counter = proto::add_counters(v);
                    proto::set_id(counter, 1);
                    proto::set_value(counter, 1);

                    builder->make_index(sha256, folder->get_id()).add(pr_file, peer_device).finish().apply(*sup);

                    builder->scan_start(folder->get_id()).apply(*sup);
                    REQUIRE(test::count_children(*local_folder) == 1);

                    auto file = local_folder->get_by_path(path.get_filename());
                    REQUIRE(file->get_version().as_proto() == v);
                    CHECK(!exists(path));
                }
                SECTION("deleted file inside deleted dir") {
                    auto v = proto::Vector();
                    auto &counter = proto::add_counters(v);
                    proto::set_id(counter, 1);
                    proto::set_value(counter, 1);

                    auto dir_path = utils::make_native_view(L"папка", allocator);
                    auto file_path = dir_path / L"файл.bin";

                    auto pr_dir = proto::FileInfo();
                    proto::set_name(pr_dir, dir_path.get_full_name());
                    proto::set_sequence(pr_dir, 4);
                    proto::set_type(pr_dir, proto::FileInfoType::DIRECTORY);
                    proto::set_deleted(pr_dir, true);
                    proto::set_version(pr_dir, v);

                    auto pr_file = proto::FileInfo();
                    proto::set_name(pr_file, file_path.get_full_name());
                    proto::set_sequence(pr_file, 5);
                    proto::set_type(pr_file, proto::FileInfoType::FILE);
                    proto::set_deleted(pr_file, true);
                    proto::set_version(pr_file, v);

                    builder->make_index(sha256, folder->get_id())
                        .add(pr_dir, peer_device)
                        .add(pr_file, peer_device)
                        .finish()
                        .apply(*sup);

                    builder->scan_start(folder->get_id()).apply(*sup);

                    REQUIRE(test::count_children(*local_folder) == 2);

                    auto file_1 = local_folder->get_by_path(dir_path);
                    REQUIRE(file_1->get_version().as_proto() == v);
                    auto file_2 = local_folder->get_by_path(file_path);
                    REQUIRE(file_2->get_version().as_proto() == v);

                    CHECK(is_empty(root_path));
                }
            }
        }
    };
    F().run();
}

void test_concurrency() {
    static constexpr std::uint_fast32_t N = 5;
    static constexpr auto M = constants::diffs_batch;

    struct F : fixture_t {

        void on_model_update(model::message::model_update_t &msg) noexcept override {
            struct V final : model::diff::cluster_visitor_t {
                using parent_t = model::diff::cluster_visitor_t;
                V(int *ptr_) : ptr{ptr_} {}

                outcome::result<void> operator()(const model::diff::load::interrupt_t &diff,
                                                 void *custom) noexcept override {
                    ++(*ptr);
                    return diff.visit_next(*this, custom);
                }

                int *ptr;
            };

            auto v = V(&interrupts);
            std::ignore = msg.payload.diff->visit(v, nullptr);
        }

        void main(const utils::allocator_t &allocator) noexcept override {
            auto root_path = path_guard.get_view(allocator);
            for (int i = 0; i < N; ++i) {
                auto letter = static_cast<char>('a' + i);
                auto dir_name = std::string_view(&letter, 1);
                auto dir_path = root_path / "sub-dir" / dir_name;
                create_directories(dir_path);
                for (std::uint_fast32_t j = 0; j < M; ++j) {
                    auto file_name = fmt::format("{:03}.bin", j);
                    auto file_path = dir_path / file_name;
                    write_file(file_path, "");
                }
            }
            builder->scan_start(folder->get_id()).apply(*sup);
            REQUIRE(test::count_children(*local_folder) == 1 + N * (M + 1));

            interrupts = 0;
            remove_all(root_path / "sub-dir");
            builder->scan_start(folder->get_id()).apply(*sup);

            CHECK(interrupts >= N);
            CHECK(interrupts <= N * 2);
        }

        int interrupts = 0;
    };
    F().run();
}

void test_races() {
    static constexpr int N = 5;

    struct F : fixture_t {
        void main(const utils::allocator_t &allocator) noexcept override {
            auto root_path = path_guard.get_view(allocator);
            for (int i = 0; i < N; ++i) {
                auto path = root_path / fmt::format("file-{}", i);
                write_file(path, "12345");
            }

            SECTION("shutdown during I/O") {
                auto diff = builder->scan_start(folder->get_id()).extract();
                sup->send<model::payload::model_update_t>(sup->get_address(), std::move(diff), nullptr);
                target->do_shutdown();
                sup->do_process();

                REQUIRE(test::count_children(*local_folder) == 0);
                CHECK(hasher->digested_blocks == 0);
            }
        }
    };
    F().run();
}

int _init() {
    test::init_logging();
    REGISTER_TEST_CASE(test_simple, "test_simple", "[net]");
    REGISTER_TEST_CASE(test_startup, "test_startup", "[net]");
    REGISTER_TEST_CASE(test_create_dir, "test_create_dir", "[net]");
    REGISTER_TEST_CASE(test_no_changes, "test_no_changes", "[net]");
    REGISTER_TEST_CASE(test_deleted, "test_deleted", "[net]");
    REGISTER_TEST_CASE(test_changed, "test_changed", "[net]");
    REGISTER_TEST_CASE(test_type_change, "test_type_change", "[net]");
    REGISTER_TEST_CASE(test_resurrection, "test_resurrection", "[net]");
    REGISTER_TEST_CASE(test_partial_scan, "test_partial_scan", "[net]");
    REGISTER_TEST_CASE(test_scan_errors, "test_scan_errors", "[net]");
    REGISTER_TEST_CASE(test_read_errors, "test_read_errors", "[net]");
    REGISTER_TEST_CASE(test_leaks, "test_leaks", "[net]");
    REGISTER_TEST_CASE(test_hashing_fail, "test_hashing_fail", "[net]");
    REGISTER_TEST_CASE(test_incomplete, "test_incomplete", "[net]");
    REGISTER_TEST_CASE(test_traversal, "test_traversal", "[net]");
    REGISTER_TEST_CASE(test_importing, "test_importing", "[net]");
    REGISTER_TEST_CASE(test_concurrency, "test_concurrency", "[net]");
    REGISTER_TEST_CASE(test_races, "test_races", "[net]");
    return 1;
}

static int v = _init();
