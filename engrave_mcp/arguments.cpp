module engrave_mcp.host;

import engrave_mcp.decode_internal;
import engrave_mcp.json;
import loia.core;

namespace music::api::detail {

Result<args_wire::ScoreOpenArgs> decode_score_open(const Json &j) { return decode_as<args_wire::ScoreOpenArgs>(j); }

Result<args_wire::ScoreCreateArgs> decode_score_create(const Json &j) { return decode_as<args_wire::ScoreCreateArgs>(j); }

Result<args_wire::ScoreCloseArgs> decode_score_close(const Json &j) { return decode_as<args_wire::ScoreCloseArgs>(j); }

Result<args_wire::ScoreOutlineArgs> decode_score_outline(const Json &j) { return decode_as<args_wire::ScoreOutlineArgs>(j); }

Result<args_wire::ScoreQueryArgs> decode_score_query(const Json &j) { return decode_as<args_wire::ScoreQueryArgs>(j); }

Result<args_wire::ScoreLayoutArgs> decode_score_layout(const Json &j) { return decode_as<args_wire::ScoreLayoutArgs>(j); }

Result<args_wire::ScoreReadMusicArgs> decode_score_read_music(const Json &j) { return decode_as<args_wire::ScoreReadMusicArgs>(j); }

Result<args_wire::ScoreEditArgs> decode_score_edit(const Json &j) { return decode_as<args_wire::ScoreEditArgs>(j); }

Result<args_wire::RuntimeInfoArgs> decode_runtime_info(const Json &j) { return decode_as<args_wire::RuntimeInfoArgs>(j); }

Result<args_wire::CheckpointArgs> decode_checkpoint(const Json &j) { return decode_as<args_wire::CheckpointArgs>(j); }

Result<args_wire::RuntimeConfigureArgs> decode_runtime_configure(const Json &j) { return decode_as<args_wire::RuntimeConfigureArgs>(j); }

} // namespace music::api::detail
