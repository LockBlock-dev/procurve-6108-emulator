#pragma once

#include "state.hpp"

#include <string>
#include <vector>

namespace hp6108 {

using ArgvCommand = std::vector<std::string>;

struct BackendResult {
    bool ok = true;
    std::string message;
};

class Backend {
  public:
    virtual ~Backend() = default;

    Backend() = default;
    Backend(const Backend&) = delete;
    Backend& operator=(const Backend&) = delete;
    Backend(Backend&&) = delete;
    Backend& operator=(Backend&&) = delete;

    /// Builds the full deterministic argv command sequence for applying `state`.
    [[nodiscard]] virtual std::vector<ArgvCommand> build_commands(const VlanState& state,
                                                                  const Limits& limits) const = 0;

    /// Applies `state` to the backend without throwing across the boundary.
    [[nodiscard]] virtual BackendResult apply(const VlanState& state,
                                              const Limits& limits) noexcept = 0;

    /// Returns whether the given 1-based port currently has physical link up.
    [[nodiscard]] virtual bool port_link_up(int port) const noexcept = 0;
};

/// Generates FreeBSD netgraph commands: per-port `ng_pipe` (100 Mbit/s, fifo+droptail,
/// queuelen=50, auto +24 B overhead) -> `ng_vlan` -> per-VLAN `ng_bridge`.
/// Executes via fork/execvp on FreeBSD (no shell interpolation).
class NetgraphBackend final : public Backend {
  public:
    explicit NetgraphBackend(Limits limits = {});

    [[nodiscard]] std::vector<ArgvCommand> build_commands(const VlanState& state,
                                                          const Limits& limits) const override;

    [[nodiscard]] BackendResult apply(const VlanState& state,
                                      const Limits& limits) noexcept override;

    [[nodiscard]] bool port_link_up(int port) const noexcept override;

  private:
    Limits limits_;
};

/// Host-side test double that records every argv batch sent to `apply()`.
class MockBackend final : public Backend {
  public:
    explicit MockBackend(Limits limits = {});

    [[nodiscard]] std::vector<ArgvCommand> build_commands(const VlanState& state,
                                                          const Limits& limits) const override;

    [[nodiscard]] BackendResult apply(const VlanState& state,
                                      const Limits& limits) noexcept override;

    [[nodiscard]] bool port_link_up(int port) const noexcept override;

    [[nodiscard]] const std::vector<std::vector<ArgvCommand>>& recorded_batches() const noexcept {
        return recorded_;
    }
    [[nodiscard]] std::size_t apply_count() const noexcept { return recorded_.size(); }
    void clear_recorded() noexcept { recorded_.clear(); }

  private:
    Limits limits_;
    NetgraphBackend generator_;
    std::vector<std::vector<ArgvCommand>> recorded_;
};

/// Formats an argv command vector as a single space-separated line for logging/tests.
[[nodiscard]] std::string format_argv(const ArgvCommand& cmd);

} // namespace hp6108
