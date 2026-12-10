#pragma once
#include <memory>
#include <string>
#include <vector>

namespace hphl {

enum class StoragePolicy {
  Auto,        // compilador infere (diferencial do projeto)
  Stack,
  Heap,
  Arena,
  Pool,
  Shared,
  ThreadLocal,
};

enum class OverflowPolicy {
  Default,
  Fixed,
  Checked,
  Wrap,
  Saturate,
  Promote,
};

enum class MathPolicy {
  Default = 0,
  Fast,
  Strict,
};

enum class MemoryOrder {
  Relaxed,
  Acquire,
  Release,
  AcquireRelease,
  SeqCst,
};

inline bool isMemoryOrder(const std::string& s) {
  return s == "Relaxed" || s == "Acquire" || s == "Release" ||
         s == "AcquireRelease" || s == "AcqRel" || s == "SeqCst";
}

inline MemoryOrder parseMemoryOrder(const std::string& s) {
  if (s == "Relaxed") return MemoryOrder::Relaxed;
  if (s == "Acquire") return MemoryOrder::Acquire;
  if (s == "Release") return MemoryOrder::Release;
  if (s == "AcquireRelease" || s == "AcqRel") return MemoryOrder::AcquireRelease;
  return MemoryOrder::SeqCst;
}

inline const char* memoryOrderName(MemoryOrder mo) {
  switch (mo) {
    case MemoryOrder::Relaxed: return "Relaxed";
    case MemoryOrder::Acquire: return "Acquire";
    case MemoryOrder::Release: return "Release";
    case MemoryOrder::AcquireRelease: return "AcquireRelease";
    case MemoryOrder::SeqCst: default: return "SeqCst";
  }
}

inline const char* llvmMemoryOrder(MemoryOrder mo) {
  switch (mo) {
    case MemoryOrder::Relaxed: return "monotonic";
    case MemoryOrder::Acquire: return "acquire";
    case MemoryOrder::Release: return "release";
    case MemoryOrder::AcquireRelease: return "acq_rel";
    case MemoryOrder::SeqCst: default: return "seq_cst";
  }
}

inline const char* storagePolicyName(StoragePolicy p) {
  switch (p) {
    case StoragePolicy::Auto: return "auto";
    case StoragePolicy::Stack: return "stack";
    case StoragePolicy::Heap: return "heap";
    case StoragePolicy::Arena: return "arena";
    case StoragePolicy::Pool: return "pool";
    case StoragePolicy::Shared: return "shared";
    case StoragePolicy::ThreadLocal: return "threadlocal";
  }
  return "?";
}

inline const char* overflowPolicyName(OverflowPolicy p) {
  switch (p) {
    case OverflowPolicy::Default: return "default";
    case OverflowPolicy::Fixed: return "fixed";
    case OverflowPolicy::Checked: return "checked";
    case OverflowPolicy::Wrap: return "wrap";
    case OverflowPolicy::Saturate: return "saturate";
    case OverflowPolicy::Promote: return "promote";
  }
  return "?";
}

inline const char* mathPolicyName(MathPolicy p) {
  switch (p) {
    case MathPolicy::Default: return "default";
    case MathPolicy::Fast: return "fast";
    case MathPolicy::Strict: return "strict";
  }
  return "?";
}

struct Type {
  enum class Kind { Void, Int, UInt, Float, Bool, Char, String, Ptr, Handle, Class, Enum, Array, List, Span, Map, Set, Tuple, LitValue, Module, Option, Result, Task, Channel, Mutex, Semaphore, Event, Barrier, TypeVar, Func, Tensor, Unknown };
  Kind kind = Kind::Unknown;
  int bits = 64;             // Int/UInt/Float: 8, 16, 32, 64
  std::string name;          // Class/Enum: nome resolvido
  std::shared_ptr<Type> elem;  // Array/List/Option/Result/Ptr: tipo do payload
  std::shared_ptr<Type> elem2; // Result: tipo do erro (E); Map: valor
  std::vector<Type> tupleElems; // Tuple: tipos dos elementos (cada um 8 bytes)
  int arraySize = 0;            // Array: número de elementos
  std::string arraySizeSym;     // M10 (v0.45): dimensão simbólica (`T[N]` em
                                // template; arraySize == -1 marca simbólico)
  std::vector<int> tensorDims;  // Tensor: dimensoes do tensor ([D1, D2, ...])
  std::vector<Type> genericArgs; // Class genérica: argumentos de `Nome<T1, T2>`
  OverflowPolicy policy = OverflowPolicy::Default; // comportamento do overflow
  int vectorLanes = 1;                             // 1 = Escalar, 2/4/8/16/32/64 = Vetor SIMD
  // v2 EDGE-004 (BUG-V2-012): valor constante de literais inteiros não-tipados
  // (bits == 0) para validar faixa no alvo e restringir coerção a ptr apenas a 0.
  bool hasConstIntVal = false;
  long long constIntVal = 0;
  MathPolicy mathPolicy = MathPolicy::Default;     // Fast (FMA, rsqrt), Strict (IEEE)
  bool isFixed = false;                            // Buffer fixed em struct: fixed T name[N]
  bool isSoa = false;                              // Layout SoA (Structure-of-Arrays) transparente
  bool isAtomic = false;                           // Acesso atômico parametrizado
  MemoryOrder memoryOrder = MemoryOrder::SeqCst;   // Ordem de memória do acesso atômico

