#include "state.hpp"

#include <algorithm>
#include <charconv>
#include <iterator>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace hp6108 {

namespace {

/// Parses a strictly numeric token into `out_port` (no sign, no spaces, no
/// other characters). Returns false on empty input or any non-digit.
bool parse_numeric_token(std::string_view token, int& out_value) {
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
    out_value = value;
    return true;
}

} // namespace

bool is_valid_port(int port) { return port >= 1 && port <= Limits::kNumPorts; }

bool is_valid_vid(int vid) {
    return std::cmp_greater_equal(vid, Limits::kMinVid) &&
           std::cmp_less_equal(vid, Limits::kMaxVid);
}

Status parse_port_list(const std::string& spec, std::vector<int>& out_ports) {
    out_ports.clear();
    if (spec.empty()) {
        return Status::failure("Empty port list");
    }

    std::set<int> ports;
    std::string_view rest(spec);
    while (true) {
        const std::size_t comma = rest.find(',');
        const std::string_view token = rest.substr(0, comma);
        if (token.empty()) {
            return Status::failure("Empty port list item");
        }

        const std::size_t dash = token.find('-');
        if (dash == std::string_view::npos) {
            int port = 0;
            if (!parse_numeric_token(token, port)) {
                return Status::failure("Invalid port: " + std::string(token));
            }
            if (!is_valid_port(port)) {
                return Status::failure("Port out of range: " + std::string(token));
            }
            ports.insert(port);
        } else {
            int low = 0;
            int high = 0;
            if (!parse_numeric_token(token.substr(0, dash), low) ||
                !parse_numeric_token(token.substr(dash + 1), high)) {
                return Status::failure("Invalid port range: " + std::string(token));
            }
            if (low > high) {
                return Status::failure("Descending port range: " + std::string(token));
            }
            if (!is_valid_port(low) || !is_valid_port(high)) {
                return Status::failure("Port range out of bounds: " + std::string(token));
            }
            for (int port = low; port <= high; ++port) {
                ports.insert(port);
            }
        }

        if (comma == std::string_view::npos) {
            break;
        }
        rest.remove_prefix(comma + 1);
    }

    out_ports.assign(ports.begin(), ports.end());
    return Status::success();
}

std::string format_port_list(const std::set<int>& ports) {
    std::string out;
    auto it = ports.begin();
    while (it != ports.end()) {
        const int start = *it;
        auto last = it;
        while (last != ports.end()) {
            auto next = std::next(last);
            if (next == ports.end() || *next != *last + 1) {
                break;
            }
            last = next;
        }
        if (!out.empty()) {
            out += ',';
        }
        out += std::to_string(start);
        if (*last != start) {
            out += '-';
            out += std::to_string(*last);
        }
        it = std::next(last);
    }
    return out;
}

VlanState::VlanState() = default;

VlanState VlanState::factory_default() {
    VlanState state;
    VlanEntry entry;
    entry.id = Limits::kDefaultVid;
    entry.name = Limits::kDefaultVlanName;
    for (int port = 1; port <= Limits::kNumPorts; ++port) {
        entry.untagged_ports.insert(port);
    }
    state.vlans_.emplace(entry.id, std::move(entry));
    state.ip_config_line_ = Limits::kDefaultIpConfig;
    return state;
}

bool VlanState::has_vlan(uint16_t vid) const noexcept { return vlans_.contains(vid); }

const VlanEntry* VlanState::find_vlan(uint16_t vid) const noexcept {
    const auto it = vlans_.find(vid);
    return it == vlans_.end() ? nullptr : &it->second;
}

std::optional<uint16_t> VlanState::untagged_vlan_for_port(int port) const noexcept {
    for (const auto& vlan : vlans_) {
        if (vlan.second.untagged_ports.contains(port)) {
            return vlan.first;
        }
    }
    return std::nullopt;
}

std::vector<uint16_t> VlanState::tagged_vlans_for_port(int port) const {
    std::vector<uint16_t> result;
    for (const auto& vlan : vlans_) {
        if (vlan.second.tagged_ports.contains(port)) {
            result.push_back(vlan.first);
        }
    }
    return result;
}

PortMode VlanState::port_mode_in_vlan(uint16_t vid, int port) const noexcept {
    const VlanEntry* entry = find_vlan(vid);
    if (entry == nullptr) {
        return PortMode::None;
    }
    if (entry->untagged_ports.contains(port)) {
        return PortMode::Untagged;
    }
    if (entry->tagged_ports.contains(port)) {
        return PortMode::Tagged;
    }
    return PortMode::None;
}

bool VlanState::port_has_any_membership(int port) const noexcept {
    return std::ranges::any_of(vlans_, [port](const auto& vlan) {
        const VlanEntry& entry = vlan.second;
        return entry.untagged_ports.contains(port) || entry.tagged_ports.contains(port);
    });
}

