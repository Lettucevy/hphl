// ===========================================================================
// llvmapi.cpp — Backend LLVM API real (Milestone 3, etapa final)
//
// Usa a C API do LLVM (libLLVM-22, MSYS2 ucrt64) para compilar o IR textual
// do Irgen: parse, verificação, (Milestone 4) otimização via pass manager e
// emissão do object file nativo do host — sem depender de um clang/llc externo
// no pipeline. O link final (runtime.c) fica com gcc, como nos demais backends.
// ===========================================================================

#include "llvmapi.h"
#include <llvm-c/Analysis.h>
#include <llvm-c/BitReader.h>
#include <llvm-c/Core.h>
#include <llvm-c/ErrorHandling.h>
#include <llvm-c/IRReader.h>
#include <llvm-c/Linker.h>
#include <llvm-c/Target.h>
#include <llvm-c/TargetMachine.h>
// C++ API para o pass manager: o LLVMRunPasses (C API) crasha (0xC0000005)
// no libLLVM-22 do MSYS2 com QUALQUER pipeline; o PassBuilder C++ funciona
// (símbolos exportados pelo DLL — verificado com repro mínimo em 2026-08-16)
#include "llvm/IR/Module.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Passes/PassBuilder.h"
#include "llvm/Passes/OptimizationLevel.h"
#include "llvm/Transforms/IPO/AlwaysInliner.h"
#include "llvm/Target/TargetMachine.h"
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <map>
#include <set>
#include <string>

