#pragma once
#include "ast/ast.h"
#include "semantic/semantic.h"
#include "hir/hir.h"
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <unordered_set>
#include <vector>
#include <cstdint>

namespace hphl {

// Gera LLVM IR textual a partir do HIR (Milestone 3+).
// O IR gerado pode ser compilado com `llc` ou `clang -x ir` para
// Windows x64, WebAssembly, ARM64, etc.
class Irgen {
public:
  Irgen(Semantic& sem, const std::string& filename, bool debug = false);

  // gera o módulo LLVM IR completo
  std::string generate();

  // M14.3: EH por flag de propagação (wasm32 não tem returns_twice/naked asm).
  // try/catch viram arestas de CFG estáticas: cada chamada de usuário verifica
  // @hphl_exc_flag e desvia para o catch BB mais interno (ou para um bloco
  // epílogo que retorna default, propagando através dos frames via flag).
  void setWasmEh(bool w) { wasmEh_ = w; }

  // Liga as verificações de ponteiro nulo (--null-checks ou -O0). Sem elas,
  // um acesso a campo de objeto nulo produz ACCESS VIOLATION (0xC0000005)
  // sem diagnóstico; com elas, um panic "NullReferenceError: expr
  // (arquivo:linha)" que aponta o bug.
  void setNullChecks(bool v) { nullChecks_ = v; }
  bool getNullChecks() const { return nullChecks_; }

  // Idioma de runtime / crash reporting
  void setLanguage(const std::string& lang) {
    if (lang == "pt" || lang == "ptbr" || lang == "pt_BR") language_ = "pt";
    else if (lang == "es" || lang == "es_ES") language_ = "es";
    else language_ = "en";
  }
  const std::string& getLanguage() const { return language_; }

  // v2 CG-002 / BIN-002: controles de linkage/release/tamanho
  void setSharedLib(bool s) { sharedLib_ = s; }
  void setRelease(bool r) { release_ = r; }
  void setOptSize(int lvl) { optSize_ = lvl; } // 0=none, 1=Os, 2=Oz

private:
  Semantic& sem_;
  std::string filename_;
  std::string language_ = "pt";
  bool sharedLib_ = false;
  bool release_ = false;
  int optSize_ = 0;
  std::string tbaaSuffixFor(const std::string& llvmTy) const {
    if (llvmTy == "i64" || llvmTy == "i32" || llvmTy == "i16") return ", !tbaa !20";
    if (llvmTy == "float") return ", !tbaa !21";
    if (llvmTy == "double") return ", !tbaa !22";
    if (llvmTy == "ptr") return ", !tbaa !23";
    return "";
  }
  // Linha do statement HIR em codificação, usada nas mensagens de
  // NullReferenceError. -1 = desconhecida.
  int curLine_ = -1;
  // Verificações de ponteiro nulo: ligadas por --null-checks ou em -O0.
  bool nullChecks_ = false;
  bool debug_ = false; // F2.4: instrumentação do debugger (IR/LLVM)

  // F2.4 debug IR/LLVM: os locais de usuário são espelhados num bloco
  // [N x i64] por função (hphl_dbg_enter_frame recebe o ponteiro do bloco;
  // o runtime lê via offset negativo). O corpo usa os allocas reais; o bloco
  // é atualizado a cada escrita (dbgMirrorStore).
  struct DbgSlot {
    std::string name;
    Type type;
    bool byRef = false, isArg = false;
    int index = -1; // índice no bloco [N x i64]
  };
  std::vector<DbgSlot> dbgSlots_;              // slots da função corrente
  std::map<std::string, int> dbgSlotIdx_;      // nome → índice (função corrente)
  int dbgSlotCount_ = 0;
  std::string dbgFrame_;                       // SSA do alloca do bloco de debug
  int lastTrapLine_ = 0;                       // dedup de traps por linha
  int dbgFnId_ = -1;                           // fnId da função corrente
  int dbgFnCounter_ = 0;                       // fnIds atribuídos em ordem de geração
  struct DbgFnMeta {
    std::string name, file;
    struct DbgLocMeta { std::string name, type; long long offset = 0, flags = 0; };
    std::vector<DbgLocMeta> locs;
    std::vector<long long> traps;
  };
  std::vector<DbgFnMeta> dbgFnsMeta_;          // meta por função (ordem = fnId)
  // true se o nome é de variável de usuário (não sintético "__")
  static bool isUserSlotName(const std::string& n);
  // registra o slot (nome → índice); usado por emitAllocaSlot e pelo prólogo
  int dbgReserveSlot(const std::string& name, const Type& type, bool byRef,
                     bool isArg);
  // ptr (SSA) do campo do bloco de debug para o local (ou "" se não debug)
  std::string dbgFieldPtr(const std::string& name) const;
  // espelha uma escrita de local de usuário no bloco de debug
  void dbgMirrorStore(const std::string& name, const std::string& val,
                      const Type& t);
  // trap por linha executável (dedup; só quando debug_)
  void dbgEmitTrap(int line);
  // tipo canônico para a meta (mesmo formato do codegen x64)
  std::string dbgTypeName(const Type& t) const;
  // emite @hphl_dbg_meta + tabelas em IR textual (layout idêntico ao x64)
  void emitDebugMeta();

