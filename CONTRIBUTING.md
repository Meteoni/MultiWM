# Maintaining MultiWM

Start with [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) and the invariants at the
top of `src/multiwm/core/shared_types.h`. The headers are chapters of one source file;
compile `src/multiwm/multiwm.cpp` (or run the tests) rather than a header on its own.

## File and namespace ownership

The source roots are `src/multiwm/`, `src/companion/`, `src/animations/`, and
`src/shared/`. Each
chapter folder under `src/multiwm/` has one owner namespace (see ARCHITECTURE.md).
Put new code in the folder whose owner it belongs to. A new file does not need a
new namespace or manager class; split a file when its responsibilities differ,
and keep an algorithm together with its local helpers.

Define model members inside `namespace Model`. Qualify calls across owners,
especially `Platform::Windows`, `Platform::Monitors`, and
`Platform::VirtualDesktop`, so native boundaries are visible. Keep same-owner
calls short. The core model types (`Workspace`, `WindowRecord`, …) are
deliberately usable unqualified; do not add global aliases for functions,
because they hide which owner has side effects.

Shared state that belongs to one owner lives in that owner's namespace in
`src/multiwm/core/runtime_state.h` (for example `Placement::g_pendingProofs`). If a
function from a later chapter is needed earlier, declare it in
`src/multiwm/core/forward_declarations.h`.

Make shared state a class only when several containers must change together,
for example a reset that must not miss one. Declare it in `runtime_state.h` and
define its members in the owner's chapter, as `model/workspace.h` and
`model/workspace_impl.h` do. Keep policy that observes or changes Windows in free
functions. Hold function-local COM pointers in `Platform::VirtualDesktop::ComRef`;
release the long-lived `g_vd` proxies explicitly, because after an Explorer
restart they must be dropped without `Release`.

## Readability rules

- Give each function one explainable operation. Extract substantial decisions
  such as planning a destination or rolling back a move. Keep simple, single-use
  calculations beside their callers; local lambdas are useful for repeated work
  confined to that operation.
- Give interfaces descriptive names and meaningful types. Use enums for choices
  such as `Layout::Axis::X` / `Y`, and named result structs for related outputs.
  Prefer returned values, including `std::optional` when a result can be absent.
  Use a boolean when its two meanings are clear at the call site.
- Declare temporary state near its use and prefer `const` observations. Group
  related state when it has a shared lifetime or invariant.
- Make effects easy to find: observe Windows, calculate a candidate, revalidate
  any native assumptions, then commit model state and placement. Preserve native
  query order when refactoring existing code.
- Explain intent, invariants, and non-obvious failures in comments. Add a short
  contract to a non-obvious interface covering its inputs, result, mutations,
  failure effects, and ownership/lifetime requirements. State whether a failed
  trial leaves partial output or leaves its arguments unchanged.
- Use ordinary control flow, guard clauses, and descriptive intermediate values.
  Review deep nesting and long routines for separate logical operations. Judge
  an extraction by how much easier the caller is to understand.

