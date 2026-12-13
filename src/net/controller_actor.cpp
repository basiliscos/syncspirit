// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2019-2026 Ivan Baidakou

#include "controller_actor.h"
#include "names.h"
#include "constants.h"
#include "model/diff/advance/advance.h"
#include "model/diff/contact/peer_state.h"
#include "model/diff/modify/block_ack.h"
#include "model/diff/modify/mark_reachable.h"
#include "model/diff/modify/remove_peer.h"
#include "model/diff/modify/remove_files.h"
#include "model/diff/modify/remove_folder_infos.h"
#include "model/diff/modify/upsert_folder_info.h"
#include "model/diff/modify/upsert_folder.h"
#include "model/diff/peer/cluster_update.h"
#include "model/diff/peer/update_folder.h"
#include "proto/bep_support.h"
#include "proto/proto-helpers-bep.h"
#include "proto/proto-helpers-db.h"
#include "utils/error_code.h"
#include "utils/format.hpp"

#include <utility>
#include <type_traits>
#include <boost/functional/hash.hpp>

using namespace syncspirit;
using namespace syncspirit::net;

using C = controller_actor_t;

namespace {
namespace resource {
r::plugin::resource_id_t peer = 0;
r::plugin::resource_id_t hash = 1;
r::plugin::resource_id_t fs = 2;
} // namespace resource

} // namespace

inline static void *get_cache_key(controller_actor_t &actor) { return &actor; }

struct C::stack_context_t : peer_context_t::stack_context_t {
    using parent_t = peer_context_t::stack_context_t;
    using parent_t::parent_t;

    stack_context_t(peer_context_t &peer_ctx_, controller_actor_t &actor_) noexcept
        : parent_t(peer_ctx_, actor_.state, actor_.peer_address.get()), actor{actor_} {}
    ~stack_context_t() {
        if (actor_state == r::state_t::OPERATIONAL) {
            auto requests_left = peer_ctx.cluster.get_write_requests();
            auto sent = 0;
            while (requests_left > 0 && !peer_ctx.block_write_queue.empty()) {
                auto &io_command = peer_ctx.block_write_queue.front();
                io_commands.emplace_back(std::move(io_command));
                --requests_left;
                ++sent;
                peer_ctx.block_write_queue.pop_front();
            }
            if (sent) {
                peer_ctx.cluster.modify_write_requests(-sent);
            }
            auto max_block_read = peer_ctx.blocks_max_requested * constants::tx_blocks_max_factor;
            while (!peer_ctx.block_read_queue.empty() && (peer_ctx.tx_blocks_requested <= max_block_read)) {
                ++peer_ctx.tx_blocks_requested;
                auto &cmd = peer_ctx.block_read_queue.front();
                io_commands.emplace_back(std::move(cmd));
                peer_ctx.block_read_queue.pop_front();
            }
            if (!io_commands.empty()) {
                auto &self = actor.get_address();
                auto &fs = actor.fs_address;
                auto cache_key = get_cache_key(actor);
                for (auto &io_command : io_commands) {
                    auto unit = std::vector<fs::payload::io_command_t>();
                    unit.reserve(1);
                    unit.push_back(std::move(io_command));
                    actor.route<fs::payload::io_commands_t>(fs, self, cache_key, std::move(unit));
                    actor.resources->acquire(resource::fs);
                }
            }
        }
        if (has_diffs()) {
            auto &addr = actor.coordinator;
            actor.send<model::payload::model_update_t>(addr, consume(), &actor);
        }
        if (!peer_data.empty()) {
            if (actor.peer_address) {
                *peer_ctx.outgoing_buffer += static_cast<std::uint_fast32_t>(peer_data.size());
                actor.send<payload::transfer_data_t>(actor.peer_address, std::move(peer_data));
            } else {
                LOG_DEBUG(actor.log, "peer is no longer available, send has been ignored");
            }
        }
    }
    controller_actor_t &actor;
};

