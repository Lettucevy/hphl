# HP-HL Package Architecture & Management (SDK v1 & v2)

This document specifies the package system, external module architecture, and distribution pipeline for the **HP-HL** programming language across **v1.4.0-dev** and the upcoming **SDK v2**.

---

## 1. Overview

HP-HL provides a hybrid package management model combining the speed of **Cargo** (Rust), the visual accessibility of **NuGet** (Visual Studio), and the zero-overhead requirements of real-time game engines and systems development.

Packages are organized into two tiers:
1. **Official Core Packages:** Maintained by the core language team (`vulkan`, `imgui`, `skia`, `window`, `math3d`, `audio`, `tensor`, `autograd`, `nn`, `cv`, `llm`, `rl`, `net`, `sql`, `meshoptimizer`, `dlss`, `nrd`, `system`). Distributed via GitHub and installed with 1 click in the IDE.
2. **Third-Party & Community Packages:** Created by external developers. They require no centralized approval: simply drag and drop the package directory into `C:\HPHL\packages` to make it universally available.

---

## 2. Directory Hierarchy

When the HP-HL SDK is installed on Windows, it standardizes around:

```
C:\HPHL\
├── bin\                      # Compiler & IDE binaries (hphlc.exe, HPHL_IDE.exe)
├── include\                  # C Runtime headers (runtime.h, runtime_api.h)
├── lib\                      # Static libraries and LLVM archives
├── docs\                     # Offline documentation
└── packages\                 # GLOBAL PACKAGES CACHE (Official & Community)
    ├── vulkan\
    ├── imgui\
    ├── skia\
    ├── math3d\
    ├── audio\
    ├── tensor\
    ├── net\
    ├── sql\
    └── [community_pkgs]\     # Drag & dropped community packages
```

---

## 3. Official Packages & IDE Package Browser

The **HP-HL IDE pre-release v0.2** provides a built-in **Package Browser** (`Ctrl+Shift+B` or `Options > Package Browser`):
- **Browse Tab:** Search and filter all official modules.
- **1-Click Installation:** Updates `"packages"` and `"copyDlls"` in `hpproj.json`, automatically wiring all package directories into `HPHL_LIBDIR` and `PATH` during build & run.
- **Native DLL Sync:** Automatically copies precompiled dynamic libraries to the target executable directory (`build/bin/`).

---

## 4. Community & Third-Party Packages (Drag & Drop)

1. Receive or download the community package folder.
2. Open the SDK global folder by clicking **`[ 📂 SDK Folder (C:\HPHL\packages) ]`** in the IDE Package Browser.
3. Drag & drop the folder into `C:\HPHL\packages`.
4. Import directly in any project:
   ```hphl
   import my_physics_package;
   ```

---

## 5. Package Manifest (`package.hpkg`)

```
package {
  name: "my_package",
  version: "1.0.0",
  description: "Community library for HP-HL",
  author: "Community Developer",
  license: "MIT"
}
```

---

## 6. Compiler & Project Manifest Integration

Projects declare packages and search paths in `hpproj.json`:

```json
{
  "name": "GameProject",
  "version": "1.0.0",
  "entry": "main.hphl",
  "packages": [
    "vulkan",
    "math3d",
    "my_package"
  ],
  "includeDirs": [
    "C:\\HPHL\\packages",
    "C:\\Projetos\\HPHL\\packages",
    "."
  ]
}
```

---

## 7. SDK v2 Roadmap

| Feature | Description | Target |
| :--- | :--- | :--- |
| **`hphl pkg` CLI** | Terminal commands: `hphl pkg install <name>`, `update`, `remove`. | **SDK v2** |
| **Direct Git URLs** | Install directly from GitHub / GitLab repositories. | **SDK v2** |
| **Ed25519 & SHA-512** | Cryptographic package signing and checksum verification. | **SDK v2** |
| **Community Registry** | Online registry web portal and indexer. | **SDK v2** |
| **SDK v2 Installer** | Dedicated Windows installer configuring `C:\HPHL\packages` out-of-the-box. | **SDK v2** |