  std::ostringstream out_;
  // allocas de variáveis locais vão para o PRÓLOGO (bloco de entrada): emitir
  // `alloca` no ponto de declaração (dentro de loops) faz o codegen -O0
  // crescer a stack a cada iteração (chkstk + sub rsp) → stack overflow
  // (medido: mandelbrot -O0 0xC00000FD com 8M iterações × 16 bytes)
  std::ostringstream prologue_;
  int labelCounter_ = 0;
  int tempCounter_ = 0;
  int taskCounter_ = 0;        // nomes de tarefas sintéticas (__task.N)
  bool returned_ = false;  // track implicit return suppression
  bool inTask_ = false;    // função corrente é tarefa sintética (spawn/parallel)
  bool spawnedAny_ = false;  // algum spawn emitido → join no fim de Main

  // M14.3: EH por flag (wasm) — ver setWasmEh
  bool wasmEh_ = false;
  std::vector<std::string> wasmCatchStack_; // catch BBs aninhados (topo = mais interno)
  std::string wasmPropLabel_;               // bloco de propagação da função corrente
  void emitWasmExcGuard();                  // flag check + br catch/prop + cont label
  std::string ensureWasmPropLabel();
  // M22 10.1: cleanup de locks/shared no catch para WASM
  struct WasmCleanup {
    std::vector<std::pair<std::string, std::string>> locks; // (target, type)
  };
  std::vector<WasmCleanup> wasmCleanupStack_;
  void emitWasmCleanup(const WasmCleanup& scope);

  // threadlocal: label → offset no bloco da thread (hphl_tls_block)
  std::map<std::string, int> tlsOffsets_;
  int tlsSizeBytes_ = 0;
  std::string tlsAddr(const std::string& label);

  // pilha de loops ativos (breakLabel, continueLabel)
  struct LoopCtx { std::string breakLabel, continueLabel; };
  std::vector<LoopCtx> loopStack_;

  // tarefas sintéticas pendentes (spawn/parallel): corpo emitido depois
  struct PendingTask {
    std::string fnLabel;
    std::vector<std::pair<std::string, Type>> captures;
    std::unique_ptr<HirBlock> body;
  };
  std::vector<PendingTask> pendingTasks_;
  // v0.95 (lambdas): funções sintéticas `__lambda.N(env, params...)`
  struct PendingLambda {
    std::string fnLabel;
    std::vector<std::pair<std::string, Type>> params;
    Type retType;
    std::vector<std::pair<std::string, Type>> captures;
    std::unique_ptr<HirBlock> body;
  };
  std::vector<PendingLambda> pendingLambdas_;
  int lambdaCounter_ = 0;

  // wrappers de chamadas async: leem o env (parâmetros), chamam F, gravam o
  // payload em res (o backend IR emite funções async com params ABI)
  struct AsyncWrapper {
    std::string fnLabel;
    FunctionDecl* fn;
  };
  std::vector<AsyncWrapper> asyncWrappers_;

  // maps FunctionDecl* → nome de label IR (mangled)
  std::map<FunctionDecl*, std::string> fnLabels_;