struct C::update_context_t : stack_context_t {
    update_context_t(peer_context_t &peer_ctx_, controller_actor_t &actor_, bool from_self_,
                     bool cluster_config_sent_) noexcept
        : stack_context_t(peer_ctx_, actor_), from_self{from_self_}, cluster_config_sent{cluster_config_sent_} {}

    bool from_self;
    bool cluster_config_sent;
};

controller_actor_t::controller_actor_t(config_t &config)
    : parent_t{config}, sequencer{std::move(config.sequencer)}, peer{config.peer},
      peer_state{peer->get_state().clone()}, peer_address{config.peer_addr}, fs_address{config.fs_address},
      peer_ctx(*config.peer_context), hasher_threads{config.hasher_threads},
      default_path(std::move(config.default_path)), announced{false}, flush_logs{config.flush_logs} {
    {
        assert(cluster);
        assert(sequencer);
        assert(peer_state.is_online());
        assert(hasher_threads);
        assert(config.peer_context);
    }
}

controller_actor_t::~controller_actor_t() {}

void controller_actor_t::configure(r::plugin::plugin_base_t &plugin) noexcept {
    parent_t::configure(plugin);
    plugin.with_casted<r::plugin::address_maker_plugin_t>([&](auto &p) {
        std::string id;
        id.reserve(32);
        id += "net.controller/";
        id += peer->device_id().get_short();
        id += "/";
        id += std::to_string(peer_ctx.get_instance());
        p.set_identity(id, false);
        log = utils::get_logger(identity, flush_logs);
    });
    plugin.with_casted<hasher::hasher_plugin_t>([&](auto &p) {
        hasher = &p;
        p.configure_hashers(hasher_threads);
        p.discover_name(names::coordinator, coordinator, false).link(false).callback([&](auto phase, auto &ee) {
            if (!ee && phase == r::plugin::registry_plugin_t::phase_t::linking) {
                parent_t::post_configure_coordinator();
                auto p = get_plugin(r::plugin::starter_plugin_t::class_identity);
                auto plugin = static_cast<r::plugin::starter_plugin_t *>(p);
                plugin->subscribe_actor(&controller_actor_t::on_fs_predown, coordinator);
            }
        });
    });
    plugin.with_casted<r::plugin::link_client_plugin_t>([&](auto &p) { p.link(peer_address, false); });
    plugin.with_casted<r::plugin::starter_plugin_t>([&](auto &p) {
        p.subscribe_actor(&controller_actor_t::on_forward);
        p.subscribe_actor(&controller_actor_t::on_peer_down);
        p.subscribe_actor(&controller_actor_t::on_digest);
        p.subscribe_actor(&controller_actor_t::on_tx_signal);
        p.subscribe_actor(&controller_actor_t::on_postprocess_io);
    });
}

void controller_actor_t::on_start() noexcept {
    parent_t::on_start();
    LOG_TRACE(log, "on_start");
    auto my_url = peer_state.get_url();
    if (peer_state < peer->get_state()) {
        auto other_url = peer->get_state().get_url();
        LOG_DEBUG(log, "there is a better connection ({}) to peer than me ({}), shut self down", my_url, other_url);
        return do_shutdown();
    }

    peer_ctx.attach(*log);
    auto stack_ctx = stack_context_t(peer_ctx, *this);
    send<payload::controller_up_t>(coordinator, address, my_url->clone(), peer->device_id(), peer_ctx.outgoing_buffer);
    send_cluster_config(stack_ctx);
    resources->acquire(resource::peer);
    LOG_INFO(log, "is online (connection: {})", my_url);
    announced = true;
}

void controller_actor_t::shutdown_start() noexcept {
    auto fs_requests = resources->has(resource::fs);
    auto cache_key = announced ? get_cache_key(*this) : nullptr;
    LOG_TRACE(log, "shutdown_start, ongoing fs requests: {}, cache_key: {}", fs_requests, cache_key);
    send<payload::controller_predown_t>(coordinator, address, peer_address, shutdown_reason, cache_key);
    if (fs_requests) {
        fs_ack_timer = start_timer(shutdown_timeout * 8 / 9, *this, &controller_actor_t::on_fs_ack_timer);
    }
    parent_t::shutdown_start();
}