  bool isVector() const { return vectorLanes > 1; }
  bool isScalarNumeric() const { return isNumeric() && vectorLanes <= 1; }
  int totalBits() const { return bits * vectorLanes; }
  int totalBytes() const { return (totalBits() + 7) / 8; }

  bool isNumeric() const {
    return kind == Kind::Int || kind == Kind::UInt || kind == Kind::Float;
  }
  bool isInteger() const { return kind == Kind::Int || kind == Kind::UInt; }
  bool isTensor() const { return kind == Kind::Tensor; }
  int tensorElementCount() const {
    if (tensorDims.empty()) return 0;
    int c = 1;
    for (int d : tensorDims) c *= d;
    return c;
  }
  bool isPointer() const {
    // v0.95 (lambdas): valor func é um handle heap {code, env} (ponteiro)
    // FFI v2: `ptr` é um ponteiro opaco (void*) para interop com C/Vulkan.
    // Zero-Cost Safety: handles fantasma (64 bits nativos na GPU/C-FFI).
    return kind == Kind::String || kind == Kind::Ptr || kind == Kind::Handle || kind == Kind::Class || kind == Kind::Func;
  }
  bool isRawPtr() const { return kind == Kind::Ptr && !elem; }
  bool isTypedPtr() const { return kind == Kind::Ptr && elem != nullptr; }
  bool isHandle() const { return kind == Kind::Handle; }
  bool isSpan() const { return kind == Kind::Span; }
  bool isOption() const { return kind == Kind::Option; }
  bool isResult() const { return kind == Kind::Result; }
  bool isUnknown() const { return kind == Kind::Unknown; }
  bool isTypeVar() const { return kind == Kind::TypeVar; }

