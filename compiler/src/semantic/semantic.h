#pragma once
#include "ast/ast.h"
#include "hir/hir.h"
#include "frontend/lexer.h"
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>
#include <algorithm>

namespace hphl {

struct PropInfo {
  Type type;                 // tipo da propriedade (canônico)
  FunctionDecl* getter = nullptr; // null → sem leitura
  FunctionDecl* setter = nullptr; // null → somente leitura
  Access access = Access::Public; // v0.46: visibilidade da propriedade
};

struct BitFieldInfo {
  int byteOffset = 0;
  int bitOffset = 0;
  int bitWidth = 0;
  int unitSize = 0; // 1, 2, 4, 8 bytes
  bool isSigned = false;
};

struct ClassInfo {
  ClassDecl* decl = nullptr;
  int size = 0;                        // tamanho em bytes (inclui vptr e base)
  bool hasVptr = false;                // M10: classe (não struct) tem vptr @0
  bool layoutDone = false;             // M10: layout recursivo já calculado
  bool inLayout = false;               // Proteção contra ciclos de herança
  std::map<std::string, std::pair<Type, int>> fields; // nome → (tipo, offset)
  std::map<std::string, BitFieldInfo> fieldBitfields; // ABI-003: bitfields
  std::map<std::string, bool> fieldAtomic;          // nome → acesso atômico
  std::map<std::string, MemoryOrder> fieldMemoryOrder; // nome → ordem de memória
  std::map<std::string, Access> fieldAccess;        // v0.46: visibilidade
  std::map<std::string, PropInfo> properties;        // nome → accessors
  std::vector<FunctionDecl*> methods;
  // overload de construtores: todos os ctors declarados (seleção por arity
  // no checkNew; mesma arity declarada é rejeitada na coleta)
  std::vector<FunctionDecl*> ctors;
  std::string base;
  // derive (v0.25.0): helpers sintetizadas p/ class/struct
  std::vector<std::string> derives;      // traços derivados (Equatable, ...)
  FunctionDecl* equFn = nullptr;         // equ_<classe>(a, b) → bool
  FunctionDecl* cmpFn = nullptr;         // cmp_<classe>(a, b) → int<64> -1/0/1
  FunctionDecl* hashFn = nullptr;        // hash_<classe>(a) → int<64>
  FunctionDecl* cloneFn = nullptr;       // clone_<classe>(a) → <classe>
  // genéricos (monomorfização)
  bool isTemplate = false;             // declaração genérica `class X<T>`
  bool isInstance = false;             // instância concretizada `X<int>`
  std::vector<std::string> typeParamNames; // 'T','U' (template)
  std::vector<Type> typeArgs;          // instância: tipos concretos
  std::string templateFrom;            // instância: canônico do template
  std::vector<std::vector<Type>> interfaceTypeArgs; // type args por interface (instanciados)
};

struct FunctionInfo {
  FunctionDecl* decl = nullptr;
  std::string label;                  // label de assembly
  std::string moduleName;             // módulo de origem
};

class Semantic {
public:
  Semantic(Program* prog, const std::string& filename);
  void setTarget(const std::string& targetTriple, const std::string& targetOs = "") {
    targetTriple_ = targetTriple;
    targetOs_ = targetOs;
  }

  // executa a análise completa; lança CompileError em caso de erro
  void analyze();

  // M4 Fase 2: otimizações do HIR (constant folding, dead branch, DCE de
  // locais) — roda após analyze(), antes do codegen (beneficia os 3 backends)
  void optimizeHir();

