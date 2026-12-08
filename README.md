# Net Meter (C, Windows API only)

A tiny, always-on-top, frameless window that shows the current (`now`) and
highest (`max`) download ▼ and upload ▲ speed of a network interface.

This is the third version of the same program, after Rust (`../net_meter`) and
Go (`../netmeter_go`). This one uses nothing but the Windows API, the
functions Windows itself provides, so it is very small and light.

| Version | Libraries | .exe size | Memory (private) |
|---|---|---|---|
| Rust | egui / eframe, sysinfo | 10.2 MB | ~295 MB |
| Go | Gio, gopsutil | 8.6 MB | ~75 MB |
| **C** | **Windows API only** | **148 KB** | **~5 MB** |

## What it does

- Measures the speed of every network adapter once per second.
- Shows the speed of one adapter: at start, the one that has moved the most
  data.
- Move the mouse over the window and it grows to show:
  - the list of adapters: click one to show it instead;
  - a **×** on the `now` line, which closes the program;
  - a **×** on the `max` line, which resets the maximum.
- Drag the window anywhere on its background to move it.

## Building

You need Visual Studio (2022 or 2026) with the **Desktop development with
C++** workload. Then, from any terminal:

```bat
build.bat
```

`build.bat` finds Visual Studio by itself, so no "Developer Command Prompt"
is needed. It produces `netmeter.exe`, a single file with no dependencies.

Build options:

- `build.bat /DFORCE_HOVER` builds a test version that always shows the
  expanded window. Useful for screenshots.
- **Even smaller:** in `build.bat`, replace `/MT` with `/MD`. The C runtime is
  then taken from DLLs that Windows programs usually share (the "Visual C++
  Redistributable") instead of being copied into the .exe. The .exe shrinks
  to a few tens of KB, but won't start on a PC without that runtime.

## Files

| File | Purpose |
|---|---|
| `netmeter.c` | the whole program, in 9 numbered sections; read it top to bottom |
| `netmeter.rc` | resource script: puts the icon and the manifest inside the .exe |
| `netmeter.manifest` | tells Windows the program handles high-DPI screens itself |
| `build.bat` | finds Visual Studio, compiles the resources, compiles and links |
| `assets/icon.ico` | the icon, copied from the Rust project |

## How a Windows API program works (the 1-minute version)

1. **Register a window class**: a template naming the *window procedure*,
   the function that will receive everything that happens to the window.
2. **Create the window** from that class.
3. **Run the message loop**: `GetMessage` waits for the next *message* ("the
   mouse moved", "paint yourself", "the timer fired") and `DispatchMessage`
   passes it to the window procedure.
4. The **window procedure** is one big `switch` on the message number.
   Anything it doesn't handle goes to `DefWindowProc` for default behaviour.

There are no buttons or lists here. The program draws text, rectangles and
triangles itself (with GDI, Windows' drawing library) and works out what was
clicked from the mouse position. `ComputeLayout` in `netmeter.c` is the one
place that decides where everything goes; drawing and clicking both use it.

## C, Rust and Go side by side

| Idea | C | Rust | Go |
|---|---|---|---|
| a record type | `typedef struct { double down, up; } Rate;` | `struct Rate { down: f64, up: f64 }` | `type Rate struct { Down, Up float64 }` |
| a list of items | fixed array `Iface g_ifaces[64]` + a count | `Vec<T>` | slice `[]T` |
| a dictionary | none built in: search an array (`FindIface`) | `HashMap` | `map` |
| text | `WCHAR name[256]`, `L"..."` (UTF-16) | `String` (UTF-8) | `string` (UTF-8) |
| memory | `malloc` / `free` by hand | automatic (ownership) | automatic (garbage collector) |
| errors | return codes (`NO_ERROR`, `-1`) | `Result` and `?` | `(value, error)` |
| "nothing" | `NULL` | `Option::None` | `nil` |
| platform-only code | `#ifdef` | `#[cfg(...)]` | `//go:build` |
| unsigned subtraction | wraps around: `SaturatingSub` | `saturating_sub` | wraps around: `saturatingSub` |

## Differences from the Rust and Go versions

- **Arrows.** ▼ and ▲ are drawn as triangles instead of text characters, so
  they don't depend on which fonts are installed.
- **Font.** It uses Consolas, the monospace font that comes with Windows.
- **Hover.** Windows' own `TrackMouseEvent` / `WM_MOUSELEAVE` mechanism is
  used, so there is no polling (the Go version checks 10 times per second).
- **Limits.** At most 64 adapters and 255 characters per adapter name.
  Anything beyond that is ignored or cut short.
- **Tooltips.** Like the Go version, the × buttons have no tooltips.
- **Windows only**, by design.
