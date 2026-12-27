// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2019-2026 Ivan Baidakou

#include "test-utils.h"
#include "model/cluster.h"
#include "model/device_id.h"
#include "utils/path_view.hpp"
#include "utils/path_utils.h"
#include "utils/base32.h"
#include "utils/format.hpp"
#include "utils/log-setup.h"
#include "utils/io.h"
#include "syncspirit-config.h"
#include <random>
#include <cstdint>
#include <list>
#include <memory_resource>
#include <spdlog/sinks/stdout_color_sinks.h>
#include <boost/nowide/convert.hpp>
#include <catch2/catch_session.hpp>

#if defined(WIN32) || defined(_WIN32) || defined(__WIN32)
#include <windows.h>
#include <winioctl.h>
#include <ntdef.h>
#include <boost/nowide/convert.hpp>
#else
#include <unistd.h>
#include <stdio.h>
#endif

int main(int argc, char *argv[]) { return Catch::Session().run(argc, argv); }

namespace syncspirit::test {

std::string_view device_id_local = "KHQNO2S-5QSILRK-YX4JZZ4-7L77APM-QNVGZJT-EKU7IFI-PNEPBMY-4MXFMQD";
std::string_view device_id_peer_1 = "VUV42CZ-IQD5A37-RPEBPM4-VVQK6E4-6WSKC7B-PVJQHHD-4PZD44V-ENC6WAZ";
std::string_view device_id_peer_2 = "LYXKCHX-VI3NYZR-ALCJBHF-WMZYSPK-QG6QJA3-MPFYMSO-U56GTUK-NA2MIAW";

path_guard_t::path_guard_t() {}
path_guard_t::path_guard_t(utils::path_t path) : utils::path_t(std::move(path)) {
    auto buffer = std::array<std::byte, 1024 * 32>();
    auto pool = std::pmr::monotonic_buffer_resource(buffer.data(), buffer.size());
    auto allocator = std::pmr::polymorphic_allocator<char>(&pool);
    auto view = get_view(allocator);
    auto ec = sys::error_code{};
    utils::create_directories(view, ec);
    if (ec) {
        std::cout << fmt::format("cannot create directory: {}: {}\n", view, ec.message());
    }
}

path_guard_t::~path_guard_t() {
    auto buffer = std::array<std::byte, 1024 * 32>();
    auto pool = std::pmr::monotonic_buffer_resource(buffer.data(), buffer.size());
    auto allocator = std::pmr::polymorphic_allocator<char>(&pool);
    auto view = get_view(allocator);
    if (!view.empty()) {
        if (!getenv("SYNCSPIRIT_TEST_KEEP_PATH")) {
            sys::error_code ec;
            utils::remove_all(view, ec);

            if (exists(view, ec)) {
                utils::chmod(view, 0777, ec);
                if (ec) {
                    printf("error setting permissions : %s: %s\n", get_full_name().data(), ec.message().c_str());
                } else {
                    utils::remove_all(view, ec);
                }
            }
        }
    }
}

utils::poly_path_view_t locate_path(const char *test_file, const utils::allocator_t &allocator) {
    auto ec = sys::error_code{};
    auto dir = utils::cwd(allocator, ec);
    if (ec) {
        spdlog::error("cwd failed: {}", ec);
        throw std::runtime_error(ec.message());
    }
    auto path = dir / test_file;
    if (exists(path)) {
        return path;
    }
    path = dir.get_parent() / test_file;
    if (exists(path)) {
        return path;
    }
    auto err = fmt::format("path not found: '{}'", path);
    throw std::runtime_error(err);
}

std::string read_file(const utils::poly_path_view_t &path) {
    auto file_opt = utils::io_stream_t::open_read(path);
    if (!file_opt) {
        spdlog::debug("(test/read) can't open '{}': {}", path, file_opt.error());
        return "";
    }
    auto content_opt = file_opt.value().read_whole();
    if (!content_opt) {
        spdlog::debug("(test/read) can't read '{}': {}", path, content_opt.error());
        return "";
    }
    auto &content = content_opt.value();
    auto view = std::string_view(reinterpret_cast<char *>(content.data()), content.size());
    return std::string(view);
}

std::string read_file(const utils::path_t &path) {
    auto buffer = std::array<std::byte, 1024 * 4>{};
    auto pool = std::pmr::monotonic_buffer_resource(buffer.data(), buffer.size());
    auto allocator = std::pmr::polymorphic_allocator<char>(&pool);
    return read_file(path.get_view(allocator));
}

void write_file(const utils::poly_path_view_t &path_, std::string_view content) {
    auto ec = sys::error_code{};
    utils::create_directories(path_.get_parent(), ec);
    if (ec) {
        throw ec.message();
    }

    auto opt = utils::io_stream_t::open_write(path_, content.size());
    if (opt.has_error()) {
        auto &ec = opt.assume_error();
        std::cout << fmt::format("(test/write) can't open {}: {} ", path_, ec);
        std::abort();
    }
    if (content.size()) {
        auto ok = opt.assume_value().stream.write(content);
        if (!ok) {
            spdlog::error("cannot write to '{}': {}", path_, ok.assume_error());
        }
    }
}

utils::bytes_t device_id2sha256(std::string_view device_id_) {
    auto device_id = model::device_id_t::from_string(device_id_).value();
    auto sha256 = device_id.get_sha256();
    return {sha256.begin(), sha256.end()};
}

model::device_ptr_t make_device(std::string_view device_id, std::string_view name) {
    auto id = model::device_id_t::from_string(device_id).value();
    return model::device_t::create(id, name).assume_value();
}

std::string hash_string(const std::string_view &hash) noexcept {
    auto r = std::string();
    r.reserve(hash.size() * 2);
    for (size_t i = 0; i < hash.size(); ++i) {
        r += fmt::format("{:02x}", (unsigned char)hash[i]);
    }
    return r;
}

apply_controller_ptr_t make_apply_controller(model::cluster_ptr_t cluster) {
    return new test_apply_controller_t(std::move(cluster));
}

void init_logging() {
    auto [dist_sink, logger] = utils::create_root_logger();
    auto console_sink = std::make_shared<spdlog::sinks::stderr_color_sink_mt>();
    dist_sink->add_sink(console_sink);
    logger->set_pattern(utils::log_pattern);
}

static std::random_device rd;
static std::uniform_int_distribution<std::uint64_t> dist;

path_guard_t unique_path() {
    auto n = dist(rd);
    auto view = utils::bytes_view_t(reinterpret_cast<const unsigned char *>(&n), sizeof(n));
    auto random_name = utils::base32::encode(view);
    std::transform(random_name.begin(), random_name.end(), random_name.begin(),
                   [](unsigned char c) { return std::tolower(c); });

    auto buffer = std::array<std::byte, 1024 * 32>();
    auto pool = std::pmr::monotonic_buffer_resource(buffer.data(), buffer.size());
    auto allocator = std::pmr::polymorphic_allocator<char>(&pool);
    auto name = fmt::format("tmp-{}", random_name);
    auto ec = std::error_code{};
    auto dir = utils::cwd(allocator, ec);
    if (ec) {
        spdlog::error("cwd: {}", ec);
        throw std::runtime_error(ec.message());
    }
    auto path = dir / name;
    return path_guard_t(path.detach());
}

utils::bytes_view_t as_bytes(std::string_view str) {
    auto ptr = (const unsigned char *)str.data();
    return {ptr, str.size()};
}

utils::bytes_t as_owned_bytes(std::string_view str) {
    auto ptr = (const unsigned char *)str.data();
    return {ptr, ptr + str.size()};
}

proto::BlockInfo append_block(proto::FileInfo &f, std::string_view data) {
    auto sz = proto::get_size(f);
    auto bytes = as_bytes(data);
    sz += bytes.size();
    proto::set_size(f, sz);
    auto block_sz = proto::get_block_size(f);
    if (!block_sz) {
        proto::set_block_size(f, sz);
    }
    auto block_index = proto::get_blocks_size(f);
    auto &b = proto::add_blocks(f);
    proto::set_hash(b, as_bytes("12345"));
    proto::set_size(b, bytes.size());
    proto::set_hash(b, utils::sha256_digest(bytes).value());
    proto::set_offset(b, block_index * block_sz);
    return b;
}

SYNCSPIRIT_TEST_API void append_block(proto::FileInfo &f, const proto::BlockInfo &b) {
    auto sz = proto::get_size(f);
    auto b_sz = proto::get_size(b);
    sz += b_sz;
    proto::set_size(f, sz);
    auto block_sz = proto::get_block_size(f);
    if (!block_sz) {
        proto::set_block_size(f, b_sz);
    }
    auto block_index = proto::get_blocks_size(f);
    auto copy = b;
    proto::set_offset(copy, block_index * block_sz);
    proto::add_blocks(f, copy);
}

bool has_ipv6() noexcept {
    namespace ip = boost::asio::ip;
    namespace sys = boost::system;
    auto ec = sys::error_code();
    ip::make_address_v6("1:2:3::4", ec);
    return !ec;
}

utils::bytes_t make_key(model::block_info_ptr_t block) {
    static constexpr auto SZ = model::block_info_t::digest_length + 1;
    unsigned char key_storage[SZ];
    auto hash = block->get_hash();
    key_storage[0] = db::prefix::block_info;
    std::copy(hash.begin(), hash.end(), key_storage + 1);
    auto key = utils::bytes_t(key_storage, key_storage + SZ);
    return key;
}

bool wine_environment() {
#ifdef SYNCSPIRIT_WIN
    if (auto handle = GetModuleHandle("ntdll.dll")) {
        if (GetProcAddress(handle, "wine_get_version")) {
            return true;
        }
    }
#endif
    return false;
}

std::size_t count_children(model::presence_t &initial) noexcept {
    auto buffer = std::array<std::byte, 1024 * 32>();
    auto pool = std::pmr::monotonic_buffer_resource(buffer.data(), buffer.size());
    auto allocator = std::pmr::polymorphic_allocator<char>(&pool);
    using queue_t = std::pmr::list<model::presence_t *>;
    auto queue = queue_t(allocator);
    queue.push_back(&initial);
    auto r = std::size_t{0};
    while (!queue.empty()) {
        ++r;
        auto p = queue.front();
        queue.pop_front();
        for (auto c : p->get_children()) {
            queue.push_back(c);
        }
    }
    --r;
    return r;
}

void apply_children(model::presence_t &initial, file_function_t fn) noexcept {
    auto buffer = std::array<std::byte, 1024 * 32>();
    auto pool = std::pmr::monotonic_buffer_resource(buffer.data(), buffer.size());
    auto allocator = std::pmr::polymorphic_allocator<char>(&pool);
    using queue_t = std::pmr::list<model::presence_t *>;
    auto queue = queue_t(allocator);
    queue.push_back(&initial);
    while (!queue.empty()) {
        auto p = queue.front();
        queue.pop_front();
        if (p != &initial) {
            fn(*static_cast<model::file_info_t *>(p));
        }
    }
}

bool exists(const utils::poly_path_view_t &path) {
    auto ec = sys::error_code{};
    auto r = utils::exists(path, ec);
    if (ec) {
        spdlog::debug("existance of '{}' failed with: {}", path, ec);
    }
    return r;
}

void chmod(const utils::poly_path_view_t &path, std::uint32_t mode) {
    auto ec = sys::error_code{};
    utils::chmod(path, mode, ec);
    if (ec) {
        spdlog::error("chmod '{}': {}", path, ec);
        throw std::runtime_error(ec.message());
    }
}

bool is_empty(const utils::poly_path_view_t &path) {
    auto ec = sys::error_code{};
    auto r = utils::is_empty(path, ec);
    if (ec) {
        spdlog::trace("is_empty '{}': {}", path, ec);
    }
    return r;
}

std::size_t create_directories(const utils::poly_path_view_t &path) {
    auto ec = sys::error_code{};
    auto r = utils::create_directories(path, ec);
    if (ec) {
        spdlog::error("create_directories '{}': {}", path, ec);
        throw std::runtime_error(ec.message());
    }
    return r;
}

static utils::stats_t get_stats(const utils::poly_path_view_t &path) {
    auto ec = sys::error_code{};
    auto r = utils::get_stats(path, ec);
    if (ec) {
        spdlog::error("get_stats '{}': {}", path, ec);
        throw std::runtime_error(ec.message());
    }
    return r;
}

std::uint32_t permissions(const utils::poly_path_view_t &path) { return get_stats(path).permissions; }

std::int64_t file_size(const utils::poly_path_view_t &path) { return get_stats(path).file_size; }

std::int64_t last_write_time(const utils::poly_path_view_t &path) { return get_stats(path).modification; }

bool is_directory(const utils::poly_path_view_t &path) {
    return get_stats(path).file_type == utils::file_type_t::DIRECTORY;
}

bool is_symlink(const utils::poly_path_view_t &path) {
    return get_stats(path).file_type == utils::file_type_t::SYMLINK;
}

utils::poly_string_t read_symlink(const utils::poly_path_view_t &target) {
    auto ec = sys::error_code{};
    auto r = utils::read_symlink(target, ec);
    if (ec) {
        spdlog::error("read_symlink '{}': {}", target, ec);
        throw std::runtime_error(ec.message());
    }
    return r;
}

#ifdef SYNCSPIRIT_WIN
static void create_junction(std::wstring_view target, std::wstring_view link) {
    using boost::nowide::narrow;
    static constexpr auto long_prefix = std::wstring_view(L"\\\\?\\");
    static constexpr auto header_sz = REPARSE_DATA_BUFFER_HEADER_SIZE;
    auto print = std::wstring(target.starts_with(long_prefix) ? target.substr(long_prefix.size()) : target);
    auto sub = std::wstring(L"\\??\\") + print;

    auto sub_bytes = sub.size() * sizeof(WCHAR);
    auto print_bytes = print.size() * sizeof(WCHAR);
    auto path_bytes = sub_bytes + sizeof(WCHAR) + print_bytes + sizeof(WCHAR);
    auto data_len = (offsetof(REPARSE_DATA_BUFFER, MountPointReparseBuffer.PathBuffer) - header_sz) + path_bytes;
    if (header_sz + data_len > MAXIMUM_REPARSE_DATA_BUFFER_SIZE) {
        spdlog::error("target '{}' is too long", narrow(target));
        throw std::runtime_error("junction target is too long");
    }

    auto link_str = std::wstring(link);
    if (!::CreateDirectoryW(link_str.c_str(), nullptr)) {
        auto ec = std::error_code(::GetLastError(), std::system_category());
        spdlog::error("CreateDirectoryW for '{}' failed: {}", narrow(link), ec);
        throw std::runtime_error("CreateDirectoryW failed");
    }

    auto buff = std::vector<ULONG>((header_sz + data_len) / sizeof(ULONG) + 1, 0); // aligned, zeroed
    auto rdb = reinterpret_cast<REPARSE_DATA_BUFFER *>(buff.data());
    auto mprb = &rdb->MountPointReparseBuffer;
    rdb->ReparseTag = IO_REPARSE_TAG_MOUNT_POINT;
    rdb->ReparseDataLength = static_cast<USHORT>(data_len);
    mprb->SubstituteNameOffset = 0;
    mprb->SubstituteNameLength = static_cast<USHORT>(sub_bytes);
    mprb->PrintNameOffset = static_cast<USHORT>(sub_bytes + sizeof(WCHAR));
    mprb->PrintNameLength = static_cast<USHORT>(print_bytes);
    memcpy(mprb->PathBuffer, sub.c_str(), sub_bytes + sizeof(WCHAR));
    memcpy(mprb->PathBuffer + sub.size() + 1, print.c_str(), print_bytes + sizeof(WCHAR));

    auto h = ::CreateFileW(link_str.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                           FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        auto ec = std::error_code(::GetLastError(), std::system_category());
        spdlog::error("CreateFileW for '{}' failed: {}", narrow(link), ec);
        throw std::runtime_error("CreateFileW failed");
    }
    DWORD returned = 0;
    auto ok = ::DeviceIoControl(h, FSCTL_SET_REPARSE_POINT, rdb, static_cast<DWORD>(header_sz + data_len), nullptr, 0,
                                &returned, nullptr);
    auto code = ::GetLastError();
    CloseHandle(h);
    if (!ok) {
        auto ec = std::error_code(code, std::system_category());
        spdlog::error("DeviceIoControl failed: {}", ec);
        throw std::runtime_error("DeviceIoControl failed");
    }
}
#endif

void create_symlink(const utils::poly_path_view_t &target, const utils::path_base_t &path) {
#ifdef SYNCSPIRIT_WIN
    auto w_target = target.get_full_wname(true);
    auto v_path = path.get_view(target.get_allocator());
    auto w_path = v_path.get_full_wname(true);
    create_junction(w_target, w_path);
#else
    auto ec = sys::error_code{};
    utils::create_symlink(target, path, ec);
    if (ec) {
        spdlog::error("create_symlink '{}': {}", path, ec);
        throw std::runtime_error(ec.message());
    }
#endif
}

void rename(const utils::path_base_t &from, const utils::poly_path_view_t &to) {
    auto ec = sys::error_code{};
    utils::rename(from, to, ec);
    if (ec) {
        spdlog::error("rename '{}' -> '{}': {}", from, to, ec);
        throw std::runtime_error(ec.message());
    }
}

void last_write_time(const utils::poly_path_view_t &path, std::int64_t time) {
    auto ec = sys::error_code{};
    utils::last_write_time(path, time, ec);
    if (ec) {
        spdlog::error("last_write_time '{}': {}", path, ec);
        throw std::runtime_error(ec.message());
    }
}

void remove_all(const utils::poly_path_view_t &path) {
    auto ec = sys::error_code{};
    utils::remove_all(path, ec);
    if (ec) {
        spdlog::error("remove_all '{}': {}", path, ec);
        throw std::runtime_error(ec.message());
    }
}

void remove(const utils::poly_path_view_t &path) {
    auto ec = sys::error_code{};
    utils::remove_file(path, ec);
    if (ec) {
        spdlog::error("remove '{}': {}", path, ec);
        throw std::runtime_error(ec.message());
    }
}

} // namespace syncspirit::test
