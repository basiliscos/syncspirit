// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Baidakou

#pragma once

#include <cstdint>
#include <rotor/actor_base.h>
#include "constants.h"
#include "fs/messages.h"
#include "model/block_info.h"
#include "model/diff/diff_assembler.h"
#include "model/diff/diffs_fwd.h"
#include "model/misc/block_iterator.h"
#include "model/misc/file_iterator.h"
#include "model/misc/postponed_files.h"
#include "model/misc/sequencer.h"
#include "utils/log.h"
#include <boost/smart_ptr/local_shared_ptr.hpp>

namespace syncspirit::net {

struct SYNCSPIRIT_API peer_context_t {
    struct SYNCSPIRIT_API stack_context_t : model::diff::diff_assember_t {
        using parent_t = model::diff::diff_assember_t;
        using allocator_t = std::pmr::polymorphic_allocator<char>;
        using actor_state_t = rotor::state_t;

        stack_context_t(peer_context_t &peer_ctx_, actor_state_t &actor_state_, bool peer_actor_available_) noexcept
            : parent_t{constants::diffs_batch}, pool(buffer.data(), buffer.size()), allocator(&pool),
              locked_blocks{allocator}, peer_ctx{peer_ctx_}, actor_state{actor_state_},
              peer_actor_available{peer_actor_available_} {}

        bool is_locked(const model::block_info_t &block) noexcept;
        void lock_block(model::block_info_t &block) noexcept;
        allocator_t &get_allocator() noexcept;
        void mark_unreachable(std::string_view name, std::string_view folder_id) noexcept;
        void push(fs::payload::io_command_t command) noexcept;
        void push(fs::payload::append_block_t command) noexcept;
        void push(fs::payload::clone_block_t command) noexcept;
        void push(utils::bytes_t data) noexcept;
        inline actor_state_t get_state() noexcept { return actor_state; }

      protected:
        friend struct peer_context_t;
        using commands_t = std::vector<fs::payload::io_command_t>;
        using locked_blocks_t = std::pmr::unordered_set<const model::block_info_t *>;

        void push_checked(fs::payload::io_command_t command);

        commands_t io_commands;
        utils::bytes_t peer_data;
        std::array<std::byte, 1024 * 128> buffer = {};
        std::pmr::monotonic_buffer_resource pool;
        allocator_t allocator;
        locked_blocks_t locked_blocks;
        peer_context_t &peer_ctx;
        actor_state_t &actor_state;
        bool peer_actor_available;
    };

    using io_queue_t = std::list<fs::payload::io_command_t>;
    using block_requests_t = std::vector<fs::payload::extendended_context_prt_t>;
    using pair_t = std::pair<model::file_info_t *, model::folder_info_t *>;
    using tx_size_ptr_t = boost::local_shared_ptr<std::uint_fast32_t>;

    struct cmd_down_self_t {};
    struct cmd_noop {};
    struct cmd_hash_t {
        utils::bytes_t data;
        std::int32_t block_index;
        hasher::payload::extendended_context_prt_t ctx;
    };
    using response_continuation_t = std::variant<cmd_hash_t, cmd_noop, cmd_down_self_t>;

    peer_context_t(model::cluster_t &cluster, model::sequencer_t &sequencer, model::device_ptr_t peer,
                   int64_t request_pool, std::uint32_t outgoing_buffer_max, std::uint_fast32_t blocks_max_requested,
                   std::uint32_t advances_per_iteration) noexcept;
    ~peer_context_t();
    void attach(spdlog::logger &log) noexcept;
    void detach(stack_context_t &) noexcept;
    void pull_next(stack_context_t &) noexcept;
    inline void inc_instance() noexcept { ++instance; }
    inline std::uint_fast32_t get_instance() noexcept { return instance; }
    inline utils::bytes_view_t get_peer_sha256() const noexcept { return peer->device_id().get_sha256(); }

    model::block_info_ptr_t release_block(std::string_view folder_id, utils::bytes_view_t hash,
                                          stack_context_t &) noexcept;

