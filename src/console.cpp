#include "console.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <termios.h>
#include <unistd.h>

namespace hp6108 {

namespace {

class TermiosGuard {
  public:
    explicit TermiosGuard(int fd) : fd_(fd) {
        if (tcgetattr(fd_, &saved_) == 0) {
            active_ = true;
            termios raw = saved_;
            raw.c_lflag &= ~static_cast<tcflag_t>(ICANON | ECHO);
            raw.c_lflag |= static_cast<tcflag_t>(ISIG);
            raw.c_iflag &= ~static_cast<tcflag_t>(IXON | IXOFF);
            raw.c_cc[VMIN] = 1;
            raw.c_cc[VTIME] = 0;
            tcsetattr(fd_, TCSANOW, &raw);
        }
    }

    ~TermiosGuard() {
        if (active_) {
            tcsetattr(fd_, TCSANOW, &saved_);
        }
    }

    TermiosGuard(const TermiosGuard&) = delete;
    TermiosGuard& operator=(const TermiosGuard&) = delete;
    TermiosGuard(TermiosGuard&&) = delete;
    TermiosGuard& operator=(TermiosGuard&&) = delete;

    [[nodiscard]] bool active() const noexcept { return active_; }

  private:
    int fd_ = -1;
    termios saved_{};
    bool active_ = false;
};

void write_all(int fd, const std::string& data) {
    std::size_t offset = 0;
    while (offset < data.size()) {
        const ssize_t n = write(fd, data.data() + offset, data.size() - offset);
        if (n <= 0) {
            break;
        }
        offset += static_cast<std::size_t>(n);
    }
}

void redraw_line(int fd, const std::string& prompt, const std::string& buffer, std::size_t cursor) {
    std::string out = "\r\x1b[2K" + prompt + buffer;
    if (cursor < buffer.size()) {
        out += "\x1b[" + std::to_string(buffer.size() - cursor) + "D";
    }
    write_all(fd, out);
}

std::string longest_common_prefix(const std::vector<std::string>& items) {
    if (items.empty()) {
        return {};
    }
    std::string prefix = items[0];
    for (std::size_t i = 1; i < items.size(); ++i) {
        std::size_t j = 0;
        while (j < prefix.size() && j < items[i].size() && prefix[j] == items[i][j]) {
            ++j;
        }
        prefix.resize(j);
    }
    return prefix;
}

} // namespace

Console::Console(CliEngine& engine, std::filesystem::path history_path)
    : engine_(engine), history_path_(std::move(history_path)) {
    load_history();
}

void Console::load_history() {
    if (history_path_.empty() || !std::filesystem::exists(history_path_)) {
        return;
    }
    std::ifstream in(history_path_);
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty()) {
            history_.push_back(line);
        }
    }
}

void Console::save_history() const {
    if (history_path_.empty()) {
        return;
    }
    const auto parent = history_path_.parent_path();
    if (!parent.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(parent, ec);
    }
    std::ofstream out(history_path_, std::ios::trunc);
    if (!out.is_open()) {
        return;
    }
    for (const auto& entry : history_) {
        out << entry << '\n';
    }
}

void Console::add_history(const std::string& line) {
    if (line.empty()) {
        return;
    }
    if (!history_.empty() && history_.back() == line) {
        return;
    }
    history_.push_back(line);
}

int Console::run_non_interactive(std::istream& in, std::ostream& out) {
    std::string line;
    while (true) {
        out << engine_.prompt() << std::flush;
        if (!std::getline(in, line)) {
            if (engine_.pending_prompt() == PendingPrompt::None) {
                const auto res = engine_.execute_line("exit");
                out << res.text;
                if (engine_.pending_prompt() == PendingPrompt::SaveOnExit) {
                    out << engine_.prompt() << std::flush;
                    if (std::getline(in, line)) {
                        const auto ans = engine_.execute_line(line);
                        out << ans.text;
                    }
                }
            }
            break;
        }
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        const auto res = engine_.execute_line(line);
        out << res.text;
        if (res.exit_session) {
            break;
        }
    }
    return 0;
}

