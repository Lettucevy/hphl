// ===========================================================================
// llvmapi.h — Backend LLVM API real (Milestone 3, etapa final)
// ===========================================================================
#pragma once

#include <string>

namespace hphl {

// Compila o IR textual do Irgen via a C API do LLVM (libLLVM-22):
// parse -> verify -> [otimização -O1..-O3 via pass manager (Milestone 4)] ->
// object file nativo do host. Retorna false + mensagem em err em caso de falha.
// optLevel: 0 = sem passes (igual ao clang -O0); 1..3 = default<O1..O3>.
//
// M10.5 (v0.51): targetTriple vazio = host nativo (x86-64); não-vazio =
// cross-compilation (ex.: 'aarch64-linux-gnu', 'wasm32-unknown-unknown').
// Os alvos AArch64/WebAssembly/X86 são inicializados explicitamente.
//
// Fase 2 (LTO): runtimeBcPath não-vazio + targetTriple vazio + optLevel > 0
// linka o bitcode do runtime (clang -emit-llvm) ao módulo do usuário antes
// de otimizar (LLVMLinkModules2), permitindo inlining cross-module dos
// fast-paths (hphl_struct_alloc, hphl_fast_zero, barreiras). Os símbolos
// definidos pelo runtime são internalizados, de modo que o .o resultante
// continua linkável junto ao runtime.o tradicional (sem duplicatas).
// Com --target (cross) ou -O0, o LTO é recusado com erro explícito.
struct LlvmEmitOptions {
  int optLevel = 0;          // 0 = O0, 1..3 = O1..O3
  int optSize = 0;           // 0 = speed, 1 = -Os, 2 = -Oz
  std::string targetTriple;  // vazio = host nativo
  std::string runtimeBcPath; // vazio = sem LTO
  std::string cpu;           // "", "x86-64", "x86-64-v2", "x86-64-v3", "native"
  bool functionSections = true;
  bool dataSections = true;
};

bool llvmEmitObjectFileEx(const std::string& irText, const std::string& objPath,
                          const LlvmEmitOptions& opts, std::string& err);

bool llvmEmitObjectFile(const std::string& irText, const std::string& objPath,
                        int optLevel, std::string& err,
                        const std::string& targetTriple = "",
                        const std::string& runtimeBcPath = "");

} // namespace hphl