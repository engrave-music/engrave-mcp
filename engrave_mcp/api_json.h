#pragma once

#include <engrave/document.h>
#include <engrave/edit.h>
#include <engrave/engine.h>
#include <loia/expected.h>
#include <loia/optional.h>
#include <loia/span.h>
#include <loia/string.h>
#include <loia/vec.h>

#include "containers.h"
#include "error_code.h"
#include "schema_defs.h"
#include "types.h"

namespace music::api {

struct HostError {
    HostErrorCode code = HostErrorCode::INVALID_ARGUMENT;
    loia::String message;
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
Result<engrave::Batch> decode_batch(loia::Span<const Json> ops, const ValueCatalogue &catalogue = {});
Result<engrave::Ref> decode_ref(const Json &);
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

} // namespace music::api