void controller_actor_t::shutdown_finish() noexcept {
    auto stack_ctx = stack_context_t(peer_ctx, *this);
    peer_ctx.detach(stack_ctx);
    if (announced) {
        send<payload::controller_down_t>(coordinator, address, peer_address);
    }
    parent_t::shutdown_finish();
}

void controller_actor_t::send_cluster_config(stack_context_t &ctx) noexcept {
    LOG_TRACE(log, "sending cluster config");
    auto cluster_config = cluster->generate(*peer);
    auto bytes = proto::serialize(cluster_config, peer->get_compression());
    ctx.push(std::move(bytes));
    send_new_indices();
}

void controller_actor_t::send_new_indices() noexcept {
    if (updates_streamer && peer_address) {
        auto &remote_views = peer->get_remote_view_map();
        for (auto it : cluster->get_folders()) {
            auto &folder = *it.item;
            auto peer_folder = folder.is_shared_with(*peer);
            if (peer_folder) {
                auto &local_device = *cluster->get_device();
                auto local_folder = folder.get_folder_info(local_device);
                auto local_sha256 = local_device.device_id().get_sha256();
                auto remote_view = remote_views.get(local_sha256, folder.get_id());
                if (remote_view) {
                    if (remote_view->index_id != local_folder->get_index()) {
                        LOG_DEBUG(log, "peer still has wrong index for '{}' ({:#x} vs {:#x}), refreshing",
                                  folder.get_id(), remote_view->index_id, local_folder->get_index());
                        updates_streamer->on_remote_refresh();
                    }
                }
            }
        }
    }
}

void controller_actor_t::on_tx_signal(message::tx_signal_t &) noexcept {
    LOG_TRACE(log, "on_tx_signal, outgoing buff size is {} bytes", *peer_ctx.outgoing_buffer);
    auto stack_ctx = stack_context_t(peer_ctx, *this);
    push_pending(stack_ctx);
}

void controller_actor_t::on_peer_down(message::peer_down_t &message) noexcept {
    if (message.payload.peer == peer_address) {
        if (resources->has(resource::peer)) {
            resources->release(resource::peer);
            peer_address.reset();
        }
        auto &ee = message.payload.ee;
        LOG_TRACE(log, "on_peer_down reason: {}", ee);
        do_shutdown(ee);
    }
}

void controller_actor_t::on_postprocess_io(fs::message::io_commands_t &message) noexcept {
    namespace p = fs::payload;
    auto stack_ctx = stack_context_t(peer_ctx, *this);
    resources->release(resource::fs);
    for (auto &cmd : message.payload.commands) {
        std::visit(
            [&](auto &cmd) {
                using T = std::decay_t<decltype(cmd)>;
                if constexpr (std::is_same_v<T, p::block_request_t>) {
                    peer_ctx.postprocess_io(cmd, stack_ctx);
                } else {
                    constexpr auto modify = std::is_same_v<T, p::append_block_t> || std::is_same_v<T, p::clone_block_t>;
                    if constexpr (modify) {
                        cluster->modify_write_requests(+1);
                    }
                    peer_ctx.postprocess_io(cmd, stack_ctx);
                    if (cmd.result.has_error()) {
                        auto &ec = cmd.result.assume_error();
                        LOG_ERROR(log, "i/o error (postprocessing): {}", ec);
                        do_shutdown(make_error(ec));
                    }
                }
            },
            cmd);
    }
    peer_ctx.pull_next(stack_ctx);
}

