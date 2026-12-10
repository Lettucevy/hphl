#pragma once
#include "ast/ast.h"
#include "semantic/semantic.h"
#include "hir/hir.h"
#include "stdlib/stdbuiltins.h"
#include <map>
#include <memory>
#include <set>
#include <unordered_set>
#include <sstream>
#include <string>
#include <vector>

namespace hphl {

// Gera assembly x64 (sintaxe AT&T, GNU as) usando a Windows x64 ABI:
//   inteiros/ponteiros: rcx, rdx, r8, r9 (4 registradores)
//   floats:             xmm0..xmm3
//   retorno:            rax (inteiro) / xmm0 (float)
//   stack args:         [rbp + 16 + 8*(k-4)] para argumento k >= 4
//   alinhamento:        rsp Γëí 0 (mod 16) no ponto de chamada
class Codegen {
public:
  Codegen(Semantic& sem, const std::string& filename, bool debug = false);

  // gera o assembly completo
  std::string generate();

  // Verifica se o programa tem HIR dispon├¡vel
  bool hasHir() const;

  // Liga/desliga as verificações de ponteiro nulo. Ligado por --null-checks
  // ou automaticamente em -O0.
  void setNullChecks(bool v) { nullChecks_ = v; }
  bool getNullChecks() const { return nullChecks_; }

  // Compilacao incremental / modular
  void setTargetFile(const std::string& path) { targetFile_ = path; }
  const std::string& getTargetFile() const { return targetFile_; }
  void setEntryOnly(bool v) { entryOnly_ = v; }
  bool getEntryOnly() const { return entryOnly_; }

  // Idioma de runtime / crash reporting
  void setLanguage(const std::string& lang) {
    if (lang == "pt" || lang == "ptbr" || lang == "pt_BR") language_ = "pt";
    else if (lang == "es" || lang == "es_ES") language_ = "es";
    else language_ = "en";
  }
  const std::string& getLanguage() const { return language_; }

private:
  Semantic& sem_;
  std::string filename_;
  std::string targetFile_;
  bool entryOnly_ = false;

  struct Local {
    Type type;
    StoragePolicy policy = StoragePolicy::Stack;
    int slot = -1;
    bool isGlobal = false;
    std::string globalLabel;
    int tlsOffset = -1; // global `threadlocal`: offset no bloco por thread (8*i)
    bool byRef = false; // par├ómetro ref/out/in: o slot guarda o endere├ºo
    bool isParam = false; // parâmetro da função (pertence ao caller na entrada)
    bool atomic = false; // declaração `atomic`: escrita via lock xchg/xadd
    MemoryOrder memoryOrder = MemoryOrder::SeqCst;
  };

