#include "hirOpt.h"
#include "semantic/semantic.h"

#include <cmath>
#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace hphl {
namespace {

// ---------------------------------------------------------------------------
// helpers de constante
// ---------------------------------------------------------------------------

bool asInt(const HirExpr* e, long long& out, bool& isUnsigned) {
  if (!e || e->kind != HirExprKind::IntLit) return false;
  auto* l = static_cast<const HirIntLit*>(e);
  out = l->value;
  isUnsigned = l->isUnsigned;
  return true;
}

bool asFloat(const HirExpr* e, double& out) {
  if (!e || e->kind != HirExprKind::FloatLit) return false;
  out = static_cast<const HirFloatLit*>(e)->value;
  return true;
}

bool asBool(const HirExpr* e, bool& out) {
  if (!e || e->kind != HirExprKind::BoolLit) return false;
  out = static_cast<const HirBoolLit*>(e)->value;
  return true;
}

// constrói o literal resultante do folding (preserva o tipo do nó original)
std::unique_ptr<HirExpr> mkInt(long long v, bool isUnsigned, const Type& t) {
  auto n = std::make_unique<HirIntLit>();
  n->value = v;
  n->isUnsigned = isUnsigned;
  n->type = t;
  return n;
}

std::unique_ptr<HirExpr> mkFloat(double v, const Type& t) {
  auto n = std::make_unique<HirFloatLit>();
  n->value = v;
  n->type = t;
  return n;
}

std::unique_ptr<HirExpr> mkBool(bool v, const Type& t) {
  auto n = std::make_unique<HirBoolLit>();
  n->value = v;
  n->type = t;
  return n;
}

// ---------------------------------------------------------------------------
// pureza de expressão (para DCE: só remover inicializadores sem efeito)
// ---------------------------------------------------------------------------

bool pureExpr(const HirExpr* e) {
  if (!e) return true;
  switch (e->kind) {
    case HirExprKind::IntLit:
    case HirExprKind::FloatLit:
    case HirExprKind::StringLit:
    case HirExprKind::CharLit:
    case HirExprKind::BoolLit:
    case HirExprKind::NullLit:
    case HirExprKind::This:
      return true;
    case HirExprKind::Var: {
      const HirVar* v = static_cast<const HirVar*>(e);
      return !v->isProperty; // leitura de local/global/campo é pura
    }
    case HirExprKind::Member: {
      const HirMember* m = static_cast<const HirMember*>(e);
      if (m->isProperty || m->isListLength || m->isStringLength || m->isMapLength || m->isSetLength || m->isWait || m->isTaskCancelled ||
          m->isEnumCtor || m->isModuleTypeRef ||
          m->isResultValue || m->isResultError || m->isOptionValue)
        return false; // chamadas/alocações implícitas
      return pureExpr(m->object.get());
    }
    case HirExprKind::Binary: {
      const HirBinary* b = static_cast<const HirBinary*>(e);
      if (b->derivedEq || b->derivedCmp) return false; // comparadores derivados = chamadas
      return pureExpr(b->lhs.get()) && pureExpr(b->rhs.get());
    }
    case HirExprKind::Unary: {
      const HirUnary* u = static_cast<const HirUnary*>(e);
      if (u->op == UnOp::PreInc || u->op == UnOp::PreDec || u->op == UnOp::PostInc ||
          u->op == UnOp::PostDec)
        return false;
      return pureExpr(u->operand.get());
    }
    case HirExprKind::Cast:
      return pureExpr(static_cast<const HirCast*>(e)->operand.get());
    case HirExprKind::LoadAt:
    case HirExprKind::CellTag:
    case HirExprKind::PtrAsOffset:
      return true; // leituras de célula/struct/ponteiro
    default:
      // B1: Call, New, Index (bounds check), ArrayLit (alloc), Assign,
      // OptCtor (alloc), Spawn, Await, HirSpawnExpr, List.Add, Node.ctor —
      // todos são impuros (podem alocar, chamar runtime, ou ter side effects)
      return false;
  }
}

// ---------------------------------------------------------------------------
// constant folding de expressões (recursivo; devolve replacement ou nullptr)
// ---------------------------------------------------------------------------

// folda a operação binária quando os dois operandos já são constantes
std::unique_ptr<HirExpr> tryFoldBinary(HirBinary* b) {
  if (b->derivedEq || b->derivedCmp) return nullptr;
  long long a = 0;
  bool isU = false;
  bool hasIntA = asInt(b->lhs.get(), a, isU);
  long long ib = 0;
  bool ibU = false;
  bool hasIntB = asInt(b->rhs.get(), ib, ibU);
  double fa = 0.0, fb = 0.0;
  bool hasFloatA = asFloat(b->lhs.get(), fa);
  bool hasFloatB = asFloat(b->rhs.get(), fb);
  const Type& ty = b->type;

  // int × int com mesmo sinal
  if (hasIntA && hasIntB && ibU == isU) {
    bool isCmp = false;
    bool r = false;
    long long res = 0;
    bool valid = true;
    switch (b->op) {
      case BinOp::Add: case BinOp::Sub: case BinOp::Mul: {
        __int128 acc = 0;
        if (b->op == BinOp::Add) acc = (__int128)a + ib;
        else if (b->op == BinOp::Sub) acc = (__int128)a - ib;
        else acc = (__int128)a * ib;
        if (isU) valid = acc >= 0 && acc <= (__int128)UINT64_MAX;
        else valid = acc >= (__int128)INT64_MIN && acc <= (__int128)INT64_MAX;
        res = (long long)acc;
        break;
      }
      case BinOp::Div:
      case BinOp::Mod:
        if (ib == 0 || (a == INT64_MIN && ib == -1)) { valid = false; break; }
        if (b->op == BinOp::Div) res = a / ib;
        else res = a % ib;
        break;
      case BinOp::BitAnd: res = a & ib; break;
      case BinOp::BitOr:  res = a | ib; break;
      case BinOp::BitXor: res = a ^ ib; break;
      case BinOp::Shl:
      case BinOp::Shr:
        if (ib < 0 || ib >= 64) { valid = false; break; }
        if (b->op == BinOp::Shl) res = (long long)((unsigned long long)a << ib);
        else res = (long long)((unsigned long long)a >> ib);
        break;
      case BinOp::Eq: isCmp = true; r = a == ib; break;
      case BinOp::Ne: isCmp = true; r = a != ib; break;
      case BinOp::Lt: isCmp = true; r = a < ib; break;
      case BinOp::Gt: isCmp = true; r = a > ib; break;
      case BinOp::Le: isCmp = true; r = a <= ib; break;
      case BinOp::Ge: isCmp = true; r = a >= ib; break;
      case BinOp::And: isCmp = true; r = (a != 0) && (ib != 0); break;
      case BinOp::Or:  isCmp = true; r = (a != 0) || (ib != 0); break;
      default: valid = false; break;
    }
    if (valid) {
      if (isCmp) return mkBool(r, ty);
      return mkInt(res, isU, ty);
    }
    return nullptr;
  }

  // float envolvido (int×float, float×int, float×float)
  if ((hasFloatA || hasFloatB) && (hasIntA || hasFloatA) && (hasIntB || hasFloatB)) {
    double fA = hasFloatA ? fa : (double)a;
    double fB = hasFloatB ? fb : (double)ib;
    bool isCmp = false;
    bool r = false;
    double res = 0.0;
    bool valid = true;
    switch (b->op) {
      case BinOp::Add: res = fA + fB; break;
      case BinOp::Sub: res = fA - fB; break;
      case BinOp::Mul: res = fA * fB; break;
      case BinOp::Div: if (fB == 0.0) { valid = false; break; } res = fA / fB; break;
      case BinOp::Eq: isCmp = true; r = fA == fB; break;
      case BinOp::Ne: isCmp = true; r = fA != fB; break;
      case BinOp::Lt: isCmp = true; r = fA < fB; break;
      case BinOp::Gt: isCmp = true; r = fA > fB; break;
      case BinOp::Le: isCmp = true; r = fA <= fB; break;
      case BinOp::Ge: isCmp = true; r = fA >= fB; break;
      default: valid = false; break;
    }
    if (valid) {
      if (isCmp) return mkBool(r, ty);
      return mkFloat(res, ty);
    }
    return nullptr;
  }

  // bool × bool (and/or/eq/ne)
  bool ba = false, bb = false;
  if (asBool(b->lhs.get(), ba) && asBool(b->rhs.get(), bb)) {
    bool r = false;
    switch (b->op) {
      case BinOp::And: r = ba && bb; break;
      case BinOp::Or:  r = ba || bb; break;
      case BinOp::Eq:  r = ba == bb; break;
      case BinOp::Ne:  r = ba != bb; break;
      default: return nullptr;
    }
    return mkBool(r, ty);
  }
  return nullptr;
}

std::unique_ptr<HirExpr> tryFoldUnary(HirUnary* u) {
  const Type& ty = u->type;
  long long a = 0;
  bool isU = false;
  if (asInt(u->operand.get(), a, isU)) {
    switch (u->op) {
      case UnOp::Neg:
        if (isU) return nullptr; // negação de UInt: mantém
        return mkInt(-a, false, ty);
      case UnOp::BitNot:
        return mkInt((long long)(~((unsigned long long)a)), isU, ty);
      case UnOp::Not:
        return mkBool(a == 0, ty);
      default:
        return nullptr; // inc/dec: efeito colateral
    }
  }
  double f = 0.0;
  if (asFloat(u->operand.get(), f) && u->op == UnOp::Neg) return mkFloat(-f, ty);
  bool bv = false;
  if (asBool(u->operand.get(), bv) && u->op == UnOp::Not) return mkBool(!bv, ty);
  return nullptr;
}

std::unique_ptr<HirExpr> tryFoldCast(HirCast* c) {
  const Type& ty = c->type;
  long long a = 0;
  bool isU = false;
  if (asInt(c->operand.get(), a, isU)) {
    switch (c->target.kind) {
      case Type::Kind::Int:  return mkInt(a, false, ty);
      case Type::Kind::UInt: return mkInt(a, true, ty);
      case Type::Kind::Float: return mkFloat((double)a, ty);
      case Type::Kind::Bool: return mkBool(a != 0, ty);
      default: return nullptr;
    }
  }
  double f = 0.0;
  if (asFloat(c->operand.get(), f)) {
    if (c->target.kind == Type::Kind::Int || c->target.kind == Type::Kind::UInt)
      return mkInt((long long)f, c->target.kind == Type::Kind::UInt, ty);
    if (c->target.kind == Type::Kind::Float) return mkFloat(f, ty);
    if (c->target.kind == Type::Kind::Bool) return mkBool(f != 0.0, ty);
    return nullptr;
  }
  bool bv = false;
  if (asBool(c->operand.get(), bv)) {
    if (c->target.kind == Type::Kind::Int || c->target.kind == Type::Kind::UInt)
      return mkInt(bv ? 1 : 0, c->target.kind == Type::Kind::UInt, ty);
  }
  return nullptr;
}

// declarado abaixo (dead branch); o folding de corpos de task precisa dele
void simplifyList(std::vector<std::unique_ptr<HirStmt>>& stmts, bool& changed);

// recursão nos filhos + folding do próprio nó (substitui o nó quando folda)
void foldExpr(std::unique_ptr<HirExpr>& e) {
  if (!e) return;
  switch (e->kind) {
    case HirExprKind::Binary: {
      auto* b = static_cast<HirBinary*>(e.get());
      foldExpr(b->lhs);
      foldExpr(b->rhs);
      if (auto repl = tryFoldBinary(b)) e = std::move(repl);
      break;
    }
    case HirExprKind::Unary: {
      auto* u = static_cast<HirUnary*>(e.get());
      foldExpr(u->operand);
      if (auto repl = tryFoldUnary(u)) e = std::move(repl);
      break;
    }
    case HirExprKind::Cast: {
      auto* c = static_cast<HirCast*>(e.get());
      foldExpr(c->operand);
      if (auto repl = tryFoldCast(c)) e = std::move(repl);
      break;
    }
    case HirExprKind::Assign: {
      auto* a = static_cast<HirAssign*>(e.get());
      foldExpr(a->value);
      foldExpr(a->target); // cuidado: não dobra o TARGET (lvalue) — só filhos
      break;
    }
    case HirExprKind::Call: {
      auto* c = static_cast<HirCall*>(e.get());
      for (auto& a : c->args) foldExpr(a);
      break;
    }
    case HirExprKind::New: {
      auto* n = static_cast<HirNew*>(e.get());
      for (auto& a : n->args) foldExpr(a);
      break;
    }
    case HirExprKind::ArrayLit: {
      auto* al = static_cast<HirArrayLit*>(e.get());
      for (auto& el : al->elements) foldExpr(el);
      break;
    }
    case HirExprKind::Index: {
      auto* ix = static_cast<HirIndex*>(e.get());
      foldExpr(ix->object);
      foldExpr(ix->index);
      break;
    }
    case HirExprKind::Member: {
      auto* m = static_cast<HirMember*>(e.get());
      foldExpr(m->object);
      break;
    }
    case HirExprKind::CellTag:
    case HirExprKind::LoadAt: {
      auto* la = static_cast<HirLoadAt*>(e.get());
      foldExpr(la->subject);
      break;
    }
    case HirExprKind::PtrAsOffset: {
      auto* pa = static_cast<HirPtrAsOffset*>(e.get());
      foldExpr(pa->base);
      foldExpr(pa->offset);
      break;
    }
    case HirExprKind::OptCtor: {
      auto* o = static_cast<HirOptCtor*>(e.get());
      foldExpr(o->arg);
      break;
    }
    case HirExprKind::Await: {
      auto* aw = static_cast<HirAwaitExpr*>(e.get());
      foldExpr(aw->operand);
      break;
    }
    case HirExprKind::Spawn: {
      // corpo da task (HirSpawnExpr): folda/simplifica como um bloco
      auto* sp = static_cast<HirSpawnExpr*>(e.get());
      bool ch = false;
      simplifyList(sp->body->stmts, ch);
      break;
    }
    default:
      break; // literais, Var, This
  }
}

// ---------------------------------------------------------------------------
// dead branch: remove if/while/do-while/for com condição constante
// ---------------------------------------------------------------------------

bool stmtCondIsTrue(const HirExpr* e, bool& isConst, bool& value) {
  isConst = false;
  if (e && e->kind == HirExprKind::BoolLit) {
    isConst = true;
    value = static_cast<const HirBoolLit*>(e)->value;
    return true;
  }
  if (e && e->kind == HirExprKind::IntLit) {
    // condição inteira (ex.: `while (1)`)
    isConst = true;
    value = (static_cast<const HirIntLit*>(e)->value != 0);
    return true;
  }
  return false;
}

// devolve o replacement do stmt (nullptr = remover)
std::unique_ptr<HirStmt> simplifyStmt(std::unique_ptr<HirStmt> s, bool& changed);

// processa uma lista de stmts in-place (remove/simplifica e desce nos blocos)
void simplifyList(std::vector<std::unique_ptr<HirStmt>>& stmts, bool& changed) {
  std::vector<std::unique_ptr<HirStmt>> out;
  out.reserve(stmts.size());
  for (auto& s : stmts) {
    std::unique_ptr<HirStmt> kept = simplifyStmt(std::move(s), changed);
    if (kept) out.push_back(std::move(kept));
  }
  stmts = std::move(out);
}

std::unique_ptr<HirStmt> simplifyStmt(std::unique_ptr<HirStmt> s, bool& changed) {
  if (!s) return nullptr;
  switch (s->kind) {
    case HirStmtKind::If: {
      auto* i = static_cast<HirIf*>(s.get());
      foldExpr(i->cond);
      bool isConst = false, value = false;
      stmtCondIsTrue(i->cond.get(), isConst, value);
      if (isConst) {
        changed = true;
        if (value) {
          // then sempre executa: o bloco vira o stmt
          return std::move(i->thenBranch);
        }
        // else (se houver) sempre executa
        if (i->elseBranch) return std::move(i->elseBranch);
        return nullptr;
      }
      simplifyList(i->thenBranch->stmts, changed);
      if (i->elseBranch) {
        if (i->elseBranch->kind == HirStmtKind::Block) {
          simplifyList(static_cast<HirBlock*>(i->elseBranch.get())->stmts, changed);
        } else {
          std::unique_ptr<HirStmt> nb = simplifyStmt(std::move(i->elseBranch), changed);
          i->elseBranch = std::move(nb);
        }
      }
      break;
    }
    case HirStmtKind::While: {
      auto* w = static_cast<HirWhile*>(s.get());
      foldExpr(w->cond);
      bool isConst = false, value = false;
      stmtCondIsTrue(w->cond.get(), isConst, value);
      if (isConst && !value) {
        changed = true;
        return nullptr; // while (false): nunca executa
      }
      simplifyList(w->body->stmts, changed);
      break;
    }
    case HirStmtKind::DoWhile: {
      auto* d = static_cast<HirDoWhile*>(s.get());
      foldExpr(d->cond);
      simplifyList(d->body->stmts, changed);
      bool isConst = false, value = false;
      stmtCondIsTrue(d->cond.get(), isConst, value);
      if (isConst && !value) {
        // do-while: o corpo roda UMA vez
        changed = true;
        return std::move(d->body);
      }
      break;
    }
    case HirStmtKind::For: {
      auto* f = static_cast<HirFor*>(s.get());
      foldExpr(f->cond);
      bool isConst = false, value = false;
      stmtCondIsTrue(f->cond.get(), isConst, value);
      if (isConst && !value) {
        // for (init; false; step): só o init executa
        changed = true;
        return std::move(f->init);
      }
      simplifyList(f->body->stmts, changed);
      break;
    }
    case HirStmtKind::Block:
      simplifyList(static_cast<HirBlock*>(s.get())->stmts, changed);
      break;
    case HirStmtKind::VarDecl: {
      auto* vd = static_cast<HirVarDecl*>(s.get());
      foldExpr(vd->init);
      break;
    }
    case HirStmtKind::ExprStmt: {
      auto* es = static_cast<HirExprStmt*>(s.get());
      foldExpr(es->expr);
      break;
    }
    case HirStmtKind::Return: {
      auto* r = static_cast<HirReturn*>(s.get());
      foldExpr(r->value);
      break;
    }
    case HirStmtKind::Assert: {
      auto* a = static_cast<HirAssert*>(s.get());
      foldExpr(a->cond);
      break;
    }
    case HirStmtKind::Panic: {
      auto* p = static_cast<HirPanic*>(s.get());
      foldExpr(p->message);
      break;
    }
    case HirStmtKind::Throw: {
      auto* t = static_cast<HirThrow*>(s.get());
      foldExpr(t->value);
      break;
    }
    case HirStmtKind::Try: {
      auto* t = static_cast<HirTry*>(s.get());
      simplifyList(t->body->stmts, changed);
      if (t->catchBody) simplifyList(t->catchBody->stmts, changed);
      break;
    }
    case HirStmtKind::Lock: {
      auto* l = static_cast<HirLock*>(s.get());
      foldExpr(l->target);
      simplifyList(l->body->stmts, changed);
      break;
    }
    case HirStmtKind::Spawn: {
      auto* sp = static_cast<HirSpawn*>(s.get());
      simplifyList(sp->body->stmts, changed);
      break;
    }
    case HirStmtKind::Parallel: {
      auto* p = static_cast<HirParallel*>(s.get());
      for (auto& part : p->parts) simplifyList(part->stmts, changed);
      break;
    }
    case HirStmtKind::ParallelForeach: {
      auto* pf = static_cast<HirParallelForeach*>(s.get());
      foldExpr(pf->collection);
      simplifyList(pf->body->stmts, changed);
      break;
    }
    case HirStmtKind::Scratch: {
      auto* sc = static_cast<HirScratch*>(s.get());
      if (sc->body) simplifyList(sc->body->stmts, changed);
      break;
    }
    default:
      break; // Break/Continue
  }
  return s;
}

// ---------------------------------------------------------------------------
// DCE de locais: remove declarações não usadas sem efeito colateral
// ---------------------------------------------------------------------------

void collectNames(const HirStmt* s, std::set<std::string>& used);

void collectNamesExpr(const HirExpr* e, std::set<std::string>& used) {
  if (!e) return;
  switch (e->kind) {
    case HirExprKind::Var: {
      const HirVar* v = static_cast<const HirVar*>(e);
      if (!v->name.empty()) used.insert(v->name);
      break;
    }
    case HirExprKind::Binary: {
      const HirBinary* b = static_cast<const HirBinary*>(e);
      collectNamesExpr(b->lhs.get(), used);
      collectNamesExpr(b->rhs.get(), used);
      break;
    }
    case HirExprKind::Unary:
      collectNamesExpr(static_cast<const HirUnary*>(e)->operand.get(), used);
      break;
    case HirExprKind::Cast:
      collectNamesExpr(static_cast<const HirCast*>(e)->operand.get(), used);
      break;
    case HirExprKind::Assign: {
      const HirAssign* a = static_cast<const HirAssign*>(e);
      collectNamesExpr(a->target.get(), used);
      collectNamesExpr(a->value.get(), used);
      break;
    }
    case HirExprKind::Call: {
      const HirCall* c = static_cast<const HirCall*>(e);
      // Indirect/RawIndirect: o callee (funcValue) tambem e' um uso — sem
      // isso o DCE removia a decl do ponteiro chamado (bug: var f = p; f()).
      if (c->funcValue) collectNamesExpr(c->funcValue.get(), used);
      for (auto& a : c->args) collectNamesExpr(a.get(), used);
      break;
    }
    case HirExprKind::New: {
      const HirNew* n = static_cast<const HirNew*>(e);
      for (auto& a : n->args) collectNamesExpr(a.get(), used);
      break;
    }
    case HirExprKind::ArrayLit: {
      const HirArrayLit* al = static_cast<const HirArrayLit*>(e);
      for (auto& el : al->elements) collectNamesExpr(el.get(), used);
      break;
    }
    case HirExprKind::Index: {
      const HirIndex* ix = static_cast<const HirIndex*>(e);
      collectNamesExpr(ix->object.get(), used);
      collectNamesExpr(ix->index.get(), used);
      break;
    }
    case HirExprKind::Member:
      collectNamesExpr(static_cast<const HirMember*>(e)->object.get(), used);
      break;
    case HirExprKind::Spawn: {
      const HirSpawnExpr* sp = static_cast<const HirSpawnExpr*>(e);
      collectNames(sp->body.get(), used); // corpo captura locais do caller
      break;
    }
    case HirExprKind::Lambda: {
      const HirLambda* l = static_cast<const HirLambda*>(e);
      for (auto& cap : l->captures)
        if (!cap.first.empty()) used.insert(cap.first);
      break;
    }
    case HirExprKind::CellTag:
    case HirExprKind::LoadAt:
      collectNamesExpr(static_cast<const HirLoadAt*>(e)->subject.get(), used);
      break;
    case HirExprKind::PtrAsOffset: {
      auto* pa = static_cast<const HirPtrAsOffset*>(e);
      if (pa->base) collectNamesExpr(pa->base.get(), used);
      if (pa->offset) collectNamesExpr(pa->offset.get(), used);
      break;
    }
    case HirExprKind::OptCtor:
      collectNamesExpr(static_cast<const HirOptCtor*>(e)->arg.get(), used);
      break;
    case HirExprKind::Await:
      collectNamesExpr(static_cast<const HirAwaitExpr*>(e)->operand.get(), used);
      break;
    default:
      break;
  }
}

void collectNames(const HirStmt* s, std::set<std::string>& used) {
  if (!s) return;
  switch (s->kind) {
    case HirStmtKind::Block:
      for (auto& st : static_cast<const HirBlock*>(s)->stmts) collectNames(st.get(), used);
      break;
    case HirStmtKind::VarDecl: {
      const HirVarDecl* vd = static_cast<const HirVarDecl*>(s);
      collectNamesExpr(vd->init.get(), used); // definição em si NÃO conta
      break;
    }
    case HirStmtKind::ExprStmt:
      collectNamesExpr(static_cast<const HirExprStmt*>(s)->expr.get(), used);
      break;
    case HirStmtKind::Return:
      collectNamesExpr(static_cast<const HirReturn*>(s)->value.get(), used);
      break;
    case HirStmtKind::If: {
      const HirIf* i = static_cast<const HirIf*>(s);
      collectNamesExpr(i->cond.get(), used);
      collectNames(i->thenBranch.get(), used);
      collectNames(i->elseBranch.get(), used);
      break;
    }
    case HirStmtKind::While: {
      const HirWhile* w = static_cast<const HirWhile*>(s);
      collectNamesExpr(w->cond.get(), used);
      collectNames(w->body.get(), used);
      break;
    }
    case HirStmtKind::DoWhile: {
      const HirDoWhile* d = static_cast<const HirDoWhile*>(s);
      collectNamesExpr(d->cond.get(), used);
      collectNames(d->body.get(), used);
      break;
    }
    case HirStmtKind::For: {
      const HirFor* f = static_cast<const HirFor*>(s);
      collectNames(f->init.get(), used);
      collectNamesExpr(f->cond.get(), used);
      collectNamesExpr(f->step.get(), used);
      collectNames(f->body.get(), used);
      break;
    }
    case HirStmtKind::Panic:
      collectNamesExpr(static_cast<const HirPanic*>(s)->message.get(), used);
      break;
    case HirStmtKind::Assert:
      collectNamesExpr(static_cast<const HirAssert*>(s)->cond.get(), used);
      break;
    case HirStmtKind::Throw:
      collectNamesExpr(static_cast<const HirThrow*>(s)->value.get(), used);
      break;
    case HirStmtKind::Try: {
      const HirTry* t = static_cast<const HirTry*>(s);
      collectNames(t->body.get(), used);
      if (t->catchBody) collectNames(t->catchBody.get(), used);
      break;
    }
    case HirStmtKind::Lock: {
      const HirLock* l = static_cast<const HirLock*>(s);
      collectNamesExpr(l->target.get(), used);
      collectNames(l->body.get(), used);
      break;
    }
    case HirStmtKind::Spawn: {
      const HirSpawn* sp = static_cast<const HirSpawn*>(s);
      collectNames(sp->body.get(), used);
      break;
    }
    case HirStmtKind::Parallel: {
      const HirParallel* p = static_cast<const HirParallel*>(s);
      for (auto& part : p->parts) collectNames(part.get(), used);
      break;
    }
    case HirStmtKind::ParallelForeach: {
      const HirParallelForeach* pf = static_cast<const HirParallelForeach*>(s);
      collectNamesExpr(pf->collection.get(), used);
      collectNames(pf->body.get(), used);
      break;
    }
    case HirStmtKind::Scratch: {
      const HirScratch* sc = static_cast<const HirScratch*>(s);
      if (sc->body) collectNames(sc->body.get(), used);
      break;
    }
    default:
      break;
  }
}

bool dceLocal(const HirVarDecl* vd, const std::set<std::string>& used) {
  if (vd->atomic || vd->isVolatile) return false;
  // tipos com criação implícita no runtime: nunca remover
  if (vd->type.kind == Type::Kind::List || vd->type.kind == Type::Kind::Mutex ||
      vd->type.kind == Type::Kind::Semaphore || vd->type.kind == Type::Kind::Event ||
      vd->type.kind == Type::Kind::Barrier)
    return false;
  if (used.count(vd->name)) return false;
  return pureExpr(vd->init.get());
}

void dceBlock(std::vector<std::unique_ptr<HirStmt>>& stmts, const std::set<std::string>& used) {
  std::vector<std::unique_ptr<HirStmt>> out;
  out.reserve(stmts.size());
  for (auto& s : stmts) {
    if (s->kind == HirStmtKind::VarDecl) {
      const HirVarDecl* vd = static_cast<const HirVarDecl*>(s.get());
      if (dceLocal(vd, used)) continue; // remove
    }
    out.push_back(std::move(s));
  }
  stmts = std::move(out);
}

void dceStmt(HirStmt* s, const std::set<std::string>& used) {
  if (!s) return;
  switch (s->kind) {
    case HirStmtKind::Block: {
      auto* b = static_cast<HirBlock*>(s);
      dceBlock(b->stmts, used);
      for (auto& st : b->stmts) dceStmt(st.get(), used);
      break;
    }
    case HirStmtKind::If: {
      auto* i = static_cast<HirIf*>(s);
      dceStmt(i->thenBranch.get(), used);
      dceStmt(i->elseBranch.get(), used);
      break;
    }
    case HirStmtKind::While: {
      auto* w = static_cast<HirWhile*>(s);
      dceStmt(w->body.get(), used);
      break;
    }
    case HirStmtKind::DoWhile: {
      auto* d = static_cast<HirDoWhile*>(s);
      dceStmt(d->body.get(), used);
      break;
    }
    case HirStmtKind::For: {
      auto* f = static_cast<HirFor*>(s);
      dceStmt(f->init.get(), used);
      dceStmt(f->body.get(), used);
      break;
    }
    case HirStmtKind::Try: {
      auto* t = static_cast<HirTry*>(s);
      dceStmt(t->body.get(), used);
      if (t->catchBody) dceStmt(t->catchBody.get(), used);
      break;
    }
    case HirStmtKind::Lock: {
      auto* l = static_cast<HirLock*>(s);
      dceStmt(l->body.get(), used);
      break;
    }
    case HirStmtKind::Spawn: {
      auto* sp = static_cast<HirSpawn*>(s);
      dceStmt(sp->body.get(), used);
      break;
    }
    case HirStmtKind::Parallel: {
      auto* p = static_cast<HirParallel*>(s);
      for (auto& part : p->parts) dceStmt(part.get(), used);
      break;
    }
    case HirStmtKind::ParallelForeach: {
      auto* pf = static_cast<HirParallelForeach*>(s);
      dceStmt(pf->body.get(), used);
      break;
    }
    case HirStmtKind::Scratch: {
      auto* sc = static_cast<HirScratch*>(s);
      if (sc->body) dceStmt(sc->body.get(), used);
      break;
    }
    default:
      break;
  }
}

// ---------------------------------------------------------------------------
// v2 MEM-008: Escape Analysis + Stack Promotion (intraprocedural + interprocedural)
// ---------------------------------------------------------------------------

bool typeIsScalarNoGc(const Type& t) {
  switch (t.kind) {
    case Type::Kind::Int:
    case Type::Kind::UInt:
    case Type::Kind::Float:
    case Type::Kind::Bool:
    case Type::Kind::Char:
    case Type::Kind::Void:
    case Type::Kind::Ptr:
    case Type::Kind::Handle:
      return true;
    default:
      return false;
  }
}

struct FnParamSummary {
  // bit i = 1 => param i (0 = `this` em metodos de instancia) NAO escapa e NAO recebe write barrier GC
  uint64_t noCaptureSafeMask = 0;
};

void analyzeFnParamEscape(const HirFunction& fn,
                          const std::unordered_map<const FunctionDecl*, FnParamSummary>& summaries,
                          const std::unordered_set<std::string>& overriddenKeys,
                          uint64_t& outSafeMask) {
  if (!fn.decl || !fn.body || fn.decl->isExtern) { outSafeMask = 0; return; }
  std::unordered_map<std::string, int> paramIndex;
  int idx = 0;
  if (fn.decl->isMethod && !fn.decl->isStatic) {
    paramIndex["this"] = idx++;
  }
  for (const auto& p : fn.params) {
    if (idx < 64) paramIndex[p.first] = idx++;
  }
  if (idx == 0) { outSafeMask = 0; return; }
  uint64_t escaped = 0;
  auto markEsc = [&](const std::string& name) {
    auto it = paramIndex.find(name);
    if (it != paramIndex.end()) escaped |= (1ULL << it->second);
  };

  std::function<void(const HirExpr*, bool)> walkExpr;
  std::function<void(const HirStmt*)> walkStmt;

  walkExpr = [&](const HirExpr* e, bool inSafeObjectPos) {
    if (!e) return;
    switch (e->kind) {
      case HirExprKind::This:
        if (!inSafeObjectPos) markEsc("this");
        break;
      case HirExprKind::Var: {
        const auto* v = static_cast<const HirVar*>(e);
        if (!v->isGlobal && !v->isThisField && !v->isConst && !inSafeObjectPos) {
          markEsc(v->name);
        }
        break;
      }
      case HirExprKind::Member: {
        const auto* m = static_cast<const HirMember*>(e);
        bool safeObj = !m->isProperty && !m->propGet && !m->isModuleTypeRef;
        walkExpr(m->object.get(), safeObj);
        break;
      }
      case HirExprKind::Index: {
        const auto* ix = static_cast<const HirIndex*>(e);
        walkExpr(ix->object.get(), true);
        walkExpr(ix->index.get(), false);
        break;
      }
      case HirExprKind::Binary: {
        const auto* b = static_cast<const HirBinary*>(e);
        bool isNullCmp = (b->op == BinOp::Eq || b->op == BinOp::Ne) &&
                         (b->lhs->kind == HirExprKind::NullLit || b->rhs->kind == HirExprKind::NullLit);
        walkExpr(b->lhs.get(), isNullCmp);
        walkExpr(b->rhs.get(), isNullCmp);
        break;
      }
      case HirExprKind::Unary: {
        const auto* u = static_cast<const HirUnary*>(e);
        walkExpr(u->operand.get(), false);
        break;
      }
      case HirExprKind::Assign: {
        const auto* a = static_cast<const HirAssign*>(e);
        // Escrita em campo GC de `param` pode disparar write barrier (le hdr em -8);
        // marca como nao-safe-para-stack-promotion se campo nao for escalar.
        if (a->target->kind == HirExprKind::Member) {
          const auto* m = static_cast<const HirMember*>(a->target.get());
          bool scalarWrite = typeIsScalarNoGc(m->type);
          walkExpr(m->object.get(), scalarWrite);
        } else if (a->target->kind == HirExprKind::Var) {
          const auto* v = static_cast<const HirVar*>(a->target.get());
          if (v->isThisField) {
            if (!typeIsScalarNoGc(v->type)) markEsc("this");
          } else {
            markEsc(v->name);
          }
        } else if (a->target->kind == HirExprKind::Index) {
          const auto* ix = static_cast<const HirIndex*>(a->target.get());
          bool scalarWrite = typeIsScalarNoGc(ix->type);
          walkExpr(ix->object.get(), scalarWrite);
          walkExpr(ix->index.get(), false);
        } else {
          walkExpr(a->target.get(), false);
        }
        walkExpr(a->value.get(), false);
        break;
      }
      case HirExprKind::Call: {
        const auto* c = static_cast<const HirCall*>(e);
        bool knownCallee = (c->kind == HirCallKind::Normal || c->kind == HirCallKind::ModuleCall) &&
                           c->resolved && !c->resolved->isExtern &&
                           (!c->resolved->isMethod || c->resolved->isStatic || c->resolved->isConstructor ||
                            !overriddenKeys.count(c->resolved->name + "#" + std::to_string(c->resolved->params.size())));
        uint64_t calleeMask = 0;
        if (knownCallee) {
          auto it = summaries.find(c->resolved);
          if (it != summaries.end()) calleeMask = it->second.noCaptureSafeMask;
        }
        for (size_t i = 0; i < c->args.size(); i++) {
          bool argSafe = knownCallee && i < 64 && ((calleeMask >> i) & 1ULL);
          walkExpr(c->args[i].get(), argSafe);
        }
        if (c->funcValue) walkExpr(c->funcValue.get(), false);
        break;
      }
      case HirExprKind::New: {
        const auto* n = static_cast<const HirNew*>(e);
        for (const auto& a : n->args) walkExpr(a.get(), false);
        break;
      }
      case HirExprKind::Cast:
        walkExpr(static_cast<const HirCast*>(e)->operand.get(), false);
        break;
      case HirExprKind::ArrayLit: {
        const auto* al = static_cast<const HirArrayLit*>(e);
        for (const auto& el : al->elements) walkExpr(el.get(), false);
        break;
      }
      case HirExprKind::TupleLit: {
        const auto* tl = static_cast<const HirTupleLit*>(e);
        for (const auto& el : tl->elements) walkExpr(el.get(), false);
        break;
      }
      case HirExprKind::OptCtor: {
        const auto* oc = static_cast<const HirOptCtor*>(e);
        walkExpr(oc->arg.get(), false);
        break;
      }
      case HirExprKind::CellTag:
        walkExpr(static_cast<const HirCellTag*>(e)->subject.get(), true);
        break;
      case HirExprKind::LoadAt:
        walkExpr(static_cast<const HirLoadAt*>(e)->subject.get(), true);
        break;
      case HirExprKind::PtrAsOffset: {
        const auto* pa = static_cast<const HirPtrAsOffset*>(e);
        walkExpr(pa->base.get(), false);
        walkExpr(pa->offset.get(), false);
        break;
      }
      case HirExprKind::Lambda: {
        const auto* l = static_cast<const HirLambda*>(e);
        for (const auto& cap : l->captures) markEsc(cap.first);
        break;
      }
      case HirExprKind::Spawn: {
        const auto* sp = static_cast<const HirSpawnExpr*>(e);
        for (const auto& cap : sp->captures) markEsc(cap.first);
        break;
      }
      case HirExprKind::Await:
        walkExpr(static_cast<const HirAwaitExpr*>(e)->operand.get(), false);
        break;
      default:
        break;
    }
  };

  walkStmt = [&](const HirStmt* s) {
    if (!s) return;
    switch (s->kind) {
      case HirStmtKind::Block:
        for (const auto& st : static_cast<const HirBlock*>(s)->stmts) walkStmt(st.get());
        break;
      case HirStmtKind::VarDecl:
        walkExpr(static_cast<const HirVarDecl*>(s)->init.get(), false);
        break;
      case HirStmtKind::ExprStmt:
        walkExpr(static_cast<const HirExprStmt*>(s)->expr.get(), false);
        break;
      case HirStmtKind::Return:
        walkExpr(static_cast<const HirReturn*>(s)->value.get(), false);
        break;
      case HirStmtKind::If: {
        const auto* i = static_cast<const HirIf*>(s);
        walkExpr(i->cond.get(), false);
        walkStmt(i->thenBranch.get());
        walkStmt(i->elseBranch.get());
        break;
      }
      case HirStmtKind::While: {
        const auto* w = static_cast<const HirWhile*>(s);
        walkExpr(w->cond.get(), false);
        walkStmt(w->body.get());
        break;
      }
      case HirStmtKind::DoWhile: {
        const auto* dw = static_cast<const HirDoWhile*>(s);
        walkStmt(dw->body.get());
        walkExpr(dw->cond.get(), false);
        break;
      }
      case HirStmtKind::For: {
        const auto* f = static_cast<const HirFor*>(s);
        walkStmt(f->init.get());
        walkExpr(f->cond.get(), false);
        walkStmt(f->body.get());
        walkExpr(f->step.get(), false);
        break;
      }
      case HirStmtKind::Assert:
        walkExpr(static_cast<const HirAssert*>(s)->cond.get(), false);
        break;
      case HirStmtKind::Panic:
        walkExpr(static_cast<const HirPanic*>(s)->message.get(), false);
        break;
      case HirStmtKind::Throw:
        walkExpr(static_cast<const HirThrow*>(s)->value.get(), false);
        break;
      case HirStmtKind::Try: {
        const auto* t = static_cast<const HirTry*>(s);
        walkStmt(t->body.get());
        walkStmt(t->catchBody.get());
        break;
      }
      case HirStmtKind::Lock: {
        const auto* l = static_cast<const HirLock*>(s);
        walkExpr(l->target.get(), false);
        walkStmt(l->body.get());
        break;
      }
      case HirStmtKind::Scratch:
        walkStmt(static_cast<const HirScratch*>(s)->body.get());
        break;
      case HirStmtKind::Spawn: {
        const auto* sp = static_cast<const HirSpawn*>(s);
        for (const auto& cap : sp->captures) markEsc(cap.first);
        break;
      }
      case HirStmtKind::Parallel: {
        const auto* p = static_cast<const HirParallel*>(s);
        for (const auto& part : p->parts) walkStmt(part.get());
        break;
      }
      case HirStmtKind::ParallelForeach: {
        const auto* pf = static_cast<const HirParallelForeach*>(s);
        walkExpr(pf->collection.get(), false);
        walkStmt(pf->body.get());
        break;
      }
      default:
        break;
    }
  };

  walkStmt(fn.body.get());
  uint64_t allMask = (idx >= 64) ? ~0ULL : ((1ULL << idx) - 1ULL);
  outSafeMask = allMask & ~escaped;
}

void runEscapeAnalysis(HirProgram& hir) {
  // 0. Detecta metodos com mesmo (nome, aridade) em multiplas classes (dispatch virtual)
  std::unordered_map<std::string, int> methodKeyCount;
  for (const auto& fn : hir.functions) {
    if (fn.decl && fn.decl->isMethod && !fn.decl->isStatic && !fn.decl->isConstructor) {
      methodKeyCount[fn.decl->name + "#" + std::to_string(fn.decl->params.size())]++;
    }
  }
  std::unordered_set<std::string> overriddenKeys;
  for (const auto& kv : methodKeyCount) {
    if (kv.second > 1) overriddenKeys.insert(kv.first);
  }

  // 1. Interprocedural fixed-point summary (3 rounds)
  std::unordered_map<const FunctionDecl*, FnParamSummary> summaries;
  for (const auto& fn : hir.functions) {
    if (!fn.decl || !fn.body || fn.decl->isExtern) continue;
    int nParams = (fn.decl->isMethod && !fn.decl->isStatic ? 1 : 0) + (int)fn.params.size();
    uint64_t allMask = (nParams >= 64) ? ~0ULL : ((1ULL << nParams) - 1ULL);
    summaries[fn.decl].noCaptureSafeMask = allMask;
  }
  for (int round = 0; round < 3; round++) {
    for (const auto& fn : hir.functions) {
      if (!fn.decl || !fn.body || fn.decl->isExtern) continue;
      uint64_t mask = 0;
      analyzeFnParamEscape(fn, summaries, overriddenKeys, mask);
      summaries[fn.decl].noCaptureSafeMask = mask;
    }
  }

  // 2. Intraprocedural Escape Analysis per function
  for (auto& fn : hir.functions) {
    if (!fn.body) continue;
    std::unordered_map<std::string, int> declCounts;
    std::unordered_map<std::string, HirVarDecl*> arrayCands;
    std::unordered_map<std::string, HirNew*> newCands;
    // Also track Span vars derived from an array candidate (arr -> span)
    std::unordered_map<std::string, std::string> spanDerivedFrom;

    std::function<void(HirStmt*)> collectCands = [&](HirStmt* s) {
      if (!s) return;
      switch (s->kind) {
        case HirStmtKind::Block:
          for (auto& st : static_cast<HirBlock*>(s)->stmts) collectCands(st.get());
          break;
        case HirStmtKind::VarDecl: {
          auto* vd = static_cast<HirVarDecl*>(s);
          declCounts[vd->name]++;
          if (vd->type.kind == Type::Kind::Array && !vd->init &&
              vd->type.arraySize > 0 &&
              (vd->storage == StoragePolicy::Stack || vd->storage == StoragePolicy::Auto) &&
              !vd->type.isSoa && typeSize(vd->type) > 0 && typeSize(vd->type) <= 65536) {
            arrayCands[vd->name] = vd;
          } else if (vd->init && vd->init->kind == HirExprKind::New &&
                     vd->type.kind == Type::Kind::Class &&
                     (vd->storage == StoragePolicy::Heap || vd->storage == StoragePolicy::Auto ||
                      vd->storage == StoragePolicy::Stack)) {
            auto* n = static_cast<HirNew*>(vd->init.get());
            if (!n->isChannel && !n->isList && !n->isMap && !n->isSet && !n->isArrayNew) {
              // Ctor (se existir) precisa ser noCapture+noGcWrite no `this` (bit 0)
              bool ctorSafe = true;
              if (n->ctor) {
                auto it = summaries.find(n->ctor);
                if (it == summaries.end() || ((it->second.noCaptureSafeMask & 1ULL) == 0))
                  ctorSafe = false;
              }
              if (ctorSafe) newCands[vd->name] = n;
            }
          } else if (vd->type.kind == Type::Kind::Span && vd->init &&
                     vd->init->kind == HirExprKind::Call) {
            auto* c = static_cast<HirCall*>(vd->init.get());
            if ((c->kind == HirCallKind::MakeSpan || c->kind == HirCallKind::SpanSlice) &&
                !c->args.empty() && c->args[0]->kind == HirExprKind::Var) {
              std::string src = static_cast<HirVar*>(c->args[0].get())->name;
              spanDerivedFrom[vd->name] = src;
            }
          }
          break;
        }
        case HirStmtKind::If: {
          auto* i = static_cast<HirIf*>(s);
          collectCands(i->thenBranch.get());
          collectCands(i->elseBranch.get());
          break;
        }
        case HirStmtKind::While:
          collectCands(static_cast<HirWhile*>(s)->body.get());
          break;
        case HirStmtKind::DoWhile:
          collectCands(static_cast<HirDoWhile*>(s)->body.get());
          break;
        case HirStmtKind::For: {
          auto* f = static_cast<HirFor*>(s);
          collectCands(f->init.get());
          collectCands(f->body.get());
          break;
        }
        case HirStmtKind::Try: {
          auto* t = static_cast<HirTry*>(s);
          collectCands(t->body.get());
          collectCands(t->catchBody.get());
          break;
        }
        case HirStmtKind::Lock:
          collectCands(static_cast<HirLock*>(s)->body.get());
          break;
        case HirStmtKind::Scratch:
          collectCands(static_cast<HirScratch*>(s)->body.get());
          break;
        default:
          break;
      }
    };
    collectCands(fn.body.get());
    if (arrayCands.empty() && newCands.empty()) continue;

    // Remove shadowed names (declared > 1 time)
    for (const auto& kv : declCounts) {
      if (kv.second > 1) {
        arrayCands.erase(kv.first);
        newCands.erase(kv.first);
      }
    }
    if (arrayCands.empty() && newCands.empty()) continue;

    std::unordered_set<std::string> escapedVars;
    auto markEsc = [&](const std::string& name) {
      escapedVars.insert(name);
      // If a Span derived from an array escapes, the backing array escapes too
      std::string cur = name;
      int hops = 0;
      while (hops++ < 8) {
        auto it = spanDerivedFrom.find(cur);
        if (it == spanDerivedFrom.end()) break;
        escapedVars.insert(it->second);
        cur = it->second;
      }
    };

    std::function<void(const HirExpr*, bool)> scanExpr;
    std::function<void(const HirStmt*)> scanStmt;

    scanExpr = [&](const HirExpr* e, bool safePos) {
      if (!e) return;
      switch (e->kind) {
        case HirExprKind::Var: {
          const auto* v = static_cast<const HirVar*>(e);
          if (!v->isGlobal && !v->isThisField && !v->isConst && !safePos) {
            markEsc(v->name);
          }
          break;
        }
        case HirExprKind::Member: {
          const auto* m = static_cast<const HirMember*>(e);
          bool safeObj = !m->isProperty && !m->propGet && !m->isModuleTypeRef;
          scanExpr(m->object.get(), safeObj);
          break;
        }
        case HirExprKind::Index: {
          const auto* ix = static_cast<const HirIndex*>(e);
          scanExpr(ix->object.get(), true);
          scanExpr(ix->index.get(), false);
          break;
        }
        case HirExprKind::Binary: {
          const auto* b = static_cast<const HirBinary*>(e);
          bool isNullCmp = (b->op == BinOp::Eq || b->op == BinOp::Ne) &&
                           (b->lhs->kind == HirExprKind::NullLit || b->rhs->kind == HirExprKind::NullLit);
          scanExpr(b->lhs.get(), isNullCmp);
          scanExpr(b->rhs.get(), isNullCmp);
          break;
        }
        case HirExprKind::Unary:
          scanExpr(static_cast<const HirUnary*>(e)->operand.get(), false);
          break;
        case HirExprKind::Assign: {
          const auto* a = static_cast<const HirAssign*>(e);
          if (a->target->kind == HirExprKind::Var) {
            const auto* v = static_cast<const HirVar*>(a->target.get());
            if (!v->isGlobal && !v->isThisField) markEsc(v->name); // reassigned candidate -> bail out
          } else if (a->target->kind == HirExprKind::Member) {
            const auto* m = static_cast<const HirMember*>(a->target.get());
            // Writing to scalar field of stack-promoted object is safe; non-scalar marks escaped
            scanExpr(m->object.get(), typeIsScalarNoGc(m->type));
          } else if (a->target->kind == HirExprKind::Index) {
            const auto* ix = static_cast<const HirIndex*>(a->target.get());
            scanExpr(ix->object.get(), typeIsScalarNoGc(ix->type));
            scanExpr(ix->index.get(), false);
          } else {
            scanExpr(a->target.get(), false);
          }
          scanExpr(a->value.get(), false);
          break;
        }
        case HirExprKind::Call: {
          const auto* c = static_cast<const HirCall*>(e);
          if (c->kind == HirCallKind::MakeSpan || c->kind == HirCallKind::SpanSlice) {
            // Safe if the Span result itself is in a safe position (e.g., assigned to tracked local Span)
            if (!c->args.empty()) scanExpr(c->args[0].get(), safePos);
            for (size_t i = 1; i < c->args.size(); i++) scanExpr(c->args[i].get(), false);
            break;
          }
          bool knownCallee = (c->kind == HirCallKind::Normal || c->kind == HirCallKind::ModuleCall) &&
                             c->resolved && !c->resolved->isExtern &&
                             (!c->resolved->isMethod || c->resolved->isStatic || c->resolved->isConstructor ||
                              !overriddenKeys.count(c->resolved->name + "#" + std::to_string(c->resolved->params.size())));
          uint64_t calleeMask = 0;
          if (knownCallee) {
            auto it = summaries.find(c->resolved);
            if (it != summaries.end()) calleeMask = it->second.noCaptureSafeMask;
          }
          for (size_t i = 0; i < c->args.size(); i++) {
            bool argSafe = knownCallee && i < 64 && ((calleeMask >> i) & 1ULL);
            scanExpr(c->args[i].get(), argSafe);
          }
          if (c->funcValue) scanExpr(c->funcValue.get(), false);
          break;
        }
        case HirExprKind::New: {
          const auto* n = static_cast<const HirNew*>(e);
          for (const auto& a : n->args) scanExpr(a.get(), false);
          break;
        }
        case HirExprKind::Cast:
          scanExpr(static_cast<const HirCast*>(e)->operand.get(), false);
          break;
        case HirExprKind::ArrayLit: {
          const auto* al = static_cast<const HirArrayLit*>(e);
          for (const auto& el : al->elements) scanExpr(el.get(), false);
          break;
        }
        case HirExprKind::TupleLit: {
          const auto* tl = static_cast<const HirTupleLit*>(e);
          for (const auto& el : tl->elements) scanExpr(el.get(), false);
          break;
        }
        case HirExprKind::OptCtor:
          scanExpr(static_cast<const HirOptCtor*>(e)->arg.get(), false);
          break;
        case HirExprKind::CellTag:
          scanExpr(static_cast<const HirCellTag*>(e)->subject.get(), true);
          break;
        case HirExprKind::LoadAt:
          scanExpr(static_cast<const HirLoadAt*>(e)->subject.get(), true);
          break;
        case HirExprKind::PtrAsOffset: {
          const auto* pa = static_cast<const HirPtrAsOffset*>(e);
          scanExpr(pa->base.get(), false);
          scanExpr(pa->offset.get(), false);
          break;
        }
        case HirExprKind::Lambda: {
          const auto* l = static_cast<const HirLambda*>(e);
          for (const auto& cap : l->captures) markEsc(cap.first);
          break;
        }
        case HirExprKind::Spawn: {
          const auto* sp = static_cast<const HirSpawnExpr*>(e);
          for (const auto& cap : sp->captures) markEsc(cap.first);
          break;
        }
        case HirExprKind::Await:
          scanExpr(static_cast<const HirAwaitExpr*>(e)->operand.get(), false);
          break;
        default:
          break;
      }
    };

    scanStmt = [&](const HirStmt* s) {
      if (!s) return;
      switch (s->kind) {
        case HirStmtKind::Block:
          for (const auto& st : static_cast<const HirBlock*>(s)->stmts) scanStmt(st.get());
          break;
        case HirStmtKind::VarDecl: {
          const auto* vd = static_cast<const HirVarDecl*>(s);
          bool initSafe = (spanDerivedFrom.count(vd->name) > 0);
          scanExpr(vd->init.get(), initSafe);
          break;
        }
        case HirStmtKind::ExprStmt:
          scanExpr(static_cast<const HirExprStmt*>(s)->expr.get(), false);
          break;
        case HirStmtKind::Return:
          scanExpr(static_cast<const HirReturn*>(s)->value.get(), false);
          break;
        case HirStmtKind::If: {
          const auto* i = static_cast<const HirIf*>(s);
          scanExpr(i->cond.get(), false);
          scanStmt(i->thenBranch.get());
          scanStmt(i->elseBranch.get());
          break;
        }
        case HirStmtKind::While: {
          const auto* w = static_cast<const HirWhile*>(s);
          scanExpr(w->cond.get(), false);
          scanStmt(w->body.get());
          break;
        }
        case HirStmtKind::DoWhile: {
          const auto* dw = static_cast<const HirDoWhile*>(s);
          scanStmt(dw->body.get());
          scanExpr(dw->cond.get(), false);
          break;
        }
        case HirStmtKind::For: {
          const auto* f = static_cast<const HirFor*>(s);
          scanStmt(f->init.get());
          scanExpr(f->cond.get(), false);
          scanStmt(f->body.get());
          scanExpr(f->step.get(), false);
          break;
        }
        case HirStmtKind::Assert:
          scanExpr(static_cast<const HirAssert*>(s)->cond.get(), false);
          break;
        case HirStmtKind::Panic:
          scanExpr(static_cast<const HirPanic*>(s)->message.get(), false);
          break;
        case HirStmtKind::Throw:
          scanExpr(static_cast<const HirThrow*>(s)->value.get(), false);
          break;
        case HirStmtKind::Try: {
          const auto* t = static_cast<const HirTry*>(s);
          scanStmt(t->body.get());
          scanStmt(t->catchBody.get());
          break;
        }
        case HirStmtKind::Lock: {
          const auto* l = static_cast<const HirLock*>(s);
          scanExpr(l->target.get(), false);
          scanStmt(l->body.get());
          break;
        }
        case HirStmtKind::Scratch:
          scanStmt(static_cast<const HirScratch*>(s)->body.get());
          break;
        case HirStmtKind::Spawn: {
          const auto* sp = static_cast<const HirSpawn*>(s);
          for (const auto& cap : sp->captures) markEsc(cap.first);
          break;
        }
        case HirStmtKind::Parallel: {
          const auto* p = static_cast<const HirParallel*>(s);
          for (const auto& part : p->parts) scanStmt(part.get());
          break;
        }
        case HirStmtKind::ParallelForeach: {
          const auto* pf = static_cast<const HirParallelForeach*>(s);
          scanExpr(pf->collection.get(), false);
          scanStmt(pf->body.get());
          break;
        }
        default:
          break;
      }
    };

    scanStmt(fn.body.get());

    for (auto& kv : arrayCands) {
      if (!escapedVars.count(kv.first)) {
        kv.second->stackPromotable = true;
      }
    }
    for (auto& kv : newCands) {
      if (!escapedVars.count(kv.first)) {
        kv.second->stackPromotable = true;
      }
    }
  }
}

// ---------------------------------------------------------------------------
// v2 CG-003 / CG-007: Dedução interprocedural de atributos (readonly, nocapture,
// nounwind, no_gc) no HIR, alimentando o backend LLVM (estilo rustc deduce_param_attrs).
// ---------------------------------------------------------------------------

void deduceFunctionAttrs(HirProgram& hir) {
  std::unordered_map<std::string, int> methodKeyCount;
  for (const auto& fn : hir.functions) {
    if (fn.decl && fn.decl->isMethod && !fn.decl->isStatic && !fn.decl->isConstructor) {
      methodKeyCount[fn.decl->name + "#" + std::to_string(fn.decl->params.size())]++;
    }
  }
  std::unordered_set<std::string> overriddenKeys;
  for (const auto& kv : methodKeyCount) {
    if (kv.second > 1) overriddenKeys.insert(kv.first);
  }

  auto isOverriddenMethod = [&](const FunctionDecl* d) -> bool {
    if (!d || !d->isMethod || d->isStatic || d->isConstructor) return false;
    return overriddenKeys.count(d->name + "#" + std::to_string(d->params.size())) > 0;
  };

  struct Deduced {
    uint64_t roMask = 0;
    uint64_t ncMask = 0;
    bool noUnwind = false;
    bool noGc = false;
  };
  std::unordered_map<const FunctionDecl*, Deduced> tab;

  // Inicializacao otimista (ponto fixo decrescente, igual GCC ipa-pure-const / rustc)
  for (const auto& fn : hir.functions) {
    if (!fn.decl || !fn.body || fn.decl->isExtern) continue;
    int nParams = (fn.decl->isMethod && !fn.decl->isStatic ? 1 : 0) + (int)fn.params.size();
    uint64_t allMask = (nParams >= 64) ? ~0ULL : (nParams > 0 ? ((1ULL << nParams) - 1ULL) : 0ULL);
    Deduced d;
    if (!isOverriddenMethod(fn.decl)) {
      d.roMask = allMask;
      d.ncMask = allMask;
    }
    d.noUnwind = true;
    d.noGc = true;
    tab[fn.decl] = d;
  }

  for (int round = 0; round < 4; round++) {
    bool changed = false;
    for (const auto& fn : hir.functions) {
      if (!fn.decl || !fn.body || fn.decl->isExtern) continue;
      std::unordered_map<std::string, int> paramIndex;
      int idx = 0;
      if (fn.decl->isMethod && !fn.decl->isStatic) paramIndex["this"] = idx++;
      for (size_t i = 0; i < fn.params.size() && idx < 64; i++) {
        paramIndex[fn.params[i].first] = idx++;
      }

      uint64_t written = 0;
      uint64_t captured = 0;
      // Params by-ref/out sao mutaveis e escapam endereco por definicao
      if (fn.decl) {
        int off = (fn.decl->isMethod && !fn.decl->isStatic) ? 1 : 0;
        for (size_t i = 0; i < fn.decl->params.size() && (int)i + off < 64; i++) {
          if (fn.decl->params[i] && fn.decl->params[i]->isByRef() && !fn.decl->params[i]->byIn) {
            written |= (1ULL << (i + off));
            captured |= (1ULL << (i + off));
          }
        }
      }
      if (isOverriddenMethod(fn.decl)) {
        written = ~0ULL;
        captured = ~0ULL;
      }

      bool mayThrow = false;
      bool mayGc = false;

      auto markCap = [&](const std::string& name) {
        auto it = paramIndex.find(name);
        if (it != paramIndex.end()) captured |= (1ULL << it->second);
      };
      auto markWr = [&](const std::string& name) {
        auto it = paramIndex.find(name);
        if (it != paramIndex.end()) written |= (1ULL << it->second);
      };

      std::function<void(const HirExpr*, bool, bool)> walkExpr;
      std::function<void(const HirStmt*)> walkStmt;

      // allowReadObj: leitura segura de campo/indice/comparacao null sem captura nem escrita
      // allowWriteObj: escrita de campo/indice sem captura (marca written, nao captured)
      walkExpr = [&](const HirExpr* e, bool allowReadObj, bool allowWriteObj) {
        if (!e) return;
        switch (e->kind) {
          case HirExprKind::This:
            if (allowWriteObj) markWr("this");
            else if (!allowReadObj) { markCap("this"); markWr("this"); }
            break;
          case HirExprKind::Var: {
            const auto* v = static_cast<const HirVar*>(e);
            if (v->isThisField) {
              if (allowWriteObj) markWr("this");
            } else if (!v->isGlobal && !v->isConst) {
              if (allowWriteObj) markWr(v->name);
              else if (!allowReadObj) { markCap(v->name); markWr(v->name); }
            }
            break;
          }
          case HirExprKind::Member: {
            const auto* m = static_cast<const HirMember*>(e);
            if (m->isProperty && m->propGet) {
              auto it = tab.find(m->propGet);
              if (it == tab.end() || !it->second.noUnwind) mayThrow = true;
              if (it == tab.end() || !it->second.noGc) mayGc = true;
              bool capSafe = (it != tab.end()) && ((it->second.ncMask & 1ULL) != 0);
              bool roSafe = (it != tab.end()) && ((it->second.roMask & 1ULL) != 0);
              walkExpr(m->object.get(), capSafe && roSafe, capSafe && !roSafe);
            } else if (m->isModuleTypeRef) {
              walkExpr(m->object.get(), false, false);
            } else {
              walkExpr(m->object.get(), !allowWriteObj, allowWriteObj);
            }
            break;
          }
          case HirExprKind::Index: {
            const auto* ix = static_cast<const HirIndex*>(e);
            walkExpr(ix->object.get(), !allowWriteObj, allowWriteObj);
            walkExpr(ix->index.get(), false, false);
            break;
          }
          case HirExprKind::Binary: {
            const auto* b = static_cast<const HirBinary*>(e);
            if (b->type.kind == Type::Kind::String && b->op == BinOp::Add) mayGc = true;
            if (b->derivedEq) {
              auto it = tab.find(b->derivedEq);
              if (it == tab.end() || !it->second.noUnwind) mayThrow = true;
              if (it == tab.end() || !it->second.noGc) mayGc = true;
            }
            if (b->derivedCmp) {
              auto it = tab.find(b->derivedCmp);
              if (it == tab.end() || !it->second.noUnwind) mayThrow = true;
              if (it == tab.end() || !it->second.noGc) mayGc = true;
            }
            bool isNullCmp = (b->op == BinOp::Eq || b->op == BinOp::Ne) &&
                             (b->lhs->kind == HirExprKind::NullLit || b->rhs->kind == HirExprKind::NullLit);
            walkExpr(b->lhs.get(), isNullCmp, false);
            walkExpr(b->rhs.get(), isNullCmp, false);
            break;
          }
          case HirExprKind::Unary: {
            const auto* u = static_cast<const HirUnary*>(e);
            bool mut = (u->op == UnOp::PreInc || u->op == UnOp::PostInc ||
                        u->op == UnOp::PreDec || u->op == UnOp::PostDec);
            walkExpr(u->operand.get(), false, mut);
            break;
          }
          case HirExprKind::Assign: {
            const auto* a = static_cast<const HirAssign*>(e);
            if (a->target->kind == HirExprKind::Member) {
              walkExpr(static_cast<const HirMember*>(a->target.get())->object.get(), false, true);
            } else if (a->target->kind == HirExprKind::Index) {
              const auto* ix = static_cast<const HirIndex*>(a->target.get());
              walkExpr(ix->object.get(), false, true);
              walkExpr(ix->index.get(), false, false);
            } else if (a->target->kind == HirExprKind::Var) {
              const auto* v = static_cast<const HirVar*>(a->target.get());
              if (v->isThisField) markWr("this");
              else { markCap(v->name); markWr(v->name); }
            } else {
              walkExpr(a->target.get(), false, true);
            }
            walkExpr(a->value.get(), false, false);
            break;
          }
          case HirExprKind::Call: {
            const auto* c = static_cast<const HirCall*>(e);
            bool knownCallee = (c->kind == HirCallKind::Normal || c->kind == HirCallKind::ModuleCall) &&
                               c->resolved && !c->resolved->isExtern && !isOverriddenMethod(c->resolved);
            uint64_t roM = 0, ncM = 0;
            if (knownCallee) {
              auto it = tab.find(c->resolved);
              if (it != tab.end()) {
                roM = it->second.roMask;
                ncM = it->second.ncMask;
                if (!it->second.noUnwind) mayThrow = true;
                if (!it->second.noGc) mayGc = true;
              } else {
                mayThrow = true;
                mayGc = true;
              }
            } else if (c->kind == HirCallKind::MapLen || c->kind == HirCallKind::SetLen ||
                       c->kind == HirCallKind::StrEq || c->kind == HirCallKind::StrCmp) {
              roM = ~0ULL;
              ncM = ~0ULL;
            } else if (c->kind == HirCallKind::ListAdd || c->kind == HirCallKind::ListPop ||
                       c->kind == HirCallKind::MapPut || c->kind == HirCallKind::MapGet ||
                       c->kind == HirCallKind::MapContains || c->kind == HirCallKind::MapRemove ||
                       c->kind == HirCallKind::MapClear ||
                       c->kind == HirCallKind::SetAdd || c->kind == HirCallKind::SetContains ||
                       c->kind == HirCallKind::SetRemove || c->kind == HirCallKind::SetClear ||
                       c->kind == HirCallKind::SetKeyAt) {
              mayGc = true;
              // arg 0 (container) nao escapa, mas e escrito em mutators
              ncM = 1ULL;
              if (c->kind == HirCallKind::MapGet || c->kind == HirCallKind::MapContains ||
                  c->kind == HirCallKind::SetContains || c->kind == HirCallKind::SetKeyAt) roM = 1ULL;
            } else if (c->kind == HirCallKind::Print) {
              ncM = ~0ULL;
              roM = ~0ULL;
            } else if (c->kind == HirCallKind::MakeSpan || c->kind == HirCallKind::SpanSlice) {
              // Span deriva ponteiro -> conservador: captura/escrita possivel
            } else if (c->kind == HirCallKind::Runtime) {
              if (c->runtimeName.rfind("hphl_shared_", 0) == 0 ||
                  c->runtimeName.rfind("hphl_str_", 0) == 0 ||
                  c->runtimeName.rfind("hphl_list_", 0) == 0 ||
                  c->runtimeName.rfind("hphl_map_", 0) == 0 ||
                  c->runtimeName.rfind("hphl_set_", 0) == 0 ||
                  c->runtimeName.rfind("hphl_gc_", 0) == 0) {
                mayGc = true;
              }
            } else {
              // Indirect, Virtual overridden, Extern, Async, ActorCall, etc.
              if (c->kind != HirCallKind::AddrOf && c->kind != HirCallKind::AddrOfFunc &&
                  c->kind != HirCallKind::EnumCtor && c->kind != HirCallKind::FromInt) {
                mayThrow = true;
              }
              if (c->kind != HirCallKind::AddrOf && c->kind != HirCallKind::AddrOfFunc) {
                mayGc = true;
              }
            }
            for (size_t i = 0; i < c->args.size(); i++) {
              bool nc = i < 64 && ((ncM >> i) & 1ULL);
              bool ro = i < 64 && ((roM >> i) & 1ULL);
              walkExpr(c->args[i].get(), nc && ro, nc && !ro);
            }
            if (c->funcValue) walkExpr(c->funcValue.get(), false, false);
            break;
          }
          case HirExprKind::New: {
            const auto* n = static_cast<const HirNew*>(e);
            if (!n->stackPromotable) mayGc = true;
            if (n->ctor) {
              auto it = tab.find(n->ctor);
              if (it == tab.end() || !it->second.noUnwind) mayThrow = true;
              if (it == tab.end() || !it->second.noGc) mayGc = true;
            }
            for (const auto& a : n->args) walkExpr(a.get(), false, false);
            break;
          }
          case HirExprKind::Cast:
            walkExpr(static_cast<const HirCast*>(e)->operand.get(), false, false);
            break;
          case HirExprKind::ArrayLit:
            mayGc = true;
            for (const auto& el : static_cast<const HirArrayLit*>(e)->elements)
              walkExpr(el.get(), false, false);
            break;
          case HirExprKind::TupleLit:
            for (const auto& el : static_cast<const HirTupleLit*>(e)->elements)
              walkExpr(el.get(), false, false);
            break;
          case HirExprKind::OptCtor:
            walkExpr(static_cast<const HirOptCtor*>(e)->arg.get(), false, false);
            break;
          case HirExprKind::CellTag:
            walkExpr(static_cast<const HirCellTag*>(e)->subject.get(), true, false);
            break;
          case HirExprKind::LoadAt:
            walkExpr(static_cast<const HirLoadAt*>(e)->subject.get(), true, false);
            break;
          case HirExprKind::PtrAsOffset: {
            const auto* pa = static_cast<const HirPtrAsOffset*>(e);
            walkExpr(pa->base.get(), false, false);
            walkExpr(pa->offset.get(), false, false);
            break;
          }
          case HirExprKind::Lambda: {
            const auto* l = static_cast<const HirLambda*>(e);
            if (!l->captures.empty()) mayGc = true;
            for (const auto& cap : l->captures) { markCap(cap.first); markWr(cap.first); }
            break;
          }
          case HirExprKind::Spawn: {
            mayGc = true;
            const auto* sp = static_cast<const HirSpawnExpr*>(e);
            for (const auto& cap : sp->captures) { markCap(cap.first); markWr(cap.first); }
            break;
          }
          case HirExprKind::Await:
            mayGc = true;
            mayThrow = true;
            walkExpr(static_cast<const HirAwaitExpr*>(e)->operand.get(), false, false);
            break;
          default:
            break;
        }
      };

      walkStmt = [&](const HirStmt* s) {
        if (!s) return;
        switch (s->kind) {
          case HirStmtKind::Block:
            for (const auto& st : static_cast<const HirBlock*>(s)->stmts) walkStmt(st.get());
            break;
          case HirStmtKind::VarDecl: {
            const auto* vd = static_cast<const HirVarDecl*>(s);
            if (vd->type.kind == Type::Kind::List || vd->type.kind == Type::Kind::Map ||
                vd->type.kind == Type::Kind::Set) mayGc = true;
            walkExpr(vd->init.get(), false, false);
            break;
          }
          case HirStmtKind::ExprStmt:
            walkExpr(static_cast<const HirExprStmt*>(s)->expr.get(), false, false);
            break;
          case HirStmtKind::Return:
            walkExpr(static_cast<const HirReturn*>(s)->value.get(), false, false);
            break;
          case HirStmtKind::If: {
            const auto* i = static_cast<const HirIf*>(s);
            walkExpr(i->cond.get(), false, false);
            walkStmt(i->thenBranch.get());
            walkStmt(i->elseBranch.get());
            break;
          }
          case HirStmtKind::While: {
            const auto* w = static_cast<const HirWhile*>(s);
            walkExpr(w->cond.get(), false, false);
            walkStmt(w->body.get());
            break;
          }
          case HirStmtKind::DoWhile: {
            const auto* dw = static_cast<const HirDoWhile*>(s);
            walkStmt(dw->body.get());
            walkExpr(dw->cond.get(), false, false);
            break;
          }
          case HirStmtKind::For: {
            const auto* f = static_cast<const HirFor*>(s);
            walkStmt(f->init.get());
            walkExpr(f->cond.get(), false, false);
            walkStmt(f->body.get());
            walkExpr(f->step.get(), false, false);
            break;
          }
          case HirStmtKind::Assert:
            walkExpr(static_cast<const HirAssert*>(s)->cond.get(), false, false);
            break;
          case HirStmtKind::Panic:
            walkExpr(static_cast<const HirPanic*>(s)->message.get(), false, false);
            break;
          case HirStmtKind::Throw:
            mayThrow = true;
            mayGc = true;
            walkExpr(static_cast<const HirThrow*>(s)->value.get(), false, false);
            break;
          case HirStmtKind::Try: {
            mayThrow = true;
            mayGc = true;
            const auto* t = static_cast<const HirTry*>(s);
            walkStmt(t->body.get());
            walkStmt(t->catchBody.get());
            break;
          }
          case HirStmtKind::Lock: {
            const auto* l = static_cast<const HirLock*>(s);
            walkExpr(l->target.get(), false, false);
            walkStmt(l->body.get());
            break;
          }
          case HirStmtKind::Scratch:
            mayGc = true;
            walkStmt(static_cast<const HirScratch*>(s)->body.get());
            break;
          case HirStmtKind::Spawn: {
            mayGc = true;
            const auto* sp = static_cast<const HirSpawn*>(s);
            for (const auto& cap : sp->captures) { markCap(cap.first); markWr(cap.first); }
            break;
          }
          case HirStmtKind::Parallel: {
            mayGc = true;
            const auto* p = static_cast<const HirParallel*>(s);
            for (const auto& part : p->parts) walkStmt(part.get());
            break;
          }
          case HirStmtKind::ParallelForeach: {
            mayGc = true;
            const auto* pf = static_cast<const HirParallelForeach*>(s);
            walkExpr(pf->collection.get(), false, false);
            walkStmt(pf->body.get());
            break;
          }
          default:
            break;
        }
      };

      walkStmt(fn.body.get());

      uint64_t allMask = (idx >= 64) ? ~0ULL : (idx > 0 ? ((1ULL << idx) - 1ULL) : 0ULL);
      Deduced next;
      next.roMask = allMask & ~written;
      next.ncMask = allMask & ~captured;
      next.noUnwind = !mayThrow;
      next.noGc = !mayGc;
      Deduced& prev = tab[fn.decl];
      if (prev.roMask != next.roMask || prev.ncMask != next.ncMask ||
          prev.noUnwind != next.noUnwind || prev.noGc != next.noGc) {
        prev = next;
        changed = true;
      }
    }
    if (!changed) break;
  }

  for (auto& fn : hir.functions) {
    if (!fn.decl || !fn.body || fn.decl->isExtern) continue;
    auto it = tab.find(fn.decl);
    if (it != tab.end()) {
      fn.paramReadOnlyMask = it->second.roMask;
      fn.paramNoCaptureMask = it->second.ncMask;
      fn.deducedNoUnwind = it->second.noUnwind;
      fn.deducedNoGc = it->second.noGc;
    }
  }
}

// ---------------------------------------------------------------------------
// v2 CG-005: Closed-World Static Devirtualization + HIR Small-Function Inliner
// ---------------------------------------------------------------------------

void devirtualizeHir(HirProgram& hir, const Semantic* sem) {
  if (!sem) return;

  // 1. Classes que possuem subclasses (closed-world hierarchy)
  std::unordered_set<std::string> hasSubclass;
  for (const auto& [canon, ci] : sem->classes()) {
    (void)canon;
    if (!ci.base.empty()) hasSubclass.insert(ci.base);
  }

  for (auto& fn : hir.functions) {
    if (!fn.body) continue;

    // 2. Rastreia locais inicializados com `new C(...)` e nunca reatribuídos
    std::unordered_map<std::string, int> declCount;
    std::unordered_map<std::string, std::string> concreteLocal;
    std::unordered_set<std::string> reassigned;

    std::function<void(const HirExpr*)> scanReassignExpr;
    std::function<void(const HirStmt*)> scanReassignStmt;
    scanReassignExpr = [&](const HirExpr* e) {
      if (!e) return;
      switch (e->kind) {
        case HirExprKind::Assign: {
          auto* a = static_cast<const HirAssign*>(e);
          if (a->target && a->target->kind == HirExprKind::Var) {
            auto* v = static_cast<const HirVar*>(a->target.get());
            if (!v->isGlobal && !v->isThisField) reassigned.insert(v->name);
          }
          scanReassignExpr(a->target.get());
          scanReassignExpr(a->value.get());
          break;
        }
        case HirExprKind::Call: {
          auto* c = static_cast<const HirCall*>(e);
          for (const auto& a : c->args) {
            // Se passado como ref/out pode ser reatribuido
            if (a && a->kind == HirExprKind::Var) {
              if (c->kind == HirCallKind::AddrOf)
                reassigned.insert(static_cast<const HirVar*>(a.get())->name);
            }
            scanReassignExpr(a.get());
          }
          if (c->funcValue) scanReassignExpr(c->funcValue.get());
          break;
        }
        case HirExprKind::Binary: {
          auto* b = static_cast<const HirBinary*>(e);
          scanReassignExpr(b->lhs.get());
          scanReassignExpr(b->rhs.get());
          break;
        }
        case HirExprKind::Unary:
          scanReassignExpr(static_cast<const HirUnary*>(e)->operand.get());
          break;
        case HirExprKind::Member:
          scanReassignExpr(static_cast<const HirMember*>(e)->object.get());
          break;
        case HirExprKind::Index: {
          auto* ix = static_cast<const HirIndex*>(e);
          scanReassignExpr(ix->object.get());
          scanReassignExpr(ix->index.get());
          break;
        }
        case HirExprKind::Cast:
          scanReassignExpr(static_cast<const HirCast*>(e)->operand.get());
          break;
        case HirExprKind::New:
          for (const auto& a : static_cast<const HirNew*>(e)->args) scanReassignExpr(a.get());
          break;
        default: break;
      }
    };
    scanReassignStmt = [&](const HirStmt* s) {
      if (!s) return;
      switch (s->kind) {
        case HirStmtKind::Block:
          for (const auto& st : static_cast<const HirBlock*>(s)->stmts) scanReassignStmt(st.get());
          break;
        case HirStmtKind::VarDecl: {
          auto* vd = static_cast<const HirVarDecl*>(s);
          declCount[vd->name]++;
          if (vd->init && vd->init->kind == HirExprKind::New) {
            auto* n = static_cast<const HirNew*>(vd->init.get());
            if (!n->isChannel && !n->isList && !n->isMap && !n->isSet && !n->isArrayNew && !n->className.empty()) {
              concreteLocal[vd->name] = n->className;
            }
          }
          scanReassignExpr(vd->init.get());
          break;
        }
        case HirStmtKind::ExprStmt:
          scanReassignExpr(static_cast<const HirExprStmt*>(s)->expr.get());
          break;
        case HirStmtKind::Return:
          scanReassignExpr(static_cast<const HirReturn*>(s)->value.get());
          break;
        case HirStmtKind::If: {
          auto* i = static_cast<const HirIf*>(s);
          scanReassignExpr(i->cond.get());
          scanReassignStmt(i->thenBranch.get());
          scanReassignStmt(i->elseBranch.get());
          break;
        }
        case HirStmtKind::While: {
          auto* w = static_cast<const HirWhile*>(s);
          scanReassignExpr(w->cond.get());
          scanReassignStmt(w->body.get());
          break;
        }
        case HirStmtKind::DoWhile: {
          auto* dw = static_cast<const HirDoWhile*>(s);
          scanReassignStmt(dw->body.get());
          scanReassignExpr(dw->cond.get());
          break;
        }
        case HirStmtKind::For: {
          auto* f = static_cast<const HirFor*>(s);
          scanReassignStmt(f->init.get());
          scanReassignExpr(f->cond.get());
          scanReassignStmt(f->body.get());
          scanReassignExpr(f->step.get());
          break;
        }
        case HirStmtKind::Try: {
          auto* t = static_cast<const HirTry*>(s);
          scanReassignStmt(t->body.get());
          scanReassignStmt(t->catchBody.get());
          break;
        }
        case HirStmtKind::Lock:
          scanReassignExpr(static_cast<const HirLock*>(s)->target.get());
          scanReassignStmt(static_cast<const HirLock*>(s)->body.get());
          break;
        case HirStmtKind::Scratch:
          scanReassignStmt(static_cast<const HirScratch*>(s)->body.get());
          break;
        case HirStmtKind::Parallel:
          for (const auto& p : static_cast<const HirParallel*>(s)->parts) scanReassignStmt(p.get());
          break;
        case HirStmtKind::ParallelForeach:
          scanReassignStmt(static_cast<const HirParallelForeach*>(s)->body.get());
          break;
        default: break;
      }
    };
    scanReassignStmt(fn.body.get());

    // 3. Devirtualiza chamadas em classes folha ou tipo dinâmico provado
    std::function<void(HirExpr*)> rewriteExpr;
    std::function<void(HirStmt*)> rewriteStmt;
    rewriteExpr = [&](HirExpr* e) {
      if (!e) return;
      switch (e->kind) {
        case HirExprKind::Call: {
          auto* c = static_cast<HirCall*>(e);
          for (auto& a : c->args) rewriteExpr(a.get());
          if (c->funcValue) rewriteExpr(c->funcValue.get());
          if ((c->kind == HirCallKind::Normal || c->kind == HirCallKind::ModuleCall) &&
              c->resolved && c->resolved->isMethod && !c->resolved->isStatic &&
              !c->isBaseCall && !c->args.empty()) {
            const HirExpr* recv = c->args[0].get();
            std::string knownClass;
            if (recv->kind == HirExprKind::New) {
              auto* n = static_cast<const HirNew*>(recv);
              if (!n->isChannel && !n->isList && !n->isMap && !n->isSet && !n->isArrayNew) knownClass = n->className;
            } else if (recv->kind == HirExprKind::Var) {
              auto* v = static_cast<const HirVar*>(recv);
              if (!v->isGlobal && !v->isThisField && declCount[v->name] == 1 && !reassigned.count(v->name)) {
                auto it = concreteLocal.find(v->name);
                if (it != concreteLocal.end()) knownClass = it->second;
              }
            }
            if (knownClass.empty() && recv->type.kind == Type::Kind::Class && !recv->type.name.empty()) {
              auto cit = sem->classes().find(recv->type.name);
              if (cit != sem->classes().end() && cit->second.decl &&
                  !cit->second.decl->isInterface && !hasSubclass.count(recv->type.name)) {
                knownClass = recv->type.name;
              }
            }
            if (!knownClass.empty()) {
              int vslot = sem->vslotOf(c->resolved->name, c->resolved->params.size());
              if (vslot >= 0) {
                if (FunctionDecl* impl = sem->findOverrideIn(knownClass, vslot)) {
                  c->resolved = impl;
                }
              }
              c->isDevirtualized = true;
            }
          }
          break;
        }
        case HirExprKind::Binary: {
          auto* b = static_cast<HirBinary*>(e);
          rewriteExpr(b->lhs.get());
          rewriteExpr(b->rhs.get());
          break;
        }
        case HirExprKind::Unary:
          rewriteExpr(static_cast<HirUnary*>(e)->operand.get());
          break;
        case HirExprKind::Assign: {
          auto* a = static_cast<HirAssign*>(e);
          rewriteExpr(a->target.get());
          rewriteExpr(a->value.get());
          break;
        }
        case HirExprKind::Member:
          rewriteExpr(static_cast<HirMember*>(e)->object.get());
          break;
        case HirExprKind::Index: {
          auto* ix = static_cast<HirIndex*>(e);
          rewriteExpr(ix->object.get());
          rewriteExpr(ix->index.get());
          break;
        }
        case HirExprKind::Cast:
          rewriteExpr(static_cast<HirCast*>(e)->operand.get());
          break;
        case HirExprKind::New:
          for (auto& a : static_cast<HirNew*>(e)->args) rewriteExpr(a.get());
          break;
        case HirExprKind::ArrayLit:
          for (auto& el : static_cast<HirArrayLit*>(e)->elements) rewriteExpr(el.get());
          break;
        case HirExprKind::TupleLit:
          for (auto& el : static_cast<HirTupleLit*>(e)->elements) rewriteExpr(el.get());
          break;
        case HirExprKind::OptCtor:
          rewriteExpr(static_cast<HirOptCtor*>(e)->arg.get());
          break;
        default: break;
      }
    };
    rewriteStmt = [&](HirStmt* s) {
      if (!s) return;
      switch (s->kind) {
        case HirStmtKind::Block:
          for (auto& st : static_cast<HirBlock*>(s)->stmts) rewriteStmt(st.get());
          break;
        case HirStmtKind::VarDecl:
          rewriteExpr(static_cast<HirVarDecl*>(s)->init.get());
          break;
        case HirStmtKind::ExprStmt:
          rewriteExpr(static_cast<HirExprStmt*>(s)->expr.get());
          break;
        case HirStmtKind::Return:
          rewriteExpr(static_cast<HirReturn*>(s)->value.get());
          break;
        case HirStmtKind::If: {
          auto* i = static_cast<HirIf*>(s);
          rewriteExpr(i->cond.get());
          rewriteStmt(i->thenBranch.get());
          rewriteStmt(i->elseBranch.get());
          break;
        }
        case HirStmtKind::While: {
          auto* w = static_cast<HirWhile*>(s);
          rewriteExpr(w->cond.get());
          rewriteStmt(w->body.get());
          break;
        }
        case HirStmtKind::DoWhile: {
          auto* dw = static_cast<HirDoWhile*>(s);
          rewriteStmt(dw->body.get());
          rewriteExpr(dw->cond.get());
          break;
        }
        case HirStmtKind::For: {
          auto* f = static_cast<HirFor*>(s);
          rewriteStmt(f->init.get());
          rewriteExpr(f->cond.get());
          rewriteStmt(f->body.get());
          rewriteExpr(f->step.get());
          break;
        }
        case HirStmtKind::Try: {
          auto* t = static_cast<HirTry*>(s);
          rewriteStmt(t->body.get());
          rewriteStmt(t->catchBody.get());
          break;
        }
        case HirStmtKind::Lock:
          rewriteExpr(static_cast<HirLock*>(s)->target.get());
          rewriteStmt(static_cast<HirLock*>(s)->body.get());
          break;
        case HirStmtKind::Scratch:
          rewriteStmt(static_cast<HirScratch*>(s)->body.get());
          break;
        case HirStmtKind::Parallel:
          for (auto& p : static_cast<HirParallel*>(s)->parts) rewriteStmt(p.get());
          break;
        case HirStmtKind::ParallelForeach:
          rewriteStmt(static_cast<HirParallelForeach*>(s)->body.get());
          break;
        default: break;
      }
    };
    rewriteStmt(fn.body.get());
  }
}

bool isScalarInlineRet(const Type& t) {
  return t.kind == Type::Kind::Int || t.kind == Type::Kind::UInt ||
         t.kind == Type::Kind::Float || t.kind == Type::Kind::Bool ||
         t.kind == Type::Kind::Char;
}

bool isSimplePureArg(const HirExpr* e) {
  if (!e) return false;
  switch (e->kind) {
    case HirExprKind::IntLit:
    case HirExprKind::FloatLit:
    case HirExprKind::BoolLit:
    case HirExprKind::CharLit:
    case HirExprKind::NullLit:
    case HirExprKind::This:
      return true;
    case HirExprKind::Var: {
      auto* v = static_cast<const HirVar*>(e);
      return !v->atomic;
    }
    case HirExprKind::Member: {
      auto* m = static_cast<const HirMember*>(e);
      return !m->isProperty && !m->propGet && !m->fieldAtomic && !m->isSoaField &&
             !m->isModuleTypeRef && !m->isEnumCtor && isSimplePureArg(m->object.get());
    }
    default:
      return false;
  }
}

std::unique_ptr<HirExpr> cloneHirExpr(const HirExpr* e) {
  if (!e) return nullptr;
  switch (e->kind) {
    case HirExprKind::IntLit: {
      auto* x = static_cast<const HirIntLit*>(e);
      auto c = std::make_unique<HirIntLit>(*x);
      return c;
    }
    case HirExprKind::FloatLit:
      return std::make_unique<HirFloatLit>(*static_cast<const HirFloatLit*>(e));
    case HirExprKind::BoolLit:
      return std::make_unique<HirBoolLit>(*static_cast<const HirBoolLit*>(e));
    case HirExprKind::CharLit:
      return std::make_unique<HirCharLit>(*static_cast<const HirCharLit*>(e));
    case HirExprKind::NullLit: {
      auto c = std::make_unique<HirNullLit>();
      c->type = e->type;
      return c;
    }
    case HirExprKind::This: {
      auto c = std::make_unique<HirThis>();
      c->type = e->type;
      return c;
    }
    case HirExprKind::Var:
      return std::make_unique<HirVar>(*static_cast<const HirVar*>(e));
    case HirExprKind::Member: {
      auto* x = static_cast<const HirMember*>(e);
      auto c = std::make_unique<HirMember>();
      c->type = x->type;
      c->object = cloneHirExpr(x->object.get());
      c->member = x->member;
      c->fieldOffset = x->fieldOffset;
      c->bitOffset = x->bitOffset;
      c->bitWidth = x->bitWidth;
      c->bitUnitSize = x->bitUnitSize;
      c->isEnumConst = x->isEnumConst;
      c->enumValue = x->enumValue;
      c->isArrayLength = x->isArrayLength;
      c->arraySize = x->arraySize;
      c->isListLength = x->isListLength;
      c->isStringLength = x->isStringLength;
      c->isMapLength = x->isMapLength;
      c->isSetLength = x->isSetLength;
      c->isSpanLength = x->isSpanLength;
      c->isSpanData = x->isSpanData;
      c->isVectorSwizzle = x->isVectorSwizzle;
      c->swizzleIndices = x->swizzleIndices;
      return c;
    }
    case HirExprKind::Binary: {
      auto* x = static_cast<const HirBinary*>(e);
      auto c = std::make_unique<HirBinary>();
      c->type = x->type;
      c->op = x->op;
      c->lhs = cloneHirExpr(x->lhs.get());
      c->rhs = cloneHirExpr(x->rhs.get());
      return c;
    }
    case HirExprKind::Unary: {
      auto* x = static_cast<const HirUnary*>(e);
      auto c = std::make_unique<HirUnary>();
      c->type = x->type;
      c->op = x->op;
      c->operand = cloneHirExpr(x->operand.get());
      return c;
    }
    case HirExprKind::Cast: {
      auto* x = static_cast<const HirCast*>(e);
      auto c = std::make_unique<HirCast>();
      c->type = x->type;
      c->target = x->target;
      c->operand = cloneHirExpr(x->operand.get());
      return c;
    }
    default:
      return nullptr;
  }
}

void inlineSmallHirFunctions(HirProgram& hir) {
  std::unordered_map<std::string, int> methodKeyCount;
  for (const auto& fn : hir.functions) {
    if (fn.decl && fn.decl->isMethod && !fn.decl->isStatic && !fn.decl->isConstructor) {
      methodKeyCount[fn.decl->name + "#" + std::to_string(fn.decl->params.size())]++;
    }
  }
  std::unordered_set<std::string> overriddenKeys;
  for (const auto& kv : methodKeyCount) {
    if (kv.second > 1) overriddenKeys.insert(kv.first);
  }

  struct InlineCand {
    const HirFunction* fn = nullptr;
    const HirExpr* retExpr = nullptr;
    bool isMethod = false;
    bool isOverridden = false;
    std::unordered_map<std::string, int> paramIdx; // name -> call arg index (0=this if method)
    std::vector<int> useCounts;
  };
  std::unordered_map<const FunctionDecl*, InlineCand> cands;

  for (const auto& fn : hir.functions) {
    if (!fn.decl || !fn.body || fn.decl->isExtern || fn.decl->isEntryPoint ||
        fn.decl->isConstructor || fn.decl->isAsync || fn.decl->isNoInline) continue;
    if (!fn.hasReturnType || !isScalarInlineRet(fn.returnType)) continue;
    bool hasByRef = false;
    for (const auto& p : fn.decl->params) {
      if (p && p->isByRef() && !p->byIn) { hasByRef = true; break; }
    }
    if (hasByRef) continue;

    // Extrai único statement `return expr;`
    const HirBlock* b = fn.body.get();
    while (b && b->stmts.size() == 1 && b->stmts[0]->kind == HirStmtKind::Block) {
      b = static_cast<const HirBlock*>(b->stmts[0].get());
    }
    if (!b || b->stmts.size() != 1 || b->stmts[0]->kind != HirStmtKind::Return) continue;
    auto* ret = static_cast<const HirReturn*>(b->stmts[0].get());
    if (!ret->value) continue;

    InlineCand cand;
    cand.fn = &fn;
    cand.retExpr = ret->value.get();
    cand.isMethod = fn.isMethod && !fn.decl->isStatic;
    cand.isOverridden = cand.isMethod &&
                        overriddenKeys.count(fn.decl->name + "#" + std::to_string(fn.decl->params.size())) > 0;
    int off = cand.isMethod ? 1 : 0;
    if (cand.isMethod) cand.paramIdx["this"] = 0;
    for (size_t i = 0; i < fn.params.size(); i++) {
      cand.paramIdx[fn.params[i].first] = (int)i + off;
    }
    cand.useCounts.assign(fn.params.size() + (size_t)off, 0);

    int nodes = 0;
    int maxNodes = (fn.decl->isAlwaysInline || fn.decl->isInline) ? 64 : 24;
    bool ok = true;
    std::function<void(const HirExpr*)> checkExpr = [&](const HirExpr* e) {
      if (!e || !ok) return;
      if (++nodes > maxNodes) { ok = false; return; }
      switch (e->kind) {
        case HirExprKind::IntLit:
        case HirExprKind::FloatLit:
        case HirExprKind::BoolLit:
        case HirExprKind::CharLit:
        case HirExprKind::NullLit:
          break;
        case HirExprKind::This:
          if (!cand.isMethod) { ok = false; return; }
          cand.useCounts[0]++;
          break;
        case HirExprKind::Var: {
          auto* v = static_cast<const HirVar*>(e);
          if (v->atomic) { ok = false; return; }
          if (v->isThisField) {
            if (!cand.isMethod) { ok = false; return; }
            cand.useCounts[0]++;
          } else if (!v->isGlobal && !v->isConst) {
            auto it = cand.paramIdx.find(v->name);
            if (it == cand.paramIdx.end()) { ok = false; return; }
            cand.useCounts[it->second]++;
          }
          break;
        }
        case HirExprKind::Member: {
          auto* m = static_cast<const HirMember*>(e);
          if (m->isProperty || m->propGet || m->fieldAtomic || m->isSoaField ||
              m->isModuleTypeRef || m->isEnumCtor || m->isGlobalRef ||
              m->isListLength || m->isStringLength || m->isMapLength || m->isSetLength ||
              m->isWait || m->isTaskCancelled || m->isResultValue || m->isResultError ||
              m->isOptionValue) {
            ok = false;
            return;
          }
          checkExpr(m->object.get());
          break;
        }
        case HirExprKind::Binary: {
          auto* bin = static_cast<const HirBinary*>(e);
          if (bin->derivedEq || bin->derivedCmp || bin->strEqBin ||
              bin->type.kind == Type::Kind::String ||
              bin->op == BinOp::Div || bin->op == BinOp::Mod) {
            ok = false;
            return;
          }
          checkExpr(bin->lhs.get());
          checkExpr(bin->rhs.get());
          break;
        }
        case HirExprKind::Unary: {
          auto* u = static_cast<const HirUnary*>(e);
          if (u->op != UnOp::Neg && u->op != UnOp::Not && u->op != UnOp::BitNot) {
            ok = false;
            return;
          }
          checkExpr(u->operand.get());
          break;
        }
        case HirExprKind::Cast:
          checkExpr(static_cast<const HirCast*>(e)->operand.get());
          break;
        default:
          ok = false;
          return;
      }
    };
    checkExpr(ret->value.get());
    if (ok) cands[fn.decl] = std::move(cand);
  }

  if (cands.empty()) return;

  std::function<std::unique_ptr<HirExpr>(const HirExpr*, const InlineCand&, const HirCall*)> subst;
  subst = [&](const HirExpr* e, const InlineCand& cand, const HirCall* call) -> std::unique_ptr<HirExpr> {
    if (!e) return nullptr;
    switch (e->kind) {
      case HirExprKind::This:
        return cloneHirExpr(call->args[0].get());
      case HirExprKind::Var: {
        auto* v = static_cast<const HirVar*>(e);
        if (v->isThisField) {
          auto m = std::make_unique<HirMember>();
          m->object = cloneHirExpr(call->args[0].get());
          m->member = v->name;
          m->fieldOffset = v->thisFieldOffset;
          m->type = v->type;
          return m;
        }
        if (!v->isGlobal && !v->isConst) {
          auto it = cand.paramIdx.find(v->name);
          if (it != cand.paramIdx.end()) return cloneHirExpr(call->args[it->second].get());
        }
        return std::make_unique<HirVar>(*v);
      }
      case HirExprKind::Member: {
        auto* x = static_cast<const HirMember*>(e);
        auto c = std::make_unique<HirMember>();
        c->type = x->type;
        c->object = subst(x->object.get(), cand, call);
        c->member = x->member;
        c->fieldOffset = x->fieldOffset;
        c->bitOffset = x->bitOffset;
        c->bitWidth = x->bitWidth;
        c->bitUnitSize = x->bitUnitSize;
        c->isEnumConst = x->isEnumConst;
        c->enumValue = x->enumValue;
        c->isArrayLength = x->isArrayLength;
        c->arraySize = x->arraySize;
        c->isSpanLength = x->isSpanLength;
        c->isSpanData = x->isSpanData;
        c->isVectorSwizzle = x->isVectorSwizzle;
        c->swizzleIndices = x->swizzleIndices;
        return c;
      }
      case HirExprKind::Binary: {
        auto* x = static_cast<const HirBinary*>(e);
        auto c = std::make_unique<HirBinary>();
        c->type = x->type;
        c->op = x->op;
        c->lhs = subst(x->lhs.get(), cand, call);
        c->rhs = subst(x->rhs.get(), cand, call);
        return c;
      }
      case HirExprKind::Unary: {
        auto* x = static_cast<const HirUnary*>(e);
        auto c = std::make_unique<HirUnary>();
        c->type = x->type;
        c->op = x->op;
        c->operand = subst(x->operand.get(), cand, call);
        return c;
      }
      case HirExprKind::Cast: {
        auto* x = static_cast<const HirCast*>(e);
        auto c = std::make_unique<HirCast>();
        c->type = x->type;
        c->target = x->target;
        c->operand = subst(x->operand.get(), cand, call);
        return c;
      }
      default:
        return cloneHirExpr(e);
    }
  };

  std::function<void(std::unique_ptr<HirExpr>&, const FunctionDecl*)> inlineInExpr;
  std::function<void(HirStmt*, const FunctionDecl*)> inlineInStmt;

  inlineInExpr = [&](std::unique_ptr<HirExpr>& ep, const FunctionDecl* curFn) {
    if (!ep) return;
    HirExpr* e = ep.get();
    switch (e->kind) {
      case HirExprKind::Call: {
        auto* c = static_cast<HirCall*>(e);
        for (auto& a : c->args) inlineInExpr(a, curFn);
        if (c->funcValue) inlineInExpr(c->funcValue, curFn);
        if ((c->kind == HirCallKind::Normal || c->kind == HirCallKind::ModuleCall) &&
            c->resolved && c->resolved != curFn) {
          auto it = cands.find(c->resolved);
          if (it != cands.end()) {
            const InlineCand& cand = it->second;
            if ((!cand.isOverridden || c->isDevirtualized) &&
                c->args.size() == cand.useCounts.size() &&
                c->type == cand.fn->returnType) {
              bool argsOk = true;
              for (size_t i = 0; i < c->args.size(); i++) {
                // Evita duplicação ou descarte de efeitos colaterais e exige tipo compatível
                if (!isSimplePureArg(c->args[i].get())) { argsOk = false; break; }
                if (cand.isMethod && i == 0) {
                  if (c->args[0]->type.kind != Type::Kind::Class) { argsOk = false; break; }
                } else {
                  size_t pi = cand.isMethod ? i - 1 : i;
                  if (pi < cand.fn->params.size() && !(c->args[i]->type == cand.fn->params[pi].second)) {
                    argsOk = false;
                    break;
                  }
                }
              }
              if (argsOk) {
                auto inlined = subst(cand.retExpr, cand, c);
                if (inlined) {
                  ep = std::move(inlined);
                }
              }
            }
          }
        }
        break;
      }
      case HirExprKind::Binary: {
        auto* b = static_cast<HirBinary*>(e);
        inlineInExpr(b->lhs, curFn);
        inlineInExpr(b->rhs, curFn);
        break;
      }
      case HirExprKind::Unary:
        inlineInExpr(static_cast<HirUnary*>(e)->operand, curFn);
        break;
      case HirExprKind::Assign: {
        auto* a = static_cast<HirAssign*>(e);
        inlineInExpr(a->target, curFn);
        inlineInExpr(a->value, curFn);
        break;
      }
      case HirExprKind::Member:
        inlineInExpr(static_cast<HirMember*>(e)->object, curFn);
        break;
      case HirExprKind::Index: {
        auto* ix = static_cast<HirIndex*>(e);
        inlineInExpr(ix->object, curFn);
        inlineInExpr(ix->index, curFn);
        break;
      }
      case HirExprKind::Cast:
        inlineInExpr(static_cast<HirCast*>(e)->operand, curFn);
        break;
      case HirExprKind::New:
        for (auto& a : static_cast<HirNew*>(e)->args) inlineInExpr(a, curFn);
        break;
      case HirExprKind::ArrayLit:
        for (auto& el : static_cast<HirArrayLit*>(e)->elements) inlineInExpr(el, curFn);
        break;
      case HirExprKind::TupleLit:
        for (auto& el : static_cast<HirTupleLit*>(e)->elements) inlineInExpr(el, curFn);
        break;
      case HirExprKind::OptCtor:
        inlineInExpr(static_cast<HirOptCtor*>(e)->arg, curFn);
        break;
      default: break;
    }
  };

  inlineInStmt = [&](HirStmt* s, const FunctionDecl* curFn) {
    if (!s) return;
    switch (s->kind) {
      case HirStmtKind::Block:
        for (auto& st : static_cast<HirBlock*>(s)->stmts) inlineInStmt(st.get(), curFn);
        break;
      case HirStmtKind::VarDecl:
        inlineInExpr(static_cast<HirVarDecl*>(s)->init, curFn);
        break;
      case HirStmtKind::ExprStmt:
        inlineInExpr(static_cast<HirExprStmt*>(s)->expr, curFn);
        break;
      case HirStmtKind::Return:
        inlineInExpr(static_cast<HirReturn*>(s)->value, curFn);
        break;
      case HirStmtKind::If: {
        auto* i = static_cast<HirIf*>(s);
        inlineInExpr(i->cond, curFn);
        inlineInStmt(i->thenBranch.get(), curFn);
        inlineInStmt(i->elseBranch.get(), curFn);
        break;
      }
      case HirStmtKind::While: {
        auto* w = static_cast<HirWhile*>(s);
        inlineInExpr(w->cond, curFn);
        inlineInStmt(w->body.get(), curFn);
        break;
      }
      case HirStmtKind::DoWhile: {
        auto* dw = static_cast<HirDoWhile*>(s);
        inlineInStmt(dw->body.get(), curFn);
        inlineInExpr(dw->cond, curFn);
        break;
      }
      case HirStmtKind::For: {
        auto* f = static_cast<HirFor*>(s);
        inlineInStmt(f->init.get(), curFn);
        inlineInExpr(f->cond, curFn);
        inlineInStmt(f->body.get(), curFn);
        inlineInExpr(f->step, curFn);
        break;
      }
      case HirStmtKind::Try: {
        auto* t = static_cast<HirTry*>(s);
        inlineInStmt(t->body.get(), curFn);
        inlineInStmt(t->catchBody.get(), curFn);
        break;
      }
      case HirStmtKind::Lock:
        inlineInExpr(static_cast<HirLock*>(s)->target, curFn);
        inlineInStmt(static_cast<HirLock*>(s)->body.get(), curFn);
        break;
      case HirStmtKind::Scratch:
        inlineInStmt(static_cast<HirScratch*>(s)->body.get(), curFn);
        break;
      case HirStmtKind::Parallel:
        for (auto& p : static_cast<HirParallel*>(s)->parts) inlineInStmt(p.get(), curFn);
        break;
      case HirStmtKind::ParallelForeach:
        inlineInStmt(static_cast<HirParallelForeach*>(s)->body.get(), curFn);
        break;
      default: break;
    }
  };

  for (auto& fn : hir.functions) {
    if (!fn.body) continue;
    inlineInStmt(fn.body.get(), fn.decl);
  }
}

} // namespace

// ---------------------------------------------------------------------------
// API pública
// ---------------------------------------------------------------------------

void hirOptimize(HirProgram& hir, const Semantic* sem) {
  // 0: CG-005 Devirtualização estática (closed-world) + Inlining HIR leve
  devirtualizeHir(hir, sem);
  inlineSmallHirFunctions(hir);

  for (auto& fn : hir.functions) {
    if (!fn.body) continue;

    // 1+2: folding + dead branch até o ponto fixo (poucas iterações bastam)
    bool changed = true;
    int rounds = 0;
    while (changed && rounds < 4) {
      changed = false;
      simplifyList(fn.body->stmts, changed);
      rounds++;
    }

    // 3: DCE de locais não usados (nomes usados em toda a função)
    std::set<std::string> used;
    collectNames(fn.body.get(), used);
    dceStmt(fn.body.get(), used);
  }

  // 4: MEM-008 Escape Analysis + Stack Promotion
  runEscapeAnalysis(hir);

  // 5: CG-003 / CG-007 Dedução de atributos interprocedurais
  deduceFunctionAttrs(hir);
}

} // namespace hphl