  // string literal constants (emitted at module scope)
  std::ostringstream rodata_;
  std::map<std::string, std::string> stringLiterals_; // raw string → global name
  std::set<std::string> paramNames_; // tracks which names are function parameters
  // parâmetros ref/out: nome -> aloca (alloca) inicializado no prólogo
  std::map<std::string, std::string> refSlotNames_;
  std::map<std::string, std::string> refSlotTypes_;
  bool entryPointFn_ = false;        // dentro do entry point (main: i32)
  Type curFnRetType_;                // tipo de retorno da função corrente
  FunctionDecl* curFnDecl_ = nullptr; // M10: decl corrente (litParams)
  bool curFnAlwaysInline_ = false;    // função corrente é alwaysinline
  bool curFnSret_ = false;            // v2 CG-004: retorno struct POD via %.sret na stack do caller
  int curFnSretSize_ = 0;
  std::unordered_set<const FunctionDecl*> addrTakenFns_;
  std::unordered_set<const FunctionDecl*> definedUserFns_;
  std::unordered_set<std::string> hasSubclass_;
  void collectAddrTakenFns(const HirProgram& hir);
  bool isFlatPodStruct(const Type& t) const;
  bool usesInternalStructSret(const FunctionDecl* fn) const;

  // locais: slots (allocas) ÚNICOS por declaração (nomes SSA não podem ser
  // redefinidos — dois `for (var i...)` no mesmo escopo colidiriam). Pilha de
  // escopos por bloco: nome → slot corrente
  std::vector<std::map<std::string, std::string>> localSlots_;
  int localCounter_ = 0;
  // registros LIFO por nome (slot, tipo do slot): sobrevive ao pop do escopo
  // (o HIR usa temps do lowering declarados em bloco aninhado DEPOIS do bloco
  // — ex. `return __h3`); o TIPO registrado é o tipo real do alloca
  std::map<std::string, std::vector<std::pair<std::string, Type>>> slotStack_;
  std::unordered_set<std::string> globalNames_; // nomes de variáveis globais
  std::unordered_set<std::string> definedFns_;  // funções já emitidas (evita redefinição)
  // devolve o slot corrente do local (fallback: "%.nome" ou "@nome" para global)
  std::string findLocalSlot(const std::string& name);
  // endereço (operando) de uma variável de list/map/struct para o LICM:
  // local -> slot, global -> "@.Lg_nome" (ou o slot TLS). Vazio se não for
  // nenhum dos dois - NUNCA devolver o fallback "%.nome", que é um local
  // inexistente e gera "use of undefined value" no LLVM.
  std::string listVarAddress(const std::string& name);
  // registra um slot novo para o local e devolve o nome
  std::string declareLocalSlot(const std::string& name, const Type& type = Type::makeInt(64));
  // declara o slot E emite o `alloca` no PRÓLOGO (bloco de entrada da função)
  // — nunca no ponto de declaração (loops: stack cresce por iteração)
  std::string emitAllocaSlot(const std::string& name, const Type& type);
  // M32: bloco de struct global com campos struct aninhados materializados
  std::string emitStructBlockIr(const std::string& blkName, const std::string& typeName,
                                int depth);
  // M32: materializa campos struct de um objeto recem-alocado (`new`)
  void emitStructFieldsInitIr(const std::string& raw, const std::string& typeName,
                              int depth);
  // M32: (bloco filho, offset do campo no bloco pai) — gravados no prologue
  // do main, porque `ptr` nao pode ser elemento de um `[N x i8]`.
  std::vector<std::pair<std::string, long long>> globalStructFieldPatches_;
  // M32: tamanho de cada bloco de struct global emitido, para o GEP do store
  std::map<std::string, long long> structBlockSizes_;
  std::string emitAllocaBytes(size_t bytes);
  // slot para ESCRITA: devolve o slot corrente (parâmetros com slot de spill do
  // prólogo entram aqui; idêntico ao findLocalSlot — mantido para documentar
  // que ESCRITA sempre exige slot real, nunca o fallback "%.nome")
  std::string ensureLocalSlot(const std::string& name, const Type& type);
  // tipo LLVM real do valor de um expr (slots têm o tipo do alloca; o tipo
  // declarado no nó HIR pode divergir — ex. temps do match)
  Type actualTypeOf(const HirExpr* e);