  std::vector<std::map<std::string, Local>> scopes_;
  std::vector<std::vector<Stmt*>> astDeferScopes_;
  std::map<FunctionDecl*, std::string> fnLabels_;
  std::map<std::string, std::string> stringPool_;
  std::map<std::string, std::string> byteStringPool_;
  std::map<std::string, int> tlsOffsets_; // global threadlocal → offset (8*i)
  int tlsSizeBytes_ = 0;         // bloco por thread (globais threadlocal, 8*i)
  int stringCounter_ = 0;
  int byteStringCounter_ = 0;
  int labelCounter_ = 0;
  int nextSlot_ = 0;
  struct HeapSlotInfo {
    int slot;
    StoragePolicy policy = StoragePolicy::Heap;
    long long size = 0; // pool: classe de tamanho no free
    std::string typeName; // M20.1.3 4.3: nome do tipo se for classe (para destrutor)
  };
  std::vector<HeapSlotInfo> heapSlots_; // slots a liberar no retorno da fun├º├úo
  int arenaHandleSlot_ = -1;   // M10.2: handle da arena da fun├º├úo (bump alloc)
  std::vector<int> listSlots_; // slots de list a liberar (hphl_list_free)
  // Slots de list local que ESCAPAM da função (viram campo de objeto, entram
  // em outro container, ou são retornados). O epílogo NÃO pode dar
  // hphl_list_free neles: o ponteiro continua vivo em outro lugar e o free
  // deixaria dangling. Sem esta lista, `list<int> fresh = new list<int>();
  // b.nums = fresh;` freedava `fresh` no retorno de quem preencheu, e o
  // campo da classe passava a apontar para memória liberada — use-after-free
  // que dava ACCESS VIOLATION em qualquer alocação seguinte. O irgen já
  // tinha escapeLocal/isEscaped para isto; o x64 não tinha.
  std::vector<int> escapedListSlots_;
  void markListEscapeHir(const HirExpr* e);
  void markListEscape(const Expr* e);
  // Ownership de `list<T>` local. Só uma alocação fresca (`new list<T>()`)
  // ou uma declaração sem init é DONA do handle e entra em listSlots_ para
  // o epílogo liberar. Init de campo/índice/chamada é EMPRÉSTIMO (o dono é
  // o objeto/container/função) e não pode ser liberado aqui. `list b = a;`
  // transfere a posse de `a` para `b` (a análise semântica rejeita usar `a`
  // depois). Atribuição segue a mesma regra, inclusive quando o destino
  // deixa de ser dono (RHS emprestado) ou volta a ser (RHS fresco).
  bool isFreshListInitHir(const HirExpr* e) const;
  bool isFreshListInitAst(const Expr* e) const;
  bool listSlotOwned(int slot) const;
  void markListSlotOwned(int slot);
  void markListSlotBorrowed(int slot);
  std::vector<int> mapSlots_;  // slots de map a liberar (hphl_map_free)
  std::vector<int> setSlots_;  // v2 LANG-V2-005: slots de set a liberar (hphl_set_free)
  // M28 28.1: slots que guardam refer├¬ncias GC-managed (class/list/map/tuple
  // locals). O GC precisa desses slots como roots para alcan├ºar objetos.
  std::vector<int> gcRefSlots_;
  std::unordered_set<int> paramSlots_; // slots de parâmetros/this/env: já inicializados por paramAsm e nunca liberados pelo epílogo como list local
  // M20-A 4.1: tracking de locks ativos para cleanup em exception path
  std::vector<int> lockStack_;  // slots onde guardamos ptrs de objetos locados
  std::vector<int> scratchStack_; // slots de scratch marks ativos
  int retSlot_ = -1;           // slot tempor├írio com o valor de retorno
  bool retIsFloat_ = false;    // retorno ├⌐ float (xmm0)
  FunctionDecl* curFn_ = nullptr;
  bool isFloatFn_ = false;
  bool needExc_ = false;        // true se o programa usa try/catch ou throw
  std::map<int, std::string> regForSlot_;
  std::vector<std::string> calleeSaved_ = {"%rbx","%r13","%r14","%r15"};
  size_t nextCalleeIdx_ = 0;

  struct LoopCtx {
    std::string breakLabel;
    std::string continueLabel;
  };
  std::vector<LoopCtx> loopStack_;
  std::map<std::string, long long> loopUpperBounds_; // M13.3 P8: var -> upper bound exclusive
  std::set<std::string> loopVarNames_; // M13.3: vars de indu├º├úo (para n├úo alocar em reg)
  std::set<std::string> addrTakenVars_; // vars cujo endere├ºo ├⌐ tomado (++/--/ref/out/in)
  bool rcxStaged_ = false; // M14.4: lhs do concat estagiado em %rcx ΓÇö fast paths imediatos desligados
  int r10Live_ = 0;        // M14.4: profundidade de est├ígio em %r10 ΓÇö aninhados usam shadow na stack
  long long getLoopBound(const std::string& var) const;
  long long maxIndexForHir(HirExpr* e) const;
  bool canElideHirBoundsCheck(HirExpr* index, long long arraySize) const;
  bool extractLoopBound(HirFor* f, std::string& var, long long& bound) const;

