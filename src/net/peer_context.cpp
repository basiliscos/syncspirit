// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Baidakou

#include "peer_context.h"
#include "model/cluster.h"
#include "model/diff/advance/advance.h"
#include "model/diff/local/synchronization_finish.h"
#include "model/diff/local/synchronization_start.h"
#include "model/diff/advance/advance.h"
#include "model/diff/modify/block_ack.h"
#include "model/diff/modify/mark_reachable.h"
#include "model/diff/modify/remove_files.h"
#include "model/diff/peer/update_folder.h"
#include "model/misc/resolver.h"
#include "presentation/entity.h"
#include "presentation/presence.h"
#include "proto/bep_support.h"
#include "proto/proto-helpers-bep.h"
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

void stack_ctx_t::mark_unreachable(std::string_view name, std::string_view folder_id) noexcept {
    auto folder = peer_ctx.cluster.get_folders().by_id(folder_id);
    if (folder) {
        auto peer_folder = folder->get_folder_infos().by_device_id(peer_ctx.peer_sha256);
        if (peer_folder) {
            auto peer_file = peer_folder->get_file_infos().by_name(name);
            if (peer_file && !peer_file->is_unreachable()) {
                LOG_DEBUG(peer_ctx.log, "marking '{}' marking unreachable", peer_file);
                peer_file->mark_unreachable(true);
                push_back(new model::diff::modify::mark_reachable_t(*peer_file, *peer_folder, false));
            }
        }
    }
}

