// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Baidakou

#include "utils/platform.h"
#include "context.h"

#if SYNCSPIRIT_WATCHER_WIN32
#include <algorithm>
#include <array>
#include <memory_resource>
#include <system_error>
#include <utility>
#include <vector>
#include "utils/format.hpp"

using namespace syncspirit;
using namespace syncspirit::fs::platform::windows;
using guard_t = platform_context_t::io_guard_t;
using io_ctx_t = platform_context_t::io_context_t;

guard_t::io_guard_t() : ctx{nullptr}, close_cb{nullptr}, handle{nullptr}, registered{false} {}
guard_t::io_guard_t(platform_context_t *ctx_, close_handle_t close_cb_, handle_t handle_, bool registered_)
    : ctx{ctx_}, close_cb{close_cb_}, handle{handle_}, registered{registered_} {}
guard_t::io_guard_t(io_guard_t &&other) : ctx{nullptr}, close_cb{nullptr}, handle{nullptr}, registered{false} {
    std::swap(ctx, other.ctx);
    std::swap(close_cb, other.close_cb);
    std::swap(handle, other.handle);
    std::swap(registered, other.registered);
}
guard_t::~io_guard_t() {
    if (handle && ctx && close_cb) {
        auto log = utils::make_logger("fs");
        LOG_TRACE(log, "removing handle {}", (void *)handle);
        if (!close_cb(handle)) {
            auto ec = std::error_code(::GetLastError(), std::system_category());
            LOG_WARN(log, "cannot close handle {}: {}", (void *)handle, ec);
        }
        if (registered) {
            auto &handles = ctx->handles;
            auto it_handle = std::find(handles.begin(), handles.end(), handle);
            if (it_handle != handles.end()) {
                LOG_TRACE(log, "unregistered handle {}", (void *)handle);
                handles.erase(it_handle);
            } else {
                LOG_WARN(log, "registered handle {} not found", (void *)handle);
            }
            auto &callbacks = ctx->io_callbacks;
            auto it_cb = callbacks.find(handle);
            if (it_cb != callbacks.end()) {
                LOG_TRACE(log, "removed callback for handle {}", (void *)handle);
                callbacks.erase(it_cb);
            }
        }
    }
}
guard_t &guard_t::operator=(guard_t &&other) noexcept {
    std::swap(ctx, other.ctx);
    std::swap(close_cb, other.close_cb);
    std::swap(handle, other.handle);
    std::swap(registered, other.registered);
    return *this;
}
guard_t::operator bool() const { return (bool)handle; }

io_ctx_t::io_context_t(platform_context_t::io_callback_t callback_, void *data_) : cb{callback_}, data{data_} {}

static void async_cb(HANDLE handle, void *data) {
    auto ctx = reinterpret_cast<platform_context_t *>(data);
    ctx->notify_flag.store(false);
    if (auto ok = ::ResetEvent(handle); !ok) {
        auto ec = std::error_code(::GetLastError(), std::system_category());
        auto log = utils::get_logger("fs", true);
        LOG_WARN(log, "cannot reset asyn handle {} : {}", (void *)handle, ec);
    }
}

static bool close_handle_cb(HANDLE handle) { return ::CloseHandle(handle); }

platform_context_t::platform_context_t(const pt::time_duration &poll_timeout_) noexcept : parent_t(poll_timeout_) {
    auto event = ::CreateEvent(nullptr, false, false, nullptr);
    if (!event) {
        auto ec = std::error_code(::GetLastError(), std::system_category());
        LOG_CRITICAL(log, "cannot CreateEvent(): {}", ec);
        return;
    }
    async_guard = register_callback(event, async_cb, this);
}

platform_context_t::~platform_context_t() {
    if (async_guard) {
        async_guard = {};
    }
}

void platform_context_t::notify() noexcept {
    if (async_guard) {
        if (!notify_flag.load()) {
            notify_flag.store(true);
            ::SetEvent(async_guard.handle);
        }
    }
}

auto platform_context_t::register_callback(handle_t handle, io_callback_t callback, void *data,
                                           close_handle_t close_cb) noexcept -> io_guard_t {
    auto log = utils::get_logger("fs", true);
    if (handle) {
        auto [_, inserted] = io_callbacks.emplace(handle, io_context_t(callback, data));
        if (inserted) {
            LOG_TRACE(log, "registered callback for handle {}", (void *)handle);
            handles.emplace_back(handle);
            return io_guard_t(this, close_cb ? close_cb : close_handle_cb, handle, true);
        } else {
            auto log = utils::get_logger("fs", true);
            LOG_WARN(log, "callback for the handle is already registered");
        }
    } else {
        LOG_WARN(log, "attempt to register callback for empty handle (ignored)");
    }
    return {};
}

auto platform_context_t::guard_handle(handle_t handle, close_handle_t close_cb) noexcept -> io_guard_t {
    return io_guard_t(this, close_cb ? close_cb : close_handle_cb, handle, false);
}

bool platform_context_t::poll_events_impl(std::uint32_t timeout_ms) noexcept {
    auto has_events = false;
    if (handles.size()) {
        auto sz = static_cast<DWORD>(handles.size());
        auto r = ::WaitForMultipleObjects(sz, handles.data(), false, timeout_ms);
        if (r >= WAIT_OBJECT_0 && r < WAIT_OBJECT_0 + sz) {
            has_events = true;
            auto buffer = std::array<std::byte, 1024 * 32>();
            auto pool = std::pmr::monotonic_buffer_resource(buffer.data(), buffer.size());
            auto allocator = std::pmr::polymorphic_allocator<char>(&pool);
            auto copy = std::pmr::vector<handle_t>(allocator);
            auto inserter = std::back_inserter(copy);
            std::copy(handles.begin(), handles.end(), inserter);
            auto ptr = copy.data();
            for (int i = r - WAIT_OBJECT_0; i < WAIT_OBJECT_0 + static_cast<int>(sz); ++i) {
                auto h = ptr[i];
                auto it = io_callbacks.find(h);
                if (it == io_callbacks.end()) {
                    continue;
                }
                if (::WaitForSingleObject(h, 0) == WAIT_OBJECT_0) {
                    auto &ctx = it->second;
                    ctx.cb(h, ctx.data);
                }
            }
        } else if (r == WAIT_TIMEOUT) {
            // NO-OP
        } else {
            auto ec = std::error_code(::GetLastError(), std::system_category());
            LOG_WARN(log, "WaitFor*Object failed: {}", ec);
        }
    }
    return has_events;
}

bool platform_context_t::wait_next_event() noexcept { return poll_events_impl(determine_wait_ms()); }

void platform_context_t::poll_events() noexcept { poll_events_impl(0); }

#endif
