#include "backend.hpp"

#include <algorithm>
#include <set>
#include <sstream>
#include <utility>

#ifdef __FreeBSD__
#include <cerrno>
#include <cstring>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace hp6108 {

namespace {

#ifdef __FreeBSD__
BackendResult run_argv(const ArgvCommand& cmd) noexcept {
    if (cmd.empty()) {
        return {true, {}};
    }
    try {
        std::vector<char*> argv;
        argv.reserve(cmd.size() + 1);
        for (const auto& arg : cmd) {
            argv.push_back(const_cast<char*>(arg.c_str()));
        }
        argv.push_back(nullptr);

        const pid_t pid = fork();
        if (pid < 0) {
            return {false, std::string("fork failed: ") + std::strerror(errno)};
        }
        if (pid == 0) {
            execvp(argv[0], argv.data());
            _exit(127);
        }

        int status = 0;
        while (waitpid(pid, &status, 0) < 0) {
            if (errno != EINTR) {
                return {false, std::string("waitpid failed: ") + std::strerror(errno)};
            }
        }
        if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
            return {true, {}};
        }
        return {false, "command failed: " + format_argv(cmd)};
    } catch (...) {
        return {false, "unexpected exception while executing backend command"};
    }
}
#endif

} // namespace

NetgraphBackend::NetgraphBackend(Limits limits) : limits_(std::move(limits)) {}

std::vector<ArgvCommand> NetgraphBackend::build_commands(const VlanState& state,
                                                         const Limits& limits) const {
    std::vector<ArgvCommand> cmds;
    (void)limits;

    // Tear down any previous switch graph cleanly for deterministic wholesale re-apply.
    for (int port = 1; port <= Limits::kNumPorts; ++port) {
        const std::string p = std::to_string(port);
        cmds.push_back({"ngctl", "shutdown", "swp" + p + "_vlan:"});
        cmds.push_back({"ngctl", "shutdown", "swp" + p + "_pipe:"});
    }
    for (const auto& [vid, entry] : state.vlans()) {
        (void)entry;
        cmds.push_back({"ngctl", "shutdown", "vlan" + std::to_string(vid) + "_br:"});
    }

    // Create per-port ng_pipe (100 Mbit/s, fifo+droptail, queuelen 50, delay 0, auto +24 B
    // overhead) -> ng_vlan node. Nodes anchor to the persistent swp<N>
    // interface nodes, so they survive individual ngctl process exits.
    for (int port = 1; port <= Limits::kNumPorts; ++port) {
        const std::string p = std::to_string(port);
        const std::string if_node = "swp" + p + ":";
        const std::string pipe_name = "swp" + p + "_pipe";
        const std::string vlan_name = "swp" + p + "_vlan";

        // Insert 100 Mbit/s shaper on the port's lower hook.
        cmds.push_back({"ngctl", "mkpeer", if_node, "pipe", "lower", "upper"});
        cmds.push_back({"ngctl", "name", if_node + "lower", pipe_name});
        // NOTE: qin_size_limit is intentionally omitted: 50 is the ng_pipe
        // default, and explicitly setting it returns ENOENT from the kernel
        // on FreeBSD 14.3 (verified in switch jail).
        const std::string pipe_cfg = "{ bandwidth=100000000 upstream={ fifo=1 droptail=1 } "
                                     "downstream={ fifo=1 droptail=1 } }";
        cmds.push_back({"ngctl", "msg", pipe_name + ":", "setcfg", pipe_cfg});

        // Attach ng_vlan to the pipe's lower hook.
        cmds.push_back({"ngctl", "mkpeer", pipe_name + ":", "vlan", "lower", "downstream"});
        cmds.push_back({"ngctl", "name", pipe_name + ":lower", vlan_name});
    }

    // Create one ng_bridge hub per configured VLAN, anchored on the first
    // member port's vlan node (mkpeer from that node, so the bridge persists
    // after the ngctl process exits; the anchor connection occupies link0).
    std::map<uint16_t, int> next_link;
    std::set<std::pair<int, std::string>> anchor_connected;
    for (const auto& [vid, entry] : state.vlans()) {
        (void)entry;
        const std::string br_name = "vlan" + std::to_string(vid) + "_br";
        next_link[vid] = 1;
        int anchor_port = -1;
        std::string anchor_hook;
        for (int port = 1; port <= Limits::kNumPorts; ++port) {
            const auto untagged_vid = state.untagged_vlan_for_port(port);
            if (untagged_vid.has_value() && *untagged_vid == vid) {
                anchor_port = port;
                anchor_hook = "nomatch";
                break;
            }
            const auto tagged = state.tagged_vlans_for_port(port);
            if (std::ranges::find(tagged, vid) != tagged.end()) {
                anchor_port = port;
                anchor_hook = "vlan" + std::to_string(vid);
                break;
            }
        }
        if (anchor_port < 0) {
            continue; // VLAN with no member ports: no bridge needed.
        }
        const std::string vlan_name = "swp" + std::to_string(anchor_port) + "_vlan";
        const std::string vlan_node = vlan_name + ":";
        cmds.push_back({"ngctl", "mkpeer", vlan_node, "bridge", anchor_hook, "link0"});
        cmds.push_back({"ngctl", "name", vlan_node + anchor_hook, br_name});
        anchor_connected.insert({anchor_port, anchor_hook});
        if (anchor_hook != "nomatch") {
            cmds.push_back({"ngctl", "msg", vlan_node, "addfilter",
                            "{ vlan=" + std::to_string(vid) + " hook=\"" + anchor_hook + "\" }"});
        }
    }

    // Wire each port's untagged/tagged hooks to their VLAN bridges (skipping
    // the anchor connection already made during bridge creation).
    for (int port = 1; port <= Limits::kNumPorts; ++port) {
        const std::string p = std::to_string(port);
        const std::string vlan_name = "swp" + p + "_vlan";

        // Wire untagged VLAN (if any) via the nomatch hook.
        const auto untagged_vid = state.untagged_vlan_for_port(port);
        if (untagged_vid.has_value()) {
            const uint16_t vid = *untagged_vid;
            if (!anchor_connected.contains({port, "nomatch"})) {
                const int link_idx = next_link[vid]++;
                const std::string br_hook = "link" + std::to_string(link_idx);
                cmds.push_back({"ngctl", "connect", vlan_name + ":",
                                "vlan" + std::to_string(vid) + "_br:", "nomatch", br_hook});
            }
        }

        // Wire each tagged VLAN via addfilter and hook name "vlan<vid>".
        for (const uint16_t vid : state.tagged_vlans_for_port(port)) {
            const std::string hook = "vlan" + std::to_string(vid);
            if (!anchor_connected.contains({port, hook})) {
                const int link_idx = next_link[vid]++;
                const std::string br_hook = "link" + std::to_string(link_idx);
                cmds.push_back({"ngctl", "connect", vlan_name + ":",
                                "vlan" + std::to_string(vid) + "_br:", hook, br_hook});
                cmds.push_back({"ngctl", "msg", vlan_name + ":", "addfilter",
                                "{ vlan=" + std::to_string(vid) + " hook=\"" + hook + "\" }"});
            }
        }
    }

    return cmds;
}

