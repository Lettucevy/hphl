# HP-HL Technical Manual — Table of Contents (`1.8.0-dev` Pre-Release)

> **Status:** Experimental Pre-Release (`1.8.0-dev`) · Runtime ABI `200` · **Not Ready for Production**

- [Manual Overview & Operating Limitations](index.md)
- [Manual em Português (PT-BR)](pt/index.md)

## Section 0 — Operating Limitations, Status & Releases
- [v1.8.0-dev Pre-Release Notes](releases/RELEASE_NOTES_v1.8.0-dev.md)
- [v1.0.0 Release Notes (Archive)](releases/RELEASE_NOTES_v1.0.0.md)
- [HP-HL v2 Living Backlog & Status](v2-status.md)
- [Known Issues & Workarounds](known_issues.md)
- [Compatibility Policy (`1.8.0-dev` / v2)](../COMPAT.md)
- [Versioning & Runtime ABI Policy](COMPAT.md)

## Section 1 — System Architecture & CLI Toolchain
- [Compiler Architecture, Backends & Self-Hosting](reference/architecture.md)
- [CLI Reference Manual (`hphlc`)](reference/cli.md)

## Section 2 — Language Specification
- [Complete Language Syntax & Semantics Reference](reference/language.md)

## Section 3 — Memory Model, GC & Concurrency
- [Memory Model, Policies & Generational GC (`ABI 200`)](reference/memory.md)
- [Performance Guide: Structs vs Classes & Zero-Cost Patterns](performance_guide.md)
- [Concurrency & Multithreading](tutorial/30min.md#lesson-4--concurrency-with-channels-and-spawn-6-min)

## Section 4 — Native ABI, Data Layout & FFI
- [Native ABI, Data Layout & Binary Guarantees](reference/abi.md)
- [FFI v2 & Native C Interoperability](reference/ffi.md)

## Section 5 — Standard Library & Runtime Primitives
- [Standard Library (`stdlib`)](stdlib/index.md)
- [Runtime Primitives & Intrinsics](stdlib/runtime.md)

## Section 6 — Normal & Abnormal Procedures
- [Build & Installation Manual](installation.md)
- [Package Management & Modules (`.hpproj` / `package.hpkg`)](PACKAGES.md)
- [Diagnostics & Error Codes (`E####`)](reference/diagnostics.md)
- [Abnormal Procedures: Crash Containment (`crash.log`)](CRASH_CONTAINMENT.md)
- [Migration Guide (`1.0.0` → `1.8.0-dev` / v2)](migration.md)

## Section 7 — Tutorials, Cookbooks & Domain Guides
- [HP-HL in 30 Minutes](tutorial/30min.md)
- [Design Patterns Cookbook](cookbook/index.md)
- [Game Engine Architecture with Vulkan](vulkan_game_engines.md)
- [WebAssembly, Canvas & Web Integration](webassembly.md)
- [License & Legal Notices](license.md)
