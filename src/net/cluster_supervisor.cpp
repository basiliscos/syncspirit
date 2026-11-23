// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2019-2026 Ivan Baidakou

#include "cluster_supervisor.h"
#include "controller_actor.h"
#include "utils/format.hpp"
#include "model/diff/contact/peer_state.h"

using namespace syncspirit::net;

cluster_supervisor_t::cluster_supervisor_t(config_t &config)
    : parent_t{config}, config{config.config}, sequencer{config.sequencer}, fs_address{config.fs_address} {}

void cluster_supervisor_t::configure(r::plugin::plugin_base_t &plugin) noexcept {
    parent_t::configure(plugin);
    plugin.with_casted<r::plugin::address_maker_plugin_t>([&](auto &p) {
        p.set_identity("net.cluster", false);
        log = utils::get_logger(identity, config.flush_logs);
    });
}

void cluster_supervisor_t::on_start() noexcept { parent_t::on_start(); }

void cluster_supervisor_t::visit(const model::diff::cluster_diff_t &diff,
                                 model::payload::apply_context_t &ctx) noexcept {
    LOG_TRACE(log, "visit");
    auto r = diff.visit(*this, {});
    if (!r) {
        auto ee = make_error(r.assume_error());
        do_shutdown(ee);
    }
}

auto cluster_supervisor_t::operator()(const model::diff::contact::peer_state_t &diff, void *custom) noexcept
    -> outcome::result<void> {
    if (!cluster->is_tainted()) {
        auto peer = cluster->get_devices().by_sha256(diff.peer_id);
        auto conn_state = diff.state.get_connection_state();
        bool launch_controller = (peer->get_state() == diff.state && diff.state.is_online());
        LOG_TRACE(log, "{} state: {}, has been online: {}, launch controller: {}, fs_addr: {}", peer->device_id(),
                  (int)conn_state, diff.has_been_online, launch_controller, (void *)fs_address.get());
        if (launch_controller) {
            auto &bep = config.bep_config;
            auto sha256 = peer->device_id().get_sha256();
            auto it = peer_contextes.find(sha256);
            if (it == peer_contextes.end()) {
                auto &hasher_threads = config.hasher_threads;
                std::uint32_t blocks_max_requested =
                    bep.blocks_max_requested ? bep.blocks_max_requested : hasher_threads * 2;
                it = peer_contextes
                         .emplace(std::piecewise_construct, std::forward_as_tuple(utils::bytes_t(sha256)),
                                  std::forward_as_tuple(*cluster, *sequencer, sha256, bep.rx_buff_size,
                                                        bep.tx_buff_limit, blocks_max_requested,
                                                        bep.advances_per_iteration))
                         .first;
            }
            auto &peer_ctx = it->second;
            peer_ctx.inc_instance();
            create_actor<controller_actor_t>()
                .cluster(cluster)
                .sequencer(sequencer)
                .timeout(init_timeout * 7 / 9)
                .peer(peer)
                .peer_addr(diff.peer_addr)
                .fs_address(fs_address)
                .hasher_threads(config.hasher_threads)
                .default_path(config.default_location)
                .flush_logs(config.flush_logs)
                .peer_context(&peer_ctx)
                .finish();
        }
    }
    return diff.visit_next(*this, custom);
}

void cluster_supervisor_t::on_child_shutdown(actor_base_t *actor) noexcept {
    LOG_TRACE(log, "on_child_shutdown: {}({})", actor->get_identity(), actor->use_count());
    parent_t::on_child_shutdown(actor);
    auto &reason = actor->get_shutdown_reason();
    if (state == r::state_t::OPERATIONAL) {
        log->debug("on_child_shutdown, child {} termination: {}", actor->get_identity(), reason);
    }
}
