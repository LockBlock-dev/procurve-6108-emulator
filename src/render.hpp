#pragma once

#include "state.hpp"

#include <cstdint>
#include <string>

namespace hp6108 {

namespace messages {
inline constexpr const char* kPromptExec = "HP ProCurve Switch 6108# ";
inline constexpr const char* kPromptConfig = "HP ProCurve Switch 6108(config)# ";
inline constexpr const char* kSavePrompt = "Do you want to save current configuration [y/n]? ";
inline constexpr const char* kErasePrompt =
    "Configuration will be deleted and device rebooted, continue [y/n]? ";
inline constexpr const char* kRebooting = "Rebooting the System";
inline constexpr const char* kInvalidInputPrefix = "Invalid input: ";
inline constexpr const char* kAmbiguousInputPrefix = "Ambiguous input: ";
inline constexpr const char* kDefaultUnknownVlan = "Learn";
} // namespace messages

[[nodiscard]] std::string format_vlan_prompt(uint16_t vid);

/// Renders `show running-config` / `show config` in ProCurve 6108 format (no `;` comment headers).
[[nodiscard]] std::string render_config(const VlanState& state);

/// Renders `show vlans` table matching §4.4 of PLAN.md.
[[nodiscard]] std::string render_vlans(const VlanState& state);

/// Renders `show vlan <vid>` detail view matching §4.4 of PLAN.md.
[[nodiscard]] std::string render_vlan_detail(const VlanState& state, uint16_t vid,
                                             const Limits& limits);

} // namespace hp6108
