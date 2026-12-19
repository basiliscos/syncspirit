// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2019-2026 Ivan Baidakou

#include "test-utils.h"
#include "model/device.h"

using namespace syncspirit;
using namespace syncspirit::model;
using namespace syncspirit::proto;
using namespace syncspirit::test;

TEST_CASE("generic map", "[model]") {
    auto my_id = device_id_t::from_string("KHQNO2S-5QSILRK-YX4JZZ4-7L77APM-QNVGZJT-EKU7IFI-PNEPBMY-4MXFMQD").value();
    auto my_device = device_t::create(my_id, "my-device").value();
    auto map = devices_map_t();
    map.put(my_device);
    REQUIRE(map.by_sha256(my_id.get_sha256()));
    REQUIRE(map.by_key(my_device->get_key()));

    map.remove(my_device);
    REQUIRE(!map.by_sha256(my_id.get_sha256()));
    REQUIRE(!map.by_key(my_device->get_key()));
    REQUIRE(map == map);
}

struct item_t {
    utils::bytes_t key;
    int value;
};

using item_map_t = syncspirit::model::generic_map_t<item_t, 1>;

namespace syncspirit::model {

template <> inline utils::bytes_view_t get_index<0>(const item_t &item) noexcept { return item.key; }

} // namespace syncspirit::model

TEST_CASE("generic map ops") {
    item_map_t map;
    auto k = as_owned_bytes("k");
    auto kv = utils::bytes_view_t(k);
    auto i1 = item_t{k, 1};
    auto i2 = item_t{k, 2};

    CHECK(map.put(i1));
    CHECK(map.get(k).value == 1);
    CHECK(map.get(kv).value == 1);

    CHECK(map.put(i2, true));
    CHECK(map.get(k).value == 2);
    CHECK(map.get(kv).value == 2);
    REQUIRE(map.size() == 1);

    CHECK(!map.put(i1, false));
    CHECK(map.get(k).value == 2);
    CHECK(map.get(kv).value == 2);
    REQUIRE(map.size() == 1);

    map.remove(i2);
    REQUIRE(map.size() == 0);
}
