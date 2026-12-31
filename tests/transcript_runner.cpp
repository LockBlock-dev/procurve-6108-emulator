#include "backend.hpp"
#include "cli.hpp"
#include "config_io.hpp"
#include "console.hpp"
#include "render.hpp"
#include "state.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

void check(bool cond, const std::string& label) {
    if (!cond) {
        std::cerr << "FAIL: " << label << '\n';
        ++g_failures;
    }
}

void check_eq(const std::string& actual, const std::string& expected, const std::string& label) {
    if (actual != expected) {
        std::cerr << "FAIL: " << label << "\n--- expected ---\n"
                  << expected << "\n--- actual ---\n"
                  << actual << "\n--------------\n";
        ++g_failures;
    }
}

std::string read_file(const std::filesystem::path& path) {
    std::ifstream in(path);
    if (!in.is_open()) {
        throw std::runtime_error("Cannot open file: " + path.string());
    }
    std::ostringstream oss;
    oss << in.rdbuf();
    return oss.str();
}

void test_port_list() {
    std::vector<int> ports;
    check(hp6108::parse_port_list("1,3,5-8", ports).ok, "parse valid combo");
    check((ports == std::vector<int>{1, 3, 5, 6, 7, 8}), "parsed combo values");
    check_eq(hp6108::format_port_list({1, 3, 5, 6, 7, 8}), "1,3,5-8", "format combo");

    check(!hp6108::parse_port_list("", ports).ok, "reject empty port list");
    check(!hp6108::parse_port_list("0", ports).ok, "reject port 0");
    check(!hp6108::parse_port_list("9", ports).ok, "reject port 9");
    check(!hp6108::parse_port_list("5-3", ports).ok, "reject descending range");
    check(!hp6108::parse_port_list("1,,2", ports).ok, "reject empty element");
}

void test_state_semantics() {
    auto st = hp6108::VlanState::factory_default();
    check(st.vlan_count() == 1, "factory default has 1 vlan");
    check(st.untagged_vlan_for_port(1) == 1, "port 1 untagged in vlan 1");

    // Create VLAN 2, move port 3 untagged, tag port 2.
    check(st.create_or_ensure_vlan(2).ok, "create vlan 2");
    check(st.add_untagged(2, {3}).ok, "move port 3 untagged to vlan 2");
    check(st.untagged_vlan_for_port(3) == 2, "port 3 untagged now in vlan 2");
    check(st.port_mode_in_vlan(1, 3) == hp6108::PortMode::None, "port 3 removed from vlan 1");
    check(st.add_tagged(2, {2}).ok, "tag port 2 in vlan 2");
    check(!st.add_tagged(2, {3}).ok, "reject tagging port already untagged in vlan 2");
    check(!st.delete_vlan(1).ok, "reject deleting DEFAULT_VLAN");
    check(!st.delete_vlan(2).ok, "reject deleting non-empty vlan 2");

    // Orphan protection in VLAN 1.
    check(!st.remove_untagged(1, {1}).ok, "reject orphaning port 1 with no tagged vlans");
    check(st.remove_untagged(1, {2}).ok, "allow removing port 2 from vlan 1 when tagged in 2");
    check(!st.untagged_vlan_for_port(2).has_value(), "port 2 is now orphaned (tagged only)");
    check(!st.remove_tagged(2, {2}).ok, "reject removing last tagged membership of port 2");

    // Removing a port from VLAN X != 1 returns it to DEFAULT_VLAN.
    check(st.create_or_ensure_vlan(10).ok, "create vlan 10");
    check(st.add_untagged(10, {1}).ok, "move port 1 to vlan 10");
    check(st.remove_untagged(10, {1}).ok, "remove port 1 from vlan 10");
    check(st.untagged_vlan_for_port(1) == 1, "port 1 fell back to DEFAULT_VLAN");

    // Max VLANs = 8.
    check(st.create_or_ensure_vlan(20).ok, "create vlan 20 (4/8)");
    check(st.create_or_ensure_vlan(30).ok, "create vlan 30 (5/8)");
    check(st.create_or_ensure_vlan(40).ok, "create vlan 40 (6/8)");
    check(st.create_or_ensure_vlan(50).ok, "create vlan 50 (7/8)");
    check(st.create_or_ensure_vlan(60).ok, "create vlan 60 (8/8)");
    check(!st.create_or_ensure_vlan(70).ok, "reject 9th vlan");
}