  std::string newLabel(const std::string& base);
  std::string newTemp();
  // true se o bloco corrente não tem terminator (última linha é rótulo) —
  // usada na epílogo para emitir o ret implícito mesmo com return condicional
  bool lastLineIsLabel();
  bool curBlockTerminated(); // M11-prep: bloco corrente já tem terminator?
  void emitBrIfOpen(const std::string& label);

  // Verificação de ponteiro nulo. Um getelementptr/load em ptr nulo é
  // indefinido no LLVM e vira um ACCESS VIOLATION (0xC0000005) sem
  // diagnóstico. Com isto, emits um panic "NullReferenceError: <expr>
  // (arquivo:linha)" e o processo morre de forma controlada.
  void emitNullCheck(const std::string& aPtr, const std::string& aWhat, int aLine = -1);

  // Divisão/modulo inteiro por zero. No LLVM isso é comportamento indefinido e
  // costuma virar um trap (0x80000003) sem diagnóstico; aqui emitimos um panic
  // "DivisaoPorZero: divisor e zero (arquivo:linha)".
  void emitDivZeroCheck(const std::string& aDiv, const std::string& aType, bool aIsMod);
  void emitSafepointPoll();
  static bool exprContainsCallForSafepoint(const HirExpr* e);
  static bool stmtContainsLoopOrCallForSafepoint(const HirStmt* s);

  // tipo HP-HL → tipo LLVM IR
  std::string llvmType(const Type& t);
  std::string llvmCFieldType(const Type& t);
  std::string llvmFieldType(const Type& t);
  // tipo de retorno (void → "void", etc.)
  std::string llvmReturnType(const Type& t);
  // tipo FFI nativo (C ABI) para funções extern (declare e call)
  std::string llvmFfiType(const Type& t) const;
  bool isFfiSigned(const Type& t) const;

  // função: label
  std::string fnLabel(FunctionDecl* fn);
  // nome canônico da classe (ownerClass simples → "main.Ponto")
  std::string canonClassName(const std::string& ownerClass) const;

  // M33/v2 Fase 1 (LLVM+GC): descritores de classe p/ GC preciso (bitmap),
  // espelhando Codegen::emitClassDesc — mesma ordem de iteracao sobre
  // sem_.classes() e mesmas regras de skip, logo mesmos classIds do x64.
  std::map<std::string, int> classIds_; // canon -> classId (1-based)
  std::map<std::string, std::vector<unsigned char>> classBitmaps_; // canon -> bitmap
  void ensureClassDescs(); // computa classIds_ + classBitmaps_ (idempotente)
  bool isGcPointerField(const Type& t); // mesma classificacao do x64
  void emitClassDescGlobals(); // bitmaps como globals @"Lcd_<canon>"
  void emitClassDescInit(std::ostringstream& out); // calls set_class_desc no Main

  // M34: roots PERMANENTES dos globais. O x64 ja tinha
  // Codegen::emitGlobalRefRoots (hphl_gc_add_roots_batch); o LLVM declarava
  // hphl_gc_register_addrs mas nunca chamava, entao todo global que podia
  // conter referencia (list/class/string/map) era coletado e virava dangling.
  // Era a causa do crash pre-existente em Window.PollEvents
  // (gWindowDroppedPaths). Emitido uma vez, antes do init dos globais no Main.
  bool typeMayHoldRef(const Type& t, int depth = 0) const;
  long long collElemSize(const Type& t) const;
  long long collMapFlags(const Type& kt, const Type& vt) const;
  long long collSetFlags(const Type& et) const;
  std::string packForCollection(const std::string& val, const HirExpr* expr, const Type& expected);
  std::string unpackFromCollection(const std::string& rawI64, const Type& expected);
  void emitGlobalRoots();
  int globalRootCount_ = 0;

