// Auto-generated from codegen.cpp
#include "codegen.h"
#include <cstdio>
#include <functional>
#include "stdlib/stdbuiltins.h"
#include <cstdint>
#include <cstring>

/* M27: hphl_set_class_desc â€” called at startup to register class bitmaps. */
extern "C" int hphl_set_class_desc(int size, int nbytes, const unsigned char* bm);


namespace hphl {
void Codegen::generateFunctions() {
  if (hasHir()) {
    generateFunctionsFromHir();
  } else {
    generateFunctionsFromAst();
  }
  genPendingTasks();
}

void Codegen::genFunction(FunctionDecl* fn) {
  if (!fn->body) return; // assinatura de interface (sem corpo)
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

  // ---- 1) gera o corpo em buffer temporÃ¡rio (para conhecer o frame) ----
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
      // this chega em rcx
      emitText("movq %rcx, " + slotRef(thisSlot));
    }
  }
  // funÃ§Ã£o sintÃ©tica de tarefa (`spawn`/`parallel`) ou `async`: recebe
  // (env, res) em rcx/rdx. O env contÃ©m, na ordem das capturas (ou dos
  // parÃ¢metros, em async), os valores copiados no site do spawn; viram
  // locais prÃ³prios da tarefa (independentes do caller).
  taskEnvSlot_ = -1;
  taskResSlot_ = -1;
  if (fn->isTask || fn->isAsync) {
    taskEnvSlot_ = nextSlot_++;
    emitText("movq %rcx, " + slotRef(taskEnvSlot_));
    taskResSlot_ = nextSlot_++;
    emitText("movq %rdx, " + slotRef(taskResSlot_));
  }
  for (size_t i = 0; i < fn->params.size(); i++) {
    Local l;
    l.type = fn->params[i]->type;
    // A9 (async array): param array = ponteiro da base (ver genFunctionHir)
    if (l.type.kind == Type::Kind::Array) l.policy = StoragePolicy::Heap;
    l.slot = nextSlot_++;
    bool isStructIn = fn->params[i]->byIn && isStructType(fn->params[i]->type);
    l.byRef = fn->params[i]->isByRef() && !isStructIn;
    if (!l.byRef) tryAllocReg(l.slot, l.type, StoragePolicy::Stack, false); // C1: regalloc ON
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
    int k = (int)i + (thisSlot >= 0 ? 1 : 0); // posiÃ§Ã£o ABI (this = posiÃ§Ã£o 0)
    if (l.byRef) {
      // ref/out/in: o valor recebido Ã© o ENDEREÃ‡O da variÃ¡vel do caller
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
      // stack args: arg k (k>=4) em [rbp + 48 + 8*(k-4)]
      if (isFloatType(l.type)) {
        emitText("movsd " + std::to_string(48 + 8 * (k - 4)) + "(%rbp), %xmm0");
        emitText("movsd %xmm0, " + slotRef(l.slot));
      } else {
        emitText("movq " + std::to_string(48 + 8 * (k - 4)) + "(%rbp), %rax");
        emitText("movq %rax, " + slotRef(l.slot));
      }
    }
  }

  // M28 32.1: TCO body label (AST path) â€” apÃ³s salvar parÃ¢metros (que NÃƒO
  // devem executar na re-entrada via jmp .L_body). Ver TCO.txt Â§5, Â§21.
  emitText(".L_" + fnLabel(fn) + "_body:");

  // funÃ§Ã£o sintÃ©tica de tarefa: as capturas viram locais do prÃ³logo (o env
  // guarda os valores copiados no site do spawn â€” para async, os parÃ¢metros
  // jÃ¡ foram materializados acima, e nÃ£o hÃ¡ taskCaptures)
  if (fn->isTask) {
    for (auto& cap : fn->taskCaptures) {
      Local l;
      l.type = cap.second;
      l.slot = nextSlot_++;
      // captura de ARRAY (usada pelo `parallel foreach`): o env guarda a BASE
      // do array (ponteiro), nÃ£o o blob â€” polÃ­tica de ponteiro faz a carga da
      // base usar o valor do slot (emitArrayBaseLoad)
      if (cap.second.kind == Type::Kind::Array)
        l.policy = StoragePolicy::Heap;
      scopes_.back()[cap.first] = l;
      emitText("movq " + slotRef(taskEnvSlot_) + ", %rax");
      emitText("movq " + std::to_string(8 * ((size_t)(&cap - fn->taskCaptures.data()))) +
                   "(%rax), %r10");
      emitText("movq %r10, " + slotRef(l.slot));
    }
  }

  if (fn->body) {
    scopes_.emplace_back();
    genBlock(fn->body.get());
    scopes_.pop_back();
  }
  scopes_.pop_back();

  // programa com spawn/parallel: antes de sair de Main, aguarda as threads
  if (fn->isEntryPoint && programParallel_)
    emitRuntimeCall("hphl_join_tasks");

  std::string body = text_.str();
  text_.swap(bodyBuf); // restaura buffer principal

  // ---- 2) prÃ³logo com frame final ----
  int frame = ((nextSlot_ * 8) + 8 + 15) & ~15;  // reduce +32 -> +8
  // M14.4: alinhamento â€” nÂº Ã­mpar de pushes deixa rspâ‰¡8 (mod 16) nas calls
  {
    std::vector<std::string> seen;
    for (auto &kv : regForSlot_)
      if (std::find(seen.begin(), seen.end(), kv.second) == seen.end())
        seen.push_back(kv.second);
    if (seen.size() % 2 == 1) frame += 8;
  }
  emitText("\n# ===== funÃ§Ã£o " + fn->name + " =====");
  emitText(".globl " + label);
  if (entry) emitText(".globl main");
  emitText(label + ":");
  emitText("pushq %rbp");
  emitText("movq %rsp, %rbp");
  if (frame > 0) emitText("subq $" + std::to_string(frame) + ", %rsp");
  emitStackProbe(frame);
  /* M27: init runtime args for args() builtin */
  if (entry) {
    // O CRT entrega argc/argv em rcx/rdx (ABI Windows x64) para main().
    // 24(%rbp)/32(%rbp) sao os argumentos de PILHA do quinto em diante
    // (16(%rbp) e' o return address), nao argc/argv.
    emitText("movl %ecx, %ecx");
    emitRuntimeCall("hphl_init_args");
    emitText("movq .Lfn_symbol_count(%rip), %rcx");
    emitText("leaq .Lfn_symbol_entries(%rip), %rdx");
    emitText("leaq .Lfn_sym_lang(%rip), %r8");
    emitRuntimeCall("hphl_register_fn_symbols");
  }
  // COMPAT-2 (Sprint 4): verifica ABI do runtime. Aborta se mismatch.
  // %rax = hphl_runtime_abi_version(); cmp %rax, $HPHL_RUNTIME_ABI_VERSION; je ok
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
  // Inicializadores de global que exigem RUNTIME.
  //
  // O genGlobal só sabe emitir literal constante no .data; qualquer outra
  // coisa caía no `default: .quad 0` e o inicializador nunca rodava.
  // `public K gk = new K();` deixava gk nulo (NullReferenceError ao
  // ler, honesto mas errado) e `public list<int> gl;` deixava gl nulo
  // (ACCESS VIOLATION no primeiro Length, porque o global é um ponteiro
  // para HphlList e não havia init). Aqui ambos são materializados antes
  // do Main.
  if (entry) {
    // Roots ANTES da init: registrar o slot e registrar o valor sao coisas
    // diferentes, e so o slot precisa existir antes. Se a init alocar (e
    // `new` aloca), o GC durante a init ja precisa enxergar o global.
    emitGlobalRefRoots();
    emitGlobalInitRuntime();
    // M32: main global e list/map de init no caminho AST tambem.
    for (auto* g : sem_.globals()) {
      if (g->storage == StoragePolicy::ThreadLocal) continue;
      if (g->type.kind == Type::Kind::Array) continue;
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
  }
  }
  // M17 Fase 1: registra heapSlots como roots para GC tracing
  // M29 FIX: batch via hphl_gc_register_slots (endereços via %rbp+off).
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
      std::string offLbl = ".LgcOffs_" + label;
      // Root registration is a call emitted before the buffered body stores
      // incoming parameters. Preserve every Win64 argument register first.
      emitText("subq $64, %rsp");
      emitText("movq %rcx, 0(%rsp)");
      emitText("movq %rdx, 8(%rsp)");
      emitText("movq %r8, 16(%rsp)");
      emitText("movq %r9, 24(%rsp)");
      emitText("movsd %xmm0, 32(%rsp)");
      emitText("movsd %xmm1, 40(%rsp)");
      emitText("movsd %xmm2, 48(%rsp)");
      emitText("movsd %xmm3, 56(%rsp)");
      emitData(offLbl + ":");
      for (int s : slots) {
        std::string r = slotRef(s);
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
      // Fase 3 (x64+GC): os slots registrados acima ainda contêm lixo de
      // pilha — o corpo só os inicializa depois. Um minor GC disparado por
      // qualquer chamada antes da primeira atribuição varreria esses valores
      // como roots (crash em binary-trees depth>=12). Zera todos aqui; os
      // parâmetros/stores do corpo vêm em seguida. Fica ANTES do label TCO
      // (re-entrada tail-call pula este bloco com slots já vivos).
      for (int s : slots) {
        emitText("movq $0, " + slotRef(s));
      }
    }
  }
  // M13.3: salva callee-saved alocados (apÃ³s subq para nÃ£o deslocar slots)
  {
    std::vector<std::string> pushed;
    for (auto &kv : regForSlot_) {
      if (std::find(pushed.begin(), pushed.end(), kv.second) == pushed.end())
        pushed.push_back(kv.second);
    }
    for (auto &r : pushed) emitText("pushq " + r);
  }
  // M28 32.1: TCO body label (apÃ³s prologo, add_roots, push callee-saved).
  // Self-tail-calls re-entram aqui via `jmp .L_<fn>_body`, reusando o
  // frame atual sem re-executar add_roots nem push. Spec: TCO.txt Â§5, Â§21.
  // O label jÃ¡ foi emitido antes dos add_roots (perto dos parÃ¢metros).
  // slots de list (inclui o `..resto` dos patterns) comeÃ§am NULL: o epÃ­logo sÃ³
  // libera quando um objeto foi realmente criado (arms podem nÃ£o casar)
  for (int s : listSlots_) emitText("movq $0, " + slotRef(s));
  if (arenaHandleSlot_ >= 0) emitText("movq $0, " + slotRef(arenaHandleSlot_));
  if (debug_) emitDebugPrologue();

  // ---- 3) corpo ----
  if (fn->isEntryPoint && tlsSizeBytes_ > 0) {
    // runtime: bloco threadlocal de N bytes por thread (antes de qualquer
    // acesso — tarefas só rodam após o início de Main)
    emitText("movl $" + std::to_string(tlsSizeBytes_) + ", %ecx");
    emitRuntimeCall("hphl_tls_setup");
  }
  // M_RV1 A5: inicializa globais list/map no Main (aloca via runtime e
  // armazena o ponteiro no label .Lg_NAME em .data). Como `hphl_list_new`
  // e `hphl_map_new` alocam heap, isso garante que o global aponta para
  // um objeto válido antes de qualquer leitura.
  if (fn->isEntryPoint) {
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
    // M31: globals string (escalar + arrays) como roots permanentes do GC.
    emitGlobalStringRoots();
  }
  text_ << body;

  // ---- 4) retorno ----
  emitText("jmp .Lret_" + label);
  emitText(".Lret_" + label + ":");
  if (debug_) emitDebugEpilogue();
  // M10.2: liberaÃ§Ã£o por polÃ­tica (arena Ã© liberada em bloco no fim)
  // M17 Fase 1: remove roots antes de liberar (M29 FIX: batch via offsets)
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
    // slots de `..resto` podem nÃ£o ter sido criados (padrÃ£o nÃ'o casou): NULL skip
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
  // M13.3: restaura callee-saved (UMA vez â€” bloco duplicado corrompia
  // rbx/r12-r15 do chamador com lixo e desalinhava a pilha)
  {
    std::vector<std::string> pushed;
    for (auto &kv : regForSlot_) {
      if (std::find(pushed.begin(), pushed.end(), kv.second) == pushed.end())
        pushed.push_back(kv.second);
    }
    for (auto it = pushed.rbegin(); it != pushed.rend(); ++it) emitText("popq " + *it);
  }
  if (entry) emitText("xorl %eax, %eax"); // main retorna 0
  emitText("leave");
  // M_RV1 A5: libera globais list/map no epílogo do Main (lê do label .Lg_NAME)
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
  // M19 1.4 trigger condicional: só em Main chama GC
  if (fn->isEntryPoint) {
    emitRuntimeCall("hphl_gc");
  }
  // M31: Main sempre retorna 0 (ver paridade em expr_hir.cpp).
  if (fn->isEntryPoint) emitText("xorl %eax, %eax");
  emitText("ret");
  emitText(".globl " + endLabel);
  emitText(endLabel + ":");

  curFn_ = nullptr;
  if (debug_) dbgEndFunction();
}

