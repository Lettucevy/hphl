#include "irgen.h"
#include "types/types.h"
#include "stdlib/stdbuiltins.h"
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <iomanip>
#include <limits>
#include <set>

namespace hphl {

Irgen::Irgen(Semantic& sem, const std::string& filename, bool debug)
    : sem_(sem), filename_(filename), debug_(debug) {}

// ---------------------------------------------------------------------------
// Helper utilities
// ---------------------------------------------------------------------------
std::string Irgen::newLabel(const std::string& base) {
  return base + "." + std::to_string(labelCounter_++);
}

std::string Irgen::newTemp() {
  return "%t" + std::to_string(tempCounter_++);
}

void Irgen::emitNullCheck(const std::string& aPtr, const std::string& aWhat, int aLine) {
  // Fora de -O0/--null-checks não emitimos nada: um branch por acesso a campo
  // custa caro no caminho quente do IR otimizado.
  if (!nullChecks_) return;

  const int line = (aLine > 0) ? aLine : curLine_;

  std::string isNull = newTemp();
  out_ << "  " << isNull << " = icmp eq ptr " << aPtr << ", null\n";
  std::string okL = newLabel("null.ok");
  std::string failL = newLabel("null.fail");
  out_ << "  br i1 " << isNull << ", label %" << failL << ", label %" << okL << ", !prof !1\n";

  out_ << failL << ":\n";
  std::string what = aWhat;
  for (char& c : what)
    if (c == '\n' || c == '\r') c = ' '; // quebra de linha corromperia o literal
  std::string msg = (line > 0)
      ? ("NullReferenceError: " + what + " (" + filename_ + ":" + std::to_string(line) + ")")
      : ("NullReferenceError: " + what + " (" + filename_ + ")");
  auto lit = std::make_unique<HirStringLit>();
  lit->value = msg;
  lit->type = Type::makeString();
  std::string msgPtr = genHirStringLit(lit.get());
  out_ << "  call void @hphl_panic(ptr " << msgPtr << ")\n";
  out_ << "  unreachable\n";

  out_ << okL << ":\n";
}

static bool isFloatType(const Type& t) {
  return t.kind == Type::Kind::Float;
}

Irgen::OptionRepr Irgen::optionRepr(const Type& t) const {
  if (t.kind != Type::Kind::Option || !t.elem) return OptionRepr::TaggedStruct;
  const Type& e = *t.elem;
  if (e.kind == Type::Kind::Bool) return OptionRepr::BoolNiche;
  if ((e.kind == Type::Kind::Class && !isStructType(e)) ||
      e.kind == Type::Kind::String || e.kind == Type::Kind::List ||
      e.kind == Type::Kind::Map || e.kind == Type::Kind::Set || e.kind == Type::Kind::Func ||
      e.kind == Type::Kind::Ptr || e.kind == Type::Kind::Handle ||
      e.kind == Type::Kind::Channel || e.kind == Type::Kind::Task ||
      e.kind == Type::Kind::Mutex || e.kind == Type::Kind::Semaphore ||
      e.kind == Type::Kind::Event || e.kind == Type::Kind::Barrier) {
    return OptionRepr::PtrNiche;
  }
  return OptionRepr::TaggedStruct;
}

int Irgen::inlineRichEnumArity(const std::string& enumName) const {
  if (enumName.empty() || !sem_.isRichEnum(enumName)) return -1;
  auto it = sem_.enums().find(enumName);
  if (it == sem_.enums().end() || !it->second) return 0;
  size_t maxArity = 0;
  bool selfRec = false;
  for (const auto& en : it->second->entries) {
    if (en.params.size() > maxArity) maxArity = en.params.size();
    for (const auto& ep : en.params) {
      if (ep.type.name == enumName || ep.type.name == it->second->name) selfRec = true;
    }
  }
  if (maxArity > 0 && maxArity <= 4 && !selfRec) return (int)maxArity;
  return 0;
}

bool Irgen::richEnumSlotMayHoldRef(const std::string& enumName, int payloadIdx) const {
  auto it = sem_.enums().find(enumName);
  if (it == sem_.enums().end() || !it->second) return true;
  for (const auto& en : it->second->entries) {
    if (payloadIdx >= 0 && payloadIdx < (int)en.params.size()) {
      if (typeMayHoldRef(en.params[payloadIdx].type, 1)) return true;
    }
  }
  return false;
}

std::string Irgen::emitAdtTagI64(const std::string& val, const Type& t) {
  if (t.kind == Type::Kind::Option) {
    auto r = optionRepr(t);
    if (r == OptionRepr::PtrNiche) {
      std::string cmp = newTemp();
      out_ << "  " << cmp << " = icmp ne ptr " << val << ", null\n";
      std::string res = newTemp();
      out_ << "  " << res << " = zext i1 " << cmp << " to i64\n";
      return res;
    }
    if (r == OptionRepr::BoolNiche) {
      std::string cmp = newTemp();
      out_ << "  " << cmp << " = icmp ne i8 " << val << ", 0\n";
      std::string res = newTemp();
      out_ << "  " << res << " = zext i1 " << cmp << " to i64\n";
      return res;
    }
    std::string optTy = llvmType(t);
    std::string t8 = newTemp();
    out_ << "  " << t8 << " = extractvalue " << optTy << " " << val << ", 0\n";
    std::string t64 = newTemp();
    out_ << "  " << t64 << " = zext i8 " << t8 << " to i64\n";
    return t64;
  }
  if (t.kind == Type::Kind::Result) {
    std::string t8 = newTemp();
    out_ << "  " << t8 << " = extractvalue { i8, i64 } " << val << ", 0\n";
    std::string t64 = newTemp();
    out_ << "  " << t64 << " = zext i8 " << t8 << " to i64\n";
    return t64;
  }
  if (t.kind == Type::Kind::Enum && sem_.isRichEnum(t.name)) {
    int ar = inlineRichEnumArity(t.name);
    if (ar > 0) {
      std::string ety = llvmType(t);
      std::string tag = newTemp();
      out_ << "  " << tag << " = extractvalue " << ety << " " << val << ", 0\n";
      return tag;
    }
    std::string tag = newTemp();
    out_ << "  " << tag << " = load i64, ptr " << val << ", align 8\n";
    return tag;
  }
  std::string objPtr = val;
  if (!isPointerType(t)) {
    std::string pTmp = newTemp();
    out_ << "  " << pTmp << " = inttoptr " << llvmType(t) << " " << val << " to ptr\n";
    objPtr = pTmp;
  }
  std::string tagTmp = newTemp();
  out_ << "  " << tagTmp << " = load i64, ptr " << objPtr << ", align 8\n";
  return tagTmp;
}

std::string Irgen::emitOptionPayload(const std::string& val, const Type& optType, const Type& outType) {
  auto r = optionRepr(optType);
  if (r == OptionRepr::PtrNiche) {
    return convertForStore(val, optType.elem ? *optType.elem : outType, llvmType(outType));
  }
  if (r == OptionRepr::BoolNiche) {
    std::string dec = newTemp();
    out_ << "  " << dec << " = sub i8 " << val << ", 1\n";
    if (llvmType(outType) == "i1") {
      std::string b1 = newTemp();
      out_ << "  " << b1 << " = icmp ne i8 " << dec << ", 0\n";
      return b1;
    }
    return dec;
  }
  std::string optTy = llvmType(optType);
  std::string pay = newTemp();
  out_ << "  " << pay << " = extractvalue " << optTy << " " << val << ", 1\n";
  Type innerT = optType.elem ? *optType.elem : outType;
  return convertForStore(pay, innerT, llvmType(outType));
}

// ---------------------------------------------------------------------------
// Tipo HP-HL → tipo LLVM IR
// ---------------------------------------------------------------------------
std::string Irgen::llvmType(const Type& t) {
  if (t.isVector()) {
    int lanes = t.vectorLanes > 0 ? t.vectorLanes : 4;
    bool isFloatVec = (t.kind == Type::Kind::Float || (t.elem && t.elem->kind == Type::Kind::Float));
    std::string el = isFloatVec ? (t.bits <= 32 ? "float" : "double") : ("i" + std::to_string(t.bits > 0 ? t.bits : 32));
    return "<" + std::to_string(lanes) + " x " + el + ">";
  }
  switch (t.kind) {
    case Type::Kind::Void:    return "void";
    case Type::Kind::Int:
    case Type::Kind::UInt: {
      int bits = t.bits;
      if (bits == 0) bits = 64; // default for untyped integer literals
      if (bits <= 32) bits = 64; // x64 backend uses .quad (8-byte) for all int slots
      return "i" + std::to_string(bits);
    }
    case Type::Kind::Float: {
      if (t.bits == 16) return "half";
      if (t.bits == 32) return "float";
      if (t.bits >= 128) return "fp128";
      return "double";
    }
    case Type::Kind::Bool: {
      if (t.bits == 1) return "i1";
      return "i8";
    }
    case Type::Kind::Char: {
      if (t.bits == 16) return "i16";
      if (t.bits == 32) return "i32";
      return "i8";
    }
    case Type::Kind::String:  return "ptr";
    case Type::Kind::Class:   return "ptr";
    case Type::Kind::Enum: {
      int ar = inlineRichEnumArity(t.name);
      if (ar > 0) return "{ i64, [" + std::to_string(ar) + " x i64] }";
      if (ar == 0) return "ptr";
      return "i64";
    }
    case Type::Kind::Array:
    case Type::Kind::List:
    case Type::Kind::Map:     return "ptr";
    case Type::Kind::Set:     return "ptr";
    case Type::Kind::Tuple: {
      if (t.tupleElems.empty()) return "i8";
      std::string s = "{ ";
      for (size_t i = 0; i < t.tupleElems.size(); i++) {
        if (i) s += ", ";
        s += llvmType(t.tupleElems[i]);
      }
      s += " }";
      return s;
    }
    case Type::Kind::Span:    return "{ ptr, i64 }";
    case Type::Kind::Option: {
      auto r = optionRepr(t);
      if (r == OptionRepr::PtrNiche) return "ptr";
      if (r == OptionRepr::BoolNiche) return "i8";
      std::string inner = (t.elem && t.elem->kind != Type::Kind::Void) ? llvmType(*t.elem) : "i64";
      return "{ i8, " + inner + " }";
    }
    case Type::Kind::Result:  return "{ i8, i64 }";
    case Type::Kind::Task:    return "ptr";
    case Type::Kind::Channel: return "ptr";
    case Type::Kind::Func:    return "ptr"; // v0.95: closure box {code, env}
    case Type::Kind::Mutex:
    case Type::Kind::Semaphore:
    case Type::Kind::Event:
    case Type::Kind::Barrier: return "ptr";
    default:                  return "ptr";
  }
}

std::string Irgen::broadcastToVector(const std::string& scalarVal, const Type& scalarType, const Type& vecType) {
  std::string vecTy = llvmType(vecType);
  bool isFloatVec = (vecType.kind == Type::Kind::Float || (vecType.elem && vecType.elem->kind == Type::Kind::Float));
  std::string elTy = isFloatVec ? (vecType.bits <= 32 ? "float" : "double") : ("i" + std::to_string(vecType.bits > 0 ? vecType.bits : 32));
  std::string conv = convertForStore(scalarVal, scalarType, elTy);
  std::string ins = newTemp();
  out_ << "  " << ins << " = insertelement " << vecTy << " undef, " << elTy << " " << conv << ", i32 0\n";
  int lanes = vecType.vectorLanes > 0 ? vecType.vectorLanes : 4;
  std::string mask = "<";
  for (int i = 0; i < lanes; i++) {
    if (i > 0) mask += ", ";
    mask += "i32 0";
  }
  mask += ">";
  std::string maskTy = "<" + std::to_string(lanes) + " x i32>";
  std::string shuf = newTemp();
  out_ << "  " << shuf << " = shufflevector " << vecTy << " " << ins << ", " << vecTy << " undef, " << maskTy << " " << mask << "\n";
  return shuf;
}

std::string Irgen::llvmReturnType(const Type& t) {
  return llvmType(t);
}

std::string Irgen::llvmFfiType(const Type& t) const {
  switch (t.kind) {
    case Type::Kind::Void:
      return "void";
    case Type::Kind::Float: {
      if (t.bits == 16) return "half";
      if (t.bits == 32) return "float";
      if (t.bits >= 128) return "fp128";
      return "double";
    }
    case Type::Kind::Bool:
    case Type::Kind::Char:
      return "i8";
    case Type::Kind::Int:
    case Type::Kind::UInt: {
      int sz = typeSizeC(t);
      if (sz <= 1) return "i8";
      if (sz <= 2) return "i16";
      if (sz <= 4) return "i32";
      return "i64";
    }
    case Type::Kind::Enum: {
      int sz = typeSizeC(t);
      if (sz <= 1) return "i8";
      if (sz <= 2) return "i16";
      if (sz <= 4) return "i32";
      return "i64";
    }
    case Type::Kind::Class: {
      if (isStructType(t)) {
        int sz = structSize(t);
        if (sz == 1) return "i8";
        if (sz == 2) return "i16";
        if (sz == 4) return "i32";
        if (sz == 8) return "i64";
      }
      return "ptr";
    }
    case Type::Kind::Ptr:
    case Type::Kind::String:
    case Type::Kind::Task:
      return "ptr";
    default:
      return "ptr";
  }
}

std::string Irgen::llvmCallingConvPrefix(CallingConv cc) const {
  const std::string& triple = sem_.targetTriple();
  bool isX86 = triple.empty() || triple.find("x86_64") != std::string::npos ||
               triple.find("i686") != std::string::npos || triple.find("i386") != std::string::npos;
  switch (cc) {
    case CallingConv::Cdecl: return "ccc ";
    case CallingConv::Stdcall: return isX86 ? "x86_stdcallcc " : "";
    case CallingConv::Fastcall: return isX86 ? "x86_fastcallcc " : "";
    case CallingConv::Win64: return isX86 ? "win64cc " : "";
    case CallingConv::SysV64: return isX86 ? "x86_64_sysvcc " : "";
    default: return "";
  }
}

bool Irgen::isFfiSigned(const Type& t) const {
  if (t.kind == Type::Kind::Int) return true;
  if (t.kind == Type::Kind::Enum) {
    if (t.elem && t.elem->kind == Type::Kind::UInt) return false;
    return true;
  }
  return false;
}

// Tipo do campo na LARGURA DO LAYOUT C (para struct [layout(C)]).
//
// `llvmType` devolve o slot do IR (i64 para todo inteiro) — que e o tamanho
// real do campo num struct normal do HP-HL, mas NAO num struct [layout(C)],
// onde um u32 ocupa 4 bytes. Carregar i64 de um campo de 4 bytes le o
// vizinho junto e, se o campo nao estiver alinhado a 8, e um load
// desalinhado (UB).
//
// A largura vem de typeSizeC, que e a mesma fonte do layout (semantic.cpp:
// layoutClass usa typeSizeC + typeAlignC para [layout(C)]).
//
// Espelha codegen/expr_hir.cpp (x64): movzbl / movzwl / movl / movq.
std::string Irgen::llvmCFieldType(const Type& t) {
  if (t.isVector()) {
    int lanes = t.vectorLanes > 0 ? t.vectorLanes : 4;
    bool isFloatVec = (t.kind == Type::Kind::Float || (t.elem && t.elem->kind == Type::Kind::Float));
    std::string el = isFloatVec ? (t.bits <= 32 ? "float" : "double")
                                : ("i" + std::to_string(t.bits > 0 ? t.bits : 32));
    return "<" + std::to_string(lanes) + " x " + el + ">";
  }
  switch (t.kind) {
    case Type::Kind::Float:
      return t.bits <= 32 ? "float" : "double";
    case Type::Kind::Bool:
    case Type::Kind::Char:
    case Type::Kind::Int:
    case Type::Kind::UInt: {
      int sz = typeSizeC(t);
      if (sz <= 1) return "i8";
      if (sz <= 2) return "i16";
      if (sz <= 4) return "i32";
      return "i64";
    }
    case Type::Kind::Enum: {
      if (sem_.isRichEnum(t.name)) return llvmType(t);
      int sz = typeSizeC(t);
      if (sz <= 1) return "i8";
      if (sz <= 2) return "i16";
      if (sz <= 4) return "i32";
      return "i64";
    }
    case Type::Kind::Span:
      return "{ ptr, i64 }";
    case Type::Kind::Tuple:
    case Type::Kind::Option:
    case Type::Kind::Result:
      return llvmType(t);
    // Todo o resto (String, Class, List, Map, Option, Result, Task,
    // Ptr, Handle, Func, Array) e ponteiro de 8 bytes no layout C.
    default:
      return "ptr";
  }
}

std::string Irgen::llvmFieldType(const Type& t) {
  if (t.isVector()) {
    int lanes = t.vectorLanes > 0 ? t.vectorLanes : 4;
    bool isFloatVec = (t.kind == Type::Kind::Float || (t.elem && t.elem->kind == Type::Kind::Float));
    std::string el = isFloatVec ? (t.bits <= 32 ? "float" : "double") : ("i" + std::to_string(t.bits > 0 ? t.bits : 32));
    return "<" + std::to_string(lanes) + " x " + el + ">";
  }
  switch (t.kind) {
    case Type::Kind::Int:
    case Type::Kind::UInt: {
      int bits = t.bits;
      if (bits <= 8) return "i8";
      if (bits <= 16) return "i16";
      if (bits <= 32) return "i32";
      return "i64";
    }
    case Type::Kind::Float: {
      if (t.bits <= 16) return "half";
      if (t.bits <= 32) return "float";
      if (t.bits >= 128) return "fp128";
      return "double";
    }
    case Type::Kind::Bool: {
      if (t.bits == 1) return "i1";
      return "i8";
    }
    case Type::Kind::Char: {
      if (t.bits == 16) return "i16";
      if (t.bits == 32) return "i32";
      return "i8";
    }
    case Type::Kind::Enum: {
      int bits = t.bits > 0 ? t.bits : 32;
      if (bits <= 8) return "i8";
      if (bits <= 16) return "i16";
      if (bits <= 32) return "i32";
      return "i64";
    }
    default:
      return llvmType(t);
  }
}

// Returns the LLVM type string for a pointer to the given type string.
// For opaque pointer mode: "ptr" -> "ptr" (not "ptr*"), "i64" -> "i64*"
static std::string ptrTo(const std::string& ty) {
  return (ty == "ptr" || ty.find('{') != std::string::npos || ty.find('<') != std::string::npos) ? "ptr" : (ty + "*");
}

// true se o tipo LLVM é um ponteiro (opaque "ptr" ou legacy "i8*"/"%X*")
static bool isPtrStr(const std::string& ty) {
  return ty == "ptr" || ty.find('*') != std::string::npos;
}
// tamanho em bytes do espaço ocupado por um global (array: bytes totais)
static long long globalSizeBytes(const Type& t) {
  return typeSize(t);
}

// true se o expr indexado é um ARRAY GLOBAL: os globais são blocos
// empacotados ([N x i8]) — o elemento de sub-array é contíguo (endereço),
// diferente dos arrays locais/heap (elementos são ponteiros de 8 bytes)
static bool isGlobalArrayObject(const HirExpr* e) {
  if (!e) return false;
  if (e->kind == HirExprKind::Var) {
    const HirVar* v = static_cast<const HirVar*>(e);
    return v->isGlobal && v->type.kind == Type::Kind::Array;
  }
  if (e->kind == HirExprKind::Member) {
    const HirMember* m = static_cast<const HirMember*>(e);
    return m->isGlobalRef && m->resolvedGlobal &&
           m->resolvedGlobal->type.kind == Type::Kind::Array;
  }
  return false;
}

// stride (em bytes) do elemento num array: sub-array local/heap = ponteiro
// (8), sub-array global = linha empacotada; escalar = size do tipo
long long Irgen::arrayElementStride(const HirExpr* object, const Type& elemType) const {
  if (elemType.kind == Type::Kind::Array)
    return isGlobalArrayObject(object) ? globalSizeBytes(elemType) : 8;
  if (object && object->type.kind == Type::Kind::List && object->type.elem)
    return sem_.listElemSizeOf(*object->type.elem);
  if (object && object->type.kind == Type::Kind::Span && object->type.elem)
    return sem_.spanElemStrideOf(*object->type.elem);
  // Array FIXED (inline dentro do struct, layout C): o elemento tem a
  // LARGURA DO C (u32 = 4 bytes), nao o slot i64 do IR. Sem isto,
  // `fixed u32 X[8]` dentro de um struct [layout(C)] usava stride 8 e
  // escrevia 8 bytes por elemento — passando do fim do bloco de 36 bytes
  // (heap out-of-bounds).
  //
  // Espelha codegen/expr_hir.cpp (x64): `ex->object->type.isFixed ?
  // typeSizeC(elem) : typeSize(elem)`.
  if (object && object->type.elem)
    return typeSizeC(*object->type.elem);
  return typeSizeC(elemType);
}

// Comprimento constante de um array, para o bounds check. Devolve -1 quando o
// tamanho não é conhecido estaticamente, caso em que o check é omitido em vez
// de gerar alarmes falsos.
static long long arrayConstLen(const HirExpr* obj) {
  if (!obj || obj->type.kind != Type::Kind::Array) return -1;
  if (obj->type.arraySize < 0) return -1;
  return obj->type.arraySize;
}

// resolve o nome canônico da classe (ownerClass pode vir como nome simples,
// ex. "Ponto"; o canônico é "main.Ponto")
std::string Irgen::canonClassName(const std::string& ownerClass) const {
  const auto& cls = sem_.classes();
  if (cls.count(ownerClass)) return ownerClass;
  for (const auto& [k, ci] : cls) {
    if (ci.decl && ci.decl->name == ownerClass) return k;
  }
  return ownerClass;
}

std::string Irgen::fnLabel(FunctionDecl* fn) {
  if (fnLabels_.count(fn)) return fnLabels_[fn];
  if (fn->isExtern) {
    // FFI: símbolo bruto (ex: @MessageBoxA)
    std::string mangled = "@" + fn->name;
    fnLabels_[fn] = mangled;
    return mangled;
  }
  // overload por arity: aridade declarada no label (ver Codegen::fnLabel)
  std::string name = fn->name + "." + std::to_string(fn->params.size());
  if (fn->isOperator && !fn->opOverloadTag.empty()) name += "." + fn->opOverloadTag;
  if (fn->isMethod) name = "method." + fn->ownerClass + "." + name;
  else if (fn->isEnumMethod) name = "enum." + fn->ownerEnum + "." + name;
  if (fn->isEntryPoint) name = "main";
  std::string mangled = "@" + name;
  fnLabels_[fn] = mangled;
  return mangled;
}

// Literal de ponto flutuante para o IR, em hex dos bits.
//
// `std::to_string(double)` tem 6 casas DECIMAIS: 3.141592653589793 saía
// "3.141593" e 1.0e-7 saía "0.000000" — o literal com expoente sumia. Só o
// inicializador de GLOBAL usava essa forma (o literal de HIR já ia por
// union+bitcast, ver genHirFloatLit), então `const double PI = 3.14159...;`
// ficava 8 dígitos errado no llvm e certo no x64, em silêncio: nenhuma suite
// tinha constante double com mais de 6 dígitos, e nenhuma mede ângulo.
//
// Divergência dessa natureza é pior que erro: ela quebra promessa de
// determinismo (mesmo fonte, mesmo arquivo de saída) e ninguém vê, porque o
// número continua plausível.
//
// A forma 0x<16 hex> é o bit pattern, que round-tripa qualquer double. Para
// constante do tipo `float` o IR também espera 16 dígitos (o valor promovido a
// double, que é o que a promotion float->double produz exatamente): emitir
// 0x%08X de float gera "floating point constant invalid for type".
static std::string doubleIrLit(double v) {
  union { double d; uint64_t i; } u;
  u.d = v;
  char buf[32];
  snprintf(buf, sizeof(buf), "0x%016llX", (unsigned long long)u.i);
  return std::string(buf);
}

bool Irgen::isPointerType(const Type& t) {
  if (t.kind == Type::Kind::Option) return optionRepr(t) == OptionRepr::PtrNiche;
  if (t.kind == Type::Kind::Enum) return inlineRichEnumArity(t.name) == 0;
  return t.isPointer() ||
         t.kind == Type::Kind::List ||
         t.kind == Type::Kind::Array ||
         t.kind == Type::Kind::Task ||
         t.kind == Type::Kind::Channel ||
         t.kind == Type::Kind::Mutex ||
         t.kind == Type::Kind::Semaphore ||
         t.kind == Type::Kind::Event ||
         t.kind == Type::Kind::Barrier;
}

std::string Irgen::llvmBinOp(BinOp op, const Type& t) {
  bool isFloat = t.kind == Type::Kind::Float || (t.isVector() && t.elem && t.elem->kind == Type::Kind::Float);
  bool isUnsigned = t.kind == Type::Kind::UInt;
  const char* fmf = (t.mathPolicy == MathPolicy::Fast)   ? " fast"
                  : (t.mathPolicy == MathPolicy::Strict) ? ""
                                                         : " nnan ninf nsz contract";
  switch (op) {
    case BinOp::Add: return isFloat ? (std::string("fadd") + fmf) : "add";
    case BinOp::Sub: return isFloat ? (std::string("fsub") + fmf) : "sub";
    case BinOp::Mul: return isFloat ? (std::string("fmul") + fmf) : "mul";
    case BinOp::Div:
      if (isFloat) return std::string("fdiv") + fmf;
      return isUnsigned ? "udiv" : "sdiv";
    case BinOp::Mod:
      if (isFloat) return std::string("frem") + fmf;
      return isUnsigned ? "urem" : "srem";
    case BinOp::BitAnd: return "and";
    case BinOp::BitOr:  return "or";
    case BinOp::BitXor: return "xor";
    case BinOp::Shl:    return "shl";
    case BinOp::Shr:    return isUnsigned ? "lshr" : "ashr";
    default: return "";
  }
}

// Returns true if a string is an LLVM IR constant literal (not an SSA register)
inline bool isConstantOperand(const std::string& s) {
  // SSA values start with '%'
  if (!s.empty() && s[0] == '%') return false;
  // null pointer
  if (s == "null") return true;
  // endereço de global: constante de ponteiro
  if (!s.empty() && s[0] == '@') return true;
  // numeric constants: "42", "0x1p+0", etc.
  if (!s.empty() && (isdigit(s[0]) || s.find("0x") == 0)) return true;
  // typed constants: "i32 42", "float 0x..."
  if (s.size() >= 2 && s[0] == 'i') return true;
  if (s.find("float") == 0) return true;
  if (s.find("double") == 0) return true;
  if (s.find("true") == 0 || s.find("false") == 0) return true;
  // call sites (e.g. "call i64 @hphl_clock_ns()")
  if (s.find("call") == 0) return true;
  return false;
}

// Format an LLVM IR instruction operand:
// - For instructions like add/sub/icmp: registers use "%reg", constants use "type value"
// - For call args: always include type prefix
inline std::string llvmInstrOperand(const std::string& value, const std::string& type) {
  if (isConstantOperand(value)) return type + " " + value;
  return value;
}

// true se a expressão HIR produz i1 (comparações, !, and/or mistos)
static bool exprProducesI1(const HirExpr* e);

// Coerce um argumento booleano para o tipo do parametro.
//
// O HPHL guarda bool em 1 byte (i8 no LLVM), mas uma COMPARACAO produz i1.
// Passar i1 direto para um parametro i8 quebra o LLVM: "'%t' defined with
// type 'i1' but expected 'i8'". O x64 nao sentia (o bool ocupava um byte);
// o llvm sim.
//
// Este helper e o LUGAR UNICO da coercia. Antes ele existia so no caminho
// de chamada comum, e o caminho do CONSTRUTOR (genHirNew) ficava de fora:
// `new Light(..., false)` e `new PostProcessVolume(x == 1)` quebravam so
// no backend llvm, com o x64 passando limpinho.
std::string Irgen::coerceBoolArg(const std::string& arg, const HirExpr* argExpr,
                                 const Type& paramType) {
  if (!argExpr) return arg;
  bool argIsI1 = exprProducesI1(argExpr);
  if (!argIsI1 && argExpr->type.kind != Type::Kind::Bool) return arg;

  std::string srcTy = argIsI1 ? "i1" : "i8";
  std::string target = llvmType(paramType);
  if (target != "i1" && target != "i8" && target != "i16" &&
      target != "i32" && target != "i64") {
    target = "i8";
  }
  if (srcTy == target) return arg;

  // zext ALARGA, trunc ESTREITA. Um trunc para um tipo maior e IR invalido
  // ("invalid cast opcode for cast from 'i8' to 'i64'").
  auto widthOf = [](const std::string& ty) -> int {
    if (ty == "i1") return 1;
    if (ty == "i8") return 8;
    if (ty == "i16") return 16;
    if (ty == "i32") return 32;
    if (ty == "i64") return 64;
    return 0;
  };
  int sw = widthOf(srcTy);
  int tw = widthOf(target);
  if (sw == 0 || tw == 0) return arg;

  std::string ext = newTemp();
  if (tw > sw) {
    out_ << "  " << ext << " = zext " << srcTy << " " << arg << " to " << target << "\n";
  } else {
    out_ << "  " << ext << " = trunc " << srcTy << " " << arg << " to " << target << "\n";
  }
  return ext;
}

static bool exprProducesI1(const HirExpr* e) {
  if (!e) return false;
  if (e->kind == HirExprKind::Unary)
    return static_cast<const HirUnary*>(e)->op == UnOp::Not;
  if (e->kind == HirExprKind::Binary) {
    auto* b = static_cast<const HirBinary*>(e);
    if (b->op == BinOp::Eq || b->op == BinOp::Ne || b->op == BinOp::Lt ||
        b->op == BinOp::Gt || b->op == BinOp::Le || b->op == BinOp::Ge)
      return true;
    // M11-prep: And/Or SEMPRE produz i8 no irgen (o emissor normaliza os
    // operandos para i8 antes do and/or) — antes retornava true quando
    // algum operando era comparação, gerando zext i1 sobre valor i8
    // (`a || b || c`). Descoberto pelo demo Snake no wasm32.
  }
  return false;
}

// valor i64 (ponteiro cru materializado) -> ptr, como temp SSA
inline std::string toRawPtr(const std::string& v) {
  return "inttoptr i64 " + v + " to ptr";
}

// Always include type (for call arguments)
inline std::string llvmCallOperand(const std::string& value, const std::string& type) {
  return type + " " + value;
}

// true quando a expressão é uma chamada de builtin da std cujo retorno é um
// ponteiro cru (`ptr` opaco, sem tag de GC). Nesse caso o irgen materializa o
// valor como i64 — o HIR não tem tipo de ponteiro para o retorno do builtin —
// então quem precisar de um operando `ptr` tem que converter na fronteira.
static bool runtimeCallReturnsRawPtr(const HirExpr* e) {
  if (!e || e->kind != HirExprKind::Call) return false;
  const HirCall* c = static_cast<const HirCall*>(e);
  if (c->kind != HirCallKind::Runtime) return false;
  for (auto& b : stdBuiltinTable())
    if (c->runtimeName == b.symbol && b.params.size() == c->args.size())
      return b.ret == SBType::Ptr;
  return false;
}

// ---------------------------------------------------------------------------
// Top-level generation
// ---------------------------------------------------------------------------
std::string Irgen::generate() {
  out_ << "; ModuleID = '" << filename_ << "'\n";
  out_ << "source_filename = \"" << filename_ << "\"\n";
  out_ << "target datalayout = \"e-m:w\"\n";
  out_ << "target triple = \"x86_64-pc-windows-msvc\"\n\n";

  // declare external runtime functions we use
  out_ << "; external runtime declarations\n";
  out_ << "declare void @hphl_print_int(i64) nounwind\n";
  out_ << "declare void @hphl_print_uint(i64) nounwind\n";
  out_ << "declare void @hphl_print_float(double) nounwind\n";
  out_ << "declare void @hphl_print_bool(i64) nounwind\n";
  out_ << "declare void @hphl_print_char(i64) nounwind\n";
  out_ << "declare void @hphl_print_string(ptr nocapture readonly) nounwind\n";
  out_ << "declare void @hphl_panic(ptr) cold noreturn\n";
  // Localização de erro: um store de i32 por statement (barato) num global
  // cujo ponteiro é registrado uma vez no runtime. O runtime anexa
  // "arquivo:linha" às mensagens de bounds/null check e panic.
  out_ << "declare void @hphl_err_register(ptr, ptr) nounwind\n";
  out_ << "declare void @hphl_register_fn_symbols(i64, ptr, ptr) nounwind\n";
  out_ << "declare void @hphl_err_set_location(ptr, i32) nounwind\n";
  out_ << "declare void @hphl_array_check(i64, i64) cold noreturn\n";
  {
    // Nome do arquivo como constant global. Evitamos c"..." (escape de
    // backslash é sutil) usando i8 por elemento — a forma que o parser
    // aceita em todas as versões do LLVM sem ambiguidade.
    out_ << "@.hphl_err_file = internal constant [";
    out_ << (filename_.size() + 1) << " x i8] [";
    for (size_t k = 0; k < filename_.size(); k++)
      out_ << "i8 " << (int)(unsigned char)filename_[k] << ", ";
    out_ << "i8 0]\n";
  }
  out_ << "@.hphl_err_line = internal global i32 0\n";
  out_ << "declare i64 @hphl_clock_ns() willreturn nounwind\n";
  // M12.0: declares da biblioteca padrão geradas do registro
  {
    std::set<std::string> declared;
    for (auto& sb : stdBuiltinTable()) {
      if (!declared.insert(sb.symbol).second) continue;  // dedup (char_at/charAt → mesmo símbolo)
      std::string sig = sb.symbol;
      sig += "(";
      for (size_t i = 0; i < sb.params.size(); i++) {
        if (i) sig += ", ";
        switch (sb.params[i]) {
          case SBType::Int: sig += "i64"; break;
          case SBType::Int64: sig += "i64"; break;
          case SBType::Float: sig += "double"; break;
          case SBType::Str: sig += "ptr"; break;
          case SBType::Bool: sig += "i64"; break;
          case SBType::List: sig += "ptr"; break;
          case SBType::ListInt: sig += "ptr"; break;
          case SBType::Ptr: sig += "ptr"; break;
          case SBType::Void: sig += "void"; break;
        }
      }
      sig += ")";
      std::string retTy;
      switch (sb.ret) {
        case SBType::Int: retTy = "i64"; break;
        case SBType::Int64: retTy = "i64"; break;
        case SBType::Float: retTy = "double"; break;
        case SBType::Str: retTy = "ptr"; break;
        case SBType::Bool: retTy = "i64"; break;
        case SBType::List: retTy = "ptr"; break;
        case SBType::ListInt: retTy = "ptr"; break;
        case SBType::Ptr: retTy = "ptr"; break;
        case SBType::Void: retTy = "void"; break;
      }
      std::string attrs = "";
      if (sb.symbol == "hphl_tan" || sb.symbol == "hphl_asin" || sb.symbol == "hphl_acos" ||
          sb.symbol == "hphl_atan" || sb.symbol == "hphl_atan2" || sb.symbol == "hphl_fmod" ||
          sb.symbol == "hphl_abs_i64" || sb.symbol == "hphl_min_i64" || sb.symbol == "hphl_max_i64" ||
          sb.symbol == "hphl_sin" || sb.symbol == "hphl_cos" || sb.symbol == "hphl_pow" ||
          sb.symbol == "hphl_exp" || sb.symbol == "hphl_log" || sb.symbol == "hphl_log2" ||
          sb.symbol == "hphl_exp2" || sb.symbol == "hphl_floor" ||
          sb.symbol == "hphl_ceil" || sb.symbol == "hphl_trunc" || sb.symbol == "hphl_round" ||
          sb.symbol == "hphl_abs_f64" || sb.symbol == "fmin" || sb.symbol == "fmax") {
        attrs = " willreturn nounwind readnone";
      }
      out_ << "declare " << retTy << " @" << sig << attrs << "\n";
    }
  }
  out_ << "declare double @llvm.sqrt.f64(double) willreturn nounwind readnone\n";
  out_ << "declare double @llvm.cos.f64(double) willreturn nounwind readnone\n";
  out_ << "declare double @llvm.sin.f64(double) willreturn nounwind readnone\n";
  out_ << "declare double @llvm.pow.f64(double, double) willreturn nounwind readnone\n";
  out_ << "declare double @llvm.exp.f64(double) willreturn nounwind readnone\n";
  out_ << "declare double @llvm.log.f64(double) willreturn nounwind readnone\n";
  out_ << "declare double @llvm.log2.f64(double) willreturn nounwind readnone\n";
  out_ << "declare double @llvm.exp2.f64(double) willreturn nounwind readnone\n";
  out_ << "declare double @llvm.floor.f64(double) willreturn nounwind readnone\n";
  out_ << "declare double @llvm.ceil.f64(double) willreturn nounwind readnone\n";
  out_ << "declare double @llvm.trunc.f64(double) willreturn nounwind readnone\n";
  out_ << "declare double @llvm.round.f64(double) willreturn nounwind readnone\n";
  out_ << "declare double @llvm.fabs.f64(double) willreturn nounwind readnone\n";
  out_ << "declare double @llvm.minnum.f64(double, double) willreturn nounwind readnone\n";
  out_ << "declare double @llvm.maxnum.f64(double, double) willreturn nounwind readnone\n";
  out_ << "declare i64 @llvm.abs.i64(i64, i1 immarg) willreturn nounwind readnone\n";
  out_ << "declare i64 @llvm.smin.i64(i64, i64) willreturn nounwind readnone\n";
  out_ << "declare i64 @llvm.smax.i64(i64, i64) willreturn nounwind readnone\n";
  out_ << "declare void @hphl_arena_reset(ptr)\n";
  out_ << "declare noalias ptr @malloc(i64)\n";
  out_ << "declare noalias ptr @calloc(i64, i64)\n";
  // M33/v2 Fase 1 (LLVM+GC): alocacao rastreada (era calloc cru, sem GC)
  out_ << "declare noalias ptr @hphl_shared_alloc(i64) nounwind\n";
  out_ << "declare noalias ptr @hphl_shared_alloc_typed(i64, i32) nounwind\n";
  out_ << "declare noalias ptr @hphl_gc_alloc_array(i64) nounwind\n";
  out_ << "declare i32 @hphl_set_class_desc(i32, i32, ptr) nounwind\n";
  // M33/v2 Fase 2: roots transientes (batch por enderecos)
  out_ << "declare void @hphl_gc_register_addrs(ptr, i32) nounwind\n";
  out_ << "declare void @hphl_gc_add_roots_batch(ptr, i32) nounwind\n";
  out_ << "declare void @hphl_gc_pop_roots(i32) nounwind\n";
  out_ << "declare void @hphl_gc_push_root1(ptr) nounwind\n";
  out_ << "declare void @hphl_gc_push_root2(ptr, ptr) nounwind\n";
  out_ << "declare void @hphl_gc_push_root3(ptr, ptr, ptr) nounwind\n";
  out_ << "declare void @hphl_gc_pop_roots1() nounwind\n";
  out_ << "declare void @hphl_gc_pop_roots2() nounwind\n";
  out_ << "declare void @hphl_gc_pop_roots3() nounwind\n";
  out_ << "declare void @hphl_gc_frame_push(ptr, i32) nounwind\n";
  out_ << "declare void @hphl_gc_frame_pop() nounwind\n";
  out_ << "declare void @hphl_init_args(i32, ptr) nounwind\n";
  // M33/v2 Fase 3: scope-end releases
  out_ << "declare i64 @hphl_shared_release(ptr) nounwind\n";
  out_ << "declare void @hphl_list_free(ptr) nounwind\n";
  out_ << "declare void @hphl_pool_free(ptr, i64) nounwind\n";
  out_ << "declare void @free(ptr) nounwind\n";
  // M33/v2 Fase 4: write barrier + inline safepoints cooperativos
  out_ << "@hphl_gc_stw_flag = external global i32\n";
  out_ << "declare void @hphl_gc_safepoint_slow() cold nounwind\n";
  out_ << "declare void @hphl_write_barrier(ptr nocapture, ptr nocapture) nounwind\n";
  out_ << "declare void @hphl_write_barrier_slow(ptr nocapture, ptr nocapture) cold nounwind\n";
  out_ << "declare noalias ptr @hphl_channel_new(i64) nounwind\n";
  out_ << "declare void @hphl_bounds_check(i64, i64) cold noreturn\n";
  out_ << "declare void @hphl_overflow_check(i64, i64, i64) nounwind\n";
  // strings
  out_ << "declare i64 @hphl_str_char_index(ptr nocapture readonly, i64) willreturn nounwind memory(read)\n";
  out_ << "declare i64 @hphl_str_eq(ptr nocapture readonly, ptr nocapture readonly) willreturn nounwind memory(read)\n";
  out_ << "declare i64 @hphl_str_cmp(ptr nocapture readonly, ptr nocapture readonly) willreturn nounwind memory(read)\n";
  out_ << "declare ptr @hphl_str_concat(ptr nocapture readonly, ptr nocapture readonly) nounwind\n";
  out_ << "declare ptr @hphl_str_concat_n(i64, ptr nocapture readonly) nounwind\n";
  out_ << "declare ptr @hphl_str_from_int(i64) nounwind\n";
  out_ << "declare ptr @hphl_str_from_uint(i64) nounwind\n";
  out_ << "declare ptr @hphl_str_from_float(double) nounwind\n";
  out_ << "declare ptr @hphl_str_from_bool(i64) nounwind\n";
  out_ << "declare ptr @hphl_str_from_char(i64) nounwind\n";
  out_ << "declare void @hphl_str_free(ptr) nounwind\n";
  // listas
  out_ << "declare noalias ptr @hphl_list_new() nounwind\n";
  out_ << "declare noalias ptr @hphl_list_with_cap(i64) nounwind\n";
  out_ << "declare noalias ptr @hphl_list_new_elem(i64, i64) nounwind\n";
  out_ << "declare noalias ptr @hphl_list_with_cap_elem(i64, i64, i64) nounwind\n";
  out_ << "declare void @hphl_list_add_i(ptr nocapture, i64) nounwind\n";
  out_ << "declare void @hphl_list_add_f(ptr nocapture, double) nounwind\n";
  out_ << "declare void @hphl_list_grow_pub(ptr nocapture) cold nounwind\n";
  out_ << "declare void @hphl_list_add_struct(ptr nocapture, ptr nocapture readonly) nounwind\n";
  out_ << "declare noalias ptr @hphl_list_pop_struct(ptr nocapture) nounwind\n";
  out_ << "declare i64 @hphl_list_pop(ptr nocapture) nounwind\n";
  out_ << "declare i64 @hphl_list_len(ptr nocapture readonly) willreturn nounwind memory(argmem: read)\n";
  out_ << "declare void @hphl_list_check(i64, ptr) cold noreturn\n";
  out_ << "declare ptr @hphl_list_data(ptr nocapture readonly) willreturn nounwind memory(argmem: read)\n";
  out_ << "declare noalias ptr @hphl_list_slice(ptr nocapture readonly, i64, i64, i64) nounwind\n";
  // map (M10.1) / v2 LANG-V2-005 (map tipado + set SwissTable)
  out_ << "declare noalias ptr @hphl_map_new(i64) nounwind\n";
  out_ << "declare noalias ptr @hphl_map_new_typed(i64, i64, i64) nounwind\n";
  out_ << "declare void @hphl_map_free(ptr) nounwind\n";
  out_ << "declare void @hphl_map_put(ptr nocapture, i64, i64) nounwind\n";
  out_ << "declare i64 @hphl_map_get(ptr nocapture readonly, i64) nounwind\n";
  out_ << "declare i64 @hphl_map_contains(ptr nocapture readonly, i64) willreturn nounwind memory(read)\n";
  out_ << "declare i64 @hphl_map_remove(ptr nocapture, i64) nounwind\n";
  out_ << "declare void @hphl_map_clear(ptr nocapture) nounwind\n";
  out_ << "declare i64 @hphl_map_len(ptr nocapture readonly) willreturn nounwind memory(argmem: read)\n";
  out_ << "declare noalias ptr @hphl_set_new_typed(i64, i64) nounwind\n";
  out_ << "declare void @hphl_set_free(ptr) nounwind\n";
  out_ << "declare i64 @hphl_set_add(ptr nocapture, i64) nounwind\n";
  out_ << "declare i64 @hphl_set_contains(ptr nocapture readonly, i64) willreturn nounwind memory(read)\n";
  out_ << "declare i64 @hphl_set_remove(ptr nocapture, i64) nounwind\n";
  out_ << "declare void @hphl_set_clear(ptr nocapture) nounwind\n";
  out_ << "declare i64 @hphl_set_len(ptr nocapture readonly) willreturn nounwind memory(argmem: read)\n";
  out_ << "declare i64 @hphl_set_next_slot(ptr nocapture readonly, i64) willreturn nounwind memory(read)\n";
  out_ << "declare i64 @hphl_set_key_at(ptr nocapture readonly, i64) nounwind\n";
  // tupla (M10.1b)
  out_ << "declare noalias ptr @hphl_tuple_new(i64) nounwind\n";
  out_ << "declare ptr @hphl_tuple_clone(ptr, i64) nounwind\n";
  out_ << "declare void @hphl_match_fail() cold noreturn\n";
  // assert / lock (hphl_assert já vem do stdBuiltinTable, não duplicar)
  out_ << "declare void @hphl_lock_begin(ptr) nounwind\n";
  out_ << "declare void @hphl_lock_end(ptr) nounwind\n";
  // exceções (modelo CONTEXT/RtlRestoreContext — runtime.c)
  if (!wasmEh_) {
    out_ << "declare noalias ptr @hphl_exc_new() nounwind\n";
    out_ << "declare void @hphl_exc_free(ptr) nounwind\n";
    out_ << "declare void @hphl_exc_push(ptr) nounwind\n";
    // captura no frame do caller (try): helper com setjmp do CRT + longjmp
    // posterior quebra no MinGW-w64 e o shadow space do clang corrompe o RSP;
    // hphl_exc_begin captura o CONTEXT e ajusta Rip/Rsp para o call site.
    // returns_twice (como setjmp): o LLVM mantém em MEMÓRIA todo valor vivo
    // através do call — com -O1..-O3, valores em registradores callee-saved
    // seriam corrompidos pelo hphl_throw (que salta sem restaurá-los) →
    // STATUS_HEAP_CORRUPTION no trycatch com -O2.
    out_ << "declare i32 @hphl_exc_begin(ptr) returns_twice\n";
    out_ << "declare void @hphl_exc_end(ptr) nounwind\n";
    out_ << "declare ptr @hphl_exc_payload(ptr) nounwind\n";
    out_ << "declare void @hphl_throw(ptr) cold noreturn\n";
  } else {
    // M14.3: EH por flag — estado 100% interno ao módulo (sem imports JS):
    // throw grava payload+flag; cada chamada de usuário verifica a flag e
    // desvia por CFG estático (aresta direta para o catch BB / propagação)
    out_ << "@hphl_exc_flag = internal global i32 0\n";
    out_ << "@hphl_exc_payload = internal global i64 0\n";
  }
  out_ << "declare noalias ptr @hphl_box_i64(i64)\n";
  out_ << "declare i64 @hphl_unbox_i64(ptr)\n";
  // tarefas / canais / primitivas de sincronização
  out_ << "declare ptr @hphl_spawn_task_ex(void (ptr, ptr)*, ptr)\n";
  out_ << "declare i64 @hphl_wait_task(ptr)\n";
  out_ << "declare void @hphl_cancel_task(ptr)\n";
  out_ << "declare i64 @hphl_task_iscancelled()\n";
  out_ << "declare void @hphl_join_tasks()\n";
  out_ << "declare i64 @hphl_worker_count()\n";
  out_ << "declare void @hphl_region_begin()\n";
  out_ << "declare void @hphl_region_join()\n";
  out_ << "declare void @hphl_channel_send(ptr, i64)\n";
  out_ << "declare i64 @hphl_channel_receive(ptr)\n";
  out_ << "declare noalias ptr @hphl_semaphore_new(i64)\n";
  out_ << "declare noalias ptr @hphl_event_new()\n";
  out_ << "declare noalias ptr @hphl_barrier_new(i64)\n";
  out_ << "declare void @hphl_semaphore_wait(ptr)\n";
  out_ << "declare void @hphl_semaphore_signal(ptr)\n";
  out_ << "declare void @hphl_event_wait(ptr)\n";
  out_ << "declare void @hphl_event_set(ptr)\n";
  out_ << "declare void @hphl_event_reset(ptr)\n";
  out_ << "declare void @hphl_barrier_wait(ptr)\n";
  out_ << "declare void @hphl_tls_setup(i32)\n";
  out_ << "declare ptr @hphl_tls_block()\n";
  out_ << "declare noalias ptr @hphl_struct_alloc(i64) nounwind allockind(\"alloc,zeroed\") allocsize(0)\n";
  out_ << "declare noalias ptr @hphl_struct_copy(ptr nocapture readonly, i64) nounwind\n";
  out_ << "declare noalias ptr @hphl_struct_copy_pod(ptr nocapture readonly, i64) nounwind\n";
  out_ << "declare ptr @hphl_struct_save()\n";
  out_ << "declare void @hphl_struct_restore(ptr)\n";
  out_ << "declare void @llvm.memcpy.p0.p0.i64(ptr noalias nocapture writeonly, ptr noalias nocapture readonly, i64, i1 immarg) willreturn nounwind\n";
  out_ << "declare void @llvm.memmove.p0.p0.i64(ptr nocapture writeonly, ptr nocapture readonly, i64, i1 immarg) willreturn nounwind\n";
  out_ << "declare void @llvm.memset.p0.i64(ptr nocapture writeonly, i8, i64, i1 immarg) willreturn nounwind\n\n";
  if (debug_) {
    out_ << "declare void @hphl_dbg_trap(i64)\n";
    out_ << "declare void @hphl_dbg_enter_frame(i64, ptr)\n";
    out_ << "declare void @hphl_dbg_leave()\n\n";
  }

  // threadlocal: offsets dos slots no bloco por thread (8 bytes por global)
  {
    int off = 0;
    for (auto* g : sem_.globals()) {
      globalNames_.insert(g->name);
      if (g->storage == StoragePolicy::ThreadLocal) {
        tlsOffsets_[".Lg_" + g->name] = off;
        off += 8;
      }
    }
    tlsSizeBytes_ = off;
  }

  // global variables (.data / .rodata para const estático)
  const std::string gLink = (!sharedLib_ && !wasmEh_) ? "internal " : "";
  auto tryCollectConstStructBytes = [&](Expr* initExpr, const Type& ty,
                                        std::vector<uint8_t>& outBytes) -> bool {
    if (!initExpr) return false;
    if (initExpr->kind == ExprKind::Comptime) {
      auto* ce = static_cast<ComptimeExpr*>(initExpr);
      if (ce->isEvaluated && ce->expr) initExpr = ce->expr.get();
      else return false;
    }
    if (initExpr->kind != ExprKind::New) return false;
    auto* ne = static_cast<NewExpr*>(initExpr);
    if (!ne->isStructLit || ty.kind != Type::Kind::Class) return false;
    auto cit = sem_.classes().find(ty.name);
    if (cit == sem_.classes().end() || !cit->second.decl || !cit->second.decl->isStruct)
      return false;
    const ClassInfo& ci = cit->second;
    if (ci.size <= 0 || !ci.base.empty()) return false;
    for (const auto& [fn, fm] : ci.fields) {
      const Type& ft = fm.first;
      bool ok = ft.isNumeric() || ft.kind == Type::Kind::Bool ||
                ft.kind == Type::Kind::Char ||
                (ft.kind == Type::Kind::Enum && !sem_.isRichEnum(ft.name));
      if (!ok) return false;
    }
    outBytes.assign((size_t)ci.size, 0);
    for (size_t i = 0; i < ne->args.size(); i++) {
      if (i >= ne->argNames.size() || ne->argNames[i].empty()) return false;
      auto fit = ci.fields.find(ne->argNames[i]);
      if (fit == ci.fields.end()) return false;
      const Type& ft = fit->second.first;
      int off = fit->second.second;
      long long fsz = typeSizeC(ft);
      if (fsz <= 0 || off < 0 || off + fsz > ci.size) return false;
      std::vector<uint8_t> fb;
      collectArrayBytes(ne->args[i].get(), ft, fb);
      if ((long long)fb.size() < fsz) return false;
      for (long long k = 0; k < fsz; k++) outBytes[(size_t)(off + k)] = fb[(size_t)k];
    }
    return true;
  };
  auto emitLlvmByteArray = [&](const std::vector<uint8_t>& data) {
    if (data.empty()) {
      out_ << "zeroinitializer";
      return;
    }
    static const char hex[] = "0123456789ABCDEF";
    std::string buf;
    buf.reserve(data.size() * 2 + 4);
    buf.push_back('c');
    buf.push_back('"');
    for (uint8_t b : data) {
      if (b >= 0x20 && b <= 0x7E && b != '"' && b != '\\') {
        buf.push_back((char)b);
      } else {
        buf.push_back('\\');
        buf.push_back(hex[b >> 4]);
        buf.push_back(hex[b & 0xF]);
      }
    }
    buf.push_back('"');
    out_ << buf;
  };
  for (auto* g : sem_.globals()) {
    if (g->storage == StoragePolicy::ThreadLocal) continue; // slot no bloco TLS
    std::string gname = "@.Lg_" + g->name;
    if (g->type.kind == Type::Kind::Array) {
      long long total = globalSizeBytes(g->type);
      Expr* arrInit = g->init ? g->init.get() : nullptr;
      if (arrInit && arrInit->kind == ExprKind::Comptime) {
        auto* ct = static_cast<ComptimeExpr*>(arrInit);
        if (ct->isEvaluated && ct->expr && ct->expr->kind == ExprKind::ArrayLit) {
          arrInit = ct->expr.get();
        }
      }
      if (arrInit && arrInit->kind == ExprKind::ArrayLit) {
        std::vector<uint8_t> bytes;
        if (total > 0) bytes.reserve((size_t)total);
        collectArrayBytes(arrInit, g->type, bytes);
        if (total > 0 && bytes.size() != (size_t)total) bytes.resize((size_t)total, 0);
        const char* kw = g->isConst ? "constant" : "global";
        out_ << gname << " = " << gLink << kw << " [" << total << " x i8] ";
        emitLlvmByteArray(bytes);
        out_ << "\n";
      } else {
        out_ << gname << " = " << gLink << "global [" << total << " x i8] zeroinitializer\n";
      }
    } else if (isStructType(g->type)) {
      std::vector<uint8_t> sbytes;
      if (g->init && tryCollectConstStructBytes(g->init.get(), g->type, sbytes)) {
        std::string blk = "@.Lgblk_" + g->name;
        const char* kw = g->isConst ? "constant" : "global";
        out_ << blk << " = " << gLink << kw << " [" << sbytes.size() << " x i8] ";
        emitLlvmByteArray(sbytes);
        out_ << ", align 8\n";
        structBlockSizes_[blk] = (long long)sbytes.size();
        out_ << gname << " = " << gLink << kw << " ptr " << blk << "\n";
      } else {
        out_ << emitStructBlockIr("@.Lgblk_" + g->name, g->type.name, 0);
        out_ << gname << " = " << gLink << "global ptr @.Lgblk_" << g->name << "\n";
      }
    } else {
      std::string initVal = "zeroinitializer";
      bool hasStaticInit = false;
      auto internGlobalStr = [&](const std::string& lit) -> std::string {
        auto sit = stringLiterals_.find(lit);
        if (sit == stringLiterals_.end()) {
          std::string escaped;
          for (char ch : lit) {
            switch (ch) {
            case '\n': escaped += "\\0a"; break;
            case '\r': escaped += "\\0d"; break;
            case '\t': escaped += "\\09"; break;
            case '\"': escaped += "\\22"; break;
            case '\\': escaped += "\\\\"; break;
            default:
              if ((unsigned char)ch < 0x20 || (unsigned char)ch >= 0x7f) {
                char buf[5];
                snprintf(buf, sizeof(buf), "\\%02x", (unsigned char)ch);
                escaped += buf;
              } else {
                escaped += ch;
              }
            }
          }
          std::string gname2 = "@.Lgstr_" + g->name;
          stringLiterals_[lit] = gname2 + " = private unnamed_addr constant [" +
                                 std::to_string(lit.size() + 1) + " x i8] c\"" +
                                 escaped + "\\00\"";
          sit = stringLiterals_.find(lit);
        }
        std::string label = sit->second.substr(0, sit->second.find(' '));
        return "bitcast (ptr " + label + " to ptr)";
      };
      if (g->init) {
        if (auto* il = dynamic_cast<IntLitExpr*>(g->init.get())) {
          initVal = std::to_string(il->value);
          hasStaticInit = true;
        } else if (auto* bl = dynamic_cast<BoolLitExpr*>(g->init.get())) {
          initVal = bl->value ? "1" : "0";
          hasStaticInit = true;
        } else if (auto* cl = dynamic_cast<CharLitExpr*>(g->init.get())) {
          initVal = std::to_string(static_cast<long long>(cl->value));
          hasStaticInit = true;
        } else if (auto* fl = dynamic_cast<FloatLitExpr*>(g->init.get())) {
          initVal = doubleIrLit(llvmType(g->type) == "float" ? (double)(float)fl->value
                                                             : fl->value);
          hasStaticInit = true;
        } else if (auto* sl = dynamic_cast<StringLitExpr*>(g->init.get())) {
          initVal = internGlobalStr(sl->value);
          hasStaticInit = true;
        } else if (auto* me = dynamic_cast<MemberExpr*>(g->init.get())) {
          if (me->isEnumConst || me->isArrayLength) {
            initVal = std::to_string(me->enumValue);
            hasStaticInit = true;
          }
        } else if (auto* ue = dynamic_cast<UnaryExpr*>(g->init.get())) {
          if (ue->op == UnOp::Neg && ue->operand->kind == ExprKind::IntLit) {
            initVal = std::to_string(-static_cast<IntLitExpr*>(ue->operand.get())->value);
            hasStaticInit = true;
          } else if (ue->op == UnOp::BitNot && ue->operand->kind == ExprKind::IntLit) {
            initVal = std::to_string(~static_cast<IntLitExpr*>(ue->operand.get())->value);
            hasStaticInit = true;
          } else if (ue->op == UnOp::Neg && ue->operand->kind == ExprKind::FloatLit) {
            double v = -static_cast<FloatLitExpr*>(ue->operand.get())->value;
            initVal = doubleIrLit(llvmType(g->type) == "float" ? (double)(float)v : v);
            hasStaticInit = true;
          }
        } else if (auto* fc = dynamic_cast<CallExpr*>(g->init.get())) {
          if (fc->folded) {
            if (fc->foldIsFloat)
              initVal = doubleIrLit(llvmType(g->type) == "float" ? (double)(float)fc->foldFloat : fc->foldFloat);
            else if (fc->foldIsStr)
              initVal = internGlobalStr(fc->foldStr);
            else if (g->type.kind == Type::Kind::Bool)
              initVal = fc->foldValue ? "1" : "0";
            else
              initVal = std::to_string(fc->foldValue);
            hasStaticInit = true;
          }
        } else if (auto* ct = dynamic_cast<ComptimeExpr*>(g->init.get())) {
          if (ct->isEvaluated) {
            if (ct->exprType.kind == Type::Kind::Bool) {
              initVal = (ct->boolVal || ct->intVal != 0) ? "1" : "0";
            } else if (ct->exprType.kind == Type::Kind::Char) {
              initVal = std::to_string(ct->intVal);
            } else if (ct->exprType.kind == Type::Kind::Float) {
              initVal = doubleIrLit(llvmType(g->type) == "float" ? (double)(float)ct->floatVal : ct->floatVal);
            } else if (ct->exprType.kind == Type::Kind::String) {
              initVal = internGlobalStr(ct->strVal);
            } else {
              initVal = std::to_string(ct->intVal);
            }
            hasStaticInit = true;
          }
        }
      }
      const char* kw = (g->isConst && hasStaticInit) ? "constant" : "global";
      out_ << gname << " = " << gLink << kw << " " << llvmType(g->type) << " " << initVal << "\n";
    }
  }

  // M34: registra os slots dos globais ANTES de qualquer inicializador de
  // runtime (new list/class/string) que possa disparar GC.
  emitGlobalRoots();

  // classes: tipos opacos (sempre usadas como ponteiro)
  for (const auto& [canon, ci] : sem_.classes()) {
    (void)ci;
    out_ << "%class." << canon << " = type opaque\n";
  }

  const HirProgram& hir = sem_.hir();

  // M33/v2 Fase 1: classIds + bitmaps antes de qualquer funcao (genHirNew usa)
  ensureClassDescs();
  analyzeGcAwareFunctions(hir);
  collectAddrTakenFns(hir);

  // FFI nativo: `declare` para cada extern (sem corpo no HIR)
  {
    std::set<std::string> declared = {"hphl_struct_save", "hphl_struct_restore"};
    for (const auto& hf : hir.functions) {
      if (!hf.decl || !hf.decl->isExtern) continue;
      if (!declared.insert(hf.decl->name).second) continue;
      Type rt = hf.decl->hasReturnType ? hf.decl->returnType : Type::makeVoid();
      bool isExternSret = false;
      if (isStructType(rt)) {
        int sz = structSize(rt);
        if (!(sz == 1 || sz == 2 || sz == 4 || sz == 8)) isExternSret = true;
      }
      std::string sig = "@" + hf.decl->name + "(";
      if (isExternSret) {
        sig += "ptr";
        if (!hf.params.empty()) sig += ", ";
      }
      for (size_t i = 0; i < hf.params.size(); i++) {
        if (i) sig += ", ";
        sig += llvmFfiType(hf.params[i].second);
      }
      if (hf.decl->isVarargs) {
        if (!hf.params.empty() || isExternSret) sig += ", ";
        sig += "...";
      }
      sig += ")";
      std::string ccPrefix = llvmCallingConvPrefix(hf.decl->callConv);
      std::string declRet = isExternSret ? "ptr" : llvmFfiType(rt);
      out_ << "declare " << ccPrefix << declRet << " " << sig << "\n";
    }
  }

  // define all functions
  for (const auto& hf : hir.functions) {
    if (!hf.body) continue;
    // modelos genéricos: só as instâncias monomorfizadas são emitidas
    // (métodos de classe-template também — o dono é o canônico do template)
    if (hf.decl && !hf.decl->typeParams.empty()) continue;
    if (hf.decl && hf.decl->isMethod && !hf.decl->ownerClass.empty()) {
      auto cit = sem_.classes().find(hf.decl->ownerClass);
      if (cit != sem_.classes().end() && cit->second.isTemplate) continue;
    }
    genFunction(hf);
  }

  // tarefas sintéticas adiadas (spawn/parallel) — depois das funções
  // regulares; podem criar outras tarefas (paralelismo aninhado)
  genPendingTasks();
  // v0.95 (lambdas): funções sintéticas `__lambda.N` (podem aninhar outras)
  genPendingLambdas();

  // string literal constants (collected during function gen)
  if (stringLiterals_.size()) {
    out_ << "\n; string literals\n";
    for (auto& sl : stringLiterals_) {
      out_ << sl.second << "\n";
    }
  }
  if (!rodata_.str().empty()) {
    out_ << "\n; static rodata\n" << rodata_.str();
  }

  // F2.4 debug: meta do debugger no final do módulo. O stub SEM debug é
  // necessário porque o runtime.c sempre referencia @hphl_dbg_meta (extern);
  // o codegen x64 emite o mesmo stub (.quad 0, 0) sem --debug.
  if (debug_) emitDebugMeta();
  else out_ << "@hphl_dbg_meta = global [2 x i64] zeroinitializer\n";
  out_ << "@.hphl_default_lang = internal constant [" << (language_.size() + 1) << " x i8] c\"" << language_ << "\\00\"\n";

  // v2.2 Crash Diagnostics: tabela estática de símbolos de funções LLVM (.rdata)
  // Em --release (ou WASM), omitimos a tabela para que o LLVM possa fazer DCE
  // completo e especialização interprocedural de todas as funções `internal`.
  if (!wasmEh_ && !release_) {
    out_ << "\ndefine internal void @.hphl_module_text_end() noinline {\n  ret void\n}\n";
    for (size_t i = 0; i < llvmFnSymbols_.size(); i++) {
      std::string safe;
      for (char ch : llvmFnSymbols_[i].displayName) {
        if (ch == '"' || ch == '\\' || (unsigned char)ch < 0x20 || (unsigned char)ch >= 0x7f) {
          char hex[5];
          snprintf(hex, sizeof(hex), "\\%02X", (unsigned char)ch);
          safe += hex;
        } else {
          safe += ch;
        }
      }
      size_t byteLen = llvmFnSymbols_[i].displayName.size() + 1;
      out_ << "@.hphl_fnsym_str_" << i << " = private unnamed_addr constant ["
           << byteLen << " x i8] c\"" << safe << "\\00\"\n";
    }
    size_t totalSyms = llvmFnSymbols_.size() + 1;
    out_ << "@.hphl_fn_symbol_count = internal constant i64 " << totalSyms << "\n";
    out_ << "@.hphl_fn_symbol_entries = internal constant [" << totalSyms << " x { ptr, ptr, ptr }] [\n";
    for (size_t i = 0; i < llvmFnSymbols_.size(); i++) {
      out_ << "  { ptr, ptr, ptr } { ptr " << llvmFnSymbols_[i].irName << ", ptr null, ptr @.hphl_fnsym_str_" << i << " },\n";
    }
    out_ << "  { ptr, ptr, ptr } { ptr @.hphl_module_text_end, ptr null, ptr null }\n";
    out_ << "]\n";
  }

  // M33/v2 Fase 1: bitmaps de descritores de classe (GC preciso)
  emitClassDescGlobals();

  // M10 (v0.44): vtables por classe — slot i = implementação mais derivada
  if (!sem_.vslots().empty()) {
    out_ << "\n; vtables (dispatch virtual)\n";
    for (auto& [canon, ci] : sem_.classes()) {
      if (!ci.hasVptr || ci.isTemplate || ci.decl->isInterface) continue;
      auto vt = sem_.buildVtable(canon);
      int nSlots = (int)vt.size();
      bool anyNonNull = false;
      for (FunctionDecl* impl : vt) {
        if (impl && !usesInternalStructSret(impl)) { anyNonNull = true; break; }
      }
      if (!anyNonNull) {
        out_ << "@\"Lvt_" << canon << "\" = internal constant [" << nSlots
             << " x ptr] zeroinitializer\n";
      } else {
        out_ << "@\"Lvt_" << canon << "\" = internal constant [" << nSlots
             << " x ptr] [";
        for (int s = 0; s < nSlots; s++) {
          if (s) out_ << ", ";
          if (vt[s] && !usesInternalStructSret(vt[s])) out_ << "ptr " << fnLabel(vt[s]);
          else out_ << "ptr null";
        }
        out_ << "]\n";
      }
    }
  }

  // Branch weights & TBAA metadata (v2 CG-002)
  out_ << "\n; Branch weights & TBAA metadata\n";
  out_ << "!0 = !{!\"branch_weights\", i32 1048576, i32 1}\n";
  out_ << "!1 = !{!\"branch_weights\", i32 1, i32 1048576}\n";
  out_ << "!2 = distinct !{!2, !3}\n";
  out_ << "!3 = !{!\"llvm.loop.vectorize.enable\", i1 true}\n";
  out_ << "!10 = !{!\"HP-HL TBAA\"}\n";
  out_ << "!11 = !{!\"omnipotent char\", !10, i64 0}\n";
  out_ << "!12 = !{!\"int\", !11, i64 0}\n";
  out_ << "!13 = !{!\"float\", !11, i64 0}\n";
  out_ << "!14 = !{!\"double\", !11, i64 0}\n";
  out_ << "!15 = !{!\"ptr\", !11, i64 0}\n";
  out_ << "!16 = !{!\"list_hdr\", !11, i64 0}\n";
  out_ << "!20 = !{!12, !12, i64 0}\n";
  out_ << "!21 = !{!13, !13, i64 0}\n";
  out_ << "!22 = !{!14, !14, i64 0}\n";
  out_ << "!23 = !{!15, !15, i64 0}\n";
  out_ << "!24 = !{!16, !16, i64 0}\n";

  return out_.str();
}

static int countStmts(const HirStmt* s, int cap = 64) {
  if (!s || cap <= 0) return 0;
  switch (s->kind) {
    case HirStmtKind::Block: {
      int c = 0;
      for (const auto& st : static_cast<const HirBlock*>(s)->stmts) {
        c += countStmts(st.get(), cap - c);
        if (c >= cap) return cap;
      }
      return c;
    }
    case HirStmtKind::If: {
      auto* ifs = static_cast<const HirIf*>(s);
      int c = 1;
      c += countStmts(ifs->thenBranch.get(), cap - c);
      if (c >= cap) return cap;
      c += countStmts(ifs->elseBranch.get(), cap - c);
      return c >= cap ? cap : c;
    }
    case HirStmtKind::While: {
      auto* w = static_cast<const HirWhile*>(s);
      int c = 1 + countStmts(w->body.get(), cap - 1);
      return c >= cap ? cap : c;
    }
    case HirStmtKind::DoWhile: {
      auto* dw = static_cast<const HirDoWhile*>(s);
      int c = 1 + countStmts(dw->body.get(), cap - 1);
      return c >= cap ? cap : c;
    }
    case HirStmtKind::For: {
      auto* f = static_cast<const HirFor*>(s);
      int c = 1 + countStmts(f->init.get(), cap - 1);
      if (c >= cap) return cap;
      c += countStmts(f->body.get(), cap - c);
      return c >= cap ? cap : c;
    }
    case HirStmtKind::Try: {
      auto* t = static_cast<const HirTry*>(s);
      int c = 1 + countStmts(t->body.get(), cap - 1);
      if (c >= cap) return cap;
      c += countStmts(t->catchBody.get(), cap - c);
      return c >= cap ? cap : c;
    }
    case HirStmtKind::Lock: {
      auto* lk = static_cast<const HirLock*>(s);
      int c = 1 + countStmts(lk->body.get(), cap - 1);
      return c >= cap ? cap : c;
    }
    case HirStmtKind::Scratch: {
      auto* sc = static_cast<const HirScratch*>(s);
      int c = 1 + countStmts(sc->body.get(), cap - 1);
      return c >= cap ? cap : c;
    }
    case HirStmtKind::Parallel: {
      auto* p = static_cast<const HirParallel*>(s);
      int c = 1;
      for (const auto& part : p->parts) {
        c += countStmts(part.get(), cap - c);
        if (c >= cap) return cap;
      }
      return c;
    }
    case HirStmtKind::ParallelForeach: {
      auto* pf = static_cast<const HirParallelForeach*>(s);
      int c = 1 + countStmts(pf->body.get(), cap - 1);
      return c >= cap ? cap : c;
    }
    default:
      return 1;
  }
}

static bool hasLoop(const HirStmt* s) {
  if (!s) return false;
  switch (s->kind) {
    case HirStmtKind::For:
    case HirStmtKind::While:
    case HirStmtKind::DoWhile:
    case HirStmtKind::ParallelForeach:
      return true;
    case HirStmtKind::Block: {
      auto* b = static_cast<const HirBlock*>(s);
      for (const auto& child : b->stmts) {
        if (hasLoop(child.get())) return true;
      }
      return false;
    }
    case HirStmtKind::Scratch: {
      auto* sc = static_cast<const HirScratch*>(s);
      return sc->body ? hasLoop(sc->body.get()) : false;
    }
    case HirStmtKind::Lock: {
      auto* lk = static_cast<const HirLock*>(s);
      return lk->body ? hasLoop(lk->body.get()) : false;
    }
    case HirStmtKind::Try: {
      auto* t = static_cast<const HirTry*>(s);
      return hasLoop(t->body.get()) || hasLoop(t->catchBody.get());
    }
    case HirStmtKind::Parallel: {
      auto* p = static_cast<const HirParallel*>(s);
      for (const auto& part : p->parts) {
        if (hasLoop(part.get())) return true;
      }
      return false;
    }
    case HirStmtKind::If: {
      auto* ifs = static_cast<const HirIf*>(s);
      if (hasLoop(ifs->thenBranch.get())) return true;
      if (hasLoop(ifs->elseBranch.get())) return true;
      return false;
    }
    default:
      return false;
  }
}

// LICM helpers: coleta variáveis de lista indexadas e verifica mutações no loop
static void collectIndexedListVarsInExpr(const HirExpr* e, std::set<std::string>& out) {
  if (!e) return;
  if (e->kind == HirExprKind::Index) {
    auto* ix = static_cast<const HirIndex*>(e);
    if (ix->object && ix->object->type.kind == Type::Kind::List &&
        ix->object->kind == HirExprKind::Var) {
      out.insert(static_cast<const HirVar*>(ix->object.get())->name);
    }
    collectIndexedListVarsInExpr(ix->object.get(), out);
    collectIndexedListVarsInExpr(ix->index.get(), out);
    return;
  }
  switch (e->kind) {
    case HirExprKind::Binary: {
      auto* b = static_cast<const HirBinary*>(e);
      collectIndexedListVarsInExpr(b->lhs.get(), out);
      collectIndexedListVarsInExpr(b->rhs.get(), out);
      break;
    }
    case HirExprKind::Unary:
      collectIndexedListVarsInExpr(static_cast<const HirUnary*>(e)->operand.get(), out);
      break;
    case HirExprKind::Assign: {
      auto* a = static_cast<const HirAssign*>(e);
      collectIndexedListVarsInExpr(a->target.get(), out);
      collectIndexedListVarsInExpr(a->value.get(), out);
      break;
    }
    case HirExprKind::Member:
      collectIndexedListVarsInExpr(static_cast<const HirMember*>(e)->object.get(), out);
      break;
    case HirExprKind::Call: {
      auto* c = static_cast<const HirCall*>(e);
      for (const auto& arg : c->args) collectIndexedListVarsInExpr(arg.get(), out);
      break;
    }
    case HirExprKind::Cast:
      collectIndexedListVarsInExpr(static_cast<const HirCast*>(e)->operand.get(), out);
      break;
    case HirExprKind::New: {
      auto* n = static_cast<const HirNew*>(e);
      for (const auto& arg : n->args) collectIndexedListVarsInExpr(arg.get(), out);
      break;
    }
    case HirExprKind::ArrayLit: {
      auto* al = static_cast<const HirArrayLit*>(e);
      for (const auto& el : al->elements) collectIndexedListVarsInExpr(el.get(), out);
      break;
    }
    case HirExprKind::TupleLit: {
      auto* tl = static_cast<const HirTupleLit*>(e);
      for (const auto& el : tl->elements) collectIndexedListVarsInExpr(el.get(), out);
      break;
    }
    default:
      break;
  }
}

static void collectIndexedListVars(const HirStmt* s, std::set<std::string>& out) {
  if (!s) return;
  switch (s->kind) {
    case HirStmtKind::Block: {
      auto* b = static_cast<const HirBlock*>(s);
      for (const auto& child : b->stmts) collectIndexedListVars(child.get(), out);
      break;
    }
    case HirStmtKind::Scratch: {
      auto* sc = static_cast<const HirScratch*>(s);
      if (sc->body) collectIndexedListVars(sc->body.get(), out);
      break;
    }
    case HirStmtKind::ExprStmt:
      collectIndexedListVarsInExpr(static_cast<const HirExprStmt*>(s)->expr.get(), out);
      break;
    case HirStmtKind::VarDecl: {
      auto* vd = static_cast<const HirVarDecl*>(s);
      if (vd->init) collectIndexedListVarsInExpr(vd->init.get(), out);
      break;
    }
    case HirStmtKind::If: {
      auto* ifs = static_cast<const HirIf*>(s);
      collectIndexedListVarsInExpr(ifs->cond.get(), out);
      collectIndexedListVars(ifs->thenBranch.get(), out);
      if (ifs->elseBranch) collectIndexedListVars(ifs->elseBranch.get(), out);
      break;
    }
    case HirStmtKind::For: {
      auto* f = static_cast<const HirFor*>(s);
      if (f->init) collectIndexedListVars(f->init.get(), out);
      if (f->cond) collectIndexedListVarsInExpr(f->cond.get(), out);
      if (f->step) collectIndexedListVarsInExpr(f->step.get(), out);
      collectIndexedListVars(f->body.get(), out);
      break;
    }
    case HirStmtKind::While: {
      auto* w = static_cast<const HirWhile*>(s);
      if (w->cond) collectIndexedListVarsInExpr(w->cond.get(), out);
      collectIndexedListVars(w->body.get(), out);
      break;
    }
    case HirStmtKind::DoWhile: {
      auto* dw = static_cast<const HirDoWhile*>(s);
      collectIndexedListVars(dw->body.get(), out);
      if (dw->cond) collectIndexedListVarsInExpr(dw->cond.get(), out);
      break;
    }
    case HirStmtKind::Return: {
      auto* r = static_cast<const HirReturn*>(s);
      if (r->value) collectIndexedListVarsInExpr(r->value.get(), out);
      break;
    }
    default:
      break;
  }
}

static void collectReadVarsInExpr(const HirExpr* e, std::set<std::string>& out) {
  if (!e) return;
  if (e->kind == HirExprKind::Var) {
    out.insert(static_cast<const HirVar*>(e)->name);
    return;
  }
  switch (e->kind) {
    case HirExprKind::Binary: {
      auto* b = static_cast<const HirBinary*>(e);
      collectReadVarsInExpr(b->lhs.get(), out);
      collectReadVarsInExpr(b->rhs.get(), out);
      break;
    }
    case HirExprKind::Unary:
      collectReadVarsInExpr(static_cast<const HirUnary*>(e)->operand.get(), out);
      break;
    case HirExprKind::Assign: {
      auto* a = static_cast<const HirAssign*>(e);
      if (a->target && a->target->kind != HirExprKind::Var) {
        collectReadVarsInExpr(a->target.get(), out);
      }
      collectReadVarsInExpr(a->value.get(), out);
      break;
    }
    case HirExprKind::Member:
      collectReadVarsInExpr(static_cast<const HirMember*>(e)->object.get(), out);
      break;
    case HirExprKind::Index: {
      auto* ix = static_cast<const HirIndex*>(e);
      collectReadVarsInExpr(ix->object.get(), out);
      collectReadVarsInExpr(ix->index.get(), out);
      break;
    }
    case HirExprKind::Call: {
      auto* c = static_cast<const HirCall*>(e);
      for (const auto& arg : c->args) collectReadVarsInExpr(arg.get(), out);
      break;
    }
    case HirExprKind::Cast:
      collectReadVarsInExpr(static_cast<const HirCast*>(e)->operand.get(), out);
      break;
    case HirExprKind::New: {
      auto* n = static_cast<const HirNew*>(e);
      for (const auto& arg : n->args) collectReadVarsInExpr(arg.get(), out);
      break;
    }
    case HirExprKind::ArrayLit: {
      auto* al = static_cast<const HirArrayLit*>(e);
      for (const auto& el : al->elements) collectReadVarsInExpr(el.get(), out);
      break;
    }
    case HirExprKind::TupleLit: {
      auto* tl = static_cast<const HirTupleLit*>(e);
      for (const auto& el : tl->elements) collectReadVarsInExpr(el.get(), out);
      break;
    }
    default:
      break;
  }
}

static void collectReadVarsInStmt(const HirStmt* s, std::set<std::string>& out) {
  if (!s) return;
  switch (s->kind) {
    case HirStmtKind::Block: {
      auto* b = static_cast<const HirBlock*>(s);
      for (const auto& child : b->stmts) collectReadVarsInStmt(child.get(), out);
      break;
    }
    case HirStmtKind::Scratch: {
      auto* sc = static_cast<const HirScratch*>(s);
      if (sc->body) collectReadVarsInStmt(sc->body.get(), out);
      break;
    }
    case HirStmtKind::ExprStmt:
      collectReadVarsInExpr(static_cast<const HirExprStmt*>(s)->expr.get(), out);
      break;
    case HirStmtKind::VarDecl: {
      auto* vd = static_cast<const HirVarDecl*>(s);
      if (vd->init) collectReadVarsInExpr(vd->init.get(), out);
      break;
    }
    case HirStmtKind::If: {
      auto* ifs = static_cast<const HirIf*>(s);
      collectReadVarsInExpr(ifs->cond.get(), out);
      collectReadVarsInStmt(ifs->thenBranch.get(), out);
      if (ifs->elseBranch) collectReadVarsInStmt(ifs->elseBranch.get(), out);
      break;
    }
    case HirStmtKind::For: {
      auto* f = static_cast<const HirFor*>(s);
      if (f->init) collectReadVarsInStmt(f->init.get(), out);
      if (f->cond) collectReadVarsInExpr(f->cond.get(), out);
      if (f->step) collectReadVarsInExpr(f->step.get(), out);
      collectReadVarsInStmt(f->body.get(), out);
      break;
    }
    case HirStmtKind::While: {
      auto* w = static_cast<const HirWhile*>(s);
      if (w->cond) collectReadVarsInExpr(w->cond.get(), out);
      collectReadVarsInStmt(w->body.get(), out);
      break;
    }
    case HirStmtKind::DoWhile: {
      auto* dw = static_cast<const HirDoWhile*>(s);
      collectReadVarsInStmt(dw->body.get(), out);
      if (dw->cond) collectReadVarsInExpr(dw->cond.get(), out);
      break;
    }
    case HirStmtKind::Return: {
      auto* r = static_cast<const HirReturn*>(s);
      if (r->value) collectReadVarsInExpr(r->value.get(), out);
      break;
    }
    default:
      break;
  }
}

static bool isVarModifiedInExpr(const HirExpr* e, const std::string& varName) {
  if (!e) return false;
  if (e->kind == HirExprKind::Assign) {
    auto* a = static_cast<const HirAssign*>(e);
    if (a->target && a->target->kind == HirExprKind::Var) {
      if (static_cast<const HirVar*>(a->target.get())->name == varName) return true;
    }
    if (isVarModifiedInExpr(a->target.get(), varName)) return true;
    if (isVarModifiedInExpr(a->value.get(), varName)) return true;
    return false;
  }
  if (e->kind == HirExprKind::Call) {
    auto* c = static_cast<const HirCall*>(e);
    for (const auto& arg : c->args) {
      if (arg->kind == HirExprKind::Var &&
          static_cast<const HirVar*>(arg.get())->name == varName) {
        return true;
      }
      if (isVarModifiedInExpr(arg.get(), varName)) return true;
    }
    return false;
  }
  if (e->kind == HirExprKind::Unary) {
    auto* u = static_cast<const HirUnary*>(e);
    if (u->op == UnOp::PreInc || u->op == UnOp::PostInc ||
        u->op == UnOp::PreDec || u->op == UnOp::PostDec) {
      if (u->operand && u->operand->kind == HirExprKind::Var &&
          static_cast<const HirVar*>(u->operand.get())->name == varName) {
        return true;
      }
    }
    return isVarModifiedInExpr(u->operand.get(), varName);
  }
  switch (e->kind) {
    case HirExprKind::Binary: {
      auto* b = static_cast<const HirBinary*>(e);
      return isVarModifiedInExpr(b->lhs.get(), varName) ||
             isVarModifiedInExpr(b->rhs.get(), varName);
    }
    case HirExprKind::Member:
      return isVarModifiedInExpr(static_cast<const HirMember*>(e)->object.get(), varName);
    case HirExprKind::Index: {
      auto* ix = static_cast<const HirIndex*>(e);
      return isVarModifiedInExpr(ix->object.get(), varName) ||
             isVarModifiedInExpr(ix->index.get(), varName);
    }
    case HirExprKind::Cast:
      return isVarModifiedInExpr(static_cast<const HirCast*>(e)->operand.get(), varName);
    case HirExprKind::New: {
      auto* n = static_cast<const HirNew*>(e);
      for (const auto& arg : n->args) {
        if (isVarModifiedInExpr(arg.get(), varName)) return true;
      }
      return false;
    }
    default:
      return false;
  }
}

static bool isVarModifiedInStmt(const HirStmt* s, const std::string& varName) {
  if (!s) return false;
  switch (s->kind) {
    case HirStmtKind::Block: {
      auto* b = static_cast<const HirBlock*>(s);
      for (const auto& child : b->stmts) {
        if (isVarModifiedInStmt(child.get(), varName)) return true;
      }
      return false;
    }
    case HirStmtKind::Scratch: {
      auto* sc = static_cast<const HirScratch*>(s);
      return sc->body ? isVarModifiedInStmt(sc->body.get(), varName) : false;
    }
    case HirStmtKind::ExprStmt:
      return isVarModifiedInExpr(static_cast<const HirExprStmt*>(s)->expr.get(), varName);
    case HirStmtKind::VarDecl: {
      auto* vd = static_cast<const HirVarDecl*>(s);
      if (vd->name == varName) return true;
      return vd->init ? isVarModifiedInExpr(vd->init.get(), varName) : false;
    }
    case HirStmtKind::If: {
      auto* ifs = static_cast<const HirIf*>(s);
      if (isVarModifiedInExpr(ifs->cond.get(), varName)) return true;
      if (isVarModifiedInStmt(ifs->thenBranch.get(), varName)) return true;
      if (ifs->elseBranch && isVarModifiedInStmt(ifs->elseBranch.get(), varName)) return true;
      return false;
    }
    case HirStmtKind::For: {
      auto* f = static_cast<const HirFor*>(s);
      if (f->init && isVarModifiedInStmt(f->init.get(), varName)) return true;
      if (f->cond && isVarModifiedInExpr(f->cond.get(), varName)) return true;
      if (f->step && isVarModifiedInExpr(f->step.get(), varName)) return true;
      return isVarModifiedInStmt(f->body.get(), varName);
    }
    case HirStmtKind::While: {
      auto* w = static_cast<const HirWhile*>(s);
      if (w->cond && isVarModifiedInExpr(w->cond.get(), varName)) return true;
      return isVarModifiedInStmt(w->body.get(), varName);
    }
    case HirStmtKind::DoWhile: {
      auto* dw = static_cast<const HirDoWhile*>(s);
      if (isVarModifiedInStmt(dw->body.get(), varName)) return true;
      return dw->cond ? isVarModifiedInExpr(dw->cond.get(), varName) : false;
    }
    case HirStmtKind::Return: {
      auto* r = static_cast<const HirReturn*>(s);
      return r->value ? isVarModifiedInExpr(r->value.get(), varName) : false;
    }
    default:
      return false;
  }
}

// ---------------------------------------------------------------------------
// Function generation
// ---------------------------------------------------------------------------

// Zero TIPADO para o retorno implícito. `ret double 0` é IR inválido: uma
// constante inteira num slot float faz o LLVM recusar o módulo com
// "integer constant must have integer type". O caminho sem retorno explícito
// (fim natural da função, join de if/while, bloco de propagação de EH no wasm)
// atingia isso em qualquer função que devolvesse double/float — foi o que
// impedia compilar math3d.Vec2 (double x/y) no alvo wasm, porque Length(),
// Distance() e cia. caem no bloco de propagação sem `return` próprio.
static const char* retZeroFor(const std::string& retTy) {
  if (retTy == "double" || retTy == "float") return "0.0";
  if (retTy == "ptr") return "null";
  if (!retTy.empty() && (retTy[0] == '{' || retTy[0] == '[' || retTy[0] == '<'))
    return "zeroinitializer";
  return "0";
}

void Irgen::genFunction(const HirFunction& hf) {
  std::string retType = llvmReturnType(hf.returnType);
  // M15.1: entry point vira `i32 @main` — `define void @main` deixava o CRT
  // lendo eax lixo como exit code (hello/arrays com rc=1 no backend llvm)
  if (hf.decl && hf.decl->isEntryPoint) retType = "i32";
  curFnRetType_ = hf.returnType;
  curFnDecl_ = hf.decl; // M10: para litParams (genéricos com valor)
  std::string fname = fnLabel(hf.decl);
  canGc_ = (gcAwareFns_.find(fname) != gcAwareFns_.end());
  if (definedFns_.count(fname)) return;   // dedup: já emitimos esta função
  definedFns_.insert(fname);
  returned_ = false;
  scratchStack_.clear();

  // slots são por função (nomes .lN não podem vazar entre funções)
  localSlots_.clear();
  slotStack_.clear();
  localCounter_ = 0;
  refSlotNames_.clear();
  refSlotTypes_.clear();
  wasmCatchStack_.clear();
  wasmPropLabel_.clear();
  prologue_.str("");
  prologue_.clear();
  trackedLocals_.clear(); // M33/v2 Fase 3: limpa locais rastreados
  branchDepth_ = 0;
  hoistedLists_.clear();
  hoistedVars_.clear();
  gcFrameBegin(); // M33/v2 Fase 2: %.gccnt + limpa gcRootSlots_

  // track parameter names (they use SSA values, not allocas)
  paramNames_.clear();
  // métodos de instância: `this` é o primeiro parâmetro ABI (espelha o x64,
  // que recebe o objeto em %rcx)
  bool isMethod = hf.isMethod && hf.decl && !hf.decl->isStatic;
  if (isMethod) paramNames_.insert("this");
  std::vector<std::pair<std::string, int>> refParams;
  for (size_t i = 0; i < hf.params.size(); i++) {
    bool isStructIn = hf.decl && i < hf.decl->params.size() &&
                      hf.decl->params[i] &&
                      hf.decl->params[i]->byIn &&
                      isStructType(hf.params[i].second);
    bool isRef = hf.decl && i < hf.decl->params.size() &&
                 hf.decl->params[i] &&
                 hf.decl->params[i]->isByRef() &&
                 !isStructIn;
    if (isRef) {
      refParams.emplace_back(hf.params[i].first, i);
    } else {
      paramNames_.insert(hf.params[i].first);
    }
  }

  // F2.4 debug: registra this/params como locais (espelhos no bloco de debug)
  if (debug_) {
    dbgSlots_.clear();
    dbgSlotIdx_.clear();
    dbgSlotCount_ = 0;
    dbgFrame_.clear();
    lastTrapLine_ = 0;
    DbgFnMeta m;
    m.name = hf.decl ? hf.decl->name : hf.name;
    m.file = (hf.decl && !hf.decl->filePath.empty()) ? hf.decl->filePath
                                                     : filename_;
    dbgFnsMeta_.push_back(std::move(m));
    dbgFnId_ = dbgFnCounter_++;
    if (isMethod) dbgReserveSlot("this", Type::makeClass(hf.ownerClass), false, true);
    for (size_t i = 0; i < hf.params.size(); i++) {
      bool isRef = false;
      for (auto& rp : refParams) { if (rp.second == (int)i) { isRef = true; break; } }
      dbgReserveSlot(hf.params[i].first, hf.params[i].second, isRef, true);
    }
  }

  bool isEntry = (hf.decl && hf.decl->isEntryPoint);
  curFnSret_ = usesInternalStructSret(hf.decl);
  curFnSretSize_ = curFnSret_ ? structSize(hf.returnType) : 0;
  if (curFnSret_) retType = "void";

  auto isScalarParamTy = [](const std::string& ty) {
    return ty == "i8" || ty == "i16" || ty == "i32" || ty == "i64" ||
           ty == "float" || ty == "double";
  };
  std::string canonOwner = canonClassName(hf.ownerClass);
  std::string params;
  if (curFnSret_) {
    params = "ptr noalias nocapture writeonly dereferenceable(" +
             std::to_string(curFnSretSize_) + ") %.sret";
  }
  if (isMethod) {
    if (!params.empty()) params += ", ";
    std::string thisAttrs;
    auto cit = sem_.classes().find(canonOwner);
    if (cit != sem_.classes().end() && cit->second.decl &&
        !cit->second.decl->isInterface && cit->second.size > 0) {
      thisAttrs += " nonnull dereferenceable(" + std::to_string(cit->second.size) + ")";
    }
    if (hf.paramNoCaptureMask & 1ULL) thisAttrs += " nocapture";
    if (hf.paramReadOnlyMask & 1ULL) thisAttrs += " readonly";
    params += llvmType(Type::makeClass(canonOwner)) + thisAttrs + " %.this";
  }
  for (size_t i = 0; i < hf.params.size(); i++) {
    if (!params.empty()) params += ", ";
    bool isRef = false;
    for (auto& rp : refParams) { if (rp.second == (int)i) { isRef = true; break; } }
    std::string pType = isRef ? ptrTo(llvmType(hf.params[i].second)) : llvmType(hf.params[i].second);
    std::string pAttrs = "";
    int pBit = (isMethod ? 1 : 0) + (int)i;
    bool isStructParam = !isRef && isStructType(hf.params[i].second);
    int sSz = isStructParam ? structSize(hf.params[i].second) : 0;
    if (hf.decl && i < hf.decl->params.size() && hf.decl->params[i]->byIn) {
      pAttrs = " noalias nocapture readonly";
      if (isStructParam && sSz > 0) pAttrs += " nonnull dereferenceable(" + std::to_string(sSz) + ")";
    } else if (!isRef && pType == "ptr" && pBit < 64) {
      if (isStructParam && sSz > 0) pAttrs += " nonnull dereferenceable(" + std::to_string(sSz) + ")";
      if ((hf.paramNoCaptureMask >> pBit) & 1ULL) pAttrs += " nocapture";
      if ((hf.paramReadOnlyMask >> pBit) & 1ULL) pAttrs += " readonly";
    } else if (!isRef && isScalarParamTy(pType)) {
      pAttrs = " noundef";
    }
    params += pType + pAttrs + " %." + hf.params[i].first;
  }

  // Entry point recebe argc/argv do CRT para inicializar args() (builtin).
  // Sem isso, hphl_argc/hphl_argv ficavam zerados no backend LLVM e args()
  // voltava sempre vazio (ex.: duplo clique em .hphl não abria o arquivo).
  bool entryTakesArgs = isEntry && hf.params.empty() && !isMethod;
  if (entryTakesArgs) params = "i32 %.argc, ptr %.argv";

  std::string fnAttrs = "";
  bool isRecursive = (callGraph_.count(fname) && callGraph_[fname].count(fname));
  bool isCtor = (hf.decl && hf.decl->isConstructor);
  bool isStructMethod = (hf.decl && !canonOwner.empty() &&
                         sem_.classes().count(canonOwner) &&
                         sem_.classes().at(canonOwner).decl &&
                         sem_.classes().at(canonOwner).decl->isStruct);
  int stmts = countStmts(hf.body.get());
  bool loopFree = !hasLoop(hf.body.get());
  if (hf.decl && hf.decl->isNoInline) {
    fnAttrs = " noinline";
  } else if (hf.decl && hf.decl->isAlwaysInline && !isEntry && !isRecursive) {
    fnAttrs = " alwaysinline";
  } else if (!isEntry && !isRecursive) {
    if (loopFree && !isCtor && stmts <= 3) {
      fnAttrs = " alwaysinline";
    } else if ((hf.decl && hf.decl->isInline) || (loopFree && (isStructMethod ? stmts <= 16 : stmts <= 10))) {
      fnAttrs = " inlinehint";
    }
  }
  if (hf.decl && hf.decl->isCold) fnAttrs += " cold";
  if (hf.decl && hf.decl->isHot) fnAttrs += " hot";
  if (hf.decl && hf.decl->isNoReturn) fnAttrs += " noreturn";
  if (hf.deducedNoUnwind) fnAttrs += " nounwind";
  if (optSize_ == 1) fnAttrs += " optsize";
  else if (optSize_ >= 2) fnAttrs += " minsize optsize";
  curFnAlwaysInline_ = (!fnAttrs.empty() && fnAttrs.find("alwaysinline") != std::string::npos);

  // o corpo é gerado num buffer temporário: as allocas das variáveis locais só
  // são conhecidas DURANTE a geração do corpo (genHirVarDecl dentro de loops
  // e blocos), mas precisam sair no bloco de entrada — a montagem final é
  // [define][entry+spills+tls][ALLOCAS hoisted][corpo]
  std::ostringstream moduleBuf;
  out_.swap(moduleBuf);
  std::ostringstream headBuf;
  std::string entryLabel = newLabel("entry");
  headBuf << entryLabel << ":\n";
  // Registra o global de linha de erro UMA vez, no entry point, para que o
  // runtime consiga anexar "arquivo:linha" às mensagens de erro.
  if (isEntry) {
    if (!release_) {
      headBuf << "  call void @hphl_err_register(ptr @.hphl_err_file, ptr @.hphl_err_line)\n";
      if (!wasmEh_) {
        headBuf << "  %.fnsym_cnt = load i64, ptr @.hphl_fn_symbol_count, align 8\n";
        headBuf << "  call void @hphl_register_fn_symbols(i64 %.fnsym_cnt, ptr @.hphl_fn_symbol_entries, ptr @.hphl_default_lang)\n";
      } else {
        headBuf << "  call void @hphl_register_fn_symbols(i64 0, ptr null, ptr @.hphl_default_lang)\n";
      }
    }
  }
  // M34: roots permanentes dos globais, antes de args/init/TLS (qualquer um
  // deles pode alocar e disparar GC).
  if (isEntry && globalRootCount_ > 0) {
    headBuf << "  call void @hphl_gc_add_roots_batch(ptr @.LgcGlobalRoots, i32 "
            << globalRootCount_ << ")\n";
  }
  if (entryTakesArgs) {
    headBuf << "  call void @hphl_init_args(i32 %.argc, ptr %.argv)\n";
  }

  for (auto& rp : refParams) {
    const std::string& pName = rp.first;
    Type slotT = hf.params[rp.second].second;
    std::string slot = "%.ls" + std::to_string(rp.second) + "." + pName;
    headBuf << "  " << slot << " = alloca ptr, align 8\n";
    headBuf << "  store ptr %." << pName << ", ptr " << slot << ", align 8\n";
    slotStack_[pName].push_back({slot, slotT});
  }

  // parâmetros NÃO-ref: slot de spill criado no bloco de entrada e registrado
  // no slotStack_ — TODAS as leituras passam pelo slot (escrever o parâmetro
  // dentro de um loop invalidaria leituras SSA emitidas antes; o mem2reg do
  // -O2 promove de volta para SSA). `this` (métodos) continua como valor SSA.
  for (size_t i = 0; i < hf.params.size(); i++) {
    bool isRef = false;
    for (auto& rp : refParams) { if (rp.second == (int)i) { isRef = true; break; } }
    if (isRef) continue;
    const std::string& pName = hf.params[i].first;
    Type pT = hf.params[i].second;
    std::string slot = "%.lp" + std::to_string(i) + "." + pName;
    std::string llvmTy = llvmType(pT);
    headBuf << "  " << slot << " = alloca " << llvmTy << ", align 8\n";
    headBuf << "  store " << llvmTy << " %." << pName << ", " << ptrTo(llvmTy) << " "
         << slot << ", align 8\n";
    // M33/v2 Fase 2: spill de param com GC-pointer (ou agregado com refs) vira root transiente
    if (canGc_) registerGcRootsForSlot(slot, pT, headBuf);
    slotStack_[pName].push_back({slot, pT});
  }

  if (hf.body) {
    // M33/v2 Fase 1: registra descritores de classe no runtime (espelha o
    // x64, que emite classInitText_ no entry apos o ABI check)
    if (hf.decl && hf.decl->isEntryPoint) emitClassDescInit(headBuf);
    // entrada: registra o tamanho do bloco threadlocal (hphl_tls_setup)
    if (hf.decl->isEntryPoint && tlsSizeBytes_ > 0)
      headBuf << "  call void @hphl_tls_setup(i32 " << tlsSizeBytes_ << ")\n";
    genBlock(hf.body.get());
  }

  // programa com spawn/parallel: antes de sair de Main, aguarda as threads
  // (mesmo desenho do codegen x64: join global drena a fila inteira)
  if (hf.decl->isEntryPoint && spawnedAny_)
    out_ << "  call void @hphl_join_tasks()\n";

  // implicit return: emite sempre que o bloco corrente ainda não tem
  // terminator (fim natural da função OU join de if/while cujos ramos
  // fizeram return). Antes usava a flag returned_, que suprimia o ret
  // mesmo com o bloco de join aberto → IR inválido no LLVM 22.
  if (!curBlockTerminated()) {
    emitScopeReleases(""); // M33/v2 Fase 3: libera locais rastreados antes do pop e ret
    emitGcPop(); // M33/v2 Fase 2: pop dos roots transientes antes do ret
    if (debug_) out_ << "  call void @hphl_dbg_leave()\n";
    if (curFnSret_) {
      out_ << "  call void @llvm.memset.p0.i64(ptr align 8 %.sret, i8 0, i64 "
           << curFnSretSize_ << ", i1 false)\n";
      out_ << "  ret void\n";
    } else if (retType == "void") {
      out_ << "  ret void\n";
    } else if (retType == "ptr") {
      out_ << "  ret " << retType << " null\n";
    } else {
      out_ << "  ret " << retType << " " << retZeroFor(retType) << "\n";
    }
  }

  // M14.3: bloco de propagação do EH por flag (wasm) — desvios de chamadas
  // sem try envolvente pousam aqui; a flag continua acesa para os frames
  // superiores decidirem (catch ou nova propagação)
  if (!wasmPropLabel_.empty()) {
    out_ << wasmPropLabel_ << ":\n";
    emitScopeReleases(""); // M33/v2 Fase 3: libera locais rastreados
    emitGcPop(); // M33/v2 Fase 2
    if (debug_) out_ << "  call void @hphl_dbg_leave()\n";
    if (curFnSret_) {
      out_ << "  ret void\n";
    } else if (retType == "void") {
      out_ << "  ret void\n";
    } else if (retType == "ptr") {
      out_ << "  ret ptr null\n";
    } else {
      out_ << "  ret " << retType << " " << retZeroFor(retType) << "\n";
    }
  }

  out_ << "}\n";

  // F2.4 debug: bloco de espelho [N x i64] + GEPs + espelhos de this/params +
  // hphl_dbg_enter_frame — tudo no prólogo (montado antes do corpo)
  if (debug_) {
    dbgFrame_ = "%.dbgframe" + std::to_string(dbgFnId_);
    prologue_ << "  " << dbgFrame_ << " = alloca [" << dbgSlotCount_
              << " x i64], align 8\n";
    for (const auto& s : dbgSlots_) {
      prologue_ << "  %.dbg" << s.index << "." << s.name
                << " = getelementptr inbounds [" << dbgSlotCount_ << " x i64], ptr "
                << dbgFrame_ << ", i64 0, i64 " << s.index << "\n";
    }
    if (isMethod) {
      std::string v = newTemp();
      prologue_ << "  " << v << " = ptrtoint ptr %.this to i64\n";
      prologue_ << "  store i64 " << v << ", ptr %.dbg" << dbgSlotIdx_["this"]
                << ".this, align 8\n";
    }
    for (auto& rp : refParams) {
      const std::string& pName = rp.first;
      prologue_ << "  store ptr %." << pName << ", ptr %.dbg" << dbgSlotIdx_[pName]
                << "." << pName << ", align 8\n";
    }
    for (size_t i = 0; i < hf.params.size(); i++) {
      bool isRef = false;
      for (auto& rp : refParams) { if (rp.second == (int)i) { isRef = true; break; } }
      if (isRef) continue;
      const std::string& pName = hf.params[i].first;
      Type pT = hf.params[i].second;
      std::string llvmTy = llvmType(pT);
      if (isAggregateLlvmType(llvmTy)) continue;
      std::string v;
      if (llvmTy == "i64") {
        v = "%." + pName;
      } else if (llvmTy == "ptr") {
        v = newTemp();
        prologue_ << "  " << v << " = ptrtoint ptr %." << pName << " to i64\n";
      } else if (pT.kind == Type::Kind::UInt) {
        v = newTemp();
        prologue_ << "  " << v << " = zext " << llvmTy << " %." << pName << " to i64\n";
      } else if (pT.kind == Type::Kind::Int || pT.kind == Type::Kind::Bool ||
                 pT.kind == Type::Kind::Char) {
        v = newTemp();
        prologue_ << "  " << v << " = sext " << llvmTy << " %." << pName << " to i64\n";
      } else {
        v = newTemp();
        prologue_ << "  " << v << " = bitcast " << llvmTy << " %." << pName << " to i64\n";
      }
      prologue_ << "  store i64 " << v << ", ptr %.dbg" << dbgSlotIdx_[pName]
                << "." << pName << ", align 8\n";
    }
    prologue_ << "  call void @hphl_dbg_enter_frame(i64 " << dbgFnId_
              << ", ptr " << dbgFrame_ << ")\n";
    // meta: locais da função (offset negativo: rbp - offset = bloco + 8*idx)
    DbgFnMeta& fm = dbgFnsMeta_.back();
    for (const auto& s : dbgSlots_) {
      DbgFnMeta::DbgLocMeta lm;
      lm.name = s.name;
      lm.type = dbgTypeName(s.type);
      lm.offset = -(8 * (long long)s.index);
      lm.flags = (s.byRef ? 1 : 0) | (s.isArg ? 2 : 0);
      fm.locs.push_back(std::move(lm));
    }
  }

  // monta o módulo: [define][entry+spills+tls][ALLOCAS hoisted][corpo] — as
  // allocas das variáveis locais só existem após a geração do corpo
  gcFrameEnd(); // M33/v2 Fase 2: array+call register_addrs (N aqui conhecido)
  std::string fnBody = out_.str();
  finalizeGcBody(fnBody);
  out_.swap(moduleBuf);
  if (!wasmEh_ && !release_ && (debug_ || nullChecks_ || !curFnAlwaysInline_)) {
    llvmFnSymbols_.push_back({fname, hf.name});
  }
  const char* fnLinkage = (!isEntry && !sharedLib_ && !wasmEh_) ? "internal " : "";
  out_ << "\n; Function: " << hf.name << "\n";
  out_ << "define " << fnLinkage << retType << " " << fname << "(" << params << ")" << fnAttrs << " {\n";
  out_ << headBuf.str();
  out_ << prologue_.str();
  out_ << fnBody;
}

// ---------------------------------------------------------------------------
// HIR statement generation
// ---------------------------------------------------------------------------
void Irgen::genBlock(const HirStmt* s) {
  if (!s) return;
  switch (s->kind) {
    case HirStmtKind::Block: {
      localSlots_.push_back({});
      for (auto& st : static_cast<const HirBlock*>(s)->stmts) {
        if (curBlockTerminated()) break;
        genHirStmt(st.get());
      }
      // desregistra slots deste escopo no slotStack_ APENAS se o nome também
      // existia num escopo externo (restaura o shadowing). Registros originais
      // ficam: o lowering usa temps de blocos aninhados DEPOIS do bloco
      // (ex. `return __h3` após o bloco do match)
      for (auto& [name, slot] : localSlots_.back()) {
        auto it = slotStack_.find(name);
        if (it != slotStack_.end() && it->second.size() > 1 && it->second.back().first == slot)
          it->second.pop_back();
      }
      localSlots_.pop_back();
      break;
    }
    default:
      genHirStmt(s);
      break;
  }
}

void Irgen::genHirStmt(const HirStmt* s) {
  if (!s) return;
  // Guarda a linha corrente para as mensagens de NullReferenceError.
  if (s->line > 0) curLine_ = s->line;
  // Publica arquivo:linha para o runtime anexar as mensagens de erro.
  // So com null-checks ligado: em -O1+ nenhuma mensagem usa a linha, e os
  // stores num global (um por statement) impedem o LLVM de eliminar uma
  // faixa grande de codigo morto - chegou a inflar o -O2 de um projeto real
  // de 10s para mais de 2 minutos.
  if (nullChecks_ && s->line > 0 && s->kind != HirStmtKind::Block) {
    out_ << "  store i32 " << s->line << ", ptr @.hphl_err_line, align 4\n";
  }
  // F2.4 debug: trap por linha executável (0 = sintético; dedup por linha)
  dbgEmitTrap(s->line);
  switch (s->kind) {
    case HirStmtKind::Block:
      genBlock(s);
      break;
    case HirStmtKind::VarDecl:         genHirVarDecl(static_cast<const HirVarDecl*>(s)); break;
    case HirStmtKind::ExprStmt:        genHirExprStmt(static_cast<const HirExprStmt*>(s)); break;
    case HirStmtKind::Return:         genHirReturn(static_cast<const HirReturn*>(s)); break;
    case HirStmtKind::If:             genHirIf(static_cast<const HirIf*>(s)); break;
    case HirStmtKind::While:          genHirWhile(static_cast<const HirWhile*>(s)); break;
    case HirStmtKind::DoWhile:        genHirDoWhile(static_cast<const HirDoWhile*>(s)); break;
    case HirStmtKind::For:            genHirFor(static_cast<const HirFor*>(s)); break;
    case HirStmtKind::Break: {
      // M11-prep: bloco já terminado (ex.: `return` antes) não emite br morto
      if (!loopStack_.empty()) {
        if (!curBlockTerminated())
          out_ << "  br label %" << loopStack_.back().breakLabel << "\n";
      } else
        out_ << "  unreachable ; break fora de loop\n";
      break;
    }
    case HirStmtKind::Continue: {
      if (!loopStack_.empty()) {
        if (!curBlockTerminated())
          out_ << "  br label %" << loopStack_.back().continueLabel << "\n";
      } else
        out_ << "  unreachable ; continue fora de loop\n";
      break;
    }
    case HirStmtKind::Panic:          genHirPanic(static_cast<const HirPanic*>(s)); break;
    case HirStmtKind::Assert:        genHirAssert(static_cast<const HirAssert*>(s)); break;
    case HirStmtKind::Throw:         genHirThrow(static_cast<const HirThrow*>(s)); break;
    case HirStmtKind::Try:           genHirTry(static_cast<const HirTry*>(s)); break;
    case HirStmtKind::Lock:          genHirLock(static_cast<const HirLock*>(s)); break;
    case HirStmtKind::Scratch:       genHirScratch(static_cast<const HirScratch*>(s)); break;
    case HirStmtKind::Spawn:         genHirSpawnStmt(static_cast<const HirSpawn*>(s)); break;
    case HirStmtKind::Parallel:      genHirParallel(static_cast<const HirParallel*>(s)); break;
    case HirStmtKind::ParallelForeach:
      genHirParallelForeach(static_cast<const HirParallelForeach*>(s)); break;
    default:
      // M20-D 5.1: stmt kind não suportado - emite mensagem mas não pânico
      out_ << "  ; stmt kind " << static_cast<int>(s->kind)
           << " não implementado no backend IR (M20 deferred)\n";
      // continua (sem pânico) para permitir múltiplos stmts
      break;
  }
}

std::string Irgen::findLocalSlot(const std::string& name) {
  auto it = slotStack_.find(name);
  if (it != slotStack_.end() && !it->second.empty()) return it->second.back().first;
  return "%." + name;
}

// Endereço de uma variável de list para o LICM pré-carregar (count/items) no
// preheader do loop.
//
// Antes isto chamava findLocalSlot direto, o que é errado para GLOBAL: sem
// slot no slotStack_, findLocalSlot devolve o fallback "%.<nome>" — um local
// que NUNCA é definido. O IR saía com `load ptr, ptr %.g`, e o LLVM recusava
// o módulo inteiro com "use of undefined value" (sem linha, sem pista de qual
// constructo). Era o que impedia compilar no backend llvm qualquer programa
// com `for (...) { if (g[i] == v) ... }` sobre uma list/map global — que é
// exatamente o callback de scroll do package window.
//
// Um global de list/map/struct vive em .data como um slot ptr, então o
// endereço é o próprio símbolo (o conteúdo é lido pelo load ptr do chamador,
// igual ao caminho de genHirVar).
std::string Irgen::listVarAddress(const std::string& name) {
  if (globalNames_.count(name)) {
    std::string gname = ".Lg_" + name;
    if (tlsOffsets_.count(gname)) return tlsAddr(gname);
    return "@" + gname;
  }
  auto it = slotStack_.find(name);
  if (it != slotStack_.end() && !it->second.empty()) return it->second.back().first;
  return "";
}

std::string Irgen::ensureLocalSlot(const std::string& name, const Type& type) {
  (void)type;
  auto it = slotStack_.find(name);
  if (it != slotStack_.end() && !it->second.empty()) return it->second.back().first;
  return "%." + name;
}

std::string Irgen::declareLocalSlot(const std::string& name, const Type& type) {
  if (localSlots_.empty()) localSlots_.push_back({});
  std::string slot = "%.l" + std::to_string(localCounter_++) + "." + name;
  localSlots_.back()[name] = slot;
  slotStack_[name].push_back({slot, type});
  return slot;
}

// declara o slot e emite o `alloca` no PRÓLOGO (bloco de entrada da função):
// allocas no ponto de declaração dentro de loops crescem a stack por iteração
// no codegen -O0 (chkstk + sub rsp por iteração → stack overflow); o mem2reg
// do -O2 promove de volta a SSA de qualquer forma
std::string Irgen::emitAllocaSlot(const std::string& name, const Type& type) {
  std::string slot = declareLocalSlot(name, type);
  // F2.4 debug: locais de usuário entram no bloco de espelho
  if (debug_ && isUserSlotName(name)) dbgReserveSlot(name, type, false, false);
  prologue_ << "  " << slot << " = alloca " << llvmType(type) << ", align 8\n";
  // M33/v2 Fase 2: alloca com GC-pointer (ou agregado com refs) vira root transiente;
  // zera para o minor nunca ler lixo caso colete antes do primeiro store
  if (canGc_ && (isGcPointerField(type) ||
                 (isAggregateLlvmType(llvmType(type)) && typeMayHoldRef(type)))) {
    std::string lty = llvmType(type);
    prologue_ << "  store " << lty << " " << (lty == "ptr" ? "null" : "zeroinitializer")
              << ", ptr " << slot << ", align 8\n";
    registerGcRootsForSlot(slot, type, prologue_);
  }
  return slot;
}

std::string Irgen::emitAllocaBytes(size_t bytes) {
  std::string slot = "%.stk" + std::to_string(localCounter_++);
  prologue_ << "  " << slot << " = alloca [" << bytes << " x i8], align 8\n";
  return slot;
}

// ---------------------------------------------------------------------------
// F2.4: debug IR/LLVM — espelho dos locais de usuário num bloco [N x i64]
// ---------------------------------------------------------------------------
bool Irgen::isUserSlotName(const std::string& n) {
  return !(n.size() >= 2 && n[0] == '_' && n[1] == '_');
}

int Irgen::dbgReserveSlot(const std::string& name, const Type& type, bool byRef,
                          bool isArg) {
  if (!debug_) return -1;
  auto it = dbgSlotIdx_.find(name);
  if (it != dbgSlotIdx_.end()) return it->second;
  int idx = dbgSlotCount_++;
  DbgSlot s;
  s.name = name;
  s.type = type;
  s.byRef = byRef;
  s.isArg = isArg;
  s.index = idx;
  dbgSlots_.push_back(std::move(s));
  dbgSlotIdx_[name] = idx;
  return idx;
}

std::string Irgen::dbgFieldPtr(const std::string& name) const {
  if (!debug_) return "";
  auto it = dbgSlotIdx_.find(name);
  if (it == dbgSlotIdx_.end()) return "";
  return "%.dbg" + std::to_string(it->second) + "." + name;
}

void Irgen::dbgMirrorStore(const std::string& name, const std::string& val,
                           const Type& t) {
  if (!debug_) return;
  if (isAggregateLlvmType(llvmType(t))) return;
  std::string field = dbgFieldPtr(name);
  if (field.empty()) return;
  std::string v64;
  if (llvmType(t) == "ptr") {
    v64 = newTemp();
    out_ << "  " << v64 << " = ptrtoint ptr " << val << " to i64\n";
  } else {
    v64 = extendToI64(val, t);
  }
  out_ << "  store i64 " << v64 << ", ptr " << field << ", align 8\n";
}

void Irgen::dbgEmitTrap(int line) {
  if (!debug_ || line <= 0 || line == lastTrapLine_) return;
  lastTrapLine_ = line;
  out_ << "  call void @hphl_dbg_trap(i64 " << line << ")\n";
  if (!dbgFnsMeta_.empty()) dbgFnsMeta_.back().traps.push_back(line);
}

std::string Irgen::dbgTypeName(const Type& t) const {
  switch (t.kind) {
    case Type::Kind::Int: return "int";
    case Type::Kind::UInt: return "uint";
    case Type::Kind::Bool: return "bool";
    case Type::Kind::Float: return "float";
    case Type::Kind::Char: return "char";
    case Type::Kind::String: return "string";
    case Type::Kind::List:
      return t.elem ? "list:" + dbgTypeName(*t.elem) : std::string("list");
    case Type::Kind::Class: return "class:" + t.name;
    case Type::Kind::Enum: return "enum:" + t.name;
    case Type::Kind::Array: {
      const Type* p = &t;
      std::string dims;
      while (p && p->kind == Type::Kind::Array) {
        dims += "[" + std::to_string(p->arraySize) + "]";
        p = p->elem.get();
      }
      return (p ? dbgTypeName(*p) : std::string("ptr")) + dims;
    }
    default: return "ptr";
  }
}

// escapa uma string para o formato c"..." do LLVM IR
static std::string irEscape(const std::string& s) {
  std::string out;
  char buf[8];
  for (unsigned char c : s) {
    if (c == '\\' || c == '"') {
      out += '\\';
      out += (char)c;
    } else if (c < 0x20 || c > 0x7E) {
      snprintf(buf, sizeof buf, "\\%02X", (int)c);
      out += buf;
    } else {
      out += (char)c;
    }
  }
  return out;
}

// F2.4 debug: emite @hphl_dbg_meta + tabelas em IR (layout idêntico ao x64:
// fn = {name,file,0,nLocals,locs,nTraps,traps}; loc = {name,type,offset,flags};
// gbl = {name,type,tls,addr,isArray}; cls = {name,nFields,fields};
// fld = {name,type,offset})
void Irgen::emitDebugMeta() {
  int strId = 0;
  auto newStr = [&](const std::string& s) {
    std::string g = "@hphl.dbg.s" + std::to_string(strId++);
    out_ << g << " = private unnamed_addr constant [" << (s.size() + 1)
         << " x i8] c\"" << irEscape(s) << "\\00\"\n";
    return g;
  };
  auto dummy = [&]() {
    std::string g = "@hphl.dbg.s" + std::to_string(strId++);
    out_ << g << " = private unnamed_addr constant [1 x i8] c\"\\00\"\n";
    return g;
  };

  size_t fnCount = dbgFnsMeta_.size();
  std::vector<std::string> fnNames(fnCount), fnFiles(fnCount);
  for (size_t i = 0; i < fnCount; i++) {
    fnNames[i] = newStr(dbgFnsMeta_[i].name);
    fnFiles[i] = newStr(dbgFnsMeta_[i].file);
  }
  size_t gblCount = sem_.globals().size();
  std::vector<std::string> gblName(gblCount), gblType(gblCount), gblAddr(gblCount);
  std::vector<long long> gblTls(gblCount), gblArray(gblCount);
  for (size_t i = 0; i < gblCount; i++) {
    const auto* g = sem_.globals()[i];
    bool tls = g->storage == StoragePolicy::ThreadLocal;
    gblName[i] = newStr(g->name);
    gblType[i] = newStr(dbgTypeName(g->type));
    gblTls[i] = tls ? (tlsOffsets_.count(".Lg_" + g->name) ? tlsOffsets_[".Lg_" + g->name] : 0) : -1;
    gblAddr[i] = tls ? dummy() : "@.Lg_" + g->name;
    gblArray[i] = g->type.kind == Type::Kind::Array ? 1 : 0;
  }
  size_t clsCount = sem_.classes().size();
  std::vector<std::string> clsName(clsCount);
  std::vector<std::vector<std::string>> clsFldName(clsCount), clsFldType(clsCount);
  std::vector<std::vector<long long>> clsFldOff(clsCount);
  size_t ci = 0;
  for (const auto& [canon, cinfo] : sem_.classes()) {
    clsName[ci] = newStr(canon);
    for (const auto& [fname, fmeta] : cinfo.fields) {
      clsFldName[ci].push_back(newStr(fname));
      clsFldType[ci].push_back(newStr(dbgTypeName(fmeta.first)));
      clsFldOff[ci].push_back(fmeta.second);
    }
    ci++;
  }

  out_ << "\n; F2.4: meta do debugger\n";
  // funções
  out_ << "@hphl.dbg.fns = global [" << fnCount << " x i64] [";
  for (size_t i = 0; i < fnCount; i++) {
    if (i) out_ << ", ";
    out_ << "i64 ptrtoint (ptr @hphl.dbg.fn" << i << " to i64)";
  }
  out_ << "]\n";
  for (size_t i = 0; i < fnCount; i++) {
    const auto& m = dbgFnsMeta_[i];
    size_t L = m.locs.size(), T = m.traps.size();
    std::vector<std::string> locName(L), locType(L);
    for (size_t k = 0; k < L; k++) {
      locName[k] = newStr(m.locs[k].name);
      locType[k] = newStr(m.locs[k].type);
    }
    std::string locsG = "@hphl.dbg.fn" + std::to_string(i) + ".locs";
    if (L == 0) {
      out_ << locsG << " = global [1 x i64] [i64 ptrtoint (ptr " << dummy()
           << " to i64)]\n";
    } else {
      out_ << locsG << " = global [" << L << " x i64] [";
      for (size_t k = 0; k < L; k++) {
        if (k) out_ << ", ";
        out_ << "i64 ptrtoint (ptr @hphl.dbg.fn" << i << ".loc" << k << " to i64)";
      }
      out_ << "]\n";
    }
    for (size_t k = 0; k < L; k++) {
      out_ << "@hphl.dbg.fn" << i << ".loc" << k << " = global [4 x i64] [i64 ptrtoint (ptr "
           << locName[k] << " to i64), i64 ptrtoint (ptr " << locType[k]
           << " to i64), i64 " << m.locs[k].offset << ", i64 " << m.locs[k].flags << "]\n";
    }
    std::string trapsG = "@hphl.dbg.fn" + std::to_string(i) + ".traps";
    if (T == 0) {
      out_ << trapsG << " = global [1 x i64] [i64 0]\n";
    } else {
      out_ << trapsG << " = global [" << T << " x i64] [";
      for (size_t k = 0; k < T; k++) {
        if (k) out_ << ", ";
        out_ << "i64 " << m.traps[k];
      }
      out_ << "]\n";
    }
    out_ << "@hphl.dbg.fn" << i << " = global [7 x i64] [i64 ptrtoint (ptr "
         << fnNames[i] << " to i64), i64 ptrtoint (ptr " << fnFiles[i]
         << " to i64), i64 0, i64 " << L << ", i64 ptrtoint (ptr " << locsG
         << " to i64), i64 " << T << ", i64 ptrtoint (ptr " << trapsG
         << " to i64)]\n";
  }
  // globais
  out_ << "@hphl.dbg.globs = global [" << gblCount << " x i64] [";
  for (size_t i = 0; i < gblCount; i++) {
    if (i) out_ << ", ";
    out_ << "i64 ptrtoint (ptr @hphl.dbg.gbl" << i << " to i64)";
  }
  out_ << "]\n";
  for (size_t i = 0; i < gblCount; i++) {
    out_ << "@hphl.dbg.gbl" << i << " = global [5 x i64] [i64 ptrtoint (ptr "
         << gblName[i] << " to i64), i64 ptrtoint (ptr " << gblType[i]
         << " to i64), i64 " << gblTls[i] << ", i64 ptrtoint (ptr " << gblAddr[i]
         << " to i64), i64 " << gblArray[i] << "]\n";
  }
  // classes
  out_ << "@hphl.dbg.clss = global [" << clsCount << " x i64] [";
  for (size_t i = 0; i < clsCount; i++) {
    if (i) out_ << ", ";
    out_ << "i64 ptrtoint (ptr @hphl.dbg.cls" << i << " to i64)";
  }
  out_ << "]\n";
  for (size_t i = 0; i < clsCount; i++) {
    size_t F = clsFldName[i].size();
    std::string fldsG = "@hphl.dbg.cls" + std::to_string(i) + ".flds";
    if (F == 0) {
      out_ << fldsG << " = global [1 x i64] [i64 0]\n";
    } else {
      out_ << fldsG << " = global [" << F << " x i64] [";
      for (size_t k = 0; k < F; k++) {
        if (k) out_ << ", ";
        out_ << "i64 ptrtoint (ptr @hphl.dbg.cls" << i << ".fld" << k << " to i64)";
      }
      out_ << "]\n";
    }
    for (size_t k = 0; k < F; k++) {
      out_ << "@hphl.dbg.cls" << i << ".fld" << k << " = global [3 x i64] [i64 ptrtoint (ptr "
           << clsFldName[i][k] << " to i64), i64 ptrtoint (ptr " << clsFldType[i][k]
           << " to i64), i64 " << clsFldOff[i][k] << "]\n";
    }
    out_ << "@hphl.dbg.cls" << i << " = global [3 x i64] [i64 ptrtoint (ptr "
         << clsName[i] << " to i64), i64 " << F << ", i64 ptrtoint (ptr " << fldsG
         << " to i64)]\n";
  }
  // cabeçalho
  out_ << "@hphl_dbg_meta = global [6 x i64] [i64 " << fnCount
       << ", i64 ptrtoint (ptr @hphl.dbg.fns to i64), i64 " << gblCount
       << ", i64 ptrtoint (ptr @hphl.dbg.globs to i64), i64 " << clsCount
       << ", i64 ptrtoint (ptr @hphl.dbg.clss to i64)]\n";
}

// endereço do slot threadlocal no bloco da thread corrente
// (hphl_tls_block + offset; espelha o modelo do codegen x64)
std::string Irgen::tlsAddr(const std::string& label) {
  auto it = tlsOffsets_.find(label);
  int off = (it != tlsOffsets_.end()) ? it->second : 0;
  std::string block = newTemp();
  out_ << "  " << block << " = call ptr @hphl_tls_block()\n";
  std::string addr = newTemp();
  out_ << "  " << addr << " = getelementptr inbounds i8, ptr " << block
       << ", i64 " << off << "\n";
  return addr;
}

Type Irgen::actualTypeOf(const HirExpr* e) {
  if (e && e->kind == HirExprKind::Var) {
    auto it = slotStack_.find(static_cast<const HirVar*>(e)->name);
    if (it != slotStack_.end() && !it->second.empty()) return it->second.back().second;
  }
  return e ? e->type : Type::makeInt(64);
}

void Irgen::genHirVarDecl(const HirVarDecl* vd) {
  if (!vd) return;
  std::string allocaName = emitAllocaSlot(vd->name, vd->type);
  if (vd->isVolatile) volatileSlots_.insert(allocaName);
  std::string llvmTy = llvmType(vd->type);
  if (vd->type.kind == Type::Kind::List) {
    // list: init com valor avalia e guarda; sem init cria vazia (ver x64)
    //
    // B10: `list<T> xs = {e1, e2, ...}` — o init e' um ArrayLit, que no IR
    // monta um ARRAY (elementos no offset 0). Guardar esse ponteiro como se
    // fosse a lista dava `xs.Length` = o primeiro elemento (o count da
    // lista esta no offset 0, mas no array o offset 0 e' o elemento 0).
    //
    // Aqui a lista e' criada e os elementos adicionados — como o x64 faz
    // (codegen/expr_hir.cpp:984).
    if (vd->init && vd->init->kind == HirExprKind::ArrayLit) {
      const HirArrayLit* al = static_cast<const HirArrayLit*>(vd->init.get());
      std::string nt = newTemp();
      Type et = vd->type.elem ? *vd->type.elem : Type::makeInt(32);
      long long elemSz = vd->type.elem ? sem_.listElemSizeOf(*vd->type.elem) : 8;
      long long scan = vd->type.elem ? (sem_.listScanOf(*vd->type.elem) ? 1 : 0) : 1;
      out_ << "  " << nt << " = call noalias ptr @hphl_list_new_elem(i64 " << elemSz
           << ", i64 " << scan << ")\n";
      for (auto& el : al->elements) {
        std::string val = genHirExpr(el.get());
        emitListAddInline(nt, et, val, actualTypeOf(el.get()));
      }
      out_ << "  store ptr " << nt << ", ptr " << allocaName << ", align 8\n";
      dbgMirrorStore(vd->name, nt, vd->type);
    } else if (vd->init) {
      std::string val = toI8Store(genHirExpr(vd->init.get()), vd->init.get(), vd->type);
      std::string converted = convertForStore(val, actualTypeOf(vd->init.get()), llvmTy);
      out_ << "  store " << llvmTy << " " << converted << ", ptr " << allocaName << ", align 8\n";
      dbgMirrorStore(vd->name, converted, vd->type);
    } else {
      // list: objeto criado na declaração (o epílogo só libera criados)
      std::string nt = newTemp();
      long long elemSz = vd->type.elem ? sem_.listElemSizeOf(*vd->type.elem) : 8;
      long long scan = vd->type.elem ? (sem_.listScanOf(*vd->type.elem) ? 1 : 0) : 1;
      out_ << "  " << nt << " = call noalias ptr @hphl_list_new_elem(i64 " << elemSz
           << ", i64 " << scan << ")\n";
      out_ << "  store ptr " << nt << ", ptr " << allocaName << ", align 8\n";
      dbgMirrorStore(vd->name, nt, vd->type);
    }
    trackLocal(vd->name, allocaName, vd->type, vd->storage);
    // Só `new list<T>()` / sem init é dono do handle. Init de campo/índice/
    // chamada é empréstimo: o escopo NÃO pode liberar (o dono continua vivo).
    // `list b = a;` transfere a posse de `a` para `b`.
    if (vd->init) {
      if (vd->init->kind == HirExprKind::Var) {
        auto* sv = static_cast<const HirVar*>(vd->init.get());
        if (sv->name != vd->name && !sv->isGlobal && !sv->isThisField &&
            trackedLocalOwned(sv->name))
          escapeLocal(sv->name); // fonte deixa de liberar; destino é dono
        else
          escapeLocal(vd->name); // fonte emprestada/global: destino empresta
      } else if (!isFreshListInitHir(vd->init.get())) {
        escapeLocal(vd->name);
      }
    }
    // RETURN: a lista ja foi montada e guardada acima. Sem isto, o bloco
    // generico do fim reavaliava `vd->init` e guardava o resultado POR
    // CIMA da lista — e como o init de `list<T> x = {e1, e2}` e' um
    // ArrayLit (que no IR monta um ARRAY, nao uma lista), o slot ficava
    // com um array: `x.Length` lia o primeiro elemento em vez do count.
    //
    // O x64 tem o mesmo `return` (codegen/expr_hir.cpp:1050).
    return;
  }
  if (vd->type.kind == Type::Kind::Map && !vd->init) {
    Type kt = vd->type.elem ? *vd->type.elem : Type::makeInt(64);
    Type vt = vd->type.elem2 ? *vd->type.elem2 : Type::makeInt(64);
    std::string nt = newTemp();
    out_ << "  " << nt << " = call noalias ptr @hphl_map_new_typed(i64 "
         << collElemSize(kt) << ", i64 " << collElemSize(vt) << ", i64 "
         << collMapFlags(kt, vt) << ")\n";
    out_ << "  store ptr " << nt << ", ptr " << allocaName << ", align 8\n";
    dbgMirrorStore(vd->name, nt, vd->type);
    trackLocal(vd->name, allocaName, vd->type, vd->storage);
  }
  if (vd->type.kind == Type::Kind::Set && !vd->init) {
    Type et = vd->type.elem ? *vd->type.elem : Type::makeInt(64);
    std::string nt = newTemp();
    out_ << "  " << nt << " = call noalias ptr @hphl_set_new_typed(i64 "
         << collElemSize(et) << ", i64 " << collSetFlags(et) << ")\n";
    out_ << "  store ptr " << nt << ", ptr " << allocaName << ", align 8\n";
    dbgMirrorStore(vd->name, nt, vd->type);
    trackLocal(vd->name, allocaName, vd->type, vd->storage);
  }
  if (isAggregateLlvmType(llvmTy) && !vd->init) {
    out_ << "  store " << llvmTy << " zeroinitializer, ptr " << allocaName << ", align 8\n";
  }
  if (vd->type.kind == Type::Kind::Mutex || vd->type.kind == Type::Kind::Semaphore ||
      vd->type.kind == Type::Kind::Event || vd->type.kind == Type::Kind::Barrier) {
    // primitivas de sincronização: o handle nasce na declaração
    // (semaphore/barrier recebem o contador; mutex/event não)
    std::string h;
    if (vd->type.kind == Type::Kind::Semaphore) {
      h = newTemp();
      out_ << "  " << h << " = call noalias ptr @hphl_semaphore_new(i64 " << vd->primitiveInit << ")\n";
    } else if (vd->type.kind == Type::Kind::Barrier) {
      h = newTemp();
      out_ << "  " << h << " = call noalias ptr @hphl_barrier_new(i64 " << vd->primitiveInit << ")\n";
    } else if (vd->type.kind == Type::Kind::Mutex) {
      h = newTemp();
      out_ << "  " << h << " = call noalias ptr @hphl_mutex_new()\n";
    } else {
      h = newTemp();
      out_ << "  " << h << " = call noalias ptr @hphl_event_new()\n";
    }
    out_ << "  store ptr " << h << ", ptr " << allocaName << ", align 8\n";
    dbgMirrorStore(vd->name, h, vd->type);
  }
  if (vd->type.kind == Type::Kind::Class && !vd->init) {
    // A2 (interface como tipo): sem init nasce null (sem ctor/default;
    // `@Lvt_<iface>` sequer existe)
    if (isInterfaceType(vd->type)) {
      out_ << "  store ptr null, ptr " << allocaName << ", align 8\n";
      dbgMirrorStore(vd->name, "null", vd->type);
    } else {
      // class/struct sem inicializador: aloca do heap rastreado
      auto& ci = sem_.classes().at(vd->type.name);
      std::string ptr = newTemp();
      auto idit = classIds_.find(vd->type.name);
      if (ci.decl && ci.decl->isStruct) {
        ptr = emitAllocaBytes(ci.size);
        out_ << "  call void @llvm.memset.p0.i64(ptr align 8 " << ptr
             << ", i8 0, i64 " << ci.size << ", i1 false)\n";
      } else if (idit != classIds_.end() && idit->second > 0) {
        out_ << "  " << ptr << " = call noalias ptr @hphl_shared_alloc_typed(i64 "
             << ci.size << ", i32 " << idit->second << ")\n";
      } else {
        out_ << "  " << ptr << " = call noalias ptr @hphl_shared_alloc(i64 " << ci.size << ")\n";
      }
      if (ci.hasVptr && !sem_.vslots().empty())
        out_ << "  store ptr @\"Lvt_" << vd->type.name << "\", ptr " << ptr << ", align 8\n"; // M10: vptr
      out_ << "  store ptr " << ptr << ", ptr " << allocaName << ", align 8\n";
      dbgMirrorStore(vd->name, ptr, vd->type);
      if (vd->storage == StoragePolicy::Arena || vd->storage == StoragePolicy::Pool ||
          vd->storage == StoragePolicy::Shared) {
        trackLocal(vd->name, allocaName, vd->type, vd->storage);
      }
    }
  }
  if (vd->type.kind == Type::Kind::Class && vd->init) {
    if (!isInterfaceType(vd->type) &&
        (vd->storage == StoragePolicy::Arena || vd->storage == StoragePolicy::Pool ||
         vd->storage == StoragePolicy::Shared)) {
      trackLocal(vd->name, allocaName, vd->type, vd->storage);
    }
  }
  if (vd->type.kind == Type::Kind::Array && !vd->init) {
    // v0.46 / v2 MEM-008: array local fixo escalar nao-escapante vai para stack alloca + memset (0 allocs/leaks!)
    int totalBytes = (vd->type.isSoa && vd->type.elem && vd->type.elem->kind == Type::Kind::Class)
                         ? sem_.soaTotalBytes(vd->type.elem->name, vd->type.arraySize)
                         : typeSize(vd->type);
    bool elemHasRef = vd->type.elem && typeMayHoldRef(*vd->type.elem);
    if (vd->stackPromotable && !elemHasRef && totalBytes > 0 && totalBytes <= 65536) {
      std::string p2 = emitAllocaBytes((size_t)totalBytes);
      out_ << "  call void @llvm.memset.p0.i64(ptr align 8 " << p2
           << ", i8 0, i64 " << totalBytes << ", i1 false)\n";
      out_ << "  store ptr " << p2 << ", ptr " << allocaName << ", align 8\n";
      dbgMirrorStore(vd->name, p2, vd->type);
      stackPromotedVars_.insert(vd->name);
    } else {
      std::string p2 = newTemp();
      out_ << "  " << p2 << " = call noalias ptr @calloc(i64 1, i64 "
           << totalBytes << ")\n";
      out_ << "  store ptr " << p2 << ", ptr " << allocaName << ", align 8\n";
      dbgMirrorStore(vd->name, p2, vd->type);
      if (isPointerPolicy(vd->storage)) {
        trackLocal(vd->name, allocaName, vd->type, vd->storage);
      }
    }
  }
  if (vd->init && vd->init->kind == HirExprKind::New &&
      canStackPromoteNew(static_cast<const HirNew*>(vd->init.get()))) {
    stackPromotedVars_.insert(vd->name);
  }
  if (vd->init) {
    if (vd->init->kind == HirExprKind::Var) {
      const HirVar* sv = static_cast<const HirVar*>(vd->init.get());
      if (isRefPointerType(vd->type) && isRefPointerType(sv->type)) {
        escapeLocal(sv->name);
      }
    }
    std::string val = toI8Store(genHirExpr(vd->init.get()), vd->init.get(), vd->type);
    // struct: cópia por valor, exceto quando o init jÃ¡ é bloco fresco
    // (new / chamada de ctor) — cópia na stack para variáveis locais.
    //
    // Init NULO em struct: em vez de copiar de um ponteiro nulo (o
    // genStructStackCopy geraria llvm.memcpy com src = null e o processo
    // morreria com ACCESS VIOLATION), aloca um bloco zerado. Foi o que
    // quebrou `a = cond ? new C(...) : new C(...)`: o temp do ternário é
    // declarado com hDefaultValue(struct), que é hNull, e o default
    // "zerado" do HP-HL para struct é o valor zero.
    if (isStructType(vd->type) &&
        (!isFreshAlloc(vd->init.get()) || vd->init->kind == HirExprKind::NullLit)) {
      if (vd->init->kind == HirExprKind::NullLit) {
        std::string canon = canonClassName(vd->type.name);
        size_t sz = sem_.classes().at(canon).size;
        std::string slot = emitAllocaBytes(sz);
        out_ << "  call void @llvm.memset.p0.i64(ptr align 8 " << slot
             << ", i8 0, i64 " << sz << ", i1 false)\n";
        val = slot;
      } else {
        val = genStructStackCopy(vd->type, val);
      }
    }
    std::string converted = convertForStore(val, actualTypeOf(vd->init.get()), llvmTy);
    std::string slotTy = ptrTo(llvmTy);
    const char* vol = volatileSlots_.count(allocaName) ? "volatile " : "";
    out_ << "  store " << vol << llvmTy << " " << converted << ", " << slotTy << " " << allocaName << ", align 8\n";
    dbgMirrorStore(vd->name, converted, vd->type);
  }
}

void Irgen::genHirExprStmt(const HirExprStmt* es) {
  genHirExpr(es->expr.get());
}

// Normaliza uma condição HIR (i1 de comparação, i8 de bool, iN de inteiro)
// para i1. Devolve o nome SSA de tipo i1 a usar em `br i1`.
std::string Irgen::genHirCondI1(const HirExpr* cond) {
  if (!cond) return "0";
  std::string val = genHirExpr(cond);
  if (cond->kind == HirExprKind::Binary && cond->type.kind == Type::Kind::Bool) {
    const HirBinary* b = static_cast<const HirBinary*>(cond);
    if (b->op != BinOp::And && b->op != BinOp::Or) {
      // comparações já devolvem i1
      return val;
    }
    // and/or com operandos i8 (bools): resultado é i8 → truncar para i1
    std::string cmpTmp = newTemp();
    out_ << "  " << cmpTmp << " = trunc i8 " << val << " to i1\n";
    return cmpTmp;
  }
  if (cond->kind == HirExprKind::Unary && cond->type.kind == Type::Kind::Bool) {
    // ! bool já devolve i1
    return val;
  }
  std::string condType;
  if (cond->type.kind == Type::Kind::Bool) {
    condType = "i8";
  } else {
    condType = llvmType(cond->type);
  }
  std::string cmpTmp = newTemp();
  if (condType == "i1") {
    cmpTmp = val;
  } else if (condType == "i8") {
    out_ << "  " << cmpTmp << " = trunc i8 " << val << " to i1\n";
  } else {
    out_ << "  " << cmpTmp << " = icmp ne " << condType << " " << val << ", 0\n";
  }
  return cmpTmp;
}

// true se a última linha emitida é um rótulo de bloco (o bloco corrente não
// tem terminator — ex.: join `if.end:` de um `if` cujo ramo faz return)
bool Irgen::lastLineIsLabel() {
  std::string s = out_.str();
  size_t pos = s.find_last_not_of(" \t\r\n");
  if (pos == std::string::npos) return false;
  size_t eol = s.rfind('\n', pos);
  size_t lineStart = (eol == std::string::npos) ? 0 : eol + 1;
  std::string line = s.substr(lineStart, pos - lineStart + 1);
  return !line.empty() && line.back() == ':';
}

// M11-prep: true se o bloco corrente JÁ tem terminator (ret/br/unreachable).
// O LLVM 22 rejeita terminador duplicado (`ret void` seguido de `br`) — o
// padrão `if (c) { return; } ...` gerava br morto após o ret. Descoberto
// pelo demo Snake no wasm32.
bool Irgen::curBlockTerminated() {
  std::string s = out_.str();
  size_t pos = s.find_last_not_of(" \t\r\n");
  if (pos == std::string::npos) return false;
  size_t eol = s.rfind('\n', pos);
  size_t lineStart = (eol == std::string::npos) ? 0 : eol + 1;
  std::string line = s.substr(lineStart, pos - lineStart + 1);
  if (!line.empty() && line[0] == ' ') {
    size_t ns = line.find_first_not_of(" \t");
    if (ns != std::string::npos) line = line.substr(ns);
  }
  return line.rfind("ret ", 0) == 0 || line.rfind("br ", 0) == 0 ||
         line.rfind("unreachable", 0) == 0 || line.rfind("switch ", 0) == 0;
}

// emite `br label %X` apenas se o bloco corrente ainda não tem terminator
void Irgen::emitBrIfOpen(const std::string& label) {
  if (!curBlockTerminated()) out_ << "  br label %" << label << "\n";
}

// Emite `br i1 <cond>, label %<true>, label %<false>` normalizando a condição.
void Irgen::emitCondBranch(const HirExpr* cond,
                           const std::string& trueLabel,
                           const std::string& falseLabel,
                           int branchHint) {
  std::string c = genHirCondI1(cond);
  out_ << "  br i1 " << c << ", label %" << trueLabel << ", label %" << falseLabel;
  if (branchHint > 0) out_ << ", !prof !0";
  else if (branchHint < 0) out_ << ", !prof !1";
  out_ << "\n";
}

void Irgen::genHirReturn(const HirReturn* r) {
  returned_ = true;
  if (debug_) out_ << "  call void @hphl_dbg_leave()\n";
  if (inTask_) {
    // return da tarefa sintética: grava o payload no slot res (8 bytes) e
    // retorna; o runtime guarda t->result para o Wait()/await
    if (r->value) {
      std::string val = genHirExpr(r->value.get());
      std::string slot = newTemp();
      out_ << "  " << slot << " = bitcast ptr %.res to ptr\n";
      if (isPointerType(r->value->type)) {
        std::string p = newTemp();
        out_ << "  " << p << " = bitcast " << llvmType(r->value->type) << " " << val
             << " to ptr\n";
        out_ << "  store ptr " << p << ", ptr " << slot << ", align 8\n";
      } else {
        std::string s64 = newTemp();
        out_ << "  " << s64 << " = bitcast ptr %.res to i64*\n";
        std::string v64 = extendToI64(val, r->value->type);
        out_ << "  store i64 " << v64 << ", i64* " << s64 << ", align 8\n";
      }
    }
    emitScopeReleases(""); // M33/v2 Fase 3
    emitGcPop(); // M33/v2 Fase 2
    out_ << "  ret void\n";
    return;
  }
  if (r->value) {
    std::string val = genHirExpr(r->value.get());
    std::string excludeVar = "";
    if (r->value->kind == HirExprKind::Var && r->value->type.kind != Type::Kind::Tuple) {
      excludeVar = static_cast<const HirVar*>(r->value.get())->name;
    }
    // M15.1: entry point SEMPRE retorna i32 (independente do tipo declarado)
    bool entryFix = curFnDecl_ && curFnDecl_->isEntryPoint;
    std::string retTy =
        entryFix ? std::string("i32") : llvmType(curFnRetType_);
    if ((curFnRetType_.kind == Type::Kind::Bool || curFnRetType_.kind == Type::Kind::Char) &&
        exprProducesI1(r->value.get())) {
      std::string ext = newTemp();
      out_ << "  " << ext << " = zext i1 " << val << " to i8\n";
      val = ext;
    }
    std::string converted = convertForStore(val, actualTypeOf(r->value.get()), retTy);
    // Struct e' tipo de valor: o valor que ESCAPA (return) tem de estar num
    // bloco independente, nao num temporario de frame.
    //
    // Antes isto tinha `&& !curFnAlwaysInline_`: a copia era pulada em
    // funcoes `alwaysinline`, achando que o frame do callee nao existia
    // (porque o LLVM inlineia). Mas a definicao e' `alwaysinline` e o
    // CALL SITE nao e — o LLVM nao inlineia, o frame do callee morre, e o
    // ponteiro devolvido passa a apontar para lixo de pilha.
    //
    // Sintoma: `EntityManager.Spawn()` devolvia `index = 1215764769`
    // (0x484F4C41, dado residual da pilha) em vez de 0. Como esse index
    // virava limite de array em `Ensure()` (`while (sparse.Length <= index)`),
    // um unico Spawn corrompido travava o processo em loop efetivo infinito.
    //
    // O x64 copia SEMPRE (codegen/expr_hir.cpp: genStructCopy no return).
    // Aqui tambem: a copia e' o que mantem o valor vivo apos o return.
    if (curFnSret_) {
      if (converted == "null") {
        out_ << "  call void @llvm.memset.p0.i64(ptr align 8 %.sret, i8 0, i64 "
             << curFnSretSize_ << ", i1 false)\n";
      } else {
        out_ << "  call void @llvm.memcpy.p0.p0.i64(ptr align 8 %.sret, ptr align 8 "
             << converted << ", i64 " << curFnSretSize_ << ", i1 false)\n";
      }
      emitScopeReleases(excludeVar);
      emitGcPop();
      out_ << "  ret void\n";
      return;
    }
    if (isStructType(curFnRetType_)) {
      converted = genStructCopy(curFnRetType_, converted);
    }
    emitScopeReleases(excludeVar); // M33/v2 Fase 3: libera antes do pop e ret
    emitGcPop(); // M33/v2 Fase 2: pop antes do ret (valor já computado acima)
    out_ << "  ret " << retTy << " " << converted << "\n";
  } else {
    // M15.1: return vazio no entry point → `ret i32 0` (main é i32)
    emitScopeReleases(""); // M33/v2 Fase 3
    emitGcPop(); // M33/v2 Fase 2
    if (curFnDecl_ && curFnDecl_->isEntryPoint) {
      out_ << "  ret i32 0\n";
    } else {
      out_ << "  ret void\n";
    }
  }}

void Irgen::genHirIf(const HirIf* ifs) {
  std::string thenLabel = newLabel("if.then");
  std::string elseLabel = newLabel("if.else");
  std::string endLabel = newLabel("if.end");

  emitCondBranch(ifs->cond.get(), thenLabel, ifs->elseBranch ? elseLabel : endLabel, ifs->branchHint);

  out_ << thenLabel << ":\n";
  branchDepth_++;
  if (ifs->thenBranch) genBlock(ifs->thenBranch.get());
  branchDepth_--;
  emitBrIfOpen(endLabel);

  if (ifs->elseBranch) {
    out_ << elseLabel << ":\n";
    branchDepth_++;
    genBlock(ifs->elseBranch.get());
    branchDepth_--;
    emitBrIfOpen(endLabel);
  }

  out_ << endLabel << ":\n";
}

void Irgen::emitSafepointPoll() {
  std::string flag = newTemp();
  std::string hit = newTemp();
  std::string slowLbl = newLabel("sp.slow");
  std::string contLbl = newLabel("sp.cont");
  out_ << "  " << flag << " = load atomic i32, ptr @hphl_gc_stw_flag monotonic, align 4\n";
  out_ << "  " << hit << " = icmp ne i32 " << flag << ", 0\n";
  out_ << "  br i1 " << hit << ", label %" << slowLbl << ", label %" << contLbl << "\n";
  out_ << slowLbl << ":\n";
  out_ << "  call void @hphl_gc_safepoint_slow()\n";
  out_ << "  br label %" << contLbl << "\n";
  out_ << contLbl << ":\n";
}

bool Irgen::exprContainsCallForSafepoint(const HirExpr* e) {
  if (!e) return false;
  switch (e->kind) {
    case HirExprKind::Call: {
      auto* c = static_cast<const HirCall*>(e);
      if (c->kind != HirCallKind::PrimOp && c->kind != HirCallKind::Sqrt &&
          c->kind != HirCallKind::ClockNs && c->kind != HirCallKind::AddrOf &&
          c->kind != HirCallKind::AddrOfFunc) {
        return true;
      }
      for (const auto& a : c->args) {
        if (exprContainsCallForSafepoint(a.get())) return true;
      }
      return false;
    }
    case HirExprKind::New:
    case HirExprKind::Spawn:
    case HirExprKind::Await:
      return true;
    case HirExprKind::Binary: {
      auto* b = static_cast<const HirBinary*>(e);
      return exprContainsCallForSafepoint(b->lhs.get()) || exprContainsCallForSafepoint(b->rhs.get());
    }
    case HirExprKind::Unary: {
      auto* u = static_cast<const HirUnary*>(e);
      return exprContainsCallForSafepoint(u->operand.get());
    }
    case HirExprKind::Assign: {
      auto* a = static_cast<const HirAssign*>(e);
      return exprContainsCallForSafepoint(a->target.get()) || exprContainsCallForSafepoint(a->value.get());
    }
    case HirExprKind::Member: {
      auto* m = static_cast<const HirMember*>(e);
      return exprContainsCallForSafepoint(m->object.get());
    }
    case HirExprKind::Index: {
      auto* ix = static_cast<const HirIndex*>(e);
      return exprContainsCallForSafepoint(ix->object.get()) || exprContainsCallForSafepoint(ix->index.get());
    }
    case HirExprKind::Cast: {
      auto* c = static_cast<const HirCast*>(e);
      return exprContainsCallForSafepoint(c->operand.get());
    }
    case HirExprKind::LoadAt: {
      auto* l = static_cast<const HirLoadAt*>(e);
      return exprContainsCallForSafepoint(l->subject.get());
    }
    case HirExprKind::PtrAsOffset: {
      auto* p = static_cast<const HirPtrAsOffset*>(e);
      return exprContainsCallForSafepoint(p->base.get()) || exprContainsCallForSafepoint(p->offset.get());
    }
    case HirExprKind::OptCtor: {
      auto* o = static_cast<const HirOptCtor*>(e);
      return exprContainsCallForSafepoint(o->arg.get());
    }
    case HirExprKind::ArrayLit: {
      auto* a = static_cast<const HirArrayLit*>(e);
      for (const auto& el : a->elements) {
        if (exprContainsCallForSafepoint(el.get())) return true;
      }
      return false;
    }
    case HirExprKind::TupleLit: {
      auto* t = static_cast<const HirTupleLit*>(e);
      for (const auto& el : t->elements) {
        if (exprContainsCallForSafepoint(el.get())) return true;
      }
      return false;
    }
    default:
      return false;
  }
}

bool Irgen::stmtContainsLoopOrCallForSafepoint(const HirStmt* s) {
  if (!s) return false;
  switch (s->kind) {
    case HirStmtKind::While:
    case HirStmtKind::DoWhile:
    case HirStmtKind::For:
    case HirStmtKind::Parallel:
    case HirStmtKind::ParallelForeach:
    case HirStmtKind::Spawn:
      return true;
    case HirStmtKind::Block: {
      auto* b = static_cast<const HirBlock*>(s);
      for (const auto& st : b->stmts) {
        if (stmtContainsLoopOrCallForSafepoint(st.get())) return true;
      }
      return false;
    }
    case HirStmtKind::VarDecl: {
      auto* v = static_cast<const HirVarDecl*>(s);
      return exprContainsCallForSafepoint(v->init.get());
    }
    case HirStmtKind::ExprStmt: {
      auto* e = static_cast<const HirExprStmt*>(s);
      return exprContainsCallForSafepoint(e->expr.get());
    }
    case HirStmtKind::Return: {
      auto* r = static_cast<const HirReturn*>(s);
      return exprContainsCallForSafepoint(r->value.get());
    }
    case HirStmtKind::If: {
      auto* i = static_cast<const HirIf*>(s);
      return exprContainsCallForSafepoint(i->cond.get()) ||
             stmtContainsLoopOrCallForSafepoint(i->thenBranch.get()) ||
             stmtContainsLoopOrCallForSafepoint(i->elseBranch.get());
    }
    case HirStmtKind::Lock: {
      auto* l = static_cast<const HirLock*>(s);
      return stmtContainsLoopOrCallForSafepoint(l->body.get());
    }
    case HirStmtKind::Try: {
      auto* t = static_cast<const HirTry*>(s);
      return stmtContainsLoopOrCallForSafepoint(t->body.get()) ||
             stmtContainsLoopOrCallForSafepoint(t->catchBody.get());
    }
    case HirStmtKind::Scratch: {
      auto* sc = static_cast<const HirScratch*>(s);
      return stmtContainsLoopOrCallForSafepoint(sc->body.get());
    }
    default:
      return false;
  }
}

void Irgen::genHirWhile(const HirWhile* w) {
  std::string condLabel = newLabel("while.cond");
  std::string bodyLabel = newLabel("while.body");
  std::string endLabel = newLabel("while.end");

  // LICM: pré-carrega buffers de listas invariantes no preheader do while
  std::set<std::string> indexedLists;
  if (w->body) collectIndexedListVars(w->body.get(), indexedLists);
  std::vector<std::string> hoistedInThisLoop;
  for (const auto& listVar : indexedLists) {
    if (!isVarModifiedInStmt(w->body.get(), listVar) &&
        (!w->cond || !isVarModifiedInExpr(w->cond.get(), listVar))) {
      std::string slot = this->listVarAddress(listVar);
      if (!slot.empty()) {
        std::string lval = newTemp();
        out_ << "  " << lval << " = load ptr, ptr " << slot << ", align 8\n";
        std::string lcount = newTemp();
        out_ << "  " << lcount << " = load i64, ptr " << lval << ", align 8\n";
        std::string lslot = newTemp();
        out_ << "  " << lslot << " = getelementptr inbounds i8, ptr " << lval << ", i64 16\n";
        std::string litems = newTemp();
        out_ << "  " << litems << " = load ptr, ptr " << lslot << ", align 8\n";
        hoistedLists_[listVar].push_back({lval, lcount, litems});
        hoistedInThisLoop.push_back(listVar);
      }
    }
  }

  // LICM: pré-carrega variáveis locais invariantes no preheader do while
  std::set<std::string> readVars;
  if (w->body) collectReadVarsInStmt(w->body.get(), readVars);
  if (w->cond) collectReadVarsInExpr(w->cond.get(), readVars);
  std::vector<std::string> hoistedVarsInThisLoop;
  for (const auto& varName : readVars) {
    if (!isVarModifiedInStmt(w->body.get(), varName) &&
        (!w->cond || !isVarModifiedInExpr(w->cond.get(), varName))) {
      auto it = slotStack_.find(varName);
      if (it != slotStack_.end() && !it->second.empty()) {
        std::string slot = it->second.back().first;
        Type slotT = it->second.back().second;
        bool slotIsRef = false;
        if (!slot.empty() && slot[0] == '%') {
          size_t dot = slot.find('.');
          if (dot != std::string::npos && dot + 1 < slot.size() && slot[dot + 1] == 'l') {
            if (slot[dot + 2] == 's') slotIsRef = true;
          }
        }
        if (!slotIsRef && !volatileSlots_.count(slot) && llvmType(slotT).find('*') == std::string::npos) {
          std::string slotTy = llvmType(slotT);
          std::string slotPtrTy = ptrTo(slotTy);
          std::string lval = newTemp();
          out_ << "  " << lval << " = load " << slotTy << ", " << slotPtrTy << " "
               << slot << ", align 8\n";
          hoistedVars_[varName].push_back({slot, lval});
          hoistedVarsInThisLoop.push_back(varName);
        }
      }
    }
  }

  out_ << "  br label %" << condLabel << "\n";
  out_ << condLabel << ":\n";
  if (stmtContainsLoopOrCallForSafepoint(w->body.get()) || exprContainsCallForSafepoint(w->cond.get())) {
    emitSafepointPoll();
  }
  emitCondBranch(w->cond.get(), bodyLabel, endLabel);

  out_ << bodyLabel << ":\n";
  loopStack_.push_back({endLabel, condLabel});
  branchDepth_++;
  if (w->body) genBlock(w->body.get());
  branchDepth_--;
  loopStack_.pop_back();
  emitBrIfOpen(condLabel);

  out_ << endLabel << ":\n";

  for (const auto& listVar : hoistedInThisLoop) {
    hoistedLists_[listVar].pop_back();
    if (hoistedLists_[listVar].empty()) hoistedLists_.erase(listVar);
  }
  for (const auto& varName : hoistedVarsInThisLoop) {
    hoistedVars_[varName].pop_back();
    if (hoistedVars_[varName].empty()) hoistedVars_.erase(varName);
  }
}

void Irgen::genHirDoWhile(const HirDoWhile* dw) {
  std::string bodyLabel = newLabel("dowhile.body");
  std::string condLabel = newLabel("dowhile.cond");
  std::string endLabel = newLabel("dowhile.end");

  out_ << "  br label %" << bodyLabel << "\n";
  out_ << bodyLabel << ":\n";
  loopStack_.push_back({endLabel, condLabel});
  if (dw->body) genBlock(dw->body.get());
  loopStack_.pop_back();
  emitBrIfOpen(condLabel);

  out_ << condLabel << ":\n";
  if (stmtContainsLoopOrCallForSafepoint(dw->body.get()) || exprContainsCallForSafepoint(dw->cond.get())) {
    emitSafepointPoll();
  }
  emitCondBranch(dw->cond.get(), bodyLabel, endLabel);

  out_ << endLabel << ":\n";
}

void Irgen::genHirFor(const HirFor* f) {
  std::string condLabel = newLabel("for.cond");
  std::string bodyLabel = newLabel("for.body");
  std::string stepLabel = newLabel("for.step");
  std::string endLabel = newLabel("for.end");

  if (f->init) genHirStmt(f->init.get());

  // LICM: pré-carrega buffers de listas invariantes no preheader do for
  std::set<std::string> indexedLists;
  if (f->body) collectIndexedListVars(f->body.get(), indexedLists);
  std::vector<std::string> hoistedInThisLoop;
  for (const auto& listVar : indexedLists) {
    if (!isVarModifiedInStmt(f->body.get(), listVar) &&
        (!f->step || !isVarModifiedInExpr(f->step.get(), listVar)) &&
        (!f->cond || !isVarModifiedInExpr(f->cond.get(), listVar))) {
      std::string slot = this->listVarAddress(listVar);
      if (!slot.empty()) {
        std::string lval = newTemp();
        out_ << "  " << lval << " = load ptr, ptr " << slot << ", align 8\n";
        std::string lcount = newTemp();
        out_ << "  " << lcount << " = load i64, ptr " << lval << ", align 8\n";
        std::string lslot = newTemp();
        out_ << "  " << lslot << " = getelementptr inbounds i8, ptr " << lval << ", i64 16\n";
        std::string litems = newTemp();
        out_ << "  " << litems << " = load ptr, ptr " << lslot << ", align 8\n";
        hoistedLists_[listVar].push_back({lval, lcount, litems});
        hoistedInThisLoop.push_back(listVar);
      }
    }
  }

  // LICM: pré-carrega variáveis locais invariantes no preheader do for
  std::set<std::string> readVars;
  if (f->body) collectReadVarsInStmt(f->body.get(), readVars);
  if (f->cond) collectReadVarsInExpr(f->cond.get(), readVars);
  if (f->step) collectReadVarsInExpr(f->step.get(), readVars);
  std::vector<std::string> hoistedVarsInThisLoop;
  for (const auto& varName : readVars) {
    if (!isVarModifiedInStmt(f->body.get(), varName) &&
        (!f->step || !isVarModifiedInExpr(f->step.get(), varName)) &&
        (!f->cond || !isVarModifiedInExpr(f->cond.get(), varName))) {
      auto it = slotStack_.find(varName);
      if (it != slotStack_.end() && !it->second.empty()) {
        std::string slot = it->second.back().first;
        Type slotT = it->second.back().second;
        bool slotIsRef = false;
        if (!slot.empty() && slot[0] == '%') {
          size_t dot = slot.find('.');
          if (dot != std::string::npos && dot + 1 < slot.size() && slot[dot + 1] == 'l') {
            if (slot[dot + 2] == 's') slotIsRef = true;
          }
        }
        if (!slotIsRef && !volatileSlots_.count(slot) && llvmType(slotT).find('*') == std::string::npos) {
          std::string slotTy = llvmType(slotT);
          std::string slotPtrTy = ptrTo(slotTy);
          std::string lval = newTemp();
          out_ << "  " << lval << " = load " << slotTy << ", " << slotPtrTy << " "
               << slot << ", align 8\n";
          hoistedVars_[varName].push_back({slot, lval});
          hoistedVarsInThisLoop.push_back(varName);
        }
      }
    }
  }

  out_ << "  br label %" << condLabel << "\n";
  out_ << condLabel << ":\n";
  if (f->cond) {
    emitCondBranch(f->cond.get(), bodyLabel, endLabel);
  } else {
    out_ << "  br label %" << bodyLabel << "\n";
  }
  out_ << bodyLabel << ":\n";
  loopStack_.push_back({endLabel, stepLabel});
  branchDepth_++;
  if (f->body) genBlock(f->body.get());
  branchDepth_--;
  loopStack_.pop_back();
  emitBrIfOpen(stepLabel);

  out_ << stepLabel << ":\n";
  if (stmtContainsLoopOrCallForSafepoint(f->body.get()) || exprContainsCallForSafepoint(f->cond.get()) || exprContainsCallForSafepoint(f->step.get())) {
    emitSafepointPoll();
  }
  if (f->step) genHirExpr(f->step.get());
  if (!curBlockTerminated()) out_ << "  br label %" << condLabel << "\n";
  out_ << endLabel << ":\n";

  for (const auto& listVar : hoistedInThisLoop) {
    hoistedLists_[listVar].pop_back();
    if (hoistedLists_[listVar].empty()) hoistedLists_.erase(listVar);
  }
  for (const auto& varName : hoistedVarsInThisLoop) {
    hoistedVars_[varName].pop_back();
    if (hoistedVars_[varName].empty()) hoistedVars_.erase(varName);
  }
}

void Irgen::genHirPanic(const HirPanic* p) {
  std::string msg = genHirExpr(p->message.get());
  if (p->line > 0) {
    out_ << "  store i32 " << p->line << ", ptr @.hphl_err_line, align 4\n";
  }
  out_ << "  call void @hphl_panic(" << llvmCallOperand(msg, llvmType(p->message->type)) << ")\n";
  out_ << "  unreachable\n";
}

void Irgen::genHirAssert(const HirAssert* a) {
  // assert(cond) — se cond verdadeira, segue; senão chama hphl_assert(0, msg)
  // e marca unreachable (o runtime aborta).
  std::string okLabel = newLabel("assert.ok");
  std::string failLabel = newLabel("assert.fail");
  emitCondBranch(a->cond.get(), okLabel, failLabel);

  out_ << failLabel << ":\n";
  if (a->line > 0) {
    out_ << "  store i32 " << a->line << ", ptr @.hphl_err_line, align 4\n";
  }
  // mensagem "assert falhou (linha N)"
  std::string msgStr = "assert falhou (linha " + std::to_string(a->line) + ")";
  // reusa o mecanismo de genHirStringLit (interns no mapa de string literals)
  auto fakeStrLit = std::make_unique<HirStringLit>();
  fakeStrLit->value = msgStr;
  fakeStrLit->type = Type::makeString();
  std::string msgPtr = genHirStringLit(fakeStrLit.get());
  out_ << "  call void @hphl_assert(i64 0, ptr " << msgPtr << ")\n";
  out_ << "  unreachable\n";

  out_ << okLabel << ":\n";
}

void Irgen::genHirThrow(const HirThrow* t) {
  std::string val = genHirExpr(t->value.get());
  const Type& vt = t->value->type;
  if (wasmEh_) {
    // M14.3: payload cru como i64 no global interno + flag; o desvio é CFG
    // estático — br direto para o catch BB mais interno ou para o bloco de
    // propagação (ret default), que mantém a flag acesa para os frames de cima
    std::string bits = extendToI64(val, vt);
    out_ << "  store i64 " << bits << ", ptr @hphl_exc_payload, align 8\n";
    out_ << "  store i32 1, ptr @hphl_exc_flag, align 4\n";
    // M22 10.1: emit cleanup for the current try scope before branching to its
    // catch. Only the innermost level's locks are released here; outer scopes
    // are released when their own catch consumes the propagated exception.
    // (Do NOT pop the stack — genHirTry owns the balanced pop after the catch.)
    if (!wasmCleanupStack_.empty())
      emitWasmCleanup(wasmCleanupStack_.back());
    if (!wasmCatchStack_.empty())
      out_ << "  br label %" << wasmCatchStack_.back() << "\n";
    else
      out_ << "  br label %" << ensureWasmPropLabel() << "\n";
    return;
  }
  // throw E: converte para call @hphl_throw(ptr payload) + unreachable.
  // O runtime hphl_throw guarda o payload no registro do handler ativo
  // (cadeia setjmp/longjmp, veja runtime.c) e longjmp para o `try` mais
  // interno; sem handler ativo o runtime aborta (mesma semântica do modelo
  // de exceção custom do codegen x64: "throw sem 'catch' ativo").
  std::string payload;
  if (vt.kind == Type::Kind::Float) {
    // double: os bits viram i64 e o box guarda os 8 bytes
    std::string bits = newTemp();
    out_ << "  " << bits << " = bitcast double " << val << " to i64\n";
    payload = newTemp();
    out_ << "  " << payload << " = call ptr @hphl_box_i64(i64 " << bits << ")\n";
  } else if (vt.kind == Type::Kind::Int || vt.kind == Type::Kind::UInt ||
             vt.kind == Type::Kind::Bool || vt.kind == Type::Kind::Char) {
    // escalar inteiro: estende para i64 e boxa (payload = ponteiro de 8 bytes)
    std::string ext = val;
    if (llvmType(vt) != "i64") {
      ext = newTemp();
      if (vt.kind == Type::Kind::UInt)
        out_ << "  " << ext << " = zext " << llvmType(vt) << " " << val << " to i64\n";
      else
        out_ << "  " << ext << " = sext " << llvmType(vt) << " " << val << " to i64\n";
    }
    payload = newTemp();
    out_ << "  " << payload << " = call ptr @hphl_box_i64(i64 " << ext << ")\n";
  } else {
    // ponteiro/objeto (string, classe, list, ...): o valor jÃ¡ é um ponteiro
    std::string ptr = newTemp();
    out_ << "  " << ptr << " = bitcast " << llvmType(vt) << " " << val << " to ptr\n";
    payload = ptr;
  }
  out_ << "  call void @hphl_throw(ptr " << payload << ")\n";
  out_ << "  unreachable\n";
}

void Irgen::genHirTry(const HirTry* t) {
  std::string bodyLabel = newLabel("try.body");
  std::string catchLabel = newLabel("try.catch");
  std::string endLabel = newLabel("try.end");
  if (wasmEh_) {
    // M14.3: EH por flag — sem registro de runtime. O corpo roda num bloco
    // próprio com o catch BB empilhado; toda chamada de usuário dentro do
    // corpo verifica @hphl_exc_flag e desvia DIRETO para o catch (aresta de
    // CFG estática). O catch consome: carrega o payload, apaga a flag.
    out_ << "  br label %" << bodyLabel << "\n";
    wasmCatchStack_.push_back(catchLabel);
    wasmCleanupStack_.push_back(WasmCleanup()); // M22 10.1: cleanup context for this try
    out_ << bodyLabel << ":\n";
    if (t->body) genBlock(t->body.get());
    // Fecha o escopo do try ANTES de gerar o catch: um `throw`/guard dentro do
    // catch deve propagar para o try MAIS EXTERNO (não para este catch). O
    // `genHirThrow` só emite o cleanup do escopo corrente (sem desempilhar);
    // este pop equilibra o push de cima.
    wasmCleanupStack_.pop_back();
    wasmCatchStack_.pop_back();
    emitBrIfOpen(endLabel);
    out_ << catchLabel << ":\n";
    // M22 10.1: o throw/guard já emitiu o cleanup do escopo corrente antes de
    // desviar para este catch. O catch consome o payload e apaga a flag.
    std::string payloadBits = newTemp();
    out_ << "  " << payloadBits << " = load i64, ptr @hphl_exc_payload, align 8\n";
    out_ << "  store i32 0, ptr @hphl_exc_flag, align 4\n";
    if (t->hasCatch) {
      // decodifica o i64 cru para o tipo da variável de catch
      const Type& ct = t->catchType;
      std::string catchSlot = emitAllocaSlot(t->catchVar, ct);
      std::string cty = llvmType(ct);
      std::string v = payloadBits;
      if (ct.kind == Type::Kind::Float) {
        std::string f = newTemp();
        out_ << "  " << f << " = bitcast i64 " << v << " to double\n";
        v = f;
        cty = "double";
      } else if (ct.isPointer()) {
        std::string p = newTemp();
        out_ << "  " << p << " = inttoptr i64 " << v << " to " << cty << "\n";
        v = p;
      } else if (cty != "i64") {
        std::string tr = newTemp();
        out_ << "  " << tr << " = trunc i64 " << v << " to " << cty << "\n";
        v = tr;
      }
      out_ << "  store " << cty << " " << v << ", " << ptrTo(cty) << " "
           << catchSlot << ", align 8\n";
      paramNames_.erase(t->catchVar);
      if (t->catchBody) genBlock(t->catchBody.get());
      emitBrIfOpen(endLabel);
    } else {
      // try sem catch: rethrow — flag continua acesa, propaga para fora
      if (!wasmCatchStack_.empty())
        out_ << "  br label %" << wasmCatchStack_.back() << "\n";
      else
        out_ << "  br label %" << ensureWasmPropLabel() << "\n";
    }
    out_ << endLabel << ":\n";
    return;
  }
  // Modelo CONTEXT (runtime hphl_exc_*): o `try` aloca o registro, registra na
  // cadeia de handlers (hphl_exc_push) e chama hphl_exc_begin, que captura o
  // contexto do caller (RtlCaptureContext) e ajusta Rip/Rsp para o call site;
  // um throw restaura o contexto (RtlRestoreContext) e faz o begin "retornar"
  // 1 → catch. O corpo roda em bloco próprio. Espelha a semântica do modelo
  // custom do codegen x64 (registro por handler, payload no registro, rethrow
  // para o handler externo após o desempilhar).
  std::string excRec = newTemp();
  out_ << "  " << excRec << " = call ptr @hphl_exc_new()\n";
  out_ << "  call void @hphl_exc_push(ptr " << excRec << ")\n";
  std::string r = newTemp();
  out_ << "  " << r << " = call i32 @hphl_exc_begin(ptr " << excRec << ")\n";
  std::string isExc = newTemp();
  out_ << "  " << isExc << " = icmp ne i32 " << r << ", 0\n";

  out_ << "  br i1 " << isExc << ", label %" << catchLabel << ", label %" << bodyLabel << "\n";

  // caminho de sucesso
  out_ << bodyLabel << ":\n";
  if (t->body) genBlock(t->body.get());
  out_ << "  call void @hphl_exc_end(ptr " << excRec << ")\n";
  out_ << "  call void @hphl_exc_free(ptr " << excRec << ")\n";
  out_ << "  br label %" << endLabel << "\n";

  // caminho da exceção
  out_ << catchLabel << ":\n";
  std::string payload = newTemp();
  out_ << "  " << payload << " = call ptr @hphl_exc_payload(ptr " << excRec << ")\n";
  out_ << "  call void @hphl_exc_free(ptr " << excRec << ")\n";
  if (t->hasCatch) {
    // armazena o payload no slot da variável de catch (desembala escalares)
    std::string catchTy = llvmType(t->catchType);
    std::string catchSlot = emitAllocaSlot(t->catchVar, t->catchType);
    if (t->catchType.kind == Type::Kind::Float) {
      std::string unboxed = newTemp();
      out_ << "  " << unboxed << " = call i64 @hphl_unbox_i64(ptr " << payload
           << ")\n";
      std::string ftmp = newTemp();
      out_ << "  " << ftmp << " = bitcast i64 " << unboxed << " to double\n";
      out_ << "  store double " << ftmp << ", double* " << catchSlot << ", align 8\n";
    } else if (t->catchType.kind == Type::Kind::Int ||
               t->catchType.kind == Type::Kind::UInt ||
               t->catchType.kind == Type::Kind::Bool ||
               t->catchType.kind == Type::Kind::Char) {
      std::string unboxed = newTemp();
      out_ << "  " << unboxed << " = call i64 @hphl_unbox_i64(ptr " << payload
           << ")\n";
      std::string castTmp = newTemp();
      if (catchTy != "i64" && t->catchType.kind != Type::Kind::Float) {
        out_ << "  " << castTmp << " = trunc i64 " << unboxed << " to " << catchTy
             << "\n";
      } else {
        castTmp = unboxed;
      }
      out_ << "  store " << catchTy << " " << castTmp << ", " << ptrTo(catchTy) << " "
           << catchSlot << ", align 8\n";
    } else {
      // ponteiro/objeto: o payload jÃ¡ é o ponteiro
      std::string ptr = newTemp();
      out_ << "  " << ptr << " = bitcast ptr " << payload << " to " << catchTy << "\n";
      std::string catchPtrTy = ptrTo(catchTy);
      out_ << "  store " << catchTy << " " << ptr << ", " << catchPtrTy << " "
           << catchSlot << ", align 8\n";
    }
    paramNames_.erase(t->catchVar);
    if (t->catchBody) genBlock(t->catchBody.get());
    out_ << "  br label %" << endLabel << "\n";
  } else {
    // try sem catch: rethrow para o handler externo (inalcançável na prática:
    // a semântica exige catch)
    out_ << "  call void @hphl_throw(ptr " << payload << ")\n";
    out_ << "  unreachable\n";
  }

  out_ << endLabel << ":\n";
}

// ---------------------------------------------------------------------------
// M22 10.1: EH por flag de propagação (alvo wasm32) — cleanup completo de destructors/finally via guard
// M14.3 base + M22 estende para incluir destrutores de Heap/Shared no bloco de propagação
// -------------------------------------------------------------------------
std::string Irgen::ensureWasmPropLabel() {
  if (wasmPropLabel_.empty()) wasmPropLabel_ = newLabel("exc.prop");
  return wasmPropLabel_;
}

void Irgen::emitWasmExcGuard() {
  std::string f = newTemp();
  out_ << "  " << f << " = load i32, ptr @hphl_exc_flag, align 4\n";
  std::string isx = newTemp();
  out_ << "  " << isx << " = icmp ne i32 " << f << ", 0\n";
  std::string cont = newLabel("exc.cont");
  std::string target =
      !wasmCatchStack_.empty() ? wasmCatchStack_.back() : ensureWasmPropLabel();
  out_ << "  br i1 " << isx << ", label %" << target << ", label %" << cont
       << "\n";
  out_ << cont << ":\n";
}

void Irgen::emitWasmCleanup(const WasmCleanup& scope) {
  // M22 10.1: emite cleanup de locks de UM escopo (ordem reversa/LIFO)
  for (auto lit = scope.locks.rbegin(); lit != scope.locks.rend(); ++lit) {
    out_ << "  call void @hphl_lock_end(" << llvmCallOperand(lit->first, lit->second) << ")\n";
  }
}

void Irgen::genHirLock(const HirLock* l) {
  // lock (target) { body } → hphl_lock_begin(target); body; hphl_lock_end(target)
  std::string target = genHirExpr(l->target.get());
  std::string targetTy = llvmType(l->target->type);
  out_ << "  call void @hphl_lock_begin(" << llvmCallOperand(target, targetTy)
       << ")\n";
  // M22 10.1: se dentro de try WASM, registra lock para cleanup no catch
  if (wasmEh_ && !wasmCleanupStack_.empty()) {
    wasmCleanupStack_.back().locks.push_back({target, targetTy});
  }
  if (l->body) genBlock(l->body.get());
  // re-avalia o target (policy: alvo puro / sem efeito colateral no M2)
  std::string target2 = genHirExpr(l->target.get());
  out_ << "  call void @hphl_lock_end(" << llvmCallOperand(target2, targetTy)
       << ")\n";
}

void Irgen::genHirScratch(const HirScratch* s) {
  std::string mark = newTemp();
  out_ << "  " << mark << " = call ptr @hphl_scratch_mark()\n";
  scratchStack_.push_back(mark);
  localSlots_.push_back({});
  if (s->body) {
    for (auto& st : s->body->stmts) genHirStmt(st.get());
  }
  for (auto& [name, slot] : localSlots_.back()) {
    out_ << "  store ptr null, ptr " << slot << ", align 8\n";
    auto it = slotStack_.find(name);
    if (it != slotStack_.end() && it->second.size() > 1 && it->second.back().first == slot)
      it->second.pop_back();
  }
  localSlots_.pop_back();
  scratchStack_.pop_back();
  out_ << "  call void @hphl_scratch_reset(ptr " << mark << ")\n";
}

void Irgen::genHirSpawnStmt(const HirSpawn* s) {
  // spawn { body }: enfileira tarefa sintética e emite o site de spawn.
  spawnedAny_ = true;
  auto caps = filterCaptures(s->captures);
  queueTask(std::move(const_cast<HirSpawn*>(s)->body), caps);
  std::string taskLbl = pendingTasks_.back().fnLabel;
  emitSpawnSite(taskLbl, caps);
}

// descarta capturas que não existem no frame do caller (varíaveis declaradas
// DENTRO do corpo da task não podem ser capturadas; o semantic não cria escopo
// para o corpo do spawn, então nomes locais da task vazam para a lista)
std::vector<std::pair<std::string, Type>> Irgen::filterCaptures(
    const std::vector<std::pair<std::string, Type>>& caps) {
  std::vector<std::pair<std::string, Type>> out;
  for (const auto& c : caps) {
    if (paramNames_.count(c.first)) { out.push_back(c); continue; }
    bool found = false;
    for (auto it = localSlots_.rbegin(); it != localSlots_.rend() && !found; ++it)
      if (it->count(c.first)) found = true;
    if (found) out.push_back(c);
  }
  return out;
}

void Irgen::genHirParallel(const HirParallel* p) {
  // `parallel deterministic`: partes inline em ordem (sem spawn/barreira).
  if (p->isDeterministic) {
    for (auto& part : const_cast<HirParallel*>(p)->parts) genBlock(part.get());
    return;
  }
  // `parallel`: spawn cada parte com seu env, depois join. Dentro de uma
  // tarefa (inTask_), abre uma REGIÃO própria (a barreira espera só as tarefas
  // da região, sem deadlock) — mesmo desenho do codegen x64.
  bool nested = inTask_;
  if (nested) out_ << "  call void @hphl_region_begin()\n";
  const std::vector<std::pair<std::string, Type>> emptyCaps;
  for (size_t i = 0; i < p->parts.size(); i++) {
    std::unique_ptr<HirBlock> part =
        std::move(const_cast<HirParallel*>(p)->parts[i]);
    const auto& capsAll =
        i < p->partCaptures.size() ? p->partCaptures[i] : emptyCaps;
    auto caps = filterCaptures(capsAll);
    queueTask(std::move(part), caps);
    std::string taskLbl = pendingTasks_.back().fnLabel;
    emitSpawnSite(taskLbl, caps);
  }
  out_ << "  call void @hphl_" << (nested ? "region_join" : "join_tasks")
       << "()\n";
}

void Irgen::genHirParallelForeach(const HirParallelForeach* pf) {
  // `parallel foreach (x in coll) { ... }`: particionamento strided/batch,
  // uma task por parte. Corpo sintético = for (j; j<n; j+=step) { var x =
  // coll[j]; ... corpo }. Cada parte recebe __coll (+ __p/__step ou
  // __start/__count). Espelha genHirParallelForeach do codegen x64.
  bool isList = pf->collection->type.kind == Type::Kind::List;
  long long n = isList ? 0 : pf->collection->type.arraySize;
  int B = pf->batchSize;
  bool isBatch = B > 0;
  bool nested = inTask_;
  if (nested) out_ << "  call void @hphl_region_begin()\n";

  // N total (list: runtime; array: constante)
  std::string nTmp;
  if (isList) {
    std::string coll = genHirExpr(pf->collection.get());
    nTmp = newTemp();
    out_ << "  " << nTmp << " = call i64 @hphl_list_len("
         << llvmCallOperand(coll, llvmType(pf->collection->type)) << ")\n";
  } else {
    nTmp = std::to_string(n);
  }
  // P = nº de partes (batch: ceil(N/B); adaptativo: min(workers, N))
  std::string pTmp = newTemp();
  if (isBatch) {
    out_ << "  " << pTmp << " = add i64 " << nTmp << ", " << (B - 1) << "\n";
    std::string d = newTemp();
    out_ << "  " << d << " = sdiv i64 " << pTmp << ", " << B << "\n";
    pTmp = d;
  } else {
    std::string w = newTemp();
    out_ << "  " << w << " = call i64 @hphl_worker_count()\n";
    // P = max(1, min(w, N))
    std::string m1 = newTemp();
    out_ << "  ; P = min(workers, N)\n";
    std::string cmp = newTemp();
    out_ << "  " << cmp << " = icmp sgt i64 " << w << ", " << nTmp << "\n";
    out_ << "  " << m1 << " = select i1 " << cmp << ", i64 " << nTmp
         << ", i64 " << w << "\n";
    std::string cmp2 = newTemp();
    out_ << "  " << cmp2 << " = icmp sgt i64 " << m1 << ", 0\n";
    out_ << "  " << pTmp << " = select i1 " << cmp2 << ", i64 " << m1
         << ", i64 1\n";
  }

  // corpo sintético da task (mesmo desenho do codegen)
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
  for (auto& s : const_cast<HirParallelForeach*>(pf)->body->stmts)
    inner->stmts.push_back(std::move(s));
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
  queueTask(std::move(body), caps);

  // loop de spawns: i = 0; while (i < P) { emit spawn site with env; i++ }
  std::string iTmp = emitAllocaSlot("__i", tInt);
  out_ << "  store i64 0, i64* " << iTmp << ", align 8\n";

  std::string collPtr = emitAllocaSlot("__coll", Type::makePtr());
  {
    std::string collVal = genHirExpr(pf->collection.get());
    out_ << "  store ptr " << llvmInstrOperand(collVal, llvmType(pf->collection->type))
         << ", ptr " << collPtr << ", align 8\n";
  }

  std::string spLabel = newLabel("pf.spawn.cond");
  std::string bodyLabel = newLabel("pf.spawn.body");
  std::string spEnd = newLabel("pf.spawn.end");
  out_ << "  br label %" << spLabel << "\n";
  out_ << spLabel << ":\n";
  std::string iv = newTemp();
  out_ << "  " << iv << " = load i64, i64* " << iTmp << ", align 8\n";
  std::string cmp = newTemp();
  out_ << "  " << cmp << " = icmp slt i64 " << iv << ", " << pTmp << "\n";
  out_ << "  br i1 " << cmp << ", label %" << bodyLabel << ", label %" << spEnd << "\n";

  out_ << bodyLabel << ":\n";
  // monta o env: __coll + __p (i) ou __coll + __start (i*B) + __count (min(B,N-start))
  std::vector<std::pair<std::string, Type>> envCaps;
  envCaps.push_back({"__coll", pf->collection->type});
  if (isBatch) {
    envCaps.push_back({"__start", tInt});
    envCaps.push_back({"__count", tInt});
  } else {
    envCaps.push_back({"__p", tInt});
    envCaps.push_back({"__step", tInt});
  }

  std::string envTmp = newTemp();
  out_ << "  " << envTmp << " = call noalias ptr @hphl_gc_alloc_array(i64 "
       << (envCaps.size() * 8) << ")\n";
  // __coll = load do ponteiro guardado (mesmo objeto por todas as partes)
  {
    std::string gep = newTemp();
    out_ << "  " << gep << " = getelementptr inbounds i8, ptr " << envTmp
         << ", i64 0\n";
    std::string gepPtr = newTemp();
    out_ << "  " << gepPtr << " = bitcast ptr " << gep << " to ptr\n";
    std::string collLoad = newTemp();
    out_ << "  " << collLoad << " = load ptr, ptr " << collPtr << ", align 8\n";
    out_ << "  store ptr " << collLoad << ", ptr " << gepPtr << ", align 8\n";
  }
  if (isBatch) {
    // __start = i * B
    std::string startGep = newTemp();
    out_ << "  " << startGep << " = getelementptr inbounds i8, ptr " << envTmp
         << ", i64 8\n";
    std::string startPtr = newTemp();
    out_ << "  " << startPtr << " = bitcast ptr " << startGep << " to i64*\n";
    std::string mul = newTemp();
    out_ << "  " << mul << " = mul i64 " << iv << ", " << B << "\n";
    out_ << "  store i64 " << mul << ", i64* " << startPtr << ", align 8\n";

    // __count = min(B, N - start)
    std::string countGep = newTemp();
    out_ << "  " << countGep << " = getelementptr inbounds i8, ptr " << envTmp
         << ", i64 16\n";
    std::string countPtr = newTemp();
    out_ << "  " << countPtr << " = bitcast ptr " << countGep << " to i64*\n";
    std::string rem = newTemp();
    out_ << "  " << rem << " = sub i64 " << nTmp << ", " << mul << "\n";
    std::string ccmp = newTemp();
    out_ << "  " << ccmp << " = icmp slt i64 " << rem << ", " << B << "\n";
    std::string cnt = newTemp();
    out_ << "  " << cnt << " = select i1 " << ccmp << ", i64 " << rem << ", i64 "
         << B << "\n";
    out_ << "  store i64 " << cnt << ", i64* " << countPtr << ", align 8\n";
  } else {
    // __p = i (parte corrente)
    std::string pGep = newTemp();
    out_ << "  " << pGep << " = getelementptr inbounds i8, ptr " << envTmp
         << ", i64 8\n";
    std::string pPtr = newTemp();
    out_ << "  " << pPtr << " = bitcast ptr " << pGep << " to i64*\n";
    out_ << "  store i64 " << iv << ", i64* " << pPtr << ", align 8\n";
    // __step = P
    std::string sGep = newTemp();
    out_ << "  " << sGep << " = getelementptr inbounds i8, ptr " << envTmp
         << ", i64 16\n";
    std::string sPtr = newTemp();
    out_ << "  " << sPtr << " = bitcast ptr " << sGep << " to i64*\n";
    out_ << "  store i64 " << pTmp << ", i64* " << sPtr << ", align 8\n";
  }

  // chama hphl_spawn_task_ex(fn, env) — task fn tem assinatura (ptr, ptr)
  out_ << "  call void @hphl_spawn_task_ex(ptr bitcast (void (ptr, ptr)* "
       << pendingTasks_.back().fnLabel << " to ptr), ptr " << envTmp << ")\n";

  // i++
  std::string incLoad = newTemp();
  out_ << "  " << incLoad << " = load i64, i64* " << iTmp << ", align 8\n";
  std::string incVal = newTemp();
  out_ << "  " << incVal << " = add i64 " << incLoad << ", 1\n";
  out_ << "  store i64 " << incVal << ", i64* " << iTmp << ", align 8\n";
  out_ << "  br label %" << spLabel << "\n";
  out_ << spEnd << ":\n";
  out_ << "  call void @hphl_" << (nested ? "region_join" : "join_tasks")
       << "()\n";
}

// ---------------------------------------------------------------------------
// HIR expression generation → returns SSA value identifier (operand string)
// ---------------------------------------------------------------------------
// M15: normaliza valor bool/char vindo de comparação (i1) para i8 quando o
// destino é um store tipado (vardecl/assign/arg). Sem isso, `bool b = a == b;`
// armazenava o SSA i1 direto no slot i8 — o x64 não tipa e aceitava, mas o
// verificador LLVM rejeita.
std::string Irgen::toI8Store(const std::string& val, const HirExpr* src,
                             const Type& dstT) {
  if ((dstT.kind == Type::Kind::Bool || dstT.kind == Type::Kind::Char) &&
      src && exprProducesI1(src)) {
    std::string ext = newTemp();
    out_ << "  " << ext << " = zext i1 " << val << " to i8\n";
    return ext;
  }
  return val;
}

std::string Irgen::genHirExpr(const HirExpr* e) {
  if (!e) return "0";
  // UInt < 64 precisa voltar a [0, 2^W) em TODO ponto de valor.
  //
  // O IR representa todo inteiro num slot i64, então `u32 x = a << 26`
  // guardava 58 bits e a comparação seguinte lia lixo nos bits altos. Como
  // o índice de array/list/span também é i64 (não há sext — ver genHirIndex),
  // um u32 com lixo virava offset gigante e provocava heap out-of-bounds.
  //
  // O x64 faz a mesma normalização em emitUIntNormalize
  // (codegen/emit_helpers.cpp). Aqui ela vive em normalizeUInt.
  std::string v = genHirExprRaw(e);
  return this->normalizeUInt(v, e->type);
}

// UInt de largura fixa volta para [0, 2^W). Espelha emitUIntNormalize do x64:
//   W <= 8  -> and 0xFF        (movzbl)
//   W <= 16 -> and 0xFFFF      (movzwl)
//   W <= 32 -> and 0xFFFFFFFF  (movl)
//   W <  64 -> shl/lshr (sem sinal)
std::string Irgen::normalizeUInt(const std::string& v, const Type& t) {
  if (t.kind != Type::Kind::UInt || t.isVector()) return v;
  int W = t.bits == 0 ? 64 : t.bits;
  if (W >= 64) return v;
  std::string r = newTemp();
  if (W <= 8) {
    out_ << "  " << r << " = and i64 " << v << ", 255\n";
  } else if (W <= 16) {
    out_ << "  " << r << " = and i64 " << v << ", 65535\n";
  } else if (W <= 32) {
    out_ << "  " << r << " = and i64 " << v << ", 4294967295\n";
  } else {
    int s = 64 - W;
    std::string t1 = newTemp();
    out_ << "  " << t1 << " = shl i64 " << v << ", " << s << "\n";
    out_ << "  " << r << " = lshr i64 " << t1 << ", " << s << "\n";
  }
  return r;
}

std::string Irgen::genHirExprRaw(const HirExpr* e) {
  switch (e->kind) {
    case HirExprKind::IntLit:    return genHirIntLit(static_cast<const HirIntLit*>(e));
    case HirExprKind::FloatLit:  return genHirFloatLit(static_cast<const HirFloatLit*>(e));
    case HirExprKind::BoolLit:   return genHirBoolLit(static_cast<const HirBoolLit*>(e));
    case HirExprKind::StringLit: return genHirStringLit(static_cast<const HirStringLit*>(e));
    case HirExprKind::Var:       return genHirVar(static_cast<const HirVar*>(e));
    case HirExprKind::This:      return genHirThis(static_cast<const HirThis*>(e));
    case HirExprKind::Member:    return genHirMember(static_cast<const HirMember*>(e));
    case HirExprKind::Index:     return genHirIndex(static_cast<const HirIndex*>(e));
    case HirExprKind::PtrAsOffset: {
      const HirPtrAsOffset* pa = static_cast<const HirPtrAsOffset*>(e);
      std::string addr = genLValueAddress(pa);
      if (pa->targetType.kind == Type::Kind::Class && isStructType(pa->targetType)) {
        return addr;
      }
      std::string targetTy = llvmType(pa->targetType);
      std::string tmp = newTemp();
      out_ << "  " << tmp << " = load " << targetTy << ", ptr " << addr << ", align 8\n";
      return tmp;
    }
    case HirExprKind::ArrayLit:  return genHirArrayLit(static_cast<const HirArrayLit*>(e));
    case HirExprKind::TupleLit:  return genHirTupleLit(static_cast<const HirTupleLit*>(e));
    case HirExprKind::Call:      return genHirCall(static_cast<const HirCall*>(e));    case HirExprKind::Binary:    return genHirBinary(static_cast<const HirBinary*>(e));
    case HirExprKind::Unary:     return genHirUnary(static_cast<const HirUnary*>(e));
    case HirExprKind::Assign:    return genHirAssign(static_cast<const HirAssign*>(e));
    case HirExprKind::Cast:      return genHirCast(static_cast<const HirCast*>(e));
    case HirExprKind::New:       return genHirNew(static_cast<const HirNew*>(e));
    case HirExprKind::CellTag:   return genHirCellTag(static_cast<const HirCellTag*>(e));
    case HirExprKind::LoadAt:    return genHirLoadAt(static_cast<const HirLoadAt*>(e));
    case HirExprKind::OptCtor:   return genHirOptCtor(static_cast<const HirOptCtor*>(e));
    case HirExprKind::Spawn:     return genHirSpawn(static_cast<const HirSpawnExpr*>(e));
    case HirExprKind::Await:     return genHirAwait(static_cast<const HirAwaitExpr*>(e));
    case HirExprKind::Lambda:    return genHirLambda(static_cast<const HirLambda*>(e));
    case HirExprKind::CharLit:   return std::to_string(static_cast<const HirCharLit*>(e)->value);
    case HirExprKind::NullLit:   return "null";
    default:
      return "0";
  }
}
std::string Irgen::genHirIntLit(const HirIntLit* l) {
  return std::to_string(l->value);
}

std::string Irgen::genHirFloatLit(const HirFloatLit* l) {
  std::string ty = llvmType(l->type);
  if (ty == "float") {
    union { float f; uint32_t i; } u;
    u.f = (float)l->value;
    std::string tmp = newTemp();
    out_ << "  " << tmp << " = bitcast i32 " << u.i << " to float\n";
    return tmp;
  } else {
    union { double d; uint64_t i; } u;
    u.d = l->value;
    std::string tmp = newTemp();
    out_ << "  " << tmp << " = bitcast i64 " << u.i << " to double\n";
    return tmp;
  }
}

std::string Irgen::genHirBoolLit(const HirBoolLit* l) {
  return l->value ? "1" : "0";
}

std::string Irgen::genHirStringLit(const HirStringLit* l) {
  std::string globalName;
  int totalLen = (int)(l->value.size() + 1);
  // check if we already have this string literal
  if (stringLiterals_.count(l->value)) {
    const std::string& decl = stringLiterals_[l->value];
    size_t nameEnd = decl.find(' ');
    globalName = decl.substr(0, nameEnd);
  } else {
    // escape special chars for LLVM IR string literal (c"..." format uses \HH hex escapes)
    std::string escaped;
    for (char c : l->value) {
      switch (c) {
        case '\n':  escaped += "\\0a"; break;
        case '\r':  escaped += "\\0d"; break;
        case '\t':  escaped += "\\09"; break;
        case '\"':  escaped += "\\22"; break;
        case '\\':  escaped += "\\\\"; break;
        default:
          if ((unsigned char)c < 0x20 || (unsigned char)c >= 0x7f) {
            char buf[5];
            snprintf(buf, sizeof(buf), "\\%02x", (unsigned char)c);
            escaped += buf;
          } else {
            escaped += c;
          }
      }
    }

    globalName = "@.str." + std::to_string(tempCounter_++);
    std::string constDecl = globalName + " = private unnamed_addr constant [" +
                            std::to_string(totalLen) + " x i8] c\"" + escaped + "\\00\"";

    // store declaration for module-level emission
    stringLiterals_[l->value] = constDecl;
  }

  // generate GEP to get pointer to string data
  std::string gepTmp = newTemp();
  out_ << "  " << gepTmp << " = getelementptr inbounds [" << totalLen << " x i8], [" << totalLen
       << " x i8]* " << globalName << ", i64 0, i64 0\n";
  if (l->isByteString) {
    std::string s0 = newTemp();
    out_ << "  " << s0 << " = insertvalue { ptr, i64 } undef, ptr " << gepTmp << ", 0\n";
    std::string s1 = newTemp();
    out_ << "  " << s1 << " = insertvalue { ptr, i64 } " << s0 << ", i64 "
         << (long long)l->value.size() << ", 1\n";
    return s1;
  }
  return gepTmp;
}

std::string Irgen::genHirVar(const HirVar* v) {
  // M10 (v0.45): parâmetro de valor da instância genérica → literal inteiro
  if (curFnDecl_ && !curFnDecl_->litParams.empty()) {
    auto lit = curFnDecl_->litParams.find(v->name);
    if (lit != curFnDecl_->litParams.end()) return std::to_string(lit->second);
  }
  if (v->isProperty && v->propGet) {
    std::string fname = fnLabel(v->propGet);
    HirThis thObj;
    std::string thisArg = genHirThis(&thObj);
    std::string thisTy = v->propGet->params.empty() ? llvmType(thObj.type) : llvmType(v->propGet->params[0]->type);
    std::string args = llvmCallOperand(thisArg, thisTy);
    if (usesInternalStructSret(v->propGet)) {
      int sz = structSize(v->propGet->returnType);
      std::string sretBuf = emitAllocaBytes((size_t)sz);
      out_ << "  call void " << fname << "(ptr " << sretBuf << ", " << args << ")\n";
      return sretBuf;
    }
    if (v->type.kind == Type::Kind::Void) {
      out_ << "  call void " << fname << "(" << args << ")\n";
      return "";
    } else {
      std::string tmp = newTemp();
      out_ << "  " << tmp << " = call " << llvmReturnType(v->type) << " " << fname << "(" << args << ")\n";
      return tmp;
    }
  }
  if (v->isConst) {
    // enum constant
    return std::to_string(v->constValue);
  }
  if (v->isThisField) {
    std::string bytePtr = genThisFieldPtr(v->thisFieldOffset);
    // M10 (v0.45.2): campo-array FIXO é inline no objeto — devolver o
    // ENDEREÇO (indexar/Length fazem gep a partir dele); carregar como
    // escalar leria um ponteiro falso
    if (v->type.kind == Type::Kind::Array) return bytePtr;
    std::string llvmTy = llvmType(v->type);
    // leitura: o slot contém o valor (ponteiro da string/objeto incluso)
    std::string tmp = newTemp();
    out_ << "  " << tmp << " = load " << llvmTy << ", ptr " << bytePtr << ", align 8\n";
    return tmp;
  }
  // parâmetros SSA (sem slot): só `this` (métodos) e params ref chegam aqui
  // sem slot próprio... na prática apenas `this` (nunca escrito; leitura via
  // valor). Parâmetros normais têm slot de spill no slotStack_.
  if (paramNames_.count(v->name) && slotStack_.find(v->name) == slotStack_.end()) {
    return "%." + v->name;
  }
  // global variable: use @<label>
  if (v->isGlobal) {
    std::string gname = v->label.empty() ? v->name : v->label;
    std::string globalName = "@" + gname;
    std::string llvmTy = llvmType(v->type);
    if (tlsOffsets_.count(gname)) {
      // threadlocal: slot da thread corrente (bloco zerado por thread)
      std::string addr = tlsAddr(gname);
      std::string tmp = newTemp();
      out_ << "  " << tmp << " = load " << llvmTy << ", ptr " << addr << ", align 8\n";
      return tmp;
    }
    if (v->type.kind == Type::Kind::Array) {
      // array global: ponteiro ptr para o bloco de dados ([N x i8])
      long long total = globalSizeBytes(v->type);
      std::string tmp = newTemp();
      out_ << "  " << tmp << " = getelementptr [" << total << " x i8], [" << total << " x i8]* "
           << globalName << ", i64 0, i64 0\n";
      return tmp;
    }
std::string tmp = newTemp();
    std::string globalPtrTy = ptrTo(llvmTy);
    out_ << "  " << tmp << " = load " << llvmTy << ", " << globalPtrTy << " " << globalName << ", align 8\n";
    return tmp;
  }
  // local variable: load from alloca slot or return the slot address (ref vars)
  {
    if (hoistedVars_.count(v->name) && !hoistedVars_[v->name].empty()) {
      std::string slotName = findLocalSlot(v->name);
      if (slotName == hoistedVars_[v->name].back().slotName) {
        return hoistedVars_[v->name].back().ssaValue;
      }
    }
    std::string tmp = newTemp();
    Type slotT = actualTypeOf(v);
    std::string slotTy = llvmType(slotT);
    std::string slotPtrTy = ptrTo(slotTy);
    std::string slotName = findLocalSlot(v->name);
    bool slotIsRef = false;
    if (!slotName.empty() && slotName[0]=='%') {
      size_t dot = slotName.find('.');
      if (dot != std::string::npos && dot+1 < slotName.size() &&
          slotName[dot+1]=='l') {
        char c = slotName[dot+2];
        if (c >= '0' && c <= '9') {
          // not a ref slot (%.lN.name = declareLocalSlot output)
        } else if (c == 's') {
          slotIsRef = true;  // %.lsN.name = ref slot from ref-param prologue
        }
      }
    }
    if (slotIsRef) {
      std::string inner = newTemp();
      out_ << "  " << inner << " = load ptr, ptr " << slotName << ", align 8\n";
      std::string val = newTemp();
      out_ << "  " << val << " = load " << slotTy << ", ptr " << inner << ", align 8\n";
      return val;
    }
    if (llvmType(v->type).find('*') != std::string::npos) return slotName;
    const char* vol = volatileSlots_.count(slotName) ? "volatile " : "";
    out_ << "  " << tmp << " = load " << vol << slotTy << ", " << slotPtrTy << " "
         << slotName << ", align 8\n";
    return tmp;
  }
}

// Endereco de um lvalue (args ref/out): devolve o ponteiro da celula.
//
// `structBlock` distingue os dois consumidores, que NAO querem a mesma coisa:
//
//   - `addr_of(x)` (FFI): quer o endereco do BLOCO da struct. O slot local
//     guarda o ponteiro do bloco; devolver o slot daria o endereco do
//     PONTEIRO, e `mem_zero(addr_of(info), sizeof(info))` zerava o proprio
//     slot, apagando o ponteiro — a linha seguinte (`info.campo = ...`)
//     achava null. Sintoma: `VkAllocSwapchainCI2Old` (VkSwapchainCreateInfoKHR
//     e' [layout(C)]) morria com NullReferenceError no primeiro campo.
//
//   - argumento `ref` de struct: quer o endereco do SLOT. O callee carrega o
//     slot (o param e' um ref-slot) e usa o bloco; passar o bloco aqui
//     carregaria o bloco DUAS vezes e leria lixo. Sintoma: DeltaCheck e
//     NetAppCheck quebravam com ACCESS VIOLATION.
//
// O x64 resolve os dois com `movq slot(%rip), %rax` porque la o slot da
// struct e' o proprio bloco (inline). No IR o slot e' um ponteiro, entao os
// dois consumidores divergem.
std::string Irgen::genLValueAddress(const HirExpr* e, bool structBlock) {
  switch (e->kind) {
    case HirExprKind::Var: {
      const HirVar* v = static_cast<const HirVar*>(e);
      if (v->isThisField) return genThisFieldPtr(v->thisFieldOffset);
      if (v->isGlobal) {
        std::string gname = v->label.empty() ? v->name : v->label;
        if (tlsOffsets_.count(gname)) return tlsAddr(gname); // threadlocal
        std::string globalName = "@" + gname;
        if (v->type.kind == Type::Kind::Array) {
          long long total = globalSizeBytes(v->type);
          std::string tmp = newTemp();
          out_ << "  " << tmp << " = getelementptr [" << total << " x i8], ["
               << total << " x i8]* " << globalName << ", i64 0, i64 0\n";
          return tmp;
        }
        return globalName;
      }
      // Parâmetro por valor sem slot de spill: o próprio SSA jÃ¡ é o
      // endereço. Para array, `llvmType` = ptr e o param JÃ é o ponteiro do
      // bloco de dados (por isso `a[0]` funciona); sem isso, addr_of de
      // parâmetro array devolvia string vazia.
      if (paramNames_.count(v->name) && slotStack_.find(v->name) == slotStack_.end())
        return "%." + v->name;
      std::string slotName = findLocalSlot(v->name);
      // ref-slot (%.lsN.name): o slot guarda o endereço → carrega o ponteiro
      if (slotName.find(".ls") != std::string::npos) {
        std::string inner = newTemp();
        out_ << "  " << inner << " = load ptr, ptr " << slotName << ", align 8\n";
        return inner;
      }
      // Array LOCAL: o slot guarda o PONTEIRO do bloco de dados (o storage
      // nao e' inline no slot, ao contrario do backend x64). addr_of precisa
      // do endereco dos DADOS; devolver o slot fazia o runtime escrever por
      // cima do ponteiro, e a leitura seguinte (`a[0]`) desreferenciava o
      // valor escrito. Espelha o que genHirExpr(Var) faz para arrays.
      if (v->type.kind == Type::Kind::Array && !slotName.empty() &&
          slotName.compare(0, 3, "%.l") == 0) {
        std::string inner = newTemp();
        out_ << "  " << inner << " = load ptr, ptr " << slotName << ", align 8\n";
        return inner;
      }
      // STRUCT local: o slot guarda o PONTEIRO do bloco da struct (mesmo
      // desenho do array). Para `addr_of` o que se quer e o endereco do
      // BLOCO; devolver o slot daria o endereco do PONTEIRO.
      // (Ver a nota de `structBlock` na assinatura.)
      if (structBlock && isStructType(v->type) &&
          !slotName.empty() && slotName.compare(0, 3, "%.l") == 0) {
        std::string inner = newTemp();
        out_ << "  " << inner << " = load ptr, ptr " << slotName << ", align 8\n";
        return inner;
      }
      return slotName;
    }
    case HirExprKind::Index: {
      const HirIndex* ix = static_cast<const HirIndex*>(e);
      std::string obj = genHirExpr(ix->object.get());
      std::string objTy = llvmType(ix->object->type);
      std::string idxv = genHirExpr(ix->index.get());
      std::string idx64 = idxv;
      if (llvmType(ix->index->type) != "i64") {
        idx64 = newTemp();
        out_ << "  " << idx64 << " = sext " << llvmType(ix->index->type) << " "
             << idxv << " to i64\n";
      }
      if (ix->object->type.kind == Type::Kind::Span) {
        std::string lenVal = newTemp();
        out_ << "  " << lenVal << " = extractvalue { ptr, i64 } " << obj << ", 1\n";
        std::string inB = newTemp();
        out_ << "  " << inB << " = icmp ult i64 " << idx64 << ", " << lenVal << "\n";
        std::string okL = newLabel("span.ok");
        std::string badL = newLabel("span.oob");
        out_ << "  br i1 " << inB << ", label %" << okL << ", label %" << badL << ", !prof !0\n";
        out_ << badL << ":\n";
        out_ << "  call void @hphl_bounds_check(i64 " << idx64 << ", i64 " << lenVal << ")\n";
        out_ << "  unreachable\n";
        out_ << okL << ":\n";

        std::string dataVal = newTemp();
        out_ << "  " << dataVal << " = extractvalue { ptr, i64 } " << obj << ", 0\n";
        int elemStride = sem_.spanElemStrideOf(*ix->object->type.elem);
        if (elemStride <= 0) elemStride = 8;
        std::string scaledIdx = newTemp();
        out_ << "  " << scaledIdx << " = mul nsw i64 " << idx64 << ", " << elemStride << "\n";
        std::string elemPtr = newTemp();
        out_ << "  " << elemPtr << " = getelementptr inbounds i8, ptr " << dataVal << ", i64 " << scaledIdx << "\n";
        return elemPtr;
      }
      std::string base = obj;
      if (ix->object->type.kind == Type::Kind::List) {
        std::string varName = (ix->object->kind == HirExprKind::Var)
                                  ? static_cast<const HirVar*>(ix->object.get())->name
                                  : "";
        base = emitListIndexBase(obj, idx64, varName);
      }
      // sub-array: local/heap = ponteiro (8 bytes); global = linha contígua
      // (packed [N x i8]) — endereço da linha, sem load (valor inexistente)
      long long stride = ix->isListBuffer ? sem_.listElemSizeOf(ix->type) : arrayElementStride(ix->object.get(), ix->type);
      std::string scaled = newTemp();
      out_ << "  " << scaled << " = mul i64 " << idx64 << ", " << stride << "\n";
      std::string addr = newTemp();
      out_ << "  " << addr << " = getelementptr inbounds i8, ptr "
           << llvmInstrOperand(base, "ptr") << ", i64 " << scaled << "\n";
      return addr;
    }
    case HirExprKind::PtrAsOffset: {
      const HirPtrAsOffset* pa = static_cast<const HirPtrAsOffset*>(e);
      std::string base = genHirExpr(pa->base.get());
      std::string off = genHirExpr(pa->offset.get());
      std::string off64 = off;
      if (llvmType(pa->offset->type) != "i64") {
        off64 = newTemp();
        out_ << "  " << off64 << " = sext " << llvmType(pa->offset->type) << " " << off << " to i64\n";
      }
      std::string addr = newTemp();
      out_ << "  " << addr << " = getelementptr inbounds i8, ptr "
           << llvmInstrOperand(base, "ptr") << ", i64 " << off64 << "\n";
      return addr;
    }
    case HirExprKind::Member: {
      const HirMember* m = static_cast<const HirMember*>(e);
      if (m->object && m->object->type.kind == Type::Kind::Tuple) {
        std::string tupAddr = genLValueAddress(m->object.get());
        int idx = m->fieldOffset / 8;
        std::string tupTy = llvmType(m->object->type);
        std::string elemPtr = newTemp();
        out_ << "  " << elemPtr << " = getelementptr inbounds " << tupTy
             << ", ptr " << tupAddr << ", i32 0, i32 " << idx << "\n";
        return elemPtr;
      }
      if (m->isSoaField && m->object->kind == HirExprKind::Index) {
        const HirIndex* ix = static_cast<const HirIndex*>(m->object.get());
        std::string base = genHirExpr(ix->object.get());
        if (ix->object->type.kind == Type::Kind::List) {
          std::string itemsPtr = newTemp();
          out_ << "  " << itemsPtr << " = getelementptr inbounds i8, ptr " << base << ", i64 16\n";
          std::string itPtr = newTemp();
          out_ << "  " << itPtr << " = load ptr, ptr " << itemsPtr << ", align 8\n";
          base = itPtr;
        }
        std::string idxv = genHirExpr(ix->index.get());
        std::string idx64 = idxv;
        if (llvmType(ix->index->type) != "i64") {
          idx64 = newTemp();
          out_ << "  " << idx64 << " = sext " << llvmType(ix->index->type) << " " << idxv << " to i64\n";
        }
        std::string scaled = newTemp();
        out_ << "  " << scaled << " = mul i64 " << idx64 << ", " << m->soaFieldStride << "\n";
        std::string totalOff = newTemp();
        out_ << "  " << totalOff << " = add i64 " << scaled << ", " << m->soaFieldOffset << "\n";
        std::string addr = newTemp();
        out_ << "  " << addr << " = getelementptr inbounds i8, ptr " << base << ", i64 " << totalOff << "\n";
        return addr;
      }
      std::string obj = genHirExpr(m->object.get());
      std::string objTy = llvmType(m->object->type);
      // Ponteiro de struct/campo nulo: o GEP abaixo leria memória arbitrária.
      emitNullCheck(obj, m->member.empty() ? std::string("campo") : m->member);
      std::string ptrTmp = newTemp();
      out_ << "  " << ptrTmp << " = getelementptr inbounds i8, ptr "
           << llvmInstrOperand(obj, objTy) << ", i64 " << m->fieldOffset << "\n";
      return ptrTmp;
    }
    default:
      return "0";
  }
}

std::string Irgen::genHirThis(const HirThis* t) {
  // método de instância: `this` é parâmetro SSA (nenhum alloca/load)
  if (paramNames_.count("this")) return "%.this";
  std::string tmp = newTemp();
  std::string llvmTy = llvmType(t->type);
  std::string thisPtrTy = ptrTo(llvmTy);
  out_ << "  " << tmp << " = load " << llvmTy << ", " << thisPtrTy << " %.this, align 8\n";
  return tmp;
}

std::string Irgen::genHirMember(const HirMember* m) {
  if (m->isSpanLength) {
    std::string spanObj = genHirExpr(m->object.get());
    std::string lenVal = newTemp();
    out_ << "  " << lenVal << " = extractvalue { ptr, i64 } " << spanObj << ", 1\n";
    return lenVal;
  }
  if (m->isSpanData) {
    std::string spanObj = genHirExpr(m->object.get());
    std::string dataVal = newTemp();
    out_ << "  " << dataVal << " = extractvalue { ptr, i64 } " << spanObj << ", 0\n";
    return dataVal;
  }
  if (m->object && m->object->type.kind == Type::Kind::Tuple) {
    std::string tup = genHirExpr(m->object.get());
    int idx = m->fieldOffset / 8;
    std::string tupTy = llvmType(m->object->type);
    std::string res = newTemp();
    out_ << "  " << res << " = extractvalue " << tupTy << " " << tup << ", " << idx << "\n";
    if (idx >= 0 && idx < (int)m->object->type.tupleElems.size()) {
      res = convertForStore(res, m->object->type.tupleElems[idx], llvmType(m->type));
    }
    return res;
  }
  if (m->object && m->object->type.isVector() && m->member == "Length") {
    int lanes = m->object->type.vectorLanes > 0 ? m->object->type.vectorLanes : 4;
    return std::to_string(lanes);
  }
  if (m->isVectorSwizzle) {
    std::string obj = genHirExpr(m->object.get());
    std::string vecTy = llvmType(m->object->type);
    bool isFloatVec = (m->object->type.kind == Type::Kind::Float || (m->object->type.elem && m->object->type.elem->kind == Type::Kind::Float));
    std::string elTy = isFloatVec ? (m->object->type.bits <= 32 ? "float" : "double") : ("i" + std::to_string(m->object->type.bits > 0 ? m->object->type.bits : 32));
    if (m->type.isVector()) {
      std::string mask = "<";
      for (size_t k = 0; k < m->swizzleIndices.size(); k++) {
        if (k > 0) mask += ", ";
        mask += "i32 " + std::to_string(m->swizzleIndices[k]);
      }
      mask += ">";
      std::string maskTy = "<" + std::to_string(m->swizzleIndices.size()) + " x i32>";
      std::string res = newTemp();
      out_ << "  " << res << " = shufflevector " << vecTy << " " << obj << ", " << vecTy << " undef, " << maskTy << " " << mask << "\n";
      return res;
    } else {
      int idx = m->swizzleIndices.empty() ? 0 : m->swizzleIndices[0];
      std::string res = newTemp();
      out_ << "  " << res << " = extractelement " << vecTy << " " << obj << ", i32 " << idx << "\n";
      return res;
    }
  }
  if (m->isSoaField) {
    std::string addr = genLValueAddress(m);
    std::string ty = llvmFieldType(m->type);
    std::string tmp = newTemp();
    int align = typeAlignC(m->type);
    if (align <= 0) align = 1;
    out_ << "  " << tmp << " = load " << ty << ", ptr " << addr << ", align " << align << "\n";
    std::string expectedTy = llvmType(m->type);
    if (ty != expectedTy) {
      std::string ext = newTemp();
      if (m->type.kind == Type::Kind::Float) {
        std::string castOp = (expectedTy == "double" && ty == "float") ? "fpext" : "fptrunc";
        out_ << "  " << ext << " = " << castOp << " " << ty << " " << tmp << " to " << expectedTy << "\n";
      } else if (m->type.kind == Type::Kind::UInt || m->type.kind == Type::Kind::Bool || m->type.kind == Type::Kind::Char) {
        out_ << "  " << ext << " = zext " << ty << " " << tmp << " to " << expectedTy << "\n";
      } else {
        out_ << "  " << ext << " = sext " << ty << " " << tmp << " to " << expectedTy << "\n";
      }
      return ext;
    }
    return tmp;
  }
  if (m->isProperty && m->propGet) {
    std::string fname = fnLabel(m->propGet);
    std::string objArg = genHirExpr(m->object.get());
    std::string objTy = m->propGet->params.empty() ? llvmType(m->object->type) : llvmType(m->propGet->params[0]->type);
    std::string args = llvmCallOperand(objArg, objTy);
    if (usesInternalStructSret(m->propGet)) {
      int sz = structSize(m->propGet->returnType);
      std::string sretBuf = emitAllocaBytes((size_t)sz);
      out_ << "  call void " << fname << "(ptr " << sretBuf << ", " << args << ")\n";
      return sretBuf;
    }
    if (m->type.kind == Type::Kind::Void) {
      out_ << "  call void " << fname << "(" << args << ")\n";
      return "";
    } else {
      std::string tmp = newTemp();
      out_ << "  " << tmp << " = call " << llvmReturnType(m->type) << " " << fname << "(" << args << ")\n";
      return tmp;
    }
  }
  if (m->isEnumCtor) {
    // v2 MEM-003: variante unitária de enum rico unboxed (0 alocacoes heap)
    long long tag = 0;
    auto it = sem_.enums().find(m->enumCtorEnum);
    if (it != sem_.enums().end() && m->enumCtorIndex >= 0 &&
        m->enumCtorIndex < (int)it->second->entries.size())
      tag = it->second->entries[m->enumCtorIndex].value;
    int ar = inlineRichEnumArity(m->enumCtorEnum);
    if (ar > 0) {
      std::string ety = "{ i64, [" + std::to_string(ar) + " x i64] }";
      std::string res = newTemp();
      out_ << "  " << res << " = insertvalue " << ety << " zeroinitializer, i64 " << tag << ", 0\n";
      return res;
    }
    std::string h = newTemp();
    out_ << "  " << h << " = call noalias ptr @hphl_gc_alloc_array(i64 8)\n";
    out_ << "  store i64 " << tag << ", ptr " << h << ", align 8\n";
    return h;
  }
  if (m->isEnumConst) {
    return std::to_string(m->enumValue);
  }
  if (m->isArrayLength) {
    return std::to_string(m->arraySize);
  }
  if (m->isListLength) {
    std::string obj = genHirExpr(m->object.get());
    emitNullCheck(obj, m->object->kind == HirExprKind::This ? "this.Length" : "list.Length");
    std::string tmp = newTemp();
    out_ << "  " << tmp << " = load i64, ptr " << llvmInstrOperand(obj, "ptr") << ", align 8, !tbaa !24\n";
    return tmp;
  }
  if (m->isStringLength) {
    if (m->object && m->object->kind == HirExprKind::StringLit) {
      return std::to_string(static_cast<const HirStringLit*>(m->object.get())->value.size());
    }
    std::string obj = genHirExpr(m->object.get());
    emitNullCheck(obj, "string.Length");
    std::string tmp = newTemp();
    out_ << "  " << tmp << " = call i64 @hphl_str_len(" << llvmCallOperand(obj, "ptr") << ")\n";
    return tmp;
  }
  if (m->isMapLength) {
    std::string obj = genHirExpr(m->object.get());
    emitNullCheck(obj, "map.Length");
    std::string tmp = newTemp();
    out_ << "  " << tmp << " = call i64 @hphl_map_len(" << llvmCallOperand(obj, llvmType(m->object->type)) << ")\n";
    return tmp;
  }
  if (m->isSetLength) {
    std::string obj = genHirExpr(m->object.get());
    emitNullCheck(obj, "set.Length");
    std::string tmp = newTemp();
    out_ << "  " << tmp << " = call i64 @hphl_set_len(" << llvmCallOperand(obj, llvmType(m->object->type)) << ")\n";
    return tmp;
  }
  if (m->isTaskCancelled) {
    // Task.IsCancelled: flag de cancelamento da tarefa corrente (TLS)
    std::string tmp = newTemp();
    out_ << "  " << tmp << " = call i64 @hphl_task_iscancelled()\n";
    return tmp;
  }
  if (m->isResultIsOk) {
    std::string obj = genHirExpr(m->object.get());
    std::string tag = newTemp();
    out_ << "  " << tag << " = extractvalue { i8, i64 } " << obj << ", 0\n";
    std::string cmp = newTemp();
    out_ << "  " << cmp << " = icmp eq i8 " << tag << ", 0\n";
    std::string res = newTemp();
    out_ << "  " << res << " = zext i1 " << cmp << " to i8\n";
    return res;
  }
  if (m->isResultIsError) {
    std::string obj = genHirExpr(m->object.get());
    std::string tag = newTemp();
    out_ << "  " << tag << " = extractvalue { i8, i64 } " << obj << ", 0\n";
    std::string cmp = newTemp();
    out_ << "  " << cmp << " = icmp eq i8 " << tag << ", 1\n";
    std::string res = newTemp();
    out_ << "  " << res << " = zext i1 " << cmp << " to i8\n";
    return res;
  }
  if (m->isOptionHasValue) {
    std::string obj = genHirExpr(m->object.get());
    std::string tag = emitAdtTagI64(obj, m->object->type);
    std::string cmp = newTemp();
    out_ << "  " << cmp << " = icmp ne i64 " << tag << ", 0\n";
    std::string res = newTemp();
    out_ << "  " << res << " = zext i1 " << cmp << " to i8\n";
    return res;
  }
  if (m->isOptionIsNone) {
    std::string obj = genHirExpr(m->object.get());
    std::string tag = emitAdtTagI64(obj, m->object->type);
    std::string cmp = newTemp();
    out_ << "  " << cmp << " = icmp eq i64 " << tag << ", 0\n";
    std::string res = newTemp();
    out_ << "  " << res << " = zext i1 " << cmp << " to i8\n";
    return res;
  }
  if (m->isResultValue) {
    std::string obj = genHirExpr(m->object.get());
    std::string tag = newTemp();
    out_ << "  " << tag << " = extractvalue { i8, i64 } " << obj << ", 0\n";
    std::string cmp = newTemp();
    out_ << "  " << cmp << " = icmp eq i8 " << tag << ", 0\n";
    std::string okL = newLabel("res_val.ok");
    std::string failL = newLabel("res_val.fail");
    out_ << "  br i1 " << cmp << ", label %" << okL << ", label %" << failL << "\n";
    out_ << failL << ":\n";
    auto fakeStrLit = std::make_unique<HirStringLit>();
    fakeStrLit->value = "Result.Value called on Err";
    fakeStrLit->type = Type::makeString();
    std::string msgPtr = genHirStringLit(fakeStrLit.get());
    out_ << "  call void @hphl_panic(ptr " << msgPtr << ")\n";
    out_ << "  unreachable\n";
    out_ << okL << ":\n";
    std::string raw = newTemp();
    out_ << "  " << raw << " = extractvalue { i8, i64 } " << obj << ", 1\n";
    return castPayloadFromI64(raw, m->type);
  }
  if (m->isResultError) {
    std::string obj = genHirExpr(m->object.get());
    std::string tag = newTemp();
    out_ << "  " << tag << " = extractvalue { i8, i64 } " << obj << ", 0\n";
    std::string cmp = newTemp();
    out_ << "  " << cmp << " = icmp eq i8 " << tag << ", 1\n";
    std::string okL = newLabel("res_err.ok");
    std::string failL = newLabel("res_err.fail");
    out_ << "  br i1 " << cmp << ", label %" << okL << ", label %" << failL << "\n";
    out_ << failL << ":\n";
    auto fakeStrLit = std::make_unique<HirStringLit>();
    fakeStrLit->value = "Result.Error called on Ok";
    fakeStrLit->type = Type::makeString();
    std::string msgPtr = genHirStringLit(fakeStrLit.get());
    out_ << "  call void @hphl_panic(ptr " << msgPtr << ")\n";
    out_ << "  unreachable\n";
    out_ << okL << ":\n";
    std::string raw = newTemp();
    out_ << "  " << raw << " = extractvalue { i8, i64 } " << obj << ", 1\n";
    return castPayloadFromI64(raw, m->type);
  }
  if (m->isOptionValue) {
    std::string obj = genHirExpr(m->object.get());
    std::string tag = emitAdtTagI64(obj, m->object->type);
    std::string cmp = newTemp();
    out_ << "  " << cmp << " = icmp ne i64 " << tag << ", 0\n";
    std::string okL = newLabel("opt_val.ok");
    std::string failL = newLabel("opt_val.fail");
    out_ << "  br i1 " << cmp << ", label %" << okL << ", label %" << failL << "\n";
    out_ << failL << ":\n";
    auto fakeStrLit = std::make_unique<HirStringLit>();
    fakeStrLit->value = "Option.Value called on None";
    fakeStrLit->type = Type::makeString();
    std::string msgPtr = genHirStringLit(fakeStrLit.get());
    out_ << "  call void @hphl_panic(ptr " << msgPtr << ")\n";
    out_ << "  unreachable\n";
    out_ << okL << ":\n";
    return emitOptionPayload(obj, m->object->type, m->type);
  }
if (m->isGlobalRef && m->resolvedGlobal) {
    // Mod.global: global de outro módulo (array → ptr, escalar → load)
    const Type& gt = m->resolvedGlobal->type;
    std::string gname = ".Lg_" + m->resolvedGlobal->name;
    if (tlsOffsets_.count(gname)) {
      // threadlocal de outro módulo: slot da thread corrente
      std::string addr = tlsAddr(gname);
      std::string tmp = newTemp();
      out_ << "  " << tmp << " = load " << llvmType(gt) << ", ptr " << addr << ", align 8\n";
      return tmp;
    }
    std::string gfull = "@" + gname;
    if (gt.kind == Type::Kind::Array) {
      long long total = globalSizeBytes(gt);
      std::string tmp = newTemp();
      out_ << "  " << tmp << " = getelementptr [" << total << " x i8], ["
           << total << " x i8]* " << gfull << ", i64 0, i64 0\n";
      return tmp;
    }
    std::string tmp = newTemp();
    std::string gtSr = llvmType(gt);
    std::string gPtrTy = ptrTo(gtSr);
    out_ << "  " << tmp << " = load " << gtSr << ", " << gPtrTy << " " << gfull << ", align 8\n";
    return tmp;
  }
  std::string obj = genHirExpr(m->object.get());
  std::string objType = llvmType(m->object->type);

  // Objeto/campo nulo: sem esta checagem, o load abaixo é um GEP em ptr nulo,
  // que o LLVM materializa como ACCESS VIOLATION sem diagnóstico.
  emitNullCheck(obj,
                m->object->kind == HirExprKind::This
                    ? ("this." + m->member)
                    : (m->member.empty() ? std::string("campo") : m->member));

  int fieldOffset = m->fieldOffset;
  if (fieldOffset < 0) fieldOffset = 0;
  std::string ptrTmp = newTemp();
  out_ << "  " << ptrTmp << " = getelementptr inbounds i8, ptr " << llvmInstrOperand(obj, objType)
       << ", i64 " << fieldOffset << "\n";

  std::string memberType = llvmType(m->type);
  std::string valTmp = newTemp();

  // ABI-003: Bitfield load
  if (m->bitWidth > 0) {
    int uSz = m->bitUnitSize > 0 ? m->bitUnitSize : 4;
    std::string unitTy = "i" + std::to_string(uSz * 8);
    out_ << "  " << valTmp << " = load " << unitTy << ", ptr " << ptrTmp << ", align 1\n";
    std::string shifted = valTmp;
    if (m->bitOffset > 0) {
      shifted = newTemp();
      out_ << "  " << shifted << " = lshr " << unitTy << " " << valTmp << ", " << m->bitOffset << "\n";
    }
    unsigned long long mask = (1ULL << m->bitWidth) - 1;
    std::string masked = newTemp();
    out_ << "  " << masked << " = and " << unitTy << " " << shifted << ", " << mask << "\n";
    if (m->type.kind == Type::Kind::Bool) {
      std::string bTmp = newTemp();
      out_ << "  " << bTmp << " = icmp ne " << unitTy << " " << masked << ", 0\n";
      return bTmp;
    }
    std::string ext = newTemp();
    if (m->type.kind == Type::Kind::UInt || m->type.kind == Type::Kind::Char) {
      out_ << "  " << ext << " = zext " << unitTy << " " << masked << " to " << memberType << "\n";
    } else {
      int sh = (uSz * 8) - m->bitWidth;
      if (sh > 0) {
        std::string s1 = newTemp();
        out_ << "  " << s1 << " = shl " << unitTy << " " << masked << ", " << sh << "\n";
        std::string s2 = newTemp();
        out_ << "  " << s2 << " = ashr " << unitTy << " " << s1 << ", " << sh << "\n";
        out_ << "  " << ext << " = sext " << unitTy << " " << s2 << " to " << memberType << "\n";
      } else {
        out_ << "  " << ext << " = sext " << unitTy << " " << masked << " to " << memberType << "\n";
      }
    }
    return ext;
  }
  // M10 (v0.45.2): campo-array FIXO é inline no objeto — devolver o ENDEREÇO
  // (como globais acima); carregar como escalar leria um ponteiro falso
  if (m->type.kind == Type::Kind::Array) return ptrTmp;

  // Struct [layout(C)]: o campo tem a LARGURA DO C (u32 = 4 bytes), nao o
  // slot i64 do IR. Carregar i64 leria o campo vizinho junto e, num campo
  // nao alinhado a 8, seria um load desalinhado (UB).
  //
  // E o que quebrava `vulkan_structs` (VkApplicationInfo.sType, um u32 em +0)
  // e `VkAllocAppInfo` no engine: o sType saia com o padding vizinho junto.
  bool isLayoutC = false;
  bool isPacked = false;
  if (m->object && m->object->type.kind == Type::Kind::Class) {
    auto it = sem_.classes().find(m->object->type.name);
    if (it != sem_.classes().end() && it->second.decl) {
      if (it->second.decl->isLayoutC) isLayoutC = true;
      if (it->second.decl->isPacked) isPacked = true;
    }
  }

  if (!isLayoutC) {
    out_ << "  " << valTmp << " = load " << memberType << ", ptr " << ptrTmp << ", align 8\n";
    return valTmp;
  }

  std::string cTy = llvmCFieldType(m->type);
  int align = typeAlignC(m->type);
  if (isPacked) align = 1;
  if (align < 1) align = 1;
  out_ << "  " << valTmp << " = load " << cTy << ", ptr " << ptrTmp << ", align " << align << "\n";
  if (cTy == memberType) return valTmp;

  // Alarga para o tipo do IR: unsigned/char por zext, int por sext, bool por
  // comparacao (o IR usa i1 para bool de 1 bit).
  std::string ext = newTemp();
  if (m->type.kind == Type::Kind::Bool) {
    out_ << "  " << ext << " = icmp ne " << cTy << " " << valTmp << ", 0\n";
  } else if (m->type.kind == Type::Kind::UInt || m->type.kind == Type::Kind::Char ||
             (m->type.kind == Type::Kind::Enum && m->type.elem && m->type.elem->kind == Type::Kind::UInt)) {
    out_ << "  " << ext << " = zext " << cTy << " " << valTmp << " to " << memberType << "\n";
  } else {
    out_ << "  " << ext << " = sext " << cTy << " " << valTmp << " to " << memberType << "\n";
  }
  return ext;
}

std::string Irgen::emitListIndexBase(const std::string& listPtr, const std::string& idx64, const std::string& varName) {
  if (!varName.empty() && hoistedLists_.count(varName) && !hoistedLists_[varName].empty()) {
    const auto& h = hoistedLists_[varName].back();
    std::string inBounds = newTemp();
    out_ << "  " << inBounds << " = icmp ult i64 " << idx64 << ", " << h.countVal << "\n";
    std::string okL = newLabel("list.ok");
    std::string failL = newLabel("list.oob");
    out_ << "  br i1 " << inBounds << ", label %" << okL << ", label %" << failL << ", !prof !0\n";
    out_ << failL << ":\n";
    out_ << "  call void @hphl_list_check(i64 " << idx64 << ", ptr " << llvmInstrOperand(h.listVal, "ptr") << ")\n";
    out_ << "  unreachable\n";
    out_ << okL << ":\n";
    return h.itemsVal;
  }
  // list dinâmico inlined (HphlList = {count, capacity, items}):
  // Checagem de limites rápida via comparação unsigned (idx < count), com caminho OOB frio
  // TBAA !24 (list_hdr) separa header de list da escrita em elementos escalares -> LICM automático!
  std::string lenTmp = newTemp();
  out_ << "  " << lenTmp << " = load i64, ptr " << llvmInstrOperand(listPtr, "ptr") << ", align 8, !tbaa !24\n";
  std::string inBounds = newTemp();
  out_ << "  " << inBounds << " = icmp ult i64 " << idx64 << ", " << lenTmp << "\n";
  std::string okL = newLabel("list.ok");
  std::string failL = newLabel("list.oob");
  out_ << "  br i1 " << inBounds << ", label %" << okL << ", label %" << failL << ", !prof !0\n";
  out_ << failL << ":\n";
  out_ << "  call void @hphl_list_check(i64 " << idx64 << ", ptr " << llvmInstrOperand(listPtr, "ptr") << ")\n";
  out_ << "  unreachable\n";
  out_ << okL << ":\n";
  // Carrega o ponteiro do buffer items diretamente no offset 16 (sem chamada externa)
  std::string itemsSlot = newTemp();
  out_ << "  " << itemsSlot << " = getelementptr inbounds i8, ptr " << llvmInstrOperand(listPtr, "ptr") << ", i64 16\n";
  std::string dataTmp = newTemp();
  out_ << "  " << dataTmp << " = load ptr, ptr " << itemsSlot << ", align 8, !tbaa !24\n";
  return dataTmp;
}

// v2 RT-V2-004: fast-path inline de list<T>.Add(v) — zero chamada C no caso comum,
// largura exata de store sem switch em elemSize, memcpy inline p/ list<PodStruct>
// (0 heap alloc, NOSCAN), write barrier apenas se listScanOf(et) for true.
void Irgen::emitListAddInline(const std::string& listPtr, const Type& et,
                              const std::string& val, const Type& valActualType) {
  std::string ety = llvmType(et);
  if (isAggregateLlvmType(ety)) {
    std::string v64 = extendToI64(val, et);
    out_ << "  call void @hphl_list_add_i(" << llvmCallOperand(listPtr, "ptr")
         << ", i64 " << v64 << ")\n";
    return;
  }
  bool isContig = sem_.isContiguousStruct(et);
  long long stride = sem_.listElemSizeOf(et);
  if (stride <= 0) stride = 8;
  bool needsScan = sem_.listScanOf(et);

  std::string vPrep = val;
  std::string storeTy;
  int storeAlign = 8;
  if (!isContig) {
    if (isStructType(et)) {
      vPrep = genStructCopy(et, val);
      storeTy = "ptr";
      storeAlign = 8;
    } else {
      storeTy = llvmCFieldType(et);
      storeAlign = typeAlignC(et);
      if (storeAlign < 1) storeAlign = 1;
      if (et.kind == Type::Kind::Bool && llvmType(valActualType) == "i1" && !isConstantOperand(val)) {
        std::string z = newTemp();
        out_ << "  " << z << " = zext i1 " << val << " to i8\n";
        vPrep = z;
      } else {
        vPrep = convertForStore(val, valActualType, storeTy);
      }
    }
  }

  std::string listOp = listPtr;
  emitNullCheck(listPtr, "list.Add");
  std::string cntTmp = newTemp();
  out_ << "  " << cntTmp << " = load i64, ptr " << listOp << ", align 8, !tbaa !24\n";
  std::string capPtr = newTemp();
  out_ << "  " << capPtr << " = getelementptr inbounds i8, ptr " << listOp << ", i64 8\n";
  std::string capTmp = newTemp();
  out_ << "  " << capTmp << " = load i64, ptr " << capPtr << ", align 8, !tbaa !24\n";
  std::string isFull = newTemp();
  out_ << "  " << isFull << " = icmp eq i64 " << cntTmp << ", " << capTmp << "\n";
  std::string growL = newLabel("list.grow");
  std::string fastL = newLabel("list.add");
  out_ << "  br i1 " << isFull << ", label %" << growL << ", label %" << fastL << ", !prof !1\n";
  out_ << growL << ":\n";
  out_ << "  call void @hphl_list_grow_pub(ptr " << listOp << ")\n";
  out_ << "  br label %" << fastL << "\n";
  out_ << fastL << ":\n";
  std::string itemsPtr = newTemp();
  out_ << "  " << itemsPtr << " = getelementptr inbounds i8, ptr " << listOp << ", i64 16\n";
  std::string items = newTemp();
  out_ << "  " << items << " = load ptr, ptr " << itemsPtr << ", align 8, !tbaa !24\n";
  std::string off = newTemp();
  out_ << "  " << off << " = mul nsw i64 " << cntTmp << ", " << stride << "\n";
  std::string slot = newTemp();
  out_ << "  " << slot << " = getelementptr inbounds i8, ptr " << items << ", i64 " << off << "\n";
  if (isContig) {
    out_ << "  call void @llvm.memcpy.p0.p0.i64(ptr " << slot << ", ptr "
         << vPrep << ", i64 " << stride << ", i1 false)\n";
  } else {
    out_ << "  store " << storeTy << " " << vPrep
         << ", ptr " << slot << ", align " << storeAlign << tbaaSuffixFor(storeTy) << "\n";
  }
  std::string nextCnt = newTemp();
  out_ << "  " << nextCnt << " = add nsw i64 " << cntTmp << ", 1\n";
  out_ << "  store i64 " << nextCnt << ", ptr " << listOp << ", align 8, !tbaa !24\n";
  if (needsScan) {
    emitWriteBarrier(items, slot);
  }
}

std::string Irgen::genHirIndex(const HirIndex* i) {
  if (i->isSoaElement) {
    auto cit = sem_.classes().find(i->soaStructName);
    int sz = (cit != sem_.classes().end()) ? cit->second.size : 64;
    std::string tempStruct = emitAllocaBytes(sz);
    std::string base = genHirExpr(i->object.get());
    if (i->object->type.kind == Type::Kind::List) {
      std::string itemsPtr = newTemp();
      out_ << "  " << itemsPtr << " = getelementptr inbounds i8, ptr " << base << ", i64 16\n";
      std::string itPtr = newTemp();
      out_ << "  " << itPtr << " = load ptr, ptr " << itemsPtr << ", align 8\n";
      base = itPtr;
    }
    std::string idxv = genHirExpr(i->index.get());
    std::string idx64 = idxv;
    if (llvmType(i->index->type) != "i64") {
      idx64 = newTemp();
      out_ << "  " << idx64 << " = sext " << llvmType(i->index->type) << " " << idxv << " to i64\n";
    }
    if (cit != sem_.classes().end() && cit->second.decl) {
      for (auto& f : cit->second.decl->fields) {
        auto fit = cit->second.fields.find(f->name);
        int structOff = (fit != cit->second.fields.end()) ? fit->second.second : 0;
        int soaOff = sem_.soaFieldBaseOffset(i->soaStructName, f->name, i->soaCapacity);
        int stride = typeSizeC(f->type);
        if (stride < 1) stride = 1;
        std::string scaled = newTemp();
        out_ << "  " << scaled << " = mul i64 " << idx64 << ", " << stride << "\n";
        std::string totOff = newTemp();
        out_ << "  " << totOff << " = add i64 " << scaled << ", " << soaOff << "\n";
        std::string srcAddr = newTemp();
        out_ << "  " << srcAddr << " = getelementptr inbounds i8, ptr " << base << ", i64 " << totOff << "\n";
        std::string dstAddr = newTemp();
        out_ << "  " << dstAddr << " = getelementptr inbounds i8, ptr " << tempStruct << ", i64 " << structOff << "\n";
        bool isLayoutC = cit->second.decl->isLayoutC;
        std::string structFieldTy = isLayoutC ? llvmFieldType(f->type) : llvmType(f->type);
        std::string soaFieldTy = llvmFieldType(f->type);
        std::string loaded = newTemp();
        int align = typeAlignC(f->type);
        if (align <= 0) align = 1;
        out_ << "  " << loaded << " = load " << soaFieldTy << ", ptr " << srcAddr << ", align " << align << "\n";
        std::string storeVal = loaded;
        if (soaFieldTy != structFieldTy) {
          storeVal = newTemp();
          if (f->type.kind == Type::Kind::Float) {
            std::string castOp = (structFieldTy == "double" && soaFieldTy == "float") ? "fpext" : "fptrunc";
            out_ << "  " << storeVal << " = " << castOp << " " << soaFieldTy << " " << loaded << " to " << structFieldTy << "\n";
          } else if (f->type.kind == Type::Kind::UInt || f->type.kind == Type::Kind::Bool || f->type.kind == Type::Kind::Char) {
            out_ << "  " << storeVal << " = zext " << soaFieldTy << " " << loaded << " to " << structFieldTy << "\n";
          } else {
            out_ << "  " << storeVal << " = sext " << soaFieldTy << " " << loaded << " to " << structFieldTy << "\n";
          }
        }
        out_ << "  store " << structFieldTy << " " << storeVal << ", ptr " << dstAddr << ", align " << align << "\n";
      }
    }
    return tempStruct;
  }
  std::string obj = genHirExpr(i->object.get());
  std::string idx = genHirExpr(i->index.get());
  std::string objType = llvmType(i->object->type);
  std::string idx64 = idx;
  if (llvmType(i->index->type) != "i64") {
    idx64 = newTemp();
    out_ << "  " << idx64 << " = sext " << llvmType(i->index->type) << " " << idx << " to i64\n";
  }
  if (i->object->type.kind == Type::Kind::Span) {
    std::string addr = genLValueAddress(i);
    if (sem_.isContiguousStruct(i->type)) return addr;
    std::string valTmp = newTemp();
    std::string elemType = llvmType(i->type);
    std::string cTy = llvmCFieldType(i->type);
    int align = typeAlignC(i->type);
    if (align < 1) align = 1;
    out_ << "  " << valTmp << " = load " << cTy << ", ptr " << addr
         << ", align " << align << tbaaSuffixFor(cTy) << "\n";
    if (cTy == elemType) return valTmp;
    std::string ext = newTemp();
    if (isFloatType(i->type)) {
      out_ << "  " << ext << " = fpext " << cTy << " " << valTmp << " to " << elemType << "\n";
    } else if (i->type.kind == Type::Kind::UInt || i->type.kind == Type::Kind::Char ||
        (i->type.kind == Type::Kind::Enum && i->type.elem && i->type.elem->kind == Type::Kind::UInt)) {
      out_ << "  " << ext << " = zext " << cTy << " " << valTmp << " to " << elemType << "\n";
    } else if (i->type.kind == Type::Kind::Bool) {
      out_ << "  " << ext << " = icmp ne " << cTy << " " << valTmp << ", 0\n";
    } else {
      out_ << "  " << ext << " = sext " << cTy << " " << valTmp << " to " << elemType << "\n";
    }
    return ext;
  }
  if (!i->isListBuffer && i->object->type.kind == Type::Kind::String) {
    // s[i] — byte stride + OOB devolve 0, via runtime (igual ao x64 —
    // GEP manual usaria stride 8 errado)
    std::string ch64 = newTemp();
    out_ << "  " << ch64 << " = call i64 @hphl_str_char_index(ptr "
         << llvmInstrOperand(obj, "ptr") << ", i64 " << idx64 << ")\n";
    std::string ch = newTemp();
    out_ << "  " << ch << " = trunc i64 " << ch64 << " to i8\n";
    return ch;
  }
  std::string base = obj;
  if (i->object->type.kind == Type::Kind::List) {
    std::string varName = (i->object->kind == HirExprKind::Var)
                              ? static_cast<const HirVar*>(i->object.get())->name
                              : "";
    base = emitListIndexBase(obj, idx64, varName);
  }

  // Array: base nula e índice fora do intervalo viravam GEP em memória
  // arbitrária (ACCESS VIOLATION sem diagnóstico). Agora há panic descritivo.
  if (i->object->type.kind == Type::Kind::Array) {
    emitNullCheck(base, "array nulo");
    long long n = arrayConstLen(i->object.get());
    if (n >= 0) {
      std::string inB = newTemp();
      out_ << "  " << inB << " = icmp ult i64 " << idx64 << ", " << n << "\n";
      std::string okL = newLabel("arr.ok");
      std::string badL = newLabel("arr.oob");
      out_ << "  br i1 " << inB << ", label %" << okL << ", label %" << badL << ", !prof !0\n";
      out_ << badL << ":\n";
      out_ << "  call void @hphl_array_check(i64 " << idx64 << ", i64 " << n << ")\n";
      out_ << "  unreachable\n";
      out_ << okL << ":\n";
    }
  }
  // sub-array (int[2][2]): local/heap = ponteiro (8 bytes); global = linha
  // contígua (packed [N x i8]) — neste caso o resultado é o ENDEREÇO da
  // linha (sem load; o valor só existe como elemento)
  bool isGlobalArr = isGlobalArrayObject(i->object.get());
  long long stride = i->isListBuffer ? sem_.listElemSizeOf(i->type) : arrayElementStride(i->object.get(), i->type);
  std::string scaledIdx = newTemp();
  out_ << "  " << scaledIdx << " = mul nsw i64 " << idx64 << ", " << stride << "\n";
  std::string ptrTmp = newTemp();
  out_ << "  " << ptrTmp << " = getelementptr inbounds i8, ptr " << llvmInstrOperand(base, "ptr")
       << ", i64 " << scaledIdx << "\n";
  if (i->type.kind == Type::Kind::Array && isGlobalArr) return ptrTmp;
  bool isListObj = (i->object->type.kind == Type::Kind::List && i->object->type.elem) || i->isListBuffer;
  if (isListObj && sem_.isContiguousStruct(i->type)) return ptrTmp;
  std::string valTmp = newTemp();
  std::string elemType = llvmType(i->type);
  // Elemento de array FIXED, list<T> ou buffer de list: o storage tem a largura do C (u32 = 4 bytes),
  // entao o load tem de ser de 4 bytes (e depois alargado). Carregar i64
  // leria o elemento vizinho junto.
  if (isListObj && isAggregateLlvmType(elemType)) {
    std::string raw = newTemp();
    out_ << "  " << raw << " = load i64, ptr " << ptrTmp << ", align 8\n";
    return castPayloadFromI64(raw, i->type);
  }
  bool narrowStorage = (i->object->type.isFixed && i->object->type.elem) ||
                       (i->object->type.kind == Type::Kind::Array && i->object->type.elem) ||
                       isListObj;
  if (narrowStorage) {
    std::string cTy = llvmCFieldType(i->type);
    int align = typeAlignC(i->type);
    if (align < 1) align = 1;
    out_ << "  " << valTmp << " = load " << cTy << ", ptr " << ptrTmp
         << ", align " << align << tbaaSuffixFor(cTy) << "\n";
    if (cTy == elemType) return valTmp;
    std::string ext = newTemp();
    if (isFloatType(i->type)) {
      out_ << "  " << ext << " = fpext " << cTy << " " << valTmp << " to " << elemType << "\n";
    } else if (i->type.kind == Type::Kind::UInt || i->type.kind == Type::Kind::Char ||
        (i->type.kind == Type::Kind::Enum && i->type.elem && i->type.elem->kind == Type::Kind::UInt)) {
      out_ << "  " << ext << " = zext " << cTy << " " << valTmp << " to " << elemType << "\n";
    } else if (i->type.kind == Type::Kind::Bool) {
      out_ << "  " << ext << " = icmp ne " << cTy << " " << valTmp << ", 0\n";
    } else {
      out_ << "  " << ext << " = sext " << cTy << " " << valTmp << " to " << elemType << "\n";
    }
    return ext;
  }
  out_ << "  " << valTmp << " = load " << elemType << ", ptr " << ptrTmp << ", align 8\n";
  return valTmp;
}

std::string Irgen::genHirArrayLit(const HirArrayLit* a) {
  if (a->type.isVector()) {
    std::string vecTy = llvmType(a->type);
    std::string vec = "undef";
    bool isFloatVec = (a->type.kind == Type::Kind::Float || (a->type.elem && a->type.elem->kind == Type::Kind::Float));
    std::string elTy = isFloatVec ? (a->type.bits <= 32 ? "float" : "double") : ("i" + std::to_string(a->type.bits > 0 ? a->type.bits : 32));
    for (size_t i = 0; i < a->elements.size(); i++) {
      std::string val = genHirExpr(a->elements[i].get());
      std::string casted = convertForStore(val, a->elements[i]->type, elTy);
      std::string nextVec = newTemp();
      out_ << "  " << nextVec << " = insertelement " << vecTy << " " << vec << ", " << elTy << " " << casted << ", i32 " << i << "\n";
      vec = nextVec;
    }
    return vec;
  }
  int count = (int)a->elements.size();
  Type elType = a->type.elem ? *a->type.elem : (count > 0 ? a->elements[0]->type : Type::makeInt(32));
  long long elemStride = (elType.kind == Type::Kind::Array) ? 8 : typeSizeC(elType);
  if (elemStride <= 0) elemStride = 8;
  long long totalBytes = (long long)count * elemStride;
  std::string mallocTmp = newTemp();
  out_ << "  " << mallocTmp << " = call noalias ptr @malloc(i64 " << totalBytes << ")\n";
  if (count == 0) return mallocTmp;
  std::string tmp = mallocTmp;
  for (int i = 0; i < count; i++) {
    std::string val = genHirExpr(a->elements[i].get());
    std::string elemType = llvmCFieldType(elType);
    std::string gep = newTemp();
    std::string elemPtrTy = ptrTo(elemType);
    std::string byteOff = newTemp();
    out_ << "  " << byteOff << " = mul i64 " << i << ", " << elemStride << "\n";
    out_ << "  " << gep << " = getelementptr inbounds i8, ptr " << tmp << ", i64 " << byteOff << "\n";
    std::string addr = newTemp();
    out_ << "  " << addr << " = bitcast ptr " << gep << " to " << elemPtrTy << "\n";
    std::string casted = convertForStore(val, a->elements[i]->type, elemType);
    int align = typeAlignC(elType);
    if (align < 1) align = 1;
    out_ << "  store " << elemType << " " << casted << ", " << elemPtrTy << " " << addr << ", align " << align << "\n";
  }
  return tmp;
}

std::string Irgen::genHirTupleLit(const HirTupleLit* a) {
  // v2 MEM-004: tupla unboxed em valor SSA agregado `{ T0, T1, ... }` (0 alocacoes heap)
  std::string tupTy = llvmType(a->type);
  int count = (int)a->elements.size();
  if (count == 0) return "0";
  std::string cur = "undef";
  for (int i = 0; i < count; i++) {
    std::string val = genHirExpr(a->elements[i].get());
    Type dstElT = (i < (int)a->type.tupleElems.size()) ? a->type.tupleElems[i] : a->elements[i]->type;
    if (isStructType(dstElT)) val = genStructCopy(dstElT, val);
    std::string elTy = llvmType(dstElT);
    val = convertForStore(val, actualTypeOf(a->elements[i].get()), elTy);
    std::string next = newTemp();
    out_ << "  " << next << " = insertvalue " << tupTy << " " << cur
         << ", " << elTy << " " << val << ", " << i << "\n";
    cur = next;
  }
  return cur;
}

std::string Irgen::genHirCall(const HirCall* c) {
  // v0.46: chamada `compiletime` dobrada na semântica
  if (c->folded) return std::to_string(c->foldValue);
  switch (c->kind) {
    case HirCallKind::Print: {
      std::string lastResult;
      for (auto& a : c->args) {
        Type t = a->type;
        lastResult = genHirExpr(a.get());
        std::string argType = llvmType(t);
        if (t.kind == Type::Kind::Float) {
          // extend float to double for runtime
          if (argType == "float") {
            std::string extTmp = newTemp();
            out_ << "  " << extTmp << " = fpext " << argType << " " << lastResult << " to double\n";
            lastResult = extTmp;
            argType = "double";
          }
          out_ << "  call void @hphl_print_float(" << llvmCallOperand(lastResult, argType) << ")\n";
        } else if (t.kind == Type::Kind::String) {
          // M5 (v0.36.0): libera apenas strings na heap — concat (Binary) e
          // ToStr. Chamadas que retornam string podem devolver literal
          // estático; free nelas corrompe a heap.
          out_ << "  call void @hphl_print_string(" << llvmCallOperand(lastResult, argType) << ")\n";
          bool fresh =
              a->kind == HirExprKind::Binary ||
              (a->kind == HirExprKind::Call &&
               static_cast<HirCall*>(a.get())->kind == HirCallKind::ToStr);
          if (fresh) {
            out_ << "  call void @hphl_str_free(" << llvmCallOperand(lastResult, argType) << ")\n";
          }
        } else if (t.kind == Type::Kind::Bool) {
          std::string zArg = lastResult;
          std::string zTy = argType;
          if (exprProducesI1(a.get())) {
            std::string extTmp = newTemp();
            out_ << "  " << extTmp << " = zext i1 " << lastResult << " to i8\n";
            zArg = extTmp;
            zTy = "i8";
          }
          std::string z64 = newTemp();
          out_ << "  " << z64 << " = zext " << zTy << " " << zArg << " to i64\n";
          out_ << "  call void @hphl_print_bool(i64 " << z64 << ")\n";
        } else if (t.kind == Type::Kind::Char) {
          std::string z64 = newTemp();
          out_ << "  " << z64 << " = zext " << argType << " " << lastResult << " to i64\n";
          out_ << "  call void @hphl_print_char(i64 " << z64 << ")\n";
        } else if (t.kind == Type::Kind::UInt) {
          // int<128>+ estreita com trunc (extendToI64 decide sext/zext/trunc)
          lastResult = extendToI64(lastResult, t);
          argType = "i64";
          out_ << "  call void @hphl_print_uint(" << llvmCallOperand(lastResult, argType) << ")\n";
        } else {
          // int<128>+ estreita com trunc (extendToI64 decide sext/zext/trunc)
          lastResult = extendToI64(lastResult, t);
          argType = "i64";
          out_ << "  call void @hphl_print_int(" << llvmCallOperand(lastResult, argType) << ")\n";
        }
      }
      return lastResult;
    }
    case HirCallKind::ClockNs: {
      std::string tmp = newTemp();
      out_ << "  " << tmp << " = call i64 @hphl_clock_ns()\n";
      return tmp;
    }
    case HirCallKind::Sqrt: {
      // M11-bench: sqrt(x) via LLVM intrinsic — emite sqrtsd direto sem call externo
      std::string v = genHirExpr(c->args[0].get());
      std::string dv = convertForStore(v, actualTypeOf(c->args[0].get()), "double");
      std::string tmp = newTemp();
      out_ << "  " << tmp << " = call double @llvm.sqrt.f64(double " << dv << ")\n";
      return tmp;
    }
    case HirCallKind::ArenaReset: {
      // M11.9: no backend LLVM não há frame-arena (objetos de política
      // 'arena' vivem no heap comum) — o reset é um no-op seguro
      out_ << "  call void @hphl_arena_reset(ptr null)\n";
      return "";
    }
    case HirCallKind::MakeSpan: {
      // v2 MEM-001 + RT-V2-004: Span<T> unboxed `{ ptr, i64 }` com loads inline de HphlList
      std::string dataPtr;
      std::string cachedListObj;
      if (c->args[0]->type.kind == Type::Kind::List) {
        cachedListObj = genHirExpr(c->args[0].get());
        emitNullCheck(cachedListObj, "list");
        std::string itemsSlot = newTemp();
        out_ << "  " << itemsSlot << " = getelementptr inbounds i8, ptr " << cachedListObj << ", i64 16\n";
        dataPtr = newTemp();
        out_ << "  " << dataPtr << " = load ptr, ptr " << itemsSlot << ", align 8, !tbaa !24\n";
      } else if (c->args[0]->type.kind == Type::Kind::Array) {
        dataPtr = genLValueAddress(c->args[0].get());
      } else {
        dataPtr = genHirExpr(c->args[0].get());
      }

      std::string lenVal;
      if (c->args.size() > 1 && c->args[1]) {
        lenVal = genHirExpr(c->args[1].get());
      } else if (c->args[0]->type.kind == Type::Kind::Array) {
        lenVal = std::to_string(c->args[0]->type.arraySize);
      } else if (c->args[0]->type.kind == Type::Kind::List) {
        lenVal = newTemp();
        out_ << "  " << lenVal << " = load i64, ptr " << cachedListObj << ", align 8, !tbaa !24\n";
      } else {
        lenVal = "0";
      }
      std::string s0 = newTemp();
      out_ << "  " << s0 << " = insertvalue { ptr, i64 } undef, ptr " << dataPtr << ", 0\n";
      std::string s1 = newTemp();
      out_ << "  " << s1 << " = insertvalue { ptr, i64 } " << s0 << ", i64 " << lenVal << ", 1\n";
      return s1;
    }
    case HirCallKind::SpanSlice: {
      // v2 MEM-001 + RT-V2-004: SpanSlice unboxed `{ ptr, i64 }` (suporta Span<PodStruct>)
      int elemSize = sem_.spanElemStrideOf(*c->type.elem);
      if (elemSize <= 0) elemSize = 8;

      std::string baseData;
      if (c->args[0]->type.kind == Type::Kind::Span) {
        std::string targetSpan = genHirExpr(c->args[0].get());
        baseData = newTemp();
        out_ << "  " << baseData << " = extractvalue { ptr, i64 } " << targetSpan << ", 0\n";
      } else if (c->args[0]->type.kind == Type::Kind::List) {
        std::string listObj = genHirExpr(c->args[0].get());
        emitNullCheck(listObj, "list.Slice");
        std::string itemsSlot = newTemp();
        out_ << "  " << itemsSlot << " = getelementptr inbounds i8, ptr " << listObj << ", i64 16\n";
        baseData = newTemp();
        out_ << "  " << baseData << " = load ptr, ptr " << itemsSlot << ", align 8, !tbaa !24\n";
      } else if (c->args[0]->type.kind == Type::Kind::Array) {
        baseData = genLValueAddress(c->args[0].get());
      } else {
        baseData = genHirExpr(c->args[0].get());
      }

      std::string startVal = genHirExpr(c->args[1].get());
      std::string offsetBytes = newTemp();
      out_ << "  " << offsetBytes << " = mul i64 " << startVal << ", " << elemSize << "\n";
      std::string sliceData = newTemp();
      out_ << "  " << sliceData << " = getelementptr inbounds i8, ptr " << baseData << ", i64 " << offsetBytes << "\n";

      std::string lenVal = genHirExpr(c->args[2].get());
      std::string s0 = newTemp();
      out_ << "  " << s0 << " = insertvalue { ptr, i64 } undef, ptr " << sliceData << ", 0\n";
      std::string s1 = newTemp();
      out_ << "  " << s1 << " = insertvalue { ptr, i64 } " << s0 << ", i64 " << lenVal << ", 1\n";
      return s1;
    }
    case HirCallKind::StrEq:
    case HirCallKind::StrCmp: {
      std::string a = genHirExpr(c->args[0].get());
      std::string b = genHirExpr(c->args[1].get());
      std::string tmp = newTemp();
      out_ << "  " << tmp << " = call i64 @"
           << (c->kind == HirCallKind::StrEq ? "hphl_str_eq" : "hphl_str_cmp")
           << "(" << llvmCallOperand(a, llvmType(c->args[0]->type)) << ", "
           << llvmCallOperand(b, llvmType(c->args[1]->type)) << ")\n";
      return castPayloadFromI64(tmp, c->type);
    }
    case HirCallKind::ToStr: {
      // M5: toString(x)/__hphl_to_str(x) — escalar → string heap
      Type at = c->args[0]->type;
      std::string v = genHirExpr(c->args[0].get());
      std::string arg = llvmCallOperand(v, llvmType(at));
      std::string tmp = newTemp();
      if (at.kind == Type::Kind::Bool) {
        std::string bArg = v;
        std::string bTy = llvmType(at);
        if (exprProducesI1(c->args[0].get())) {
          std::string e = newTemp();
          out_ << "  " << e << " = zext i1 " << bArg << " to i8\n";
          bArg = e;
          bTy = "i8";
        }
        std::string z64 = newTemp();
        out_ << "  " << z64 << " = zext " << bTy << " " << bArg << " to i64\n";
        out_ << "  " << tmp << " = call ptr @hphl_str_from_bool(i64 " << z64 << ")\n";
      } else if (at.kind == Type::Kind::Char) {
        // v eh i8 puro (literal "34" ou SSA); arg ja vem tipado ("i8 ...")
        std::string z64 = newTemp();
        out_ << "  " << z64 << " = zext i8 " << v << " to i64\n";
        out_ << "  " << tmp << " = call ptr @hphl_str_from_char(i64 " << z64 << ")\n";
      } else if (at.kind == Type::Kind::Float) {
        std::string fTy = llvmType(at);
        if (fTy != "double") {
          std::string d = newTemp();
          out_ << "  " << d << " = fpext " << fTy << " " << v << " to double\n";
          out_ << "  " << tmp << " = call ptr @hphl_str_from_float(double " << d << ")\n";
        } else {
          out_ << "  " << tmp << " = call ptr @hphl_str_from_float(double " << v << ")\n";
        }
      } else if (at.kind == Type::Kind::UInt) {
        std::string v64 = extendToI64(v, at);
        out_ << "  " << tmp << " = call ptr @hphl_str_from_uint(i64 " << v64 << ")\n";
      } else {
        std::string v64 = extendToI64(v, at);
        out_ << "  " << tmp << " = call ptr @hphl_str_from_int(i64 " << v64 << ")\n";
      }
      return tmp;
    }
    case HirCallKind::AddrOf: {
      // FFI v2: addr_of(x) — endereço do lvalue como `ptr` (void*)
      // Para struct local, o endereco do BLOCO (ver a nota de `structBlock`).
      return genLValueAddress(c->args[0].get(), true);
    }
    case HirCallKind::AddrOfFunc: {
      // `&fn` — rótulo do código, cru. O símbolo `@_hphl_fn_N` é o que a
      // FFI (glfwSetScrollCallback, etc.) chama; sem box {code,env} e sem
      // env como 1o arg, o ABI e' o da C.
      return fnLabel(c->addrOfTarget);
    }
    case HirCallKind::ListNew: {
      std::string cap = genHirExpr(c->args[0].get());
      std::string cap64 = extendToI64(cap, c->args[0]->type);
      long long elemSz = c->type.elem ? sem_.listElemSizeOf(*c->type.elem) : 8;
      long long scan = c->type.elem ? (sem_.listScanOf(*c->type.elem) ? 1 : 0) : 1;
      std::string h = newTemp();
      out_ << "  " << h << " = call noalias ptr @hphl_list_with_cap_elem(i64 " << cap64
           << ", i64 " << elemSz << ", i64 " << scan << ")\n";
      return h;
    }
    case HirCallKind::MapLen: {
      std::string m = genHirExpr(c->args[0].get());
      std::string h = newTemp();
      out_ << "  " << h << " = call i64 @hphl_map_len(" << llvmCallOperand(m, llvmType(c->args[0]->type)) << ")\n";
      return h;
    }
    case HirCallKind::ListAdd: {
      if (c->args[1]->kind == HirExprKind::Var) {
        const HirVar* sv = static_cast<const HirVar*>(c->args[1].get());
        if (isRefPointerType(sv->type)) {
          escapeLocal(sv->name);
        }
      }
      // v2 RT-V2-004: fast-path inline de list<T>.Add(v)
      Type et = *c->args[0]->type.elem;
      std::string list = genHirExpr(c->args[0].get());
      std::string v = genHirExpr(c->args[1].get());
      emitListAddInline(list, et, v, actualTypeOf(c->args[1].get()));
      return "";
    }
    case HirCallKind::ListPop: {
      Type et = *c->args[0]->type.elem;
      std::string list = genHirExpr(c->args[0].get());
      if (sem_.isContiguousStruct(et)) {
        std::string sp = newTemp();
        out_ << "  " << sp << " = call noalias ptr @hphl_list_pop_struct("
             << llvmCallOperand(list, "ptr") << ")\n";
        return sp;
      }
      std::string ety = llvmType(et);
      if (!isAggregateLlvmType(ety)) {
        // Fast-path inline de list<T>.Pop() (espelha emitListAddInline):
        // zero chamada C no caso comum, sem switch em elemSize.
        emitNullCheck(list, "list.Pop");
        std::string cnt = newTemp();
        out_ << "  " << cnt << " = load i64, ptr " << llvmInstrOperand(list, "ptr")
             << ", align 8, !tbaa !24\n";
        std::string isEmpty = newTemp();
        out_ << "  " << isEmpty << " = icmp sle i64 " << cnt << ", 0\n";
        std::string oobL = newLabel("list.pop.oob");
        std::string okL = newLabel("list.pop.ok");
        out_ << "  br i1 " << isEmpty << ", label %" << oobL << ", label %" << okL << ", !prof !1\n";
        out_ << oobL << ":\n";
        out_ << "  call void @hphl_list_check(i64 -1, ptr " << llvmInstrOperand(list, "ptr") << ")\n";
        out_ << "  unreachable\n";
        out_ << okL << ":\n";
        std::string newCnt = newTemp();
        out_ << "  " << newCnt << " = sub nsw i64 " << cnt << ", 1\n";
        out_ << "  store i64 " << newCnt << ", ptr " << llvmInstrOperand(list, "ptr")
             << ", align 8, !tbaa !24\n";
        std::string itemsPtr = newTemp();
        out_ << "  " << itemsPtr << " = getelementptr inbounds i8, ptr "
             << llvmInstrOperand(list, "ptr") << ", i64 16\n";
        std::string items = newTemp();
        out_ << "  " << items << " = load ptr, ptr " << itemsPtr << ", align 8, !tbaa !24\n";
        long long stride = sem_.listElemSizeOf(et);
        if (stride <= 0) stride = 8;
        std::string off = newTemp();
        out_ << "  " << off << " = mul nsw i64 " << newCnt << ", " << stride << "\n";
        std::string slot = newTemp();
        out_ << "  " << slot << " = getelementptr inbounds i8, ptr " << items << ", i64 " << off << "\n";
        std::string loadTy = isStructType(et) ? std::string("ptr") : llvmCFieldType(et);
        int loadAlign = isStructType(et) ? 8 : typeAlignC(et);
        if (loadAlign < 1) loadAlign = 1;
        std::string val = newTemp();
        out_ << "  " << val << " = load " << loadTy << ", ptr " << slot
             << ", align " << loadAlign << tbaaSuffixFor(loadTy) << "\n";
        if (loadTy == ety) return val;
        if (isFloatType(et)) {
          std::string conv = newTemp();
          std::string op = (loadTy == "float" && ety == "double") ? "fpext" : "fptrunc";
          out_ << "  " << conv << " = " << op << " " << loadTy << " " << val << " to " << ety << "\n";
          return conv;
        }
        if (et.kind == Type::Kind::Bool && ety == "i1") {
          std::string b = newTemp();
          out_ << "  " << b << " = icmp ne " << loadTy << " " << val << ", 0\n";
          return b;
        }
        std::string ext = newTemp();
        if (et.kind == Type::Kind::UInt || et.kind == Type::Kind::Char ||
            et.kind == Type::Kind::Bool ||
            (et.kind == Type::Kind::Enum && et.elem && et.elem->kind == Type::Kind::UInt)) {
          out_ << "  " << ext << " = zext " << loadTy << " " << val << " to " << ety << "\n";
        } else {
          out_ << "  " << ext << " = sext " << loadTy << " " << val << " to " << ety << "\n";
        }
        return ext;
      }
      std::string raw = newTemp();
      out_ << "  " << raw << " = call i64 @hphl_list_pop(" << llvmCallOperand(list, "ptr") << ")\n";
      return castPayloadFromI64(raw, et);
    }
    case HirCallKind::MapPut: {
      if (c->args[2]->kind == HirExprKind::Var) {
        const HirVar* sv = static_cast<const HirVar*>(c->args[2].get());
        if (isRefPointerType(sv->type)) {
          escapeLocal(sv->name);
        }
      }
      if (c->args[1]->kind == HirExprKind::Var) {
        const HirVar* kv = static_cast<const HirVar*>(c->args[1].get());
        if (isRefPointerType(kv->type)) {
          escapeLocal(kv->name);
        }
      }
      std::string m = genHirExpr(c->args[0].get());
      Type kt = *c->args[0]->type.elem;
      Type vt = *c->args[0]->type.elem2;
      std::string kraw = genHirExpr(c->args[1].get());
      std::string k = packForCollection(kraw, c->args[1].get(), kt);
      std::string vraw = genHirExpr(c->args[2].get());
      std::string v = packForCollection(vraw, c->args[2].get(), vt);
      out_ << "  call void @hphl_map_put(" << llvmCallOperand(m,"ptr") << ", i64 " << k << ", i64 " << v << ")\n";
      return "";
    }
    case HirCallKind::MapGet: {
      std::string m = genHirExpr(c->args[0].get());
      Type kt = *c->args[0]->type.elem;
      std::string kraw = genHirExpr(c->args[1].get());
      std::string k = packForCollection(kraw, c->args[1].get(), kt);
      std::string tmp = newTemp();
      out_ << "  " << tmp << " = call i64 @hphl_map_get(" << llvmCallOperand(m,"ptr") << ", i64 " << k << ")\n";
      return unpackFromCollection(tmp, c->type);
    }
    case HirCallKind::MapContains: {
      std::string m = genHirExpr(c->args[0].get());
      Type kt = *c->args[0]->type.elem;
      std::string kraw = genHirExpr(c->args[1].get());
      std::string k = packForCollection(kraw, c->args[1].get(), kt);
      std::string tmp = newTemp();
      out_ << "  " << tmp << " = call i64 @hphl_map_contains(" << llvmCallOperand(m,"ptr") << ", i64 " << k << ")\n";
      std::string b = newTemp();
      out_ << "  " << b << " = trunc i64 " << tmp << " to i8\n";
      return b;
    }
    case HirCallKind::MapRemove: {
      std::string m = genHirExpr(c->args[0].get());
      Type kt = *c->args[0]->type.elem;
      std::string kraw = genHirExpr(c->args[1].get());
      std::string k = packForCollection(kraw, c->args[1].get(), kt);
      std::string tmp = newTemp();
      out_ << "  " << tmp << " = call i64 @hphl_map_remove(" << llvmCallOperand(m,"ptr") << ", i64 " << k << ")\n";
      std::string b = newTemp();
      out_ << "  " << b << " = trunc i64 " << tmp << " to i8\n";
      return b;
    }
    case HirCallKind::MapClear: {
      std::string m = genHirExpr(c->args[0].get());
      out_ << "  call void @hphl_map_clear(" << llvmCallOperand(m,"ptr") << ")\n";
      return "";
    }
    case HirCallKind::SetAdd: {
      if (c->args[1]->kind == HirExprKind::Var) {
        const HirVar* ev = static_cast<const HirVar*>(c->args[1].get());
        if (isRefPointerType(ev->type)) escapeLocal(ev->name);
      }
      std::string s = genHirExpr(c->args[0].get());
      Type et = *c->args[0]->type.elem;
      std::string eraw = genHirExpr(c->args[1].get());
      std::string ev = packForCollection(eraw, c->args[1].get(), et);
      std::string tmp = newTemp();
      out_ << "  " << tmp << " = call i64 @hphl_set_add(" << llvmCallOperand(s,"ptr") << ", i64 " << ev << ")\n";
      std::string b = newTemp();
      out_ << "  " << b << " = trunc i64 " << tmp << " to i8\n";
      return b;
    }
    case HirCallKind::SetContains: {
      std::string s = genHirExpr(c->args[0].get());
      Type et = *c->args[0]->type.elem;
      std::string eraw = genHirExpr(c->args[1].get());
      std::string ev = packForCollection(eraw, c->args[1].get(), et);
      std::string tmp = newTemp();
      out_ << "  " << tmp << " = call i64 @hphl_set_contains(" << llvmCallOperand(s,"ptr") << ", i64 " << ev << ")\n";
      std::string b = newTemp();
      out_ << "  " << b << " = trunc i64 " << tmp << " to i8\n";
      return b;
    }
    case HirCallKind::SetRemove: {
      std::string s = genHirExpr(c->args[0].get());
      Type et = *c->args[0]->type.elem;
      std::string eraw = genHirExpr(c->args[1].get());
      std::string ev = packForCollection(eraw, c->args[1].get(), et);
      std::string tmp = newTemp();
      out_ << "  " << tmp << " = call i64 @hphl_set_remove(" << llvmCallOperand(s,"ptr") << ", i64 " << ev << ")\n";
      std::string b = newTemp();
      out_ << "  " << b << " = trunc i64 " << tmp << " to i8\n";
      return b;
    }
    case HirCallKind::SetClear: {
      std::string s = genHirExpr(c->args[0].get());
      out_ << "  call void @hphl_set_clear(" << llvmCallOperand(s,"ptr") << ")\n";
      return "";
    }
    case HirCallKind::SetLen: {
      std::string s = genHirExpr(c->args[0].get());
      std::string h = newTemp();
      out_ << "  " << h << " = call i64 @hphl_set_len(" << llvmCallOperand(s, llvmType(c->args[0]->type)) << ")\n";
      return h;
    }
    case HirCallKind::SetKeyAt: {
      std::string s = genHirExpr(c->args[0].get());
      std::string idx = extendToI64(genHirExpr(c->args[1].get()), c->args[1]->type);
      std::string tmp = newTemp();
      out_ << "  " << tmp << " = call i64 @hphl_set_key_at(" << llvmCallOperand(s,"ptr") << ", i64 " << idx << ")\n";
      return unpackFromCollection(tmp, c->type);
    }
    case HirCallKind::Wait: {
      // t.Wait(): espera a conclusão e devolve o payload (task.remove)
      std::string h = genHirExpr(c->args[0].get());
      std::string tmp = newTemp();
      out_ << "  " << tmp << " = call i64 @hphl_wait_task("
           << llvmCallOperand(h, "ptr") << ")\n";
      return castPayloadFromI64(tmp, c->type);
    }
    case HirCallKind::TaskCancel: {
      // t.Cancel(): sinal cooperativo de cancelamento (não preempta)
      std::string h = genHirExpr(c->args[0].get());
      out_ << "  call void @hphl_cancel_task(" << llvmCallOperand(h, "ptr") << ")\n";
      return "";
    }
    case HirCallKind::ChannelSend: {
      // ch.Send(x): payload em 8 bytes (float passa os bits)
      std::string ch = genHirExpr(c->args[0].get());
      std::string v = genHirExpr(c->args[1].get());
      std::string v64;
      const Type& vt = c->args[1]->type;
      if (vt.kind == Type::Kind::Float) {
        v64 = newTemp();
        out_ << "  " << v64 << " = bitcast double " << v << " to i64\n";
      } else if (isPointerType(vt)) {
        v64 = newTemp();
        out_ << "  " << v64 << " = ptrtoint " << llvmType(vt) << " " << v
             << " to i64\n";
      } else {
        v64 = extendToI64(v, vt);
      }
      out_ << "  call void @hphl_channel_send(" << llvmCallOperand(ch, "ptr")
           << ", i64 " << v64 << ")\n";
      return "";
    }
    case HirCallKind::ChannelReceive: {
      // ch.Receive(): bloqueia até haver valor; devolve o payload
      std::string ch = genHirExpr(c->args[0].get());
      std::string tmp = newTemp();
      out_ << "  " << tmp << " = call i64 @hphl_channel_receive("
           << llvmCallOperand(ch, "ptr") << ")\n";
      return castPayloadFromI64(tmp, c->type);
    }
    case HirCallKind::ResultIsOk: {
      std::string obj = genHirExpr(c->args[0].get());
      std::string tag = newTemp();
      out_ << "  " << tag << " = extractvalue { i8, i64 } " << obj << ", 0\n";
      std::string cmp = newTemp();
      out_ << "  " << cmp << " = icmp eq i8 " << tag << ", 0\n";
      std::string res = newTemp();
      out_ << "  " << res << " = zext i1 " << cmp << " to i8\n";
      return res;
    }
    case HirCallKind::ResultIsErr: {
      std::string obj = genHirExpr(c->args[0].get());
      std::string tag = newTemp();
      out_ << "  " << tag << " = extractvalue { i8, i64 } " << obj << ", 0\n";
      std::string cmp = newTemp();
      out_ << "  " << cmp << " = icmp eq i8 " << tag << ", 1\n";
      std::string res = newTemp();
      out_ << "  " << res << " = zext i1 " << cmp << " to i8\n";
      return res;
    }
    case HirCallKind::OptionIsSome: {
      std::string obj = genHirExpr(c->args[0].get());
      std::string tag = emitAdtTagI64(obj, c->args[0]->type);
      std::string cmp = newTemp();
      out_ << "  " << cmp << " = icmp ne i64 " << tag << ", 0\n";
      std::string res = newTemp();
      out_ << "  " << res << " = zext i1 " << cmp << " to i8\n";
      return res;
    }
    case HirCallKind::OptionIsNone: {
      std::string obj = genHirExpr(c->args[0].get());
      std::string tag = emitAdtTagI64(obj, c->args[0]->type);
      std::string cmp = newTemp();
      out_ << "  " << cmp << " = icmp eq i64 " << tag << ", 0\n";
      std::string res = newTemp();
      out_ << "  " << res << " = zext i1 " << cmp << " to i8\n";
      return res;
    }
    case HirCallKind::ResultUnwrap: {
      std::string obj = genHirExpr(c->args[0].get());
      std::string tag = newTemp();
      out_ << "  " << tag << " = extractvalue { i8, i64 } " << obj << ", 0\n";
      std::string cmp = newTemp();
      out_ << "  " << cmp << " = icmp eq i8 " << tag << ", 0\n";
      std::string okL = newLabel("res_unw.ok");
      std::string failL = newLabel("res_unw.fail");
      out_ << "  br i1 " << cmp << ", label %" << okL << ", label %" << failL << "\n";
      out_ << failL << ":\n";
      auto fakeStrLit = std::make_unique<HirStringLit>();
      fakeStrLit->value = "unwrap called on Err";
      fakeStrLit->type = Type::makeString();
      std::string msgPtr = genHirStringLit(fakeStrLit.get());
      out_ << "  call void @hphl_panic(ptr " << msgPtr << ")\n";
      out_ << "  unreachable\n";
      out_ << okL << ":\n";
      std::string raw = newTemp();
      out_ << "  " << raw << " = extractvalue { i8, i64 } " << obj << ", 1\n";
      return castPayloadFromI64(raw, c->type);
    }
    case HirCallKind::OptionUnwrap: {
      std::string obj = genHirExpr(c->args[0].get());
      std::string tag = emitAdtTagI64(obj, c->args[0]->type);
      std::string cmp = newTemp();
      out_ << "  " << cmp << " = icmp ne i64 " << tag << ", 0\n";
      std::string okL = newLabel("opt_unw.ok");
      std::string failL = newLabel("opt_unw.fail");
      out_ << "  br i1 " << cmp << ", label %" << okL << ", label %" << failL << "\n";
      out_ << failL << ":\n";
      auto fakeStrLit = std::make_unique<HirStringLit>();
      fakeStrLit->value = "unwrap called on None";
      fakeStrLit->type = Type::makeString();
      std::string msgPtr = genHirStringLit(fakeStrLit.get());
      out_ << "  call void @hphl_panic(ptr " << msgPtr << ")\n";
      out_ << "  unreachable\n";
      out_ << okL << ":\n";
      return emitOptionPayload(obj, c->args[0]->type, c->type);
    }
    case HirCallKind::ResultUnwrapErr: {
      std::string obj = genHirExpr(c->args[0].get());
      std::string tag = newTemp();
      out_ << "  " << tag << " = extractvalue { i8, i64 } " << obj << ", 0\n";
      std::string cmp = newTemp();
      out_ << "  " << cmp << " = icmp eq i8 " << tag << ", 1\n";
      std::string okL = newLabel("res_unw_err.ok");
      std::string failL = newLabel("res_unw_err.fail");
      out_ << "  br i1 " << cmp << ", label %" << okL << ", label %" << failL << "\n";
      out_ << failL << ":\n";
      auto fakeStrLit = std::make_unique<HirStringLit>();
      fakeStrLit->value = "unwrap_err called on Ok";
      fakeStrLit->type = Type::makeString();
      std::string msgPtr = genHirStringLit(fakeStrLit.get());
      out_ << "  call void @hphl_panic(ptr " << msgPtr << ")\n";
      out_ << "  unreachable\n";
      out_ << okL << ":\n";
      std::string raw = newTemp();
      out_ << "  " << raw << " = extractvalue { i8, i64 } " << obj << ", 1\n";
      return castPayloadFromI64(raw, c->type);
    }
    case HirCallKind::ResultUnwrapOr: {
      std::string obj = genHirExpr(c->args[0].get());
      std::string tag = newTemp();
      out_ << "  " << tag << " = extractvalue { i8, i64 } " << obj << ", 0\n";
      std::string cmp = newTemp();
      out_ << "  " << cmp << " = icmp eq i8 " << tag << ", 0\n";
      std::string okL = newLabel("res_unw_or.ok");
      std::string elseL = newLabel("res_unw_or.else");
      std::string endL = newLabel("res_unw_or.end");
      std::string resSlot = emitAllocaSlot(newLabel("__res_unw_or"), c->type);
      std::string ty = llvmType(c->type);
      out_ << "  br i1 " << cmp << ", label %" << okL << ", label %" << elseL << "\n";
      out_ << okL << ":\n";
      std::string raw = newTemp();
      out_ << "  " << raw << " = extractvalue { i8, i64 } " << obj << ", 1\n";
      std::string okVal = castPayloadFromI64(raw, c->type);
      out_ << "  store " << ty << " " << okVal << ", ptr " << resSlot << ", align 8\n";
      out_ << "  br label %" << endL << "\n";
      out_ << elseL << ":\n";
      std::string elseVal = genHirExpr(c->args[1].get());
      std::string converted = convertForStore(elseVal, actualTypeOf(c->args[1].get()), ty);
      out_ << "  store " << ty << " " << converted << ", ptr " << resSlot << ", align 8\n";
      out_ << "  br label %" << endL << "\n";
      out_ << endL << ":\n";
      std::string resVal = newTemp();
      out_ << "  " << resVal << " = load " << ty << ", ptr " << resSlot << ", align 8\n";
      return resVal;
    }
    case HirCallKind::OptionUnwrapOr: {
      std::string obj = genHirExpr(c->args[0].get());
      std::string tag = emitAdtTagI64(obj, c->args[0]->type);
      std::string cmp = newTemp();
      out_ << "  " << cmp << " = icmp ne i64 " << tag << ", 0\n";
      std::string okL = newLabel("opt_unw_or.ok");
      std::string elseL = newLabel("opt_unw_or.else");
      std::string endL = newLabel("opt_unw_or.end");
      std::string resSlot = emitAllocaSlot(newLabel("__opt_unw_or"), c->type);
      std::string ty = llvmType(c->type);
      out_ << "  br i1 " << cmp << ", label %" << okL << ", label %" << elseL << "\n";
      out_ << okL << ":\n";
      std::string okVal = emitOptionPayload(obj, c->args[0]->type, c->type);
      out_ << "  store " << ty << " " << okVal << ", ptr " << resSlot << ", align 8\n";
      out_ << "  br label %" << endL << "\n";
      out_ << elseL << ":\n";
      std::string elseVal = genHirExpr(c->args[1].get());
      std::string converted = convertForStore(elseVal, actualTypeOf(c->args[1].get()), ty);
      out_ << "  store " << ty << " " << converted << ", ptr " << resSlot << ", align 8\n";
      out_ << "  br label %" << endL << "\n";
      out_ << endL << ":\n";
      std::string resVal = newTemp();
      out_ << "  " << resVal << " = load " << ty << ", ptr " << resSlot << ", align 8\n";
      return resVal;
    }
    case HirCallKind::PrimOp: {
      // mutex/semaphore/event/barrier: lock/wait/signal/reset — um argumento
      if (c->args.empty()) return "";
      std::string obj = genHirExpr(c->args[0].get());
      const char* fn = "hphl_mutex_lock";
      switch ((CallExpr::PrimOp)c->primOp) {
        case CallExpr::PrimOp::MutexLock:     fn = "hphl_mutex_lock"; break;
        case CallExpr::PrimOp::MutexUnlock:   fn = "hphl_mutex_unlock"; break;
        case CallExpr::PrimOp::SemaphoreWait: fn = "hphl_semaphore_wait"; break;
        case CallExpr::PrimOp::SemaphoreSignal: fn = "hphl_semaphore_signal"; break;
        case CallExpr::PrimOp::EventWait:     fn = "hphl_event_wait"; break;
        case CallExpr::PrimOp::EventSet:      fn = "hphl_event_set"; break;
        case CallExpr::PrimOp::EventReset:    fn = "hphl_event_reset"; break;
        case CallExpr::PrimOp::BarrierWait:   fn = "hphl_barrier_wait"; break;
        default: break;
      }
      out_ << "  call void @" << fn << "(" << llvmCallOperand(obj, "ptr") << ")\n";
      return "";
    }
    case HirCallKind::Runtime: {
      // M12.0: builtin da std? chamada tipada pela tabela (doubles reais)
      const StdBuiltin* sb = nullptr;
      for (auto& b : stdBuiltinTable())
        if (c->runtimeName == b.symbol &&
            b.params.size() == c->args.size()) {
          sb = &b;
          break;
        }
      if (sb) {
        const std::string sym = sb->symbol ? sb->symbol : "";

        // Inline direto de mem_peek_*/mem_poke_*/mem_copy/mem_copy_off/mem_zero/mem_fill
        // e matematica inteira (abs/min/max) como instrucoes/intrinsics LLVM:
        // elimina milhares de chamadas C opacas em hot loops (culling, shadows, SDF, SSBO)
        // e desbloqueia LICM, GVN, SROA e auto-vetorizacao SSE/AVX!
        auto asRawPtr = [&](const HirExpr* expr, const std::string& val) -> std::string {
          std::string ty = llvmType(actualTypeOf(expr));
          if (ty == "ptr") {
            return (val == "0") ? std::string("null") : val;
          }
          std::string i64v = extendToI64(val, expr->type);
          std::string p = newTemp();
          out_ << "  " << p << " = inttoptr i64 " << i64v << " to ptr\n";
          return p;
        };

        if (sym == "hphl_abs_i64" && c->args.size() == 1) {
          std::string a0 = extendToI64(genHirExpr(c->args[0].get()), c->args[0]->type);
          std::string tmp = newTemp();
          out_ << "  " << tmp << " = call i64 @llvm.abs.i64(i64 " << a0 << ", i1 false)\n";
          return castPayloadFromI64(tmp, c->type);
        }
        if ((sym == "hphl_min_i64" || sym == "hphl_max_i64") && c->args.size() == 2) {
          std::string a0 = extendToI64(genHirExpr(c->args[0].get()), c->args[0]->type);
          std::string a1 = extendToI64(genHirExpr(c->args[1].get()), c->args[1]->type);
          std::string tmp = newTemp();
          const char* intr = (sym == "hphl_min_i64") ? "llvm.smin.i64" : "llvm.smax.i64";
          out_ << "  " << tmp << " = call i64 @" << intr << "(i64 " << a0 << ", i64 " << a1 << ")\n";
          return castPayloadFromI64(tmp, c->type);
        }
        if ((sym == "hphl_mem_peek_u8" || sym == "hphl_mem_peek_i32" ||
             sym == "hphl_mem_peek_u32" || sym == "hphl_mem_peek_i64" ||
             sym == "hphl_mem_peek_f32" || sym == "hphl_mem_peek_f64" ||
             sym == "hphl_mem_peek_ptr") && c->args.size() == 2) {
          std::string pv = genHirExpr(c->args[0].get());
          std::string p = asRawPtr(c->args[0].get(), pv);
          std::string off = extendToI64(genHirExpr(c->args[1].get()), c->args[1]->type);
          std::string chkL = newLabel("mp.chk");
          std::string rdL = newLabel("mp.rd");
          std::string endL = newLabel("mp.end");
          out_ << "  br label %" << chkL << "\n";
          out_ << chkL << ":\n";
          std::string ok = newTemp();
          out_ << "  " << ok << " = icmp ne ptr " << p << ", null\n";
          out_ << "  br i1 " << ok << ", label %" << rdL << ", label %" << endL << ", !prof !0\n";
          out_ << rdL << ":\n";
          std::string addr = newTemp();
          out_ << "  " << addr << " = getelementptr i8, ptr " << p << ", i64 " << off << "\n";
          std::string loadedVal;
          std::string phiTy = "i64";
          std::string zeroVal = "0";
          if (sym == "hphl_mem_peek_u8") {
            std::string raw = newTemp();
            out_ << "  " << raw << " = load i8, ptr " << addr << ", align 1\n";
            loadedVal = newTemp();
            out_ << "  " << loadedVal << " = zext i8 " << raw << " to i64\n";
          } else if (sym == "hphl_mem_peek_i32") {
            std::string raw = newTemp();
            out_ << "  " << raw << " = load i32, ptr " << addr << ", align 1\n";
            loadedVal = newTemp();
            out_ << "  " << loadedVal << " = sext i32 " << raw << " to i64\n";
          } else if (sym == "hphl_mem_peek_u32") {
            std::string raw = newTemp();
            out_ << "  " << raw << " = load i32, ptr " << addr << ", align 1\n";
            loadedVal = newTemp();
            out_ << "  " << loadedVal << " = zext i32 " << raw << " to i64\n";
          } else if (sym == "hphl_mem_peek_i64") {
            loadedVal = newTemp();
            out_ << "  " << loadedVal << " = load i64, ptr " << addr << ", align 1\n";
          } else if (sym == "hphl_mem_peek_f32") {
            phiTy = "double";
            zeroVal = "0.0";
            std::string raw = newTemp();
            out_ << "  " << raw << " = load float, ptr " << addr << ", align 1\n";
            loadedVal = newTemp();
            out_ << "  " << loadedVal << " = fpext float " << raw << " to double\n";
          } else if (sym == "hphl_mem_peek_f64") {
            phiTy = "double";
            zeroVal = "0.0";
            loadedVal = newTemp();
            out_ << "  " << loadedVal << " = load double, ptr " << addr << ", align 1\n";
          } else { // hphl_mem_peek_ptr
            phiTy = "ptr";
            zeroVal = "null";
            loadedVal = newTemp();
            out_ << "  " << loadedVal << " = load ptr, ptr " << addr << ", align 1\n";
          }
          out_ << "  br label %" << endL << "\n";
          out_ << endL << ":\n";
          std::string res = newTemp();
          out_ << "  " << res << " = phi " << phiTy << " [ " << zeroVal << ", %" << chkL
               << " ], [ " << loadedVal << ", %" << rdL << " ]\n";
          if (phiTy == "double") return res;
          if (phiTy == "ptr") {
            if (llvmType(c->type) == "ptr") return res;
            std::string iv = newTemp();
            out_ << "  " << iv << " = ptrtoint ptr " << res << " to i64\n";
            return castPayloadFromI64(iv, c->type);
          }
          return castPayloadFromI64(res, c->type);
        }
        if ((sym == "hphl_mem_poke_u8" || sym == "hphl_mem_poke_i32" ||
             sym == "hphl_mem_poke_u32" || sym == "hphl_mem_poke_i64" ||
             sym == "hphl_mem_poke_f32" || sym == "hphl_mem_poke_f64" ||
             sym == "hphl_mem_poke_ptr") && c->args.size() == 3) {
          std::string pv = genHirExpr(c->args[0].get());
          std::string p = asRawPtr(c->args[0].get(), pv);
          std::string off = extendToI64(genHirExpr(c->args[1].get()), c->args[1]->type);
          std::string valRaw = genHirExpr(c->args[2].get());
          std::string storeTy;
          std::string storeVal;
          if (sym == "hphl_mem_poke_u8") {
            storeTy = "i8";
            std::string v64 = extendToI64(valRaw, c->args[2]->type);
            storeVal = newTemp();
            out_ << "  " << storeVal << " = trunc i64 " << v64 << " to i8\n";
          } else if (sym == "hphl_mem_poke_i32" || sym == "hphl_mem_poke_u32") {
            storeTy = "i32";
            std::string v64 = extendToI64(valRaw, c->args[2]->type);
            storeVal = newTemp();
            out_ << "  " << storeVal << " = trunc i64 " << v64 << " to i32\n";
          } else if (sym == "hphl_mem_poke_i64") {
            storeTy = "i64";
            storeVal = extendToI64(valRaw, c->args[2]->type);
          } else if (sym == "hphl_mem_poke_f32") {
            storeTy = "float";
            std::string dv = convertForStore(valRaw, actualTypeOf(c->args[2].get()), "double");
            storeVal = newTemp();
            out_ << "  " << storeVal << " = fptrunc double " << dv << " to float\n";
          } else if (sym == "hphl_mem_poke_f64") {
            storeTy = "double";
            storeVal = convertForStore(valRaw, actualTypeOf(c->args[2].get()), "double");
          } else { // hphl_mem_poke_ptr
            storeTy = "ptr";
            storeVal = asRawPtr(c->args[2].get(), valRaw);
          }
          std::string ok = newTemp();
          std::string wrL = newLabel("mp.wr");
          std::string endL = newLabel("mp.end");
          out_ << "  " << ok << " = icmp ne ptr " << p << ", null\n";
          out_ << "  br i1 " << ok << ", label %" << wrL << ", label %" << endL << ", !prof !0\n";
          out_ << wrL << ":\n";
          std::string addr = newTemp();
          out_ << "  " << addr << " = getelementptr i8, ptr " << p << ", i64 " << off << "\n";
          out_ << "  store " << storeTy << " " << storeVal << ", ptr " << addr << ", align 1\n";
          out_ << "  br label %" << endL << "\n";
          out_ << endL << ":\n";
          return "";
        }
        if (sym == "hphl_mem_copy" && c->args.size() == 3) {
          std::string dst = asRawPtr(c->args[0].get(), genHirExpr(c->args[0].get()));
          std::string src = asRawPtr(c->args[1].get(), genHirExpr(c->args[1].get()));
          std::string n = extendToI64(genHirExpr(c->args[2].get()), c->args[2]->type);
          std::string ok1 = newTemp();
          std::string ok2 = newTemp();
          std::string ok3 = newTemp();
          std::string ok12 = newTemp();
          std::string okAll = newTemp();
          std::string doL = newLabel("mc.do");
          std::string endL = newLabel("mc.end");
          out_ << "  " << ok1 << " = icmp ne ptr " << dst << ", null\n";
          out_ << "  " << ok2 << " = icmp ne ptr " << src << ", null\n";
          out_ << "  " << ok3 << " = icmp sgt i64 " << n << ", 0\n";
          out_ << "  " << ok12 << " = and i1 " << ok1 << ", " << ok2 << "\n";
          out_ << "  " << okAll << " = and i1 " << ok12 << ", " << ok3 << "\n";
          out_ << "  br i1 " << okAll << ", label %" << doL << ", label %" << endL << ", !prof !0\n";
          out_ << doL << ":\n";
          out_ << "  call void @llvm.memcpy.p0.p0.i64(ptr align 1 " << dst
               << ", ptr align 1 " << src << ", i64 " << n << ", i1 false)\n";
          out_ << "  br label %" << endL << "\n";
          out_ << endL << ":\n";
          return "";
        }
        if (sym == "hphl_mem_copy_off" && c->args.size() == 5) {
          std::string dst = asRawPtr(c->args[0].get(), genHirExpr(c->args[0].get()));
          std::string dOff = extendToI64(genHirExpr(c->args[1].get()), c->args[1]->type);
          std::string src = asRawPtr(c->args[2].get(), genHirExpr(c->args[2].get()));
          std::string sOff = extendToI64(genHirExpr(c->args[3].get()), c->args[3]->type);
          std::string n = extendToI64(genHirExpr(c->args[4].get()), c->args[4]->type);
          std::string ok1 = newTemp();
          std::string ok2 = newTemp();
          std::string ok3 = newTemp();
          std::string ok4 = newTemp();
          std::string ok5 = newTemp();
          std::string a1 = newTemp();
          std::string a2 = newTemp();
          std::string a3 = newTemp();
          std::string okAll = newTemp();
          std::string doL = newLabel("mco.do");
          std::string endL = newLabel("mco.end");
          out_ << "  " << ok1 << " = icmp ne ptr " << dst << ", null\n";
          out_ << "  " << ok2 << " = icmp ne ptr " << src << ", null\n";
          out_ << "  " << ok3 << " = icmp sgt i64 " << n << ", 0\n";
          out_ << "  " << ok4 << " = icmp sge i64 " << dOff << ", 0\n";
          out_ << "  " << ok5 << " = icmp sge i64 " << sOff << ", 0\n";
          out_ << "  " << a1 << " = and i1 " << ok1 << ", " << ok2 << "\n";
          out_ << "  " << a2 << " = and i1 " << ok3 << ", " << ok4 << "\n";
          out_ << "  " << a3 << " = and i1 " << a1 << ", " << a2 << "\n";
          out_ << "  " << okAll << " = and i1 " << a3 << ", " << ok5 << "\n";
          out_ << "  br i1 " << okAll << ", label %" << doL << ", label %" << endL << ", !prof !0\n";
          out_ << doL << ":\n";
          std::string dp = newTemp();
          std::string sp = newTemp();
          out_ << "  " << dp << " = getelementptr i8, ptr " << dst << ", i64 " << dOff << "\n";
          out_ << "  " << sp << " = getelementptr i8, ptr " << src << ", i64 " << sOff << "\n";
          out_ << "  call void @llvm.memcpy.p0.p0.i64(ptr align 1 " << dp
               << ", ptr align 1 " << sp << ", i64 " << n << ", i1 false)\n";
          out_ << "  br label %" << endL << "\n";
          out_ << endL << ":\n";
          return "";
        }
        if (sym == "hphl_mem_zero" && c->args.size() == 2) {
          std::string dst = asRawPtr(c->args[0].get(), genHirExpr(c->args[0].get()));
          std::string n = extendToI64(genHirExpr(c->args[1].get()), c->args[1]->type);
          std::string ok1 = newTemp();
          std::string ok2 = newTemp();
          std::string okAll = newTemp();
          std::string doL = newLabel("mz.do");
          std::string endL = newLabel("mz.end");
          out_ << "  " << ok1 << " = icmp ne ptr " << dst << ", null\n";
          out_ << "  " << ok2 << " = icmp sgt i64 " << n << ", 0\n";
          out_ << "  " << okAll << " = and i1 " << ok1 << ", " << ok2 << "\n";
          out_ << "  br i1 " << okAll << ", label %" << doL << ", label %" << endL << ", !prof !0\n";
          out_ << doL << ":\n";
          out_ << "  call void @llvm.memset.p0.i64(ptr align 1 " << dst
               << ", i8 0, i64 " << n << ", i1 false)\n";
          out_ << "  br label %" << endL << "\n";
          out_ << endL << ":\n";
          return "";
        }
        if (sym == "hphl_mem_fill" && c->args.size() == 3) {
          std::string dst = asRawPtr(c->args[0].get(), genHirExpr(c->args[0].get()));
          std::string bv = extendToI64(genHirExpr(c->args[1].get()), c->args[1]->type);
          std::string n = extendToI64(genHirExpr(c->args[2].get()), c->args[2]->type);
          std::string b8 = newTemp();
          out_ << "  " << b8 << " = trunc i64 " << bv << " to i8\n";
          std::string ok1 = newTemp();
          std::string ok2 = newTemp();
          std::string okAll = newTemp();
          std::string doL = newLabel("mf.do");
          std::string endL = newLabel("mf.end");
          out_ << "  " << ok1 << " = icmp ne ptr " << dst << ", null\n";
          out_ << "  " << ok2 << " = icmp sgt i64 " << n << ", 0\n";
          out_ << "  " << okAll << " = and i1 " << ok1 << ", " << ok2 << "\n";
          out_ << "  br i1 " << okAll << ", label %" << doL << ", label %" << endL << ", !prof !0\n";
          out_ << doL << ":\n";
          out_ << "  call void @llvm.memset.p0.i64(ptr align 1 " << dst
               << ", i8 " << b8 << ", i64 " << n << ", i1 false)\n";
          out_ << "  br label %" << endL << "\n";
          out_ << endL << ":\n";
          return "";
        }

        std::string args;
        for (size_t i = 0; i < c->args.size(); i++) {
          std::string v = genHirExpr(c->args[i].get());
          if (!args.empty()) args += ", ";
          switch (sb->params[i]) {
            case SBType::Float: {
              std::string dv =
                  convertForStore(v, actualTypeOf(c->args[i].get()), "double");
              args += "double " + dv;
              break;
            }
            case SBType::Str:
            case SBType::List:
              args += "ptr " + v;
              break;
            default:
              args += "i64 " + extendToI64(v, c->args[i]->type);
              break;
          }
        }
        if (sb->ret == SBType::Float) {
          std::string callee = sym;
          if (sym == "hphl_cos") callee = "llvm.cos.f64";
          else if (sym == "hphl_sin") callee = "llvm.sin.f64";
          else if (sym == "hphl_sqrt") callee = "llvm.sqrt.f64";
          else if (sym == "hphl_pow") callee = "llvm.pow.f64";
          else if (sym == "hphl_exp") callee = "llvm.exp.f64";
          else if (sym == "hphl_log") callee = "llvm.log.f64";
          else if (sym == "hphl_log2") callee = "llvm.log2.f64";
          else if (sym == "hphl_exp2") callee = "llvm.exp2.f64";
          else if (sym == "hphl_floor") callee = "llvm.floor.f64";
          else if (sym == "hphl_ceil") callee = "llvm.ceil.f64";
          else if (sym == "hphl_trunc") callee = "llvm.trunc.f64";
          else if (sym == "hphl_round") callee = "llvm.round.f64";
          else if (sym == "hphl_abs_f64") callee = "llvm.fabs.f64";
          else if (sym == "fmin") callee = "llvm.minnum.f64";
          else if (sym == "fmax") callee = "llvm.maxnum.f64";

          std::string tmp = newTemp();
          out_ << "  " << tmp << " = call double @" << callee << " ("
               << args << ")\n";
          return tmp;
        }
        if (sb->ret == SBType::Str || sb->ret == SBType::List) {
          std::string tmp = newTemp();
          out_ << "  " << tmp << " = call ptr @" << sb->symbol << " ("
               << args << ")\n";
          return tmp;
        }
        std::string tmp = newTemp();
        out_ << "  " << tmp << " = call i64 @" << sb->symbol << " (" << args
             << ")\n";
        return castPayloadFromI64(tmp, c->type);
      }
      // chamadas de runtime do lowering (list_len, list_data, match_fail, ...):
      // argumentos em 8 bytes; retorno conforme o nome conhecido
      std::string args;
      for (auto& a : c->args) {
        std::string v = genHirExpr(a.get());
        if (!args.empty()) args += ", ";
        if (isPointerType(a->type)) {
          std::string p = newTemp();
          out_ << "  " << p << " = bitcast " << llvmType(a->type) << " " << v
               << " to ptr\n";
          args += "ptr " + p;
        } else {
          args += "i64 " + extendToI64(v, a->type);
        }
      }
      const std::string& name = c->runtimeName;
      if (name == "hphl_match_fail") {
        out_ << "  call void @" << name << "()\n";
        return "";
      }
      if (name == "hphl_list_data" || name == "hphl_list_slice") {
        std::string tmp = newTemp();
        out_ << "  " << tmp << " = call ptr @" << name << "(" << args << ")\n";
        return tmp;
      }
      std::string tmp = newTemp();
      out_ << "  " << tmp << " = call i64 @" << name << "(" << args << ")\n";
      return castPayloadFromI64(tmp, c->type);
    }
    case HirCallKind::Async: {
      // F(...) async: env com os parâmetros (por valor) + tarefa sintética
      // wrapper que lê o env, chama F e grava o payload em res
      spawnedAny_ = true;
      std::string env;
      if (!c->args.empty()) {
        // Avalia argumentos antes da alocação GC do env (GC-safe)
        std::vector<std::string> argVals;
        argVals.reserve(c->args.size());
        for (size_t i = 0; i < c->args.size(); i++) {
          std::string v = genHirExpr(c->args[i].get());
          if (isStructType(c->args[i]->type)) {
            v = genStructCopy(c->args[i]->type, v);
          }
          argVals.push_back(v);
        }
        env = newTemp();
        out_ << "  " << env << " = call noalias ptr @hphl_gc_alloc_array(i64 "
             << (c->args.size() * 8) << ")\n";
        for (size_t i = 0; i < c->args.size(); i++) {
          const std::string& v = argVals[i];
          std::string slot = newTemp();
          out_ << "  " << slot << " = getelementptr inbounds i8, ptr " << env
               << ", i64 " << (i * 8) << "\n";
          if (isPointerType(c->args[i]->type)) {
            std::string sp = newTemp();
            out_ << "  " << sp << " = bitcast ptr " << slot << " to ptr\n";
            std::string p = newTemp();
            out_ << "  " << p << " = bitcast " << llvmType(c->args[i]->type)
                 << " " << v << " to ptr\n";
            out_ << "  store ptr " << p << ", ptr " << sp << ", align 8\n";
          } else {
            std::string s64 = newTemp();
            out_ << "  " << s64 << " = bitcast ptr " << slot << " to i64*\n";
            std::string v64 = extendToI64(v, c->args[i]->type);
            out_ << "  store i64 " << v64 << ", i64* " << s64 << ", align 8\n";
          }
        }
      } else {
        env = "null";
      }
      std::string wrapper = makeTaskLabel();
      // corpo do wrapper adiado: precisa do resolved + params (tipo do retorno)
      asyncWrappers_.push_back({wrapper, c->resolved});
      std::string h = newTemp();
      out_ << "  " << h << " = call ptr @hphl_spawn_task_ex(void (ptr, ptr)* "
           << wrapper << ", ptr " << env << ")\n";
      return h;
    }
    case HirCallKind::EnumCtor: {
      // v2 MEM-003: enum rico unboxed `{ i64, [K x i64] }` (0 alocacoes heap)
      // Fallback GC-rastreado (hphl_gc_alloc_array) para recursivos ou K > 4.
      long long ctorTag = 0;
      {
        auto it = sem_.enums().find(c->enumCanon);
        if (it != sem_.enums().end() && c->index >= 0 &&
            c->index < (int)it->second->entries.size())
          ctorTag = it->second->entries[c->index].value;
      }
      // Avalia argumentos primeiro (GC-safe no fallback e limpo no unboxed)
      std::vector<std::string> payload64;
      payload64.reserve(c->args.size());
      for (size_t i = 0; i < c->args.size(); i++) {
        std::string val = toI8Store(genHirExpr(c->args[i].get()), c->args[i].get(), c->args[i]->type);
        if (isStructType(c->args[i]->type)) val = genStructCopy(c->args[i]->type, val);
        payload64.push_back(extendToI64(val, c->args[i]->type));
      }
      int ar = inlineRichEnumArity(c->enumCanon);
      if (ar > 0) {
        std::string ety = "{ i64, [" + std::to_string(ar) + " x i64] }";
        std::string cur = newTemp();
        out_ << "  " << cur << " = insertvalue " << ety << " zeroinitializer, i64 " << ctorTag << ", 0\n";
        for (size_t i = 0; i < payload64.size(); i++) {
          std::string next = newTemp();
          out_ << "  " << next << " = insertvalue " << ety << " " << cur
               << ", i64 " << payload64[i] << ", 1, " << i << "\n";
          cur = next;
        }
        return cur;
      }
      std::string h = newTemp();
      out_ << "  " << h << " = call noalias ptr @hphl_gc_alloc_array(i64 "
           << (8 + 8 * (long long)c->args.size()) << ")\n";
      out_ << "  store i64 " << ctorTag << ", ptr " << h << ", align 8\n";
      for (size_t i = 0; i < payload64.size(); i++) {
        long long offset = 8LL * (i + 1);
        std::string p8 = newTemp();
        out_ << "  " << p8 << " = getelementptr inbounds i8, ptr " << h << ", i64 " << offset << "\n";
        out_ << "  store i64 " << payload64[i] << ", ptr " << p8 << ", align 8\n";
      }
      return h;
    }
    case HirCallKind::Normal:
    case HirCallKind::ModuleCall: {
      std::string fname = fnLabel(c->resolved);
      // métodos de instância: o receiver (this) é args[0] e vira o PRIMEIRO
      // argumento da chamada (parâmetro %.this na função)
      bool isMethod = c->resolved && c->resolved->isMethod && !c->resolved->isStatic;
      std::string args;
      size_t start = 0;
      std::string thisVal; // M10: receiver para dispatch virtual
      Type thisTyV = Type::makeVoid();
      if (isMethod) {
        std::string thisArg = genHirExpr(c->args[0].get());
        thisVal = thisArg;
        thisTyV = c->args[0]->type;
        // Receptor nulo: o método escreveria em this e causaria
        // ACCESS VIOLATION. Panic descritivo em vez disso.
        emitNullCheck(thisArg, "this." + (c->resolved ? c->resolved->name : std::string("metodo")));
        args += llvmCallOperand(thisArg, llvmType(c->args[0]->type));
        start = 1;
      }
      for (size_t i = start; i < c->args.size(); i++) {
        size_t p = isMethod ? i - 1 : i;
        bool isParamIn = c->resolved && p < c->resolved->params.size() &&
                         c->resolved->params[p] && c->resolved->params[p]->byIn;
        bool isParamStructIn = isParamIn && c->resolved && p < c->resolved->params.size() &&
                               isStructType(c->resolved->params[p]->type);
        bool argIsRef = c->resolved && p < c->resolved->params.size() &&
                        c->resolved->params[p] &&
                        c->resolved->params[p]->isByRef() &&
                        !isParamStructIn;
        std::string arg;
        if (isParamStructIn) {
          arg = genHirExpr(c->args[i].get());
        } else if (argIsRef) {
          if (isParamIn &&
              c->args[i]->kind != HirExprKind::Var &&
              c->args[i]->kind != HirExprKind::Member &&
              c->args[i]->kind != HirExprKind::Index) {
            std::string val = genHirExpr(c->args[i].get());
            std::string tmpSlot = emitAllocaSlot(newLabel("in_arg"), c->args[i]->type);
            out_ << "  store " << llvmType(c->args[i]->type) << " " << val
                 << ", ptr " << tmpSlot << ", align 8\n";
            arg = tmpSlot;
          } else {
            arg = genLValueAddress(c->args[i].get());
          }
        } else {
          arg = genHirExpr(c->args[i].get());
          if (c->resolved && p < c->resolved->params.size()) {
            // Coercao do bool para o tipo do parametro: uma comparacao (i1)
            // passada para um parametro bool (i8) quebra o LLVM. Ver
            // `coerceBoolArg`.
            arg = this->coerceBoolArg(arg, c->args[i].get(),
                                      c->resolved->params[p]->type);
            // struct por valor: cópia independente na callee se não for bloco fresco
            if (isStructType(c->resolved->params[p]->type) &&
                !isFreshAlloc(c->args[i].get())) {
              if (c->resolved->isExtern) {
                int sz = structSize(c->resolved->params[p]->type);
                if (sz > 8 || (sz != 1 && sz != 2 && sz != 4 && sz != 8)) {
                  arg = genStructStackCopy(c->resolved->params[p]->type, arg);
                }
              } else {
                arg = genStructStackCopy(c->resolved->params[p]->type, arg);
              }
            }
            // FFI v2 fix: arg int p/ param float — converte p/ o tipo do param.
            // M32: tambem quando os DOIS sao float mas com largura diferente
            // (`1.5` e double, param `float` e float32). Sem isto o call saia
            // com `float %t` onde %t era double: "'%t94' defined with type
            // 'double' but expected 'float'". O x64 converte com
            // cvtss2sd/cvtsd2ss no caminho do call, entao de novo so o llvm
            // quebrava.
            if (c->resolved->params[p]->type.kind == Type::Kind::Float &&
                (c->args[i]->type.kind != Type::Kind::Float ||
                 llvmType(c->args[i]->type) != llvmType(c->resolved->params[p]->type)))
              arg = convertForStore(arg, c->args[i]->type,
                                    llvmType(c->resolved->params[p]->type));
          } else {
            // Varargs argument
            if (exprProducesI1(c->args[i].get())) {
              std::string ext = newTemp();
              out_ << "  " << ext << " = zext i1 " << arg << " to i32\n";
              arg = ext;
            } else if (llvmType(c->args[i]->type) == "float") {
              std::string ext = newTemp();
              out_ << "  " << ext << " = fpext float " << arg << " to double\n";
              arg = ext;
            } else if (c->args[i]->type.kind == Type::Kind::Int || c->args[i]->type.kind == Type::Kind::UInt) {
              std::string curTy = llvmType(c->args[i]->type);
              if (curTy == "i8" || curTy == "i16") {
                std::string ext = newTemp();
                bool sign = (c->args[i]->type.kind == Type::Kind::Int);
                out_ << "  " << ext << " = " << (sign ? "sext" : "zext") << " "
                     << curTy << " " << arg << " to i32\n";
                arg = ext;
              }
            }
          }
        }
        if (!args.empty()) args += ", ";
        // use the parameter type from the function signature for type matching
        // (params de função não incluem o receiver → ajuste de índice)
        std::string argType;
        if (c->resolved && p < c->resolved->params.size()) {
          if (c->resolved->isExtern) {
            argType = llvmFfiType(c->resolved->params[p]->type);
          } else {
            argType = llvmType(c->resolved->params[p]->type);
          }
        } else {
          // Varargs argument
          if (c->args[i]->type.kind == Type::Kind::Float) {
            argType = "double";
          } else if (c->args[i]->type.kind == Type::Kind::Bool) {
            argType = "i32";
          } else if (c->args[i]->type.kind == Type::Kind::Int || c->args[i]->type.kind == Type::Kind::UInt) {
            int sz = typeSizeC(c->args[i]->type);
            if (sz <= 4) argType = "i32";
            else argType = "i64";
          } else {
            argType = llvmFfiType(c->args[i]->type);
          }
        }
        std::string wantTy = argIsRef ? ptrTo(argType) : argType;
        bool isStructArg = isStructType(c->args[i]->type) ||
                           (c->resolved && p < c->resolved->params.size() &&
                            isStructType(c->resolved->params[p]->type));
        if (c->resolved && c->resolved->isExtern && !argIsRef && isStructArg &&
            (wantTy == "i8" || wantTy == "i16" || wantTy == "i32" || wantTy == "i64")) {
          std::string loaded = newTemp();
          out_ << "  " << loaded << " = load " << wantTy << ", ptr " << arg << ", align 1\n";
          arg = loaded;
        } else if (c->resolved && c->resolved->isExtern && !argIsRef && p < c->resolved->params.size()) {
          arg = convertForStore(arg, c->args[i]->type, wantTy);
        } else if (wantTy == "{ ptr, i64 }" && !argIsRef && c->args[i]->type.kind != Type::Kind::Span) {
          arg = convertForStore(arg, c->args[i]->type, wantTy);
        } else if (wantTy == "ptr" && !argIsRef &&
                   c->args[i]->type.kind != Type::Kind::Ptr &&
                   runtimeCallReturnsRawPtr(c->args[i].get())) {
          std::string raw = newTemp();
          out_ << "  " << raw << " = " << toRawPtr(arg) << "\n";
          arg = raw;
        }
    // M32: literal/variavel inteira passada para param `ptr`.
    //
    // `P2(111, 222)` com `void P2(ptr a, ptr b)` gerava `call ... (ptr 111,
    // ptr 222)` e o clang recusava com "integer constant must have integer
    // type". O x64 aceita (move o imediato), entao o programa compilava num
    // backend e quebrava no outro — divergencia silenciosa que so aparecia
    // em runtime de compilacao do backend.
    //
    // Um inteiro para `ptr` e um endereco cru (caso de uso: handles e
    // literais de FFI, indices de teste), entao `inttoptr` e a semantica
    // certa. Literal nu vira constante inline; SSA passa por inttoptr com
    // extensao a partir do seu tipo llvm real.
    if (wantTy == "ptr" && !argIsRef && !runtimeCallReturnsRawPtr(c->args[i].get()) &&
        c->args[i]->type.kind == Type::Kind::Int) {
      if (!arg.empty() && arg[0] != '%' && arg[0] != '@') {
        arg = "inttoptr (i64 " + arg + " to ptr)";
      } else {
        std::string srcTy = llvmType(c->args[i]->type);
        std::string i64v = arg;
        if (srcTy != "i64") {
          std::string ext = newTemp();
          bool sign = c->args[i]->type.kind == Type::Kind::Int;
          out_ << "  " << ext << " = " << (sign ? "sext" : "zext") << " "
               << srcTy << " " << arg << " to i64\n";
          i64v = ext;
        }
        std::string raw = newTemp();
        out_ << "  " << raw << " = " << toRawPtr(i64v) << "\n";
        arg = raw;
      }
    }
        args += llvmCallOperand(arg, wantTy);
      }
      if (c->type.kind == Type::Kind::Void) {
        // M10 (v0.44): dispatch virtual — slot com override em alguma derivada
        // A2 (interface como tipo): receiver interface SEMPRE via vtable
        bool recvIface = isInterfaceType(thisTyV);
        bool virt = isMethod && !c->isBaseCall && !c->isDevirtualized &&
                    ((thisTyV.kind == Type::Kind::Class && !isStructType(thisTyV)) || recvIface);
        int vslot = -1;
        if (virt) {
          if (!sharedLib_ && !recvIface && !hasSubclass_.count(canonClassName(thisTyV.name))) {
            virt = false;
          } else {
            vslot = sem_.vslotOf(c->resolved->name, c->resolved->params.size());
            if (vslot < 0 || (!recvIface && !sem_.slotOverridden(vslot))) virt = false;
          }
        }
        if (virt) {
          std::string vt = newTemp();
          out_ << "  " << vt << " = load ptr, ptr " << thisVal << ", align 8\n";
          std::string slotp = newTemp();
          // M10.5c: slot da vtable é PTR (stride do alvo), não i64 — o global
          // é `[N x ptr]`; no wasm32 o elemento tem 4 bytes e o acesso como
          // i64 lia fora dos limites (call_indirect com índice lixo)
          out_ << "  " << slotp << " = getelementptr inbounds ptr, ptr " << vt
               << ", i64 " << vslot << "\n";
          std::string fp = newTemp();
          out_ << "  " << fp << " = load ptr, ptr " << slotp << ", align 8\n";
          out_ << "  call void " << fp << "(" << args << ")\n";
          if (wasmEh_) emitWasmExcGuard();
        } else {
          std::string ccPrefix = "";
          std::string varargsSig = "";
          if (c->resolved && c->resolved->isExtern) {
            ccPrefix = llvmCallingConvPrefix(c->resolved->callConv);
            if (c->resolved->isVarargs) {
              varargsSig = "(";
              for (size_t p = 0; p < c->resolved->params.size(); p++) {
                if (p) varargsSig += ", ";
                varargsSig += llvmFfiType(c->resolved->params[p]->type);
              }
              if (!c->resolved->params.empty()) varargsSig += ", ";
              varargsSig += "...) ";
            }
          }
          out_ << "  call " << ccPrefix << "void " << varargsSig << fname << "(" << args << ")\n";
          if (c->resolved && c->resolved->isNoReturn) {
            out_ << "  unreachable\n";
          } else if (wasmEh_) {
            emitWasmExcGuard();
          }
        }
        return "";
      } else {
        // M10: dispatch virtual também para chamadas com retorno
        // A2 (interface como tipo): receiver interface SEMPRE via vtable
        bool recvIface = isInterfaceType(thisTyV);
        bool virt = isMethod && !c->isBaseCall && !c->isDevirtualized &&
                    ((thisTyV.kind == Type::Kind::Class && !isStructType(thisTyV)) || recvIface);
        int vslot = -1;
        if (virt) {
          if (!sharedLib_ && !recvIface && !hasSubclass_.count(canonClassName(thisTyV.name))) {
            virt = false;
          } else {
            vslot = sem_.vslotOf(c->resolved->name, c->resolved->params.size());
            if (vslot < 0 || (!recvIface && !sem_.slotOverridden(vslot))) virt = false;
          }
        }
        if (!virt && usesInternalStructSret(c->resolved)) {
          int sz = structSize(c->resolved->returnType);
          std::string sretBuf = emitAllocaBytes((size_t)sz);
          std::string sretArgs = "ptr " + sretBuf + (args.empty() ? "" : ", " + args);
          out_ << "  call void " << fname << "(" << sretArgs << ")\n";
          if (wasmEh_) emitWasmExcGuard();
          if (!isStructType(c->type)) {
            return genStructCopy(c->resolved->returnType, sretBuf);
          }
          return sretBuf;
        }
        std::string tmp = newTemp();
        // M10.5: o tipo de RETORNO vem sempre da função resolvida — o tipo
        // da expressão pode divergir (ex.: `p?.V()` tem tipo Option<int>,
        // mas V retorna int); no wasm32 ptr≠i64 e a divergência quebra o
        // backend (chamadas desviadas para stubs "_bitcast_invalid")
        //
        // FFI: extern C devolve o escalar na largura DECLARADA (int = i32
        // em eax); `int` HP-HL e' um slot i64 — chama com a largura C e
        // normaliza depois (sext p/ Int, zext p/ UInt/Bool/Char). Sem isto
        // um VkResult negativo (OUT_OF_DATE = -1000001004) chegava
        // zero-extendido e `res == -1000001004` nunca casava tambem no llvm.
        bool ffiNarrow = false;
        bool ffiSign = false;
        std::string ffiTy;
        bool ffiStructScalar = false;
        int ffiStructSz = 0;
        bool isExternSret = false;
        std::string sretBuf;
        if (c->resolved && c->resolved->isExtern) {
          const Type& rt = c->resolved->returnType;
          if (isStructType(rt)) {
            int sz = structSize(rt);
            if (sz == 1 || sz == 2 || sz == 4 || sz == 8) {
              ffiStructScalar = true;
              ffiStructSz = sz;
              ffiTy = (sz == 1 ? "i8" : (sz == 2 ? "i16" : (sz == 4 ? "i32" : "i64")));
            } else {
              isExternSret = true;
              sretBuf = emitAllocaBytes((size_t)sz);
              args = "ptr " + sretBuf + (args.empty() ? "" : ", " + args);
            }
          } else {
            ffiTy = llvmFfiType(rt);
            if (rt.kind == Type::Kind::Int || rt.kind == Type::Kind::UInt || rt.kind == Type::Kind::Enum) {
              if (ffiTy != "i64") {
                ffiNarrow = true;
                ffiSign = isFfiSigned(rt);
              }
            }
          }
        }
        std::string retTy =
            isExternSret ? "ptr" :
            ffiStructScalar ? ffiTy :
            ffiNarrow ? ffiTy
                      : ((c->resolved &&
                          c->resolved->returnType.kind != Type::Kind::Void)
                             ? (c->resolved->isExtern ? llvmFfiType(c->resolved->returnType) : llvmReturnType(c->resolved->returnType))
                             : llvmReturnType(c->type));
        if (virt) {
          std::string vt = newTemp();
          out_ << "  " << vt << " = load ptr, ptr " << thisVal << ", align 8\n";
          std::string slotp = newTemp();
          // M10.5c: slot PTR (ver nota no dispatch void acima)
          out_ << "  " << slotp << " = getelementptr inbounds ptr, ptr " << vt
               << ", i64 " << vslot << "\n";
          std::string fp = newTemp();
          out_ << "  " << fp << " = load ptr, ptr " << slotp << ", align 8\n";
          out_ << "  " << tmp << " = call " << retTy << " "
               << fp << "(" << args << ")\n";
          if (wasmEh_) emitWasmExcGuard();
        } else {
          std::string ccPrefix = "";
          std::string varargsSig = "";
          if (c->resolved && c->resolved->isExtern) {
            ccPrefix = llvmCallingConvPrefix(c->resolved->callConv);
            if (c->resolved->isVarargs) {
              varargsSig = "(";
              if (isExternSret) {
                varargsSig += "ptr";
                if (!c->resolved->params.empty()) varargsSig += ", ";
              }
              for (size_t p = 0; p < c->resolved->params.size(); p++) {
                if (p) varargsSig += ", ";
                varargsSig += llvmFfiType(c->resolved->params[p]->type);
              }
              if (!c->resolved->params.empty() || isExternSret) varargsSig += ", ";
              varargsSig += "...) ";
            }
          }
          out_ << "  " << tmp << " = call " << ccPrefix << retTy << " " << varargsSig << fname << "(" << args << ")\n";
          if (wasmEh_) emitWasmExcGuard();
        }
        if (isExternSret) {
          return sretBuf;
        }
        if (ffiStructScalar) {
          std::string buf = emitAllocaBytes((size_t)ffiStructSz);
          out_ << "  store " << ffiTy << " " << tmp << ", ptr " << buf << ", align 1\n";
          return buf;
        }
        // FFI: normaliza o retorno C estreito para o slot i64 do HP-HL.
        if (ffiNarrow) {
          std::string ext = newTemp();
          out_ << "  " << ext << " = " << (ffiSign ? "sext" : "zext") << " "
               << ffiTy << " " << tmp << " to i64\n";
          return ext;
        }
        return tmp;
      }
    }
    case HirCallKind::ActorCall: {
      // chamada EXTERNA a método de actor: lock_begin(this), call, lock_end(this)
      std::string thisObj = genHirExpr(c->args[0].get());
      std::string thisTy = llvmType(c->args[0]->type);
      // bitcast class ptr → ptr for lock
      std::string lockH = newTemp();
      out_ << "  " << lockH << " = bitcast " << thisTy << " " << thisObj << " to ptr\n";
      out_ << "  call void @hphl_lock_begin(ptr " << lockH << ")\n";
      // call method (args[0] = this, args[1..] = method args)
      std::string fname = fnLabel(c->resolved);
      bool isMethod = c->resolved && c->resolved->isMethod && !c->resolved->isStatic;
      std::string callArgs;
      size_t start = 0;
      if (isMethod) {
        callArgs += llvmCallOperand(thisObj, llvmType(c->args[0]->type));
        start = 1;
      }
      for (size_t i = start; i < c->args.size(); i++) {
        std::string arg = genHirExpr(c->args[i].get());
        if (exprProducesI1(c->args[i].get())) {
          std::string ext = newTemp();
          out_ << "  " << ext << " = zext i1 " << arg << " to i8\n";
          arg = ext;
        }
        // struct por valor: cópia independente na callee se não for bloco fresco (params não incluem this)
        size_t pp = isMethod ? i - 1 : i;
        if (c->resolved && pp < c->resolved->params.size() &&
            isStructType(c->resolved->params[pp]->type) &&
            !isFreshAlloc(c->args[i].get()))
          arg = genStructStackCopy(c->resolved->params[pp]->type, arg);
        if (!callArgs.empty()) callArgs += ", ";
        callArgs += llvmCallOperand(arg, llvmType(c->args[i]->type));
      }
      if (usesInternalStructSret(c->resolved)) {
        int sz = structSize(c->resolved->returnType);
        std::string sretBuf = emitAllocaBytes((size_t)sz);
        std::string sretArgs = "ptr " + sretBuf + (callArgs.empty() ? "" : ", " + callArgs);
        out_ << "  call void " << fname << "(" << sretArgs << ")\n";
        out_ << "  call void @hphl_lock_end(ptr " << lockH << ")\n";
        if (!isStructType(c->type)) {
          return genStructCopy(c->resolved->returnType, sretBuf);
        }
        return sretBuf;
      }
      std::string retTy = llvmReturnType(c->type);
      std::string callH;
      if (retTy != "void") {
        callH = newTemp();
        out_ << "  " << callH << " = call " << retTy << " " << fname << "(" << callArgs << ")\n";
      } else {
        out_ << "  call void " << fname << "(" << callArgs << ")\n";
      }
      // lock_end
      out_ << "  call void @hphl_lock_end(ptr " << lockH << ")\n";
      if (retTy != "void") return callH;
      return "";
    }
    case HirCallKind::FromInt: {
      // v2 MEM-002: Enum.FromInt(n): Option<Enum> unboxed `{ i8, i64 }` (0 alocacoes heap)
      std::string val = genHirExpr(c->args[0].get());
      std::string valTy = llvmType(c->args[0]->type);
      if (valTy != "i64") {
        std::string ext = newTemp();
        out_ << "  " << ext << " = sext " << valTy << " " << val << " to i64\n";
        val = ext;
      }
      const EnumDecl* en = sem_.enums().at(c->enumCanon);
      std::string tag = "0";
      for (auto& e : en->entries) {
        std::string cmp = newTemp();
        std::string sel = newTemp();
        out_ << "  " << cmp << " = icmp eq i64 " << val << ", " << e.value << "\n";
        out_ << "  " << sel << " = select i1 " << cmp << ", i8 1, i8 " << tag << "\n";
        tag = sel;
      }
      std::string o0 = newTemp();
      out_ << "  " << o0 << " = insertvalue { i8, i64 } undef, i8 " << tag << ", 0\n";
      std::string o1 = newTemp();
      out_ << "  " << o1 << " = insertvalue { i8, i64 } " << o0 << ", i64 " << val << ", 1\n";
      return o1;
    }
    case HirCallKind::Serialize: {
      // e.Serialize(): valor inteiro da variante; enum rico: tag
      std::string eobj = genHirExpr(c->args[0].get());
      if (sem_.isRichEnum(c->enumCanon)) {
        return emitAdtTagI64(eobj, c->args[0]->type);
      }
      return eobj;
    }
    case HirCallKind::Indirect:
      return genHirIndirectCall(c);
    case HirCallKind::RawIndirect:
      return genHirRawIndirectCall(c);
    default:
      return "0";
  }
}

std::string Irgen::genHirBinary(const HirBinary* b) {
  // v2 RT-V2-005: multi-concat de strings (a + b + c + ... / interpolação $"...")
  // em 1 única alocação via hphl_str_concat_n(N, parts) — elimina N-2 intermediários.
  if (b->op == BinOp::Add && b->type.kind == Type::Kind::String &&
      b->lhs->type.kind == Type::Kind::String &&
      b->rhs->type.kind == Type::Kind::String) {
    std::vector<const HirExpr*> leaves;
    std::function<void(const HirExpr*)> collect = [&](const HirExpr* ex) {
      if (ex->kind == HirExprKind::Binary) {
        auto* sb = static_cast<const HirBinary*>(ex);
        if (sb->op == BinOp::Add && sb->type.kind == Type::Kind::String &&
            sb->lhs->type.kind == Type::Kind::String &&
            sb->rhs->type.kind == Type::Kind::String) {
          collect(sb->lhs.get());
          collect(sb->rhs.get());
          return;
        }
      }
      leaves.push_back(ex);
    };
    collect(b);
    if (leaves.size() >= 3) {
      std::string arr = emitAllocaBytes((int)(leaves.size() * 8));
      for (size_t i = 0; i < leaves.size(); i++) {
        std::string v = genHirExpr(leaves[i]);
        std::string slot = newTemp();
        out_ << "  " << slot << " = getelementptr inbounds i8, ptr " << arr
             << ", i64 " << (i * 8) << "\n";
        out_ << "  store ptr " << v << ", ptr " << slot << ", align 8\n";
      }
      std::string res = newTemp();
      out_ << "  " << res << " = call ptr @hphl_str_concat_n(i64 " << leaves.size()
           << ", ptr " << arr << ")\n";
      return res;
    }
  }
  // && e || com CURTO-CIRCUITO (LLVM): avalia lhs; se o resultado já está
  // decidido, pula rhs. Antes os dois operandos eram gerados no topo desta
  // função e combinados com `and`/`or i8`, então `false && xs[5]` acessava
  // xs[5] e explodia — o x64 já fazia curto-circuito (expr_ast.cpp e
  // expr_hir.cpp), só o LLVM não. Contrato de tipo preservado: o resultado
  // continua i8 (bool), como o `and i8` anterior produzia, então
  // genHirCondI1 segue truncando i8→i1 nas condições.
  //
  // Implementação com slot alloca em vez de phi: o rhs pode emitir VÁRIOS
  // blocos (null-check desvia para panic, bounds-check para ok/panic), então
  // um phi com predecessor nomeado quebra ("entries do not match
  // predecessors"). O slot recebe a constante decidida no caminho pulado e
  // o valor do rhs no caminho avaliado; o merge só faz load.
  if (b->op == BinOp::And || b->op == BinOp::Or) {
    bool isAnd = (b->op == BinOp::And);
    // se o bloco corrente já terminou (código morto após return), abre um
    // bloco novo inalcançável-mas-válido em vez de emitir após terminator
    if (curBlockTerminated()) {
      out_ << newLabel("logic.dead") << ":\n";
    }
    std::string rhsL = newLabel("logic.rhs");
    std::string mergeL = newLabel("logic.merge");
    // Slot no PROLOGO (nunca inline): alloca no bloco corrente dentro de um
    // loop cresce a stack por iteracao no codegen -O0 (mesma regra de
    // emitAllocaSlot) — `&&`/`||` em loop quente estourava a stack (chkstk).
    std::string slot = newTemp();
    prologue_ << "  " << slot << " = alloca i8, align 1\n";
    out_ << "  store i8 " << (isAnd ? "0" : "1") << ", ptr " << slot << ", align 1\n";
    // lhs true → rhs (And) / merge (Or); lhs false → merge (And) / rhs (Or)
    emitCondBranch(b->lhs.get(), isAnd ? rhsL : mergeL, isAnd ? mergeL : rhsL);
    out_ << rhsL << ":\n";
    std::string rhs = genHirExpr(b->rhs.get());
    if (exprProducesI1(b->rhs.get())) {
      std::string ext = newTemp();
      out_ << "  " << ext << " = zext i1 " << rhs << " to i8\n";
      rhs = ext;
    }
    out_ << "  store i8 " << rhs << ", ptr " << slot << ", align 1\n";
    emitBrIfOpen(mergeL);
    out_ << mergeL << ":\n";
    std::string tmp = newTemp();
    out_ << "  " << tmp << " = load i8, ptr " << slot << ", align 1\n";
    return tmp;
  }
  std::string lhs = genHirExpr(b->lhs.get());
  std::string rhs = genHirExpr(b->rhs.get());
  Type t = b->type;
  Type lhsT = b->lhs->type;
  Type rhsT = b->rhs->type;

  // comparison ops return bool
  if (t.kind == Type::Kind::Bool) {
    // M14.4: ==/!= entre strings por CONTEÚDO (hphl_str_eq)
    if ((b->op == BinOp::Eq || b->op == BinOp::Ne) && b->strEqBin) {
      std::string aop = llvmCallOperand(lhs, llvmType(b->lhs->type));
      std::string bop = llvmCallOperand(rhs, llvmType(b->rhs->type));
      std::string r = newTemp();
      out_ << "  " << r << " = call i64 @hphl_str_eq(" << aop << ", " << bop
           << ")\n";
      std::string i1r = newTemp();
      out_ << "  " << i1r << " = icmp ne i64 " << r << ", 0\n";
      if (b->op == BinOp::Ne) {
        std::string inv = newTemp();
        out_ << "  " << inv << " = xor i1 " << i1r << ", true\n";
        return inv;
      }
      return i1r;
    }
    // derived Eq/Ne: call equ_<canon>(a, b) -> bool (struct fieldwise comparison)
    if (b->op == BinOp::Eq || b->op == BinOp::Ne) {
      if (b->derivedEq) {
        // Reaproveita lhs/rhs do topo (ver nota de duplicação em Add/concat).
        std::string fname = fnLabel(b->derivedEq);
        std::string aty = llvmType(b->lhs->type);
        std::string bty = llvmType(b->rhs->type);
         std::string tmp = newTemp();
        out_ << "  " << tmp << " = call i8 " << fname << "("
             << llvmCallOperand(lhs, aty) << ", "
             << llvmCallOperand(rhs, bty) << ")\n";
        std::string i1res = newTemp();
        out_ << "  " << i1res << " = trunc i8 " << tmp << " to i1\n";
if (b->op == BinOp::Ne) {
          std::string inv = newTemp();
          out_ << "  " << inv << " = xor i1 " << i1res << ", true\n";
          return inv;
        }
        return i1res;
      }
    }
    // derived Cmp (Comparable): cmp_<canon>(a, b) -> i64 (-1/0/1); o
    // resultado é comparado com 0 pelo predicado da operação
    if (b->derivedCmp) {
      // Reaproveita lhs/rhs do topo (ver nota de duplicação em Add/concat).
      std::string fname = fnLabel(b->derivedCmp);
      std::string aty = llvmType(b->lhs->type);
      std::string bty = llvmType(b->rhs->type);
      std::string c = newTemp();
      out_ << "  " << c << " = call i64 " << fname << "("
           << llvmCallOperand(lhs, aty) << ", "
           << llvmCallOperand(rhs, bty) << ")\n";
      std::string pred;
      switch (b->op) {
        case BinOp::Lt: pred = "slt"; break;
        case BinOp::Le: pred = "sle"; break;
        case BinOp::Gt: pred = "sgt"; break;
        case BinOp::Ge: pred = "sge"; break;
        case BinOp::Eq: pred = "eq"; break;
        case BinOp::Ne: pred = "ne"; break;
        default: pred = "eq"; break;
      }
      std::string i1res = newTemp();
      out_ << "  " << i1res << " = icmp " << pred << " i64 " << c << ", 0\n";
      return i1res;
    }
    // enum rico / Option / Result: o valor e' uma celula com a tag i64 em +0.
    // Comparar os handles crus daria sempre false (cada construcao aloca uma
    // celula distinta). O x64 compara a tag (expr_hir.cpp:3888); espelha aqui.
    bool richEnum = ((lhsT.kind == Type::Kind::Enum &&
                      rhsT.kind == Type::Kind::Enum &&
                      sem_.isRichEnum(lhsT.name)) ||
                     (lhsT.isOption() && rhsT.isOption()) ||
                     (lhsT.isResult() && rhsT.isResult()));
    if (richEnum) {
      std::string ltag = emitAdtTagI64(lhs, lhsT);
      std::string rtag = emitAdtTagI64(rhs, rhsT);
      std::string cmp = newTemp();
      out_ << "  " << cmp << " = icmp " << (b->op == BinOp::Eq ? "eq" : "ne")
           << " i64 " << ltag << ", " << rtag << "\n";
      return cmp;
    }
    // bool: comparacoes e `!` produzem i1, enquanto variaveis/campos bool
    // produzem i8. Normaliza os dois lados para i8 antes do icmp; sem isto
    // `(!x) == false` emitia `icmp eq i8 %i1, 0` (IR invalido).
    if (lhsT.kind == Type::Kind::Bool && exprProducesI1(b->lhs.get())) {
      std::string z = newTemp();
      out_ << "  " << z << " = zext i1 " << lhs << " to i8\n";
      lhs = z;
    }
    if (rhsT.kind == Type::Kind::Bool && exprProducesI1(b->rhs.get())) {
      std::string z = newTemp();
      out_ << "  " << z << " = zext i1 " << rhs << " to i8\n";
      rhs = z;
    }
    if (lhsT.isVector() && rhsT.isVector()) {
      bool isFloatVec = (lhsT.kind == Type::Kind::Float || (lhsT.elem && lhsT.elem->kind == Type::Kind::Float));
      std::string cmpPred = isFloatVec ? "fcmp oeq" : "icmp eq";
      std::string vecCmp = newTemp();
      out_ << "  " << vecCmp << " = " << cmpPred << " " << llvmType(lhsT) << " " << lhs << ", " << rhs << "\n";
      int lanes = lhsT.vectorLanes > 0 ? lhsT.vectorLanes : 4;
      std::string acc = newTemp();
      out_ << "  " << acc << " = extractelement <" + std::to_string(lanes) + " x i1> " << vecCmp << ", i32 0\n";
      for (int k = 1; k < lanes; k++) {
        std::string elem = newTemp();
        out_ << "  " << elem << " = extractelement <" + std::to_string(lanes) + " x i1> " << vecCmp << ", i32 " << k << "\n";
        std::string nextAcc = newTemp();
        out_ << "  " << nextAcc << " = and i1 " << acc << ", " << elem << "\n";
        acc = nextAcc;
      }
      return acc;
    }
    Type lhsTFixed = lhsT;
    if (lhsTFixed.kind == Type::Kind::Int && lhsTFixed.bits == 0) lhsTFixed.bits = b->rhs->type.bits;
    if (lhsTFixed.bits == 0) lhsTFixed.bits = 64;
    Type rhsTFixed = rhsT;
    if (rhsTFixed.kind == Type::Kind::Int && rhsTFixed.bits == 0) rhsTFixed.bits = b->lhs->type.bits;
    if (rhsTFixed.bits == 0) rhsTFixed.bits = 64;
    // if types differ, use the larger one for comparison
    int cmpBits = std::max(lhsTFixed.bits, rhsTFixed.bits);
    if (lhsTFixed.bits < cmpBits) lhsTFixed.bits = cmpBits;
    if (rhsTFixed.bits < cmpBits) rhsTFixed.bits = cmpBits;
    std::string lhsTy = llvmType(lhsTFixed);
    std::string rhsTy = llvmType(rhsTFixed);
    // comparacao com float: unifica em float/double (fpext/fptrunc/sitofp);
    // sem isso `float == double` emite fcmp com tipos diferentes
    if (lhsT.kind == Type::Kind::Float || rhsT.kind == Type::Kind::Float) {
      std::string fty = (lhsTy == "double" || rhsTy == "double") ? "double" : "float";
      lhs = convertForStore(lhs, lhsT, fty);
      rhs = convertForStore(rhs, rhsT, fty);
      lhsTy = fty;
      rhsTy = fty;
    }
    std::string tmp = newTemp();
    bool isUnsigned = lhsT.kind == Type::Kind::UInt;

    // operandos de larguras diferentes: estende o menor (ex. i32 vs i64)
    if (lhsTFixed.bits != rhsTFixed.bits) {
      lhs = extendToMatch(lhs, b->lhs->type, lhsTy);
      rhs = extendToMatch(rhs, b->rhs->type, rhsTy);
    }

    bool isFloatCmp = lhsT.kind == Type::Kind::Float || rhsT.kind == Type::Kind::Float;
    std::string pred;
    switch (b->op) {
      case BinOp::Eq: pred = isFloatCmp ? "oeq" : "eq"; break;
      case BinOp::Ne: pred = isFloatCmp ? "one" : "ne"; break;
      case BinOp::Lt: pred = isFloatCmp ? "olt" : (isUnsigned ? "ult" : "slt"); break;
      case BinOp::Gt: pred = isFloatCmp ? "ogt" : (isUnsigned ? "ugt" : "sgt"); break;
      case BinOp::Le: pred = isFloatCmp ? "ole" : (isUnsigned ? "ule" : "sle"); break;
      case BinOp::Ge: pred = isFloatCmp ? "oge" : (isUnsigned ? "uge" : "sge"); break;
      default: pred = isFloatCmp ? "oeq" : "eq"; break;
    }
std::string cmpInst = isFloatCmp ? "fcmp" : "icmp";
// M32: comparacao ptr==int (ex.: `a == 111` com `ptr a`).
// O icmp exige os dois operandos do mesmo tipo; `icmp eq ptr %t, 111` e
// invalido ("integer constant must have integer type"). Converte o lado
// inteiro para ptr com inttoptr — mesma semantica do x64, que compara os
// 8 bytes crus. Vale para literal e para SSA.
if (!isFloatCmp && ((lhsTy == "ptr") != (rhsTy == "ptr")) &&
    rhs != "null" && lhs != "null") {
  if (lhsTy == "ptr") {
    std::string conv = newTemp();
    if (!rhs.empty() && rhs[0] != '%' && rhs[0] != '@')
      rhs = "inttoptr (i64 " + rhs + " to ptr)";
    else {
      out_ << "  " << conv << " = inttoptr " << rhsTy << " " << rhs << " to ptr\n";
      rhs = conv;
    }
    rhsTy = "ptr";
  } else {
    std::string conv = newTemp();
    if (!lhs.empty() && lhs[0] != '%' && lhs[0] != '@')
      lhs = "inttoptr (i64 " + lhs + " to ptr)";
    else {
      out_ << "  " << conv << " = inttoptr " << lhsTy << " " << lhs << " to ptr\n";
      lhs = conv;
    }
    lhsTy = "ptr";
  }
}
out_ << "  " << tmp << " = " << cmpInst << " " << pred << " " << lhsTy << " " << lhs << ", " << rhs << "\n";
    // return i1 directly (the if/while code will use it as branch condition)
    return tmp;
  }

  // String concatenation: use runtime hphl_str_concat instead of add.
  // Reaproveita lhs/rhs JÁ gerados no topo da função. Regerar aqui duplicava
  // a emissão de cada operando; como o lado esquerdo de uma cadeia `a+b+c` é
  // ele mesmo um nó de concatenação, a duplicação se repetia por nível e o
  // IR crescia exponencialmente (2^n). Era por isso que um `content = a + b
  // + ... ` de 8 termos virava centenas de milhares de linhas de IR e o -O2
  // não terminava.
  if (b->op == BinOp::Add && (lhsT.kind == Type::Kind::String || rhsT.kind == Type::Kind::String ||
      t.kind == Type::Kind::String)) {
    std::string tmp = newTemp();
    out_ << "  " << tmp << " = call ptr @hphl_str_concat(" << llvmCallOperand(lhs, "ptr") << ", " << llvmCallOperand(rhs, "ptr") << ")\n";
    return tmp;
  }

  // arithmetic ops
  if (lhsT.isVector() || rhsT.isVector()) {
    if (lhsT.isVector() != rhsT.isVector()) {
      if (lhsT.isVector()) {
        rhs = broadcastToVector(rhs, rhsT, lhsT);
        rhsT = lhsT;
      } else {
        lhs = broadcastToVector(lhs, lhsT, rhsT);
        lhsT = rhsT;
      }
    }
  }
  std::string opStr = llvmBinOp(b->op, t.kind != Type::Kind::Unknown ? t : lhsT);
  std::string lhsTy = llvmType(lhsT);
  std::string rhsTy = llvmType(rhsT);
  std::string tmp = newTemp();
  std::string resultTypeStr = llvmType(t);

  // Divisão/modulo inteiro por zero: em LLVM isso é comportamento INDEFINIDO e
  // costuma virar um trap (0x80000003) sem diagnóstico. Panic explícito.
  if ((b->op == BinOp::Div || b->op == BinOp::Mod) &&
      t.kind != Type::Kind::Float) {
    emitDivZeroCheck(rhs, llvmType(rhsT), b->op == BinOp::Mod);
  }

  // Fix: IntLits with bits=0 should be treated as matching the result type
  Type lhsTFixed = lhsT;
  if (lhsTFixed.kind == Type::Kind::Int && lhsTFixed.bits == 0) {
    lhsTFixed.bits = t.bits;
  }
  Type rhsTFixed = rhsT;
  if (rhsTFixed.kind == Type::Kind::Int && rhsTFixed.bits == 0) {
    rhsTFixed.bits = t.bits;
  }
  lhsTy = llvmType(lhsTFixed);
  rhsTy = llvmType(rhsTFixed);

  if (b->op == BinOp::Shl || b->op == BinOp::Shr) {
    // LLVM 22: o deslocamento NÃO repete o tipo do operando — constante vai
    // direto (`shl i64 %x, 3`) e registrador entra como valor (`shl i64
    // %x, %n`). Antes emitia ", i8 N"/", i64 N", rejeitado pelo parser.
    std::string rhsShift = rhs;
    if (!isConstantOperand(rhs) && rhsTy != lhsTy) {
      bool narrow = (rhsTy == "i8" || rhsTy == "i16" || rhsTy == "i32");
      std::string ext = newTemp();
      if (narrow)
        out_ << "  " << ext << " = zext " << rhsTy << " " << rhs << " to "
             << lhsTy << "\n";
      else
        out_ << "  " << ext << " = trunc " << rhsTy << " " << rhs << " to "
             << lhsTy << "\n";
      rhsShift = ext;
    }
    out_ << "  " << tmp << " = " << opStr << " " << lhsTy << " " << lhs << ", "
         << rhsShift << "\n";
  } else if (lhsTFixed.kind != t.kind || lhsTFixed.bits != t.bits ||
             rhsTFixed.kind != t.kind || rhsTFixed.bits != t.bits) {
    // type promotion needed - the operands and result have different types
    // promote both operands to the result type, then emit the operation
    std::string lhsProm = newTemp();
    std::string rhsProm = newTemp();
    // promote lhs
    if (lhsTFixed.kind == Type::Kind::Float && t.kind != Type::Kind::Float) {
      out_ << "  " << lhsProm << " = fptosi " << lhsTy << " " << lhs << " to " << resultTypeStr << "\n";
    } else if (lhsTFixed.kind != Type::Kind::Float && t.kind == Type::Kind::Float) {
      if (lhsTFixed.kind == Type::Kind::UInt)
        out_ << "  " << lhsProm << " = uitofp " << lhsTy << " " << lhs << " to " << resultTypeStr << "\n";
      else
        out_ << "  " << lhsProm << " = sitofp " << lhsTy << " " << lhs << " to " << resultTypeStr << "\n";
    } else if (lhsTFixed.isPointer() && t.isPointer()) {
      out_ << "  " << lhsProm << " = bitcast " << lhsTy << " " << lhs << " to " << resultTypeStr << "\n";
    } else if (lhsTFixed.kind == Type::Kind::Float && t.kind == Type::Kind::Float) {
      // float<->float nunca usa sext/trunc: fpext/fptrunc
      if (lhsTy != resultTypeStr)
        out_ << "  " << lhsProm << " = " << (resultTypeStr == "double" ? "fpext" : "fptrunc") << " " << lhsTy << " " << lhs << " to " << resultTypeStr << "\n";
      else lhsProm = lhs;
    } else if (lhsTy != resultTypeStr && t.bits > lhsTFixed.bits) {
      out_ << "  " << lhsProm << " = sext " << lhsTy << " " << lhs << " to " << resultTypeStr << "\n";
    } else if (lhsTy != resultTypeStr) {
      out_ << "  " << lhsProm << " = trunc " << lhsTy << " " << lhs << " to " << resultTypeStr << "\n";
    } else {
      lhsProm = lhs;
    }
    // promote rhs
    std::string rhsPromType = resultTypeStr;
    if (rhsTFixed.kind == Type::Kind::Float && t.kind != Type::Kind::Float) {
      out_ << "  " << rhsProm << " = fptosi " << rhsTy << " " << rhs << " to " << rhsPromType << "\n";
    } else if (rhsTFixed.kind != Type::Kind::Float && t.kind == Type::Kind::Float) {
      if (rhsTFixed.kind == Type::Kind::UInt)
        out_ << "  " << rhsProm << " = uitofp " << rhsTy << " " << rhs << " to " << rhsPromType << "\n";
      else
        out_ << "  " << rhsProm << " = sitofp " << rhsTy << " " << rhs << " to " << rhsPromType << "\n";
    } else if (rhsTFixed.isPointer() && t.isPointer()) {
      out_ << "  " << rhsProm << " = bitcast " << rhsTy << " " << rhs << " to " << rhsPromType << "\n";
    } else if (rhsTFixed.kind == Type::Kind::Float && t.kind == Type::Kind::Float) {
      // float<->float nunca usa sext/trunc: fpext/fptrunc
      if (rhsTy != rhsPromType)
        out_ << "  " << rhsProm << " = " << (rhsPromType == "double" ? "fpext" : "fptrunc") << " " << rhsTy << " " << rhs << " to " << rhsPromType << "\n";
      else rhsProm = rhs;
    } else if (resultTypeStr != rhsTy) {
      if (t.bits > rhsTFixed.bits)
        out_ << "  " << rhsProm << " = sext " << rhsTy << " " << rhs << " to " << rhsPromType << "\n";
      else
        out_ << "  " << rhsProm << " = trunc " << rhsTy << " " << rhs << " to " << rhsPromType << "\n";
    } else {
      rhsProm = rhs;
    }
    out_ << "  " << tmp << " = " << opStr << " " << resultTypeStr << " " << lhsProm << ", " << rhsProm << "\n";
  } else {
    // same types: just emit the operation (instruction type already specified)
    out_ << "  " << tmp << " = " << opStr << " " << lhsTy << " " << lhs << ", " << rhs << "\n";
  }
  return tmp;
}


void Irgen::emitDivZeroCheck(const std::string& aDiv, const std::string& aType, bool aIsMod) {
  if (!nullChecks_) return;

  std::string zero = newTemp();
  out_ << "  " << zero << " = icmp eq " << aType << " " << aDiv << ", 0\n";
  std::string okL = newLabel("divz.ok");
  std::string badL = newLabel("divz.fail");
  out_ << "  br i1 " << zero << ", label %" << badL << ", label %" << okL << ", !prof !1\n";

  out_ << badL << ":\n";
  auto lit = std::make_unique<HirStringLit>();
  lit->value = std::string("Divisao") + (aIsMod ? "Modulo" : "PorZero") +
               ": divisor e zero" +
               ((curLine_ > 0) ? (" (" + filename_ + ":" + std::to_string(curLine_) + ")") : "");
  lit->type = Type::makeString();
  std::string msgPtr = genHirStringLit(lit.get());
  out_ << "  call void @hphl_panic(ptr " << msgPtr << ")\n";
  out_ << "  unreachable\n";

  out_ << okL << ":\n";
}

std::string Irgen::genHirUnary(const HirUnary* u) {
  std::string operand = genHirExpr(u->operand.get());
  std::string opType = llvmType(u->operand->type);
  std::string tmp = newTemp();
  switch (u->op) {
    case UnOp::Not: {
      // Comparações e `!` já produzem i1, mas llvmType(Bool) é i8. Usar o
      // tipo declarado emitia `icmp eq i8 %cmp, 0` com %cmp i1 (IR inválido)
      // em qualquer `!(a == b)`. O tipo real do operando manda.
      std::string cmpTy = exprProducesI1(u->operand.get()) ? "i1" : opType;
      out_ << "  " << tmp << " = icmp eq " << cmpTy << " " << operand << ", 0\n";
      break;
    }
    case UnOp::Neg:
      if (u->operand->type.kind == Type::Kind::Float) {
        out_ << "  " << tmp << " = fneg " << opType << " " << operand << "\n";
      } else if (u->operand->kind == HirExprKind::IntLit) {
        // -literal: dobra em constante tipada pelo contexto (evita `sub i64` com
        // icmp de outra largura, ex.: `x != -1` com x i32)
        long long v = static_cast<const HirIntLit*>(u->operand.get())->value;
        return "-" + std::to_string(v);
      } else {
        out_ << "  " << tmp << " = sub " << opType << " 0, " << operand << "\n";
      }
      break;
    case UnOp::BitNot:
      out_ << "  " << tmp << " = xor " << opType << " " << operand << ", -1\n";
      break;
    case UnOp::PreInc:
    case UnOp::PostInc:
    case UnOp::PreDec:
    case UnOp::PostDec: {
      // lvalue: load, ±1, store de volta; devolve novo (pre) ou antigo (post)
      bool inc = (u->op == UnOp::PreInc || u->op == UnOp::PostInc);

      // detect atomic target
      bool uAtomic = false;
      MemoryOrder uOrder = MemoryOrder::SeqCst;
      if (u->operand->kind == HirExprKind::Var) {
        auto* v = static_cast<const HirVar*>(u->operand.get());
        uAtomic = v->atomic;
        uOrder = v->memoryOrder;
      } else if (u->operand->kind == HirExprKind::Member) {
        auto* m = static_cast<const HirMember*>(u->operand.get());
        uAtomic = m->fieldAtomic;
        uOrder = m->memoryOrder;
      }

      if (uAtomic) {
        // atomicrmw for atomic i32 ++/--
        std::string addr;
        if (u->operand->kind == HirExprKind::Var) {
          const HirVar* v = static_cast<const HirVar*>(u->operand.get());
          if (v->isGlobal) {
            std::string gname = v->label.empty() ? v->name : v->label;
            if (tlsOffsets_.count(gname)) addr = tlsAddr(gname); // threadlocal
            else addr = "@" + gname;
          } else {
            addr = ensureLocalSlot(v->name, v->type);
          }
        } else if (u->operand->kind == HirExprKind::Member) {
          const HirMember* m = static_cast<const HirMember*>(u->operand.get());
          std::string obj = genHirExpr(m->object.get());
          std::string objTy = llvmType(m->object->type);
          int off = m->fieldOffset;
          if (off < 0) off = 0;
          std::string ptr = newTemp();
          out_ << "  " << ptr << " = getelementptr inbounds i8, ptr " << llvmInstrOperand(obj, objTy) << ", i64 " << off << "\n";
          addr = ptr;
        }
        std::string atomicOp = inc ? "add" : "sub";
        std::string rmw = newTemp();
        out_ << "  " << rmw << " = atomicrmw " << atomicOp << " " << ptrTo(opType) << " " << addr << ", " << opType << " 1 " << llvmMemoryOrder(uOrder) << "\n";
        if (u->op == UnOp::PreInc || u->op == UnOp::PreDec) {
          std::string adj = newTemp();
          out_ << "  " << adj << " = " << (inc ? "add" : "sub") << " " << opType << " " << rmw << ", 1\n";
          return adj;
        }
        // post: atomicrmw already returned old value
        return rmw;
      }

      std::string delta = inc ? "1" : "-1";
      std::string newVal = newTemp();
      out_ << "  " << newVal << " = add " << opType << " " << operand << ", " << delta << "\n";
      newVal = applyOverflowPolicy(newVal, u->operand->type);
      const HirExpr* tgt = u->operand.get();
      bool stored = false;
      if (tgt->kind == HirExprKind::Var) {
        const HirVar* v = static_cast<const HirVar*>(tgt);
        if (v->isThisField) {
          std::string bytePtr = genThisFieldPtr(v->thisFieldOffset);
          if (isPtrStr(opType)) {
            std::string pc = newTemp();
            out_ << "  " << pc << " = bitcast ptr " << bytePtr << " to " << opType << "\n";
            out_ << "  store " << opType << " " << newVal << ", " << ptrTo(opType) << " " << pc << ", align 8\n";
          } else {
            out_ << "  store " << opType << " " << newVal << ", ptr " << bytePtr << ", align 8\n";
          }
          stored = true;
        } else if (v->isGlobal) {
          std::string gname = v->label.empty() ? v->name : v->label;
          if (tlsOffsets_.count(gname)) {
            std::string addr = tlsAddr(gname);
            out_ << "  store " << opType << " " << newVal << ", ptr " << addr << ", align 8\n";
          } else {
            out_ << "  store " << opType << " " << newVal << ", " << ptrTo(opType) << " @" << gname
                 << ", align 8\n";
          }
          stored = true;
        } else {
          std::string slot = ensureLocalSlot(v->name, v->type);
          out_ << "  store " << opType << " " << newVal << ", " << ptrTo(opType) << " "
               << slot << ", align 8\n";
          stored = true;
          // F2.4 debug: espelho do local (ref slots já espelhados no prólogo)
          if (slot.find(".ls") == std::string::npos)
            dbgMirrorStore(v->name, newVal, u->operand->type);
        }
      } else if (tgt->kind == HirExprKind::Member &&
                 static_cast<const HirMember*>(tgt)->object->kind == HirExprKind::This) {
        // this.X++
        std::string bytePtr = genThisFieldPtr(static_cast<const HirMember*>(tgt)->fieldOffset);
        out_ << "  store " << opType << " " << newVal << ", ptr " << bytePtr << ", align 8\n";
        stored = true;
      } else if (tgt->kind == HirExprKind::Index) {
        // nums[i]++ / m[r][c]++: recalcula o endereço e grava de volta
        const HirIndex* ix = static_cast<const HirIndex*>(tgt);
        std::string obj = genHirExpr(ix->object.get());
        std::string objTy = llvmType(ix->object->type);
        std::string idxv = genHirExpr(ix->index.get());
        std::string idx64 = idxv;
        if (llvmType(ix->index->type) != "i64") {
          idx64 = newTemp();
          out_ << "  " << idx64 << " = sext " << llvmType(ix->index->type) << " " << idxv << " to i64\n";
        }
        std::string base = obj;
        if (ix->object->type.kind == Type::Kind::List) {
          std::string varName = (ix->object->kind == HirExprKind::Var)
                                    ? static_cast<const HirVar*>(ix->object.get())->name
                                    : "";
          base = emitListIndexBase(obj, idx64, varName);
        } else if (ix->object->type.kind == Type::Kind::Span) {
          base = newTemp();
          out_ << "  " << base << " = extractvalue { ptr, i64 } " << obj << ", 0\n";
        }
        // sub-array (int[2][2]): local/heap = ponteiro (8 bytes); global = linha
        // contígua (packed [N x i8])
        long long stride = ix->isListBuffer ? sem_.listElemSizeOf(ix->type) : arrayElementStride(ix->object.get(), ix->type);
        std::string scaled = newTemp();
        out_ << "  " << scaled << " = mul i64 " << idx64 << ", " << stride << "\n";
        std::string addr = newTemp();
        out_ << "  " << addr << " = getelementptr inbounds i8, ptr " << llvmInstrOperand(base, "ptr")
             << ", i64 " << scaled << "\n";
        bool narrow = (ix->object && (ix->object->type.isFixed ||
                                      ix->object->type.kind == Type::Kind::Array ||
                                      ix->object->type.kind == Type::Kind::List ||
                                      ix->object->type.kind == Type::Kind::Span)) ||
                      ix->isListBuffer;
        std::string storeTy = opType;
        int storeAlign = 8;
        if (narrow) {
          storeTy = llvmCFieldType(ix->type);
          storeAlign = typeAlignC(ix->type);
          if (storeAlign < 1) storeAlign = 1;
        }
        std::string convVal = convertForStore(newVal, ix->type, storeTy);
        out_ << "  store " << storeTy << " " << convVal << ", ptr " << addr << ", align " << storeAlign << "\n";
        stored = true;
      }
      if (!stored) return (u->op == UnOp::PreInc || u->op == UnOp::PreDec) ? newVal : operand;
      if (u->op == UnOp::PreInc || u->op == UnOp::PreDec) return newVal;
      return operand;
    }
    default:
      out_ << "  " << tmp << " = sub " << opType << " 0, " << operand << "\n";
      break;
  }
  return tmp;
}

std::string Irgen::genHirAssign(const HirAssign* a) {
  // For assignment, we need to store the value to the target's slot.
  // In HIR, the target is typically an addressable expression.
  // For simplicity in this minimal backend, we handle:
  // 1. Simple assignment: store the value
  // 2. Compound assignment: load target, compute, store

  if (a->op == AssignOp::Plain) {
    std::string value;
    if (a->value->kind == HirExprKind::ArrayLit && a->target->type.kind == Type::Kind::List) {
      const HirArrayLit* al = static_cast<const HirArrayLit*>(a->value.get());
      std::string nt = newTemp();
      Type et = a->target->type.elem ? *a->target->type.elem : Type::makeInt(32);
      long long elemSz = a->target->type.elem ? sem_.listElemSizeOf(*a->target->type.elem) : 8;
      long long scan = a->target->type.elem ? (sem_.listScanOf(*a->target->type.elem) ? 1 : 0) : 1;
      out_ << "  " << nt << " = call noalias ptr @hphl_list_new_elem(i64 " << elemSz
           << ", i64 " << scan << ")\n";
      for (auto& el : al->elements) {
        std::string val = genHirExpr(el.get());
        emitListAddInline(nt, et, val, actualTypeOf(el.get()));
      }
      value = nt;
    } else {
      value = toI8Store(genHirExpr(a->value.get()), a->value.get(), a->type);
    }
    // propriedade set: chama set_X(receiver, value) em vez de gravar o campo
    // (espelha o codegen x64 — genHirAssign/genHirMember fazem o get)
    if (a->target->kind == HirExprKind::Member) {
      const HirMember* m = static_cast<const HirMember*>(a->target.get());
      if (m->isProperty && m->propSet) {
        std::string obj = genHirExpr(m->object.get());
        std::string objTy = llvmType(m->object->type);
        std::string vTy = llvmType(m->propType);
        std::string conv = convertForStore(value, actualTypeOf(a->value.get()), vTy);
        out_ << "  call void " << fnLabel(m->propSet) << "("
             << llvmCallOperand(obj, objTy) << ", " << vTy << " " << conv << ")\n";
        return value;
      }
    } else if (a->target->kind == HirExprKind::Var) {
      const HirVar* v = static_cast<const HirVar*>(a->target.get());
      if (v->isProperty && v->propSet) {
        HirThis thObj;
        std::string thisArg = genHirThis(&thObj);
        std::string thisTy = llvmType(thObj.type);
        std::string vTy = llvmType(v->type);
        std::string conv = convertForStore(value, actualTypeOf(a->value.get()), vTy);
        out_ << "  call void " << fnLabel(v->propSet) << "("
             << llvmCallOperand(thisArg, thisTy) << ", " << vTy << " " << conv << ")\n";
        return value;
      }
    }
    // struct: cópia por valor (semântica de struct — bloco independente)
    if (isStructType(a->value->type)) {
      if (a->target->kind == HirExprKind::Member) {
        auto* mem = static_cast<const HirMember*>(a->target.get());
        if (isStructType(mem->object->type)) {
          // Campo de OBJETO STRUCT (`this.x = v` em ctor, `s.f = v`): o
          // objeto pode viver mais que o frame corrente (this de ctor é
          // bloco heap; elemento de lista idem), então a cópia tem de ir
          // para o slab via hphl_struct_copy. genStructStackCopy (alloca no
          // frame) deixava dangling pointer no campo — foi o que quebrou
          // struct aninhado (`Outer{Inner(1,2),3}` lia lixo no LLVM; x64,
          // que sempre heap-copia, funcionava).
          //
          // A cópia é SEMPRE feita aqui, sem consultar isFreshAlloc. Antes
          // esse guard existia para não duplicar um bloco que já fosse heap
          // ("fresh usa direto, sem órfão"), mas a premissa era falsa: no
          // LLVM `new Struct` e o construtor de struct produzem um ALLOCA DE
          // STACK, não um objeto heap estável. Sem a cópia, o campo ficava
          // apontando para o temporário do frame, que o próximo ciclo
          // reusa. Sintoma exato: `list<Struct>` com struct aninhada lia o
          // valor do ÚLTIMO elemento em todos os slots (1999 de 2000
          // errados), enquanto struct plana passava — porque a struct
          // plana é copiada byte a byte por hphl_struct_copy e não
          // captura endereço de temporário.
          value = genStructCopy(a->value->type, value);
        } else {
          value = genStructCopy(a->value->type, value);
        }
      } else if (a->target->kind == HirExprKind::Index) {
        const HirIndex* idx = static_cast<const HirIndex*>(a->target.get());
        bool isListIdx = (idx->object->type.kind == Type::Kind::List && idx->object->type.elem) || idx->isListBuffer;
        bool isContigIdx = (isListIdx || idx->object->type.kind == Type::Kind::Span) &&
                           sem_.isContiguousStruct(idx->type);
        if (isContigIdx) {
          if (!isFreshAlloc(a->value.get())) {
            value = genStructStackCopy(a->value->type, value);
          }
        } else {
          value = genStructCopy(a->value->type, value);
        }
      } else if (a->target->kind == HirExprKind::Var &&
                 (static_cast<const HirVar*>(a->target.get())->isThisField ||
                  static_cast<const HirVar*>(a->target.get())->isGlobal)) {
        value = genStructCopy(a->value->type, value);
      } else if (!isFreshAlloc(a->value.get())) {
        value = genStructStackCopy(a->value->type, value);
      }
    }
    // The target is addressable (a Var expression)
    if (a->target->kind == HirExprKind::Var) {
      const HirVar* v = static_cast<const HirVar*>(a->target.get());
      // Ownership de lista local no destino: RHS fresco volta a ser dono;
      // RHS emprestado (campo/índice/chamada/global) deixa de ser dono, senão
      // o release do escopo liberaria o handle do campo. `b = a` (fonte dona)
      // transfere a posse; se a fonte já era emprestada, o destino também é.
      if (v->type.kind == Type::Kind::List && !v->isGlobal &&
          !v->isThisField && !v->isProperty) {
        const HirVar* sv = (a->value->kind == HirExprKind::Var)
                               ? static_cast<const HirVar*>(a->value.get())
                               : nullptr;
        if (sv && isRefPointerType(sv->type)) {
          if (sv->name != v->name && !sv->isGlobal && !sv->isThisField &&
              trackedLocalOwned(sv->name)) {
            escapeLocal(sv->name);
            markTrackedLocalOwned(v->name);
          } else {
            markTrackedLocalBorrowed(v->name);
          }
        } else if (isFreshListInitHir(a->value.get())) {
          markTrackedLocalOwned(v->name);
        } else {
          markTrackedLocalBorrowed(v->name);
        }
      } else if (a->value->kind == HirExprKind::Var) {
        const HirVar* sv = static_cast<const HirVar*>(a->value.get());
        if (isRefPointerType(v->type) && isRefPointerType(sv->type)) {
          escapeLocal(sv->name);
        }
      }
      std::string targetType = llvmType(v->type);
      // convertForStore emite instruções: materializar ANTES do out_ << (a
      // avaliação no meio da cadeia colocaria o sext dentro do store)
      std::string storeVal = convertForStore(value, actualTypeOf(a->value.get()), targetType);
      if (v->isThisField) {
        std::string bytePtr = genThisFieldPtr(v->thisFieldOffset);
        if (isPtrStr(targetType)) {
          std::string pc = newTemp();
          out_ << "  " << pc << " = bitcast ptr " << bytePtr << " to " << targetType << "\n";
          out_ << "  store " << targetType << " " << storeVal << ", " << ptrTo(targetType)
               << " " << pc << ", align 8\n";
        } else {
          out_ << "  store " << targetType << " " << storeVal << ", ptr " << bytePtr << ", align 8\n";
        }
        if (isGcPointerField(v->type)) {
          bool ownerIsStruct = false;
          if (curFnDecl_ && !curFnDecl_->ownerClass.empty()) {
            std::string canon = canonClassName(curFnDecl_->ownerClass);
            auto cit = sem_.classes().find(canon);
            if (cit != sem_.classes().end() && cit->second.decl && cit->second.decl->isStruct) {
              ownerIsStruct = true;
            }
          }
          if (ownerIsStruct) {
            out_ << "  call void @hphl_write_barrier(ptr %.this, ptr " << bytePtr << ")\n";
          } else {
            emitWriteBarrier("%.this", bytePtr);
          }
        }
      } else if (v->isGlobal) {
        std::string gname = v->label.empty() ? v->name : v->label;
        if (tlsOffsets_.count(gname)) {
          std::string addr = tlsAddr(gname);
          out_ << "  store " << targetType << " " << storeVal << ", ptr " << addr << ", align 8\n";
        } else {
          out_ << "  store " << targetType << " " << storeVal << ", " << ptrTo(targetType)
               << " @" << gname << ", align 8\n";
        }
      } else {
        std::string slot = ensureLocalSlot(v->name, v->type);
        std::string slotPtrTy = ptrTo(targetType);
        bool isRefSlot = false;
        if (slot.size() > 2 && slot[0] == '%') {
          auto d = slot.find('.');
          if (d != std::string::npos && d + 2 < slot.size() && slot[d+2] == 's') {
            isRefSlot = true;
          }
        }
        if (isRefSlot && targetType != "ptr") {
          std::string innerPtr = newTemp();
          out_ << "  " << innerPtr << " = load ptr, ptr " << slot << ", align 8\n";
          out_ << "  store " << targetType << " " << storeVal
               << ", ptr " << innerPtr << ", align 8\n";
        } else {
          const char* vol = volatileSlots_.count(slot) ? "volatile " : "";
          out_ << "  store " << vol << targetType << " " << storeVal << ", " << slotPtrTy
               << " " << slot << ", align 8\n";
          // F2.4 debug: espelho do local (ref slots já espelhados no prólogo)
          dbgMirrorStore(v->name, storeVal, v->type);
        }
      }
    } else if (a->target->kind == HirExprKind::Index && static_cast<const HirIndex*>(a->target.get())->isSoaElement) {
      const HirIndex* ix = static_cast<const HirIndex*>(a->target.get());
      std::string rhsPtr = value;
      std::string base = genHirExpr(ix->object.get());
      if (ix->object->type.kind == Type::Kind::List) {
        std::string itemsPtr = newTemp();
        out_ << "  " << itemsPtr << " = getelementptr inbounds i8, ptr " << base << ", i64 16\n";
        std::string itPtr = newTemp();
        out_ << "  " << itPtr << " = load ptr, ptr " << itemsPtr << ", align 8\n";
        base = itPtr;
      }
      std::string idxv = genHirExpr(ix->index.get());
      std::string idx64 = idxv;
      if (llvmType(ix->index->type) != "i64") {
        idx64 = newTemp();
        out_ << "  " << idx64 << " = sext " << llvmType(ix->index->type) << " " << idxv << " to i64\n";
      }
      auto cit = sem_.classes().find(ix->soaStructName);
      if (cit != sem_.classes().end() && cit->second.decl) {
        for (auto& f : cit->second.decl->fields) {
          auto fit = cit->second.fields.find(f->name);
          int structOff = (fit != cit->second.fields.end()) ? fit->second.second : 0;
          int soaOff = sem_.soaFieldBaseOffset(ix->soaStructName, f->name, ix->soaCapacity);
          int stride = typeSizeC(f->type);
          if (stride < 1) stride = 1;
          std::string scaled = newTemp();
          out_ << "  " << scaled << " = mul i64 " << idx64 << ", " << stride << "\n";
          std::string totOff = newTemp();
          out_ << "  " << totOff << " = add i64 " << scaled << ", " << soaOff << "\n";
          std::string dstAddr = newTemp();
          out_ << "  " << dstAddr << " = getelementptr inbounds i8, ptr " << base << ", i64 " << totOff << "\n";
          std::string srcAddr = newTemp();
          out_ << "  " << srcAddr << " = getelementptr inbounds i8, ptr " << rhsPtr << ", i64 " << structOff << "\n";
          bool isLayoutC = cit->second.decl->isLayoutC;
          std::string structFieldTy = isLayoutC ? llvmFieldType(f->type) : llvmType(f->type);
          std::string soaFieldTy = llvmFieldType(f->type);
          std::string loaded = newTemp();
          int align = typeAlignC(f->type);
          if (align <= 0) align = 1;
          out_ << "  " << loaded << " = load " << structFieldTy << ", ptr " << srcAddr << ", align " << align << "\n";
          std::string storeVal = loaded;
          if (structFieldTy != soaFieldTy) {
            storeVal = newTemp();
            if (f->type.kind == Type::Kind::Float) {
              out_ << "  " << storeVal << " = fptrunc " << structFieldTy << " " << loaded << " to " << soaFieldTy << "\n";
            } else {
              out_ << "  " << storeVal << " = trunc " << structFieldTy << " " << loaded << " to " << soaFieldTy << "\n";
            }
          }
          out_ << "  store " << soaFieldTy << " " << storeVal << ", ptr " << dstAddr << ", align " << align << "\n";
        }
      }
      return rhsPtr;
    } else if (a->target->kind == HirExprKind::Member) {
      if (a->value->kind == HirExprKind::Var) {
        const HirVar* sv = static_cast<const HirVar*>(a->value.get());
        if (isRefPointerType(sv->type)) {
          escapeLocal(sv->name);
        }
      }
      // For member targets (this.field), compute the address directly
      const HirMember* m = static_cast<const HirMember*>(a->target.get());
      if (m->object && m->object->type.kind == Type::Kind::Tuple) {
        std::string elemPtr = genLValueAddress(m);
        std::string elTy = llvmType(m->type);
        std::string storeVal = convertForStore(value, actualTypeOf(a->value.get()), elTy);
        out_ << "  store " << elTy << " " << storeVal << ", ptr " << elemPtr << ", align 8\n";
        return value;
      }
      if (m->isVectorSwizzle) {
        std::string obj = genHirExpr(m->object.get());
        std::string vecTy = llvmType(m->object->type);
        bool isFloatVec = (m->object->type.kind == Type::Kind::Float || (m->object->type.elem && m->object->type.elem->kind == Type::Kind::Float));
        std::string elTy = isFloatVec ? (m->object->type.bits <= 32 ? "float" : "double") : ("i" + std::to_string(m->object->type.bits > 0 ? m->object->type.bits : 32));
        std::string convVal = convertForStore(value, actualTypeOf(a->value.get()), elTy);
        int idx = m->swizzleIndices.empty() ? 0 : m->swizzleIndices[0];
        std::string updated = newTemp();
        out_ << "  " << updated << " = insertelement " << vecTy << " " << obj << ", " << elTy << " " << convVal << ", i32 " << idx << "\n";
        std::string addr = genLValueAddress(m->object.get());
        out_ << "  store " << vecTy << " " << updated << ", ptr " << addr << ", align 8\n";
        return convVal;
      }
      if (m->isSoaField) {
        std::string addr = genLValueAddress(m);
        std::string fTy = llvmFieldType(m->type);
        std::string convVal = convertForStore(value, actualTypeOf(a->value.get()), fTy);
        int align = typeAlignC(m->type);
        if (m->object && m->object->type.kind == Type::Kind::Class) {
          auto it = sem_.classes().find(m->object->type.name);
          if (it != sem_.classes().end() && it->second.decl && it->second.decl->isPacked)
            align = 1;
        }
        if (align <= 0) align = 1;
        out_ << "  store " << fTy << " " << convVal << ", ptr " << addr << ", align " << align << "\n";
        return convVal;
      }
      std::string targetType = llvmType(m->type);
      std::string obj = genHirExpr(m->object.get());
      std::string objType = llvmType(m->object->type);
      // Objeto nulo: o store abaixo escreveria em ~0 (ACCESS VIOLATION).
      emitNullCheck(obj, m->member.empty() ? std::string("campo") : m->member);
      int fieldOffset = m->fieldOffset;
      if (fieldOffset < 0) fieldOffset = 0;
      std::string ptrTmp = newTemp();
      out_ << "  " << ptrTmp << " = getelementptr inbounds i8, ptr " << llvmInstrOperand(obj, objType)
           << ", i64 " << fieldOffset << "\n";

      // ABI-003: Bitfield store (read-modify-write)
      if (m->bitWidth > 0) {
        int uSz = m->bitUnitSize > 0 ? m->bitUnitSize : 4;
        std::string unitTy = "i" + std::to_string(uSz * 8);
        std::string curVal = newTemp();
        out_ << "  " << curVal << " = load " << unitTy << ", ptr " << ptrTmp << ", align 1\n";
        unsigned long long mask = ((1ULL << m->bitWidth) - 1);
        unsigned long long clearMask = ~(mask << m->bitOffset);
        if (uSz == 1) { clearMask &= 0xFFULL; mask &= 0xFFULL; }
        else if (uSz == 2) { clearMask &= 0xFFFFULL; mask &= 0xFFFFULL; }
        else if (uSz == 4) { clearMask &= 0xFFFFFFFFULL; mask &= 0xFFFFFFFFULL; }
        std::string cleared = newTemp();
        out_ << "  " << cleared << " = and " << unitTy << " " << curVal << ", " << clearMask << "\n";
        std::string valTy = llvmType(actualTypeOf(a->value.get()));
        std::string valTrunc = value;
        if (valTy != unitTy) {
          valTrunc = newTemp();
          out_ << "  " << valTrunc << " = trunc " << valTy << " " << value << " to " << unitTy << "\n";
        }
        std::string valMasked = newTemp();
        out_ << "  " << valMasked << " = and " << unitTy << " " << valTrunc << ", " << mask << "\n";
        std::string valShifted = valMasked;
        if (m->bitOffset > 0) {
          valShifted = newTemp();
          out_ << "  " << valShifted << " = shl " << unitTy << " " << valMasked << ", " << m->bitOffset << "\n";
        }
        std::string updated = newTemp();
        out_ << "  " << updated << " = or " << unitTy << " " << cleared << ", " << valShifted << "\n";
        out_ << "  store " << unitTy << " " << updated << ", ptr " << ptrTmp << ", align 1\n";
        return value;
      }

      // Struct [layout(C)]: o campo tem a LARGURA DO C (u32 = 4 bytes).
      // Guardar i64 escreveria 8 bytes e PISCARIA no campo vizinho — em
      // `VkSwapchainCreateInfoKHR`, `flags` (u32 em +16) e `imageUsage`
      // (u32 em +20) ficam a 4 bytes de distancia, e o store do primeiro
      // apagava o segundo.
      bool isLayoutC = false;
      if (m->object && m->object->type.kind == Type::Kind::Class) {
        auto it = sem_.classes().find(m->object->type.name);
        if (it != sem_.classes().end() && it->second.decl && it->second.decl->isLayoutC)
          isLayoutC = true;
      }
      std::string storeTy = targetType;
      int storeAlign = 8;
      if (isLayoutC) {
        storeTy = llvmCFieldType(m->type);
        storeAlign = typeAlignC(m->type);
        if (storeAlign < 1) storeAlign = 1;
      }
      std::string storeVal = convertForStore(value, actualTypeOf(a->value.get()), storeTy);
      if (isPtrStr(storeTy)) {
        std::string pc = newTemp();
        out_ << "  " << pc << " = bitcast ptr " << ptrTmp << " to " << storeTy << "\n";
        out_ << "  store " << storeTy << " " << storeVal << ", " << ptrTo(storeTy) << " " << pc
             << ", align " << storeAlign << "\n";
      } else {
        out_ << "  store " << storeTy << " " << storeVal << ", ptr " << ptrTmp
             << ", align " << storeAlign << "\n";
      }
      if (isGcPointerField(m->type) ||
          (isAggregateLlvmType(llvmType(m->type)) && typeMayHoldRef(m->type))) {
        bool isStackObj = (m->object && m->object->kind == HirExprKind::Var &&
                           stackPromotedVars_.count(static_cast<const HirVar*>(m->object.get())->name));
        if (!isStackObj) {
          if (m->object && isStructType(m->object->type)) {
            out_ << "  call void @hphl_write_barrier(ptr " << llvmInstrOperand(obj, objType)
                 << ", ptr " << ptrTmp << ")\n";
          } else {
            emitWriteBarrier(obj, ptrTmp);
          }
        }
      }
    } else if (a->target->kind == HirExprKind::Index) {
      if (a->value->kind == HirExprKind::Var) {
        const HirVar* sv = static_cast<const HirVar*>(a->value.get());
        if (isRefPointerType(sv->type)) {
          escapeLocal(sv->name);
        }
      }
      // For index targets (arr[i]), compute the address directly
      const HirIndex* idx = static_cast<const HirIndex*>(a->target.get());
      std::string targetType = llvmType(idx->type);
      std::string obj = genHirExpr(idx->object.get());
      std::string objType = llvmType(idx->object->type);
      std::string index = genHirExpr(idx->index.get());
      std::string index64 = index;
      if (llvmType(idx->index->type) != "i64") {
        index64 = newTemp();
        out_ << "  " << index64 << " = sext " << llvmType(idx->index->type) << " " << index << " to i64\n";
      }
      std::string base = obj;
      long long stride = idx->isListBuffer ? sem_.listElemSizeOf(idx->type) : arrayElementStride(idx->object.get(), idx->type);
      if (idx->object->type.kind == Type::Kind::List) {
        std::string varName = (idx->object->kind == HirExprKind::Var)
                                  ? static_cast<const HirVar*>(idx->object.get())->name
                                  : "";
        base = emitListIndexBase(obj, index64, varName);
        stride = sem_.listElemSizeOf(idx->type);
      } else if (idx->object->type.kind == Type::Kind::Span) {
        std::string lenVal = newTemp();
        out_ << "  " << lenVal << " = extractvalue { ptr, i64 } " << obj << ", 1\n";
        std::string inB = newTemp();
        out_ << "  " << inB << " = icmp ult i64 " << index64 << ", " << lenVal << "\n";
        std::string okL = newLabel("span.ok");
        std::string badL = newLabel("span.oob");
        out_ << "  br i1 " << inB << ", label %" << okL << ", label %" << badL << ", !prof !0\n";
        out_ << badL << ":\n";
        out_ << "  call void @hphl_bounds_check(i64 " << index64 << ", i64 " << lenVal << ")\n";
        out_ << "  unreachable\n";
        out_ << okL << ":\n";
        base = newTemp();
        out_ << "  " << base << " = extractvalue { ptr, i64 } " << obj << ", 0\n";
        stride = sem_.spanElemStrideOf(*idx->object->type.elem);
        if (stride <= 0) stride = 8;
      }
      // sub-array (int[2][2]): local/heap = ponteiro (8 bytes); global = linha
      // contígua (packed [N x i8])
      std::string scaledIdx = newTemp();
      out_ << "  " << scaledIdx << " = mul nsw i64 " << index64 << ", " << stride << "\n";
      std::string ptrTmp = newTemp();
      out_ << "  " << ptrTmp << " = getelementptr inbounds i8, ptr " << llvmInstrOperand(base, "ptr")
           << ", i64 " << scaledIdx << "\n";
      bool isListIdx = (idx->object->type.kind == Type::Kind::List && idx->object->type.elem) || idx->isListBuffer;
      if ((isListIdx || idx->object->type.kind == Type::Kind::Span) && sem_.isContiguousStruct(idx->type)) {
        out_ << "  call void @llvm.memmove.p0.p0.i64(ptr " << ptrTmp << ", ptr "
             << value << ", i64 " << stride << ", i1 false)\n";
        return value;
      }
      if (isListIdx && isAggregateLlvmType(targetType)) {
        std::string boxed = extendToI64(value, idx->type);
        out_ << "  store i64 " << boxed << ", ptr " << ptrTmp << ", align 8\n";
        emitWriteBarrier(base, ptrTmp);
        return value;
      }
      // Elemento de array FIXED, list<T> ou Span: o storage tem a largura do C (u32 = 4
      // bytes). Guardar i64 escreveria 8 bytes e PISCARIA no elemento
      // vizinho — e, no fim do array, passaria do fim do bloco.
      bool narrowElem = (idx->object->type.isFixed && idx->object->type.elem) ||
                        (idx->object->type.kind == Type::Kind::Array && idx->object->type.elem) ||
                        isListIdx ||
                        (idx->object->type.kind == Type::Kind::Span && idx->object->type.elem);
      std::string storeTy = targetType;
      int storeAlign = 8;
      if (narrowElem) {
        storeTy = llvmCFieldType(idx->type);
        storeAlign = typeAlignC(idx->type);
        if (storeAlign < 1) storeAlign = 1;
      }
      std::string storeVal = convertForStore(value, actualTypeOf(a->value.get()), storeTy);
      if (isPtrStr(storeTy)) {
        std::string pc = newTemp();
        out_ << "  " << pc << " = bitcast ptr " << ptrTmp << " to " << storeTy << "\n";
        out_ << "  store " << storeTy << " " << storeVal << ", " << ptrTo(storeTy) << " " << pc
             << ", align " << storeAlign << tbaaSuffixFor(storeTy) << "\n";
      } else {
        out_ << "  store " << storeTy << " " << storeVal << ", ptr " << ptrTmp
             << ", align " << storeAlign << tbaaSuffixFor(storeTy) << "\n";
      }
      if (isGcPointerField(idx->type)) {
        if (idx->object->type.kind == Type::Kind::List) {
          emitWriteBarrier(base, ptrTmp);
        } else {
          out_ << "  call void @hphl_write_barrier(ptr " << llvmInstrOperand(base, "ptr")
               << ", ptr " << ptrTmp << ")\n";
        }
      }
    } else if (a->target->kind == HirExprKind::PtrAsOffset) {
      const HirPtrAsOffset* pa = static_cast<const HirPtrAsOffset*>(a->target.get());
      std::string addr = genLValueAddress(pa);
      if (pa->targetType.kind == Type::Kind::Class && isStructType(pa->targetType)) {
        out_ << "  call void @llvm.memcpy.p0.p0.i64(ptr " << addr << ", ptr " << value << ", i64 "
             << sem_.classes().at(pa->targetType.name).size << ", i1 false)\n";
      } else {
        std::string targetType = llvmType(pa->targetType);
        std::string storeVal = convertForStore(value, actualTypeOf(a->value.get()), targetType);
        out_ << "  store " << targetType << " " << storeVal << ", ptr " << addr << ", align 8\n";
      }
      return value;
    } else {
      std::string targetType = llvmType(a->target->type);
      std::string addr = genHirExpr(a->target.get());
      std::string storeVal = convertForStore(value, actualTypeOf(a->value.get()), targetType);
      out_ << "  store " << targetType << " " << storeVal << ", " << ptrTo(targetType)
           << " " << addr << ", align 8\n";
    }
    return value;
  }

  // compound assignment
  std::string targetVal = genHirExpr(a->target.get());
  std::string rhs = genHirExpr(a->value.get());
  std::string lType = llvmType(a->target->type);

  // detect atomic target
  bool tAtomic = false;
  MemoryOrder tOrder = MemoryOrder::SeqCst;
  if (a->target->kind == HirExprKind::Var) {
    auto* v = static_cast<const HirVar*>(a->target.get());
    tAtomic = v->atomic;
    tOrder = v->memoryOrder;
  } else if (a->target->kind == HirExprKind::Member) {
    auto* m = static_cast<const HirMember*>(a->target.get());
    tAtomic = m->fieldAtomic;
    tOrder = m->memoryOrder;
  }

  std::string atomicOp;
  switch (a->op) {
    case AssignOp::Add: atomicOp = "add"; break;
    case AssignOp::Sub: atomicOp = "add"; break;
    default: break;
  }

  if (tAtomic && !atomicOp.empty()) {
    // atomicrmw for i32 atomics (add/sub/and/or/xor)
    std::string addr;
    if (a->target->kind == HirExprKind::Var) {
      const HirVar* v = static_cast<const HirVar*>(a->target.get());
      if (v->isGlobal) {
        std::string gname = v->label.empty() ? v->name : v->label;
        if (tlsOffsets_.count(gname)) addr = tlsAddr(gname); // threadlocal
        else addr = "@" + gname;
      } else {
        addr = ensureLocalSlot(v->name, v->type);
      }
    } else if (a->target->kind == HirExprKind::Member) {
      const HirMember* m = static_cast<const HirMember*>(a->target.get());
      std::string obj = genHirExpr(m->object.get());
      std::string objTy = llvmType(m->object->type);
      // Atribuir em campo de objeto nulo: mesmo ACCESS VIOLATION, agora com
      // arquivo:linha.
      emitNullCheck(obj, m->member.empty() ? std::string("campo") : m->member);
      int off = m->fieldOffset;
      if (off < 0) off = 0;
      std::string ptr = newTemp();
      out_ << "  " << ptr << " = getelementptr inbounds i8, ptr " << llvmInstrOperand(obj, objTy) << ", i64 " << off << "\n";
      addr = ptr;
    }
    std::string rhsAdj = rhs;
    if (a->op == AssignOp::Sub) {
      std::string neg = newTemp();
      out_ << "  " << neg << " = sub " << lType << " 0, " << extendToMatch(rhs, actualTypeOf(a->value.get()), lType) << "\n";
      rhsAdj = neg;
    }
    std::string rmw = newTemp();
    out_ << "  " << rmw << " = atomicrmw " << atomicOp << " " << ptrTo(lType) << " " << addr << ", " << lType << " " << rhsAdj << " " << llvmMemoryOrder(tOrder) << "\n";
    return rmw;
  }

  BinOp binOp = BinOp::Add;
  switch (a->op) {
    case AssignOp::Add: binOp = BinOp::Add; break;
    case AssignOp::Sub: binOp = BinOp::Sub; break;
    case AssignOp::Mul: binOp = BinOp::Mul; break;
    case AssignOp::Div: binOp = BinOp::Div; break;
    case AssignOp::Mod: binOp = BinOp::Mod; break;
    default: binOp = BinOp::Add; break;
  }
  std::string opStr = llvmBinOp(binOp, a->target->type);
  std::string result = newTemp();
  std::string rhsFixed = extendToMatch(rhs, actualTypeOf(a->value.get()), lType);
  // x /= 0 e x %= 0: mesma armadilha indefinida da divisão normal.
  if ((binOp == BinOp::Div || binOp == BinOp::Mod) &&
      a->target->type.kind != Type::Kind::Float) {
    emitDivZeroCheck(rhsFixed, lType, binOp == BinOp::Mod);
  }
  out_ << "  " << result << " = " << opStr << " " << lType << " " << targetVal << ", " << rhsFixed << "\n";
  result = applyOverflowPolicy(result, a->target->type);

  // store result to target
  if (a->target->kind == HirExprKind::Var) {
    const HirVar* v = static_cast<const HirVar*>(a->target.get());
    if (v->isThisField) {
      std::string bytePtr = genThisFieldPtr(v->thisFieldOffset);
      if (isPtrStr(lType)) {
        std::string pc = newTemp();
        out_ << "  " << pc << " = bitcast ptr " << bytePtr << " to " << lType << "\n";
        out_ << "  store " << lType << " " << result << ", " << ptrTo(lType) << " " << pc << ", align 8\n";
      } else {
        out_ << "  store " << lType << " " << result << ", ptr " << bytePtr << ", align 8\n";
      }
    } else if (v->isGlobal) {
      std::string gname = v->label.empty() ? v->name : v->label;
      if (tlsOffsets_.count(gname)) {
        std::string addr = tlsAddr(gname);
        out_ << "  store " << lType << " " << result << ", ptr " << addr << ", align 8\n";
      } else {
        out_ << "  store " << lType << " " << result << ", " << ptrTo(lType) << " @"
             << gname << ", align 8\n";
      }
    } else {
      std::string slot = ensureLocalSlot(v->name, v->type);
      bool isRefSlot = false;
      if (slot.size() > 2 && slot[0] == '%') {
        auto d = slot.find('.');
        if (d != std::string::npos && d + 2 < slot.size() && slot[d + 2] == 's') {
          isRefSlot = true;
        }
      }
      if (isRefSlot) {
        std::string innerPtr = newTemp();
        out_ << "  " << innerPtr << " = load ptr, ptr " << slot << ", align 8\n";
        out_ << "  store " << lType << " " << result << ", ptr " << innerPtr << ", align 8\n";
      } else {
        out_ << "  store " << lType << " " << result << ", " << ptrTo(lType) << " "
             << slot << ", align 8\n";
        // F2.4 debug: espelho do local (ref slots já espelhados no prólogo)
        dbgMirrorStore(v->name, result, a->target->type);
      }
    }
  } else if (a->target->kind == HirExprKind::Member ||
             a->target->kind == HirExprKind::Index ||
             a->target->kind == HirExprKind::PtrAsOffset) {
    if (a->target->kind == HirExprKind::Member && static_cast<const HirMember*>(a->target.get())->isSoaField) {
      std::string addr = genLValueAddress(a->target.get());
      std::string fTy = llvmFieldType(a->target->type);
      std::string convVal = convertForStore(result, a->target->type, fTy);
      int align = typeAlignC(a->target->type);
      if (align <= 0) align = 1;
      out_ << "  store " << fTy << " " << convVal << ", ptr " << addr << ", align " << align << "\n";
      return convVal;
    }
    std::string addr = genLValueAddress(a->target.get());
    std::string storeTy = lType;
    int storeAlign = 8;
    if (a->target->kind == HirExprKind::Index) {
      const HirIndex* ix = static_cast<const HirIndex*>(a->target.get());
      bool narrow = (ix->object && (ix->object->type.isFixed ||
                                    ix->object->type.kind == Type::Kind::Array ||
                                    ix->object->type.kind == Type::Kind::List ||
                                    ix->object->type.kind == Type::Kind::Span)) ||
                    ix->isListBuffer;
      if (narrow) {
        storeTy = llvmCFieldType(ix->type);
        storeAlign = typeAlignC(ix->type);
        if (storeAlign < 1) storeAlign = 1;
      }
    }
    std::string convVal = convertForStore(result, a->target->type, storeTy);
    out_ << "  store " << storeTy << " " << convVal << ", ptr " << addr << ", align " << storeAlign << "\n";
  }
  return result;
}

std::string Irgen::genHirCast(const HirCast* cs) {
  std::string src = genHirExpr(cs->operand.get());
  std::string srcTy = llvmType(cs->operand->type);
  std::string dstTy = llvmType(cs->target);
  Type srcT = cs->operand->type;
  Type dstT = cs->target;

  if (srcTy == dstTy) return src;

  std::string tmp = newTemp();
  // int to int
  if (srcT.kind == Type::Kind::Int || srcT.kind == Type::Kind::UInt || srcT.kind == Type::Kind::Bool || srcT.kind == Type::Kind::Char) {
    if (dstT.kind == Type::Kind::Int || dstT.kind == Type::Kind::UInt || dstT.kind == Type::Kind::Bool || dstT.kind == Type::Kind::Char) {
      auto intBitsOf = [](const std::string& ty) -> int {
        if (ty == "i1") return 1;
        if (ty == "i8") return 8;
        if (ty == "i16") return 16;
        if (ty == "i32") return 32;
        if (ty == "i64") return 64;
        if (ty == "i128") return 128;
        return 0;
      };
      int srcBits = intBitsOf(srcTy);
      int dstBits = intBitsOf(dstTy);
      if (srcBits > 0 && dstBits > 0) {
        if (dstBits > srcBits) {
          if (srcT.kind == Type::Kind::UInt || srcT.kind == Type::Kind::Char || srcT.kind == Type::Kind::Bool)
            out_ << "  " << tmp << " = zext " << srcTy << " " << src << " to " << dstTy << "\n";
          else
            out_ << "  " << tmp << " = sext " << srcTy << " " << src << " to " << dstTy << "\n";
        } else if (dstBits < srcBits) {
          out_ << "  " << tmp << " = trunc " << srcTy << " " << src << " to " << dstTy << "\n";
        } else {
          out_ << "  " << tmp << " = bitcast " << srcTy << " " << src << " to " << dstTy << "\n";
        }
        return tmp;
      }
    }
  }
  // float to float
  if (srcT.kind == Type::Kind::Float && dstT.kind == Type::Kind::Float) {
    if (srcTy == "double" && dstTy == "float")
      out_ << "  " << tmp << " = fptrunc " << srcTy << " " << src << " to " << dstTy << "\n";
    else if (srcTy == "float" && dstTy == "double")
      out_ << "  " << tmp << " = fpext " << srcTy << " " << src << " to " << dstTy << "\n";
    else if (dstT.bits > srcT.bits && srcT.bits > 0)
      out_ << "  " << tmp << " = fpext " << srcTy << " " << src << " to " << dstTy << "\n";
    else if (dstT.bits < srcT.bits && dstT.bits > 0)
      out_ << "  " << tmp << " = fptrunc " << srcTy << " " << src << " to " << dstTy << "\n";
    else
      out_ << "  " << tmp << " = bitcast " << srcTy << " " << src << " to " << dstTy << "\n";
    return tmp;
  }
  // int to float
  if ((srcT.kind == Type::Kind::Int || srcT.kind == Type::Kind::UInt) && dstT.kind == Type::Kind::Float) {
    if (srcT.kind == Type::Kind::UInt)
      out_ << "  " << tmp << " = uitofp " << srcTy << " " << src << " to " << dstTy << "\n";
    else
      out_ << "  " << tmp << " = sitofp " << srcTy << " " << src << " to " << dstTy << "\n";
    return tmp;
  }
  // float to int
  if (srcT.kind == Type::Kind::Float && (dstT.kind == Type::Kind::Int || dstT.kind == Type::Kind::UInt)) {
    std::string instr = (dstT.kind == Type::Kind::UInt) ? "fptoui" : "fptosi";
    out_ << "  " << tmp << " = " << instr << " " << srcTy << " " << src << " to " << dstTy << "\n";
    return tmp;
  }
  // pointer to int
  if (srcT.isPointer() && (dstT.kind == Type::Kind::Int || dstT.kind == Type::Kind::UInt)) {
    out_ << "  " << tmp << " = ptrtoint " << srcTy << " " << src << " to " << dstTy << "\n";
    return tmp;
  }
  // int to pointer
  if ((srcT.kind == Type::Kind::Int || srcT.kind == Type::Kind::UInt) && dstT.isPointer()) {
    out_ << "  " << tmp << " = inttoptr " << srcTy << " " << src << " to " << dstTy << "\n";
    return tmp;
  }
  // pointer to pointer, or fallback
  out_ << "  " << tmp << " = bitcast " << srcTy << " " << src << " to " << dstTy << "\n";
  return tmp;
}


std::string Irgen::convertForStore(const std::string& v, const Type& srcT, const std::string& dstTy) {
  // `null` é a constante de ponteiro. Quando o slot de destino é um inteiro
  // (enum rico é um handle i64), o valor nulo precisa virar 0. Sem isto sai
  // `store i64 null` e o LLVM rejeita com "null must be a pointer type"
  // (default de temp de match, por exemplo). Option/Result já são ponteiros
  // para a célula, então `null` continua `null`.
  if (v == "null") {
    if (isPtrStr(dstTy)) return "null";
    if (isAggregateLlvmType(dstTy)) return "zeroinitializer";
    if (dstTy == "double" || dstTy == "float") return "0.0";
    return "0";
  }
  std::string srcTy = llvmType(srcT);
  if (isConstantOperand(v)) {
    bool isPtrDst = isPtrStr(dstTy);
    // M11-prep: constante em destino FLOAT — o literal precisa de forma de
    // ponto flutuante (`store double 0.0`, não `store double 0`)
    if (dstTy == "double" || dstTy == "float") {
      std::string num = v;
      if (num.find(' ') != std::string::npos)
        num = num.substr(num.find(' ') + 1);
      if (num == "null") return "null";
      if (num.find('.') == std::string::npos && num.find('e') == std::string::npos)
        num += ".0";
      return num;
    }
    if (v.find(' ') != std::string::npos) {
      std::string num = v.substr(v.find(' ') + 1);
      if (isPtrDst && (num == "0" || num == "-0")) return "null";
      // M32: inteiro nao-nulo para destino `ptr` (ex.: `r.p = 777`).
      // `store ptr 777` e invalido ("integer constant must have integer
      // type"); o endereco cru vira `inttoptr`. O x64 aceita o imediato,
      // entao sem isto o programa compilava la e quebrava aqui.
      // So vale para literal numerico: `null`, SSA ou valor ja tipado
      // passam direto, senao `inttoptr (i64 null to ptr)` quebrava o resto
      // da suite ("null must be a pointer type").
      if (isPtrDst && !num.empty() &&
          (isdigit((unsigned char)num[0]) ||
           ((num[0] == '-' || num[0] == '+') && num.size() > 1 &&
            isdigit((unsigned char)num[1]))))
        return "inttoptr (i64 " + num + " to ptr)";
      return num;
    }
    if (isPtrDst && (v == "0" || v == "-0")) return "null";
    if (isPtrDst && !v.empty() &&
        (isdigit((unsigned char)v[0]) ||
         ((v[0] == '-' || v[0] == '+') && v.size() > 1 &&
          isdigit((unsigned char)v[1]))))
      return "inttoptr (i64 " + v + " to ptr)";
    return v;
  }
  if (srcTy == dstTy) return v;
  if (dstTy == "{ ptr, i64 }" && srcT.kind != Type::Kind::Span) {
    if (srcT.kind == Type::Kind::Array) {
      std::string s0 = newTemp();
      out_ << "  " << s0 << " = insertvalue { ptr, i64 } undef, ptr " << v << ", 0\n";
      std::string s1 = newTemp();
      out_ << "  " << s1 << " = insertvalue { ptr, i64 } " << s0 << ", i64 " << srcT.arraySize << ", 1\n";
      return s1;
    }
    if (srcT.kind == Type::Kind::List) {
      emitNullCheck(v, "list");
      std::string itemsSlot = newTemp();
      out_ << "  " << itemsSlot << " = getelementptr inbounds i8, ptr " << v << ", i64 16\n";
      std::string d = newTemp();
      out_ << "  " << d << " = load ptr, ptr " << itemsSlot << ", align 8, !tbaa !24\n";
      std::string n = newTemp();
      out_ << "  " << n << " = load i64, ptr " << v << ", align 8, !tbaa !24\n";
      std::string s0 = newTemp();
      out_ << "  " << s0 << " = insertvalue { ptr, i64 } undef, ptr " << d << ", 0\n";
      std::string s1 = newTemp();
      out_ << "  " << s1 << " = insertvalue { ptr, i64 } " << s0 << ", i64 " << n << ", 1\n";
      return s1;
    }
  }
  std::string tmp = newTemp();
  bool srcPtr = isPtrStr(srcTy);
  bool dstPtr = isPtrStr(dstTy);
  if (srcPtr && dstPtr) return v;  // ponteiros opacos (LLVM 22): sem cast
  if (srcPtr && !dstPtr) {
    out_ << "  " << tmp << " = ptrtoint " << srcTy << " " << v << " to " << dstTy << "\n";
    return tmp;
  }
  if (!srcPtr && dstPtr) {
    out_ << "  " << tmp << " = inttoptr " << srcTy << " " << v << " to " << dstTy << "\n";
    return tmp;
  }
  if (srcT.kind == Type::Kind::Float) {
    if (dstTy == "float" || dstTy == "double") {
      if ((dstTy == "double" && srcTy == "float") || (dstTy == "float" && srcTy == "double")) {
        std::string instr = (dstTy == "double") ? "fpext" : "fptrunc";
        out_ << "  " << tmp << " = " << instr << " " << srcTy << " " << v << " to " << dstTy << "\n";
      } else {
        out_ << "  " << tmp << " = bitcast " << srcTy << " " << v << " to " << dstTy << "\n";
      }
      return tmp;
    }
    out_ << "  " << tmp << " = fptosi " << srcTy << " " << v << " to " << dstTy << "\n";
    return tmp;
  }
  bool srcIs64 = (srcTy == "i64");
  bool dstIs32 = (dstTy == "i32");
  bool dstIs16 = (dstTy == "i16");
  bool dstIs8  = (dstTy == "i8");
  // M11-bench: inteiro → float NUNCA é trunc — é sitofp/uitofp
  if ((dstTy == "double" || dstTy == "float") && srcT.isInteger() &&
      !isConstantOperand(v)) {
    std::string instr = (srcT.kind == Type::Kind::UInt) ? "uitofp" : "sitofp";
    out_ << "  " << tmp << " = " << instr << " " << srcTy << " " << v << " to "
         << dstTy << "\n";
    return tmp;
  }
  if (srcIs64 && (dstIs32 || dstIs16 || dstIs8)) {
    out_ << "  " << tmp << " = trunc " << srcTy << " " << v << " to " << dstTy << "\n";
    return tmp;
  }
  bool dstIsInt = dstTy == "i64" || dstTy == "i32" || dstTy == "i16" || dstTy == "i8";
  if (dstIsInt && !srcPtr && (srcT.kind == Type::Kind::Int || srcT.kind == Type::Kind::UInt ||
      srcT.kind == Type::Kind::Bool || srcT.kind == Type::Kind::Char)) {
    std::string instr = (srcT.kind == Type::Kind::UInt) ? "zext" : "sext";
    out_ << "  " << tmp << " = " << instr << " " << srcTy << " " << v << " to " << dstTy << "\n";
    return tmp;
  }
  out_ << "  " << tmp << " = trunc " << srcTy << " " << v << " to " << dstTy << "\n";
  return tmp;
}

// estende um valor para o tipo LLVM do destino (compostos/atribuições):
// constantes são aceitas direto (LLVM infere o tipo); registradores menores
// são sext/zext; ponteiros opacos não precisam de cast
std::string Irgen::extendToMatch(const std::string& v, const Type& srcT,
                                 const std::string& dstTy) {
  std::string srcTy = llvmType(srcT);
  if (srcTy == dstTy) return v;
  if (dstTy == "{ ptr, i64 }" && srcT.kind != Type::Kind::Span) {
    if (srcT.kind == Type::Kind::Array) {
      std::string s0 = newTemp();
      out_ << "  " << s0 << " = insertvalue { ptr, i64 } undef, ptr " << v << ", 0\n";
      std::string s1 = newTemp();
      out_ << "  " << s1 << " = insertvalue { ptr, i64 } " << s0 << ", i64 " << srcT.arraySize << ", 1\n";
      return s1;
    }
    if (srcT.kind == Type::Kind::List) {
      emitNullCheck(v, "list");
      std::string itemsSlot = newTemp();
      out_ << "  " << itemsSlot << " = getelementptr inbounds i8, ptr " << v << ", i64 16\n";
      std::string d = newTemp();
      out_ << "  " << d << " = load ptr, ptr " << itemsSlot << ", align 8, !tbaa !24\n";
      std::string n = newTemp();
      out_ << "  " << n << " = load i64, ptr " << v << ", align 8, !tbaa !24\n";
      std::string s0 = newTemp();
      out_ << "  " << s0 << " = insertvalue { ptr, i64 } undef, ptr " << d << ", 0\n";
      std::string s1 = newTemp();
      out_ << "  " << s1 << " = insertvalue { ptr, i64 } " << s0 << ", i64 " << n << ", 1\n";
      return s1;
    }
  }
  if (isConstantOperand(v)) return v;
  bool srcPtr = isPtrStr(srcTy);
  bool dstPtr = isPtrStr(dstTy);
  if (srcPtr || dstPtr) return v;
  std::string tmp = newTemp();
  if (srcT.kind == Type::Kind::Float) {
    if (dstTy == "double" && srcTy == "float") {
      out_ << "  " << tmp << " = fpext " << srcTy << " " << v << " to " << dstTy << "\n";
    } else {
      out_ << "  " << tmp << " = fptrunc " << srcTy << " " << v << " to " << dstTy << "\n";
    }
    return tmp;
  }
  if (srcT.kind == Type::Kind::Int || srcT.kind == Type::Kind::UInt ||
      srcT.kind == Type::Kind::Bool || srcT.kind == Type::Kind::Char) {
    std::string instr = srcT.kind == Type::Kind::UInt ? "zext" : "sext";
    out_ << "  " << tmp << " = " << instr << " " << srcTy << " " << v << " to " << dstTy << "\n";
    return tmp;
  }
  return v;
}


std::string Irgen::applyOverflowPolicy(const std::string& val, const Type& t) {
  if (t.kind != Type::Kind::Int && t.kind != Type::Kind::UInt) return val;
  int W = t.bits == 0 ? 64 : t.bits;
  if (W >= 64) return val;
  if (t.policy == OverflowPolicy::Default || t.policy == OverflowPolicy::Fixed ||
      t.policy == OverflowPolicy::Promote) {
    return val;
  }
  bool uns = t.kind == Type::Kind::UInt;
  std::string instr = uns ? "zext" : "sext";
  if (t.policy == OverflowPolicy::Wrap) {
    std::string truncated = newTemp();
    std::string extended = newTemp();
    out_ << "  " << truncated << " = trunc i64 " << val << " to i" << W << "\n";
    out_ << "  " << extended << " = " << instr << " i" << W << " " << truncated
         << " to i64\n";
    return extended;
  }
  if (t.policy == OverflowPolicy::Checked) {
    long long minV = uns ? 0 : -(1LL << (W - 1));
    long long maxV = uns ? (1LL << W) - 1 : (1LL << (W - 1)) - 1;
    // hphl_overflow_check é void: panica se fora da faixa; o valor passa
    out_ << "  call void @hphl_overflow_check(i64 " << val << ", i64 "
         << minV << ", i64 " << maxV << ")\n";
    return val;
  }
  // saturate: clamp no intervalo [minV, maxV]
  long long minV = uns ? 0 : -(1LL << (W - 1));
  long long maxV = uns ? (1LL << W) - 1 : (1LL << (W - 1)) - 1;
  std::string clamped = newTemp();
  out_ << "  " << clamped << " = icmp " << (uns ? "ult" : "slt") << " i64 " << val
       << ", " << minV << "\n";
  std::string selMin = newTemp();
  out_ << "  " << selMin << " = select i1 " << clamped << ", i64 " << minV << ", i64 "
       << val << "\n";
  std::string clamped2 = newTemp();
  out_ << "  " << clamped2 << " = icmp " << (uns ? "ugt" : "sgt") << " i64 " << val
       << ", " << maxV << "\n";
  std::string result = newTemp();
  out_ << "  " << result << " = select i1 " << clamped2 << ", i64 " << maxV
       << ", i64 " << selMin << "\n";
  return result;
}


std::string Irgen::genHirNew(const HirNew* n) {
  if (n->isChannel) {
    // `new channel<T>(cap)` — builtin do runtime (espelha genHirNew do x64)
    std::string tmp = newTemp();
    out_ << "  " << tmp << " = call noalias ptr @hphl_channel_new(i64 " << n->channelCapacity << ")\n";
    return tmp;
  }
  if (n->isList) {
    // `new list<T>()` / `new list<T>(cap)` — espelha genHirNew do x64
    long long elemSz = n->type.elem ? sem_.listElemSizeOf(*n->type.elem) : 8;
    long long scan = n->type.elem ? (sem_.listScanOf(*n->type.elem) ? 1 : 0) : 1;
    if (n->args.empty()) {
      std::string h = newTemp();
      out_ << "  " << h << " = call noalias ptr @hphl_list_new_elem(i64 " << elemSz
           << ", i64 " << scan << ")\n";
      return h;
    }
    std::string cap = genHirExpr(n->args[0].get());
    std::string cap64 = extendToI64(cap, n->args[0]->type);
    std::string h = newTemp();
    out_ << "  " << h << " = call noalias ptr @hphl_list_with_cap_elem(i64 "
         << cap64 << ", i64 " << elemSz << ", i64 " << scan << ")\n";
    return h;
  }
  if (n->isMap) {
    Type kt = n->type.elem ? *n->type.elem : Type::makeInt(64);
    Type vt = n->type.elem2 ? *n->type.elem2 : Type::makeInt(64);
    std::string h = newTemp();
    out_ << "  " << h << " = call noalias ptr @hphl_map_new_typed(i64 "
         << collElemSize(kt) << ", i64 " << collElemSize(vt) << ", i64 "
         << collMapFlags(kt, vt) << ")\n";
    return h;
  }
  if (n->isSet) {
    Type et = n->type.elem ? *n->type.elem : Type::makeInt(64);
    std::string h = newTemp();
    out_ << "  " << h << " = call noalias ptr @hphl_set_new_typed(i64 "
         << collElemSize(et) << ", i64 " << collSetFlags(et) << ")\n";
    return h;
  }
  if (n->isArrayNew) {
    // `new T[N]` — bloco heap zerado RASTREADO (x64 usa hphl_shared_alloc;
    // aqui era calloc cru, sem GC — M33/v2 Fase 1)
    Type et = (n->type.elem) ? *n->type.elem : Type::makeInt(32);
    long long bytes = n->arraySize * (long long)typeSize(et);
    std::string h = newTemp();
    out_ << "  " << h << " = call noalias ptr @hphl_shared_alloc(i64 " << bytes << ")\n";
    return h;
  }
  // aloca o bloco do objeto RASTREADO (M33/v2 Fase 1: era calloc cru, sem
  // GC — agora hphl_shared_alloc_typed como o x64; fallback calloc p/ classe
  // sem descritor, mesma regra do x64) e chama o ctor
  // (método: `this` é o primeiro argumento ABI, ver genFunction)
  auto& ci = sem_.classes().at(n->className);
  std::string raw = newTemp();
  auto idit = classIds_.find(n->className);
  if (ci.decl && ci.decl->isStruct) {
    raw = emitAllocaBytes(ci.size);
  } else if (canStackPromoteNew(n)) {
    // v2 MEM-008: Escape Analysis promove objeto nao-escapante para stack alloca (0 heap allocs!)
    raw = emitAllocaBytes((size_t)ci.size);
    out_ << "  call void @llvm.memset.p0.i64(ptr align 8 " << raw
         << ", i8 0, i64 " << ci.size << ", i1 false)\n";
  } else if (idit != classIds_.end() && idit->second > 0) {
    out_ << "  " << raw << " = call noalias ptr @hphl_shared_alloc_typed(i64 "
         << ci.size << ", i32 " << idit->second << ")\n";
  } else {
    out_ << "  " << raw << " = call noalias ptr @hphl_shared_alloc(i64 " << ci.size << ")\n";
  }
  if (ci.hasVptr && !sem_.vslots().empty())
    out_ << "  store ptr @\"Lvt_" << n->className << "\", ptr " << raw << ", align 8\n"; // M10: vptr
  // M32: materializa os campos struct do objeto recem-alocado.
  //
  // `new R()` aloca o bloco zerado, mas um campo do tipo STRUCT e um PONTEIRO
  // para o bloco do struct. Zerado, ele fica NULO. Mesma classe de bug que o
  // x64 tinha (corrigido em genHirNew la): `class R { Ctx vk; }` + `r.vk.a`
  // dava NullReferenceError no llvm e ACCESS VIOLATION no x64.
  emitStructFieldsInitIr(raw, n->className, 0);
  std::string obj = newTemp();
    out_ << "  " << obj << " = bitcast ptr " << raw << " to ptr\n";
  if (n->ctor) {
    std::string ctorName = fnLabel(n->ctor);
    std::string args;
    args += llvmCallOperand(obj, llvmType(Type::makeClass(n->className)));
    for (size_t i = 0; i < n->args.size(); i++) {
      std::string arg = genHirExpr(n->args[i].get());
      if (!args.empty()) args += ", ";
      std::string argType;
      if (i < n->ctor->params.size()) {
        argType = llvmType(n->ctor->params[i]->type);
        if (isStructType(n->ctor->params[i]->type) &&
            !n->ctor->params[i]->byIn &&
            !isFreshAlloc(n->args[i].get())) {
          arg = genStructStackCopy(n->ctor->params[i]->type, arg);
        }
        // FFI v2 fix: arg int p/ param float do ctor - converte
        if (n->ctor->params[i]->type.kind == Type::Kind::Float &&
            n->args[i]->type.kind != Type::Kind::Float)
          arg = convertForStore(arg, n->args[i]->type, argType);
        // Coercao do bool (a comparacao produz i1, o parametro bool e i8).
        // Sem isto, `new Foo(x == 1)` e `new Foo(false)` quebravam no LLVM.
        arg = this->coerceBoolArg(arg, n->args[i].get(),
                                  n->ctor->params[i]->type);
      } else {
        argType = llvmType(n->args[i]->type);
      }
      args += llvmCallOperand(arg, argType);
    }
    out_ << "  call void " << ctorName << "(" << args << ")\n";
  }
  return obj;
}

// M33/v2 Fase 1 (LLVM+GC) — espelho de Codegen::isGcPointer/emitClassDesc:
// mesma classificacao, mesma ordem, mesmas regras de skip → mesmos classIds.
bool Irgen::isGcPointerField(const Type& t) {
  /* Struct agora e' alocado no heap rastreado por hphl_struct_copy
   * (SCAN_ALL, ver core.c). Um campo/variavel struct guarda um ponteiro GC:
   * precisa entrar na bitmap/roots exatamente como Class. Antes era
   * excluido e o GC liberava o bloco enquanto ainda referenciado. */
  switch (t.kind) {
    case Type::Kind::String:
    case Type::Kind::Class:
    case Type::Kind::Array:
    case Type::Kind::List:
    case Type::Kind::Map:
    case Type::Kind::Set:
    case Type::Kind::Channel:
    case Type::Kind::Task:
      return true;
    case Type::Kind::Option:
      return optionRepr(t) == OptionRepr::PtrNiche && t.elem && isGcPointerField(*t.elem);
    case Type::Kind::Result:
      return false; // rastreado estruturalmente no slot payload (+8)
    case Type::Kind::Func:
      return true;
    // v2: enum simples é escalar (i64); enum rico inline é rastreado estruturalmente;
    // só enum rico boxed (recursivo ou >4 payloads) é ponteiro GC único.
    case Type::Kind::Enum:
      return sem_.isRichEnum(t.name) && inlineRichEnumArity(t.name) == 0;
    default: return false;
  }
}

// M34: mesma classificacao do x64 (Codegen::typeMayHoldRef). Struct e
// representado como Type::Kind::Class neste compilador.
bool Irgen::typeMayHoldRef(const Type& t, int depth) const {
  if (depth > 8) return true;
  switch (t.kind) {
    case Type::Kind::String:
      return true;
    case Type::Kind::Class: {
      if (depth > 0) return true; // campo struct/classe dentro de container e' ponteiro GC no heap
      std::string canon = canonClassName(t.name);
      auto it = sem_.classes().find(canon);
      if (it != sem_.classes().end() && it->second.decl && it->second.decl->isStruct) {
        for (const auto& f : it->second.fields) {
          if (typeMayHoldRef(f.second.first, depth + 1)) return true;
        }
        return false;
      }
      return true;
    }
    case Type::Kind::List:
    case Type::Kind::Map:
    case Type::Kind::Set:
    case Type::Kind::Channel:
    case Type::Kind::Task:
    case Type::Kind::Func:
      return true;
    case Type::Kind::Array:
      return t.elem && typeMayHoldRef(*t.elem, depth + 1);
    case Type::Kind::Tuple:
      for (const auto& el : t.tupleElems)
        if (typeMayHoldRef(el, depth + 1)) return true;
      return false;
    case Type::Kind::Option:
      return t.elem && typeMayHoldRef(*t.elem, depth + 1);
    case Type::Kind::Result:
      return (t.elem && typeMayHoldRef(*t.elem, depth + 1)) ||
             (t.elem2 && typeMayHoldRef(*t.elem2, depth + 1));
    case Type::Kind::Enum: {
      if (!sem_.isRichEnum(t.name)) return false;
      int ar = inlineRichEnumArity(t.name);
      if (ar == 0) return true;
      for (int k = 0; k < ar; k++) {
        if (richEnumSlotMayHoldRef(t.name, k)) return true;
      }
      return false;
    }
    default:
      return false;
  }
}

// M34: tabela de roots permanentes + uma unica chamada no prologue do Main.
// Espelha o x64 emitGlobalRefRoots. Sem isto, um global `list<string>`
// (gWindowDroppedPaths) podia ser coletado e o acesso seguinte lia lixo.
long long Irgen::collElemSize(const Type& t) const {
  if (isStructType(t)) {
    long long sz = structSize(t);
    return sz > 0 ? sz : 8;
  }
  switch (t.kind) {
    case Type::Kind::Bool:
    case Type::Kind::Char:
      return 1;
    case Type::Kind::Int:
    case Type::Kind::UInt:
    case Type::Kind::Float:
      return t.bits > 0 ? ((t.bits + 7) / 8) : 8;
    case Type::Kind::Enum:
      if (!sem_.isRichEnum(t.name)) {
        long long sz = typeSizeC(t);
        return (sz > 0 && sz <= 8) ? sz : 8;
      }
      return 8;
    default:
      return 8;
  }
}

long long Irgen::collMapFlags(const Type& kt, const Type& vt) const {
  long long kind = 0;
  if (kt.kind == Type::Kind::String) kind = 1;
  else if (kt.kind == Type::Kind::Bool) kind = 2;
  else if (kt.kind == Type::Kind::Char) kind = 3;
  else if (isStructType(kt)) kind = 4;
  long long scanK = typeMayHoldRef(kt) ? 1 : 0;
  long long scanV = typeMayHoldRef(vt) ? 1 : 0;
  long long valStruct = isStructType(vt) ? 1 : 0;
  return kind | (scanK << 4) | (scanV << 5) | (valStruct << 6);
}

long long Irgen::collSetFlags(const Type& et) const {
  long long kind = 0;
  if (et.kind == Type::Kind::String) kind = 1;
  else if (et.kind == Type::Kind::Bool) kind = 2;
  else if (et.kind == Type::Kind::Char) kind = 3;
  else if (isStructType(et)) kind = 4;
  long long scanK = typeMayHoldRef(et) ? 1 : 0;
  return kind | (scanK << 4);
}

std::string Irgen::packForCollection(const std::string& val, const HirExpr* expr, const Type& expected) {
  std::string expLlvm = llvmType(expected);
  if (isPtrStr(expLlvm)) {
    if (val == "null" || val == "0") return "0";
    std::string pi = newTemp();
    out_ << "  " << pi << " = ptrtoint ptr " << val << " to i64\n";
    return pi;
  }
  if (expected.kind == Type::Kind::Float) {
    Type actualT = expr ? actualTypeOf(expr) : expected;
    std::string fv = convertForStore(val, actualT, expLlvm);
    if (expLlvm == "float") {
      std::string i32v = newTemp();
      out_ << "  " << i32v << " = bitcast float " << fv << " to i32\n";
      std::string i64v = newTemp();
      out_ << "  " << i64v << " = zext i32 " << i32v << " to i64\n";
      return i64v;
    }
    std::string bc = newTemp();
    out_ << "  " << bc << " = bitcast " << expLlvm << " " << fv << " to i64\n";
    return bc;
  }
  if (expr && exprProducesI1(expr)) {
    std::string z = newTemp();
    out_ << "  " << z << " = zext i1 " << val << " to i64\n";
    return z;
  }
  Type actualT = expr ? actualTypeOf(expr) : expected;
  return extendToI64(val, actualT);
}

std::string Irgen::unpackFromCollection(const std::string& rawI64, const Type& expected) {
  std::string expLlvm = llvmType(expected);
  if (isAggregateLlvmType(expLlvm)) {
    return castPayloadFromI64(rawI64, expected);
  }
  if (isPtrStr(expLlvm)) {
    std::string pc = newTemp();
    out_ << "  " << pc << " = inttoptr i64 " << rawI64 << " to ptr\n";
    return pc;
  }
  if (expected.kind == Type::Kind::Float) {
    if (expLlvm == "float") {
      std::string i32v = newTemp();
      out_ << "  " << i32v << " = trunc i64 " << rawI64 << " to i32\n";
      std::string fc = newTemp();
      out_ << "  " << fc << " = bitcast i32 " << i32v << " to float\n";
      return fc;
    }
    std::string fc = newTemp();
    out_ << "  " << fc << " = bitcast i64 " << rawI64 << " to " << expLlvm << "\n";
    return fc;
  }
  if (expected.kind == Type::Kind::Bool || expected.kind == Type::Kind::Char) {
    std::string tv = newTemp();
    out_ << "  " << tv << " = trunc i64 " << rawI64 << " to i8\n";
    return tv;
  }
  if (expected.kind == Type::Kind::Int && expected.bits > 0 && expected.bits < 64) {
    std::string tv = newTemp();
    out_ << "  " << tv << " = trunc i64 " << rawI64 << " to i" << expected.bits << "\n";
    std::string sv = newTemp();
    out_ << "  " << sv << " = sext i" << expected.bits << " " << tv << " to i64\n";
    return sv;
  }
  if (expected.kind == Type::Kind::Enum && !sem_.isRichEnum(expected.name)) {
    long long sz = typeSizeC(expected);
    if (sz > 0 && sz < 8) {
      int bits = (int)(sz * 8);
      std::string tv = newTemp();
      out_ << "  " << tv << " = trunc i64 " << rawI64 << " to i" << bits << "\n";
      std::string sv = newTemp();
      out_ << "  " << sv << " = sext i" << bits << " " << tv << " to i64\n";
      return sv;
    }
  }
  return rawI64;
}

void Irgen::emitGlobalRoots() {
  std::vector<std::string> entries;
  for (auto* g : sem_.globals()) {
    if (g->storage == StoragePolicy::ThreadLocal) continue;
    // v2 LANG-V2-003: constantes de string dobradas para literal .rodata não apontam para heap GC
    if (g->isConst && g->type.kind == Type::Kind::String && g->init &&
        (g->init->kind == ExprKind::StringLit ||
         (g->init->kind == ExprKind::Comptime && static_cast<ComptimeExpr*>(g->init.get())->isEvaluated) ||
         (g->init->kind == ExprKind::Call && static_cast<CallExpr*>(g->init.get())->folded)))
      continue;
    if (!typeMayHoldRef(g->type) && !(!g->isConst && isStructType(g->type))) continue;
    std::string label = "@.Lg_" + g->name;
    if (g->type.kind == Type::Kind::Array && g->type.elem) {
      long long bytes = globalSizeBytes(g->type);
      long long count = bytes / 8;
      if (count <= 0) count = 1;
      for (long long i = 0; i < count && entries.size() < 1000000; i++) {
        entries.push_back("ptr getelementptr inbounds ([" + std::to_string(bytes) +
                          " x i8], ptr " + label + ", i64 0, i64 " + std::to_string(i * 8) + ")");
      }
    } else if (isAggregateLlvmType(llvmType(g->type))) {
      emitAggregateGlobalRoots(g->type, label, entries);
    } else {
      entries.push_back("ptr " + label);
    }
  }
  if (entries.empty()) { globalRootCount_ = 0; return; }
  if (entries.size() > 1000000) entries.resize(1000000);

  out_ << "@.LgcGlobalRoots = internal global [" << entries.size() << " x ptr] [";
  for (size_t i = 0; i < entries.size(); i++) {
    if (i) out_ << ", ";
    out_ << entries[i];
  }
  out_ << "], align 8\n";
  globalRootCount_ = (int)entries.size();
}

static std::pair<int, int> llvmTypeSizeAlignHelper(const std::string& ty) {
  if (ty == "i1" || ty == "i8") return {1, 1};
  if (ty == "i16" || ty == "half") return {2, 2};
  if (ty == "i32" || ty == "float") return {4, 4};
  if (ty == "i64" || ty == "double" || ty == "ptr") return {8, 8};
  if (ty == "i128" || ty == "fp128") return {16, 16};
  return {8, 8};
}

size_t Irgen::aggregateStorageBytes(const Type& t) {
  if (t.kind == Type::Kind::Span) return 16;
  if (t.kind == Type::Kind::Result) return 16;
  if (t.kind == Type::Kind::Option && optionRepr(t) == OptionRepr::TaggedStruct) {
    if (!t.elem || t.elem->kind == Type::Kind::Void) return 16;
    std::string ety = llvmType(*t.elem);
    size_t esz = isAggregateLlvmType(ety) ? aggregateStorageBytes(*t.elem)
                                          : (size_t)llvmTypeSizeAlignHelper(ety).first;
    return 8 + ((esz + 7) & ~(size_t)7);
  }
  if (t.kind == Type::Kind::Enum) {
    int ar = inlineRichEnumArity(t.name);
    if (ar > 0) return (size_t)((1 + ar) * 8);
  }
  if (t.kind == Type::Kind::Tuple) {
    size_t off = 0, maxA = 1;
    for (const auto& el : t.tupleElems) {
      std::string ety = llvmType(el);
      size_t sz = 8, al = 8;
      if (isAggregateLlvmType(ety)) {
        sz = aggregateStorageBytes(el);
        al = 8;
      } else {
        auto sa = llvmTypeSizeAlignHelper(ety);
        sz = (size_t)sa.first;
        al = (size_t)sa.second;
      }
      if (al > maxA) maxA = al;
      off = (off + al - 1) & ~(al - 1);
      off += sz;
    }
    off = (off + maxA - 1) & ~(maxA - 1);
    return off > 0 ? off : 8;
  }
  return (size_t)std::max(8, typeSize(t));
}

void Irgen::registerGcRootsForSlot(const std::string& slotPtr, const Type& t,
                                   std::ostringstream& targetStream) {
  if (isGcPointerField(t)) {
    gcRootSlots_.push_back(slotPtr);
    return;
  }
  if (t.kind == Type::Kind::Result) {
    if (typeMayHoldRef(t)) {
      std::string gep = "%.gr" + std::to_string(localCounter_++);
      targetStream << "  " << gep << " = getelementptr inbounds { i8, i64 }, ptr "
                   << slotPtr << ", i32 0, i32 1\n";
      gcRootSlots_.push_back(gep);
    }
    return;
  }
  if (t.kind == Type::Kind::Option && optionRepr(t) == OptionRepr::TaggedStruct && t.elem) {
    const Type& el = *t.elem;
    if (isGcPointerField(el) || (isAggregateLlvmType(llvmType(el)) && typeMayHoldRef(el))) {
      std::string optTy = llvmType(t);
      std::string gep = "%.gr" + std::to_string(localCounter_++);
      targetStream << "  " << gep << " = getelementptr inbounds " << optTy
                   << ", ptr " << slotPtr << ", i32 0, i32 1\n";
      registerGcRootsForSlot(gep, el, targetStream);
    }
    return;
  }
  if (t.kind == Type::Kind::Enum) {
    int ar = inlineRichEnumArity(t.name);
    if (ar > 0) {
      std::string ety = llvmType(t);
      for (int k = 0; k < ar; k++) {
        if (richEnumSlotMayHoldRef(t.name, k)) {
          std::string gep = "%.gr" + std::to_string(localCounter_++);
          targetStream << "  " << gep << " = getelementptr inbounds " << ety
                       << ", ptr " << slotPtr << ", i32 0, i32 1, i32 " << k << "\n";
          gcRootSlots_.push_back(gep);
        }
      }
    }
    return;
  }
  if (t.kind == Type::Kind::Tuple) {
    std::string tupTy = llvmType(t);
    for (size_t i = 0; i < t.tupleElems.size(); i++) {
      const Type& el = t.tupleElems[i];
      if (isGcPointerField(el) ||
          (isAggregateLlvmType(llvmType(el)) && typeMayHoldRef(el))) {
        std::string gep = "%.gr" + std::to_string(localCounter_++);
        targetStream << "  " << gep << " = getelementptr inbounds " << tupTy
                     << ", ptr " << slotPtr << ", i32 0, i32 " << i << "\n";
        registerGcRootsForSlot(gep, el, targetStream);
      }
    }
  }
}

void Irgen::markAggregateClassBitmap(const Type& t, int baseOff, int totalSlots,
                                     std::vector<unsigned char>& bm) {
  if (t.kind == Type::Kind::Result) {
    if (typeMayHoldRef(t)) {
      int s = (baseOff + 8) / 8;
      if (s >= 0 && s < totalSlots) bm[s / 8] |= (unsigned char)(1u << (s % 8));
    }
    return;
  }
  if (t.kind == Type::Kind::Option && optionRepr(t) == OptionRepr::TaggedStruct && t.elem) {
    const Type& el = *t.elem;
    std::string ety = llvmType(el);
    int al = isAggregateLlvmType(ety) ? 8 : llvmTypeSizeAlignHelper(ety).second;
    int off = (1 + al - 1) & ~(al - 1);
    if (isGcPointerField(el)) {
      int s = (baseOff + off) / 8;
      if (s >= 0 && s < totalSlots) bm[s / 8] |= (unsigned char)(1u << (s % 8));
    } else if (isAggregateLlvmType(ety)) {
      markAggregateClassBitmap(el, baseOff + off, totalSlots, bm);
    }
    return;
  }
  if (t.kind == Type::Kind::Enum) {
    int ar = inlineRichEnumArity(t.name);
    for (int k = 0; k < ar; k++) {
      if (richEnumSlotMayHoldRef(t.name, k)) {
        int s = (baseOff + 8 * (1 + k)) / 8;
        if (s >= 0 && s < totalSlots) bm[s / 8] |= (unsigned char)(1u << (s % 8));
      }
    }
    return;
  }
  if (t.kind == Type::Kind::Tuple) {
    int off = 0;
    for (const auto& el : t.tupleElems) {
      std::string ety = llvmType(el);
      int sz = 8, al = 8;
      if (isAggregateLlvmType(ety)) {
        sz = (int)aggregateStorageBytes(el);
        al = 8;
      } else {
        auto sa = llvmTypeSizeAlignHelper(ety);
        sz = sa.first;
        al = sa.second;
      }
      off = (off + al - 1) & ~(al - 1);
      if (isGcPointerField(el)) {
        int s = (baseOff + off) / 8;
        if (s >= 0 && s < totalSlots) bm[s / 8] |= (unsigned char)(1u << (s % 8));
      } else if (isAggregateLlvmType(ety)) {
        markAggregateClassBitmap(el, baseOff + off, totalSlots, bm);
      }
      off += sz;
    }
  }
}

void Irgen::emitAggregateGlobalRoots(const Type& t, const std::string& baseExpr,
                                     std::vector<std::string>& outEntries) {
  if (t.kind == Type::Kind::Result) {
    if (typeMayHoldRef(t)) {
      outEntries.push_back("ptr getelementptr inbounds ({ i8, i64 }, ptr " + baseExpr + ", i32 0, i32 1)");
    }
    return;
  }
  if (t.kind == Type::Kind::Option && optionRepr(t) == OptionRepr::TaggedStruct && t.elem) {
    const Type& el = *t.elem;
    if (!isGcPointerField(el) && !(isAggregateLlvmType(llvmType(el)) && typeMayHoldRef(el))) return;
    std::string sub = "getelementptr inbounds (" + llvmType(t) + ", ptr " + baseExpr + ", i32 0, i32 1)";
    if (isGcPointerField(el)) outEntries.push_back("ptr " + sub);
    else emitAggregateGlobalRoots(el, sub, outEntries);
    return;
  }
  if (t.kind == Type::Kind::Enum) {
    int ar = inlineRichEnumArity(t.name);
    if (ar > 0) {
      std::string ety = llvmType(t);
      for (int k = 0; k < ar; k++) {
        if (richEnumSlotMayHoldRef(t.name, k)) {
          outEntries.push_back("ptr getelementptr inbounds (" + ety + ", ptr " + baseExpr +
                               ", i32 0, i32 1, i32 " + std::to_string(k) + ")");
        }
      }
    }
    return;
  }
  if (t.kind == Type::Kind::Tuple) {
    std::string tupTy = llvmType(t);
    for (size_t i = 0; i < t.tupleElems.size(); i++) {
      const Type& el = t.tupleElems[i];
      if (!isGcPointerField(el) && !(isAggregateLlvmType(llvmType(el)) && typeMayHoldRef(el))) continue;
      std::string sub = "getelementptr inbounds (" + tupTy + ", ptr " + baseExpr +
                        ", i32 0, i32 " + std::to_string(i) + ")";
      if (isGcPointerField(el)) {
        outEntries.push_back("ptr " + sub);
      } else {
        emitAggregateGlobalRoots(el, sub, outEntries);
      }
    }
  }
}

void Irgen::ensureClassDescs() {
  if (!classIds_.empty()) return;
  int nextId = 1;
  for (auto& [canon, ci] : sem_.classes()) {
    if (ci.isTemplate || ci.decl->isInterface) continue;
    int sz = ci.size > 0 ? ci.size : 8;
    int slots = (sz + 7) / 8;
    int nbytes = (slots + 7) / 8;
    if (nbytes <= 0) nbytes = 1;
    std::vector<unsigned char> bm(nbytes, 0);
    std::function<void(const std::string&)> walk = [&](const std::string& c) {
      auto it = sem_.classes().find(c);
      if (it == sem_.classes().end()) return;
      const ClassInfo& cci = it->second;
      if (!cci.base.empty()) walk(cci.base);
      for (auto& kv : cci.fields) {
        const Type& ft = kv.second.first;
        int off = kv.second.second;
        if (isAggregateLlvmType(llvmType(ft))) {
          int adjOff = off < 0 ? (sz + off) : off;
          markAggregateClassBitmap(ft, adjOff, slots, bm);
          continue;
        }
        if (!isGcPointerField(ft)) continue;
        int slot = off / 8;
        if (off < 0) slot = (sz + off) / 8;
        if (slot < 0 || slot >= slots) continue;
        // M32 (igual x64): arrays inline de ponteiros marcam cada elemento
        int totalSlots = 1;
        if (ft.kind == Type::Kind::Array) {
          const Type* pe = &ft;
          long long nelems = 1;
          while (pe->kind == Type::Kind::Array && pe->elem) {
            if (pe->arraySize <= 0) { nelems = 1; break; }
            nelems *= pe->arraySize;
            pe = pe->elem.get();
            if (nelems > slots) break;
          }
          if (pe != &ft && nelems > 1 && isGcPointerField(*pe) && typeSize(*pe) == 8) {
            totalSlots = (nelems > slots) ? slots : (int)nelems;
          }
        }
        for (int k = 0; k < totalSlots; k++) {
          int s2 = slot + k;
          if (s2 < 0 || s2 >= slots) break;
          bm[s2 / 8] |= (unsigned char)(1u << (s2 % 8));
        }
      }
    };
    walk(canon);
    classIds_[canon] = nextId++;
    classBitmaps_[canon] = bm;
  }
}

void Irgen::emitClassDescGlobals() {
  if (classIds_.empty()) return;
  out_ << "\n; class descriptors (GC preciso, M33/v2 Fase 1)\n";
  for (auto& [canon, cid] : classIds_) {
    (void)cid;
    auto& bm = classBitmaps_[canon];
    if (bm.empty()) continue;
    out_ << "@\"Lcd_" << canon << "\" = internal constant [" << bm.size() << " x i8] [";
    for (size_t i = 0; i < bm.size(); i++) {
      if (i) out_ << ", ";
      out_ << "i8 " << (int)bm[i];
    }
    out_ << "]\n";
  }
}

void Irgen::emitClassDescInit(std::ostringstream& out) {
  int t = 0;
  for (auto& [canon, cid] : classIds_) {
    auto& bm = classBitmaps_[canon];
    int sz = sem_.classes().at(canon).size;
    int nbytes = (int)bm.size();
    std::string arg = "null";
    if (nbytes > 0) {
      std::string g = "%cdb" + std::to_string(t++);
      out << "  " << g << " = getelementptr [" << nbytes << " x i8], ptr @\"Lcd_"
          << canon << "\", i32 0, i32 0\n";
      arg = g;
    }
    out << "  %cds" << cid << " = call i32 @hphl_set_class_desc(i32 " << sz
         << ", i32 " << nbytes << ", ptr " << arg << ")\n";
  }
  // v2 BUG-V2-033 / LANG-V2-005: `map` e `set` globais sem init são materializados
  // sempre no prologue do main (FORA do loop de globalStructFieldPatches_!).
  for (auto* g : sem_.globals()) {
    if (g->storage == StoragePolicy::ThreadLocal) continue;
    if (g->init) continue;
    if (g->type.kind == Type::Kind::Map) {
      Type kt = g->type.elem ? *g->type.elem : Type::makeInt(64);
      Type vt = g->type.elem2 ? *g->type.elem2 : Type::makeInt(64);
      std::string nt = "%gmi" + std::to_string(t++);
      out << "  " << nt << " = call noalias ptr @hphl_map_new_typed(i64 "
          << collElemSize(kt) << ", i64 " << collElemSize(vt) << ", i64 "
          << collMapFlags(kt, vt) << ")\n";
      out << "  store ptr " << nt << ", ptr @.Lg_" << g->name << ", align 8\n";
    } else if (g->type.kind == Type::Kind::Set) {
      Type et = g->type.elem ? *g->type.elem : Type::makeInt(64);
      std::string nt = "%gsi" + std::to_string(t++);
      out << "  " << nt << " = call noalias ptr @hphl_set_new_typed(i64 "
          << collElemSize(et) << ", i64 " << collSetFlags(et) << ")\n";
      out << "  store ptr " << nt << ", ptr @.Lg_" << g->name << ", align 8\n";
    }
  }
  // M32: ponteiros dos campos struct aninhados dos globais.
  for (const auto& [childBlk, off] : globalStructFieldPatches_) {
    std::string parentBlk = childBlk;
    size_t us = childBlk.rfind('_');
    if (us != std::string::npos) parentBlk = childBlk.substr(0, us);
    long long nbytes = 8;
    {
      auto pit = structBlockSizes_.find(parentBlk);
      if (pit != structBlockSizes_.end()) nbytes = pit->second;
    }

    static int gepTmp = 0;
    std::string tmp = "%gsl" + std::to_string(gepTmp++);
    out << "  " << tmp << " = getelementptr inbounds [" << nbytes << " x i8], ptr "
        << parentBlk << ", i64 0, i64 " << off << "\n";
    out << "  store ptr " << childBlk << ", ptr " << tmp << ", align 8\n";
  }
}

void Irgen::analyzeGcAwareFunctions(const HirProgram& hir) {
  gcAwareFns_.clear();
  callGraph_.clear();

  std::function<void(const HirExpr*, std::set<std::string>&, bool&)> scanExpr;
  std::function<void(const HirStmt*, std::set<std::string>&, bool&)> scanStmt;

  scanExpr = [&](const HirExpr* e, std::set<std::string>& callees, bool& directAlloc) {
    if (!e) return;
    switch (e->kind) {
      case HirExprKind::New: {
        const auto* n = static_cast<const HirNew*>(e);
        if ((sem_.classes().count(n->className) && sem_.classes().at(n->className).decl &&
             sem_.classes().at(n->className).decl->isStruct) ||
            canStackPromoteNew(n)) {
          // Struct ou objeto stack-promoted (emitAllocaBytes) -> nao aloca no heap GC
        } else {
          directAlloc = true;
        }
        for (const auto& arg : n->args) scanExpr(arg.get(), callees, directAlloc);
        break;
      }
      case HirExprKind::Binary: {
        const auto* b = static_cast<const HirBinary*>(e);
        if (b->type.kind == Type::Kind::String && b->op == BinOp::Add) directAlloc = true;
        scanExpr(b->lhs.get(), callees, directAlloc);
        scanExpr(b->rhs.get(), callees, directAlloc);
        if (b->derivedEq) callees.insert(fnLabel(b->derivedEq));
        if (b->derivedCmp) callees.insert(fnLabel(b->derivedCmp));
        break;
      }
      case HirExprKind::Unary: {
        const auto* u = static_cast<const HirUnary*>(e);
        scanExpr(u->operand.get(), callees, directAlloc);
        break;
      }
      case HirExprKind::Member: {
        const auto* m = static_cast<const HirMember*>(e);
        scanExpr(m->object.get(), callees, directAlloc);
        if (m->propGet) callees.insert(fnLabel(m->propGet));
        break;
      }
      case HirExprKind::Index: {
        const auto* idx = static_cast<const HirIndex*>(e);
        scanExpr(idx->object.get(), callees, directAlloc);
        scanExpr(idx->index.get(), callees, directAlloc);
        break;
      }
      case HirExprKind::Assign: {
        const auto* a = static_cast<const HirAssign*>(e);
        scanExpr(a->target.get(), callees, directAlloc);
        scanExpr(a->value.get(), callees, directAlloc);
        break;
      }
      case HirExprKind::Cast: {
        const auto* c = static_cast<const HirCast*>(e);
        scanExpr(c->operand.get(), callees, directAlloc);
        break;
      }
      case HirExprKind::Call: {
        const auto* c = static_cast<const HirCall*>(e);
        if (c->kind == HirCallKind::ListNew || c->kind == HirCallKind::MapPut ||
            c->kind == HirCallKind::MapGet || c->kind == HirCallKind::SetAdd ||
            c->kind == HirCallKind::SetKeyAt ||
            c->kind == HirCallKind::ToStr || c->kind == HirCallKind::Serialize ||
            c->kind == HirCallKind::Indirect ||
            c->kind == HirCallKind::Async || c->kind == HirCallKind::ActorCall ||
            (c->kind == HirCallKind::EnumCtor && inlineRichEnumArity(c->enumCanon) == 0)) {
          directAlloc = true;
        } else if (c->kind == HirCallKind::Runtime) {
          const std::string& rn = c->runtimeName;
          bool isReadOnlyQuery =
              (rn == "hphl_str_len" || rn == "hphl_str_eq" || rn == "hphl_str_cmp" ||
               rn == "hphl_str_index_of" || rn == "hphl_str_last_index_of" ||
               rn == "hphl_str_contains" || rn == "hphl_str_starts" || rn == "hphl_str_ends" ||
               rn == "hphl_str_ord" || rn == "hphl_str_ord_at" ||
               rn == "hphl_list_len" || rn == "hphl_list_data" ||
               rn == "hphl_map_len" || rn == "hphl_map_contains" ||
               rn == "hphl_set_len" || rn == "hphl_set_contains");
          if (!isReadOnlyQuery &&
              (rn.rfind("hphl_shared_alloc", 0) == 0 ||
               rn.rfind("hphl_str_", 0) == 0 ||
               rn.rfind("hphl_list_", 0) == 0 ||
               rn.rfind("hphl_map_", 0) == 0 ||
               rn.rfind("hphl_set_", 0) == 0 ||
               rn.rfind("hphl_tuple_", 0) == 0)) {
            directAlloc = true;
          }
        }
        if (c->resolved) {
          callees.insert(fnLabel(c->resolved));
        } else if (c->kind == HirCallKind::Normal || c->kind == HirCallKind::Indirect) {
          directAlloc = true;
        }
        for (const auto& arg : c->args) {
          scanExpr(arg.get(), callees, directAlloc);
        }
        break;
      }
      case HirExprKind::Lambda: {
        const auto* l = static_cast<const HirLambda*>(e);
        if (!l->captures.empty()) directAlloc = true;
        break;
      }
      case HirExprKind::Spawn:
      case HirExprKind::Await: {
        directAlloc = true;
        break;
      }
      default:
        break;
    }
  };

  scanStmt = [&](const HirStmt* s, std::set<std::string>& callees, bool& directAlloc) {
    if (!s) return;
    switch (s->kind) {
      case HirStmtKind::Block: {
        const auto* b = static_cast<const HirBlock*>(s);
        for (const auto& st : b->stmts) scanStmt(st.get(), callees, directAlloc);
        break;
      }
      case HirStmtKind::ExprStmt: {
        scanExpr(static_cast<const HirExprStmt*>(s)->expr.get(), callees, directAlloc);
        break;
      }
      case HirStmtKind::VarDecl: {
        const auto* vd = static_cast<const HirVarDecl*>(s);
        if (!vd->init && (vd->type.kind == Type::Kind::List || vd->type.kind == Type::Kind::Map ||
                          vd->type.kind == Type::Kind::Set)) {
          directAlloc = true;
        }
        if (vd->type.kind == Type::Kind::Class && !vd->init && !isInterfaceType(vd->type)) {
          if (sem_.classes().count(vd->type.name) && sem_.classes().at(vd->type.name).decl &&
              sem_.classes().at(vd->type.name).decl->isStruct) {
            // Struct on stack (emitAllocaBytes) -> does not allocate from GC heap
          } else {
            directAlloc = true;
          }
        }
        if (vd->init) scanExpr(vd->init.get(), callees, directAlloc);
        break;
      }
      case HirStmtKind::If: {
        const auto* i = static_cast<const HirIf*>(s);
        scanExpr(i->cond.get(), callees, directAlloc);
        scanStmt(i->thenBranch.get(), callees, directAlloc);
        scanStmt(i->elseBranch.get(), callees, directAlloc);
        break;
      }
      case HirStmtKind::While: {
        const auto* w = static_cast<const HirWhile*>(s);
        scanExpr(w->cond.get(), callees, directAlloc);
        scanStmt(w->body.get(), callees, directAlloc);
        break;
      }
      case HirStmtKind::DoWhile: {
        const auto* dw = static_cast<const HirDoWhile*>(s);
        scanStmt(dw->body.get(), callees, directAlloc);
        scanExpr(dw->cond.get(), callees, directAlloc);
        break;
      }
      case HirStmtKind::For: {
        const auto* f = static_cast<const HirFor*>(s);
        scanStmt(f->init.get(), callees, directAlloc);
        scanExpr(f->cond.get(), callees, directAlloc);
        scanStmt(f->body.get(), callees, directAlloc);
        scanExpr(f->step.get(), callees, directAlloc);
        break;
      }
      case HirStmtKind::Return: {
        const auto* r = static_cast<const HirReturn*>(s);
        if (r->value) scanExpr(r->value.get(), callees, directAlloc);
        break;
      }
      case HirStmtKind::Try:
      case HirStmtKind::Throw:
      case HirStmtKind::Scratch:
      case HirStmtKind::Spawn:
      case HirStmtKind::Parallel:
      case HirStmtKind::ParallelForeach:
        directAlloc = true;
        break;
      default:
        break;
    }
  };

  for (const auto& hf : hir.functions) {
    if (!hf.body || !hf.decl) continue;
    std::string fname = fnLabel(hf.decl);
    std::set<std::string> callees;
    bool directAlloc = false;
    scanStmt(hf.body.get(), callees, directAlloc);
    callGraph_[fname] = callees;
    if (directAlloc) {
      gcAwareFns_.insert(fname);
    }
  }

  bool changed = true;
  while (changed) {
    changed = false;
    for (const auto& [caller, callees] : callGraph_) {
      if (gcAwareFns_.count(caller)) continue;
      for (const auto& callee : callees) {
        if (gcAwareFns_.count(callee)) {
          gcAwareFns_.insert(caller);
          changed = true;
          break;
        }
      }
    }
  }
}

bool Irgen::canStackPromoteNew(const HirNew* n) const {
  if (!n || !n->stackPromotable || n->isChannel || n->isList || n->isArrayNew) return false;
  auto cit = sem_.classes().find(n->className);
  if (cit == sem_.classes().end()) return false;
  const ClassInfo& ci = cit->second;
  if (!ci.decl || ci.decl->isStruct || ci.decl->isActor || ci.decl->isInterface) return false;
  if (ci.size <= 0 || ci.size > 4096) return false;
  // Apenas classes sem ponteiros GC no bitmap (zero risco de UAF ou write-barrier em alloca)
  auto bmit = classBitmaps_.find(n->className);
  if (bmit != classBitmaps_.end()) {
    for (unsigned char b : bmit->second) {
      if (b != 0) return false;
    }
  }
  return true;
}

// M33/v2 Fase 2 (LLVM+GC): roots transientes por funcao.
void Irgen::gcFrameBegin() {
  gcRootSlots_.clear();
  stackPromotedVars_.clear();
  volatileSlots_.clear();
}

void Irgen::gcFrameEnd() {
  // v2 MEM-007: elimina totalmente `hphl_gc_frame_push(null, 0)` e `hphl_gc_frame_pop()`
  // quando nenhum slot de root GC foi registrado na funcao — desbloqueia LLVM mem2reg/SROA.
  if (!canGc_) return;
  size_t n = gcRootSlots_.size();
  if (n == 0) return;
  prologue_ << "  %.gcroots = alloca [" << n << " x ptr], align 8\n";
  for (size_t i = 0; i < n; i++) {
    prologue_ << "  %grt" << i << " = getelementptr [" << n << " x ptr], ptr %.gcroots, i32 0, i32 " << i << "\n";
    prologue_ << "  store ptr " << gcRootSlots_[i] << ", ptr %grt" << i << ", align 8\n";
  }
  prologue_ << "  call void @hphl_gc_frame_push(ptr %.gcroots, i32 " << n << ")\n";
}

void Irgen::emitGcPop() {
  if (!canGc_) return;
  out_ << "  ;__HPHL_GC_POP__\n";
}

void Irgen::finalizeGcBody(std::string& body) {
  static const std::string marker = "  ;__HPHL_GC_POP__\n";
  const std::string repl = (canGc_ && !gcRootSlots_.empty())
                               ? "  call void @hphl_gc_frame_pop()\n"
                               : "";
  size_t pos = 0;
  while ((pos = body.find(marker, pos)) != std::string::npos) {
    body.replace(pos, marker.size(), repl);
    pos += repl.size();
  }
}

// M33/v2 Fase 3: scope-end releases
void Irgen::trackLocal(const std::string& name, const std::string& slot,
                       const Type& type, StoragePolicy policy) {
  trackedLocals_.push_back({name, slot, type, policy, false});
}

void Irgen::escapeLocal(const std::string& name) {
  for (auto it = trackedLocals_.rbegin(); it != trackedLocals_.rend(); ++it) {
    if (it->name == name) {
      it->isEscaped = true;
      break;
    }
  }
}

bool Irgen::isFreshListInitHir(const HirExpr* e) const {
  if (!e) return true; // sem init: hphl_list_new
  if (e->kind != HirExprKind::New) return false;
  return static_cast<const HirNew*>(e)->isList;
}

bool Irgen::trackedLocalOwned(const std::string& name) const {
  for (auto it = trackedLocals_.rbegin(); it != trackedLocals_.rend(); ++it)
    if (it->name == name) return !it->isEscaped;
  return false;
}

// ADR: docs/adr/0001-gc-param-roots-and-conditional-list-ownership.md | Issue: docs/issues/001-conditional-list-ownership-gc-fallback.md
void Irgen::markTrackedLocalOwned(const std::string& name) {
  if (branchDepth_ > 0) return;
  for (auto it = trackedLocals_.rbegin(); it != trackedLocals_.rend(); ++it) {
    if (it->name == name) {
      it->isEscaped = false;
      return;
    }
  }
}

void Irgen::markTrackedLocalBorrowed(const std::string& name) {
  escapeLocal(name);
}

void Irgen::emitClassFieldDestructors(const std::string& objPtr, const std::string& className) {
  auto it = sem_.classes().find(className);
  if (it == sem_.classes().end()) return;
  const auto& ci = it->second;
  std::vector<std::pair<std::string, std::pair<Type, int>>> allFields;
  std::function<void(const std::string&)> collect;
  collect = [&](const std::string& cn) {
    auto pit = sem_.classes().find(cn);
    if (pit == sem_.classes().end()) return;
    const auto& parent = pit->second;
    if (!parent.base.empty()) collect(parent.base);
    for (auto& f : parent.fields) allFields.push_back(f);
  };
  if (!ci.base.empty()) collect(ci.base);
  for (auto& f : ci.fields) allFields.push_back(f);

  bool hasContainerFields = false;
  for (auto& f : allFields) {
    if (f.second.first.kind == Type::Kind::List || f.second.first.kind == Type::Kind::Map ||
        f.second.first.kind == Type::Kind::Set) {
      hasContainerFields = true;
      break;
    }
  }
  if (!hasContainerFields) return;

  std::string nullCheck = newTemp();
  out_ << "  " << nullCheck << " = icmp ne ptr " << objPtr << ", null\n";
  std::string dtorLbl = newLabel("dtor.live");
  std::string skipLbl = newLabel("dtor.skip");
  out_ << "  br i1 " << nullCheck << ", label %" << dtorLbl << ", label %" << skipLbl << "\n";
  out_ << dtorLbl << ":\n";
  for (auto& f : allFields) {
    Type ft = f.second.first;
    int offset = f.second.second;
    if (ft.kind == Type::Kind::List) {
      std::string fldPtr = newTemp();
      out_ << "  " << fldPtr << " = getelementptr inbounds i8, ptr " << objPtr
           << ", i64 " << offset << "\n";
      std::string fldVal = newTemp();
      out_ << "  " << fldVal << " = load ptr, ptr " << fldPtr << ", align 8\n";
      out_ << "  call void @hphl_list_free(ptr " << fldVal << ")\n";
    } else if (ft.kind == Type::Kind::Map) {
      std::string fldPtr = newTemp();
      out_ << "  " << fldPtr << " = getelementptr inbounds i8, ptr " << objPtr
           << ", i64 " << offset << "\n";
      std::string fldVal = newTemp();
      out_ << "  " << fldVal << " = load ptr, ptr " << fldPtr << ", align 8\n";
      out_ << "  call void @hphl_map_free(ptr " << fldVal << ")\n";
    } else if (ft.kind == Type::Kind::Set) {
      std::string fldPtr = newTemp();
      out_ << "  " << fldPtr << " = getelementptr inbounds i8, ptr " << objPtr
           << ", i64 " << offset << "\n";
      std::string fldVal = newTemp();
      out_ << "  " << fldVal << " = load ptr, ptr " << fldPtr << ", align 8\n";
      out_ << "  call void @hphl_set_free(ptr " << fldVal << ")\n";
    }
  }
  out_ << "  br label %" << skipLbl << "\n";
  out_ << skipLbl << ":\n";
}

void Irgen::emitScopeReleases(const std::string& excludeName) {
  for (int i = (int)scratchStack_.size() - 1; i >= 0; i--) {
    out_ << "  call void @hphl_scratch_reset(ptr " << scratchStack_[i] << ")\n";
  }
  for (auto it = trackedLocals_.rbegin(); it != trackedLocals_.rend(); ++it) {
    if (it->isEscaped) continue;
    if (!excludeName.empty() && it->name == excludeName) continue;
    std::string p = newTemp();
    out_ << "  " << p << " = load ptr, ptr " << it->slot << ", align 8\n";
    if (it->type.kind == Type::Kind::List) {
      out_ << "  call void @hphl_list_free(ptr " << p << ")\n";
    } else if (it->type.kind == Type::Kind::Map) {
      out_ << "  call void @hphl_map_free(ptr " << p << ")\n";
    } else if (it->type.kind == Type::Kind::Set) {
      out_ << "  call void @hphl_set_free(ptr " << p << ")\n";
    } else if (it->type.kind == Type::Kind::Class) {
      if (!it->type.name.empty()) {
        emitClassFieldDestructors(p, it->type.name);
      }
      out_ << "  call i64 @hphl_shared_release(ptr " << p << ")\n";
    } else if (it->type.kind == Type::Kind::Array) {
      if (it->policy == StoragePolicy::Pool) {
        out_ << "  call void @hphl_pool_free(ptr " << p << ", i64 " << typeSize(it->type) << ")\n";
      } else if (it->policy == StoragePolicy::Shared) {
        out_ << "  call i64 @hphl_shared_release(ptr " << p << ")\n";
      } else {
        out_ << "  call void @free(ptr " << p << ")\n";
      }
    }
  }
}

// M33/v2 Fase 4: write barrier (fast path inline pula YOUNG e OLD ja' marcados com CARD_BIT;
// objetos grandes >= 4096 nunca setam CARD_BIT, mantendo (GEN|CARD) == GEN -> slow path!)
void Irgen::emitWriteBarrier(const std::string& objPtr, const std::string& fieldPtr) {
  std::string isNull = newTemp();
  std::string skipLbl = newLabel("wb.skip");
  std::string checkLbl = newLabel("wb.check");
  std::string slowLbl = newLabel("wb.slow");

  out_ << "  " << isNull << " = icmp eq ptr " << objPtr << ", null\n";
  out_ << "  br i1 " << isNull << ", label %" << skipLbl << ", label %" << checkLbl << ", !prof !1\n";

  out_ << checkLbl << ":\n";
  std::string hdrPtr = newTemp();
  out_ << "  " << hdrPtr << " = getelementptr inbounds i8, ptr " << objPtr << ", i64 -8\n";
  std::string hdrVal = newTemp();
  out_ << "  " << hdrVal << " = load i64, ptr " << hdrPtr << ", align 8\n";
  std::string wbBits = newTemp();
  out_ << "  " << wbBits << " = and i64 " << hdrVal << ", 73014444032\n"; // (1ULL<<32)|(1ULL<<36) = GEN_BIT|CARD_BIT
  std::string needWb = newTemp();
  out_ << "  " << needWb << " = icmp eq i64 " << wbBits << ", 4294967296\n"; // GEN_BIT set && CARD_BIT clear
  out_ << "  br i1 " << needWb << ", label %" << slowLbl << ", label %" << skipLbl << ", !prof !1\n";

  out_ << slowLbl << ":\n";
  out_ << "  call void @hphl_write_barrier_slow(ptr " << objPtr << ", ptr " << fieldPtr << ")\n";
  out_ << "  br label %" << skipLbl << "\n";

  out_ << skipLbl << ":\n";
}

std::string Irgen::genHirCellTag(const HirCellTag* ct) {
  std::string subject = genHirExpr(ct->subject.get());
  return emitAdtTagI64(subject, ct->subject->type);
}

std::string Irgen::genHirLoadAt(const HirLoadAt* la) {
  std::string subject = genHirExpr(la->subject.get());
  int offsetBytes = (int)la->offset;
  if (la->subject->type.kind == Type::Kind::Option) {
    return emitOptionPayload(subject, la->subject->type, la->type);
  }
  if (la->subject->type.kind == Type::Kind::Result) {
    std::string raw = newTemp();
    out_ << "  " << raw << " = extractvalue { i8, i64 } " << subject << ", 1\n";
    return castPayloadFromI64(raw, la->type);
  }
  if (la->subject->type.kind == Type::Kind::Enum && sem_.isRichEnum(la->subject->type.name)) {
    int ar = inlineRichEnumArity(la->subject->type.name);
    if (ar > 0) {
      int pIdx = (offsetBytes / 8) - 1;
      std::string ety = llvmType(la->subject->type);
      std::string raw = newTemp();
      out_ << "  " << raw << " = extractvalue " << ety << " " << subject << ", 1, " << pIdx << "\n";
      return castPayloadFromI64(raw, la->type);
    }
    std::string ptrTmp = newTemp();
    out_ << "  " << ptrTmp << " = getelementptr inbounds i8, ptr " << subject << ", i64 " << offsetBytes << "\n";
    std::string raw = newTemp();
    out_ << "  " << raw << " = load i64, ptr " << ptrTmp << ", align 8\n";
    return castPayloadFromI64(raw, la->type);
  }
  if (la->subject->type.kind == Type::Kind::Tuple) {
    int idx = offsetBytes / 8;
    std::string tupTy = llvmType(la->subject->type);
    std::string res = newTemp();
    out_ << "  " << res << " = extractvalue " << tupTy << " " << subject << ", " << idx << "\n";
    if (idx >= 0 && idx < (int)la->subject->type.tupleElems.size()) {
      res = convertForStore(res, la->subject->type.tupleElems[idx], llvmType(la->type));
    }
    return res;
  }
  // célula/ponteiro inteiro (variante rico por valor): inttoptr antes do GEP
  std::string subjectTy = llvmType(la->subject->type);
  std::string base = subject;
  if (!isPointerType(la->subject->type)) {
    std::string pTmp = newTemp();
    out_ << "  " << pTmp << " = inttoptr " << subjectTy << " " << llvmInstrOperand(subject, subjectTy)
         << " to ptr\n";
    base = pTmp;
  }
  std::string ptrTmp = newTemp();
  out_ << "  " << ptrTmp << " = getelementptr inbounds i8, ptr " << base
       << ", i64 " << offsetBytes << "\n";
  // v2 RT-V2-004: destructuring de list<PodStruct> lê do buffer contíguo (endereço inline)
  if (la->subject && la->subject->type.kind == Type::Kind::Ptr &&
      sem_.isContiguousStruct(la->type)) {
    return ptrTmp;
  }
  std::string valTmp = newTemp();
  std::string memberType = llvmType(la->type);
  bool usePackedWidth = false;
  if (la->subject && la->subject->type.kind == Type::Kind::Class) {
    auto cit = sem_.classes().find(la->subject->type.name);
    if (cit != sem_.classes().end() && cit->second.decl && cit->second.decl->isLayoutC)
      usePackedWidth = true;
  } else if (!la->wide && la->subject &&
             (la->subject->type.kind == Type::Kind::Array ||
              la->subject->type.kind == Type::Kind::Ptr)) {
    // BUG-V2-032: buffers de Array e List armazenam elementos na largura C empacotada
    // (i32 = 4B, i8 = 1B, float = 4B), não em slots de 8B!
    usePackedWidth = true;
  }
  if (!usePackedWidth) {
    if (la->wide && memberType == "float") {
      std::string dTmp = newTemp();
      out_ << "  " << dTmp << " = load double, ptr " << ptrTmp << ", align 8\n";
      std::string fTmp = newTemp();
      out_ << "  " << fTmp << " = fptrunc double " << dTmp << " to float\n";
      return fTmp;
    }
    out_ << "  " << valTmp << " = load " << memberType << ", ptr " << ptrTmp << ", align 8\n";
    return valTmp;
  }
  std::string cTy = llvmCFieldType(la->type);
  int align = typeAlignC(la->type);
  if (align < 1) align = 1;
  out_ << "  " << valTmp << " = load " << cTy << ", ptr " << ptrTmp << ", align " << align << "\n";
  if (cTy == memberType) return valTmp;

  std::string ext = newTemp();
  if (la->type.kind == Type::Kind::Bool) {
    out_ << "  " << ext << " = icmp ne " << cTy << " " << valTmp << ", 0\n";
  } else if (la->type.kind == Type::Kind::UInt || la->type.kind == Type::Kind::Char ||
             (la->type.kind == Type::Kind::Enum && la->type.elem && la->type.elem->kind == Type::Kind::UInt)) {
    out_ << "  " << ext << " = zext " << cTy << " " << valTmp << " to " << memberType << "\n";
  } else {
    out_ << "  " << ext << " = sext " << cTy << " " << valTmp << " to " << memberType << "\n";
  }
  return ext;
}

std::string Irgen::genHirOptCtor(const HirOptCtor* oc) {
  // v2 MEM-002: Option<T> (com Niche Optimization: PtrNiche / BoolNiche / TaggedStruct)
  // e Result<T, E> (`{ i8, i64 }`) completamente unboxed em SSA (0 alocacoes heap!)
  if (oc->type.kind == Type::Kind::Option) {
    auto repr = optionRepr(oc->type);
    if (repr == OptionRepr::PtrNiche) {
      if (oc->variant == "None" || !oc->arg) return "null";
      std::string val = genHirExpr(oc->arg.get());
      return convertForStore(val, actualTypeOf(oc->arg.get()), "ptr");
    }
    if (repr == OptionRepr::BoolNiche) {
      if (oc->variant == "None" || !oc->arg) return "0";
      std::string val = toI8Store(genHirExpr(oc->arg.get()), oc->arg.get(), Type::makeBool());
      std::string enc = newTemp();
      out_ << "  " << enc << " = add i8 " << val << ", 1\n";
      return enc;
    }
    std::string optTy = llvmType(oc->type);
    if (oc->variant == "None" || !oc->arg) return "zeroinitializer";
    std::string val = toI8Store(genHirExpr(oc->arg.get()), oc->arg.get(),
                                oc->type.elem ? *oc->type.elem : oc->arg->type);
    if (oc->type.elem && isStructType(*oc->type.elem)) {
      val = genStructCopy(*oc->type.elem, val);
    }
    std::string innerTy = (oc->type.elem && oc->type.elem->kind != Type::Kind::Void)
                              ? llvmType(*oc->type.elem)
                              : "i64";
    val = convertForStore(val, actualTypeOf(oc->arg.get()), innerTy);
    std::string o0 = newTemp();
    out_ << "  " << o0 << " = insertvalue " << optTy << " undef, i8 1, 0\n";
    std::string o1 = newTemp();
    out_ << "  " << o1 << " = insertvalue " << optTy << " " << o0 << ", "
         << innerTy << " " << val << ", 1\n";
    return o1;
  }
  // Result<T, E>: { i8 tag (0=Ok, 1=Err), i64 payload }
  bool isErr = (oc->variant == "Err");
  if (!oc->arg) {
    return isErr ? "{ i8 1, i64 0 }" : "zeroinitializer";
  }
  Type dstPayloadT = isErr ? (oc->type.elem2 ? *oc->type.elem2 : oc->arg->type)
                           : (oc->type.elem ? *oc->type.elem : oc->arg->type);
  std::string val = toI8Store(genHirExpr(oc->arg.get()), oc->arg.get(), dstPayloadT);
  if (isStructType(dstPayloadT)) {
    val = genStructCopy(dstPayloadT, val);
  }
  std::string v64 = extendToI64(val, dstPayloadT);
  std::string r0 = newTemp();
  out_ << "  " << r0 << " = insertvalue { i8, i64 } undef, i8 " << (isErr ? "1" : "0") << ", 0\n";
  std::string r1 = newTemp();
  out_ << "  " << r1 << " = insertvalue { i8, i64 } " << r0 << ", i64 " << v64 << ", 1\n";
  return r1;
}

std::string Irgen::genThisFieldPtr(long long off) {
  std::string tmp = newTemp();
  out_ << "  " << tmp << " = getelementptr inbounds i8, ptr %.this, i64 " << off << "\n";
  return tmp;
}

std::string Irgen::genHirSpawn(const HirSpawnExpr* s) {
  // `task<T> t = spawn { return ...; }` — task sintética com env; o handle
  // (HphlTask*) é o valor da expressão. O `return` do corpo vira o payload
  // (escrito via res, ver genHirReturn).
  spawnedAny_ = true;
  auto caps = filterCaptures(s->captures);
  queueTask(std::move(const_cast<HirSpawnExpr*>(s)->body), caps);
  return emitSpawnSite(pendingTasks_.back().fnLabel, caps);
}

std::string Irgen::genHirAwait(const HirAwaitExpr* a) {
  // `await E`: espera a task E e devolve o payload; `await ch.Receive()` é
  // açúcar — o Receive já bloqueia (nó ChannelReceive no HIR)
  if (a->operand->kind == HirExprKind::Call &&
      static_cast<HirCall*>(a->operand.get())->kind == HirCallKind::ChannelReceive) {
    return genHirExpr(a->operand.get());
  }
  std::string h = genHirExpr(a->operand.get());
  std::string tmp = newTemp();
  out_ << "  " << tmp << " = call i64 @hphl_wait_task(" << llvmCallOperand(h, "ptr")
       << ")\n";
  return castPayloadFromI64(tmp, a->type);
}

std::string Irgen::genHirLambda(const HirLambda* l) {
  // v2 MEM-006:
  // - Stateless (`captures.empty()`): constante em .rodata { ptr @fn, ptr null } -> 0 alocacoes, 0 leaks.
  // - Capturing (`!captures.empty()`): bloco contiguo unico GC-rastreado via hphl_gc_alloc_array(16 + N*8):
  //   box[0] = code, box[1] = box + 16 (env), box[2+i] = captures[i].
  queueLambda(std::move(const_cast<HirLambda*>(l)->body), l->params,
              l->retType, l->captures);
  const std::string& label = pendingLambdas_.back().fnLabel;
  if (l->captures.empty()) {
    std::string cloSym = "@.closure." + std::to_string(lambdaCounter_++);
    rodata_ << cloSym << " = private unnamed_addr constant { ptr, ptr } { ptr "
            << label << ", ptr null }, align 8\n";
    return cloSym;
  }
  // Avalia capturas antes da alocacao GC do closure box (GC-safe)
  std::vector<std::string> capVals(l->captures.size());
  for (size_t i = 0; i < l->captures.size(); i++) {
    if (!l->selfName.empty() && l->captures[i].first == l->selfName) continue;
    auto capVar = hirLocal(l->captures[i].first, l->captures[i].second);
    std::string val = genHirExpr(capVar.get());
    if (isStructType(l->captures[i].second)) {
      val = genStructCopy(l->captures[i].second, val);
    }
    capVals[i] = val;
  }
  size_t totalBytes = 16 + l->captures.size() * 8;
  std::string box = newTemp();
  out_ << "  " << box << " = call noalias ptr @hphl_gc_alloc_array(i64 "
       << totalBytes << ")\n";
  out_ << "  store ptr " << label << ", ptr " << box << ", align 8\n";
  std::string env = newTemp();
  out_ << "  " << env << " = getelementptr inbounds i8, ptr " << box << ", i64 16\n";
  std::string envField = newTemp();
  out_ << "  " << envField << " = getelementptr inbounds i8, ptr " << box << ", i64 8\n";
  out_ << "  store ptr " << env << ", ptr " << envField << ", align 8\n";
  for (size_t i = 0; i < l->captures.size(); i++) {
    std::string slot = newTemp();
    out_ << "  " << slot << " = getelementptr inbounds i8, ptr " << env
         << ", i64 " << (i * 8) << "\n";
    if (!l->selfName.empty() && l->captures[i].first == l->selfName) {
      out_ << "  store ptr " << box << ", ptr " << slot << ", align 8\n";
    } else if (isPointerType(l->captures[i].second)) {
      out_ << "  store ptr "
           << llvmInstrOperand(capVals[i], llvmType(l->captures[i].second))
           << ", ptr " << slot << ", align 8\n";
    } else {
      std::string v64 = extendToI64(capVals[i], l->captures[i].second);
      out_ << "  store i64 " << v64 << ", ptr " << slot << ", align 8\n";
    }
  }
  return box;
}

std::string Irgen::genHirIndirectCall(const HirCall* c) {
  // v0.95: `f(args)` com f valor `func` — code+env do handle; env é o
  // primeiro argumento (como `this`), args tipados pela assinatura.
  const Type& ft = c->funcValue->type;
  std::string box = genHirExpr(c->funcValue.get());
  std::string codePtr = newTemp();
  out_ << "  " << codePtr << " = bitcast ptr " << box << " to ptr\n";
  std::string code = newTemp();
  out_ << "  " << code << " = load ptr, ptr " << codePtr << ", align 8\n";
  std::string envPtr = newTemp();
  out_ << "  " << envPtr << " = getelementptr inbounds i8, ptr " << box << ", i64 8\n";
  std::string envPtr2 = newTemp();
  out_ << "  " << envPtr2 << " = bitcast ptr " << envPtr << " to ptr\n";
  std::string env = newTemp();
  out_ << "  " << env << " = load ptr, ptr " << envPtr2 << ", align 8\n";
  std::string args = "ptr " + env;
  for (size_t i = 0; i < c->args.size(); i++) {
    std::string v = genHirExpr(c->args[i].get());
    Type pt = (i < ft.genericArgs.size()) ? ft.genericArgs[i] : c->args[i]->type;
    // converte p/ o tipo do parametro (ex.: double -> float); no-op se iguais
    v = convertForStore(v, c->args[i]->type, llvmType(pt));
    args += ", " + llvmCallOperand(v, llvmType(pt));
  }
  std::string retTy = "void";
  if (c->type.kind != Type::Kind::Void) retTy = llvmReturnType(c->type);
  if (retTy == "void") {
    out_ << "  call void " << code << "(" << args << ")\n";
    return "";
  }
  std::string tmp = newTemp();
  out_ << "  " << tmp << " = call " << retTy << " " << code << "(" << args << ")\n";
  return tmp;
}

std::string Irgen::genHirRawIndirectCall(const HirCall* c) {
  // FFI de funcao crua: `p(args)` com p ptr/fnptr (ex.: ponteiro de extensao
  // Vulkan carregado por vkGetDeviceProcAddr). Sem box {code,env}: o valor
  // do callee E' o endereco do codigo. Args convertidos pelo proprio tipo.
  std::string fn = genHirExpr(c->funcValue.get());
  std::string args;
  for (size_t i = 0; i < c->args.size(); i++) {
    std::string v = genHirExpr(c->args[i].get());
    Type pt = c->args[i]->type;
    if (pt.kind == Type::Kind::Void)
      pt = Type::makeInt(64); // arg void nao existe; nao deve chegar aqui
    v = convertForStore(v, c->args[i]->type, llvmType(pt));
    if (!args.empty()) args += ", ";
    args += llvmCallOperand(v, llvmType(pt));
  }
  std::string retTy = "void";
  if (c->type.kind != Type::Kind::Void) retTy = llvmReturnType(c->type);
  if (retTy == "void") {
    out_ << "  call void " << fn << "(" << args << ")\n";
    return "";
  }
  std::string tmp = newTemp();
  out_ << "  " << tmp << " = call " << retTy << " " << fn << "(" << args << ")\n";
  return tmp;
}

// ---------------------------------------------------------------------------
// Tarefas sintéticas (`spawn` / `parallel`): corpo adiado (genPendingTasks)
// ---------------------------------------------------------------------------
std::string Irgen::makeTaskLabel() {
  return "@__task." + std::to_string(taskCounter_++);
}

void Irgen::queueTask(std::unique_ptr<HirBlock> body,
                      const std::vector<std::pair<std::string, Type>>& captures) {
  PendingTask t;
  t.fnLabel = makeTaskLabel();
  t.captures = captures;
  t.body = std::move(body);
  pendingTasks_.push_back(std::move(t));
}

// ---------------------------------------------------------------------------
// Lambdas sintéticas (v0.95): `__lambda.N(env, params...)` + handle {code, env}
// ---------------------------------------------------------------------------
std::string Irgen::makeLambdaLabel() {
  return "@__lambda." + std::to_string(lambdaCounter_++);
}

void Irgen::queueLambda(std::unique_ptr<HirBlock> body,
                        const std::vector<std::pair<std::string, Type>>& params,
                        const Type& ret,
                        const std::vector<std::pair<std::string, Type>>& captures) {
  PendingLambda l;
  l.fnLabel = makeLambdaLabel();
  l.params = params;
  l.retType = ret;
  l.captures = captures;
  l.body = std::move(body);
  pendingLambdas_.push_back(std::move(l));
}

// converte o payload i64 (HphlTask::result / hphl_wait_task) para o tipo
// LLVM do valor final (float: bits → double; escalar: trunc; ponteiro: inttoptr)
std::string Irgen::castPayloadFromI64(const std::string& v, const Type& t) {
  std::string llvmTy = llvmType(t);
  if (isAggregateLlvmType(llvmTy)) {
    std::string boxPtr = newTemp();
    out_ << "  " << boxPtr << " = inttoptr i64 " << v << " to ptr\n";
    std::string val = newTemp();
    out_ << "  " << val << " = load " << llvmTy << ", ptr " << boxPtr << ", align 8\n";
    return val;
  }
  std::string tmp = newTemp();
  if (t.kind == Type::Kind::Float) {
    out_ << "  " << tmp << " = bitcast i64 " << v << " to double\n";
    if (llvmTy == "float") {
      std::string ft = newTemp();
      out_ << "  " << ft << " = fptrunc double " << tmp << " to float\n";
      return ft;
    }
    return tmp;
  }
  if (t.kind == Type::Kind::Option && optionRepr(t) == OptionRepr::BoolNiche) {
    out_ << "  " << tmp << " = trunc i64 " << v << " to i8\n";
    return tmp;
  }
  if (t.kind == Type::Kind::Int || t.kind == Type::Kind::UInt) {
    if (llvmTy != "i64" && llvmTy != "ptr") {
      out_ << "  " << tmp << " = trunc i64 " << v << " to " << llvmTy << "\n";
      return tmp;
    }
    return v;
  }
  if (t.kind == Type::Kind::Bool || t.kind == Type::Kind::Char) {
    out_ << "  " << tmp << " = trunc i64 " << v << " to " << llvmTy << "\n";
    return tmp;
  }
  // ponteiro (string, classe, list, task, channel, PtrNiche Option, ...)
  if (llvmTy == "ptr" || isPointerType(t)) {
    out_ << "  " << tmp << " = inttoptr i64 " << v << " to ptr\n";
    return tmp;
  }
  return v;
}

// estende um valor escalar para i64 (slot de env/payload de 8 bytes)
std::string Irgen::extendToI64(const std::string& v, const Type& t) {
  if (v == "null" || t.kind == Type::Kind::Void) return "0";
  std::string llvmTy = llvmType(t);
  if (isAggregateLlvmType(llvmTy)) {
    size_t bytes = aggregateStorageBytes(t);
    if (bytes < 8) bytes = 8;
    const char* allocFn = typeMayHoldRef(t) ? "@hphl_gc_alloc_array" : "@hphl_shared_alloc";
    std::string box = newTemp();
    out_ << "  " << box << " = call noalias ptr " << allocFn << "(i64 " << bytes << ")\n";
    out_ << "  store " << llvmTy << " " << v << ", ptr " << box << ", align 8\n";
    std::string tmp = newTemp();
    out_ << "  " << tmp << " = ptrtoint ptr " << box << " to i64\n";
    return tmp;
  }
  if (llvmTy == "ptr" || t.isPointer()) {
    std::string tmp = newTemp();
    out_ << "  " << tmp << " = ptrtoint ptr " << v << " to i64\n";
    return tmp;
  }
  if (llvmTy == "float") {
    std::string ext = newTemp();
    out_ << "  " << ext << " = fpext float " << v << " to double\n";
    std::string bc = newTemp();
    out_ << "  " << bc << " = bitcast double " << ext << " to i64\n";
    return bc;
  }
  if (llvmTy == "double") {
    std::string bc = newTemp();
    out_ << "  " << bc << " = bitcast double " << v << " to i64\n";
    return bc;
  }
  if (t.kind == Type::Kind::Option && optionRepr(t) == OptionRepr::BoolNiche) {
    std::string z = newTemp();
    out_ << "  " << z << " = zext i8 " << v << " to i64\n";
    return z;
  }
  if (llvmTy == "i64") return v;
  std::string tmp = newTemp();
  // narrowing (int<128>+) exige trunc; widening usa sext/zext
  int bw = 0;
  if (llvmTy.size() > 1 && llvmTy[0] == 'i') {
    for (size_t k = 1; k < llvmTy.size(); k++)
      if (llvmTy[k] >= '0' && llvmTy[k] <= '9') bw = bw * 10 + (llvmTy[k] - '0');
      else { bw = 0; break; }
  }
  if (bw == 0) bw = t.bits;
  if (bw > 64)
    out_ << "  " << tmp << " = trunc " << llvmTy << " " << v << " to i64\n";
  else if (t.kind == Type::Kind::UInt)
    out_ << "  " << tmp << " = zext " << llvmTy << " " << v << " to i64\n";
  else if (t.kind == Type::Kind::Int || t.kind == Type::Kind::Bool ||
           t.kind == Type::Kind::Char)
    out_ << "  " << tmp << " = sext " << llvmTy << " " << v << " to i64\n";
  else
    out_ << "  " << tmp << " = bitcast " << llvmTy << " " << v << " to i64\n";
  return tmp;
}

void Irgen::collectArrayBytes(Expr* el, const Type& arrayType, std::vector<uint8_t>& bytes) {
  if (!el) return;
  if (el->kind == ExprKind::ArrayLit) {
    Type elemType = arrayType.elem ? *arrayType.elem : Type::makeInt(32);
    for (auto& c : static_cast<ArrayLitExpr*>(el)->elements)
      collectArrayBytes(c.get(), elemType, bytes);
    return;
  }
  long long sz = typeSizeC(arrayType);
  if (sz <= 0) sz = 8;
  if (el->kind == ExprKind::Comptime) {
    auto* ct = static_cast<ComptimeExpr*>(el);
    if (ct->isEvaluated) {
      if (ct->expr && ct->expr->kind == ExprKind::ArrayLit) {
        collectArrayBytes(ct->expr.get(), arrayType, bytes);
        return;
      }
      if (ct->exprType.kind == Type::Kind::Float) {
        double d = ct->floatVal;
        if (sz == 4) {
          float f = (float)d; uint32_t raw; memcpy(&raw, &f, 4);
          for (int i = 0; i < 4; i++) { bytes.push_back(static_cast<uint8_t>(raw & 0xFF)); raw >>= 8; }
        } else {
          uint64_t raw; memcpy(&raw, &d, 8);
          for (int i = 0; i < 8; i++) { bytes.push_back(static_cast<uint8_t>(raw & 0xFF)); raw >>= 8; }
        }
        return;
      }
      long long val = ct->intVal;
      for (int i = 0; i < sz; i++) {
        bytes.push_back(static_cast<uint8_t>(val & 0xFF));
        val >>= 8;
      }
      return;
    }
  }
  if (el->kind == ExprKind::IntLit) {
    long long val = static_cast<IntLitExpr*>(el)->value;
    for (int i = 0; i < sz; i++) {
      bytes.push_back(static_cast<uint8_t>(val & 0xFF));
      val >>= 8;
    }
  } else if (el->kind == ExprKind::FloatLit) {
    double d = static_cast<FloatLitExpr*>(el)->value;
    if (sz == 4) {
      float f = (float)d;
      uint32_t raw;
      memcpy(&raw, &f, sizeof(raw));
      for (int i = 0; i < 4; i++) { bytes.push_back(static_cast<uint8_t>(raw & 0xFF)); raw >>= 8; }
    } else {
      uint64_t raw;
      memcpy(&raw, &d, sizeof(raw));
      for (int i = 0; i < 8; i++) { bytes.push_back(static_cast<uint8_t>(raw & 0xFF)); raw >>= 8; }
    }
  } else if (el->kind == ExprKind::BoolLit) {
    uint8_t v = static_cast<BoolLitExpr*>(el)->value ? 1 : 0;
    bytes.push_back(v);
    for (int i = 1; i < sz; i++) bytes.push_back(0);
  } else if (el->kind == ExprKind::Unary) {
    // Literais negativos em inicializador de array (mesmo fix do x64).
    auto ue = static_cast<UnaryExpr*>(el);
    long long val = 0;
    bool known = false;
    if (ue->op == UnOp::Neg && ue->operand->kind == ExprKind::IntLit) {
      val = -static_cast<IntLitExpr*>(ue->operand.get())->value;
      known = true;
    } else if (ue->op == UnOp::BitNot && ue->operand->kind == ExprKind::IntLit) {
      val = ~static_cast<IntLitExpr*>(ue->operand.get())->value;
      known = true;
    } else if (ue->op == UnOp::Neg && ue->operand->kind == ExprKind::FloatLit) {
      double d = -static_cast<FloatLitExpr*>(ue->operand.get())->value;
      if (sz == 4) {
        float f = (float)d;
        uint32_t raw;
        memcpy(&raw, &f, sizeof(raw));
        for (int i = 0; i < 4; i++) { bytes.push_back(static_cast<uint8_t>(raw & 0xFF)); raw >>= 8; }
      } else {
        uint64_t raw;
        memcpy(&raw, &d, sizeof(raw));
        for (int i = 0; i < 8; i++) { bytes.push_back(static_cast<uint8_t>(raw & 0xFF)); raw >>= 8; }
      }
      return;
    }
    if (known) {
      for (int i = 0; i < sz; i++) {
        bytes.push_back(static_cast<uint8_t>(val & 0xFF));
        val >>= 8;
      }
    } else {
      for (int i = 0; i < sz; i++) bytes.push_back(0);
    }
  } else if (el->kind == ExprKind::CharLit) {
    uint8_t v = static_cast<uint8_t>(static_cast<CharLitExpr*>(el)->value);
    bytes.push_back(v);
    for (int i = 1; i < sz; i++) bytes.push_back(0);
  } else if (el->kind == ExprKind::Member) {
    auto me = static_cast<MemberExpr*>(el);
    long long val = (me->isEnumConst || me->isArrayLength) ? me->enumValue : 0;
    for (int i = 0; i < sz; i++) {
      bytes.push_back(static_cast<uint8_t>(val & 0xFF));
      val >>= 8;
    }
  } else if (el->kind == ExprKind::Call && static_cast<CallExpr*>(el)->folded) {
    auto* fc = static_cast<CallExpr*>(el);
    if (fc->foldIsFloat) {
      double d = fc->foldFloat;
      if (sz == 4) {
        float f = (float)d; uint32_t raw; memcpy(&raw, &f, 4);
        for (int i = 0; i < 4; i++) { bytes.push_back(static_cast<uint8_t>(raw & 0xFF)); raw >>= 8; }
      } else {
        uint64_t raw; memcpy(&raw, &d, 8);
        for (int i = 0; i < 8; i++) { bytes.push_back(static_cast<uint8_t>(raw & 0xFF)); raw >>= 8; }
      }
    } else {
      long long val = fc->foldValue;
      for (int i = 0; i < sz; i++) {
        bytes.push_back(static_cast<uint8_t>(val & 0xFF));
        val >>= 8;
      }
    }
  } else {
    for (int i = 0; i < sz; i++) bytes.push_back(0);
  }
}

// site de spawn: monta o env das capturas (malloc + cópias dos valores atuais
// dos locais), e chama hphl_spawn_task_ex(fn, env). Devolve o handle
// (HphlTask*, ptr) como SSA — mesmo desenho do emitSpawnSite x64.
std::string Irgen::emitSpawnSite(
    const std::string& taskLabel,
    const std::vector<std::pair<std::string, Type>>& captures) {
  spawnedAny_ = true;
  std::string env;
  if (!captures.empty()) {
    std::vector<std::string> capVals;
    capVals.reserve(captures.size());
    for (size_t i = 0; i < captures.size(); i++) {
      auto capVar = hirLocal(captures[i].first, captures[i].second);
      std::string val = genHirExpr(capVar.get());
      if (isStructType(captures[i].second)) {
        val = genStructCopy(captures[i].second, val);
      }
      capVals.push_back(val);
    }
    env = newTemp();
    out_ << "  " << env << " = call noalias ptr @hphl_gc_alloc_array(i64 "
         << (captures.size() * 8) << ")\n";
    for (size_t i = 0; i < captures.size(); i++) {
      const std::string& val = capVals[i];
      std::string slot = newTemp();
      out_ << "  " << slot << " = getelementptr inbounds i8, ptr " << env
           << ", i64 " << (i * 8) << "\n";
      std::string slotPtr = newTemp();
      out_ << "  " << slotPtr << " = bitcast ptr " << slot << " to ptr\n";
      if (isPointerType(captures[i].second)) {
        out_ << "  store ptr " << llvmInstrOperand(val, llvmType(captures[i].second))
             << ", ptr " << slotPtr << ", align 8\n";
      } else {
        std::string v64 = extendToI64(val, captures[i].second);
        std::string slot64 = newTemp();
        out_ << "  " << slot64 << " = bitcast ptr " << slot << " to i64*\n";
        out_ << "  store i64 " << v64 << ", i64* " << slot64 << ", align 8\n";
      }
    }
  } else {
    env = "null";
  }
  std::string h = newTemp();
  out_ << "  " << h << " = call ptr @hphl_spawn_task_ex(void (ptr, ptr)* "
       << taskLabel << ", ptr " << env << ")\n";
  return h;
}

// constrói um HirVar sintético para ler o local capturado (o corpo da task
// referencia os nomes das capturas; emitSpawnSite roda no frame do caller)
std::unique_ptr<HirExpr> Irgen::hirLocal(const std::string& name, const Type& t) {
  auto v = std::make_unique<HirVar>();
  v->name = name;
  v->type = t;
  return v;
}

// emite os corpos das tarefas adiadas (após as funções regulares; uma tarefa
// v0.95 (lambdas): emite `define ret @__lambda.N(ptr %.env, params...)`.
// Capturas recarregadas do env em allocas; params com spill como em genFunction.
void Irgen::genPendingLambdas() {
  for (size_t i = 0; i < pendingLambdas_.size(); i++) {
    std::string fnLabel = pendingLambdas_[i].fnLabel;
    std::vector<std::pair<std::string, Type>> paramsList = pendingLambdas_[i].params;
    Type retType = pendingLambdas_[i].retType;
    std::vector<std::pair<std::string, Type>> captures = pendingLambdas_[i].captures;
    std::unique_ptr<HirBlock> body = std::move(pendingLambdas_[i].body);
    // contexto de função: return usa curFnRetType_; lambda nunca é task
    Type prevRet = curFnRetType_;
    FunctionDecl* prevDecl = curFnDecl_;
    bool prevTask = inTask_;
    curFnRetType_ = retType;
    curFnDecl_ = nullptr;
    inTask_ = false;
    std::string retTy = "void";
    if (retType.kind != Type::Kind::Void) retTy = llvmReturnType(retType);
    std::string params = "ptr %.env";
    for (size_t k = 0; k < paramsList.size(); k++)
      params += ", " + llvmType(paramsList[k].second) + " %." + paramsList[k].first;
    std::ostringstream moduleBuf;
    out_.swap(moduleBuf);
    localSlots_.clear();
    slotStack_.clear();
    scratchStack_.clear();
    paramNames_.clear();
    prologue_.str("");
    prologue_.clear();
    trackedLocals_.clear(); // M33/v2 Fase 3
    bool prevCanGc = canGc_;
    bool prevSret = curFnSret_;
    canGc_ = true;
    curFnSret_ = false;
    gcFrameBegin(); // M33/v2 Fase 2
    // capturas do env → allocas locais
    for (size_t k = 0; k < captures.size(); k++) {
      const Type& ct = captures[k].second;
      std::string capSlot = emitAllocaSlot(captures[k].first, ct);
      std::string slotPtr = newTemp();
      out_ << "  " << slotPtr << " = getelementptr inbounds i8, ptr %.env, i64 "
           << (k * 8) << "\n";
      if (isPointerType(ct)) {
        std::string sp = newTemp();
        out_ << "  " << sp << " = bitcast ptr " << slotPtr << " to ptr\n";
        std::string v = newTemp();
        out_ << "  " << v << " = load ptr, ptr " << sp << ", align 8\n";
        out_ << "  store ptr " << v << ", ptr " << capSlot << ", align 8\n";
      } else {
        std::string s64 = newTemp();
        out_ << "  " << s64 << " = bitcast ptr " << slotPtr << " to i64*\n";
        std::string v = newTemp();
        out_ << "  " << v << " = load i64, i64* " << s64 << ", align 8\n";
        std::string back = castPayloadFromI64(v, ct);
        out_ << "  store " << llvmType(ct) << " " << back << ", "
             << ptrTo(llvmType(ct)) << " " << capSlot << ", align 8\n";
      }
    }
    // params: spill em allocas (leituras passam pelos slots)
    for (size_t k = 0; k < paramsList.size(); k++) {
      const std::string& pName = paramsList[k].first;
      Type pT = paramsList[k].second;
      std::string slot = emitAllocaSlot(pName, pT);
      std::string llvmTy = llvmType(pT);
      out_ << "  store " << llvmTy << " %." << pName << ", "
           << ptrTo(llvmTy) << " " << slot << ", align 8\n";
    }
    returned_ = false;
    wasmCatchStack_.clear();
    wasmPropLabel_.clear();
    genBlock(body.get());
    if (!wasmPropLabel_.empty()) {
      if (!curBlockTerminated())
        out_ << "  br label %" << wasmPropLabel_ << "\n";
      out_ << wasmPropLabel_ << ":\n";
      emitScopeReleases(""); // M33/v2 Fase 3
      emitGcPop(); // M33/v2 Fase 2
      if (retTy == "void") out_ << "  ret void\n";
      else if (retTy == "ptr") out_ << "  ret ptr null\n";
      else out_ << "  ret " << retTy << " " << retZeroFor(retTy) << "\n";
    }
    if (!returned_) {
      emitScopeReleases(""); // M33/v2 Fase 3
      emitGcPop(); // M33/v2 Fase 2
      if (retTy == "void") out_ << "  ret void\n";
      else if (retTy == "ptr") out_ << "  ret ptr null\n";
      else out_ << "  ret " << retTy << " " << retZeroFor(retTy) << "\n";
    }
    out_ << "}\n";
    gcFrameEnd(); // M33/v2 Fase 2
    std::string lambdaBody = out_.str();
    finalizeGcBody(lambdaBody);
    canGc_ = prevCanGc;
    curFnSret_ = prevSret;
    out_.swap(moduleBuf);
    if (!wasmEh_ && !release_) {
      llvmFnSymbols_.push_back({fnLabel, fnLabel.size() > 1 && fnLabel[0] == '@' ? fnLabel.substr(1) : fnLabel});
    }
    const char* lamLink = (!sharedLib_ && !wasmEh_) ? "internal " : "";
    out_ << "\n; Lambda: " << fnLabel << "\n";
    out_ << "define " << lamLink << retTy << " " << fnLabel << "(" << params << ") {\n";
    out_ << prologue_.str();
    out_ << lambdaBody;
    curFnRetType_ = prevRet;
    curFnDecl_ = prevDecl;
    inTask_ = prevTask;
  }
  pendingLambdas_.clear();
}

// pode criar outras — paralelismo aninhado — então itera por índice)
void Irgen::genPendingTasks() {
  for (size_t i = 0; i < pendingTasks_.size(); i++) {
    PendingTask& t = pendingTasks_[i];
    bool prevTask = inTask_;
    inTask_ = true;
    std::string label = t.fnLabel;
    std::ostringstream moduleBuf;
    out_.swap(moduleBuf);
    // prólogo: materializa as capturas do env como locais próprios da tarefa
    paramNames_.clear();
    prologue_.str("");
    prologue_.clear();
    trackedLocals_.clear(); // M33/v2 Fase 3
    bool prevCanGc = canGc_;
    bool prevSret = curFnSret_;
    canGc_ = true;
    curFnSret_ = false;
    gcFrameBegin(); // M33/v2 Fase 2
    for (size_t k = 0; k < t.captures.size(); k++) {
      const Type& ct = t.captures[k].second;
      std::string capSlot = emitAllocaSlot(t.captures[k].first, ct);
      std::string slotPtr = newTemp();
      out_ << "  " << slotPtr << " = getelementptr inbounds i8, ptr %.env, i64 "
           << (k * 8) << "\n";
      if (isPointerType(ct)) {
        std::string sp = newTemp();
        out_ << "  " << sp << " = bitcast ptr " << slotPtr << " to ptr\n";
        std::string v = newTemp();
        out_ << "  " << v << " = load ptr, ptr " << sp << ", align 8\n";
        out_ << "  store ptr " << v << ", ptr " << capSlot << ", align 8\n";
      } else {
        std::string s64 = newTemp();
        out_ << "  " << s64 << " = bitcast ptr " << slotPtr << " to i64*\n";
        std::string v = newTemp();
        out_ << "  " << v << " = load i64, i64* " << s64 << ", align 8\n";
        // converte de volta ao tipo original
        std::string back = castPayloadFromI64(v, ct);
        out_ << "  store " << llvmType(ct) << " " << back << ", "
             << ptrTo(llvmType(ct)) << " " << capSlot << ", align 8\n";
      }
    }
    returned_ = false;
    wasmCatchStack_.clear();
    wasmPropLabel_.clear();
    genBlock(t.body.get());
    // M14.3: bloco de propagação do EH por flag dentro da task (ret void)
    if (!wasmPropLabel_.empty()) {
      if (!curBlockTerminated())
        out_ << "  br label %" << wasmPropLabel_ << "\n";
      out_ << wasmPropLabel_ << ":\n";
      emitScopeReleases(""); // M33/v2 Fase 3
      emitGcPop(); // M33/v2 Fase 2
      out_ << "  ret void\n";
    }
    if (!returned_) {
      emitScopeReleases(""); // M33/v2 Fase 3
      emitGcPop(); // M33/v2 Fase 2
      out_ << "  ret void\n";
    }
    out_ << "}\n";
    // monta: [define][ALLOCAS das capturas][corpo] (mesmo modelo do genFunction)
    gcFrameEnd(); // M33/v2 Fase 2
    std::string taskBody = out_.str();
    finalizeGcBody(taskBody);
    canGc_ = prevCanGc;
    curFnSret_ = prevSret;
    out_.swap(moduleBuf);
    if (!wasmEh_ && !release_) {
      llvmFnSymbols_.push_back({label, label.size() > 1 && label[0] == '@' ? label.substr(1) : label});
    }
    const char* tskLink = (!sharedLib_ && !wasmEh_) ? "internal " : "";
    out_ << "\n; Task: " << label << "\n";
    out_ << "define " << tskLink << "void " << label << "(ptr %.env, ptr %.res) {\n";
    out_ << prologue_.str();
    out_ << taskBody;
    inTask_ = prevTask;
  }
  pendingTasks_.clear();

  // wrappers de chamadas async (gerados após as tarefas regulares)
  for (auto& w : asyncWrappers_) {
    FunctionDecl* f = w.fn;
    std::string fname = fnLabel(f);
    wasmCatchStack_.clear();
    wasmPropLabel_.clear();
    out_ << "\n; Async wrapper: " << fname << "\n";
    if (!wasmEh_ && !release_) {
      llvmFnSymbols_.push_back({w.fnLabel, w.fnLabel.size() > 1 && w.fnLabel[0] == '@' ? w.fnLabel.substr(1) : w.fnLabel});
    }
    const char* wrpLink = (!sharedLib_ && !wasmEh_) ? "internal " : "";
    out_ << "define " << wrpLink << "void " << w.fnLabel << "(ptr %.env, ptr %.res) {\n";
    // lê os parâmetros do env (por valor, mesmo desenho do prólogo async x64)
    std::string innerArgs;
    size_t envOff = 0;
    if (f->isMethod && !f->isStatic) {
      // A3: método async — `this` é o arg 0 do env; a função interna espera
      // %.this primeiro (sem isso o receiver era descartado → lixo)
      std::string tslot = newTemp();
      out_ << "  " << tslot << " = getelementptr inbounds i8, ptr %.env, i64 0\n";
      std::string tsp = newTemp();
      out_ << "  " << tsp << " = bitcast ptr " << tslot << " to ptr\n";
      std::string tv = newTemp();
      out_ << "  " << tv << " = load ptr, ptr " << tsp << ", align 8\n";
      innerArgs = llvmCallOperand(tv, "ptr");
      envOff = 1;
    }
    for (size_t i = 0; i < f->params.size(); i++) {
      const Type& pt = f->params[i]->type;
      std::string slot = newTemp();
      out_ << "  " << slot << " = getelementptr inbounds i8, ptr %.env, i64 "
           << ((i + envOff) * 8) << "\n";
      std::string v;
      if (isPointerType(pt)) {
        std::string sp = newTemp();
        out_ << "  " << sp << " = bitcast ptr " << slot << " to ptr\n";
        v = newTemp();
        out_ << "  " << v << " = load ptr, ptr " << sp << ", align 8\n";
        std::string b = newTemp();
        out_ << "  " << b << " = bitcast ptr " << v << " to " << llvmType(pt)
             << "\n";
        v = b;
      } else {
        std::string s64 = newTemp();
        out_ << "  " << s64 << " = bitcast ptr " << slot << " to i64*\n";
        std::string l = newTemp();
        out_ << "  " << l << " = load i64, i64* " << s64 << ", align 8\n";
        v = castPayloadFromI64(l, pt);
      }
      if (!innerArgs.empty()) innerArgs += ", ";
      innerArgs += llvmCallOperand(v, llvmType(pt));
    }
    if (f->returnType.kind == Type::Kind::Void) {
      out_ << "  call void " << fname << "(" << innerArgs << ")\n";
      out_ << "  ret void\n";
    } else {
      std::string r = newTemp();
      out_ << "  " << r << " = call " << llvmReturnType(f->returnType) << " "
           << fname << "(" << innerArgs << ")\n";
      // grava o payload em res (i64 bits — o await converte de volta)
      if (isPointerType(f->returnType)) {
        std::string p = newTemp();
        out_ << "  " << p << " = ptrtoint " << llvmType(f->returnType) << " "
             << r << " to i64\n";
        std::string s = newTemp();
        out_ << "  " << s << " = bitcast ptr %.res to i64*\n";
        out_ << "  store i64 " << p << ", i64* " << s << ", align 8\n";
      } else {
        std::string v64 = extendToI64(r, f->returnType);
        std::string s = newTemp();
        out_ << "  " << s << " = bitcast ptr %.res to i64*\n";
        out_ << "  store i64 " << v64 << ", i64* " << s << ", align 8\n";
      }
      out_ << "  ret void\n";
    }
    out_ << "}\n";
  }
  asyncWrappers_.clear();
}

// struct: classe com semântica de valor — cópia nas fronteiras de passagem
bool Irgen::isStructType(const Type& t) const {
  if (t.kind != Type::Kind::Class) return false;
  std::string canon = canonClassName(t.name);
  auto it = sem_.classes().find(canon);
  return it != sem_.classes().end() && it->second.decl && it->second.decl->isStruct;
}

int Irgen::structSize(const Type& t) const {
  if (t.kind != Type::Kind::Class) return 0;
  std::string canon = canonClassName(t.name);
  auto it = sem_.classes().find(canon);
  if (it != sem_.classes().end() && it->second.decl && it->second.decl->isStruct) {
    return (int)it->second.size;
  }
  return 0;
}

// A2 (interface como tipo): Class cujo decl é interface
bool Irgen::isInterfaceType(const Type& t) const {
  if (t.kind != Type::Kind::Class) return false;
  std::string canon = canonClassName(t.name);
  auto it = sem_.classes().find(canon);
  return it != sem_.classes().end() && it->second.decl &&
         it->second.decl->isInterface;
}

// envolve o valor (ponteiro do bloco) em hphl_struct_copy / hphl_struct_copy_pod → bloco independente
std::string Irgen::genStructCopy(const Type& t, const std::string& val) {
  std::string canon = canonClassName(t.name);
  auto& ci = sem_.classes().at(canon);
  std::string tmp = newTemp();
  bool holdsRef = typeMayHoldRef(t);
  std::string fn = holdsRef ? "@hphl_struct_copy" : "@hphl_struct_copy_pod";
  out_ << "  " << tmp << " = call noalias ptr " << fn << "(ptr " << val
       << ", i64 " << ci.size << ")\n";
  return tmp;
}

// cópia na stack via alloca + llvm.memcpy para structs locais de semântica de valor
std::string Irgen::genStructStackCopy(const Type& t, const std::string& val) {
  std::string canon = canonClassName(t.name);
  auto& ci = sem_.classes().at(canon);
  std::string slot = emitAllocaBytes(ci.size);
  out_ << "  call void @llvm.memcpy.p0.p0.i64(ptr align 8 " << slot
       << ", ptr align 8 " << val << ", i64 " << ci.size << ", i1 false)\n";
  return slot;
}

// expr que já produz bloco fresco (New / chamada de ctor / retorno de struct por valor) — não aliam
bool Irgen::isFlatPodStruct(const Type& t) const {
  if (!isStructType(t)) return false;
  std::string canon = canonClassName(t.name);
  auto it = sem_.classes().find(canon);
  if (it == sem_.classes().end()) return false;
  const ClassInfo& ci = it->second;
  if (!ci.decl || !ci.decl->isStruct || ci.decl->isInterface || ci.decl->isUnion) return false;
  if (ci.size <= 0 || ci.size > 256) return false;
  if (typeMayHoldRef(t)) return false;
  std::string cur = canon;
  int depth = 0;
  auto isPodLeaf = [&](const Type& leaf) -> bool {
    switch (leaf.kind) {
      case Type::Kind::Int:
      case Type::Kind::UInt:
      case Type::Kind::Float:
      case Type::Kind::Bool:
      case Type::Kind::Char:
      case Type::Kind::Ptr:
      case Type::Kind::Handle:
        return true;
      case Type::Kind::Enum:
        return !sem_.isRichEnum(leaf.name);
      default:
        return false;
    }
  };
  while (!cur.empty() && depth++ < 16) {
    auto cit = sem_.classes().find(cur);
    if (cit == sem_.classes().end()) return false;
    for (const auto& kv : cit->second.fields) {
      const Type& ft = kv.second.first;
      if (ft.kind == Type::Kind::Array) {
        if (!ft.isFixed || !ft.elem || !isPodLeaf(*ft.elem)) return false;
      } else if (!isPodLeaf(ft)) {
        return false;
      }
    }
    cur = cit->second.base;
  }
  return true;
}

void Irgen::collectAddrTakenFns(const HirProgram& hir) {
  addrTakenFns_.clear();
  definedUserFns_.clear();
  hasSubclass_.clear();
  for (const auto& [canon, ci] : sem_.classes()) {
    (void)canon;
    if (!ci.base.empty()) {
      hasSubclass_.insert(ci.base);
      hasSubclass_.insert(canonClassName(ci.base));
    }
  }
  for (const auto& hf : hir.functions) {
    if (!hf.body || !hf.decl || hf.decl->isExtern) continue;
    if (!hf.decl->typeParams.empty()) continue;
    if (hf.decl->isMethod && !hf.decl->ownerClass.empty()) {
      auto cit = sem_.classes().find(hf.decl->ownerClass);
      if (cit != sem_.classes().end() && cit->second.isTemplate) continue;
    }
    definedUserFns_.insert(hf.decl);
  }
  // Métodos realmente despacháveis via vtable (em hierarquia, interface, Reflectable
  // ou sharedLib) não usam sret para manter assinatura uniforme de dispatch virtual.
  // Classes finais/isoladas (sem base, sem subclasse e sem interface) usam chamada
  // direta + sret zero-GC.
  if (!sem_.vslots().empty()) {
    int nSlots = (int)sem_.vslots().size();
    for (auto& [canon, ci] : sem_.classes()) {
      if (!ci.hasVptr || ci.isTemplate || ci.decl->isInterface) continue;
      bool hasRefl = false;
      for (const auto& d : ci.derives) {
        if (d == "Reflectable") { hasRefl = true; break; }
      }
      bool poly = sharedLib_ || !ci.base.empty() || hasSubclass_.count(canon) ||
                  (ci.decl && !ci.decl->interfaces.empty()) || hasRefl;
      if (!poly) continue;
      for (int s = 0; s < nSlots; s++) {
        if (FunctionDecl* impl = sem_.findOverrideIn(canon, s)) {
          addrTakenFns_.insert(impl);
        }
      }
    }
  }
  std::function<void(const HirExpr*)> scanE;
  std::function<void(const HirStmt*)> scanS;
  scanE = [&](const HirExpr* e) {
    if (!e) return;
    switch (e->kind) {
      case HirExprKind::Call: {
        auto* c = static_cast<const HirCall*>(e);
        if (c->kind == HirCallKind::AddrOfFunc && c->addrOfTarget) addrTakenFns_.insert(c->addrOfTarget);
        if (c->kind == HirCallKind::Async && c->resolved) addrTakenFns_.insert(c->resolved);
        for (const auto& a : c->args) scanE(a.get());
        if (c->funcValue) scanE(c->funcValue.get());
        break;
      }
      case HirExprKind::Binary: {
        auto* b = static_cast<const HirBinary*>(e);
        if (b->derivedEq) addrTakenFns_.insert(b->derivedEq);
        if (b->derivedCmp) addrTakenFns_.insert(b->derivedCmp);
        scanE(b->lhs.get());
        scanE(b->rhs.get());
        break;
      }
      case HirExprKind::Unary: scanE(static_cast<const HirUnary*>(e)->operand.get()); break;
      case HirExprKind::Assign: {
        auto* a = static_cast<const HirAssign*>(e);
        scanE(a->target.get());
        scanE(a->value.get());
        break;
      }
      case HirExprKind::Member: scanE(static_cast<const HirMember*>(e)->object.get()); break;
      case HirExprKind::Index: {
        auto* ix = static_cast<const HirIndex*>(e);
        scanE(ix->object.get());
        scanE(ix->index.get());
        break;
      }
      case HirExprKind::Cast: scanE(static_cast<const HirCast*>(e)->operand.get()); break;
      case HirExprKind::New:
        for (const auto& a : static_cast<const HirNew*>(e)->args) scanE(a.get());
        break;
      case HirExprKind::ArrayLit:
        for (const auto& el : static_cast<const HirArrayLit*>(e)->elements) scanE(el.get());
        break;
      case HirExprKind::TupleLit:
        for (const auto& el : static_cast<const HirTupleLit*>(e)->elements) scanE(el.get());
        break;
      case HirExprKind::OptCtor: scanE(static_cast<const HirOptCtor*>(e)->arg.get()); break;
      case HirExprKind::Lambda: scanS(static_cast<const HirLambda*>(e)->body.get()); break;
      case HirExprKind::Spawn: scanS(static_cast<const HirSpawnExpr*>(e)->body.get()); break;
      case HirExprKind::Await: scanE(static_cast<const HirAwaitExpr*>(e)->operand.get()); break;
      default: break;
    }
  };
  scanS = [&](const HirStmt* s) {
    if (!s) return;
    switch (s->kind) {
      case HirStmtKind::Block:
        for (const auto& st : static_cast<const HirBlock*>(s)->stmts) scanS(st.get());
        break;
      case HirStmtKind::VarDecl: scanE(static_cast<const HirVarDecl*>(s)->init.get()); break;
      case HirStmtKind::ExprStmt: scanE(static_cast<const HirExprStmt*>(s)->expr.get()); break;
      case HirStmtKind::Return: scanE(static_cast<const HirReturn*>(s)->value.get()); break;
      case HirStmtKind::If: {
        auto* i = static_cast<const HirIf*>(s);
        scanE(i->cond.get()); scanS(i->thenBranch.get()); scanS(i->elseBranch.get());
        break;
      }
      case HirStmtKind::While: {
        auto* w = static_cast<const HirWhile*>(s);
        scanE(w->cond.get()); scanS(w->body.get());
        break;
      }
      case HirStmtKind::DoWhile: {
        auto* dw = static_cast<const HirDoWhile*>(s);
        scanS(dw->body.get()); scanE(dw->cond.get());
        break;
      }
      case HirStmtKind::For: {
        auto* f = static_cast<const HirFor*>(s);
        scanS(f->init.get()); scanE(f->cond.get()); scanS(f->body.get()); scanE(f->step.get());
        break;
      }
      case HirStmtKind::Try: {
        auto* t = static_cast<const HirTry*>(s);
        scanS(t->body.get()); scanS(t->catchBody.get());
        break;
      }
      case HirStmtKind::Lock: {
        auto* l = static_cast<const HirLock*>(s);
        scanE(l->target.get()); scanS(l->body.get());
        break;
      }
      case HirStmtKind::Scratch: scanS(static_cast<const HirScratch*>(s)->body.get()); break;
      case HirStmtKind::Spawn: scanS(static_cast<const HirSpawn*>(s)->body.get()); break;
      case HirStmtKind::Parallel:
        for (const auto& p : static_cast<const HirParallel*>(s)->parts) scanS(p.get());
        break;
      case HirStmtKind::ParallelForeach: {
        auto* pf = static_cast<const HirParallelForeach*>(s);
        scanE(pf->collection.get()); scanS(pf->body.get());
        break;
      }
      default: break;
    }
  };
  for (const auto& hf : hir.functions) {
    if (hf.body) scanS(hf.body.get());
  }
}

bool Irgen::usesInternalStructSret(const FunctionDecl* fn) const {
  if (!fn || fn->isExtern || fn->isEntryPoint || fn->isAsync || fn->isConstructor) return false;
  if (sharedLib_ || wasmEh_) return false;
  if (!fn->hasReturnType || !isFlatPodStruct(fn->returnType)) return false;
  if (!definedUserFns_.count(fn)) return false;
  if (addrTakenFns_.count(fn)) return false;
  return true;
}

bool Irgen::isFreshAlloc(const HirExpr* e) const {
  if (!e) return false;
  if (e->kind == HirExprKind::New) return true;
  if (e->kind == HirExprKind::Call) {
    auto* c = static_cast<const HirCall*>(e);
    if (c->resolved && c->resolved->isExtern) return false;
    if (c->resolved && usesInternalStructSret(c->resolved)) return false;
    if (c->resolved && c->resolved->isConstructor) return true;
    if (isStructType(e->type)) return true;
  }
  return false;
}

// M32: bloco de struct global, com campos struct aninhados ja apontando
// para os proprios blocos.
//
// Espelha o emitStructBlock do x64. Sem isso, `zeroinitializer` no bloco do
// struct deixava o ponteiro do campo aninhado NULO e `gq.inner.a = 5`
// quebrava com NullReferenceError no llvm, mesmo com o x64 verde — a
// correcao anterior (materializar so o bloco externo) resolvia um nivel e
// deixava o seguinte de fora.
//
// Como no x64: o pai sai contiguo, cada filho e um global separado, e o
// campo struct ocupa 8 bytes (o ponteiro) no layout do pai. Gaps entre
// campos e padding final viram `i8 0`.
std::string Irgen::emitStructBlockIr(const std::string& blkName,
                                     const std::string& typeName, int depth) {
  auto it = sem_.classes().find(typeName);
  if (it == sem_.classes().end()) {
    std::ostringstream o;
    o << blkName << " = global [8 x i8] zeroinitializer\n";
    return o.str();
  }
  const ClassInfo& ci = it->second;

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
  // base e derivada podem declarar o mesmo campo; no layout manda a
  // derivada, entao dedup por offset mantendo a ultima (mesma regra do x64)
  fields.erase(std::unique(fields.begin(), fields.end(),
                           [](const Fld& a, const Fld& b) { return a.off == b.off; }),
               fields.end());

  // bytes[i] == 1 marca um ponteiro para filho (o label vai em childNames)
  std::vector<int> bytes;
  std::vector<std::string> childNames;
  std::vector<std::string> childTypeNames;
  std::vector<int> childOffsets; // offset do campo dentro do bloco pai
  int cur = 0;
  auto padTo = [&](int off) {
    while (cur < off) { bytes.push_back(0); cur++; }
  };
  for (const Fld& f : fields) {
    if (f.off < cur) continue; // campo sobreposto
    padTo(f.off);
    bool nested = isStructType(*f.type) && depth < 16;
    if (nested) {
      childNames.push_back(blkName + "_" + f.name);
      childTypeNames.push_back(f.type->name);
      childOffsets.push_back(cur);
    }
    bytes.push_back(nested ? 1 : 0);
    cur++;
  }
  if (bytes.empty()) bytes.push_back(0);
  while (cur < ci.size) { bytes.push_back(0); cur++; }

  // O bloco e `[N x i8]`, entao todo elemento tem de ser i8 — um `ptr`
  // dentro de `[N x i8]` da erro ("array element #8 is not of type 'i8'"),
  // e mudar o global para `[N x ptr]` quebraria o alinhamento com o layout
  // em bytes que o resto do codegen assume para struct.
  //
  // Entao o bloco sai como `zeroinitializer` e os ponteiros dos campos
  // aninhados sao gravados no prologue do main, com `store ptr` no offset
  // exato do campo. Ver globalStructFieldPatches().
  std::ostringstream o;
  o << blkName << " = global [" << bytes.size() << " x i8] zeroinitializer\n";
  structBlockSizes_[blkName] = (long long)bytes.size();
  // ponteiro do filho -> offset do campo no bloco pai, para o store do prologue
  for (size_t i = 0; i < childNames.size(); i++)
    globalStructFieldPatches_.emplace_back(childNames[i], (long long)childOffsets[i]);
  // filhos: layout completo acima, recursao pode emitir depois
  for (size_t i = 0; i < childTypeNames.size(); i++)
    o << emitStructBlockIr(childNames[i], childTypeNames[i], depth + 1);
  return o.str();
}

// M32: materializa recursivamente os campos struct de um objeto recem-alocado.
//
// Espelha emitStructFieldsInit do x64. Para cada campo struct: aloca o bloco
// do filho no mesmo heap do pai (`hphl_shared_alloc`, rastreado pelo GC) e
// grava o ponteiro no offset do campo, via GEP numa instrucao separada (GEP
// inline no store nao compila — ver o comentario em ensureClassDescs).
void Irgen::emitStructFieldsInitIr(const std::string& raw, const std::string& typeName,
                                   int depth) {
  if (depth > 8) return; // ciclo de structs: nao materializa adiante
  auto cit = sem_.classes().find(typeName);
  if (cit == sem_.classes().end()) return;
  const ClassInfo& ci = cit->second;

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
  fields.erase(std::unique(fields.begin(), fields.end(),
                           [](const Fld& a, const Fld& b) { return a.off == b.off; }),
               fields.end());

  static int gepTmp = 1000;
  for (const Fld& f : fields) {
    if (isStructType(*f.type)) {
      auto fit = sem_.classes().find(f.type->name);
      long long fsize = (fit != sem_.classes().end()) ? fit->second.size : 8;
      if (fsize <= 0) fsize = 8;
      std::string child = newTemp();
      out_ << "  " << child << " = call noalias ptr @hphl_shared_alloc(i64 "
           << fsize << ")\n";
      std::string gep = "%gsf" + std::to_string(gepTmp++);
      out_ << "  " << gep << " = getelementptr inbounds [" << ci.size << " x i8], ptr "
           << raw << ", i64 0, i64 " << f.off << "\n";
      out_ << "  store ptr " << child << ", ptr " << gep << ", align 8\n";
      emitStructFieldsInitIr(child, f.type->name, depth + 1);
    } else if (f.type->kind == Type::Kind::List) {
      long long elemSz = f.type->elem ? sem_.listElemSizeOf(*f.type->elem) : 8;
      long long scan = f.type->elem ? (sem_.listScanOf(*f.type->elem) ? 1 : 0) : 1;
      std::string child = newTemp();
      out_ << "  " << child << " = call noalias ptr @hphl_list_new_elem(i64 "
           << elemSz << ", i64 " << scan << ")\n";
      std::string gep = "%glf" + std::to_string(gepTmp++);
      out_ << "  " << gep << " = getelementptr inbounds [" << ci.size << " x i8], ptr "
           << raw << ", i64 0, i64 " << f.off << "\n";
      out_ << "  store ptr " << child << ", ptr " << gep << ", align 8\n";
    } else if (f.type->kind == Type::Kind::Map) {
      Type kt = f.type->elem ? *f.type->elem : Type::makeInt(64);
      Type vt = f.type->elem2 ? *f.type->elem2 : Type::makeInt(64);
      std::string child = newTemp();
      out_ << "  " << child << " = call noalias ptr @hphl_map_new_typed(i64 "
           << collElemSize(kt) << ", i64 " << collElemSize(vt) << ", i64 "
           << collMapFlags(kt, vt) << ")\n";
      std::string gep = "%gmf" + std::to_string(gepTmp++);
      out_ << "  " << gep << " = getelementptr inbounds [" << ci.size << " x i8], ptr "
           << raw << ", i64 0, i64 " << f.off << "\n";
      out_ << "  store ptr " << child << ", ptr " << gep << ", align 8\n";
    } else if (f.type->kind == Type::Kind::Set) {
      Type et = f.type->elem ? *f.type->elem : Type::makeInt(64);
      std::string child = newTemp();
      out_ << "  " << child << " = call noalias ptr @hphl_set_new_typed(i64 "
           << collElemSize(et) << ", i64 " << collSetFlags(et) << ")\n";
      std::string gep = "%gsf2_" + std::to_string(gepTmp++);
      out_ << "  " << gep << " = getelementptr inbounds [" << ci.size << " x i8], ptr "
           << raw << ", i64 0, i64 " << f.off << "\n";
      out_ << "  store ptr " << child << ", ptr " << gep << ", align 8\n";
    }
  }
}

} // namespace hphl