void controller_actor_t::push_pending(stack_context_t &ctx) noexcept {
    struct update_t {
        model::folder_info_t *folder;
        proto::IndexUpdate index;
        bool first;
    };
    using updates_t = std::vector<update_t>;

    if (!updates_streamer || !peer_address) {
        return;
    }

    auto updates = updates_t{};
    auto get_update = [&](model::file_info_t &file, model::folder_info_t &folder_info) -> update_t & {
        for (auto &p : updates) {
            if (p.folder == &folder_info) {
                return p;
            }
        }
        auto &update = updates.emplace_back(&folder_info, proto::IndexUpdate(), false);
        proto::set_folder(update.index, folder_info.get_folder()->get_id());
        return update;
    };

    auto expected_sz = std::uint32_t(0);
    while (expected_sz < peer_ctx.outgoing_buffer_max - *peer_ctx.outgoing_buffer) {
        auto [file_info, folder_info, first] = updates_streamer->next();
        if (file_info) {
            expected_sz += file_info->expected_meta_size();
            auto &update = get_update(*file_info, *folder_info);
            proto::add_files(update.index, file_info->as_proto(true));
            LOG_TRACE(log, "pushing index update for: '{}', seq = {}", *file_info, file_info->get_sequence());
            if (first) {
                update.first = true;
                LOG_TRACE(log, "(upgraded to Index)");
            }
        } else {
            break;
        }
    }

    auto compression = peer->get_compression();
    for (auto &u : updates) {
        auto &index = u.index;
        if (proto::get_files_size(index) > 0) {
            auto data = utils::bytes_t();
            if (u.first) {
                data = proto::serialize(proto::convert(std::move(index)));
            } else {
                data = proto::serialize(index, compression);
            }
            ctx.push(std::move(data));
        }
    }
}

void controller_actor_t::on_forward(message::forwarded_messages_t &message) noexcept {
    if (state != r::state_t::OPERATIONAL) {
        return;
    }
    auto stack_ctx = stack_context_t(peer_ctx, *this);
    for (auto &bep_msg : message.payload) {
        std::visit([&](auto &msg) { on_message(msg, stack_ctx); }, bep_msg);
    }
}

void controller_actor_t::visit(const model::diff::cluster_diff_t &diff,
                               model::payload::apply_context_t &context) noexcept {
    LOG_TRACE(log, "visit");
    auto ctx = update_context_t(peer_ctx, *this, context.message_payload == this, false);

    auto r = diff.visit(*this, &ctx);
    if (!r) {
        auto ee = make_error(r.assume_error());
        return do_shutdown(ee);
    }
    peer_ctx.pull_next(ctx);
    push_pending(ctx);
}

auto controller_actor_t::operator()(const model::diff::peer::cluster_update_t &diff, void *custom) noexcept
    -> outcome::result<void> {
    auto ctx = reinterpret_cast<update_context_t *>(custom);
    auto result = diff.visit_next(*this, custom);
    if (ctx->from_self && !result.has_error()) {
        updates_streamer.reset(new model::updates_streamer_t(*cluster, *peer));
        send_new_indices();
        peer_ctx.on_cluster_update(*ctx);
    }
    return result;
}

auto controller_actor_t::operator()(const model::diff::peer::update_folder_t &diff, void *custom) noexcept
    -> outcome::result<void> {
    auto ctx = reinterpret_cast<update_context_t *>(custom);
    if (ctx->from_self) {
        peer_ctx.on(diff, *ctx);
    }
    return diff.visit_next(*this, custom);
}

auto controller_actor_t::operator()(const model::diff::advance::advance_t &diff, void *custom) noexcept
    -> outcome::result<void> {
    auto folder = cluster->get_folders().by_id(diff.folder_id);
    auto ctx = reinterpret_cast<update_context_t *>(custom);
    auto [local_file, local_folder] = peer_ctx.on(diff, *ctx);
    if (local_file && updates_streamer) {
        updates_streamer->on_update(*local_file, *local_folder);
    }
    return diff.visit_next(*this, custom);
}