// Marca como "escapada" uma list local cujo handle é entregue a outro
// dono: atribuída a campo de objeto, guardada em container, ou devolvida.
// O epilogo pula hphl_list_free nesses slots (ver escapedListSlots_).
void Codegen::markListEscapeHir(const HirExpr* e) {
  if (!e) return;
  if (e->kind == HirExprKind::Var) {
    const HirVar* v = static_cast<const HirVar*>(e);
    if (v->type.kind != Type::Kind::List) return;
    Local* l = findLocal(v->name);
    if (l && std::find(escapedListSlots_.begin(), escapedListSlots_.end(),
                       l->slot) == escapedListSlots_.end())
      escapedListSlots_.push_back(l->slot);
  }
}

// Uma lista local só é DONA do handle quando nasce de `new list<T>()` (ou
// sem init, que o codegen cria com hphl_list_new). Qualquer outro
// inicializador empresta o handle de outro dono (campo, índice, retorno de
// chamada, variável transferida) — liberar no epílogo deixa o dono dangling.
bool Codegen::isFreshListInitHir(const HirExpr* e) const {
  if (!e) return true; // sem init: hphl_list_new
  if (e->kind == HirExprKind::ArrayLit && e->type.kind == Type::Kind::List) return true;
  if (e->kind != HirExprKind::New) return false;
  return static_cast<const HirNew*>(e)->isList;
}