  // ---- debugger (M7): metadados emitidos com --debug ----
  struct DbgVarMeta {
    std::string name;
    Type type;
    int slot = -1;   // endere├ºo = rbp - 8*(slot+1)
    bool byRef = false;
    bool isArg = false;
    bool stackArray = false; // array inline no frame: base = endere├ºo do slot
  };
  struct DbgFnMeta {
    FunctionDecl* fn = nullptr;
    std::string file;
    std::vector<DbgVarMeta> locals;
    std::vector<int> trapLines;
  };
  bool debug_ = false;
  // Verificações de ponteiro nulo (member access, index, method call em this).
  //Ligado com --null-checks ou automaticamente em -O0, para não pagar o custo
  // no caminho quente de código otimizado.
  bool nullChecks_ = false;
  std::vector<DbgFnMeta> dbgFns_;
  // M20-A 4.4: tabela de globais para debug (mapeia nome->label .data)
  struct DbgGlobalMeta {
    std::string name;
    Type type;
    std::string label; // ".Lg_<name>"
  };
  std::vector<DbgGlobalMeta> dbgGlobals_;
  int dbgFnId_ = -1;       // fun├º├úo sendo gerada (├¡ndice em dbgFns_)
  int lastTrapLine_ = -1;  // dedup de traps consecutivos na mesma linha
  static int dbgTypeCode(const Type& t);
  static int dbgElemCode(const Type& t); // 0 se sem elemento
  static std::string dbgTypeName(const Type& t); // tipo can├┤nico (F1.2)
  bool isGcPointer(const Type& t); // M21.1: true se slot ├⌐ ponteiro GC

  /* M21.1 1.2: descri├º├úo de classe para GC scan preciso */
  struct ClassDescInfo {
    std::string canon;
    int size = 0;
    std::vector<unsigned char> bitmap; // 1 bit por slot (1=ponteiro GC)
  };
  void emitClassDesc(const std::string& canon, const ClassInfo& ci); // gera .rodata
  std::string emitClassDescs(); // chama emitClassDesc para cada classe
  std::unordered_map<std::string, int> classIdMap_; // canon -> classId (1-based)
  int nextClassId_ = 1;
  void dbgStartFunction(FunctionDecl* fn);
  void dbgEndFunction();
  void dbgAddLocal(const std::string& name, const Type& t, int slot, bool byRef,
                   bool isArg, bool stackArray = false);
  void dbgAddGlobal(const std::string& name, const Type& t, const std::string& label);
  void emitDebugTrap(int line);
  void emitDebugPrologue();
  void emitDebugEpilogue();
  std::string buildDbgMeta(); // tabelas .data (chamado por generate())
  std::string buildFnSymbolsTable(); // tabela .rdata para crash report preciso (zero custo em execucao)
  std::string language_ = "pt";
  struct FnSymbolEntry {
    std::string startLabel;
    std::string endLabel;
    std::string displayName;
  };
  std::vector<FnSymbolEntry> fnSymbols_;

  // Verificação de ponteiro nulo em tempo de execução. Sem isso, um acesso a
  // campo de objeto nulo gera um ACCESS VIOLATION (0xC0000005) que mata o
  // processo sem dizer nada. Aqui emitimos um panic com arquivo:linha e a
  // expressão que falhou, para o programador localizar o bug.
  //   aReg: registro com o ponteiro (ex.: "%rdx")
  //   aWhat: descrição curta (ex.: "campo" / "this.metodo")
  void emitNullCheck(const std::string& aReg, const std::string& aWhat, int aLine = -1, int aSlot = -1);
  int hirObjSlot(HirExpr* obj);
  void resetBasicBlockNonNull() { nonNullSlots_ = fnNonNullSlots_; }
  std::unordered_set<int> filterImmutableNonNull(const std::unordered_set<int>& s) const {
    std::unordered_set<int> out = fnNonNullSlots_;
    for (int slot : s) {
      if (reassignedSlots_.count(slot) == 0) out.insert(slot);
    }
    return out;
  }
  std::unordered_set<int> nonNullSlots_;
  std::unordered_set<int> fnNonNullSlots_;
  std::unordered_set<std::string> reassignedVars_;
  std::unordered_set<int> reassignedSlots_;
  int thisSlot_ = -1;
  int branchDepth_ = 0;
  int xmmScratchDepth_ = 0;
  bool inHirFn_ = false;
  std::ostringstream coldText_;
  std::unordered_map<std::string, std::string> coldNullLabels_;
  std::unordered_set<std::string> gcAwareFns_;
  bool canGc_ = true;
  void analyzeGcAwareFunctions();

