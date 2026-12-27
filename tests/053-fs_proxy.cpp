// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Baidakou

#include "test-utils.h"
#include "syncspirit-config.h"
#include "fs/updates_mediator.h"
#include "fs/fs_proxy.h"
#include "fs/utils.h"
#include "utils/format.hpp"

using namespace syncspirit;
using namespace syncspirit::test;
using namespace syncspirit::fs;

TEST_CASE("block iterator", "[model]") {
    auto buffer = std::array<std::byte, 1024 * 32>();
    auto pool = std::pmr::monotonic_buffer_resource(buffer.data(), buffer.size());
    auto allocator = std::pmr::polymorphic_allocator<char>(&pool);

    auto path_guard = unique_path();
    auto root_view = path_guard.get_view(allocator);
    auto comparator = fs::get_comparator(root_view);

    auto interval = pt::microseconds{1};
    auto mediator = updates_mediator_t(interval, true);
    auto deadline = pt::microsec_clock::local_time() + interval;

    auto proxy = fs_proxy_t(mediator, deadline);
    SECTION("create_directories") {
        SECTION("single dir") {
            auto path = root_view / L"папка";
            auto ec = proxy.create_directories(path);
            CHECK(!ec);
#ifdef SYNCSPIRIT_WATCHER_KQUEUE
            CHECK(mediator.is_masked(root_view.get_full_name()) == 1);
#else
            CHECK(mediator.is_masked(path.get_full_name()) == 1);
#endif
            CHECK(proxy.mediator_updates == 1);
        }
    }

    SECTION("open_write") {
        auto path = root_view / L"папка" / L"файл.bin";

        create_directories(path.get_parent());

        SECTION("empty file") {
            auto f = proxy.open_write(path, 0);
            REQUIRE(f);
#ifdef SYNCSPIRIT_WATCHER_KQUEUE
            CHECK(mediator.is_masked(path.get_parent().get_full_name()) == 1);
#else
            CHECK(mediator.is_masked(path.get_full_name()) == 1);
#endif
            CHECK(proxy.mediator_updates == 1);
            REQUIRE(exists(path));
            CHECK(file_size(path) == 0);
        }
        SECTION("non-empty file") {
            auto f = proxy.open_write(path, 10);
            REQUIRE(f);
            REQUIRE(f.assume_value().close());
#ifndef SYNCSPIRIT_WATCHER_KQUEUE
            CHECK(mediator.is_masked(path.get_full_name()) == 2);
#else
            CHECK(mediator.is_masked(path.get_full_name()) == 1);
            CHECK(mediator.is_masked(path.get_parent().get_full_name()) == 1);
#endif
            CHECK(proxy.mediator_updates == 2);
            REQUIRE(exists(path));
            CHECK(file_size(path) == 10);
        }
    }

    SECTION("remove_file") {
        auto path = root_view / L"под-снос";
        write_file(path, "");
        auto ec = proxy.remove(path);
        CHECK(!ec);
#ifndef SYNCSPIRIT_WATCHER_KQUEUE
        CHECK(mediator.is_masked(path.get_full_name()) == 1);
#else
        CHECK(mediator.is_masked(path.get_full_name()) == 0);
        CHECK(mediator.is_masked(path.get_parent().get_full_name()) == 1);
#endif
        CHECK(!exists(path));
    }

    SECTION("remove") {
        auto path = root_view / L"под-снос";
        SECTION("file") {
            write_file(path, "");
            auto ec = proxy.remove(path);
            CHECK(!ec);
#ifndef SYNCSPIRIT_WATCHER_KQUEUE
            CHECK(mediator.is_masked(path.get_full_name()) == 1);
#else
            CHECK(mediator.is_masked(path.get_full_name()) == 0);
            CHECK(mediator.is_masked(path.get_parent().get_full_name()) == 1);
#endif
            CHECK(proxy.mediator_updates == 1);
        }
        SECTION("empty dir") {
            create_directories(path);
            auto ec = proxy.remove(path);
            CHECK(!ec);
#ifndef SYNCSPIRIT_WATCHER_KQUEUE
            CHECK(mediator.is_masked(path.get_full_name()) == 1);
#else
            CHECK(mediator.is_masked(path.get_full_name()) == 0);
            CHECK(mediator.is_masked(path.get_parent().get_full_name()) == 1);
#endif
            CHECK(proxy.mediator_updates == 1);
        }
        SECTION("rm dir with symlink") {
            auto are_symlinks_supported = [&]() -> bool {
                return comparator.symlinks_supported || (!test::wine_environment() && comparator.junctions_supported);
            }();
            auto mk_symlink = [](const utils::poly_path_view_t &target, const utils::path_base_t &path) {
                create_symlink(target, path);
            };
            auto dir_with_links = root_view / L"dir-with-links";
            auto dir_with_content = root_view / L"dir_with_content";
            create_directories(dir_with_links);
            create_directories(dir_with_content);
            auto file = dir_with_content / L"file.bin";
            auto dir = dir_with_content / L"my-dir";
            auto inner_file = dir / L"inner-file.bin";
            create_directories(dir);
            write_file(file, "12345");
            write_file(inner_file, "67890");
            CHECK(read_file(file) == "12345");
            if (are_symlinks_supported) {
#ifndef SYNCSPIRIT_WIN
                mk_symlink(file, dir_with_links / L"file.link");
#endif
                mk_symlink(dir, dir_with_links / L"dir.link");
            }
            auto ec = proxy.remove(dir_with_links);
            CHECK(!ec);
            CHECK(!exists(dir_with_links));
            if (are_symlinks_supported) {
#ifndef SYNCSPIRIT_WIN
                CHECK(read_file(file) == "12345");
#endif
                CHECK(is_directory(dir));
                CHECK(read_file(inner_file) == "67890");
            }
        }
        SECTION("long path") {
            auto unix_name =
                L"aaaaaaaa/bbbbbbbb/cccccccc/dddddddd/eeeeeeee/ffffffff/gggggggg/hhhhhhhh/iiiiiiii/jjjjjjjj/"
                L"kkkkkkkk/llllllll/mmmmmmmm/nnnnnnnn/oooooooo/aaaaaaaa/bbbbbbbb/cccccccc/dddddddd/eeeeeeee/"
                L"ffffffff/gggggggg/hhhhhhhh/iiiiiiii/jjjjjjjj/kkkkkkkk/llllllll/mmmmmmmm/nnnnnnnn/oooooooo";
            auto partial = utils::make_generic_view(unix_name, allocator);
            auto p = path / partial;
            REQUIRE(p.get_full_name().size() > 260);
            create_directories(p);
            auto ec = proxy.remove(p);
            CHECK(!ec);

            auto ec2 = proxy.remove(path);
            CHECK(!ec2);
        }
        SECTION("non-dir") {
            create_directories(path / "bla-bla");
            auto ec = proxy.remove(path);
            CHECK(!ec);
#ifndef SYNCSPIRIT_WATCHER_KQUEUE
            CHECK(mediator.is_masked(path.get_full_name()) == 1);
#else
            CHECK(mediator.is_masked(path.get_full_name()) == 0);
            CHECK(mediator.is_masked(path.get_parent().get_full_name()) == 1);
#endif
            CHECK(proxy.mediator_updates == 1);
        }
        CHECK(!exists(path));
    }
    SECTION("last_write_time") {
        auto path = root_view / L"файлик";
        auto ts = utils::timestamp_t{1234567890, 0};
        write_file(path, {});
        auto ec = proxy.last_write_time(path, ts.seconds);
        CHECK(!ec);
        CHECK(mediator.is_masked(path.get_full_name()) == 1);
        CHECK(proxy.mediator_updates == 1);
        CAPTURE(last_write_time(path));
        CHECK(comparator.equal(ts, last_write_time(path)));
        CHECK(comparator.equal(ts, last_write_time(path)));
    }
    if (comparator.permissions_supported) {
        SECTION("set_perms") {
            auto path = root_view / L"файлик";
            write_file(path, {});
            auto ec = proxy.set_perms(path, 0666);
            CHECK(!ec);
            CHECK(mediator.is_masked(path.get_full_name()) == 1);
            CHECK(proxy.mediator_updates == 1);
            CHECK(permissions(path) == 0666);
        }
    }
    if (comparator.symlinks_supported) {
        SECTION("create_link") {
            auto path = root_view / L"файлик";
            auto target = root_view / L"bla-bla";
            auto ec = proxy.create_link(target, path);
            CHECK(!ec);
            CHECK(mediator.is_masked(path.get_full_name()) == 1);
            CHECK(proxy.mediator_updates == 1);
            CHECK(read_symlink(path) == target.get_full_name());
        }
    }
    SECTION("rename") {
        auto path_1 = root_view / L"файлик1";
        auto path_2 = root_view / L"файлик2";
        SECTION("target does not exist") {}
        SECTION("target does exist") { write_file(path_2, "12345"); }
        SECTION("target 0444 does exist") {
            write_file(path_2, "12345");
            chmod(path_2, 0444);
        }
        write_file(path_1, "abcde");
        auto ec = proxy.rename(path_1, path_2);
        CHECK(!ec);
        CHECK(!exists(path_1));
        CHECK(exists(path_2));
        CHECK(mediator.is_masked(path_1.get_full_name()) == 1);
        CHECK(mediator.is_masked(path_2.get_full_name()) == 1);
        CHECK(proxy.mediator_updates == 1);
        CHECK(read_file(path_2) == "abcde");
    }
    SECTION("write") {
        auto path = root_view / L"файл.bin";
        auto opt = proxy.open_write(path, 5);
        REQUIRE(opt);
        auto &f = opt.assume_value();
        mediator.clean_expired();
        CHECK(mediator.is_masked(path.get_full_name()) == 0);
        proxy.write(path, f, as_bytes("12345"));
        CHECK(mediator.is_masked(path.get_full_name()) == 1);
    }
}

int _init() {
    test::init_logging();
    return 1;
}

static int v = _init();
