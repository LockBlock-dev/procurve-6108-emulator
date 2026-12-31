#include "cli.hpp"

#include "config_io.hpp"
#include "render.hpp"

#include <algorithm>
#include <cctype>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace hp6108 {

namespace {

std::string to_lower(std::string s) {
    std::ranges::transform(s, s.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

std::vector<std::string> prefix_matches(const std::string& token,
                                        const std::vector<std::string>& keywords) {
    const std::string needle = to_lower(token);
    std::vector<std::string> matches;
    for (const auto& kw : keywords) {
        if (to_lower(kw).starts_with(needle)) {
            matches.push_back(kw);
        }
    }
    return matches;
}

enum class MatchKind : std::uint8_t {
    Exact,
    Ambiguous,
    None,
};

struct MatchResult {
    MatchKind kind = MatchKind::None;
    std::string resolved;
    std::vector<std::string> candidates;
};

MatchResult resolve_keyword(const std::string& token, const std::vector<std::string>& keywords) {
    const std::string needle = to_lower(token);
    for (const auto& kw : keywords) {
        if (to_lower(kw) == needle) {
            return {MatchKind::Exact, kw, {kw}};
        }
    }
    auto matches = prefix_matches(token, keywords);
    if (matches.size() == 1) {
        return {MatchKind::Exact, matches[0], std::move(matches)};
    }
    if (matches.size() > 1) {
        return {MatchKind::Ambiguous, {}, std::move(matches)};
    }
    return {MatchKind::None, {}, {}};
}

std::string invalid_msg(const std::string& token) {
    return std::string(messages::kInvalidInputPrefix) + token + "\n";
}

std::string ambiguous_msg(const std::string& token, const std::vector<std::string>& candidates) {
    std::ostringstream oss;
    oss << messages::kAmbiguousInputPrefix << token << " (";
    for (std::size_t i = 0; i < candidates.size(); ++i) {
        if (i > 0) {
            oss << ", ";
        }
        oss << candidates[i];
    }
    oss << ")\n";
    return oss.str();
}

bool parse_uint16(const std::string& s, uint16_t& out) {
    if (s.empty()) {
        return false;
    }
    int value = 0;
    for (char c : s) {
        if (std::isdigit(static_cast<unsigned char>(c)) == 0) {
            return false;
        }
        value = (value * 10) + (c - '0');
        if (std::cmp_greater(value, Limits::kMaxVid)) {
            return false;
        }
    }
    if (!is_valid_vid(value)) {
        return false;
    }
    out = static_cast<uint16_t>(value);
    return true;
}

} // namespace

std::vector<std::string> tokenize(const std::string& line) {
    std::vector<std::string> tokens;
    std::istringstream iss(line);
    std::string tok;
    while (iss >> tok) {
        tokens.push_back(std::move(tok));
    }
    return tokens;
}

CliEngine::CliEngine(Backend& backend, std::filesystem::path startup_path, Limits limits)
    : backend_(backend), startup_path_(std::move(startup_path)), limits_(std::move(limits)),
      running_(VlanState::factory_default()), startup_(VlanState::factory_default()) {}

Status CliEngine::initialize() {
    VlanState loaded;
    auto load_status = load_startup_config(startup_path_, loaded);
    if (!load_status.ok) {
        return load_status;
    }
    startup_ = loaded;
    running_ = std::move(loaded);
    context_ = CliContext::Exec;
    current_vlan_ = Limits::kDefaultVid;
    pending_prompt_ = PendingPrompt::None;
    return apply_running_to_backend();
}

std::string CliEngine::prompt() const {
    if (pending_prompt_ == PendingPrompt::SaveOnExit) {
        return messages::kSavePrompt;
    }
    if (pending_prompt_ == PendingPrompt::EraseConfirm) {
        return messages::kErasePrompt;
    }
    switch (context_) {
    case CliContext::Exec:
        return messages::kPromptExec;
    case CliContext::Config:
        return messages::kPromptConfig;
    case CliContext::Vlan:
        return format_vlan_prompt(current_vlan_);
    }
    return messages::kPromptExec;
}

Status CliEngine::apply_running_to_backend() {
    const auto res = backend_.apply(running_, limits_);
    if (!res.ok) {
        return Status::failure(res.message);
    }
    return Status::success();
}

std::vector<std::string> CliEngine::top_level_keywords() const {
    switch (context_) {
    case CliContext::Exec:
        return {"configure", "exit", "show"};
    case CliContext::Config:
        return {"boot", "erase", "exit", "no", "reload", "vlan", "write"};
    case CliContext::Vlan:
        return {"exit", "no", "tagged", "untagged"};
    }
    return {};
}

std::vector<std::string> CliEngine::complete(const std::string& buffer) const {
    const bool ends_with_space =
        !buffer.empty() && std::isspace(static_cast<unsigned char>(buffer.back())) != 0;
    const auto tokens = tokenize(buffer);

    if (tokens.empty()) {
        return top_level_keywords();
    }

    if (tokens.size() == 1 && !ends_with_space) {
        return prefix_matches(tokens[0], top_level_keywords());
    }

    const auto first = resolve_keyword(tokens[0], top_level_keywords());
    if (first.kind != MatchKind::Exact) {
        return {};
    }

    std::vector<std::string> subkeywords;
    if (context_ == CliContext::Exec && first.resolved == "show") {
        subkeywords = {"config", "running-config", "vlan", "vlans"};
    } else if (context_ == CliContext::Config && first.resolved == "no") {
        subkeywords = {"vlan"};
    } else if (context_ == CliContext::Config && first.resolved == "erase") {
        subkeywords = {"startup-config"};
    } else if (context_ == CliContext::Config && first.resolved == "write") {
        subkeywords = {"memory"};
    } else if (context_ == CliContext::Vlan && first.resolved == "no") {
        subkeywords = {"tagged", "untagged"};
    } else {
        return {};
    }

    if (tokens.size() == 1 && ends_with_space) {
        return subkeywords;
    }
    if (tokens.size() == 2 && !ends_with_space) {
        return prefix_matches(tokens[1], subkeywords);
    }
    return {};
}

std::string CliEngine::help_for(const std::string& buffer) const {
    const auto items = complete(buffer);
    if (items.empty()) {
        return "  <cr>\n";
    }
    std::ostringstream oss;
    for (const auto& item : items) {
        oss << "  " << item << '\n';
    }
    return oss.str();
}

CommandOutput CliEngine::handle_ctrl_z() {
    if (pending_prompt_ != PendingPrompt::None) {
        return {};
    }
    switch (context_) {
    case CliContext::Vlan:
        context_ = CliContext::Config;
        return {};
    case CliContext::Config:
        context_ = CliContext::Exec;
        return {};
    case CliContext::Exec:
        pending_prompt_ = PendingPrompt::SaveOnExit;
        return {};
    }
    return {};
}

CommandOutput CliEngine::handle_pending_prompt(const std::string& line) {
    const auto trimmed = tokenize(line);
    const char ch =
        trimmed.empty() || trimmed[0].empty()
            ? '\0'
            : static_cast<char>(std::tolower(static_cast<unsigned char>(trimmed[0][0])));

    if (pending_prompt_ == PendingPrompt::SaveOnExit) {
        if (ch == 'y') {
            const auto save_status = save_startup_config(startup_path_, running_);
            if (!save_status.ok) {
                pending_prompt_ = PendingPrompt::None;
                return {"Error saving startup-config: " + save_status.message + "\n", false};
            }
            startup_ = running_;
            pending_prompt_ = PendingPrompt::None;
            return {{}, true};
        }
        if (ch == 'n') {
            pending_prompt_ = PendingPrompt::None;
            return {{}, true};
        }
        return {"Please answer 'y' or 'n'.\n", false};
    }

    if (pending_prompt_ == PendingPrompt::EraseConfirm) {
        if (ch == 'y') {
            const auto def = VlanState::factory_default();
            const auto save_status = save_startup_config(startup_path_, def);
            if (!save_status.ok) {
                pending_prompt_ = PendingPrompt::None;
                return {"Error erasing startup-config: " + save_status.message + "\n", false};
            }
            startup_ = def;
            running_ = def;
            context_ = CliContext::Exec;
            current_vlan_ = Limits::kDefaultVid;
            pending_prompt_ = PendingPrompt::None;
            const auto apply_status = apply_running_to_backend();
            std::string out = std::string(messages::kRebooting) + "\n";
            if (!apply_status.ok) {
                out += "Backend error: " + apply_status.message + "\n";
            }
            return {out, false};
        }
        if (ch == 'n') {
            pending_prompt_ = PendingPrompt::None;
            return {{}, false};
        }
        return {"Please answer 'y' or 'n'.\n", false};
    }

    return {};
}

CommandOutput CliEngine::execute_line(const std::string& line) {
    if (pending_prompt_ != PendingPrompt::None) {
        return handle_pending_prompt(line);
    }

    const auto tokens = tokenize(line);
    if (tokens.empty()) {
        return {};
    }

    if (tokens.back() == "?") {
        std::string prefix;
        for (std::size_t i = 0; i + 1 < tokens.size(); ++i) {
            if (i > 0) {
                prefix += ' ';
            }
            prefix += tokens[i];
        }
        if (!prefix.empty()) {
            prefix += ' ';
        }
        return {help_for(prefix), false};
    }

    switch (context_) {
    case CliContext::Exec:
        return dispatch_exec(tokens);
    case CliContext::Config:
        return dispatch_config(tokens);
    case CliContext::Vlan:
        return dispatch_vlan(tokens);
    }
    return {};
}

CommandOutput CliEngine::dispatch_exec(const std::vector<std::string>& tokens) {
    const auto cmd = resolve_keyword(tokens[0], top_level_keywords());
    if (cmd.kind == MatchKind::Ambiguous) {
        return {ambiguous_msg(tokens[0], cmd.candidates), false};
    }
    if (cmd.kind == MatchKind::None) {
        return {invalid_msg(tokens[0]), false};
    }

    if (cmd.resolved == "configure") {
        if (tokens.size() > 1) {
            return {invalid_msg(tokens[1]), false};
        }
        context_ = CliContext::Config;
        return {};
    }

    if (cmd.resolved == "exit") {
        if (tokens.size() > 1) {
            return {invalid_msg(tokens[1]), false};
        }
        pending_prompt_ = PendingPrompt::SaveOnExit;
        return {};
    }

    if (cmd.resolved == "show") {
        if (tokens.size() < 2) {
            return {invalid_msg("show"), false};
        }
        const std::vector<std::string> show_cmds{"config", "running-config", "vlan", "vlans"};
        const auto sub = resolve_keyword(tokens[1], show_cmds);
        if (sub.kind == MatchKind::Ambiguous) {
            return {ambiguous_msg(tokens[1], sub.candidates), false};
        }
        if (sub.kind == MatchKind::None) {
            return {invalid_msg(tokens[1]), false};
        }

        if (sub.resolved == "vlans") {
            if (tokens.size() > 2) {
                return {invalid_msg(tokens[2]), false};
            }
            return {render_vlans(running_), false};
        }
        if (sub.resolved == "vlan") {
            if (tokens.size() != 3) {
                return {invalid_msg(tokens.size() < 3 ? "vlan" : tokens[3]), false};
            }
            uint16_t vid = 0;
            if (!parse_uint16(tokens[2], vid)) {
                return {invalid_msg(tokens[2]), false};
            }
            return {render_vlan_detail(running_, vid, limits_), false};
        }
        if (sub.resolved == "running-config") {
            if (tokens.size() > 2) {
                return {invalid_msg(tokens[2]), false};
            }
            return {render_config(running_), false};
        }
        if (sub.resolved == "config") {
            if (tokens.size() > 2) {
                return {invalid_msg(tokens[2]), false};
            }
            return {render_config(startup_), false};
        }
    }

    return {invalid_msg(tokens[0]), false};
}

CommandOutput CliEngine::dispatch_config(const std::vector<std::string>& tokens) {
    const auto cmd = resolve_keyword(tokens[0], top_level_keywords());
    if (cmd.kind == MatchKind::Ambiguous) {
        return {ambiguous_msg(tokens[0], cmd.candidates), false};
    }
    if (cmd.kind == MatchKind::None) {
        return {invalid_msg(tokens[0]), false};
    }

    if (cmd.resolved == "exit") {
        if (tokens.size() > 1) {
            return {invalid_msg(tokens[1]), false};
        }
        context_ = CliContext::Exec;
        return {};
    }

    if (cmd.resolved == "vlan") {
        if (tokens.size() != 2) {
            return {invalid_msg(tokens.size() < 2 ? "vlan" : tokens[2]), false};
        }
        uint16_t vid = 0;
        if (!parse_uint16(tokens[1], vid)) {
            return {invalid_msg(tokens[1]), false};
        }
        const auto st = running_.create_or_ensure_vlan(vid);
        if (!st.ok) {
            return {st.message + "\n", false};
        }
        current_vlan_ = vid;
        context_ = CliContext::Vlan;
        const auto apply_st = apply_running_to_backend();
        if (!apply_st.ok) {
            return {"Backend error: " + apply_st.message + "\n", false};
        }
        return {};
    }

    if (cmd.resolved == "no") {
        if (tokens.size() < 2) {
            return {invalid_msg("no"), false};
        }
        const auto sub = resolve_keyword(tokens[1], {"vlan"});
        if (sub.kind != MatchKind::Exact) {
            return {invalid_msg(tokens[1]), false};
        }
        if (tokens.size() != 3) {
            return {invalid_msg(tokens.size() < 3 ? "vlan" : tokens[3]), false};
        }
        uint16_t vid = 0;
        if (!parse_uint16(tokens[2], vid)) {
            return {invalid_msg(tokens[2]), false};
        }
        const auto st = running_.delete_vlan(vid);
        if (!st.ok) {
            return {st.message + "\n", false};
        }
        const auto apply_st = apply_running_to_backend();
        if (!apply_st.ok) {
            return {"Backend error: " + apply_st.message + "\n", false};
        }
        return {};
    }

    if (cmd.resolved == "write") {
        if (tokens.size() != 2) {
            return {invalid_msg(tokens.size() < 2 ? "write" : tokens[2]), false};
        }
        const auto sub = resolve_keyword(tokens[1], {"memory"});
        if (sub.kind != MatchKind::Exact) {
            return {invalid_msg(tokens[1]), false};
        }
        const auto save_st = save_startup_config(startup_path_, running_);
        if (!save_st.ok) {
            return {"Error saving startup-config: " + save_st.message + "\n", false};
        }
        startup_ = running_;
        return {};
    }

    if (cmd.resolved == "erase") {
        if (tokens.size() != 2) {
            return {invalid_msg(tokens.size() < 2 ? "erase" : tokens[2]), false};
        }
        const auto sub = resolve_keyword(tokens[1], {"startup-config"});
        if (sub.kind != MatchKind::Exact) {
            return {invalid_msg(tokens[1]), false};
        }
        pending_prompt_ = PendingPrompt::EraseConfirm;
        return {};
    }

    if (cmd.resolved == "reload" || cmd.resolved == "boot") {
        if (tokens.size() > 1) {
            return {invalid_msg(tokens[1]), false};
        }
        VlanState reloaded;
        const auto load_st = load_startup_config(startup_path_, reloaded);
        if (!load_st.ok) {
            return {"Error loading startup-config: " + load_st.message + "\n", false};
        }
        startup_ = reloaded;
        running_ = std::move(reloaded);
        context_ = CliContext::Exec;
        current_vlan_ = Limits::kDefaultVid;
        const auto apply_st = apply_running_to_backend();
        std::string out = std::string(messages::kRebooting) + "\n";
        if (!apply_st.ok) {
            out += "Backend error: " + apply_st.message + "\n";
        }
        return {out, false};
    }

    return {invalid_msg(tokens[0]), false};
}

CommandOutput CliEngine::dispatch_vlan(const std::vector<std::string>& tokens) {
    const auto cmd = resolve_keyword(tokens[0], top_level_keywords());
    if (cmd.kind == MatchKind::Ambiguous) {
        return {ambiguous_msg(tokens[0], cmd.candidates), false};
    }
    if (cmd.kind == MatchKind::None) {
        return {invalid_msg(tokens[0]), false};
    }

    if (cmd.resolved == "exit") {
        if (tokens.size() > 1) {
            return {invalid_msg(tokens[1]), false};
        }
        context_ = CliContext::Config;
        return {};
    }

    if (cmd.resolved == "tagged" || cmd.resolved == "untagged") {
        if (tokens.size() != 2) {
            return {invalid_msg(tokens.size() < 2 ? cmd.resolved : tokens[2]), false};
        }
        std::vector<int> ports;
        const auto parse_st = parse_port_list(tokens[1], ports);
        if (!parse_st.ok) {
            return {parse_st.message + "\n", false};
        }
        const auto st = (cmd.resolved == "tagged") ? running_.add_tagged(current_vlan_, ports)
                                                   : running_.add_untagged(current_vlan_, ports);
        if (!st.ok) {
            return {st.message + "\n", false};
        }
        const auto apply_st = apply_running_to_backend();
        if (!apply_st.ok) {
            return {"Backend error: " + apply_st.message + "\n", false};
        }
        return {};
    }

    if (cmd.resolved == "no") {
        if (tokens.size() < 2) {
            return {invalid_msg("no"), false};
        }
        const auto sub = resolve_keyword(tokens[1], {"tagged", "untagged"});
        if (sub.kind == MatchKind::Ambiguous) {
            return {ambiguous_msg(tokens[1], sub.candidates), false};
        }
        if (sub.kind == MatchKind::None) {
            return {invalid_msg(tokens[1]), false};
        }
        if (tokens.size() != 3) {
            return {invalid_msg(tokens.size() < 3 ? sub.resolved : tokens[3]), false};
        }
        std::vector<int> ports;
        const auto parse_st = parse_port_list(tokens[2], ports);
        if (!parse_st.ok) {
            return {parse_st.message + "\n", false};
        }
        const auto st = (sub.resolved == "tagged") ? running_.remove_tagged(current_vlan_, ports)
                                                   : running_.remove_untagged(current_vlan_, ports);
        if (!st.ok) {
            return {st.message + "\n", false};
        }
        const auto apply_st = apply_running_to_backend();
        if (!apply_st.ok) {
            return {"Backend error: " + apply_st.message + "\n", false};
        }
        return {};
    }

    return {invalid_msg(tokens[0]), false};
}

} // namespace hp6108
