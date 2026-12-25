# ccc

ccc is a cmd.exe-compatible command shell with its own GPU-drawn terminal window. It runs on Windows, Linux (X11, WSLg) and macOS.

- **Shell.** Batch semantics follow cmd.exe byte for byte: variables and delayed expansion, `if`/`for`/`goto`/`call`, redirection, the
  builtins, and (on Windows) cmd's own messages in the system language. A test suite compares ccc's output with cmd.exe's.
- **Terminal.** A Vulkan renderer (MoltenVK on macOS), with the same pixel shader compiled for the CPU: the CPU draws the first
  frame ~30 ms after the start, while the GPU's driver loads (150+ ms), then hands over to the GPU, or keeps drawing without one. Tabs, scrollback, selection, search, links, and xterm-compatible VT emulation:
  truecolor, Kitty keyboard protocol, Kitty graphics, OSC 8/52/133, mouse reporting and synchronized output.
- **Console host.** On Windows, ccc is the console server for the programs it starts (python, vim, ssh, wsl, cmd.exe). No conhost or
  ConPTY is involved. On Linux and macOS, programs run on a pseudo-terminal.

## Platforms

| Platform | Window | Glyphs | Console |
|---|---|---|---|
| Windows 10/11 x64 | Win32 | DirectWrite | own console server (console driver) |
| Linux x64 | X11 / WSLg | FreeType + fontconfig | pty |
| macOS 13+ (Apple silicon, Intel) | Cocoa | CoreText | pty |

Cascadia Mono is bundled as the default font. Any installed monospace font can be chosen with `font` or `--font`.

## Usage

```
ccc                      open the terminal window
ccc /c command           run a command in the current console and exit (like cmd /c)
ccc /k command           run a command, then stay at the prompt
ccc --run "command"      open the window and run a command in the first tab
ccc --font NAME --size N window font and size in points
```

With `/c`, `/k`, `/?`, or redirected input/output, ccc runs as a text shell in the calling console instead of opening a window.
On Linux and macOS, a start with no terminal at all and nothing to read (stdin on `/dev/null`, as from a desktop launcher or
`systemd-run`, where stdout is the journal) opens the window.

On Linux and macOS, a token that starts with `/` is a switch only when the builtin knows it. Otherwise it is a path, so `dir /s /tmp` and
`cd /d /` work as expected. Programs and `.bat`/`.cmd` files are found on `PATH`.

On Linux and macOS, programs get two POSIX habits in their arguments: `'single quotes'` group words (`git commit -m 'fix bug'`), and a
leading `~` or `~/` is the home folder (also for `cd ~`). Built-in commands and batch files keep cmd behavior. A program whose input
or output is redirected or piped still gets the terminal, so `git log | less`, `vim 2>nul` and password prompts work. When started
from Finder or the Dock, or on Linux from a desktop launcher, ccc takes its environment (PATH and the rest) from your login shell
(`$SHELL -l -i`), as a terminal does, and starts in the home folder instead of `/`.

Tab keys work like a web browser: Ctrl+T (new), Ctrl+W (close), Ctrl+Shift+T (reopen closed tab), Ctrl+Tab, Ctrl+1..9; Ctrl+Shift+F
(search), Ctrl+wheel or Ctrl+= / Ctrl+- (font size), Alt+Enter (full screen). On macOS the Command key covers the same actions: Cmd+T/W,
Cmd+Shift+T, Cmd+1..9, Cmd+C/V, Cmd+F and Cmd+=/-; Ctrl+W there deletes the previous word. On Linux and macOS, Ctrl+V pastes at the ccc
prompt but goes to a running program (vim, nano, bash); paste into programs with Cmd+V, Ctrl+Shift+V or Shift+Insert.

Closing the window keeps its tabs: the next ccc reopens them in their folders, as it does after a crash. On Windows 10 and 11 with
"Restart apps" on, they also come back after a reboot. Only a window whose last tab was closed or exited starts fresh.

A tab that runs Claude Code can reopen its session with `claude --resume`. For that, set `ccc --claude-hook` as the command of a
`SessionStart` and a `SessionEnd` hook in Claude Code's settings. Outside ccc the hook does nothing.

## Background programs

ccc can keep slow programs running in the background, so that typing their name shows them at once. The `settings` command lists them
and changes the list:

```
settings                                show all settings
settings add powershell cd "{dir}"      keep powershell ready; type this line into it when it is used
settings add claude /cd {dir}
settings remove powershell
settings autostart on                   start them at login
```

`{dir}` is the tab's folder. Put a command with spaces in quotes.

`settings autostart on` starts a hidden ccc when you log in (Windows 2000 and later, Linux, macOS). It keeps one set of the programs for
all windows, so they are ready before you open the first one. Window managers such as sway and i3 do not read `~/.config/autostart`: add
`exec ccc --background` to their configuration.

Without the hidden ccc, each window starts its own set after its first frame. So does a window that cannot use the hidden one's: one
run as administrator, or with other environment variables than the login's (from a developer prompt, for example). A program that a tab
takes is replaced. When the program ends, the tab is back at its prompt. One that still loads is shown as well, and gets its line when
it is ready. A command with arguments, or one typed after the tab's environment changed, starts as usual.

The list is in `.usersettings`, a JSON file in `%APPDATA%\ccc` (Linux and macOS: `~/.config/ccc`), which you can also edit by hand:

```json
{
  "prewarm": {
    "powershell": "cd \"{dir}\"",
    "claude": "/cd {dir}"
  }
}
```

