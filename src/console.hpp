#pragma once

#include "cli.hpp"

#include <filesystem>
#include <string>
#include <vector>

namespace hp6108 {

/// Interactive console loop with RAII raw-mode termios (when attached to a TTY),
/// hand-rolled line editor (insertion, backspace/delete, arrows, history, Tab completion,
/// Ctrl-U, Ctrl-C, Ctrl-Z, `?` inline help), and non-TTY line mode fallback.
class Console {
  public:
    explicit Console(CliEngine& engine, std::filesystem::path history_path = {});

    /// Runs the session until exit. Returns process exit code (0 on clean exit).
    int run();

    /// Non-interactive runner for streams / transcript tests.
    int run_non_interactive(std::istream& in, std::ostream& out);

  private:
    void load_history();
    void save_history() const;
    void add_history(const std::string& line);

    CliEngine& engine_;
    std::filesystem::path history_path_;
    std::vector<std::string> history_;
};

} // namespace hp6108