  // Republica a linha corrente no global de erro. Necessário antes de
  // operações cujo operando é avaliado DEPOIS do store do statement: sem
  // isto, uma chamada a função no meio do operando sobrescreve a linha e o
  // erro reporta o lugar errado (ex.: `x /= Zero()` reportava a linha
  // interna de Zero em vez da chamada).
  void emitErrLineNow();

  std::ostringstream text_;
  std::ostringstream data_;
  std::ostringstream rodata_;
  std::ostringstream classInitText_;
  std::ostringstream bss_;

  std::string newLabel(const std::string& base);
  void emit(std::ostringstream& out, const std::string& line);
  void emitText(const std::string& line) { emit(text_, line); }
  // Fase 1.3 (contenção de crashes): stack probe estilo __chkstk.
  // Um `subq $frame, %rsp` com frame > 1 página pode saltar a guard page do
  // Windows e corromper em vez de crescer a stack. Lendo cada página de 4KB
  // entre o rsp novo e o antigo, o OS comete as páginas uma a uma (custo zero
  // para frames pequenos: nenhum probe abaixo de 4096).
  // READ probe (nunca write): escrever zeraria os slots de locais do frame.
  // %rax é scratch seguro aqui (volátil na ABI, sem valor vivo no prólogo).
  void emitStackProbe(int frame) {
    if (frame < 4096) return;
    emitText("# stack probe (BUG-V2-031 fix, top-down read-only): toca cada pagina de rbp para rsp");
    for (int off = frame - 4096; off > 0; off -= 4096)
      emitText("movq " + std::to_string(off) + "(%rsp), %rax");
    emitText("movq 0(%rsp), %rax");
  }
  void emitData(const std::string& line) { emit(data_, line); }
  void emitRodata(const std::string& line) { emit(rodata_, line); }
  void emitBss(const std::string& line) { emit(bss_, line); }
  void emitPatternLoad(const std::string& addrExpr, const Type& t);

  bool isFloatType(const Type& t) const {
    return t.kind == Type::Kind::Float && !t.isVector();
  }
  bool isIntType(const Type& t) const {
    return t.isInteger() || t.kind == Type::Kind::Bool ||
           t.kind == Type::Kind::Char || t.kind == Type::Kind::String ||
           t.kind == Type::Kind::Ptr || t.kind == Type::Kind::Handle || // FFI v2 & Zero-Cost: ponteiro/handle = 64-bit
           t.kind == Type::Kind::Class;
  }

  // pol├¡tica: slot guarda um ponteiro (heap, arena, pool, shared).
  // No M1/M2 o codegen trabalha diretamente da AST sem├óntica; HIR/MIR
  // ficam para o Milestone 3+ (backend LLVM/Cranelift e an├ílise de lifetimes).
  bool isPointerPolicy(StoragePolicy p) const {
    return p == StoragePolicy::Heap || p == StoragePolicy::Arena ||
           p == StoragePolicy::Pool || p == StoragePolicy::Shared;
  }

  // arrays: "valor" de um array = endere├ºo da base (stack: leaq do slot;
  // heap/pool/...: ponteiro do slot; global: leaq do label)
  void emitArrayBaseLoad(const Local& l);
  // grava os elementos de um literal {..} (recursivo p/ multidimensionais;
  // arrayType ├⌐ o tipo do array sendo gravado ΓÇö o sub-array na recurs├úo)
  void storeArrayLit(const Local& l, const Type& arrayType, ArrayLitExpr* al, long long off);
  // coleta valores constantes de um literal para a se├º├úo .data (globais)
  void collectArrayValues(Expr* el, const Type& elemType, std::vector<std::string>& vals);

