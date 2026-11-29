// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2024-2026 Ivan Baidakou

#include <boost/program_options.hpp>
#include <boost/nowide/convert.hpp>
#include <rotor/asio.hpp>
#include <rotor/thread.hpp>
#include <spdlog/spdlog.h>
#include <exception>
#include <cstdlib>
#include <spdlog/sinks/stdout_color_sinks.h>

#include "syncspirit-config.h"
#include "constants.h"
#include "config/utils.h"
#include "utils/io.h"
#include "utils/location.h"
#include "utils/log-setup.h"
#include "utils/platform.h"
#include "utils/format.hpp"
#include "utils/path_view.hpp"
#include "utils/path_utils.h"
#include "hasher/hasher_supervisor.h"
#include "net/net_supervisor.h"
#include "bouncer/bouncer_actor.h"
#include "fs/fs_supervisor.h"
#include "fs/fs_context.h"

#include <FL/Fl.H>
#include <FL/Fl_Window.H>
#include <FL/Fl_Box.H>
#include <FL/fl_utf8.h>
#include <FL/fl_ask.H>
#include <FL/platform.H>

#include "app_supervisor.h"
#include "main_window.h"
#include "log_sink.h"

#if defined(__unix__)
#include <signal.h>
#endif

#if defined(__linux__)
#include <pthread.h>
#endif

#ifdef _WIN32
#include <windows.h>
#include <winnls.h>
#endif

namespace po = boost::program_options;
namespace pt = boost::posix_time;
namespace r = rotor;
namespace ra = r::asio;
namespace rth = r::thread;
namespace rf = rotor::fltk;
namespace asio = boost::asio;

using namespace syncspirit;
using boost::nowide::narrow;

auto termination_flag = std::atomic_bool{false};

[[noreturn]] static void report_error_and_die(r::actor_base_t *actor, const r::extended_error_ptr_t &ee) noexcept {
    using clock_t = std::chrono::high_resolution_clock;
    auto name = actor ? actor->get_identity() : "unknown";
    auto msg = fmt::format("actor '{}' error: {}", name, ee);
    auto logger = utils::get_root_logger();
    logger->critical(msg);
    logger->flush();
    auto str = new std::string(msg);
    Fl::awake(
        [](void *p) {
            auto str = reinterpret_cast<std::string *>(p);
            fl_alert("%s", str->c_str());
            delete str;
            termination_flag = true;
        },
        str);
    auto deadline = clock_t::now() + std::chrono::seconds{15};
    while (!termination_flag && clock_t::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds{50});
    }
    std::terminate();
}

struct asio_sys_context_t : ra::system_context_asio_t {
    using parent_t = ra::system_context_asio_t;
    using parent_t::parent_t;
    void on_error(r::actor_base_t *actor, const r::extended_error_ptr_t &ec) noexcept override {
        report_error_and_die(actor, ec);
    }
};

struct thread_sys_context_t : rth::system_context_thread_t {
    using parent_t = rth::system_context_thread_t;
    using parent_t::parent_t;
    void on_error(r::actor_base_t *actor, const r::extended_error_ptr_t &ec) noexcept override {
        report_error_and_die(actor, ec);
    }
};

struct fs_context_t : fs::fs_context_t {
    using parent_t = fs::fs_context_t;
    using parent_t::parent_t;
    void on_error(r::actor_base_t *actor, const r::extended_error_ptr_t &ec) noexcept override {
        report_error_and_die(actor, ec);
    }
};

struct fltk_context_t : rf::system_context_fltk_t {
    using parent_t = rf::system_context_fltk_t;
    using parent_t::parent_t;
    void on_error(r::actor_base_t *actor, const r::extended_error_ptr_t &ec) noexcept override {
        report_error_and_die(actor, ec);
    }
};

static std::atomic_bool shutdown_flag = false;

