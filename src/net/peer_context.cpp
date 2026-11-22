// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Baidakou

#include "peer_context.h"
#include "model/cluster.h"
#include "model/diff/advance/advance.h"
#include "model/diff/local/synchronization_finish.h"
#include "model/diff/local/synchronization_start.h"
#include "model/misc/resolver.h"
#include "presentation/entity.h"
#include "presentation/presence.h"
#include "proto/bep_support.h"
#include "proto/proto-helpers-bep.h"
#include "proto/proto-helpers-db.h"
#include "utils/format.hpp"
#include "utils/path_view.hpp"

using namespace syncspirit;
using namespace syncspirit::net;

/* ------------------------------------------------ */

using stack_ctx_t = peer_context_t::stack_context_t;

bool stack_ctx_t::is_locked(const model::block_info_t &block) noexcept {
    return locked_blocks.count(&block) || block.is_locked();
}

void stack_ctx_t::lock_block(model::block_info_t &block) noexcept {
    block.lock();
    locked_blocks.insert(&block);
}
auto stack_ctx_t::get_allocator() noexcept -> allocator_t & { return allocator; }

void stack_ctx_t::push_checked(fs::payload::io_command_t command) {
    if (get_actor_state() == rotor::state_t::OPERATIONAL) {
        auto requests_left = peer_ctx.cluster.get_write_requests();
        if (requests_left) {
            io_commands.emplace_back(std::move(command));
            peer_ctx.cluster.modify_write_requests(-1);
        } else {
            peer_ctx.block_write_queue.emplace_back(std::move(command));
        }
    }
}

void stack_ctx_t::push(fs::payload::io_command_t command) noexcept { io_commands.push_back(std::move(command)); }
void stack_ctx_t::push(fs::payload::append_block_t command) noexcept { push_checked(std::move(command)); }
void stack_ctx_t::push(fs::payload::clone_block_t command) noexcept { push_checked(std::move(command)); }

void stack_ctx_t::push(utils::bytes_t data) noexcept {
    if (peer_data.empty()) {
        peer_data = std::move(data);
    } else {
        peer_data.reserve(peer_data.size() + data.size());
        auto out = std::back_insert_iterator(peer_data);
        std::copy(data.begin(), data.end(), out);
    }
}

/* ------------------------------------------------ */

struct block_ack_context_t final : fs::payload::extendended_context_t {
    block_ack_context_t(model::block_info_t *block_, model::file_info_t &target_file_,
                        model::folder_info_t &target_folder_, std::uint32_t block_index_)
        : block{block_}, target_file(&target_file_), target_folder(&target_folder_),
          folder(target_folder_.get_folder()), block_index{block_index_} {}

    model::block_info_ptr_t block;
    model::file_info_ptr_t target_file;
    model::folder_info_ptr_t target_folder;
    model::folder_ptr_t folder;
    std::uint32_t block_index;
};

/* ------------------------------------------------ */

struct file_context_t final : fs::payload::extendended_context_t {
    file_context_t(model::file_info_t &peer_file_, model::folder_info_t &peer_folder_, model::advance_action_t action_)
        : peer_file(&peer_file_), peer_folder(&peer_folder_), action{action_} {}

    model::file_info_ptr_t peer_file;
    model::folder_info_ptr_t peer_folder;
    model::advance_action_t action;
};

/* ------------------------------------------------ */

struct peer_context_t::folder_sync_t {
    using block_guard_t = model::rc_guard_t<model::block_info_t>;
    using blocks_t = std::unordered_map<utils::bytes_view_t, block_guard_t>;
    folder_sync_t(model::folder_t &folder_) noexcept : folder{&folder_}, synchronizing{false} {}

    ~folder_sync_t() { assert(!folder); }

    void release(stack_context_t &stack) noexcept {
        if (blocks.size() && folder && !folder->is_suspended()) {
            if (synchronizing) {
                stack.push_back(new model::diff::local::synchronization_finish_t(folder->get_id()));
            }
            for (auto &[_, guard] : blocks) {
                if (guard.ptr->is_locked()) {
                    guard.ptr->unlock();
                }
            }
        }
    }

    void reset() noexcept { folder.reset(); }

    void start_fetching(model::block_info_t *block, stack_context_t &context) noexcept {
        if (blocks.empty() && !synchronizing) {
            start_sync(context);
        }
        auto it = blocks.find(block->get_hash());
        if (it == blocks.end()) {
            blocks.emplace(block->get_hash(), block);
        } else {
            it->second.inc();
        }
    }

