// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2025-2026 Ivan Baidakou

#include "scan_dir.h"
#include "fs/fs_slave.h"
#include "utils/path_view.hpp"
#include "utils/path_utils.h"
#include <algorithm>

#if defined(WIN32) || defined(_WIN32) || defined(__WIN32)
#include "syncspirit-config.h"
#include "utils/time.h"
#else
#include <sys/types.h>
#include <dirent.h>
#endif

using namespace syncspirit;
using namespace syncspirit::fs;
using namespace syncspirit::fs::task;

// inverse files sorting as files will be inversed again (inderectly) by
// stack structure
struct comparator_t {
    bool operator()(const child_info_t &lhs, const child_info_t &rhs) const noexcept {
        auto l_dir = lhs.file_type == utils::file_type_t::DIRECTORY;
        auto r_dir = rhs.file_type == utils::file_type_t::DIRECTORY;
        if (l_dir xor r_dir) {
            return l_dir ? false : true;
        } else {
            return lhs.path.get_filename() > rhs.path.get_filename();
        }
    }
};

scan_dir_t::scan_dir_t(utils::path_t path_, model::presence_ptr_t presence_, utils::path_t single_child_,
                       child_ready_ptr_t child_ready_, bool notify_, bool recurse_, bool requires_refinement_) noexcept
    : path{std::move(path_)}, presence{std::move(presence_)},
      ec(utils::make_error_code(utils::error_code_t::no_action)), single_child{std::move(single_child_)},
      child_ready{std::move(child_ready_)}, notify{notify_ ? 1u : 0}, recurse{recurse_ ? 1u : 0},
      requires_refinement{requires_refinement_ ? 1u : 0} {}

bool scan_dir_t::process(fs_slave_t &, execution_context_t &context) noexcept {
    ec = {};
    auto full_name = path.get_full_name();
#if defined(WIN32) || defined(_WIN32) || defined(__WIN32)
    auto path_view = path.get_view(context.allocator);
    auto wpath = path_view.get_full_wname(true, true);
    auto skip_prefix = wpath.starts_with(L"\\\\?\\") ? 4u : 0u; // long prefix hack;
    wchar_t buff[SYNCSPIRIT_PATH_MAX + 16];
    memcpy(buff, wpath.data(), wpath.size() * sizeof(wchar_t));
    auto ptr = buff + wpath.size();
    auto name_begin = buff + skip_prefix;
    swprintf(ptr, L"\\*.*");
    WIN32_FIND_DATAW child_data;
    auto child_handle = FindFirstFileW(buff, &child_data);
    auto single_child = this->single_child.get_view(context.allocator).get_full_wname(true);
    if (child_handle != INVALID_HANDLE_VALUE) {
        do {
            auto child_name = std::wstring_view(child_data.cFileName);
            if (child_name != L"." && child_name != L"..") {
                if (single_child.empty() || single_child == child_name) {
                    auto &attrs = child_data.dwFileAttributes;
                    if (attrs & FILE_ATTRIBUTE_REPARSE_POINT) {
                        continue;
                    }
                    swprintf(ptr, L"\\%ls", child_name.data());
                    auto full_name = std::wstring_view(name_begin, wpath.size() + child_name.size() + 1 - skip_prefix);
                    auto child_info = child_info_t{};
                    auto is_dir = attrs & FILE_ATTRIBUTE_DIRECTORY;
                    auto sz = (std::int64_t(child_data.nFileSizeHigh) << 32) | child_data.nFileSizeLow;
                    child_info.path = utils::path_t::make_native(full_name);
                    child_info.file_type = is_dir ? utils::file_type_t::DIRECTORY : utils::file_type_t::FILE;
                    child_info.permissions = is_dir ? 0777 : 0666;
                    child_info.last_write_time = utils::to_unix(child_data.ftLastWriteTime);
                    child_info.size = sz;
                    child_infos.push_back(std::move(child_info));
                }
            }
        } while (FindNextFileW(child_handle, &child_data) && !ec);

        if (!FindClose(child_handle)) {
            ec = std::error_code(::GetLastError(), std::system_category());
        }
    } else {
        auto code = ::GetLastError();
        if (code == ERROR_PATH_NOT_FOUND || code == ERROR_FILE_NOT_FOUND || code == ERROR_INVALID_DRIVE) {
            ec = std::make_error_code(std::errc::no_such_file_or_directory);
        } else {
            ec = std::error_code(code, std::system_category());
        }
    }
#else
    auto d = ::opendir(full_name.data());
    if (!d) {
        ec = std::error_code{errno, std::generic_category()};
    } else {
        auto dir_view = path.get_view(context.allocator);
        auto entry = readdir(d);
        while (entry) {
            auto name = std::string_view(entry->d_name);
            if (!(name == "." || name == "..")) {
                if (single_child.empty() || single_child.get_filename() == name) {
                    auto child_path = dir_view / utils::make_native_view(name, context.allocator);
                    auto child_stats = utils::get_stats(child_path, ec);
                    if (!ec && child_stats.supported) {
                        auto child_info = child_info_t{};
                        child_info.path = child_path.detach();
                        child_info.file_type = child_stats.file_type;
                        child_info.permissions = child_stats.permissions;
                        child_info.last_write_time = child_stats.modification;
                        child_info.size = child_stats.file_size;
                        if (child_stats.file_type == utils::file_type_t::SYMLINK) {
                            auto link = utils::read_symlink(child_path, ec);
                            if (!ec) {
                                child_info.target = utils::path_t::make_native(link);
                            }
                        }
                        child_infos.push_back(std::move(child_info));
                    }
                }
            }
            entry = readdir(d);
        }
        if (closedir(d) != 0) {
            ec = std::error_code{errno, std::generic_category()};
        }
    }
#endif

    auto b = child_infos.begin();
    auto e = child_infos.end();
    std::sort(b, e, comparator_t());

    if (notify && context.scan_dir_callback) {
        context.scan_dir_callback(*this);
    }

    return false;
}