  const std::map<std::string, ClassInfo>& classes() const { return classes_; }
  // M10 (v0.44): acesso para o codegen (vtables/dispatch)
  const std::map<std::string, int>& vslots() const { return vslots_; }
  const std::map<std::string, EnumDecl*>& enums() const { return enums_; }
  const std::vector<FunctionInfo>& functions() const { return functions_; }
  const std::string& targetTriple() const { return targetTriple_; }
  const std::vector<std::string>& externLibs() const { return externLibs_; }
  const std::vector<VarDecl*>& globals() const { return globals_; }
  const HirProgram& hir() const { return hirProgram; }
  bool isRichEnum(const std::string& canon) const {
    auto it = enums_.find(canon);
    return it != enums_.end() && it->second->anyPayload;
  }
  // v2 RT-V2-004: structs POD planos contíguos por valor em list<T> e Span<T>
  bool isContiguousStruct(const Type& t) const;
  int contiguousStructSize(const Type& t) const;
  int listElemSizeOf(const Type& elem) const;
  bool listScanOf(const Type& elem) const;
  int spanElemStrideOf(const Type& elem) const;
  bool derived(const std::string& canon, const std::string& trait) const {
    auto it = enums_.find(canon);
    if (it != enums_.end())
      return std::find(it->second->derives.begin(), it->second->derives.end(),
                       trait) != it->second->derives.end();
    auto ic = classes_.find(canon);
    if (ic != classes_.end())
      return std::find(ic->second.derives.begin(), ic->second.derives.end(),
                       trait) != ic->second.derives.end();
    return false;
  }

private:
  Program* prog_;
  HirProgram hirProgram;
  std::string filename_;
  bool failed_ = false;
  bool inAssignLhs_ = false; // o próx. checkExpr é alvo de `=` (get não exigido)

  // --- atribuição definida para 'out' (SPEC §5.2) ---
  std::set<std::string> outAssigned_; // parâmetros 'out' atribuídos em TODOS os
                                      // caminhos até o ponto atual do fluxo
  std::string outWriteName_;          // nome em escrita SEM leitura prévia (LHS de
                                      // `=` puro ou argumento `out`): o checkExpr
                                      // do Ident correspondente não verifica leitura

  std::map<std::string, ClassInfo> classes_;
  // M10 (v0.44): slots virtuais globais (name/arity → índice) e contagem de
  // classes na hierarquia que declaram o slot (≥2 ⇒ há override)
  std::map<std::string, int> vslots_;
  std::map<int, int> vslotDeclCount_;
  std::map<std::string, EnumDecl*> enums_;
  std::vector<FunctionInfo> functions_;
  std::vector<VarDecl*> globals_;
  // M32: globais com inicializador, checados depois do layout de classes
  // (ver registerDeclarations): antes disso, `ci.ctors` estava vazio e
  // `new K(args)` em global era recusado por engano.
  std::vector<VarDecl*> globalsPendingInit_;
  std::vector<std::string> externLibs_; // FFI: libs acumuladas de `extern "lib"`

  // --- módulos e visibilidade ---
  std::set<std::string> modules_;              // módulos válidos (declarados + aliases)
  std::map<std::string, std::string> aliases_; // alias → módulo canônico
  std::map<std::string, std::vector<Decl*>> modDecls_; // módulo → decls do arquivo
  std::map<std::string, std::vector<std::string>> simpleClasses_; // simples → canônicos
  std::map<std::string, std::vector<std::string>> simpleEnums_;
  std::map<std::string, Type> typeAliases_;     // `using X = Tipo;` (alvo não-resolvido)
  std::map<std::string, std::string> reexports_; // 'Mod.membro' → alvo 'A.Nome' (public use)
  std::vector<std::string> aliasStack_;          // guarda anti-ciclo de aliases
  std::string curFile_;   // arquivo em análise (visibilidade internal)
  std::string curModule_; // módulo em análise
  std::string targetTriple_; // triple de compilação (--target)
  std::string targetOs_;     // OS alvo (--target-os)

  // --- escopos ---
  // v2 LANG-V2-003: valor compile-time tipado para CTFE determinístico
  struct CtVal {
    enum class Kind { Int, UInt, Float, Bool, Str, Array, Struct } kind = Kind::Int;
    long long i = 0;
    unsigned long long u = 0;
    double d = 0.0;
    std::string s;
    std::vector<CtVal> elems;
    std::map<std::string, CtVal> fields;
    std::string typeName;
    int bits = 64;