  // M33/v2 Fase 2: roots transientes (espelha x64 register_slots+pop_roots).
  std::unordered_set<std::string> gcAwareFns_;
  std::map<std::string, std::set<std::string>> callGraph_;
  bool canGc_ = true;
  void analyzeGcAwareFunctions(const HirProgram& hir);
  std::vector<std::string> gcRootSlots_; // allocas com GC-pointer (funcao corrente)
  void gcFrameBegin(); // limpa gcRootSlots_
  void gcFrameEnd(); // array+call frame_push (marca) no fim do prologo
  void emitGcPop(); // frame_pop (restaura a marca, antes de cada ret)
  void finalizeGcBody(std::string& body);
  bool canStackPromoteNew(const HirNew* n) const;
  std::set<std::string> stackPromotedVars_;
  std::set<std::string> volatileSlots_;

  // M33/v2 Fase 3: scope-end releases (espelha x64 heapSlots_/listSlots_/mapSlots_).
  struct TrackedLocal {
    std::string name;
    std::string slot;
    Type type;
    StoragePolicy policy;
    bool isEscaped;
  };
  std::vector<TrackedLocal> trackedLocals_;
  int branchDepth_ = 0; // profundidade de if/loops: evita reativar free incondicional em reatribuição condicional
  std::vector<std::string> scratchStack_;
  void trackLocal(const std::string& name, const std::string& slot, const Type& type, StoragePolicy policy);
  void escapeLocal(const std::string& name);
  // Ownership de `list<T>` local: `new list<T>()`/sem init é dono; qualquer
  // outro init (campo, índice, chamada) é empréstimo e não pode ser liberado
  // no fim do escopo. `list b = a;` transfere a posse de `a` para `b`.
  bool isFreshListInitHir(const HirExpr* e) const;
  bool trackedLocalOwned(const std::string& name) const;
  void markTrackedLocalOwned(const std::string& name);
  void markTrackedLocalBorrowed(const std::string& name);
  void emitScopeReleases(const std::string& excludeName = "");
  void emitClassFieldDestructors(const std::string& objPtr, const std::string& className);
  bool isPointerPolicy(StoragePolicy p) const {
    return p == StoragePolicy::Heap || p == StoragePolicy::Arena ||
           p == StoragePolicy::Pool || p == StoragePolicy::Shared;
  }
  bool isRefPointerType(const Type& t) const {
    return t.kind == Type::Kind::Class ||
           t.kind == Type::Kind::List ||
           t.kind == Type::Kind::Map;
  }
  bool isAggregateLlvmType(const std::string& ty) const {
    return !ty.empty() && ty[0] == '{';
  }
  enum class OptionRepr { PtrNiche, BoolNiche, TaggedStruct };
  OptionRepr optionRepr(const Type& t) const;
  int inlineRichEnumArity(const std::string& enumName) const;
  bool richEnumSlotMayHoldRef(const std::string& enumName, int payloadIdx) const;
  std::string emitAdtTagI64(const std::string& val, const Type& t);
  std::string emitOptionPayload(const std::string& val, const Type& optType, const Type& outType);
  size_t aggregateStorageBytes(const Type& t);
  void registerGcRootsForSlot(const std::string& slotPtr, const Type& t, std::ostringstream& targetStream);
  void markAggregateClassBitmap(const Type& t, int baseOff, int totalSlots, std::vector<unsigned char>& bm);
  void emitAggregateGlobalRoots(const Type& t, const std::string& baseExpr, std::vector<std::string>& outEntries);

  // M33/v2 Fase 4: write barrier p/ GC geracional
  void emitWriteBarrier(const std::string& objPtr, const std::string& fieldPtr);

  // Fase 2.3: Frame-Arena no backend LLVM
  std::string arenaSaveTemp_;
  bool usesArena_ = false;
  void ensureArenaFrame();

  // SIMD & Intrinsics
  std::set<std::string> declaredIntrinsics_;
  void ensureIntrinsic(const std::string& decl) { declaredIntrinsics_.insert(decl); }
  std::string broadcastToVector(const std::string& scalarVal, const Type& scalarType, const Type& vecType);

  // corpo HIR → IR
  void genFunction(const HirFunction& hf);
  void genBlock(const HirStmt* s);