#ifdef _WIN32
BOOL WINAPI consoleHandler(DWORD signal) {
    if (signal == CTRL_C_EVENT) {
        shutdown_flag = true;
    }
    return TRUE; /* ignore */
}
#endif

struct app_context_t {
    int argc;
    char **argv;
    utils::logger_t::element_type *logger;
    utils::dist_sink_t &dist_sink;
    fltk::in_memory_sink_t *im_memory_sink;
    utils::bootstrap_guard_ptr_t &bootstrap_guard;
};

int app_main(app_context_t &ctx);

int main(int argc, char **argv) {
    auto bootstrap_guard = utils::bootstrap_guard_ptr_t();
    if (!utils::platform_t::startup()) {
        fprintf(stderr, "cannot startup platform\n");
        return -1;
    }

#if defined(__unix__) || defined(__APPLE__) || defined(__MACH__)
    struct sigaction act;
    memset(&act, 0, sizeof(act));
    act.sa_handler = [](int) { shutdown_flag = true; };
    if (sigaction(SIGINT, &act, nullptr) != 0) {
        fprintf(stderr, "cannot set signal handler\n");
        return -1;
    }
#endif

#ifdef _WIN32
    if (!SetConsoleCtrlHandler(consoleHandler, true)) {
        fprintf(stderr, "Could not set control handler\n");
        return -1;
    }
#endif

    int code = 1;
    while (code == 1) {
        auto [dist_sink, logger] = utils::create_root_logger();
        auto in_memory_sink = std::make_shared<fltk::in_memory_sink_t>();
        dist_sink->add_sink(spdlog::sink_ptr(in_memory_sink));
        if (auto value = std::getenv(constants::console_sink_env); value && value == std::string_view("1")) {
            auto console_sink = spdlog::sink_ptr(new spdlog::sinks::stderr_color_sink_mt());
            dist_sink->add_sink(console_sink);
        }

        logger->trace("root logger has been bootstrapped");

        try {
            app_context_t ctx(argc, argv, logger.get(), dist_sink, in_memory_sink.get(), bootstrap_guard);
            code = app_main(ctx);
        } catch (const po::error &ex) {
            spdlog::critical("program options exception: {}", ex.what());
            return -1;
        } catch (std::exception &ex) {
            logger->critical("app failure : {}", ex.what());
        } catch (...) {
            logger->critical("unknown exception");
            return -1;
        }

        logger->info("normal exit, code = {}", code);
        if (code == 1) {
            logger->debug("soft restart has been requested");
            shutdown_flag = false;
        }
        bootstrap_guard.reset();
        utils::finalize_loggers();
    }

    utils::platform_t::shutdown();
    return 0;
}