namespace hphl {

// Fase 2 (LTO): linka o bitcode do runtime ao módulo do usuário e
// internaliza os símbolos definidos pelo runtime. Retorna true + ltoMerged
// em caso de sucesso. Exige optLevel > 0: o Irgen emite agregados de struct
// na pilha com retorno de ponteiro interno + alwaysinline, o que só é
// válido após o AlwaysInlinerPass (em -O0 o ponteiro pendurado escapa).
static bool linkRuntimeBitcode(LLVMModuleRef userMod, LLVMContextRef ctx,
                               const std::string& bcPath, std::string& err) {
  LLVMMemoryBufferRef buf = nullptr;
  char* msg = nullptr;
  if (LLVMCreateMemoryBufferWithContentsOfFile(bcPath.c_str(), &buf, &msg)) {
    err = std::string("lto: não foi possível ler o bitcode '") + bcPath + "'" +
          (msg ? std::string(": ") + msg : "");
    if (msg) LLVMDisposeMessage(msg);
    return false;
  }
  LLVMModuleRef rtMod = nullptr;
  if (LLVMGetBitcodeModuleInContext2(ctx, buf, &rtMod)) {
    err = "lto: bitcode inválido em '" + bcPath +
          "' (apague o .bc e recompile)";
    LLVMDisposeMemoryBuffer(buf);
    return false;
  }
  // Nomes definidos pelo runtime (para internalizar após o link). "main"
  // nunca vem do runtime, mas é excluído por segurança.
  std::set<std::string> rtFuncs;
  for (LLVMValueRef f = LLVMGetFirstFunction(rtMod); f;
       f = LLVMGetNextFunction(f)) {
    if (LLVMIsDeclaration(f)) continue;
    const char* n = LLVMGetValueName(f);
    if (n && *n && std::string(n) != "main") rtFuncs.insert(n);
  }
  std::set<std::string> rtGlobals;
  for (LLVMValueRef g = LLVMGetFirstGlobal(rtMod); g;
       g = LLVMGetNextGlobal(g)) {
    LLVMLinkage l = LLVMGetLinkage(g);
    if (l == LLVMExternalLinkage || l == LLVMCommonLinkage) {
      const char* n = LLVMGetValueName(g);
      if (n && *n && std::string(n) != "main") rtGlobals.insert(n);
    }
  }
  std::set<std::string> rtAliases;
  for (LLVMValueRef a = LLVMGetFirstGlobalAlias(rtMod); a;
       a = LLVMGetNextGlobalAlias(a)) {
    if (LLVMIsDeclaration(a)) continue;
    const char* n = LLVMGetValueName(a);
    if (n && *n) rtAliases.insert(n);
  }
  // Alinha triple/layout do usuário aos do runtime (toolchain mingw-gnu)
  // ANTES do link; o módulo do Irgen declara triple msvc por padrão.
  const char* rtTriple = LLVMGetTarget(rtMod);
  const char* rtDL = LLVMGetDataLayoutStr(rtMod);
  if (rtTriple && *rtTriple) LLVMSetTarget(userMod, rtTriple);
  if (rtDL && *rtDL) LLVMSetDataLayout(userMod, rtDL);
  if (LLVMLinkModules2(userMod, rtMod)) {
    err = "lto: falha ao linkar o bitcode '" + bcPath + "' ao módulo";
    return false;
  }
  // Internaliza o que veio do runtime: o .o fundido continua linkável
  // junto ao runtime.o tradicional, sem símbolos duplicados.
  for (const auto& n : rtFuncs) {
    LLVMValueRef f = LLVMGetNamedFunction(userMod, n.c_str());
    if (f && !LLVMIsDeclaration(f)) LLVMSetLinkage(f, LLVMInternalLinkage);
  }
  for (const auto& n : rtGlobals) {
    LLVMValueRef g = LLVMGetNamedGlobal(userMod, n.c_str());
    if (g && !LLVMIsDeclaration(g)) LLVMSetLinkage(g, LLVMInternalLinkage);
  }
  for (const auto& n : rtAliases) {
    LLVMValueRef a = LLVMGetNamedGlobalAlias(userMod, n.c_str(), n.size());
    if (a && !LLVMIsDeclaration(a)) LLVMSetLinkage(a, LLVMInternalLinkage);
  }
  return true;
}

// Milestone 4 + v2 BIN-002: roda o pipeline default<O1..O3/Os/Oz> do pass manager C++ do LLVM
static bool optimizeModule(LLVMModuleRef mod, LLVMTargetMachineRef tm, int optLevel, int optSize, std::string& err) {
  try {
    llvm::Module* lm = llvm::unwrap(mod);
    llvm::TargetMachine* ltm = reinterpret_cast<llvm::TargetMachine*>(tm);
    llvm::PipelineTuningOptions pto;
    if (optLevel >= 2 && optSize == 0) {
      pto.LoopInterleaving = true;
      pto.LoopVectorization = true;
      pto.SLPVectorization = true;
      pto.LoopUnrolling = true;
    } else if (optSize > 0) {
      pto.LoopUnrolling = false;
      pto.LoopInterleaving = false;
      pto.LoopVectorization = false;
      pto.SLPVectorization = (optSize == 1);
    }
    llvm::PassBuilder pb(ltm, pto);
    llvm::LoopAnalysisManager lam;
    llvm::FunctionAnalysisManager fam;
    llvm::CGSCCAnalysisManager cgam;
    llvm::ModuleAnalysisManager mam;
    pb.registerModuleAnalyses(mam);
    pb.registerCGSCCAnalyses(cgam);
    pb.registerFunctionAnalyses(fam);
    pb.registerLoopAnalyses(lam);
    pb.crossRegisterProxies(lam, fam, cgam, mam);
    llvm::OptimizationLevel level =
        (optSize >= 2)    ? llvm::OptimizationLevel::Oz
        : (optSize == 1)  ? llvm::OptimizationLevel::Os
        : (optLevel >= 3) ? llvm::OptimizationLevel::O3
        : (optLevel == 2) ? llvm::OptimizationLevel::O2
                          : llvm::OptimizationLevel::O1;
    llvm::ModulePassManager mpm;
    if (optLevel >= 2 || optSize > 0) {
      mpm.addPass(llvm::AlwaysInlinerPass());
    }
    mpm.addPass(pb.buildPerModuleDefaultPipeline(level));
    mpm.run(*lm, mam);
  } catch (const std::exception& e) {
    err = "passes falharam: " + std::string(e.what());
    return false;
  } catch (...) {
    err = "passes falharam: exceção desconhecida";
    return false;
  }
  return true;
}

bool llvmEmitObjectFile(const std::string& irText, const std::string& objPath,
                        int optLevel, std::string& err,
                        const std::string& targetTriple,
                        const std::string& runtimeBcPath) {
  LlvmEmitOptions opts;
  opts.optLevel = optLevel;
  opts.targetTriple = targetTriple;
  opts.runtimeBcPath = runtimeBcPath;
  return llvmEmitObjectFileEx(irText, objPath, opts, err);
}

bool llvmEmitObjectFileEx(const std::string& irText, const std::string& objPath,
                          const LlvmEmitOptions& opts, std::string& err) {
  const int optLevel = opts.optLevel;
  const int optSize = opts.optSize;
  const std::string& targetTriple = opts.targetTriple;
  const std::string& runtimeBcPath = opts.runtimeBcPath;
  // inicializa o target nativo (x86-64) — na C API do LLVM 22 os inits
  // por-target ficam atrás das macros LLVM_NATIVE_TARGET*
  LLVMInitializeNativeTarget();
  LLVMInitializeNativeAsmPrinter();
  // Fase 2 (LTO): o runtime fundido contém inline asm (zeroing/cópia AVX2);
  // a emissão precisa do asm parser nativo para processá-lo.
  LLVMInitializeNativeAsmParser();
  if (!targetTriple.empty()) {
    // M10.5: alvos de cross-compilation compilados dentro do libLLVM-22
    // (llvm-config --targets-built confirma AArch64 e WebAssembly); a ordem
    // importa: TargetInfo -> Target -> TargetMC -> AsmPrinter
    LLVMInitializeAArch64TargetInfo();
    LLVMInitializeAArch64Target();
    LLVMInitializeAArch64TargetMC();
    LLVMInitializeAArch64AsmPrinter();
    LLVMInitializeWebAssemblyTargetInfo();
    LLVMInitializeWebAssemblyTarget();
    LLVMInitializeWebAssemblyTargetMC();
    LLVMInitializeWebAssemblyAsmPrinter();
  }

  LLVMContextRef ctx = LLVMContextCreate();
  if (!ctx) {
    err = "LLVMContextCreate falhou";
    return false;
  }

  // o buffer é consumido pelo parse
  LLVMMemoryBufferRef buf =
      LLVMCreateMemoryBufferWithMemoryRangeCopy(irText.data(), irText.size(),
                                                "hphl.ll");
  if (!buf) {
    err = "falha ao criar memory buffer do IR";
    LLVMContextDispose(ctx);
    return false;
  }

  const bool prof = (std::getenv("HPHL_PROFILE") != nullptr);
  auto t0 = std::chrono::steady_clock::now();

  LLVMModuleRef mod = nullptr;
  char* msg = nullptr;
  if (LLVMParseIRInContext2(ctx, buf, &mod, &msg)) {
    err = msg ? msg : "falha ao parsear o IR";
    if (msg) LLVMDisposeMessage(msg);
    LLVMContextDispose(ctx);
    return false;
  }
  auto t_parse = std::chrono::steady_clock::now();

  if (LLVMVerifyModule(mod, LLVMReturnStatusAction, &msg)) {
    err = msg ? msg : "IR inválido";
    if (msg) LLVMDisposeMessage(msg);
    LLVMDisposeModule(mod);
    LLVMContextDispose(ctx);
    return false;
  }
  auto t_vpre = std::chrono::steady_clock::now();

  // Fase 2 (LTO): funde o bitcode do runtime antes de otimizar, de modo
  // que o AlwaysInlinerPass + O1..O3 enxerguem os corpos dos fast-paths.
  bool ltoMerged = false;
  if (!runtimeBcPath.empty()) {
    if (!targetTriple.empty()) {
      err = "lto: --lto não é suportado com --target (cross-compilation)";
      LLVMDisposeModule(mod);
      LLVMContextDispose(ctx);
      return false;
    }
    if (optLevel <= 0) {
      err = "lto: --lto exige -O1 ou superior "
            "(agregados de pilha exigem o AlwaysInlinerPass)";
      LLVMDisposeModule(mod);
      LLVMContextDispose(ctx);
      return false;
    }
    if (!linkRuntimeBitcode(mod, ctx, runtimeBcPath, err)) {
      LLVMDisposeModule(mod);
      LLVMContextDispose(ctx);
      return false;
    }
    ltoMerged = true;
    if (LLVMVerifyModule(mod, LLVMReturnStatusAction, &msg)) {
      err = msg ? msg : "IR inválido após o link LTO";
      if (msg) LLVMDisposeMessage(msg);
      LLVMDisposeModule(mod);
      LLVMContextDispose(ctx);
      return false;
    }
  }

  // M10.5: triple do host ou de cross-compilation (--target); a normalização
  // cobre formas curtas como 'aarch64-linux-gnu' e 'wasm32'.
  // Com LTO, o triple já foi alinhado ao do runtime (mingw-gnu) no link.
  char* triple = nullptr;
  if (ltoMerged) {
    const char* t = LLVMGetTarget(mod);
    triple = t ? LLVMCreateMessage(t) : nullptr;
    if (!triple) {
      err = "lto: módulo fundido sem target triple";
      LLVMDisposeModule(mod);
      LLVMContextDispose(ctx);
      return false;
    }
  } else {
    triple = targetTriple.empty() ? LLVMGetDefaultTargetTriple()
                                  : LLVMNormalizeTargetTriple(
                                        targetTriple.c_str());
  }
  if (!triple) {
    err = "triple inválida: '" + targetTriple + "'";
    LLVMDisposeModule(mod);
    LLVMContextDispose(ctx);
    return false;
  }
  LLVMSetTarget(mod, triple);

  LLVMTargetRef target = nullptr;
  if (LLVMGetTargetFromTriple(triple, &target, &msg)) {
    err = std::string(msg ? msg : "target não encontrado para a triple") +
          " ('" + triple + "')";
    if (msg) LLVMDisposeMessage(msg);
    LLVMDisposeMessage(triple);
    LLVMDisposeModule(mod);
    LLVMContextDispose(ctx);
    return false;
  }

  // M10.5: em alvos WASM, marca toda função DEFINIDA com o atributo
  // 'wasm-export-name' — o AsmPrinter grava o flag WASM_SYMBOL_EXPORTED na
  // tabela de símbolos do objeto e o wasm-ld promove essas entradas à seção
  // EXPORT no link (tornando-as chamáveis do host Node/navegador)
  std::string tripleStr = triple;
  bool isWasm = tripleStr.rfind("wasm32", 0) == 0 ||
                tripleStr.rfind("wasm64", 0) == 0;
  if (isWasm) {
    llvm::Module* lm = llvm::unwrap(mod);
    // Item v0.95 (WASM no browser): exporta nomes LISOS (sem sufixo de
    // aridade `.N`) quando não há ambiguidade — o host JS chama `SnakeInit()`
    // em vez de `SnakeInit.0`. Com overloads reais (mesmo prefixo), mantém o
    // nome mangled para não colidir no link.
    auto stripArity = [](llvm::StringRef n) -> std::string {
      size_t dot = n.rfind('.');
      if (dot == llvm::StringRef::npos || dot + 1 >= n.size()) return n.str();
      for (size_t i = dot + 1; i < n.size(); i++)
        if (n[i] < '0' || n[i] > '9') return n.str();
      return n.substr(0, dot).str();
    };
    std::map<std::string, int> plainCount;
    for (llvm::Function& f : *lm) {
      if (!f.isDeclaration() && !f.getName().empty() && f.getName() != "main")
        plainCount[stripArity(f.getName())]++;
    }
    for (llvm::Function& f : *lm) {
      if (f.isDeclaration() || f.getName().empty() || f.getName() == "main")
        continue;
      std::string plain = stripArity(f.getName());
      const std::string& exportAs =
          (plainCount[plain] == 1) ? plain : f.getName().str();
      f.addFnAttr("wasm-export-name", exportAs);
    }
  }

  // M22 5.2 SSA per-function: pipeline O1..O3 via PassBuilder promove
  // allocas para SSA (mem2reg/SROA). CodeGenLevelNone apenas em -O0 mantém
  // frame pointers para hphl_exc_begin (captura RBP). Com O1+ o codegen usa
  // Aggressive/Default/Less e aloca registradores — SSA values permanecem
  // em registradores LLVM sem derramar para stack. Contrato de exceção
  // preserva callee-saved (rbx/rsi/rdi/r12-15/xmm6-15) no HphlExc.
  // v2 BIN-003 (fecha BUG-V2-024): target CPU portável por padrão (`x86-64-v2`
  // em -O2+), nunca `native` silenciosamente (evita SIGILL em máquinas de jogadores).
  // `--cpu=native` continua disponível como opt-in explícito.
  LLVMCodeGenOptLevel codegenLevel = (optLevel >= 3 && optSize == 0) ? LLVMCodeGenLevelAggressive
                                   : (optLevel >= 2 || optSize > 0)  ? LLVMCodeGenLevelDefault
                                   : (optLevel == 1)                 ? LLVMCodeGenLevelLess
                                                                     : LLVMCodeGenLevelNone;
  char* hostCpu = nullptr;
  char* hostFeatures = nullptr;
  const char* cpuStr = "";
  const char* featStr = "";
  if (targetTriple.empty()) {
    if (opts.cpu == "native") {
      hostCpu = LLVMGetHostCPUName();
      hostFeatures = LLVMGetHostCPUFeatures();
      if (hostCpu) cpuStr = hostCpu;
      if (hostFeatures) featStr = hostFeatures;
    } else if (!opts.cpu.empty()) {
      cpuStr = opts.cpu.c_str();
    } else if (optLevel >= 2 || optSize > 0) {
      cpuStr = "x86-64-v2";
    }
  }
  LLVMTargetMachineRef tm = LLVMCreateTargetMachine(
      target, triple, cpuStr, featStr, codegenLevel, LLVMRelocDefault,
      LLVMCodeModelDefault);
  if (hostCpu) LLVMDisposeMessage(hostCpu);
  if (hostFeatures) LLVMDisposeMessage(hostFeatures);
  if (!tm) {
    err = std::string("LLVMCreateTargetMachine falhou para a triple '") +
          triple + "'";
    LLVMDisposeMessage(triple);
    LLVMDisposeModule(mod);
    LLVMContextDispose(ctx);
    return false;
  }
  // v2 BIN-002: FunctionSections + DataSections para habilitar --gc-sections no linker
  if (!isWasm) {
    llvm::TargetMachine* ltm = reinterpret_cast<llvm::TargetMachine*>(tm);
    ltm->Options.FunctionSections = opts.functionSections;
    ltm->Options.DataSections = opts.dataSections;
  }
  // M10.5: o data layout do alvo é aplicado ao módulo (essencial p/ wasm32,
  // onde i64 tem layout diferente do host x86-64)
  char* dl = LLVMCopyStringRepOfTargetData(LLVMCreateTargetDataLayout(tm));
  LLVMSetDataLayout(mod, dl);
  LLVMDisposeMessage(dl);

  // Milestone 4 + v2 BIN-002: otimização via pass manager do LLVM (-O1..-O3/-Os/-Oz)
  auto t_opt0 = std::chrono::steady_clock::now();
  if (optLevel > 0 || optSize > 0) {
    if (!optimizeModule(mod, tm, optLevel, optSize, err)) {
      LLVMDisposeTargetMachine(tm);
      LLVMDisposeMessage(triple);
      LLVMDisposeModule(mod);
      LLVMContextDispose(ctx);
      return false;
    }
    // Verificação pós-passes é opcional (HPHL_VERIFY_IR=1): o IR pré-otimização
    // já foi verificado, evitando segunda varredura completa do módulo em builds Release.
    if (std::getenv("HPHL_VERIFY_IR") != nullptr) {
      if (LLVMVerifyModule(mod, LLVMReturnStatusAction, &msg)) {
        err = msg ? msg : "IR inválido após otimização";
        if (msg) LLVMDisposeMessage(msg);
        LLVMDisposeTargetMachine(tm);
        LLVMDisposeMessage(triple);
        LLVMDisposeModule(mod);
        LLVMContextDispose(ctx);
        return false;
      }
    }
  }
  auto t_opt1 = std::chrono::steady_clock::now();

  bool ok = true;
  if (LLVMTargetMachineEmitToFile(tm, mod, objPath.c_str(), LLVMObjectFile,
                                  &msg)) {
    err = msg ? msg : "falha ao emitir o object file";
    if (msg) LLVMDisposeMessage(msg);
    ok = false;
  }
  auto t_emit = std::chrono::steady_clock::now();

  if (prof) {
    auto ms = [](auto a, auto b) {
      return (long long)std::chrono::duration_cast<std::chrono::milliseconds>(b - a).count();
    };
    std::cerr << "[llvm profile] ParseIR:   " << ms(t0, t_parse) << "ms\n"
              << "[llvm profile] VerifyPre: " << ms(t_parse, t_vpre) << "ms\n"
              << "[llvm profile] Optimize:  " << ms(t_opt0, t_opt1) << "ms\n"
              << "[llvm profile] EmitObj:   " << ms(t_opt1, t_emit) << "ms\n";
  }

  LLVMDisposeMessage(triple);
  LLVMDisposeTargetMachine(tm);
  LLVMDisposeModule(mod);
  LLVMContextDispose(ctx);
  return ok;
}

} // namespace hphl