  // stmt HIR → IR
  void genHirStmt(const HirStmt* s);
  void genHirVarDecl(const HirVarDecl* vd);
  void genGlobal(VarDecl* v);
  void genHirReturn(const HirReturn* r);
  void genHirIf(const HirIf* ifs);
  void genHirFor(const HirFor* f);
  void genHirWhile(const HirWhile* w);
  void genHirDoWhile(const HirDoWhile* dw);
  void genHirExprStmt(const HirExprStmt* es);
  void genHirPanic(const HirPanic* p);
  void genHirAssert(const HirAssert* a);
  void genHirThrow(const HirThrow* t);
  void genHirTry(const HirTry* t);
  void genHirLock(const HirLock* l);
  void genHirScratch(const HirScratch* s);
  void genHirSpawnStmt(const HirSpawn* s);
  void genHirParallel(const HirParallel* p);
  void genHirParallelForeach(const HirParallelForeach* pf);
  // normaliza uma condição (i1/i8/iN) → i1, devolve o nome SSA
  std::string genHirCondI1(const HirExpr* cond);

  // helpers para cond i1 e br condicional
  void emitCondBranch(const HirExpr* cond, const std::string& trueLabel,
                      const std::string& falseLabel, int branchHint = 0);

  // tarefas sintéticas
  std::string makeTaskLabel();
  void queueTask(std::unique_ptr<HirBlock> body,
                 const std::vector<std::pair<std::string, Type>>& captures);
  void genPendingTasks();
  // site de spawn: monta o env (malloc + capturas) e chama hphl_spawn_task_ex;
  // devolve o handle (HphlTask*, i8*) como SSA
  std::string emitSpawnSite(const std::string& taskLabel,
                            const std::vector<std::pair<std::string, Type>>& captures);
  // descarta capturas que não existem no frame do caller
  std::vector<std::pair<std::string, Type>> filterCaptures(
      const std::vector<std::pair<std::string, Type>>& caps);
  // payload i64 (result da task / canal) → tipo LLVM final
  std::string castPayloadFromI64(const std::string& v, const Type& t);
  // escalar → i64 (slot de env/payload de 8 bytes)
  std::string extendToI64(const std::string& v, const Type& t);
  // coleta bytes de um ArrayLitExpr para inicialização de globals
  void collectArrayBytes(Expr* el, const Type& arrayType, std::vector<uint8_t>& bytes);
  // HirVar sintético para ler o local capturado no site do spawn
  std::unique_ptr<HirExpr> hirLocal(const std::string& name, const Type& t);