  bool operator==(const Type& o) const {
    if (kind != o.kind || bits != o.bits || name != o.name) return false;
    if (vectorLanes != o.vectorLanes || mathPolicy != o.mathPolicy || policy != o.policy) return false;
    if (kind == Kind::Handle) return name == o.name;
    if (kind == Kind::Ptr) {
      if (!elem && !o.elem) return true;
      if (!elem || !o.elem) return false;
      return *elem == *o.elem;
    }
    if (kind == Kind::TypeVar) return name == o.name && genericArgs.size() == o.genericArgs.size();
    if (kind == Kind::Class) {
      if (genericArgs.size() != o.genericArgs.size()) return false;
      for (size_t i = 0; i < genericArgs.size(); i++)
        if (!(genericArgs[i] == o.genericArgs[i])) return false;
      return true;
    }
    if (kind == Kind::Tensor) {
      if (tensorDims != o.tensorDims) return false;
      if (!elem && !o.elem) return true;
      if (!elem || !o.elem) return false;
      return *elem == *o.elem;
    }
    if (kind == Kind::Array || kind == Kind::List || kind == Kind::Span) {
      if (arraySize != o.arraySize || isFixed != o.isFixed || isSoa != o.isSoa) return false;
      if (!elem && !o.elem) return true;
      if (!elem || !o.elem) return false;
      return *elem == *o.elem;
    }
    if (kind == Kind::Map) {
      if (!elem && !o.elem) return true;
      if (!elem || !o.elem) return false;
      if (!elem2 && !o.elem2) return true;
      if (!elem2 || !o.elem2) return false;
      return *elem == *o.elem && *elem2 == *o.elem2;
    }
    if (kind == Kind::Set) {
      if (!elem && !o.elem) return true;
      if (!elem || !o.elem) return false;
      return *elem == *o.elem;
    }
    if (kind == Kind::Tuple) {
      if (tupleElems.size() != o.tupleElems.size()) return false;
      for (size_t i = 0; i < tupleElems.size(); i++)
        if (!(tupleElems[i] == o.tupleElems[i])) return false;
      return true;
    }
    if (kind == Kind::LitValue) return arraySize == o.arraySize;
    if (kind == Kind::Option) {
      if (!elem && !o.elem) return true;
      if (!elem || !o.elem) return false;
      return *elem == *o.elem;
    }
    if (kind == Kind::Task) {
      if (!elem && !o.elem) return true;
      if (!elem || !o.elem) return false;
      return *elem == *o.elem;
    }
    if (kind == Kind::Channel) {
      if (!elem && !o.elem) return true;
      if (!elem || !o.elem) return false;
      return *elem == *o.elem;
    }
    if (kind == Kind::Func) {
      // retorno (void = elem nulo nos dois lados) + aridade + params
      if (!elem && !o.elem) {
        // ambos void: compara params
      } else if (!elem || !o.elem) {
        return false;
      } else if (!(*elem == *o.elem)) {
        return false;
      }
      if (genericArgs.size() != o.genericArgs.size()) return false;
      for (size_t i = 0; i < genericArgs.size(); i++)
        if (!(genericArgs[i] == o.genericArgs[i])) return false;
      return true;
    }
    if (kind == Kind::Result) {
      bool okEq = (!elem && !o.elem) || (elem && o.elem && *elem == *o.elem);
      bool errEq = (!elem2 && !o.elem2) || (elem2 && o.elem2 && *elem2 == *o.elem2);
      return okEq && errEq;
    }
    return true;
  }
  bool operator!=(const Type& o) const { return !(*this == o); }

