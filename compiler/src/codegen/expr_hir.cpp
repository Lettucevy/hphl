// Auto-generated from codegen.cpp
#include "codegen.h"
#include <cstdio>
#include <functional>
#include "stdlib/stdbuiltins.h"
#include <cstdint>
#include <cstring>
static int wb_counter_hir = 0;

// ============================================================================
// IMPORTANTE — dois caminhos de codegen, ambos VIVOS
// ============================================================================
// O backend x64 tem duas implementações paralelas de expressões:
//
//   expr_ast.cpp : genExpr/genAddr/genBinary/...  sobre Expr*  (AST)
//   expr_hir.cpp : genHirExpr/genHirAddr/...      sobre HirExpr* (HIR)
//
// NÃO é código morto. generateFunctionFromHir() (emit_helpers.cpp) escolhe:
//   - função COM corpo HIR  -> genFunctionHir (este arquivo)
//   - função SEM corpo HIR  -> genFunction   (codegen_main.cpp, caminho AST)
//                            Happens com funções sintéticas que a análise cria
//                            e que não passam pelo lowering: instâncias de
//                            genéricos, helpers `derive`, tarefas sintéticas.
//
// Consequência prática: qualquer política de runtime (null check, bounds
// check, div-by-zero, overflow) precisa ser implementada NOS DOIS arquivos,
// ou o comportamento diverge silenciosamente entre os dois caminhos. Foi
// exatamente o que aconteceu com o div-by-zero: ele já existia em expr_ast.cpp
// sob a política "Checked" e faltava aqui.
//
// Ao adicionar uma verificação nova, pesquise nos dois arquivos.
// ============================================================================


/* M27: hphl_set_class_desc — called at startup to register class bitmaps. */
extern "C" int hphl_set_class_desc(int size, int nbytes, const unsigned char* bm);

// Espelho exato da semântica do codegen AST sobre os nós desaçucarados.