BackendResult NetgraphBackend::apply(const VlanState& state, const Limits& limits) noexcept {
#ifdef __FreeBSD__
    try {
        const auto cmds = build_commands(state, limits);
        for (const auto& cmd : cmds) {
            // Shutdown commands may fail cleanly if a node does not exist yet.
            const bool is_shutdown = cmd.size() >= 2 && cmd[1] == "shutdown";
            const auto res = run_argv(cmd);
            if (!res.ok && !is_shutdown) {
                return res;
            }
        }
        return {true, {}};
    } catch (...) {
        return {false, "failed to build netgraph command list"};
    }
#else
    (void)state;
    (void)limits;
    return {false, "NetgraphBackend is only supported on FreeBSD; use --mock-backend on Linux"};
#endif
}

bool NetgraphBackend::port_link_up(int port) const noexcept {
    return limits_.link_up_ports.contains(port);
}

MockBackend::MockBackend(Limits limits) : limits_(limits), generator_(std::move(limits)) {}

std::vector<ArgvCommand> MockBackend::build_commands(const VlanState& state,
                                                     const Limits& limits) const {
    return generator_.build_commands(state, limits);
}

BackendResult MockBackend::apply(const VlanState& state, const Limits& limits) noexcept {
    try {
        recorded_.push_back(generator_.build_commands(state, limits));
        return {true, {}};
    } catch (...) {
        return {false, "mock backend failed to record commands"};
    }
}

bool MockBackend::port_link_up(int port) const noexcept {
    return limits_.link_up_ports.contains(port);
}

std::string format_argv(const ArgvCommand& cmd) {
    std::ostringstream oss;
    for (std::size_t i = 0; i < cmd.size(); ++i) {
        if (i > 0) {
            oss << ' ';
        }
        oss << cmd[i];
    }
    return oss.str();
}

} // namespace hp6108