    bool isZero() const {
      switch (kind) {
        case Kind::Int: return i == 0;
        case Kind::UInt: return u == 0;
        case Kind::Float: return d == 0.0;
        case Kind::Bool: return i == 0;
        case Kind::Str: return s.empty();
        case Kind::Array: return elems.empty();
        case Kind::Struct: return fields.empty();
      }
      return true;
    }
    long long asSigned() const {
      switch (kind) {
        case Kind::Int: case Kind::Bool: return i;
        case Kind::UInt: return (long long)u;
        case Kind::Float: return (long long)d;
        default: return 0;
      }
    }
    unsigned long long asUnsigned() const {
      switch (kind) {
        case Kind::UInt: return u;
        case Kind::Int: case Kind::Bool: return (unsigned long long)i;
        case Kind::Float: return (unsigned long long)d;
        default: return 0;
      }
    }
    double asFloat() const {
      switch (kind) {
        case Kind::Float: return d;
        case Kind::Int: case Kind::Bool: return (double)i;
        case Kind::UInt: return (double)u;
        default: return 0.0;
      }
    }
  };
  struct CtState {
    static constexpr int kDefaultFuel = 100000;
    int fuel = kDefaultFuel;
    bool fuelExceeded = false;
    std::string errorMsg;
    enum class Flow { Normal, Return, Break, Continue } flow = Flow::Normal;
    std::optional<CtVal> returnVal;
  };
  using CtEnv = std::vector<std::map<std::string, CtVal>>;

  struct Scope {
    std::map<std::string, SymbolInfo> symbols;
    std::map<std::string, Type> varTypes; // tipo de cada variável
    std::map<std::string, StoragePolicy> policies;
    std::map<std::string, bool> isConst;
    // Valores de constantes conhecidos em compile-time. Usados para permitir
    // `const int X = ...; match (v) { X => ... }` sem transformar X em binding.
    std::map<std::string, long long> constVals;
    std::map<std::string, std::string> constStrVals;
    std::map<std::string, CtVal> constCtVals;
  };
  std::vector<Scope> scopes_;
  std::set<FunctionDecl*> checkedFns_;
  std::set<FunctionDecl*> checkingCompiletimeFns_;
  FunctionDecl* currentFunction_ = nullptr;
  ClassDecl* currentClass_ = nullptr;
  std::string currentClassBase_;
  std::vector<Type> catchTypes_; // pilha de tipos dos catch ativos (try/catch)
  std::set<std::string> movedVars_; // M10.4: posse transferida (use after move)
  int suppressDeprecationDepth_ = 0;
  bool isDeprecationSuppressed() const { return suppressDeprecationDepth_ > 0; }

  // helpers
  [[noreturn]] void error(int line, const std::string& msg);
  void warn(int line, const std::string& msg); // A10: warnings não-paramount
  void pushScope();
  void popScope();
  Scope& topScope() { return scopes_.back(); }
  bool lookup(const std::string& name, SymbolInfo& out, Type& typeOut,
              StoragePolicy* policy = nullptr, bool* isConst = nullptr,
              size_t* foundScope = nullptr);
SymbolInfo declareVar(const std::string& name, const Type& t, StoragePolicy policy,
                      bool isConst, int line, SymbolKind kind = SymbolKind::LocalVar,
                      bool atomic = false, bool isVolatile = false,
                      MemoryOrder memoryOrder = MemoryOrder::SeqCst);

