// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2024-2026 Ivan Baidakou

#include "peer_device.h"
#include "peer_folders.h"
#include "pending_folders.h"
#include "../symbols.h"
#include "../utils.hpp"
#include "../table_widget/checkbox.h"
#include "model/diff/modify/remove_peer.h"
#include "model/diff/modify/update_peer.h"
#include "utils/format.hpp"

#include <boost/asio.hpp>
#include <vector>
#include <fmt/ranges.h>

#include <FL/Fl_Tile.H>
#include <FL/Fl_Button.H>
#include <FL/Fl_Input.H>
#include <FL/Fl_Check_Button.H>
#include <FL/Fl_Choice.H>
#include <FL/Fl_Input_Choice.H>
#include <FL/fl_ask.H>

using namespace syncspirit;
using namespace model::diff;
using namespace syncspirit::fltk;
using namespace syncspirit::fltk::tree_item;

static constexpr int padding = 2;

static std::string format_urls(const utils::uri_container_t &uris) { return fmt::format("{}", fmt::join(uris, ",")); }

namespace {

struct my_table_t;

static widgetable_ptr_t make_name(my_table_t &container);
static widgetable_ptr_t make_introducer(my_table_t &container);
static widgetable_ptr_t make_auto_accept(my_table_t &container);
static widgetable_ptr_t make_auto_accept(my_table_t &container);
static widgetable_ptr_t make_paused(my_table_t &container);
static widgetable_ptr_t make_compressions(my_table_t &container);
static widgetable_ptr_t make_addresses(my_table_t &container);
static widgetable_ptr_t make_actions(my_table_t &container);

struct my_table_t : static_table_t {
    using parent_t = static_table_t;

    my_table_t(peer_device_t &container_, int x, int y, int w, int h)
        : parent_t(x, y, w, h), container{container_}, apply_button{nullptr}, reset_button{nullptr} {
        auto data = table_rows_t();
        auto &peer = container.peer;

        auto device_id = peer.device_id().get_value();
        auto device_id_short = peer.device_id().get_short();

        last_seen_cell = new static_string_provider_t();
        endpoint_cell = new static_string_provider_t();
        state_cell = new static_string_provider_t();
        rx_cell = new static_string_provider_t();
        tx_cell = new static_string_provider_t();
        certname_cell = new static_string_provider_t();
        client_name_cell = new static_string_provider_t();
        client_version_cell = new static_string_provider_t();
        errors_cell = new static_string_provider_t();

        data.push_back({"name", make_name(*this)});
        data.push_back({"last_seen", last_seen_cell});
        data.push_back({"addresses", make_addresses(*this)});
        data.push_back({"endpoint", endpoint_cell});
        data.push_back({"state", state_cell});
        data.push_back({"received", rx_cell});
        data.push_back({"send", tx_cell});
        data.push_back({"cert name", certname_cell});
        data.push_back({"client name", client_name_cell});
        data.push_back({"client version", client_version_cell});
        data.push_back({"device id (short)", new static_string_provider_t(device_id_short)});
        data.push_back({"device id", new static_string_provider_t(device_id)});
        data.push_back({"introducer", make_introducer(*this)});
        data.push_back({"auto accept", make_auto_accept(*this)});
        data.push_back({"paused", make_paused(*this)});
        data.push_back({"compression", make_compressions(*this)});
        data.push_back({"", errors_cell});
        data.push_back({"actions", make_actions(*this)});

        assign_rows(std::move(data));
        refresh();
    }

    void on_remove() {
        auto r = fl_choice("Are you sure?", "Yes", "No", nullptr);
        if (r != 0) {
            return;
        }
        auto &supervisor = container.supervisor;
        auto &cluster = *supervisor.get_cluster();
        auto diff = cluster_diff_ptr_t(new modify::remove_peer_t(cluster, container.peer));
        supervisor.send_model<model::payload::model_update_t>(std::move(diff), this);
    }

