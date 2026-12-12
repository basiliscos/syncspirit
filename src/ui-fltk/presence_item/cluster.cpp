// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2025-2026 Ivan Baidakou

#include "cluster.h"

using namespace syncspirit::fltk;
using namespace syncspirit::fltk::tree_item;

using F = syncspirit::model::presence_t::features_t;

cluster_t::cluster_t(model::entity_t &entity_, model::device_t &device_, app_supervisor_t &supervisor_, Fl_Tree *tree_)
    : parent_t(entity_, device_, supervisor_, tree_) {
    assert(presence);
    assert(presence->get_features() & (F::local | F::cluster));
}