  // fun├º├úo: label de uma vari├ível local/global
  Local* findLocal(const std::string& name);
  std::string slotRef(int slot) const {
    auto it = regForSlot_.find(slot);
    if (it != regForSlot_.end()) return it->second;
    return "-" + std::to_string(8 * (slot + 1)) + "(%rbp)";
  }
  // Bug 1.3: referência de MEMÓRIA do slot (nunca o registrador). Usado onde
  // `lea` precisa do endereço (ref/out/in, endereços) — um slot reg-backed não
  // é endereçável, então sempre apontamos para o slot na frame.
  std::string slotRefMem(int slot) const {
    return "-" + std::to_string(8 * (slot + 1)) + "(%rbp)";
  }
  bool isRegSlot(int slot) const { return regForSlot_.count(slot) != 0; }
  std::string regForSlot(int slot) const {
    auto it = regForSlot_.find(slot);
    return it == regForSlot_.end() ? "" : it->second;
  }
  bool tryAllocReg(int slot, const Type& t, StoragePolicy p, bool byRef);
  bool isAddressable(Expr* e) const; // lvalue potencial p/ ref/out/in (by value)
  bool hirHasCall(HirExpr* e) const;
  // lhs float em xmm1 através do rhs: true se avaliar rhs pode destruir
  // xmm1 (binária/unária float, call/await, index com bounds-check, etc.)
  bool hirClobbersXmm1(HirExpr* e) const;
  std::string fnLabel(FunctionDecl* fn);

  // SIMD x64 helpers
  void emitVectorBroadcast(const Type& scalarType, const Type& vecType);
  void emitVectorBinaryOp(BinOp op, const Type& vecType);
  void emitVectorCompare(BinOp op, const Type& vecType);
  void emitVectorSwizzle(const std::vector<int>& indices, const Type& objType);

  // gera├º├úo
  void generateFunctions();
  void genFunction(FunctionDecl* fn);
  void genParamStore(const std::string& src, const Type& t);

  // HIR support (Milestone 3): gera├º├úo de fun├º├╡es com corpo HIR
  void generateFunctionsFromHir();
  void generateFunctionsFromAst();
  void generateFunctionFromHir(HirFunction* hf);
  // corpo HIR da fun├º├úo `fn` (genFunctionHir): pr├│logo/ep├¡logo id├¬nticos ├á AST
  void genFunctionHir(FunctionDecl* fn, HirBlock* body);
  // stmt HIR ΓåÆ asm (espelha genStmt sobre AST desa├ºucarada)
  void genHirStmt(HirStmt* s);
  void genHirVarDecl(HirVarDecl* vd);
  void genHirExpr(HirExpr* e); // valor: rax (int) ou xmm0 (float)
  void genHirExprRaw(HirExpr* e); // implementação sem a normalização final de UInt
  void genHirAddr(HirExpr* e); // endere├ºo em rax (lvalue)
  void genHirCall(HirCall* c);
  void genHirCallInternal(FunctionDecl* fn, std::vector<HirExpr*>& args,
                          HirExpr* thisArg, bool forceStaticHir = false);
  void genHirPrint(HirCall* c);
  void genHirBinary(HirBinary* b);
  void genHirUnary(HirUnary* u);
  void genHirPtrAsOffset(HirPtrAsOffset* po);
  void genHirCast(HirCast* c);
  void genHirNew(HirNew* n);
  void genHirOptCtor(HirOptCtor* o);
  void genHirEnumCtor(const std::string& enumCanon, int entryIndex,
                      const std::vector<HirExpr*>& args);
  void genHirSpawn(HirSpawnExpr* sp);
  void genHirAwait(HirAwaitExpr* a);
  void genHirCond(HirExpr* e, const std::string& falseLabel);
  void genHirCondTrue(HirExpr* e, const std::string& trueLabel);
  void genHirRuntimeCall(HirCall* c);
  void genHirStdBuiltinCall(HirCall* c, const StdBuiltin& sb);
  void genHirListIndexAddr(HirExpr* object, HirExpr* index);
  void genHirStoreArrayLit(const Local& l, const Type& arrayType,
                           HirArrayLit* al, long long off);
  bool hirIsAddressable(HirExpr* e) const;
  bool hirIsFreshAlloc(HirExpr* e) const;
  void genHirParallelForeach(HirParallelForeach* pf);
  // Análise de address-taken (regalloc): marca variáveis locais cujo endereço
  // é tomado (++/--, ref/out/in, endereço) para que não sejam alocadas em reg.
  void hirMarkAddrTaken(HirBlock* b);
  void hirMarkAddrTakenExpr(HirExpr* e);
  // M10.1b: tuple ΓÇö literal (handle fresh), destructuring e atribui├º├úo-clone
  void genHirTupleLit(HirTupleLit* tl);
  void genDestructure(StmtDestructure* st);
  void genHirPatternAt(Pattern* p, const Type& t, const std::string& addrExpr,
                       const std::string& nextL);
  // fun├º├úo sint├⌐tica de tarefa a partir de corpo HIR (spawn/parallel); a
  // emiss├úo do corpo ├⌐ adiada para depois da fun├º├úo corrente
  struct PendingHirTask {
    FunctionDecl* fn = nullptr;
    std::unique_ptr<HirBlock> body;
  };
  FunctionDecl* makeHirTaskFunction(std::unique_ptr<HirBlock> body,
                                    const std::vector<std::pair<std::string, Type>>& captures,
                                    const std::string& payloadTypeName);
  std::vector<PendingHirTask> pendingHirTasks_;
  void genPendingHirTasks();

