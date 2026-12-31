#include "backend.hpp"
#include "cli.hpp"
#include "console.hpp"

#include <cstdlib>
#include <exception>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>

namespace {

std::filesystem::path default_history_path() {
    const char* home = std::getenv("HOME");
    if (home != nullptr && home[0] != '\0') {
        return std::filesystem::path(home) / ".6108_history";
    }
    return {};
}

void print_usage(const char* prog) {
    std::cerr << "Usage: " << prog
              << " [--config <path>] [--history <path>] [--mock-backend] [--no-banner]\n";
}

} // namespace

int main(int argc, char* argv[]) {
    try {
        std::filesystem::path config_path = "config/startup-config.txt";
        std::filesystem::path history_path = default_history_path();
        bool use_mock = false;

#ifndef __FreeBSD__
        // On non-FreeBSD hosts, default to mock backend unless overridden.
        use_mock = true;
#endif

        for (int i = 1; i < argc; ++i) {
            const std::string_view arg(argv[i]);
            if (arg == "--config" && i + 1 < argc) {
                config_path = argv[++i];
            } else if (arg == "--history" && i + 1 < argc) {
                history_path = argv[++i];
            } else if (arg == "--mock-backend") {
                use_mock = true;
            } else if (arg == "--no-banner") {
                // Default behaviour already prints no extra banner beyond prompt.
            } else if (arg == "--help" || arg == "-h") {
                print_usage(argv[0]);
                return 0;
            } else {
                std::cerr << "Unknown argument: " << arg << '\n';
                print_usage(argv[0]);
                return 2;
            }
        }

        hp6108::Limits limits;
        std::unique_ptr<hp6108::Backend> backend;
        if (use_mock) {
            backend = std::make_unique<hp6108::MockBackend>(limits);
        } else {
            backend = std::make_unique<hp6108::NetgraphBackend>(limits);
        }

        hp6108::CliEngine engine(*backend, config_path, limits);
        const auto init_status = engine.initialize();
        if (!init_status.ok) {
            std::cerr << "Initialization error: " << init_status.message << '\n';
            return 1;
        }

        hp6108::Console console(engine, history_path);
        return console.run();
    } catch (const std::exception& ex) {
        std::cerr << "Fatal error: " << ex.what() << '\n';
        return 1;
    }
}
