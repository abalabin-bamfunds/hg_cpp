#pragma once

#include <hg/frame/frame.hpp>
#include <hg/service.hpp>

namespace remote_pivot {

template <template <typename, auto...> typename Field> struct InventoryRows {
    Field<hg::i64> id;
    Field<hg::string> warehouse;
    Field<hg::string> category;
    Field<hg::i64> units;
    Field<hg::i64> reserved;
    Field<hg::i64> revision;

    static hg::SchemaMetadata metadata() { return hg::frame::key_metadata<"id">(); }
};

inline const auto inventory_stream = hg::service<auto(hg::TS<bool>) -> hg::frame::TSF<InventoryRows>>{
    "remote_pivot_inventory_stream", {"subscribe"}};

} // namespace remote_pivot
