#pragma once

#include "state.hpp"

#include <filesystem>
#include <string>

namespace hp6108 {

/// Parses a ProCurve config text (same format produced by `render_config`) into `out_state`.
[[nodiscard]] Status parse_config(const std::string& text, VlanState& out_state);

/// Loads startup-config from `path`. If the file does not exist, sets `out_state` to factory
/// default and returns success.
[[nodiscard]] Status load_startup_config(const std::filesystem::path& path, VlanState& out_state);

/// Writes `render_config(state)` to `path` (creating parent directories if needed).
[[nodiscard]] Status save_startup_config(const std::filesystem::path& path, const VlanState& state);

} // namespace hp6108