  // expr HIR → IR: valor em nome temporário (%tmpN)
  std::string genHirExpr(const HirExpr* e);
  // implementação sem a normalização final de UInt (chamada pelo wrapper)
  std::string genHirExprRaw(const HirExpr* e);
  // UInt de largura < 64 volta ao intervalo [0, 2^W). O backend LLVM também
  // representa esses inteiros em i64; sem isto `u32 x = a << 26` mantém os
  // bits altos e `>>`/comparações divergem do tipo declarado.
  std::string normalizeUInt(const std::string& v, const Type& t);
  std::string genHirIntLit(const HirIntLit* l);
  std::string genHirFloatLit(const HirFloatLit* l);
  std::string genHirBoolLit(const HirBoolLit* l);
  std::string genHirStringLit(const HirStringLit* l);
  std::string genHirVar(const HirVar* v);
  std::string genHirThis(const HirThis* t);
  // endereço de um lvalue (args ref/out)
  // `structBlock`: para `addr_of` de struct local, devolve o endereco do
  // BLOCO (o slot guarda o ponteiro). Para argumento `ref`, devolve o
  // endereco do SLOT (o callee carrega o slot). Ver a nota em irgen.cpp.
  std::string genLValueAddress(const HirExpr* e, bool structBlock = false);
  std::string genHirMember(const HirMember* m);
  std::string genHirIndex(const HirIndex* i);
  struct HoistedListBuffer {
    std::string listVal;
    std::string countVal;
    std::string itemsVal;
  };
  std::map<std::string, std::vector<HoistedListBuffer>> hoistedLists_;
  struct HoistedVar {
    std::string slotName;
    std::string ssaValue;
  };
  std::map<std::string, std::vector<HoistedVar>> hoistedVars_;
  std::string emitListIndexBase(const std::string& listPtr, const std::string& idx64, const std::string& varName = "");
  long long arrayElementStride(const HirExpr* object, const Type& elemType) const;
  void emitListAddInline(const std::string& listPtr, const Type& et,
                         const std::string& val, const Type& valActualType);
  std::string genHirArrayLit(const HirArrayLit* a);
std::string genHirTupleLit(const HirTupleLit* a);
  // grava os elementos inline no buffer (sub-arrays inline, stride 8/typeSize)
  void genHirArrayLitBody(const HirArrayLit* a, const Type& arrayType,
                          const std::string& base, long long off);
  // ponteiro i8* de campo do `this` (deslocamento em bytes)
  std::string genThisFieldPtr(long long off);
  std::string genHirCall(const HirCall* c);
  std::string genHirBinary(const HirBinary* b);
  std::string genHirUnary(const HirUnary* u);
  std::string genHirPtrAsOffset(const HirPtrAsOffset* po);
  // endereço (slot ou i8*) de alvo de ++/-- (Var/Member/Index)
  std::string genHirIncAddr(const HirExpr* t);
  std::string genHirAssign(const HirAssign* a);
  std::string genHirCast(const HirCast* cs);
  std::string genHirNew(const HirNew* n);
  // Coerce um argumento booleano para o tipo do parametro (i1/i8/i16/i32/i64).
  std::string coerceBoolArg(const std::string& arg, const HirExpr* argExpr,
                            const Type& paramType);
  std::string genHirCellTag(const HirCellTag* ct);
  std::string genHirLoadAt(const HirLoadAt* la);
  std::string genHirOptCtor(const HirOptCtor* oc);
  std::string genHirSpawn(const HirSpawnExpr* s);
  std::string genHirAwait(const HirAwaitExpr* a);
  // v0.95 (lambdas)
  std::string makeLambdaLabel();
  void queueLambda(std::unique_ptr<HirBlock> body,
                   const std::vector<std::pair<std::string, Type>>& params,
                   const Type& ret,
                   const std::vector<std::pair<std::string, Type>>& captures);
  void genPendingLambdas();
  std::string genHirLambda(const HirLambda* l);
  std::string genHirIndirectCall(const HirCall* c);
  std::string genHirRawIndirectCall(const HirCall* c); // FFI: ptr/fnptr cru, ABI C

  // utilities
  std::string convertForStore(const std::string& v, const Type& srcT, const std::string& dstTy);
  std::string toI8Store(const std::string& val, const HirExpr* src, const Type& dstT);
  // estende um valor ao tipo do destino (compostos; constantes direto)
  std::string extendToMatch(const std::string& v, const Type& srcT, const std::string& dstTy);
  bool isPointerType(const Type& t);
  std::string llvmBinOp(BinOp op, const Type& t);
  std::string llvmUnaryOp(UnOp op);
  // overflow policy: wrap/saturate/checked para int<w> (valor em tmp, retorna tmp)
  std::string applyOverflowPolicy(const std::string& val, const Type& t);
  std::string llvmCallingConvPrefix(CallingConv cc) const;
  // struct: classe com semântica de valor — cópia nas fronteiras de passagem
  bool isStructType(const Type& t) const;
  int structSize(const Type& t) const;
  bool isLayoutCType(const Type& t) const;
  // A2 (interface como tipo): Class cujo decl é interface (ponteiro único)
  bool isInterfaceType(const Type& t) const;
  // envolve o valor (ponteiro do bloco) em hphl_struct_copy → bloco independente
  std::string genStructCopy(const Type& t, const std::string& val);
  // cópia na stack via alloca + llvm.memcpy para structs locais de semântica de valor
  std::string genStructStackCopy(const Type& t, const std::string& val);
  // expr que já produz bloco fresco (New / chamada de ctor) — não aliam
  bool isFreshAlloc(const HirExpr* e) const;

  // Crash Diagnostics v2.2: tabela estatica de simbolos no backend LLVM
  struct LlvmFnSymEntry {
    std::string irName;
    std::string displayName;
  };
  std::vector<LlvmFnSymEntry> llvmFnSymbols_;
};

} // namespace hphl
