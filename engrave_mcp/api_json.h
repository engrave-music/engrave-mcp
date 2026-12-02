#pragma once

#include <variant>

#include <engrave/document.h>
#include <engrave/edit.h>
#include <engrave/engine.h>
#include <loia/array.h>
#include <loia/expected.h>
#include <loia/optional.h>
#include <loia/string.h>
#include <loia/utility.h>
#include <loia/vec.h>

#include "containers.h"
#include "op_defs.h"
#include "schema_defs.h"
#include "types.h"

namespace music::api {

struct HostError {
    loia::String code, message;
    loia::Optional<usize> op_index;
    loia::Optional<loia::String> document;
    loia::Optional<u64> current_revision;
    loia::Vec<loia::String> published_artifacts;
    loia::Vec<engrave::ExportWarning> export_warnings;
    loia::Optional<bool> poisoned;
    loia::Optional<usize> applied;
    loia::Optional<u64> revision;
    loia::Optional<loia::Vec<engrave::ElementId>> created;
    loia::Optional<loia::Vec<engrave::ElementId>> removed;
    loia::Optional<loia::Vec<engrave::ElementId>> replaced;
    loia::Vec<engrave::Diagnostic> diagnostics;
};

template <class T>
using Result = loia::Expected<T, HostError>;

struct ValueCatalogue {
    HashMap<loia::String, engrave::ValueKind> properties, styles;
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
Json encode(const loia::Vec<engrave::ExportWarning> &);
HostError api_error(const engrave::Error &);

template <usize... I>
constexpr auto op_names(loia::IndexSeq<I...>) {
    return loia::Array{OpTraits<std::variant_alternative_t<I, engrave::Op>>::name...};
}

inline constexpr auto operation_names = op_names(loia::MakeIndexSeq<std::variant_size_v<engrave::Op>>{});

} // namespace music::api
