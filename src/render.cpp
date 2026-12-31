#include "render.hpp"

#include <cstddef>
#include <set>
#include <string>

namespace hp6108 {

namespace {

// Column widths of the VLAN tables (§4.4 of PLAN.md, from same-OS samples:
// separator groups 14/12/12/5/5 dashes joined by single spaces).
constexpr std::size_t kColVlanId = 14;
constexpr std::size_t kColName = 12;
constexpr std::size_t kColStatus = 12;
constexpr std::size_t kColVoice = 5;

constexpr std::size_t kColPort = 4;
constexpr std::size_t kColMode = 12;
constexpr std::size_t kColUnknownVlan = 12;

std::string pad_right(const std::string& value, std::size_t width) {
    std::string out = value;
    if (out.size() < width) {
        out.append(width - out.size(), ' ');
    }
    return out;
}

std::string format_vlan_table_row(const std::string& vlan_id, const std::string& name,
                                  const std::string& status, const std::string& voice,
                                  const std::string& jumbo) {
    return "  " + pad_right(vlan_id, kColVlanId) + " " + pad_right(name, kColName) + " " +
           pad_right(status, kColStatus) + " " + pad_right(voice, kColVoice) + " " + jumbo;
}

} // namespace

std::string format_vlan_prompt(uint16_t vid) {
    return "HP ProCurve Switch 6108(vlan-" + std::to_string(vid) + ")# ";
}

std::string render_config(const VlanState& state) {
    std::string out;
    for (const auto& [vid, vlan] : state.vlans()) {
        out += "vlan ";
        out += std::to_string(vid);
        out += '\n';
        out += "   name \"";
        out += vlan.name;
        out += "\"\n";
        if (vid == Limits::kDefaultVid) {
            // Negative lines for the ports removed from the default VLAN.
            std::set<int> removed_ports;
            for (int port = 1; port <= Limits::kNumPorts; ++port) {
                if (!vlan.untagged_ports.contains(port)) {
                    removed_ports.insert(port);
                }
            }
            if (!removed_ports.empty()) {
                out += "   no untagged ";
                out += format_port_list(removed_ports);
                out += '\n';
            }
        }
        if (!vlan.untagged_ports.empty()) {
            out += "   untagged ";
            out += format_port_list(vlan.untagged_ports);
            out += '\n';
        }
        if (!vlan.tagged_ports.empty()) {
            out += "   tagged ";
            out += format_port_list(vlan.tagged_ports);
            out += '\n';
        }
        if (vid == Limits::kDefaultVid && !state.ip_config_line().empty()) {
            out += "   ";
            out += state.ip_config_line();
            out += '\n';
        }
        out += "   exit\n";
    }
    return out;
}

std::string render_vlans(const VlanState& state) {
    std::string out = "Status and Counters - VLAN Information\n\n";
    out += "  Maximum VLANs to support : " + std::to_string(Limits::kMaxVlans) + "\n";
    out += "  Primary VLAN : DEFAULT_VLAN\n";
    out += "  Management VLAN :\n\n";
    out += format_vlan_table_row("802.1Q VLAN ID", "Name", "Status", "Voice", "Jumbo");
    out += '\n';
    out += "  " + std::string(kColVlanId, '-') + " " + std::string(kColName, '-') + " " +
           std::string(kColStatus, '-') + " " + std::string(kColVoice, '-') + " " +
           std::string(kColVoice, '-') + "\n";
    for (const auto& [vid, vlan] : state.vlans()) {
        out += format_vlan_table_row(std::to_string(vid), vlan.name, "Port-based", "No", "No");
        out += '\n';
    }
    return out;
}

std::string render_vlan_detail(const VlanState& state, uint16_t vid, const Limits& limits) {
    const VlanEntry* vlan = state.find_vlan(vid);
    if (vlan == nullptr) {
        return "VLAN " + std::to_string(vid) + " not found\n";
    }

    std::string out = "Status and Counters - VLAN Information - VLAN ";
    out += std::to_string(vid);
    out += "\n\n";
    out += "  VLAN ID : " + std::to_string(vid) + "\n";
    out += "  Name : " + vlan->name + "\n";
    out += "  Status : Static\n";
    out += "  Unknown VLAN : ";
    out += messages::kDefaultUnknownVlan;
    out += "\n\n";

    // Per-port table; exact layout can be adjusted against real hardware output (mirrors the
    // `show vlans` table style: indented columns joined by single spaces).
    out += "  " + pad_right("Port", kColPort) + " " + pad_right("Mode", kColMode) + " " +
           pad_right("Unknown VLAN", kColUnknownVlan) + " Status\n";
    out += "  " + std::string(kColPort, '-') + " " + std::string(kColMode, '-') + " " +
           std::string(kColUnknownVlan, '-') + " -----\n";
    for (int port = 1; port <= Limits::kNumPorts; ++port) {
        const PortMode mode = state.port_mode_in_vlan(vid, port);
        const char* mode_text = "No";
        if (mode == PortMode::Untagged) {
            mode_text = "Untagged";
        } else if (mode == PortMode::Tagged) {
            mode_text = "Tagged";
        }
        const char* link_text = limits.link_up_ports.contains(port) ? "Up" : "Down";
        out += "  " + pad_right(std::to_string(port), kColPort) + " " +
               pad_right(mode_text, kColMode) + " " +
               pad_right(messages::kDefaultUnknownVlan, kColUnknownVlan) + " " + link_text + "\n";
    }
    return out;
}

} // namespace hp6108