void test_config_round_trip() {
    auto st = hp6108::VlanState::factory_default();
    const std::string def_rendered = hp6108::render_config(st);
    hp6108::VlanState parsed_def;
    check(hp6108::parse_config(def_rendered, parsed_def).ok, "parse default config");
    check_eq(hp6108::render_config(parsed_def), def_rendered, "default config round-trip");

    check(st.create_or_ensure_vlan(2).ok, "rt create vlan 2");
    check(st.add_untagged(2, {3}).ok, "rt untagged 3");
    check(st.add_tagged(2, {2}).ok, "rt tagged 2");
    check(st.create_or_ensure_vlan(10).ok, "rt create vlan 10");
    check(st.add_untagged(10, {1, 4}).ok, "rt untagged 1,4");

    const std::string rendered = hp6108::render_config(st);
    hp6108::VlanState parsed;
    check(hp6108::parse_config(rendered, parsed).ok, "parse multi-vlan config");
    check_eq(hp6108::render_config(parsed), rendered, "multi-vlan config round-trip");
}

void test_netgraph_backend() {
    auto st = hp6108::VlanState::factory_default();
    check(st.create_or_ensure_vlan(2).ok, "ng create vlan 2");
    check(st.add_untagged(2, {3}).ok, "ng untagged 3");
    check(st.add_tagged(2, {2}).ok, "ng tagged 2");

    hp6108::MockBackend mock;
    check(mock.apply(st, hp6108::Limits{}).ok, "mock apply succeeds");
    check(mock.apply_count() == 1, "mock recorded 1 batch");

    std::string joined;
    for (const auto& cmd : mock.recorded_batches().back()) {
        joined += hp6108::format_argv(cmd) + "\n";
    }
    check(joined.find("bandwidth=100000000") != std::string::npos, "pipe shaping 100 Mbit/s");
    check(joined.find("vlan2_br") != std::string::npos, "vlan 2 bridge created");
    check(joined.find("addfilter") != std::string::npos, "tagged filter added");
    check(joined.find("nomatch") != std::string::npos, "untagged nomatch hook connected");
    check(joined.find("mkpeer . bridge") == std::string::npos,
          "bridges must not anchor to ephemeral ngctl socket");
    check(joined.find("qin_size_limit") == std::string::npos,
          "qin_size_limit omitted for FreeBSD 14.3 compatibility");

    // Ensure no duplicate addfilter for the same (port, vlan) pair.
    std::set<std::string> seen_filters;
    for (const auto& cmd : mock.recorded_batches().back()) {
        if (cmd.size() >= 5 && cmd[1] == "msg" && cmd[3] == "addfilter") {
            const std::string key = cmd[2] + " " + cmd[4];
            check(seen_filters.insert(key).second, "no duplicate addfilter: " + key);
        }
    }
}