    model::block_info_ptr_t finish_fetching(utils::bytes_view_t hash, stack_context_t &context) noexcept {
        auto it = blocks.find(hash);
        auto &guard = it->second;
        auto block = model::block_info_ptr_t(guard.ptr);
        if (guard.dec() == 0) {
            blocks.erase(it);
        }
        if (blocks.size() == 0 && synchronizing) {
            finish_sync(context);
        }
        return block;
    }

    void start_sync(stack_context_t &context) noexcept {
        context.push_back(new model::diff::local::synchronization_start_t(folder->get_id()));
        synchronizing = true;
    }
    void finish_sync(stack_context_t &context) noexcept {
        context.push_back(new model::diff::local::synchronization_finish_t(folder->get_id()));
        synchronizing = false;
    }

  private:
    model::folder_ptr_t folder;
    blocks_t blocks;
    bool synchronizing = false;
};

/* ------------------------------------------------ */

struct peer_request_context_t final : fs::payload::extendended_context_t {
    peer_request_context_t(proto::Request request_, std::int64_t sequence_, std::int32_t block_index_) noexcept
        : request{std::move(request_)}, sequence{sequence_}, block_index{block_index_} {}

    proto::Request request;
    std::int64_t sequence;
    std::int32_t block_index;
};

/* ------------------------------------------------ */

peer_context_t::peer_context_t(model::cluster_t &cluster_, model::sequencer_t &sequencer_,
                               utils::bytes_view_t peer_sha256_, int64_t request_pool_,
                               std::uint32_t outgoing_buffer_max_, std::uint_fast32_t blocks_max_requested_,
                               std::uint32_t advances_per_iteration_) noexcept
    : cluster{cluster_}, sequencer{sequencer_}, peer_sha256{peer_sha256_}, request_pool{request_pool_},
      outgoing_buffer_max{outgoing_buffer_max_}, blocks_max_requested{blocks_max_requested_},
      advances_per_iteration{advances_per_iteration_} {
    block_requests.resize(blocks_max_requested);
    outgoing_buffer.reset(new std::uint_fast32_t(0));
}

peer_context_t::~peer_context_t() {}

void peer_context_t::attach(spdlog::logger &log_) noexcept {
    log = &log_;
    rx_blocks_requested = 0;
    tx_blocks_requested = 0;
    *outgoing_buffer = 0;
}

void peer_context_t::detach() noexcept {
    LOG_TRACE(log, "detach, blocks_requested = {}", rx_blocks_requested);
    postponed_files.clear();
}

