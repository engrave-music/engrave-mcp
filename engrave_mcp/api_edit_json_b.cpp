module engrave_mcp.host;

import engrave;
import engrave_mcp.decode_internal;
import engrave_mcp.json;
import engrave_mcp.types;
import loia.core;
import loia.json;

namespace music::api::detail {

namespace {

constexpr usize op_count = loia::variant_size_v<engrave::Op>;
constexpr usize op_split = op_count / 2;

} // namespace

bool decode_op_second_half(loia::StrView name, loia::JsonRef j, const EditDecodeContext &ctx, Result<engrave::Op> &out) {
    return decode_op_range<op_split>(name, j, ctx, out, loia::MakeIndexSeq<op_count - op_split>{});
}

} // namespace music::api::detail
