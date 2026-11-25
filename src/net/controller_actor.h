// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2019-2026 Ivan Baidakou

#pragma once

#include "messages.h"
#include "model_actor.hpp"
#include "model/messages.h"
#include "model/diff/cluster_visitor.h"
#include "model/misc/updates_streamer.h"
#include "model/misc/sequencer.h"
#include "hasher/messages.h"
#include "hasher/hasher_plugin.h"
#include "fs/messages.h"
#include "utils/path.h"
#include "peer_context.h"

#include <optional>

namespace syncspirit {
namespace net {

namespace outcome = boost::outcome_v2;

struct SYNCSPIRIT_API controller_actor_t final : public model_actor_t<r::actor_base_t>,
                                                 private model::diff::cluster_visitor_t {
    using parent_t = model_actor_t<r::actor_base_t>;

    struct config_t : parent_t::config_t {
        using base_t = model_actor_t<r::actor_base_t>::config_t;
        using base_t::base_t;
        model::sequencer_ptr_t sequencer;
        model::device_ptr_t peer;
        r::address_ptr_t peer_addr;
        uint32_t hasher_threads;
        utils::path_t default_path;
        r::address_ptr_t fs_address;
        peer_context_t *peer_context{nullptr};
        bool flush_logs = false;
    };

    template <typename Actor> struct config_builder_t : parent_t::template config_builder_t<Actor> {
        using builder_t = typename Actor::template config_builder_t<Actor>;
        using base_t = parent_t::template config_builder_t<Actor>;
        using base_t::base_t;

        builder_t &&peer(const model::device_ptr_t &value) && noexcept {
            base_t::config.peer = value;
            return std::move(*static_cast<typename base_t::builder_t *>(this));
        }
        builder_t &&peer_addr(const r::address_ptr_t &value) && noexcept {
            base_t::config.peer_addr = value;
            return std::move(*static_cast<typename base_t::builder_t *>(this));
        }
        builder_t &&fs_address(const r::address_ptr_t &value) && noexcept {
            base_t::config.fs_address = value;
            return std::move(*static_cast<typename base_t::builder_t *>(this));
        }
        builder_t &&blocks_max_kept(size_t value) && noexcept {
            base_t::config.blocks_max_kept = value;
            return std::move(*static_cast<typename base_t::builder_t *>(this));
        }
        builder_t &&hasher_threads(uint32_t value) && noexcept {
            base_t::config.hasher_threads = value;
            return std::move(*static_cast<typename base_t::builder_t *>(this));
        }
        builder_t &&sequencer(model::sequencer_ptr_t value) && noexcept {
            base_t::config.sequencer = std::move(value);
            return std::move(*static_cast<typename base_t::builder_t *>(this));
        }
        builder_t &&default_path(const utils::path_t &value) && noexcept {
            base_t::config.default_path = value.clone();
            return std::move(*static_cast<typename base_t::builder_t *>(this));
        }
        builder_t &&flush_logs(bool value) && noexcept {
            base_t::config.flush_logs = value;
            return std::move(*static_cast<typename base_t::builder_t *>(this));
        }
        builder_t &&peer_context(peer_context_t *value) && noexcept {
            base_t::config.peer_context = value;
            return std::move(*static_cast<typename base_t::builder_t *>(this));
        }
    };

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

    controller_actor_t(config_t &config);
    ~controller_actor_t();
    void configure(r::plugin::plugin_base_t &plugin) noexcept override;
    void on_start() noexcept override;
    void shutdown_start() noexcept override;
    void shutdown_finish() noexcept override;
    void visit(const model::diff::cluster_diff_t &, model::payload::apply_context_t &) noexcept override;

  private:
    struct stack_context_t;
    struct update_context_t;

    using updates_streamer_ptr_t = std::unique_ptr<model::updates_streamer_t>;

    void on_peer_down(message::peer_down_t &message) noexcept;
    void on_forward(message::forwarded_messages_t &message) noexcept;

    void on_digest(hasher::message::digest_t &res) noexcept;
    void on_tx_signal(net::message::tx_signal_t &message) noexcept;
    void on_postprocess_io(fs::message::io_commands_t &) noexcept;
    void on_fs_predown(message::fs_predown_t &message) noexcept;
    void on_fs_ack_timer(r::request_id_t, bool cancelled) noexcept;

    void on_message(proto::ClusterConfig &message, stack_context_t &) noexcept;
    void on_message(proto::Index &message, stack_context_t &) noexcept;
    void on_message(proto::IndexUpdate &message, stack_context_t &) noexcept;
    void on_message(proto::Request &message, stack_context_t &) noexcept;
    void on_message(proto::Response &message, stack_context_t &) noexcept;

    void request_block(const model::file_block_t &block) noexcept;
    void push_pending(stack_context_t &) noexcept;
    void send_cluster_config(stack_context_t &) noexcept;
    void send_new_indices() noexcept;

    outcome::result<void> operator()(const model::diff::advance::advance_t &, void *) noexcept override;
    outcome::result<void> operator()(const model::diff::contact::peer_state_t &, void *) noexcept override;
    outcome::result<void> operator()(const model::diff::modify::block_ack_t &, void *) noexcept override;
    outcome::result<void> operator()(const model::diff::modify::mark_reachable_t &, void *) noexcept override;
    outcome::result<void> operator()(const model::diff::modify::remove_peer_t &, void *) noexcept override;
    outcome::result<void> operator()(const model::diff::modify::remove_files_t &, void *) noexcept override;
    outcome::result<void> operator()(const model::diff::modify::remove_folder_infos_t &, void *) noexcept override;
    outcome::result<void> operator()(const model::diff::modify::upsert_folder_t &, void *) noexcept override;
    outcome::result<void> operator()(const model::diff::modify::upsert_folder_info_t &, void *) noexcept override;
    outcome::result<void> operator()(const model::diff::peer::cluster_update_t &, void *) noexcept override;
    outcome::result<void> operator()(const model::diff::peer::update_folder_t &, void *) noexcept override;

    model::sequencer_ptr_t sequencer;
    model::device_ptr_t peer;
    model::device_state_t peer_state;
    r::address_ptr_t peer_address;
    r::address_ptr_t fs_address;

    uint32_t hasher_threads;
    utils::path_t default_path;
    std::optional<r::request_id_t> fs_ack_timer;
    hasher::hasher_plugin_t *hasher;
    updates_streamer_ptr_t updates_streamer;
    bool announced = false;
    bool flush_logs = false;

    peer_context_t &peer_ctx;

    friend stack_context_t;
};

} // namespace net
} // namespace syncspirit