## Building

The program is one translation unit (`src/main.cpp`).

**Windows.** Needs Visual Studio 2022 or newer and the Vulkan SDK (`VULKAN_SDK` set; the project compiles the shaders with `glslangValidator`).

```
MSBuild ccc.vcxproj /p:Configuration=Release /p:Platform=x64
```

**Windows 95 to 11, 32-bit.** One exe for every 32-bit Windows from Windows 95 on, for a 486 or newer. It needs the
Visual Studio 2017 XP toolset (`v141_xp`). Newer Windows functions are looked up at run time (`shell/win_compat.h`), and
`shell/thunks9x.h` stands in for the imports that Windows 95 lacks. It also turns the Unicode (W) calls, which Windows 95,
98 and Me only have as failing stubs, into their ANSI (A) twins there, and on NT calls the W functions themselves. So
`ccc.exe` is the only file: no DLL goes with it.

```
MSBuild ccc.vcxproj /p:Configuration=Release /p:Platform=Win32   # bin\xp\ccc.exe
```

A post-build step (`tools\pe_os4.ps1`) marks the exe for Windows 4.0, which the linker does not allow. To try the
Windows 9x code paths on NT, set `CCC_FORCE_9X_THUNKS=1`: the W thunks then take their ANSI path.

**Linux.** g++ 13 or clang, plus `libvulkan-dev libx11-dev libfreetype-dev libfontconfig-dev glslang-tools xxd`.

```
sh build.sh
sh install.sh                                      # bin/ccc to ~/.local/bin, ccc.desktop and the icon to ~/.local/share
```

If the GPU's Vulkan driver fails (for example after a driver update, until the reboot loads the matching kernel module), or
there is none, ccc keeps drawing on the CPU. The Vulkan loader is opened at run time, so `libvulkan` is not a link dependency.

**macOS.** Xcode command line tools and the LunarG Vulkan SDK (MoltenVK is linked statically, so the app needs no Vulkan loader). The
output is a universal binary.

```
sh build_mac.sh
sh package_mac.sh <version>                        # bin/ccc.app, ad-hoc signed
sh package_mac.sh <version> "<Developer ID>" <AuthKey.p8> <key id> <issuer id>
                                                   # signed, notarized and stapled bin/ccc-<version>-macos.dmg
```

The output goes to `bin/`.

## Tests

| Suite | Command | Checks |
|---|---|---|
| cmd.exe comparison (Windows) | `shell\tests\run_tests.cmd` | batch files run under cmd.exe and ccc, outputs diffed |
| Console server (Windows) | `shell\tests\console\run.ps1 [-Only name]` | headless scripts driving real programs through the console server |
| Portable batch files | `sh shell/tests/linux/run.sh` | `l1`-`l3` against recorded cmd.exe output |
| GPU watchdog | `tests\gpu_watchdog.cmd`, `sh tests/gpu_watchdog.sh` | hangs every Vulkan function in turn in a fake driver; needs no GPU |
| Moving tabs (Windows) | `python tests/tab_move.py` | drags tabs between windows on a hidden desktop, also ones that show a background program |
| Low memory (Windows) | `python tests/low_memory.py` | a tab lives on when it gets no memory for a few seconds |
| pty (Linux, macOS) | `bin/ccc --headless shell/tests/linux/pty.txt`, `shell/tests/macos/pty.txt` | controlling terminal, window size, Ctrl+C, full-screen programs |

`ccc --headless script.txt` runs the terminal logic without a window or GPU and prints screens. `ccc --shot file.bmp` writes every drawn
frame to a bitmap.

## Source layout

| Path | Contents |
|---|---|
| `shell/` | the interpreter, VT emulator, scrollback, console server (Windows) and pty host (Linux, macOS), platform layer (`os_*.h`), SIMD helpers (`simd.h`: SSE2/AVX2 and NEON) |
| `src/` | window (`window_win32.h`, `window_x11.h`, `window_cocoa.h`), glyph rasterizers, Vulkan and CPU renderers (`gpu_vulkan.h`, `cpu_renderer.h`), tabs, input, headless driver |
| `shaders/` | HLSL cell shader, compiled to SPIR-V |
| `fonts/` | Cascadia Mono |
| `icons/` | app icon (`ccc.icns` for macOS, `ccc.png` for Linux) and the script that draws both |

## License

ccc is released under the MIT License (`LICENSE`). The bundled Cascadia Mono font is licensed under the SIL Open Font License 1.1
(`fonts/OFL.txt`).

## Startup timing

`CCC_TRACE=1` prints startup milestones on stderr (`CCC_TRACE=<file>` appends them to a file), in milliseconds since the window
process was created: when the window exists, when the first frame is shown, and when the GPU takes over.

`CCC_GPU=0` keeps the CPU renderer and does not start the GPU: for testing, and for a broken graphics driver.

## GPU watchdog

All Vulkan calls run on a thread of their own. If the GPU does not answer within 150 ms (500 ms for a context's first frame), or the
driver resets, the CPU draws from the next frame on, and ccc tries a new GPU context after 30 seconds. A thread that the driver never
gives back is abandoned; after three of those the CPU keeps drawing.

`CCC_GPU_FAULT=<function>:<n>[+][:<ms>]` simulates a broken driver: the n-th call of that Vulkan function (with `+`, every call from the
n-th on) hangs for ms milliseconds, or forever. `CCC_GPU_FAULT=vkQueueSubmit:200` with `CCC_TRACE=1` shows the switch and the return.
