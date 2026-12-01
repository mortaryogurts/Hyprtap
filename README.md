# fourfinger-tap

A Hyprland plugin that detects a **four-finger touchpad tap** and runs a command — by default
`playerctl play-pause` — so a quick four-finger tap toggles media playback.

Tested with Hyprland 0.57.2. The plugin is built against the Hyprland headers on your machine and
checks the running ABI at load time; if they do not match, it refuses to start instead of risking a
compositor crash. See [After a Hyprland update](#after-a-hyprland-update).

## Why this plugin reads evdev directly

libinput, and therefore Hyprland, does not expose touchpad tap finger counts to plugins:

- libinput's clickfinger maps 1/2/3-finger taps to left/right/middle buttons and ignores 4+ finger
  taps.
- Hyprland's gesture events cover swipe, pinch, and hold gestures, but not a quick multi-finger tap.
- A four-finger tap is usually too short to produce a libinput hold gesture.

The plugin therefore reads the touchpad's raw evdev node and recognizes the tap itself. It tracks
multitouch slots, requires exactly four simultaneous fingers, checks that the touch lasted less than
`timeout_ms`, and rejects sequences with significant movement or a physical click.

Reading evdev normally requires root or membership in the `input` group. Instead of granting access
to every keyboard, this project ships a udev rule that grants the active seat user access **only to
touchpads**.

## Requirements

- Hyprland with plugin support (tested with 0.57.2)
- Hyprland development headers matching the running compositor
- A C++23 compiler (`g++`), `make`, and `pkg-config`
- A udev setup with `uaccess` support (systemd-logind); see
  [Touchpad permission](#touchpad-permission-one-time) for alternatives
- `playerctl` for the default play/pause command (optional — the command is configurable)

On Arch:

```bash
sudo pacman -S --needed base-devel hyprland playerctl
```

On other distributions, install the equivalent packages. If `pkg-config --cflags hyprland` prints
nothing, install the Hyprland development headers or run `hyprpm update` to populate its header
cache.

## Build

```bash
git clone <repository-url>
cd fourfinger-tap
make
make test
```

This produces `fourfinger-tap.so` in the repository root.

The Makefile uses `/usr/include/hyprland` when present, otherwise the prefix reported by
`pkg-config --variable=prefix hyprland` (the hyprpm header cache). To build against a specific header
tree:

```bash
make HEADER_ROOT=/path/to/include
```

If you update Hyprland later, use `./rebuild.sh` instead of plain `make`; it verifies that the
headers match the running compositor. See [After a Hyprland update](#after-a-hyprland-update).

## Touchpad permission (one-time)

The plugin must be able to read the touchpad's evdev device. Install the included rule as root:

```bash
./install.sh
```

Or manually:

```bash
sudo install -m 0644 udev/72-touchpad-uaccess.rules /etc/udev/rules.d/
sudo udevadm control --reload-rules
sudo udevadm trigger --action=change --subsystem-match=input
```

Find the touchpad's event node and check the ACL:

```bash
# Print the touchpad event node(s)
for dev in /dev/input/event*; do
    udevadm info --query=property --name="$dev" 2>/dev/null |
        grep -q '^ID_INPUT_TOUCHPAD=1$' && echo "$dev"
done

getfacl /dev/input/eventX
# should contain a line like: user:<your-user>:rw-
```

The event number can differ between machines and can change after a reboot or re-plug. The udev rule
applies to every touchpad, so the plugin does not need a per-device setting. The plugin rescans
`/dev/input` every two seconds, so once the ACL appears it starts working without a Hyprland
restart.

If the ACL is missing:

```bash
udevadm info --query=all --name=/dev/input/eventX | grep -E 'ID_INPUT_TOUCHPAD|TAGS'
```

This should show `ID_INPUT_TOUCHPAD=1` and `TAGS=:uaccess:`. Then re-plug the touchpad or log out and
back in.

### Systems without uaccess

The included rule relies on systemd-logind's `uaccess` tag. If your seat manager does not support it,
use an equivalent rule for your setup, or add yourself to the `input` group:

```bash
sudo usermod -aG input "$USER"
```

**Warning:** membership in `input` grants read access to all input devices, including keyboards.
Prefer the `uaccess` rule when available.

## Load the plugin

For the current session, from the repository root:

```bash
hyprctl plugin load "$PWD/fourfinger-tap.so"
hyprctl plugin list
```

To load it automatically, use an absolute path that will still exist after login.

Lua config (`~/.config/hypr/hyprland.lua` or a module it requires):

```lua
hl.plugin.load("/absolute/path/to/fourfinger-tap.so")
```

Classic Hyprland config (`hyprland.conf`):

```ini
exec-once = hyprctl plugin load /absolute/path/to/fourfinger-tap.so
```

If you move the repository, update the path and reload. A running Hyprland keeps the old `.so` mapped
until it is unloaded; `./rebuild.sh` handles unloading and reloading.

## Configuration

The plugin registers these config values:

| Value | Default | Description |
| --- | --- | --- |
| `plugin:fourfinger_tap:command` | `playerctl play-pause` | Shell command to run on a tap |
| `plugin:fourfinger_tap:device` | empty | evdev node to use; empty auto-detects touchpads |
| `plugin:fourfinger_tap:fingers` | `4` | Required number of simultaneous fingers (2-10) |
| `plugin:fourfinger_tap:timeout_ms` | `350` | Maximum touch duration for a tap |
| `plugin:fourfinger_tap:movement` | `0.03` | Maximum finger movement, as a fraction of the axis range |

Lua example:

```lua
hl.config({
    plugin = {
        fourfinger_tap = {
            command = "playerctl play-pause",
            fingers = 4,
            timeout_ms = 350,
            movement = 0.03,
        },
    },
})
```

Hyprlang example:

```ini
plugin {
    fourfinger_tap {
        command = playerctl play-pause
        fingers = 4
        timeout_ms = 350
        movement = 0.03
    }
}
```

The command runs through `/bin/sh -c`, so shell syntax and arguments are allowed. Its output is
discarded. Config changes are applied when Hyprland reloads its config.

Useful overrides:

- `playerctl -p spotify play-pause` targets Spotify specifically.
- `playerctl -a play-pause` toggles every MPRIS player.
- Increase `movement` if four-finger taps are rejected while your fingers shift slightly.
- Decrease `timeout_ms` if a four-finger hold is being treated as a tap.

## After a Hyprland update

Hyprland plugins are native shared libraries compiled against Hyprland's internal headers and linked
against its internal C++ symbols. Hyprland's plugin loader only checks a coarse API version (`0.2`),
which rarely changes, so a plugin built for an older Hyprland can load and then crash when the
internals change. Hyprland also derives a precise ABI string from its commit and core library
versions. This plugin checks that string in `PLUGIN_INIT` and refuses to start, showing a
notification, when it was built for a different build.

After updating Hyprland, rebuild and reload from your checkout:

```bash
cd /path/to/fourfinger-tap
./rebuild.sh
```

`rebuild.sh`:

1. reads the running ABI from `hyprctl version -j`;
2. chooses the installed header tree that matches it (`/usr/include` for distro packages, or the
   hyprpm header cache);
3. rebuilds the plugin and runs the detector tests;
4. unloads and reloads the plugin if Hyprland is running.

If no installed headers match, the script prints the ABI of each header tree it checked. If you just
updated the Hyprland package, the installed headers can be newer than the running compositor:
restart Hyprland (log out and back in), then run `./rebuild.sh` again. Otherwise, install matching
headers first:

```bash
# Use your distro's package manager, for example on Arch:
sudo pacman -Syu hyprland

# Or, if you use hyprpm-provided headers:
hyprpm update
```

Then run `./rebuild.sh` again.

This repository is not registered with hyprpm, so `hyprpm update` does not rebuild this plugin; it
only refreshes headers. `rebuild.sh` is what rebuilds it.

The udev rule and the autoload line do not need to be redone after a Hyprland update.

## Troubleshooting

**The plugin is listed but a four-finger tap does nothing**

1. Confirm it is loaded:
   ```bash
   hyprctl plugin list
   ```
2. Find the touchpad node and check the ACL:
   ```bash
   for dev in /dev/input/event*; do
       udevadm info --query=property --name="$dev" 2>/dev/null |
           grep -q '^ID_INPUT_TOUCHPAD=1$' && echo "$dev"
   done
   getfacl /dev/input/eventX
   ```
   If there is no `user:<you>:rw-` line, the udev rule is not applied. Re-run the install commands
   above, then re-plug the touchpad.
3. Check that the device is recognized as a touchpad:
   ```bash
   udevadm info --query=all --name=/dev/input/eventX | grep ID_INPUT_TOUCHPAD
   ```
4. Reload the plugin from the repository root:
   ```bash
   hyprctl plugin unload "$PWD/fourfinger-tap.so"
   hyprctl plugin load "$PWD/fourfinger-tap.so"
   ```

**A notification says the plugin cannot read the touchpad**

The udev rule is missing or the ACL has not been applied. Run `./install.sh`, check `getfacl`, and
look for a `fourfinger-tap: cannot read the touchpad` message in your Hyprland log.

**A notification says the plugin was built for a different Hyprland version**

Run `./rebuild.sh` from the plugin checkout, then reload or restart Hyprland. The plugin deliberately
refuses to start on an ABI mismatch instead of risking a compositor crash.

**`hyprctl plugin load` fails with an API version mismatch**

The plugin was built against a different Hyprland release. Rebuild against the headers matching the
running compositor (see [After a Hyprland update](#after-a-hyprland-update)). If the source itself is
too old for a much newer Hyprland, it may need code changes.

**A tap toggles the wrong player**

Set `command` to a specific player, for example `playerctl -p spotify play-pause`.

**A physical click also toggles playback**

The plugin rejects sequences containing `BTN_LEFT`/`BTN_RIGHT`/`BTN_MIDDLE`. If your touchpad reports
clicks differently, make the gesture stricter with `movement` and `timeout_ms`.

**A tap toggles twice**

Only one four-finger-tap plugin should be loaded. Check `hyprctl plugin list` and unload duplicates.

## How it works

`TapDetector.cpp` is independent of Hyprland and is covered by synthetic-event unit tests:

- tracks `ABS_MT_SLOT`, `ABS_MT_TRACKING_ID`, `ABS_MT_POSITION_X/Y` and `SYN_REPORT`
- records the maximum number of simultaneous fingers in a touch sequence
- records per-finger movement from the first position
- on release, accepts the sequence only if it had exactly `fingers` fingers, lasted at most
  `timeout_ms`, stayed within `movement`, and contained no hardware click
- resets safely on `SYN_DROPPED`

`main.cpp` scans `/dev/input` for touchpads, opens them, polls them in a background thread, spawns the
configured command with `posix_spawn`, and stops the thread in `PLUGIN_EXIT`. It also compares the ABI
string compiled in from its headers with the running Hyprland's ABI string and refuses to initialize
on a mismatch.

## Uninstall

```bash
hyprctl plugin unload /absolute/path/to/fourfinger-tap.so
sudo rm -f /etc/udev/rules.d/72-touchpad-uaccess.rules
sudo udevadm control --reload-rules
```

Remove the `hl.plugin.load(...)` or `exec-once` line from your config.

## License

MIT. See [LICENSE](LICENSE).