int Console::run() {
    if (isatty(STDIN_FILENO) == 0 || isatty(STDOUT_FILENO) == 0) {
        return run_non_interactive(std::cin, std::cout);
    }

    TermiosGuard guard(STDIN_FILENO);
    if (!guard.active()) {
        return run_non_interactive(std::cin, std::cout);
    }

    std::string buffer;
    std::size_t cursor = 0;
    std::size_t history_index = history_.size();
    bool last_was_tab = false;

    write_all(STDOUT_FILENO, engine_.prompt());

    while (true) {
        char ch = 0;
        const ssize_t n = read(STDIN_FILENO, &ch, 1);
        if (n <= 0) {
            // EOF: trigger save prompt if in EXEC, else exit cleanly.
            write_all(STDOUT_FILENO, "\n");
            if (engine_.pending_prompt() == PendingPrompt::None &&
                engine_.context() == CliContext::Exec) {
                const auto res = engine_.execute_line("exit");
                write_all(STDOUT_FILENO, res.text);
                if (res.exit_session) {
                    break;
                }
                write_all(STDOUT_FILENO, engine_.prompt());
                continue;
            }
            break;
        }

        // Single-char confirmation prompts (SaveOnExit / EraseConfirm).
        if (engine_.pending_prompt() != PendingPrompt::None) {
            if (ch == '\r' || ch == '\n') {
                write_all(STDOUT_FILENO, "\n");
                continue;
            }
            std::string ans(1, ch);
            write_all(STDOUT_FILENO, ans + "\n");
            const auto res = engine_.execute_line(ans);
            write_all(STDOUT_FILENO, res.text);
            if (res.exit_session) {
                break;
            }
            buffer.clear();
            cursor = 0;
            write_all(STDOUT_FILENO, engine_.prompt());
            continue;
        }

        if (ch == '\r' || ch == '\n') {
            last_was_tab = false;
            write_all(STDOUT_FILENO, "\n");
            add_history(buffer);
            history_index = history_.size();
            const auto res = engine_.execute_line(buffer);
            buffer.clear();
            cursor = 0;
            write_all(STDOUT_FILENO, res.text);
            if (res.exit_session) {
                break;
            }
            write_all(STDOUT_FILENO, engine_.prompt());
            continue;
        }

        if (ch == 0x03) { // Ctrl-C: discard current line
            last_was_tab = false;
            buffer.clear();
            cursor = 0;
            history_index = history_.size();
            write_all(STDOUT_FILENO, "^C\n" + engine_.prompt());
            continue;
        }

        if (ch == 0x1a) { // Ctrl-Z: exit one context level
            last_was_tab = false;
            buffer.clear();
            cursor = 0;
            write_all(STDOUT_FILENO, "\n");
            const auto res = engine_.handle_ctrl_z();
            write_all(STDOUT_FILENO, res.text);
            if (res.exit_session) {
                break;
            }
            write_all(STDOUT_FILENO, engine_.prompt());
            continue;
        }

        if (ch == 0x15) { // Ctrl-U: kill line
            last_was_tab = false;
            buffer.clear();
            cursor = 0;
            redraw_line(STDOUT_FILENO, engine_.prompt(), buffer, cursor);
            continue;
        }

        if (ch == 0x7f || ch == 0x08) { // Backspace
            last_was_tab = false;
            if (cursor > 0) {
                buffer.erase(cursor - 1, 1);
                --cursor;
                redraw_line(STDOUT_FILENO, engine_.prompt(), buffer, cursor);
            }
            continue;
        }

        if (ch == '?') { // Inline context help
            last_was_tab = false;
            write_all(STDOUT_FILENO, "?\n" + engine_.help_for(buffer));
            redraw_line(STDOUT_FILENO, engine_.prompt(), buffer, cursor);
            continue;
        }

        if (ch == '\t') { // Tab completion
            const auto matches = engine_.complete(buffer);
            if (matches.size() == 1) {
                const auto last_space = buffer.find_last_of(" \t");
                const std::string prefix =
                    (last_space == std::string::npos) ? "" : buffer.substr(0, last_space + 1);
                buffer = prefix + matches[0] + " ";
                cursor = buffer.size();
                redraw_line(STDOUT_FILENO, engine_.prompt(), buffer, cursor);
                last_was_tab = false;
            } else if (matches.size() > 1) {
                const std::string lcp = longest_common_prefix(matches);
                const auto last_space = buffer.find_last_of(" \t");
                const std::string prefix =
                    (last_space == std::string::npos) ? "" : buffer.substr(0, last_space + 1);
                const std::string current =
                    (last_space == std::string::npos) ? buffer : buffer.substr(last_space + 1);
                if (lcp.size() > current.size()) {
                    buffer = prefix + lcp;
                    cursor = buffer.size();
                    redraw_line(STDOUT_FILENO, engine_.prompt(), buffer, cursor);
                    last_was_tab = false;
                } else if (last_was_tab) {
                    std::ostringstream oss;
                    oss << '\n';
                    for (const auto& m : matches) {
                        oss << "  " << m << '\n';
                    }
                    write_all(STDOUT_FILENO, oss.str());
                    redraw_line(STDOUT_FILENO, engine_.prompt(), buffer, cursor);
                    last_was_tab = false;
                } else {
                    last_was_tab = true;
                }
            }
            continue;
        }

        if (ch == 0x1b) { // Escape sequence (arrows, Delete)
            last_was_tab = false;
            char seq1 = 0;
            char seq2 = 0;
            if (read(STDIN_FILENO, &seq1, 1) <= 0) {
                continue;
            }
            if (seq1 == '[') {
                if (read(STDIN_FILENO, &seq2, 1) <= 0) {
                    continue;
                }
                if (seq2 == 'A') { // Up arrow
                    if (history_index > 0) {
                        --history_index;
                        buffer = history_[history_index];
                        cursor = buffer.size();
                        redraw_line(STDOUT_FILENO, engine_.prompt(), buffer, cursor);
                    }
                } else if (seq2 == 'B') { // Down arrow
                    if (history_index + 1 < history_.size()) {
                        ++history_index;
                        buffer = history_[history_index];
                    } else {
                        history_index = history_.size();
                        buffer.clear();
                    }
                    cursor = buffer.size();
                    redraw_line(STDOUT_FILENO, engine_.prompt(), buffer, cursor);
                } else if (seq2 == 'C') { // Right arrow
                    if (cursor < buffer.size()) {
                        ++cursor;
                        redraw_line(STDOUT_FILENO, engine_.prompt(), buffer, cursor);
                    }
                } else if (seq2 == 'D') { // Left arrow
                    if (cursor > 0) {
                        --cursor;
                        redraw_line(STDOUT_FILENO, engine_.prompt(), buffer, cursor);
                    }
                } else if (seq2 == '3') { // Delete key: ESC [ 3 ~
                    char tilde = 0;
                    if (read(STDIN_FILENO, &tilde, 1) > 0 && tilde == '~' &&
                        cursor < buffer.size()) {
                        buffer.erase(cursor, 1);
                        redraw_line(STDOUT_FILENO, engine_.prompt(), buffer, cursor);
                    }
                }
            }
            continue;
        }

        if (std::isprint(static_cast<unsigned char>(ch)) != 0) {
            last_was_tab = false;
            buffer.insert(cursor, 1, ch);
            ++cursor;
            redraw_line(STDOUT_FILENO, engine_.prompt(), buffer, cursor);
        }
    }

    save_history();
    return 0;
}

} // namespace hp6108