bool Codegen::isFreshListInitAst(const Expr* e) const {
  if (!e) return true; // sem init: hphl_list_new
  if (e->kind == ExprKind::ArrayLit && e->exprType.kind == Type::Kind::List) return true;
  if (e->kind != ExprKind::New) return false;
  return static_cast<const NewExpr*>(e)->isList;
}

bool Codegen::listSlotOwned(int slot) const {
  return std::find(listSlots_.begin(), listSlots_.end(), slot) !=
         listSlots_.end();
}

void Codegen::markListSlotOwned(int slot) {
  if (!listSlotOwned(slot)) listSlots_.push_back(slot);
  auto it = std::find(escapedListSlots_.begin(), escapedListSlots_.end(), slot);
  if (it != escapedListSlots_.end()) escapedListSlots_.erase(it);
}

void Codegen::markListSlotBorrowed(int slot) {
  releaseEscapeSlot(slot); // remove de listSlots_/heapSlots_
  if (std::find(escapedListSlots_.begin(), escapedListSlots_.end(), slot) ==
      escapedListSlots_.end())
    escapedListSlots_.push_back(slot);
}

void Codegen::markListEscape(const Expr* e) {
  if (!e) return;
  if (e->kind == ExprKind::Ident) {
    const auto* id = static_cast<const IdentExpr*>(e);
    if (id->exprType.kind != Type::Kind::List) return;
    Local* l = findLocal(id->name);
    if (l && std::find(escapedListSlots_.begin(), escapedListSlots_.end(),
                       l->slot) == escapedListSlots_.end())
      escapedListSlots_.push_back(l->slot);
    return;
  }
  if (e->kind == ExprKind::Ternary) {
    const auto* t = static_cast<const TernaryExpr*>(e);
    markListEscape(t->thenExpr.get());
    markListEscape(t->elseExpr.get());
  }
}

