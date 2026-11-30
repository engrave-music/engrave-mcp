#pragma once

#include <utility>
#include <variant>

#include <base/array.h>
#include <base/expected.h>
#include <base/optional.h>
#include <base/string.h>
#include <base/vec.h>
#include <engrave/document.h>
#include <engrave/edit.h>
#include <engrave/engine.h>

#include "containers.h"
#include "op_defs.h"
#include "schema_defs.h"
#include "types.h"

namespace music::api {

struct HostError {
    base::String code, message;
    base::Optional<usize> op_index;
    base::Optional<base::String> document;
    base::Optional<u64> current_revision;
    base::Vec<base::String> published_artifacts;
    base::Vec<engrave::ExportWarning> export_warnings;
    base::Optional<bool> poisoned;
    base::Optional<usize> applied;
    base::Optional<u64> revision;
    base::Optional<base::Vec<engrave::ElementId>> created;
    base::Optional<base::Vec<engrave::ElementId>> removed;
    base::Optional<base::Vec<engrave::ElementId>> replaced;
    base::Vec<engrave::Diagnostic> diagnostics;
};

template <class T>
using Result = base::Expected<T, HostError>;

struct ValueCatalogue {
    HashMap<base::String, engrave::ValueKind> properties, styles;
};

// Leaves Batch::scope unset; score_edit applies its top-level excerpt.
Result<engrave::Batch> decode_batch(const Json &ops, const ValueCatalogue &catalogue = {});
Result<engrave::Query> decode_query(const Json &query);
Result<engrave::Ref> decode_ref(const Json &);
Result<engrave::ScoreSel> decode_score(const Json &);
Result<u64> decode_revision(const Json &);

Json encode(const engrave::Outline &);
Json encode(const engrave::QueryResult &);
Json encode(const engrave::EditResult &);
Json encode(const engrave::AudioTracks &);

Json encode(const engrave::Value &);
Json encode(const engrave::PropertyRead &);
Json encode(const engrave::TypeInfo &);
Json encode(const engrave::StyleInfo &);
Json encode(const engrave::Capabilities &);
Json encode(const engrave::TemplateInfo &);
Json encode(const engrave::Diagnostic &);

Json error_envelope(const HostError &);
Json encode(const base::Vec<engrave::ExportWarning> &);
HostError api_error(const engrave::Error &);

template <usize... I>
constexpr auto op_names(std::index_sequence<I...>) {
    return base::Array{OpTraits<std::variant_alternative_t<I, engrave::Op>>::name...};
}

inline constexpr auto operation_names = op_names(std::make_index_sequence<std::variant_size_v<engrave::Op>>{});

} // namespace music::api