    void on_apply() {
        auto data = container.peer.serialize();
        auto device = db::Device();
        auto undecoded_bytes = db::decode(data, device);
        assert(undecoded_bytes == 0);
        (void)undecoded_bytes;
        auto valid = store(&device);
        if (valid) {
            auto &supervisor = container.supervisor;
            auto &device_id = container.peer.device_id();
            auto &cluster = *supervisor.get_cluster();
            auto diff = cluster_diff_ptr_t(new modify::update_peer_t(std::move(device), device_id, cluster));
            supervisor.send_model<model::payload::model_update_t>(std::move(diff), this);
        }
    }

    void on_reset() {
        reset();
        refresh();
    }

    void refresh() override {
        auto &peer = container.peer;
        auto initial_data = peer.serialize();
        auto current = db::Device();
        auto undecoded_bytes = db::decode(initial_data, current);
        assert(undecoded_bytes == 0);
        (void)undecoded_bytes;
        errors_cell->update(std::string_view{});
        auto valid = store(&current);

        auto current_data = db::encode(current);
        if (initial_data != current_data) {
            if (valid) {
                apply_button->activate();
            }
            reset_button->activate();
        } else {
            apply_button->deactivate();
            reset_button->deactivate();
        }

        auto &peer_state = peer.get_state();
        auto last_seen = peer_state.is_online() ? "now" : model::pt::to_simple_string(peer.get_last_seen());
        auto endpoint = std::string(peer_state.is_online() ? peer_state.get_url()->c_str() : "");

        last_seen_cell->update(std::move(last_seen));
        endpoint_cell->update(std::move(endpoint));

        auto state_symbol = container.get_state();
        auto state = fmt::format("{} ({})", state_symbol, symbols::get_description(state_symbol));
        auto rx = get_file_size(peer.get_rx_bytes());
        auto tx = get_file_size(peer.get_tx_bytes());

        state_cell->update(std::move(state));
        rx_cell->update(std::move(rx));
        tx_cell->update(std::move(tx));

        certname_cell->update(peer.get_cert_name().value_or(""));
        client_name_cell->update(peer.get_client_name());
        client_version_cell->update(peer.get_client_version());
        redraw();
    }

    peer_device_t &container;
    Fl_Widget *apply_button;
    Fl_Widget *reset_button;
    static_string_provider_ptr_t last_seen_cell;
    static_string_provider_ptr_t endpoint_cell;
    static_string_provider_ptr_t state_cell;
    static_string_provider_ptr_t rx_cell;
    static_string_provider_ptr_t tx_cell;
    static_string_provider_ptr_t certname_cell;
    static_string_provider_ptr_t client_name_cell;
    static_string_provider_ptr_t client_version_cell;
    static_string_provider_ptr_t errors_cell;
};

struct checkbox_widget_t : table_widget::checkbox_t {
    using parent_t = table_widget::checkbox_t;
    using parent_t::parent_t;