// M32: um tipo pode conter referencia a memoria de heap?
//
// Se sim, o global tem de ser root do GC. Antes so `string` e array de
// string eram roots (emitGlobalStringRoots), o que significava que um
// global de classe, list, map, tuple ou struct NAO era rastreado: o GC
// podia coletar o objeto e o global virava dangling. Isso era inofensivo
// enquanto global so podia ser constante de link-time, mas a passagem de
// init de runtime (emitGlobalInitRuntime) permite `public K gk = new K();`,
// que precisa deste tratamento ou quebra no primeiro GC.
bool Codegen::typeMayHoldRef(const Type& t, int depth) const {
  if (depth > 8) return true; // ciclo: assumir que referencia
  switch (t.kind) {
  case Type::Kind::String:
    return true;
  case Type::Kind::Class: {
    if (depth > 0) return true; // campo struct/classe dentro de container e' ponteiro GC no heap
    auto it = sem_.classes().find(t.name);
    if (it != sem_.classes().end() && it->second.decl && it->second.decl->isStruct) {
      if (it->second.decl->isLayoutC) return false;
      for (const auto& f : it->second.fields) {
        if (typeMayHoldRef(f.second.first, depth + 1)) return true;
      }
      return false;
    }
    return true;
  }
  case Type::Kind::List:
  case Type::Kind::Map:
  case Type::Kind::Channel:
  case Type::Kind::Task:
  case Type::Kind::Func:
    return true;
  case Type::Kind::Tensor:
  case Type::Kind::Array:
    return t.elem && typeMayHoldRef(*t.elem, depth + 1);
  case Type::Kind::Tuple:
    for (const auto& el : t.tupleElems)
      if (typeMayHoldRef(el, depth + 1)) return true;
    return false;
  case Type::Kind::Option:
  case Type::Kind::Result:
    return t.elem && typeMayHoldRef(*t.elem, depth + 1);
  case Type::Kind::Enum:
    // v2: enum rico guarda uma célula no heap; o simples é escalar.
    return sem_.isRichEnum(t.name);
  default:
    return false; // Int/UInt/Float/Bool/Char/Void/Ptr/escalares
  }
}