These practices draw on the [C++ Core Guidelines](https://isocpp.github.io/CppCoreGuidelines/CppCoreGuidelines)
(F.2, F.8, I.4, F.20, ES.6, NL.1–2) and
[Google's function-comment guidance](https://google.github.io/styleguide/cppguide.html#Function_Comments).

## Units, ownership, and native calls

- Settings with a `Dip` suffix are logical pixels at 96 DPI. Layout work areas,
  frames, gesture coordinates, placement requests, and native minimum sizes are
  physical screen pixels. Convert at the monitor/window boundary; record the DPI
  alongside cached native sizes.
- The serialized WM thread owns workspace mutation, reconciliation, placement,
  and private virtual-desktop COM state. Callbacks enqueue work. Repository reads
  return copies; mutate a copy and explicitly save it to commit the change.
- Pointers returned by `Workspace::Find` refer into that particular workspace
  copy. Keep them local and reacquire them after operations that replace or remove
  records. Avoid retaining them across workspace assignment.
- A native observation can become stale during a desktop switch or window
  lifetime change. In particular, `WM_GETMINMAXINFO` executes application code.
  Preserve identity/physical-state checks after the probe and before mutation.
  When a repeated check protects a boundary, explain that reason beside it.
- Failure contracts must describe effects. For example, discovery may repair
  other owners while its requested workspace remains unchanged; a failed overflow
  trial may contain partial state but never saves it or places a window.

## Vocabulary

| Term | Meaning | Example |
| --- | --- | --- |
| Workspace | One virtual desktop and physical monitor's logical state. | Desktop 2 on the left monitor has its own Dwindle order. |
| Record | A known window's membership, preferences, and cached observations. | Floating a window keeps its record and remembered floating frame. |
| Tiled participant | A record in the Tiled state: a member of the layout, listed in `TiledWindows()`. It consumes a slot, except in the Floating layout, whose members have none and float freely. | Three participants produce three rectangles in Columns; in the Floating layout, the same three get none. |
| Suspended window | A retained member temporarily absent from the active layout, with its slot saved. | A maximized tiled editor returns to its saved slot when restored. |
| Pin | A window Windows shows on all virtual desktops, either individually or because its app is pinned. | Pinning a tiled editor suspends it in its home workspace and frees its tile for the other windows. |
| Preferred geometry | Durable user intent, expressed by ratios or weights. | A divider prefers 50% even while a large minimum temporarily requires 65%. |
| Observed geometry | The native window frame sampled from Windows. | An application reports a 700-pixel frame after a 650-pixel placement request. |
| Size origin | Who chose the window's current size. Tile means MultiWM assigned a tile's size, App means the app sized itself, and Chosen means a user, rule or setting chose the size. | MultiWM can adopt the companion's first frame. After that, a minimized window keeps its tile's size until a placement changes it. |
| Conformance lease | A bounded period for a window to settle on its assigned tile, or, for a floating window, on the frame MultiWM just gave it. Every placement MultiWM issues to a workspace's window gets one (the rules and their exceptions are at the top of `placement/conformance.h`). A placement the app didn't answer, or refused, is retried within it. | A snap-back can trigger a repair, also one to another monitor; only a drag counts as the user's move; expiry checks the current tile before floating a persistently displaced window. A floating lease's expiry instead keeps the app's frame. A window floated at the app's own size is held centered, at whatever size the app gives it. |
| User layout mutation | A change the user asks for to a workspace's order, weights or layout. It applies at once, but is rolled back if the windows refuse their new tiles. | Promoting a window whose app then refuses its new tile puts the previous order back and names the app in a toast. |
| Settling window | A tiled window that has just joined the layout (opened, found when its workspace was created, restored, re-tiled or moved in) and hasn't yet been seen holding its tile. Until it has, MultiWM may move it to another tile that fits rather than float it, and blames it first for a conflict it brings. | Un-minimizing an editor whose old slot is now too narrow moves it to a wider slot instead of floating it. |
| Pending floating placement | A floating frame MultiWM still owes a window: a floating rule admitted it, or it became a member of the Floating layout (admitted there, moved in from a tiled layout, restored there, or its workspace switched to Floating or was paused while it had a remembered frame; one without stays where it is). Arrangement applies it once the window can be placed: its desktop is active and the window is not minimized, cloaked or hung. A frame the user drags the window to replaces it. | A window moved back to a Floating desktop just before the switch is still cloaked; it keeps waiting, and gets its floating frame when that desktop is arranged. |
| Paused workspace | A workspace in the Floating layout that keeps the layout it was in, shown dimmed in the tray. Pause Tiling pauses it and puts each window back where it was last left untiled, or leaves it where it is if it has no such place. With Tile Workspace Toggles in Manual mode, a second Tile Workspace pauses it and puts the windows back where they were before tiling. Pause Tiling resumes it with that layout's remembered order and sizes. Tile Workspace tiles it again from where the windows are now. Cycle Layout or a tray layout choice selects the new layout. Automatic mode admits and places new windows as in the Floating layout. | Alt+U on a Dwindle workspace leaves the windows in place and dims the Dwindle icon. In Automatic mode, a browser opened meanwhile is centered. Alt+U again brings the Dwindle dividers back and tiles the browser. The next Alt+U puts every window back where it was before that resume. |
| Held window | Companion only: a window the companion has just placed at its predicted tile. Until MultiWM takes the window over, the companion keeps the app's own moves at that frame; after that, at MultiWM's frame until MultiWM's lease on it ends. A window floated at the app's own size is held centered, and takes each size the app asks for. | WeChat restores its old position 64 ms after showing; the companion keeps it on its tile, so there is no visible jump. |
| Window guard | Companion only: the subclass in front of an app window's own procedure that places the window as it is shown or restored and holds it afterwards, whichever program or call moves it. | A script restores a minimized editor; the editor's guard turns that restore into a restore to its tile. |
| Display change | Other monitors are connected than when MultiWM last looked. It moves the lost monitors' workspaces, not single windows, and returns them when their monitors are back. Until MultiWM has placed a window after that, or the user drags it, the monitor Windows put it on doesn't change its workspace. | An unplugged monitor's three BSP tiles appear on the laptop screen with the same splits. If the laptop had windows on that desktop, they join those, and get their old tiles back once the monitor is plugged in. |
| Match group | Part of a window rule: app, class and title comparisons that must all match. A rule matches a window when any of its groups does. | `chrome.exe, msedge.exe` with a title matching `Picture.in.Picture`. |
| Rule property | Part of a window rule MultiWM asks about wherever it decides, for as long as the window matches: Exclude, Always Float, Drag Moves Its Owner (Trace to owner in code), Keep on Top, Floating Size, Leave Arrow Keys to App, Leave Close Key to App. For each, the first matching rule wins. | A title that starts matching an Exclude rule makes MultiWM let go of the window. |
| Rule action | Part of a window rule that runs on the rule's events: when MultiWM starts managing the window (Float, Tile and Move to monitor / desktop then happen during admission), when its title changes, or when it is focused. With *Run Once*, a rule's actions run once per window. | A Float action on title changes floats a browser window once it becomes picture-in-picture. |

## Verification and review tools

Run the maintained regression suites with the Windhawk compiler:

```powershell
./tests/run.ps1 -CompilerRoot 'C:/path/to/Windhawk/Compiler'
```

Use `-Suite layout`, `-Suite model`, `-Suite reconciliation`, `-Suite companion`, `-Suite restore`, or `-Suite guard` to run one suite.
The layout suite uses the real model/planner without native placement. The
model suite tries every short sequence of workspace operations, breadth first,
then long random ones (shrunk when one fails), on one workspace and on two
desktops across two monitors; `-Deep` goes further and takes a few minutes. The
reconciliation suite uses fake desktop COM responses and test-owned hidden
windows. The companion suite checks show-call preservation and size limits with
test-owned hidden windows and recorded native calls. The restore suite exercises
native min/max restores using app-cloaked windows on a private Win32 desktop.
The guard suite shows, restores and moves a window in every way Windows offers,
from its own thread, another thread and another process, and checks the companion
places and holds it each time.
None of the suites switches the input desktop or real virtual desktops, or moves
other apps. Executables go under `output/tests/`.

On an active Windows desktop, set `MULTIWM_TEST_VISIBLE_BORDER=1` before running
the reconciliation suite to also check the rendered border color. This opt-in
check briefly shows a test window without activating it.

`run.ps1` builds a small isolated launcher and starts each test with
`PROCESS_CREATION_MITIGATION_POLICY_BLOCK_NON_MICROSOFT_BINARIES_ALWAYS_ON`.
The launcher verifies the child's Microsoft-signed-only policy while it is
suspended and stops if isolation cannot be established. Windhawk's injector
skips processes with this policy, and Windows prevents its DLLs from loading.
No global exclusions, mod disabling or Windhawk restart is needed. Keep tests
statically linked and run them through this script; direct `.exe` launches do
not receive the policy. See the [Windows policy documentation](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-process_mitigation_binary_signature_policy)
and [Windhawk's injector](https://github.com/ramensoftware/windhawk/blob/main/src/windhawk/engine/new_process_injector.cpp).

For manual hung-window testing, build and launch the standalone fixture from
the repository root.

```powershell
$CompilerRoot = 'C:/path/to/Windhawk/Compiler'
New-Item -ItemType Directory -Force output/tests | Out-Null
& "$CompilerRoot/bin/clang++.exe" -target x86_64-w64-mingw32 -municode -mwindows -static `
  tests/hung_window.cpp -o output/tests/hung_window.exe
./output/tests/hung_window.exe
```

Let MultiWM tile the resizable window, then click **Hang for 60 seconds**.
Interact with the window during the pause to exercise Windows' ghost window.
The app resumes automatically and can be hung again.

Build with the Windhawk/WHAM compiler configuration. For changes to layout,
ownership, or native sequencing, exercise the affected behavior and compare the
result with the prior implementation. Include failures, stale observations, and
desktop changes; verify that saved preferences and unrelated windows survive.
Keep lasting checks in `tests/`, asserting user-visible behavior and invariants.
Use comparison baselines temporarily during a refactor, then remove copied
implementations, generators, traces, and obsolete reproducers from `output/`.
Retain distinct orientation, policy, and edge cases when they cover different
branches; avoid adding checks just to increase a test count.

The repository's `.clang-tidy` enables advisory function-size and cognitive-
complexity checks. A complexity score above 25, more than 120 lines, or nesting
past 4 is a review prompt. Existing routines can exceed these values while a
focused refactor is in progress. The checks introduce no naming or ABI rewrites.

Enable clang-tidy diagnostics in clangd (WHAM's generated `.clangd` supplies the
editor's compiler configuration), or list every function over the thresholds with:

```powershell
./tests/tidy.ps1 -CompilerRoot 'C:/path/to/Windhawk/Compiler'
```

The Windhawk compiler ships no clang-tidy; the script uses one from `PATH` or the
one bundled with the VS Code C/C++ extension (or pass `-ClangTidy`), and parses
both mods with the compiler's own headers. Use `-Mod multiwm` or `-Mod companion`
for one mod.
See the [clang-tidy check documentation](https://clang.llvm.org/extra/clang-tidy/checks/readability/function-cognitive-complexity.html)
for how branching and nesting contribute to the score.

Review acceptance: can a new contributor explain what an operation decides,
what it changes, and what happens on failure after reading it and its immediate
types?
