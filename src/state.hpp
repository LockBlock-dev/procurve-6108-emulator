#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace hp6108 {

struct Limits {
    static constexpr int kMaxVlans = 8;
    static constexpr int kNumPorts = 8;
    static constexpr uint16_t kMinVid = 1;
    static constexpr uint16_t kMaxVid = 4094;
    static constexpr uint16_t kDefaultVid = 1;
    static constexpr const char* kDefaultVlanName = "DEFAULT_VLAN";
    static constexpr const char* kDefaultIpConfig = "ip address dhcp-bootp";

    std::set<int> link_up_ports{1, 2, 3, 4};
};

struct Status {
    bool ok = true;
    std::string message;

    [[nodiscard]] static Status success() { return Status{true, {}}; }
    [[nodiscard]] static Status failure(std::string msg) { return Status{false, std::move(msg)}; }
};

enum class PortMode : std::uint8_t {
    None,
    Untagged,
    Tagged,
};

struct VlanEntry {
    uint16_t id = Limits::kDefaultVid;
    std::string name;
    std::set<int> untagged_ports;
    std::set<int> tagged_ports;

    [[nodiscard]] bool operator==(const VlanEntry& other) const = default;
};

[[nodiscard]] bool is_valid_port(int port);
[[nodiscard]] bool is_valid_vid(int vid);

/// Parses port-list syntax like "1", "1-4", "1,3,5-8".
/// Returns sorted unique port numbers in [1, 8], or failure on invalid syntax/range.
[[nodiscard]] Status parse_port_list(const std::string& spec, std::vector<int>& out_ports);

/// Formats a sorted set of port numbers as compact ranges, e.g. "1-4,6,8".
[[nodiscard]] std::string format_port_list(const std::set<int>& ports);

class VlanState {
  public:
    VlanState();

    [[nodiscard]] static VlanState factory_default();

    [[nodiscard]] const std::map<uint16_t, VlanEntry>& vlans() const noexcept { return vlans_; }
    [[nodiscard]] std::size_t vlan_count() const noexcept { return vlans_.size(); }
    [[nodiscard]] bool has_vlan(uint16_t vid) const noexcept;
    [[nodiscard]] const VlanEntry* find_vlan(uint16_t vid) const noexcept;

    [[nodiscard]] std::optional<uint16_t> untagged_vlan_for_port(int port) const noexcept;
    [[nodiscard]] std::vector<uint16_t> tagged_vlans_for_port(int port) const;
    [[nodiscard]] PortMode port_mode_in_vlan(uint16_t vid, int port) const noexcept;
    [[nodiscard]] bool port_has_any_membership(int port) const noexcept;

    [[nodiscard]] const std::string& ip_config_line() const noexcept { return ip_config_line_; }
    void set_ip_config_line(std::string line) { ip_config_line_ = std::move(line); }

    /// Ensures VLAN `vid` exists; creates it named "VLAN<vid>" if absent.
    /// Fails if `vid` is invalid or `max-vlans` (8) would be exceeded.
    [[nodiscard]] Status create_or_ensure_vlan(uint16_t vid);

    /// Deletes VLAN `vid`. Fails for DEFAULT_VLAN (1), missing VLAN, or VLAN with ports assigned.
    [[nodiscard]] Status delete_vlan(uint16_t vid);

    /// Sets ports untagged in `vid`. Atomically moves each port from its previous untagged VLAN
    /// and clears any tagged flag for the port in `vid`.
    [[nodiscard]] Status add_untagged(uint16_t vid, const std::vector<int>& ports);

    /// Sets ports tagged in `vid`. Fails if a port is already untagged in `vid`.
    [[nodiscard]] Status add_tagged(uint16_t vid, const std::vector<int>& ports);

    /// Removes ports from untagged membership in `vid`.
    /// If `vid != 1`, port falls back to untagged DEFAULT_VLAN (1).
    /// If `vid == 1`, port is orphaned; fails if it has no tagged memberships left.
    [[nodiscard]] Status remove_untagged(uint16_t vid, const std::vector<int>& ports);

    /// Removes ports from tagged membership in `vid`.
    /// Fails if removing the membership would leave a port with zero memberships overall.
    [[nodiscard]] Status remove_tagged(uint16_t vid, const std::vector<int>& ports);

    /// Replaces the internal map directly (used by config_io parser).
    void replace_vlans(std::map<uint16_t, VlanEntry> vlans);

    [[nodiscard]] bool operator==(const VlanState& other) const = default;

  private:
    std::map<uint16_t, VlanEntry> vlans_;
    std::string ip_config_line_ = Limits::kDefaultIpConfig;
};

} // namespace hp6108
