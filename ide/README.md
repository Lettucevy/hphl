# HP-HL IDE pre-release v0.2

> Official, lightweight, high-performance Integrated Development Environment (IDE), written **100% natively in HP-HL**.

The **HP-HL IDE pre-release v0.2** is the primary official environment for editing, navigating, building and running HP-HL projects. Written 100% natively in HP-HL with Dear ImGui (Vulkan 1.3 with DirectX 11 fallback), it features a **Monochrome Noir (Black & White)** primary theme accented with the official icon green (`#2ACA17`), Studio UX widgets, multi-target `hpproj.json` project management, integrated Package Browser, and hardware-accelerated 60 FPS rendering.

---

## ✨ Features

* **100% Native HP-HL**: complete dogfooding of the language and its official packages (`math3d`, `window`, `ui`).
* **Real-Time Text Editing**:
  * ASCII and symbol character insertion.
  * `Tab` support (automatic 2-space indentation).
  * Smart line breaking with `Enter`.
  * Deletion with `Backspace` and `Delete` (with line merging).
  * Interactive cursor with mouse-click positioning and arrow-key, `Home` and `End` navigation.
  * Auto-scroll to keep the cursor line always visible.
* **Dynamic Project Explorer**: automatic folder scanning with `list_dir(path)`, showing `.hphl` modules, `.hpkg` manifests, `.lvl` levels and `.md` docs.
* **Tab Management**: multi-file with visual dirty indicator (`*`).
* **Syntax Highlighting Editor**: theme colors for keywords, control flow and comments.
* **Integrated Console & Terminal**: direct `hphlc` command execution with status report and return code.
* **Productive Shortcuts**:
  * `F7`: compile project via `hphlc -O2`.
  * `F5`: compile and run immediately.
  * `Ctrl+S`: save the active tab file.

---

## 🛠️ Building

To compile the IDE natively:

```powershell
# From the ide/ folder
.\build_ide.ps1

# Or from the repository root
powershell -ExecutionPolicy Bypass -File ide\build_ide.ps1
```

The native `ide/HPHL_IDE.exe` binary is generated.

---

## 🎨 Icons and `.hphl` file association

The PNGs in `assets/` (`Hphl-IDE.png`, `HphlFile.png`, 1000×1000) are the
single source of truth for icons. The build derives and applies everything
by itself:

1. `ide/build_ide.ps1` regenerates multi-resolution `assets/*.ico` (16, 24, 32, 48, 64, 128 and 256px) from the PNGs via `System.Drawing` (with `tools/png2ico.py` fallback) whenever a PNG is newer.
2. `ide/addicon.exe` (built from `ide/addicon.c` via MinGW) stamps `Hphl-IDE.ico` as the main icon of `HPHL_IDE.exe` (group id 1).
3. `HphlFile.ico` is copied to `ide/` next to the executable.
4. `Hphl_ImGui_Init` applies the embedded icon (32×32 `ICON_BIG` and 16×16 `ICON_SMALL`) to the Win32 GUI window via `WM_SETICON` / `GCLP_HICON` and enables the Windows dark titlebar (`DWMWA_USE_IMMERSIVE_DARK_MODE`).

To open `.hphl` on double click (HKCU only, no admin needed):

```powershell
powershell -ExecutionPolicy Bypass -File .\ide\register_assoc.ps1
# undo:
powershell -ExecutionPolicy Bypass -File .\ide\register_assoc.ps1 -Unregister
```

This registers the `HPHLIDE.Document` ProgID (`HphlFile.ico` icon,
`"HPHL_IDE.exe" "%1"` command) and the `Applications\HPHL_IDE.exe` entry
("Open with" dialog). The IDE accepts files on the command line
(`HPHL_IDE.exe path\file.hphl`, several included): it opens each one using
the first file's folder as workspace (requires the LLVM backend with
initialized `args()` — see `hphl_init_args`). There is no single instance
yet: each double click opens a new window.

---

## 🏗️ File Structure (MVVM)

```text
ide/
├── Main.hphl            # Entry point, Window setup and 60 FPS loop
├── IdeApp.hphl          # View composition, global shortcuts and render loop
├── models/              # Domain entities (EditorTab, Project, Preferences,
│                        #   Diagnostic, GitStatus, DebugSession)
├── services/           # System integrations (BuildService, FileService, GitService,
│                        #   TemplateService, I18nService, FormatterService, Platform)
├── viewmodels/         # IdeViewModel: central state, commands and anti-allocation caches
├── views/              # Dear ImGui visual components (Toolbar, Explorer, Editor,
│                        #   BottomPanel, StatusBar, Menu + modals)
├── build_ide.ps1       # Automated build script via hphlc
└── package.hpkg        # Standard HP-HL package manifest
```

---

## 🧠 Stable memory at 60 FPS

The IDE renders continuously at 60 frames per second, so any per-frame heap
allocation (string concatenation, `toString(i)` per line, `sub_str`/`char_at`
in loops) shows up in Task Manager as endlessly "allocating memory" until the
next minor GC. The current defenses, all behavior-preserving, are:

* **Cached icons in the ViewModel** (`vm.iconPlay`, `vm.iconFileCode`, ...,
  resolved once in the constructor) — views never call `ICON_*()` in loops.
* **Cached explorer grouping** (`EnsureExplorerCache()`): regroups by folder
  only when the file list changes, into parallel lists (`explorerFolders`,
  `explorerRootFiles`/`explorerRootNames`/`explorerRootLabels`/`explorerRootCtx`,
  `explorerItemFolder`/`explorerItemName`/`explorerItemLabel`/`explorerItemCtx`);
  frames only index the fields without building any string (and without
  creating aliased locals — see `docs/performance_guide.md`, section 5).
* **Bounded terminal**: retained output truncated at 800 lines (`TrimConsole()`,
  enforced in `Update()`), rendering of the last 250 lines, and `ide_run.log`
  re-reads at most every 200 ms (`lastLogPollMs`).
* **Leak-free runtime**: the GC thread cache returns overflow to the OS, is
  capped at 4096 blocks/bin, and refills without a shared slab (see
  `docs/performance_guide.md`, section 6) — the IDE stays flat at ~130–142 MB
  instead of climbing ~12 MB/s.
* **No-O(n²) hot paths**: autocomplete prefix by indexes with `ord()`
  (zero alloc), `Find`/`Replace` via C-level `split(text, "\n")`,
  precomputed lowercase keywords (`autoKeywordsLower`).

Validation suites: `tools/test.ps1 -Suite positive`, `-Suite llvm`
(110/110) and `tests/scripts/test_ide_v3_features.hphl` (60 render frames
crash-free).

## 🧠 Minimized behavior

When minimized, the main loop (`Main.hphl`) skips all UI work via
`ImGuiIsMinimized()` and sleeps 10 ms per iteration, keeping only message
pumping (`PollEvents`) — previously, infinite waits in the Vulkan swapchain
froze the loop and Windows flagged it "not responding". The native backend
also ignores zero-area acquire/present and uses bounded timeouts (see
`packages/imgui/README.md`). Background processes keep accumulating output
in `ide_run.log`, shown on restore.