// M32: o inicializador resolve em tempo de link?
//
// Espelha EXATAMENTE os casos que genGlobal sabe emitir no .data. Se
// eu tratar como constante algo que genGlobal nao emite, o .data fica
// errado; se eu tratar como runtime algo que genGlobal ja emitiu, o
// valor estatico e sobrescrito sem necessidade (inofensivo, por isso o
// default e conservador e nao o inverso).
bool Codegen::isConstGlobalInit(const Expr* e) const {
  if (!e) return true;
  switch (e->kind) {
  case ExprKind::IntLit:
  case ExprKind::CharLit:
  case ExprKind::BoolLit:
  case ExprKind::FloatLit:
  case ExprKind::StringLit:
  case ExprKind::ArrayLit:
    return true;
  case ExprKind::Member: {
    auto* me = static_cast<const MemberExpr*>(e);
    return me->isEnumConst || me->isArrayLength;
  }
  case ExprKind::Unary: {
    auto* ue = static_cast<const UnaryExpr*>(e);
    return (ue->op == UnOp::Neg || ue->op == UnOp::BitNot) &&
           ue->operand->kind == ExprKind::IntLit;
  }
  case ExprKind::Comptime: {
    auto* ce = static_cast<const ComptimeExpr*>(e);
    return ce->isEvaluated;
  }
  default:
    return false;
  }
}