void test_persistence_across_restart() {
    const auto tmp = std::filesystem::temp_directory_path() / "hp6108_test_startup.txt";
    std::error_code ec;
    std::filesystem::remove(tmp, ec);

    {
        hp6108::MockBackend backend;
        hp6108::CliEngine engine(backend, tmp);
        check(engine.initialize().ok, "init fresh engine");
        (void)engine.execute_line("conf");
        (void)engine.execute_line("vlan 2");
        (void)engine.execute_line("untagged 3");
        (void)engine.execute_line("tagged 2");
        (void)engine.execute_line("exit");
        (void)engine.execute_line("exit");
        // Exit discarding changes ("n").
        const auto p1 = engine.execute_line("exit");
        check(!p1.exit_session && engine.pending_prompt() == hp6108::PendingPrompt::SaveOnExit,
              "save prompt triggered");
        const auto p2 = engine.execute_line("n");
        check(p2.exit_session, "exit on n");
    }

    {
        hp6108::MockBackend backend;
        hp6108::CliEngine engine(backend, tmp);
        check(engine.initialize().ok, "re-init after n");
        check(engine.running_state().vlan_count() == 1, "changes discarded on n");

        (void)engine.execute_line("configure");
        (void)engine.execute_line("vlan 2");
        (void)engine.execute_line("untagged 3");
        (void)engine.execute_line("tagged 2");
        (void)engine.execute_line("exit");
        (void)engine.execute_line("exit");
        (void)engine.execute_line("exit");
        const auto p2 = engine.execute_line("y");
        check(p2.exit_session, "exit on y");
    }

    {
        hp6108::MockBackend backend;
        hp6108::CliEngine engine(backend, tmp);
        check(engine.initialize().ok, "re-init after y");
        check(engine.running_state().has_vlan(2), "vlan 2 persisted on y");
        check(engine.running_state().untagged_vlan_for_port(3) == 2, "port 3 persisted");

        // Erase startup-config -> confirm y -> factory defaults.
        (void)engine.execute_line("conf");
        (void)engine.execute_line("erase startup-config");
        check(engine.pending_prompt() == hp6108::PendingPrompt::EraseConfirm,
              "erase confirm prompt");
        const auto er = engine.execute_line("y");
        check(er.text.find(hp6108::messages::kRebooting) != std::string::npos,
              "erase prints rebooting");
        check(engine.running_state().vlan_count() == 1, "erase resets running to default");
        check(engine.startup_state().vlan_count() == 1, "erase resets startup to default");
    }

    std::filesystem::remove(tmp, ec);
}

void test_transcripts(const std::filesystem::path& dir) {
    if (!std::filesystem::exists(dir)) {
        std::cerr << "Transcript directory not found: " << dir << '\n';
        ++g_failures;
        return;
    }

    std::vector<std::filesystem::path> inputs;
    for (const auto& entry : std::filesystem::directory_iterator(dir)) {
        if (entry.is_regular_file() && entry.path().extension() == ".in") {
            inputs.push_back(entry.path());
        }
    }
    std::sort(inputs.begin(), inputs.end());

    check(!inputs.empty(), "at least one transcript test present");

    for (const auto& in_path : inputs) {
        auto out_path = in_path;
        out_path.replace_extension(".out");
        const auto tmp_cfg = std::filesystem::temp_directory_path() /
                             ("hp6108_tr_" + in_path.stem().string() + ".txt");
        std::error_code ec;
        std::filesystem::remove(tmp_cfg, ec);

        std::istringstream in(read_file(in_path));
        std::ostringstream out;

        hp6108::MockBackend backend;
        hp6108::CliEngine engine(backend, tmp_cfg);
        check(engine.initialize().ok, "transcript init " + in_path.filename().string());

        hp6108::Console console(engine);
        console.run_non_interactive(in, out);

        const std::string expected = read_file(out_path);
        check_eq(out.str(), expected, "transcript " + in_path.filename().string());

        std::filesystem::remove(tmp_cfg, ec);
    }
}

} // namespace

int main(int argc, char* argv[]) {
    const std::filesystem::path transcripts_dir =
        (argc > 1) ? std::filesystem::path(argv[1]) : std::filesystem::path("tests/transcripts");

    test_port_list();
    test_state_semantics();
    test_config_round_trip();
    test_netgraph_backend();
    test_persistence_across_restart();
    test_transcripts(transcripts_dir);

    if (g_failures > 0) {
        std::cerr << g_failures << " test check(s) failed.\n";
        return 1;
    }
    std::cout << "All tests passed.\n";
    return 0;
}