namespace hphl {
void Codegen::genFunctionHir(FunctionDecl* fn, HirBlock* body) {
  curFn_ = fn;
  scopes_.clear();
  heapSlots_.clear();
  listSlots_.clear();
  escapedListSlots_.clear();
  mapSlots_.clear();
  gcRefSlots_.clear();
  retSlot_ = -1;
  arenaHandleSlot_ = -1;
  scratchStack_.clear();
  retIsFloat_ = false;
  nextSlot_ = 0;
  regForSlot_.clear();
  nextCalleeIdx_ = 0;
  addrTakenVars_.clear();
  if (debug_) dbgStartFunction(fn);

  std::string label = fnLabel(fn);
  bool entry = fn->isEntryPoint;
  std::string disp = entry ? "Main" : (fn->isMethod ? fn->ownerClass + "." + fn->name : fn->name);
  std::string endLabel = ".Lfe_" + label;
  bool already = false;
  for (const auto& s : fnSymbols_) {
    if (s.startLabel == label) { already = true; break; }
  }
  if (!already) {
    fnSymbols_.push_back({ label, endLabel, disp });
  }

  // ---- 1) corpo em buffer temporário (para conhecer o frame) ----
  std::ostringstream bodyBuf;
  text_.swap(bodyBuf);

  scopes_.emplace_back();
  for (auto* g : sem_.globals()) {
    Local l;
    l.type = g->type;
    l.policy = g->storage;
    l.slot = -1;
    l.isGlobal = true;
    l.globalLabel = ".Lg_" + g->name;
    l.atomic = g->atomic;
    l.memoryOrder = g->memoryOrder;
    auto it = tlsOffsets_.find(g->name);
    if (it != tlsOffsets_.end()) l.tlsOffset = it->second;
    scopes_.back()[g->name] = l;
  }
  int thisSlot = -1;
  if (fn->isMethod && !fn->isStatic) {
    Local l;
    l.type = Type::makeClass(fn->ownerClass);
    l.slot = nextSlot_++;
    thisSlot = l.slot;
    scopes_.back()["this"] = l;
    // A3: async método → this vem do env (slot 0, antes dos parâmetros)
    if (fn->isAsync) {
      // taskEnvSlot_ é inicializado abaixo; usa rcx diretamente (env chega em rcx)
      emitText("movq %rcx, %rax");
      emitText("movq 0(%rax), %r10");
      emitText("movq %r10, " + slotRef(thisSlot));
    } else {
      emitText("movq %rcx, " + slotRef(thisSlot));
    }
  }
  taskEnvSlot_ = -1;
  taskResSlot_ = -1;
  lambdaEnvSlot_ = -1;
  if (fn->isTask || fn->isAsync) {
    taskEnvSlot_ = nextSlot_++;
    emitText("movq %rcx, " + slotRef(taskEnvSlot_));
    taskResSlot_ = nextSlot_++;
    emitText("movq %rdx, " + slotRef(taskResSlot_));
  }
  // v0.95 (lambdas): env (capturas por valor) chega em rcx, como `this`;
  // os parâmetros de usuário deslocam +1 (rdx, r8, r9, ...)
  if (fn->isLambda) {
    lambdaEnvSlot_ = nextSlot_++;
    emitText("movq %rcx, " + slotRef(lambdaEnvSlot_));
  }
  for (size_t i = 0; i < fn->params.size(); i++) {
    Local l;
    l.type = fn->params[i]->type;
    // A9 (async array): param array guarda o PONTEIRO da base (slot único).
    // Sync recebe o endereço do caller; async recebe ponteiro p/ cópia no
    // env. Indexação via genHirAddr/emitArrayBaseLoad (policy-aware).
    if (l.type.kind == Type::Kind::Array) l.policy = StoragePolicy::Heap;
    l.slot = nextSlot_++;
    bool isStructIn = fn->params[i]->byIn && isStructType(fn->params[i]->type);
    l.byRef = fn->params[i]->isByRef() && !isStructIn;
    if (!l.byRef) tryAllocReg(l.slot, l.type, StoragePolicy::Stack, false); // M14.4: regalloc ON
    scopes_.back()[fn->params[i]->name] = l;
    if (fn->isAsync) {
      // async: os parâmetros chegam no env. Para métodos, slot 0 = this;
      // os parâmetros vêm a partir do slot 1 (ou slot 0 se for função global)
      size_t envOffset = i + (thisSlot >= 0 ? 1 : 0);
      emitText("movq " + slotRef(taskEnvSlot_) + ", %rax");
      emitText("movq " + std::to_string(8 * envOffset) + "(%rax), %r10");
      emitText("movq %r10, " + slotRef(l.slot));
      continue;
    }
    int k = (int)i + (thisSlot >= 0 ? 1 : 0) + (lambdaEnvSlot_ >= 0 ? 1 : 0);
    if (l.byRef) {
      const char* regs[] = {"%rcx", "%rdx", "%r8", "%r9"};
      if (k < 4) {
        emitText("movq " + std::string(regs[k]) + ", " + slotRef(l.slot));
      } else {
        emitText("movq " + std::to_string(48 + 8 * (k - 4)) + "(%rbp), %rax");
        emitText("movq %rax, " + slotRef(l.slot));
      }
      continue;
    }
    if (k < 4) {
      if (isFloatType(l.type)) {
        emitText("movsd %xmm" + std::to_string(k) + ", " + slotRef(l.slot));
      } else {
        const char* regs[] = {"%rcx", "%rdx", "%r8", "%r9"};
        emitText("movq " + std::string(regs[k]) + ", " + slotRef(l.slot));
      }
    } else {
      if (isFloatType(l.type)) {
        emitText("movsd " + std::to_string(48 + 8 * (k - 4)) + "(%rbp), %xmm0");
        emitText("movsd %xmm0, " + slotRef(l.slot));
      } else {
        emitText("movq " + std::to_string(48 + 8 * (k - 4)) + "(%rbp), %rax");
        emitText("movq %rax, " + slotRef(l.slot));
      }
    }
  }

  // M28 32.1: TCO body label (HIR path) — após salvar parâmetros.
  emitText(".L_" + fnLabel(fn) + "_body:");

  if (fn->isTask) {
    for (auto& cap : fn->taskCaptures) {
      Local l;
      l.type = cap.second;
      l.slot = nextSlot_++;
      if (cap.second.kind == Type::Kind::Array)
        l.policy = StoragePolicy::Heap;
      scopes_.back()[cap.first] = l;
      emitText("movq " + slotRef(taskEnvSlot_) + ", %rax");
      emitText("movq " + std::to_string(8 * ((size_t)(&cap - fn->taskCaptures.data()))) +
                   "(%rax), %r10");
      emitText("movq %r10, " + slotRef(l.slot));
    }
  }
  // v0.95 (lambdas): capturas por valor do env (bits; floats viajam como i64)
  if (fn->isLambda) {
    for (auto& cap : fn->taskCaptures) {
      Local l;
      l.type = cap.second;
      l.slot = nextSlot_++;
      scopes_.back()[cap.first] = l;
      emitText("movq " + slotRef(lambdaEnvSlot_) + ", %rax");
      emitText("movq " + std::to_string(8 * ((size_t)(&cap - fn->taskCaptures.data()))) +
                   "(%rax), %r10");
      emitText("movq %r10, " + slotRef(l.slot));
    }
  }

  if (body) {
    hirMarkAddrTaken(body);
    scopes_.emplace_back();
    for (auto& s : body->stmts) genHirStmt(s.get());
    scopes_.pop_back();
  }
  scopes_.pop_back();

  if (fn->isEntryPoint && programParallel_)
    emitRuntimeCall("hphl_join_tasks");

  std::string bodyAsm = text_.str();
  text_.swap(bodyBuf);

  // ---- 2) prólogo com frame final ----
  int frame = ((nextSlot_ * 8) + 8 + 15) & ~15;  // reduce +32 -> +8
  {
    // M14.4: alinhamento de pilha — nº ímpar de callee-saved deixaria todas
    // as calls com rsp≡8 (mod 16): crash movaps dentro do CRT
    int nregs = 0;
    for (auto &kv : regForSlot_) (void)kv, ++nregs;
    std::vector<std::string> seen;
    for (auto &kv : regForSlot_)
      if (std::find(seen.begin(), seen.end(), kv.second) == seen.end())
        seen.push_back(kv.second);
    if (seen.size() % 2 == 1) frame += 8;
    (void)nregs;
  }
  emitText("\n# ===== função " + fn->name + " =====");
  emitText(".globl " + label);
  if (entry) emitText(".globl main");
  emitText(label + ":");
  emitText("pushq %rbp");
  emitText("movq %rsp, %rbp");
  if (frame > 0) emitText("subq $" + std::to_string(frame) + ", %rsp");
  emitStackProbe(frame);
  /* M27: init runtime args for args() builtin */
  if (entry) {
    // O CRT entrega argc/argv em rcx/rdx para main() (ABI Windows x64).
    emitText("movl %ecx, %ecx");
    emitRuntimeCall("hphl_init_args");
    emitText("leaq .Lhphl_err_file(%rip), %rcx");
    emitText("leaq .Lhphl_err_line(%rip), %rdx");
    emitRuntimeCall("hphl_err_register");
    emitText("movq .Lfn_symbol_count(%rip), %rcx");
    emitText("leaq .Lfn_symbol_entries(%rip), %rdx");
    emitText("leaq .Lfn_sym_lang(%rip), %r8");
    emitRuntimeCall("hphl_register_fn_symbols");
  }
  // COMPAT-2 (Sprint 4): verifica ABI do runtime. Aborta se mismatch.
  if (entry) {
    std::string okLbl = newLabel("abi_ok");
    emitRuntimeCall("hphl_runtime_abi_version");
    emitText("cmpq $100, %rax");
    emitText("je " + okLbl);
    emitText("leaq .Lstr_abi_mismatch(%rip), %rcx");
    emitText("subq $32, %rsp");
    emitRuntimeCall("hphl_panic");
    emitText(okLbl + ":");
    if (!classInitText_.str().empty()) {
      emitText(classInitText_.str());
    }
  }
  // M17 Fase 1: registra heapSlots como roots para GC tracing
  // M29 FIX: batch via hphl_gc_add_roots_batch.
  {
    std::vector<int> slots;
    for (auto &hs : heapSlots_) {
      if (hs.policy == StoragePolicy::Shared || hs.policy == StoragePolicy::Heap) {
        slots.push_back(hs.slot);
      }
    }
    for (int s : gcRefSlots_) {
      slots.push_back(s);
    }
    if (!slots.empty()) {
      std::string lbl = ".LgcRoots_" + label;
      // Root registration runs before bodyAsm saves parameters; preserve
      // all Windows x64 integer and floating-point argument registers.
      emitText("subq $64, %rsp");
      emitText("movq %rcx, 0(%rsp)");
      emitText("movq %rdx, 8(%rsp)");
      emitText("movq %r8, 16(%rsp)");
      emitText("movq %r9, 24(%rsp)");
      emitText("movsd %xmm0, 32(%rsp)");
      emitText("movsd %xmm1, 40(%rsp)");
      emitText("movsd %xmm2, 48(%rsp)");
      emitText("movsd %xmm3, 56(%rsp)");
      // offsets em .data � os endere�os efetivos (%rbp+offset) s� existem em
      // runtime, ent�o vamos computar via lea%rip no prologo e armazenar no
      // array .data din�mico via hphl_gc_register_slots.
      //
      // Mais simples: emitimos uma chamada batch que recebe (base=rbp, offsets[])
      // e calcula os pointers via %rbp+off.
      std::string offLbl = ".LgcOffs_" + label;
      emitData(offLbl + ":");
      for (int s : slots) {
        // slotRef retorna "-N(%rbp)" � extra�mos o N
        std::string r = slotRef(s);
        // r is like "-24(%rbp)". parse.
        std::string num = r.substr(0, r.find('('));
        emitData("  .quad " + num);
      }
      emitText("leaq " + offLbl + "(%rip), %rcx");
      emitText("movq %rbp, %rdx");
      emitText("movq $" + std::to_string(slots.size()) + ", %r8");
      emitRuntimeCall("hphl_gc_register_slots");
      emitText("movsd 32(%rsp), %xmm0");
      emitText("movsd 40(%rsp), %xmm1");
      emitText("movsd 48(%rsp), %xmm2");
      emitText("movsd 56(%rsp), %xmm3");
      emitText("movq 0(%rsp), %rcx");
      emitText("movq 8(%rsp), %rdx");
      emitText("movq 16(%rsp), %r8");
      emitText("movq 24(%rsp), %r9");
      emitText("addq $64, %rsp");
      // Fase 3 (x64+GC): zera os slots recém-registrados (lixo de pilha
      // varrido como root causa crash em binary-trees depth>=12). Parâmetros
      // e stores do corpo vêm em seguida; antes do label TCO.
      for (int s : slots) {
        emitText("movq $0, " + slotRef(s));
      }
      (void)lbl;  // unused now
    }
  }
  // M13.3: salva callee-saved alocados (após subq para não deslocar slots)
  {
    std::vector<std::string> pushed;
    for (auto &kv : regForSlot_) {
      if (std::find(pushed.begin(), pushed.end(), kv.second) == pushed.end())
        pushed.push_back(kv.second);
    }
    for (auto &r : pushed) emitText("pushq " + r);
  }
  // M28 32.1: body label já foi emitido antes dos add_roots.
  for (int s : listSlots_) emitText("movq $0, " + slotRef(s));
  if (arenaHandleSlot_ >= 0) emitText("movq $0, " + slotRef(arenaHandleSlot_));
  if (debug_) emitDebugPrologue();

  // ---- 3) corpo ----
  if (fn->isEntryPoint && tlsSizeBytes_ > 0) {
    emitText("movl $" + std::to_string(tlsSizeBytes_) + ", %ecx");
    emitRuntimeCall("hphl_tls_setup");
  }
  // M_RV1 A5: inicializa globais list/map no Main (caminho HIR).
  if (fn->isEntryPoint) {
    // Roots ANTES da init: `new` aloca, e o GC durante a init precisa
    // enxergar o global que esta sendo preenchido.
    emitGlobalRefRoots();
    for (auto* g : sem_.globals()) {
      if (g->storage == StoragePolicy::ThreadLocal) continue;
      std::string lbl = ".Lg_" + g->name;
      if (g->type.kind == Type::Kind::List) {
        emitRuntimeCall("hphl_list_new");
        emitText("movq %rax, " + lbl + "(%rip)");
      } else if (g->type.kind == Type::Kind::Map) {
        int tag = 0;
        if (g->type.elem && g->type.elem->kind == Type::Kind::String) tag = 1;
        else if (g->type.elem && g->type.elem->kind == Type::Kind::Bool) tag = 2;
        else if (g->type.elem && g->type.elem->kind == Type::Kind::Char) tag = 3;
        emitText("movq $" + std::to_string(tag) + ", %rcx");
        emitRuntimeCall("hphl_map_new");
        emitText("movq %rax, " + lbl + "(%rip)");
      }
    }
    // M32: inicializador de global que exige runtime NAO e emitido aqui.
    // `HirLowering::emitGlobalInitInto` (hir.cpp) ja lowered esse init para
    // atribuicoes HIR no inicio do corpo do Main, e essas statements sao
    // emitidas em bodyAsm logo abaixo. Re-emitir aqui duplicava a execucao
    // (o inicializador rodava DUAS vezes) e, pior, o re-walk usava genExpr
    // no AST cru em vez do HIR: para um builtin da std (mem_alloc, etc) o
    // CallExpr nao tem FunctionDecl, entao genCall caia em
    // genCallInternal(c->resolved == nullptr) e dereferenciava fn->params,
    // matando o hphlc com ACCESS VIOLATION. O caminho HIR
    // (HirCallKind::Runtime + runtimeName -> genHirStdBuiltinCall) trata
    // builtins corretamente.
  }
  text_ << bodyAsm;

  // ---- 4) retorno ----
  emitText("jmp .Lret_" + label);
  emitText(".Lret_" + label + ":");
  if (debug_) emitDebugEpilogue();
  // M29 FIX: remove GC roots antes de liberar (batch via offsets).
  // Sem isso, gc_roots cresce monotonicamente a cada chamada recursiva,
  // // fazendo gc_root_count * sizeof(void*) explodir (5M nodes � 4 roots
  // // = 160MB s� de tabela de roots) e causar stack overflow por
  // // exaust�o de page file.
  {
    std::vector<int> slots;
    for (auto &hs : heapSlots_) {
      if (hs.policy == StoragePolicy::Shared || hs.policy == StoragePolicy::Heap) {
        slots.push_back(hs.slot);
      }
    }
    for (int s : gcRefSlots_) {
      slots.push_back(s);
    }
    if (!slots.empty()) {
      std::string offLbl = ".LgcOffs_" + label + "_rm";
      emitData(offLbl + ":");
      for (int s : slots) {
        std::string r = slotRef(s);
        std::string num = r.substr(0, r.find('('));
        emitData("  .quad " + num);
      }
      emitText("movq $" + std::to_string(slots.size()) + ", %rcx");
      emitRuntimeCall("hphl_gc_pop_roots");
    }
  }
  // M10.2: liberação por política (arena é liberada em bloco no fim)
  for (auto it = heapSlots_.rbegin(); it != heapSlots_.rend(); ++it) {
    // M20.1.3 4.3: destrutor de classe libera list/map fields
    if (it->policy == StoragePolicy::Shared && !it->typeName.empty()) {
      emitText("movq " + slotRef(it->slot) + ", %r12");
      emitText("testq %r12, %r12");
      std::string skip = newLabel("class_dtor_null_skip");
      emitText("je " + skip);
      genClassDestructor(it->typeName);
      emitText(skip + ":");
    }
    emitText("movq " + slotRef(it->slot) + ", %rcx");
    switch (it->policy) {
      case StoragePolicy::Pool:
        emitText("movq $" + std::to_string(it->size) + ", %rdx");
        emitRuntimeCall("hphl_pool_free");
        break;
      case StoragePolicy::Shared:
        emitRuntimeCall("hphl_shared_release");
        break;
      case StoragePolicy::Arena:
        break; // hphl_arena_free_all abaixo
      default:
        emitRuntimeCall("free");
    }
  }
  if (arenaHandleSlot_ >= 0) {
    emitText("movq " + slotRef(arenaHandleSlot_) + ", %rcx");
    emitRuntimeCall("hphl_arena_free_all");
  }
  for (auto it = listSlots_.rbegin(); it != listSlots_.rend(); ++it) {
    // list que escapou tem dono fora da função: NÃO liberar aqui
    if (std::find(escapedListSlots_.begin(), escapedListSlots_.end(), *it) !=
        escapedListSlots_.end())
      continue;
    emitText("movq " + slotRef(*it) + ", %rcx");
    std::string skip = newLabel("list_free_skip");
    emitText("cmpq $0, %rcx");
    emitText("je " + skip);
    emitRuntimeCall("hphl_list_free");
    emitText(skip + ":");
  }
  for (auto it = mapSlots_.rbegin(); it != mapSlots_.rend(); ++it) {
    emitText("movq " + slotRef(*it) + ", %rcx");
    std::string skip = newLabel("map_free_skip");
    emitText("cmpq $0, %rcx");
    emitText("je " + skip);
    emitRuntimeCall("hphl_map_free");
    emitText(skip + ":");
  }
  if (retSlot_ >= 0) {
    if (retIsFloat_) emitText("movsd " + slotRef(retSlot_) + ", %xmm0");
    else emitText("movq " + slotRef(retSlot_) + ", %rax");
  }
  // M13.3: restaura callee-saved
  {
    std::vector<std::string> pushed;
    for (auto &kv : regForSlot_) {
      if (std::find(pushed.begin(), pushed.end(), kv.second) == pushed.end())
        pushed.push_back(kv.second);
    }
    for (auto it = pushed.rbegin(); it != pushed.rend(); ++it) emitText("popq " + *it);
  }
if (entry) emitText("xorl %eax, %eax");
  // M19 1.4 trigger condicional HIR: só Main
  if (entry) {
    emitRuntimeCall("hphl_gc");
  }
  // M_RV1 A5: libera globais list/map no epílogo do Main (caminho HIR).
  if (fn->isEntryPoint) {
    for (auto* g : sem_.globals()) {
      if (g->storage == StoragePolicy::ThreadLocal) continue;
      std::string lbl = ".Lg_" + g->name;
      if (g->type.kind == Type::Kind::List) {
        emitText("movq " + lbl + "(%rip), %rcx");
        std::string skip = newLabel("global_list_free_skip");
        emitText("testq %rcx, %rcx");
        emitText("je " + skip);
        emitRuntimeCall("hphl_list_free");
        emitText(skip + ":");
      } else if (g->type.kind == Type::Kind::Map) {
        emitText("movq " + lbl + "(%rip), %rcx");
        std::string skip = newLabel("global_map_free_skip");
        emitText("testq %rcx, %rcx");
        emitText("je " + skip);
        emitRuntimeCall("hphl_map_free");
        emitText(skip + ":");
      }
    }
  }
  // M31: Main sempre retorna 0 (o hphl_gc do epílogo devolve freed count em
  // %rax; sem zerar, o exit code do processo vira lixo).
  if (fn->isEntryPoint) emitText("xorl %eax, %eax");
  emitText("leave");
  emitText("ret");
  emitText(".globl " + endLabel);
  emitText(endLabel + ":");

  curFn_ = nullptr;
  if (debug_) dbgEndFunction();
}

void Codegen::genHirStmt(HirStmt* s) {
  // Localização de erro: publica a linha corrente no global .Lhphl_err_line,
  // lido pelo runtime para anexar "arquivo:linha" às mensagens. Um store de
  // 8 bytes por statement - sem call no caminho quente. Só com null-checks
  // ligado: em -O1+ nenhuma mensagem usa a linha, e o store seria puro
  // custo (impede o otimizador de eliminar a instrução).
  if (nullChecks_ && s->kind != HirStmtKind::Block && s->line > 0) {
    emitText("movq $" + std::to_string(s->line) + ", .Lhphl_err_line(%rip)");
  }

  // debugger (M7): trap por linha executável (line 0 = stmt sintético; Block
  // não tem execução própria — seus statements trapam)
  if (s->kind != HirStmtKind::Block && s->line > 0 &&
      s->line != lastTrapLine_) {
    emitText("# [line " + std::to_string(s->line) + "]");
    if (debug_) {
      emitDebugTrap(s->line);
    }
    lastTrapLine_ = s->line;
  }
  switch (s->kind) {
    case HirStmtKind::Block: {
      auto* b = static_cast<HirBlock*>(s);
      if (b->scope) scopes_.emplace_back();
      for (auto& inner : b->stmts) genHirStmt(inner.get());
      if (b->scope) scopes_.pop_back();
      break;
    }
    case HirStmtKind::If: {
      auto st = static_cast<HirIf*>(s);
      std::string elseL = newLabel("if_else");
      std::string endL = newLabel("if_end");
      genHirCond(st->cond.get(), elseL);
      if (st->thenBranch) genHirStmt(st->thenBranch.get());
      if (st->elseBranch) {
        emitText("jmp " + endL);
        emitText(elseL + ":");
        genHirStmt(st->elseBranch.get());
        emitText(endL + ":");
      } else {
        emitText(elseL + ":");
      }
      break;
    }
    case HirStmtKind::For: {
      auto st = static_cast<HirFor*>(s);
      std::string condL = newLabel("for_cond");
      std::string bodyL = newLabel("for_body");
      std::string stepL = newLabel("for_step");
      std::string endL = newLabel("for_end");
      loopStack_.push_back({endL, stepL});
      // M13.3 P8: extrai bound do loop para elidir bounds check + tracking de vars de indução
      std::string loopVar; long long loopBound = -1;
      bool hasLoopBound = extractLoopBound(st, loopVar, loopBound);
      bool pushedBound = false;
      long long prevBound = -1;
      std::string loopVarForSkip;
      if (st->init && st->init->kind == HirStmtKind::VarDecl) {
        loopVarForSkip = static_cast<HirVarDecl*>(st->init.get())->name;
      } else if (st->init && st->init->kind == HirStmtKind::ExprStmt) {
        auto* es = static_cast<HirExprStmt*>(st->init.get());
        if (es->expr && es->expr->kind == HirExprKind::Assign) {
          auto* a = static_cast<HirAssign*>(es->expr.get());
          if (a->target->kind == HirExprKind::Var) loopVarForSkip = static_cast<HirVar*>(a->target.get())->name;
        }
      } else if (hasLoopBound) {
        loopVarForSkip = loopVar;
      }
      bool pushedLoopVar = false;
      if (!loopVarForSkip.empty() && loopVarNames_.count(loopVarForSkip)==0) {
        loopVarNames_.insert(loopVarForSkip);
        pushedLoopVar = true;
      }
      if (hasLoopBound) {
        auto it = loopUpperBounds_.find(loopVar);
        if (it != loopUpperBounds_.end()) prevBound = it->second;
        loopUpperBounds_[loopVar] = loopBound;
        // loopVarNames already handled above, but ensure
        if (!loopVarForSkip.empty() && loopVarForSkip != loopVar) loopVarNames_.insert(loopVar);
        else if (loopVarForSkip.empty()) loopVarNames_.insert(loopVar);
        pushedBound = true;
      }
      scopes_.emplace_back();
      if (st->init) genHirStmt(st->init.get());
      emitText("jmp " + condL);
      emitText(bodyL + ":");
      scopes_.emplace_back();
      if (st->body) {
        for (auto& inner : st->body->stmts) genHirStmt(inner.get());
      }
      scopes_.pop_back();
      emitText(stepL + ":");
      if (st->step) genHirExpr(st->step.get());
      emitText(condL + ":");
      if (st->cond) {
        genHirCondTrue(st->cond.get(), bodyL);
      } else {
        emitText("jmp " + bodyL);
      }
      emitText(endL + ":");
      scopes_.pop_back();
      loopStack_.pop_back();
      if (pushedBound) {
        if (prevBound >= 0) loopUpperBounds_[loopVar] = prevBound;
        else loopUpperBounds_.erase(loopVar);
      }
      if (pushedLoopVar) loopVarNames_.erase(loopVarForSkip);
      else if (hasLoopBound && loopVarNames_.count(loopVar)) {
        // if hasLoopBound but loopVarForSkip was same, already handled
        // ensure we don't double erase if loopVarForSkip == loopVar
        if (loopVarForSkip != loopVar) loopVarNames_.erase(loopVar);
      }
      break;
    }
    case HirStmtKind::While: {
      auto st = static_cast<HirWhile*>(s);
      std::string condL = newLabel("while_cond");
      std::string bodyL = newLabel("while_body");
      std::string endL = newLabel("while_end");
      loopStack_.push_back({endL, condL});
      emitText("jmp " + condL);
      emitText(bodyL + ":");
      scopes_.emplace_back();
      if (st->body) {
        for (auto& inner : st->body->stmts) genHirStmt(inner.get());
      }
      scopes_.pop_back();
      emitText(condL + ":");
      genHirCondTrue(st->cond.get(), bodyL);
      emitText(endL + ":");
      loopStack_.pop_back();
      break;
    }
    case HirStmtKind::DoWhile: {
      auto st = static_cast<HirDoWhile*>(s);
      std::string bodyL = newLabel("dowhile_body");
      std::string condL = newLabel("dowhile_cond");
      std::string endL = newLabel("dowhile_end");
      loopStack_.push_back({endL, condL});
      emitText(bodyL + ":");
      scopes_.emplace_back();
      if (st->body) {
        for (auto& inner : st->body->stmts) genHirStmt(inner.get());
      }
      scopes_.pop_back();
      emitText(condL + ":");
      genHirCondTrue(st->cond.get(), bodyL);
      emitText(endL + ":");
      loopStack_.pop_back();
      break;
    }
    case HirStmtKind::Break: {
      if (!loopStack_.empty()) emitText("jmp " + loopStack_.back().breakLabel);
      break;
    }
    case HirStmtKind::Continue: {
      if (!loopStack_.empty()) emitText("jmp " + loopStack_.back().continueLabel);
      break;
    }
    case HirStmtKind::Return: {
      auto st = static_cast<HirReturn*>(s);
      if (curFn_->isTask || curFn_->isAsync) {
    if (st->value) {
      // Devolver uma list local a entrega ao chamador: o epílogo não pode
      // liberar (use-after-free no chamador).
      markListEscapeHir(st->value.get());
      genHirExpr(st->value.get());
          emitText("movq " + slotRef(taskResSlot_) + ", %r10");
          if (isFloatType(st->value->type)) {
            emitText("movsd %xmm0, (%r10)");
          } else {
            emitText("movq %rax, (%r10)");
          }
        }
        emitText("jmp .Lret_" + fnLabel(curFn_));
        break;
      }
      // M28 32.1: TCO self-tail-call (caminho HIR)
      if (st->value && st->value->kind == HirExprKind::Call &&
          canSelfTailCallHir(static_cast<const HirCall*>(st->value.get()))) {
        emitSelfTailCallHir(static_cast<const HirCall*>(st->value.get()));
        break;
      }
      if (st->value) {
        genHirExpr(st->value.get());
        if (curFn_->hasReturnType) {
          if (isStructType(st->value->type))
            genStructCopy(st->value->type);
          if (st->value->kind == HirExprKind::Var &&
              !isStructType(st->value->type)) {
            auto* l = findLocal(static_cast<HirVar*>(st->value.get())->name);
            // M10.1b: tuple local retornado escapa como objeto/list
            bool isTuple = st->value->type.kind == Type::Kind::Tuple;
            if (l && !isTuple) releaseEscapeSlot(l->slot);
          }
          if (retSlot_ < 0) {
            retSlot_ = nextSlot_++;
            retIsFloat_ = isFloatType(st->value->type);
          }
          if (retIsFloat_) emitText("movsd %xmm0, " + slotRef(retSlot_));
          else emitText("movq %rax, " + slotRef(retSlot_));
        }
      }
      for (int i = (int)scratchStack_.size() - 1; i >= 0; i--) {
        emitText("movq " + slotRef(scratchStack_[i]) + ", %rcx");
        emitRuntimeCall("hphl_scratch_reset");
      }
      emitText("jmp .Lret_" + fnLabel(curFn_));
      break;
    }
    case HirStmtKind::Panic: {
      auto st = static_cast<HirPanic*>(s);
      genHirExpr(st->message.get());
      if (st->line > 0) {
        emitText("movq $" + std::to_string(st->line) + ", .Lhphl_err_line(%rip)");
      }
      emitText("movq %rax, %rcx");
      emitRuntimeCall("hphl_panic");
      break;
    }
    case HirStmtKind::Assert: {
      auto st = static_cast<HirAssert*>(s);
      std::string okL = newLabel("assert_ok");
      genHirCondTrue(st->cond.get(), okL);
      if (st->line > 0) {
        emitText("movq $" + std::to_string(st->line) + ", .Lhphl_err_line(%rip)");
      }
      std::string msg = internString("assert falhou (linha " +
                                     std::to_string(st->line) + ")");
      emitText("xorl %ecx, %ecx");
      emitText("leaq " + msg + "(%rip), %rdx");
      emitRuntimeCall("hphl_assert");
      emitText(okL + ":");
      break;
    }
    case HirStmtKind::Throw: {
      auto st = static_cast<HirThrow*>(s);
      needExc_ = true;
      std::string okL = newLabel("throw_ok");
      genHirExpr(st->value.get());
      emitText("movq hphl_exc_hdl(%rip), %rcx");
      emitText("testq %rcx, %rcx");
      emitText("jne " + okL);
      if (st->line > 0) {
        emitText("movq $" + std::to_string(st->line) + ", .Lhphl_err_line(%rip)");
      }
      std::string msg = internString("throw sem 'catch' ativo");
      emitText("leaq " + msg + "(%rip), %rcx");
      emitRuntimeCall("hphl_panic");
      emitText(okL + ":");
      if (isFloatType(st->value->type)) emitText("movq %xmm0, 32(%rcx)");
      else emitText("movq %rax, 32(%rcx)");
      emitText("movq 16(%rcx), %rbp");
      emitText("movq 8(%rcx), %rsp");
      emitText("jmpq *0(%rcx)");
      break;
    }
    case HirStmtKind::Try: {
      auto st = static_cast<HirTry*>(s);
      needExc_ = true;
      std::string hL = newLabel("try_h");
      std::string endL = newLabel("try_end");
      int base = nextSlot_;
      nextSlot_ += 5;
      std::string rec = "-" + std::to_string(8 * (base + 5)) + "(%rbp)";

      emitText("leaq " + rec + ", %rax");
      emitText("movq %rsp, 8(%rax)");
      emitText("movq %rbp, 16(%rax)");
      emitText("leaq " + hL + "(%rip), %rcx");
      emitText("movq %rcx, 0(%rax)");
      emitText("movq hphl_exc_hdl(%rip), %rcx");
      emitText("movq %rcx, 24(%rax)");
      emitText("movq %rax, hphl_exc_hdl(%rip)");

      for (auto& inner : st->body->stmts) genHirStmt(inner.get());

      emitText("movq hphl_exc_hdl(%rip), %rax");
      emitText("movq 24(%rax), %rcx");
      emitText("movq %rcx, hphl_exc_hdl(%rip)");
      emitText("jmp " + endL);

      emitText(hL + ":");
      emitText("movq hphl_exc_hdl(%rip), %rax");
      emitText("movq 24(%rax), %rcx");
      emitText("movq %rcx, hphl_exc_hdl(%rip)");
      if (st->hasCatch) {
        int slot = nextSlot_++;
        if (isFloatType(st->catchType)) {
          emitText("movq 32(%rax), %xmm0");
          emitText("movsd %xmm0, " + slotRef(slot));
        } else {
          emitText("movq 32(%rax), %rcx");
          emitText("movq %rcx, " + slotRef(slot));
        }
        scopes_.emplace_back();
        Local l;
        l.type = st->catchType;
        l.slot = slot;
        scopes_.back()[st->catchVar] = l;
        for (auto& inner : st->catchBody->stmts) genHirStmt(inner.get());
        scopes_.pop_back();
      }
      emitText(endL + ":");
      break;
    }
    case HirStmtKind::Lock: {
      auto st = static_cast<HirLock*>(s);
      genHirExpr(st->target.get());
      emitText("movq %rax, %rcx");
      emitRuntimeCall("hphl_lock_begin");
      scopes_.emplace_back();
      for (auto& inner : st->body->stmts) genHirStmt(inner.get());
      scopes_.pop_back();
      genHirExpr(st->target.get());
      emitText("movq %rax, %rcx");
      emitRuntimeCall("hphl_lock_end");
      break;
    }
    case HirStmtKind::Scratch: {
      auto st = static_cast<HirScratch*>(s);
      int markSlot = nextSlot_++;
      emitRuntimeCall("hphl_scratch_mark");
      emitText("movq %rax, " + slotRef(markSlot));
      scratchStack_.push_back(markSlot);
      scopes_.emplace_back();
      if (st->body) {
        for (auto& inner : st->body->stmts) genHirStmt(inner.get());
      }
      for (auto& [name, loc] : scopes_.back()) {
        emitText("movq $0, " + slotRef(loc.slot));
      }
      scopes_.pop_back();
      scratchStack_.pop_back();
      emitText("movq " + slotRef(markSlot) + ", %rcx");
      emitRuntimeCall("hphl_scratch_reset");
      break;
    }
    case HirStmtKind::Spawn: {
      auto st = static_cast<HirSpawn*>(s);
      programParallel_ = true;
      FunctionDecl* fn = makeHirTaskFunction(std::move(st->body), st->captures, "");
      emitSpawnSite(fn, st->captures);
      break;
    }
    case HirStmtKind::Parallel: {
      auto st = static_cast<HirParallel*>(s);
      programParallel_ = true;
      if (st->isDeterministic) {
        for (size_t i = 0; i < st->parts.size(); i++) {
          scopes_.emplace_back();
          for (auto& inner : st->parts[i]->stmts) genHirStmt(inner.get());
          scopes_.pop_back();
        }
        break;
      }
      bool nested = curFn_ && (curFn_->isTask || curFn_->isAsync);
      if (nested) emitRuntimeCall("hphl_region_begin");
      const std::vector<std::pair<std::string, Type>> semCaps;
      for (size_t i = 0; i < st->parts.size(); i++) {
        const auto& caps =
            i < st->partCaptures.size() ? st->partCaptures[i] : semCaps;
        FunctionDecl* fn = makeHirTaskFunction(std::move(st->parts[i]), caps, "");
        emitSpawnSite(fn, caps);
      }
      emitRuntimeCall(nested ? "hphl_region_join" : "hphl_join_tasks");
      break;
    }
    case HirStmtKind::ParallelForeach: {
      genHirParallelForeach(static_cast<HirParallelForeach*>(s));
      break;
    }
    case HirStmtKind::ExprStmt: {
      genHirExpr(static_cast<HirExprStmt*>(s)->expr.get());
      break;
    }
    case HirStmtKind::VarDecl: {
      genHirVarDecl(static_cast<HirVarDecl*>(s));
      break;
    }
  }
}

void Codegen::genHirVarDecl(HirVarDecl* v) {
  Local l;
  l.type = v->type;
  l.policy = v->storage;
  l.slot = nextSlot_++;
  l.atomic = v->atomic;
  l.memoryOrder = v->memoryOrder;
  // M14.4: regalloc de locais DESATIVADO — leaq de slot reg-backed (++/--,
  // ref/out, endereços) quebrava com `operand type mismatch for lea` em 9
  // testes da suíte x64. Infra (tryAllocReg/slotRef) mantida para retomada
  // com liveness próprio; variáveis voltam 100% para slots na frame.
  if (!v->atomic && !v->opaqueSlot && loopVarNames_.count(v->name)==0 &&
      addrTakenVars_.count(v->name)==0) {
    tryAllocReg(l.slot, l.type, l.policy, false);
  }

  if (l.type.kind == Type::Kind::Array && !isPointerPolicy(v->storage)) {
    int totalBytes = (l.type.isSoa && l.type.elem && l.type.elem->kind == Type::Kind::Class)
                         ? sem_.soaTotalBytes(l.type.elem->name, l.type.arraySize)
                         : typeSize(l.type);
    int slots = (totalBytes + 7) / 8;
    nextSlot_ += slots - 1;
    l.slot += slots - 1;
  }
  scopes_.back()[v->name] = l;
  if (debug_ && !v->opaqueSlot)
    dbgAddLocal(v->name, l.type, l.slot, false, false,
                l.type.kind == Type::Kind::Array && !isPointerPolicy(v->storage));

  if (v->opaqueSlot) {
    // temp de lowering (foreach): o slot guarda o valor avaliado uma vez —
    // sem alocação e sem registro de free (itens de classe são empréstimos)
    if (v->init) {
      genHirExpr(v->init.get());
      if (isFloatType(v->type)) {
        if (!isFloatType(v->init->type))
          emitText("cvtsi2sdq %rax, %xmm0");
        emitText("movsd %xmm0, " + slotRef(l.slot));
      } else {
        emitText("movq %rax, " + slotRef(l.slot));
      }
    }
    return;
  }

  if (l.type.kind == Type::Kind::Array) {
    int totalBytes = (l.type.isSoa && l.type.elem && l.type.elem->kind == Type::Kind::Class)
                         ? sem_.soaTotalBytes(l.type.elem->name, l.type.arraySize)
                         : typeSize(l.type);
    if (isPointerPolicy(v->storage)) {
      genPolicyAlloc(v->storage, totalBytes); // M10.2: por política
      emitText("movq %rax, " + slotRef(l.slot));
      heapSlots_.push_back({l.slot, v->storage, totalBytes, l.type.kind==Type::Kind::Class?l.type.name:""});
      gcRefSlots_.push_back(l.slot);  // M28 28.1
    } else if (!v->init) {
      // v0.46: array stack nasce ZERADO (antes ficava com lixo da frame)
      long long zq = (totalBytes + 7) / 8;
      emitText("leaq " + slotRefMem(l.slot) + ", %rdi");
      emitText("xorl %eax, %eax");
      emitText("movq $" + std::to_string(zq) + ", %rcx");
      emitText("rep stosq");
    }
    if (v->init && v->init->kind == HirExprKind::ArrayLit) {
      genHirStoreArrayLit(l, l.type, static_cast<HirArrayLit*>(v->init.get()), 0);
    } else if (v->init) {
      // cópia de bloco (temp de foreach etc.): origem em rax após genHirExpr
      genHirExpr(v->init.get());
      emitText("movq %rax, %rcx");
      if (isPointerPolicy(v->storage)) {
        emitText("movq " + slotRef(l.slot) + ", %rdx");
      } else {
        emitText("leaq " + slotRefMem(l.slot) + ", %rdx");
      }
      long long qwords = (typeSize(l.type) + 7) / 8;
      emitText("movq $" + std::to_string(qwords) + ", %r8");
      std::string cpL = newLabel("acp");
      emitText(cpL + ":");
      emitText("movq (%rcx), %r10");
      emitText("addq $8, %rcx");
      emitText("movq %r10, (%rdx)");
      emitText("addq $8, %rdx");
      emitText("decq %r8");
      emitText("jne " + cpL);
    }
    return;
  }

  if (l.type.kind == Type::Kind::List) {
    if (v->init && v->init->kind == HirExprKind::ArrayLit) {
      // B10: `list<T> xs = {e1, e2, ...}` — cria list e adiciona elementos
      auto* al = static_cast<HirArrayLit*>(v->init.get());
      emitRuntimeCall("hphl_list_new");
      emitText("movq %rax, " + slotRef(l.slot));
      for (auto& el : al->elements) {
        if (el->kind == HirExprKind::ArrayLit && l.type.elem &&
            l.type.elem->kind == Type::Kind::List) {
          // aninhado: list<list<T>> = {{...}, {...}}
          auto* inner = static_cast<HirArrayLit*>(el.get());
          int subSlot = nextSlot_++;
          emitRuntimeCall("hphl_list_new");
          emitText("movq %rax, " + slotRef(subSlot));
          for (auto& e2 : inner->elements) {
            genHirExpr(e2.get());
            if (isFloatType(e2->type)) {
              emitText("movsd %xmm0, %xmm1");
              emitText("movq " + slotRef(subSlot) + ", %rcx");
              emitRuntimeCall("hphl_list_add_f");
            } else {
              emitText("movq %rax, %rdx");
              emitText("movq " + slotRef(subSlot) + ", %rcx");
              emitRuntimeCall("hphl_list_add_i");
            }
          }
          emitText("movq " + slotRef(subSlot) + ", %rdx");
          emitText("movq " + slotRef(l.slot) + ", %rcx");
          emitRuntimeCall("hphl_list_add_i");
        } else {
          genHirExpr(el.get());
          if (isFloatType(el->type)) {
            emitText("movsd %xmm0, %xmm1");
            emitText("movq " + slotRef(l.slot) + ", %rcx");
            emitRuntimeCall("hphl_list_add_f");
          } else {
            emitText("movq %rax, %rdx");
            emitText("movq " + slotRef(l.slot) + ", %rcx");
            emitRuntimeCall("hphl_list_add_i");
          }
        }
      }
    } else if (v->init) {
      genHirExpr(v->init.get());
      emitText("movq %rax, " + slotRef(l.slot));
    } else {
      emitRuntimeCall("hphl_list_new");
      emitText("movq %rax, " + slotRef(l.slot));
    }
    // Só `new list<T>()` / sem init é DONO. Init de campo/índice/chamada é
    // empréstimo: o epílogo NÃO pode dar hphl_list_free (o dono continua
    // apontando para a mesma lista). `list b = a;` transfere a posse.
    bool fresh = isFreshListInitHir(v->init.get());
    int srcSlot = -1;
    if (v->init && v->init->kind == HirExprKind::Var) {
      auto* sv = static_cast<HirVar*>(v->init.get());
      Local* sl = findLocal(sv->name);
      if (sl && !sv->isGlobal && !sv->isThisField && sl->slot != l.slot &&
          listSlotOwned(sl->slot))
        srcSlot = sl->slot;
    }
    if (fresh || srcSlot >= 0) {
      if (srcSlot >= 0) releaseEscapeSlot(srcSlot);
      listSlots_.push_back(l.slot);
    }
    gcRefSlots_.push_back(l.slot);  // M28 28.1
    return;
  }

  if (l.type.kind == Type::Kind::Map) {
    int tag = 0;
    if (l.type.elem && l.type.elem->kind == Type::Kind::String) tag = 1;
    else if (l.type.elem && l.type.elem->kind == Type::Kind::Bool) tag = 2;
    else if (l.type.elem && l.type.elem->kind == Type::Kind::Char) tag = 3;
    emitText("movq $" + std::to_string(tag) + ", %rcx");
    emitRuntimeCall("hphl_map_new");
    emitText("movq %rax, " + slotRef(l.slot));
    mapSlots_.push_back(l.slot);
    gcRefSlots_.push_back(l.slot);  // M28 28.1 (paridade com stmt_ast.cpp:852)
    return;
  }

  if (l.type.kind == Type::Kind::Tuple) {
    // M10.1b: tuple local = handle de bloco heap; literal já aloca, origem
    // não-fresh clona (semântica de valor)
    int n = (int)l.type.tupleElems.size();
    if (v->init) {
      genHirExpr(v->init.get());
      if (v->init->kind != HirExprKind::TupleLit) {
        emitText("movq %rax, %rcx");
        emitText("movq $" + std::to_string(n) + ", %rdx");
        emitRuntimeCall("hphl_tuple_clone");
      }
    } else {
      emitText("movq $" + std::to_string(n) + ", %rcx");
      emitRuntimeCall("hphl_tuple_new");
    }
    emitText("movq %rax, " + slotRef(l.slot));
    // M33/v2 Fase 2b: tuple é bloco rastreado (hphl_gc_alloc_array) — libera
    // via shared_release, NUNCA free cru (ponteiro interior + registro GC)
    heapSlots_.push_back({l.slot, StoragePolicy::Shared, 0, ""}); // tuple
    gcRefSlots_.push_back(l.slot);  // M28 28.1 (paridade com stmt_ast.cpp:932)
    return;
  }

  if (l.type.kind == Type::Kind::Mutex || l.type.kind == Type::Kind::Semaphore ||
      l.type.kind == Type::Kind::Event || l.type.kind == Type::Kind::Barrier) {
    if (l.type.kind == Type::Kind::Semaphore) {
      emitText("movq $" + std::to_string(v->primitiveInit) + ", %rcx");
      emitRuntimeCall("hphl_semaphore_new");
    } else if (l.type.kind == Type::Kind::Barrier) {
      emitText("movq $" + std::to_string(v->primitiveInit) + ", %rcx");
      emitRuntimeCall("hphl_barrier_new");
    } else if (l.type.kind == Type::Kind::Mutex) {
      emitRuntimeCall("hphl_mutex_new");
    } else {
      emitRuntimeCall("hphl_event_new");
    }
    emitText("movq %rax, " + slotRef(l.slot));
    return;
  }

  if (l.type.kind == Type::Kind::Class) {
    if (v->init) {
      genHirExpr(v->init.get());
      if (isStructType(l.type) && !hirIsFreshAlloc(v->init.get()))
        genStructCopy(l.type);
    } else if (isInterfaceType(l.type)) {
      // A2 (interface como tipo): sem init nasce null — interface nao tem
      // ctor nem objeto default; `.Lvt_<iface>` sequer existe
      emitText("xorl %eax, %eax");
    } else {
      genPolicyAlloc(v->storage, classSize(l.type.name)); // M10.2: por política
      auto cit = sem_.classes().find(l.type.name);
      if (cit != sem_.classes().end() && cit->second.hasVptr) {
        emitText("leaq .Lvt_" + l.type.name + "(%rip), %r10");
        emitText("movq %r10, (%rax)"); // M10: vptr
      }
      emitText("movq %rax, %r10"); // preserve object pointer
      genInitClassFields(l.type.name);
      emitText("movq %r10, %rax"); // restore object pointer
    }
    emitText("movq %rax, " + slotRef(l.slot));
    // M10: alias de outra variável classe N�O registra segunda liberação
    // M14.4: auto-free só para políticas com posse explícita (ver AST path)
    // M28 28.4: class-typed local SEMPRE entra em gcRefSlots_ para o GC
    // tracing, mesmo que o auto-free não se aplique (storage=Heap). Caso
    // contrário, o GC não vê o ponteiro e libera o objeto durante o sweep.
    gcRefSlots_.push_back(l.slot);
    if (v->storage == StoragePolicy::Arena || v->storage == StoragePolicy::Pool ||
        v->storage == StoragePolicy::Shared)
      heapSlots_.push_back({l.slot, v->storage, classSize(l.type.name), l.type.name});
    return;
  }

  if (isPointerPolicy(v->storage)) {
    genPolicyAlloc(v->storage, 8); // M10.2: por política
    emitText("movq %rax, " + slotRef(l.slot));
    heapSlots_.push_back({l.slot, v->storage, 8, ""});
    gcRefSlots_.push_back(l.slot);  // M28 28.1
    if (v->init) {
      genHirExpr(v->init.get());
      emitText("movq " + slotRef(l.slot) + ", %rcx");
      if (isFloatType(l.type)) {
        if (!isFloatType(v->init->type))
          emitText("cvtsi2sdq %rax, %xmm0");
        emitText("movsd %xmm0, (%rcx)");
      } else {
        emitText("movq %rax, (%rcx)");
      }
    }
    return;
  }

  if (l.type.isVector()) {
    if (v->init) {
      if (v->init->kind == HirExprKind::ArrayLit) {
        auto* al = static_cast<HirArrayLit*>(v->init.get());
        int count = (int)al->elements.size();
        int elemBytes = l.type.bits / 8;
        for (int i = 0; i < count; i++) {
          genHirExpr(al->elements[i].get());
          int byteOffset = i * elemBytes;
          std::string memRef = (byteOffset == 0) ? slotRefMem(l.slot) : ("-" + std::to_string(8 * (l.slot + 1) - byteOffset) + "(%rbp)");
          if (l.type.kind == Type::Kind::Float) {
            if (l.type.bits == 32) {
              if (isFloatType(al->elements[i]->type)) emitText("cvtsd2ss %xmm0, %xmm0");
              else emitText("cvtsi2ss %eax, %xmm0");
              emitText("movss %xmm0, " + memRef);
            } else {
              if (!isFloatType(al->elements[i]->type)) emitText("cvtsi2sd %rax, %xmm0");
              emitText("movsd %xmm0, " + memRef);
            }
          } else {
            if (elemBytes == 1) emitText("movb %al, " + memRef);
            else if (elemBytes == 2) emitText("movw %ax, " + memRef);
            else if (elemBytes == 4) emitText("movl %eax, " + memRef);
            else emitText("movq %rax, " + memRef);
          }
        }
        return;
      } else {
        genHirExpr(v->init.get());
        if (l.type.totalBits() <= 128) emitText("movups %xmm0, " + slotRefMem(l.slot));
        else emitText("vmovups %ymm0, " + slotRefMem(l.slot));
        return;
      }
    }
    return;
  }

  if (v->init) {
    genHirExpr(v->init.get());
    if (isFloatType(l.type)) {
      // M11-bench: init inteiro em double — converte antes de gravar
      if (!isFloatType(v->init->type))
        emitText("cvtsi2sdq %rax, %xmm0");
      emitText("movsd %xmm0, " + slotRef(l.slot));
    } else {
      emitText("movq %rax, " + slotRef(l.slot));
    }
  }
  // M31: local string é root do GC (strings são GC-gerenciadas; sem isso o
  // sweep libera strings vivas referenciadas só por slots).
  if (l.type.kind == Type::Kind::String) {
    gcRefSlots_.push_back(l.slot);
  }
}

void Codegen::genHirExpr(HirExpr* e) {
  switch (e->kind) {
    case HirExprKind::IntLit: {
      auto ex = static_cast<HirIntLit*>(e);
      emitText("movq $" + std::to_string(ex->value) + ", %rax");
      break;
    }
    case HirExprKind::FloatLit: {
      auto ex = static_cast<HirFloatLit*>(e);
      double v = ex->value;
      uint64_t bits;
      std::memcpy(&bits, &v, 8);
      std::string lbl = newLabel("fld");
      emitRodata(".align 8");
      emitRodata(lbl + ": .quad " + std::to_string((long long)bits));
      emitText("movsd " + lbl + "(%rip), %xmm0");
      break;
    }
    case HirExprKind::StringLit: {
      auto ex = static_cast<HirStringLit*>(e);
      if (ex->isByteString) {
        std::string lbl = internByteString(ex->value);
        genPolicyAlloc(StoragePolicy::Heap, 16);
        int spanSlot = nextSlot_++;
        emitText("movq %rax, " + slotRef(spanSlot));
        emitText("leaq " + lbl + "(%rip), %r11");
        emitText("movq " + slotRef(spanSlot) + ", %r10");
        emitText("movq %r11, (%r10)");
        emitText("movq $" + std::to_string(ex->value.size()) + ", 8(%r10)");
        emitText("movq " + slotRef(spanSlot) + ", %rax");
      } else {
        std::string lbl = internString(ex->value);
        emitText("leaq " + lbl + "(%rip), %rax");
      }
      break;
    }
    case HirExprKind::CharLit: {
      auto ex = static_cast<HirCharLit*>(e);
      emitText("movq $" + std::to_string(ex->value) + ", %rax");
      break;
    }
    case HirExprKind::BoolLit: {
      auto ex = static_cast<HirBoolLit*>(e);
      emitText("movq $" + std::string(ex->value ? "1" : "0") + ", %rax");
      break;
    }
    case HirExprKind::NullLit: {
      emitText("xorl %eax, %eax");
      break;
    }
    case HirExprKind::This: {
      auto* l = findLocal("this");
      if (l) emitText("movq " + slotRef(l->slot) + ", %rax");
      else emitText("xorl %eax, %eax");
      break;
    }
    case HirExprKind::Var: {
      auto ex = static_cast<HirVar*>(e);
      // M10 (v0.45): parâmetro de valor da instância genérica → literal
      if (!curFn_->litParams.empty()) {
        auto lit = curFn_->litParams.find(ex->name);
        if (lit != curFn_->litParams.end()) {
          emitText("movq $" + std::to_string(lit->second) + ", %rax");
          break;
        }
      }
      auto* l = findLocal(ex->name);
      if (!l && ex->isProperty) {
        std::vector<HirExpr*> noargs;
        // M_RV1 A4: propriedade estatica nao recebe `this`
        if (ex->propGet->isStatic) {
          genHirCallInternal(ex->propGet, noargs, nullptr);
        } else {
          HirThis th;
          genHirCallInternal(ex->propGet, noargs, &th);
        }
        break;
      }
      if (!l && ex->isThisField) {
        auto* th = findLocal("this");
        int off = (int)ex->thisFieldOffset;
        if (off < 0) off = 0;
        if (th) {
          emitText("movq " + slotRef(th->slot) + ", %rcx");
          if (isFloatType(ex->type)) {
            if (off == 0) emitText("movsd (%rcx), %xmm0");
            else emitText("movsd " + std::to_string(off) + "(%rcx), %xmm0");
          } else {
            int b = ex->type.bits;
            std::string src = off == 0 ? "(%rcx)" : std::to_string(off) + "(%rcx)";
            if (ex->type.kind == Type::Kind::Bool || ex->type.kind == Type::Kind::Char || b <= 8) {
              if (ex->type.kind == Type::Kind::UInt) emitText("movzbl " + src + ", %eax");
              else emitText("movsbl " + src + ", %eax");
            } else if (b <= 16) {
              if (ex->type.kind == Type::Kind::UInt) emitText("movzwl " + src + ", %eax");
              else emitText("movswl " + src + ", %eax");
            } else if (b <= 32) {
              if (ex->type.kind == Type::Kind::UInt) emitText("movl " + src + ", %eax");
              else emitText("movslq " + src + ", %rax");
            } else {
              emitText("movq " + src + ", %rax");
            }
          }
        } else {
          emitText("xorl %eax, %eax");
        }
        break;
      }
      if (ex->isConst) {
        emitText("movq $" + std::to_string(ex->constValue) + ", %rax");
        break;
      }
      if (!l) { emitText("xorl %eax, %eax"); break; }
      if (l->type.kind == Type::Kind::Array) {
        emitArrayBaseLoad(*l);
        break;
      }
      if (l->type.kind == Type::Kind::List) {
        if (l->isGlobal) {
          emitText("movq " + l->globalLabel + "(%rip), %rax");
        } else {
          emitText("movq " + slotRef(l->slot) + ", %rax");
        }
        break;
      }
      if (l->isGlobal) {
        if (l->tlsOffset >= 0) {
          emitRuntimeCall("hphl_tls_block");
          if (isFloatType(l->type)) {
            emitText("movsd " + std::to_string(l->tlsOffset) + "(%rax), %xmm0");
          } else {
            emitText("movq " + std::to_string(l->tlsOffset) + "(%rax), %rax");
          }
        } else if (l->type.isVector()) {
          if (l->type.totalBits() <= 128) emitText("movups " + l->globalLabel + "(%rip), %xmm0");
          else emitText("vmovups " + l->globalLabel + "(%rip), %ymm0");
        } else if (isFloatType(l->type)) {
          emitText("movsd " + l->globalLabel + "(%rip), %xmm0");
        } else {
          emitText("movq " + l->globalLabel + "(%rip), %rax");
        }
      } else if (l->byRef) {
        emitText("movq " + slotRef(l->slot) + ", %rcx");
        if (l->type.isVector()) {
          if (l->type.totalBits() <= 128) emitText("movups (%rcx), %xmm0");
          else emitText("vmovups (%rcx), %ymm0");
        } else if (isFloatType(l->type)) {
          emitText("movsd (%rcx), %xmm0");
        } else if (l->type.kind == Type::Kind::Class || isStructType(l->type) ||
                   l->type.kind == Type::Kind::List || l->type.kind == Type::Kind::Map ||
                   l->type.kind == Type::Kind::Tuple || l->type.kind == Type::Kind::Array) {
          emitText("movq %rcx, %rax");
        } else {
          emitText("movq (%rcx), %rax");
        }
      } else if (isPointerPolicy(l->policy)) {
        emitText("movq " + slotRef(l->slot) + ", %rcx");
        if (l->type.kind == Type::Kind::Class || l->type.kind == Type::Kind::List ||
            l->type.kind == Type::Kind::Map || l->type.kind == Type::Kind::Tuple ||
            l->type.kind == Type::Kind::Array || isStructType(l->type)) {
          // v0.47 FIX: sem deref extra (ver nota no genExpr Ident)
          emitText("movq %rcx, %rax");
        } else if (l->type.isVector()) {
          if (l->type.totalBits() <= 128) emitText("movups (%rcx), %xmm0");
          else emitText("vmovups (%rcx), %ymm0");
        } else if (isFloatType(l->type)) {
          emitText("movsd (%rcx), %xmm0");
        } else {
          emitText("movq (%rcx), %rax");
        }
      } else {
        if (l->type.isVector()) {
          if (l->type.totalBits() <= 128) emitText("movups " + slotRefMem(l->slot) + ", %xmm0");
          else emitText("vmovups " + slotRefMem(l->slot) + ", %ymm0");
        } else if (isFloatType(l->type)) {
          emitText("movsd " + slotRef(l->slot) + ", %xmm0");
        } else {
          emitText("movq " + slotRef(l->slot) + ", %rax");
        }
      }
      break;
    }
    case HirExprKind::Member: {
      auto ex = static_cast<HirMember*>(e);
      if (ex->isProperty) {
        std::vector<HirExpr*> noargs;
        // M_RV1 A4: propriedade estatica nao recebe `this`
        HirExpr* thisArg = ex->propGet->isStatic ? nullptr : ex->object.get();
        genHirCallInternal(ex->propGet, noargs, thisArg);
        break;
      }
      if (ex->isEnumCtor) {
        std::vector<HirExpr*> noargs;
        genHirEnumCtor(ex->enumCtorEnum, ex->enumCtorIndex, noargs);
        break;
      }
      if (ex->isEnumConst) {
        emitText("movq $" + std::to_string(ex->enumValue) + ", %rax");
        break;
      }
      if (ex->isModuleTypeRef) {
        emitText("xorl %eax, %eax");
        break;
      }
      if (ex->isGlobalRef) {
        auto tit = tlsOffsets_.find(ex->resolvedGlobal->name);
        if (tit != tlsOffsets_.end()) {
          emitRuntimeCall("hphl_tls_block");
          emitText("movq " + std::to_string(tit->second) + "(%rax), %rax");
        } else {
          emitText("movq .Lg_" + ex->resolvedGlobal->name + "(%rip), %rax");
        }
        break;
      }
      if (ex->isTaskCancelled) {
        emitRuntimeCall("hphl_task_iscancelled");
        break;
      }
      if (ex->isVectorSwizzle) {
        genHirExpr(ex->object.get());
        emitVectorSwizzle(ex->swizzleIndices, ex->object->type);
        break;
      }
      if (ex->isSpanLength) {
        genHirExpr(ex->object.get());
        emitNullCheck("%rax", "span.Length");
        emitText("movq 8(%rax), %rax");
        break;
      }
      if (ex->isSpanData) {
        genHirExpr(ex->object.get());
        emitNullCheck("%rax", "span.Data");
        emitText("movq (%rax), %rax");
        break;
      }
      if (ex->isSoaField) {
        genHirAddr(e);
        if (isFloatType(ex->type)) {
          if (ex->type.bits <= 32) {
            emitText("movss (%rax), %xmm0");
            emitText("cvtss2sd %xmm0, %xmm0");
          } else {
            emitText("movsd (%rax), %xmm0");
          }
        } else if (ex->type.isVector()) {
          if (ex->type.totalBits() <= 128) emitText("movups (%rax), %xmm0");
          else emitText("vmovups (%rax), %ymm0");
        } else {
          int b = ex->type.bits;
          if (ex->type.kind == Type::Kind::Bool || ex->type.kind == Type::Kind::Char || b <= 8) {
            emitText("movsbl (%rax), %eax");
          } else if (b <= 16) {
            emitText("movswl (%rax), %eax");
          } else if (b <= 32) {
            emitText("movl (%rax), %eax");
          } else {
            emitText("movq (%rax), %rax");
          }
        }
        break;
      }
      if (ex->isArrayLength) {
        emitText("movq $" + std::to_string(ex->arraySize) + ", %rax");
        break;
      }
      if (ex->isListLength) {
        genHirExpr(ex->object.get());
        emitText("movq %rax, %rcx");
        emitRuntimeCall("hphl_list_len");
        break;
      }
      if (ex->isMapLength) {
        genHirExpr(ex->object.get());
        emitText("movq %rax, %rcx");
        emitRuntimeCall("hphl_map_len");
        break;
      }
      if (ex->isResultIsOk) {
        genHirExpr(ex->object.get());
        emitText("cmpq $0, (%rax)");
        emitText("sete %al");
        emitText("movzbq %al, %rax");
        break;
      }
      if (ex->isResultIsError) {
        genHirExpr(ex->object.get());
        emitText("cmpq $1, (%rax)");
        emitText("sete %al");
        emitText("movzbq %al, %rax");
        break;
      }
      if (ex->isOptionHasValue) {
        genHirExpr(ex->object.get());
        emitText("cmpq $1, (%rax)");
        emitText("sete %al");
        emitText("movzbq %al, %rax");
        break;
      }
      if (ex->isOptionIsNone) {
        genHirExpr(ex->object.get());
        emitText("cmpq $0, (%rax)");
        emitText("sete %al");
        emitText("movzbq %al, %rax");
        break;
      }
      if (ex->isResultValue) {
        genHirExpr(ex->object.get());
        std::string okL = newLabel("res_val_ok");
        emitText("cmpq $0, (%rax)");
        emitText("je " + okL);
        std::string msg = internString("Result.Value called on Err");
        emitText("leaq " + msg + "(%rip), %rcx");
        emitRuntimeCall("hphl_panic");
        emitText(okL + ":");
        if (isFloatType(ex->type)) emitText("movsd 8(%rax), %xmm0");
        else emitText("movq 8(%rax), %rax");
        break;
      }
      if (ex->isResultError) {
        genHirExpr(ex->object.get());
        std::string okL = newLabel("res_err_ok");
        emitText("cmpq $1, (%rax)");
        emitText("je " + okL);
        std::string msg = internString("Result.Error called on Ok");
        emitText("leaq " + msg + "(%rip), %rcx");
        emitRuntimeCall("hphl_panic");
        emitText(okL + ":");
        if (isFloatType(ex->type)) emitText("movsd 8(%rax), %xmm0");
        else emitText("movq 8(%rax), %rax");
        break;
      }
      if (ex->isOptionValue) {
        genHirExpr(ex->object.get());
        std::string okL = newLabel("opt_val_ok");
        emitText("cmpq $1, (%rax)");
        emitText("je " + okL);
        std::string msg = internString("Option.Value called on None");
        emitText("leaq " + msg + "(%rip), %rcx");
        emitRuntimeCall("hphl_panic");
        emitText(okL + ":");
        if (isFloatType(ex->type)) emitText("movsd 8(%rax), %xmm0");
        else emitText("movq 8(%rax), %rax");
        break;
      }
      if (ex->type.kind == Type::Kind::Array) {
        genHirExpr(ex->object.get());
        emitText("movq %rax, %rdx");
        if (ex->fieldOffset != 0) {
          emitText("addq $" + std::to_string(ex->fieldOffset) + ", %rdx");
        }
        emitText("movq %rdx, %rax");
        break;
      }
      bool directBase = false;
      if (ex->object->kind == HirExprKind::This) {
        Local* th = findLocal("this");
        if (th) {
          emitText("movq " + slotRef(th->slot) + ", %rdx");
          directBase = true;
        }
      } else if (ex->object->kind == HirExprKind::Var) {
        auto* vo = static_cast<HirVar*>(ex->object.get());
        Local* vl = (!vo->isProperty) ? findLocal(vo->name) : nullptr;
        if (vl && !vl->isGlobal && vl->tlsOffset < 0 &&
            !isRegSlot(vl->slot) &&
            (vl->type.kind == Type::Kind::Class || isStructType(vl->type))) {
          emitText("movq " + slotRef(vl->slot) + ", %rdx");
          directBase = true;
        }
      }
      if (!directBase) {
        genHirExpr(ex->object.get());
        emitText("movq %rax, %rdx");
      }

      // Obj/campo nulo: sem esta checagem, o load abaixo causa
      // ACCESS VIOLATION (0xC0000005) e mata o processo sem diagnóstico.
      emitNullCheck("%rdx", ex->object->kind == HirExprKind::This
                                  ? "this." + ex->member
                                  : (ex->member.size() ? ex->member : "campo"));

      bool isLayoutC = false;
      if (ex->object && ex->object->type.kind == Type::Kind::Class) {
        auto it = sem_.classes().find(ex->object->type.name);
        if (it != sem_.classes().end() && it->second.decl && it->second.decl->isLayoutC)
          isLayoutC = true;
      }

      if (isLayoutC) {
        if (isFloatType(ex->type)) {
          if (ex->type.bits <= 32) {
            emitText("movss " + std::to_string(ex->fieldOffset) + "(%rdx), %xmm0");
            emitText("cvtss2sd %xmm0, %xmm0");
          } else {
            emitText("movsd " + std::to_string(ex->fieldOffset) + "(%rdx), %xmm0");
          }
        } else if (ex->type.isVector()) {
          if (ex->type.totalBits() <= 128)
            emitText("movups " + std::to_string(ex->fieldOffset) + "(%rdx), %xmm0");
          else
            emitText("vmovups " + std::to_string(ex->fieldOffset) + "(%rdx), %ymm0");
        } else {
          // layout(C): o campo enum é i32 (typeSizeC(Enum) = 4), mas o
          // Type.bits do enum no runtime é 64. Ler 8 bytes de um campo de 4
          // invadia o campo seguinte.
          int b = ex->type.kind == Type::Kind::Enum ? 32 : ex->type.bits;
          if (ex->type.kind == Type::Kind::Bool || ex->type.kind == Type::Kind::Char || b <= 8) {
            if (ex->type.kind == Type::Kind::UInt)
              emitText("movzbl " + std::to_string(ex->fieldOffset) + "(%rdx), %eax");
            else
              emitText("movsbl " + std::to_string(ex->fieldOffset) + "(%rdx), %eax");
          } else if (b <= 16) {
            if (ex->type.kind == Type::Kind::UInt)
              emitText("movzwl " + std::to_string(ex->fieldOffset) + "(%rdx), %eax");
            else
              emitText("movswl " + std::to_string(ex->fieldOffset) + "(%rdx), %eax");
          } else if (b <= 32) {
            if (ex->type.kind == Type::Kind::UInt)
              emitText("movl " + std::to_string(ex->fieldOffset) + "(%rdx), %eax");
            else
              emitText("movslq " + std::to_string(ex->fieldOffset) + "(%rdx), %rax");
          } else {
            emitText("movq " + std::to_string(ex->fieldOffset) + "(%rdx), %rax");
          }
        }
      } else {
        if (isFloatType(ex->type)) {
          emitText("movsd " + std::to_string(ex->fieldOffset) + "(%rdx), %xmm0");
        } else if (ex->type.isVector()) {
          if (ex->type.totalBits() <= 128)
            emitText("movups " + std::to_string(ex->fieldOffset) + "(%rdx), %xmm0");
          else
            emitText("vmovups " + std::to_string(ex->fieldOffset) + "(%rdx), %ymm0");
        } else {
          int b = ex->type.bits;
          if (ex->type.kind == Type::Kind::Bool || ex->type.kind == Type::Kind::Char || b <= 8) {
            if (ex->type.kind == Type::Kind::UInt)
              emitText("movzbl " + std::to_string(ex->fieldOffset) + "(%rdx), %eax");
            else
              emitText("movsbl " + std::to_string(ex->fieldOffset) + "(%rdx), %eax");
          } else if (b <= 16) {
            if (ex->type.kind == Type::Kind::UInt)
              emitText("movzwl " + std::to_string(ex->fieldOffset) + "(%rdx), %eax");
            else
              emitText("movswl " + std::to_string(ex->fieldOffset) + "(%rdx), %eax");
          } else if (b <= 32) {
            if (ex->type.kind == Type::Kind::UInt)
              emitText("movl " + std::to_string(ex->fieldOffset) + "(%rdx), %eax");
            else
              emitText("movslq " + std::to_string(ex->fieldOffset) + "(%rdx), %rax");
          } else {
            emitText("movq " + std::to_string(ex->fieldOffset) + "(%rdx), %rax");
          }
        }
      }
      break;
    }
    case HirExprKind::Call: {
      // v0.46: chamada `compiletime` dobrada na semântica
      if (static_cast<HirCall*>(e)->folded) {
        emitText("movq $" +
                 std::to_string(static_cast<HirCall*>(e)->foldValue) + ", %rax");
        break;
      }
      genHirCall(static_cast<HirCall*>(e));
      break;
    }
    case HirExprKind::Index: {
      auto ex = static_cast<HirIndex*>(e);
      if (ex->object->type.kind == Type::Kind::Span) {
        genHirAddr(e);
        Type elemT = *ex->object->type.elem;
        if (isFloatType(elemT)) {
          if (elemT.bits <= 32) {
            emitText("movss (%rax), %xmm0");
            emitText("cvtss2sd %xmm0, %xmm0");
          } else {
            emitText("movsd (%rax), %xmm0");
          }
        } else if (elemT.isVector()) {
          if (elemT.totalBits() <= 128) emitText("movups (%rax), %xmm0");
          else emitText("vmovups (%rax), %ymm0");
        } else {
          int b = elemT.bits;
          if (elemT.kind == Type::Kind::Bool || elemT.kind == Type::Kind::Char || b <= 8) {
            if (elemT.kind == Type::Kind::UInt) emitText("movzbl (%rax), %eax");
            else emitText("movsbl (%rax), %eax");
          } else if (b <= 16) {
            if (elemT.kind == Type::Kind::UInt) emitText("movzwl (%rax), %eax");
            else emitText("movswl (%rax), %eax");
          } else if (b <= 32) {
            if (elemT.kind == Type::Kind::UInt) emitText("movl (%rax), %eax");
            else emitText("movslq (%rax), %rax");
          } else {
            emitText("movq (%rax), %rax");
          }
        }
        break;
      }
      if (ex->isSoaElement) {
        auto cit = sem_.classes().find(ex->soaStructName);
        int structSize = (cit != sem_.classes().end()) ? cit->second.size : 64;
        int structSlots = (structSize + 7) / 8;
        int tempStruct = nextSlot_;
        nextSlot_ += structSlots;

        emitText("leaq " + slotRefMem(tempStruct + structSlots - 1) + ", %rdi");
        emitText("xorl %eax, %eax");
        emitText("movq $" + std::to_string(structSlots) + ", %rcx");
        emitText("rep stosq");

        int baseSlot = nextSlot_++;
        if (ex->object->type.kind == Type::Kind::List) {
          genHirExpr(ex->object.get());
          emitText("movq 16(%rax), %rax");
        } else {
          genHirAddr(ex->object.get());
        }
        emitText("movq %rax, " + slotRef(baseSlot));

        int idxSlot = nextSlot_++;
        genHirExpr(ex->index.get());
        emitText("movq %rax, " + slotRef(idxSlot));

        if (cit != sem_.classes().end() && cit->second.decl) {
          for (auto& f : cit->second.decl->fields) {
            auto fit = cit->second.fields.find(f->name);
            int structOff = (fit != cit->second.fields.end()) ? fit->second.second : 0;
            int soaOff = sem_.soaFieldBaseOffset(ex->soaStructName, f->name, ex->soaCapacity);
            int stride = typeSizeC(f->type);
            if (stride < 1) stride = 1;

            emitText("movq " + slotRef(idxSlot) + ", %r10");
            emitText("imulq $" + std::to_string(stride) + ", %r10, %r10");
            emitText("addq $" + std::to_string(soaOff) + ", %r10");
            emitText("addq " + slotRef(baseSlot) + ", %r10");

            emitText("leaq " + slotRefMem(tempStruct + structSlots - 1) + ", %r11");
            if (structOff != 0) emitText("addq $" + std::to_string(structOff) + ", %r11");

            bool isLayoutC = cit->second.decl->isLayoutC;
            if (isFloatType(f->type)) {
              if (isLayoutC) {
                if (f->type.bits <= 32) {
                  emitText("movss (%r10), %xmm0");
                  emitText("movss %xmm0, (%r11)");
                } else {
                  emitText("movsd (%r10), %xmm0");
                  emitText("movsd %xmm0, (%r11)");
                }
              } else {
                if (f->type.bits <= 32) {
                  emitText("movss (%r10), %xmm0");
                  emitText("cvtss2sd %xmm0, %xmm0");
                  emitText("movsd %xmm0, (%r11)");
                } else {
                  emitText("movsd (%r10), %xmm0");
                  emitText("movsd %xmm0, (%r11)");
                }
              }
            } else if (f->type.isVector()) {
              if (f->type.totalBits() <= 128) {
                emitText("movups (%r10), %xmm0");
                emitText("movups %xmm0, (%r11)");
              } else {
                emitText("vmovups (%r10), %ymm0");
                emitText("vmovups %ymm0, (%r11)");
              }
            } else {
              int b = f->type.bits;
              if (isLayoutC) {
                if (f->type.kind == Type::Kind::Bool || f->type.kind == Type::Kind::Char || b <= 8) {
                  emitText("movb (%r10), %al");
                  emitText("movb %al, (%r11)");
                } else if (b <= 16) {
                  emitText("movw (%r10), %ax");
                  emitText("movw %ax, (%r11)");
                } else if (b <= 32) {
                  emitText("movl (%r10), %eax");
                  emitText("movl %eax, (%r11)");
                } else {
                  emitText("movq (%r10), %rax");
                  emitText("movq %rax, (%r11)");
                }
              } else {
                if (f->type.kind == Type::Kind::Bool || f->type.kind == Type::Kind::Char || b <= 8) {
                  emitText("movsbl (%r10), %eax");
                } else if (b <= 16) {
                  emitText("movswl (%r10), %eax");
                } else if (b <= 32) {
                  emitText("movslq (%r10), %rax");
                } else {
                  emitText("movq (%r10), %rax");
                }
                emitText("movq %rax, (%r11)");
              }
            }
          }
        }
        emitText("leaq " + slotRefMem(tempStruct + structSlots - 1) + ", %rax");
        break;
      }
      if (ex->object->type.kind == Type::Kind::String) {
        // s[i] — retorna o char na posição i (bug 1.8). Spill do objeto:
        // a avaliação do índice pode usar rcx (ex.: campo do this) e
        // destruiria o ponteiro da string.
        emitText("subq $16, %rsp");
        genHirExpr(ex->object.get());
        emitText("movq %rax, (%rsp)");
        genHirExpr(ex->index.get());
        emitText("movq %rax, %rdx");
        emitText("movq (%rsp), %rcx");
        emitText("addq $16, %rsp");
        emitRuntimeCall("hphl_str_char_index");
        break;
      }
      if (ex->isListBuffer) {
        // foreach: o objeto já é a chamada hphl_list_data (buffer em rax);
        // o laço garante o limite, sem bounds check
        int stride = typeSize(ex->type);
        emitText("subq $16, %rsp");
        genHirExpr(ex->object.get());
        emitText("movq %rax, (%rsp)");
        genHirExpr(ex->index.get());
        emitText("movq %rax, %rcx");
        emitText("movq (%rsp), %rax");
        emitText("imulq $" + std::to_string(stride) + ", %rcx, %rcx");
        emitText("addq %rcx, %rax");
        emitText("addq $16, %rsp");
        if (ex->type.kind == Type::Kind::Array) break;
        if (isFloatType(ex->type)) {
          emitText("movsd (%rax), %xmm0");
        } else {
          emitText("movq (%rax), %rax");
        }
        break;
      }
      if (ex->object->type.kind == Type::Kind::List) {
        genHirListIndexAddr(ex->object.get(), ex->index.get());
        if (ex->type.kind == Type::Kind::Array) break;
        if (isFloatType(ex->type)) {
          if (ex->type.bits <= 32) {
            emitText("movss (%rax), %xmm0");
            emitText("cvtss2sd %xmm0, %xmm0");
          } else {
            emitText("movsd (%rax), %xmm0");
          }
        } else if (ex->type.isVector()) {
          if (ex->type.totalBits() <= 128) emitText("movups (%rax), %xmm0");
          else emitText("vmovups (%rax), %ymm0");
        } else {
          int b = ex->type.bits;
          if (ex->type.kind == Type::Kind::Bool || ex->type.kind == Type::Kind::Char || b <= 8) {
            if (ex->type.kind == Type::Kind::UInt) emitText("movzbl (%rax), %eax");
            else emitText("movsbl (%rax), %eax");
          } else if (b <= 16) {
            if (ex->type.kind == Type::Kind::UInt) emitText("movzwl (%rax), %eax");
            else emitText("movswl (%rax), %eax");
          } else if (b <= 32) {
            if (ex->type.kind == Type::Kind::UInt) emitText("movl (%rax), %eax");
            else emitText("movslq (%rax), %rax");
          } else {
            emitText("movq (%rax), %rax");
          }
        }
        break;
      }
      int stride = ex->object->type.isFixed ? typeSizeC(*ex->object->type.elem)
                                            : typeSize(*ex->object->type.elem);
      genHirAddr(ex->object.get());
      emitText("subq $16, %rsp");
      emitText("movq %rax, (%rsp)");
      genHirExpr(ex->index.get());
      emitBoundsCheck(ex->object->type.arraySize);
      emitText("imulq $" + std::to_string(stride) + ", %rax, %rax");
      emitText("addq (%rsp), %rax");
      emitText("addq $16, %rsp");
      if (ex->type.kind == Type::Kind::Array) break;
      if (isFloatType(ex->type)) {
        if (ex->type.bits <= 32) {
          emitText("movss (%rax), %xmm0");
          emitText("cvtss2sd %xmm0, %xmm0");
        } else {
          emitText("movsd (%rax), %xmm0");
        }
      } else if (ex->type.isVector()) {
        if (ex->type.totalBits() <= 128) emitText("movups (%rax), %xmm0");
        else emitText("vmovups (%rax), %ymm0");
      } else {
        int b = ex->type.bits;
        if (ex->type.kind == Type::Kind::Bool || ex->type.kind == Type::Kind::Char || b <= 8) {
          if (ex->type.kind == Type::Kind::UInt) emitText("movzbl (%rax), %eax");
          else emitText("movsbl (%rax), %eax");
        } else if (b <= 16) {
          if (ex->type.kind == Type::Kind::UInt) emitText("movzwl (%rax), %eax");
          else emitText("movswl (%rax), %eax");
        } else if (b <= 32) {
          if (ex->type.kind == Type::Kind::UInt) emitText("movl (%rax), %eax");
          else emitText("movslq (%rax), %rax");
        } else {
          emitText("movq (%rax), %rax");
        }
      }
      break;
    }
    case HirExprKind::ArrayLit:
      emitText("xorl %eax, %eax");
      break;
    case HirExprKind::TupleLit:
      genHirTupleLit(static_cast<HirTupleLit*>(e));
      break;
    case HirExprKind::Binary:
      genHirBinary(static_cast<HirBinary*>(e));
      break;
    case HirExprKind::Unary:
      genHirUnary(static_cast<HirUnary*>(e));
      break;
    case HirExprKind::Assign: {
      auto ex = static_cast<HirAssign*>(e);
      if (ex->target->kind == HirExprKind::Var &&
          static_cast<HirVar*>(ex->target.get())->isProperty) {
        auto id = static_cast<HirVar*>(ex->target.get());
        std::vector<HirExpr*> args;
        args.push_back(ex->value.get());
        // M_RV1 A4: propriedade estatica nao recebe `this`
        if (id->propSet->isStatic) {
          genHirCallInternal(id->propSet, args, nullptr);
        } else {
          HirThis th;
          genHirCallInternal(id->propSet, args, &th);
        }
        break;
      }
      if (ex->target->kind == HirExprKind::Member &&
          static_cast<HirMember*>(ex->target.get())->isProperty) {
        auto m = static_cast<HirMember*>(ex->target.get());
        std::vector<HirExpr*> args;
        args.push_back(ex->value.get());
        HirExpr* thisArg = m->propSet->isStatic ? nullptr : m->object.get();
        genHirCallInternal(m->propSet, args, thisArg);
        break;
      }
      bool tAtomic = false;
      MemoryOrder targetOrder = MemoryOrder::SeqCst;
      if (ex->target->kind == HirExprKind::Var) {
        auto* v = static_cast<HirVar*>(ex->target.get());
        tAtomic = v->atomic;
        targetOrder = v->memoryOrder;
      } else if (ex->target->kind == HirExprKind::Member) {
        auto* m = static_cast<HirMember*>(ex->target.get());
        tAtomic = m->fieldAtomic;
        targetOrder = m->memoryOrder;
      }
      if (ex->target->kind == HirExprKind::Index &&
          static_cast<HirIndex*>(ex->target.get())->isSoaElement) {
        auto* ix = static_cast<HirIndex*>(ex->target.get());
        genHirExpr(ex->value.get());
        int rhsSlot = nextSlot_++;
        emitText("movq %rax, " + slotRef(rhsSlot));

        int baseSlot = nextSlot_++;
        if (ix->object->type.kind == Type::Kind::List) {
          genHirExpr(ix->object.get());
          emitText("movq 16(%rax), %rax");
        } else {
          genHirAddr(ix->object.get());
        }
        emitText("movq %rax, " + slotRef(baseSlot));

        int idxSlot = nextSlot_++;
        genHirExpr(ix->index.get());
        emitText("movq %rax, " + slotRef(idxSlot));

        auto cit = sem_.classes().find(ix->soaStructName);
        if (cit != sem_.classes().end() && cit->second.decl) {
          for (auto& f : cit->second.decl->fields) {
            auto fit = cit->second.fields.find(f->name);
            int structOff = (fit != cit->second.fields.end()) ? fit->second.second : 0;
            int soaOff = sem_.soaFieldBaseOffset(ix->soaStructName, f->name, ix->soaCapacity);
            int stride = typeSizeC(f->type);
            if (stride < 1) stride = 1;

            emitText("movq " + slotRef(idxSlot) + ", %r10");
            emitText("imulq $" + std::to_string(stride) + ", %r10, %r10");
            emitText("addq $" + std::to_string(soaOff) + ", %r10");
            emitText("addq " + slotRef(baseSlot) + ", %r10");

            emitText("movq " + slotRef(rhsSlot) + ", %r11");
            if (structOff != 0) emitText("addq $" + std::to_string(structOff) + ", %r11");

            bool isLayoutC = cit->second.decl->isLayoutC;
            if (isFloatType(f->type)) {
              if (isLayoutC) {
                if (f->type.bits <= 32) {
                  emitText("movss (%r11), %xmm0");
                  emitText("movss %xmm0, (%r10)");
                } else {
                  emitText("movsd (%r11), %xmm0");
                  emitText("movsd %xmm0, (%r10)");
                }
              } else {
                emitText("movsd (%r11), %xmm0");
                if (f->type.bits <= 32) {
                  emitText("cvtsd2ss %xmm0, %xmm0");
                  emitText("movss %xmm0, (%r10)");
                } else {
                  emitText("movsd %xmm0, (%r10)");
                }
              }
            } else if (f->type.isVector()) {
              if (f->type.totalBits() <= 128) {
                emitText("movups (%r11), %xmm0");
                emitText("movups %xmm0, (%r10)");
              } else {
                emitText("vmovups (%r11), %ymm0");
                emitText("vmovups %ymm0, (%r10)");
              }
            } else {
              int b = f->type.bits;
              if (isLayoutC) {
                if (f->type.kind == Type::Kind::Bool || f->type.kind == Type::Kind::Char || b <= 8) {
                  emitText("movb (%r11), %al");
                  emitText("movb %al, (%r10)");
                } else if (b <= 16) {
                  emitText("movw (%r11), %ax");
                  emitText("movw %ax, (%r10)");
                } else if (b <= 32) {
                  emitText("movl (%r11), %eax");
                  emitText("movl %eax, (%r10)");
                } else {
                  emitText("movq (%r11), %rax");
                  emitText("movq %rax, (%r10)");
                }
              } else {
                emitText("movq (%r11), %rax");
                if (f->type.kind == Type::Kind::Bool || f->type.kind == Type::Kind::Char || b <= 8) {
                  emitText("movb %al, (%r10)");
                } else if (b <= 16) {
                  emitText("movw %ax, (%r10)");
                } else if (b <= 32) {
                  emitText("movl %eax, (%r10)");
                } else {
                  emitText("movq %rax, (%r10)");
                }
              }
            }
          }
        }
        emitText("movq " + slotRef(rhsSlot) + ", %rax");
        break;
      }
      if (tAtomic) {
        if (ex->op == AssignOp::Plain) {
          int t = nextSlot_++;
          genHirExpr(ex->value.get());
          emitText("movq %rax, " + slotRef(t));
          genHirAddr(ex->target.get());
          emitText("movq " + slotRef(t) + ", %rdx");
          if (targetOrder == MemoryOrder::Relaxed) {
            emitText("movq %rdx, (%rax)");
          } else {
            emitText("xchgq %rdx, (%rax)");
          }
          emitText("movq %rdx, %rax");
        } else {
          genHirAddr(ex->target.get());
          emitText("subq $16, %rsp");
          emitText("movq %rax, 8(%rsp)");
          genHirExpr(ex->value.get());
          if (ex->op == AssignOp::Sub) emitText("negq %rax");
          emitText("movq %rax, %rcx");
          emitText("movq 8(%rsp), %r8");
          emitText("lock xaddq %rax, (%r8)");
          emitText("addq %rcx, %rax");
          emitText("addq $16, %rsp");
        }
        break;
      }
      // M10.4: MOVE entre referências politizadas (`b = a`) — copia o
      // PONTEIRO do slot da origem para o slot do destino e remove o slot
      // da origem da limpeza do epílogo (evita double free por aliasing);
      // uso posterior da origem é rejeitado na análise semântica
      if (ex->op == AssignOp::Plain && ex->target->kind == HirExprKind::Var &&
          ex->value->kind == HirExprKind::Var) {
        auto* tgtId = static_cast<HirVar*>(ex->target.get());
        auto* srcId = static_cast<HirVar*>(ex->value.get());
        Local* tl = findLocal(tgtId->name);
        Local* sl = findLocal(srcId->name);
        auto isRefPtr = [this](const Local* l) {
          if (!l || l->isGlobal || l->slot < 0) return false;
          // Class/List/Map SEMPRE alocam internamente no heap (slot guarda
          // ponteiro), mesmo quando a policy declarada é Stack.
          // Array só é "ref pointer" se a policy for pointer-based
          // (heap/arena/pool/shared) — caso contrário o slot contém os
          // elementos INLINE e a atribuição é cópia de bytes (B9).
          if ((l->type.kind == Type::Kind::Class && !isStructType(l->type)) ||
              l->type.kind == Type::Kind::List ||
              l->type.kind == Type::Kind::Map) return true;
          if (l->type.kind == Type::Kind::Array) {
            return isPointerPolicy(l->policy);
          }
          return isPointerPolicy(l->policy);
        };
        if (tl && sl && isRefPtr(tl) && isRefPtr(sl) &&
            tl->slot != sl->slot) {
          genHirExpr(ex->value.get()); // rax = bloco da origem
          emitText("movq %rax, " + slotRef(tl->slot));
          releaseEscapeSlot(sl->slot);
          // a fonte era dona e transferiu a posse para o destino
          if (tl->type.kind == Type::Kind::List) markListSlotOwned(tl->slot);
          break;
        }
      }
      // Ownership de lista local no destino: RHS fresco -> volta a ser dono;
      // RHS emprestado (campo/índice/chamada) -> deixa de ser dono, senão o
      // epílogo liberaria o handle do campo. A transferência `b = a` já foi
      // tratada acima (fonte removida da limpeza, destino marcado dono).
      if (ex->op == AssignOp::Plain && ex->target->kind == HirExprKind::Var) {
        auto* tv = static_cast<HirVar*>(ex->target.get());
        Local* tl = findLocal(tv->name);
        if (tl && !tl->isGlobal && tl->slot >= 0 &&
            tl->type.kind == Type::Kind::List) {
          bool fresh = isFreshListInitHir(ex->value.get());
          int srcSlot = -1;
          if (ex->value->kind == HirExprKind::Var) {
            auto* sv = static_cast<HirVar*>(ex->value.get());
            Local* sl = findLocal(sv->name);
            if (sl && !sv->isGlobal && !sv->isThisField &&
                sl->slot != tl->slot && listSlotOwned(sl->slot))
              srcSlot = sl->slot;
          }
          if (srcSlot >= 0) {
            releaseEscapeSlot(srcSlot);
            markListSlotOwned(tl->slot);
          } else if (fresh) {
            markListSlotOwned(tl->slot);
          } else {
            markListSlotBorrowed(tl->slot);
          }
        }
      }
      if (ex->op == AssignOp::Plain) {
        // Store direto em global estática (sem indireção nem slot de frame)
        if (ex->target->kind == HirExprKind::Var) {
          auto* vt = static_cast<HirVar*>(ex->target.get());
          Local* tl = (!vt->isProperty) ? findLocal(vt->name) : nullptr;
          if (tl && tl->isGlobal && tl->tlsOffset < 0) {
            genHirExpr(ex->value.get());
            if (isFloatType(ex->type)) {
              if (!isFloatType(ex->value->type))
                emitText("cvtsi2sdq %rax, %xmm0");
              emitText("movsd %xmm0, " + tl->globalLabel + "(%rip)");
            } else {
              if (isStructType(ex->type)) genStructCopy(ex->type);
              emitText("movq %rax, " + tl->globalLabel + "(%rip)");
            }
            break;
          }
        }
        // M13.3: target em registrador — sem slot temporário
        if (ex->target->kind == HirExprKind::Var && !isFloatType(ex->type) && !isStructType(ex->type)) {
          auto* vt = static_cast<HirVar*>(ex->target.get());
          Local* tl2 = findLocal(vt->name);
          if (tl2 && isRegSlot(tl2->slot)) {
            genHirExpr(ex->value.get());
            if (isStructType(ex->type)) genStructCopy(ex->type);
            emitText("movq %rax, " + slotRef(tl2->slot));
            break;
          }
        }
        // Var local com representação por HANDLE (list/class/map): o slot
        // guarda o ponteiro do objeto, não o valor inline. `genHirAddr`
        // devolve o handle (é o que a indexação quer), então o store geral
        // `movq %rdx, (%rax)` escreveria DENTRO do objeto — numa list isso
        // corrompe count/capacity, numa class o vptr. Atribuição de handle é
        // store no slot, como no caminho Var=Var acima.
        if (ex->target->kind == HirExprKind::Var && ex->target->type.isVector()) {
          auto* vt = static_cast<HirVar*>(ex->target.get());
          Local* tl = (!vt->isProperty) ? findLocal(vt->name) : nullptr;
          if (tl && !tl->isGlobal && !vt->isThisField && !tl->byRef && !isRegSlot(tl->slot)) {
            genHirExpr(ex->value.get());
            if (tl->type.totalBits() <= 128) emitText("movups %xmm0, " + slotRefMem(tl->slot));
            else emitText("vmovups %ymm0, " + slotRefMem(tl->slot));
            break;
          }
        }
        if (ex->target->kind == HirExprKind::Var && !isFloatType(ex->type)) {
          auto* vt = static_cast<HirVar*>(ex->target.get());
          Local* tl = (!vt->isProperty) ? findLocal(vt->name) : nullptr;
          if (tl && !tl->isGlobal && !vt->isThisField && !tl->byRef &&
              !isRegSlot(tl->slot) &&
              (tl->type.kind == Type::Kind::List ||
               tl->type.kind == Type::Kind::Class ||
               tl->type.kind == Type::Kind::Map ||
               isStructType(tl->type))) {
            genHirExpr(ex->value.get());
            if (isStructType(tl->type) && !hirIsFreshAlloc(ex->value.get()))
              genStructCopy(tl->type);
            emitText("movq %rax, " + slotRef(tl->slot));
            break;
          }
        }
        // Fase 3 (x64 perf F1): store escalar direto em slot de frame.
        // O caminho geral abaixo derrama o valor num temp, calcula o
        // endereço e recarrega (5-7 instrs) até para `zr = v` local.
        //
        // `!isPointerPolicy(tl->policy)` e obrigatorio: com `heap`/`arena`/
        // `pool`/`shared` o slot NAO contem o valor, contem o ponteiro para o
        // bloco. Escrever `movsd %xmm0, slot` ali sobrescrevia o ponteiro
        // com os bits do double, e a leitura seguinte carregava esses bits
        // como endereco: `heap float f = 2.5; f = f*2; print(f)` morria
        // com ACCESS VIOLATION no x64, e passava no llvm. O load ja fazia a
        // indirecao (ele usa genHirAddr); so o store burro.
        {
          bool scalar = isFloatType(ex->type) ||
                        ex->type.kind == Type::Kind::Int ||
                        ex->type.kind == Type::Kind::UInt ||
                        ex->type.kind == Type::Kind::Bool ||
                        ex->type.kind == Type::Kind::Char;
          if (scalar && ex->target->kind == HirExprKind::Var) {
            auto* vt = static_cast<HirVar*>(ex->target.get());
            Local* tl = (!vt->isProperty) ? findLocal(vt->name) : nullptr;
            if (tl && !tl->isGlobal && tl->tlsOffset < 0 && !tl->byRef &&
                !isRegSlot(tl->slot) && !isPointerPolicy(tl->policy)) {
              genHirExpr(ex->value.get());
              if (isFloatType(ex->type)) {
                if (!isFloatType(ex->value->type))
                  emitText("cvtsi2sdq %rax, %xmm0");
                emitText("movsd %xmm0, " + slotRef(tl->slot));
              } else {
                emitText("movq %rax, " + slotRef(tl->slot));
              }
              break;
            }
          }
          // Fase 3 (x64 perf F2): campo escalar em objeto this/var-classe.
          // `this.f = v` virava temp+addr+reload (5 instrs); aqui são 3 e
          // sem temporário. Sem barreira: float/int nunca são GC-pointers.
          if (scalar && ex->target->kind == HirExprKind::Member) {
            auto* mem = static_cast<HirMember*>(ex->target.get());
            HirExpr* obj = mem ? mem->object.get() : nullptr;
            bool objIsThis = obj && obj->kind == HirExprKind::This;
            Local* ol = nullptr;
            if (obj && !objIsThis && obj->kind == HirExprKind::Var) {
              Local* cand = findLocal(static_cast<HirVar*>(obj)->name);
              if (cand && !cand->isGlobal && cand->tlsOffset < 0 &&
                  !cand->byRef && !isRegSlot(cand->slot) &&
                  (cand->type.kind == Type::Kind::Class || isStructType(cand->type)))
                ol = cand;
            }
            Local* base = nullptr;
            if (objIsThis) base = findLocal("this");
            else if (ol) base = ol;
            bool isLayoutC = false;
            if (base && base->type.kind == Type::Kind::Class) {
              auto it = sem_.classes().find(base->type.name);
              if (it != sem_.classes().end() && it->second.decl && it->second.decl->isLayoutC)
                isLayoutC = true;
            }
            if (base && !isLayoutC && mem && !mem->isProperty && !mem->fieldAtomic &&
                !mem->isGlobalRef && !mem->isModuleTypeRef) {
              genHirExpr(ex->value.get());
              if (isFloatType(ex->type)) {
                if (!isFloatType(ex->value->type))
                  emitText("cvtsi2sdq %rax, %xmm0");
              }
              emitText("movq " + slotRef(base->slot) + ", %rcx");
              // Objeto nulo: o store abaixo escreveria em endereço ~0 e o
              // processo morreria com ACCESS VIOLATION sem diagnóstico.
              emitNullCheck("%rcx", mem->member.empty() ? std::string("campo") : mem->member);
              std::string dst = (mem->fieldOffset == 0)
                                    ? std::string("(%rcx)")
                                    : std::to_string(mem->fieldOffset) + "(%rcx)";
              if (isFloatType(ex->type)) {
                emitText("movsd %xmm0, " + dst);
              } else {
                int b = ex->type.bits;
                if (ex->type.kind == Type::Kind::Bool || ex->type.kind == Type::Kind::Char || b <= 8) {
                  emitText("movb %al, " + dst);
                } else if (b <= 16) {
                  emitText("movw %ax, " + dst);
                } else if (b <= 32) {
                  emitText("movl %eax, " + dst);
                } else {
                  emitText("movq %rax, " + dst);
                }
              }
              break;
            }
          }
        }
        if (ex->target->kind == HirExprKind::PtrAsOffset) {
          auto* pa = static_cast<HirPtrAsOffset*>(ex->target.get());
          const Type& t = pa->targetType;
          genHirExpr(ex->value.get());
          int vSlot = nextSlot_++;
          if (isFloatType(t)) {
            if (!isFloatType(ex->value->type)) emitText("cvtsi2sdq %rax, %xmm0");
            emitText("movsd %xmm0, " + slotRef(vSlot));
          } else if (t.isVector()) {
            if (t.totalBits() <= 128) emitText("movups %xmm0, " + slotRefMem(vSlot));
            else emitText("vmovups %ymm0, " + slotRefMem(vSlot));
          } else {
            emitText("movq %rax, " + slotRef(vSlot));
          }
          genHirAddr(pa);
          emitText("movq %rax, %r10");
          if (ex->op == AssignOp::Plain) {
            if (isFloatType(t)) {
              emitText("movsd " + slotRef(vSlot) + ", %xmm0");
              if (t.bits <= 32) {
                emitText("cvtsd2ss %xmm0, %xmm0");
                emitText("movss %xmm0, (%r10)");
              } else {
                emitText("movsd %xmm0, (%r10)");
              }
            } else if (t.isVector()) {
              if (t.totalBits() <= 128) {
                emitText("movups " + slotRefMem(vSlot) + ", %xmm0");
                emitText("movups %xmm0, (%r10)");
              } else {
                emitText("vmovups " + slotRefMem(vSlot) + ", %ymm0");
                emitText("vmovups %ymm0, (%r10)");
              }
            } else if (isStructType(t)) {
              int sz = classSize(t.name);
              auto cit = sem_.classes().find(t.name);
              if (cit != sem_.classes().end() && cit->second.decl && cit->second.decl->isLayoutC) {
                int cSz = typeSizeC(t);
                if (cSz > sz) sz = cSz;
              }
              emitText("movq " + slotRef(vSlot) + ", %rsi");
              emitText("movq %r10, %rdi");
              emitText("movq $" + std::to_string((sz + 7) / 8) + ", %rcx");
              emitText("rep movsq");
            } else {
              emitText("movq " + slotRef(vSlot) + ", %rax");
              int b = t.bits;
              if (t.kind == Type::Kind::Bool || t.kind == Type::Kind::Char || b <= 8) {
                emitText("movb %al, (%r10)");
              } else if (b <= 16) {
                emitText("movw %ax, (%r10)");
              } else if (b <= 32) {
                emitText("movl %eax, (%r10)");
              } else {
                emitText("movq %rax, (%r10)");
              }
            }
            break;
          }
        }
        if (ex->target->kind == HirExprKind::Member &&
            static_cast<HirMember*>(ex->target.get())->isVectorSwizzle) {
          auto* mem = static_cast<HirMember*>(ex->target.get());
          int elemBytes = mem->object->type.bits / 8;
          if (elemBytes <= 0) elemBytes = 4;
          int lane = mem->swizzleIndices.empty() ? 0 : mem->swizzleIndices[0];
          int byteOffset = lane * elemBytes;

          genHirExpr(ex->value.get());
          int vSlot = nextSlot_++;
          if (mem->type.kind == Type::Kind::Float) {
            if (!isFloatType(ex->value->type)) {
              if (mem->type.bits == 32) emitText("cvtsi2ss %eax, %xmm0");
              else emitText("cvtsi2sd %rax, %xmm0");
            }
            if (mem->type.bits == 32) emitText("movss %xmm0, " + slotRef(vSlot));
            else emitText("movsd %xmm0, " + slotRef(vSlot));
          } else {
            emitText("movq %rax, " + slotRef(vSlot));
          }

          genHirAddr(mem->object.get());
          if (byteOffset != 0) {
            emitText("addq $" + std::to_string(byteOffset) + ", %rax");
          }

          if (ex->op == AssignOp::Plain) {
            if (mem->type.kind == Type::Kind::Float) {
              if (mem->type.bits == 32) {
                emitText("movss " + slotRef(vSlot) + ", %xmm0");
                if (isFloatType(ex->value->type)) emitText("cvtsd2ss %xmm0, %xmm0");
                emitText("movss %xmm0, (%rax)");
              } else {
                emitText("movsd " + slotRef(vSlot) + ", %xmm0");
                emitText("movsd %xmm0, (%rax)");
              }
            } else {
              emitText("movq " + slotRef(vSlot) + ", %rdx");
              if (elemBytes == 1) emitText("movb %dl, (%rax)");
              else if (elemBytes == 2) emitText("movw %dx, (%rax)");
              else if (elemBytes == 4) emitText("movl %edx, (%rax)");
              else emitText("movq %rdx, (%rax)");
            }
          }
          break;
        }
        // M10.1b: atribuição a variável tuple clona (semântica de valor);
        // o bloco antigo é liberado na hora (o slot já está em heapSlots_)
        if (ex->type.kind == Type::Kind::Tuple &&
            ex->target->kind == HirExprKind::Var) {
          int n = (int)ex->type.tupleElems.size();
          genHirExpr(ex->value.get());
          emitText("movq %rax, %rcx");
          emitText("movq $" + std::to_string(n) + ", %rdx");
          emitRuntimeCall("hphl_tuple_clone");
          auto* lt = findLocal(static_cast<HirVar*>(ex->target.get())->name);
          if (lt) {
            int tOld = nextSlot_++;
            emitText("movq %rax, " + slotRef(tOld));
            emitText("movq " + slotRef(lt->slot) + ", %rcx");
            emitRuntimeCall("free");
            emitText("movq " + slotRef(tOld) + ", %rax");
            emitText("movq %rax, " + slotRef(lt->slot));
          }
          break;
        }
        // B10: atribuição list = {1, 2, 3} (array literal → list)
        if (ex->type.kind == Type::Kind::List &&
            ex->value->kind == HirExprKind::ArrayLit &&
            ex->target->kind == HirExprKind::Var) {
          auto* al = static_cast<HirArrayLit*>(ex->value.get());
          auto* ll = findLocal(static_cast<HirVar*>(ex->target.get())->name);
          if (ll) {
            int oldSlot = nextSlot_++;
            emitText("movq " + slotRef(ll->slot) + ", %rax");
            emitText("movq %rax, " + slotRef(oldSlot));
            emitRuntimeCall("hphl_list_new");
            int newSlot = nextSlot_++;
            emitText("movq %rax, " + slotRef(newSlot));
            for (auto& el : al->elements) {
              emitText("subq $16, %rsp");
              emitText("movq " + slotRef(newSlot) + ", (%rsp)");
              genHirExpr(el.get());
              if (isFloatType(el->type)) {
                emitText("movsd %xmm0, 8(%rsp)");
                emitText("movq (%rsp), %rcx");
                emitText("movsd 8(%rsp), %xmm1");
                emitRuntimeCall("hphl_list_add_f");
              } else {
                emitText("movq %rax, 8(%rsp)");
                emitText("movq (%rsp), %rcx");
                emitText("movq 8(%rsp), %rdx");
                emitRuntimeCall("hphl_list_add_i");
              }
              emitText("addq $16, %rsp");
            }
            emitText("movq " + slotRef(newSlot) + ", " + slotRef(ll->slot));
            emitText("movq " + slotRef(oldSlot) + ", %rcx");
            emitText("cmpq $0, %rcx");
            std::string skip = newLabel("list_free_skip");
            emitText("je " + skip);
            emitRuntimeCall("hphl_list_free");
            emitText(skip + ":");
          } else {
            genHirExpr(ex->value.get());
          }
          break;
        }
        // B9: cópia de array `a = b` — copia N qwords entre os dois
        if (ex->type.kind == Type::Kind::Array &&
            ex->target->kind == HirExprKind::Var) {
          auto* tl = findLocal(static_cast<HirVar*>(ex->target.get())->name);
          auto* sl = findLocal(static_cast<HirVar*>(ex->value.get())->name);
          if (tl && sl) {
            int nq = (typeSize(ex->type) + 7) / 8;
            int sBase = nextSlot_++;
            int dBase = nextSlot_++;
            // obtém endereço base do source (stack) e do target (stack)
            emitText("leaq " + slotRefMem(sl->slot) + ", %rax");
            emitText("movq %rax, " + slotRef(sBase));
            emitText("leaq " + slotRefMem(tl->slot) + ", %rax");
            emitText("movq %rax, " + slotRef(dBase));
            // rep movsq: copia nq qwords de sBase para dBase
            emitText("movq " + slotRef(sBase) + ", %rsi");
            emitText("movq " + slotRef(dBase) + ", %rdi");
            emitText("movq $" + std::to_string(nq) + ", %rcx");
            emitText("rep movsq");
            break;
          }
        }
        if (isFloatType(ex->type)) {
          genHirExpr(ex->value.get());
          // M11-bench: derrama o valor ANTES de genHirAddr — o cálculo do
          // endereço usa %rax e sobrescrevia o valor (gravava o ENDEREÇO do
          // array como double!)
          if (!isFloatType(ex->value->type))
            emitText("cvtsi2sdq %rax, %xmm0");
          int vt = nextSlot_++;
          emitText("movsd %xmm0, " + slotRef(vt));
          genHirAddr(ex->target.get());
          emitText("movsd " + slotRef(vt) + ", %xmm0");
          if (ex->type.bits <= 32) {
            emitText("cvtsd2ss %xmm0, %xmm0");
            emitText("movss %xmm0, (%rax)");
          } else {
            emitText("movsd %xmm0, (%rax)");
          }
        } else {
      // Campo de objeto/container: o valor ganha dono que sobrevive à
      // função. Se for uma list local, marcar como escapada para o epílogo
      // não dar free (use-after-free via o novo dono).
      if (ex->target->kind == HirExprKind::Member ||
          ex->target->kind == HirExprKind::Index)
        markListEscapeHir(ex->value.get());
      int t = nextSlot_++;
      genHirExpr(ex->value.get());
      if (isStructType(ex->type))
        genStructCopy(ex->type);
          emitText("movq %rax, " + slotRef(t));
          if (ex->target->kind == HirExprKind::Member) {
            auto* mem = static_cast<HirMember*>(ex->target.get());
            if (mem->isSoaField) {
              genHirAddr(ex->target.get());
            } else {
              int tb = nextSlot_++;
              genHirExpr(mem->object.get());
              emitText("movq %rax, " + slotRef(tb));
              emitText("movq " + slotRef(tb) + ", %rax");
              if (mem->fieldOffset != 0) emitText("addq $" + std::to_string(mem->fieldOffset) + ", %rax");
              emitText("movq %rax, %r12");
              emitHirWriteBarrier(tb, mem->object->type);
            }
          } else {
            genHirAddr(ex->target.get());
          }
          emitText("movq " + slotRef(t) + ", %rdx");
          // layout(C): campo enum ocupa 4 bytes (typeSizeC), embora o enum
          // tenha bits=64 no runtime. Gravar 8 bytes sobrescrevia o campo
          // seguinte. Fora do layout(C) o slot continua tendo 8 bytes.
          int storeBits = ex->type.bits;
          if (ex->type.kind == Type::Kind::Enum &&
              ex->target->kind == HirExprKind::Member) {
            auto* sm = static_cast<HirMember*>(ex->target.get());
            if (sm->object && sm->object->type.kind == Type::Kind::Class) {
              auto cit2 = sem_.classes().find(sm->object->type.name);
              if (cit2 != sem_.classes().end() && cit2->second.decl &&
                  cit2->second.decl->isLayoutC)
                storeBits = 32;
            }
          }
          if (storeBits <= 8) {
            emitText("movb %dl, (%rax)");
          } else if (storeBits <= 16) {
            emitText("movw %dx, (%rax)");
          } else if (storeBits <= 32) {
            emitText("movl %edx, (%rax)");
          } else {
            emitText("movq %rdx, (%rax)");
          }
          emitText("movq %rdx, %rax");
        }
      } else {
        // M13.3: compound em registrador — sem genHirAddr
        if (ex->target->kind == HirExprKind::Var && !isFloatType(ex->type) && !isStructType(ex->type)) {
          auto* vt = static_cast<HirVar*>(ex->target.get());
          Local* tl2 = findLocal(vt->name);
          if (tl2 && isRegSlot(tl2->slot)) {
            genHirExpr(ex->value.get());
            emitText("movq %rax, %rcx");
            emitText("movq " + slotRef(tl2->slot) + ", %rax");
            switch (ex->op) {
              case AssignOp::Add: emitText("addq %rcx, %rax"); break;
              case AssignOp::Sub: emitText("subq %rcx, %rax"); break;
              case AssignOp::Mul: emitText("imulq %rcx, %rax"); break;
              // x /= 0 e x %= 0: idivq por zero levanta #DE (trap). Checamos
              // quando --null-checks está ligado, como na divisão normal.
              case AssignOp::Div:
              case AssignOp::Mod: {
                if (nullChecks_) {
                  emitText("testq %rcx, %rcx");
                  std::string okZ = newLabel("compound_divz_ok");
                  emitText("jne " + okZ);
                  // Republica a linha: o operando pode ter chamado uma função que sobrescreveu a linha corrente.

                  emitErrLineNow();

                  emitRuntimeCall("hphl_divide_by_zero");
                  emitText(okZ + ":");
                }
                emitText("cqto");
                emitText("idivq %rcx");
                if (ex->op == AssignOp::Mod) emitText("movq %rdx, %rax");
                break;
              }
              default: break;
            }
            applyOverflowPolicy(ex->type);
            emitText("movq %rax, " + slotRef(tl2->slot));
            break;
          }
        }
        int t = nextSlot_++;
        // Fase 3 (x64 perf F4): compound escalar direto, sem temp/addr.
        // `this.x += v` / `zr += v`: valor avaliado primeiro (xmm0/rax
        // livres depois), base recarregada do home-slot, load+op+store.
        // Sem barreira: float/int nunca são GC-pointers.
        {
          bool scalarF = isFloatType(ex->type);
          bool scalarI = ex->type.kind == Type::Kind::Int ||
                         ex->type.kind == Type::Kind::UInt ||
                         ex->type.kind == Type::Kind::Bool ||
                         ex->type.kind == Type::Kind::Char;
          bool okOp = ex->op == AssignOp::Add || ex->op == AssignOp::Sub ||
                      ex->op == AssignOp::Mul ||
                      (scalarF && ex->op == AssignOp::Div);
          const char* fop = nullptr;
          const char* iop = nullptr;
          if (ex->op == AssignOp::Add) { fop = "addsd"; iop = "addq"; }
          else if (ex->op == AssignOp::Sub) { fop = "subsd"; iop = "subq"; }
          else if (ex->op == AssignOp::Mul) { fop = "mulsd"; iop = "imulq"; }
          else if (scalarF && ex->op == AssignOp::Div) { fop = "divsd"; iop = nullptr; }
          if ((scalarF || scalarI) && okOp && fop) {
            // alvo: var local plana ou campo em this/var-classe
            bool isVarTgt = ex->target->kind == HirExprKind::Var;
            HirMember* memTgt = (ex->target->kind == HirExprKind::Member)
                                    ? static_cast<HirMember*>(ex->target.get())
                                    : nullptr;
            std::string baseSlot;   // home-slot do objeto (só membro)
            std::string varSlot;    // slot direto (só var)
            bool useVar = false;
            if (isVarTgt) {
              auto* vt = static_cast<HirVar*>(ex->target.get());
              Local* tl = (!vt->isProperty) ? findLocal(vt->name) : nullptr;
              if (tl && !tl->isGlobal && tl->tlsOffset < 0 && !tl->byRef &&
                  !isRegSlot(tl->slot) && !isPointerPolicy(tl->policy)) {
                useVar = true;
                varSlot = slotRef(tl->slot);
              }
            } else if (memTgt && !memTgt->isProperty && !memTgt->fieldAtomic &&
                       !memTgt->isGlobalRef && !memTgt->isModuleTypeRef) {
              HirExpr* obj = memTgt->object.get();
              if (obj && obj->kind == HirExprKind::This) {
                Local* th = findLocal("this");
                if (th) baseSlot = slotRef(th->slot);
              } else if (obj && obj->kind == HirExprKind::Var) {
                Local* cand = findLocal(static_cast<HirVar*>(obj)->name);
                if (cand && !cand->isGlobal && cand->tlsOffset < 0 &&
                    !cand->byRef && !isRegSlot(cand->slot) &&
                    (cand->type.kind == Type::Kind::Class || isStructType(cand->type)))
                  baseSlot = slotRef(cand->slot);
              }
            }
            if (useVar || !baseSlot.empty()) {
              genHirExpr(ex->value.get());
              if (scalarF && !isFloatType(ex->value->type))
                emitText("cvtsi2sdq %rax, %xmm0");
              std::string dst;
              if (useVar) {
                dst = varSlot;
              } else {
                emitText("movq " + baseSlot + ", %rcx");
                dst = (memTgt->fieldOffset == 0)
                          ? std::string("(%rcx)")
                          : std::to_string(memTgt->fieldOffset) + "(%rcx)";
              }
              if (scalarF) {
                emitText("movsd " + dst + ", %xmm1");
                emitText(std::string(fop) + " %xmm0, %xmm1");
                emitText("movsd %xmm1, " + dst);
                emitText("movsd %xmm1, %xmm0");
              } else {
                emitText("movq %rax, %rdx");
                emitText("movq " + dst + ", %rax");
                emitText(std::string(iop) + " %rdx, %rax");
                applyOverflowPolicy(ex->type);
                emitText("movq %rax, " + dst);
              }
              break;
            }
          }
        }
        if (isFloatType(ex->type)) {
          // M11-bench: valor primeiro em temp; genHirAddr usa %rax e
          // sobrescreveria o valor/acc (bug de store em double + TOCTOU de
          // scratch no composto)
          genHirExpr(ex->value.get());
          if (!isFloatType(ex->value->type))
            emitText("cvtsi2sdq %rax, %xmm0");
          emitText("movsd %xmm0, " + slotRef(t));
          genHirAddr(ex->target.get());
          if (ex->type.bits <= 32) {
            emitText("movss (%rax), %xmm1");
            emitText("cvtss2sd %xmm1, %xmm1");
          } else {
            emitText("movsd (%rax), %xmm1");
          }
          emitText("movsd " + slotRef(t) + ", %xmm0");
          switch (ex->op) {
            case AssignOp::Add: emitText("addsd %xmm0, %xmm1"); break;
            case AssignOp::Sub: emitText("subsd %xmm0, %xmm1"); break;
            case AssignOp::Mul: emitText("mulsd %xmm0, %xmm1"); break;
            case AssignOp::Div: emitText("divsd %xmm0, %xmm1"); break;
            default: break;
          }
          if (ex->type.bits <= 32) {
            emitText("cvtsd2ss %xmm1, %xmm1");
            emitText("movss %xmm1, (%rax)");
          } else {
            emitText("movsd %xmm1, (%rax)");
          }
          emitText("movsd %xmm1, %xmm0");
        } else {
          genHirExpr(ex->value.get());
          emitText("movq %rax, " + slotRef(t));
          if (ex->target->kind == HirExprKind::Member) {
            auto* mem = static_cast<HirMember*>(ex->target.get());
            if (mem->isSoaField) {
              genHirAddr(ex->target.get());
            } else {
              int tb = nextSlot_++;
              genHirExpr(mem->object.get());
              emitText("movq %rax, " + slotRef(tb));
              emitText("movq " + slotRef(tb) + ", %rax");
              if (mem->fieldOffset != 0) emitText("addq $" + std::to_string(mem->fieldOffset) + ", %rax");
              emitText("movq %rax, %r12");
              emitHirWriteBarrier(tb, mem->object->type);
            }
          } else {
            genHirAddr(ex->target.get());
          }
          emitText("movq %rax, %r10");           // endereço preservado
          if (ex->type.bits <= 8) {
            emitText("movsbl (%r10), %ecx");
          } else if (ex->type.bits <= 16) {
            emitText("movswl (%r10), %ecx");
          } else if (ex->type.bits <= 32) {
            emitText("movl (%r10), %ecx");
          } else {
            emitText("movq (%r10), %rcx");
          }
          emitText("movq " + slotRef(t) + ", %rdx"); // valor
          emitText("movq %rcx, %rax");
          switch (ex->op) {
            case AssignOp::Add: emitText("addq %rdx, %rax"); break;
            case AssignOp::Sub: emitText("subq %rdx, %rax"); break;
            case AssignOp::Mul: emitText("imulq %rdx, %rax"); break;
            case AssignOp::Div:
            case AssignOp::Mod: {
              if (nullChecks_) {
                emitText("testq %rdx, %rdx");
                std::string okZ = newLabel("compound2_divz_ok");
                emitText("jne " + okZ);
                // Republica a linha: o operando pode ter chamado uma função que sobrescreveu a linha corrente.

                emitErrLineNow();

                emitRuntimeCall("hphl_divide_by_zero");
                emitText(okZ + ":");
              }
              emitText("cqto");
              emitText("idivq %rdx");
              if (ex->op == AssignOp::Mod) emitText("movq %rdx, %rax");
              break;
            }
            default: break;
          }
          applyOverflowPolicy(ex->type);
          if (ex->type.bits <= 8) {
            emitText("movb %al, (%r10)");
          } else if (ex->type.bits <= 16) {
            emitText("movw %ax, (%r10)");
          } else if (ex->type.bits <= 32) {
            emitText("movl %eax, (%r10)");
          } else {
            emitText("movq %rax, (%r10)");
          }
        }
      }
      break;
    }
    case HirExprKind::PtrAsOffset: {
      auto* pa = static_cast<HirPtrAsOffset*>(e);
      genHirAddr(pa);
      const Type& t = pa->targetType;
      if (isStructType(t)) {
        // Struct in-place: %rax already holds the address of the struct.
        break;
      }
      if (isFloatType(t)) {
        if (t.bits <= 32) {
          emitText("movss (%rax), %xmm0");
          emitText("cvtss2sd %xmm0, %xmm0");
        } else {
          emitText("movsd (%rax), %xmm0");
        }
      } else if (t.isVector()) {
        if (t.totalBits() <= 128) emitText("movups (%rax), %xmm0");
        else emitText("vmovups (%rax), %ymm0");
      } else {
        int b = t.bits;
        if (t.kind == Type::Kind::Bool || t.kind == Type::Kind::Char || b <= 8) {
          if (t.kind == Type::Kind::UInt) emitText("movzbl (%rax), %eax");
          else emitText("movsbl (%rax), %eax");
        } else if (b <= 16) {
          if (t.kind == Type::Kind::UInt) emitText("movzwl (%rax), %eax");
          else emitText("movswl (%rax), %eax");
        } else if (b <= 32) {
          if (t.kind == Type::Kind::UInt) emitText("movl (%rax), %eax");
          else emitText("movslq (%rax), %rax");
        } else {
          emitText("movq (%rax), %rax");
        }
      }
      break;
    }
    case HirExprKind::Cast:
      genHirCast(static_cast<HirCast*>(e));
      break;
    case HirExprKind::New:
      genHirNew(static_cast<HirNew*>(e));
      break;
    case HirExprKind::CellTag: {
      auto ex = static_cast<HirCellTag*>(e);
      genHirExpr(ex->subject.get());
      emitText("movq (%rax), %rax");
      break;
    }
    case HirExprKind::LoadAt: {
      auto ex = static_cast<HirLoadAt*>(e);
      genHirExpr(ex->subject.get());
      const std::string off = std::to_string(ex->offset) + "(%rax)";
      if (ex->wide) {
        // payload de célula: o slot é sempre de 8 bytes (ver HirLoadAt::wide)
        if (isFloatType(ex->type)) emitText("movsd " + off + ", %xmm0");
        else emitText("movq " + off + ", %rax");
      } else if (isFloatType(ex->type)) {
        if (ex->type.bits <= 32) {
          emitText("movss " + off + ", %xmm0");
          emitText("cvtss2sd %xmm0, %xmm0");
        } else {
          emitText("movsd " + off + ", %xmm0");
        }
      } else if (ex->type.isVector()) {
        if (ex->type.totalBits() <= 128) emitText("movups " + off + ", %xmm0");
        else emitText("vmovups " + off + ", %ymm0");
      } else {
        // campo de struct/elemento de array/list: a leitura segue a largura
        // do tipo, espelhando o store. Ler 8 bytes de um `int` (32 bits)
        // apanhava o padding não inicializado e o padrão nunca casava.
        int b = ex->type.bits;
        if (ex->type.kind == Type::Kind::Bool || ex->type.kind == Type::Kind::Char || b <= 8) {
          if (ex->type.kind == Type::Kind::UInt) emitText("movzbl " + off + ", %eax");
          else emitText("movsbl " + off + ", %eax");
        } else if (b <= 16) {
          if (ex->type.kind == Type::Kind::UInt) emitText("movzwl " + off + ", %eax");
          else emitText("movswl " + off + ", %eax");
        } else if (b <= 32) {
          if (ex->type.kind == Type::Kind::UInt) emitText("movl " + off + ", %eax");
          else emitText("movslq " + off + ", %rax");
        } else {
          emitText("movq " + off + ", %rax");
        }
      }
      break;
    }
    case HirExprKind::OptCtor:
      genHirOptCtor(static_cast<HirOptCtor*>(e));
      break;
    case HirExprKind::Spawn:
      genHirSpawn(static_cast<HirSpawnExpr*>(e));
      break;
    case HirExprKind::Await:
      genHirAwait(static_cast<HirAwaitExpr*>(e));
      break;
    case HirExprKind::Lambda:
      genHirLambda(static_cast<HirLambda*>(e));
      break;
  }
}

void Codegen::genHirCond(HirExpr* e, const std::string& falseLabel) {
  genHirExpr(e);
  emitText("testq %rax, %rax");
  emitText("je " + falseLabel);
}

void Codegen::genHirCondTrue(HirExpr* e, const std::string& trueLabel) {
  genHirExpr(e);
  emitText("testq %rax, %rax");
  emitText("jne " + trueLabel);
}

bool Codegen::hirIsAddressable(HirExpr* e) const {
  switch (e->kind) {
    case HirExprKind::Var:
      return !static_cast<HirVar*>(e)->isProperty;
    case HirExprKind::Member: {
      auto* m = static_cast<HirMember*>(e);
      return !m->isProperty && !m->isEnumConst && !m->isArrayLength &&
             !m->isListLength && !m->isModuleTypeRef && !m->isGlobalRef;
    }
    case HirExprKind::Index:
      return true;
    default:
      return false;
  }
}

bool Codegen::hirIsFreshAlloc(HirExpr* e) const {
  if (!e) return false;
  if (e->kind == HirExprKind::New) return true;
  if (e->kind == HirExprKind::Call) {
    auto* c = static_cast<HirCall*>(e);
    return c->resolved && c->resolved->isConstructor;
  }
  return false;
}

// endereço de um lvalue HIR em %rax
void Codegen::genHirAddr(HirExpr* e) {
  switch (e->kind) {
    case HirExprKind::PtrAsOffset: {
      auto* pa = static_cast<HirPtrAsOffset*>(e);
      genHirExpr(pa->base.get());
      if (pa->offset) {
        emitText("subq $16, %rsp");
        emitText("movq %rax, (%rsp)");
        genHirExpr(pa->offset.get());
        emitText("addq (%rsp), %rax");
        emitText("addq $16, %rsp");
      }
      return;
    }
    case HirExprKind::Var: {
      auto ex = static_cast<HirVar*>(e);
      auto* l = findLocal(ex->name);
      if (l && l->byRef) {
        emitText("movq " + slotRef(l->slot) + ", %rax");
      } else if (l && l->isGlobal) {
        if (l->tlsOffset >= 0) {
          emitRuntimeCall("hphl_tls_block");
          if (l->tlsOffset != 0)
            emitText("addq $" + std::to_string(l->tlsOffset) + ", %rax");
        } else {
          emitText("leaq " + l->globalLabel + "(%rip), %rax");
        }
      } else if (l && (l->type.kind == Type::Kind::List || isStructType(l->type))) {
        emitText("movq " + slotRef(l->slot) + ", %rax");
      } else if (l && isPointerPolicy(l->policy)) {
        emitText("movq " + slotRef(l->slot) + ", %rax");
      } else if (l) {
        emitText("leaq " + slotRefMem(l->slot) + ", %rax");
      } else if (ex->isThisField && findLocal("this")) {
        emitText("movq " + slotRef(findLocal("this")->slot) + ", %rax");
        if (ex->thisFieldOffset != 0)
          emitText("addq $" + std::to_string(ex->thisFieldOffset) + ", %rax");
      } else {
        emitText("xorl %eax, %eax");
      }
      return;
    }
    case HirExprKind::Member: {
      auto ex = static_cast<HirMember*>(e);
      if (ex->isVectorSwizzle) {
        int elemBytes = ex->object->type.bits / 8;
        if (elemBytes <= 0) elemBytes = 4;
        int lane = ex->swizzleIndices.empty() ? 0 : ex->swizzleIndices[0];
        int byteOffset = lane * elemBytes;
        genHirAddr(ex->object.get());
        if (byteOffset != 0) emitText("addq $" + std::to_string(byteOffset) + ", %rax");
        return;
      }
      if (ex->isSoaField && ex->object->kind == HirExprKind::Index) {
        auto* ix = static_cast<HirIndex*>(ex->object.get());
        if (ix->object->type.kind == Type::Kind::List) {
          genHirExpr(ix->object.get());
          emitText("movq 16(%rax), %rax");
        } else {
          genHirAddr(ix->object.get());
        }
        if (ex->soaFieldOffset != 0) {
          emitText("addq $" + std::to_string(ex->soaFieldOffset) + ", %rax");
        }
        emitText("subq $16, %rsp");
        emitText("movq %rax, (%rsp)");
        genHirExpr(ix->index.get());
        if (!canElideHirBoundsCheck(ix->index.get(), ix->object->type.arraySize))
          emitBoundsCheck(ix->object->type.arraySize);
        emitText("imulq $" + std::to_string(ex->soaFieldStride) + ", %rax, %rax");
        emitText("addq (%rsp), %rax");
        emitText("addq $16, %rsp");
        return;
      }
      if (ex->isGlobalRef) {
        auto tit = tlsOffsets_.find(ex->resolvedGlobal->name);
        if (tit != tlsOffsets_.end()) {
          emitRuntimeCall("hphl_tls_block");
          if (tit->second != 0)
            emitText("addq $" + std::to_string(tit->second) + ", %rax");
        } else {
          emitText("leaq .Lg_" + ex->resolvedGlobal->name + "(%rip), %rax");
        }
        return;
      }
      if (ex->isModuleTypeRef) {
        emitText("xorl %eax, %eax");
        return;
      }
      genHirExpr(ex->object.get());
      // Endereço de campo em objeto nulo: o addq/store seguinte usaria ~0.
      emitNullCheck("%rax", ex->member.empty() ? std::string("campo") : ex->member);
      if (ex->fieldOffset != 0) {
        emitText("addq $" + std::to_string(ex->fieldOffset) + ", %rax");
      }
      return;
    }
    case HirExprKind::Index: {
      auto ex = static_cast<HirIndex*>(e);
      if (ex->object->type.kind == Type::Kind::Span) {
        genHirExpr(ex->object.get());
        int spanObjSlot = nextSlot_++;
        emitText("movq %rax, " + slotRef(spanObjSlot));

        int idxSlot = nextSlot_++;
        genHirExpr(ex->index.get());
        emitText("movq %rax, " + slotRef(idxSlot));

        // Bounds check contra span.Length
        emitText("movq " + slotRef(spanObjSlot) + ", %r10");
        emitText("movq 8(%r10), %rdx");
        emitText("movq " + slotRef(idxSlot) + ", %rcx");
        emitRuntimeCall("hphl_bounds_check");

        int elemSize = spanElementStride(*ex->object->type.elem);
        if (elemSize <= 0) elemSize = 8;
        emitText("movq " + slotRef(idxSlot) + ", %rax");
        emitText("imulq $" + std::to_string(elemSize) + ", %rax, %rax");
        emitText("movq " + slotRef(spanObjSlot) + ", %r10");
        emitText("addq (%r10), %rax");
        return;
      }
      if (ex->isListBuffer) {
        int stride = typeSize(ex->type);
        emitText("subq $16, %rsp");
        genHirExpr(ex->object.get());
        emitText("movq %rax, (%rsp)");
        genHirExpr(ex->index.get());
        emitText("movq %rax, %rcx");
        emitText("movq (%rsp), %rax");
        emitText("imulq $" + std::to_string(stride) + ", %rcx, %rcx");
        emitText("addq %rcx, %rax");
        emitText("addq $16, %rsp");
        return;
      }
      if (ex->object->type.kind == Type::Kind::List) {
        genHirListIndexAddr(ex->object.get(), ex->index.get());
        return;
      }
      int stride = ex->object->type.isFixed ? typeSizeC(*ex->object->type.elem)
                                            : typeSize(*ex->object->type.elem);
      genHirAddr(ex->object.get());
      emitText("subq $16, %rsp");
      emitText("movq %rax, (%rsp)");
      genHirExpr(ex->index.get());
      if (!canElideHirBoundsCheck(ex->index.get(), ex->object->type.arraySize))
        emitBoundsCheck(ex->object->type.arraySize);
      emitText("imulq $" + std::to_string(stride) + ", %rax, %rax");
      emitText("addq (%rsp), %rax");
      emitText("addq $16, %rsp");
      return;
    }
    default:
      emitText("xorl %eax, %eax");
  }
}

void Codegen::genHirStoreArrayLit(const Local& l, const Type& arrayType,
                                  HirArrayLit* al, long long off) {
  int elSize = typeSize(*arrayType.elem);
  for (size_t i = 0; i < al->elements.size(); i++) {
    HirExpr* el = al->elements[i].get();
    long long elOff = off + (long long)elSize * (long long)i;
    if (el->kind == HirExprKind::ArrayLit) {
      genHirStoreArrayLit(l, *arrayType.elem, static_cast<HirArrayLit*>(el), elOff);
      continue;
    }
    if (isFloatType(el->type)) {
      genHirExpr(el);
      emitArrayBaseLoad(l);
      emitText("movq %rax, %r10");
      if (elOff) emitText("addq $" + std::to_string(elOff) + ", %r10");
      emitText("movsd %xmm0, (%r10)");
    } else {
      genHirExpr(el);
      emitText("movq %rax, %rdx");
      emitArrayBaseLoad(l);
      emitText("movq %rax, %r10");
      if (elOff) emitText("addq $" + std::to_string(elOff) + ", %r10");
      emitText("movq %rdx, (%r10)");
    }
  }
}

void Codegen::genHirListIndexAddr(HirExpr* object, HirExpr* index) {
  int stride = typeSize(*object->type.elem);
  emitText("subq $16, %rsp");
  genHirExpr(object);
  emitText("movq %rax, (%rsp)");
  genHirExpr(index);
  emitText("movq %rax, 8(%rsp)");
  emitText("movq %rax, %rcx");
  emitText("movq (%rsp), %rdx");
  emitRuntimeCall("hphl_list_check");
  emitText("movq (%rsp), %rcx");
  emitRuntimeCall("hphl_list_data");
  emitText("movq 8(%rsp), %rcx");
  emitText("imulq $" + std::to_string(stride) + ", %rcx, %rcx");
  emitText("addq %rcx, %rax");
  emitText("addq $16, %rsp");
}

void Codegen::genHirCall(HirCall* c) {
  switch (c->kind) {
    case HirCallKind::Print:
      genHirPrint(c);
      return;
    case HirCallKind::ClockNs:
      emitRuntimeCall("hphl_clock_ns");
      return;
    case HirCallKind::MakeSpan: {
      // Cria um objeto Span de 16 bytes: { ptr data, int length }
      genPolicyAlloc(StoragePolicy::Heap, 16);
      int spanSlot = nextSlot_++;
      emitText("movq %rax, " + slotRef(spanSlot));

      // data pointer em %rax
      if (c->args[0]->type.kind == Type::Kind::List) {
        genHirExpr(c->args[0].get());
        emitText("movq %rax, %rcx");
        emitRuntimeCall("hphl_list_data");
      } else if (c->args[0]->type.kind == Type::Kind::Array) {
        genHirAddr(c->args[0].get());
      } else {
        genHirExpr(c->args[0].get());
      }
      emitText("movq " + slotRef(spanSlot) + ", %r10");
      emitText("movq %rax, (%r10)");

      // length em %rax
      if (c->args.size() > 1 && c->args[1]) {
        genHirExpr(c->args[1].get());
      } else if (c->args[0]->type.kind == Type::Kind::Array) {
        emitText("movq $" + std::to_string(c->args[0]->type.arraySize) + ", %rax");
      } else if (c->args[0]->type.kind == Type::Kind::List) {
        genHirExpr(c->args[0].get());
        emitText("movq %rax, %rcx");
        emitRuntimeCall("hphl_list_len");
      } else {
        emitText("xorl %eax, %eax");
      }
      emitText("movq " + slotRef(spanSlot) + ", %r10");
      emitText("movq %rax, 8(%r10)");
      emitText("movq " + slotRef(spanSlot) + ", %rax");
      return;
    }
    case HirCallKind::SpanSlice: {
      // c->args[0] = target span/array/list
      // c->args[1] = start
      // c->args[2] = len
      int elemSize = spanElementStride(*c->type.elem);
      if (elemSize <= 0) elemSize = 8;

      genPolicyAlloc(StoragePolicy::Heap, 16);
      int spanSlot = nextSlot_++;
      emitText("movq %rax, " + slotRef(spanSlot));

      // Obter base data
      if (c->args[0]->type.kind == Type::Kind::Span) {
        genHirExpr(c->args[0].get());
        emitText("movq (%rax), %rax");
      } else if (c->args[0]->type.kind == Type::Kind::List) {
        genHirExpr(c->args[0].get());
        emitText("movq %rax, %rcx");
        emitRuntimeCall("hphl_list_data");
      } else if (c->args[0]->type.kind == Type::Kind::Array) {
        genHirAddr(c->args[0].get());
      } else {
        genHirExpr(c->args[0].get());
      }
      int baseDataSlot = nextSlot_++;
      emitText("movq %rax, " + slotRef(baseDataSlot));

      // Avaliar start
      genHirExpr(c->args[1].get());
      emitText("imulq $" + std::to_string(elemSize) + ", %rax, %rax");
      emitText("addq " + slotRef(baseDataSlot) + ", %rax");
      emitText("movq " + slotRef(spanSlot) + ", %r10");
      emitText("movq %rax, (%r10)");

      // Avaliar len
      genHirExpr(c->args[2].get());
      emitText("movq " + slotRef(spanSlot) + ", %r10");
      emitText("movq %rax, 8(%r10)");
      emitText("movq " + slotRef(spanSlot) + ", %rax");
      return;
    }
    case HirCallKind::ListNew: {
      // B11: list<T>(n) — aloca list com capacidade inicial
      genHirExpr(c->args[0].get()); // capacidade em %rax
      emitText("movq %rax, %rcx");
      emitRuntimeCall("hphl_list_with_cap");
      return;
    }
    case HirCallKind::Sqrt:
      // M11-bench: sqrt(x) — sqrtsd (arg double em xmm0, resultado xmm0)
      genHirExpr(c->args[0].get());
      emitText("sqrtsd %xmm0, %xmm0");
      return;
    case HirCallKind::StrEq:
    case HirCallKind::StrCmp: {
      int h = nextSlot_++;
      genHirExpr(c->args[0].get());
      emitText("movq %rax, " + slotRef(h));
      genHirExpr(c->args[1].get());
      emitText("movq %rax, %rdx");
      emitText("movq " + slotRef(h) + ", %rcx");
      emitRuntimeCall(c->kind == HirCallKind::StrEq ? "hphl_str_eq" : "hphl_str_cmp");
      return;
    }
    case HirCallKind::ToStr: {
      genHirExpr(c->args[0].get());
      Type at = c->args[0]->type;
      if (!isFloatType(at)) {
        emitText("movq %rax, %rcx");
      }
      if (at.kind == Type::Kind::Bool) emitRuntimeCall("hphl_str_from_bool");
      else if (at.kind == Type::Kind::Char) emitRuntimeCall("hphl_str_from_char");
      else if (at.kind == Type::Kind::Float) emitRuntimeCall("hphl_str_from_float");
      else if (at.kind == Type::Kind::UInt) emitRuntimeCall("hphl_str_from_uint");
      else emitRuntimeCall("hphl_str_from_int");
      return;
    }
    case HirCallKind::AddrOf: {
      // FFI v2: addr_of(x) — endereço do lvalue em %rax (ponteiro opaco)
      genHirAddr(c->args[0].get());
      return;
    }
    case HirCallKind::AddrOfFunc: {
      // `&fn` — endereço do código em %rax. `leaq label(%rip)` é o mesmo
      // truque que o closure de lambda usa (mesmo arquivo, genHirLambda),
      // mas sem a box {code,env}: aqui o símbolo é chamável pela C direto.
      emitText("leaq " + fnLabel(c->addrOfTarget) + "(%rip), %rax");
      return;
    }
    case HirCallKind::ListAdd: {
      Type et = *c->args[0]->type.elem;
      emitText("subq $16, %rsp");
      genHirExpr(c->args[0].get());
      emitText("movq %rax, (%rsp)");
      genHirExpr(c->args[1].get());
      // Elemento struct vai para o slab antes de entrar na lista. A
      // HphlList guarda 8 bytes por elemento, então o que entra é o
      // ponteiro do bloco; sem esta cópia a lista receberia o endereço de
      // um temporário do frame, que morre com a função. `list<Struct>`
      // preenchido numa função e lido em outra dava ACCESS VIOLATION no
      // x64. O llvm já fazia isto (irgen, ListAdd).
      if (isStructType(et))
        genStructCopy(et);
      if (isFloatType(et)) {
        emitText("movsd %xmm0, 8(%rsp)");
        emitText("movq (%rsp), %rcx");
        emitText("movsd 8(%rsp), %xmm1");
        emitRuntimeCall("hphl_list_add_f");
      } else {
        emitText("movq %rax, 8(%rsp)");
        emitText("movq (%rsp), %rcx");
        emitText("movq 8(%rsp), %rdx");
        emitRuntimeCall("hphl_list_add_i");
      }
      emitText("addq $16, %rsp");
      return;
    }
    case HirCallKind::ListPop: {
      // args[0] = receiver (list). hphl_list_pop devolve 8 bytes brutos em
      // rax; float reinterpreta para xmm0, igual à leitura por índice.
      Type et = *c->args[0]->type.elem;
      genHirExpr(c->args[0].get());
      emitText("movq %rax, %rcx");
      emitRuntimeCall("hphl_list_pop");
      if (isFloatType(et)) {
        emitText("movq %rax, %xmm0");
      }
      return;
    }
    case HirCallKind::MapPut: {
      // args[0]=map, args[1]=key, args[2]=val
      emitText("subq $32, %rsp");
      genHirExpr(c->args[0].get()); emitText("movq %rax, (%rsp)");
      genHirExpr(c->args[1].get()); emitText("movq %rax, 8(%rsp)");
      genHirExpr(c->args[2].get());
      if (isFloatType(c->args[2]->type)) { emitText("movq %rax, 16(%rsp)"); emitText("movq (%rsp), %rcx"); emitText("movq 8(%rsp), %rdx"); emitText("movq 16(%rsp), %r8"); }
      else { emitText("movq %rax, 16(%rsp)"); emitText("movq (%rsp), %rcx"); emitText("movq 8(%rsp), %rdx"); emitText("movq 16(%rsp), %r8"); }
      emitRuntimeCall("hphl_map_put");
      emitText("addq $32, %rsp");
      return;
    }
    case HirCallKind::MapGet: {
      emitText("subq $16, %rsp");
      genHirExpr(c->args[0].get()); emitText("movq %rax, (%rsp)");
      genHirExpr(c->args[1].get()); emitText("movq %rax, 8(%rsp)");
      emitText("movq (%rsp), %rcx"); emitText("movq 8(%rsp), %rdx");
      emitRuntimeCall("hphl_map_get");
      if (isFloatType(c->type)) emitText("movq %rax, %xmm0");
      emitText("addq $16, %rsp");
      return;
    }
    case HirCallKind::MapContains: {
      emitText("subq $16, %rsp");
      genHirExpr(c->args[0].get()); emitText("movq %rax, (%rsp)");
      genHirExpr(c->args[1].get()); emitText("movq %rax, 8(%rsp)");
      emitText("movq (%rsp), %rcx"); emitText("movq 8(%rsp), %rdx");
      emitRuntimeCall("hphl_map_contains");
      emitText("addq $16, %rsp");
      return;
    }
    case HirCallKind::MapRemove: {
      emitText("subq $16, %rsp");
      genHirExpr(c->args[0].get()); emitText("movq %rax, (%rsp)");
      genHirExpr(c->args[1].get()); emitText("movq %rax, 8(%rsp)");
      emitText("movq (%rsp), %rcx"); emitText("movq 8(%rsp), %rdx");
      emitRuntimeCall("hphl_map_remove");
      emitText("addq $16, %rsp");
      return;
    }
    case HirCallKind::MapClear: {
      genHirExpr(c->args[0].get()); emitText("movq %rax, %rcx"); emitRuntimeCall("hphl_map_clear"); return;
    }
    case HirCallKind::MapLen: {
      genHirExpr(c->args[0].get()); emitText("movq %rax, %rcx"); emitRuntimeCall("hphl_map_len"); return;
    }
    case HirCallKind::ResultIsOk: {
      genHirExpr(c->args[0].get());
      emitText("cmpq $0, (%rax)");
      emitText("sete %al");
      emitText("movzbq %al, %rax");
      return;
    }
    case HirCallKind::ResultIsErr: {
      genHirExpr(c->args[0].get());
      emitText("cmpq $1, (%rax)");
      emitText("sete %al");
      emitText("movzbq %al, %rax");
      return;
    }
    case HirCallKind::OptionIsSome: {
      genHirExpr(c->args[0].get());
      emitText("cmpq $1, (%rax)");
      emitText("sete %al");
      emitText("movzbq %al, %rax");
      return;
    }
    case HirCallKind::OptionIsNone: {
      genHirExpr(c->args[0].get());
      emitText("cmpq $0, (%rax)");
      emitText("sete %al");
      emitText("movzbq %al, %rax");
      return;
    }
    case HirCallKind::ResultUnwrap: {
      genHirExpr(c->args[0].get());
      std::string okL = newLabel("res_unw_ok");
      emitText("cmpq $0, (%rax)");
      emitText("je " + okL);
      std::string msg = internString("unwrap called on Err");
      emitText("leaq " + msg + "(%rip), %rcx");
      emitRuntimeCall("hphl_panic");
      emitText(okL + ":");
      if (isFloatType(c->type)) emitText("movsd 8(%rax), %xmm0");
      else emitText("movq 8(%rax), %rax");
      return;
    }
    case HirCallKind::OptionUnwrap: {
      genHirExpr(c->args[0].get());
      std::string okL = newLabel("opt_unw_ok");
      emitText("cmpq $1, (%rax)");
      emitText("je " + okL);
      std::string msg = internString("unwrap called on None");
      emitText("leaq " + msg + "(%rip), %rcx");
      emitRuntimeCall("hphl_panic");
      emitText(okL + ":");
      if (isFloatType(c->type)) emitText("movsd 8(%rax), %xmm0");
      else emitText("movq 8(%rax), %rax");
      return;
    }
    case HirCallKind::ResultUnwrapErr: {
      genHirExpr(c->args[0].get());
      std::string okL = newLabel("res_unw_err_ok");
      emitText("cmpq $1, (%rax)");
      emitText("je " + okL);
      std::string msg = internString("unwrap_err called on Ok");
      emitText("leaq " + msg + "(%rip), %rcx");
      emitRuntimeCall("hphl_panic");
      emitText(okL + ":");
      if (isFloatType(c->type)) emitText("movsd 8(%rax), %xmm0");
      else emitText("movq 8(%rax), %rax");
      return;
    }
    case HirCallKind::ResultUnwrapOr: {
      int h = nextSlot_++;
      genHirExpr(c->args[0].get());
      emitText("movq %rax, " + slotRef(h));
      emitText("cmpq $0, (%rax)");
      std::string elseL = newLabel("res_unw_or_else");
      std::string endL = newLabel("res_unw_or_end");
      emitText("jne " + elseL);
      emitText("movq " + slotRef(h) + ", %rax");
      if (isFloatType(c->type)) emitText("movsd 8(%rax), %xmm0");
      else emitText("movq 8(%rax), %rax");
      emitText("jmp " + endL);
      emitText(elseL + ":");
      genHirExpr(c->args[1].get());
      emitText(endL + ":");
      return;
    }
    case HirCallKind::OptionUnwrapOr: {
      int h = nextSlot_++;
      genHirExpr(c->args[0].get());
      emitText("movq %rax, " + slotRef(h));
      emitText("cmpq $1, (%rax)");
      std::string elseL = newLabel("opt_unw_or_else");
      std::string endL = newLabel("opt_unw_or_end");
      emitText("jne " + elseL);
      emitText("movq " + slotRef(h) + ", %rax");
      if (isFloatType(c->type)) emitText("movsd 8(%rax), %xmm0");
      else emitText("movq 8(%rax), %rax");
      emitText("jmp " + endL);
      emitText(elseL + ":");
      genHirExpr(c->args[1].get());
      emitText(endL + ":");
      return;
    }
    case HirCallKind::Wait: {
      genHirExpr(c->args[0].get());
      emitText("movq %rax, %rcx");
      emitRuntimeCall("hphl_wait_task");
      if (isFloatType(c->type)) emitText("movq %rax, %xmm0");
      return;
    }
    case HirCallKind::TaskCancel: {
      genHirExpr(c->args[0].get());
      emitText("movq %rax, %rcx");
      emitRuntimeCall("hphl_cancel_task");
      return;
    }
    case HirCallKind::ChannelSend: {
      int h = nextSlot_++;
      genHirExpr(c->args[0].get());
      emitText("movq %rax, " + slotRef(h));
      genHirExpr(c->args[1].get());
      if (isFloatType(c->args[1]->type)) emitText("movq %xmm0, %rax");
      emitText("movq %rax, %rdx");
      emitText("movq " + slotRef(h) + ", %rcx");
      emitRuntimeCall("hphl_channel_send");
      return;
    }
    case HirCallKind::ChannelReceive: {
      genHirExpr(c->args[0].get());
      emitText("movq %rax, %rcx");
      emitRuntimeCall("hphl_channel_receive");
      if (isFloatType(c->type)) emitText("movq %rax, %xmm0");
      return;
    }
    case HirCallKind::PrimOp: {
      genHirExpr(c->args[0].get());
      emitText("movq %rax, %rcx");
      switch ((CallExpr::PrimOp)c->primOp) {
        case CallExpr::PrimOp::MutexLock: emitRuntimeCall("hphl_mutex_lock"); break;
        case CallExpr::PrimOp::MutexUnlock: emitRuntimeCall("hphl_mutex_unlock"); break;
        case CallExpr::PrimOp::SemaphoreWait: emitRuntimeCall("hphl_semaphore_wait"); break;
        case CallExpr::PrimOp::SemaphoreSignal: emitRuntimeCall("hphl_semaphore_signal"); break;
        case CallExpr::PrimOp::EventWait: emitRuntimeCall("hphl_event_wait"); break;
        case CallExpr::PrimOp::EventSet: emitRuntimeCall("hphl_event_set"); break;
        case CallExpr::PrimOp::EventReset: emitRuntimeCall("hphl_event_reset"); break;
        case CallExpr::PrimOp::BarrierWait: emitRuntimeCall("hphl_barrier_wait"); break;
        default: break;
      }
      return;
    }
    case HirCallKind::Async: {
      // F(...) async: env com os parâmetros (por valor) + spawn
      // A3: se for método, `this` é o primeiro arg (c->args[0]) e o slot 0 do env
      // A9 (async array): array é copiado (dados) p/ dentro do env — o slot do
      // param guarda o ponteiro da cópia (lifetime: env é free'd no fim da task)
      FunctionDecl* f = c->resolved;
      bool isMethod = f && f->isMethod;
      size_t envSize = c->args.size();
      if (isMethod && !f->isStatic) {
        // `this` é o primeiro arg; o env terá this + params
      } else {
        // função global: env só com os args
      }
      auto hirArrBytes = [&](const HirExpr* a) -> long long {
        if (!a || a->type.kind != Type::Kind::Array || !a->type.elem) return 0;
        if (a->type.arraySize <= 0) return 0; // dimensão simbólica: sem cópia
        return (long long)typeSize(a->type);
      };
      if (c->args.empty()) {
        emitText("xorq %rdx, %rdx");
      } else {
        int h = nextSlot_++; // slot com o ponteiro do env
        long long dataOff = (long long)c->args.size() * 8;
        long long total = dataOff;
        for (auto& a : c->args) total += hirArrBytes(a.get());
        genCallMalloc(total);
        emitText("movq %rax, " + slotRef(h));
        dataOff = (long long)c->args.size() * 8;
        for (size_t i = 0; i < c->args.size(); i++) {
          long long ab = hirArrBytes(c->args[i].get());
          if (ab > 0) {
            // copia N qwords p/ env+dataOff; env[i] = ponteiro da cópia
            long long nq = ab / 8;
            genHirExpr(c->args[i].get()); // rax = base origem
            emitText("pushq %rsi");
            emitText("pushq %rdi");
            emitText("movq %rax, %rsi");
            emitText("movq " + slotRef(h) + ", %rax");
            emitText("leaq " + std::to_string(dataOff) + "(%rax), %rdi");
            emitText("movq $" + std::to_string(nq) + ", %rcx");
            emitText("rep movsq");
            emitText("popq %rdi");
            emitText("popq %rsi");
            emitText("movq " + slotRef(h) + ", %rax");
            emitText("leaq " + std::to_string(dataOff) + "(%rax), %r10");
            emitText("movq %r10, " + std::to_string(8 * i) + "(%rax)");
            dataOff += ab;
          } else {
            genHirExpr(c->args[i].get());
            if (isFloatType(c->args[i]->type)) emitText("movq %xmm0, %rax");
            emitText("movq %rax, %r10");
            emitText("movq " + slotRef(h) + ", %rax");
            emitText("movq %r10, " + std::to_string(8 * i) + "(%rax)");
          }
        }
        emitText("movq " + slotRef(h) + ", %rdx");
      }
      emitText("leaq " + fnLabel(f) + "(%rip), %rcx");
      emitRuntimeCall("hphl_spawn_task_ex");
      return;
    }
    case HirCallKind::EnumCtor: {
      std::vector<HirExpr*> args;
      for (auto& a : c->args) args.push_back(a.get());
      genHirEnumCtor(c->enumCanon, c->index, args);
      return;
    }
    case HirCallKind::FromInt: {
      genHirExpr(c->args[0].get());
      int vSlot = nextSlot_++;
      emitText("movq %rax, " + slotRef(vSlot));
      genCallCalloc(16);
      int hSlot = nextSlot_++;
      emitText("movq %rax, " + slotRef(hSlot));
      std::string someL = newLabel("fromint_some");
      std::string endL = newLabel("fromint_end");
      emitText("movq " + slotRef(vSlot) + ", %rax");
      EnumDecl* en = sem_.enums().at(c->enumCanon);
      for (auto& e : en->entries) {
        emitText("cmpq $" + std::to_string(e.value) + ", %rax");
        emitText("je " + someL);
      }
      emitText("movq $0, %rax");
      emitText("movq " + slotRef(hSlot) + ", %rcx");
      emitText("movq %rax, (%rcx)");
      emitText("movq " + slotRef(vSlot) + ", %rax");
      emitText("movq %rax, 8(%rcx)");
      emitText("jmp " + endL);
      emitText(someL + ":");
      emitText("movq $1, %rax");
      emitText("movq " + slotRef(hSlot) + ", %rcx");
      emitText("movq %rax, (%rcx)");
      emitText("movq " + slotRef(vSlot) + ", %rax");
      emitText("movq %rax, 8(%rcx)");
      emitText(endL + ":");
      emitText("movq " + slotRef(hSlot) + ", %rax");
      return;
    }
    case HirCallKind::Serialize: {
      genHirExpr(c->args[0].get());
      if (sem_.isRichEnum(c->enumCanon)) emitText("movq (%rax), %rax");
      return;
    }
    case HirCallKind::ActorCall: {
      int h = nextSlot_++;
      genHirExpr(c->args[0].get());
      emitText("movq %rax, " + slotRef(h));
      emitText("movq " + slotRef(h) + ", %rcx");
      emitRuntimeCall("hphl_lock_begin");
      std::vector<HirExpr*> args;
      for (size_t i = 1; i < c->args.size(); i++) args.push_back(c->args[i].get());
      genHirCallInternal(c->resolved, args, c->args[0].get());
      bool rFloat = isFloatType(c->type);
      if (c->type.kind != Type::Kind::Void) {
        int rf = nextSlot_++;
        if (rFloat) emitText("movq %xmm0, " + slotRef(rf));
        else emitText("movq %rax, " + slotRef(rf));
        emitText("movq " + slotRef(h) + ", %rcx");
        emitRuntimeCall("hphl_lock_end");
        if (rFloat) emitText("movq " + slotRef(rf) + ", %xmm0");
        else emitText("movq " + slotRef(rf) + ", %rax");
      } else {
        emitText("movq " + slotRef(h) + ", %rcx");
        emitRuntimeCall("hphl_lock_end");
      }
      return;
    }
    case HirCallKind::Runtime:
      // M12.0: builtin da std? chamada tipada (doubles em xmm posicionais)
      if (!c->runtimeName.empty()) {
        for (auto& sb : stdBuiltinTable())
          if (c->runtimeName == sb.symbol &&
              c->args.size() == sb.params.size()) {
            genHirStdBuiltinCall(c, sb);
            return;
          }
      }
      genHirRuntimeCall(c);
      return;
    case HirCallKind::Indirect:
      genHirIndirectCall(c);
      return;
    case HirCallKind::RawIndirect:
      genHirRawIndirectCall(c);
      return;
    case HirCallKind::Normal:
    case HirCallKind::ModuleCall: {
      if (!c->resolved) { emitText("xorl %eax, %eax"); return; }
      std::vector<HirExpr*> args;
      HirExpr* thisArg = nullptr;
      size_t start = (c->resolved->isMethod && !c->resolved->isStatic) ? 1 : 0;
      for (size_t i = start; i < c->args.size(); i++) args.push_back(c->args[i].get());
      if (start) thisArg = c->args[0].get();
      genHirCallInternal(c->resolved, args, thisArg, /*forceStaticHir=*/c->isBaseCall);
      return;
    }
  }
}

void Codegen::genHirRuntimeCall(HirCall* c) {
  // args inteiros (hphl_list_* / hphl_match_fail): spill em shadow/área
  // própria (tolerante a calls aninhadas — cada genHirExpr reserva sua área)
  int total = (int)c->args.size();
  int stackArgs = total > 4 ? total - 4 : 0;
  int bytes = (32 + stackArgs * 8 + 15) & ~15;
  if (total > 0) emitText("subq $" + std::to_string(bytes) + ", %rsp");
  for (size_t i = 0; i < c->args.size(); i++) {
    genHirExpr(c->args[i].get());
    int k = (int)i;
    if (k < 4) {
      emitText("movq %rax, " + std::to_string(8 * k) + "(%rsp)");
    } else {
      emitText("movq %rax, " + std::to_string(32 + 8 * (k - 4)) + "(%rsp)");
    }
  }
  const char* regs[] = {"%rcx", "%rdx", "%r8", "%r9"};
  for (size_t i = 0; i < c->args.size(); i++) {
    int k = (int)i;
    if (k >= 4) continue;
    emitText("movq " + std::to_string(8 * k) + "(%rsp), " + regs[k]);
  }
  emitText("call " + c->runtimeName);
  if (total > 0) emitText("addq $" + std::to_string(bytes) + ", %rsp");
}

// M12.0: chamada tipada de builtin da biblioteca padrão — doubles vão em
// xmm posicionais (Win64), resultado double volta em xmm0
void Codegen::genHirStdBuiltinCall(HirCall* c, const StdBuiltin& sb) {
  int total = (int)c->args.size();
  int stackArgs = total > 4 ? total - 4 : 0;
  int bytes = (32 + stackArgs * 8 + 15) & ~15;
  static const char* iregs[] = {"%rcx", "%rdx", "%r8", "%r9"};
  static const char* xregs[] = {"%xmm0", "%xmm1", "%xmm2", "%xmm3"};
  if (total > 0) emitText("subq $" + std::to_string(bytes) + ", %rsp");
  // 1) avalia cada argumento e derrama na sua posição. M_RV1 F11: argumentos
  // do tipo Ptr (mutex/condvar/atomic) precisam do ENDEREÇO do slot, não
  // do valor — genHirAddr em vez de genHirExpr.
  // FFI v2: se o argumento JÁ é `ptr` (ponteiro opaco) ou `string` (char*),
  // passa o VALOR (by value); só tira endereço de não-ponteiros (legado atomics).
  for (size_t i = 0; i < c->args.size(); i++) {
    int k = (int)i;
    std::string base =
        k < 4 ? std::to_string(8 * k) : std::to_string(32 + 8 * (k - 4));
    bool fp = sb.params[k] == SBType::Float;
    bool isPtr = sb.params[k] == SBType::Ptr;
    Type::Kind ak = c->args[i]->type.kind;
    bool argIsPtr = ak == Type::Kind::Ptr || ak == Type::Kind::String;
    // M32: inteiro para param `ptr` vai POR VALOR, nao por endereco.
    //
    // `mem_poke_ptr(p, 0, 999)` caia em `genHirAddr(999)`, que nao tem caso
    // para literal e devolvia `xorl %eax` (= 0) pelo `default`. Resultado:
    // `mem_peek_ptr` lia 0 no x64 e 999 no llvm. Era o que derrubava o
    // RenderCheck no x64: `mem_peek_ptr(this.cmds, idx*8)` devolvia NULL e
    // o `vkResetCommandBuffer(NULL)` matava o driver.
    //
    // Um inteiro para `ptr` e um endereco cru (mesma semantica do inttoptr
    // que o llvm usa na fronteira), entao `genHirExpr` e o caminho certo.
    // O `genHirAddr` continua valendo para variaveis e campos (mutex,
    // condvar e afins precisam do endereco do slot).
    if (isPtr && !argIsPtr && ak != Type::Kind::Int && ak != Type::Kind::UInt) {
      genHirAddr(c->args[i].get());
    } else {
      genHirExpr(c->args[i].get());
      if (fp && !isFloatType(c->args[i]->type))
        emitText("cvtsi2sdq %rax, %xmm0"); // arg int para param double
    }
    emitText(fp ? "movsd %xmm0, " + base + "(%rsp)"
                : "movq %rax, " + base + "(%rsp)");
  }
  // 2) carrega registradores por posição (classes independentes no Win64)
  for (size_t i = 0; i < c->args.size(); i++) {
    int k = (int)i;
    if (k >= 4) continue;
    std::string base = std::to_string(8 * k);
    if (sb.params[k] == SBType::Float)
      emitText("movsd " + base + "(%rsp), " + xregs[k]);
    else
      emitText("movq " + base + "(%rsp), " + iregs[k]);
  }
  emitText("call " + std::string(sb.symbol));
  if (total > 0) emitText("addq $" + std::to_string(bytes) + ", %rsp");
}

void Codegen::genHirPrint(HirCall* c) {
  for (auto& a : c->args) {
    Type t = a->type;
    if (isFloatType(t)) {
      genHirExpr(a.get());
      emitRuntimeCall("hphl_print_float");
    } else if (t.kind == Type::Kind::String) {
      // M5 (v0.36.0): libera apenas strings na heap — concat (Binary) e
      // ToStr. Chamadas que retornam string podem devolver literal
      // estático; free nelas corrompe a heap.
      bool fresh =
          a->kind == HirExprKind::Binary ||
          (a->kind == HirExprKind::Call &&
           static_cast<HirCall*>(a.get())->kind == HirCallKind::ToStr);
      int h = -1;
      if (fresh) {
        h = nextSlot_++;
        genHirExpr(a.get());
        emitText("movq %rax, " + slotRef(h));
      } else {
        genHirExpr(a.get());
      }
      emitText("movq %rax, %rcx");
      emitRuntimeCall("hphl_print_string");
      if (h >= 0) {
        emitText("movq " + slotRef(h) + ", %rcx");
        emitRuntimeCall("hphl_str_free");
      }
    } else if (t.kind == Type::Kind::Bool) {
      genHirExpr(a.get());
      emitText("movq %rax, %rcx");
      emitRuntimeCall("hphl_print_bool");
    } else if (t.kind == Type::Kind::Char) {
      genHirExpr(a.get());
      emitText("movq %rax, %rcx");
      emitRuntimeCall("hphl_print_char");
    } else if (t.kind == Type::Kind::UInt) {
      genHirExpr(a.get());
      emitText("movq %rax, %rcx");
      emitRuntimeCall("hphl_print_uint");
    } else {
      genHirExpr(a.get());
      emitText("movq %rax, %rcx");
      emitRuntimeCall("hphl_print_int");
    }
  }
}

void Codegen::genHirCallInternal(FunctionDecl* fn, std::vector<HirExpr*>& args,
                                 HirExpr* thisArg, bool forceStaticHir) {
  std::string label = fnLabel(fn);
  int total = (thisArg ? 1 : 0) + (int)args.size();
  int stackArgs = total > 4 ? total - 4 : 0;
  int bytes = (32 + stackArgs * 8 + 15) & ~15;
  emitText("subq $" + std::to_string(bytes) + ", %rsp");

  if (thisArg) {
    genHirExpr(thisArg);
    // Receptor nulo: o metodo escrevendo em %rcx causaria ACCESS VIOLATION.
    emitNullCheck("%rax", "this." + fn->name);
    emitText("movq %rax, 0(%rsp)");
  }

  for (size_t i = 0; i < args.size(); i++) {
    HirExpr* a = args[i];
    Param* p = (i < fn->params.size()) ? fn->params[i].get() : nullptr;
    bool pf = p && isFloatType(p->type);
    int k = (int)i + (thisArg ? 1 : 0);
    bool isStructIn = p && p->byIn && isStructType(p->type);
    if (p && p->isByRef() && !isStructIn) {
      if (p->byIn && !hirIsAddressable(a)) {
        int t = nextSlot_++;
        genHirExpr(a);
        emitText("movq %rax, " + slotRef(t));
        emitText("leaq " + slotRefMem(t) + ", %rax");
      } else {
        genHirAddr(a);
      }
      if (k < 4) {
        emitText("movq %rax, " + std::to_string(8 * k) + "(%rsp)");
      } else {
        emitText("movq %rax, " + std::to_string(32 + 8 * (k - 4)) + "(%rsp)");
      }
      continue;
    }
    genHirExpr(a);
    if (p && isStructType(p->type) && !p->byIn)
      genStructCopy(p->type);
    if (pf && !isFloatType(a->type))
      emitText("cvtsi2sdq %rax, %xmm0"); // arg int p/ param float (FFI v2 fix)
    if (pf) {
      if (k < 4) {
        emitText("movsd %xmm0, " + std::to_string(8 * k) + "(%rsp)");
      } else {
        emitText("movsd %xmm0, " + std::to_string(32 + 8 * (k - 4)) + "(%rsp)");
      }
    } else {
      if (k < 4) {
        emitText("movq %rax, " + std::to_string(8 * k) + "(%rsp)");
      } else {
        emitText("movq %rax, " + std::to_string(32 + 8 * (k - 4)) + "(%rsp)");
      }
    }
  }

  if (thisArg) emitText("movq 0(%rsp), %rcx");
  const char* regs[] = {"%rcx", "%rdx", "%r8", "%r9"};
  for (size_t i = 0; i < args.size(); i++) {
    int k = (int)i + (thisArg ? 1 : 0);
    if (k >= 4) continue;
    if (i >= fn->params.size()) break;
    if (fn->params[i]->isByRef()) {
      emitText("movq " + std::to_string(8 * k) + "(%rsp), " + regs[k]);
      continue;
    }
    if (isFloatType(fn->params[i]->type)) {
      emitText("movsd " + std::to_string(8 * k) + "(%rsp), %xmm" + std::to_string(k));
    } else {
      emitText("movq " + std::to_string(8 * k) + "(%rsp), " + regs[k]);
    }
  }

  // M10 (v0.44): dispatch virtual no caminho HIR
  // A2 (interface como tipo): receiver interface SEMPRE via vtable (ver calls.cpp)
  Type recvTy = thisArg ? thisArg->type : Type::makeVoid();
  bool recvIface = thisArg && isInterfaceType(recvTy);
  bool virt = thisArg && !forceStaticHir && fn->isMethod && !fn->isConstructor &&
              ((recvTy.kind == Type::Kind::Class && !isStructType(recvTy)) || recvIface);
  int slot = -1;
  if (virt) {
    slot = sem_.vslotOf(fn->name, fn->params.size());
    if (slot < 0 || (!recvIface && !sem_.slotOverridden(slot))) virt = false;
  }
  if (virt) {
    emitText("movq (%rcx), %r10");                    // vptr @0
    emitText("call *" + std::to_string(8 * slot) + "(%r10)");
  } else {
    emitText("call " + label);
  }
  // FFI: retorno C de largura < 64 bits — ver emitExternRetNormalize.
  if (fn->isExtern) emitExternRetNormalize(fn->returnType);
  emitText("addq $" + std::to_string(bytes) + ", %rsp");
}

bool canReloadHirExpr(HirExpr* e) {
  return e->kind == HirExprKind::Var || e->kind == HirExprKind::Member ||
         e->kind == HirExprKind::Index || e->kind == HirExprKind::IntLit;
}
void Codegen::genHirBinary(HirBinary* b) {
  bool flt = b->lhs->type.kind == Type::Kind::Float ||
             b->rhs->type.kind == Type::Kind::Float;

  if (b->op >= BinOp::Eq && b->op <= BinOp::Ge) {
    // M14.4: ==/!= entre strings compara CONTEÚDO (hphl_str_eq) — antes
    // comparava ponteiros (funcionava só com literais internados)
    if (b->strEqBin) {
      genHirExpr(b->lhs.get());
      int h = nextSlot_++;
      emitText("movq %rax, " + slotRef(h)); // lhs pode conter concat/call
      genHirExpr(b->rhs.get());
      emitText("movq %rax, %rdx");
      emitText("movq " + slotRef(h) + ", %rcx");
      emitRuntimeCall("hphl_str_eq");
      if (b->op == BinOp::Ne) emitText("xorq $1, %rax");
      return;
    }
    if (b->derivedEq) {
      std::vector<HirExpr*> args = {b->lhs.get(), b->rhs.get()};
      genHirCallInternal(b->derivedEq, args, nullptr);
      if (b->op == BinOp::Eq) {
        emitText("testq %rax, %rax");
        emitText("setne %al");
        emitText("movzbl %al, %eax");
      } else if (b->op == BinOp::Ne) {
        emitText("testq %rax, %rax");
        emitText("sete %al");
        emitText("movzbl %al, %eax");
      }
      return;
    }
    if (b->derivedCmp) {
      std::vector<HirExpr*> args = {b->lhs.get(), b->rhs.get()};
      genHirCallInternal(b->derivedCmp, args, nullptr);
      emitText("cmpq $0, %rax");
      const char* setcc = nullptr;
      switch (b->op) {
        case BinOp::Lt: setcc = "setl"; break;
        case BinOp::Le: setcc = "setle"; break;
        case BinOp::Gt: setcc = "setg"; break;
        case BinOp::Ge: setcc = "setge"; break;
        case BinOp::Eq: setcc = "sete"; break;
        case BinOp::Ne: setcc = "setne"; break;
        default: break;
      }
      emitText(std::string(setcc) + " %al");
      emitText("movzbl %al, %eax");
      return;
    }
    bool richEnum = ((b->lhs->type.kind == Type::Kind::Enum &&
                      b->rhs->type.kind == Type::Kind::Enum &&
                      sem_.isRichEnum(b->lhs->type.name)) ||
                     (b->lhs->type.isOption() && b->rhs->type.isOption()) ||
                     (b->lhs->type.isResult() && b->rhs->type.isResult()));
    if (richEnum) {
      genHirExpr(b->lhs.get());
      emitText("movq (%rax), %rdx");
      // A tag do lhs precisa sobreviver a avaliacao do rhs: um construtor
      // inline chama calloc e clobbera %rdx (caller-saved). Sem o staging,
      // `g == Cursor.Frozen(7)` comparava a tag com lixo.
      emitText("subq $16, %rsp");
      emitText("movq %rdx, (%rsp)");
      genHirExpr(b->rhs.get());
      emitText("movq (%rax), %rax");
      emitText("movq (%rsp), %rdx");
      emitText("addq $16, %rsp");
      emitText("cmpq %rdx, %rax");
      emitText(b->op == BinOp::Eq ? "sete %al" : "setne %al");
      emitText("movzbl %al, %eax");
      return;
    }
    if (flt) {
      genHirExpr(b->lhs.get());
      if (!hirClobbersXmm1(b->rhs.get())) {
        emitText("movsd %xmm0, %xmm1");
        genHirExpr(b->rhs.get());
      } else {
        emitText("subq $16, %rsp");
        emitText("movsd %xmm0, (%rsp)");
        genHirExpr(b->rhs.get());
        emitText("movsd (%rsp), %xmm1");
        emitText("addq $16, %rsp");
      }
      emitText("comisd %xmm0, %xmm1");
      const char* setcc = nullptr;
      switch (b->op) {
        case BinOp::Eq: setcc = "sete"; break;
        case BinOp::Ne: setcc = "setne"; break;
        case BinOp::Lt: setcc = "setb"; break;
        case BinOp::Le: setcc = "setbe"; break;
        case BinOp::Gt: setcc = "seta"; break;
        case BinOp::Ge: setcc = "setae"; break;
        default: break;
      }
      emitText(std::string(setcc) + " %al");
      emitText("movzbl %al, %eax");
    } else {
      genHirExpr(b->lhs.get());
      if (b->rhs->kind == HirExprKind::IntLit && !rcxStaged_) {
        emitText("movq $" + std::to_string(static_cast<HirIntLit*>(b->rhs.get())->value) + ", %rdx");
      } else if (!hirHasCall(b->rhs.get()) && r10Live_ == 0) {
        // M14.4: r10 s� quando N�O aninhado � rhs com bin�rios internos usa o
        // MESMO padr�o de est�gio e corromperia o lhs aqui (bug do batch)
        emitText("movq %rax, %r10");
        r10Live_ = 1;
        genHirExpr(b->rhs.get());
        r10Live_ = 0;
        emitText("movq %rax, %rdx");
        emitText("movq %r10, %rax");
      } else if (b->lhs.get()->kind == HirExprKind::Var) {
        // P4: lhs Var � reload do slot ap�s rhs (call ou aninhamento r10)
        auto* vt = static_cast<HirVar*>(b->lhs.get());
        auto* l = findLocal(vt->name);
        std::string reloadSlot = l ? std::string(slotRef(l->slot)) : std::string("");
        emitText("subq $16, %rsp");
        emitText("movq %rax, 8(%rsp)");
        genHirExpr(b->rhs.get());
        emitText("movq %rax, %rdx");
        if (!reloadSlot.empty()) {
          emitText("movq " + reloadSlot + ", %rax");
        } else {
          emitText("movq 8(%rsp), %rax");
        }
        emitText("addq $16, %rsp");
      } else {
        emitText("subq $16, %rsp");
        emitText("movq %rax, 8(%rsp)");
        genHirExpr(b->rhs.get());
        emitText("movq %rax, %rdx");
        emitText("movq 8(%rsp), %rax");
        emitText("addq $16, %rsp");
      }
      emitText("cmpq %rdx, %rax");
      bool uns = b->lhs->type.kind == Type::Kind::UInt;
      const char* setcc = nullptr;
      switch (b->op) {
        case BinOp::Eq: setcc = "sete"; break;
        case BinOp::Ne: setcc = "setne"; break;
        case BinOp::Lt: setcc = uns ? "setb" : "setl"; break;
        case BinOp::Le: setcc = uns ? "setbe" : "setle"; break;
        case BinOp::Gt: setcc = uns ? "seta" : "setg"; break;
        case BinOp::Ge: setcc = uns ? "setae" : "setge"; break;
        default: break;
      }
      emitText(std::string(setcc) + " %al");
      emitText("movzbl %al, %eax");
    }
    return;
  }

  if (b->op == BinOp::And || b->op == BinOp::Or) {
    std::string endL = newLabel("logic_end");
    if (b->op == BinOp::And) {
      genHirExpr(b->lhs.get());
      emitText("testq %rax, %rax");
      std::string skipL = newLabel("logic_skip");
      emitText("je " + skipL);
      genHirExpr(b->rhs.get());
      emitText("testq %rax, %rax");
      emitText("je " + skipL);
      emitText("movq $1, %rax");
      emitText("jmp " + endL);
      emitText(skipL + ":");
      emitText("xorl %eax, %eax");
      emitText(endL + ":");
    } else {
      genHirExpr(b->lhs.get());
      emitText("testq %rax, %rax");
      std::string trueL = newLabel("logic_true");
      emitText("jne " + trueL);
      genHirExpr(b->rhs.get());
      emitText("testq %rax, %rax");
      std::string falseL = newLabel("logic_false");
      emitText("je " + falseL);
      emitText(trueL + ":");
      emitText("movq $1, %rax");
      emitText("jmp " + endL);
      emitText(falseL + ":");
      emitText("xorl %eax, %eax");
      emitText(endL + ":");
    }
    return;
  }

  if (flt) {
    // Fase 3 (x64 perf F3): LHS folha float direto em xmm1. O padrão
    // gen→xmm0 + mov→xmm1 + gen→xmm0 emitia load+move redundantes para
    // `zr*zr` (3 instrs antes do mulsd). Folha = var local plana de tipo
    // float (mesmas condições do load direto em genHirVar).
    bool lhsInXmm1 = false;
    if (b->lhs->kind == HirExprKind::Var && isFloatType(b->lhs->type)) {
      auto* lv = static_cast<HirVar*>(b->lhs.get());
      Local* ll = (!lv->isProperty) ? findLocal(lv->name) : nullptr;
      bool litParam = !curFn_->litParams.empty() &&
                      curFn_->litParams.find(lv->name) != curFn_->litParams.end();
      if (ll && !litParam && !ll->isGlobal && ll->tlsOffset < 0 && !ll->byRef &&
          !isRegSlot(ll->slot) && !isPointerPolicy(ll->policy) &&
          ll->type.kind != Type::Kind::Array && ll->type.kind != Type::Kind::List) {
        emitText("movsd " + slotRef(ll->slot) + ", %xmm1");
        lhsInXmm1 = true;
      }
    }
    if (!lhsInXmm1) {
      genHirExpr(b->lhs.get());
      if (!isFloatType(b->lhs->type)) emitText("cvtsi2sdq %rax, %xmm0");
    }
    if (!hirClobbersXmm1(b->rhs.get())) {
      if (!lhsInXmm1) emitText("movsd %xmm0, %xmm1");
      genHirExpr(b->rhs.get());
      if (!isFloatType(b->rhs->type)) emitText("cvtsi2sdq %rax, %xmm0");
    } else {
      emitText("subq $16, %rsp");
      emitText(lhsInXmm1 ? "movsd %xmm1, (%rsp)" : "movsd %xmm0, (%rsp)");
      genHirExpr(b->rhs.get());
      if (!isFloatType(b->rhs->type)) emitText("cvtsi2sdq %rax, %xmm0");
      emitText("movsd (%rsp), %xmm1");
      emitText("addq $16, %rsp");
    }
    switch (b->op) {
      case BinOp::Add: emitText("addsd %xmm0, %xmm1"); break;
      case BinOp::Sub: emitText("subsd %xmm0, %xmm1"); break;
      case BinOp::Mul: emitText("mulsd %xmm0, %xmm1"); break;
      case BinOp::Div: emitText("divsd %xmm0, %xmm1"); break;
      default: break;
    }
    emitText("movsd %xmm1, %xmm0");
    if (b->type.kind == Type::Kind::Float &&
        (b->type.policy == OverflowPolicy::Checked ||
         b->type.policy == OverflowPolicy::Saturate))
      applyFloatOverflowPolicy(b->type, b->type.bits == 0 ? 64 : b->type.bits);
    return;
  }

  if (b->op == BinOp::Add && b->lhs->type.kind == Type::Kind::String) {
    // M14.4: o lhs vai para SLOT (não %rcx) — avaliar o rhs pode envolver
    // calls (que clobberizam rcx) ou binários aninhados com fast path imediato
    genHirExpr(b->lhs.get());
    int h = nextSlot_++;
    emitText("movq %rax, " + slotRef(h));
    genHirExpr(b->rhs.get());
    emitText("movq %rax, %rdx");
    emitText("movq " + slotRef(h) + ", %rcx");
    emitRuntimeCall("hphl_str_concat");
    return;
  }

  genHirExpr(b->lhs.get());
  if (b->rhs->kind == HirExprKind::IntLit && !rcxStaged_) {
    emitText("movq $" + std::to_string(static_cast<HirIntLit*>(b->rhs.get())->value) + ", %rcx");
  } else if (!hirHasCall(b->rhs.get()) && r10Live_ == 0) {
    // M14.4: r10 s� no n�vel externo (aninhado corromperia o lhs estagiado)
    emitText("movq %rax, %r10");
    r10Live_ = 1;
    genHirExpr(b->rhs.get());
    r10Live_ = 0;
    emitText("movq %rax, %rcx");
    emitText("movq %r10, %rax");
  } else if (b->lhs.get()->kind == HirExprKind::Var) {
    // P4: coalesce shadow - se lhs é Var, não precisa de shadow no stack;
    // salva em rbx (callee-saved) e restaura. Mas para simplificar:
    // vamos apenas manter o shadow existente mas usar reload direto do slot.
    // Na verdade, para P4 simples: quando rhs tem call e lhs é Var,
    // recarrega lhs do slot após rhs em vez de usar shadow na stack.
    //
    // M32: o reload do slot só vale para LOCAL de verdade. Global tem
    // slot -1 (slotRef(-1) = `-0(%rbp)`, que lê o RBP salvo = lixo), e
    // o lixo entrava na expressão: `(fmask & (D_VX|D_VY|D_VZ))` com os
    // consts do módulo (globais!) lia o RBP salvo no lugar de D_VX, o OR
    // ganhava bits espúrios, o AND com fmask dava diferente de zero e o
    // branch de velocidade executava à toa — `hasVel` virava true e o
    // ApplyDelta divergia do baseline SÓ quando o RBP salvo tinha o bit
    // 11 ligado (dependia de layout de frame e GC, por isso parecia
    // não-determinístico e sensível ao valor dos doubles). Para global,
    // cai no shadow 8(%rsp), que sempre tem o valor certo.
    auto* vt = static_cast<HirVar*>(b->lhs.get());
    auto* l = findLocal(vt->name);
    std::string reloadSlot;
    if (l && !l->isGlobal && l->slot >= 0 && !isRegSlot(l->slot)) {
      reloadSlot = slotRef(l->slot);
    }
    emitText("subq $16, %rsp");
    emitText("movq %rax, 8(%rsp)");
    genHirExpr(b->rhs.get());
    emitText("movq %rax, %rcx");
    if (!reloadSlot.empty()) {
      emitText("movq " + reloadSlot + ", %rax");
    } else {
      emitText("movq 8(%rsp), %rax");
    }
    emitText("addq $16, %rsp");
  } else {
    emitText("subq $16, %rsp");
    emitText("movq %rax, 8(%rsp)");
    genHirExpr(b->rhs.get());
    emitText("movq %rax, %rcx");
    emitText("movq 8(%rsp), %rax");
    emitText("addq $16, %rsp");
  }
  switch (b->op) {
    case BinOp::Add: emitText("addq %rcx, %rax"); break;
    case BinOp::Sub: emitText("subq %rcx, %rax"); break;
    case BinOp::Mul: emitText("imulq %rcx, %rax"); break;
    case BinOp::Div: {
      bool uns = b->lhs->type.kind == Type::Kind::UInt;
      // M13.3: otimizacao idiv para divisores potencia de 2 (ex: n/2).
      // sar sozinho faz floor; com bias de (d-1) p/ negativos vira
      // truncamento estilo C (igual a idiv/sdiv dos outros backends).
      if (b->rhs->kind == HirExprKind::IntLit) {
        long long val = static_cast<HirIntLit*>(b->rhs.get())->value;
        if (val > 0 && (val & (val - 1)) == 0) {
          int shift = __builtin_ctzll(val);
          if (uns) emitText("shrq $" + std::to_string(shift) + ", %rax");
          else if (shift == 0) { /* x/1 = x */ }
          else {
            emitText("movq %rax, %rdx");
            emitText("sarq $63, %rdx");
            emitText("shrq $" + std::to_string(64 - shift) + ", %rdx");
            emitText("addq %rdx, %rax");
            emitText("sarq $" + std::to_string(shift) + ", %rax");
          }
          break;
        }
      }
      if (b->type.policy == OverflowPolicy::Checked || nullChecks_) {
        emitText("testq %rcx, %rcx");
        std::string ok = newLabel("divz_ok");
        emitText("jne " + ok);
        // Republica a linha: o operando pode ter chamado uma função que sobrescreveu a linha corrente.

        emitErrLineNow();

        emitRuntimeCall("hphl_divide_by_zero");
        emitText(ok + ":");
      }
      if (uns) {
        emitText("xorl %edx, %edx");
        emitText("divq %rcx");
      } else {
        emitText("cqto");
        emitText("idivq %rcx");
      }
      break;
    }
    case BinOp::Mod: {
      bool uns = b->lhs->type.kind == Type::Kind::UInt;
      // M13.3: otimizacao idiv para modulo potencia de 2 (ex: n%2).
      // `and` sozinho da resto estilo Python; via quociente truncado
      // (r = x - trunc(x/d)*d) vira resto estilo C como no idiv/srem.
      if (b->rhs->kind == HirExprKind::IntLit) {
        long long val = static_cast<HirIntLit*>(b->rhs.get())->value;
        if (val > 0 && (val & (val - 1)) == 0) {
          int shift = __builtin_ctzll(val);
          if (uns) emitText("andq $" + std::to_string(val - 1) + ", %rax");
          else if (shift == 0) emitText("xorl %eax, %eax");
          else {
            // M13.3 fix: sem %r10! O lhs de um binop externo pode estar
            // estagiado em %r10 (fast-path M14.4) e este scratch o
            // corrompia (ex: `v - (v % 2)` dava 0). Resto C truncado
            // com so %rax/%rdx (x fica em %rdx): a = (x>>63) & (d-1)
            // via shifts, q = (x+a)>>shift, r = x - q*d.
            emitText("movq %rax, %rdx");
            emitText("sarq $63, %rax");
            emitText("shlq $" + std::to_string(64 - shift) + ", %rax");
            emitText("shrq $" + std::to_string(64 - shift) + ", %rax");
            emitText("addq %rdx, %rax");
            emitText("sarq $" + std::to_string(shift) + ", %rax");
            emitText("shlq $" + std::to_string(shift) + ", %rax");
            emitText("subq %rax, %rdx");
            emitText("movq %rdx, %rax");
          }
          break;
        }
      }
      if (b->type.policy == OverflowPolicy::Checked || nullChecks_) {
        emitText("testq %rcx, %rcx");
        std::string ok = newLabel("divz_ok");
        emitText("jne " + ok);
        // Republica a linha: o operando pode ter chamado uma função que sobrescreveu a linha corrente.

        emitErrLineNow();

        emitRuntimeCall("hphl_divide_by_zero");
        emitText(ok + ":");
      }
      if (uns) {
        emitText("xorl %edx, %edx");
        emitText("divq %rcx");
      } else {
        emitText("cqto");
        emitText("idivq %rcx");
      }
      emitText("movq %rdx, %rax");
      break;
    }
    case BinOp::BitAnd: emitText("andq %rcx, %rax"); break;
    case BinOp::BitOr: emitText("orq %rcx, %rax"); break;
    case BinOp::BitXor: emitText("xorq %rcx, %rax"); break;
    case BinOp::Shl:
      emitText("movq %rcx, %rdx");
      emitText("shlq %cl, %rax");
      break;
    case BinOp::Shr: {
      bool uns = b->lhs->type.kind == Type::Kind::UInt;
      emitText("movq %rcx, %rdx");
      emitText(uns ? "shrq %cl, %rax" : "sarq %cl, %rax");
      break;
    }
    default: break;
  }
  if (b->op == BinOp::Add || b->op == BinOp::Sub || b->op == BinOp::Mul ||
      b->op == BinOp::Div || b->op == BinOp::Mod) {
    applyOverflowPolicy(b->type);
  }
  if (b->type.kind == Type::Kind::UInt && b->type.bits > 0 && b->type.bits < 64) {
    if (b->type.bits <= 8) emitText("movzbl %al, %eax");
    else if (b->type.bits <= 16) emitText("movzwl %ax, %eax");
    else if (b->type.bits <= 32) emitText("movl %eax, %eax");
  }
}

void Codegen::genHirUnary(HirUnary* u) {
  switch (u->op) {
    case UnOp::Neg: {
      if (isFloatType(u->type)) {
        genHirExpr(u->operand.get());
        emitText("movabsq $-9223372036854775808, %rax");
        emitText("movq %rax, %xmm1");
        emitText("xorpd %xmm1, %xmm0");
      } else {
        genHirExpr(u->operand.get());
        emitText("negq %rax");
        applyOverflowPolicy(u->type);
      }
      break;
    }
    case UnOp::Not:
      genHirExpr(u->operand.get());
      emitText("testq %rax, %rax");
      emitText("sete %al");
      emitText("movzbl %al, %eax");
      break;
    case UnOp::BitNot:
      genHirExpr(u->operand.get());
      emitText("notq %rax");
      break;
    case UnOp::PreInc:
    case UnOp::PreDec: {
      bool uAtomic = false;
      MemoryOrder uOrder = MemoryOrder::SeqCst;
      if (u->operand->kind == HirExprKind::Var) {
        auto* v = static_cast<HirVar*>(u->operand.get());
        uAtomic = v->atomic;
        uOrder = v->memoryOrder;
      } else if (u->operand->kind == HirExprKind::Member) {
        auto* m = static_cast<HirMember*>(u->operand.get());
        uAtomic = m->fieldAtomic;
        uOrder = m->memoryOrder;
      }
      if (uAtomic) {
        genHirAddr(u->operand.get());
        emitText("subq $16, %rsp");
        emitText("movq %rax, 8(%rsp)");
        emitText(u->op == UnOp::PreInc ? "movq $1, %rax" : "movq $-1, %rax");
        emitText("movq 8(%rsp), %r8");
        emitText("lock xaddq %rax, (%r8)");
        emitText(u->op == UnOp::PreInc ? "addq $1, %rax" : "subq $1, %rax");
        emitText("addq $16, %rsp");
        break;
      }
      genHirAddr(u->operand.get());
      emitText("movq %rax, %r10");
      emitText("movq (%r10), %rdx");
      emitText(u->op == UnOp::PreInc ? "addq $1, %rdx" : "subq $1, %rdx");
      emitText("movq %rdx, %rax");
      applyOverflowPolicy(u->type);
      emitText("movq %rax, %rdx");
      emitText("movq %rdx, (%r10)");
      emitText("movq %rdx, %rax");
      break;
    }
    case UnOp::PostInc:
    case UnOp::PostDec: {
      bool uAtomic = false;
      MemoryOrder uOrder = MemoryOrder::SeqCst;
      if (u->operand->kind == HirExprKind::Var) {
        auto* v = static_cast<HirVar*>(u->operand.get());
        uAtomic = v->atomic;
        uOrder = v->memoryOrder;
      } else if (u->operand->kind == HirExprKind::Member) {
        auto* m = static_cast<HirMember*>(u->operand.get());
        uAtomic = m->fieldAtomic;
        uOrder = m->memoryOrder;
      }
      if (uAtomic) {
        genHirAddr(u->operand.get());
        emitText("subq $16, %rsp");
        emitText("movq %rax, 8(%rsp)");
        emitText(u->op == UnOp::PostInc ? "movq $1, %rax" : "movq $-1, %rax");
        emitText("movq 8(%rsp), %r8");
        emitText("lock xaddq %rax, (%r8)");
        emitText("addq $16, %rsp");
        break;
      }
      int rt = nextSlot_++;
      genHirAddr(u->operand.get());
      emitText("movq %rax, %r10");
      emitText("movq (%r10), %rdx");
      emitText("movq %rdx, " + slotRef(rt));
      emitText(u->op == UnOp::PostInc ? "addq $1, %rdx" : "subq $1, %rdx");
      emitText("movq %rdx, %rax");
      applyOverflowPolicy(u->type);
      emitText("movq %rax, %rdx");
      emitText("movq %rdx, (%r10)");
      emitText("movq " + slotRef(rt) + ", %rax");
      break;
    }
  }
}

void Codegen::genHirCast(HirCast* c) {
  genHirExpr(c->operand.get());
  Type from = c->operand->type;
  Type to = c->target;
  if (from.isInteger() && to.kind == Type::Kind::Float) {
    emitText("cvtsi2sdq %rax, %xmm0");
  } else if (from.kind == Type::Kind::Float && to.isInteger()) {
    emitText("cvttsd2siq %xmm0, %rax");
  } else if ((from.isInteger() || from.kind == Type::Kind::Bool || from.kind == Type::Kind::Char || from.kind == Type::Kind::Enum) &&
             (to.isInteger() || to.kind == Type::Kind::Bool || to.kind == Type::Kind::Char || to.kind == Type::Kind::Enum)) {
    int toBits = to.bits == 0 ? 64 : to.bits;
    int fromBits = from.bits == 0 ? 64 : from.bits;
    bool fromUnsigned = from.kind == Type::Kind::UInt || from.kind == Type::Kind::Bool || from.kind == Type::Kind::Char;
    bool toUnsigned = to.kind == Type::Kind::UInt || to.kind == Type::Kind::Bool || to.kind == Type::Kind::Char;

    if (toBits >= 64) {
      if (fromUnsigned) {
        if (fromBits <= 8) emitText("movzbl %al, %eax");
        else if (fromBits <= 16) emitText("movzwl %ax, %eax");
        else if (fromBits <= 32) emitText("movl %eax, %eax");
      } else {
        if (fromBits <= 8) emitText("movsbq %al, %rax");
        else if (fromBits <= 16) emitText("movswq %ax, %rax");
        else if (fromBits <= 32) emitText("movslq %eax, %rax");
      }
    } else {
      if (toUnsigned) {
        if (toBits <= 8) emitText("movzbl %al, %eax");
        else if (toBits <= 16) emitText("movzwl %ax, %eax");
        else if (toBits <= 32) emitText("movl %eax, %eax");
      } else {
        if (toBits <= 8) emitText("movsbl %al, %eax");
        else if (toBits <= 16) emitText("movswl %ax, %eax");
        else if (toBits <= 32) emitText("movslq %eax, %rax");
      }
    }
  }
}

// M32: write barrier de store em campo.
//
// O codigo original lia a TAG WORD em -8 do objeto e decidia com `bt $32` /
// `bt $36` (flags de "tem ponteiro" no bitmap da classe). Isso so e valido
// para objeto COM vptr.
//
// Num bloco STRUCT o offset -8 e o ULTIMO CAMPO do struct, nao uma tag. A
// leitura pegava dado arbitrario, os bits de decisao saiam do nada, e o store
// podia ser pulado (perdendo a barreira) ou forcado a chamar
// `hphl_write_barrier_slow` com um ponteiro que o GC nao conhece.
//
// Sintoma: `class R { Ctx vk; }` + `r.vk.a = 5` morria com ACCESS VIOLATION.
// Era o que derrubava o RenderCheck no x64 — `RenderVK` tem `public Ctx vk` e
// o `Frame` escreve em `this.vk.*`. O llvm nao emite esse barrier, por isso o
// llvm passava e o x64 nao.
//
// Struct nao tem vtable e nao entra no tracing por bitmap, logo nao tem
// write barrier.
//
// Entrada: %r12 = endereco do campo, objSlot = slot com o objeto.
void Codegen::emitHirWriteBarrier(int objSlot, const Type& objType) {
  if (objType.kind == Type::Kind::Class) {
    emitText("movq %r12, %rax");
    return;
  }
  std::string skip = ".Lwb_skip_" + std::to_string(wb_counter_hir++);
  emitText("movq " + slotRef(objSlot) + ", %rax");
  emitText("movq -8(%rax), %rcx");
  emitText("bt $32, %rcx");
  emitText("jnc " + skip);
  emitText("bt $36, %rcx");
  emitText("jc " + skip);
  emitText("movq " + slotRef(objSlot) + ", %rcx");
  emitText("movq %r12, %rdx");
  emitRuntimeCall("hphl_write_barrier_slow");
  emitText(skip + ":");
  emitText("movq %r12, %rax");
}

// M32: materializa recursivamente os campos struct de um objeto recem-alocado.
// O objeto esta em %rax. Para cada campo cujo tipo e struct, aloca o bloco do
// filho (hphl_struct_alloc) e grava o ponteiro no offset do campo.
//
// O objeto precisa sobreviver as chamadas de alocacao (que usam %rcx/%rdx e o
// shadow space), por isso ele fica num slot de frame.
void Codegen::emitStructFieldsInit(const std::string& typeName, int depth) {
  if (depth > 8) return; // ciclo de structs: nao materializa adiante
  auto cit = sem_.classes().find(typeName);
  if (cit == sem_.classes().end()) return;
  const ClassInfo& ci = cit->second;
  bool anyNested = false;
  for (const auto& [fname, fmeta] : ci.fields)
    if (isStructType(fmeta.first)) { anyNested = true; break; }
  if (!anyNested) return;

  int objSlot = nextSlot_++;
  emitText("movq %rax, " + slotRef(objSlot));
  for (const auto& [fname, fmeta] : ci.fields) {
    const Type& ft = fmeta.first;
    if (!isStructType(ft)) continue;
    // M32: o bloco do FILHO precisa sair do MESMO allocator do pai.
    //
    // O pai aqui e uma CLASSE, alocada por `hphl_shared_alloc_typed` (slab
    // do GC, com bitmap). Se o filho saísse de `hphl_struct_alloc` (outro
    // slab, sem registro no GC), o sweep do GC liberaria o filho enquanto o
    // pai ainda o referencia — e o proximo acesso a `r.vk.a` era um
    // use-after-free. Era por isso que `class R { Ctx vk; }` + `r.vk.a`
    // crashava mesmo com o codigo de materializacao correto.
    //
    // `hphl_shared_alloc` e o caminho sem tipo: mesmo slab do pai, sem
    // bitmap, que e o que um struct quer (struct nao tem vtable e nao
    // participa do tracing).
    emitText("movq $" + std::to_string(classSize(ft.name)) + ", %rcx");
    emitRuntimeCall("hphl_shared_alloc");
    // %rax = bloco do filho; grava no offset do campo dentro do pai
    emitText("movq " + slotRef(objSlot) + ", %rcx");
    emitText("movq %rax, " + std::to_string(fmeta.second) + "(%rcx)");
    // recursao: materializa os struct dentro do filho (rax = filho)
    emitStructFieldsInit(ft.name, depth + 1);
  }
  // devolve o OBJETO em %rax, nao o ultimo filho: quem chama precisa do pai
  emitText("movq " + slotRef(objSlot) + ", %rax");
}

void Codegen::genHirNew(HirNew* n) {
  if (n->isChannel) {
    emitText("movq $" + std::to_string(n->channelCapacity) + ", %rcx");
    emitRuntimeCall("hphl_channel_new");
    return;
  }
  if (n->isList) {
    if (n->args.empty()) {
      emitRuntimeCall("hphl_list_new");
    } else {
      genHirExpr(n->args[0].get());
      emitText("movq %rax, %rcx");
      emitRuntimeCall("hphl_list_with_cap");
    }
    return;
  }
  if (n->isArrayNew) {
    // `new int[N]` — array heap (bug 1.7)
    Type et = n->type.elem ? *n->type.elem : Type::makeInt(32);
    long long elemSz = typeSize(et);
    emitText("movq $" + std::to_string(n->arraySize * elemSz) + ", %rcx");
    emitRuntimeCall("hphl_shared_alloc");
    return;
  }
  // `new int(0)` — primitivo na heap: retorna o valor (bug 1.7)
  {
    bool prim = n->type.kind == Type::Kind::Int || n->type.kind == Type::Kind::UInt ||
                n->type.kind == Type::Kind::Bool || n->type.kind == Type::Kind::Char;
    if (prim && sem_.classes().count(n->className) == 0) {
      if (!n->args.empty()) genHirExpr(n->args[0].get());
      return;
    }
  }
  std::vector<HirExpr*> args;
  for (auto& a : n->args) args.push_back(a.get());
  int stackArgs = (int)args.size() > 3 ? (int)args.size() - 3 : 0;
  int bytes = 16 + ((32 + stackArgs * 8 + 15) & ~15);
  emitText("subq $" + std::to_string(bytes) + ", %rsp");
  /* M28 28.3: typed allocation if class has descriptor (bitmap-based GC) �
   * antes era sempre calloc, que ignora o GC e causa leak de memoria
   * (binary-trees-gc mantinha 295 MB mesmo com gc_pressure). */
  auto cit = sem_.classes().find(n->className);
  bool isStruct = cit != sem_.classes().end() && cit->second.decl && cit->second.decl->isStruct;
  auto it = classIdMap_.find(n->className);
  if (isStruct) {
    // Struct e' tipo de valor: o bloco de `new P(...)` e' um TEMPORARIO com
    // a vida do frame corrente. Antes ia para o slab bump de
    // hphl_struct_alloc, que nunca libera — um loop com `new P()` crescia
    // linearmente (o editor chegava a ~7 GB). Toda saida do valor (campo,
    // indice, list.Add, return) ja' faz hphl_struct_copy para um bloco
    // independente, entao o temporario pode morar na frame, igual ao
    // backend LLVM (irgen: emitAllocaBytes para struct em genHirNew).
    long long structBytes = classSize(n->className);
    int structSlots = (int)((structBytes + 7) / 8);
    if (structSlots < 1) structSlots = 1;
    int structBase = nextSlot_ + structSlots - 1;
    nextSlot_ += structSlots;
    emitText("leaq " + slotRefMem(structBase) + ", %rdi");
    emitText("xorl %eax, %eax");
    emitText("movq $" + std::to_string(structSlots) + ", %rcx");
    emitText("rep stosq");
    emitText("leaq " + slotRefMem(structBase) + ", %rax");
  } else if (it != classIdMap_.end() && it->second > 0) {
    int cid = it->second;
    emitText("movq $" + std::to_string(classSize(n->className)) + ", %rcx\n");
    emitText("movq $" + std::to_string(cid) + ", %rdx\n");
    emitRuntimeCall("hphl_shared_alloc_typed");
  } else {
    emitText("movq $" + std::to_string(classSize(n->className)) + ", %rcx\n");
    emitRuntimeCall("hphl_shared_alloc");
  }
  {
    auto cit = sem_.classes().find(n->className);
    if (cit != sem_.classes().end() && cit->second.hasVptr)
      emitText("leaq .Lvt_" + n->className + "(%rip), %r10");
      emitText("movq %r10, (%rax)"); // M10: vptr
  }
  // M32: materializa os campos struct do objeto recem-alocado.
  //
  // `new R()` aloca o bloco zerado, mas um campo do tipo STRUCT e um
  // PONTEIRO para o bloco do struct. Zerado, ele fica NULO, e o primeiro
  // acesso — leitura ou escrita — desreferencia NULL:
  //
  //     struct Ctx { int a; int b; }
  //     class R { Ctx vk; }
  //     R r = new R();  r.vk.a = 5;   // ACCESS VIOLATION
  //
  // Isso e a MESMA classe de bug que o global de struct aninhado tinha (e
  // que acabei de corrigir no .data), e explica o crash do RenderCheck no
  // x64: `RenderVK` tem `public Ctx vk`, e o `Frame` le `this.vk.device`.
  // No llvm o caminho de `new` ja materializava, por isso o llvm passava —
  // divergencia entre backends que so aparece em runtime.
  //
  // O objeto esta em %rax. A recursao aloca o bloco do filho e grava o
  // ponteiro no offset do campo.
  //
  // `emitStructFieldsInit` DEPOIS de recursar deixa %rax apontando para o
  // ultimo filho, nao para o objeto. E o 0(%rsp) daqui e o slot de `this`
  // do construtor, que tem de ser o objeto. O helper devolve o objeto em
  // %r10 justamente para isso.
  int selfSlot = nextSlot_++;
  emitText("movq %rax, " + slotRef(selfSlot));
  emitStructFieldsInit(n->className, 0);
  emitText("movq " + slotRef(selfSlot) + ", %rax");
  emitText("movq %rax, 0(%rsp)");

  for (size_t i = 0; i < args.size(); i++) {
    HirExpr* a = args[i];
    Param* p = !n->hasNamedArgs && n->ctor ? n->ctor->params[i].get() : nullptr;
    bool isStructIn = p && p->byIn && isStructType(p->type);
    bool byRef = p && p->isByRef() && !isStructIn;
    bool pf = p ? isFloatType(p->type) : isFloatType(a->type);
    int pos = (int)i + 1;
    if (byRef) {
      if (p->byIn && !hirIsAddressable(a)) {
        int t = nextSlot_++;
        genHirExpr(a);
        emitText("movq %rax, " + slotRef(t));
        emitText("leaq " + slotRefMem(t) + ", %rax");
      } else {
        genHirAddr(a);
      }
      emitText("movq %rax, " + std::to_string(pos < 4 ? 8 * pos : 32 + 8 * (pos - 4)) + "(%rsp)");
    } else {
      genHirExpr(a);
      if (p && isStructType(p->type) && !p->byIn)
        genStructCopy(p->type);
      if (pf && p && !isFloatType(a->type))
        emitText("cvtsi2sdq %rax, %xmm0"); // arg int p/ param float do ctor (FFI v2 fix)
      if (pf) {
        emitText("movsd %xmm0, " + std::to_string(pos < 4 ? 8 * pos : 32 + 8 * (pos - 4)) + "(%rsp)");
      } else {
        emitText("movq %rax, " + std::to_string(pos < 4 ? 8 * pos : 32 + 8 * (pos - 4)) + "(%rsp)");
      }
    }
  }

  // Inicializa list/map ANTES do construtor, nunca depois. Ver o comentário
  // longo em expr_ast.cpp (genNewExprHir): rodar depois fazia a init de
  // campos substituir a lista que o construtor tinha montado.
  emitText("movq 0(%rsp), %r10");
  genInitClassFields(n->className);
  emitText("movq 0(%rsp), %r10");

  emitText("movq 0(%rsp), %rcx");
  const char* regs[] = {"%rcx", "%rdx", "%r8", "%r9"};
  for (size_t i = 0; i < args.size(); i++) {
    int pos = (int)i + 1;
    if (pos >= 4) continue;
    Param* p = !n->hasNamedArgs && n->ctor ? n->ctor->params[i].get() : nullptr;
    if (p && p->isByRef()) {
      emitText("movq " + std::to_string(8 * pos) + "(%rsp), " + regs[pos]);
      continue;
    }
    if (p ? isFloatType(p->type) : isFloatType(args[i]->type)) {
      emitText("movsd " + std::to_string(8 * pos) + "(%rsp), %xmm" + std::to_string(pos));
    } else {
      emitText("movq " + std::to_string(8 * pos) + "(%rsp), " + regs[pos]);
    }
  }
  if (n->ctor) {
    emitText("call " + fnLabel(n->ctor));
  }
  emitText("movq 0(%rsp), %r10");
  emitText("movq %r10, %rax"); // objeto como resultado de `new`
  emitText("addq $" + std::to_string(bytes) + ", %rsp");
}

void Codegen::genHirEnumCtor(const std::string& enumCanon, int entryIndex,
                             const std::vector<HirExpr*>& args) {
  long long tag = 0;
  const auto& en = *sem_.enums().at(enumCanon);
  if (entryIndex >= 0 && entryIndex < (int)en.entries.size())
    tag = en.entries[entryIndex].value;
  long long bytes = 8 + 8 * (long long)args.size();
  int h = nextSlot_++;
  genCallCalloc(bytes);
  emitText("movq %rax, " + slotRef(h));
  emitText("movq $" + std::to_string(tag) + ", %rax");
  emitText("movq " + slotRef(h) + ", %rcx");
  emitText("movq %rax, (%rcx)");
  for (size_t i = 0; i < args.size(); i++) {
    genHirExpr(args[i]);
    emitText("movq " + slotRef(h) + ", %rcx");
    if (isFloatType(args[i]->type)) {
      emitText("movsd %xmm0, " + std::to_string(8 * (i + 1)) + "(%rcx)");
    } else {
      emitText("movq %rax, " + std::to_string(8 * (i + 1)) + "(%rcx)");
    }
  }
  emitText("movq " + slotRef(h) + ", %rax");
}

void Codegen::genHirOptCtor(HirOptCtor* o) {
  long long tag = (o->variant == "Some" || o->variant == "Err") ? 1 : 0;
  bool hasArg = o->arg != nullptr;
  genCallCalloc(16);
  int h = nextSlot_++;
  emitText("movq %rax, " + slotRef(h));
  emitText("movq $" + std::to_string(tag) + ", %rax");
  emitText("movq " + slotRef(h) + ", %rcx");
  emitText("movq %rax, (%rcx)");
  if (hasArg) {
    genHirExpr(o->arg.get());
    emitText("movq " + slotRef(h) + ", %rcx");
    if (isFloatType(o->arg->type)) emitText("movsd %xmm0, 8(%rcx)");
    else emitText("movq %rax, 8(%rcx)");
  }
  emitText("movq " + slotRef(h) + ", %rax");
}

void Codegen::genHirSpawn(HirSpawnExpr* sp) {
  programParallel_ = true;
  FunctionDecl* fn = makeHirTaskFunction(std::move(sp->body), sp->captures,
                                         sp->type.elem ? "task<T>" : "task<void>");
  emitSpawnSite(fn, sp->captures);
}

void Codegen::genHirAwait(HirAwaitExpr* a) {
  // `await E`: espera a task E e devolve o payload; `await ch.Receive()` é
  // açúcar — o Receive já bloqueia (nó ChannelReceive no HIR)
  if (a->operand->kind == HirExprKind::Call &&
      static_cast<HirCall*>(a->operand.get())->kind == HirCallKind::ChannelReceive) {
    genHirExpr(a->operand.get());
    return;
  }
  genHirExpr(a->operand.get());
  emitText("movq %rax, %rcx");
  emitRuntimeCall("hphl_wait_task");
  if (isFloatType(a->type)) emitText("movq %rax, %xmm0");
}

FunctionDecl* Codegen::makeHirTaskFunction(
    std::unique_ptr<HirBlock> body,
    const std::vector<std::pair<std::string, Type>>& captures,
    const std::string& payloadTypeName) {
  auto fn = std::make_unique<FunctionDecl>();
  fn->name = "__task_" + std::to_string(taskCounter_++);
  fn->moduleName = "spawn";
  fn->hasReturnType = true;
  fn->returnType = Type::makeVoid();
  fn->isTask = true;
  fn->taskPayloadTypeName = payloadTypeName;
  fn->taskCaptures = captures;
  FunctionDecl* raw = fn.get();
  taskDecls_.push_back(std::move(fn));
  pendingHirTasks_.push_back({raw, std::move(body)});
  return raw;
}

void Codegen::genPendingHirTasks() {
  for (size_t i = 0; i < pendingHirTasks_.size(); i++) {
    genFunctionHir(pendingHirTasks_[i].fn, pendingHirTasks_[i].body.get());
  }
  pendingHirTasks_.clear();
}

// v0.95 (lambdas): função sintética `__lambda_N(env, p...)` — env em rcx
// (como `this`), capturas por valor, corpo adiado como nas tasks.
FunctionDecl* Codegen::makeHirLambdaFunction(
    std::unique_ptr<HirBlock> body,
    const std::vector<std::pair<std::string, Type>>& params, const Type& ret,
    const std::vector<std::pair<std::string, Type>>& captures) {
  auto fn = std::make_unique<FunctionDecl>();
  fn->name = "__lambda_" + std::to_string(lambdaCounter_++);
  fn->moduleName = "lambda";
  fn->hasReturnType = true;
  fn->returnType = ret;
  fn->isLambda = true;
  fn->isSynthetic = true;
  for (auto& p : params) {
    auto pm = std::make_unique<Param>();
    pm->name = p.first;
    pm->type = p.second;
    fn->params.push_back(std::move(pm));
  }
  fn->taskCaptures = captures;
  FunctionDecl* raw = fn.get();
  taskDecls_.push_back(std::move(fn));
  pendingHirTasks_.push_back({raw, std::move(body)});
  return raw;
}

void Codegen::genHirLambda(HirLambda* l) {
  FunctionDecl* fn = makeHirLambdaFunction(std::move(l->body), l->params,
                                           l->retType, l->captures);
  // 1. env box (capturas por valor, 8 bytes cada; vazio → NULL)
  int envSlot = nextSlot_++;
  if (!l->captures.empty()) {
    genCallMalloc((long long)l->captures.size() * 8); // rax = env
    emitText("movq %rax, " + slotRef(envSlot));
    for (size_t i = 0; i < l->captures.size(); i++) {
      auto* lc = findLocal(l->captures[i].first);
      if (!lc) continue; // inalcançável (validação semântica)
      emitText("movq " + slotRef(lc->slot) + ", %r10");
      emitText("movq " + slotRef(envSlot) + ", %rax");
      emitText("movq %r10, " + std::to_string(i * 8) + "(%rax)");
    }
  } else {
    int z = nextSlot_++;
    emitText("movq $0, %rax");
    emitText("movq %rax, " + slotRef(z));
    envSlot = z;
  }
  // 2. closure box {code, env} (16 bytes); valor em rax
  int boxSlot = nextSlot_++;
  genCallMalloc(16); // rax = box
  emitText("movq %rax, " + slotRef(boxSlot));
  emitText("leaq " + fnLabel(fn) + "(%rip), %r10");
  emitText("movq " + slotRef(boxSlot) + ", %rax");
  emitText("movq %r10, (%rax)");
  emitText("movq " + slotRef(envSlot) + ", %r10");
  emitText("movq " + slotRef(boxSlot) + ", %rax");
  emitText("movq %r10, 8(%rax)");
  // 3. auto-referência: grava o próprio box no slot do env (ponto fixo)
  if (!l->selfName.empty()) {
    for (size_t i = 0; i < l->captures.size(); i++) {
      if (l->captures[i].first == l->selfName) {
        emitText("movq " + slotRef(boxSlot) + ", %rax");
        emitText("movq " + slotRef(envSlot) + ", %r10");
        emitText("movq %rax, " + std::to_string(i * 8) + "(%r10)");
        break;
      }
    }
  }
  emitText("movq " + slotRef(boxSlot) + ", %rax");
}

void Codegen::genHirIndirectCall(HirCall* c) {
  // v0.95: `f(args)` com f valor `func` — box {code, env} em rax;
  // env vai em rcx (1º arg oculto), args em rdx/r8/r9/pilha (tipos da assinatura).
  const Type& ft = c->funcValue->type;
  size_t nargs = c->args.size();
  int total = 1 + (int)nargs;
  int stackArgs = total > 4 ? total - 4 : 0;
  int bytes = (32 + stackArgs * 8 + 15) & ~15;
  emitText("subq $" + std::to_string(bytes) + ", %rsp");
  int boxSlot = nextSlot_++;
  genHirExpr(c->funcValue.get());
  emitText("movq %rax, " + slotRef(boxSlot));
  for (size_t i = 0; i < nargs; i++) {
    int k = (int)i + 1;
    bool fp = i < ft.genericArgs.size() && isFloatType(ft.genericArgs[i]);
    genHirExpr(c->args[i].get());
    if (fp) {
      if (k < 4) emitText("movsd %xmm0, " + std::to_string(8 * k) + "(%rsp)");
      else emitText("movsd %xmm0, " + std::to_string(32 + 8 * (k - 4)) + "(%rsp)");
    } else {
      if (k < 4) emitText("movq %rax, " + std::to_string(8 * k) + "(%rsp)");
      else emitText("movq %rax, " + std::to_string(32 + 8 * (k - 4)) + "(%rsp)");
    }
  }
  // env = box[1] → slot 0; code = box[0] → r10
  emitText("movq " + slotRef(boxSlot) + ", %rax");
  emitText("movq 8(%rax), %rax");
  emitText("movq %rax, 0(%rsp)");
  emitText("movq " + slotRef(boxSlot) + ", %r10");
  emitText("movq (%r10), %r10");
  const char* regs[] = {"%rcx", "%rdx", "%r8", "%r9"};
  emitText("movq 0(%rsp), %rcx");
  for (size_t i = 0; i < nargs; i++) {
    int k = (int)i + 1;
    if (k >= 4) continue;
    bool fp = i < ft.genericArgs.size() && isFloatType(ft.genericArgs[i]);
    if (fp) {
      emitText("movsd " + std::to_string(8 * k) + "(%rsp), %xmm" + std::to_string(k));
    } else {
      emitText("movq " + std::to_string(8 * k) + "(%rsp), " + regs[k]);
    }
  }
  emitText("call *%r10");
  emitText("addq $" + std::to_string(bytes) + ", %rsp");
}

// FFI de funcao crua (HIR): `p(args)` com p ptr/fnptr — sem box/env, ABI C.
void Codegen::genHirRawIndirectCall(HirCall* c) {
  int total = (int)c->args.size();
  int stackArgs = total > 4 ? total - 4 : 0;
  int bytes = (32 + stackArgs * 8 + 15) & ~15;
  emitText("subq $" + std::to_string(bytes) + ", %rsp");
  int fnSlot = nextSlot_++;
  genHirExpr(c->funcValue.get());
  emitText("movq %rax, " + slotRef(fnSlot));
  for (size_t i = 0; i < c->args.size(); i++) {
    bool fp = isFloatType(c->args[i]->type);
    int k = (int)i;
    genHirExpr(c->args[i].get());
    if (fp) {
      if (k < 4) emitText("movsd %xmm0, " + std::to_string(8 * k) + "(%rsp)");
      else emitText("movsd %xmm0, " + std::to_string(32 + 8 * (k - 4)) + "(%rsp)");
    } else {
      if (k < 4) emitText("movq %rax, " + std::to_string(8 * k) + "(%rsp)");
      else emitText("movq %rax, " + std::to_string(32 + 8 * (k - 4)) + "(%rsp)");
    }
  }
  const char* regs[] = {"%rcx", "%rdx", "%r8", "%r9"};
  for (size_t i = 0; i < c->args.size(); i++) {
    int k = (int)i;
    if (k >= 4) continue;
    if (isFloatType(c->args[i]->type)) {
      emitText("movsd " + std::to_string(8 * k) + "(%rsp), %xmm" + std::to_string(k));
    } else {
      emitText("movq " + std::to_string(8 * k) + "(%rsp), " + regs[k]);
    }
  }
  emitText("movq " + slotRef(fnSlot) + ", %r11");
  emitText("call *%r11");
  emitText("addq $" + std::to_string(bytes) + ", %rsp");
}

// `parallel foreach (x in coll)` com corpo HIR: mesma estratégia do codegen
// AST — partes strided/batch com task sintética por env.
void Codegen::genHirParallelForeach(HirParallelForeach* pf) {
  programParallel_ = true;
  bool isList = pf->collection->type.kind == Type::Kind::List;
  long long n = isList ? 0 : pf->collection->type.arraySize;
  int B = pf->batchSize;
  bool isBatch = B > 0;
  bool nested = curFn_ && (curFn_->isTask || curFn_->isAsync);
  if (nested) emitRuntimeCall("hphl_region_begin");
  int ns = nextSlot_++;
  int ps = nextSlot_++;
  if (isList) {
    genHirExpr(pf->collection.get());
    emitText("movq %rax, %rcx");
    emitRuntimeCall("hphl_list_len");
  } else {
    emitText("movq $" + std::to_string(n) + ", %rax");
  }
  emitText("movq %rax, " + slotRef(ns));
  if (isBatch) {
    emitText("addq $" + std::to_string(B - 1) + ", %rax");
    emitText("movq $" + std::to_string(B) + ", %rcx");
    emitText("cqto");
    emitText("idivq %rcx");
  } else {
    emitRuntimeCall("hphl_worker_count");
    emitText("movq " + slotRef(ns) + ", %rcx");
    emitText("cmpq %rcx, %rax");
    emitText("cmovg %rcx, %rax");
    emitText("testq %rax, %rax");
    std::string p1 = newLabel("pf_gt0");
    emitText("jne " + p1);
    emitText("movq $1, %rax");
    emitText(p1 + ":");
  }
  emitText("movq %rax, " + slotRef(ps));

  // corpo sintético da task (mesmo desenho do makeParallelForeachBody da AST)
  auto body = std::make_unique<HirBlock>();
  Type tInt = Type::makeInt(64);
  auto mkVar = [](const std::string& name, const Type& t) {
    auto v = std::make_unique<HirVar>();
    v->name = name;
    v->type = t;
    return v;
  };
  auto mkDecl = [](const std::string& name, const Type& t,
                   std::unique_ptr<HirExpr> init) {
    auto d = std::make_unique<HirVarDecl>();
    d->name = name;
    d->type = t;
    d->init = std::move(init);
    return d;
  };
  if (isList && !isBatch) {
    auto len = std::make_unique<HirMember>();
    len->object = mkVar("__coll", pf->collection->type);
    len->member = "Length";
    len->isListLength = true;
    len->type = tInt;
    body->stmts.push_back(mkDecl("__n", tInt, std::move(len)));
  }
  auto loop = std::make_unique<HirFor>();
  loop->init = mkDecl("__j", tInt, mkVar(isBatch ? "__start" : "__p", tInt));
  auto lt = std::make_unique<HirBinary>();
  lt->op = BinOp::Lt;
  lt->lhs = mkVar("__j", tInt);
  lt->type = Type::makeBool();
  if (isBatch) {
    auto up = std::make_unique<HirBinary>();
    up->op = BinOp::Add;
    up->lhs = mkVar("__start", tInt);
    up->rhs = mkVar("__count", tInt);
    up->type = tInt;
    lt->rhs = std::move(up);
  } else if (isList) {
    lt->rhs = mkVar("__n", tInt);
  } else {
    auto nn = std::make_unique<HirIntLit>();
    nn->value = n;
    nn->type = tInt;
    lt->rhs = std::move(nn);
  }
  loop->cond = std::move(lt);
  if (isBatch) {
    auto inc = std::make_unique<HirUnary>();
    inc->op = UnOp::PostInc;
    inc->operand = mkVar("__j", tInt);
    inc->type = tInt;
    loop->step = std::move(inc);
  } else {
    auto assign = std::make_unique<HirAssign>();
    assign->op = AssignOp::Plain;
    assign->target = mkVar("__j", tInt);
    assign->type = tInt;
    auto add = std::make_unique<HirBinary>();
    add->op = BinOp::Add;
    add->lhs = mkVar("__j", tInt);
    add->rhs = mkVar("__step", tInt);
    add->type = tInt;
    assign->value = std::move(add);
    loop->step = std::move(assign);
  }
  auto inner = std::make_unique<HirBlock>();
  auto iidx = std::make_unique<HirIndex>();
  iidx->object = mkVar("__coll", pf->collection->type);
  iidx->index = mkVar("__j", tInt);
  iidx->type = pf->itemType;
  inner->stmts.push_back(mkDecl(pf->itemName, pf->itemType, std::move(iidx)));
  for (auto& s : pf->body->stmts) inner->stmts.push_back(std::move(s));
  loop->body = std::move(inner);
  body->stmts.push_back(std::move(loop));

  std::vector<std::pair<std::string, Type>> caps;
  caps.push_back({"__coll", pf->collection->type});
  if (isBatch) {
    caps.push_back({"__start", tInt});
    caps.push_back({"__count", tInt});
  } else {
    caps.push_back({"__p", tInt});
    caps.push_back({"__step", tInt});
  }
  FunctionDecl* fn = makeHirTaskFunction(std::move(body), caps, "");

  // nome do array global (env carrega a base via label) ou do list local
  std::string collLabel;
  if (pf->collection->kind == HirExprKind::Var) {
    auto* cv = static_cast<HirVar*>(pf->collection.get());
    collLabel = !cv->label.empty() ? cv->label : ".Lg_" + cv->name;
  }

  int is_ = nextSlot_++;
  emitText("movq $0, %rax");
  emitText("movq %rax, " + slotRef(is_));
  std::string lp = newLabel("pf_sp");
  std::string lpEnd = newLabel("pf_spe");
  emitText(lp + ":");
  emitText("movq " + slotRef(is_) + ", %rax");
  emitText("cmpq " + slotRef(ps) + ", %rax");
  emitText("jge " + lpEnd);
  genCallMalloc(24);
  emitText("movq %rax, %r11");  // %r11 = env block (preservado entre clobbers de %rax)
  if (isList) {
    genHirExpr(pf->collection.get());
    emitText("movq %rax, 0(%r11)");
  } else {
    emitText("leaq " + collLabel + "(%rip), %rax");
    emitText("movq %rax, 0(%r11)");
  }
  if (isBatch) {
    emitText("movq " + slotRef(is_) + ", %rax");
    emitText("imulq $" + std::to_string(B) + ", %rax, %rax");
    emitText("movq %rax, 8(%r11)");
    emitText("movq " + slotRef(ns) + ", %rax");
    emitText("subq 8(%r11), %rax");
    std::string c1 = newLabel("pf_cnt");
    emitText("cmpq $" + std::to_string(B) + ", %rax");
    emitText("jle " + c1);
    emitText("movq $" + std::to_string(B) + ", %rax");
    emitText(c1 + ":");
    emitText("movq %rax, 16(%r11)");
  } else {
    emitText("movq " + slotRef(is_) + ", %rax");
    emitText("movq %rax, 8(%r11)");
    emitText("movq " + slotRef(ps) + ", %rax");
    emitText("movq %rax, 16(%r11)");
  }
  emitText("movq %r11, %rdx");
  emitText("leaq " + fnLabel(fn) + "(%rip), %rcx");
  emitRuntimeCall("hphl_spawn_task_ex");
  emitText("movq " + slotRef(is_) + ", %rax");
  emitText("addq $1, %rax");
  emitText("movq %rax, " + slotRef(is_));
  emitText("jmp " + lp);
  emitText(lpEnd + ":");
  emitRuntimeCall(nested ? "hphl_region_join" : "hphl_join_tasks");
}




} // namespace hphl
