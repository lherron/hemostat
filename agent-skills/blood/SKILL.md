---
name: blood
description: Write, build, test or debug Blood code in hemostat. Use before touching any `.blood` file, `package.blood` or `workspace.blood`, the C passthrough in `procstats`, or the `ui` panel, and when a Blood diagnostic needs decoding.
---

# Blood in hemostat

Blood is newer than your training data, so don't write it from memory. The compiler ships its own skill, matched to the installed version. Read it first:

1. `~/.blood/default/share/skill/SKILL.md`: syntax, everyday `std` signatures and the CLI.
2. The files in `~/.blood/default/share/skill/references/`, when you need them: `language.md`, `traps.md`, `errors.md`, `packages.md`.
3. `blood guide ui`, `blood guide ffi` and `blood guide packages`, for the parts hemostat is built on.

Prefer these to the Blood repo's main branch, which describes unreleased syntax. For library source, use `github.com/anomalyco/blood` at the tag that matches `blood --version`.

Blood is pre-alpha and breaks between releases. Don't run `blood update` as part of other work. Work around compiler and library bugs in our code, and don't post to the Blood project's GitHub.

## The `ui` library on macOS (checked in 0.0.26)

- Open the panel with `WindowKind.FloatingPanel` and `focus: ui.PanelFocus.NoKey`. The default, `NonActivating`, takes the keyboard when the panel opens.
- `ui` sets the Regular activation policy at startup, which can bring the app to the front even with `NoKey`. The app package's Objective-C shim has to keep it an accessory app.
- `ui` can't drag a panel or report its position. The shim does both.
- `v.icon` with `IconKind.File` draws the icon for an app bundle or file path. Pass `tint: .Native {}` for its own colours.
- `ui` sends every event through `[NSApp sendEvent:]`. A shim that creates its own `NSApplication` subclass before the first window opens can override `sendEvent:` and `setActivationPolicy:`, with no swizzling or event monitors.
- To place a window before it is seen, declare it `visible: false`, call `r.wake_now()`, let one `r.next` run, move the `NSWindow`, then declare it visible.
- A panel's corners are square. Round them with `cornerRadius` and `masksToBounds` on the content view's layer.
- `Runner.next` takes inline closures for `draw` and `update`. Use one when the callback calls a function with `needs`.
- `v.canvas` holds 256 strokes. To shorten a long name, cut it with `v.measure_text`.
- Expect a memory footprint of 200 to 300 MB for our one panel. Nearly all of it is Metal driver memory, not our heap.

## FFI (checked in 0.0.26)

- A C struct with nested arrays crosses as a flat `@repr(C)` struct passed `mut`. The compiler can't see the C layout, so test `std.mem.size_of<T>()` against a C function that returns `sizeof`.
- `[x; n]` needs a `Copy` element, so a struct used that way derives `Copy` despite the `large_copy_struct` advice.
- `@derive(Clone)` is refused: non-linear types clone automatically.
- `std.text.push_f64(mut s, x, decimals: u8)` prints a fixed number of decimals.

## Test launches

No launch may take focus during testing. Run the binary directly or use `open -g`, never plain `open` or `activate`. Close test windows when you're done.

When you learn something about Blood that would have saved you time, add it here if it isn't in the bundled skill.