void peer_context_t::pull_next(stack_context_t &context) noexcept {
    using A = model::advance_action_t;
    if (!file_iterator) {
        return;
    }
    LOG_TRACE(log, "pull_next (pull_signal_t), blocks requested = {}, request pool = {}, cluster write reqs = {}",
              rx_blocks_requested, request_pool, cluster.get_write_requests());
    auto advances = std::uint_fast32_t{0};
    auto can_pull_more = [&]() -> bool {
        bool ignore = (rx_blocks_requested >= blocks_max_requested || request_pool < 0) // rx buff is going to be full
#if 0
                      || (state != r::state_t::OPERATIONAL)
#endif
                      || !cluster.get_write_requests() || advances > advances_per_iteration;
        return !ignore;
    };
OUTER:
    while (can_pull_more()) {
        if (block_iterator) {
            auto file = block_iterator->get_source();
            if (*block_iterator) {
                auto file_block = block_iterator->next();
                auto fi = &block_iterator->get_source_folder();
                auto block = const_cast<model::block_info_t *>(file_block.block());
                if (!context.is_locked(*block)) {
                    preprocess_block(file_block, *fi, context);
                } else {
                    postponed_files.postpone(block, file_block.file());
                }
                continue;
            } else {
                block_iterator.reset();
            }
            continue;
        }
        if (!block_iterator) {
            auto file = postponed_files.get_ready();
            if (file) {
                auto folder_uuid = file->get_folder_uuid();
                auto fi = (model::folder_info_t *)(nullptr);
                for (auto fit : cluster.get_folders()) {
                    fi = fit.item->get_folder_infos().by_uuid(folder_uuid).get();
                    if (fi) {
                        break;
                    }
                }
                if (fi) {
                    auto bi = model::block_iterator_ptr_t();
                    bi = new model::blocks_iterator_t(*file, *fi);
                    if (*bi) {
                        block_iterator = bi;
                        goto OUTER;
                    }
                }
            }
        }
        if (auto [file, peer_folder, local_file, action] = file_iterator->next(); action != A::ignore) {
            auto in_sync = synchronizing_files.count(file->get_full_id());
            if (in_sync) {
                continue;
            }
            auto augmentation = file->get_augmentation();
            auto presence = static_cast<presentation::presence_t *>(augmentation.get());
            if (!presence->is_unique()) {
                LOG_WARN(log, "file '{}' is not unique in folder '{}', skipping", file->get_name()->get_full_name(),
                         peer_folder->get_folder()->get_label());
                continue;
            }
            auto local_folder = peer_folder->get_folder()->get_folder_infos().by_device(*cluster.get_device());
            auto ld = compare_with_local(*file, local_file, *local_folder);
            if (ld == local_difference_t::content) {
                auto bi = model::block_iterator_ptr_t();
                bi = new model::blocks_iterator_t(*file, *peer_folder);
                if (*bi) {
                    block_iterator = bi;
                    auto guard = file->guard(*peer_folder);
                    synchronizing_files[file->get_full_id()] = std::move(guard);
                }
            } else if (ld == local_difference_t::trivial_io) {
                io_advance(action, *file, *peer_folder, local_file, context);
                ++advances;
            } else if (ld == local_difference_t::unflushed) {
                LOG_DEBUG(log, "finalizing unfinished file '{}'", file->get_name()->get_full_name());
                synchronizing_files.emplace(file->get_full_id(), file->guard(*peer_folder));
                io_finish_file(local_file, *file, *peer_folder, action, context);
                ++advances;
            } else if (ld == local_difference_t::meta) {
                LOG_DEBUG(log, "file '{}' (folder '{}'), need metadata update", file->get_name()->get_full_name(),
                          peer_folder->get_folder()->get_label());
                synchronizing_files.emplace(file->get_full_id(), file->guard(*peer_folder));
                io_update_meta(*file, *peer_folder, action, context);
                ++advances;
            } else if (ld == local_difference_t::version) {
                using namespace model::diff;
                LOG_DEBUG(log, "file '{}' (folder '{}'), need version update", file->get_name()->get_full_name(),
                          peer_folder->get_folder()->get_label());
                auto &allocator = context.get_allocator();
                auto diff = advance::advance_t::create(action, *file, *peer_folder, sequencer, allocator);
                context.push_back(diff.get());
                ++advances;
            }
            continue;
        }
        break;
    }
}

void peer_context_t::preprocess_block(model::file_block_t &file_block, const model::folder_info_t &source_folder,
                                      stack_context_t &ctx) noexcept {
    using namespace model::diff;

    auto file = file_block.file();
    auto block = const_cast<model::block_info_t *>(file_block.block());
    acquire_block(file_block, source_folder, ctx);

    auto hash = block->get_hash();
    auto last_index = file->iterate_blocks(0).get_total() - 1;
    if (file_block.is_locally_available()) {
        auto &folder_infos = source_folder.get_folder()->get_folder_infos();
        auto target_fi = folder_infos.by_uuid(file->get_folder_uuid());
        io_clone_block(file_block, *target_fi, ctx);
    } else {
        ctx.lock_block(*block);
        auto request_id = block_request_next;
        for (std::uint_fast32_t i = 0; i < blocks_max_requested; ++i) {
            if (!block_requests[request_id]) {
                if (request_id + 1 >= blocks_max_requested) {
                    block_request_next = 0;
                } else {
                    block_request_next = request_id + 1;
                }
                break;
            } else {
                ++request_id;
                if (request_id >= blocks_max_requested) {
                    request_id = 0;
                }
            }
        }
        assert(block_request_next < blocks_max_requested);
        assert(!block_requests[request_id]);

        auto sz = block->get_size();

        LOG_TRACE(log, "requesting block '{}', file '{}', index = {} of {} ({} bytes), pool sz = {}, req.id = {}", hash,
                  *file, file_block.block_index(), last_index, sz, request_pool, request_id);

        proto::Request req;
        proto::set_id(req, static_cast<std::int32_t>(request_id));
        proto::set_folder(req, source_folder.get_folder()->get_id());
        proto::set_name(req, file->get_name()->get_full_name());
        proto::set_offset(req, static_cast<std::int32_t>(file_block.get_offset()));
        proto::set_size(req, static_cast<std::int32_t>(block->get_size()));
        proto::set_hash(req, block->get_hash());

        auto compression = cluster.get_devices().by_sha256(peer_sha256)->get_compression();
        auto bytes = proto::serialize(req, compression);
        ctx.push(std::move(bytes));
        auto context = fs::payload::extendended_context_prt_t{};
        context.reset(new peer_request_context_t(std::move(req), file->get_sequence(), file_block.block_index()));
        block_requests[request_id] = std::move(context);
        ++rx_blocks_requested;
        request_pool -= (int64_t)sz;
    }
}

