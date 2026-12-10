# HP-HL Public Documentation (`1.8.0-dev` Pre-Release)

> [!WARNING]
> **EXPERIMENTAL PRE-RELEASE (`1.8.0-dev`) — NOT READY FOR PRODUCTION USE.**
> HP-HL is under active development toward `2.0.0`. Syntax, standard library APIs, CLI flags, and Runtime ABI `200` may change without notice between pre-release drops.

This directory contains the **official bilingual technical manual** for the HP-HL programming language, structured after an aviation flight manual (Operating Limitations → Architecture/Toolchain → Specifications → Procedures → Guides).

## Entry Points

- **English Manual:** [index.md](index.md) · [Full Table of Contents](SUMMARY.md)
- **Manual em Português (PT-BR):** [pt/index.md](pt/index.md)
- **Pre-Release Notes (`1.8.0-dev`):** [EN](releases/RELEASE_NOTES_v1.8.0-dev.md) · [PT-BR](pt/release_notes_1_8_0_dev.md)

## Core Reference Manuals

| Manual | English | Português | Scope |
| :--- | :--- | :--- | :--- |
| **Operating Limitations & Envelope** | [index.md](index.md) | [pt/index.md](pt/index.md) | Stability matrix, production warnings, subsystem readiness |
| **Architecture & Selfhost** | [reference/architecture.md](reference/architecture.md) | [pt/reference_architecture.md](pt/reference_architecture.md) | Pipeline, HIR/MIR, backend parity, 3-stage bootstrap |
| **CLI Reference (`hphlc`)** | [reference/cli.md](reference/cli.md) | [pt/reference_cli.md](pt/reference_cli.md) | All flags, `--release`, `--lto`, cross-targets, exit codes |
| **Native ABI & Layout** | [reference/abi.md](reference/abi.md) | [pt/reference_abi.md](pt/reference_abi.md) | ABI `200`, 8B GC header, C-layout structs, `sret`, varargs |
| **Language Reference** | [reference/language.md](reference/language.md) | [pt/reference_language.md](pt/reference_language.md) | Grammar, types, enums v2, `match`, generics, `comptime` |
| **Memory & GC Reference** | [reference/memory.md](reference/memory.md) | [pt/reference_memory.md](pt/reference_memory.md) | Generational GC, policies, escape analysis, `@nogc` |
| **FFI & C Interop** | [reference/ffi.md](reference/ffi.md) | [pt/reference_ffi.md](pt/reference_ffi.md) | `extern "lib"`, bindgen, `callback_bind`, unsafe memory |
| **Diagnostics & Crash Recovery** | [reference/diagnostics.md](reference/diagnostics.md) · [CRASH_CONTAINMENT.md](CRASH_CONTAINMENT.md) | [pt/reference_diagnostics.md](pt/reference_diagnostics.md) | Error codes, `crash.log`, fault triage |

## Repository Examples & Mini-Projects

- **`examples/`** — Focused language snippets (`core`, `cookbook`, `parallel`, `gc`, `modules`, `crypto`, `security`, `showcase`).
- **`examples/samples/`** — Complete interactive mini-projects:
  - `examples/samples/ai_race/`: 2D Neuroevolution Racing Simulator at 60 FPS in Skia with `.hpnn` model persistence.
  - `examples/samples/llm_chat/`: Multi-turn Conversational AI Chatbot with context memory and streaming.
  - `examples/samples/cv_detector/`: Computer Vision Feature Extractor (BMP/PPM/PNG, 2D convolution, Gaussian blur, Sobel, Max Pooling).
  - `examples/samples/llm_generator/`: Auto-regressive Mini-Transformer Text Generator with causal self-attention and RMSNorm.