  // passadas
  void registerDeclarations();
  void checkFunctions();
  void checkFunction(FunctionDecl* fn);
  void checkStatement(Stmt* s, const Type& returnType);
  void checkBlock(BlockStmt* b, const Type& returnType);
  Type checkExpr(Expr* e, const Type& expected = Type());
  Type checkCall(CallExpr* c, const Type& expected);
  Type checkFuncCall(CallExpr* c, const Type& funcType); // v0.95: callee é valor func
  Type checkLambda(LambdaExpr* l, const Type& expected); // v0.95: `(p) => corpo`
  // v0.95: coleta restrições de tipo p/ inferência de parâmetros (retorna por
  // parâmetro: lista de tipos candidatos). Parcial por desenho: tipos sem
  // restrição exigem anotação.
  void lambdaConstraints(Expr* e, const Expr* parent,
                         const std::map<std::string, size_t>& paramIdx,
                         const std::set<std::string>& shadow,
                         std::vector<std::vector<Type>>& out);
  void lambdaConstraintsStmt(Stmt* s,
                             const std::map<std::string, size_t>& paramIdx,
                             const std::set<std::string>& shadow,
                             std::vector<std::vector<Type>>& out);
  // v0.95: nomes de parâmetros referenciados numa subárvore (p/ propagação)
  void collectLambdaParams(Expr* e,
                           const std::map<std::string, size_t>& paramIdx,
                           const std::set<std::string>& shadow,
                           std::set<std::string>& out);
  Type checkAssign(AssignExpr* a);
  void checkNestedPattern(Pattern* p, const Type& want, int line);
  // Constantes em padrões de match: coleta o ambiente de constantes visíveis
  // (escopos externos primeiro), resolve `Mod.CONST` e extrai o valor de um
  // VarDecl const. Valores não conhecidos em compile-time viram erro.
  void collectConstEnv(std::map<std::string, long long>& env);
  bool resolveQualifiedConst(const std::string& path, int line,
                             long long& num, std::string& str,
                             bool& isString);
  bool readConstDecl(VarDecl* v, const std::string& label, int line,
                     long long& num, std::string& str, bool& isString);
  void checkNew(NewExpr* n);
  void checkArrayInit(Expr* init, const Type& target);
  Type checkMatch(MatchExpr* m, const Type& expected = Type(),
                  bool subjectChecked = false);
  // v2 (D4): sintetiza `match (e) { E.A => "A", E.B => "B", ... }` para que
  // print/toString/concat imprimam o NOME da variante em vez da tag. Reusa o
  // lowering de match (os dois backends já o implementam); aliases de valor
  // (dois nomes para a mesma tag) mantêm o primeiro nome.
  std::unique_ptr<Expr> makeEnumNameMatch(std::unique_ptr<Expr> subject,
                                          const Type& enumType, int line);
  std::unique_ptr<Expr> makeEnumFromStringMatch(std::unique_ptr<Expr> subject,
                                                const Type& enumType, int line);
  Type checkOptCtor(OptCtorExpr* o, const Type& expected);
  Type checkTry(TryExpr* t);
  Type checkOptMember(OptMemberExpr* om);
  Type checkOptIndex(OptIndexExpr* oi);
  Type checkCoalesce(CoalesceExpr* c);
  std::optional<Type> resolveContextualScalarType(const std::string& name) const;