auto controller_actor_t::operator()(const model::diff::contact::peer_state_t &diff, void *custom) noexcept
    -> outcome::result<void> {
    if (diff.peer_id == peer->device_id().get_sha256()) {
        if (peer_state < diff.state) {
            auto my_url = peer_state.get_url();
            auto other_url = diff.state.get_url();
            LOG_DEBUG(log, "there is a better connection ({}) to peer than me ({}), shut self down", my_url, other_url);
            do_shutdown();
        }
    }
    return diff.visit_next(*this, custom);
}

auto controller_actor_t::operator()(const model::diff::modify::upsert_folder_t &diff, void *custom) noexcept
    -> outcome::result<void> {
    auto ctx = reinterpret_cast<update_context_t *>(custom);
    auto folder = cluster->get_folders().by_id(db::get_id(diff.db));
    if (folder->is_shared_with(*peer)) {
        if (updates_streamer) {
            updates_streamer->on_remote_refresh();
        }
    }
    return diff.visit_next(*this, custom);
}

auto controller_actor_t::operator()(const model::diff::modify::upsert_folder_info_t &diff, void *custom) noexcept
    -> outcome::result<void> {
    auto process = diff.device_id == peer->device_id().get_sha256();
    if (process) {
        auto ctx = reinterpret_cast<update_context_t *>(custom);
        if (!ctx->cluster_config_sent) {
            ctx->cluster_config_sent = true;
            send_cluster_config(*ctx);
        }
    }
    return diff.visit_next(*this, custom);
}

auto controller_actor_t::operator()(const model::diff::modify::remove_files_t &diff, void *custom) noexcept
    -> outcome::result<void> {
    if (diff.device_id == peer_ctx.get_peer_sha256()) {
        auto ctx = reinterpret_cast<update_context_t *>(custom);
        peer_ctx.on(diff, *ctx);
    }

    return diff.visit_next(*this, custom);
}
auto controller_actor_t::operator()(const model::diff::modify::remove_folder_infos_t &diff, void *custom) noexcept
    -> outcome::result<void> {
    for (auto &key : diff.keys) {
        auto decomposed = model::folder_info_t::decompose_key(key);
        auto device_key = decomposed.device_key();
        if (device_key == peer->get_key() || device_key == cluster->get_device()->get_key()) {
            auto ctx = reinterpret_cast<update_context_t *>(custom);
            if (!ctx->cluster_config_sent) {
                ctx->cluster_config_sent = true;
                send_cluster_config(*ctx);
            }
            break;
        }
    }

    return diff.visit_next(*this, custom);
}

auto controller_actor_t::operator()(const model::diff::modify::mark_reachable_t &diff, void *custom) noexcept
    -> outcome::result<void> {
    auto ctx = reinterpret_cast<update_context_t *>(custom);
    auto [file, folder_info] = peer_ctx.on(diff, *ctx);
    auto from_self = cluster->get_device()->device_id().get_sha256() == peer_ctx.get_peer_sha256();
    if (from_self && updates_streamer) {
        updates_streamer->on_update(*file, *folder_info);
    }
    return diff.visit_next(*this, custom);
}

auto controller_actor_t::operator()(const model::diff::modify::block_ack_t &diff, void *custom) noexcept
    -> outcome::result<void> {
    if (diff.device_id == peer_ctx.get_peer_sha256()) {
        auto ctx = reinterpret_cast<update_context_t *>(custom);
        peer_ctx.on(diff, *ctx);
    }

    return diff.visit_next(*this, custom);
}

auto controller_actor_t::operator()(const model::diff::modify::remove_peer_t &diff, void *custom) noexcept
    -> outcome::result<void> {
    if (diff.get_peer_sha256() == peer->device_id().get_sha256()) {
        LOG_DEBUG(log, "on remove_peer_t, initiating self destruction");
        auto ec = utils::make_error_code(utils::error_code_t::peer_has_been_removed);
        auto reason = make_error(ec);
        do_shutdown(reason);
    }
    return diff.visit_next(*this, custom);
}

