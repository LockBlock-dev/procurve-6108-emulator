# HP ProCurve 6108 Emulator

C++20 emulator of the HP ProCurve Switch 6108 (J4902A, ProCurve OS H.07.xx) serial console CLI.

## Scope

Implements the serial CLI core: EXEC, config, and VLAN contexts, unique-prefix abbreviations, `?` help, tab completion, command history, running/startup config persistence, and a FreeBSD netgraph backend (with a mock backend for host testing).

Excluded: telnet, web UI, menu interface, GVRP, stacking, trunk aggregation, `show startup-config` (matches real 6108 hardware), `show version`, `max-vlans`, `name`, `forbid`, `primary-vlan`, and authentication.

## Setup

### Prerequisites

- CMake 3.25 or newer
- Ninja
- A C++20 compiler: GCC 13+ or Clang 16+ (tested with GCC 16 and Clang 23)
- FreeBSD 14.3+ only if running the live netgraph backend (`ngctl` and `ng_pipe`/`ng_vlan`/`ng_bridge` kernel modules)

No external C++ libraries are required.

On Arch Linux:

```sh
sudo pacman -S cmake ninja gcc clang
```

On Debian/Ubuntu:

```sh
sudo apt install cmake ninja-build g++ clang
```

On FreeBSD:

```sh
pkg install cmake ninja
```

### Build and test

```sh
cmake --preset debug
cmake --build --preset debug
ctest --preset debug
```

Other presets: `release` and `asan` (AddressSanitizer + UndefinedBehaviorSanitizer).

```sh
cmake --build build/debug --target format
cmake --build build/debug --target format-check
```

### Running inside a FreeBSD switch jail

1. Build with `--preset release` inside the FreeBSD VM or jail.
2. Rename the 8 epair switch-side interfaces in the switch jail to `swp1` through `swp8`.
3. Ensure `ng_ether`, `ng_pipe`, `ng_vlan`, and `ng_bridge` kernel modules are loaded on the FreeBSD host.
4. Start `./build/release/emulator --config /path/to/startup-config.txt` attached to the jail PTY (via `tmux` or `minicom`).

On Linux or macOS, omit the netgraph setup: the emulator defaults to `--mock-backend`, which records generated `ngctl` commands in memory instead of executing them.

## Run

```sh
./build/debug/emulator [--config <path>] [--history <path>] [--mock-backend] [--no-banner]
```

- `--config <path>`: startup config file path (default `config/startup-config.txt`). Missing file loads factory defaults.
- `--history <path>`: session history file (default `$HOME/.6108_history`).
- `--mock-backend`: use the in-memory recording backend instead of FreeBSD `ngctl`. Default on non-FreeBSD hosts.
- `--no-banner`: accepted for compatibility (no extra banner is printed beyond the prompt).

Use `Ctrl-Z` or `exit` to move up one context level. In raw TTY mode, `Tab` completes keywords, `Up`/`Down` navigate history, `Ctrl-U` clears the line, `Ctrl-C` discards the line, and `?` prints inline help.

## CLI commands

EXEC (`HP ProCurve Switch 6108# `):
- `configure`: enter config context.
- `show vlans`: list VLANs (supports up to 8 VLANs, primary `DEFAULT_VLAN`).
- `show vlan <vid>`: show per-port mode (`Untagged`, `Tagged`, `No`) and link state (`Up`/`Down`) for ports 1 to 8.
- `show running-config`: print active configuration in RAM.
- `show config`: print saved startup configuration.
- `exit`: prompt to save running config to startup (`Do you want to save current configuration [y/n]? `), then exit.

Config (`HP ProCurve Switch 6108(config)# `):
- `vlan <vid>`: create VLAN (named `VLAN<vid>`) if absent and enter VLAN context. Max 8 VLANs total.
- `no vlan <vid>`: delete VLAN if empty. `DEFAULT_VLAN` (VID 1) cannot be deleted.
- `write memory`: copy running config to startup file.
- `erase startup-config`: prompt `Configuration will be deleted and device rebooted, continue [y/n]? `. Answering `y` resets startup and running configs to factory defaults and prints `Rebooting the System`.
- `reload` / `boot`: discard running changes, reload startup file into running state, and return to EXEC.
- `exit`: return to EXEC without save prompt.

VLAN (`HP ProCurve Switch 6108(vlan-<id>)# `):
- `tagged <port-list>`: add tagged membership (ports 1 to 8, e.g. `2`, `1-4`, `1,3,5-8`). Fails if the port is already untagged in the same VLAN.
- `untagged <port-list>`: move each port's single untagged assignment to this VLAN and clear any tagged flag for it in this VLAN.
- `no tagged <port-list>`: remove tagged membership. Fails atomically if any port would be left with zero memberships overall.
- `no untagged <port-list>`: in VLAN `X != 1`, returns the port to untagged `DEFAULT_VLAN`. In VLAN 1, orphans the port (tagged only) and fails atomically if it has no tagged memberships.
- `exit`: return to config context.

## Persistence and factory reset

Factory default state has only VLAN 1 (`DEFAULT_VLAN`) with ports 1 to 8 untagged and `ip address dhcp-bootp`. On `show running-config`, ports moved out of VLAN 1 appear as `no untagged <ports>` in the VLAN 1 block.

To perform a host-side factory reset (equivalent to the hardware Reset+Clear button combo), delete the startup config file and restart the process.

## Backend

The `Backend` interface has two implementations:
- `NetgraphBackend`: builds deterministic `ngctl` argv sequences (executed via `fork`/`execvp` on FreeBSD, no shell interpolation). Each port gets a 100 Mbit/s `ng_pipe` (`bandwidth=100000000`, `fifo=1`, `droptail=1`, default queue length 50, auto +24 B overhead) feeding an `ng_vlan` node wired to one `ng_bridge` per VLAN domain (`nomatch` for untagged, `addfilter` for tagged), anchored to the first member port's `ng_vlan` node so bridges persist across `ngctl` exits. Preload `ng_ether` on the FreeBSD host before starting the jail.
- `MockBackend`: records every generated argv batch for host unit and transcript tests.

## Open verification items

- FreeBSD 14.3 VM validation: run the generated `ngctl` graph and VLAN 2 isolation/trunk ping matrix inside the switch jail.
- Hardware output diff: capture real 6108 outputs for `show vlans`, `show vlan <id>`, `show running-config`, `show config`, boot banner, save prompt, and error messages, then adjust renderer string constants in `src/render.cpp` if needed.

## License

Licensed under the Apache License, Version 2.0. See [LICENSE](LICENSE).
