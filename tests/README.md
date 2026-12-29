# RXDK-Libs tests

`RxdkTests` is one RXDK title that runs every library check and prints a
`PASS`/`FAIL` line per check — so a single boot on xemu or real hardware verifies
the lot. It's the place to turn a claim ("does X actually work?") into a runnable
result. Open `RxdkTests.sln` in Visual Studio (with the RXDK extension) or open
the `RxdkTests/` folder in VS Code.

## What it checks

| Section | Verifies |
|---------|----------|
| C11 thread timeouts | `mtx_timedlock` / `cnd_timedwait` honor their deadline (`thrd_timedout`) instead of blocking forever. |
| Relative paths | default cwd is `D:\` (title dir), and relative `fopen`/`stat` resolve there (a deployed `probe.dat`). |
| Text mode | a mode without `"b"` translates CR LF and LF as Microsoft's CRT does, narrow and wide, with `ftell`/`fseek`/`fgetpos`/`ungetc`/`freopen` and positions when appending. C++ stream positions (`tellg`, `seekg`, writing after reading) are in `stdlib/t_fstream_text.cpp`. |
| MSVC string format | `%S`/`%C`/`%I64d` are translated through the bounded `snprintf`/`vsnprintf` (SDL's `SDL_vsnprintf` path). |
| Wide printf bounds | `_snwprintf`/`_vsnwprintf` with text that fits, exactly fills and overflows the buffer. |
| `HRESULT` codes | A title's `E_INVALIDARG` and the rest are Windows' values, which the libraries return. |
| `CancelIo` | Links, succeeds with nothing pending, and leaves the file usable. |
| `_snprintf` | Text that exactly fills the buffer returns its length, unterminated; longer text returns -1. |
| `new (std::nothrow)` | Returns null, rather than throwing or aborting, when there is not the memory. |
| XOnline logon | `XOnlineLogon`, its task, `XOnlineLogonTaskGetResults`, `XOnlineGetLogonUsers` and `XOnlineGetServiceInfo` report the codes of `xonline.h`: no network connection with the cable out, cannot access the service without Xbox Live. `_XOnlineDeleteCacheFile` refuses a type there is none of, finds nothing the second time, and needs `XOnlineStartup`. `scripts\check-xonline-constants.ps1` checks the constants on the host. |
| Network shut down | Socket, XNet and XOnline calls made after cleanup or before startup are refused (`WSANOTINITIALISED`, `XONLINE_E_NOT_INITIALIZED`) instead of crashing, and networking still starts afterwards. Only an optimised build can fail this, so run it in Release too. |
| Memory unit | `XReadMUMetaData` reads a unit's header without writing over it, mounted or not. Skipped with no unit fitted. A library that fails this overwrites the unit, so use a spare. |
| C++ exceptions | throw across a frame, destructor on unwind, catch-by-type, `what()`, rethrow. Needs `"exceptions": true`. |

## Running it

**Build the libs it links, and stage them into the SDK** the project resolves
(`C:\ProgramData\RXDK\sdk\lib`, one flat folder: `libc.lib` is Release, `libcd.lib`
Debug), so the test exercises *current* source. For a single lib, from the repo root:

```powershell
C:\ProgramData\RXDK\tools\Rxdk.Cli.exe build-sdk-lib --repo-root . --manifest build\sdk\libc.json --config Debug
.\scripts\split-sections.ps1
```

(`build-sdk-lib` builds one manifest exactly as `build-sdk`, which `scripts\compile.ps1`
runs, builds them all; a sibling RXDK-Tools checkout's `Rxdk.Cli.dll` takes the same
arguments through `dotnet`. `split-sections.ps1` gives the objects the per-function
sections the shipped libs have.) Then copy `build-out\lib\libc.lib` over the SDK's
`libcd.lib` (`--config Release` for `libc.lib`). For a full refresh, `build.ps1` +
`scripts\publish-sdk.ps1`.

**In VS / VS Code:** build `RxdkTests`, then Deploy to your Xbox / Launch in
xemu, and read the `DbgPrint` output on xbWatson.

**On xemu from the command line** (devkit build, so `DbgPrint` reaches the
serial port): point the DVD at the ISO and route serial to stdout —

```bash
# from the xemu working dir (portable config with relative rom paths):
#   set dvd_path in xemu.toml to <...>\RxdkTests\out\Debug\XISO\RxdkTests.iso
./xemu.exe -device lpc47m157 -serial stdio
```

The `-device lpc47m157 -serial stdio` pair is what surfaces `DbgPrint`; without
it the debug output only shows in xemu's own debug view.

## Findings so far

- **Relative `fopen`/`stat` now resolve against the title dir.** `fopen`/`stat`
  go through libc's `nt_open` (fileio.c), which used to skip the cwd entirely, so
  a relative path became `\??\<name>` with no drive and failed — independent of
  the cwd default. `nt_open` now shares `__rxdk_norm_path` (dirio.c), so
  `fopen("data/x.dat")` reaches `D:\data\x.dat`. Verified on xemu.
- **C++ exceptions work** — the stdlib suite's `exceptions` section passes on
  xemu (9/9). libunwind finds the title's FDEs only between `___eh_frame_start`
  and `___eh_frame_end`; the link puts the end marker in `.eh_frame$z` so it
  sorts after every contribution (archive members included), and the engine
  fails the link if the markers do not bracket the whole section.
- **Verified working:** the C11 timed primitives, the `D:\` cwd default, and the
  MSVC `%S`/`%C`/`%I64` translation through `snprintf`/`vsnprintf` — all PASS on
  xemu. The title compile also confirms `-march=pentium3` (no SSE2) and
  `-fno-builtin`.

## NothrowNewTest (operator new without exceptions)

`NothrowNewTest` is built with `"exceptions": false`, so RXDK links it with the
XDK's operator new (`libcppnothrow`) and compiles it `-fcheck-new`. It checks
that ordinary allocations (`new`, `new[]`, aligned `new`, `std::vector`) still
work, that a failed `new`, `new[]`, `new (std::nothrow)`, aligned `new` and
`operator new()` return NULL without running a constructor, and that a failed
`new` runs the handler set with `std::set_new_handler` until the handler removes
itself. It prints `PASS`/`FAIL` lines and a total like `RxdkTests`; run both
configurations, since Debug links `libcppnothrowd`.

## MouseTest (hands-on, real hardware)

`MouseTest` checks XAPI's USB mouse support (`XDEVICE_TYPE_DEBUG_MOUSE`), which
needs a person moving a real mouse, so it is not part of `RxdkTests`. Plug a HID
mouse into any controller port through a port-to-USB adapter, build
`MouseTest/`, run it on the kit, and move, click and scroll for up to five
minutes. Its `OutputDebugStringA` lines (xbWatson, or any XBDM notification
listener) show the ports XAPI sees devices on and one line per new report:
`dwPacketNumber`, buttons, and the X/Y/wheel motion since the previous read.

A working mouse shows the packet number climbing while it moves, buttons
`0x01`/`0x02`/`0x04` for left/right/middle, and wheel steps. A mouse that is
opened but never reports a packet is not being read (verified on a devkit with
the XDK-faithful `XID_MouseOpen`, which was missing before).

## Adding a check

Add a `section_*()` to `RxdkTests/main.cpp`, call it from `main()`, and report
with `check(cond, "name")`. Keep the exceptions section last — if EH is broken an
uncaught throw ends the process, so everything else must report first.