    Fl_Widget *create_widget(int x, int y, int w, int h) override {
        auto r = parent_t::create_widget(x, y, w, h);
        input->callback([](auto, void *data) { reinterpret_cast<my_table_t *>(data)->refresh(); }, &container);
        return r;
    }
};

static widgetable_ptr_t make_actions(my_table_t &container) {
    struct widget_t final : widgetable_t {
        using parent_t = widgetable_t;
        using parent_t::parent_t;

        Fl_Widget *create_widget(int x, int y, int w, int h) override {
            auto group = new Fl_Group(x, y, w, h);
            group->begin();
            group->box(FL_FLAT_BOX);
            auto yy = y + padding, ww = 100, hh = h - padding * 2;
            auto apply = new Fl_Button(x + padding, yy, ww, hh, "apply");
            auto reset = new Fl_Button(apply->x() + ww + padding * 2, yy, ww, hh, "reset");
            auto remove = new Fl_Button(reset->x() + ww + padding * 2, yy, ww, hh, "remove");
            apply->deactivate();
            reset->deactivate();
            remove->color(FL_RED);

            group->resizable(nullptr);

            group->end();
            widget = group;

            apply->callback([](auto, void *data) { static_cast<my_table_t *>(data)->on_apply(); }, &container);
            reset->callback([](auto, void *data) { static_cast<my_table_t *>(data)->on_reset(); }, &container);
            remove->callback([](auto, void *data) { static_cast<my_table_t *>(data)->on_remove(); }, &container);

            this->reset();
            auto &container = static_cast<my_table_t &>(this->container);
            container.apply_button = apply;
            container.reset_button = reset;
            return widget;
        }
    };

    return new widget_t(container);
}

static widgetable_ptr_t make_name(my_table_t &container) {
    struct widget_t final : widgetable_t {
        using parent_t = widgetable_t;
        using parent_t::parent_t;

        Fl_Widget *create_widget(int x, int y, int w, int h) override {
            auto group = new Fl_Group(x, y, w, h);
            group->begin();
            group->box(FL_FLAT_BOX);
            auto yy = y + padding, ww = w - padding * 2, hh = h - padding * 2;
            ww = std::min(300, ww);

            input = new Fl_Input(x + padding, yy, ww, hh);
            input->when(input->when() | FL_WHEN_CHANGED);
            input->callback([](auto, void *data) { reinterpret_cast<my_table_t *>(data)->refresh(); }, &container);

            group->end();
            group->resizable(nullptr);
            widget = group;

            reset();
            return widget;
        }

        void reset() override {
            auto &container = static_cast<my_table_t &>(this->container);
            input->value(container.container.peer.get_name().data());
        }

        bool store(void *data) override {
            auto &device = *reinterpret_cast<db::Device *>(data);
            db::set_name(device, input->value());
            return true;
        };

        mutable Fl_Input *input;
    };

    return new widget_t(container);
}

static widgetable_ptr_t make_introducer(my_table_t &container) {
    struct widget_t final : checkbox_widget_t {
        using parent_t = checkbox_widget_t;
        using parent_t::parent_t;

        void reset() override {
            auto &container = static_cast<my_table_t &>(this->container);
            input->value(container.container.peer.is_introducer());
        }

        bool store(void *data) override {
            auto &device = *reinterpret_cast<db::Device *>(data);
            db::set_introducer(device, input->value());
            return true;
        };
    };

    return new widget_t(container);
}

static widgetable_ptr_t make_auto_accept(my_table_t &container) {
    struct widget_t final : checkbox_widget_t {
        using parent_t = checkbox_widget_t;
        using parent_t::parent_t;

        void reset() override {
            auto &container = static_cast<my_table_t &>(this->container);
            input->value(container.container.peer.has_auto_accept());
        }

        bool store(void *data) override {
            auto &device = *reinterpret_cast<db::Device *>(data);
            db::set_auto_accept(device, input->value());
            return true;
        };
    };

    return new widget_t(container);
}

static widgetable_ptr_t make_paused(my_table_t &container) {
    struct widget_t final : checkbox_widget_t {
        using parent_t = checkbox_widget_t;
        using parent_t::parent_t;

        void reset() override {
            auto &container = static_cast<my_table_t &>(this->container);
            input->value(container.container.peer.is_paused());
        }

        bool store(void *data) override {
            auto &device = *reinterpret_cast<db::Device *>(data);
            db::set_paused(device, input->value());
            return true;
        };
    };

    return new widget_t(container);
}

static widgetable_ptr_t make_compressions(my_table_t &container) {
    struct widget_t final : checkbox_widget_t {
        using parent_t = checkbox_widget_t;
        using parent_t::parent_t;

        Fl_Widget *create_widget(int x, int y, int w, int h) override {
            auto group = new Fl_Group(x, y, w, h);
            group->begin();
            group->box(FL_FLAT_BOX);
            auto yy = y + padding, ww = w - padding * 2, hh = h - padding * 2;
            ww = std::min(150, ww);

            input = new Fl_Choice(x + padding, yy, ww, hh);
            input->add("metadata");
            input->add("never");
            input->add("always");
            input->value(0);
            input->callback([](auto, void *data) { reinterpret_cast<my_table_t *>(data)->refresh(); }, &container);

            group->end();
            group->resizable(nullptr);
            widget = group;

            reset();
            return widget;
        }

        void reset() override {
            auto &container = static_cast<my_table_t &>(this->container);
            using C = proto::Compression;
            auto c = container.container.peer.get_compression();
            if (c == C::METADATA) {
                input->value(0);
            } else if (c == C::NEVER) {
                input->value(1);
            } else {
                input->value(2);
            }
        }

        bool store(void *data) override {
            auto &device = *reinterpret_cast<db::Device *>(data);
            auto value = static_cast<proto::Compression>(input->value());
            db::set_compression(device, value);
            return true;
        };

        mutable Fl_Choice *input;
    };

    return new widget_t(container);
}

static widgetable_ptr_t make_addresses(my_table_t &container) {
    struct widget_t final : widgetable_t {
        using parent_t = widgetable_t;
        using parent_t::parent_t;

        Fl_Widget *create_widget(int x, int y, int w, int h) override {
            auto group = new Fl_Group(x, y, w, h);
            group->begin();
            group->box(FL_FLAT_BOX);
            auto yy = y + padding, ww = w - padding * 2, hh = h - padding * 2;
            ww = std::min(300, ww);
            input = new Fl_Input_Choice(x + padding, yy, ww, hh);
            input->when(input->when() | FL_WHEN_CHANGED);
            input->callback([](auto, void *data) { reinterpret_cast<widget_t *>(data)->on_change(); }, this);
            input->tooltip("comma-separated urls like tcp://ip:port");

            group->end();
            widget = group;

            reset();
            return widget;
        }

        void reset() override {
            auto &container = static_cast<my_table_t &>(this->container);
            auto &uris = container.container.peer.get_static_uris();
            auto menu = input->menubutton();
            input->clear();
            menu->add("dynamic", 0, 0, 0, (uris.empty() ? FL_MENU_INACTIVE : 0));
            menu->add("static", 0, 0, 0, (uris.empty() ? 0 : FL_MENU_INACTIVE));

            if (uris.empty()) {
                menu->value(0);
                input->value("dynamic");
                input->input()->deactivate();
            } else {
                menu->value(1);
                input->input()->activate();
                auto value = format_urls(uris);
                input->value(value.data());
            }
        }

        bool store(void *data) override {
            auto &device = *reinterpret_cast<db::Device *>(data);
            db::clear_addresses(device);
            if (input->input()->active() == 0) {
                return true;
            } else {
                auto &container = static_cast<my_table_t &>(this->container);
                std::vector<std::string_view> addresses;
                std::string_view data = input->input()->value();
                auto left = data;
                while (left.size()) {
                    if (left.front() == ' ' || left.front() == ',') {
                        left = left.substr(1);
                        continue;
                    }
                    auto e = left.find_first_of(", ");
                    auto piece = left.substr(0, e);
                    auto url = utils::parse(piece);
                    if (url) {
                        addresses.push_back(piece);
                        if (e != left.npos) {
                            left = left.substr(piece.size() + 1);
                        } else {
                            left = {};
                        }
                    } else {
                        auto msg = fmt::format("'{}' is not valid peer url", piece);
                        container.errors_cell->update(std::move(msg));
                        return false;
                    }
                }
                for (auto addr : addresses) {
                    db::add_addresses(device, addr);
                }
                if (addresses.size()) {
                    return true;
                }
                auto msg = fmt::format("empty peer url is not allowed");
                container.errors_cell->update(std::move(msg));
                return false;
            }
        };

        void on_change() {
            auto menu = input->menubutton();
            auto &container = static_cast<my_table_t &>(this->container);
            if (menu->changed()) {
                if (menu->value() == 0) {
                    input->value("dynamic");
                    menu->clear();
                    menu->add("dynamic", 0, 0, 0, FL_MENU_INACTIVE);
                    menu->add("static", 0, 0, 0, 0);
                    input->input()->deactivate();
                } else {
                    auto &uris = container.container.peer.get_static_uris();
                    auto value = format_urls(uris);
                    input->value(value.data());
                    input->input()->activate();
                    input->input()->take_focus();
                    menu->clear();
                    menu->add("dynamic", 0, 0, 0, 0);
                    menu->add("static", 0, 0, 0, FL_MENU_INACTIVE);
                }
            }
            container.refresh();
        }

        mutable Fl_Input_Choice *input;
    };
    return new widget_t(container);
}

} // namespace

