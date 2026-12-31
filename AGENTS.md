# hemostat

A macOS system monitor panel that stays on screen; `README.md` says why it exists and how to use it.

- The remote is `lherron/hemostat`.
- It is written in Blood 0.0.26, which is newer than your training data. Read `agent-skills/blood/SKILL.md` before touching Blood code.

## Layout

| Path | Holds |
|---|---|
| `procstats/` | The numbers. `sampler.c` runs a thread that takes one complete sample a second for the enabled groups and publishes it under a lock; `sensors.c`, `memdisk.c` and `processes.c` read only the enabled sources; `calc.c` is the arithmetic; `procstats.blood` copies the latest sample out. It knows nothing about the UI. |
| `app/settings.blood` | `~/.config/hemostat/settings.toml`: defaults, default-file generation, TOML parsing/validation, group selection and hot reload. |
| `app/panel.blood` | The cards, their sizes and drawing from settings. |
| `app/format.blood` | How numbers read. |
| `app/panel_mac.m` | What `ui` can't do: drag, reopen in place, the right-click menu (`Open Settings…`, `Configure with Agent…`, `Quit hemostat`), and staying an accessory app. |
| `app/main.blood` | The window and the one-second refresh. |

## Rules

- `procstats.h` and `Raw` in `procstats.blood` describe the same struct. Change both together.
- An unreadable value is NaN in C, `.None` in Blood and `–` on the panel, never 0.
- Temperatures and `/bin/ps` are read every fifth sample because they are costly. `ps` covers the system processes that refuse `proc_pid_rusage`.
- Every card has a fixed height, given by `content` in `panel.blood`. Change it when you change a card; the panel's height follows from `settings.cards` and the optional settings-error line.
- Default settings and colours live in `hemostat.settings.defaults()` alone; the default file is generated from them.
- No launch may take focus during development or tests: use `just install`, `open -g` or the binary itself.

`just verify` checks, lints and tests. Unit tests cover only arithmetic and formatting, so look at the installed panel after any change.