Status VlanState::create_or_ensure_vlan(uint16_t vid) {
    if (!is_valid_vid(vid)) {
        return Status::failure("Invalid VLAN ID");
    }
    if (has_vlan(vid)) {
        return Status::success();
    }
    if (vlan_count() >= static_cast<std::size_t>(Limits::kMaxVlans)) {
        return Status::failure("Maximum number of VLANs reached");
    }
    VlanEntry entry;
    entry.id = vid;
    entry.name = "VLAN" + std::to_string(vid);
    vlans_.emplace(vid, std::move(entry));
    return Status::success();
}

Status VlanState::delete_vlan(uint16_t vid) {
    if (vid == Limits::kDefaultVid) {
        return Status::failure("Cannot delete the default VLAN");
    }
    const VlanEntry* entry = find_vlan(vid);
    if (entry == nullptr) {
        return Status::failure("VLAN not found");
    }
    if (!entry->untagged_ports.empty() || !entry->tagged_ports.empty()) {
        return Status::failure("VLAN still has ports assigned");
    }
    vlans_.erase(vid);
    return Status::success();
}

Status VlanState::add_untagged(uint16_t vid, const std::vector<int>& ports) {
    auto it = vlans_.find(vid);
    if (it == vlans_.end()) {
        return Status::failure("VLAN not found");
    }
    for (int port : ports) {
        if (!is_valid_port(port)) {
            return Status::failure("Invalid port");
        }
    }
    for (int port : ports) {
        // Atomically move the port out of any previous untagged VLAN ...
        for (auto& vlan : vlans_) {
            vlan.second.untagged_ports.erase(port);
        }
        // ... and clear a conflicting tagged membership in the target VLAN.
        it->second.tagged_ports.erase(port);
        it->second.untagged_ports.insert(port);
    }
    return Status::success();
}

Status VlanState::add_tagged(uint16_t vid, const std::vector<int>& ports) {
    auto it = vlans_.find(vid);
    if (it == vlans_.end()) {
        return Status::failure("VLAN not found");
    }
    for (int port : ports) {
        if (!is_valid_port(port)) {
            return Status::failure("Invalid port");
        }
        if (it->second.untagged_ports.contains(port)) {
            return Status::failure("Port is untagged in this VLAN");
        }
    }
    for (int port : ports) {
        it->second.tagged_ports.insert(port);
    }
    return Status::success();
}

Status VlanState::remove_untagged(uint16_t vid, const std::vector<int>& ports) {
    auto it = vlans_.find(vid);
    if (it == vlans_.end()) {
        return Status::failure("VLAN not found");
    }
    for (int port : ports) {
        if (!is_valid_port(port)) {
            return Status::failure("Invalid port");
        }
    }

    if (vid == Limits::kDefaultVid) {
        // Removing a port from the default VLAN orphans it unless it keeps a
        // tagged membership elsewhere; validate the whole list before any
        // mutation so a rejected call leaves the state untouched.
        for (int port : ports) {
            if (!it->second.untagged_ports.contains(port)) {
                continue;
            }
            if (tagged_vlans_for_port(port).empty()) {
                return Status::failure("Port would lose all VLAN memberships");
            }
        }
        for (int port : ports) {
            it->second.untagged_ports.erase(port);
        }
        return Status::success();
    }

    // Non-default VLAN: each removed port falls back to untagged DEFAULT_VLAN.
    for (int port : ports) {
        if (it->second.untagged_ports.erase(port) == 0) {
            continue;
        }
        auto default_it = vlans_.find(Limits::kDefaultVid);
        if (default_it == vlans_.end()) {
            VlanEntry default_entry;
            default_entry.id = Limits::kDefaultVid;
            default_entry.name = Limits::kDefaultVlanName;
            default_it = vlans_.emplace(Limits::kDefaultVid, std::move(default_entry)).first;
        }
        default_it->second.untagged_ports.insert(port);
    }
    return Status::success();
}

Status VlanState::remove_tagged(uint16_t vid, const std::vector<int>& ports) {
    auto it = vlans_.find(vid);
    if (it == vlans_.end()) {
        return Status::failure("VLAN not found");
    }
    for (int port : ports) {
        if (!is_valid_port(port)) {
            return Status::failure("Invalid port");
        }
    }

    // Pre-check: no port currently tagged in `vid` may be left with zero
    // memberships (no untagged VLAN and no other tagged VLAN) once removed.
    for (int port : ports) {
        if (!it->second.tagged_ports.contains(port)) {
            continue;
        }
        bool keeps_membership = false;
        for (const auto& vlan : vlans_) {
            const VlanEntry& other = vlan.second;
            if (other.untagged_ports.contains(port)) {
                keeps_membership = true;
                break;
            }
            if (vlan.first != vid && other.tagged_ports.contains(port)) {
                keeps_membership = true;
                break;
            }
        }
        if (!keeps_membership) {
            return Status::failure("Port would lose all VLAN memberships");
        }
    }

    for (int port : ports) {
        it->second.tagged_ports.erase(port);
    }
    return Status::success();
}

void VlanState::replace_vlans(std::map<uint16_t, VlanEntry> vlans) { vlans_ = std::move(vlans); }

} // namespace hp6108