peer_device_t::peer_device_t(model::device_t &peer_, app_supervisor_t &supervisor, Fl_Tree *tree)
    : parent_t(supervisor, tree), peer{peer_}, folders{nullptr}, pending_folders{nullptr} {
    auto &cluster = *supervisor.get_cluster();
    bool has_folders = false;
    auto &folders = cluster.get_folders();
    auto total_files = std::size_t{0};
    for (auto &it : folders) {
        if (auto fi = it.item->is_shared_with(peer); fi) {
            has_folders = true;
            total_files += fi->get_file_infos().size();
            break;
        }
    }
    if (has_folders) {
        get_folders();
    }

    bool has_pending_folders = false;
    auto &pending_folders = cluster.get_pending_folders();
    for (auto &it : pending_folders) {
        auto &uf = *it.item;
        if (uf.device_id() == peer.device_id()) {
            has_pending_folders = true;
            break;
        }
    }
    if (has_pending_folders) {
        get_pending_folders();
    }

    if ((total_files == 0) && !has_pending_folders) {
        tree->close(this, 0);
    }

    update_label();
}

void peer_device_t::update_label() {
    auto name = peer.get_name();

    auto buffer = std::array<std::byte, 1024 * 32>();
    auto pool = std::pmr::monotonic_buffer_resource(buffer.data(), buffer.size());
    auto allocator = std::pmr::polymorphic_allocator<char>(&pool);
    auto label_str = std::pmr::string(allocator);
    auto label_out = std::back_inserter(label_str);
    fmt::format_to(label_out, "{}", name);

    if (supervisor.get_app_config().fltk_config.display_device_id) {
        fmt::format_to(label_out, ", {}", peer.device_id().get_short());
    }
    fmt::format_to(label_out, " {}", get_state());

    label(label_str.data());
    tree()->redraw();
}