void peer_context_t::io_advance(model::advance_action_t action, model::file_info_t &peer_file,
                                model::folder_info_t &peer_folder, model::file_info_t *local_file,
                                stack_context_t &ctx) {
    using namespace model::diff::advance;
    LOG_TRACE(log, "going to advance (action: {}) on file '{}'", static_cast<int>(action), peer_file);
    assert((action == model::advance_action_t::remote_copy) || (action == model::advance_action_t::resolve_remote_win));

    auto &allocator = ctx.get_allocator();
    auto conflict_path = utils::make_empty_view(allocator);
    if (action == model::advance_action_t::resolve_remote_win) {
        conflict_path = peer_folder.get_folder()->get_path() / local_file->make_conflicting_name(allocator);
    }
    auto path = peer_file.get_path(peer_folder, allocator);
    auto type = model::file_info_t::as_type(peer_file.get_type());
    auto size = peer_file.get_size();
    auto modified = peer_file.get_modification().seconds;
    auto target = std::string(peer_file.get_link_target());
    auto deleted = peer_file.is_deleted();
    auto perms = peer_file.get_permissions();
    if (peer_folder.get_folder()->are_permissions_ignored()) {
        perms.absent = true;
    }

    auto context = fs::payload::extendended_context_prt_t{};
    context.reset(new file_context_t(peer_file, peer_folder, action));
    auto folder_id = std::string(peer_folder.get_folder()->get_id());
    auto payload = fs::payload::remote_copy_t(std::move(context), std::move(folder_id), path.detach(),
                                              conflict_path.detach(), type, size, perms, modified, target, deleted);
    ctx.push(std::move(payload));
}

void peer_context_t::io_clone_block(const model::file_block_t &file_block, model::folder_info_t &target_fi,
                                    stack_context_t &ctx) {
    auto src = (const model::file_info_t *)(nullptr);
    auto target = const_cast<model::file_info_t *>(file_block.file());
    auto block = const_cast<model::block_info_t *>(file_block.block());
    auto it = block->iterate_blocks();
    auto src_block_index = std::uint32_t(0);
    auto src_fi = (const model::folder_info_t *)(nullptr);
    auto target_block_index = file_block.block_index();
    while (auto b = it.next()) {
        if (b->is_locally_available()) {
            src_block_index = b->block_index();
            src = b->file();
            auto folder_uuid = src->get_folder_uuid();
            for (auto &folder_it : cluster.get_folders()) {
                if (auto fi = folder_it.item->get_folder_infos().by_uuid(folder_uuid)) {
                    src_fi = fi.get();
                    break;
                }
            }
            if (src_fi) {
                break;
            }
        }
    }
    assert(src_fi);

    auto &allocator = ctx.get_allocator();
    auto source_path = src->get_path(*src_fi, allocator);
    auto source_offset = src->get_block_offset(src_block_index);
    auto target_path = target->get_path(target_fi, allocator);
    auto target_offset = target->get_block_offset(target_block_index);
    auto target_sz = target->get_size();
    auto block_sz = src->iterate_blocks(src_block_index).next()->get_size();
    auto context = fs::payload::extendended_context_prt_t{};
    context.reset(new block_ack_context_t(block, *target, target_fi, target_block_index));
    auto folder_id = std::string(target_fi.get_folder()->get_id());
    LOG_TRACE(log, "cloning locally available block '{}', {} (#{}) -> {}(#{})", block->get_hash(),
              src->get_name()->get_full_name(), src_block_index, target->get_name()->get_full_name(),
              target_block_index);
    auto payload = fs::payload::clone_block_t(std::move(context), std::move(folder_id), target_path.detach(),
                                              target_offset, target_sz, source_path.detach(), source_offset, block_sz);
    ctx.push(std::move(payload));
}

void peer_context_t::io_finish_file(model::file_info_t *local_file, model::file_info_t &peer_file,
                                    model::folder_info_t &peer_folder, model::advance_action_t action,
                                    stack_context_t &ctx) {
    assert((action == model::advance_action_t::remote_copy) || (action == model::advance_action_t::resolve_remote_win));
    auto &allocator = ctx.get_allocator();
    auto path = peer_file.get_path(peer_folder, allocator);
    auto conflict_path = utils::make_empty_view(allocator);
    auto file_size = peer_file.get_size();
    auto modified_s = peer_file.get_modification().seconds;
    if (action == model::advance_action_t::resolve_remote_win) {
        assert(local_file);
        conflict_path = peer_folder.get_folder()->get_path() / local_file->make_conflicting_name(allocator);
    }
    auto perms = peer_file.get_permissions();
    if (peer_folder.get_folder()->are_permissions_ignored()) {
        perms.absent = true;
    }

    auto context = fs::payload::extendended_context_prt_t{};
    context.reset(new file_context_t(peer_file, peer_folder, action));
    auto folder_id = std::string(peer_folder.get_folder()->get_id());
    auto payload = fs::payload::finish_file_t(std::move(context), std::move(folder_id), path.detach(),
                                              conflict_path.detach(), file_size, modified_s, perms);
    ctx.push(std::move(payload));
}