  int findEnumEntry(const EnumDecl* en, const std::string& path) const;
  Type resolveType(const Type& t, int line);
  // A2 (interface como tipo): classe implementa a interface indicada pelo
  // nome canônico (template ou instância monomorfizada, ex. "main.Repo[i32]"),
  // seguindo a cadeia de herança. Exige type args resolvidos na declaração.
  bool implementsInterface(const std::string& clsCanon, const std::string& ifaceMangled) const;
  Type typeOfMember(ClassInfo& ci, const std::string& member, int* offsetOut);
  bool isFieldAtomic(ClassInfo& ci, const std::string& member); // + base
  MemoryOrder fieldMemoryOrder(ClassInfo& ci, const std::string& member); // + base
  // v0.46: enforcement de private/protected em membros de classe
  bool canAccessMember(const ClassInfo& ownerCi, Access acc);
  ClassInfo* findFieldOwner(ClassInfo& ci, const std::string& name); // + base
  bool isRefPolicyLocal(const std::string& name); // M10.4: move/double-free
  void checkGlobalRaceWrite(int line, const Expr* target); // M11.1: thread race
  // M11.7: NULL DEREF — estado possivelmente-null por local (Class/String)
  std::set<std::string> maybeNull_;
  void nullNoteAssign(const std::string& name, const Type& t, const Expr* value);
  int nullCondPolarity(const Expr* cond, std::string& name); // 0/1(!=)/2(==)
  void collectNullChecks(const Expr* cond,
                         std::set<std::string>& nonNullTrue,
                         std::set<std::string>& nullTrue,
                         std::set<std::string>& nonNullFalse,
                         std::set<std::string>& nullFalse);
  void checkNullDeref(const Expr* obj, const Type& objType, int line);
  // M11.8: LOCK DISCIPLINE / TOCTOU
  std::string lockObjName_;        // alvo Ident do lock corrente ("" se nenhum)
  bool lockBodyRead_ = false;      // corpo leu/escreveu campos do alvo?
  std::set<std::string> staleAfterLock_; // objetos com leitura sob lock vencida
  void noteLockAccess(const Expr* obj, int line);
  // M11.9: arena resetável — locais 'arena' da função + estado pós-reset
  std::set<std::string> arenaLocals_;
  std::set<std::string> arenaFreed_;
  void checkArenaUaf(const Expr* obj, int line);
  // v2 MEM-009 (BUG-V2-013): rastreamento estatico de nao-escape (arena/pool/scratch/stack Span)
  enum class EscapeOrigin { None = 0, Arena, Pool, Scratch, StackSpan };
  struct ScopedOriginInfo {
    EscapeOrigin origin = EscapeOrigin::None;
    int scopeDepth = 0;
    std::string sourceName;
  };
  std::unordered_map<std::string, ScopedOriginInfo> scopedOrigins_;
  int scratchDepth_ = 0;
  int scratchScopeDepth_ = 0;
  ScopedOriginInfo exprScopedOrigin(const Expr* e) const;
  ScopedOriginInfo exprScopedOriginForTarget(const Expr* e, const Type& targetType) const;
  void reportEscapeError(int line, const ScopedOriginInfo& info, const std::string& context);
  // v0.46 / v2 LANG-V2-003: funções `compiletime`/`const` — interpretador CTFE determinístico
  void ensureCompiletimeChecked(FunctionDecl* fn);
  void collectConstCtEnv(std::map<std::string, CtVal>& env);
  CtVal coerceCtVal(const CtVal& v, const Type& t) const;
  std::unique_ptr<Expr> ctValToExpr(const CtVal& v, const Type& t, int line);
  std::optional<CtVal> evalCompiletimeV(FunctionDecl* fn,
                                        const std::vector<CtVal>& args,
                                        int depth, CtState& st);
  std::optional<CtVal> evalCtExprV(Expr* e, CtEnv& env,
                                   FunctionDecl* fn, int depth, CtState& st);
  bool evalCtStmtV(Stmt* s, CtEnv& env, FunctionDecl* fn, int depth, CtState& st);
  bool evalCtBlockV(BlockStmt* b, CtEnv& env, FunctionDecl* fn, int depth, CtState& st,
                    bool pushScope = true);
  std::optional<long long> evalCompiletime(FunctionDecl* fn,
                                           const std::vector<long long>& args,
                                           int depth);
  std::optional<long long>
  evalCtExpr(Expr* e, std::map<std::string, long long>& env,
             FunctionDecl* fn, int depth);
  bool evalCtBlock(BlockStmt* b, std::map<std::string, long long>& env,
                   std::optional<long long>* result, FunctionDecl* fn,
                   int depth);
  void validateAtomicDecl(int line, const Type& t, bool atomic);
  PropInfo* findProperty(ClassInfo& ci, const std::string& name); // + base
  FunctionDecl* findMethod(ClassInfo& ci, const std::string& name, size_t argc,
                           int line = 0, const std::vector<Type>* explicitArgs = nullptr);
  FunctionDecl* findStructOp(const std::string& clsCanon, const std::string& opName,
                             const std::vector<Type>& argTypes, int line);
  FunctionDecl* findFunction(const std::string& name, size_t argc, int line);
  // `&fn`: procura por nome sem filtro de aridade (o ponteiro é para a
  // função inteira). Ambíguo se houver overloads visíveis.
  FunctionDecl* findFuncByNameAnyArity(const std::string& name, int line);
  // aridade com parâmetros opcionais: `argc` entre obrigatórios e total
  bool arityMatches(const FunctionDecl* fn, size_t argc) const;
  size_t requiredParams(const FunctionDecl* fn) const;
  void requireLvalue(Expr* e, const std::string& what);
  // --- atribuição definida para 'out' (SPEC §5.2) ---
  bool isOutParam(const SymbolInfo& si) const;
  std::string outDirectName(Expr* arg); // arg é Ident do `out` do fn atual ('' se não)
  void outReadCheck(int line, const std::string& name);
  void outMarkAssigned(const std::string& name);
  std::set<std::string> outIntersect(const std::set<std::string>& a,
                                     const std::set<std::string>& b) const;
  // v2 EDGE-005 (BUG-V2-014, BUG-V2-015, BUG-V2-016):
  // - alwaysReturns: garante return/throw/panic em todos os caminhos
  // - loopDepth_ / switchDepth_: valida break/continue fora de loop/switch
  // - uninitLocals_: definite assignment para locais escalares sem inicializador
  int loopDepth_ = 0;
  int switchDepth_ = 0;
  std::set<std::pair<size_t, std::string>> uninitLocals_;
  bool uninitWriteSuppress_ = false;
  bool alwaysReturns(const Stmt* s, bool includeLoopJumps = false) const;
  bool stmtListAlwaysReturns(const std::vector<std::unique_ptr<Stmt>>& stmts,
                             bool includeLoopJumps = false) const;
  bool stmtHasTopLevelBreak(const Stmt* s) const;
  void uninitMarkAssigned(const std::string& name);
  bool isAssignable(const Type& target, const Type& value) const;
  bool isStructType(const Type& t) const;
  bool isNumericBinary(const Type& a, const Type& b);
  Type commonNumeric(const Type& a, const Type& b);
  std::string typeName(const Type& t) const;

