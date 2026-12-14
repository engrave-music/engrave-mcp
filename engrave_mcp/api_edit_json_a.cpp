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

bool decode_op_second_half(loia::StrView name, loia::JsonRef j, const EditDecodeContext &ctx, Result<engrave::Op> &out);

} // namespace detail

namespace {

constexpr usize op_split = loia::variant_size_v<engrave::Op> / 2;

Result<engrave::Op> decode_op(loia::JsonRef j, usize index, const ValueCatalogue &catalogue) {
    const auto path = loia::format("ops[{}]", index);
    const auto op_path = detail::edit_child(path, "op");
    if (!j.is_object() || !j.contains("op")) {
        return loia::Unexpected(detail::field_error(op_path, "missing operation", "an operation name"));
    }
    Result<engrave::Op> out = loia::Unexpected(detail::field_error(op_path, "unknown operation", "a runtime_info ops entry"));
    if (const auto name = j["op"].try_str()) {
        const detail::EditDecodeContext ctx{index, path, catalogue};
        if (!detail::decode_op_range<0>(*name, j, ctx, out, loia::MakeIndexSeq<op_split>{})) {
            loia::ignore = detail::decode_op_second_half(*name, j, ctx, out);
        }
    }
    return out;
}

} // namespace

Result<engrave::AddMarking> decode_add_marking(const Json &marking, loia::StrView path, const ValueCatalogue &catalogue, usize op_index) {
    const loia::JsonRef j(marking);
    if (!j.is_object()) return loia::Unexpected(detail::field_error(path, "wrong type", "a marking object"));
    return detail::decode_op_fields<engrave::AddMarking>(j, detail::EditDecodeContext{op_index, path, catalogue}, false);
}

Result<engrave::Batch> decode_batch(loia::Span<const Json> ops, const ValueCatalogue &catalogue) {
    if (ops.size() > batch_max_ops) {
        return loia::Unexpected(detail::invalid_error(loia::format("ops must be an array of at most {} operations", batch_max_ops)));
    }
    engrave::Batch batch;
    batch.ops.reserve(ops.size());
    for (usize i = 0; i < ops.size(); ++i) {
        auto op = decode_op(loia::JsonRef(ops[i]), i, catalogue);
        if (!op) {
            auto err = loia::move(op.error());
            err.op_index = i;
            return loia::Unexpected(loia::move(err));
        }
        batch.ops.push_back(loia::move(*op));
    }
    return batch;
}

} // namespace music::api
