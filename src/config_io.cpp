#include "config_io.hpp"

#include "render.hpp"

#include <charconv>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace hp6108 {

namespace {

std::string trim_line(const std::string& line) {
    std::size_t begin = 0;
    std::size_t end = line.size();
    while (begin < end && (line[begin] == ' ' || line[begin] == '\t')) {
        ++begin;
    }
    while (end > begin && (line[end - 1] == ' ' || line[end - 1] == '\t')) {
        --end;
    }
    return line.substr(begin, end - begin);
}

std::vector<std::string> split_words(const std::string& line) {
    std::vector<std::string> words;
    std::istringstream in(line);
    std::string word;
    while (in >> word) {
        words.push_back(word);
    }
    return words;
}

/// Parses a strictly numeric VLAN-id token (no sign, no spaces, no other
/// characters). Range validity is checked by the caller via is_valid_vid().
bool parse_vid_token(const std::string& token, int& out_vid) {
    if (token.empty()) {
        return false;
    }
    for (const char c : token) {
        if (c < '0' || c > '9') {
            return false;
        }
    }
    int value = 0;
    const char* first = token.data();
    const std::from_chars_result result = std::from_chars(first, first + token.size(), value);
    if (result.ec != std::errc() || result.ptr != first + token.size()) {
        return false;
    }
    out_vid = value;
    return true;
}

} // namespace

Status parse_config(const std::string& text, VlanState& out_state) {
    // Start from an empty VLAN map and the default IP config line; `vlan`
    // blocks and `ip address` lines replace parts of it.
    VlanState parsed;
    std::map<uint16_t, VlanEntry> vlans;
    std::optional<uint16_t> current_vid;

    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        const std::string trimmed = trim_line(line);
        if (trimmed.empty()) {
            continue;
        }
        const std::vector<std::string> words = split_words(trimmed);

        if (!current_vid.has_value()) {
            if (words.size() != 2 || words[0] != "vlan") {
                return Status::failure("Invalid configuration line: " + trimmed);
            }
            int vid_int = 0;
            if (!parse_vid_token(words[1], vid_int) || !is_valid_vid(vid_int)) {
                return Status::failure("Invalid VLAN ID: " + words[1]);
            }
            const auto vid = static_cast<uint16_t>(vid_int);
            auto it = vlans.find(vid);
            if (it == vlans.end()) {
                VlanEntry entry;
                entry.id = vid;
                vlans.emplace(vid, std::move(entry));
            }
            current_vid = vid;
            continue;
        }

        const uint16_t vid = *current_vid;
        VlanEntry& entry = vlans.at(vid);

        if (words[0] == "exit") {
            if (words.size() != 1) {
                return Status::failure("Invalid configuration line: " + trimmed);
            }
            current_vid.reset();
        } else if (words[0] == "name") {
            // `name "<name>"`: the value may contain spaces, so parse the raw
            // remainder of the line and require surrounding quotes.
            const std::size_t key_end = trimmed.find(' ');
            if (key_end == std::string::npos) {
                return Status::failure("Invalid configuration line: " + trimmed);
            }
            const std::string value = trim_line(trimmed.substr(key_end + 1));
            if (value.size() < 2 || value.front() != '"' || value.back() != '"') {
                return Status::failure("Invalid VLAN name: " + value);
            }
            entry.name = value.substr(1, value.size() - 2);
        } else if (words[0] == "untagged" || words[0] == "tagged") {
            if (words.size() != 2) {
                return Status::failure("Invalid configuration line: " + trimmed);
            }
            std::vector<int> ports;
            const Status status = parse_port_list(words[1], ports);
            if (!status.ok) {
                return status;
            }
            std::set<int>& target =
                words[0] == "untagged" ? entry.untagged_ports : entry.tagged_ports;
            target.insert(ports.begin(), ports.end());
        } else if (words[0] == "no" && words.size() >= 2 && words[1] == "untagged") {
            if (words.size() != 3) {
                return Status::failure("Invalid configuration line: " + trimmed);
            }
            std::vector<int> ports;
            const Status status = parse_port_list(words[2], ports);
            if (!status.ok) {
                return status;
            }
            // For VLAN 1 the renderer emits `no untagged` for every port not
            // currently untagged there; ensuring removal reproduces the state.
            for (int port : ports) {
                entry.untagged_ports.erase(port);
            }
        } else if (words[0] == "ip" && words.size() >= 2 && words[1] == "address") {
            parsed.set_ip_config_line(trimmed);
        } else {
            return Status::failure("Invalid configuration line: " + trimmed);
        }
    }

    if (current_vid.has_value()) {
        return Status::failure("Unclosed vlan block");
    }

    parsed.replace_vlans(std::move(vlans));
    out_state = std::move(parsed);
    return Status::success();
}

Status load_startup_config(const std::filesystem::path& path, VlanState& out_state) {
    std::error_code ec;
    const bool exists = std::filesystem::exists(path, ec);
    if (ec) {
        return Status::failure("Cannot access " + path.string());
    }
    if (!exists) {
        out_state = VlanState::factory_default();
        return Status::success();
    }

    std::ifstream in(path);
    if (!in) {
        return Status::failure("Cannot read " + path.string());
    }
    std::ostringstream buffer;
    buffer << in.rdbuf();
    if (in.bad()) {
        return Status::failure("Cannot read " + path.string());
    }
    return parse_config(buffer.str(), out_state);
}

Status save_startup_config(const std::filesystem::path& path, const VlanState& state) {
    const std::filesystem::path parent = path.parent_path();
    if (!parent.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(parent, ec);
        if (ec) {
            return Status::failure("Cannot create directory " + parent.string());
        }
    }

    std::ofstream out(path, std::ios::trunc);
    if (!out) {
        return Status::failure("Cannot write " + path.string());
    }
    out << render_config(state);
    out.flush();
    if (!out) {
        return Status::failure("Cannot write " + path.string());
    }
    return Status::success();
}

} // namespace hp6108
