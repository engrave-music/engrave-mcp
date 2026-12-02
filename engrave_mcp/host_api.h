#pragma once

#include <loia/atomic.h>
#include <loia/box.h>
#include <loia/optional.h>
#include <loia/str_view.h>

#include "api_output.h"
#include "registry.h"
#include "runtime_limits.h"
#include "types.h"

namespace music::api {

// Construct/use/destroy only on Engine's owner thread.
// Impl owns Engine first, then Documents; close all documents before Engine.
// Session nonce + monotonic counter tokens are never reused. No Document escapes
// to I/O threads; with_document is synchronous on the owner thread.
struct HostApi {
private:
    struct PrivateTag {
        explicit PrivateTag() = default;
    };
    struct Impl;

public:
    HostApi(PrivateTag, loia::Box<Impl>);
    static Result<loia::Box<HostApi>> create(const engrave::EngineOptions &, ExportLimits = {});
    ~HostApi();
    HostApi(const HostApi &) = delete;
    HostApi &operator=(const HostApi &) = delete;

    // Routes a registered tool to its handler. score_export runs through live_export
    // on the session's owner queue instead, so HandlerId::EXPORT throws std::logic_error.
    Json call(HandlerId, const Json &arguments, const loia::Atomic<bool> *cancelled = nullptr);

    Json open(const Json &); // Engine::open rejects native scores with mscVersion < 460
    Json create_document(const Json &);
    Json close(const Json &);

    Json outline(const Json &);
    Json query(const Json &);
    Json read_music(const Json &);
    Json write_phrase(const Json &, const loia::Atomic<bool> *cancelled = nullptr);
    Json configure(const Json &);
    Json edit(const Json &, const loia::Atomic<bool> *cancelled = nullptr);
    Json checkpoint(const Json &, const loia::Atomic<bool> *cancelled = nullptr);
    Json restore_checkpoint(const Json &);
    Json drop_checkpoint(const Json &);
    Json runtime_info(const Json &);

    Result<void> with_document(loia::StrView token, loia::Optional<u64> expected_revision, FnRef<Result<void>(engrave::Document &)> fn);

    // Current private asset paths; valid until the next owner-thread runtime change.
    Result<RuntimeOptions> runtime_options() const;

private:
    loia::Box<Impl> impl_;
};

} // namespace music::api