void peer_context_t::io_update_meta(model::file_info_t &peer_file, model::folder_info_t &peer_folder,
                                    model::advance_action_t action, stack_context_t &ctx) {
    auto &allocator = ctx.get_allocator();
    auto path = peer_file.get_path(peer_folder, allocator);
    auto context = fs::payload::extendended_context_prt_t{};
    context.reset(new file_context_t(peer_file, peer_folder, action));
    auto folder_id = std::string(peer_folder.get_folder()->get_id());
    auto perms = peer_file.get_permissions();
    if (peer_folder.get_folder()->are_permissions_ignored()) {
        perms.absent = true;
    }
    auto payload = fs::payload::update_meta_t(std::move(context), std::move(folder_id), path.detach(),
                                              peer_file.get_modification(), perms);
    ctx.push(std::move(payload));
}

auto peer_context_t::get_sync_info(model::folder_t &folder) noexcept -> folder_sync_t & {
    auto it = synchronizing_folders.find(&folder);
    if (it == synchronizing_folders.end()) {
        auto folder_sync = std::make_unique<folder_sync_t>(folder);
        auto pair = synchronizing_folders.emplace(std::piecewise_construct, std::forward_as_tuple(&folder),
                                                  std::forward_as_tuple(std::move(folder_sync)));
        return *pair.first->second;
    }
    return *it->second;
}

auto peer_context_t::get_sync_info(std::string_view folder_id) noexcept -> folder_sync_t & {
    auto predicate = [folder_id](const auto &it) -> bool { return it.first->get_id() == folder_id; };
    auto it = std::find_if(synchronizing_folders.begin(), synchronizing_folders.end(), predicate);
    assert(it != synchronizing_folders.end());
    return *it->second;
}

void peer_context_t::acquire_block(const model::file_block_t &file_block, const model::folder_info_t &folder_info,
                                   stack_context_t &context) noexcept {
    auto block = const_cast<model::block_info_t *>(file_block.block());
    auto folder = folder_info.get_folder();
    LOG_TRACE(log, "acquire block '{}', {}", block->get_hash(), (const void *)block);
    get_sync_info(*folder).start_fetching(const_cast<model::block_info_t *>(block), context);
}

auto peer_context_t::compare_with_local(model::file_info_t &peer_file, model::file_info_t *local_file,
                                        const model::folder_info_t &local_folder) noexcept -> local_difference_t {
    using LD = local_difference_t;
    auto compare_meta = [&](model::file_info_t &peer_file, model::file_info_t &local_file) -> local_difference_t {
        using O = utils::metadata_comparator_t::ordening_t;
        if (peer_file.is_deleted() && !local_file.is_deleted()) {
            return LD::trivial_io;
        }
        auto &local_ts = local_file.get_modification();
        auto &peer_ts = peer_file.get_modification();
        auto &comparator = local_folder.get_metadata_comparator();
        auto ordering = comparator.compare(local_ts, peer_ts);
        if (ordering != O::equivalent) {
            return LD::meta;
        }
        auto perms_differ = !comparator.equal(local_file.get_permissions(), peer_file.get_permissions());
        if (perms_differ) {
            return LD::meta;
        }
        return LD::version;
    };

    if (peer_file.get_block_size() == 0) {
        if (!local_file || local_file->get_block_size() != 0) {
            return LD::trivial_io;
        }
        return compare_meta(peer_file, *local_file);
    }
    if (local_file) {
        auto it_peer = peer_file.iterate_blocks(0);
        auto it_local = local_file->iterate_blocks(0);
        auto content_match = true;
        for (auto block_peer = it_peer.next(); block_peer && content_match; block_peer = it_peer.next()) {
            auto block_local = it_local.next();
            if (!block_local) {
                content_match = false;
            } else if (block_local->get_hash() != block_peer->get_hash()) {
                content_match = false;
            }
        }
        if (content_match && !it_local.next()) {
            return compare_meta(peer_file, *local_file);
        }
    }

    return peer_file.is_locally_available() ? LD::unflushed : LD::content;
}
