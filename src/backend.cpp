#include "backend.hpp"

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

    // Create one ng_bridge hub per configured VLAN.
    for (const auto& [vid, entry] : state.vlans()) {
        (void)entry;
        const std::string br_name = "vlan" + std::to_string(vid) + "_br";
        cmds.push_back({"ngctl", "mkpeer", ".", "bridge", "tmpbr", "link0"});
        cmds.push_back({"ngctl", "name", ".:tmpbr", br_name});
    }

    // Track next link index per VLAN bridge.
    std::map<uint16_t, int> next_link;
    for (const auto& [vid, entry] : state.vlans()) {
        (void)entry;
        next_link[vid] = 1;
    }

    // Create per-port ng_pipe (100 Mbit/s, fifo+droptail, queuelen 50, delay 0, auto +24 B
    // overhead) -> ng_vlan node, then wire untagged and tagged hooks to their VLAN bridges.
    for (int port = 1; port <= Limits::kNumPorts; ++port) {
        const std::string p = std::to_string(port);
        const std::string if_node = "swp" + p + ":";
        const std::string pipe_name = "swp" + p + "_pipe";
        const std::string vlan_name = "swp" + p + "_vlan";

        // Insert 100 Mbit/s shaper on the port's lower hook.
        cmds.push_back({"ngctl", "mkpeer", if_node, "pipe", "lower", "upper"});
        cmds.push_back({"ngctl", "name", if_node + "lower", pipe_name});
        const std::string pipe_cfg =
            "{ bandwidth=100000000 upstream={ fifo=1 droptail=1 queuelen=50 delay=-1 } "
            "downstream={ fifo=1 droptail=1 queuelen=50 delay=-1 } }";
        cmds.push_back({"ngctl", "msg", pipe_name + ":", "setcfg", pipe_cfg});

        // Attach ng_vlan to the pipe's lower hook.
        cmds.push_back({"ngctl", "mkpeer", pipe_name + ":", "vlan", "lower", "downstream"});
        cmds.push_back({"ngctl", "name", pipe_name + ":lower", vlan_name});

        // Wire untagged VLAN (if any) via the nomatch hook.
        const auto untagged_vid = state.untagged_vlan_for_port(port);
        if (untagged_vid.has_value()) {
            const uint16_t vid = *untagged_vid;
            const int link_idx = next_link[vid]++;
            const std::string br_hook = "link" + std::to_string(link_idx);
            cmds.push_back({"ngctl", "connect", vlan_name + ":",
                            "vlan" + std::to_string(vid) + "_br:", "nomatch", br_hook});
        }

        // Wire each tagged VLAN via addfilter and hook name "vlan<vid>".
        for (const uint16_t vid : state.tagged_vlans_for_port(port)) {
            const std::string hook = "vlan" + std::to_string(vid);
            const int link_idx = next_link[vid]++;
            const std::string br_hook = "link" + std::to_string(link_idx);
            cmds.push_back({"ngctl", "connect", vlan_name + ":",
                            "vlan" + std::to_string(vid) + "_br:", hook, br_hook});
            cmds.push_back({"ngctl", "msg", vlan_name + ":", "addfilter",
                            "{ vlan=" + std::to_string(vid) + " hook=\"" + hook + "\" }"});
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