  void genBlock(BlockStmt* b);
  void genStmt(Stmt* s);
  // M28 32.1: TCO self-tail-call helpers (TCO.txt ┬º5, ┬º21)
  bool canSelfTailCall(const CallExpr* c) const;
  void emitSelfTailCall(CallExpr* c);
  bool canSelfTailCallHir(const HirCall* c) const;
  void emitSelfTailCallHir(const HirCall* c);
  void genTryStmt(TryStmt* st);
  void genThrowStmt(ThrowStmt* st);
  void genVarDecl(VarDecl* v);
  void genLockStmt(LockStmt* st);
  void genSpawnStmt(SpawnStmt* st);
  void genSpawnExpr(SpawnExpr* ex);
  void genParallelStmt(ParallelStmt* st);
  void genParallelForeach(ForeachStmt* st); // `parallel foreach` (v0.22.5)
  std::unique_ptr<BlockStmt> makeParallelForeachBody(ForeachStmt* st,
                                                     bool isList, long long n,
                                                     bool isBatch = false);
  // cria a fun├º├úo sint├⌐tica de uma tarefa (`spawn`/`parallel`); a emiss├úo do
  // corpo ├⌐ adiada para depois da fun├º├úo corrente (frames n├úo se intercalam)
  FunctionDecl* makeTaskFunction(std::unique_ptr<BlockStmt> body,
                                 const std::vector<std::pair<std::string, Type>>& captures,
                                 const std::string& payloadTypeName);
  // emiss├úo do site de spawn: aloca o env (copiando os valores das capturas
  // atuais), carrega a fun├º├úo da tarefa e chama hphl_spawn_task_ex
  void emitSpawnSite(FunctionDecl* fn,
                     const std::vector<std::pair<std::string, Type>>& captures);
  void genPendingTasks();
  int taskCounter_ = 0;
  bool programParallel_ = false; // programa usa spawn ΓåÆ join no fim de Main
  // v0.95 (lambdas)
  void genHirLambda(HirLambda* l);
  void genHirIndirectCall(HirCall* c);
  void genHirRawIndirectCall(HirCall* c); // FFI: ptr/fnptr cru, ABI C (HIR)
  FunctionDecl* makeHirLambdaFunction(std::unique_ptr<HirBlock> body,
                                      const std::vector<std::pair<std::string, Type>>& params,
                                      const Type& ret,
                                      const std::vector<std::pair<std::string, Type>>& captures);
  int lambdaCounter_ = 0;
  int lambdaEnvSlot_ = -1;
  int taskEnvSlot_ = -1;         // fun├º├úo de tarefa: env recebido (rcx)
  int taskResSlot_ = -1;         // fun├º├úo de tarefa: slot com o ptr de resultado
  std::vector<FunctionDecl*> pendingTasks_;         // a emitir ap├│s generateFunctions()
  std::vector<std::unique_ptr<FunctionDecl>> taskDecls_; // dono dos FunctionDecl
  void genExpr(Expr* e);      // valor: rax (int) ou xmm0 (float)
  void genExprRaw(Expr* e);   // implementação sem a normalização final de UInt
  std::string optimizeAsm(const std::string& text); // peephole sobre o .text
  std::string peepholeX64(const std::string& text); // Fase 3: R1/R3/R4/R5
  void optimizeAsmInPlace(std::vector<std::string>& lines);
  void peepholeX64InPlace(std::vector<std::string>& lines);
  void foldSetccJumpInPlace(std::vector<std::string>& lines);
  static void splitLinesFast(const std::string& text, std::vector<std::string>& lines);
  static std::string joinLinesFast(const std::vector<std::string>& lines);
  void genAddr(Expr* e);      // endere├ºo em rax (lvalue)
  void genCall(CallExpr* c);
  void genRawFnCall(CallExpr* c); // FFI: p(args) com p ptr/fnptr cru (ABI C)
  // FFI: extern C devolve escalar < 64 bits em al/ax/eax (bits altos de rax
  // indefinidos no ABI); `int` HPHL é slot de 64 bits — normaliza em rax
  // (sext p/ Int, zext p/ UInt/Bool/Char) logo após o call.
  void emitExternRetNormalize(const Type& rt);
  void genAsyncCall(CallExpr* c);
  void genCallInternal(FunctionDecl* fn, std::vector<Expr*>& args, Expr* thisArg,
                       bool forceStatic = false);
  void emitActorCall(CallExpr* c); // chamada externa a actor: lock+unlock no this
  void genPrint(CallExpr* c);
  void genBinary(BinaryExpr* b);
  bool isPureValueExpr(Expr* e); // rhs sem calls p/ atalho de atribui├º├úo direta
  bool isSimpleValExpr(Expr* e); // rhs sem calls e sem %r10 p/ caminho r├ípido
  bool needsOverflowCode(const Type& res); // applyOverflowPolicy emite algo?
  std::string foldSetccJump(const std::string& text); // cmpq+setcc+movzbl+testq+jcc ΓåÆ jcc
  void genUnary(UnaryExpr* u);
  void genCast(CastExpr* c);
  void genNew(NewExpr* n);
  void genInitClassFields(const std::string& className);
  void genClassDestructor(const std::string& className);
  // M31: registra globals string (escalar + arrays) como roots permanentes
  // do GC no Main (strings são GC-gerenciadas; .bss é invisível ao mark).
  void emitGlobalStringRoots();
  void emitGlobalRefRoots();
  void genMatch(MatchExpr* m);
  // casamento recursivo de padr├╡es do match: emite compares/binds do padr├úo `p`
  // contra o sujeito cujo VALOR (8 bytes: escalar, ponteiro de c├⌐lula/struct/
  // list ou base de array) est├í no endere├ºo `addrExpr`; se o padr├úo n├úo casar,
  // salta para `nextL`. Declara binds de `p` no escopo do bra├ºo (scopes_.back()).
  void genPatternAt(Pattern* p, const Type& t, const std::string& addrExpr,
                    const std::string& nextL);
  void genEnumCtor(const std::string& enumCanon, int entryIndex,
                   const std::vector<Expr*>& args);
  void genFromInt(const std::string& enumCanon, Expr* arg);
  void genOptCtor(OptCtorExpr* o);
  void genTry(TryExpr* t);
  void genOptMember(OptMemberExpr* om);   // campo: `e?.campo`
  void genOptIndex(OptIndexExpr* oi);     // indexação: `e?[i]`
  void genOptCall(CallExpr* c);           // m├⌐todo: `e?.metodo(args)`
  void genCoalesce(CoalesceExpr* c);
  void genCond(Expr* e, const std::string& falseLabel);
  void genCondTrue(Expr* e, const std::string& trueLabel);
  void genGlobal(VarDecl* v);
  // M32: inicializadores de global que exigem runtime (new, list, etc).
  void emitGlobalInitRuntime();
  // M32: tipo pode conter referencia a heap? (decide se o global e root do GC)
  bool typeMayHoldRef(const Type& t, int depth = 0) const;
  // M32: o inicializador do global e constante de link-time? (ja vai no .data)
  bool isConstGlobalInit(const Expr* e) const;
  long long collElemSize(const Type& t) const;
  long long collMapFlags(const Type& kt, const Type& vt) const;
  long long collSetFlags(const Type& et) const;
  void emitPackCollReg(const Type& t);
  void emitUnpackCollReg(const Type& t);
  void emitMapNewTyped(const Type& mapTy);
  void emitSetNewTyped(const Type& setTy);
  // M32: emite o bloco de um struct global, com campos struct aninhados ja
  // apontando para seus proprios blocos (recursivo, custo zero em runtime).
  void emitStructBlock(const std::string& blkLbl, const std::string& typeName,
                       int depth, std::string& out);
  // M32: materializa campos struct de um objeto recem-alocado (objeto em %rax)
  void emitStructFieldsInit(const std::string& typeName, int depth);
  // M32: write barrier de store em campo (pula para struct, que nao tem vptr)
  void emitHirWriteBarrier(int objSlot, int fieldSlot, const Type& objType);
  std::string internString(const std::string& value);
  std::string internByteString(const std::string& value);