    void on_cluster_update(stack_context_t &) noexcept;
    void on(const model::diff::peer::update_folder_t &, stack_context_t &) noexcept;
    void on(const model::diff::modify::remove_files_t &, stack_context_t &) noexcept;
    void on(const model::diff::modify::block_ack_t &, stack_context_t &) noexcept;
    auto on(const model::diff::modify::mark_reachable_t &, stack_context_t &) noexcept -> pair_t;
    auto on(const model::diff::advance::advance_t &, stack_context_t &) noexcept -> pair_t;
    void on(const hasher::message::digest_t &, stack_context_t &) noexcept;
    auto on(proto::Response &message, stack_context_t &) noexcept -> response_continuation_t;
    void on(proto::Request &message, stack_context_t &) noexcept;

    void postprocess_io(fs::payload::block_request_t &, stack_context_t &) noexcept;
    void postprocess_io(fs::payload::remote_copy_t &, stack_context_t &) noexcept;
    void postprocess_io(fs::payload::append_block_t &, stack_context_t &) noexcept;
    void postprocess_io(fs::payload::finish_file_t &, stack_context_t &) noexcept;
    void postprocess_io(fs::payload::clone_block_t &, stack_context_t &) noexcept;
    void postprocess_io(fs::payload::update_meta_t &, stack_context_t &) noexcept;

    tx_size_ptr_t outgoing_buffer;
    spdlog::logger *log = nullptr;
    model::cluster_t &cluster;
    model::sequencer_t &sequencer;
    model::device_ptr_t peer;

    // constants
    std::uint_fast32_t outgoing_buffer_max;
    std::uint_fast32_t blocks_max_requested;
    std::uint_fast32_t advances_per_iteration;

    // session
    std::uint_fast32_t rx_blocks_requested{0};
    std::uint_fast32_t tx_blocks_requested{0};

    // kept
    int64_t request_pool;
    std::uint_fast32_t instance = 0;
    model::file_iterator_ptr_t file_iterator;
    model::block_iterator_ptr_t block_iterator;
    model::postponed_files_t postponed_files;
    block_requests_t block_requests;
    std::uint_fast32_t block_request_next = 0;
    io_queue_t block_write_queue;
    io_queue_t block_read_queue;

  protected:
    struct folder_sync_t;
    enum class local_difference_t { content, trivial_io, meta, unflushed, version };
    using folder_sync_ptr_t = std::unique_ptr<folder_sync_t>;
    using synchronizing_folders_t = std::unordered_map<model::folder_ptr_t, folder_sync_ptr_t>;
    using synchronizing_files_t = std::unordered_map<utils::bytes_view_t, model::file_info_t::guard_t>;

    folder_sync_t &get_sync_info(model::folder_t &folder) noexcept;
    folder_sync_t &get_sync_info(std::string_view folder_id) noexcept;

    void cancel_sync(model::file_info_t *) noexcept;
    void preprocess_block(model::file_block_t &block, const model::folder_info_t &source_folder,
                          stack_context_t &) noexcept;
    void acquire_block(const model::file_block_t &block, const model::folder_info_t &folder_info,
                       stack_context_t &) noexcept;
    void io_advance(model::advance_action_t action, model::file_info_t &peer_file, model::folder_info_t &peer_folder,
                    model::file_info_t *local_file, stack_context_t &);
    void io_clone_block(const model::file_block_t &file_block, model::folder_info_t &target_fi, stack_context_t &);
    void io_append_block(model::file_info_t &, model::folder_info_t &, uint32_t block_index, utils::bytes_t data,
                         stack_context_t &);
    void io_finish_file(model::file_info_t *, model::file_info_t &, model::folder_info_t &, model::advance_action_t,
                        stack_context_t &);
    void io_update_meta(model::file_info_t &, model::folder_info_t &, model::advance_action_t, stack_context_t &);
    auto io_make_request_block(model::file_info_t &, model::folder_info_t &, proto::Request, stack_context_t &)
        -> fs::payload::io_command_t;

    local_difference_t compare_with_local(model::file_info_t &peer_file, model::file_info_t *local_file,
                                          const model::folder_info_t &local_folder) noexcept;

    synchronizing_folders_t synchronizing_folders;
    synchronizing_files_t synchronizing_files;
    bool resumed{false};
};

} // namespace syncspirit::net