void stack_ctx_t::push_checked(fs::payload::io_command_t command) {
    if (actor_state == rotor::state_t::OPERATIONAL) {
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
        folder.reset();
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

struct block_request_context_t final : fs::payload::extendended_context_t {
    block_request_context_t(proto::Request request_) noexcept : request{std::move(request_)} {}

    proto::Request request;
};

/* ------------------------------------------------ */

void ack_block(stack_ctx_t &stack, block_ack_context_t *io_ctx, bool unlock_block) noexcept {
    using namespace model::diff;
    auto folder_id = io_ctx->folder->get_id();
    auto name = std::string(io_ctx->target_file->get_name()->get_full_name());
    auto device_id = utils::bytes_t(io_ctx->target_folder->get_device()->device_id().get_sha256());
    auto hash = utils::bytes_t(io_ctx->block->get_hash());
    auto diff = new modify::block_ack_t(std::move(name), std::string(folder_id), std::move(device_id), std::move(hash),
                                        io_ctx->block_index, unlock_block);
    stack.push_back(diff);
}

/* ------------------------------------------------ */

peer_context_t::peer_context_t(model::cluster_t &cluster_, model::sequencer_t &sequencer_,
                               utils::bytes_view_t peer_sha256_, int64_t request_pool_,
                               std::uint32_t outgoing_buffer_max_, std::uint_fast32_t blocks_max_requested_,
                               std::uint32_t advances_per_iteration_) noexcept
    : cluster{cluster_}, sequencer{sequencer_}, peer_sha256{peer_sha256_}, request_pool{request_pool_},
      outgoing_buffer_max{outgoing_buffer_max_}, blocks_max_requested{blocks_max_requested_},
      advances_per_iteration{advances_per_iteration_} {
    rx_blocks_requested = 0;
    block_requests.resize(blocks_max_requested);
    outgoing_buffer.reset(new std::uint_fast32_t(0));
}

peer_context_t::~peer_context_t() {
    if (file_iterator) {
        auto peer = cluster.get_devices().by_sha256(peer_sha256);
        if (peer) {
            peer->release_iterator(file_iterator);
            file_iterator.reset();
        }
    }
}

void peer_context_t::attach(spdlog::logger &log_) noexcept {
    log = &log_;
    tx_blocks_requested = 0;
    *outgoing_buffer = 0;
}

void peer_context_t::detach(stack_context_t &context) noexcept {
    LOG_TRACE(log, "detach, blocks_requested = {}", rx_blocks_requested);
    for (auto &[_, sync] : synchronizing_folders) {
        sync->release(context);
    }
    synchronizing_folders.clear();
    synchronizing_files.clear();
    postponed_files.clear();
    resumed = false;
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
                      || (context.get_state() != rotor::state_t::OPERATIONAL) || !cluster.get_write_requests() ||
                      advances > advances_per_iteration;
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
            auto local_folder = peer_folder->get_folder()->get_folder_infos().by_device_id(peer_sha256);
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

void peer_context_t::cancel_sync(model::file_info_t *file) noexcept {
    if (block_iterator && block_iterator->get_source() == file) {
        block_iterator.reset();
    }
    postponed_files.forget(file);
    auto id = file->get_full_id();
    if (auto it = synchronizing_files.find(id); it != synchronizing_files.end()) {
        synchronizing_files.erase(it);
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

void peer_context_t::io_append_block(model::file_info_t &peer_file, model::folder_info_t &peer_folder,
                                     uint32_t block_index, utils::bytes_t data, stack_context_t &ctx) {
    auto &allocator = ctx.get_allocator();
    auto path = peer_file.get_path(peer_folder, allocator);
    auto file_size = peer_file.get_size();
    auto block = const_cast<model::block_info_t *>(peer_file.iterate_blocks(block_index).next());
    auto offset = peer_file.get_block_offset(block_index);
    auto context = fs::payload::extendended_context_prt_t{};
    context.reset(new block_ack_context_t(block, peer_file, peer_folder, block_index));
    auto folder_id = std::string(peer_folder.get_folder()->get_id());
    auto payload = fs::payload::append_block_t(std::move(context), std::move(folder_id), path.detach(), std::move(data),
                                               offset, file_size);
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

auto peer_context_t::io_make_request_block(model::file_info_t &source, model::folder_info_t &source_fi,
                                           proto::Request req, stack_context_t &ctx) -> fs::payload::io_command_t {
    auto path = source.get_path(source_fi, ctx.get_allocator());
    auto offset = proto::get_offset(req);
    auto block_size = proto::get_size(req);
    auto context = fs::payload::extendended_context_prt_t{};
    context.reset(new block_request_context_t(std::move(req)));
    auto payload = fs::payload::block_request_t(std::move(context), path.detach(), offset, block_size);
    return payload;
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

void peer_context_t::on_cluster_update(stack_context_t &stack_ctx) noexcept {
    if (!file_iterator) {
        auto peer = cluster.get_devices().by_sha256(peer_sha256);
        file_iterator = peer->create_iterator(cluster);
    } else if (rx_blocks_requested && !resumed) {
        using resumed_files_t = std::pmr::unordered_set<model::file_info_t *>;
        auto previously_requested = rx_blocks_requested;
        resumed = true;
        std::uint_fast32_t rerequested_blocks = 0;
        auto compression = cluster.get_devices().by_sha256(peer_sha256)->get_compression();
        auto resumed_files = resumed_files_t(stack_ctx.get_allocator());
        for (std::size_t i = 0; i < block_requests.size(); ++i) {
            auto req = block_requests[i];
            auto ctx = static_cast<peer_request_context_t *>(req.get());
            if (ctx) {
                auto folder_id = proto::get_folder(ctx->request);
                auto folder = cluster.get_folders().by_id(folder_id);
                bool enqueued = false;
                bool reset = false;
                if (folder) {
                    auto peer_folder = folder->get_folder_infos().by_device_id(peer_sha256);
                    if (peer_folder) {
                        auto file_name = proto::get_name(ctx->request);
                        auto peer_file = peer_folder->get_file_infos().by_name(file_name);
                        if (peer_file) {
                            bool has_been_locked = resumed_files.count(peer_file.get());
                            bool try_lock = false;
                            if (!peer_file->is_synchronizing() || has_been_locked) {
                                auto local_folder = folder->get_folder_infos().by_device(*cluster.get_device());
                                auto local_files = local_folder->get_file_infos();
                                auto local_file = local_files.by_name(file_name).get();
                                auto action = resolve(*peer_file, local_file, *local_folder);
                                if (action != model::advance_action_t::ignore) {
                                    auto ld = compare_with_local(*peer_file, local_file, *local_folder);
                                    if (ld == local_difference_t::content) {
                                        auto block_info = peer_file->iterate_blocks(ctx->block_index).next();
                                        if (block_info) {
                                            if (!stack_ctx.is_locked(*block_info)) {
                                                auto it = block_info->iterate_blocks(0);
                                                for (auto file_block = it.next(); file_block;) {
                                                    if (file_block->file() == peer_file) {
                                                        auto bi = const_cast<model::block_info_t *>(block_info);
                                                        stack_ctx.lock_block(*bi);
                                                        acquire_block(*file_block, *peer_folder, stack_ctx);
                                                        auto bytes = proto::serialize(ctx->request, compression);
                                                        stack_ctx.push(std::move(bytes));
                                                        try_lock = enqueued = true;
                                                        ++rerequested_blocks;
                                                        break;
                                                    }
                                                }
                                            }
                                        }
                                    } else if (ld == local_difference_t::unflushed && !has_been_locked) {
                                        LOG_DEBUG(log, "finalizing/resuming unfinished file '{}'", file_name);
                                        io_finish_file(local_file, *peer_file, *peer_folder, action, stack_ctx);
                                        try_lock = true;
                                    }
                                }
                            }
                            if (try_lock && !has_been_locked) {
                                resumed_files.insert(peer_file.get());
                                auto guard = peer_file->guard(*peer_folder);
                                synchronizing_files[peer_file->get_full_id()] = std::move(guard);
                            }
                        }
                    }
                }
                if (!enqueued) {
                    --rx_blocks_requested;
                    request_pool += proto::get_size(ctx->request);
                    req.reset();
                }
            }
        }
        LOG_DEBUG(log, "redo {} and discarded {} block requests, requests", rerequested_blocks,
                  previously_requested - rerequested_blocks);
    }
}

void peer_context_t::on(const model::diff::peer::update_folder_t &diff, stack_context_t &) noexcept {
    auto folder = cluster.get_folders().by_id(diff.folder_id);
    auto &files_map = folder->get_folder_infos().by_device_id(peer_sha256)->get_file_infos();
    for (auto &f : diff.files) {
        auto file = files_map.by_name(proto::get_name(f));
        cancel_sync(file.get());
    }
}

void peer_context_t::on(const model::diff::modify::remove_files_t &diff, stack_context_t &) noexcept {
    auto requesting_file = block_iterator ? block_iterator->get_source() : nullptr;
    for (auto &key : diff.keys) {
        auto full_id = utils::bytes_view_t(key).subspan(1);
        if (requesting_file) {
            if (requesting_file->get_full_id() == full_id) {
                block_iterator.reset();
                requesting_file = nullptr;
            }
        }
        if (auto it = synchronizing_files.find(full_id); it != synchronizing_files.end()) {
            it->second.forget(); // don't care about unlocking as the file is removed anyway
            synchronizing_files.erase(it);
        }
    }
}

void peer_context_t::on(const model::diff::modify::block_ack_t &diff, stack_context_t &stack) noexcept {
    auto folder = cluster.get_folders().by_id(diff.folder_id);
    if (folder) {
        auto &folder_infos = folder->get_folder_infos();
        auto folder_info = folder_infos.by_device_id(diff.device_id);
        if (folder_info) {
            auto file = folder_info->get_file_infos().by_name(diff.file_name);
            if (file) {
                if (file->is_locally_available()) {
                    auto local_fi = folder_infos.by_device(*cluster.get_device());
                    if (local_fi) {
                        auto it = synchronizing_files.find(file->get_full_id());
                        if (it != synchronizing_files.end()) {
                            auto &guard = it->second;
                            if (!guard.finished) {
                                guard.finished = true;
                                auto local_file = local_fi->get_file_infos().by_name(diff.file_name);
                                auto action = resolve(*file, local_file.get(), *local_fi);
                                if (action != model::advance_action_t::ignore) {
                                    LOG_TRACE(log, "on_block_update, finalizing '{}'", *file);
                                    io_finish_file(local_file.get(), *file, *folder_info, action, stack);
                                } else {
                                    LOG_DEBUG(log, "on_block_update, already have actual '{}', noop", *file);
                                }
                            }
                        }
                    }
                }
            }
        }
    }
    auto block = release_block(diff.folder_id, diff.block_hash, stack);
    if (diff.unlock_block) {
        block->unlock();
    }
}

auto peer_context_t::on(const model::diff::modify::mark_reachable_t &diff, stack_context_t &stack) noexcept -> pair_t {
    auto &folder_id = diff.folder_id;
    auto &file_name = diff.file_name;
    auto folder = cluster.get_folders().by_id(folder_id);
    auto &folder_infos = folder->get_folder_infos();
    auto folder_info = folder_infos.by_device_id(diff.device_id);
    auto file = folder_info->get_file_infos().by_name(file_name).get();
    if (diff.device_id == peer_sha256) {
        cancel_sync(file);
    }
    return {file, folder_info.get()};
}

auto peer_context_t::on(const model::diff::advance::advance_t &diff, stack_context_t &stack) noexcept -> pair_t {
    auto folder = cluster.get_folders().by_id(diff.folder_id);
    if (folder && !folder->is_suspended()) {
        auto &folder_infos = folder->get_folder_infos();
        auto &self = *cluster.get_device();
        auto local_folder = folder_infos.by_device(self);
        auto peer_folder = folder_infos.by_device_id(diff.peer_id);
        auto local_file = model::file_info_ptr_t();
        if (peer_folder) {
            auto name = proto::get_name(diff.proto_source);
            auto file = peer_folder->get_file_infos().by_name(name);
            if (file) {
                if (diff.peer_id == peer_sha256) {
                    local_file = local_folder->get_file_infos().by_name(name);
                    if (file->is_file() && file->iterate_blocks().get_total()) {
                        cancel_sync(file.get());
                    }
                }
            }
        }
        if (diff.peer_id == self.device_id().get_sha256()) {
            auto name = proto::get_name(diff.proto_local);
            local_file = local_folder->get_file_infos().by_name(name);
            assert(local_file);
        }
        return {local_file.get(), local_folder.get()};
    }
    return {};
}

auto peer_context_t::on(proto::Response &message, stack_context_t &stack_ctx) noexcept -> response_continuation_t {
    --rx_blocks_requested;

    auto request_id = proto::get_id(message);
    if (request_id > static_cast<std::int32_t>(block_requests.size()) || request_id < 0) {
        LOG_WARN(log, "responce id = {} is incorrect, shut self down", request_id);
        return cmd_down_self_t{};
    }
    auto request_context = std::move(block_requests[request_id]);
    if (!request_context) {
        LOG_WARN(log, "there was no request for responce id = {}, shut self down", request_id);
        return cmd_down_self_t{};
    }
    auto peer_context = static_cast<peer_request_context_t *>(request_context.get());
    block_request_next = request_id;

    auto block_hash = proto::get_hash(peer_context->request);
    auto folder_id = proto::get_folder(peer_context->request);
    auto file_name = proto::get_name(peer_context->request);
    auto folder = cluster.get_folders().by_id(folder_id);
    auto peer_folder = model::folder_info_ptr_t();
    auto file = model::file_info_ptr_t();
    auto block = (const model::block_info_t *)(nullptr);
    auto file_block = (const model::file_block_t *)(nullptr);

    if (folder && !folder->is_suspended()) {
        peer_folder = folder->get_folder_infos().by_device_id(peer_sha256);
    }
    if (peer_folder) {
        auto f = peer_folder->get_file_infos().by_name(file_name);
        if (f->get_sequence() == peer_context->sequence) {
            file = std::move(f);
        }
    }
    if (file) {
        auto b = file->iterate_blocks(peer_context->block_index).next();
        auto it = b->iterate_blocks();
        while (auto fb = it.next()) {
            if (fb->file() == file) {
                file_block = fb;
                block = b;
                break;
            }
        }
    }
    if (!file_block) {
        file = {};
    }

    bool try_next = true;
    bool do_release_block = false;
    auto data = utils::bytes_t();
    if (stack_ctx.get_state() != rotor::state_t::OPERATIONAL) {
        do_release_block = true;
        try_next = false;
        LOG_DEBUG(log, "on_block, file = '{}',  non-operational ignoring", file_name);
    } else if (!file) {
        LOG_DEBUG(log, "on_block, file '{}' is not longer available in '{}'", file_name, folder_id);
        do_release_block = true;
    } else {
        auto code = proto::get_code(message);
        auto code_int = (int)code;
        if (code_int) {
            do_release_block = true;
            if (!file->is_unreachable()) {
                LOG_WARN(log, "can't receive block from file '{}': {}", *file, code_int);
                stack_ctx.mark_unreachable(file_name, folder_id);
                cancel_sync(file.get());
            }
        } else {
            data = std::move(proto::extract_data(message));
        }
    }
    if (try_next) {
        pull_next(stack_ctx);
    }
    if (do_release_block) {
        release_block(folder_id, block_hash, stack_ctx);
    }
    if (!data.empty()) {
        request_pool += block->get_size();
        auto block_index = static_cast<std::int32_t>(file_block->block_index());
        return cmd_hash_t{std::move(data), block_index, std::move(request_context)};
    } else {
        return cmd_noop{};
    }
}

void peer_context_t::on(proto::Request &req, stack_context_t &stack_ctx) noexcept {
    proto::Response res;
    auto code = proto::ErrorCode::NO_BEP_ERROR;
    auto forward = true;

    auto folder_id = proto::get_folder(req);
    auto folder = cluster.get_folders().by_id(folder_id);
    auto local_folder = model::folder_info_ptr_t();
    auto local_file = model::file_info_ptr_t();
    if (!folder) {
        code = proto::ErrorCode::NO_SUCH_FILE;
    } else {
        auto &folder_infos = folder->get_folder_infos();
        if (folder->is_suspended()) {
            LOG_WARN(log, "folder '{}' is suspended for requests", folder->get_label());
            code = proto::ErrorCode::GENERIC;
        } else {
            auto peer_folder = folder_infos.by_device_id(peer_sha256);
            if (!peer_folder) {
                code = proto::ErrorCode::NO_SUCH_FILE;
            } else {
                local_folder = folder_infos.by_device(*cluster.get_device());
                auto name = proto::get_name(req);
                local_file = local_folder->get_file_infos().by_name(name);
                if (!local_file) {
                    code = proto::ErrorCode::NO_SUCH_FILE;
                } else {
                    if (!local_file->is_file()) {
                        LOG_WARN(log, "attempt to request non-regular file: {}", *local_file);
                        code = proto::ErrorCode::GENERIC;
                    } else {
                        if (tx_blocks_requested > blocks_max_requested * constants::tx_blocks_max_factor) {
                            LOG_DEBUG(log, "peer requesting too many blocks ({}), enqueuing...", tx_blocks_requested);
                            forward = false;
                        }
                    }
                }
            }
        }
    }

    if (code != proto::ErrorCode::NO_BEP_ERROR) {
        if (stack_ctx.peer_actor_available) {
            auto compression = cluster.get_devices().by_sha256(peer_sha256)->get_compression();
            proto::set_id(res, proto::get_id(req));
            proto::set_code(res, code);
            auto data = proto::serialize(res, compression);
            stack_ctx.push(std::move(data));
        }
    } else {
        auto io_command = io_make_request_block(*local_file, *local_folder, std::move(req), stack_ctx);
        if (forward) {
            ++tx_blocks_requested;
            stack_ctx.push(std::move(io_command));
        } else {
            block_read_queue.emplace_back(std::move(io_command));
        }
    }
}

void peer_context_t::on(const hasher::message::digest_t &res, stack_context_t &stack_ctx) noexcept {
    auto peer_context = static_cast<peer_request_context_t *>(res.payload.context.get());

    auto block_hash = proto::get_hash(peer_context->request);
    auto folder_id = proto::get_folder(peer_context->request);
    auto file_name = proto::get_name(peer_context->request);
    auto folder = cluster.get_folders().by_id(folder_id);
    auto peer_folder = model::folder_info_ptr_t();
    auto file = model::file_info_ptr_t();
    auto block = (const model::block_info_t *)(nullptr);
    auto file_block = (const model::file_block_t *)(nullptr);

    if (folder && !folder->is_suspended()) {
        peer_folder = folder->get_folder_infos().by_device_id(peer_sha256);
    }
    if (peer_folder) {
        auto f = peer_folder->get_file_infos().by_name(file_name);
        if (f->get_sequence() == peer_context->sequence) {
            file = std::move(f);
        }
    }
    if (file) {
        auto b = file->iterate_blocks(peer_context->block_index).next();
        auto it = b->iterate_blocks();
        while (auto fb = it.next()) {
            if (fb->file() == file) {
                file_block = fb;
                block = b;
                break;
            }
        }
    }
    if (!file_block) {
        file = {};
    }
    bool do_release_block = false;
    bool try_next = false;
    auto &result = res.payload.result;
    if (stack_ctx.get_state() != rotor::state_t::OPERATIONAL) {
        LOG_DEBUG(log, "on_validation, non-operational, ingoring block from '{}'", file_name);
        do_release_block = true;
    } else if (!file) {
        LOG_DEBUG(log, "on_validation, file '{}' is not longer available in '{}'", file_name, folder_id);
        do_release_block = true;
    } else if (!stack_ctx.peer_actor_available) {
        LOG_DEBUG(log, "on_validation, file: '{}', peer is no longer available", file_name);
        do_release_block = true;
    } else {
        if (result.has_error() || result.assume_value() != block->get_hash()) {
            if (!file->is_unreachable()) {
                if (result.has_error()) {
                    LOG_WARN(log, "hashing error of '{}' : {}", *file, result.error());
                } else {
                    LOG_WARN(log, "digest mismatch for file '{}', expected '{}', got '{}'", *file, block->get_hash(),
                             result.assume_value());
                }
                stack_ctx.mark_unreachable(file_name, folder_id);
            }
            do_release_block = true;
            try_next = true;
        } else {
            auto &data = res.payload.data;
            auto index = file_block->block_index();
            auto already_have = file_block->is_locally_available();
            LOG_TRACE(log, "{}, got block {}, already have: {}, write requests left = {}", *file, index,
                      already_have ? "y" : "n", cluster.get_write_requests());
            if (already_have) {
                try_next = true;
                do_release_block = true;
            } else {
                io_append_block(*file, *peer_folder, index, std::move(data), stack_ctx);
            }
        }
    }
    if (do_release_block) {
        release_block(folder_id, block_hash, stack_ctx);
        if (file) {
            cancel_sync(file.get());
        }
    }
    if (try_next) {
        pull_next(stack_ctx);
    }
}

void peer_context_t::postprocess_io(fs::payload::block_request_t &res, stack_context_t &ctx) noexcept {
    --tx_blocks_requested;
    if (!ctx.peer_actor_available) {
        return;
    }

    auto io_ctx = static_cast<block_request_context_t *>(res.context.get());
    proto::Response reply;
    proto::set_id(reply, proto::get_id(io_ctx->request));
    if (res.result.has_error()) {
        proto::set_code(reply, proto::ErrorCode::GENERIC);
    } else {
        auto &data = res.result.assume_value();
        proto::set_data(reply, std::move(data));
    }

    auto compression = cluster.get_devices().by_sha256(peer_sha256)->get_compression();
    auto data = proto::serialize(reply, compression);
    ctx.push(std::move(data));
}

void peer_context_t::postprocess_io(fs::payload::remote_copy_t &res, stack_context_t &ctx) noexcept {
    using namespace model::diff::advance;
    auto io_ctx = static_cast<file_context_t *>(res.context.get());
    if (res.result) {
        auto &allocator = ctx.get_allocator();
        auto diff = advance_t::create(io_ctx->action, *io_ctx->peer_file, *io_ctx->peer_folder, sequencer, allocator);
        ctx.push_back(diff.get());
    } else {
        auto name = io_ctx->peer_file->get_name()->get_full_name();
        auto folder_id = io_ctx->peer_folder->get_folder()->get_id();
        ctx.mark_unreachable(name, folder_id);
    }
}

void peer_context_t::postprocess_io(fs::payload::append_block_t &res, stack_context_t &ctx) noexcept {
    auto io_ctx = static_cast<block_ack_context_t *>(res.context.get());
    if (res.result) {
        ack_block(ctx, io_ctx, true);
    } else {
        auto name = io_ctx->target_file->get_name()->get_full_name();
        auto folder_id = io_ctx->folder->get_id();
        ctx.mark_unreachable(name, folder_id);
    }
}

void peer_context_t::postprocess_io(fs::payload::clone_block_t &res, stack_context_t &ctx) noexcept {
    auto io_ctx = static_cast<block_ack_context_t *>(res.context.get());
    if (res.result) {
        ack_block(ctx, io_ctx, false);
    } else {
        auto name = io_ctx->target_file->get_name()->get_full_name();
        auto folder_id = io_ctx->folder->get_id();
        ctx.mark_unreachable(name, folder_id);
    }
}

void peer_context_t::postprocess_io(fs::payload::finish_file_t &res, stack_context_t &ctx) noexcept {
    using namespace model::diff;
    auto io_ctx = static_cast<file_context_t *>(res.context.get());

    if (res.result) {
        auto &allocator = ctx.get_allocator();
        auto diff =
            advance::advance_t::create(io_ctx->action, *io_ctx->peer_file, *io_ctx->peer_folder, sequencer, allocator);
        ctx.push_back(diff.get());
    } else {
        auto name = io_ctx->peer_file->get_name()->get_full_name();
        auto folder_id = io_ctx->peer_folder->get_folder()->get_id();
        ctx.mark_unreachable(name, folder_id);
    }
}

void peer_context_t::postprocess_io(fs::payload::update_meta_t &res, stack_context_t &ctx) noexcept {
    using namespace model::diff;
    auto io_ctx = static_cast<file_context_t *>(res.context.get());

    if (res.result) {
        auto &allocator = ctx.get_allocator();
        auto diff =
            advance::advance_t::create(io_ctx->action, *io_ctx->peer_file, *io_ctx->peer_folder, sequencer, allocator);
        ctx.push_back(diff.get());
    } else {
        auto name = io_ctx->peer_file->get_name()->get_full_name();
        auto folder_id = io_ctx->peer_folder->get_folder()->get_id();
        ctx.mark_unreachable(name, folder_id);
    }
}

model::block_info_ptr_t peer_context_t::release_block(std::string_view folder_id, utils::bytes_view_t hash,
                                                      stack_context_t &stack) noexcept {
    LOG_TRACE(log, "release block '{}'", hash);
    auto block = get_sync_info(folder_id).finish_fetching(hash, stack);
    postponed_files.advance(block);
    return block;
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
