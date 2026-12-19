// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2025-2026 Ivan Baidakou

#include "managed_hasher.h"
#include "utils/tls.h"
#include "utils/format.hpp"

namespace syncspirit::test {

managed_hasher_t::managed_hasher_t(config_t &cfg)
    : r::actor_base_t{cfg}, index{cfg.index}, auto_reply{cfg.auto_reply}, subscribe{cfg.subscribe} {}

void managed_hasher_t::configure(r::plugin::plugin_base_t &plugin) noexcept {
    r::actor_base_t::configure(plugin);
    plugin.with_casted<r::plugin::address_maker_plugin_t>([&](auto &p) {
        p.set_identity(fmt::format("hasher-{}", index), false);
        log = utils::get_logger(fmt::format("managed-hasher-{}", index), true);
    });
    plugin.with_casted<r::plugin::registry_plugin_t>([&](auto &p) { p.register_name(identity, get_address()); });
    plugin.with_casted<r::plugin::starter_plugin_t>([&](auto &p) {
        if (subscribe) {
            p.subscribe_actor(&managed_hasher_t::on_digest);
        }
    });
}

void managed_hasher_t::set_auto_reply(bool value) noexcept { auto_reply = value; }

void managed_hasher_t::on_digest(digest_request_t &req) noexcept {
    digest_queue.emplace_back(&req);
    if (auto_reply) {
        process_requests();
    }
}

void managed_hasher_t::process_next_request() noexcept {
    static const constexpr size_t SZ = SHA256_DIGEST_LENGTH;
    if (!digest_queue.empty()) {
        auto req = digest_queue.front();
        digest_queue.pop_front();

        auto &payload = req->payload;
        auto &data = payload.data;
        unsigned char digest[SZ];
        utils::digest(data.data(), data.size(), digest);
        auto result = utils::bytes_t(digest, digest + SZ);
        LOG_DEBUG(log, "hashed block of {} bytes -> {}", data.size(), result);

        req->payload.result = std::move(result);
        redirect(req, std::exchange(req->next_route, {}));
        digested_bytes += data.size();
        ++digested_blocks;
    }
}

void managed_hasher_t::process_requests() noexcept {
    LOG_DEBUG(log, "process_requests");
    while (!digest_queue.empty()) {
        process_next_request();
    }
}

} // namespace syncspirit::test
