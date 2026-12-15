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

// The second half of score_edit's operations, decoded in api_edit_json_b.cpp.
bool decode_late_op(loia::StrView name, loia::JsonRef j, const EditDecodeContext &ctx, Result<engrave::Op> &out);

} // namespace detail

namespace {

constexpr usize edit_split = loia::tuple_size_v<EditOps> / 2;

Result<engrave::Op> decode_op(loia::JsonRef j, loia::Span<const usize> before, const BatchContext &batch) {
    const auto path = loia::format("ops[{}]", before.size());
    const auto op_path = detail::edit_child(path, "op");
    if (!j.is_object() || !j.contains("op")) {
        return loia::Unexpected(detail::field_error(op_path, "missing operation", "an operation name"));
    }
    const auto name = j["op"].try_str().value_or(loia::StrView{});
    Result<engrave::Op> out = loia::Unexpected(detail::field_error(op_path, "unknown operation", "a score_edit operation"));
    const detail::EditDecodeContext ctx{before, path, batch};
    if (!detail::decode_op_range<EditOps, 0>(name, j, ctx, out, loia::MakeIndexSeq<edit_split>{})) {
        loia::ignore = detail::decode_late_op(name, j, ctx, out);
    }
    return out;
}

} // namespace

Result<DecodedBatch> decode_batch(loia::Span<const Json> ops, const BatchContext &context) {
    if (ops.size() > batch_max_ops) {
        return loia::Unexpected(detail::invalid_error(loia::format("ops must be an array of at most {} operations", batch_max_ops)));
    }
    DecodedBatch decoded;
    decoded.batch.scope = context.scope;
    auto &steps = decoded.batch.ops;
    steps.reserve(ops.size());
    decoded.first_step.reserve(ops.size());
    for (usize i = 0; i < ops.size(); ++i) {
        auto op = decode_op(loia::JsonRef(ops[i]), decoded.first_step, context);
        if (!op) {
            auto err = loia::move(op.error());
            err.op_index = i;
            return loia::Unexpected(loia::move(err));
        }
        decoded.first_step.push_back(steps.size());
        // SetTempo accepts placement, offset and color. Visibility uses the same
        // mutation checks as a set_property on the newly created tempo.
        loia::Optional<engrave::SetProperty> visibility;
        if (auto *tempo = loia::get_if<engrave::SetTempo>(&*op)) {
            for (auto it = tempo->props.begin(); it != tempo->props.end(); ++it) {
                if (it->first != "visible") continue;
                visibility = engrave::SetProperty{engrave::OpRef{steps.size(), 0}, "visible", loia::move(it->second)};
                tempo->props.erase(it);
                break;
            }
        }
        steps.push_back(loia::move(*op));
        if (visibility) steps.emplace_back(loia::move(*visibility));
    }
    return decoded;
}

} // namespace music::api