// M32: bloco de struct global, com campos struct aninhados materializados.
//
// `emitStructBlock` no genGlobal resolvia o caso de UM nivel: o global
// apontava para um `.zero <size>` estatico. Mas se o struct tem um campo
// que e outro struct, esse `.zero` deixava o ponteiro aninhado NULO, e
// `gq.inner.x = 1.0` desreferenciava NULL — o mesmo segfault cru do
// nivel externo, agora um nivel abaixo.
//
// Aqui eu emito o bloco campo a campo, respeitando o offset exato de cada
// campo, e para cada campo struct emisso o bloco filho com um `.quad`
// apontando para ele. Recursao resolve qualquer profundidade sem custo em
// runtime. Gap entre campos e preenchido com `.zero`.
void Codegen::emitStructBlock(const std::string& blkLbl, const std::string& typeName,
                              int depth, std::string& out) {
  auto it = sem_.classes().find(typeName);
  if (it == sem_.classes().end()) {
    out += blkLbl + ": .zero " + std::to_string(classSize(typeName)) + "\n";
    return;
  }
  const ClassInfo& ci = it->second;

  // Campos da base primeiro (offset menor), depois os proprios, por offset.
  // Guardamos (offset, tipo, nome) porque o nome e preciso para dar um label
  // unico ao bloco filho.
  struct Fld { int off; const Type* type; std::string name; };
  std::vector<Fld> fields;
  std::string base = ci.base;
  std::vector<std::string> baseChain;
  while (!base.empty()) {
    auto bit = sem_.classes().find(base);
    if (bit == sem_.classes().end()) break;
    baseChain.push_back(base);
    base = bit->second.base;
  }
  auto addFields = [&](const ClassInfo& c) {
    for (const auto& [fname, fmeta] : c.fields)
      fields.push_back({fmeta.second, &fmeta.first, fname});
  };
  for (auto rit = baseChain.rbegin(); rit != baseChain.rend(); ++rit)
    addFields(sem_.classes().at(*rit));
  addFields(ci);
  std::stable_sort(fields.begin(), fields.end(),
                   [](const Fld& a, const Fld& b) { return a.off < b.off; });

  // Campos duplicados: a base e a derivada podem declarar o MESMO nome. O
  // `checkNew`/layout da linguagem trata a redeclaracao como layout do
  // derivado, mas `classes_` mantem a tabela da base tambem, e sem esta
  // deduplicacao o mesmo campo era emitido duas vezes — o codigo gerava
  // `.quad` a mais do que o tamanho do bloco, e o layout do codegen
  // deixava de bater com `classSize`. Deduplica por offset, mantendo o
  // ultimo (derivado tem precedencia sobre a base, como no layout).
  fields.erase(std::unique(fields.begin(), fields.end(),
                           [](const Fld& a, const Fld& b) { return a.off == b.off; }),
               fields.end());
  // `std::unique` remove o PRIMEIRO de cada par duplicado, e como
  // `addFields` percorre base-depois-derivada, quem sobra e a entrada da
  // classe derivada — que e a que manda no layout. A ordem esta estavel
  // por causa do stable_sort, entao isso e deterministico.

  int size = ci.size;
  int cur = 0;
  // O bloco pai precisa sair CONTIGUO. Se eu emitisse o bloco filho na
  // hora (emitStructBlock recursivo), os bytes do filho seriam
  // intercalados no meio dos campos do pai e o layout do codegen deixaria
  // de bater com `classSize` — o pai ficaria maior que o espaco reservado,
  // e um campo posterior acabaria lido do offset errado. Foi exatamente o
  // que aconteceu na primeira tentativa: `inner` aparecia no offset 24 em
  // vez de 8, e o acesso crashava.
  //
  // Entao: pai no buffer local (so ponteiros de 8 bytes, sempre), filhos
  // num buffer separado, e no fim parent + filhos. Os blocos ficam
  // sequenciais no .data em vez de aninhados, o que nao importa: so o
  // ponteiro importa.
  // `data_` e um std::ostringstream membro. Nao da para trocar o rdbuf dele
  // de forma utilizavel (exigiria mutable e um stream de entrada), entao em
  // vez de redirecionar eu escrevo direto em strings e concateno no fim —
  // `emitData` aqui e uma concatexacao simples.
  std::string parentAsm, childAsm;
  for (const Fld& f : fields) {
    if (f.off < cur) continue; // campo sobreposto: ignora
    if (f.off > cur) {
      parentAsm += "  .zero " + std::to_string(f.off - cur) + "\n";
      cur = f.off;
    }
    if (isStructType(*f.type) && depth < 16) {
      // filho: capturado no buffer separado, aqui so o ponteiro
      emitStructBlock(blkLbl + "_" + f.name, f.type->name, depth + 1, childAsm);
      parentAsm += "  .quad " + blkLbl + "_" + f.name + "\n";
    } else {
      parentAsm += "  .quad 0\n";
    }
    cur += 8;
  }
  // O campo struct aninhado e um PONTEIRO de 8 bytes; o bloco filho ocupa o
  // proprio espaco em `childAsm`. Por isso `cur` anda sempre 8, e o resto do
  // tamanho do struct e padding.
  if (cur < size) parentAsm += "  .zero " + std::to_string(size - cur) + "\n";
  out += blkLbl + ":\n";
  out += parentAsm;
  out += childAsm;
}