  static Type makeVoid() { Type t; t.kind = Kind::Void; return t; }
  static Type makeInt(int bits = 64) { Type t; t.kind = Kind::Int; t.bits = bits; return t; }
  static Type makeUInt(int bits = 64) { Type t; t.kind = Kind::UInt; t.bits = bits; return t; }
  static Type makeU8() { return makeUInt(8); }
  static Type makeI8() { return makeInt(8); }
  static Type makeFloat(int bits = 64) { Type t; t.kind = Kind::Float; t.bits = bits; return t; }
  static Type makeBool() { Type t; t.kind = Kind::Bool; t.bits = 8; return t; }
  static Type makeChar() { Type t; t.kind = Kind::Char; t.bits = 8; return t; }
  static Type makeString() { Type t; t.kind = Kind::String; return t; }
  static Type makeClass(const std::string& name) { Type t; t.kind = Kind::Class; t.name = name; return t; }
  static Type makeEnum(const std::string& name) { Type t; t.kind = Kind::Enum; t.name = name; return t; }
  static Type makeTensor(const Type& elem, const std::vector<int>& dims) {
    Type t;
    t.kind = Kind::Tensor;
    t.elem = std::make_shared<Type>(elem);
    t.tensorDims = dims;
    return t;
  }
  static Type makeArray(const Type& elem, int size) {
    Type t;
    t.kind = Kind::Array;
    t.elem = std::make_shared<Type>(elem);
    t.arraySize = size;
    return t;
  }
  static Type makeList(const Type& elem) {
    Type t;
    t.kind = Kind::List;
    t.elem = std::make_shared<Type>(elem);
    return t;
  }
  static Type makeSpan(const Type& elem) {
    Type t;
    t.kind = Kind::Span;
    t.elem = std::make_shared<Type>(elem);
    return t;
  }
  static Type makeAtomic(const Type& inner, MemoryOrder order = MemoryOrder::SeqCst) {
    Type t = inner;
    t.isAtomic = true;
    t.memoryOrder = order;
    return t;
  }
  static Type makeMap(const Type& key, const Type& val) {
    Type t;
    t.kind = Kind::Map;
    t.elem = std::make_shared<Type>(key);
    t.elem2 = std::make_shared<Type>(val);
    return t;
  }
  static Type makeSet(const Type& elem) {
    Type t;
    t.kind = Kind::Set;
    t.elem = std::make_shared<Type>(elem);
    return t;
  }
  static Type makeTuple(const std::vector<Type>& elems) {
    Type t;
    t.kind = Kind::Tuple;
    t.tupleElems = elems;
    return t;
  }
  // M10 (v0.45): argumento de valor em genérico — `Buffer<int, 64>`; o valor
  // viaja em arraySize (campo livre para este kind)
  static Type makeLitValue(long long v) {
    Type t;
    t.kind = Kind::LitValue;
    t.arraySize = (int)v;
    return t;
  }
  static Type makeOption(const Type& elem) {
    Type t;
    t.kind = Kind::Option;
    t.elem = std::make_shared<Type>(elem);
    return t;
  }
  static Type makeResult(const Type& ok, const Type& err) {
    Type t;
    t.kind = Kind::Result;
    t.elem = std::make_shared<Type>(ok);
    t.elem2 = std::make_shared<Type>(err);
    return t;
  }
  static Type makeTask(const Type& payload) {
    Type t;
    t.kind = Kind::Task;
    if (payload.kind != Kind::Void)
      t.elem = std::make_shared<Type>(payload);
    return t;
  }
  static Type makeChannel(const Type& payload) {
    Type t;
    t.kind = Kind::Channel;
    if (payload.kind != Kind::Void)
      t.elem = std::make_shared<Type>(payload);
    return t;
  }
  static Type makeModule(const std::string& name) { Type t; t.kind = Kind::Module; t.name = name; return t; }
  static Type makeMutex() { Type t; t.kind = Kind::Mutex; return t; }
  static Type makeSemaphore() { Type t; t.kind = Kind::Semaphore; return t; }
  static Type makeEvent() { Type t; t.kind = Kind::Event; return t; }
  static Type makeBarrier() { Type t; t.kind = Kind::Barrier; return t; }
  static Type makeTypeVar(const std::string& name) { Type t; t.kind = Kind::TypeVar; t.name = name; return t; }
  // v0.95 (lambdas): `func<R, P...>` — retorno em elem (nulo = void),
  // tipos dos parâmetros em genericArgs. O valor é um handle heap {code, env}.
  static Type makeFunc(const Type& ret, const std::vector<Type>& params) {
    Type t;
    t.kind = Kind::Func;
    if (ret.kind != Kind::Void)
      t.elem = std::make_shared<Type>(ret);
    t.genericArgs = params;
    return t;
  }
  // FFI v2 & Zero-Cost Safety: ponteiro tipado ptr<T>
  static Type makePtr(const Type& elem) {
    Type t;
    t.kind = Kind::Ptr;
    t.elem = std::make_shared<Type>(elem);
    return t;
  }
  // ponteiro opaco (i8*): buffers internos do lowering (list_data, etc.)
  static Type makePtr() { Type t; t.kind = Kind::Ptr; return t; }
  // FFI v2: ponteiro opaco explícito `ptr` (void*) para interop com C/Vulkan.
  static Type makeRawPtr() { Type t; t.kind = Kind::Ptr; return t; }
  // Zero-Cost Safety: handle fantasma opaco `type Name = handle;`
  static Type makeHandle(const std::string& name) {
    Type t;
    t.kind = Kind::Handle;
    t.name = name;
    t.bits = 64;
    return t;
  }
  // SIMD v1.4: vetor nativo parametrizado
  static Type makeVector(Kind k, int bits, int lanes, MathPolicy mp = MathPolicy::Default, OverflowPolicy op = OverflowPolicy::Default) {
    Type t;
    t.kind = k;
    t.bits = bits;
    t.vectorLanes = lanes;
    t.mathPolicy = mp;
    t.policy = op;
    return t;
  }
};

inline int typeSize(const Type& t);

// tamanho em bytes de um tipo no layout C (para structs [layout(C)])
inline int typeSizeC(const Type& t) {
  if (t.isVector()) return t.totalBytes();
  switch (t.kind) {
    case Type::Kind::Void: return 0;
    case Type::Kind::Bool: case Type::Kind::Char: return 1;
    case Type::Kind::Int:
    case Type::Kind::UInt: {
      if (t.bits <= 8) return 1;
      if (t.bits <= 16) return 2;
      if (t.bits <= 32) return 4;
      return 8;
    }
    case Type::Kind::Float: {
      if (t.bits <= 32) return 4;
      return 8;
    }
    case Type::Kind::Ptr:
    case Type::Kind::Handle:
    case Type::Kind::String:
    case Type::Kind::Func:
    case Type::Kind::Class:
      return 8;
    case Type::Kind::Span:
      return 16;
    case Type::Kind::Option:
      // NPO (Null-Pointer Optimization): ponteiros, strings, classes e handles usam 0x0 para None/null
      if (t.elem && (t.elem->isPointer() || t.elem->kind == Type::Kind::String || t.elem->kind == Type::Kind::Handle)) {
        return 8;
      }
      return 16;
    case Type::Kind::Enum:
      if (t.elem) return typeSizeC(*t.elem);
      if (t.bits > 0 && t.bits < 64) {
        if (t.bits <= 8) return 1;
        if (t.bits <= 16) return 2;
        if (t.bits <= 32) return 4;
      }
      return 4; // enum C padrão é 4 bytes
    case Type::Kind::Array:
      return (t.elem ? typeSizeC(*t.elem) : 8) * t.arraySize;
    case Type::Kind::Tuple:
      return typeSize(t);
    default:
      return 8;
  }
}

// alinhamento natural em bytes no layout C (para structs [layout(C)])
inline int typeAlignC(const Type& t) {
  if (t.isVector()) {
    int bytes = t.totalBytes();
    if (bytes >= 64) return 64;
    if (bytes >= 32) return 32;
    if (bytes >= 16) return 16;
    if (bytes >= 8) return 8;
    if (bytes >= 4) return 4;
    if (bytes >= 2) return 2;
    return 1;
  }
  switch (t.kind) {
    case Type::Kind::Void: return 1;
    case Type::Kind::Bool: case Type::Kind::Char: return 1;
    case Type::Kind::Int:
    case Type::Kind::UInt: {
      if (t.bits <= 8) return 1;
      if (t.bits <= 16) return 2;
      if (t.bits <= 32) return 4;
      return 8;
    }
    case Type::Kind::Float: {
      if (t.bits <= 32) return 4;
      return 8;
    }
    case Type::Kind::Ptr:
    case Type::Kind::Handle:
    case Type::Kind::String:
    case Type::Kind::Func:
    case Type::Kind::Class:
      return 8;
    case Type::Kind::Span:
      return 8;
    case Type::Kind::Option:
      return t.elem ? typeAlignC(*t.elem) : 8;
    case Type::Kind::Enum:
      if (t.elem) return typeAlignC(*t.elem);
      if (t.bits > 0 && t.bits < 64) {
        if (t.bits <= 8) return 1;
        if (t.bits <= 16) return 2;
        if (t.bits <= 32) return 4;
      }
      return 4;
    case Type::Kind::Array:
      return t.elem ? typeAlignC(*t.elem) : 8;
    default:
      return 8;
  }
}

// tamanho em bytes de um tipo (arrays = elementos contíguos; primitivos =
// slots de 8 bytes no runtime, exceto para stride de array via globalSizeBytes)
inline int typeSize(const Type& t) {
  if (t.isVector()) return t.totalBytes();
  if (t.kind == Type::Kind::Tensor) return (t.elem ? typeSize(*t.elem) : 8) * t.tensorElementCount();
  if (t.kind == Type::Kind::Span) return 16;
  if (t.kind == Type::Kind::Option) {
    if (t.elem && (t.elem->kind == Type::Kind::String || t.elem->kind == Type::Kind::List ||
                   t.elem->kind == Type::Kind::Map || t.elem->kind == Type::Kind::Func ||
                   t.elem->kind == Type::Kind::Handle || t.elem->kind == Type::Kind::Ptr ||
                   t.elem->kind == Type::Kind::Channel || t.elem->kind == Type::Kind::Task ||
                   t.elem->kind == Type::Kind::Mutex || t.elem->kind == Type::Kind::Semaphore ||
                   t.elem->kind == Type::Kind::Event || t.elem->kind == Type::Kind::Barrier ||
                   t.elem->kind == Type::Kind::Bool))
      return 8;
    int inner = t.elem ? typeSize(*t.elem) : 8;
    return 8 + (inner > 8 ? inner : 8);
  }
  if (t.kind == Type::Kind::Result) return 16;
  if (t.kind == Type::Kind::Array) {
    int elemSz = t.elem ? typeSizeC(*t.elem) : 8;
    return elemSz * t.arraySize;
  }
  if (t.kind == Type::Kind::Tuple) {
    int n = 0;
    for (auto& e : t.tupleElems) n += typeSize(e);
    return n;
  }
  if ((t.kind == Type::Kind::Int || t.kind == Type::Kind::UInt || t.kind == Type::Kind::Float) && t.bits > 64) {
    return (t.bits + 7) / 8;
  }
  return 8;
}

inline int memSize(const Type& t) {
  return typeSizeC(t);
}

// Stride de elemento em list<T> (ADR-0004):
// Escalares: memSize(T) -> 1, 2, 4, 8
// Handles e Boxed Struct: 8
inline int listElemSize(const Type& elem) {
  if (elem.isVector()) return elem.totalBytes();
  switch (elem.kind) {
    case Type::Kind::Bool:
    case Type::Kind::Char:
      return 1;
    case Type::Kind::Int:
    case Type::Kind::UInt: {
      if (elem.bits <= 8) return 1;
      if (elem.bits <= 16) return 2;
      if (elem.bits <= 32) return 4;
      if (elem.bits <= 64) return 8;
      return (elem.bits + 7) / 8;
    }
    case Type::Kind::Float: {
      if (elem.bits <= 32) return 4;
      return 8;
    }
    case Type::Kind::Enum: {
      if (elem.bits >= 64) return 8; // enum rico é handle de 8 bytes
      if (elem.elem) return listElemSize(*elem.elem);
      if (elem.bits > 0 && elem.bits < 64) {
        if (elem.bits <= 8) return 1;
        if (elem.bits <= 16) return 2;
        if (elem.bits <= 32) return 4;
      }
      return 4; // enum C padrão é 4 bytes
    }
    default:
      return 8;
  }
}

// Flag determinística de GC scan para list<T> (ADR-0004 §5):
// false para escalares numéricos/enums (sem ponteiros GC no buffer)
// true para handles e boxed struct
inline bool listScan(const Type& elem) {
  if (elem.isVector()) return false;
  switch (elem.kind) {
    case Type::Kind::Bool:
    case Type::Kind::Char:
    case Type::Kind::Int:
    case Type::Kind::UInt:
    case Type::Kind::Float:
      return false;
    case Type::Kind::Enum:
      return elem.bits >= 64; // enum rico é handle de 8B no GC
    default:
      return true;
  }
}

inline int spanElementStride(const Type& elem) {
  if (elem.isVector()) return elem.totalBytes();
  switch (elem.kind) {
    case Type::Kind::Bool:
    case Type::Kind::Char:
      return 1;
    case Type::Kind::Int:
    case Type::Kind::UInt: {
      if (elem.bits <= 8) return 1;
      if (elem.bits <= 16) return 2;
      if (elem.bits <= 32) return 4;
      if (elem.bits <= 64) return 8;
      return (elem.bits + 7) / 8;
    }
    case Type::Kind::Float: {
      if (elem.bits <= 32) return 4;
      return 8;
    }
    case Type::Kind::Enum: {
      if (elem.bits >= 64) return 8; // enum rico é handle de 8 bytes
      if (elem.elem) return spanElementStride(*elem.elem);
      if (elem.bits > 0 && elem.bits < 64) {
        if (elem.bits <= 8) return 1;
        if (elem.bits <= 16) return 2;
        if (elem.bits <= 32) return 4;
      }
      return 4;
    }
    case Type::Kind::Span:
      return 16;
    default:
      return typeSize(elem);
  }
}

} // namespace hphl