int app_main(app_context_t &app_ctx) {
    Fl::lock();
    Fl::args(1, app_ctx.argv);

    utils::platform_t::set_thread_name("ss/main");

    // clang-format off
    /* parse command-line & config options */
    po::options_description cmdline_descr("Allowed options");
    cmdline_descr.add_options()
        ("help", "show this help message")
        ("log_level", po::value<std::string>()->default_value("info"), "initial log level")
        ("config_dir", po::value<std::string>(), "configuration directory path");
    // clang-format on

    po::variables_map vm;
    po::store(po::parse_command_line(app_ctx.argc, app_ctx.argv, cmdline_descr), vm);
    po::notify(vm);

    auto buffer = std::array<std::byte, 1024 * 32>();
    auto pool = std::pmr::monotonic_buffer_resource(buffer.data(), buffer.size());
    auto allocator = utils::allocator_t(&pool);

    bool show_help = vm.count("help");
    if (show_help) {
        std::cout << cmdline_descr << "\n";
        return -1;
    }

    auto logger = app_ctx.logger;
    auto log_level = utils::get_log_level(vm["log_level"].as<std::string>());

    auto config_file_path = utils::poly_path_view_t(allocator);
    if (vm.count("config_dir")) {
        auto path = vm["config_dir"].as<std::string>();
        config_file_path = utils::make_native_view(path, allocator);
    } else {
        auto config_default = utils::get_default_config_dir(allocator);
        if (!config_default.empty()) {
            config_file_path = std::move(config_default);
        } else {
            logger->error("cannot determine default config dir");
            return 1;
        }
    }
    app_ctx.bootstrap_guard = utils::bootstrap(app_ctx.dist_sink, config_file_path);

    config_file_path = config_file_path / utils::make_native_view("syncspirit.toml", allocator);
    auto ec = std::error_code{};
    bool populate = !utils::exists(config_file_path, ec);
    if (populate) {
        logger->info("Config {} seems does not exit, creating default one...", config_file_path);
        auto cfg_opt = config::generate_config(config_file_path);
        if (!cfg_opt) {
            logger->error("cannot generate default config: {}", cfg_opt.error());
            return 1;
        }
        auto &cfg = cfg_opt.value();
        auto cfg_str = config::serialize(cfg);
        auto file_opt = utils::io_stream_t::open_truncate(config_file_path);
        if (!file_opt) {
            logger->error("cannot open file config at {}: {}", config_file_path, file_opt.error());
            return 1;
        }
        auto &file = file_opt.assume_value();
        if (auto r = file.write(cfg_str); !r) {
            logger->error("cannot generate default config at {}: {}", config_file_path, r.error());
            return 1;
        }
    }
    auto config_file_opt = utils::io_stream_t::open_read(config_file_path);
    if (!config_file_opt) {
        logger->error("Cannot open config file '{}' : {}", config_file_path, config_file_opt.error());
        return 1;
    }

    auto &config_file = config_file_opt.assume_value();
    auto config_file_content = config_file.read_whole();
    if (!config_file_content) {
        auto &ec = config_file_content.assume_error();
        logger->error("Cannot read config file '{}' : {}", config_file_path, ec);
        return 1;
    }
    auto &config_file_data = config_file_content.assume_value();
    auto config_file_str =
        std::string_view(reinterpret_cast<const char *>(config_file_data.data()), config_file_data.size());
    auto cfg_option = config::get_config(config_file_str, config_file_path.get_parent());
    if (!cfg_option) {
        logger->error("Config file {} is incorrect :: {}", config_file_path, cfg_option.error());
        return 1;
    }

    auto argv0 = app_ctx.argc > 0 ? app_ctx.argv[0] : nullptr;
    auto res_dir = utils::platform_t::resources_dir(allocator, ec, argv0);
    if (ec) {
        logger->warn("cannot get resources dir: {}", ec.message());
        ec = {};
    }

    auto &cfg = cfg_option.value();
    logger->trace("configuration seems OK, timeout = {}ms", cfg.timeout);
    auto poll_timeout = r::pt::milliseconds{cfg.poll_timeout};

    // override default
    if (log_level) {
        if (cfg.log_configs.size()) {
            auto &first_cfg = cfg.log_configs.front();
            if (first_cfg.name == "default") {
                auto level = log_level.value();
                first_cfg.level = level;
                logger->trace("overriding default log level to {}", int(level));
            }
        }
    }
    auto init_result = utils::init_loggers(cfg.log_configs, cfg.flush_logs);
    if (!init_result) {
        logger->error("loggers initialization failed :: {}", init_result.error());
        return -1;
    }

    {
        auto cert_path = cfg.cert_file.get_view(allocator);
        auto key_path = cfg.key_file.get_view(allocator);
        auto ec = std::error_code{};
        if (!utils::exists(cert_path, ec) || !utils::exists(key_path, ec)) {
            logger->trace("'{}' or '{}' do not exist", cert_path, key_path);
            logger->info("Generating cryptographic keys...");
            auto pair = utils::generate_pair(constants::issuer_name);
            if (!pair) {
                logger->error("cannot generate cryptographic keys :: {}", pair.error());
                return 1;
            }
            auto &keys = pair.value();
            auto save_result = keys.save(cert_path, key_path);
            if (!save_result) {
                logger->error("cannot store cryptographic keys ({} & {}) :: {}", cert_path, key_path,
                              save_result.error());
                return 1;
            }
        }
    }

    asio::io_context io_context;
    ra::system_context_ptr_t sys_context{new asio_sys_context_t{io_context}};
    auto strand = std::make_shared<asio::io_context::strand>(io_context);
    auto timeout = pt::milliseconds{cfg.timeout};
    auto independent_threads = std::uint_fast32_t{2ul};
    auto local_counter = std::uint_fast32_t{2ul}; /* fs_actor + watcher */
    auto seed = (size_t)std::time(nullptr);
    auto sequencer = model::make_sequencer(seed);

    std::atomic_bool bouncer_shutdown_flag = false;
    auto bouncer_context = thread_sys_context_t();
    auto bouncer_sup = bouncer_context.create_supervisor<r::thread::supervisor_thread_t>()
                           .poll_duration(poll_timeout)
                           .timeout(timeout * 9 / 8)
                           .shutdown_flag(bouncer_shutdown_flag, r::pt::millisec{50})
                           .finish();
    bouncer_sup->do_process();
    auto bouncer_actor = bouncer_sup->create_actor<bouncer::bouncer_actor_t>()
                             .timeout(timeout * 9 / 8)
                             .flush_logs(cfg.flush_logs)
                             .finish();
    bouncer_sup->do_process();

    auto sup_net = sys_context->create_supervisor<net::net_supervisor_t>()
                       .app_config(cfg)
                       .strand(strand)
                       .timeout(timeout)
                       .create_registry()
                       .guard_context(true)
                       .sequencer(sequencer)
                       .independent_threads(independent_threads)
                       .local_counter(local_counter)
                       .shutdown_flag(shutdown_flag, r::pt::millisec{50})
                       .bouncer_address(bouncer_actor->get_address())
                       .poll_duration(poll_timeout)
                       .finish();
    // warm-up
    sup_net->do_process();
    if (sup_net->get_shutdown_reason()) {
        logger->debug("net supervisor has not started");
        return -1;
    }

    auto bouncer_thread = std::thread([&]() {
        utils::platform_t::set_thread_name("ss/bouncer");
        logger->trace("running bouncer");
        bouncer_context.run();
        bouncer_shutdown_flag = true;
        logger->trace("bouncer thread has been terminated");
    });

    auto hasher_count = cfg.hasher_threads;
    using sys_thread_context_ptr_t = r::intrusive_ptr_t<thread_sys_context_t>;
    std::vector<sys_thread_context_ptr_t> hasher_ctxs;
    for (uint32_t i = 1; i <= hasher_count; ++i) {
        hasher_ctxs.push_back(new thread_sys_context_t{});
        auto &ctx = hasher_ctxs.back();
        auto sup = ctx->create_supervisor<hasher::hasher_supervisor_t>()
                       .poll_duration(poll_timeout)
                       .flush_logs(cfg.flush_logs)
                       .timeout(timeout * 8 / 9)
                       .registry_address(sup_net->get_registry_address())
                       .index(i)
                       .finish();
        sup->do_process();
    }

    // window should outlive fltk ctx, as in ctx d-tor model augmentations
    // invoke fltk-things..
    fl_open_display();
    auto main_window = std::unique_ptr<fltk::main_window_t>();
    auto fltk_ctx = rf::system_context_ptr_t(new fltk_context_t());
    auto sup_fltk = fltk_ctx->create_supervisor<fltk::app_supervisor_t>()
                        .log_sink(app_ctx.im_memory_sink)
                        .poll_duration(poll_timeout)
                        .config_path(config_file_path.detach())
                        .app_config(cfg)
                        .app_path(res_dir.get_full_name())
                        .allocator(&allocator)
                        .timeout(timeout)
                        .registry_address(sup_net->get_registry_address())
                        .shutdown_flag(shutdown_flag, r::pt::millisec{50})
                        .bouncer_address(bouncer_actor->get_address())
                        .finish();
    // warm-up
    sup_fltk->do_process();

    auto fs_context = fs_context_t(pt::milliseconds{cfg.fs_config.poll_timeout});
    auto fs_sup = fs_context.create_supervisor<syncspirit::fs::fs_supervisor_t>()
                      .flush_logs(cfg.flush_logs)
                      .shutdown_flag(shutdown_flag, r::pt::millisec{50})
                      .timeout(timeout)
                      .poll_duration(poll_timeout)
                      .registry_address(sup_net->get_registry_address())
                      .fs_config(cfg.fs_config)
                      .hasher_threads(cfg.hasher_threads)
                      .finish();
    fs_sup->do_process();

    auto app_w = cfg.fltk_config.main_window_width;
    auto app_h = cfg.fltk_config.main_window_height;
    main_window.reset(new fltk::main_window_t(*sup_fltk, app_w, app_h));
    Fl::visual(FL_DOUBLE | FL_INDEX);
    main_window->show(app_ctx.argc, app_ctx.argv);
    main_window->wait_for_expose();

    // launch
    auto net_thread = std::thread([&]() {
        utils::platform_t::set_thread_name("ss/net");
        io_context.run();
        shutdown_flag = true;
        logger->trace("net thread has been terminated");
    });

    auto hasher_threads = std::vector<std::thread>();
    for (uint32_t i = 0; i < hasher_count; ++i) {
        auto &ctx = hasher_ctxs.at(i);
        auto thread = std::thread([ctx = ctx, i = i, logger]() {
            auto name = fmt::format("ss/hasher-{}", i + 1);
            utils::platform_t::set_thread_name(name);
            ctx->run();
            shutdown_flag = true;
            logger->trace("{} thread has been terminated", name);
        });
        hasher_threads.emplace_back(std::move(thread));
    }

    auto fs_thread = std::thread([&]() {
        utils::platform_t::set_thread_name("ss/fs");
        fs_context.run();
        shutdown_flag = true;
        logger->trace("fs thread has been terminated");
    });

    logger->debug("utf8 locale support: {}", fl_utf8locale());

    while (!shutdown_flag) {
        sup_fltk->do_process();
        if (!Fl::wait()) {

            shutdown_flag = true;
            logger->debug("main window is longer show, terminating...");
        }
    }
    if (sup_fltk->state != r::state_t::SHUT_DOWN) {
        sup_fltk->do_shutdown();
        while (sup_fltk->state != r::state_t::SHUT_DOWN) {
            Fl::wait(0.01);
            sup_fltk->do_process();
        }
    }

    logger->trace("joining to fs thread");
    fs_thread.join();

    logger->trace("joining to net thread");
    net_thread.join();

    logger->trace("joining to {} hasher threads", hasher_threads.size());
    for (auto &thread : hasher_threads) {
        thread.join();
    }

    logger->trace("joining to bouncer thread");
    bouncer_shutdown_flag = true;
    bouncer_thread.join();

    if (auto reason = sup_net->get_shutdown_reason(); reason && reason->ec) {
        logger->info("app shut down reason: {}", reason);
    }

    int code = sup_fltk->is_soft_restart_requested() ? 1 : 0;

    logger->trace("everything has been terminated");
    sup_fltk.reset();
    fltk_ctx.reset();
    main_window.reset();
    logger->trace("fltk context has been destroyed, code = {}", code);

    // cleanup all pending FLTK-callbacks:
    // https://github.com/fltk/fltk/issues/1652
    {
        Fl_Awake_Handler cb;
        void *data;
        while (Fl::get_awake_handler_(cb, data) == 0) {
            // NOOP;
        }
    }
    Fl::unlock();
    return code;
}
