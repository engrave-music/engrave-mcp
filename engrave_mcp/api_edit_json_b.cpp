module engrave_mcp.host;

import engrave;
import engrave_mcp.decode_internal;
import engrave_mcp.json;
import engrave_mcp.types;
import loia.core;
import loia.json;

namespace music::api::detail {

namespace {

constexpr usize edit_count = loia::tuple_size_v<EditOps>;
constexpr usize edit_split = edit_count / 2;

} // namespace

bool decode_late_op(loia::StrView name, loia::JsonRef j, const EditDecodeContext &ctx, Result<engrave::Op> &out) {
    if (ctx.batch.tool == OpTool::EDIT) {
        return decode_op_range<EditOps, edit_split>(name, j, ctx, out, loia::MakeIndexSeq<edit_count - edit_split>{});
    }
    return decode_op_range<TweakOps, 0>(name, j, ctx, out, loia::MakeIndexSeq<loia::tuple_size_v<TweakOps>>{});
}

} // namespace music::api::detail