// M32: inicializadores de global que exigem RUNTIME.
//
// O genGlobal resolve constantes de link-time no .data. Tudo que nao e
// constante caia em `default: .quad 0` e o inicializador NUNCA rodava —
// sem aviso, sem erro de compilacao. Dois casos:
//
//   public K gk = new K();   -> gk nulo; NullReferenceError ao ler
//   public list<int> gl;     -> gl nulo; o global e um ponteiro para
//                                HphlList, entao `gl.Length` desreferencia
//                                NULL e o processo morre com ACCESS
//                                VIOLATION, sem nem passar pelo check
//                                de nulo que a leitura de classe tem.
//
// Emite aqui, no prologue do Main, a avaliacao de cada inicializador que
// precisa de runtime. E o mesmo ponto onde classInitText_ ja roda, entao
// construtor de classe e init de global veem na ordem certa: as classes
// precisam dos descritores registrados antes de `new K()`.
//
// Globais list/map sem inicializador sao materializados no chamador
// (o loop ao lado deste), pelo mesmo motivo: `.quad 0` deixaria o ponteiro
// nulo e `gl.Length` desreferenciaria NULL.
void Codegen::emitGlobalInitRuntime() {
  for (auto* g : sem_.globals()) {
    if (g->storage == StoragePolicy::ThreadLocal) continue;
    if (g->type.kind == Type::Kind::Array) continue; // .zero no .data
    if (!g->init) continue;                          // list/map no chamador
    if (isConstGlobalInit(g->init.get())) continue;  // ja esta no .data
    genExpr(g->init.get());
    std::string lbl = ".Lg_" + g->name;
    if (isFloatType(g->type))
      emitText("movsd %xmm0, " + lbl + "(%rip)");
    else
      emitText("movq %rax, " + lbl + "(%rip)");
  }
}

// M32: roots do GC para todo global que pode conter referencia.
//
// emitGlobalStringRoots (M31) so cobria `string` e array de string.
// Qualquer outro global com referencia — classe, list, map, tuple, struct —
// nao era rastreado, e o GC podia coletar o objeto deixando o global
// dangling. Era inofensivo enquanto global so aceitasse constante de
// link-time, mas a passagem de init de runtime permite `new K()` como
// global, e ai isso passa a ser um UAF.
//
// hphl_gc_add_roots_batch recebe ENDERECOS absolutos, entao a tabela e
// Montada com `leaq` de cada label — uma unica chamada, como o M31 ja
// fazia.
void Codegen::emitGlobalRefRoots() {
  struct Item { std::string lbl; int count; };
  std::vector<Item> items;
  for (auto* g : sem_.globals()) {
    if (g->storage == StoragePolicy::ThreadLocal) continue;
    std::string lbl = ".Lg_" + g->name;
    if (!typeMayHoldRef(g->type)) continue;
    if (g->type.kind == Type::Kind::Array && g->type.elem &&
        g->type.arraySize > 0 && g->type.arraySize <= 1000000) {
      // array inline: um root por elemento
      items.push_back({lbl, g->type.arraySize});
    } else {
      items.push_back({lbl, 1});
    }
  }
  if (items.empty()) return;
  int total = 0;
  for (auto& it : items) total += it.count;
  std::string tbl = ".LgcRefRoots_" + std::to_string(labelCounter_++);
  emitData(tbl + ":");
  for (auto& it : items)
    for (int i = 0; i < it.count; i++)
      emitData("  .quad " + it.lbl + "+" + std::to_string(8 * i));
  emitText("leaq " + tbl + "(%rip), %rcx");
  emitText("movq $" + std::to_string(total) + ", %rdx");
  emitRuntimeCall("hphl_gc_add_roots_batch");
}