bool peer_device_t::on_select() {
    content = supervisor.replace_content([&](content_t *content) -> content_t * {
        auto prev = content->get_widget();
        return new my_table_t(*this, prev->x(), prev->y(), prev->w(), prev->h());
    });

    return true;
}

std::string_view peer_device_t::get_state() {
    return [this]() -> std::string_view {
        auto &state = peer.get_state();
        if (state.is_online()) {
            return traffic & 1 ? symbols::online_1 : symbols::online_2;
        } else if (state.is_unknown() || state.is_discovering()) {
            return symbols::discovering;
        } else if (state.is_connecting() || state.is_connected()) {
            return symbols::connecting;
        }
        return symbols::offline;
    }();
}

tree_item_t *peer_device_t::get_folders() {
    if (!folders) {
        folders = within_tree([&]() {
            auto item = new peer_folders_t(peer, supervisor, tree());
            insert(prefs(), "", 0)->replace(item);
            return item;
        });
    }
    return folders;
}

tree_item_t *peer_device_t::get_pending_folders() {
    if (!pending_folders) {
        pending_folders = new pending_folders_t(peer, supervisor, tree());
        add(prefs(), pending_folders->label(), pending_folders);
        tree()->redraw();
    }
    return pending_folders;
}

void peer_device_t::remove_child(tree_item_t *child) {
    if (child == pending_folders) {
        pending_folders = nullptr;
    }
    if (child == folders) {
        folders = nullptr;
    }
    parent_t::remove_child(child);
}

void peer_device_t::on_frame_render() {
    if (peer.get_state().is_online()) {
        auto new_traffic = (peer.get_rx_bytes() + peer.get_tx_bytes()) << 1;
        if (new_traffic != traffic) {
            traffic = (traffic & 1) ? new_traffic : new_traffic | 1;
        }
        update_label();
    }
}
