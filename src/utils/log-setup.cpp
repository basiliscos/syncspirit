// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2019-2026 Ivan Baidakou

#include "log-setup.h"

#include "error_code.h"
#include "utils/path_view.hpp"
#include "io.h"
#include <spdlog/sinks/stdout_color_sinks.h>
#include <spdlog/sinks/basic_file_sink.h>
#include <memory>
#include <unordered_map>
#include <string_view>
#include <vector>
#include <boost/nowide/convert.hpp>
#include <memory_resource>

namespace syncspirit::utils {

#if defined(WIN32) || defined(_WIN32) || defined(__WIN32)
#define SECOND_FRACTION "%f"
#else
#define SECOND_FRACTION "%F"
#endif

const char *log_pattern = "[%Y-%m-%d %H:%M:%S." SECOND_FRACTION "] [%^%L/%t%$] {%n} %v";

static bool global_flush_logs = false;

static auto bootstrap_sink = std::string_view("syncspirit-bootstrap.log");

using sink_option_t = outcome::result<spdlog::sink_ptr>;

static sink_option_t make_sink(std::string_view name) noexcept {
    if (name == "stdout") {
        return std::make_shared<spdlog::sinks::stdout_color_sink_mt>();
    } else if (name == "stderr") {
        return std::make_shared<spdlog::sinks::stderr_color_sink_mt>();
    } else if (name.size() > 5 && name.substr(0, 5) == "file:") {
        auto tail = name.substr(5);
#if (defined(WIN32) || defined(_WIN32) || defined(__WIN32)) && defined(SPDLOG_WCHAR_FILENAMES)
        auto path = boost::nowide::widen(tail);
#else
        auto path = std::string(tail);
#endif
        return std::make_shared<spdlog::sinks::basic_file_sink_mt>(path);
    }
    return utils::make_error_code(error_code_t::unknown_sink);
}

outcome::result<void> init_loggers(const config::log_configs_t &configs, bool flush_logs) noexcept {
    using sink_map_t = std::unordered_map<std::string, spdlog::sink_ptr>;
    using logger_map_t = std::unordered_map<std::string, std::shared_ptr<spdlog::logger>>;

    // init sinks
    auto prev = spdlog::default_logger();
    if (prev->sinks().size() != 1) {
        return utils::make_error_code(error_code_t::misconfigured_default_logger);
    }
    auto prev_sink = prev->sinks().front();
    auto dist_sink = dynamic_cast<spdlog::sinks::dist_sink_mt *>(prev_sink.get());
    if (!dist_sink) {
        return utils::make_error_code(error_code_t::misconfigured_default_logger);
    }

    spdlog::drop_all();
    spdlog::set_default_logger(prev);

    sink_map_t sink_map;
    for (auto &cfg : configs) {
        for (auto &sink : cfg.sinks) {
            auto sink_option = make_sink(sink);
            if (!sink_option) {
                return sink_option.error();
            }
            sink_map[sink] = sink_option.value();
        }
    }

    logger_map_t logger_map;
    // init default
    std::vector<spdlog::sink_ptr> default_sinks;
    auto root_level = spdlog::level::debug;
    for (auto &cfg : configs) {
        auto &name = cfg.name;
        if (name != "default") {
            continue;
        }
        for (auto &sink_name : cfg.sinks) {
            auto &sink = sink_map.at(sink_name);
            dist_sink->add_sink(sink);
        }
        prev->set_level(cfg.level);
        if (flush_logs) {
            prev->flush_on(cfg.level);
        }
        root_level = cfg.level;
        logger_map[name] = prev;
    }

    // if (dist_sink->sinks().size() == 1) {
    //     return utils::make_error_code(error_code_t::misconfigured_default_logger);
    // }

    // init others
    for (auto &cfg : configs) {
        auto &name = cfg.name;
        if (name == "default") {
            continue;
        }

        std::vector<spdlog::sink_ptr> sinks;
        for (auto &sink_name : cfg.sinks) {
            sinks.push_back(sink_map.at(sink_name));
        }
        if (sinks.empty()) {
            sinks = default_sinks;
        }

        auto log_name = (name == "default") ? "" : name;
        auto logger = std::make_shared<spdlog::logger>(log_name, sinks.begin(), sinks.end());
        auto level = std::max(cfg.level, root_level);
        logger->set_level(level);
        if (flush_logs) {
            logger->flush_on(level);
        }
        logger_map[name] = logger;
    }

    // register
    for (auto &it : logger_map) {
        auto &name = it.first;
        auto &logger = it.second;
        if (name != "default") {
            spdlog::register_logger(logger);
        }
    }
    spdlog::set_pattern(log_pattern);
    global_flush_logs = flush_logs;
    return outcome::success();
}

void finalize_loggers() noexcept {
    spdlog::shutdown();
    spdlog::drop_all();
}

bool has_flush_logs() noexcept { return global_flush_logs; }

bootstrap_guard_t::bootstrap_guard_t(dist_sink_t dist_sink_, spdlog::sinks::sink *sink_)
    : dist_sink{dist_sink_}, sink{sink_} {}

bootstrap_guard_t::~bootstrap_guard_t() {
    auto logger = spdlog::default_logger_raw();
    auto sinks = logger->sinks();
    if (sinks.size() == 1) {
        auto dist_sink = dynamic_cast<spdlog::sinks::dist_sink_mt *>(sinks.at(0).get());
        if (dist_sink) {
            for (auto &s : dist_sink->sinks()) {
                if (s.get() == sink) {
                    dist_sink->flush();
                    sink->flush();
                    dist_sink->remove_sink(s);
                }
            }
        }
    }
}

auto bootstrap_guard_t::get_dist_sink() -> dist_sink_t { return dist_sink; }

std::pair<dist_sink_t, logger_t> create_root_logger() noexcept {
    auto dist_sink = std::make_shared<spdlog::sinks::dist_sink_mt>();
    auto logger = std::make_shared<spdlog::logger>("", dist_sink);
    logger->set_level(spdlog::level::trace);
    if (global_flush_logs) {
        logger->flush_on(spdlog::level::trace);
    }
    spdlog::drop_all();
    spdlog::set_default_logger(logger);
    spdlog::set_pattern(log_pattern);
    spdlog::set_level(spdlog::level::trace);
    return {dist_sink, logger};
}

SYNCSPIRIT_API logger_t get_root_logger() noexcept { return spdlog::get(""); }

auto bootstrap(dist_sink_t &dist_sink, const path_base_t &dir) noexcept -> bootstrap_guard_ptr_t {
    auto buff = std::array<std::byte, 1024 * 4>();
    auto pool = std::pmr::monotonic_buffer_resource(buff.data(), buff.size());
    auto allocator = std::pmr::polymorphic_allocator<char>(&pool);
    auto dir_view = dir.get_view(allocator);

    auto file_sink = spdlog::sink_ptr();
    auto file_path = dir_view / utils::make_native_view(bootstrap_sink, allocator);
    auto file = io_stream_t::open_truncate(file_path);
    if (file.has_value()) {
        (void)file.assume_value().close();
#if defined(_WIN32) && defined(SPDLOG_WCHAR_FILENAMES)
        auto wpath = std::wstring(file_path.get_full_wname(true));
        file_sink.reset(new spdlog::sinks::basic_file_sink_mt(std::move(wpath), true));
#else
        auto path = std::string(file_path.get_full_name());
        file_sink.reset(new spdlog::sinks::basic_file_sink_mt(std::move(path), true));
#endif
        dist_sink->add_sink(file_sink);
        spdlog::trace("file sink has been added initialized");
    } else {
        spdlog::trace("file sink '{}' has NOT been added", file_path.get_full_name());
    }
    return std::make_unique<bootstrap_guard_t>(dist_sink, file_sink.get());
}

} // namespace syncspirit::utils