void Codegen::genGlobal(VarDecl* v) {

  std::string lbl = ".Lg_" + v->name;
  if (v->storage == StoragePolicy::ThreadLocal) return;
  emitData(".globl " + lbl); // sem slot em .data
  // M20-A 4.4: registrar global no debug metadata
  if (debug_) dbgAddGlobal(v->name, v->type, lbl);
  if (!v->init) {
    if (v->type.kind == Type::Kind::Array || v->type.kind == Type::Kind::Tensor) {
      emitData(lbl + ": .zero " + std::to_string(typeSize(v->type)));
    } else if (isStructType(v->type)) {
      // Struct é representada por POINTER para um bloco. Sem init, o
      // `.quad 0` deixava o global nulo e `g.a = 1.0` desreferenciava
      // NULL — segfault cru, sem nem o NullReferenceError, porque a
      // escrita em campo não passa pelo check de nulo que a leitura tem.
      // Materializa o bloco em .data (endereço resolvido na linkagem, sem
      // init em runtime) e o global aponta para ele.
      std::string blk = lbl + "_blk";
      std::string blkAsm;
      emitStructBlock(blk, v->type.name, 0, blkAsm);
      emitData(blkAsm);
      emitData(lbl + ": .quad " + blk);
    } else {
      emitData(lbl + ": .quad 0");
    }
    return;
  }
  if (v->init->kind == ExprKind::ArrayLit) {
    std::vector<std::string> vals;
    collectArrayValues(v->init.get(), vals);
    std::string line = lbl + ": .quad";
    for (auto& val : vals) line += " " + val + ",";
    line.pop_back();
    emitData(line);
    return;
  }
  switch (v->init->kind) {
    case ExprKind::IntLit:
      emitData(lbl + ": .quad " + std::to_string(static_cast<IntLitExpr*>(v->init.get())->value));
      break;
    case ExprKind::CharLit:
      emitData(lbl + ": .quad " + std::to_string(static_cast<CharLitExpr*>(v->init.get())->value));
      break;
    case ExprKind::BoolLit:
      emitData(lbl + ": .quad " +
               std::string(static_cast<BoolLitExpr*>(v->init.get())->value ? "1" : "0"));
      break;
    case ExprKind::FloatLit: {
      double vd = static_cast<FloatLitExpr*>(v->init.get())->value;
      uint64_t bits;
      std::memcpy(&bits, &vd, 8);
      emitData(lbl + ": .quad " + std::to_string((long long)bits));
      break;
    }
    case ExprKind::StringLit: {
      std::string strLbl = internString(static_cast<StringLitExpr*>(v->init.get())->value);
      emitData(lbl + ": .quad " + strLbl);
      break;
    }
    case ExprKind::Member: {
      auto me = static_cast<MemberExpr*>(v->init.get());
      // enum const (Estado.Pausado) e arr.Length: valor constante resolvido
      if (me->isEnumConst || me->isArrayLength)
        emitData(lbl + ": .quad " + std::to_string(me->enumValue));
      else
        emitData(lbl + ": .quad 0");
      break;
    }
    case ExprKind::Unary: {
      auto ue = static_cast<UnaryExpr*>(v->init.get());
      if (ue->op == UnOp::Neg && ue->operand->kind == ExprKind::IntLit) {
        emitData(lbl + ": .quad " + std::to_string(-static_cast<IntLitExpr*>(ue->operand.get())->value));
      } else if (ue->op == UnOp::BitNot && ue->operand->kind == ExprKind::IntLit) {
        emitData(lbl + ": .quad " + std::to_string(~static_cast<IntLitExpr*>(ue->operand.get())->value));
      } else {
        emitData(lbl + ": .quad 0");
      }
      break;
    }
    case ExprKind::Comptime: {
      auto ce = static_cast<ComptimeExpr*>(v->init.get());
      if (ce->isEvaluated) {
        if (ce->expr && ce->expr->kind == ExprKind::ArrayLit) {
          std::vector<std::string> vals;
          collectArrayValues(ce->expr.get(), vals);
          std::string line = lbl + ": .quad";
          for (auto& val : vals) line += " " + val + ",";
          line.pop_back();
          emitData(line);
        } else if (ce->exprType.kind == Type::Kind::Float) {
          double vd = ce->floatVal;
          uint64_t bits;
          std::memcpy(&bits, &vd, 8);
          emitData(lbl + ": .quad " + std::to_string((long long)bits));
        } else if (ce->exprType.kind == Type::Kind::String) {
          std::string strLbl = internString(ce->strVal);
          emitData(lbl + ": .quad " + strLbl);
        } else {
          emitData(lbl + ": .quad " + std::to_string(ce->intVal));
        }
      } else {
        emitData(lbl + ": .quad 0");
      }
      break;
    }
    default:
      emitData(lbl + ": .quad 0");
      break;
  }
}




} // namespace hphl