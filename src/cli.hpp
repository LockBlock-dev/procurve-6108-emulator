#pragma once

#include "backend.hpp"
#include "state.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace hp6108 {

enum class CliContext : std::uint8_t {
    Exec,
    Config,
    Vlan,
};

enum class PendingPrompt : std::uint8_t {
    None,
    SaveOnExit,
    EraseConfirm,
};

struct CommandOutput {
    std::string text;
    bool exit_session = false;
};

class CliEngine {
  public:
    CliEngine(Backend& backend, std::filesystem::path startup_path, Limits limits = {});

    /// Loads startup config (or factory default if missing) and applies it to the backend.
    [[nodiscard]] Status initialize();

    [[nodiscard]] CliContext context() const noexcept { return context_; }
    [[nodiscard]] uint16_t current_vlan() const noexcept { return current_vlan_; }
    [[nodiscard]] PendingPrompt pending_prompt() const noexcept { return pending_prompt_; }

    [[nodiscard]] const VlanState& running_state() const noexcept { return running_; }
    [[nodiscard]] const VlanState& startup_state() const noexcept { return startup_; }
    [[nodiscard]] const Limits& limits() const noexcept { return limits_; }

    /// Current CLI prompt string (EXEC, Config, VLAN, or confirmation prompt).
    [[nodiscard]] std::string prompt() const;

    /// Executes one line of user input (or single-char response when pending_prompt != None).
    [[nodiscard]] CommandOutput execute_line(const std::string& line);

    /// Handles Ctrl-Z: moves up one context level (in EXEC, triggers save prompt).
    [[nodiscard]] CommandOutput handle_ctrl_z();

    /// Returns completion candidates for the current line buffer (for Tab completion and `?`).
    [[nodiscard]] std::vector<std::string> complete(const std::string& buffer) const;

    /// Returns context help text for the current line buffer (`?` key).
    [[nodiscard]] std::string help_for(const std::string& buffer) const;

  private:
    [[nodiscard]] CommandOutput handle_pending_prompt(const std::string& line);
    [[nodiscard]] CommandOutput dispatch_exec(const std::vector<std::string>& tokens);
    [[nodiscard]] CommandOutput dispatch_config(const std::vector<std::string>& tokens);
    [[nodiscard]] CommandOutput dispatch_vlan(const std::vector<std::string>& tokens);

    [[nodiscard]] Status apply_running_to_backend();
    [[nodiscard]] std::vector<std::string> top_level_keywords() const;

    Backend& backend_;
    std::filesystem::path startup_path_;
    Limits limits_;
    VlanState running_;
    VlanState startup_;
    CliContext context_ = CliContext::Exec;
    uint16_t current_vlan_ = Limits::kDefaultVid;
    PendingPrompt pending_prompt_ = PendingPrompt::None;
};

/// Splits a line on ASCII whitespace (collapses runs, trims leading/trailing).
[[nodiscard]] std::vector<std::string> tokenize(const std::string& line);

} // namespace hp6108
