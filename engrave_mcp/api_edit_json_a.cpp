module engrave_mcp.host;

import engrave;
import engrave_mcp.decode_internal;
import engrave_mcp.json;
import engrave_mcp.types;
import loia.containers.seq;
import loia.core;
import loia.json;
import loia.text;

namespace music::api {

namespace detail {

// The second half of score_edit's operations and every score_tweak_dom operation, decoded in api_edit_json_b.cpp.
bool decode_late_op(loia::StrView name, loia::JsonRef j, const EditDecodeContext &ctx, Result<engrave::Op> &out);

} // namespace detail

namespace {

constexpr usize edit_split = loia::tuple_size_v<EditOps> / 2;

constexpr loia::StrView tool_name(OpTool tool) { return tool == OpTool::EDIT ? "score_edit" : "score_tweak_dom"; }

HostError unknown_op(loia::StrView path, loia::StrView name, OpTool tool) {
    const auto other = tool == OpTool::EDIT ? OpTool::TWEAK : OpTool::EDIT;
    for (const OpSpec &spec : op_specs(other)) {
        if (spec.name == name) {
            return detail::field_error(path, loia::format("{} is a {} operation", name, tool_name(other)),
                                       loia::format("a {} operation", tool_name(tool)));
        }
    }
    return detail::field_error(path, "unknown operation", loia::format("a {} operation", tool_name(tool)));
}

Result<engrave::Op> decode_op(loia::JsonRef j, usize index, const BatchContext &batch, bool parts_changed) {
    const auto path = loia::format("ops[{}]", index);
    const auto op_path = detail::edit_child(path, "op");
    if (!j.is_object() || !j.contains("op")) {
        return loia::Unexpected(detail::field_error(op_path, "missing operation", "an operation name"));
    }
    const auto name = j["op"].try_str().value_or(loia::StrView{});
    Result<engrave::Op> out = loia::Unexpected(unknown_op(op_path, name, batch.tool));
    const detail::EditDecodeContext ctx{index, path, batch, parts_changed};
    if (batch.tool != OpTool::EDIT || !detail::decode_op_range<EditOps, 0>(name, j, ctx, out, loia::MakeIndexSeq<edit_split>{})) {
        loia::ignore = detail::decode_late_op(name, j, ctx, out);
    }
    return out;
}

} // namespace

Result<engrave::Batch> decode_batch(loia::Span<const Json> ops, const BatchContext &context) {
    if (ops.size() > batch_max_ops) {
        return loia::Unexpected(detail::invalid_error(loia::format("ops must be an array of at most {} operations", batch_max_ops)));
    }
    engrave::Batch batch{.scope = context.scope};
    batch.ops.reserve(ops.size());
    bool parts_changed = false;
    for (usize i = 0; i < ops.size(); ++i) {
        auto op = decode_op(loia::JsonRef(ops[i]), i, context, parts_changed);
        if (!op) {
            auto err = loia::move(op.error());
            err.op_index = i;
            return loia::Unexpected(loia::move(err));
        }
        if (loia::holds_alternative<engrave::AddPart>(*op) || loia::holds_alternative<engrave::RemovePart>(*op)) parts_changed = true;
        batch.ops.push_back(loia::move(*op));
    }
    return batch;
}

} // namespace music::api
