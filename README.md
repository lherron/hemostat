# hemostat

A blood panel for your Mac: a system monitor whose detail view stays on screen.

![The panel side by side at load 3, 13 and 24, its background fading from near black to blood red](docs/panel-loads.png)

The panel at load 3, 13 and 24. The background reddens as the load climbs, and the cores and the GPU light up like LEDs as they get busier. This is a design mockup with sample numbers.

A hemostat is the surgical clamp that stops bleeding by holding on. This one is written in Blood, shows stats, and stays put.

iStat Menus shows a detailed CPU panel when you click its menu bar item, but the panel closes as soon as you click elsewhere, and there is no setting to pin it. hemostat keeps that view visible: a floating panel on every Space, above other windows, that never takes the keyboard.

hemostat is made to be forked and extended. It intentionally contains only the minimum functionality—a small core panel and a handful of cards—as a clean starting point to customize or build on.

## Use it

```sh
just install   # builds ~/Applications/hemostat.app and starts it
```

- Drag the panel from anywhere on it. It reopens where you left it, or at the main screen's top right if that spot is off screen.
- Right-click the panel to open `~/.config/hemostat/settings.toml`, copy a ready-to-paste prompt for your coding agent (`Configure with Agent…`), or quit hemostat.
- It has no Dock icon and does not start at login.

## What it shows

There are eight cards. Five are on by default, and you choose which to show, and in what order, in the [settings file](#settings).

| Card | On by default | What's on it |
|---|---|---|
| `load` | yes | Load averages over 1, 5 and 15 minutes |
| `cores` | yes | How busy each core is, and the average for the efficiency and the performance cores |
| `cpu` | yes | Clock speed and temperature, a chart of user and system load over the last 58 seconds, and both percentages now |
| `gpu` | yes | Load, power in watts, temperature and clock speed |
| `processes` | yes | The processes using the most CPU, then the most GPU |
| `uptime` | no | Time since the Mac last started |
| `memory` | no | Memory pressure; app, wired, compressed and free memory; the biggest processes; page ins and outs; swap |
| `disk` | no | How full each volume is and the space left, including mounted network volumes; read and write speed with a chart and peaks; the busiest processes |

The whole panel reddens as the one-minute load climbs. A value that can't be read shows as `–`. A process's CPU share is of the whole machine, so 100% means every core is busy. In the disk chart, reads and writes each have their own scale.

### Core styles

The `cores` card can be drawn four ways. Set `cores_style` to pick one.

![The four core styles, each on a quiet and a busy Mac](docs/core-styles.png)

| Style | How it draws the cores |
|---|---|
| `chip` | The default. One solid block of 16 tiles that light up like LEDs: efficiency cores on the left, then the two groups of six performance cores |
| `skyline` | A bar for each core |
| `threads` | A row for each core over the last 58 seconds, lined up with the CPU chart |
| `dials` | A ring for each core |

This picture is a design mockup with sample numbers.

## Settings

hemostat reads `~/.config/hemostat/settings.toml`. If the file does not exist at launch, hemostat creates it with the defaults below and never writes to it again. Saving edits updates the running panel within about 2 seconds without restarting or taking focus, keeping its top-left corner fixed as its height changes.

```toml
# Cards to show, top to bottom. Leave one out to hide it.
# Also available: "uptime", "memory", "disk"
cards = ["load", "cores", "cpu", "gpu", "processes"]

# How many processes each card lists, 0 to 10. 0 leaves that list out.
cpu_processes = 5
gpu_processes = 3
memory_processes = 5
disk_processes = 5

# "F" or "C"
temperature = "F"

# How the cores card draws each core: "chip", "skyline", "threads" or "dials"
cores_style = "chip"

[colors]
panel = "#130E10"
card = "#1D171A"
card_border = "#261E22"
divider = "#3A2F33"
title = "#B8C6D0"
text = "#F3EDED"
muted = "#A99DA1"
track = "#41454B"
# Charts, bars and dials start at the first colour at 5% and reach the _full one at 100%.
series_1 = "#94697A"        # user load, performance cores, GPU, app memory, swap, disk space, disk read
series_1_full = "#FF4D86"
series_2 = "#74729A"        # system load, efficiency cores, wired memory, disk write
series_2_full = "#8E7BFF"
series_3 = "#E0A030"        # compressed memory

# The panel fades to these as the one-minute load climbs.
[load_tint]
from = 4      # no tint at or below this load
full = 24     # full tint at or above this load
panel = "#2E0206"
card = "#430509"
card_border = "#540A10"
divider = "#7D1820"
muted = "#C9A9AC"
```

- Any key you leave out keeps its default, so a one-line file (or a file written before new keys were added) stays valid.
- Hidden cards are not polled or subscribed to: hiding `processes`, `memory`, or `disk` skips their counters and process passes; if CPU processes and either memory or disk processes are both shown, a single `proc_pid_rusage` pass serves them all. Re-enabling a card starts from a fresh baseline with no spike. (Load average stays on so the load tint still works.)
- Setting `cpu_processes`, `gpu_processes`, `memory_processes` or `disk_processes` to `0` hides that list and its divider. Setting both `cpu_processes` and `gpu_processes` to `0` is an error — leave `"processes"` out of `cards` instead.
- If the file has a syntax error, unknown key, unknown or repeated card, empty `cards`, unknown `cores_style`, out-of-range count, bad `#RRGGBB` colour, or `load_tint.full <= from`, the panel keeps the last good settings (or defaults at launch) and shows a one-line message at the bottom until the file is fixed.

## Build

You need [Blood](https://github.com/anomalyco/blood) 0.0.26 (`workspace.blood` pins it), the Xcode Command Line Tools and `just`. `just` lists the recipes; `just verify` is the gate.

hemostat is written for Apple Silicon Macs. It reads private interfaces and chip-specific sensor names, so expect gaps on other hardware or macOS versions.

## License

MIT — see [LICENSE](LICENSE).