  // --- genéricos: monomorfização ---
  std::string typeKey(const Type& t) const;
  std::string argsKey(const std::vector<Type>& args) const;
  std::string mangleClassName(const std::string& canon, const std::vector<Type>& args) const;
  ClassInfo& instantiateClassInfo(const std::string& templateCanon,
                                  const std::vector<Type>& args, int line);
  FunctionDecl* genericFunctionInstance(FunctionDecl* tmpl,
                                        const std::vector<Type>& ownArgs, int line);
  FunctionDecl* methodInstance(FunctionDecl* tmpl, const std::string& ownerMangled,
                               const std::vector<std::pair<std::string, Type>>& classBinding,
                               const std::vector<Type>& ownArgs, int line);
  std::vector<Type> inferTypeArgs(FunctionDecl* tmpl,
                                  const std::vector<std::unique_ptr<Expr>>& args, int line);
  void checkConstraints(FunctionDecl* tmpl, const std::vector<Type>& args, int line);
  bool satisfiesConstraint(const Type& arg, const std::string& constraint);
  bool isSendableType(const Type& t); // M11.3: atravessa threads?
  // M10 (v0.44): polimorfismo — subsumption + dispatch virtual (público p/ codegen)
public:
  void validateSoaType(const Type& t, int line);
  int soaFieldBaseOffset(const std::string& structName, const std::string& fieldName, int capacity) const;
  int soaTotalBytes(const std::string& structName, int capacity) const;
  bool derivesFrom(const std::string& derivedCanon, const std::string& baseCanon) const;
  int vslotOf(const std::string& name, size_t arity) const;   // -1 se não virtual
  bool slotOverridden(int slot) const;                        // override em alguma derivada
  const ClassInfo* classInfo(const std::string& canon) const;
  FunctionDecl* findOverrideIn(const std::string& startCanon, int slot) const;
  std::vector<FunctionDecl*> buildVtable(const std::string& startCanon) const;
  void layoutClass(ClassInfo& ci);
  // derive em class/struct (v0.25.0): valida os traços e sintetiza os helpers
  // (equ_/cmp_/hash_/clone_ + métodos Equals/CompareTo/Hash/Clone se não-
  // genérica); chamada no layout (classes comuns) e em instantiateClassInfo
  void synthDerivedHelpers(ClassInfo& ci, bool toInstances);
  void synthEnumDerivedHelpers(EnumDecl* en);
  std::map<std::string, std::vector<FunctionDecl*>> genericFuncs_; // nome → templates
  std::map<std::string, FunctionDecl*> genericInstances_;          // chave → instância
  std::vector<FunctionDecl*> instancesPending_;                    // esperando checagem
  std::set<FunctionDecl*> instancesChecked_;
  int inLockDepth_ = 0; // `lock { }`: impede aninhamento e return/break/continue
  int inDeferDepth_ = 0; // dentro de `defer`: impede return
  int inSpawnDepth_ = 0; // `spawn`/`parallel`: sem captura de locals, sem exc/return
  bool inParallelForeach_ = false; // corpo de `parallel foreach`: vetos próprios
  struct SpawnCaptureFrame {
    size_t baseScope;
    std::vector<std::pair<std::string, Type>>* sink;
    bool isParallelForeach;
  };
  std::vector<SpawnCaptureFrame> spawnFrames_; // v2 BUG-V2-034: pilha de capturas transitivas em spawns aninhados
  // corpo de spawn-expressão (`task<T> t = spawn { return ...; }`):
  int inSpawnExpr_ = 0;        // dentro do corpo da task (return vira payload)
  Type* spawnPayload_ = nullptr; // lista o tipo inferido do `return`
  bool spawnPayloadSet_ = false; // já houve return neste corpo
  // v0.95 (lambdas): corpo de `(params) => ...` — captura por valor, return
  // vira o tipo de retorno inferido (mesmo desenho do spawn-expressão)
  int inLambdaDepth_ = 0;      // >0 dentro de corpo de lambda
  Type* lambdaReturn_ = nullptr;
  bool lambdaReturnSet_ = false;
  bool lambdaHadReturn_ = false; // corpo executou `return <valor>`
  size_t lambdaBaseScope_ = 0; // escopo onde a lambda começou (captura = fora dele)
  std::vector<std::pair<std::string, Type>>* lambdaCaptureSink_ = nullptr;
  std::vector<std::unique_ptr<Decl>> instancesKeep_;               // dono dos clones

  // diagnóstico "variável de OUTRA parte do parallel" (v0.22.8): cada parte é
  // uma tarefa com escopo próprio — uma pilha por nível de aninhamento guarda
  // os nomes declarados em cada parte (nome → índice da parte) para gerar a
  // dica amigável quando uma parte referencia a variável de uma irmã
  std::vector<std::map<std::string, int>> parallelSiblings_;
  std::vector<size_t> parallelPartStack_; // índice da parte em análise, por nível

  // módulos: qualificação e visibilidade
  std::string moduleKey(const std::string& name) const;   // alias→módulo canônico ('' inválido)
  bool isModulePrefix(const std::string& name) const;     // 'A' é prefixo de 'A.B'
  bool visibleFrom(const std::string& declModule, const std::string& declFile, Access access) const;
  std::string canonicalType(const std::string& dotted, int line); // 'A.B.Type'→canônico
  Type moduleTypeMember(const std::string& modKey, const std::string& member, int line);
  VarDecl* moduleGlobalVar(const std::string& modKey, const std::string& name, int line);
  FunctionDecl* moduleFunction(const std::string& modKey, const std::string& name,
                               size_t argc, int line);
  void validateDeps(); // 'depends on': dependências conhecidas e sem ciclos
};

} // namespace hphl