void controller_actor_t::on_message(proto::ClusterConfig &message, stack_context_t &ctx) noexcept {
    using diff_t = model::diff::peer::cluster_update_t;
    LOG_DEBUG(log, "on_message (ClusterConfig)");
    auto diff_opt = diff_t::create(default_path, *cluster, *sequencer, *peer, message);
    if (!diff_opt) {
        auto &ec = diff_opt.assume_error();
        LOG_ERROR(log, "error processing message from {} : {}", peer->device_id(), ec);
        return do_shutdown(make_error(ec));
    }
    ctx.push_back(std::move(diff_opt).assume_value().get());
}

void controller_actor_t::on_message(proto::Index &msg, stack_context_t &ctx) noexcept {
    auto diff_opt = model::diff::peer::update_folder_t::create(*cluster, *sequencer, *peer, msg);
    if (!diff_opt) {
        auto &ec = diff_opt.assume_error();
        LOG_ERROR(log, "error processing message from {} : {}", peer->device_id(), ec);
        return do_shutdown(make_error(ec));
    }
    auto &diff = diff_opt.assume_value();
    auto update_folder = static_cast<model::diff::peer::update_folder_t *>(diff.get());
    auto folder = cluster->get_folders().by_id(update_folder->folder_id);
    auto file_count = update_folder->files.size();
    LOG_DEBUG(log, "on_message (Index), folder = {}, files = {}", folder->get_label(), file_count);
    ctx.push_back(std::move(diff_opt).assume_value().get());
}

void controller_actor_t::on_message(proto::IndexUpdate &msg, stack_context_t &ctx) noexcept {
    auto diff_opt = model::diff::peer::update_folder_t::create(*cluster, *sequencer, *peer, msg);
    if (!diff_opt) {
        auto &ec = diff_opt.assume_error();
        LOG_ERROR(log, "error processing message from {} : {}", peer->device_id(), ec);
        return do_shutdown(make_error(ec));
    }
    auto &diff = diff_opt.assume_value();
    auto update_folder = static_cast<model::diff::peer::update_folder_t *>(diff.get());
    auto folder = cluster->get_folders().by_id(update_folder->folder_id);
    auto file_count = update_folder->files.size();
    LOG_DEBUG(log, "on_message (IndexUpdate), folder = {}, files = {}", folder->get_label(), file_count);
    ctx.push_back(diff_opt.assume_value().get());
}

void controller_actor_t::on_message(proto::Request &req, stack_context_t &ctx) noexcept { peer_ctx.on(req, ctx); }

void controller_actor_t::on_message(proto::Response &message, stack_context_t &ctx) noexcept {
    auto next = peer_ctx.on(message, ctx);
    std::visit(
        [&](auto &cmd) {
            using T = std::decay_t<decltype(cmd)>;
            if constexpr (std::is_same_v<T, peer_context_t::cmd_hash_t>) {
                hasher->calc_digest(std::move(cmd.data), cmd.block_index, address, std::move(cmd.ctx));
                resources->acquire(resource::hash);
            } else if constexpr (std::is_same_v<T, peer_context_t::cmd_down_self_t>) {
                do_shutdown();
            }
        },
        next);
}

void controller_actor_t::on_digest(hasher::message::digest_t &res) noexcept {
    resources->release(resource::hash);
    auto stack_ctx = stack_context_t(peer_ctx, *this);
    peer_ctx.on(res, stack_ctx);
}

void controller_actor_t::on_fs_predown(message::fs_predown_t &message) noexcept {
    auto count = resources->has(resource::fs);
    LOG_DEBUG(log, "on_fs_predown, has fs requests = {}", count);
    do_shutdown();
}

void controller_actor_t::on_fs_ack_timer(r::request_id_t, bool cancelled) noexcept {
    if (!cancelled) {
        auto count = resources->has(resource::fs);
        if (count) {
            LOG_WARN(log, "forgetting {} fs requests", count);
            while (resources->has(resource::fs)) {
                resources->release(resource::fs);
            }
            cluster->modify_write_requests(static_cast<int32_t>(count));
        }
    }
}