  void genCallMalloc(long long size);
  void genCallCalloc(long long size);
  void genPolicyAlloc(StoragePolicy pol, long long size); // M10.2
  void emitRuntimeCall(const std::string& name);
  // bounds check de indexa├º├úo: ├¡ndice em %rax; a base do array j├í est├í em
  // (%rsp) (16 bytes reservados). Panic em runtime se fora de [0, size).
  void emitBoundsCheck(long long arraySize);
  // endere├ºo do elemento de list em %rax (d├⌐j├í valida o ├¡ndice; reserva de
  // 16 bytes preserva o ponteiro do list e o ├¡ndice durante as chamadas)
  void genListIndexAddr(IndexExpr* ex);
  // list.Add(x): objeto e valor avaliados, chamada de runtime apropriada
  void genListAdd(CallExpr* c);
  // list.Pop(): remove e devolve o último (bits em rax, float em xmm0)
  void genListPop(CallExpr* c);
  // remove slot das listas de libera├º├úo (objetos/lista que "escapam" no return)
  void releaseEscapeSlot(int slot);
  // aplica a overflow policy do tipo de resultado (em %rax):
  // wrap = trunca para a largura; checked = trunca + panic se fora da faixa;
  // saturate = clamp na faixa; promote/default = nada
  void applyOverflowPolicy(const Type& res);
  void applyFloatOverflowPolicy(const Type& res, int W);
  // Normaliza o resultado de uma expressão UInt de largura < 64 para o
  // intervalo [0, 2^W). O x64 guarda tudo em slots de 64 bits; sem isto
  // `u32 x = a << 26` mantém os bits altos e `x >> n`/comparações erram.
  void emitUIntNormalize(const Type& t);

  int classSize(const std::string& name);
  int fieldOffset(const std::string& className, const std::string& field);
  bool isStructType(const Type& t) const;
  bool isLayoutCType(const Type& t) const;
  // A2 (interface como tipo): tipo Class cujo decl é interface (template ou
  // instância monomorfizada). Representação = ponteiro único (vtable vem do
  // objeto concreto); chamadas sempre despacham via vptr@0.
  bool isInterfaceType(const Type& t) const;
  // M24 10.2: AArch64 native emitter stub (cross-compile check)
  bool isAArch64Target() const { return false; } // true quando --target aarch64*
  std::string emitAArch64() { return "// AArch64 native: via LLVM backend (cross)\n"; }
  void genStructCopy(const Type& t); // c├│pia por valor: rax = ponteiro ΓåÆ novo bloco
  void genStructReturnCopy(const Type& t); // retorno por valor: ring buffer para POD, GC para ref
  void genStructStackCopy(const Type& t); // c├│pia por valor na stack frame corrente
  bool isFreshAllocExpr(const Expr* e) const;
};

} // namespace hphl
