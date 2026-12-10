#include "semantic.h"
#include "hir/hirOpt.h"
#include "stdlib/stdbuiltins.h"
#include "messages/message_loader.h"
#include <algorithm>
#include <climits>
#include <functional>
#include <limits>
#include <sstream>
#include <iostream>

namespace hphl {

// ---------------------------------------------------------------------------
// Clone + substituição (monomorfização de genéricos)
// ---------------------------------------------------------------------------
namespace {

using Subst = std::map<std::string, Type>;

// torna um nome seguro para símbolo de assembly (labels _hphl_...)
std::string labelSafe(const std::string& s) {
  std::string r;
  char buf[16];
  for (const char c : s) {
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
        c == '_' || c == '.')
      r += c;
    else {
      snprintf(buf, sizeof buf, "_x%02x", (unsigned char)c);
      r += buf;
    }
  }
  return r;
}

std::unique_ptr<Stmt> cloneStmt(const Stmt& s);

static bool typeUsesTypeVar(const Type& t, const std::string& name) {
  if (t.isTypeVar() && t.name == name) return true;
  if (t.kind == Type::Kind::Class && t.name == name) return true;
  if (t.elem && typeUsesTypeVar(*t.elem, name)) return true;
  if (t.elem2 && typeUsesTypeVar(*t.elem2, name)) return true;
  for (auto& a : t.genericArgs) {
    if (typeUsesTypeVar(a, name)) return true;
  }
  for (auto& e : t.tupleElems) {
    if (typeUsesTypeVar(e, name)) return true;
  }
  return false;
}

Type substType(const Type& t, const Subst& m) {
  if (t.isTypeVar()) {
    auto it = m.find(t.name);
    return it != m.end() ? it->second : t;
  }
  // `T Primeiro<T>(...)`: o tipo de retorno é parseado ANTES da lista <T>
  // (o parser ainda não sabe que 'T' é parâmetro) — trata como TypeVar aqui
  if (t.kind == Type::Kind::Class && t.genericArgs.empty() &&
      t.name.find('.') == std::string::npos) {
    auto it = m.find(t.name);
    if (it != m.end()) return it->second;
  }
  Type r = t;
  if (t.kind == Type::Kind::Array || t.kind == Type::Kind::List ||
      t.kind == Type::Kind::Set || t.kind == Type::Kind::Span ||
      t.kind == Type::Kind::Option || t.kind == Type::Kind::Channel) {
    if (t.elem) r.elem = std::make_shared<Type>(substType(*t.elem, m));
    // M10 (v0.45): dimensão simbólica `T[N]` → concreta com o valor do param
    if (t.kind == Type::Kind::Array && !t.arraySizeSym.empty()) {
      auto sit = m.find(t.arraySizeSym);
      if (sit != m.end() && sit->second.kind == Type::Kind::LitValue) {
        r.arraySize = sit->second.arraySize;
        r.arraySizeSym.clear();
      }
    }
  } else if (t.kind == Type::Kind::Result || t.kind == Type::Kind::Map) {
    if (t.elem) r.elem = std::make_shared<Type>(substType(*t.elem, m));
    if (t.elem2) r.elem2 = std::make_shared<Type>(substType(*t.elem2, m));
  } else if (t.kind == Type::Kind::Class) {
    if (!t.genericArgs.empty()) {
      r.genericArgs.clear();
      for (auto& a : t.genericArgs) r.genericArgs.push_back(substType(a, m));
    }
  }
  return r;
}

// primitivas de sincronização (v0.24.0, spec §10): mutex/semaphore/event/barrier
static bool isPrimitiveSyncType(Type::Kind k) {
  return k == Type::Kind::Mutex || k == Type::Kind::Semaphore ||
         k == Type::Kind::Event || k == Type::Kind::Barrier;
}

std::unique_ptr<Pattern> clonePattern(const Pattern& p) {
  auto np = std::make_unique<Pattern>();
  np->kind = p.kind;
  np->constValue = p.constValue;
  np->strValue = p.strValue;
  np->rangeLo = p.rangeLo;
  np->rangeHi = p.rangeHi;
  np->path = p.path;
  np->entryIndex = p.entryIndex;
  np->bindName = p.bindName;
  np->bindType = p.bindType;
  np->subNames = p.subNames;
  np->hasRest = p.hasRest;
  np->restName = p.restName;
  np->restType = p.restType;
  for (auto& s : p.subs) np->subs.push_back(clonePattern(*s));
  return np;
}

// M10 (v0.45): substituição ativa de parâmetros de VALOR durante o clone do
// corpo da instância genérica (Ident `N` → literal inteiro)
static const Subst* g_litSubst = nullptr;
struct LitSubstGuard {
  const Subst* prev;
  LitSubstGuard(const Subst* s) : prev(g_litSubst) { g_litSubst = s; }
  ~LitSubstGuard() { g_litSubst = prev; }
};

std::unique_ptr<Expr> cloneExpr(const Expr& e) {
  std::unique_ptr<Expr> r;
  // M10: Ident que casa com parâmetro de valor vira literal
  if (g_litSubst && e.kind == ExprKind::Ident) {
    auto it = g_litSubst->find(static_cast<const IdentExpr&>(e).name);
    if (it != g_litSubst->end() && it->second.kind == Type::Kind::LitValue) {
      auto n = std::make_unique<IntLitExpr>();
      n->line = e.line;
      n->value = it->second.arraySize;
      n->exprType = Type::makeInt(64);
      return n;
    }
  }
  switch (e.kind) {
    case ExprKind::IntLit: {
      auto n = std::make_unique<IntLitExpr>();
      n->line = e.line; n->exprType = e.exprType;
      n->value = static_cast<const IntLitExpr&>(e).value;
      n->isUnsigned = static_cast<const IntLitExpr&>(e).isUnsigned;
      r = std::move(n);
      break;
    }
    case ExprKind::FloatLit: {
      auto n = std::make_unique<FloatLitExpr>();
      n->line = e.line; n->exprType = e.exprType;
      n->value = static_cast<const FloatLitExpr&>(e).value;
      n->explicitBits = static_cast<const FloatLitExpr&>(e).explicitBits;
      r = std::move(n);
      break;
    }
    case ExprKind::StringLit: {
      auto n = std::make_unique<StringLitExpr>();
      n->line = e.line; n->exprType = e.exprType;
      n->value = static_cast<const StringLitExpr&>(e).value;
      n->isCString = static_cast<const StringLitExpr&>(e).isCString;
      n->isByteString = static_cast<const StringLitExpr&>(e).isByteString;
      r = std::move(n);
      break;
    }
    case ExprKind::CharLit: {
      auto n = std::make_unique<CharLitExpr>();
      n->line = e.line; n->exprType = e.exprType;
      n->value = static_cast<const CharLitExpr&>(e).value;
      r = std::move(n);
      break;
    }
    case ExprKind::BoolLit: {
      auto n = std::make_unique<BoolLitExpr>();
      n->line = e.line; n->exprType = e.exprType;
      n->value = static_cast<const BoolLitExpr&>(e).value;
      r = std::move(n);
      break;
    }
    case ExprKind::NullLit: {
      auto n = std::make_unique<NullLitExpr>();
      n->line = e.line; n->exprType = e.exprType;
      r = std::move(n);
      break;
    }
    case ExprKind::TupleLit: {
      auto& s = static_cast<const TupleLitExpr&>(e);
      auto n = std::make_unique<TupleLitExpr>();
      n->line = e.line; n->exprType = e.exprType;
      for (auto& el : s.elements) n->elements.push_back(cloneExpr(*el));
      r = std::move(n);
      break;
    }
    case ExprKind::Ident: {
      auto n = std::make_unique<IdentExpr>();
      n->line = e.line; n->exprType = e.exprType;
      n->name = static_cast<const IdentExpr&>(e).name;
      r = std::move(n);
      break;
    }
    case ExprKind::Member: {
      auto& s = static_cast<const MemberExpr&>(e);
      auto n = std::make_unique<MemberExpr>();
      n->line = e.line; n->exprType = e.exprType;
      n->object = cloneExpr(*s.object);
      n->member = s.member;
      n->isEnumCtor = s.isEnumCtor;
      n->enumCtorEnum = s.enumCtorEnum;
      n->enumCtorIndex = s.enumCtorIndex;
      n->isVectorSwizzle = s.isVectorSwizzle;
      n->swizzleIndices = s.swizzleIndices;
      r = std::move(n);
      break;
    }
    case ExprKind::OptMember: {
      auto& s = static_cast<const OptMemberExpr&>(e);
      auto n = std::make_unique<OptMemberExpr>();
      n->line = e.line; n->exprType = e.exprType;
      n->object = cloneExpr(*s.object);
      n->member = s.member;
      r = std::move(n);
      break;
    }
    case ExprKind::Index: {
      auto& s = static_cast<const IndexExpr&>(e);
      auto n = std::make_unique<IndexExpr>();
      n->line = e.line; n->exprType = e.exprType;
      n->isRange = s.isRange;
      n->object = cloneExpr(*s.object);
      n->index = cloneExpr(*s.index);
      if (s.rangeEnd) n->rangeEnd = cloneExpr(*s.rangeEnd);
      r = std::move(n);
      break;
    }
    case ExprKind::OptIndex: {
      auto& s = static_cast<const OptIndexExpr&>(e);
      auto n = std::make_unique<OptIndexExpr>();
      n->line = e.line; n->exprType = e.exprType;
      n->isRange = s.isRange;
      n->object = cloneExpr(*s.object);
      n->index = cloneExpr(*s.index);
      if (s.rangeEnd) n->rangeEnd = cloneExpr(*s.rangeEnd);
      r = std::move(n);
      break;
    }
    case ExprKind::ArrayLit: {
      auto& s = static_cast<const ArrayLitExpr&>(e);
      auto n = std::make_unique<ArrayLitExpr>();
      n->line = e.line; n->exprType = e.exprType;
      for (auto& el : s.elements) n->elements.push_back(cloneExpr(*el));
      r = std::move(n);
      break;
    }
    case ExprKind::Call: {
      auto& s = static_cast<const CallExpr&>(e);
      auto n = std::make_unique<CallExpr>();
      n->line = e.line;
      n->exprType = g_litSubst ? substType(e.exprType, *g_litSubst) : e.exprType;
      n->callee = cloneExpr(*s.callee);
      for (auto& a : s.args) n->args.push_back(cloneExpr(*a));
      if (g_litSubst) {
        for (auto& ga : s.genericArgs) n->genericArgs.push_back(substType(ga, *g_litSubst));
      } else {
        n->genericArgs = s.genericArgs;
      }
      n->isActorCall = s.isActorCall;
      n->isChannelSend = s.isChannelSend;
      n->isChannelReceive = s.isChannelReceive;
      n->primOp = s.primOp;
      r = std::move(n);
      break;
    }
    case ExprKind::Binary: {
      auto& s = static_cast<const BinaryExpr&>(e);
      auto n = std::make_unique<BinaryExpr>();
      n->line = e.line; n->exprType = e.exprType;
      n->op = s.op;
      n->derivedEq = s.derivedEq;
      n->derivedCmp = s.derivedCmp;
      n->lhs = cloneExpr(*s.lhs);
      n->rhs = cloneExpr(*s.rhs);
      r = std::move(n);
      break;
    }
    case ExprKind::Unary: {
      auto& s = static_cast<const UnaryExpr&>(e);
      auto n = std::make_unique<UnaryExpr>();
      n->line = e.line; n->exprType = e.exprType;
      n->op = s.op;
      n->operand = cloneExpr(*s.operand);
      r = std::move(n);
      break;
    }
    case ExprKind::Assign: {
      auto& s = static_cast<const AssignExpr&>(e);
      auto n = std::make_unique<AssignExpr>();
      n->line = e.line; n->exprType = e.exprType;
      n->op = s.op;
      n->target = cloneExpr(*s.target);
      n->value = cloneExpr(*s.value);
      r = std::move(n);
      break;
    }
    case ExprKind::Ternary: {
      auto& s = static_cast<const TernaryExpr&>(e);
      auto n = std::make_unique<TernaryExpr>();
      n->line = e.line; n->exprType = e.exprType;
      n->cond = cloneExpr(*s.cond);
      n->thenExpr = cloneExpr(*s.thenExpr);
      n->elseExpr = cloneExpr(*s.elseExpr);
      r = std::move(n);
      break;
    }
    case ExprKind::Cast: {
      auto& s = static_cast<const CastExpr&>(e);
      auto n = std::make_unique<CastExpr>();
      n->line = e.line;
      n->exprType = g_litSubst ? substType(e.exprType, *g_litSubst) : e.exprType;
      n->target = g_litSubst ? substType(s.target, *g_litSubst) : s.target;
      n->operand = cloneExpr(*s.operand);
      r = std::move(n);
      break;
    }
    case ExprKind::New: {
      auto& s = static_cast<const NewExpr&>(e);
      auto n = std::make_unique<NewExpr>();
      n->line = e.line;
      n->isStructLit = s.isStructLit;
      if (g_litSubst) {
        n->exprType = substType(e.exprType, *g_litSubst);
        auto it = g_litSubst->find(s.className);
        if (it != g_litSubst->end()) {
          n->className = it->second.name;
          n->genericArgs = it->second.genericArgs;
        } else {
          n->className = s.className;
          for (auto& ga : s.genericArgs) n->genericArgs.push_back(substType(ga, *g_litSubst));
        }
      } else {
        n->exprType = e.exprType;
        n->className = s.className;
        n->genericArgs = s.genericArgs;
      }
      n->argNames = s.argNames;
      for (auto& a : s.args) n->args.push_back(cloneExpr(*a));
      r = std::move(n);
      break;
    }
    case ExprKind::This: {
      auto n = std::make_unique<ThisExpr>();
      n->line = e.line; n->exprType = e.exprType;
      r = std::move(n);
      break;
    }
    case ExprKind::Match: {
      auto& s = static_cast<const MatchExpr&>(e);
      auto n = std::make_unique<MatchExpr>();
      n->line = e.line; n->exprType = e.exprType;
      n->subject = cloneExpr(*s.subject);
      for (auto& arm : s.arms) {
        MatchArm na;
        na.line = arm.line;
        na.pattern = arm.pattern ? clonePattern(*arm.pattern) : nullptr;
        na.hasSubjectBind = arm.hasSubjectBind;
        na.subjectBind = arm.subjectBind;
        na.subjectBindType = arm.subjectBindType;
        na.guard = arm.guard ? cloneExpr(*arm.guard) : nullptr;
        for (auto& st : arm.body) na.body.push_back(cloneStmt(*st));
        na.yield = arm.yield ? cloneExpr(*arm.yield) : nullptr;
        na.yieldType = arm.yieldType;
        n->arms.push_back(std::move(na));
      }
      r = std::move(n);
      break;
    }
    case ExprKind::OptCtor: {
      auto& s = static_cast<const OptCtorExpr&>(e);
      auto n = std::make_unique<OptCtorExpr>();
      n->line = e.line; n->exprType = e.exprType;
      n->variant = s.variant;
      n->arg = s.arg ? cloneExpr(*s.arg) : nullptr;
      r = std::move(n);
      break;
    }
    case ExprKind::Try: {
      auto& s = static_cast<const TryExpr&>(e);
      auto n = std::make_unique<TryExpr>();
      n->line = e.line; n->exprType = e.exprType;
      n->operand = cloneExpr(*s.operand);
      r = std::move(n);
      break;
    }
    case ExprKind::Coalesce: {
      auto& s = static_cast<const CoalesceExpr&>(e);
      auto n = std::make_unique<CoalesceExpr>();
      n->line = e.line; n->exprType = e.exprType;
      n->lhs = cloneExpr(*s.lhs);
      n->rhs = cloneExpr(*s.rhs);
      r = std::move(n);
      break;
    }
    case ExprKind::Spawn: {
      auto& s = static_cast<const SpawnExpr&>(e);
      auto n = std::make_unique<SpawnExpr>();
      n->line = e.line; n->exprType = e.exprType;
      n->body = std::unique_ptr<BlockStmt>(
          static_cast<BlockStmt*>(cloneStmt(*s.body).release()));
      n->captures = s.captures;
      r = std::move(n);
      break;
    }
    case ExprKind::Await: {
      auto& s = static_cast<const AwaitExpr&>(e);
      auto n = std::make_unique<AwaitExpr>();
      n->line = e.line; n->exprType = e.exprType;
      n->operand = cloneExpr(*s.operand);
      r = std::move(n);
      break;
    }
    case ExprKind::PtrAsOffset: {
      auto& s = static_cast<const PtrAsOffsetExpr&>(e);
      auto n = std::make_unique<PtrAsOffsetExpr>();
      n->line = e.line; n->exprType = e.exprType;
      n->base = cloneExpr(*s.base);
      if (s.offset) n->offset = cloneExpr(*s.offset);
      n->targetType = s.targetType;
      r = std::move(n);
      break;
    }
    case ExprKind::Comptime: {
      auto& s = static_cast<const ComptimeExpr&>(e);
      auto n = std::make_unique<ComptimeExpr>();
      n->line = e.line; n->exprType = e.exprType;
      n->expr = cloneExpr(*s.expr);
      n->isEvaluated = s.isEvaluated;
      n->intVal = s.intVal;
      n->floatVal = s.floatVal;
      n->boolVal = s.boolVal;
      n->strVal = s.strVal;
      r = std::move(n);
      break;
    }
  }
  return r;
}

std::unique_ptr<Stmt> cloneStmt(const Stmt& s) {
  std::unique_ptr<Stmt> r;
  switch (s.kind) {
    case StmtKind::Block: {
      auto& b = static_cast<const BlockStmt&>(s);
      auto n = std::make_unique<BlockStmt>();
      n->line = s.line;
      for (auto& st : b.stmts) n->stmts.push_back(cloneStmt(*st));
      r = std::move(n);
      break;
    }
    case StmtKind::If: {
      auto& b = static_cast<const IfStmt&>(s);
      auto n = std::make_unique<IfStmt>();
      n->line = s.line;
      n->branchHint = b.branchHint;
      n->cond = cloneExpr(*b.cond);
      n->thenBranch = cloneStmt(*b.thenBranch);
      n->elseBranch = b.elseBranch ? cloneStmt(*b.elseBranch) : nullptr;
      r = std::move(n);
      break;
    }
    case StmtKind::For: {
      auto& b = static_cast<const ForStmt&>(s);
      auto n = std::make_unique<ForStmt>();
      n->line = s.line;
      n->init = b.init ? cloneStmt(*b.init) : nullptr;
      n->cond = b.cond ? cloneExpr(*b.cond) : nullptr;
      n->step = b.step ? cloneExpr(*b.step) : nullptr;
      n->body = cloneStmt(*b.body);
      r = std::move(n);
      break;
    }
    case StmtKind::While: {
      auto& b = static_cast<const WhileStmt&>(s);
      auto n = std::make_unique<WhileStmt>();
      n->line = s.line;
      n->cond = cloneExpr(*b.cond);
      n->body = cloneStmt(*b.body);
      r = std::move(n);
      break;
    }
    case StmtKind::DoWhile: {
      auto& b = static_cast<const DoWhileStmt&>(s);
      auto n = std::make_unique<DoWhileStmt>();
      n->line = s.line;
      n->cond = cloneExpr(*b.cond);
      n->body = cloneStmt(*b.body);
      r = std::move(n);
      break;
    }
    case StmtKind::Break: {
      auto n = std::make_unique<BreakStmt>();
      n->line = s.line;
      r = std::move(n);
      break;
    }
    case StmtKind::Continue: {
      auto n = std::make_unique<ContinueStmt>();
      n->line = s.line;
      r = std::move(n);
      break;
    }
    case StmtKind::Return: {
      auto& b = static_cast<const ReturnStmt&>(s);
      auto n = std::make_unique<ReturnStmt>();
      n->line = s.line;
      n->value = b.value ? cloneExpr(*b.value) : nullptr;
      r = std::move(n);
      break;
    }
    case StmtKind::ExprStmt: {
      auto& b = static_cast<const ExprStmt&>(s);
      auto n = std::make_unique<ExprStmt>();
      n->line = s.line;
      n->expr = cloneExpr(*b.expr);
      r = std::move(n);
      break;
    }
    case StmtKind::Panic: {
      auto& b = static_cast<const PanicStmt&>(s);
      auto n = std::make_unique<PanicStmt>();
      n->line = s.line;
      n->message = cloneExpr(*b.message);
      r = std::move(n);
      break;
    }
    case StmtKind::Assert: {
      auto& b = static_cast<const AssertStmt&>(s);
      auto n = std::make_unique<AssertStmt>();
      n->line = s.line;
      n->cond = cloneExpr(*b.cond);
      r = std::move(n);
      break;
    }
    case StmtKind::Throw: {
      auto& b = static_cast<const ThrowStmt&>(s);
      auto n = std::make_unique<ThrowStmt>();
      n->line = s.line;
      n->value = cloneExpr(*b.value);
      r = std::move(n);
      break;
    }
    case StmtKind::Try: {
      auto& b = static_cast<const TryStmt&>(s);
      auto n = std::make_unique<TryStmt>();
      n->line = s.line;
      n->body = cloneStmt(*b.body);
      n->hasCatch = b.hasCatch;
      n->catchType = b.catchType;
      n->catchVar = b.catchVar;
      n->catchBody = b.catchBody ? cloneStmt(*b.catchBody) : nullptr;
      r = std::move(n);
      break;
    }
    case StmtKind::VarDecl: {
      auto& b = static_cast<const StmtVarDecl&>(s);
      auto n = std::make_unique<StmtVarDecl>();
      n->line = s.line;
      for (auto& srcPtr : b.decls) {
        const VarDecl& src = *srcPtr;
        auto d = std::make_unique<VarDecl>();
        d->line = src.line;
        d->storage = src.storage;
        d->overflow = src.overflow;
        d->type = g_litSubst ? substType(src.type, *g_litSubst) : src.type;
        d->hasType = src.hasType;
        d->isVar = src.isVar;
        d->name = src.name;
        d->access = src.access;
        d->isConst = src.isConst;
        d->isReadonly = src.isReadonly;
        d->isGlobal = src.isGlobal;
        d->atomic = src.atomic;
        d->memoryOrder = src.memoryOrder;
        d->init = src.init ? cloneExpr(*src.init) : nullptr;
        n->decls.push_back(std::move(d));
      }
      r = std::move(n);
      break;
    }
    case StmtKind::Lock: {
      auto& b = static_cast<const LockStmt&>(s);
      auto n = std::make_unique<LockStmt>();
      n->line = s.line;
      n->target = cloneExpr(*b.target);
      n->body = std::unique_ptr<BlockStmt>(
          static_cast<BlockStmt*>(cloneStmt(*b.body).release()));
      r = std::move(n);
      break;
    }
    case StmtKind::Spawn: {
      auto& b = static_cast<const SpawnStmt&>(s);
      auto n = std::make_unique<SpawnStmt>();
      n->line = s.line;
      n->body = std::unique_ptr<BlockStmt>(
          static_cast<BlockStmt*>(cloneStmt(*b.body).release()));
      n->captures = b.captures;
      r = std::move(n);
      break;
    }
    case StmtKind::Parallel: {
      auto& b = static_cast<const ParallelStmt&>(s);
      auto n = std::make_unique<ParallelStmt>();
      n->line = s.line;
      n->isDeterministic = b.isDeterministic;
      for (auto& p : b.parts) n->parts.push_back(cloneStmt(*p));
      for (auto& caps : b.partCaptures) n->partCaptures.push_back(caps);
      r = std::move(n);
      break;
    }
    case StmtKind::Switch: {
      auto& b = static_cast<const SwitchStmt&>(s);
      auto n = std::make_unique<SwitchStmt>();
      n->line = s.line;
      n->subject = cloneExpr(*b.subject);
      for (auto& c : b.cases) {
        SwitchCase nc;
        nc.value = c.value;
        nc.label = c.label;
        nc.line = c.line;
        for (auto& st : c.body) nc.body.push_back(cloneStmt(*st));
        n->cases.push_back(std::move(nc));
      }
      for (auto& st : b.defaultBody) n->defaultBody.push_back(cloneStmt(*st));
      r = std::move(n);
      break;
    }
    case StmtKind::Foreach: {
      auto& b = static_cast<const ForeachStmt&>(s);
      auto n = std::make_unique<ForeachStmt>();
      n->line = s.line;
      n->itemName = b.itemName;
      n->itemType = b.itemType;
      n->hasType = b.hasType;
      n->isVar = b.isVar;
      n->parallel = b.parallel;
      n->batchSize = b.batchSize;
      n->subjectIsGlobal = b.subjectIsGlobal;
      n->collectionName = b.collectionName;
      n->collection = cloneExpr(*b.collection);
      n->body = cloneStmt(*b.body);
      r = std::move(n);
      break;
    }
    case StmtKind::Defer: {
      auto& b = static_cast<const DeferStmt&>(s);
      auto n = std::make_unique<DeferStmt>();
      n->line = s.line;
      n->body = b.body ? cloneStmt(*b.body) : nullptr;
      r = std::move(n);
      break;
    }
    case StmtKind::Scratch: {
      auto& b = static_cast<const ScratchBlockStmt&>(s);
      auto n = std::make_unique<ScratchBlockStmt>();
      n->line = s.line;
      n->block = b.block ? std::unique_ptr<BlockStmt>(
          static_cast<BlockStmt*>(cloneStmt(*b.block).release())) : nullptr;
      r = std::move(n);
      break;
    }
  }
  return r;
}

std::unique_ptr<FunctionDecl> cloneFunction(const FunctionDecl& f, const Subst& m) {
  auto n = std::make_unique<FunctionDecl>();
  // M10 (v0.45): propaga constantes de parâmetros de valor para o codegen
  for (auto& [k, t] : m)
    if (t.kind == Type::Kind::LitValue) n->litParams[k] = t.arraySize;
  LitSubstGuard guard(&m);
  n->access = f.access;
  n->isStatic = f.isStatic;
  n->isInline = f.isInline;
  n->isConstructor = f.isConstructor;
  n->isMethod = f.isMethod;
  n->isAbstract = f.isAbstract;
  n->isAsync = f.isAsync;
  n->ownerClass = f.ownerClass;
  n->name = f.name;
  n->returnType = substType(f.returnType, m);
  n->hasReturnType = f.hasReturnType;
  n->line = f.line;
  n->moduleName = f.moduleName;
  n->filePath = f.filePath;
  n->isEntryPoint = false; // instâncias nunca são Main
  for (auto& p : f.params) {
    auto np = std::make_unique<Param>();
    np->type = substType(p->type, m);
    np->name = p->name;
    np->line = p->line;
    n->params.push_back(std::move(np));
  }
  if (f.body) {
    auto cloned = cloneStmt(*f.body);
    n->body.reset(static_cast<BlockStmt*>(cloned.release()));
  }
  // A4: contratos acompanham a instância (tipos já substituídos via cloneExpr)
  for (auto& e : f.requires) n->requires.push_back(cloneExpr(*e));
  for (auto& e : f.ensures) n->ensures.push_back(cloneExpr(*e));
  return n;
}

} // namespace

Semantic::Semantic(Program* prog, const std::string& filename)
    : prog_(prog), filename_(filename) {
  scopes_.reserve(64);
  // módulos declarados (nome �?? arquivo) e aliases (alias �?? módulo)
  for (auto& m : prog_->modules) {
    if (modules_.insert(m.first).second) curModule_ = m.first;
  }
  for (auto& a : prog_->aliases) {
    auto ait = aliases_.find(a.first);
    if (ait != aliases_.end()) {
      if (ait->second == a.second) continue; // mesmo alias�??módulo em arquivos distintos
      error(0, "alias de módulo '" + a.first + "' conflitante (aponta para '" +
                   ait->second + "' e '" + a.second + "')");
    }
    aliases_[a.first] = a.second;
    modules_.insert(a.first);
  }
  // decls por módulo (para qualificação A.B.X); garante que o nome do módulo
  // corrente (incluindo 'main' do arquivo de entrada) seja um prefixo válido
  for (auto& d : prog_->decls) {
    if (d->moduleName.empty()) continue;
    modules_.insert(d->moduleName);
    modDecls_[d->moduleName].push_back(d.get());
  }
  validateDeps();
}

void Semantic::error(int line, const std::string& msg) {
  std::ostringstream ss;
  const std::string& f = curFile_.empty() ? filename_ : curFile_;
  ss << f << ":" << line << ": " << hphl::messages().get("semantic_error_prefix") << ": " << msg;
  throw CompileError{line, 0, ss.str()};
}
// A10: warning (não-erro) — não aborta compilação
void Semantic::warn(int line, const std::string& msg) {
  const std::string& f = curFile_.empty() ? filename_ : curFile_;
  std::cerr << f << ":" << line << ": " << hphl::messages().get("warning_prefix") << ": " << msg << "\n";
}

// ---------------------------------------------------------------------------
// Dependências declaradas: `module A depends on B, C;`
// ---------------------------------------------------------------------------
void Semantic::validateDeps() {
  for (auto& [mod, deps] : prog_->moduleDeps) {
    if (!modules_.count(mod)) continue; // módulo não declarado �?? erro normal abaixo
    for (auto& dep : deps) {
      if (!modules_.count(dep)) {
        error(0, "módulo '" + mod + "' depende de '" + dep +
                     "', mas '" + dep + "' não foi declarado/importado");
      }
    }
  }
  // ciclos (DFS com estados branco/cinza/preto)
  std::map<std::string, int> state; // 0=branco, 1=cinza, 2=preto
  std::vector<std::string> chain;
  std::function<void(const std::string&)> visit = [&](const std::string& m) {
    state[m] = 1;
    chain.push_back(m);
    for (auto& [mod, deps] : prog_->moduleDeps) {
      if (mod != m) continue;
      for (auto& dep : deps) {
        if (state[dep] == 1) {
          size_t start = 0;
          for (size_t i = 0; i < chain.size(); i++)
            if (chain[i] == dep) { start = i; break; }
          std::string loop;
          for (size_t i = start; i < chain.size(); i++)
            loop += chain[i] + " -> ";
          loop += dep;
          error(0, "ciclo de dependência: " + loop);
        }
        if (state[dep] == 0 && modules_.count(dep)) visit(dep);
      }
    }
    chain.pop_back();
    state[m] = 2;
  };
  for (auto& [mod, deps] : prog_->moduleDeps)
    if (state[mod] == 0 && modules_.count(mod)) visit(mod);
}

void Semantic::pushScope() { scopes_.emplace_back(); }
void Semantic::popScope() { scopes_.pop_back(); }

bool Semantic::lookup(const std::string& name, SymbolInfo& out, Type& typeOut,
                      StoragePolicy* policy, bool* isConst, size_t* foundScope) {
  size_t idx = 0;
  for (auto it = scopes_.rbegin(); it != scopes_.rend(); ++it, ++idx) {
    auto sit = it->symbols.find(name);
    if (sit != it->symbols.end()) {
      out = sit->second;
      if (foundScope) *foundScope = scopes_.size() - 1 - idx;
      auto tit = it->varTypes.find(name);
      if (tit != it->varTypes.end()) typeOut = tit->second;
      else typeOut = Type{};
      if (policy) {
        auto pit = it->policies.find(name);
        *policy = pit != it->policies.end() ? pit->second : StoragePolicy::Stack;
      }
      if (isConst) {
        auto cit = it->isConst.find(name);
        *isConst = cit != it->isConst.end() && cit->second;
      }
      return true;
    }
  }
  return false;
}

SymbolInfo Semantic::declareVar(const std::string& name, const Type& t, StoragePolicy policy,
                                bool isConst, int line, SymbolKind kind, bool atomic,
                                bool isVolatile, MemoryOrder memoryOrder) {
  auto& scope = topScope();
  if (scope.symbols.count(name)) {
    error(line, "variável '" + name + "' já declarada neste escopo");
  }
  SymbolInfo si;
  si.kind = kind;
  si.name = name;
  si.atomic = atomic;
  si.memoryOrder = memoryOrder;
  si.isVolatile = isVolatile;
  scope.symbols[name] = si;
  scope.varTypes[name] = t;
  scope.policies[name] = policy;
  scope.isConst[name] = isConst;
  if (!parallelPartStack_.empty())
    parallelSiblings_.back()[name] = (int)parallelPartStack_.back();
  return si;
}

// Ambiente de constantes inteiras visíveis no ponto atual. Escopos externos
// primeiro; escopos internos sobrescrevem (shadowing).
void Semantic::collectConstEnv(std::map<std::string, long long>& env) {
  for (auto& scope : scopes_) {
    for (auto& kv : scope.constVals) env[kv.first] = kv.second;
  }
}

// Extrai o valor compile-time de uma constante global. Aceita literal
// inteiro/char/bool, ou string literal (para padrões de string).
bool Semantic::readConstDecl(VarDecl* v, const std::string& label, int line,
                             long long& num, std::string& str, bool& isString) {
  if (v == nullptr || !v->isConst)
    error(line, "'" + label + "' não é uma constante");
  if (!v->init)
    error(line, "constante '" + label + "' não tem inicializador constante");
  switch (v->init->kind) {
    case ExprKind::IntLit:
      num = static_cast<IntLitExpr*>(v->init.get())->value;
      isString = false;
      return true;
    case ExprKind::CharLit:
      num = (long long)static_cast<CharLitExpr*>(v->init.get())->value;
      isString = false;
      return true;
    case ExprKind::BoolLit:
      num = static_cast<BoolLitExpr*>(v->init.get())->value ? 1 : 0;
      isString = false;
      return true;
    case ExprKind::StringLit:
      str = static_cast<StringLitExpr*>(v->init.get())->value;
      isString = true;
      return true;
    default:
      error(line, "constante '" + label +
                       "' não tem valor conhecido em tempo de compilação "
                       "(use literal inteiro/char/string)");
  }
  return false;
}

// Resolve `A.B.CONST` pelo prefixo de módulo mais longo, como canonicalType.
// Devolve false quando nenhum prefixo é módulo (ex.: `Enum.Variante`); nesse
// caso o chamador decide se é um erro ou outro tipo de padrão.
bool Semantic::resolveQualifiedConst(const std::string& path, int line,
                                     long long& num, std::string& str,
                                     bool& isString) {
  size_t last = path.size();
  while (last > 0) {
    size_t pos = path.rfind('.', last - 1);
    if (pos == std::string::npos) break;
    std::string prefix = path.substr(0, pos);
    std::string mk = moduleKey(prefix);
    if (!mk.empty()) {
      std::string member = path.substr(pos + 1);
      VarDecl* v = moduleGlobalVar(mk, member, line);
      if (v == nullptr)
        error(line, "constante '" + path + "' não encontrada no módulo '" + mk + "'");
      return readConstDecl(v, path, line, num, str, isString);
    }
    last = pos;
  }
  return false;
}

// ---------------------------------------------------------------------------
// Passada 1: registrar classes, enums, funções, globais
// ---------------------------------------------------------------------------
void Semantic::registerDeclarations() {
  pushScope(); // escopo global
  // passada A: classes e enums (chaves canônicas; resolução de tipos precisa
  // de tudo registrado)
  for (auto& d : prog_->decls) {
    curModule_ = d->moduleName;
    curFile_ = d->filePath;
    if (auto cls = dynamic_cast<ClassDecl*>(d.get())) {
      std::string canon = canonicalType(cls->name, cls->line);
      if (classes_.count(canon)) error(cls->line, "classe '" + cls->name + "' duplicada");
      ClassInfo ci;
      ci.decl = cls;
      if (!cls->typeParams.empty()) {
        // classe genérica: guarda o template; instâncias são criadas sob demanda
        ci.isTemplate = true;
        for (auto& tp : cls->typeParams) {
          if (!cls->isInterface && tp.variance != Variance::Invariant) {
            error(cls->line, "variância (in/out) só é permitida em interfaces ('" + tp.name + "' em '" + cls->name + "')");
          }
          ci.typeParamNames.push_back(tp.name);
        }
      }
      classes_[canon] = ci;
      simpleClasses_[cls->name].push_back(canon);
      // métodos: ownerClass canônico (labels únicos + resolução de this).
      // Classes genéricas não emitem métodos do template ?? cada instância tem
      // cópias substituídas (monomorfização); nomes visíveis são os canônicos.
      if (!ci.isTemplate) {
        for (auto& m : cls->methods) {
          m->ownerClass = canon;
          FunctionInfo mfi;
          mfi.decl = m.get();
          mfi.moduleName = d->moduleName;
          functions_.push_back(mfi);
        }
      } else {
        for (auto& m : cls->methods) m->ownerClass = canon;
      }
      if (!topScope().symbols.count(cls->name)) {
        SymbolInfo si;
        si.kind = SymbolKind::ClassName;
        si.name = cls->name;
        topScope().symbols[cls->name] = si;
        topScope().varTypes[cls->name] = Type::makeClass(canon);
      }
    } else if (auto en = dynamic_cast<EnumDecl*>(d.get())) {
      std::string canon = canonicalType(en->name, en->line);
      if (enums_.count(canon)) error(en->line, "enum '" + en->name + "' duplicado");
      // Nomes de variante duplicados eram aceitos silenciosamente e o
      // primeiro venceria em findEnumEntry — `E.A` construía uma variante e
      // o `match` casava outra. Valores duplicados (aliases) continuam
      // permitidos; só o NOME tem de ser único.
      std::set<std::string> variantNames;
      for (auto& e : en->entries)
        if (!variantNames.insert(e.name).second)
          error(e.line, "variante '" + e.name + "' duplicada no enum '" +
                            en->name + "'");
      enums_[canon] = en;
      simpleEnums_[en->name].push_back(canon);
      // v2 LANG-V2-002: registra métodos declarados no corpo do enum
      for (size_t mi = 0; mi < en->methods.size(); mi++) {
        auto& m = en->methods[mi];
        m->isEnumMethod = true;
        m->isMethod = false;
        m->ownerEnum = canon;
        m->moduleName = d->moduleName;
        m->filePath = d->filePath;
        if (findEnumEntry(en, m->name) >= 0) {
          error(m->line, "método '" + m->name + "' colide com variante do enum '" + en->name + "'");
        }
        // Para métodos de instância, pré-anexa o parâmetro `this` do tipo do enum
        // (funciona tanto para enum simples quanto rico em ambos os backends!)
        if (!m->isStatic) {
          auto thisP = std::make_unique<Param>();
          thisP->name = "this";
          thisP->type = Type::makeEnum(canon);
          thisP->line = m->line;
          m->params.insert(m->params.begin(), std::move(thisP));
        }
        for (size_t mj = 0; mj < mi; mj++) {
          auto& prev = en->methods[mj];
          if (prev->name == m->name && prev->params.size() == m->params.size() &&
              prev->isStatic == m->isStatic) {
            error(m->line, "método '" + m->name + "' duplicado no enum '" + en->name + "'");
          }
        }
        FunctionInfo mfi;
        mfi.decl = m.get();
        mfi.moduleName = d->moduleName;
        functions_.push_back(mfi);
      }
      if (!topScope().symbols.count(en->name)) {
        SymbolInfo si;
        si.kind = SymbolKind::TypeName;
        si.name = en->name;
        topScope().symbols[en->name] = si;
        topScope().varTypes[en->name] = Type::makeEnum(canon);
      }
    } else if (auto ud = dynamic_cast<UsingDecl*>(d.get())) {
      if (ud->isReexport) {
        // `public use A.Nome;` �?? 'Mod.Nome' re-exportado do módulo 'A'
        std::string key = (curModule_.empty() ? "main" : curModule_) + "." + ud->alias;
        if (reexports_.count(key))
          error(ud->line, "reexportação duplicada de '" + ud->alias + "'");
        reexports_[key] = ud->target.name;
      } else {
        if (typeAliases_.count(ud->alias))
          error(ud->line, "alias '" + ud->alias + "' já definido");
        typeAliases_[ud->alias] = ud->target;
      }
    }
  }
  // passada B: funções e globais
  for (auto& d : prog_->decls) {
    curModule_ = d->moduleName;
    curFile_ = d->filePath;
    if (auto fn = dynamic_cast<FunctionDecl*>(d.get())) {
      if (fn->isExtern && fn->name == "Main")
        error(fn->line, "função extern não pode se chamar 'Main'");
      if (!fn->typeParams.empty() && !fn->isMethod && !fn->isExtern) {
        for (auto& tp : fn->typeParams) {
          if (tp.variance != Variance::Invariant) {
            error(fn->line, "variância (in/out) só é permitida em interfaces ('" + tp.name + "' em '" + fn->name + "')");
          }
        }
        // função genérica global: modelo para instanciação; nunca emite código
        genericFuncs_[fn->name].push_back(fn);
      } else {
        // overload global exige aridades distintas (resolução é por arity)
        for (auto& fi : functions_)
          if (!fi.decl->isMethod && !fi.decl->isEnumMethod && fi.decl->name == fn->name &&
              fi.decl->params.size() == fn->params.size() &&
              visibleFrom(fi.decl->moduleName, fi.decl->filePath, fi.decl->access))
            error(fn->line, "função '" + fn->name + "' com " +
                            std::to_string(fn->params.size()) + " parâmetro(s) já " +
                            "declarada (overload exige aridades distintas)");
        FunctionInfo fi;
        fi.decl = fn;
        fi.moduleName = d->moduleName;
        fn->isEntryPoint = (fn->name == "Main" && !fn->isMethod);
        functions_.push_back(fi);
      }
    } else if (auto v = dynamic_cast<VarDecl*>(d.get())) {
      Type t = resolveType(v->type, v->line);
      if (v->isSoa) t.isSoa = true;
      validateSoaType(t, v->line);
      v->type = t; // tipo canônico (kind/resolução para o codegen)
      // M_RV1 A5: variáveis globais de list/map agora são suportadas.
      // O codegen inicializa com hphl_list_new/hphl_map_new no Main (entry
      // point) e armazena o ponteiro no label .Lg_NAME em .data.
      if (isPrimitiveSyncType(t.kind)) {
        error(v->line, "primitiva de sincronização não pode ser global: crie a "
                       "variável localmente (a inicialização roda "
                       "no ponto da declaração)");
      }
      if (v->storage == StoragePolicy::ThreadLocal) {
        // slot por thread criado pelo runtime; proibido o que não cabe num
        // slot de 8 bytes zerado ou que precisaria de inicialização por thread
        if (v->atomic) {
          warn(v->line, "combinar 'atomic' com 'threadlocal' tem semântica de RMW "
                       "por thread; comportamento pode surpreender");
        }
        if (t.kind == Type::Kind::Array || t.kind == Type::Kind::List ||
            t.kind == Type::Kind::Class || t.kind == Type::Kind::String) {
          warn(v->line, "'threadlocal' para tipos complexos (array/list/class/string) "
                       "tem suporte experimental (apenas tipos escalares são totalmente "
                       "suportados)");
        }
        if (v->init)
          warn(v->line, "'threadlocal' com inicializador tem suporte limitado "
                       "(inicializador ignorado, bloco da thread inicializado zerado)");
      } else if (v->storage != StoragePolicy::Auto && v->storage != StoragePolicy::Stack &&
                 v->storage != StoragePolicy::Shared) {
        error(v->line, "política '" + std::string(storagePolicyName(v->storage)) +
                           "' não se aplica a variáveis globais (globais vivem em .data)");
      }
      validateAtomicDecl(v->line, t, v->atomic);
      if (topScope().symbols.count(v->name)) {
        error(v->line, "global '" + v->name + "' definida em mais de um módulo; "
                       "use nome qualificado (ex.: '" + curModule_ + "." + v->name + "')");
      }
      SymbolInfo si;
      si.kind = SymbolKind::GlobalVar;
      si.name = v->name;
      si.label = ".Lg_" + v->name;
      si.atomic = v->atomic;
      si.memoryOrder = v->memoryOrder;
      topScope().symbols[v->name] = si;
      topScope().varTypes[v->name] = t;
      topScope().policies[v->name] = v->storage;
      topScope().isConst[v->name] = v->isConst;
      globals_.push_back(v);
      // M32: a checagem do inicializador de global NAO pode acontecer aqui.
      // Este loop de declaracoes roda antes do layout de classes (L947+),
      // que e quem popula `ci.ctors`. Então `public K gk = new K(11);` era
      // rejeitado com "'K' não possui construtor com argumentos" — a tabela
      // de ctors ainda estava vazia. O mesmo `new K(11)` dentro de uma
      // função passava, o que fazia o bug parecer dependente do contexto.
      // Adiado para depois do layout (final de registerDeclarations).
      if (v->init) globalsPendingInit_.push_back(v);
    }
  }
  // LANG-006: resolve tipos base dos enums antes do layout das classes
  for (auto& [name, en] : enums_) {
    curModule_ = en->moduleName;
    curFile_ = en->filePath;
    if (en->hasExplicitBase) {
      Type bt = resolveType(en->baseType, en->line);
      if (!(bt.kind == Type::Kind::Int || bt.kind == Type::Kind::UInt)) {
        error(en->line, "tipo base de enum deve ser inteiro escalar (u8, byte, i8, u16, i16, u32, i32, int, u64, i64)");
      }
      en->baseType = bt;
    } else {
      en->baseType = Type::makeInt(32);
    }
    Type et = Type::makeEnum(name);
    et.bits = 64;
    et.elem = std::make_shared<Type>(en->baseType);
    topScope().varTypes[en->name] = et;
  }
  // layout das classes (campos + base já podem ser resolvidos com tudo registrado)
  for (auto& [name, ci] : classes_) {
    curModule_ = ci.decl->moduleName;
    curFile_ = ci.decl->filePath;

    if (ci.decl->isInterface) {
      // contrato sem estado
      for (auto& f : ci.decl->fields)
        error(f->line, "interface '" + ci.decl->name + "' não pode ter campo de dados");
      for (auto& m : ci.decl->methods) {
        if (m->isConstructor)
          error(m->line, "interface '" + ci.decl->name + "' não pode ter construtor");
        if (m->isStatic)
          error(m->line, "interface '" + ci.decl->name + "' não pode ter método static");
        if (m->body)
          error(m->line, "método de interface '" + ci.decl->name + "." + m->name +
                         "' não pode ter corpo");
      }
    } else {
      for (auto& m : ci.decl->methods) {
        if (m->isAbstract) {
          if (!ci.decl->isAbstract)
            error(m->line, "método abstract '" + m->name +
                           "' só é permitido em classe abstract ('" + ci.decl->name + "')");
          if (m->isConstructor)
            error(m->line, "construtor não pode ser abstract");
          if (m->isStatic)
            error(m->line, "método abstract '" + m->name + "' não pode ser static");
          if (m->access == Access::Private)
            error(m->line, "método abstract '" + m->name + "' não pode ser private");
          if (m->body)
            error(m->line, "método abstract '" + m->name + "' não pode ter corpo");
        }
      }
    }

    // nomes pós ':': o primeiro pode ser classe base (só em class); o resto
    // (ou todos, em struct/interface) são interfaces
    std::vector<std::string> supers = ci.decl->interfaces;
    auto supersArgs = ci.decl->interfaceTypeArgs; // paralelo a `supers`
    std::vector<std::string> ifaces;
    std::vector<std::vector<Type>> ifaceArgs;
    for (size_t si = 0; si < supers.size(); si++) {
      std::string& s = supers[si];
      std::string baseName = s;
      {
        size_t ltPos = s.find('<');
        if (ltPos != std::string::npos) baseName = s.substr(0, ltPos);
      }
      std::string canon;
      {
        std::vector<std::string> cands;
        for (auto& c : simpleClasses_[baseName]) {
          auto it = classes_.find(c);
          if (it == classes_.end()) continue;
          if (visibleFrom(it->second.decl->moduleName, it->second.decl->filePath, it->second.decl->access))
            cands.push_back(c);
        }
        if (cands.empty())
          error(ci.decl->line, "tipo base ou interface '" + s + "' não encontrado");
        std::sort(cands.begin(), cands.end());
        cands.erase(std::unique(cands.begin(), cands.end()), cands.end());
        if (cands.size() > 1)
          error(ci.decl->line, "tipo base ou interface '" + s + "' é ambíguo");
        canon = cands[0];
      }
      bool isIfc = classes_[canon].decl->isInterface;
      if (si == 0 && !ci.decl->isStruct && !ci.decl->isInterface && !isIfc) {
        if (canon == name || canon == ci.decl->name)
          error(ci.decl->line, "classe '" + ci.decl->name + "' não pode herdar de si mesma");
        ci.base = canon; // classe base
      } else if (!isIfc) {
        if (ci.decl->isStruct)
          error(ci.decl->line, "struct '" + ci.decl->name +
                                 "' não herda de classe; '" + s + "' é classe "
                                 "(struct só implementa interfaces)");
        if (ci.decl->isInterface)
          error(ci.decl->line, "interface '" + ci.decl->name +
                                 "' não pode herdar de classe '" + s + "'");
        error(ci.decl->line, "em '" + ci.decl->name + "' só o primeiro tipo pós ':' "
                             "pode ser classe base; '" + s + "' é classe "
                             "(declare-o antes das interfaces)");
      } else {
        ifaces.push_back(canon);
        ifaceArgs.push_back(si < supersArgs.size() ? std::move(supersArgs[si])
                                                   : std::vector<Type>{});
      }
    }
    ci.decl->interfaces = ifaces;         // canônicos
    ci.decl->interfaceTypeArgs = std::move(ifaceArgs); // type args por interface
    // A2 (interface como tipo): resolve os args no módulo da classe (prefixo
    // canônico), para que implementsInterface compare nomes monomorfizados.
    // TypeVar de templates (ex.: `class Box<T> : Store<T>`) passa inalterado.
    for (auto& va : ci.decl->interfaceTypeArgs) {
      for (auto& a : va) {
        if (ci.isTemplate && (a.isTypeVar() || std::find(ci.typeParamNames.begin(), ci.typeParamNames.end(), a.name) != ci.typeParamNames.end())) {
          a = Type::makeTypeVar(a.name);
        } else {
          a = resolveType(a, ci.decl->line);
        }
      }
    }
    ci.interfaceTypeArgs = ci.decl->interfaceTypeArgs;

    // `actor` (v0.23.0): estado próprio serializado por lock — sem herança,
    // sem interfaces e sem propriedades externas; métodos só por valor
    if (ci.decl->isActor) {
      if (!ci.base.empty())
        error(ci.decl->line, "actor '" + ci.decl->name + "' não pode herdar de classe");
      if (!ifaces.empty())
        error(ci.decl->line, "actor '" + ci.decl->name + "' não pode implementar interface");
      if (!ci.decl->properties.empty())
        error(ci.decl->line, "actor '" + ci.decl->name + "' não pode ter propriedade; use método");
      for (auto& m : ci.decl->methods) {
        for (auto& p : m->params)
          if (p->byRef || p->byOut)
            error(p->line, "método de actor '" + m->name + "': parâmetros somente por valor");
      }
    }

    if (ci.isTemplate && !ci.base.empty()) {
      // A7 deferred: herança genérica precisa de monomorfização propagada;
      // por ora apenas warning (compila mas pode dar resultados inesperados
      // se a classe base usar o tipo genérico)
      warn(ci.decl->line, "herança de classe genérica é experimental "
                         "(prefira classes não-genéricas ou composição para garantir "
                         "máxima estabilidade)");
    }

    // Validação de herança circular
    if (!ci.base.empty()) {
      std::string curBase = ci.base;
      for (size_t k = 0; k < classes_.size() + 2; k++) {
        if (curBase.empty()) break;
        if (curBase == name) {
          error(ci.decl->line, "herança circular detectada na classe '" + ci.decl->name + "'");
          break;
        }
        auto bit = classes_.find(curBase);
        if (bit == classes_.end()) break;
        curBase = bit->second.base;
      }
    }
    if (ci.decl->isInterface && !ci.decl->interfaces.empty()) {
      std::set<std::string> visited;
      std::vector<std::string> stack = ci.decl->interfaces;
      while (!stack.empty()) {
        std::string curIfc = stack.back();
        stack.pop_back();
        if (curIfc == name) {
          error(ci.decl->line, "herança circular detectada na interface '" + ci.decl->name + "'");
          break;
        }
        if (!visited.insert(curIfc).second) continue;
        auto iit = classes_.find(curIfc);
        if (iit != classes_.end()) {
          for (auto& p : iit->second.decl->interfaces) stack.push_back(p);
        }
      }
    }

    // v2 EDGE-007: detecção de ciclo de contenção por valor em structs/unions
    // (ex: `struct A { B b; } struct B { A a; }` ou via array fixo `A[2]`).
    if (ci.decl->isStruct && !ci.isTemplate) {
      std::set<std::string> visiting;
      std::function<void(const Type&, int)> checkStructCycle = [&](const Type& ft, int errLine) {
        if (ft.kind == Type::Kind::Array && ft.elem) {
          checkStructCycle(*ft.elem, errLine);
          return;
        }
        if (ft.kind == Type::Kind::Class) {
          auto fit = classes_.find(ft.name);
          if (fit != classes_.end() && fit->second.decl && fit->second.decl->isStruct) {
            if (fit->first == name || visiting.count(fit->first)) {
              error(errLine, "ciclo de contenção por valor detectado na struct '" +
                                 ci.decl->name + "' via '" + fit->second.decl->name + "'");
            }
            visiting.insert(fit->first);
            for (auto& sf : fit->second.decl->fields) {
              Type sft = resolveType(sf->type, sf->line);
              checkStructCycle(sft, errLine);
            }
            visiting.erase(fit->first);
          }
        }
      };
      visiting.insert(name);
      for (auto& f : ci.decl->fields) {
        Type ft = resolveType(f->type, f->line);
        checkStructCycle(ft, f->line);
      }
    }

    layoutClass(ci);
    for (auto& m : ci.decl->methods) {
      for (auto& tp : m->typeParams) {
        if (tp.variance != Variance::Invariant) {
          error(m->line, "variância (in/out) só é permitida em interfaces ('" + tp.name + "' em '" + m->name + "')");
        }
      }
      if (m->isConstructor) {
        // mesma arity declarada = duplicado (overload exige aridades distintas;
        // resolução é por arity — ver findMethod/checkNew)
        for (auto* c : ci.ctors)
          if (c->params.size() == m->params.size())
            error(m->line, "construtor de '" + ci.decl->name + "' com " +
                           std::to_string(m->params.size()) + " parâmetro(s) já " +
                           "declarado (overload exige aridades distintas)");
        ci.ctors.push_back(m.get());
      } else if (m->isOperator) {
        // v2 LANG-V2-001: sobrecarga de operador permitida apenas em struct
        if (!ci.decl->isStruct || ci.decl->isUnion || ci.decl->isInterface) {
          error(m->line, "sobrecarga de operador só é permitida em 'struct' (não em '" +
                             ci.decl->name + "')");
        }
        if (m->isStatic) {
          error(m->line, "operador sobrecarregado em struct não pode ser 'static'");
        }
        if (m->name == "__op_neg") {
          if (!m->params.empty())
            error(m->line, "operador unário '-' não aceita parâmetros (recebe apenas 'this')");
        } else if (m->name == "__op_idx_get") {
          if (m->params.size() != 1)
            error(m->line, "operador '[]' (leitura) exige exatamente 1 parâmetro de índice");
        } else if (m->name == "__op_idx_set") {
          if (m->params.size() != 2)
            error(m->line, "operador '[]=' (escrita) exige exatamente 2 parâmetros (índice e valor)");
        } else {
          if (m->params.size() != 1)
            error(m->line, "operador binário em struct exige exatamente 1 parâmetro (operando direito)");
        }
        if (m->name == "__op_eq" || m->name == "__op_ne" || m->name == "__op_lt" ||
            m->name == "__op_le" || m->name == "__op_gt" || m->name == "__op_ge") {
          Type rt = resolveType(m->returnType, m->line);
          if (!m->hasReturnType || rt.kind != Type::Kind::Bool)
            error(m->line, "operador de comparação em struct deve retornar 'bool'");
        }
        int sameNameCount = 0;
        for (auto* e : ci.methods) {
          if (e->isOperator && e->name == m->name) {
            if (e->params.size() == m->params.size()) {
              bool sameParams = true;
              for (size_t pi = 0; pi < e->params.size(); pi++) {
                Type t1 = resolveType(e->params[pi]->type, e->params[pi]->line);
                Type t2 = resolveType(m->params[pi]->type, m->params[pi]->line);
                if (!(t1 == t2)) { sameParams = false; break; }
              }
              if (sameParams) {
                error(m->line, "operador duplicado com os mesmos tipos de parâmetros em '" +
                                   ci.decl->name + "'");
              }
            }
            sameNameCount++;
          }
        }
        m->opOverloadTag = std::to_string(sameNameCount);
        ci.methods.push_back(m.get());
      } else {
        for (auto* e : ci.methods)
          if (e->name == m->name && e->params.size() == m->params.size())
            error(m->line, "método '" + m->name + "' com " +
                           std::to_string(m->params.size()) + " parâmetro(s) já " +
                           "declarado em '" + ci.decl->name + "' (overload exige " +
                           "aridades distintas)");
        ci.methods.push_back(m.get());
      }
    }
    if (ci.decl->isInterface && ci.isTemplate) {
      for (auto& tp : ci.decl->typeParams) {
        if (tp.variance == Variance::Covariant) {
          for (auto* m : ci.methods) {
            for (auto& p : m->params) {
              if (typeUsesTypeVar(p->type, tp.name)) {
                error(p->line, "tipo covariante 'out " + tp.name +
                               "' não pode ser usado como parâmetro de método (posição contravariante)");
              }
            }
          }
        } else if (tp.variance == Variance::Contravariant) {
          for (auto* m : ci.methods) {
            if (m->hasReturnType && typeUsesTypeVar(m->returnType, tp.name)) {
              error(m->line, "tipo contravariante 'in " + tp.name +
                             "' não pode ser usado como retorno de método (posição covariante)");
            }
          }
        }
      }
    }
    // propriedades (spec §19): criam os acessadores como funções internas
    for (auto& p : ci.decl->properties) {
      Type pt = resolveType(p->type, p->line);
      if (ci.decl->isInterface)
        error(p->line, "interface '" + ci.decl->name + "' não pode ter propriedade");
      if (ci.isTemplate)
        warn(p->line, "propriedade em classe genérica tem suporte experimental");
      if (ci.properties.count(p->name))
        error(p->line, "propriedade '" + p->name + "' duplicada em '" + ci.decl->name + "'");
      PropInfo pi;
      pi.type = pt;
      pi.access = p->access;
      auto mk = [&](bool isGet) -> FunctionDecl* {
        auto fn = std::make_unique<FunctionDecl>();
        fn->isMethod = true;
        // M_RV1 A4: propriedade estatica -> acessador static (sem `this`)
        fn->isStatic = p->isStatic;
        fn->ownerClass = name;
        fn->name = (isGet ? "get_" : "set_") + p->name;
        fn->access = p->access;
        fn->hasReturnType = isGet;
        fn->returnType = isGet ? pt : Type::makeVoid();
        // o corpo sai da declaração da propriedade (só os acessadores o usam)
        fn->body = isGet ? std::move(p->getBody) : std::move(p->setBody);
        fn->moduleName = ci.decl->moduleName;
        fn->filePath = ci.decl->filePath;
        if (!isGet) {
          auto vp = std::make_unique<Param>();
          vp->type = pt;
          vp->name = "value";
          vp->line = p->line;
          fn->params.push_back(std::move(vp));
        }
        FunctionInfo mfi;
        mfi.decl = fn.get();
        mfi.moduleName = ci.decl->moduleName;
        functions_.push_back(mfi);
        return fn.release(); // a posse é de functions_ (como nos métodos)
      };
      if (p->getBody) pi.getter = mk(true);
      if (p->setBody) pi.setter = mk(false);
      ci.properties[p->name] = pi;
    }
    // v0.25.0: derive de traços — valida os nomes e, em classes não-
    // genéricas, sintetiza os helpers na hora (ver synthDerivedHelpers); em
    // templates a síntese acontece por instância em instantiateClassInfo
    ci.derives = ci.decl->derives;
    if (!ci.derives.empty()) {
      for (auto& tr : ci.derives)
        if (tr != "Equatable" && tr != "Comparable" && tr != "Hashable" &&
            tr != "Cloneable" && tr != "Sendable" && tr != "Reflectable")
          error(ci.decl->line, "traço '" + tr + "' não existe para struct/class "
                               "(disponíveis: Equatable, Comparable, Hashable, "
                               "Cloneable, Sendable, Reflectable)");
      if (!ci.isTemplate) synthDerivedHelpers(ci, false);
    }
  }
  // derive Reflectable (passe diferido): os métodos sintetizados NÃO passam
  // por layoutClass, que é quem conta declarações por slot virtual. Sem essa
  // contagem o codegen veria um único override no slot e emitiria chamada
  // ESTÁTICA nas chamadas feitas pela referência do tipo base — o override
  // derivado nunca rodaria. Diferido porque a síntese percorre o map de
  // classes e a base pode ser analisada DEPOIS da derivada.
  for (auto& [name, ci] : classes_) {
    if (ci.decl->isStruct || ci.decl->isInterface || ci.isTemplate) continue;
    bool refl = false;
    for (auto& d : ci.derives)
      if (d == "Reflectable") { refl = true; break; }
    if (!refl) continue;
    bool hasVec = !simpleClasses_["Vec3"].empty() || classes_.count("Vec3") || classes_.count("math3d.Vec3.Vec3");
    bool hasColor = !simpleClasses_["Color"].empty() || classes_.count("Color") || classes_.count("engine.script.Script.Color") || classes_.count("math3d.Color.Color");
    bool hasEr = !simpleClasses_["EntityRef"].empty() || classes_.count("EntityRef") || classes_.count("engine.script.Script.EntityRef");
    bool hasAr = !simpleClasses_["AssetRef"].empty() || classes_.count("AssetRef") || classes_.count("engine.script.Script.AssetRef");
    static const char* kReflSlots[][2] = {
        {"VarNames", "0"}, {"VarKinds", "0"}, {"VarGet", "1"},
        {"VarSet", "2"},   {"VarGetB", "1"},  {"VarSetB", "2"},
        {"VarGetI", "1"},  {"VarSetI", "2"},
        {"VarGetS", "1"},  {"VarSetS", "2"},
        {"VarEnumNames", "1"},
        {"VarClassName", "0"}};
    for (auto& s : kReflSlots) {
      std::string key = std::string(s[0]) + "/" + s[1];
      auto it = vslots_.find(key);
      if (it == vslots_.end())
        it = vslots_.emplace(key, (int)vslots_.size()).first;
      // >= 2 é o limiar de slotOverridden (base + método derivado)
      if (vslotDeclCount_[it->second] < 2) vslotDeclCount_[it->second] = 2;
    }
    if (hasVec) {
      static const char* kVecSlots[][2] = {{"VarGetV", "1"}, {"VarSetV", "2"}};
      for (auto& s : kVecSlots) {
        std::string key = std::string(s[0]) + "/" + s[1];
        auto it = vslots_.find(key);
        if (it == vslots_.end())
          it = vslots_.emplace(key, (int)vslots_.size()).first;
        if (vslotDeclCount_[it->second] < 2) vslotDeclCount_[it->second] = 2;
      }
    }
    if (hasColor) {
      static const char* kColSlots[][2] = {{"VarGetC", "1"}, {"VarSetC", "2"}};
      for (auto& s : kColSlots) {
        std::string key = std::string(s[0]) + "/" + s[1];
        auto it = vslots_.find(key);
        if (it == vslots_.end())
          it = vslots_.emplace(key, (int)vslots_.size()).first;
        if (vslotDeclCount_[it->second] < 2) vslotDeclCount_[it->second] = 2;
      }
    }
    if (hasEr) {
      static const char* kErSlots[][2] = {{"VarGetE", "1"}, {"VarSetE", "2"}};
      for (auto& s : kErSlots) {
        std::string key = std::string(s[0]) + "/" + s[1];
        auto it = vslots_.find(key);
        if (it == vslots_.end())
          it = vslots_.emplace(key, (int)vslots_.size()).first;
        if (vslotDeclCount_[it->second] < 2) vslotDeclCount_[it->second] = 2;
      }
    }
    if (hasAr) {
      static const char* kArSlots[][2] = {{"VarGetA", "1"}, {"VarSetA", "2"}};
      for (auto& s : kArSlots) {
        std::string key = std::string(s[0]) + "/" + s[1];
        auto it = vslots_.find(key);
        if (it == vslots_.end())
          it = vslots_.emplace(key, (int)vslots_.size()).first;
        if (vslotDeclCount_[it->second] < 2) vslotDeclCount_[it->second] = 2;
      }
    }
  }
  // passada separada: valida implementação das interfaces (todas as classes já
  // tiveram seus métodos coletados �?? ordem de map não afeta o resultado)
  for (auto& [name, ci] : classes_) {
    if (ci.decl->isInterface || ci.decl->isAbstract || ci.isTemplate) continue;
    curModule_ = ci.decl->moduleName;
    curFile_ = ci.decl->filePath;
    auto sameSig = [&](FunctionDecl* a, FunctionDecl* b, const Subst* subst) -> bool {
      if (a->name != b->name) return false;
      bool aHasRet = a->hasReturnType && a->returnType.kind != Type::Kind::Void;
      bool bHasRet = b->hasReturnType && b->returnType.kind != Type::Kind::Void;
      if (aHasRet != bHasRet) return false;
      if (a->params.size() != b->params.size()) return false;
      auto typeEq = [&](Type ta, Type tb) -> bool {
        if (subst) tb = substType(tb, *subst); // método da interface: T → arg concreto
        std::string m0 = curModule_, f0 = curFile_;
        curModule_ = a->moduleName; curFile_ = a->filePath;
        ta = resolveType(ta, a->line);
        curModule_ = b->moduleName; curFile_ = b->filePath;
        tb = resolveType(tb, b->line);
        curModule_ = m0; curFile_ = f0;
        return ta == tb;
      };
      if (aHasRet && !typeEq(a->returnType, b->returnType)) return false;
      for (size_t i = 0; i < a->params.size(); i++)
        if (!typeEq(a->params[i]->type, b->params[i]->type)) return false;
      return true;
    };
    std::function<bool(const ClassInfo&, FunctionDecl*, const Subst*)> hasMethod =
        [&](const ClassInfo& c2, FunctionDecl* want, const Subst* subst) -> bool {
      for (auto* cand : c2.methods)
        if (!cand->isAbstract && cand->body && sameSig(cand, want, subst)) return true;
      if (!c2.base.empty()) {
        auto it = classes_.find(c2.base);
        if (it != classes_.end()) return hasMethod(it->second, want, subst);
      }
      return false;
    };
    std::set<std::string> checkedIfaces;
    std::function<void(const std::string&, const std::vector<Type>&)> checkIfaceMethods =
        [&](const std::string& iname, const std::vector<Type>& iargs) {
      std::string key = iargs.empty() ? iname : mangleClassName(iname, iargs);
      if (!checkedIfaces.insert(key).second) return;
      auto ifit = classes_.find(iname);
      if (ifit == classes_.end()) return; // erro já reportado
      auto& ifc = ifit->second;
      // A2: interface genérica — substitui os TypeVars dos métodos pelos
      // argumentos concretos (ex.: Repo<int> ⇒ `T Get()` vira `int Get()`).
      Subst subst;
      const Subst* substPtr = nullptr;
      if (ifc.isTemplate && !iargs.empty()) {
        for (size_t ai = 0; ai < ifc.typeParamNames.size() && ai < iargs.size(); ai++)
          subst[ifc.typeParamNames[ai]] = iargs[ai];
        substPtr = &subst;
      }
      for (auto* im : ifc.methods) {
        if (!hasMethod(ci, im, substPtr))
          error(ci.decl->line, "'" + ci.decl->name + "' não implementa o método '" +
                               im->name + "' da interface '" + ifc.decl->name + "'");
      }
      // Herança de interface (`interface Sub : Super`): valida métodos das super-interfaces
      auto& parentArgsList = ifc.interfaceTypeArgs.empty() ? ifc.decl->interfaceTypeArgs : ifc.interfaceTypeArgs;
      for (size_t pi = 0; pi < ifc.decl->interfaces.size(); pi++) {
        std::vector<Type> pArgs;
        if (pi < parentArgsList.size()) {
          for (auto pa : parentArgsList[pi]) {
            if (substPtr) pa = substType(pa, *substPtr);
            pArgs.push_back(pa);
          }
        }
        checkIfaceMethods(ifc.decl->interfaces[pi], pArgs);
      }
    };
    // Verifica interfaces declaradas na própria classe e em ancestrais (ex.: abstract class Base : I)
    for (std::string curCls = name; !curCls.empty(); ) {
      auto cit = classes_.find(curCls);
      if (cit == classes_.end()) break;
      auto& cinfo = cit->second;
      auto& cArgsList = cinfo.interfaceTypeArgs.empty() ? cinfo.decl->interfaceTypeArgs : cinfo.interfaceTypeArgs;
      for (size_t ii = 0; ii < cinfo.decl->interfaces.size(); ii++) {
        std::vector<Type> iargs = (ii < cArgsList.size()) ? cArgsList[ii] : std::vector<Type>{};
        checkIfaceMethods(cinfo.decl->interfaces[ii], iargs);
      }
      curCls = cinfo.base;
    }
    // Verifica métodos abstract herdados de classes base abstract
    for (std::string curBase = ci.base; !curBase.empty(); ) {
      auto bit = classes_.find(curBase);
      if (bit == classes_.end()) break;
      auto& baseCi = bit->second;
      for (auto* am : baseCi.methods) {
        if (am->isAbstract && !hasMethod(ci, am, nullptr)) {
          error(ci.decl->line, "'" + ci.decl->name + "' não implementa o método abstract '" +
                               am->name + "' da classe '" + baseCi.decl->name + "'");
        }
      }
      curBase = baseCi.base;
    }
  }
  // payloads de enums (tipos de soma): resolve tipos e calcula o layout da célula
  for (auto& [name, en] : enums_) {
    curModule_ = en->moduleName;
    curFile_ = en->filePath;
    int maxBytes = 0;
    for (auto& e : en->entries) {
      if (!e.hasPayload) continue;
      en->anyPayload = true;
      int bytes = 0;
      for (auto& p : e.params) {
        Type pt = resolveType(p.type, p.line);
        if (pt.kind == Type::Kind::Void)
          error(p.line, "payload de variante não pode ser void");
        if (pt.kind == Type::Kind::Array)
          error(p.line, "payload de array não suportado (use list ou classe)");
        p.type = pt;
        bytes += 8; // slots de 8 bytes
      }
      maxBytes = maxBytes > bytes ? maxBytes : bytes;
    }
    if (en->anyPayload && en->hasExplicitBase) {
      error(en->line, "enum com dados (payload) não aceita tipo base customizado");
    }
    // "derive Equatable / Comparable / Serializable" �?? traços de automação
    for (auto& d : en->derives) {
      if (d != "Equatable" && d != "Comparable" && d != "Serializable")
        error(en->line, "traço derivado desconhecido '" + d +
                           "' (disponíveis: Equatable, Comparable, Serializable)");
      if (en->anyPayload && d == "Comparable")
        error(en->line, "'derive Comparable' exige enum de valores simples");
    }
    en->payloadBytes = maxBytes;
    synthEnumDerivedHelpers(en);
  }
  // M32: inicializadores de global, agora que `ci.ctors` esta populado
  // (o layout de classes acima e quem preenche). Ver o comentário no
  // registro do global para a ordem original.
  for (auto* v : globalsPendingInit_) {
    curModule_ = v->moduleName;
    curFile_ = v->filePath;
    if (!v->init) continue;
    checkExpr(v->init.get(), v->type);
    if (v->isConst) {
      // v2 LANG-V2-003: constantes globais (escalares, string, array, struct) são
      // avaliadas em compile-time pelo motor CTFE determinístico e dobradas para .rodata.
      CtEnv ctEnv(1);
      collectConstCtEnv(ctEnv[0]);
      CtState ctSt;
      auto ctVal = evalCtExprV(v->init.get(), ctEnv, nullptr, 0, ctSt);
      if (ctVal) {
        CtVal coerced = coerceCtVal(*ctVal, v->type);
        if (auto folded = ctValToExpr(coerced, v->type, v->init->line)) {
          v->init = std::move(folded);
        }
        topScope().constCtVals[v->name] = coerced;
        if (coerced.kind == CtVal::Kind::Int || coerced.kind == CtVal::Kind::Bool) {
          topScope().constVals[v->name] = coerced.i;
        } else if (coerced.kind == CtVal::Kind::UInt) {
          topScope().constVals[v->name] = (long long)coerced.u;
        } else if (coerced.kind == CtVal::Kind::Str) {
          topScope().constStrVals[v->name] = coerced.s;
        }
      } else {
        std::string reason = ctSt.errorMsg.empty() ? "" : (": " + ctSt.errorMsg);
        error(v->line, "inicializador da constante global '" + v->name +
                       "' deve ser avaliável em tempo de compilação" + reason);
      }
    }
  }
}

// ---------------------------------------------------------------------------
// Módulos: qualificação e visibilidade
// ---------------------------------------------------------------------------
std::string Semantic::moduleKey(const std::string& name) const {
  auto it = aliases_.find(name);
  if (it != aliases_.end()) return it->second;
  if (modules_.count(name)) return name;
  return "";
}

bool Semantic::visibleFrom(const std::string& declModule, const std::string& declFile,
                           Access access) const {
  if (access == Access::Internal)
    return declModule == curModule_ || declFile == curFile_;
  return true; // public sempre; private/protected são de membros de tipo (fora do escopo)
}

bool Semantic::isModulePrefix(const std::string& name) const {
  if (name.empty()) return false;
  for (auto& m : modules_) {
    if (m.size() > name.size() && m.compare(0, name.size(), name) == 0 &&
        m[name.size()] == '.')
      return true;
  }
  return false;
}

std::string Semantic::canonicalType(const std::string& dotted, int line) {
  if (dotted.find('.') == std::string::npos) {
    // nome simples: canônico no módulo corrente
    return (curModule_.empty() ? "main" : curModule_) + "." + dotted;
  }
  // qualificado 'A.B.Type': tenta o prefixo de módulo mais longo (alias incluído)
  size_t last = dotted.size();
  for (;;) {
    size_t pos = dotted.rfind('.', last - 1);
    if (pos == std::string::npos) break;
    std::string prefix = dotted.substr(0, pos);
    std::string mk = moduleKey(prefix);
    if (!mk.empty()) return mk + "." + dotted.substr(pos + 1);
    last = pos;
  }
  error(line, "módulo desconhecido '" + dotted.substr(0, dotted.find('.')) + "'");
  return "";
}

Type Semantic::moduleTypeMember(const std::string& modKey, const std::string& member, int line) {
  std::string canon = modKey + "." + member;
  auto cit = classes_.find(canon);
  if (cit != classes_.end()) {
    if (!visibleFrom(cit->second.decl->moduleName, cit->second.decl->filePath, cit->second.decl->access))
      error(line, "classe '" + member + "' é internal (não visível fora de seu módulo)");
    return Type::makeClass(canon);
  }
  auto eit = enums_.find(canon);
  if (eit != enums_.end()) {
    if (!visibleFrom(eit->second->moduleName, eit->second->filePath, eit->second->access))
      error(line, "enum '" + member + "' é internal (não visível fora de seu módulo)");
    Type ret = Type::makeEnum(canon);
    ret.bits = 64;
    ret.elem = std::make_shared<Type>(eit->second->baseType);
    return ret;
  }
  // reexportação (`public use X.Nome;` no módulo): encaminha para o alvo
  auto rit = reexports_.find(canon);
  if (rit != reexports_.end()) {
    if (std::find(aliasStack_.begin(), aliasStack_.end(), canon) != aliasStack_.end())
      error(line, "reexportação cíclica envolvendo '" + canon + "'");
    aliasStack_.push_back(canon);
    Type r = resolveType(Type::makeClass(rit->second), line);
    aliasStack_.pop_back();
    return r;
  }
  return Type::makeVoid();
}

VarDecl* Semantic::moduleGlobalVar(const std::string& modKey, const std::string& name, int line) {
  for (auto* d : modDecls_[modKey]) {
    auto* v = dynamic_cast<VarDecl*>(d);
    if (v && v->name == name) {
      if (!visibleFrom(v->moduleName, v->filePath, v->access))
        error(line, "global '" + name + "' é internal no módulo '" + modKey + "'");
      return v;
    }
  }
  return nullptr;
}

FunctionDecl* Semantic::moduleFunction(const std::string& modKey, const std::string& name,
                                       size_t argc, int line) {
  for (auto* d : modDecls_[modKey]) {
    auto* f = dynamic_cast<FunctionDecl*>(d);
    if (f && !f->isMethod && f->name == name && arityMatches(f, argc)) {
      if (!visibleFrom(f->moduleName, f->filePath, f->access))
        error(line, "função '" + name + "' é internal no módulo '" + modKey + "'");
      return f;
    }
  }
  return nullptr;
}

std::optional<Type> Semantic::resolveContextualScalarType(const std::string& name) const {
  bool isWasm = (targetTriple_.rfind("wasm32", 0) == 0 || targetTriple_.rfind("wasm", 0) == 0);
  bool isWindows = false;
  bool isLinux = false;
  bool isAArch64 = (targetTriple_.find("aarch64") != std::string::npos || targetTriple_.find("arm64") != std::string::npos);

  if (!targetOs_.empty()) {
    if (targetOs_ == "windows") isWindows = true;
    else if (targetOs_ == "linux") isLinux = true;
  } else if (!targetTriple_.empty()) {
    if (targetTriple_.find("windows") != std::string::npos || targetTriple_.find("win32") != std::string::npos ||
        targetTriple_.find("msvc") != std::string::npos || targetTriple_.find("mingw") != std::string::npos) {
      isWindows = true;
    } else if (targetTriple_.find("linux") != std::string::npos) {
      isLinux = true;
    }
  } else {
#ifdef _WIN32
    isWindows = true;
#else
    isLinux = true;
#endif
  }

  if (name == "i8") return Type::makeInt(8);
  if (name == "i16") return Type::makeInt(16);
  if (name == "i32") return Type::makeInt(32);
  if (name == "i64") return Type::makeInt(64);
  if (name == "f32") return Type::makeFloat(32);
  if (name == "f64") return Type::makeFloat(64);
  if (name == "byte") return Type::makeUInt(8);
  if (name == "usize") return isWasm ? Type::makeUInt(32) : Type::makeUInt(64);
  if (name == "isize") return isWasm ? Type::makeInt(32) : Type::makeInt(64);
  if (name == "c_char") return (isAArch64 && isLinux) ? Type::makeUInt(8) : Type::makeInt(8);
  if (name == "c_schar") return Type::makeInt(8);
  if (name == "c_uchar") return Type::makeUInt(8);
  if (name == "c_short") return Type::makeInt(16);
  if (name == "c_ushort") return Type::makeUInt(16);
  if (name == "c_int") return Type::makeInt(32);
  if (name == "c_uint") return Type::makeUInt(32);
  if (name == "c_long") return (isWindows || isWasm) ? Type::makeInt(32) : Type::makeInt(64);
  if (name == "c_ulong") return (isWindows || isWasm) ? Type::makeUInt(32) : Type::makeUInt(64);
  if (name == "c_longlong") return Type::makeInt(64);
  if (name == "c_ulonglong") return Type::makeUInt(64);
  if (name == "c_size_t") return isWasm ? Type::makeUInt(32) : Type::makeUInt(64);
  if (name == "c_ssize_t") return isWasm ? Type::makeInt(32) : Type::makeInt(64);
  if (name == "c_ptrdiff_t") return isWasm ? Type::makeInt(32) : Type::makeInt(64);
  if (name == "c_intptr_t") return isWasm ? Type::makeInt(32) : Type::makeInt(64);
  if (name == "c_uintptr_t") return isWasm ? Type::makeUInt(32) : Type::makeUInt(64);
  if (name == "c_wchar_t") return isWindows ? Type::makeUInt(16) : Type::makeUInt(32);

  return std::nullopt;
}

Type Semantic::resolveType(const Type& t, int line) {
  if (t.isTypeVar()) return t;
  if (t.kind == Type::Kind::LitValue) return t;
  if (t.kind == Type::Kind::Ptr) {
    if (t.elem) {
      Type re = resolveType(*t.elem, line);
      return Type::makePtr(re);
    }
    return t;
  }
  if (t.kind == Type::Kind::Handle) return t;
  if (t.kind == Type::Kind::Span && t.elem) {
    Type re = resolveType(*t.elem, line);
    return Type::makeSpan(re);
  }
  // M11.3: `channel<T>` numa declaração — canonicaliza o payload (parse deixa
  // nomes de classe sem o prefixo de módulo, quebrando o Send/atribuição)
  if (t.kind == Type::Kind::Channel && t.elem) {
    Type re = resolveType(*t.elem, line);
    if (!(re == *t.elem)) return Type::makeChannel(re);
    return t;
  }
  if (t.kind == Type::Kind::Class || t.kind == Type::Kind::Enum) {
    if (!t.genericArgs.empty()) {
// classe genérica: `Nome<T1, T2>` — resolve o template e instancia (mono)
      Type bare = t;
      bare.genericArgs.clear();
      Type canonT = resolveType(bare, line); // visibilidade + canônico
      if (canonT.kind != Type::Kind::Class)
        error(line, "'" + t.name + "' não é classe (não aceita <...>)");
      if (!classes_.at(canonT.name).isTemplate)
        error(line, "'" + t.name + "' não é classe genérica (não aceita <...>)");
      auto& ci = classes_[canonT.name];
      std::vector<Type> rargs;
      for (auto& a : t.genericArgs) {
        Type ra = resolveType(a, line);
        if (ra.kind == Type::Kind::Void)
          error(line, "argumento de tipo inválido (void) para '" + t.name + "'");
        rargs.push_back(ra);
      }
      if (rargs.size() != ci.typeParamNames.size())
        error(line, "'" + t.name + "' espera " + std::to_string(ci.typeParamNames.size()) +
                        " argumento(s) de tipo, veio " + std::to_string(rargs.size()));
      std::string mg = mangleClassName(canonT.name, rargs);
      if (!classes_.count(mg)) instantiateClassInfo(canonT.name, rargs, line);
      return Type::makeClass(mg);
    }
    if (t.name.find('.') == std::string::npos) {
      // alias `using X = Mod.Tipo;` (ou reexport local): resolve o alvo
      auto ait = typeAliases_.find(t.name);
      if (ait != typeAliases_.end()) {
        if (std::find(aliasStack_.begin(), aliasStack_.end(), t.name) != aliasStack_.end())
          error(line, "alias cíclico envolvendo '" + t.name + "'");
        aliasStack_.push_back(t.name);
        Type r = resolveType(ait->second, line);
        aliasStack_.pop_back();
        return r;
      }
      // nome simples: candidatos de todas as declarações, com ambiguidade e
      // visibilidade (internal visível apenas no próprio arquivo)
      std::vector<std::string> cands;
      for (auto& c : simpleClasses_[t.name]) {
        auto cit = classes_.find(c);
        if (cit == classes_.end()) continue;
        if (visibleFrom(cit->second.decl->moduleName, cit->second.decl->filePath, cit->second.decl->access))
          cands.push_back(c);
      }
      for (auto& c : simpleEnums_[t.name]) {
        auto eit = enums_.find(c);
        if (eit == enums_.end()) continue;
        if (visibleFrom(eit->second->moduleName, eit->second->filePath, eit->second->access))
          cands.push_back(c);
      }
      if (cands.empty()) {
        if (auto sc = resolveContextualScalarType(t.name)) {
          return *sc;
        }
        if (!simpleClasses_[t.name].empty() || !simpleEnums_[t.name].empty())
          error(line, "tipo '" + t.name + "' é internal (não visível fora de seu módulo)");
        error(line, "tipo desconhecido '" + t.name + "'");
      }
      std::sort(cands.begin(), cands.end());
      cands.erase(std::unique(cands.begin(), cands.end()), cands.end());
      if (cands.size() > 1) {
        std::string mods;
        for (auto& c : cands) mods += " '" + c.substr(0, c.find_last_of('.')) + "'";
        error(line, "tipo '" + t.name + "' é ambíguo (definido em" + mods +
                        "); use nome qualificado (ex.: 'A.B." + t.name + "')");
      }
      Type r = t;
      r.name = cands[0];
      if (classes_.count(r.name)) {
        r.kind = Type::Kind::Class;
        // A2 (interface como tipo): interfaces são referências como classes
        // (ponteiro único; dispatch via vtable da implementação concreta).
        // `new` em interface continua proibido (ver checkNew).
      }
      else {
        r.kind = Type::Kind::Enum;
        r.bits = 64;
        auto eit = enums_.find(r.name);
        if (eit != enums_.end()) {
          r.elem = std::make_shared<Type>(eit->second->baseType);
        }
      }
      return r;
    }
    // qualificado (ou já canônico): 'A.B.Type' ou 'main.Type'
    std::string canon = canonicalType(t.name, line);
    auto cit = classes_.find(canon);
    if (cit != classes_.end()) {
      if (!visibleFrom(cit->second.decl->moduleName, cit->second.decl->filePath, cit->second.decl->access))
        error(line, "tipo '" + t.name + "' é internal (não visível fora de seu módulo)");
      // A2 (interface como tipo): interfaces são referências como classes.
      return Type::makeClass(canon);
    }
    auto eit = enums_.find(canon);
    if (eit != enums_.end()) {
      if (!visibleFrom(eit->second->moduleName, eit->second->filePath, eit->second->access))
        error(line, "tipo '" + t.name + "' é internal (não visível fora de seu módulo)");
      Type ret = Type::makeEnum(canon);
      ret.bits = 64;
      ret.elem = std::make_shared<Type>(eit->second->baseType);
      return ret;
    }
    // reexportação: 'Mod.Nome' pode ter sido re-exportado de outro módulo
    auto rit = reexports_.find(canon);
    if (rit != reexports_.end()) {
      if (std::find(aliasStack_.begin(), aliasStack_.end(), canon) != aliasStack_.end())
        error(line, "reexportação cíclica envolvendo '" + canon + "'");
      aliasStack_.push_back(canon);
      Type r = resolveType(Type::makeClass(rit->second), line);
      aliasStack_.pop_back();
      return r;
    }
    size_t dot = canon.find_last_of('.');
    error(line, "tipo '" + t.name + "' não existe no módulo '" +
                    (dot == std::string::npos ? canon : canon.substr(0, dot)) + "'");
  }
  if (t.kind == Type::Kind::Array) {
    Type r = resolveType(*t.elem, line);
    Type arr = t;
    arr.isSoa = t.isSoa;
    if (r != *t.elem) {
      arr.elem = std::make_shared<Type>(r);
    }
    if (r.kind == Type::Kind::Class) {
      auto it = classes_.find(r.name);
      if (it != classes_.end() && it->second.decl && it->second.decl->isSoa) {
        arr.isSoa = true;
      }
    }
    return arr;
  }
  if (t.kind == Type::Kind::List) {
    Type r = resolveType(*t.elem, line);
    Type l = t;
    l.isSoa = t.isSoa;
    if (r.kind == Type::Kind::Class) {
      auto it = classes_.find(r.name);
      if (it != classes_.end() && it->second.decl && it->second.decl->isSoa) {
        l.isSoa = true;
      }
    }
    // ADR-0004: list<T> suporta escalares (1, 2, 4, 8 bytes), classes, strings, handles e structs boxed.
    // Rejeita array, tuple e void aninhados.
    if (r.kind == Type::Kind::Array || r.kind == Type::Kind::Tuple || r.kind == Type::Kind::Void) {
      error(line, "tipo '" + typeName(r) + "' não pode ser elemento de 'list'");
    }
    if (r != *t.elem) {
      l.elem = std::make_shared<Type>(r);
    }
    return l;
  }
  if (t.kind == Type::Kind::Map || t.kind == Type::Kind::Set) {
    // v2 LANG-V2-005: chaves de map<K,V> e elementos de set<T> aceitam escalares
    // (i8..i64, u8..u64, float, double, bool, char), string, ptr, handle,
    // enum simples e struct POD (sem referências GC, comparada/hasheada por valor).
    std::function<bool(const Type&, std::set<std::string>&)> isPodStructRec =
        [&](const Type& x, std::set<std::string>& vis) -> bool {
      switch (x.kind) {
        case Type::Kind::Int:
        case Type::Kind::UInt:
        case Type::Kind::Float:
        case Type::Kind::Bool:
        case Type::Kind::Char:
        case Type::Kind::Ptr:
        case Type::Kind::Handle:
          return true;
        case Type::Kind::Enum:
          return !isRichEnum(x.name);
        case Type::Kind::Array:
          return x.isFixed && x.elem && isPodStructRec(*x.elem, vis);
        case Type::Kind::Class: {
          auto it = classes_.find(x.name);
          if (it == classes_.end() || !it->second.decl || !it->second.decl->isStruct)
            return false;
          if (!vis.insert(x.name).second) return false;
          for (const auto& [fn, fm] : it->second.fields) {
            if (!isPodStructRec(fm.first, vis)) return false;
          }
          if (!it->second.base.empty()) {
            if (!isPodStructRec(Type::makeClass(it->second.base), vis)) return false;
          }
          return true;
        }
        default:
          return false;
      }
    };
    auto isValidHashKey = [&](const Type& k) -> bool {
      if (k.isScalarNumeric() || k.kind == Type::Kind::Bool || k.kind == Type::Kind::Char ||
          k.kind == Type::Kind::String || k.kind == Type::Kind::Ptr || k.kind == Type::Kind::Handle)
        return true;
      if (k.kind == Type::Kind::Enum && !isRichEnum(k.name)) return true;
      if (k.kind == Type::Kind::Class) {
        std::set<std::string> vis;
        return isPodStructRec(k, vis);
      }
      return false;
    };
    if (t.kind == Type::Kind::Set) {
      Type re = resolveType(*t.elem, line);
      if (!isValidHashKey(re)) {
        error(line, "elemento de 'set<" + typeName(re) + ">' deve ser escalar, string, enum simples ou struct POD");
      }
      if (re != *t.elem) {
        Type s = t;
        s.elem = std::make_shared<Type>(re);
        return s;
      }
      return t;
    }
    Type rk = resolveType(*t.elem, line);
    Type rv = resolveType(*t.elem2, line);
    if (!isValidHashKey(rk)) {
      error(line, "chave de 'map<" + typeName(rk) + ", ...>' deve ser escalar, string, enum simples ou struct POD");
    }
    if (rv.kind == Type::Kind::Void || rv.kind == Type::Kind::Array ||
        rv.kind == Type::Kind::Tuple || (rv.kind == Type::Kind::Enum && isRichEnum(rv.name)) ||
        rv.kind == Type::Kind::Option || rv.kind == Type::Kind::Result) {
      error(line, "tipo '" + typeName(rv) + "' não é suportado como valor de 'map'");
    }
    if (rk != *t.elem || rv != *t.elem2) {
      Type m = t;
      m.elem = std::make_shared<Type>(rk);
      m.elem2 = std::make_shared<Type>(rv);
      return m;
    }
    return t;
  }
  if (t.kind == Type::Kind::Tuple) {
    // M10.1b: cada elemento ocupa 8 bytes (sem arrays/tuplas aninhadas)
    Type out;
    out.kind = Type::Kind::Tuple;
    for (auto& el : t.tupleElems) {
      Type r = resolveType(el, line);
      if (r.kind == Type::Kind::Tuple || r.kind == Type::Kind::Array ||
          typeSize(r) != 8) {
        error(line, "elemento de tupla deve ser escalar/ponteiro de 8 bytes "
                    "(arrays e tuplas aninhadas não são suportados no v0.43)");
      }
      out.tupleElems.push_back(r);
    }
    return out;
  }
  if (t.kind == Type::Kind::Option) {
    Type r = resolveType(*t.elem, line);
    if (r != *t.elem) {
      Type o = t;
      o.elem = std::make_shared<Type>(r);
      return o;
    }
    return t;
  }
  if (t.kind == Type::Kind::Result) {
    Type ok = resolveType(*t.elem, line);
    Type err = resolveType(*t.elem2, line);
    if (ok != *t.elem || err != *t.elem2) {
      Type r = t;
      r.elem = std::make_shared<Type>(ok);
      r.elem2 = std::make_shared<Type>(err);
      return r;
    }
    return t;
  }
  if (t.kind == Type::Kind::Func) {
    // v0.95 (lambdas): `func<R, P...>` — resolve retorno + params
    bool changed = false;
    Type out = t;
    if (t.elem) {
      Type r = resolveType(*t.elem, line);
      if (r != *t.elem) {
        out.elem = std::make_shared<Type>(r);
        changed = true;
      }
    }
    for (size_t i = 0; i < t.genericArgs.size(); i++) {
      Type p = resolveType(t.genericArgs[i], line);
      if (p != t.genericArgs[i]) {
        out.genericArgs[i] = p;
        changed = true;
      }
    }
    if (changed) return out;
    return t;
  }
  return t;
}

// ---------------------------------------------------------------------------
// Passada 2: checagem das funções
// ---------------------------------------------------------------------------
void Semantic::ensureCompiletimeChecked(FunctionDecl* fn) {
  if (!fn || !fn->isCompiletime || !fn->body || !fn->typeParams.empty()) return;
  if (checkedFns_.count(fn) || checkingCompiletimeFns_.count(fn)) return;
  // Salva contexto de função/módulo/escopo caso chamado de fora do loop normal
  checkingCompiletimeFns_.insert(fn);
  std::string m0 = curModule_, f0 = curFile_;
  FunctionDecl* prevFn = currentFunction_;
  ClassDecl* prevCls = currentClass_;
  std::string prevBase = currentClassBase_;
  std::vector<Scope> savedLocalScopes;
  while (scopes_.size() > 1) {
    savedLocalScopes.push_back(std::move(scopes_.back()));
    scopes_.pop_back();
  }
  auto prevOut = outAssigned_;
  auto prevMoved = movedVars_;
  auto prevMaybe = maybeNull_;
  auto prevUninit = uninitLocals_;
  auto prevArena = arenaLocals_;
  auto prevArenaFreed = arenaFreed_;
  auto prevScoped = scopedOrigins_;
  int prevLoop = loopDepth_, prevSw = switchDepth_, prevScratch = scratchDepth_;

  checkFunction(fn);

  curModule_ = m0;
  curFile_ = f0;
  currentFunction_ = prevFn;
  currentClass_ = prevCls;
  currentClassBase_ = prevBase;
  for (auto it = savedLocalScopes.rbegin(); it != savedLocalScopes.rend(); ++it)
    scopes_.push_back(std::move(*it));
  outAssigned_ = std::move(prevOut);
  movedVars_ = std::move(prevMoved);
  maybeNull_ = std::move(prevMaybe);
  uninitLocals_ = std::move(prevUninit);
  arenaLocals_ = std::move(prevArena);
  arenaFreed_ = std::move(prevArenaFreed);
  scopedOrigins_ = std::move(prevScoped);
  loopDepth_ = prevLoop;
  switchDepth_ = prevSw;
  scratchDepth_ = prevScratch;
  checkingCompiletimeFns_.erase(fn);
}

void Semantic::checkFunctions() {
  // v2 LANG-V2-003: checa funções `const`/`compiletime` primeiro para que
  // chamadas a elas em funções normais possam ser dobradas imediatamente.
  for (auto& fi : functions_) {
    if (fi.decl && fi.decl->isCompiletime) checkFunction(fi.decl);
  }
  for (auto& fi : functions_) {
    checkFunction(fi.decl);
  }
}

void Semantic::checkFunction(FunctionDecl* fn) {
  if (checkedFns_.count(fn)) return;
  checkedFns_.insert(fn);
  if (fn->isVarargs && !fn->isExtern) {
    error(fn->line, "função variádica (...) só é permitida em declarações 'extern'");
  }
  if (!fn->body && !fn->isExtern) {
    // assinatura de interface ou método abstract: resolve tipos de retorno e
    // parâmetros no módulo/arquivo de origem para que o codegen enxergue tipos canônicos
    std::string m0 = curModule_, f0 = curFile_;
    curModule_ = fn->moduleName;
    curFile_ = fn->filePath;
    if (fn->hasReturnType)
      fn->returnType = resolveType(fn->returnType, fn->line);
    for (auto& p : fn->params)
      p->type = resolveType(p->type, p->line);
    curModule_ = m0;
    curFile_ = f0;
    return;
  }
  if (fn->isExtern) {
    // FFI nativo: valida assinatura, resolve tipos, sem corpo.
    if (!fn->typeParams.empty())
      error(fn->line, "função extern '" + fn->name + "' não pode ser genérica");
    if (fn->isMethod)
      error(fn->line, "função extern '" + fn->name + "' não pode ser método");
    // v2 EDGE-002 (BUG-V2-010): validação FFI recursiva com detecção de ciclo.
    // Em campos de struct/union FFI só aceita escalares C, ptr, enum simples,
    // arrays fixos de tipo FFI e structs/unions aninhados recursivamente FFI.
    std::function<bool(const Type&, bool, bool, std::set<std::string>&)> ffiOkRec =
        [&](const Type& t, bool isRet, bool inStructField, std::set<std::string>& visiting) -> bool {
      switch (t.kind) {
        case Type::Kind::Int: case Type::Kind::UInt:
        case Type::Kind::Float: case Type::Kind::Bool:
        case Type::Kind::Char:
          return true;
        case Type::Kind::Ptr: // FFI v2: ponteiro opaco (void*) ou tipado p/ interop C/Vulkan
          return true;
        case Type::Kind::String:
          // const char* permitido como param/retorno direto, mas proibido dentro de struct FFI
          return !inStructField;
        case Type::Kind::Enum:
          return !isRichEnum(t.name);
        case Type::Kind::Array:
          // fixed T[N] dentro de struct FFI exige que T seja recursivamente FFI
          if (!inStructField || !t.elem || t.arraySize <= 0) return false;
          return ffiOkRec(*t.elem, false, true, visiting);
        case Type::Kind::Class: {
          if (!isStructType(t)) return false;
          auto it = classes_.find(t.name);
          if (it == classes_.end() || !it->second.decl) return false;
          if (visiting.count(it->first)) return false;
          visiting.insert(it->first);
          for (const auto& f : it->second.decl->fields) {
            Type ft = resolveType(f->type, f->line);
            if (!ffiOkRec(ft, false, true, visiting)) {
              visiting.erase(it->first);
              return false;
            }
          }
          visiting.erase(it->first);
          return true;
        }
        case Type::Kind::Task: // Fase 5: handles assincronos retornados pelo runtime (IOCP / io_uring)
          return !inStructField && isRet;
        case Type::Kind::Void:
          return !inStructField && isRet;
        default:
          return false;
      }
    };
    auto ffiOk = [&](const Type& t, bool isRet) {
      std::set<std::string> visiting;
      return ffiOkRec(t, isRet, false, visiting);
    };
    if (fn->hasReturnType) {
      Type rt = resolveType(fn->returnType, fn->line);
      fn->returnType = rt;
      if (!ffiOk(rt, true))
        error(fn->line, "tipo de retorno de extern '" + fn->name + "' não suportado no FFI (use int/float/double/bool/char/string/ptr/enum simples/struct/void)");
    }
    for (auto& p : fn->params) {
      Type pt = resolveType(p->type, p->line);
      p->type = pt;
      if (!ffiOk(pt, false))
        error(p->line, "parâmetro '" + p->name + "' de extern '" + fn->name + "' tem tipo não suportado no FFI (use int/float/double/bool/char/string/ptr/enum simples/struct)");
      if (p->isByRef())
        error(p->line, "parâmetro '" + p->name + "' de extern não pode ser ref/out/in");
      if (p->defaultVal)
        error(p->line, "parâmetro '" + p->name + "' de extern não pode ter valor padrão");
    }
    if (!fn->externLib.empty()) {
      std::string norm = fn->externLib;
      if (norm.size() > 4 && (norm.rfind(".dll") == norm.size() - 4 || norm.rfind(".lib") == norm.size() - 4))
        norm = norm.substr(0, norm.size() - 4);
      else if (norm.size() > 3 && norm.rfind(".so") == norm.size() - 3)
        norm = norm.substr(0, norm.size() - 3);
      else if (norm.size() > 6 && norm.rfind(".dylib") == norm.size() - 6)
        norm = norm.substr(0, norm.size() - 6);
      fn->externLib = norm;
      if (std::find(externLibs_.begin(), externLibs_.end(), norm) == externLibs_.end())
        externLibs_.push_back(norm);
      if (std::find(prog_->externLibs.begin(), prog_->externLibs.end(), norm) == prog_->externLibs.end())
        prog_->externLibs.push_back(norm);
    }
    return;
  }
  currentFunction_ = fn;
  curFile_ = fn->filePath;
  curModule_ = fn->moduleName;
  // atribuição definida para 'out': cada função recomeça com o estado vazio
  outAssigned_.clear();
  outWriteName_.clear();
  movedVars_.clear();
  maybeNull_.clear();
  arenaLocals_.clear();
  arenaFreed_.clear();
  scopedOrigins_.clear();
  scratchDepth_ = 0;
  scratchScopeDepth_ = 0;
  pushScope();

  if (fn->hasReturnType) {
    Type rt = resolveType(fn->returnType, fn->line);
    // A8: função retornando array agora suportada (shadow space com ptr+len)
    fn->returnType = rt;
  }

  int slot = 0;
  bool seenDefault = false;
  for (auto& p : fn->params) {
    Type pt = resolveType(p->type, p->line);
    // A8: parâmetro de tipo array agora suportado (passa ptr+len)
    /* if (pt.kind == Type::Kind::Array) {
      error(p->line, "parâmetro de tipo array não implementado no Milestone 2 "
                     "(use variável global ou campo de classe)");
    } */
    if (fn->isAsync && (p->byRef || p->byOut || p->byIn))
      error(p->line, "parâmetro '" + p->name + "' com 'ref/out/in' em função "
                     "'async' não é suportado (ambiente de execução assíncrono copia parâmetros por valor)");
    p->type = pt; // tipo canônico
    // parâmetros opcionais (spec §5): `= literal`; obrigatórios depois de
    // opcionais não é permitido; ref/out/in não aceitam valor padrão
    if (p->defaultVal) {
      Expr* dv = p->defaultVal.get();
      Type dvType;
      const Expr* lv = dv;
      if (lv->kind == ExprKind::Unary && static_cast<const UnaryExpr*>(lv)->op == UnOp::Neg)
        lv = static_cast<const UnaryExpr*>(lv)->operand.get();
      switch (lv->kind) {
        case ExprKind::IntLit: dvType = Type::makeInt(0); break;
        case ExprKind::FloatLit: dvType = Type::makeFloat(0); break;
        case ExprKind::CharLit: dvType = Type::makeChar(); break;
        case ExprKind::BoolLit: dvType = Type::makeBool(); break;
        case ExprKind::StringLit: {
          auto* sl = static_cast<const StringLitExpr*>(lv);
          if (sl->isCString) dvType = Type::makePtr();
          else if (sl->isByteString) dvType = Type::makeSpan(Type::makeU8());
          else dvType = Type::makeString();
          break;
        }
        case ExprKind::NullLit:
          if (!(pt.isPointer() || pt.kind == Type::Kind::String))
            error(p->line, "valor padrão de '" + p->name + "' só pode ser null "
                           "para parâmetros de referência");
          dvType = Type::makeVoid();
          break;
        default:
          error(p->line, "valor padrão de '" + p->name +
                             "' deve ser um literal (constante de compilação)");
      }
      if (dvType.kind != Type::Kind::Void && !isAssignable(pt, dvType))
        error(p->line, "valor padrão de '" + p->name + "' incompatível com o tipo do parâmetro");
      seenDefault = true;
    } else if (seenDefault) {
      error(p->line, "parâmetro sem valor padrão '" + p->name +
                         "' não pode vir depois de parâmetro opcional");
    }
    if (p->isByRef() && p->defaultVal)
      error(p->line, "parâmetro '" + p->name + "' com 'ref/out/in' não pode ter valor padrão");
    SymbolInfo si;
    si.kind = SymbolKind::Param;
    si.name = p->name;
    si.slotIndex = slot++;
    topScope().symbols[p->name] = si;
    topScope().varTypes[p->name] = pt;
    topScope().policies[p->name] = StoragePolicy::Stack;
    if (pt.isOption()) {
      maybeNull_.insert(p->name);
    }
  }

  // métodos: this
  if (fn->isMethod && !fn->isStatic) {
    SymbolInfo si;
    si.kind = SymbolKind::Param;
    si.name = "this";
    si.slotIndex = -1; // this fica em rcx, gerenciado pelo codegen
    topScope().symbols["this"] = si;
    topScope().varTypes["this"] = Type::makeClass(fn->ownerClass);
  }

  // M10 (v0.45): parâmetros de valor da instância genérica (`N` → int64 const)
  for (auto& [lname, lval] : fn->litParams) {
    SymbolInfo si;
    si.kind = SymbolKind::LocalVar;
    si.name = lname;
    si.slotIndex = -1; // constante: o codegen a dobra para literal
    topScope().symbols[lname] = si;
    topScope().varTypes[lname] = Type::makeInt(64);
    topScope().policies[lname] = StoragePolicy::Stack;
    topScope().isConst[lname] = true;
  }

  // A4: preconditions (params/this visíveis; `result` não existe aqui)
  for (auto& e : fn->requires) {
    Type ct = checkExpr(e.get());
    if (ct.kind != Type::Kind::Bool)
      error(e->line, "require exige condição bool");
  }
  // A4: postconditions (`result` = valor de retorno; só se houver retorno)
  if (!fn->ensures.empty()) {
    bool hasResult =
        fn->hasReturnType && fn->returnType.kind != Type::Kind::Void;
    if (hasResult) {
      pushScope();
      SymbolInfo si;
      si.kind = SymbolKind::LocalVar;
      si.name = "result";
      si.slotIndex = -1; // só p/ checagem; o lowering liga ao temp do return
      topScope().symbols["result"] = si;
      topScope().varTypes["result"] = fn->returnType;
      topScope().policies["result"] = StoragePolicy::Stack;
    }
    for (auto& e : fn->ensures) {
      Type ct = checkExpr(e.get());
      if (ct.kind != Type::Kind::Bool)
        error(e->line, "ensure exige condição bool");
    }
    if (hasResult) popScope();
  }

  if (fn->isNoReturn && fn->hasReturnType && fn->returnType.kind != Type::Kind::Void) {
    error(fn->line, "função marcada [[noreturn]] deve ter tipo de retorno 'void'");
  }
  // corpo
  if (fn->body) {
    int prevLoopDepth = loopDepth_;
    int prevSwitchDepth = switchDepth_;
    auto prevUninit = std::move(uninitLocals_);
    loopDepth_ = 0;
    switchDepth_ = 0;
    uninitLocals_.clear();
    pushScope();
    checkBlock(fn->body.get(), fn->returnType);
    popScope();
    // v2 LANG-V2-004: função [[noreturn]] não pode chegar ao fim do corpo
    if (!fn->isExtern && !fn->isAbstract && fn->isNoReturn) {
      if (!alwaysReturns(fn->body.get())) {
        error(fn->line, "função [[noreturn]] '" + fn->name + "' pode retornar normalmente");
      }
    }
    // v2 EDGE-005 (BUG-V2-014): garante return/throw/panic em todos os caminhos
    if (!fn->isExtern && !fn->isAbstract && !fn->isConstructor && !fn->isSynthetic &&
        fn->hasReturnType && fn->returnType.kind != Type::Kind::Void) {
      if (!alwaysReturns(fn->body.get())) {
        error(fn->line, "nem todos os caminhos da função '" + fn->name + "' retornam um valor");
      }
    }
    loopDepth_ = prevLoopDepth;
    switchDepth_ = prevSwitchDepth;
    uninitLocals_ = std::move(prevUninit);
  }
  currentFunction_ = nullptr;
  popScope();
}

void Semantic::checkBlock(BlockStmt* b, const Type& returnType) {
  if (b->suppressDeprecation) suppressDeprecationDepth_++;
  for (auto& s : b->stmts) checkStatement(s.get(), returnType);
  if (b->suppressDeprecation) suppressDeprecationDepth_--;
}

void Semantic::checkStatement(Stmt* s, const Type& returnType) {
  switch (s->kind) {
    case StmtKind::Block:
      pushScope();
      checkBlock(static_cast<BlockStmt*>(s), returnType);
      popScope();
      break;
    case StmtKind::If: {
      auto st = static_cast<IfStmt*>(s);
      Type ct = checkExpr(st->cond.get());
      if (ct.kind != Type::Kind::Bool) error(st->line, "condição do if deve ser bool");
      // atribuição definida para 'out': depois do if, só o que foi atribuído em
      // AMBOS os caminhos (sem else, o caminho de não-entrar mantém o anterior)
      std::set<std::string> before = outAssigned_;
      std::set<std::string> movedBefore = movedVars_;
      auto uninitBefore = uninitLocals_;
      // M11.7 / v2 EDGE-005: polaridade da condição (`x != null`, `x != null && y != null`,
      // `!(x == null)`, `x == null || ...`) ajusta o estado possivelmente-null de cada ramo
      std::set<std::string> nnT, nT, nnF, nF;
      collectNullChecks(st->cond.get(), nnT, nT, nnF, nF);
      std::set<std::string> maybeThen = maybeNull_;
      std::set<std::string> maybeElse = maybeNull_;
      for (const auto& nm : nnT) maybeThen.erase(nm);
      for (const auto& nm : nT)  maybeThen.insert(nm);
      for (const auto& nm : nnF) maybeElse.erase(nm);
      if (st->elseBranch) {
        for (const auto& nm : nF) maybeElse.insert(nm);
      }
      pushScope();
      maybeNull_ = maybeThen;
      for (const auto& nm : nnT) {
        SymbolInfo si;
        Type origType;
        if (lookup(nm, si, origType)) {
          if (origType.isOption() && origType.elem) {
            topScope().symbols[nm] = si;
            topScope().varTypes[nm] = *origType.elem;
          }
        }
      }
      checkStatement(st->thenBranch.get(), returnType);
      popScope();
      std::set<std::string> thenSet = outAssigned_;
      std::set<std::string> movedThen = movedVars_;
      std::set<std::string> maybeThenEnd = maybeNull_;
      auto uninitThenEnd = uninitLocals_;
      outAssigned_ = before;
      movedVars_ = movedBefore;
      uninitLocals_ = uninitBefore;
      std::set<std::string> elseSet = before;
      maybeNull_ = maybeElse;
      if (st->elseBranch) {
        pushScope();
        for (const auto& nm : nnF) {
          SymbolInfo si;
          Type origType;
          if (lookup(nm, si, origType)) {
            if (origType.isOption() && origType.elem) {
              topScope().symbols[nm] = si;
              topScope().varTypes[nm] = *origType.elem;
            }
          }
        }
        checkStatement(st->elseBranch.get(), returnType);
        popScope();
        elseSet = outAssigned_;
      }
      std::set<std::string> maybeElseEnd = maybeNull_;
      std::set<std::string> movedElse = movedVars_;
      auto uninitElseEnd = uninitLocals_;

      // v2 EDGE-005 (BUG-V2-015): se um ramo sempre termina (return/throw/panic),
      // após o `if` sobrevive apenas o estado do outro ramo (ex: `if (x == null) return;`).
      // Caso contrário, `maybeNull_` e `uninitLocals_` fazem UNIÃO (não interseção!).
      bool thenTerm = alwaysReturns(st->thenBranch.get(), true);
      bool elseTerm = st->elseBranch && alwaysReturns(st->elseBranch.get(), true);
      if (thenTerm && !elseTerm) {
        outAssigned_ = elseSet;
        movedVars_ = movedElse;
        maybeNull_ = maybeElseEnd;
        uninitLocals_ = uninitElseEnd;
      } else if (!thenTerm && elseTerm) {
        outAssigned_ = thenSet;
        movedVars_ = movedThen;
        maybeNull_ = maybeThenEnd;
        uninitLocals_ = uninitThenEnd;
      } else {
        outAssigned_ = outIntersect(thenSet, elseSet);
        std::set<std::string> movedMerged;
        for (auto& m : movedElse)
          if (movedThen.count(m)) movedMerged.insert(m);
        movedVars_ = movedMerged;
        std::set<std::string> maybeMerged = maybeThenEnd;
        maybeMerged.insert(maybeElseEnd.begin(), maybeElseEnd.end());
        maybeNull_ = maybeMerged;
        auto uninitMerged = uninitThenEnd;
        uninitMerged.insert(uninitElseEnd.begin(), uninitElseEnd.end());
        uninitLocals_ = uninitMerged;
      }
      break;
    }
    case StmtKind::For: {
      auto st = static_cast<ForStmt*>(s);
      pushScope();
      if (st->init) checkStatement(st->init.get(), returnType);
      // atribuição definida: o for pode rodar 0 vezes → depois do for vale o
      // estado pós-init; cond/body/step checam leituras contra esse início
      std::set<std::string> initEnd = outAssigned_;
      auto uninitInitEnd = uninitLocals_;
      if (st->cond) {
        Type ct = checkExpr(st->cond.get());
        if (ct.kind != Type::Kind::Bool) error(st->line, "condição do for deve ser bool");
      }
      pushScope();
      loopDepth_++;
      checkStatement(st->body.get(), returnType);
      loopDepth_--;
      popScope();
      if (st->step) checkExpr(st->step.get());
      outAssigned_ = initEnd;
      uninitLocals_ = uninitInitEnd;
      popScope();
      break;
    }
    case StmtKind::While: {
      auto st = static_cast<WhileStmt*>(s);
      Type ct = checkExpr(st->cond.get());
      if (ct.kind != Type::Kind::Bool) error(st->line, "condição do while deve ser bool");
      // atribuição definida: o corpo pode não rodar nenhuma vez → o estado
      // anterior vale depois do while (o corpo é analisado a partir dele)
      std::set<std::string> before = outAssigned_;
      auto uninitBefore = uninitLocals_;
      auto maybeBefore = maybeNull_;
      std::set<std::string> nnT, nT, nnF, nF;
      collectNullChecks(st->cond.get(), nnT, nT, nnF, nF);
      for (const auto& nm : nnT) maybeNull_.erase(nm);
      pushScope();
      loopDepth_++;
      checkStatement(st->body.get(), returnType);
      loopDepth_--;
      popScope();
      outAssigned_ = before;
      uninitLocals_ = uninitBefore;
      maybeNull_ = maybeBefore;
      break;
    }
    case StmtKind::DoWhile: {
      auto st = static_cast<DoWhileStmt*>(s);
      auto uninitBefore = uninitLocals_;
      pushScope();
      loopDepth_++;
      checkStatement(st->body.get(), returnType);
      loopDepth_--;
      popScope();
      if (stmtHasTopLevelBreak(st->body.get())) uninitLocals_ = uninitBefore;
      Type ct = checkExpr(st->cond.get());
      if (ct.kind != Type::Kind::Bool) error(st->line, "condição do do-while deve ser bool");
      break;
    }
    case StmtKind::Break:
    case StmtKind::Continue:
      if (inDeferDepth_ > 0)
        error(s->line, "break/continue não é permitido dentro de um bloco 'defer'");
      if (inLockDepth_ > 0)
        error(s->line, "break/continue dentro de 'lock' não suportado (trap de deadlock)");
      if (inSpawnDepth_ > 0)
        error(s->line, "break/continue dentro de 'spawn' não faz sentido "
                       "(cada tarefa é uma função nova)");
      if (inLambdaDepth_ > 0 && loopDepth_ == 0 && (s->kind == StmtKind::Continue || switchDepth_ == 0))
        error(s->line, "break/continue dentro de lambda não atravessa a "
                       "fronteira da função (a lambda é uma função nova)");
      // v2 EDGE-005 (BUG-V2-016): rejeita break fora de loop/switch e continue fora de loop
      if (s->kind == StmtKind::Continue && loopDepth_ == 0)
        error(s->line, "'continue' fora de loop");
      if (s->kind == StmtKind::Break && loopDepth_ == 0 && switchDepth_ == 0)
        error(s->line, "'break' fora de loop ou 'switch'");
      break;
    case StmtKind::Return: {
      auto st = static_cast<ReturnStmt*>(s);
      if (inDeferDepth_ > 0)
        error(s->line, "'return' não é permitido dentro de um bloco 'defer'");
      if (inLambdaDepth_ > 0) {
        // v0.95: return no corpo da lambda vira o tipo de retorno inferido
        // (primeiro define; demais devem combinar — mesmo desenho do spawn)
        if (st->value) {
          Type vt = checkExpr(st->value.get());
          lambdaHadReturn_ = true;
          if (!lambdaReturnSet_) {
            *lambdaReturn_ = vt;
            lambdaReturnSet_ = true;
          } else if (!isAssignable(*lambdaReturn_, vt) &&
                     !isAssignable(vt, *lambdaReturn_)) {
            error(st->line, "'return' com tipo incompatível com o retorno "
                            "já definido nesta lambda");
          }
        } else if (lambdaReturnSet_ && lambdaReturn_->kind != Type::Kind::Void) {
          error(st->line, "'return;' sem valor após 'return <valor>;' na lambda");
        }
        break;
      }
      if (inSpawnExpr_ > 0) {
        // return dentro do corpo de `spawn {}` como expressão: vira o payload
        // da task (primeiro return define o tipo; os demais devem combinar)
        if (st->value) {
          Type vt = checkExpr(st->value.get());
          if (!spawnPayloadSet_) {
            *spawnPayload_ = vt;
            spawnPayloadSet_ = true;
          } else if (!isAssignable(*spawnPayload_, vt) &&
                     !isAssignable(vt, *spawnPayload_)) {
            error(st->line, "'return' com tipo incompatível com o payload "
                            "já definido neste 'spawn'");
          }
        } else {
          error(st->line, "'spawn' com payload precisa terminar com "
                          "'return <valor>;'");
        }
        break;
      }
      if (inSpawnDepth_ > 0)
        error(st->line, "return dentro de 'spawn' não suportado no M2 "
                        "(cada tarefa é uma função nova; use uma global)");
      if (inLockDepth_ > 0)
        error(st->line, "return dentro de 'lock' não suportado (trap de deadlock)");
      if (currentFunction_ && currentFunction_->isNoReturn && inLambdaDepth_ == 0 && inSpawnExpr_ == 0)
        error(st->line, "'return' não é permitido em função marcada [[noreturn]]");
      if (st->value) {
        Type vt = checkExpr(st->value.get(), returnType);
        if (returnType.kind == Type::Kind::Void) {
          error(st->line, "função sem retorno não pode retornar valor");
        }
        // M10.4 / v2 MEM-009 (BUG-V2-013): nao-escape estatico no return
        // (arena, pool, scratch e Span apoiado em array local da stack, incluindo aliases/wrappers)
        {
          auto orig = exprScopedOriginForTarget(st->value.get(), returnType);
          if (orig.origin != EscapeOrigin::None) {
            reportEscapeError(st->line, orig, "retorno da função");
          }
        }
        if (!isAssignable(returnType, vt)) {
          error(st->line, "tipo de retorno incompatível");
        }
      } else {
        if (returnType.kind != Type::Kind::Void) {
          error(st->line, "função com retorno precisa retornar um valor");
        }
      }
      break;
    }
    case StmtKind::ExprStmt: {
      auto st = static_cast<ExprStmt*>(s);
      Type et = checkExpr(st->expr.get());
      // v2 LANG-V2-004: [[nodiscard]] avisa quando retorno não-void é descartado
      if (st->expr && st->expr->kind == ExprKind::Call && et.kind != Type::Kind::Void) {
        auto* ce = static_cast<CallExpr*>(st->expr.get());
        if (ce->resolved && ce->resolved->isNoDiscard) {
          std::string msg = "valor de retorno de '" + ce->resolved->name +
                            "' descartado (marcado [[nodiscard]])";
          if (!ce->resolved->noDiscardReason.empty())
            msg += ": " + ce->resolved->noDiscardReason;
          warn(st->line, msg);
        }
      }
      break;
    }
    case StmtKind::Panic: {
      auto st = static_cast<PanicStmt*>(s);
      Type mt = checkExpr(st->message.get());
      if (mt.kind != Type::Kind::String)
        error(st->line, "panic exige uma mensagem string");
      break;
    }
    case StmtKind::Assert: {
      auto st = static_cast<AssertStmt*>(s);
      Type ct = checkExpr(st->cond.get());
      if (ct.kind != Type::Kind::Bool)
        error(st->line, "assert exige condição bool");
      break;
    }
    case StmtKind::Lock: {
      auto st = static_cast<LockStmt*>(s);
      // A10: lock aninhado agora é warning (não erro) — reentrance counter
      // detecta locks do MESMO objeto (deadlock real); locks em objetos
      // diferentes são apenas warning.
      if (inLockDepth_ > 0) {
        warn(st->line, "lock aninhado (potencial deadlock se for o mesmo objeto)");
      }
      Type tt = checkExpr(st->target.get());
      if (tt.kind != Type::Kind::Class && tt.kind != Type::Kind::Mutex)
        error(st->line, "lock exige uma referência de classe (objeto) ou mutex; "
                        "tipos de valor não têm lock próprio");
      // M11.8: rastreia o alvo para TOCTOU — entrando no próprio lock, o
      // objeto sai do conjunto "velho"; se o corpo ler campos, ao sair ele
      // VOLTA a ficar velho (leituras fora do lock ficam desatualizadas)
      std::string prevLockObj = lockObjName_;
      bool prevRead = lockBodyRead_;
      lockObjName_ = st->target->kind == ExprKind::Ident
                         ? static_cast<IdentExpr*>(st->target.get())->name
                         : "";
      staleAfterLock_.erase(lockObjName_);
      lockBodyRead_ = false;
      inLockDepth_++;
      // lock = try/finally: um throw no corpo pode pular o restante → depois
      // do lock nada do corpo é garantido (atribuição definida conservadora)
      std::set<std::string> lockBefore = outAssigned_;
      checkBlock(st->body.get(), returnType);
      outAssigned_ = lockBefore;
      inLockDepth_--;
      if (!lockObjName_.empty() && lockBodyRead_)
        staleAfterLock_.insert(lockObjName_);
      lockObjName_ = prevLockObj;
      lockBodyRead_ = prevRead;
      break;
    }
    case StmtKind::Spawn: {
      if (currentFunction_ && currentFunction_->isNoGc) {
        error(s->line, "spawn (alocação e concorrência gerenciada) não permitido em função [[no_gc]]");
      }
      auto st = static_cast<SpawnStmt*>(s);
      inSpawnDepth_++;
      spawnFrames_.push_back({scopes_.size(), &st->captures, false});
      // atribuição definida: o corpo lê o ESTADO ATUAL (captura por valor é um
      // snapshot no site do spawn); escritas no corpo são locais à tarefa →
      // nada se propaga para depois do spawn
      std::set<std::string> spawnBefore = outAssigned_;
      // M11.6: move dentro da task é isolado — a origem no CHAMADOR continua
      // válida (a task recebeu uma cópia do ponteiro; a posse não saiu daqui)
      std::set<std::string> spawnMovedBefore = movedVars_;
      pushScope();
      checkBlock(st->body.get(), returnType);
      popScope();
      movedVars_ = spawnMovedBefore;
      outAssigned_ = spawnBefore;
      spawnFrames_.pop_back();
      inSpawnDepth_--;
      break;
    }
    case StmtKind::Parallel: {
      auto st = static_cast<ParallelStmt*>(s);
      inSpawnDepth_++;
      // captura POR VALOR por parte (v0.22.1): cada parte tem seu próprio env
      // de capturas (snapshot dos locais no site do spawn), como em `spawn`
      st->partCaptures.assign(st->parts.size(), {});
      std::set<std::string> parBefore = outAssigned_;
      // diagnóstico de OUTRA parte (v0.22.8): cada parte é uma TAREFA com
      // escopo próprio — um nível novo da pilha guarda nome → índice da parte
      parallelSiblings_.emplace_back();
      // M11.6: moves dentro das partes são isolados por parte e não vazam
      // para o chamador (mesma razão do spawn)
      std::set<std::string> parMovedBefore = movedVars_;
      for (size_t i = 0; i < st->parts.size(); i++) {
        spawnFrames_.push_back({scopes_.size(), &st->partCaptures[i], false});
        pushScope(); // escopo da parte (nada dela vaza para as irmãs)
        parallelPartStack_.push_back(i);
        checkStatement(st->parts[i].get(), returnType);
        parallelPartStack_.pop_back();
        popScope();
        spawnFrames_.pop_back();
        movedVars_ = parMovedBefore;
      }
      parallelSiblings_.pop_back();
      movedVars_ = parMovedBefore;
      outAssigned_ = parBefore;
      inSpawnDepth_--;
      break;
    }
    case StmtKind::Try: {
      auto st = static_cast<TryStmt*>(s);
      if (inSpawnDepth_ > 0)
        error(st->line, "try/catch dentro de 'spawn' não suportado no M2 "
                        "(o handler de exceção é único no processo)");
      Type ct = resolveType(st->catchType, st->line);
      st->catchType = ct; // tipo canônico para o codegen
      if (ct.kind == Type::Kind::Void)
        error(st->line, "'catch' precisa de um tipo (void não captura nada)");
      catchTypes_.push_back(ct);
      // atribuição definida: o corpo pode lançar a qualquer momento → depois do
      // try só vale o que foi atribuído no corpo E no catch (sem catch, nada)
      std::set<std::string> before = outAssigned_;
      auto uninitBefore = uninitLocals_;
      checkStatement(st->body.get(), returnType);
      std::set<std::string> trySet = outAssigned_;
      auto uninitTryEnd = uninitLocals_;
      catchTypes_.pop_back();
      if (st->hasCatch) {
        outAssigned_ = before;
        uninitLocals_ = uninitBefore;
        pushScope();
        declareVar(st->catchVar, ct, StoragePolicy::Stack, false, st->line);
        checkStatement(st->catchBody.get(), returnType);
        popScope();
        outAssigned_ = outIntersect(trySet, outAssigned_);
        bool tryTerm = alwaysReturns(st->body.get());
        bool catchTerm = st->catchBody && alwaysReturns(st->catchBody.get());
        if (tryTerm && !catchTerm) {
          // só o catch continua
        } else if (!tryTerm && catchTerm) {
          uninitLocals_ = uninitTryEnd;
        } else {
          uninitLocals_.insert(uninitTryEnd.begin(), uninitTryEnd.end());
        }
      } else {
        outAssigned_ = before;
        uninitLocals_ = uninitBefore;
      }
      break;
    }
    case StmtKind::Throw: {
      auto st = static_cast<ThrowStmt*>(s);
      if (inSpawnDepth_ > 0)
        error(st->line, "'throw' dentro de 'spawn' não suportado no M2 "
                        "(o handler de exceção é global no processo)");
      Type vt = checkExpr(st->value.get());
      if (vt.kind == Type::Kind::Void)
        error(st->line, "'throw' exige um valor");
      if (!catchTypes_.empty() && !isAssignable(catchTypes_.back(), vt))
        error(st->line, "'throw' com tipo incompatível com o 'catch' deste try");
      break;
    }
    case StmtKind::VarDecl: {
      // M5 (v0.36.0): `int a = 1, b, c = 3;` — um VarDecl por nome
      auto svd = static_cast<StmtVarDecl*>(s);
      for (auto& decl : svd->decls) {
        VarDecl* st = decl.get();
        Type t;
        if (st->isVar) {
          if (!st->init) error(st->line, "'var' exige inicializador");
          t = checkExpr(st->init.get());
          // v2 EDGE-004: `var x = 0` materializa literais inteiros não-tipados para o
          // tipo padrão (i32 se cabe, i64 se > 32b), mantendo compatibilidade com `out`/`ref`.
          if (t.kind == Type::Kind::Int && t.bits == 0) {
            bool fits32 = !t.hasConstIntVal ||
                          (t.constIntVal >= -2147483648LL && t.constIntVal <= 2147483647LL);
            t = Type::makeInt(fits32 ? 32 : 64);
          }
          st->type = t; // codegen usa o tipo inferido (importante para arrays/floats)
        } else {
          t = resolveType(st->type, st->line);
          if (st->isSoa) t.isSoa = true;
          validateSoaType(t, st->line);
          st->type = t; // tipo canônico (kind/resolução para o codegen)
        }
        // v0.95 (lambdas): `func<R, P...> f = lambda` — pré-declara para
        // permitir recursão (`f` visível no próprio corpo). `var` não tem
        // tipo ainda: sem recursão (erro natural de símbolo desconhecido).
        bool lambdaPredeclared = false;
        if (!st->isVar && st->init && st->init->kind == ExprKind::Lambda &&
            t.kind == Type::Kind::Func) {
          declareVar(st->name, t, st->storage, st->isConst, st->line,
                     SymbolKind::LocalVar, st->atomic, st->isVolatile, st->memoryOrder);
          // v0.95: auto-referência — o codegen grava o box no env (ponto fixo)
          static_cast<LambdaExpr*>(st->init.get())->selfName = st->name;
          lambdaPredeclared = true;
        }
        if (st->init) {
          Type it = checkExpr(st->init.get(), t);
          if (t.kind == Type::Kind::Array && st->init->kind == ExprKind::ArrayLit) {
            checkArrayInit(st->init.get(), t);
          } else if (t.isVector() && st->init->kind == ExprKind::ArrayLit) {
            auto* al = static_cast<ArrayLitExpr*>(st->init.get());
            if ((int)al->elements.size() != t.vectorLanes) {
              error(st->line, "número de elementos no literal (" + std::to_string(al->elements.size()) +
                             ") não coincide com pistas do vetor (" + std::to_string(t.vectorLanes) + ")");
            }
            Type elemT = t;
            elemT.vectorLanes = 1;
            for (auto& el : al->elements) {
              Type et = checkExpr(el.get(), elemT);
              if (!isAssignable(elemT, et)) {
                error(st->line, "elemento de tipo incompatível na inicialização do vetor '" + st->name + "'");
              }
            }
            st->init->exprType = t;
          } else if (t.kind == Type::Kind::List && st->init->kind == ExprKind::ArrayLit && t.elem) {
            // B10: `list<T> xs = {e1, e2, ...}` — array literal como list init
            auto* al = static_cast<ArrayLitExpr*>(st->init.get());
            for (auto& el : al->elements) {
              if (t.elem->kind == Type::Kind::List && el->kind == ExprKind::ArrayLit && t.elem->elem) {
                // aninhado: list<list<T>> = {{...}, {...}}
                auto* inner = static_cast<ArrayLitExpr*>(el.get());
                for (auto& e2 : inner->elements) {
                  if (!isAssignable(*t.elem->elem, e2->exprType)) {
                    error(st->line, "tipo incompatível na inicialização de '" + st->name + "'");
                  }
                }
              } else if (!isAssignable(*t.elem, el->exprType)) {
                error(st->line, "tipo incompatível na inicialização de '" + st->name + "'");
              }
            }
          } else if (!isAssignable(t, it)) {
            if (t.isSpan() && it.kind == Type::Kind::List && it.elem && isStructType(*it.elem)) {
              error(st->line, "Span a partir de list<struct> não é suportado (elementos de struct são boxed); use struct[N] ou copie para array");
            }
            error(st->line, "tipo incompatível na inicialização de '" + st->name + "'");
          }
        }
        // M11.7: estado possivelmente-null do novo local
        nullNoteAssign(st->name, t, st->init.get());
        // M11.9: registra local 'arena' p/ arena_reset() e análise UAF
        if (st->storage == StoragePolicy::Arena) {
          arenaLocals_.insert(st->name);
          arenaFreed_.erase(st->name); // declarado após o reset: fresco
          scopedOrigins_[st->name] = {EscapeOrigin::Arena, (int)scopes_.size(), st->name};
        } else if (st->storage == StoragePolicy::Pool) {
          scopedOrigins_[st->name] = {EscapeOrigin::Pool, (int)scopes_.size(), st->name};
        } else if (scratchDepth_ > 0 &&
                   ((t.kind == Type::Kind::Class && !isStructType(t)) ||
                    t.kind == Type::Kind::Array || t.kind == Type::Kind::List ||
                    t.kind == Type::Kind::Map || t.kind == Type::Kind::Set)) {
          scopedOrigins_[st->name] = {EscapeOrigin::Scratch, scratchScopeDepth_, st->name};
        } else if (st->init) {
          auto initOrig = exprScopedOriginForTarget(st->init.get(), t);
          if (initOrig.origin != EscapeOrigin::None) {
            scopedOrigins_[st->name] = initOrig;
          } else {
            scopedOrigins_.erase(st->name);
          }
        } else {
          scopedOrigins_.erase(st->name);
        }
        StoragePolicy pol = st->storage;
        if (pol == StoragePolicy::ThreadLocal) {
          error(st->line, "'threadlocal' só se aplica a variáveis globais "
                          "(o runtime gerencia armazenamento por thread para variáveis em escopo global)");
        }
        if (pol != StoragePolicy::Stack && pol != StoragePolicy::Heap &&
            pol != StoragePolicy::Arena && pol != StoragePolicy::Pool &&
            pol != StoragePolicy::Shared && pol != StoragePolicy::Auto) {
          error(st->line, "política de memória '" + std::string(storagePolicyName(pol)) +
                              "' inválida");
        }
        if (t.kind == Type::Kind::Class && pol == StoragePolicy::Stack) {
          error(st->line, "política 'stack' não se aplica a tipos classe "
                           "(classes vivem na heap gerenciada pelo GC; use 'struct' para alocação na stack)");
        }
        // v0.95 (lambdas): `var` com init lambda não tem tipo ainda — nada a
        // pré-declarar aqui (recursão exige `func<...> f = ...` explícito).
        if (t.kind == Type::Kind::List) {
          if (!st->init && currentFunction_ && currentFunction_->isNoGc) {
            error(st->line, "alocação implícita de 'list' no heap gerenciado não permitida em função [[no_gc]]");
          }
          if (st->init) {
            // B11: permite `list<T> x = list<T>(n)` (construtor com cap)
            // e `list<T> x = new list<T>()` (bug 1.4)
            bool isListCtor = st->init->kind == ExprKind::Call &&
                static_cast<CallExpr*>(st->init.get())->isListNew;
            bool isNewList = st->init->kind == ExprKind::New &&
                static_cast<NewExpr*>(st->init.get())->isList;
            // M_RV1 IMG: chamada que retorna lista (ex.: img_grayscale(px))
            // também é inicializador válido (tipo já validado acima)
            bool isListValue = st->init->exprType.kind == Type::Kind::List;
            bool isNull = st->init->kind == ExprKind::NullLit;
            if (!isListCtor && !isNewList && !isListValue && !isNull) {
              error(st->line, "list não possui inicializador (começa vazio)");
            }
          }
          if (pol == StoragePolicy::Arena || pol == StoragePolicy::Pool ||
              pol == StoragePolicy::Shared) {
            error(st->line, "list exige política de memória 'stack' ou 'heap'");
          }
        }
        if (t.kind == Type::Kind::Map) {
          if (!st->init && currentFunction_ && currentFunction_->isNoGc) {
            error(st->line, "alocação implícita de 'map' no heap gerenciado não permitida em função [[no_gc]]");
          }
          if (st->init) {
            bool isNewMap = st->init->kind == ExprKind::New &&
                static_cast<NewExpr*>(st->init.get())->isMap;
            bool isMapValue = st->init->exprType.kind == Type::Kind::Map;
            bool isNull = st->init->kind == ExprKind::NullLit;
            if (!isNewMap && !isMapValue && !isNull) {
              error(st->line, "map não possui inicializador (use sem inicializador ou 'new map<K, V>()')");
            }
          }
          if (pol == StoragePolicy::Arena || pol == StoragePolicy::Pool ||
              pol == StoragePolicy::Shared || pol == StoragePolicy::ThreadLocal) {
            error(st->line, "map exige política 'stack' ou 'heap' (v0.41)");
          }
        }
        if (t.kind == Type::Kind::Set) {
          if (!st->init && currentFunction_ && currentFunction_->isNoGc) {
            error(st->line, "alocação implícita de 'set' no heap gerenciado não permitida em função [[no_gc]]");
          }
          if (st->init) {
            bool isNewSet = st->init->kind == ExprKind::New &&
                static_cast<NewExpr*>(st->init.get())->isSet;
            bool isSetValue = st->init->exprType.kind == Type::Kind::Set;
            bool isNull = st->init->kind == ExprKind::NullLit;
            if (!isNewSet && !isSetValue && !isNull) {
              error(st->line, "set não possui inicializador (use sem inicializador ou 'new set<T>()')");
            }
          }
          if (pol == StoragePolicy::Arena || pol == StoragePolicy::Pool ||
              pol == StoragePolicy::Shared || pol == StoragePolicy::ThreadLocal) {
            error(st->line, "set exige política 'stack' ou 'heap'");
          }
        }
        if (isPrimitiveSyncType(t.kind)) {
          if (st->init)
            error(st->line, "primitiva de sincronização usa o construtor '(N)', "
                            "não o operador '='");
          if (t.kind == Type::Kind::Mutex || t.kind == Type::Kind::Event) {
            if (st->primitiveInit >= 0)
              error(st->line, "'" + st->name + "' não aceita argumento (use sem "
                              "argumento: somente semaphore e barrier recebem N)");
          } else if (t.kind == Type::Kind::Semaphore) {
            if (st->primitiveInit < 0)
              error(st->line, "semaphore exige contador inicial N >= 0: semaphore " +
                                  st->name + "(N)");
          } else if (t.kind == Type::Kind::Barrier && st->primitiveInit < 1) {
            error(st->line, "barrier exige o número de participantes: barrier " +
                                st->name + "(N) com N >= 1");
          }
        }
        if (!lambdaPredeclared)
          declareVar(st->name, t, pol, st->isConst, st->line, SymbolKind::LocalVar, st->atomic, st->isVolatile, st->memoryOrder);
        // v2 EDGE-005: definite assignment para variáveis locais escalares sem inicializador
        if (!st->init && !st->isConst && !st->atomic && !t.isVector() &&
            (t.kind == Type::Kind::Int || t.kind == Type::Kind::UInt ||
             t.kind == Type::Kind::Float || t.kind == Type::Kind::Bool ||
             t.kind == Type::Kind::Char)) {
          uninitLocals_.insert({scopes_.size() - 1, st->name});
        }
        validateAtomicDecl(st->line, t, st->atomic);
        // Valor compile-time de constantes locais (LANG-V2-003): dobra via CTFE
        // quando constante e registra para match/comptime/static_assert.
        if (st->isConst && st->init) {
          CtEnv ctEnv(1);
          collectConstCtEnv(ctEnv[0]);
          CtState ctSt;
          auto cv = evalCtExprV(st->init.get(), ctEnv, nullptr, 0, ctSt);
          if (ctSt.fuelExceeded) {
            error(st->line, "avaliação compile-time da constante '" + st->name +
                            "' excedeu o limite de passos (possível loop infinito)");
          }
          if (cv) {
            CtVal coerced = coerceCtVal(*cv, t);
            topScope().constCtVals[st->name] = coerced;
            if (coerced.kind == CtVal::Kind::Int || coerced.kind == CtVal::Kind::Bool) {
              topScope().constVals[st->name] = coerced.i;
            } else if (coerced.kind == CtVal::Kind::UInt) {
              topScope().constVals[st->name] = (long long)coerced.u;
            } else if (coerced.kind == CtVal::Kind::Str) {
              topScope().constStrVals[st->name] = coerced.s;
            }
            if (t.isNumeric() || t.kind == Type::Kind::Bool ||
                t.kind == Type::Kind::Char || t.kind == Type::Kind::String) {
              if (auto folded = ctValToExpr(coerced, t, st->init->line))
                st->init = std::move(folded);
            }
          }
        }
      }
      break;
    }
    case StmtKind::Destructure: {
      // M10.1b: `var (a, b) = tup;` — cada nome vira um local do tipo do
      // elemento correspondente
      auto st = static_cast<StmtDestructure*>(s);
      Type tt = checkExpr(st->init.get());
      if (tt.kind != Type::Kind::Tuple) {
        error(st->line, "destructuring exige uma tupla (encontrado outro tipo)");
        break;
      }
      if (tt.tupleElems.size() != st->names.size()) {
        error(st->line, "destructuring com " + std::to_string(st->names.size()) +
                            " nomes para uma tupla de " +
                            std::to_string(tt.tupleElems.size()) + " elementos");
        break;
      }
      st->tupleType = tt; // canônico para o lowering/codegen
      for (size_t i = 0; i < st->names.size(); i++) {
        declareVar(st->names[i], tt.tupleElems[i], StoragePolicy::Stack,
                   false, st->line, SymbolKind::LocalVar, false);
        outAssigned_.insert(st->names[i]);
      }
      break;
    }
    case StmtKind::Switch: {
      auto st = static_cast<SwitchStmt*>(s);
      Type stType = checkExpr(st->subject.get());
      // v2 (D1): enum simples pode ser sujeito de switch. Os `case` continuam
      // literais inteiros (tags) — para nomes de variante e exaustividade use
      // `match`. Enum com dados não cabe num case (o payload não é comparável).
      if (stType.kind == Type::Kind::Enum && isRichEnum(stType.name))
        error(st->line, "switch não aceita enum com dados; use match");
      else if (!stType.isInteger() && stType.kind != Type::Kind::Enum)
        error(st->line, "switch exige valor inteiro ou enum simples");
      // v2: `case Dia.SEG:` resolve o nome da variante para a tag. Só vale o
      // mesmo enum do sujeito; enum rico já foi rejeitado acima, então toda
      // variante alcançável aqui é sem payload.
      for (auto& c : st->cases) {
        if (c.label.empty()) continue;
        size_t dot = c.label.find_last_of('.');
        std::string enumPart = c.label.substr(0, dot);
        Type labelType = resolveType(Type::makeEnum(enumPart), c.line);
        if (labelType.kind != Type::Kind::Enum)
          error(c.line, "case '" + c.label + "' não é uma variante de enum");
        if (stType.kind != Type::Kind::Enum)
          error(c.line, "case '" + c.label + "' é um enum, mas o switch é sobre um inteiro");
        if (labelType.name != stType.name)
          error(c.line, "case '" + c.label + "' é do enum '" + labelType.name +
                            "', mas o switch é sobre '" + stType.name + "'");
        int idx = findEnumEntry(enums_.at(labelType.name), c.label);
        if (idx < 0)
          error(c.line, "variante '" + c.label + "' não existe em '" + labelType.name + "'");
        c.value = enums_.at(labelType.name)->entries[(size_t)idx].value;
      }
      // v2: labels duplicados são erro — `case 0:` e `case Dia.SEG:` (SEG == 0)
      // chegam ao mesmo valor, e duas variantes alias também colidem.
      std::map<long long, std::string> seenLabels;
      for (auto& c : st->cases) {
        std::string shown = c.label.empty() ? std::to_string(c.value) : c.label;
        auto it = seenLabels.find(c.value);
        if (it != seenLabels.end())
          error(c.line, "case duplicado: '" + shown + "' e '" + it->second +
                            "' valem " + std::to_string(c.value));
        seenLabels[c.value] = shown;
      }
      // atribuição definida: qualquer case pode ser executado (ou nenhum) →
      // depois do switch vale a interseção de todos os caminhos com o anterior
      std::set<std::string> before = outAssigned_;
      std::set<std::string> after = before;
      auto uninitBefore = uninitLocals_;
      std::set<std::pair<size_t, std::string>> uninitAfter;
      bool anyNonTermCase = false;
      switchDepth_++;
      for (auto& c : st->cases) {
        outAssigned_ = before;
        uninitLocals_ = uninitBefore;
        pushScope();
        for (auto& bodyStmt : c.body) checkStatement(bodyStmt.get(), returnType);
        popScope();
        after = outIntersect(after, outAssigned_);
        if (!stmtListAlwaysReturns(c.body)) {
          uninitAfter.insert(uninitLocals_.begin(), uninitLocals_.end());
          anyNonTermCase = true;
        }
      }
      outAssigned_ = before;
      uninitLocals_ = uninitBefore;
      pushScope();
      for (auto& bodyStmt : st->defaultBody) checkStatement(bodyStmt.get(), returnType);
      popScope();
      switchDepth_--;
      outAssigned_ = outIntersect(after, outAssigned_);
      if (st->defaultBody.empty()) {
        uninitAfter.insert(uninitBefore.begin(), uninitBefore.end());
        uninitLocals_ = uninitAfter;
      } else {
        if (!stmtListAlwaysReturns(st->defaultBody)) {
          uninitAfter.insert(uninitLocals_.begin(), uninitLocals_.end());
          anyNonTermCase = true;
        }
        uninitLocals_ = anyNonTermCase ? uninitAfter : uninitBefore;
      }
      break;
    }
    case StmtKind::Foreach: {
      auto st = static_cast<ForeachStmt*>(s);
      Type ct = checkExpr(st->collection.get());
      if (ct.kind != Type::Kind::Array && ct.kind != Type::Kind::List &&
          ct.kind != Type::Kind::Span && ct.kind != Type::Kind::Set) {
        error(st->line, "foreach exige um array, list, span ou set");
      }
      if (st->parallel && ct.kind == Type::Kind::Set) {
        error(st->line, "'parallel foreach' não é suportado diretamente sobre 'set'");
      }
      if (st->parallel) {
        // `parallel foreach` (v0.22.5): o sujeito é compartilhado pelo
        // ponteiro — array GLOBAL (memória .data visível) ou list LOCAL
        // (objeto heap; o ponteiro é compartilhado pelas tarefas, como o
        // channel). Arrays locais são blob inline na stack → não visíveis.
        if (st->collection->kind != ExprKind::Ident)
          error(st->line, "'parallel foreach' no M2: o sujeito deve ser um "
                          "identificador (array global ou list local)");
        auto id = static_cast<IdentExpr*>(st->collection.get());
        SymbolInfo si;
        Type t;
        StoragePolicy pol;
        bool isC;
        size_t foundScope = 0;
        if (!lookup(id->name, si, t, &pol, &isC, &foundScope))
          error(st->line, "coleção do 'parallel foreach' não encontrada");
        st->collectionName = id->name;
        if (ct.kind == Type::Kind::Array) {
          if (si.kind != SymbolKind::GlobalVar)
            error(st->line, "'parallel foreach' no M2: arrays locais não são "
                            "visíveis às tarefas; use um array global");
          st->subjectIsGlobal = true;
        } else {
          if (si.kind != SymbolKind::LocalVar && si.kind != SymbolKind::Param)
            error(st->line, "'parallel foreach' no M2: o list deve ser local "
                            "(objeto heap) para o ponteiro ser compartilhado");
        }
        // `parallel foreach` aninhado (v0.22.7) é permitido dentro de tarefas
      }
      // atribuição definida para 'out': foreach pode iterar 0 vezes → depois
      // vale o estado anterior; o corpo é analisado a partir dele
      std::set<std::string> feBefore = outAssigned_;
      auto uninitFeBefore = uninitLocals_;
      if (st->parallel) {
        // corpo: mesmos vetos de spawn/parallel (return/break/continue/try/
        // spawn aninhado) e SEM captura: nenhum local do escopo externo é
        // visível (o corpo roda em outras threads; só globais/shared).
        inSpawnDepth_++;
        spawnFrames_.push_back({scopes_.size(), nullptr, true});
        inParallelForeach_ = true;
      }
      pushScope();
      if (st->isVar) {
        st->itemType = *ct.elem;
      } else {
        st->itemType = resolveType(st->itemType, st->line);
        if (!isAssignable(st->itemType, *ct.elem)) {
          error(st->line, "tipo do item do foreach incompatível com a coleção");
        }
      }
      declareVar(st->itemName, st->itemType, StoragePolicy::Stack, false, st->line);
      pushScope();
      loopDepth_++;
      checkStatement(st->body.get(), returnType);
      loopDepth_--;
      popScope();
      popScope();
      if (st->parallel) {
        inParallelForeach_ = false;
        spawnFrames_.pop_back();
        inSpawnDepth_--;
      }
      outAssigned_ = feBefore;
      uninitLocals_ = uninitFeBefore;
      break;
    }
    case StmtKind::Defer: {
      auto st = static_cast<DeferStmt*>(s);
      inDeferDepth_++;
      if (st->body) checkStatement(st->body.get(), returnType);
      inDeferDepth_--;
      break;
    }
    case StmtKind::Scratch: {
      auto st = static_cast<ScratchBlockStmt*>(s);
      int prevScratchScope = scratchScopeDepth_;
      scratchDepth_++;
      scratchScopeDepth_ = (int)scopes_.size() + 1;
      if (st->block) checkBlock(st->block.get(), returnType);
      scratchDepth_--;
      scratchScopeDepth_ = prevScratchScope;
      break;
    }
  }
}

// ---------------------------------------------------------------------------
// Expressões
// ---------------------------------------------------------------------------
Type Semantic::checkExpr(Expr* e, const Type& expected) {
  switch (e->kind) {
    case ExprKind::IntLit: {
      auto ex = static_cast<IntLitExpr*>(e);
      // literal inteiro: bits = 0 significa "constante inteira não-tipada"
      // v2 EDGE-004: carrega o valor exato para validar faixa no tipo alvo e
      // restringir conversão implícita para ptr apenas ao literal 0.
      Type lt = Type::makeInt(0);
      lt.hasConstIntVal = true;
      lt.constIntVal = ex->value;
      ex->exprType = lt;
      return ex->exprType;
    }
    case ExprKind::FloatLit: {
      auto ex = static_cast<FloatLitExpr*>(e);
      // literal float: bits = 0 = "cabe em qualquer largura de float", ou bits explícitos se tem sufixo f/d
      ex->exprType = Type::makeFloat(ex->explicitBits);
      return ex->exprType;
    }
    case ExprKind::StringLit: {
      auto ex = static_cast<StringLitExpr*>(e);
      if (ex->isCString) {
        ex->exprType = Type::makePtr();
      } else if (ex->isByteString) {
        ex->exprType = Type::makeSpan(Type::makeU8());
      } else {
        ex->exprType = Type::makeString();
      }
      return ex->exprType;
    }
    case ExprKind::CharLit: {
      auto ex = static_cast<CharLitExpr*>(e);
      ex->exprType = Type::makeChar();
      return ex->exprType;
    }
    case ExprKind::BoolLit: {
      auto ex = static_cast<BoolLitExpr*>(e);
      ex->exprType = Type::makeBool();
      return ex->exprType;
    }
    case ExprKind::NullLit: {
      auto ex = static_cast<NullLitExpr*>(e);
      ex->exprType = Type::makeVoid();
      return ex->exprType;
    }
    case ExprKind::PtrAsOffset: {
      auto ex = static_cast<PtrAsOffsetExpr*>(e);
      Type bt = checkExpr(ex->base.get());
      if (bt.kind != Type::Kind::Ptr) {
        error(e->line, "operando de '.as<T>()' deve ser do tipo 'ptr' (encontrado: " + typeName(bt) + ")");
      }
      Type ot = checkExpr(ex->offset.get());
      if (!ot.isInteger()) {
        error(e->line, "offset de '.as<T>()' deve ser inteiro (encontrado: " + typeName(ot) + ")");
      }
      Type tt = resolveType(ex->targetType, e->line);
      bool isSt = false;
      if (tt.kind == Type::Kind::Class) {
        auto it = classes_.find(tt.name);
        if (it != classes_.end() && it->second.decl->isStruct) isSt = true;
      }
      bool validTarget = tt.isNumeric() || tt.kind == Type::Kind::Bool ||
                         tt.kind == Type::Kind::Char || tt.kind == Type::Kind::Ptr ||
                         tt.isVector() || isSt;
      if (!validTarget) {
        error(e->line, "tipo alvo de '.as<T>()' deve ser primitivo, vetor SIMD, ponteiro ou struct C (encontrado: " + typeName(tt) + ")");
      }
      ex->targetType = tt;
      ex->exprType = tt;
      return ex->exprType;
    }
    case ExprKind::Comptime: {
      auto ex = static_cast<ComptimeExpr*>(e);
      Type t = checkExpr(ex->expr.get(), expected);
      CtEnv ctEnv(1);
      collectConstCtEnv(ctEnv[0]);
      CtState ctSt;
      auto val = evalCtExprV(ex->expr.get(), ctEnv, nullptr, 0, ctSt);
      if (!val) {
        std::string reason = ctSt.errorMsg.empty()
            ? "deve ser constante ou determinística"
            : ctSt.errorMsg;
        error(e->line, "expressão 'comptime' não pôde ser avaliada em tempo de compilação (" + reason + ")");
      }
      CtVal coerced = coerceCtVal(*val, t);
      ex->isEvaluated = true;
      ex->exprType = t;
      if (coerced.kind == CtVal::Kind::Array || coerced.kind == CtVal::Kind::Struct) {
        if (auto folded = ctValToExpr(coerced, t, ex->expr->line))
          ex->expr = std::move(folded);
      } else if (coerced.kind == CtVal::Kind::Float) {
        ex->floatVal = coerced.d;
      } else if (coerced.kind == CtVal::Kind::Str) {
        ex->strVal = coerced.s;
      } else if (coerced.kind == CtVal::Kind::Bool) {
        ex->boolVal = (coerced.i != 0);
        ex->intVal = coerced.i;
      } else if (coerced.kind == CtVal::Kind::UInt) {
        ex->intVal = (long long)coerced.u;
        ex->boolVal = (coerced.u != 0);
      } else {
        ex->intVal = coerced.i;
        ex->boolVal = (coerced.i != 0);
      }
      return ex->exprType;
    }
    case ExprKind::TupleLit: {
      // M10.1b: `(e1, e2, ...)` — o tipo é a tupla dos tipos dos elementos
      auto ex = static_cast<TupleLitExpr*>(e);
      std::vector<Type> elems;
      for (auto& el : ex->elements) elems.push_back(checkExpr(el.get(), expected));
      Type tt = resolveType(Type::makeTuple(elems), e->line);
      // normaliza literais int/float (bits=0) para os bits do próprio literal
      for (size_t i = 0; i < ex->elements.size(); i++)
        ex->elements[i]->exprType = elems[i];
      ex->exprType = tt;
      return ex->exprType;
    }
    case ExprKind::Spawn: {
      if (currentFunction_ && currentFunction_->isNoGc) {
        error(e->line, "spawn (alocação e concorrência gerenciada) não permitido em função [[no_gc]]");
      }
      // `task<T> t = spawn { ... }` — payload inferido do `return` do corpo
      auto ex = static_cast<SpawnExpr*>(e);
      inSpawnDepth_++;
      spawnFrames_.push_back({scopes_.size(), &ex->captures, false});
      Type payload;
      Type* prevPayload = spawnPayload_;
      bool prevSet = spawnPayloadSet_;
      spawnPayload_ = &payload;
      spawnPayloadSet_ = false;
      inSpawnExpr_++;
      // atribuição definida: o snapshot das capturas é tirado no site do spawn
      // → o corpo lê o estado atual; escritas dentro são locais à tarefa
      std::set<std::string> spawnBefore = outAssigned_;
      pushScope();
      checkBlock(ex->body.get(), Type::makeVoid());
      popScope();
      outAssigned_ = spawnBefore;
      inSpawnExpr_--;
      bool hasPayload = spawnPayloadSet_;
      spawnFrames_.pop_back();
      inSpawnDepth_--;
      spawnPayload_ = prevPayload;
      spawnPayloadSet_ = prevSet;
      if (!hasPayload)
        error(e->line, "'spawn' como expressão precisa de um 'return <valor>;' "
                       "no corpo (use 'spawn' de instrução para tarefa sem payload)");
      ex->exprType = Type::makeTask(payload);
      return ex->exprType;
    }
    case ExprKind::Lambda: {
      return checkLambda(static_cast<LambdaExpr*>(e), expected);
    }
    case ExprKind::Await: {
      // `await E` (spec §10): espera a conclusão de E e devolve o payload.
      // Vale em qualquer função (espera bloqueante simples); o modificador
      // `async` é o que roda o corpo numa thread. E pode ser:
      //   - task<T> (tarefa): espera e devolve o payload;
      //   - ch.Receive() (v0.24.0): o Receive já bloqueia até haver valor —
      //     `await` é açúcar sobre o próprio Receive.
      auto ex = static_cast<AwaitExpr*>(e);
      Type t = checkExpr(ex->operand.get());
      bool isReceive = t.kind != Type::Kind::Task &&
                       ex->operand->kind == ExprKind::Call &&
                       static_cast<CallExpr*>(ex->operand.get())->isChannelReceive;
      if (t.kind != Type::Kind::Task && !isReceive)
        error(e->line, "'await' espera uma expressão do tipo 'task<T>' (ou ch.Receive())");
      ex->exprType = isReceive ? t : (t.elem ? *t.elem : Type::makeVoid());
      return ex->exprType;
    }
    case ExprKind::This: {
      auto ex = static_cast<ThisExpr*>(e);
      if (inSpawnDepth_ > 0)
        error(e->line, "'spawn' não captura 'this' no M2");
      if (currentFunction_ && currentFunction_->isEnumMethod && !currentFunction_->isStatic) {
        ex->exprType = Type::makeEnum(currentFunction_->ownerEnum);
        return ex->exprType;
      }
      if (!currentFunction_ || !currentFunction_->isMethod || currentFunction_->isStatic) {
        error(e->line, "'this' usado fora de método de instância");
      }
      // v0.95: lambda em método captura `this` (ponteiro da instância)
      if (inLambdaDepth_ > 0 && lambdaCaptureSink_) {
        bool dup = false;
        for (auto& c : *lambdaCaptureSink_) {
          if (c.first == "this") { dup = true; break; }
        }
        if (!dup)
          lambdaCaptureSink_->emplace_back("this",
                                           Type::makeClass(currentFunction_->ownerClass));
      }
      ex->exprType = Type::makeClass(currentFunction_->ownerClass);
      return ex->exprType;
    }
    case ExprKind::Ident: {
      auto ex = static_cast<IdentExpr*>(e);
      SymbolInfo si;
      Type t;
      StoragePolicy pol;
      bool isC;
      size_t foundScope = 0;
      if (lookup(ex->name, si, t, &pol, &isC, &foundScope)) {
        // v0.95: lambda captura locais/parâmetros externos POR VALOR
        // (cópia no env no ponto de criação). Sem restrições de thread do
        // spawn (chamada síncrona); arrays locais são rejeitados (o env tem
        // slots de 8 bytes — use heap/global para sequências).
        if (inLambdaDepth_ > 0 && foundScope < lambdaBaseScope_ &&
            (si.kind == SymbolKind::LocalVar || si.kind == SymbolKind::Param)) {
          if (t.kind == Type::Kind::Array)
            error(e->line, "lambda não captura array local '" + ex->name +
                               "' (env de 8 bytes/slot); use 'heap' ou global");
          auto sit = scopedOrigins_.find(ex->name);
          if (sit != scopedOrigins_.end() && sit->second.origin != EscapeOrigin::None) {
            reportEscapeError(e->line, sit->second, "captura em lambda");
          }
          if (lambdaCaptureSink_) {
            bool dup = false;
            for (auto& c : *lambdaCaptureSink_) {
              if (c.first == ex->name) { dup = true; break; }
            }
            if (!dup) lambdaCaptureSink_->emplace_back(ex->name, t);
          }
        }
        if (!spawnFrames_.empty() &&
            (si.kind == SymbolKind::LocalVar || si.kind == SymbolKind::Param)) {
          bool checkedSafety = false;
          for (auto fit = spawnFrames_.rbegin(); fit != spawnFrames_.rend(); ++fit) {
            if (foundScope >= fit->baseScope) break;
            if (fit->sink) {
              if (!checkedSafety) {
                checkedSafety = true;
                // M11.2 Safety (spec §3): FRAME ESCAPE — arena/pool têm vida útil
                // do frame da função (liberados no epílogo)
                if (pol == StoragePolicy::Arena || pol == StoragePolicy::Pool) {
                  error(e->line, "FRAME ESCAPE: '" + ex->name + "' tem política '" +
                                     storagePolicyName(pol) + "' (vida útil do " +
                                     "frame da função) e não pode ser capturada " +
                                     "por 'spawn'/'parallel' — a task pode rodar " +
                                     "depois do retorno; use 'heap'/'shared'");
                }
                auto sit = scopedOrigins_.find(ex->name);
                if (sit != scopedOrigins_.end() && sit->second.origin != EscapeOrigin::None) {
                  reportEscapeError(e->line, sit->second, "captura em spawn/parallel");
                }
                // M11.4 Safety (spec §3): arrays locais são blocos NO FRAME
                if (t.kind == Type::Kind::Array)
                  error(e->line, "FRAME ESCAPE: '" + ex->name +
                                     "' é um array local (alocado no frame da " +
                                     "função) e não pode ser capturado por " +
                                     "'spawn'/'parallel'; use uma global 'shared'");
                // M11.4 Safety (spec §3/§10): SENDABLE
                if ((t.kind == Type::Kind::Class || t.kind == Type::Kind::List ||
                     t.kind == Type::Kind::Map || t.kind == Type::Kind::Set) &&
                    pol != StoragePolicy::Shared && !isSendableType(t)) {
                  std::string tyName =
                      t.kind == Type::Kind::Class ? t.name : typeKey(t);
                  error(e->line, "NOT SENDABLE: '" + ex->name + "' (" + tyName +
                                     ") é capturado por 'spawn' mas não pode " +
                                     "atravessar threads com segurança — derive " +
                                     "'Sendable' na classe ou declare-a como " +
                                     "'shared'");
                }
              }
              // captura por valor (transitivamente em cada task envolvente!)
              bool dup = false;
              for (auto& c : *fit->sink) {
                if (c.first == ex->name) { dup = true; break; }
              }
              if (!dup) fit->sink->emplace_back(ex->name, t);
            } else {
              if (fit->isParallelForeach || inParallelForeach_)
                error(e->line, "'parallel foreach' no M2 não acessa variáveis "
                               "locais do escopo externo; use globais (ou "
                               "'threadlocal'/'atomic')");
              error(e->line, "'spawn' não captura variáveis locais no M2; "
                             "use uma variável 'global' (ou 'shared')");
              break;
            }
          }
        }
        // atribuição definida para 'out' (SPEC §5.2): ler antes de atribuir em
        // todos os caminhos é erro; `=` puro e argumento `out` não leem (nome
        // em outWriteName_ durante o checkExpr correspondente)
        if (isOutParam(si) && si.name != outWriteName_) outReadCheck(e->line, si.name);
        // v2 EDGE-005: definite assignment para locais escalares sem inicializador
        if (!uninitWriteSuppress_ && si.kind == SymbolKind::LocalVar &&
            uninitLocals_.count({foundScope, si.name})) {
          error(e->line, "leitura da variável local '" + si.name +
                             "' antes de atribuição definida");
        }
        // M10.4 Safety (spec §3): USE AFTER MOVE — referência cuja posse foi
        // transferida por atribuição não pode mais ser lida
        if (!inAssignLhs_ && si.kind == SymbolKind::LocalVar &&
            movedVars_.count(ex->name))
          error(e->line, "USE AFTER MOVE: '" + ex->name +
                             "' teve sua posse transferida e não pode mais ser "
                             "usada");
        ex->symbol = si;
        ex->exprType = t;
        return t;
      }
      // módulo (nome declarado ou alias)? permite 'Mod.membro'
      std::string mk = moduleKey(ex->name);
      if (!mk.empty()) {
        ex->exprType = Type::makeModule(mk);
        return ex->exprType;
      }
      // prefixo de namespace: algo da forma 'A.B' começa com 'A.'
      if (isModulePrefix(ex->name)) {
        ex->exprType = Type::makeModule(ex->name);
        return ex->exprType;
      }
      // alias de tipo (`using X = Tipo;`): 'X.RUNNING', 'X.ALGO', etc.
      auto ait = typeAliases_.find(ex->name);
      if (ait != typeAliases_.end()) {
        ex->exprType = resolveType(ait->second, ex->line);
        return ex->exprType;
      }
// campo do método sem qualificação (spec §19: `return vida;` em método
      // de instância → `this.vida`; herança incluída)
      if (currentFunction_ && currentFunction_->isMethod && !currentFunction_->isStatic) {
        if (inSpawnDepth_ > 0)
          error(e->line, "'spawn' não captura 'this' no M2; use uma variável global");
        auto it = classes_.find(currentFunction_->ownerClass);
        if (it != classes_.end()) {
          ClassInfo* cix = &it->second;
          while (true) {
            auto fit = cix->fields.find(ex->name);
            if (fit != cix->fields.end()) {
              // v0.46: visibilidade private/protected (campo herdado
              // privado continua inacessível na derivada)
              Access bacc = Access::Public;
              auto bait = cix->fieldAccess.find(ex->name);
              if (bait != cix->fieldAccess.end()) bacc = bait->second;
              if (!canAccessMember(*cix, bacc))
                error(e->line, "campo '" + ex->name + "' não é acessível aqui (" +
                                   (bacc == Access::Private ? "privado" : "protegido") +
                                   ")");
              SymbolInfo fs;
              fs.kind = SymbolKind::Field;
              fs.name = ex->name;
              fs.ownerClass = cix->decl;
              fs.slotIndex = fit->second.second; // offset no objeto
              fs.atomic = cix->fieldAtomic.count(ex->name)
                              ? cix->fieldAtomic[ex->name] : false;
              fs.memoryOrder = cix->fieldMemoryOrder.count(ex->name)
                              ? cix->fieldMemoryOrder[ex->name] : MemoryOrder::SeqCst;
              ex->symbol = fs;
              ex->exprType = fit->second.first;
              return ex->exprType;
            }
            if (cix->base.empty()) break;
            auto bit = classes_.find(cix->base);
            if (bit == classes_.end()) break;
            cix = &bit->second;
          }
          // propriedade sem qualificação (spec §19): usa o getter/setter
          PropInfo* pr = findProperty(it->second, ex->name);
          if (pr) {
            ex->isProperty = true;
            ex->propType = pr->type;
            ex->propGet = pr->getter;
            ex->propSet = pr->setter;
            if (!pr->getter && !inAssignLhs_)
              error(e->line, "propriedade '" + ex->name +
                                 "' não possui 'get' (somente escrita)");
            ex->exprType = pr->type;
            return ex->exprType;
          }
        }
      }
      // variável de OUTRA parte do `parallel` (v0.22.8): cada parte é uma
      // tarefa com escopo próprio — a pilha registra nome → parte por nível
      if (!parallelPartStack_.empty()) {
        for (size_t lvl = parallelSiblings_.size(); lvl-- > 0;) {
          auto sit = parallelSiblings_[lvl].find(ex->name);
          if (sit != parallelSiblings_[lvl].end() &&
              sit->second != (int)parallelPartStack_[lvl])
            error(e->line, "variável '" + ex->name + "' pertence a OUTRA parte do "
                           "`parallel` (cada parte tem escopo próprio de tarefa; "
                           "declare-a num bloco { } ou use uma variável global)");
        }
      }
      error(e->line, "símbolo desconhecido '" + ex->name + "'");
    }
    case ExprKind::Index: {
      auto ex = static_cast<IndexExpr*>(e);
      Type ot = checkExpr(ex->object.get());
      if (ex->isRange) {
        Type elemT;
        if (ot.kind == Type::Kind::List) {
          if ((isStructType(*ot.elem) && !isContiguousStruct(*ot.elem)) ||
              listElemSizeOf(*ot.elem) != spanElemStrideOf(*ot.elem)) {
            error(e->line, "fatiamento (slice range) não suportado em list<struct> não-POD (elementos são boxed); use struct POD plano ou copie para array");
          }
          elemT = *ot.elem;
        } else if (ot.kind == Type::Kind::Array || ot.kind == Type::Kind::Span) {
          elemT = *ot.elem;
        } else if (ot.kind == Type::Kind::String) {
          elemT = Type::makeChar();
        } else if (ot.kind == Type::Kind::Ptr) {
          elemT = ot.elem ? *ot.elem : Type::makeUInt(8);
        } else {
          error(e->line, "fatiamento (slice range) exige array, list, span, string ou ponteiro (encontrado: " + typeName(ot) + ")");
        }

        Type st = checkExpr(ex->index.get());
        if (!st.isInteger()) {
          error(e->line, "início do slice range deve ser inteiro (encontrado: " + typeName(st) + ")");
        }

        if (ex->rangeEnd) {
          Type et = checkExpr(ex->rangeEnd.get());
          if (!et.isInteger()) {
            error(e->line, "fim do slice range deve ser inteiro (encontrado: " + typeName(et) + ")");
          }
        } else if (ot.kind == Type::Kind::Ptr) {
          error(e->line, "fatiamento de ponteiro bruto 'ptr' exige fim explícito (ex: p[start..end])");
        }

        // Validação estática de limites (compile-time bounds check)
        if (ex->index->kind == ExprKind::IntLit) {
          long long sVal = static_cast<IntLitExpr*>(ex->index.get())->value;
          if (sVal < 0) {
            error(e->line, "início do slice range não pode ser negativo (encontrado: " + std::to_string(sVal) + ")");
          }
          if (ot.kind == Type::Kind::Array && ot.arraySize > 0 && sVal > ot.arraySize) {
            error(e->line, "início do slice range fora dos limites do array (tamanho: " + std::to_string(ot.arraySize) + ", início: " + std::to_string(sVal) + ")");
          }
          if (ex->rangeEnd && ex->rangeEnd->kind == ExprKind::IntLit) {
            long long eVal = static_cast<IntLitExpr*>(ex->rangeEnd.get())->value;
            if (eVal < sVal) {
              error(e->line, "fim do slice range não pode ser menor que o início (início: " + std::to_string(sVal) + ", fim: " + std::to_string(eVal) + ")");
            }
          }
        }
        if (ex->rangeEnd && ex->rangeEnd->kind == ExprKind::IntLit) {
          long long eVal = static_cast<IntLitExpr*>(ex->rangeEnd.get())->value;
          if (eVal < 0) {
            error(e->line, "fim do slice range não pode ser negativo (encontrado: " + std::to_string(eVal) + ")");
          }
          if (ot.kind == Type::Kind::Array && ot.arraySize > 0 && eVal > ot.arraySize) {
            error(e->line, "fim do slice range fora dos limites do array (tamanho: " + std::to_string(ot.arraySize) + ", fim: " + std::to_string(eVal) + ")");
          }
        }

        ex->exprType = Type::makeSpan(elemT);
        return ex->exprType;
      }
      if (ot.kind == Type::Kind::String) {
        // M: indexação de string `s[i]` — retorna um char (bug 1.8)
        Type it = checkExpr(ex->index.get());
        if (!it.isInteger()) error(e->line, "índice de string deve ser inteiro");
        ex->exprType = Type::makeChar();
        return ex->exprType;
      }
      if (ot.kind == Type::Kind::Tensor) {
        Type it = checkExpr(ex->index.get());
        if (!it.isInteger()) error(e->line, "indice de tensor deve ser inteiro");
        if (ot.tensorDims.size() <= 1) {
          ex->exprType = *ot.elem;
        } else {
          std::vector<int> subDims(ot.tensorDims.begin() + 1, ot.tensorDims.end());
          ex->exprType = Type::makeTensor(*ot.elem, subDims);
        }
        return ex->exprType;
      }
      if (ot.kind == Type::Kind::Class && isStructType(ot)) {
        Type it = checkExpr(ex->index.get());
        if (inAssignLhs_) {
          // Escrita em `s[i] = v`: resolvida em checkAssign via `__op_idx_set`
          FunctionDecl* getter = findStructOp(ot.name, "__op_idx_get", {it}, e->line);
          ex->opGetMethod = getter;
          ex->exprType = getter ? resolveType(getter->returnType, e->line) : Type::makeVoid();
          return ex->exprType;
        }
        FunctionDecl* getter = findStructOp(ot.name, "__op_idx_get", {it}, e->line);
        if (!getter) {
          error(e->line, "struct '" + ot.name + "' não declara 'operator []' compatível com índice de tipo '" +
                             typeName(it) + "'");
        }
        if (currentFunction_ && currentFunction_->isNoGc && !getter->isNoGc) {
          error(e->line, "chamada a 'operator []' sem [[no_gc]] não permitida em função [[no_gc]]");
        }
        ex->opGetMethod = getter;
        ex->exprType = resolveType(getter->returnType, e->line);
        return ex->exprType;
      }
      if (ot.kind != Type::Kind::Array && ot.kind != Type::Kind::List && ot.kind != Type::Kind::Span) {
        error(e->line, "indexação exige um array, list ou span");
      }
      Type it = checkExpr(ex->index.get());
      if (!it.isInteger()) error(e->line, "índice de array/list/span deve ser inteiro");
      ex->exprType = *ot.elem;
      return ex->exprType;
    }
    case ExprKind::ArrayLit: {
      auto ex = static_cast<ArrayLitExpr*>(e);
      if (ex->elements.empty()) {
        if (expected.kind == Type::Kind::List) {
          ex->exprType = expected;
          return ex->exprType;
        }
        error(e->line, "array literal vazio exige tipo explícito (ex.: int[0])");
      }
      Type elemExpected;
      if (expected.kind == Type::Kind::List && expected.elem) {
        elemExpected = *expected.elem;
      } else if (expected.kind == Type::Kind::Array && expected.elem) {
        elemExpected = *expected.elem;
      }
      Type et = checkExpr(ex->elements[0].get(), elemExpected);
      for (size_t i = 1; i < ex->elements.size(); i++) {
        Type t2 = checkExpr(ex->elements[i].get(), elemExpected);
        if (!isAssignable(et, t2) && !isAssignable(t2, et)) {
          error(ex->elements[i]->line, "elementos do literal com tipos incompatíveis");
        }
      }
      if (expected.kind == Type::Kind::List) {
        ex->exprType = expected;
      } else {
        ex->exprType = Type::makeArray(et, (int)ex->elements.size());
      }
      return ex->exprType;
    }
    case ExprKind::Member: {
      auto ex = static_cast<MemberExpr*>(e);
      if (ex->isEnumConst) return ex->exprType;
      // `Task.IsCancelled` (v0.23.0): pseudomembro da runtime — sinal de
      // cancelamento cooperativo da tarefa corrente. O Ident "Task" não é um
      // valor do programa; tratado antes de qualquer resolução de objeto.
      if (ex->member == "IsCancelled" && ex->object->kind == ExprKind::Ident) {
        auto* id = static_cast<IdentExpr*>(ex->object.get());
        if (id->name == "Task") {
          if (inAssignLhs_)
            error(e->line, "Task.IsCancelled é somente leitura");
          ex->isTaskCancelled = true;
          ex->exprType = Type::makeInt(64);
          return ex->exprType;
        }
      }
      Type objType = checkExpr(ex->object.get());
      // M11.7: acesso direto a campo em possivelmente-null
      checkNullDeref(ex->object.get(), objType, e->line);
      // M11.9: acesso a objeto de arena resetada
      checkArenaUaf(ex->object.get(), e->line);
      // M11.8: TOCTOU — leitura pós-lock de objeto com leitura vencida
      noteLockAccess(ex->object.get(), e->line);
      if (objType.kind == Type::Kind::Module) {
        // sub-módulo? (ex.: 'A.B' quando 'A.B.C' é um módulo) �?? continua a cadeia
        if (!objType.name.empty() && moduleKey(objType.name + "." + ex->member).size() > 0) {
          ex->isModuleTypeRef = true;
          ex->exprType = Type::makeModule(moduleKey(objType.name + "." + ex->member));
          return ex->exprType;
        }
        // Mod.membro: classe/enum (tipo) ou variável global
        Type mt = moduleTypeMember(objType.name, ex->member, e->line);
        if (mt.kind != Type::Kind::Void) {
          ex->isModuleTypeRef = true;
          ex->exprType = mt;
          return mt;
        }
        VarDecl* gv = moduleGlobalVar(objType.name, ex->member, e->line);
        if (gv) {
          ex->isGlobalRef = true;
          ex->resolvedGlobal = gv;
          ex->exprType = resolveType(gv->type, e->line);
          return ex->exprType;
        }
        error(e->line, "membro '" + ex->member + "' não existe no módulo '" +
                           objType.name + "'");
      }
      if (objType.isVector()) {
        if (ex->member == "Length") {
          ex->isArrayLength = true;
          ex->enumValue = objType.vectorLanes;
          ex->exprType = Type::makeInt(32);
          return ex->exprType;
        }
        std::string swiz = ex->member;
        if (swiz.empty()) {
          error(e->line, "membro de vetor SIMD não pode ser vazio");
        }
        bool isRgba = false;
        bool isXyzw = false;
        for (char c : swiz) {
          if (c == 'r' || c == 'g' || c == 'b' || c == 'a') isRgba = true;
          else if (c == 'x' || c == 'y' || c == 'z' || c == 'w') isXyzw = true;
          else {
            error(e->line, "componente de swizzle inválido '" + std::string(1, c) +
                           "' em vetor (use x, y, z, w ou r, g, b, a)");
          }
        }
        if (isRgba && isXyzw) {
          error(e->line, "swizzle não pode misturar conjuntos de coordenadas (xyzw e rgba)");
        }

        std::vector<int> indices;
        for (char c : swiz) {
          int idx = 0;
          if (c == 'x' || c == 'r') idx = 0;
          else if (c == 'y' || c == 'g') idx = 1;
          else if (c == 'z' || c == 'b') idx = 2;
          else if (c == 'w' || c == 'a') idx = 3;

          if (idx >= objType.vectorLanes) {
            error(e->line, "pista '" + std::string(1, c) + "' fora dos limites para vetor de " +
                           std::to_string(objType.vectorLanes) + " pistas");
          }
          indices.push_back(idx);
        }

        if (inAssignLhs_ && indices.size() > 1) {
          error(e->line, "atribuição a swizzle multi-componente ainda não suportada; atribua a componentes individuais (.x = val)");
        }

        ex->isVectorSwizzle = true;
        ex->swizzleIndices = indices;

        if (swiz.size() == 1) {
          Type scalar = objType;
          scalar.vectorLanes = 1;
          ex->exprType = scalar;
          return ex->exprType;
        } else {
          Type vec = objType;
          vec.vectorLanes = (int)swiz.size();
          ex->exprType = vec;
          return ex->exprType;
        }
      }
      if (objType.kind == Type::Kind::Array) {
        if (ex->member == "Length") {
          ex->isArrayLength = true;
          ex->enumValue = objType.arraySize;
          // v0.45.2: `int` da plataforma (32) — antes era i64 e `int n =
          // arr.Length;` falhava (não há estreitamento implícito)
          ex->exprType = Type::makeInt(32);
          return ex->exprType;
        }
        error(e->line, "arrays possuem apenas o membro 'Length'");
      }
      if (objType.kind == Type::Kind::String) {
        if (ex->member == "Length") {
          ex->isStringLength = true;
          ex->exprType = Type::makeInt(32);
          return ex->exprType;
        }
        error(e->line, "strings possuem apenas a propriedade 'Length' (ou use chamadas de metodo)");
      }
      if (objType.kind == Type::Kind::List) {
        if (ex->member == "Length") {
          ex->isListLength = true;
          ex->exprType = Type::makeInt(32);
          return ex->exprType;
        }
        error(e->line, "lists possuem apenas 'Add(x)' (chamada) e 'Length'");
      }
      if (objType.kind == Type::Kind::Map) {
        if (ex->member == "Length") {
          ex->isMapLength = true;
          ex->exprType = Type::makeInt(32);
          return ex->exprType;
        }
        error(e->line, "maps possuem apenas 'Put(k,v)', 'Get(k)', 'Contains(k)', 'Remove(k)', 'Clear()' e 'Length'");
      }
      if (objType.kind == Type::Kind::Set) {
        if (ex->member == "Length") {
          ex->isSetLength = true;
          ex->exprType = Type::makeInt(32);
          return ex->exprType;
        }
        error(e->line, "sets possuem apenas 'Add(x)', 'Contains(x)', 'Remove(x)', 'Clear()' e 'Length'");
      }
      if (objType.kind == Type::Kind::Span) {
        if (ex->member == "Length") {
          ex->isSpanLength = true;
          ex->exprType = Type::makeInt(32);
          return ex->exprType;
        }
        if (ex->member == "Data" || ex->member == "Address") {
          ex->isSpanData = true;
          ex->exprType = objType.elem ? Type::makePtr(*objType.elem) : Type::makeRawPtr();
          return ex->exprType;
        }
        error(e->line, "span possui apenas 'Length' e 'Data'");
      }
      if (objType.kind == Type::Kind::Task) {
        if (ex->member == "Wait") {
          ex->isWait = true;
          ex->exprType = objType.elem ? *objType.elem : Type::makeVoid();
          return ex->exprType;
        }
        error(e->line, "tasks possuem apenas o membro 'Wait()' (chamada)");
      }
      if (objType.kind == Type::Kind::Channel) {
        error(e->line, "channels possuem apenas 'Send(x)' e 'Receive()' (chamadas)");
      }
      if (objType.kind == Type::Kind::Option) {
        if (ex->member == "HasValue" || ex->member == "IsSome") {
          ex->isOptionHasValue = true;
          ex->exprType = Type::makeBool();
          return ex->exprType;
        }
        if (ex->member == "IsNone") {
          ex->isOptionIsNone = true;
          ex->exprType = Type::makeBool();
          return ex->exprType;
        }
        if (ex->member == "Value") {
          ex->isOptionValue = true;
          ex->exprType = objType.elem ? *objType.elem : Type::makeVoid();
          return ex->exprType;
        }
        error(e->line, "options possuem apenas os membros 'HasValue', 'IsSome', 'IsNone' e 'Value'");
      }
      if (objType.kind == Type::Kind::Result) {
        if (ex->member == "IsOk") {
          ex->isResultIsOk = true;
          ex->exprType = Type::makeBool();
          return ex->exprType;
        }
        if (ex->member == "IsError" || ex->member == "IsErr") {
          ex->isResultIsError = true;
          ex->exprType = Type::makeBool();
          return ex->exprType;
        }
        if (ex->member == "Value") {
          ex->isResultValue = true;
          ex->exprType = objType.elem ? *objType.elem : Type::makeVoid();
          return ex->exprType;
        }
        if (ex->member == "Error") {
          ex->isResultError = true;
          ex->exprType = objType.elem2 ? *objType.elem2 : Type::makeVoid();
          return ex->exprType;
        }
        error(e->line, "results possuem apenas os membros 'IsOk', 'IsError', 'IsErr', 'Value' e 'Error'");
      }
      if (objType.kind == Type::Kind::Mutex ||
          objType.kind == Type::Kind::Semaphore ||
          objType.kind == Type::Kind::Event ||
          objType.kind == Type::Kind::Barrier) {
        error(e->line, "primitiva de sincronização só expõe métodos (chamadas)");
      }
      if (objType.kind == Type::Kind::Enum) {
        auto en = enums_[objType.name];
        for (auto& entry : en->entries) {
          if (entry.name == ex->member) {
            Type enumTy = Type::makeEnum(objType.name);
            enumTy.bits = 64;
            enumTy.elem = std::make_shared<Type>(en->baseType);
            if (en->anyPayload) {
              // enum rico: mesmo sem payload, o valor é uma célula alocada
              ex->isEnumCtor = true;
              ex->enumCtorEnum = objType.name;
              ex->enumCtorIndex = (int)(&entry - en->entries.data());
              ex->exprType = enumTy;
            } else {
              ex->isEnumConst = true;
              ex->enumValue = entry.value;
              // v2 (D1): a variante tem o tipo do enum, não um literal int.
              // `Dia d = 0;` e `int x = Dia.SEG;` deixam de compilar sem cast.
              ex->exprType = enumTy;
            }
            return ex->exprType;
          }
        }
        error(e->line, "variante '" + ex->member + "' não existe no enum '" + objType.name + "'");
      }
      if (objType.kind == Type::Kind::Class) {
        auto& ci = classes_[objType.name];
        if (ci.decl->isActor) {
          // encapsulamento do actor: campos só dentro dos métodos do próprio
          // actor (construtor incluído); de fora, somente via métodos
          bool inside =
              currentFunction_ && currentFunction_->ownerClass == objType.name;
          if (!inside)
            error(e->line, "campo do actor '" + objType.name + "' só é acessível "
                           "de dentro do actor (use método)");
        }
        int offset = -1;
        Type ft = typeOfMember(ci, ex->member, &offset);
        if (ft.kind != Type::Kind::Void) {
          // v0.46: visibilidade private/protected do campo
          ClassInfo* fo = findFieldOwner(ci, ex->member);
          Access facc = Access::Public;
          if (fo) {
            auto fait = fo->fieldAccess.find(ex->member);
            if (fait != fo->fieldAccess.end()) facc = fait->second;
          } else {
            fo = &ci;
          }
          if (!canAccessMember(*fo, facc))
            error(e->line, "campo '" + ex->member + "' de '" + objType.name +
                               "' não é acessível aqui (" +
                               (facc == Access::Private ? "privado" : "protegido") +
                               ")");
        }
        if (ft.kind == Type::Kind::Void) {
          // propriedade? (spec §19) — o getter é opcional: só leitura
          // exige; alvo de atribuição é validado em checkAssign
          PropInfo* pr = findProperty(ci, ex->member);
          if (pr) {
            // v0.46: visibilidade private/protected da propriedade
            FunctionDecl* acc = pr->getter ? pr->getter : pr->setter;
            if (acc) {
              auto pit = classes_.find(acc->ownerClass);
              if (pit != classes_.end() && !canAccessMember(pit->second, pr->access))
                error(e->line, "propriedade '" + ex->member + "' de '" +
                                   objType.name + "' não é acessível aqui (" +
                                   (pr->access == Access::Private ? "privada"
                                                                  : "protegida") +
                                   ")");
            }
            ex->isProperty = true;
            ex->propType = pr->type;
            ex->exprType = pr->type;
            ex->propGet = pr->getter;
            ex->propSet = pr->setter;
            if (!pr->getter && !inAssignLhs_)
              error(e->line, "propriedade '" + ex->member + "' não possui 'get' (somente escrita)");
            return pr->type;
          }
          error(e->line, "membro '" + ex->member + "' não existe em '" + objType.name + "'");
        }
        ex->fieldOffset = offset;
        ex->fieldAtomic = isFieldAtomic(ci, ex->member);
        ex->memoryOrder = fieldMemoryOrder(ci, ex->member);
        ex->exprType = ft;
        auto bfit = ci.fieldBitfields.find(ex->member);
        if (bfit != ci.fieldBitfields.end()) {
          ex->bitOffset = bfit->second.bitOffset;
          ex->bitWidth = bfit->second.bitWidth;
          ex->bitUnitSize = bfit->second.unitSize;
        }
        return ft;
      }
      error(e->line, "acesso a membro em tipo não-classe");
    }
    case ExprKind::Call:
      return checkCall(static_cast<CallExpr*>(e), expected);
    case ExprKind::Binary: {
      auto ex = static_cast<BinaryExpr*>(e);
      Type lt = checkExpr(ex->lhs.get());
      Type rt;
      if (ex->op == BinOp::And || ex->op == BinOp::Or) {
        // v2 EDGE-005: curto-circuito `x != null && x.f` ou `x == null || x.f`
        // restringe `maybeNull_` durante a verificação do operando direito.
        std::set<std::string> nnT, nT, nnF, nF;
        collectNullChecks(ex->lhs.get(), nnT, nT, nnF, nF);
        auto savedNull = maybeNull_;
        if (ex->op == BinOp::And) {
          for (const auto& nm : nnT) maybeNull_.erase(nm);
          for (const auto& nm : nT)  maybeNull_.insert(nm);
        } else {
          for (const auto& nm : nnF) maybeNull_.erase(nm);
          for (const auto& nm : nF)  maybeNull_.insert(nm);
        }
        rt = checkExpr(ex->rhs.get());
        maybeNull_ = savedNull;
      } else {
        rt = checkExpr(ex->rhs.get());
      }

      if (ex->op == BinOp::MatMul) {
        if (lt.kind != Type::Kind::Tensor || rt.kind != Type::Kind::Tensor) {
          error(e->line, "operador '@' exige operandos do tipo tensor");
        }
        if (lt.tensorDims.size() != 2 || rt.tensorDims.size() != 2) {
          error(e->line, "operador '@' atualmente suporta tensores 2D [M, K] @ [K, N]");
        }
        if (lt.tensorDims[1] != rt.tensorDims[0]) {
          error(e->line, "dimensoes incompativeis para '@': [" +
                std::to_string(lt.tensorDims[0]) + ", " + std::to_string(lt.tensorDims[1]) +
                "] @ [" + std::to_string(rt.tensorDims[0]) + ", " + std::to_string(rt.tensorDims[1]) + "]");
        }
        Type elemT = commonNumeric(*lt.elem, *rt.elem);
        ex->exprType = Type::makeTensor(elemT, {lt.tensorDims[0], rt.tensorDims[1]});
        return ex->exprType;
      }
      // v2 LANG-V2-001: sobrecarga de operadores binários em struct
      if (lt.kind == Type::Kind::Class && isStructType(lt)) {
        const char* opMethodName = nullptr;
        switch (ex->op) {
          case BinOp::Add: opMethodName = "__op_add"; break;
          case BinOp::Sub: opMethodName = "__op_sub"; break;
          case BinOp::Mul: opMethodName = "__op_mul"; break;
          case BinOp::Div: opMethodName = "__op_div"; break;
          case BinOp::Mod: opMethodName = "__op_mod"; break;
          case BinOp::Eq:  opMethodName = "__op_eq";  break;
          case BinOp::Ne:  opMethodName = "__op_ne";  break;
          case BinOp::Lt:  opMethodName = "__op_lt";  break;
          case BinOp::Le:  opMethodName = "__op_le";  break;
          case BinOp::Gt:  opMethodName = "__op_gt";  break;
          case BinOp::Ge:  opMethodName = "__op_ge";  break;
          default: break;
        }
        if (opMethodName) {
          FunctionDecl* om = findStructOp(lt.name, opMethodName, {rt}, e->line);
          bool negateRes = false;
          if (!om && ex->op == BinOp::Ne) {
            om = findStructOp(lt.name, "__op_eq", {rt}, e->line);
            if (om) negateRes = true;
          }
          if (om) {
            if (currentFunction_ && currentFunction_->isNoGc && !om->isNoGc) {
              error(e->line, "operador sobrecarregado sem [[no_gc]] não permitido em função [[no_gc]]");
            }
            if (om->isDeprecated && !isDeprecationSuppressed()) {
              std::string msg = "'" + om->name + "' is deprecated";
              if (!om->deprecatedReason.empty()) msg += ": " + om->deprecatedReason;
              warn(e->line, msg);
            }
            ex->opMethod = om;
            ex->opNegateResult = negateRes;
            ex->exprType = resolveType(om->returnType, e->line);
            return ex->exprType;
          }
        }
      }
      if ((ex->op == BinOp::Add || ex->op == BinOp::Sub || ex->op == BinOp::Mul || ex->op == BinOp::Div) &&
          (lt.kind == Type::Kind::Tensor || rt.kind == Type::Kind::Tensor)) {
        if (lt.kind == Type::Kind::Tensor && rt.kind == Type::Kind::Tensor) {
          if (lt.tensorDims != rt.tensorDims) {
            error(e->line, "dimensoes incompativeis em operacao aritmetica entre tensores");
          }
          Type elemT = commonNumeric(*lt.elem, *rt.elem);
          ex->exprType = Type::makeTensor(elemT, lt.tensorDims);
          return ex->exprType;
        }
      }
      if (lt.isVector() || rt.isVector()) {
        if (ex->op == BinOp::Eq || ex->op == BinOp::Ne) {
          if (lt.isVector() && rt.isVector() && lt.vectorLanes == rt.vectorLanes &&
              lt.kind == rt.kind && lt.bits == rt.bits) {
            ex->exprType = Type::makeBool();
            return ex->exprType;
          }
          error(e->line, "comparação de igualdade entre vetores exige mesmo tipo e número de pistas");
        }
        if (ex->op == BinOp::Add || ex->op == BinOp::Sub || ex->op == BinOp::Mul || ex->op == BinOp::Div) {
          if (lt.isVector() && rt.isVector() && lt.vectorLanes != rt.vectorLanes) {
            error(e->line, "dimensões de vetor incompatíveis na operação aritmética: " +
                           typeName(lt) + " vs " + typeName(rt));
          }
          if (!isNumericBinary(lt, rt)) {
            error(e->line, "operação vetorial exige tipos numéricos compatíveis");
          }
          ex->exprType = commonNumeric(lt, rt);
          return ex->exprType;
        }
        error(e->line, "operador binário não suportado para vetores SIMD");
      }
      if (ex->op == BinOp::And || ex->op == BinOp::Or) {
        if (lt.kind != Type::Kind::Bool || rt.kind != Type::Kind::Bool) {
          error(e->line, "operador lógico exige bool");
        }
        ex->exprType = Type::makeBool();
        return ex->exprType;
      }
      if (ex->op == BinOp::Eq || ex->op == BinOp::Ne) {
        // v2 / derive Equatable: enum com dados compara estruturalmente se derivar
        // Equatable; sem o derive, emite erro apontando para 'derive Equatable' ou match.
        if (lt.kind == Type::Kind::Enum && rt.kind == Type::Kind::Enum &&
            lt.name == rt.name && isRichEnum(lt.name)) {
          if (derived(lt.name, "Equatable")) {
            auto eit = enums_.find(lt.name);
            if (eit != enums_.end() && eit->second->equFn) {
              ex->derivedEq = eit->second->equFn;
              ex->exprType = Type::makeBool();
              return ex->exprType;
            }
          } else {
            error(e->line, "comparação ==/!= em enum com dados exige 'derive Equatable' (ou use match)");
            ex->exprType = Type::makeBool();
            return ex->exprType;
          }
        }
      }
      if (ex->op == BinOp::Eq || ex->op == BinOp::Ne) {
        // M14.4: igualdade de STRING é por CONTEÚDO (hphl_str_eq) — antes
        // comparava ponteiros (só funcionava para literais internados)
        if (lt.kind == Type::Kind::String && rt.kind == Type::Kind::String) {
          ex->strEqBin = true;
          ex->exprType = Type::makeBool();
          return ex->exprType;
        }
        // derive Equatable (v0.25.0): struct/class com o mesmo tipo pode ser
        // comparado campo a campo pela função equ_<canon> sintetizada
        if (lt.kind == Type::Kind::Class && rt.kind == Type::Kind::Class &&
            lt.name == rt.name) {
          auto cit = classes_.find(lt.name);
          if (cit != classes_.end() && cit->second.equFn) {
            ex->derivedEq = cit->second.equFn;
            ex->exprType = Type::makeBool();
            return ex->exprType;
          }
        }
        // ponteiros/nulos podem ser comparados com qualquer coisa do mesmo grupo,
        // e numéricos comparam com promoção padrão (como <, <=, >, >=)
        bool ok = isAssignable(lt, rt) || isAssignable(rt, lt) || isNumericBinary(lt, rt);
        if (!ok) error(e->line, "tipos incompatíveis na comparação");
        ex->exprType = Type::makeBool();
        return ex->exprType;
      }
      if (ex->op == BinOp::Lt || ex->op == BinOp::Gt || ex->op == BinOp::Le ||
          ex->op == BinOp::Ge) {
        // derive Comparable (v0.25.0): struct/class do mesmo tipo ordenam via
        // cmp_<canon> sintetizada (devolve <0, 0, >0)
        if (lt.kind == Type::Kind::Class && rt.kind == Type::Kind::Class &&
            lt.name == rt.name) {
          auto cit = classes_.find(lt.name);
          if (cit != classes_.end() && cit->second.cmpFn) {
            ex->derivedCmp = cit->second.cmpFn;
            ex->exprType = Type::makeBool();
            return ex->exprType;
          }
        }
        // `derive Comparable` — v2: ordenação só entre o MESMO enum, e só
        // com o derive. Enum vs int exige cast explícito `(int)e`, senão
        // `Dia.SEG < 3` voltaria a ser uma comparação implícita int↔enum.
        bool sameEnum = lt.kind == Type::Kind::Enum &&
                        rt.kind == Type::Kind::Enum && lt.name == rt.name;
        if (sameEnum && derived(lt.name, "Comparable")) {
          ex->exprType = Type::makeBool();
          return ex->exprType;
        }
        if (sameEnum) {
          error(e->line, "comparação de ordem entre enums exige "
                         "'derive Comparable' (ou compare '(int)a < (int)b')");
          ex->exprType = Type::makeBool();
          return ex->exprType;
        }
        if (!isNumericBinary(lt, rt)) error(e->line, "comparação exige números");
        ex->exprType = Type::makeBool();
        return ex->exprType;
      }
      if (ex->op == BinOp::Shl || ex->op == BinOp::Shr) {
        if (!lt.isInteger() || !rt.isInteger()) error(e->line, "deslocamento exige inteiros");
        // v2 EDGE-007: rejeita shift constante negativo ou >= largura em bits (UB / LLVM poison)
        std::map<std::string, long long> ctEnv;
        for (const auto& sc : scopes_)
          for (const auto& kv : sc.constVals) ctEnv[kv.first] = kv.second;
        if (auto sv = evalCtExpr(ex->rhs.get(), ctEnv, nullptr, 0)) {
          int w = lt.bits > 0 ? lt.bits : 64;
          if (*sv < 0 || *sv >= w)
            error(e->line, "deslocamento constante (" + std::to_string(*sv) +
                               ") fora dos limites do tipo de " + std::to_string(w) + " bits");
        }
        ex->exprType = lt;
        return ex->exprType;
      }
      if (ex->op == BinOp::Add && (lt.kind == Type::Kind::String || rt.kind == Type::Kind::String)) {
        if (currentFunction_ && currentFunction_->isNoGc) {
          error(e->line, "concatenação de strings (alocação gerenciada) não permitida em função [[no_gc]]");
        }
        // M5 (v0.36.0): coer��o � o operando n�o-string vira __hphl_to_str(...)
        // (reescrita do AST; os backends s� veem strings no concat). O
        // operando j� foi checkExpr'ado � a valida��o � feita aqui para n�o
        // re-checkar a sub�rvore.
        auto wrap = [&](std::unique_ptr<Expr>& operand, const Type& ot, bool isLhs) {
          // v2 (D4): enum concatena pelo nome da variante
          if (ot.kind == Type::Kind::Enum) {
            int line = operand->line;
            operand = makeEnumNameMatch(std::move(operand), ot, line);
            return;
          }
          auto callee = std::make_unique<IdentExpr>();
          callee->name = "__hphl_to_str";
          callee->line = operand->line;
          callee->exprType = Type::makeString();
          auto call = std::make_unique<CallExpr>();
          call->line = operand->line;
          call->callee = std::move(callee);
          call->args.push_back(std::move(operand));
          call->isToStr = true;
          call->exprType = Type::makeString();
          if (!(ot.isInteger() || ot.kind == Type::Kind::Float ||
                ot.kind == Type::Kind::Bool || ot.kind == Type::Kind::Char ||
                ot.kind == Type::Kind::UInt))
            error(e->line, "concatena��o aceita apenas int, uint, float, bool ou "
                           "char ao lado de string (M5)");
          operand = std::move(call);
        };
        if (lt.kind != Type::Kind::String) wrap(ex->lhs, lt, true);
        if (rt.kind != Type::Kind::String) wrap(ex->rhs, rt, false);
        ex->exprType = Type::makeString();
        return ex->exprType;
      }
      if (!isNumericBinary(lt, rt)) error(e->line, "operador aritmético exige números");
      Type resT = commonNumeric(lt, rt);
      // v2 EDGE-007: rejeita divisão/módulo inteiro por zero constante e MIN / -1 constante
      if ((ex->op == BinOp::Div || ex->op == BinOp::Mod) && lt.isInteger() && rt.isInteger()) {
        std::map<std::string, long long> ctEnv;
        for (const auto& sc : scopes_)
          for (const auto& kv : sc.constVals) ctEnv[kv.first] = kv.second;
        if (auto rv = evalCtExpr(ex->rhs.get(), ctEnv, nullptr, 0)) {
          if (*rv == 0)
            error(e->line, "divisão ou módulo inteiro por zero constante");
          if (*rv == -1 && resT.kind == Type::Kind::Int) {
            if (auto lv = evalCtExpr(ex->lhs.get(), ctEnv, nullptr, 0)) {
              int w = resT.bits > 0 ? resT.bits : 64;
              long long minVal = (w == 64) ? LLONG_MIN : -(1LL << (w - 1));
              if (*lv == minVal)
                error(e->line, "overflow constante em divisão/módulo inteiro (MIN / -1)");
            }
          }
        }
      }
      if (resT.kind == Type::Kind::Int && resT.bits == 0) {
        std::map<std::string, long long> ctEnv;
        for (const auto& sc : scopes_)
          for (const auto& kv : sc.constVals) ctEnv[kv.first] = kv.second;
        if (auto cv = evalCtExpr(e, ctEnv, nullptr, 0)) {
          resT.hasConstIntVal = true;
          resT.constIntVal = *cv;
        }
      }
      ex->exprType = resT;
      return ex->exprType;
    }
    case ExprKind::Unary: {
      auto ex = static_cast<UnaryExpr*>(e);
      Type t = checkExpr(ex->operand.get());
      switch (ex->op) {
        case UnOp::Neg:
          if (t.kind == Type::Kind::Class && isStructType(t)) {
            FunctionDecl* om = findStructOp(t.name, "__op_neg", {}, e->line);
            if (om) {
              if (currentFunction_ && currentFunction_->isNoGc && !om->isNoGc) {
                error(e->line, "operador unário '-' sem [[no_gc]] não permitido em função [[no_gc]]");
              }
              ex->opMethod = om;
              ex->exprType = resolveType(om->returnType, e->line);
              break;
            }
          }
          if (!t.isNumeric()) error(e->line, "negação exige número");
          if (t.kind == Type::Kind::Int && t.bits == 0 && t.hasConstIntVal) {
            if (t.constIntVal != LLONG_MIN) t.constIntVal = -t.constIntVal;
            else t.hasConstIntVal = false;
          }
          ex->exprType = t;
          break;
        case UnOp::Not:
          if (t.kind != Type::Kind::Bool) error(e->line, "'!' exige bool");
          ex->exprType = Type::makeBool();
          break;
        case UnOp::BitNot:
          if (!t.isInteger()) error(e->line, "'~' exige inteiro");
          if (t.kind == Type::Kind::Int && t.bits == 0 && t.hasConstIntVal) {
            t.constIntVal = ~t.constIntVal;
          }
          ex->exprType = t;
          break;
        case UnOp::PreInc: case UnOp::PreDec:
        case UnOp::PostInc: case UnOp::PostDec:
          if (!t.isInteger() || t.isVector()) error(e->line, "++/-- exige inteiro escalar");
          if (ex->operand->kind != ExprKind::Ident && ex->operand->kind != ExprKind::Member &&
              ex->operand->kind != ExprKind::Index) {
            error(e->line, "++/-- exige lvalue");
          }
          if (ex->operand->kind == ExprKind::Member &&
              static_cast<MemberExpr*>(ex->operand.get())->isProperty)
            error(e->line, "++/-- em propriedade não suportado; use 'Prop = Prop + 1'");
          // ++/-- escreve (e lê): o parâmetro 'out' passa a estar atribuído
          if (ex->operand->kind == ExprKind::Ident) {
            auto oid = static_cast<IdentExpr*>(ex->operand.get());
            if (isOutParam(oid->symbol)) outMarkAssigned(oid->name);
          }
          // M11.1 Safety (spec §3/§10): ++/-- é escrita composta — global
          // sem shared/threadlocal/atomic dentro de spawn é THREAD RACE
          checkGlobalRaceWrite(e->line, ex->operand.get());
          ex->exprType = t;
          break;
      }
      return ex->exprType;
    }
    case ExprKind::Assign:
      return checkAssign(static_cast<AssignExpr*>(e));
    case ExprKind::Ternary: {
      auto ex = static_cast<TernaryExpr*>(e);
      Type ct = checkExpr(ex->cond.get());
      if (ct.kind != Type::Kind::Bool) error(e->line, "condição do ternário deve ser bool");
      // M11.7 / v2 EDGE-005: polaridade null no ternário (inclui &&/||/!)
      std::set<std::string> nnT, nT, nnF, nF;
      collectNullChecks(ex->cond.get(), nnT, nT, nnF, nF);
      std::set<std::string> maybeBase = maybeNull_;
      std::set<std::string> maybeThen = maybeBase;
      std::set<std::string> maybeElse = maybeBase;
      for (const auto& nm : nnT) maybeThen.erase(nm);
      for (const auto& nm : nT)  maybeThen.insert(nm);
      for (const auto& nm : nnF) maybeElse.erase(nm);
      for (const auto& nm : nF)  maybeElse.insert(nm);
      maybeNull_ = maybeThen;
      Type at = checkExpr(ex->thenExpr.get(), expected);
      std::set<std::string> thenEnd = maybeNull_;
      maybeNull_ = maybeElse;
      Type bt = checkExpr(ex->elseExpr.get(), expected);
      std::set<std::string> elseEnd = maybeNull_;
      // v2 EDGE-005 (BUG-V2-015): merge por UNIÃO (possivelmente-null em qualquer braço),
      // sem envenenar variáveis não-anuláveis que apenas apareceram na condição.
      for (const auto& nm : nT) if (!maybeBase.count(nm)) thenEnd.erase(nm);
      for (const auto& nm : nF) if (!maybeBase.count(nm)) elseEnd.erase(nm);
      std::set<std::string> merged = thenEnd;
      merged.insert(elseEnd.begin(), elseEnd.end());
      maybeNull_ = merged;
      if (isAssignable(at, bt) || isAssignable(bt, at)) {
        ex->exprType = at.kind == Type::Kind::Void ? bt : at;
      } else if (isNumericBinary(at, bt)) {
        ex->exprType = commonNumeric(at, bt);
      } else {
        error(e->line, "tipos incompatíveis no ternário");
      }
      return ex->exprType;
    }
    case ExprKind::Cast: {
      auto ex = static_cast<CastExpr*>(e);
      Type operandType = checkExpr(ex->operand.get());
      Type target = resolveType(ex->target, e->line);
      // O HIR copia `target` e o LLVM usa esse tipo; deixá-lo não-resolvido
      // fazia `(Dia)n` virar `ptr` (Kind::Class do parse) no backend LLVM.
      ex->target = target;
      if (target.kind == Type::Kind::Void) error(e->line, "cast para void inválido");
      if (operandType.kind == Type::Kind::Enum && isRichEnum(operandType.name) &&
          target.isNumeric())
        error(e->line, "cast de enum com dados para número não suportado; use match");
      // `(int)Enum.Const` — enum simples: o valor é o inteiro da variante
      if (operandType.kind == Type::Kind::Enum && target.isInteger()) {
        ex->exprType = target;
        return target;
      }
      // v2: enum só converte para inteiro. `(float)e` exigiria `(int)e` antes;
      // sem isso o codegen deixaria o valor no registrador errado.
      if (operandType.kind == Type::Kind::Enum && target.isNumeric())
        error(e->line, "cast de enum para float/double não suportado; use (int)e primeiro");
      // v2 (D1): `(Enum)n` — conversão explícita de inteiro para enum simples.
      // É o caminho de quem sabe que o valor é uma tag válida; para o caminho
      // seguro use `Enum.FromInt(n)` (Option<Enum>). Enum rico não pode ser
      // construído a partir de um índice (falta o payload).
      if (target.kind == Type::Kind::Enum && operandType.isInteger()) {
        if (isRichEnum(target.name))
          error(e->line, "cast de inteiro para enum com dados não suportado; "
                         "construa a variante com '" + target.name + ".Variante(...)'");
        ex->exprType = target;
        return target;
      }
      if (target.kind == Type::Kind::Enum && operandType.isNumeric())
        error(e->line, "cast de float/double para enum não suportado; use (int) primeiro");
      // cast para o mesmo tipo é no-op (ex.: `(Dia)x` com x já Dia)
      if (target.kind == Type::Kind::Enum && operandType.kind == Type::Kind::Enum &&
          target.name == operandType.name) {
        ex->exprType = target;
        return target;
      }
      // v2: com `(E)n` na superfície, casts entre enums diferentes passam a
      // ser alcançáveis; não há conversão implícita nem reinterpretação.
      if (target.kind == Type::Kind::Enum && operandType.kind == Type::Kind::Enum) {
        error(e->line, "cast entre enums diferentes ('" + operandType.name + "' -> '" +
                        target.name + "'); converta para int primeiro");
      }
      // v2: `(Classe)x` só entre referências. Um inteiro não vira objeto por
      // cast (use `.as<T>()` para reinterpretar um ponteiro cru).
      if (target.kind == Type::Kind::Class && !operandType.isPointer() &&
          operandType.kind != Type::Kind::Void && operandType.kind != Type::Kind::Unknown) {
        error(e->line, "cast para classe '" + target.name +
                        "' exige uma referência (classe, ptr ou handle)");
      }
      if (!target.isNumeric() && !operandType.isNumeric() &&
          !(target.isPointer() && operandType.isPointer())) {
        error(e->line, "cast inválido entre estes tipos");
      }
      ex->exprType = target;
      return target;
    }
    case ExprKind::New: {
      auto ex = static_cast<NewExpr*>(e);
      checkNew(ex);
      if (ex->isChannel || ex->isList || ex->isArrayNew) return ex->exprType;
      if (ex->exprType.kind != Type::Kind::Void && ex->exprType.kind != Type::Kind::Class &&
          ex->exprType.kind != Type::Kind::Unknown)
        return ex->exprType; // `new int(0)` — primitivo na heap
      ex->exprType = Type::makeClass(ex->className);
      return ex->exprType;
    }
    case ExprKind::Match:
      return checkMatch(static_cast<MatchExpr*>(e), expected);
    case ExprKind::OptMember:
      return checkOptMember(static_cast<OptMemberExpr*>(e));
    case ExprKind::OptIndex:
      return checkOptIndex(static_cast<OptIndexExpr*>(e));
    case ExprKind::OptCtor:
      return checkOptCtor(static_cast<OptCtorExpr*>(e), expected);
    case ExprKind::Try:
      return checkTry(static_cast<TryExpr*>(e));
    case ExprKind::Coalesce:
      return checkCoalesce(static_cast<CoalesceExpr*>(e));
  }
  error(e->line, "expressão inválida");
}

// ---------------------------------------------------------------------------
// v0.95 (lambdas)
// ---------------------------------------------------------------------------
namespace {
// nome legível p/ mensagens de erro de inferência (sem dependência do HIR)
std::string lambdaTypeName(const Type& t) {
  switch (t.kind) {
    case Type::Kind::Void: return "void";
    case Type::Kind::Int: return "int";
    case Type::Kind::UInt: return "uint";
    case Type::Kind::Float: return "float";
    case Type::Kind::Bool: return "bool";
    case Type::Kind::Char: return "char";
    case Type::Kind::String: return "string";
    case Type::Kind::Ptr: return "ptr"; // FFI v2
    case Type::Kind::Func: {
      std::string s = "func<";
      s += t.elem ? lambdaTypeName(*t.elem) : std::string("void");
      for (auto& p : t.genericArgs) s += ", " + lambdaTypeName(p);
      return s + ">";
    }
    case Type::Kind::Unknown: return "?";
    default: return "?";
  }
}
} // namespace

void Semantic::collectLambdaParams(Expr* e,
                                    const std::map<std::string, size_t>& paramIdx,
                                    const std::set<std::string>& shadow,
                                    std::set<std::string>& out) {
  if (!e) return;
  switch (e->kind) {
    case ExprKind::Ident: {
      auto id = static_cast<IdentExpr*>(e);
      if (!shadow.count(id->name) && paramIdx.count(id->name))
        out.insert(id->name);
      break;
    }
    case ExprKind::Lambda: {
      auto lam = static_cast<LambdaExpr*>(e);
      std::set<std::string> inner = shadow;
      for (auto& p : lam->params) inner.insert(p.name);
      // corpo pode ser BlockStmt embrulhado; percorre stmts
      if (lam->body) {
        for (auto& s : lam->body->stmts) {
          if (s->kind == StmtKind::ExprStmt) {
            auto es = static_cast<ExprStmt*>(s.get());
            collectLambdaParams(es->expr.get(), paramIdx, inner, out);
          } else if (s->kind == StmtKind::Return) {
            auto rs = static_cast<ReturnStmt*>(s.get());
            if (rs->value) collectLambdaParams(rs->value.get(), paramIdx, inner, out);
          }
        }
      }
      break;
    }
    case ExprKind::Binary: {
      auto b = static_cast<BinaryExpr*>(e);
      collectLambdaParams(b->lhs.get(), paramIdx, shadow, out);
      collectLambdaParams(b->rhs.get(), paramIdx, shadow, out);
      break;
    }
    case ExprKind::Unary: {
      auto u = static_cast<UnaryExpr*>(e);
      collectLambdaParams(u->operand.get(), paramIdx, shadow, out);
      break;
    }
    case ExprKind::Ternary: {
      auto t = static_cast<TernaryExpr*>(e);
      collectLambdaParams(t->cond.get(), paramIdx, shadow, out);
      collectLambdaParams(t->thenExpr.get(), paramIdx, shadow, out);
      collectLambdaParams(t->elseExpr.get(), paramIdx, shadow, out);
      break;
    }
    case ExprKind::Call: {
      auto c = static_cast<CallExpr*>(e);
      collectLambdaParams(c->callee.get(), paramIdx, shadow, out);
      for (auto& a : c->args) collectLambdaParams(a.get(), paramIdx, shadow, out);
      break;
    }
    case ExprKind::Assign: {
      auto a = static_cast<AssignExpr*>(e);
      collectLambdaParams(a->target.get(), paramIdx, shadow, out);
      collectLambdaParams(a->value.get(), paramIdx, shadow, out);
      break;
    }
    case ExprKind::Index: {
      auto ix = static_cast<IndexExpr*>(e);
      collectLambdaParams(ix->object.get(), paramIdx, shadow, out);
      collectLambdaParams(ix->index.get(), paramIdx, shadow, out);
      if (ix->rangeEnd) collectLambdaParams(ix->rangeEnd.get(), paramIdx, shadow, out);
      break;
    }
    case ExprKind::Member: {
      auto m = static_cast<MemberExpr*>(e);
      collectLambdaParams(m->object.get(), paramIdx, shadow, out);
      break;
    }
    case ExprKind::OptMember: {
      auto m = static_cast<OptMemberExpr*>(e);
      collectLambdaParams(m->object.get(), paramIdx, shadow, out);
      break;
    }
    case ExprKind::Cast: {
      auto c = static_cast<CastExpr*>(e);
      collectLambdaParams(c->operand.get(), paramIdx, shadow, out);
      break;
    }
    default: break;
  }
}

Type Semantic::checkFuncCall(CallExpr* c, const Type& funcType) {
  if (c->args.size() != funcType.genericArgs.size()) {
    error(c->line, "lambda espera " + std::to_string(funcType.genericArgs.size()) +
                       " argumento(s), recebeu " + std::to_string(c->args.size()));
  }
  if (!c->genericArgs.empty())
    error(c->line, "chamada de lambda não aceita argumentos de tipo <...>");
  for (size_t i = 0; i < c->args.size(); i++) {
    Type pt = resolveType(funcType.genericArgs[i], c->line);
    Type at = checkExpr(c->args[i].get(), pt);
    if (!isAssignable(pt, at)) {
      error(c->args[i]->line,
            "argumento " + std::to_string(i + 1) + " incompatível: esperado '" +
                lambdaTypeName(pt) + "'");
    }
  }
  c->isFuncCall = true;
  c->funcType = funcType;
  c->exprType = funcType.elem ? resolveType(*funcType.elem, c->line)
                              : Type::makeVoid();
  return c->exprType;
}

void Semantic::lambdaConstraints(Expr* e, const Expr* parent,
                                 const std::map<std::string, size_t>& paramIdx,
                                 const std::set<std::string>& shadow,
                                 std::vector<std::vector<Type>>& out) {
  if (!e) return;
  // tipo conhecido de um irmão literal ou variável já tipada
  auto knownTypeOf = [&](Expr* x) -> Type {
    if (!x) return Type();
    switch (x->kind) {
      // literais sem sufixo: padrão da plataforma (igual a `int`/`float`)
      case ExprKind::IntLit: return Type::makeInt(32);
      case ExprKind::FloatLit: return Type::makeFloat(32);
      case ExprKind::StringLit: {
        auto sl = static_cast<const StringLitExpr*>(x);
        if (sl->isCString) return Type::makePtr();
        if (sl->isByteString) return Type::makeSpan(Type::makeU8());
        return Type::makeString();
      }
      case ExprKind::BoolLit: return Type::makeBool();
      case ExprKind::CharLit: return Type::makeChar();
      case ExprKind::Ident: {
        auto id = static_cast<IdentExpr*>(x);
        if (shadow.count(id->name)) return Type();
        SymbolInfo si;
        Type t;
        if (lookup(id->name, si, t) && t.kind != Type::Kind::Unknown) return t;
        return Type();
      }
      default: return Type();
    }
  };
  auto constrain = [&](Expr* x, const Type& t) {
    if (x->kind != ExprKind::Ident) return;
    auto id = static_cast<IdentExpr*>(x);
    if (shadow.count(id->name)) return;
    auto it = paramIdx.find(id->name);
    if (it != paramIdx.end() && t.kind != Type::Kind::Unknown)
      out[it->second].push_back(t);
  };
  switch (e->kind) {
    case ExprKind::Ident: {
      if (!parent) break;
      auto id = static_cast<IdentExpr*>(e);
      if (shadow.count(id->name)) break;
      if (!paramIdx.count(id->name)) break;
      if (parent->kind == ExprKind::Binary) {
        auto b = static_cast<const BinaryExpr*>(parent);
        Expr* sib = (b->lhs.get() == e) ? b->rhs.get() : b->lhs.get();
        constrain(e, knownTypeOf(sib));
        // v0.95: operando aritmético sem tipo conhecido defaulta para `int`
        // (igual ao `int` da plataforma); a resolução pelo mais largo decide
        // (`(a,b) => a*b` → int,int; `(x) => x+1.5` → float). Irmão string
        // (concat) não gera marcador — senão `(s) => s + "x"` conflitaria.
        if (b->op == BinOp::Add || b->op == BinOp::Sub || b->op == BinOp::Mul ||
            b->op == BinOp::Div || b->op == BinOp::Mod ||
            b->op == BinOp::BitAnd || b->op == BinOp::BitOr ||
            b->op == BinOp::BitXor || b->op == BinOp::Shl || b->op == BinOp::Shr) {
          Type sibT = knownTypeOf(sib);
          if (sibT.kind != Type::Kind::String) {
            auto it = paramIdx.find(id->name);
            if (it != paramIdx.end()) out[it->second].push_back(Type::makeInt(32));
          }
        }
      } else if (parent->kind == ExprKind::Unary) {
        auto u = static_cast<const UnaryExpr*>(parent);
        if (u->op == UnOp::Not) constrain(e, Type::makeBool());
      } else if (parent->kind == ExprKind::Ternary) {
        auto t = static_cast<const TernaryExpr*>(parent);
        if (t->cond.get() == e) constrain(e, Type::makeBool());
      } else if (parent->kind == ExprKind::Assign) {
        auto a = static_cast<const AssignExpr*>(parent);
        // `x = v` restringe x ao tipo de v (quando conhecido)
        if (a->target.get() == e) constrain(e, knownTypeOf(a->value.get()));
      } else if (parent->kind == ExprKind::Index) {
        auto ix = static_cast<const IndexExpr*>(parent);
        if (ix->index.get() == e) constrain(e, Type::makeInt(64));
      }
      break;
    }
    case ExprKind::Lambda: {
      // desce com shadowing dos próprios parâmetros (não restringem o exterior,
      // mas refs a params externos dentro restringem)
      auto lam = static_cast<LambdaExpr*>(e);
      std::set<std::string> inner = shadow;
      for (auto& p : lam->params) inner.insert(p.name);
      lambdaConstraintsStmt(lam->body.get(), paramIdx, inner, out);
      break;
    }
    case ExprKind::Binary: {
      auto b = static_cast<BinaryExpr*>(e);
      lambdaConstraints(b->lhs.get(), e, paramIdx, shadow, out);
      lambdaConstraints(b->rhs.get(), e, paramIdx, shadow, out);
      // v0.95: propaga tipo numérico conhecido para params da subárvore
      // oposta em ops aritméticas (`(a*b)+off` com off:int → a,b:int).
      // Só numerics (concat com string coage qualquer coisa: sem propagação).
      if (b->op == BinOp::Add || b->op == BinOp::Sub || b->op == BinOp::Mul ||
          b->op == BinOp::Div || b->op == BinOp::Mod ||
          b->op == BinOp::BitAnd || b->op == BinOp::BitOr ||
          b->op == BinOp::BitXor || b->op == BinOp::Shl || b->op == BinOp::Shr) {
        Type lt = knownTypeOf(b->lhs.get());
        Type rt = knownTypeOf(b->rhs.get());
        bool lok = lt.kind != Type::Kind::Unknown && lt.isNumeric();
        bool rok = rt.kind != Type::Kind::Unknown && rt.isNumeric();
        if (lok != rok) {
          // coleta params da subárvore desconhecida
          std::set<std::string> sub;
          collectLambdaParams(lok ? b->rhs.get() : b->lhs.get(), paramIdx,
                              shadow, sub);
          const Type& t = lok ? lt : rt;
          for (auto& nm : sub) {
            auto it = paramIdx.find(nm);
            if (it != paramIdx.end()) out[it->second].push_back(t);
          }
        }
      }
      break;
    }
    case ExprKind::Unary: {
      auto u = static_cast<UnaryExpr*>(e);
      lambdaConstraints(u->operand.get(), e, paramIdx, shadow, out);
      break;
    }
    case ExprKind::Ternary: {
      auto t = static_cast<TernaryExpr*>(e);
      lambdaConstraints(t->cond.get(), e, paramIdx, shadow, out);
      lambdaConstraints(t->thenExpr.get(), e, paramIdx, shadow, out);
      lambdaConstraints(t->elseExpr.get(), e, paramIdx, shadow, out);
      break;
    }
    case ExprKind::Call: {
      auto c = static_cast<CallExpr*>(e);
      lambdaConstraints(c->callee.get(), e, paramIdx, shadow, out);
      for (auto& a : c->args) lambdaConstraints(a.get(), e, paramIdx, shadow, out);
      break;
    }
    case ExprKind::Assign: {
      auto a = static_cast<AssignExpr*>(e);
      lambdaConstraints(a->target.get(), e, paramIdx, shadow, out);
      lambdaConstraints(a->value.get(), e, paramIdx, shadow, out);
      break;
    }
    case ExprKind::Index: {
      auto ix = static_cast<IndexExpr*>(e);
      lambdaConstraints(ix->object.get(), e, paramIdx, shadow, out);
      lambdaConstraints(ix->index.get(), e, paramIdx, shadow, out);
      if (ix->rangeEnd) lambdaConstraints(ix->rangeEnd.get(), e, paramIdx, shadow, out);
      break;
    }
    case ExprKind::Member: {
      auto m = static_cast<MemberExpr*>(e);
      lambdaConstraints(m->object.get(), e, paramIdx, shadow, out);
      break;
    }
    case ExprKind::OptMember: {
      auto m = static_cast<OptMemberExpr*>(e);
      lambdaConstraints(m->object.get(), e, paramIdx, shadow, out);
      break;
    }
    case ExprKind::Cast: {
      auto c = static_cast<CastExpr*>(e);
      lambdaConstraints(c->operand.get(), e, paramIdx, shadow, out);
      break;
    }
    default: break; // demais formas não restringem (falha segura: pede anotação)
  }
}

void Semantic::lambdaConstraintsStmt(Stmt* s,
                                     const std::map<std::string, size_t>& paramIdx,
                                     const std::set<std::string>& shadow,
                                     std::vector<std::vector<Type>>& out) {
  if (!s) return;
  switch (s->kind) {
    case StmtKind::Block: {
      auto b = static_cast<BlockStmt*>(s);
      for (auto& st : b->stmts) lambdaConstraintsStmt(st.get(), paramIdx, shadow, out);
      break;
    }
    case StmtKind::ExprStmt: {
      auto st = static_cast<ExprStmt*>(s);
      lambdaConstraints(st->expr.get(), nullptr, paramIdx, shadow, out);
      break;
    }
    case StmtKind::Return: {
      auto st = static_cast<ReturnStmt*>(s);
      if (st->value) lambdaConstraints(st->value.get(), nullptr, paramIdx, shadow, out);
      break;
    }
    case StmtKind::VarDecl: {
      auto st = static_cast<StmtVarDecl*>(s);
      for (auto& d : st->decls) {
        if (!d->init) continue;
        // `int y = x;` restringe x ao tipo declarado (var não restringe)
        if (!d->isVar && d->type.kind != Type::Kind::Unknown &&
            d->init->kind == ExprKind::Ident) {
          auto id = static_cast<IdentExpr*>(d->init.get());
          if (!shadow.count(id->name)) {
            auto it = paramIdx.find(id->name);
            if (it != paramIdx.end()) out[it->second].push_back(d->type);
          }
        }
        lambdaConstraints(d->init.get(), nullptr, paramIdx, shadow, out);
      }
      break;
    }
    case StmtKind::If: {
      auto st = static_cast<IfStmt*>(s);
      lambdaConstraints(st->cond.get(), nullptr, paramIdx, shadow, out);
      lambdaConstraintsStmt(st->thenBranch.get(), paramIdx, shadow, out);
      lambdaConstraintsStmt(st->elseBranch.get(), paramIdx, shadow, out);
      break;
    }
    case StmtKind::While: {
      auto st = static_cast<WhileStmt*>(s);
      lambdaConstraints(st->cond.get(), nullptr, paramIdx, shadow, out);
      lambdaConstraintsStmt(st->body.get(), paramIdx, shadow, out);
      break;
    }
    case StmtKind::DoWhile: {
      auto st = static_cast<DoWhileStmt*>(s);
      lambdaConstraintsStmt(st->body.get(), paramIdx, shadow, out);
      lambdaConstraints(st->cond.get(), nullptr, paramIdx, shadow, out);
      break;
    }
    case StmtKind::For: {
      auto st = static_cast<ForStmt*>(s);
      lambdaConstraintsStmt(st->init.get(), paramIdx, shadow, out);
      if (st->cond) lambdaConstraints(st->cond.get(), nullptr, paramIdx, shadow, out);
      if (st->step) lambdaConstraints(st->step.get(), nullptr, paramIdx, shadow, out);
      lambdaConstraintsStmt(st->body.get(), paramIdx, shadow, out);
      break;
    }
    case StmtKind::Defer: {
      auto st = static_cast<DeferStmt*>(s);
      if (st->body) lambdaConstraintsStmt(st->body.get(), paramIdx, shadow, out);
      break;
    }
    case StmtKind::Scratch: {
      auto st = static_cast<ScratchBlockStmt*>(s);
      if (st->block) lambdaConstraintsStmt(st->block.get(), paramIdx, shadow, out);
      break;
    }
    default: break; // demais stmts não restringem (falha segura)
  }
}

Type Semantic::checkLambda(LambdaExpr* l, const Type& expected) {
  // tipo contextual: `func<R, P...>` no VarDecl/argumento/retorno
  bool hasCtx = expected.kind == Type::Kind::Func;
  std::vector<Type> ctxParams;
  Type ctxRet;
  bool ctxHasRet = false;
  if (hasCtx) {
    if (l->params.size() != expected.genericArgs.size()) {
      error(l->line, "lambda tem " + std::to_string(l->params.size()) +
                         " parâmetro(s), o contexto espera " +
                         std::to_string(expected.genericArgs.size()));
    }
    for (auto& p : expected.genericArgs) ctxParams.push_back(resolveType(p, l->line));
    if (expected.elem) {
      ctxRet = resolveType(*expected.elem, l->line);
      ctxHasRet = true;
    }
  }
  size_t n = l->params.size();
  std::vector<Type> ptypes(n);
  for (size_t i = 0; i < n; i++) {
    if (l->params[i].hasType) {
      ptypes[i] = resolveType(l->params[i].type, l->params[i].line);
      if (hasCtx && (!isAssignable(ctxParams[i], ptypes[i]) ||
                     !isAssignable(ptypes[i], ctxParams[i]))) {
        error(l->params[i].line, "parâmetro '" + l->params[i].name + "' anotado como '" +
                                     lambdaTypeName(ptypes[i]) + "' conflita com o contexto '" +
                                     lambdaTypeName(ctxParams[i]) + "'");
      }
    } else if (hasCtx) {
      ptypes[i] = ctxParams[i];
    }
  }
  // inferência dos não-anotados (pré-pass sintático; falha segura → pede anotação)
  {
    std::map<std::string, size_t> pidx;
    for (size_t i = 0; i < n; i++)
      if (ptypes[i].kind == Type::Kind::Unknown) pidx[l->params[i].name] = i;
    if (!pidx.empty()) {
      std::vector<std::vector<Type>> constr(n);
      std::set<std::string> shadow;
      lambdaConstraintsStmt(l->body.get(), pidx, shadow, constr);
      for (auto& [name, i] : pidx) {
        std::vector<Type> cs;
        for (auto& c : constr[i])
          if (c.kind != Type::Kind::Unknown) cs.push_back(c);
        if (cs.empty()) {
          error(l->params[i].line, "não foi possível inferir o tipo do parâmetro '" +
                                       name + "'; anote-o: (" +
                                       lambdaTypeName(Type::makeInt(32)) + " " + name + ") => ...");
        }
        // conflitos numéricos resolvem pelo mais largo (ex.: int de `a+1` e
        // float propagado → float); demais conflitos são erro
        Type best = cs[0];
        for (size_t k = 1; k < cs.size(); k++) {
          if (cs[k] == best) continue;
          if (isNumericBinary(best, cs[k])) {
            best = commonNumeric(best, cs[k]);
          } else {
            error(l->params[i].line, "tipos conflitantes para o parâmetro '" + name +
                                         "' ('" + lambdaTypeName(best) + "' vs '" +
                                         lambdaTypeName(cs[k]) + "')");
          }
        }
        ptypes[i] = best;
      }
    }
  }
  // declara parâmetros em escopo próprio e checa o corpo (payload pattern)
  pushScope();
  for (size_t i = 0; i < n; i++)
    declareVar(l->params[i].name, ptypes[i], StoragePolicy::Stack, false,
               l->params[i].line, SymbolKind::Param);
  size_t savedBase = lambdaBaseScope_;
  Type* prevRet = lambdaReturn_;
  bool prevSet = lambdaReturnSet_;
  bool prevHad = lambdaHadReturn_;
  auto* prevSink = lambdaCaptureSink_;
  int prevDepth = inLambdaDepth_;
  int prevLoopD = loopDepth_;
  int prevSwitchD = switchDepth_;
  std::set<std::string> outBefore = outAssigned_;
  loopDepth_ = 0;
  switchDepth_ = 0;
  lambdaBaseScope_ = scopes_.size() - 1; // escopo dos params no topo; captura = abaixo
  Type payload;
  lambdaReturn_ = &payload;
  lambdaReturnSet_ = false;
  lambdaHadReturn_ = false;
  lambdaCaptureSink_ = &l->captures;
  inLambdaDepth_++;
  checkBlock(l->body.get(), Type::makeVoid());
  bool bodyHadReturn = lambdaHadReturn_;
  Type bodyRet = payload;
  bool bodyRetSet = lambdaReturnSet_;
  outAssigned_ = outBefore;
  loopDepth_ = prevLoopD;
  switchDepth_ = prevSwitchD;
  inLambdaDepth_ = prevDepth;
  lambdaCaptureSink_ = prevSink;
  lambdaReturn_ = prevRet;
  lambdaReturnSet_ = prevSet;
  lambdaHadReturn_ = prevHad;
  lambdaBaseScope_ = savedBase;
  popScope();
  Type ret;
  if (hasCtx && ctxHasRet) {
    if (!bodyHadReturn) {
      if (ctxRet.kind != Type::Kind::Void)
        error(l->line, "corpo da lambda sem 'return' (contexto espera '" +
                           lambdaTypeName(ctxRet) + "')");
      ret = ctxRet;
    } else {
      if (!isAssignable(ctxRet, bodyRet))
        error(l->line, "retorno da lambda ('" + lambdaTypeName(bodyRet) +
                           "') incompatível com o contexto ('" +
                           lambdaTypeName(ctxRet) + "')");
      ret = ctxRet;
    }
  } else if (!bodyRetSet) {
    ret = Type::makeVoid();
  } else {
    ret = bodyRet;
  }
  if (currentFunction_ && currentFunction_->isNoGc && !l->captures.empty()) {
    error(l->line, "lambda com captura (alocação no heap gerenciado) não permitida em função [[no_gc]]");
  }
  l->returnType = ret;
  l->hasReturnType = true;
  for (size_t i = 0; i < n; i++) l->params[i].type = ptypes[i]; // canônico p/ HIR
  Type ft = Type::makeFunc(ret, ptypes);
  l->exprType = ft;
  return ft;
}

Type Semantic::checkCall(CallExpr* c, const Type& expected) {
  if (c->isEnumName) return c->exprType;
  // v0.95 (lambdas): callee é valor `func` — `f(args)` ou `((x) => ...)(args)`.
  // Ident resolvido p/ local/parâmetro de tipo func, ou lambda direta.
  if (c->callee->kind == ExprKind::Lambda) {
    Type ct = checkExpr(c->callee.get());
    if (ct.kind != Type::Kind::Func)
      error(c->line, "callee inválido para chamada");
    return checkFuncCall(c, ct);
  }
  if (c->callee->kind == ExprKind::Ident) {
    auto id0 = static_cast<IdentExpr*>(c->callee.get());
    SymbolInfo si0;
    Type t0;
    size_t fs0 = 0;
    if (lookup(id0->name, si0, t0, nullptr, nullptr, &fs0) &&
        (si0.kind == SymbolKind::LocalVar || si0.kind == SymbolKind::Param) &&
        t0.kind == Type::Kind::Func) {
      checkExpr(c->callee.get());
      return checkFuncCall(c, t0);
    }
  }
  // FFI de função crua: `p(args)` com p variável/parâmetro/global/campo de
  // tipo ptr/fnptr — o caso real é um ponteiro de extensão Vulkan carregado
  // por vkGetDeviceProcAddr. Não há assinatura estática: os argumentos passam
  // pelo ABI C e o tipo de retorno vem do contexto (default int).
  if (c->callee->kind == ExprKind::Ident) {
    auto id1 = static_cast<IdentExpr*>(c->callee.get());
    SymbolInfo si1;
    Type t1;
    size_t fs1 = 0;
    if (lookup(id1->name, si1, t1, nullptr, nullptr, &fs1) &&
        (si1.kind == SymbolKind::LocalVar || si1.kind == SymbolKind::Param ||
         si1.kind == SymbolKind::GlobalVar || si1.kind == SymbolKind::Field) &&
        t1.isRawPtr()) {
      checkExpr(c->callee.get());
      for (auto& a : c->args) {
        Type at = checkExpr(a.get());
        if (at.kind == Type::Kind::Void)
          error(a->line, "argumento void em chamada de ponteiro de funcao");
      }
      c->isRawFnCall = true;
      if (expected.kind == Type::Kind::Int || expected.kind == Type::Kind::UInt ||
          expected.kind == Type::Kind::Float || expected.kind == Type::Kind::Bool ||
          expected.kind == Type::Kind::Ptr || expected.kind == Type::Kind::Enum) {
        c->exprType = expected;
      } else {
        c->exprType = Type::makeInt(64);
      }
      return c->exprType;
    }
  }
// print builtin
  if (c->callee->kind == ExprKind::Ident) {
    auto ident = static_cast<IdentExpr*>(c->callee.get());
    // B11: `list<T>(n)` — construtor de list com capacidade inicial
    if (ident->name == "list" && !c->genericArgs.empty()) {
      if (currentFunction_ && currentFunction_->isNoGc) {
        error(c->line, "alocação de 'list' no heap gerenciado não permitida em função [[no_gc]]");
      }
      if (c->args.size() != 1) {
        error(c->line, "list<T>(n) espera exatamente 1 argumento (capacidade)");
      }
      Type argT = checkExpr(c->args[0].get());
      if (!argT.isNumeric()) {
        error(c->line, "argumento de list<T>(n) deve ser numérico");
      }
      // marca como built-in para o codegen
      c->isListNew = true;
      c->listElemType = c->genericArgs[0];
      c->exprType = Type::makeList(c->genericArgs[0]);
      c->genericArgs.clear();
      return c->exprType;
    }
    // `span<T>(ptr, len)` ou `Span(ptr, len)`
    if (ident->name == "span" || ident->name == "Span") {
      if (c->args.size() != 2) {
        error(c->line, "span(ptr, len) espera exatamente 2 argumentos (ponteiro e tamanho)");
      }
      Type pT = checkExpr(c->args[0].get());
      Type lT = checkExpr(c->args[1].get());
      if (!pT.isPointer() && pT.kind != Type::Kind::Ptr) {
        error(c->args[0]->line, "primeiro argumento de span(ptr, len) deve ser ponteiro");
      }
      if (!lT.isInteger()) {
        error(c->args[1]->line, "segundo argumento de span(ptr, len) deve ser inteiro");
      }
      c->isSpanNew = true;
      if (!c->genericArgs.empty()) {
        c->exprType = Type::makeSpan(c->genericArgs[0]);
        c->genericArgs.clear();
      } else if (pT.elem) {
        c->exprType = Type::makeSpan(*pT.elem);
      } else {
        c->exprType = Type::makeSpan(Type::makeUInt(8));
      }
      return c->exprType;
    }
    if (ident->name == "print" || ident->name == "println") {
      c->isPrint = true;
      c->exprType = Type::makeVoid();
      for (auto& a : c->args) {
        Type t = checkExpr(a.get());
        if (t.kind == Type::Kind::Void) error(a->line, "print n�o aceita void");
        if (t.kind == Type::Kind::Class) error(a->line, "print de classe n�o implementado no M1");
        // v2 (D4): enum imprime o NOME da variante (antes: a tag numérica).
        // A reescrita para um match mantém os dois backends alinhados.
        if (t.kind == Type::Kind::Enum) {
          int line = a->line;
          a = makeEnumNameMatch(std::move(a), t, line);
        }
      }
      if (ident->name == "println") {
        // M5 (v0.36.0): println = print + '\n' � o literal � anexado aqui
        // (nenhuma mudan�a nos backends; a concatena��o com coer��o aplica-se
        // aos argumentos normalmente)
        auto nl = std::make_unique<StringLitExpr>();
        nl->value = "\n";
        nl->line = c->line;
        nl->exprType = Type::makeString();
        c->args.push_back(std::move(nl));
      }
      return c->exprType;
    }
    if (ident->name == "addr_of") {
      // FFI v2: addr_of(x) — endereço do lvalue x como `ptr` (void*) para
      // interop com C/Vulkan (passar buffers/structs p/ extern). Aceita
      // variável local/global/parâmetro, campo e elemento de array.
      // `&fn` (sintaxe do prefixo &) cai aqui com isAddrOfFunc: endereço
      // do CÓDIGO, com ABI C — é o que uma FFI de callback espera.
      if (c->args.size() != 1)
        error(c->line, "addr_of() espera exatamente 1 argumento");
      // `&fn`: o argumento nomeia uma função, não é lvalue
      Expr* a0 = c->args[0].get();
      if (a0->kind == ExprKind::Ident) {
        std::string fname = static_cast<IdentExpr*>(a0)->name;
        FunctionDecl* fd = findFuncByNameAnyArity(fname, a0->line);
        if (fd) {
          c->isAddrOfFunc = true;
          c->addrOfTarget = fd;
          c->exprType = Type::makeRawPtr(); // fnptr: 8 bytes, ABI C
          return c->exprType;
        }
      }
      bool prevSupp = uninitWriteSuppress_;
      if (a0->kind == ExprKind::Ident) uninitWriteSuppress_ = true;
      Type targetType = checkExpr(c->args[0].get());
      uninitWriteSuppress_ = prevSupp;
      requireLvalue(c->args[0].get(), "'addr_of'");
      if (a0->kind == ExprKind::Ident) uninitMarkAssigned(static_cast<IdentExpr*>(a0)->name);
      c->isAddrOf = true;
      c->exprType = Type::makePtr(targetType);
      return c->exprType;
    }
    if (ident->name == "move") {
      if (c->args.size() != 1)
        error(c->line, "move() espera exatamente 1 argumento");
      Type at = checkExpr(c->args[0].get());
      if (c->args[0]->kind == ExprKind::Ident) {
        std::string argName = static_cast<IdentExpr*>(c->args[0].get())->name;
        movedVars_.insert(argName);
      }
      c->exprType = at;
      return at;
    }
    if (ident->name == "toString" || ident->name == "__hphl_to_str") {
      // M5: convers�o escalar ? string (usada pela coer��o do '+' e pelo
      // builtin p�blico toString(x)); int/uint/float/bool/char
      if (c->args.size() != 1)
        error(c->line, ident->name + "() espera exatamente 1 argumento");
      Type at = checkExpr(c->args[0].get());
      // v2 (D4): toString(enum) devolve o nome da variante
      if (at.kind == Type::Kind::Enum) {
        int line = c->args[0]->line;
        c->args[0] = makeEnumNameMatch(std::move(c->args[0]), at, line);
        c->isEnumName = true;
        c->exprType = Type::makeString();
        return c->exprType;
      }
      if (at.kind == Type::Kind::String)
        error(c->args[0]->line, ident->name + "() de string � redundante (� string)");
      if (!(at.isInteger() || at.kind == Type::Kind::Float ||
            at.kind == Type::Kind::Bool || at.kind == Type::Kind::Char ||
            at.kind == Type::Kind::UInt))
        error(c->args[0]->line, ident->name + "() aceita apenas int, uint, float, "
                                "bool ou char (M5)");
      if (currentFunction_ && currentFunction_->isNoGc) {
        error(c->line, ident->name + "() (alocação de string no heap gerenciado) não permitido em função [[no_gc]]");
      }
      c->isToStr = true;
      c->exprType = Type::makeString();
      return c->exprType;
    }
    if (ident->name == "clock_ns") {
      // builtin (v0.22.9): relógio de alta resolução em nanossegundos (QPC)
      if (!c->args.empty()) error(c->line, "clock_ns() nao recebe argumentos");
      c->isClockNs = true;
      c->exprType = Type::makeInt(64);
      return c->exprType;
    }
    if (ident->name == "sqrt") {
      // M11-bench: sqrt(x) — sqrtsd no x64, libm no LLVM
      if (c->args.size() != 1)
        error(c->line, "sqrt(x) espera exatamente 1 argumento");
      Type at = checkExpr(c->args[0].get());
      if (!at.isNumeric())
        error(c->line, "sqrt exige número");
      c->isSqrt = true;
      c->exprType = Type::makeFloat(64);
      return c->exprType;
    }
    if (ident->name == "arena_reset") {
      // M11.9 Safety (spec §3): recicla a frame-arena INTEIRA — todos os
      // objetos 'arena' da função ficam dangling; acessos posteriores são
      // rejeitados como USE AFTER FREE
      if (!c->args.empty())
        error(c->line, "arena_reset() não recebe argumentos");
      if (arenaLocals_.empty())
        error(c->line, "arena_reset(): nenhum local 'arena' declarado nesta função");
      c->isArenaReset = true;
      c->exprType = Type::makeVoid();
      arenaFreed_ = arenaLocals_;
      return c->exprType;
    }
    // M12.0: registro declarativo da biblioteca padrão (global) — resolve
    // por nome/arity na tabela; overloads resolvidos pelos tipos dos args
    {
      const auto& tbl = stdBuiltinTable();
      bool nameInTable = false;
      for (auto& b : tbl)
        if (ident->name == b.name && b.params.size() == c->args.size()) {
          nameInTable = true;
          break;
        }
      if (nameInTable) {
        std::vector<SBType> kinds;
        for (auto& a : c->args) {
          Type at = checkExpr(a.get());
          if (at.isInteger() || at.kind == Type::Kind::Enum)
            kinds.push_back(SBType::Int);
          else if (at.kind == Type::Kind::Float)
            kinds.push_back(SBType::Float);
          else if (at.kind == Type::Kind::String)
            kinds.push_back(SBType::Str);
          else if (at.kind == Type::Kind::Ptr) // FFI v2: ponteiro opaco
            kinds.push_back(SBType::Ptr);
          else if (at.kind == Type::Kind::Bool)
            kinds.push_back(SBType::Bool);
          else if (at.kind == Type::Kind::List)
            kinds.push_back(SBType::List);
          else
            kinds.push_back(SBType::Int); // desconhecido: trata como int
        }
        int bi = findStdBuiltin(ident->name, c->args.size(), kinds);
        if (bi < 0)
          error(c->line, "biblioteca padrão: nenhum overload de '" +
                             ident->name + "' aceita estes tipos de argumento");
        const StdBuiltin& sb = stdBuiltinTable()[(size_t)bi];
        c->stdBuiltin = bi;
        c->stdSymbol = sb.symbol;
        switch (sb.ret) {
          case SBType::Int: c->exprType = Type::makeInt(32); break;
          case SBType::Int64: c->exprType = Type::makeInt(64); break;
          case SBType::Float: c->exprType = Type::makeFloat(64); break;
          case SBType::Str: c->exprType = Type::makeString(); break;
          case SBType::Bool: c->exprType = Type::makeBool(); break;
          case SBType::List:
            c->exprType = Type::makeList(Type::makeString());
            break;
          case SBType::ListInt:
            c->exprType = Type::makeList(Type::makeInt(32));
            break;
          case SBType::Void:
            break;
          case SBType::Ptr: c->exprType = Type::makePtr(); break; // FFI v2: handle/ponteiro cru
        }
        return c->exprType;
      }
    }
    // v0.46: metadados de tipo (spec §40) — exigem `reflect Nome;` e são
    // DOBRADOS em compilação (custo zero no executável final)
    if (ident->name == "SizeOf" || ident->name == "sizeof" ||
        ident->name == "AlignOf" || ident->name == "alignof" ||
        ident->name == "FieldCount" ||
        ident->name == "HasField" ||
        ident->name == "FieldOffset" || ident->name == "offsetof") {
      long long val = 0;
      bool handled = false;
      if (ident->name == "SizeOf" || ident->name == "sizeof" ||
          ident->name == "AlignOf" || ident->name == "alignof") {
        if (!c->genericArgs.empty()) {
          Type t = resolveType(c->genericArgs[0], c->line);
          if (t.kind == Type::Kind::Class) {
            auto cit2 = classes_.find(t.name);
            if (cit2 != classes_.end()) {
              if (!cit2->second.decl->reflected && !cit2->second.decl->isLayoutC && !cit2->second.decl->isStruct)
                error(c->line, "'" + t.name + "' não está refletido — use 'reflect " +
                                   t.name + ";' para habilitar metadados");
              layoutClass(cit2->second);
              if (ident->name == "SizeOf" || ident->name == "sizeof") {
                val = cit2->second.size;
              } else {
                if (cit2->second.decl && cit2->second.decl->isPacked) {
                  val = 1;
                } else if (cit2->second.decl && cit2->second.decl->customAlign > 0) {
                  val = cit2->second.decl->customAlign;
                } else {
                  int ma = 1;
                  for (const auto& f : cit2->second.fields) {
                    int fa = typeAlignC(f.second.first);
                    if (fa > ma) ma = fa;
                  }
                  val = ma;
                }
              }
              handled = true;
            }
          } else {
            val = (ident->name == "SizeOf" || ident->name == "sizeof") ? typeSizeC(t) : typeAlignC(t);
            handled = true;
          }
        }
      }
      if (!handled) {
        if (c->args.empty() || (c->args[0]->kind != ExprKind::Ident && c->args[0]->kind != ExprKind::Member))
          error(c->line, ident->name + "() espera o NOME do tipo "
                         "(ex.: " + ident->name + "(Player))");
        std::string tname = static_cast<IdentExpr*>(c->args[0].get())->name;
        if (auto sc = resolveContextualScalarType(tname)) {
          if (ident->name == "SizeOf" || ident->name == "sizeof") val = typeSizeC(*sc);
          else if (ident->name == "AlignOf" || ident->name == "alignof") val = typeAlignC(*sc);
          else error(c->line, ident->name + "() não é suportado para tipo primitivo '" + tname + "'");
          handled = true;
        } else {
          std::string canon = canonicalType(tname, c->line);
          auto cit = classes_.find(canon);
          if (cit == classes_.end()) {
            auto sit = simpleClasses_.find(tname);
            if (sit != simpleClasses_.end() && !sit->second.empty()) {
              cit = classes_.find(sit->second[0]);
            }
          }
          if (cit == classes_.end()) {
            auto eit = enums_.find(canon);
            if (eit == enums_.end()) {
              auto seit = simpleEnums_.find(tname);
              if (seit != simpleEnums_.end() && !seit->second.empty()) {
                eit = enums_.find(seit->second[0]);
              }
            }
            if (eit != enums_.end()) {
              Type et = Type::makeEnum(eit->second->name);
              et.bits = eit->second->hasExplicitBase ? eit->second->baseType.bits : 32;
              if (ident->name == "SizeOf" || ident->name == "sizeof") val = typeSizeC(et);
              else if (ident->name == "AlignOf" || ident->name == "alignof") val = typeAlignC(et);
              else error(c->line, ident->name + "() não é suportado para enum '" + tname + "'");
              handled = true;
            } else {
              error(c->line, "'" + tname + "' não é classe/struct/tipo conhecido");
            }
          } else {
            if (!cit->second.decl->reflected && !cit->second.decl->isLayoutC && !cit->second.decl->isStruct)
              error(c->line, "'" + tname + "' não está refletido — use 'reflect " +
                                 tname + ";' para habilitar metadados");
            ClassInfo& rc = cit->second;
            layoutClass(rc);
            if (ident->name == "SizeOf" || ident->name == "sizeof") {
              if (rc.isTemplate) error(c->line, "'specialize'/'uso concreto' antes: " +
                                                    tname + " é genérica");
              val = rc.size;
            } else if (ident->name == "AlignOf" || ident->name == "alignof") {
              if (rc.decl && rc.decl->isPacked) {
                val = 1;
              } else if (rc.decl && rc.decl->customAlign > 0) {
                val = rc.decl->customAlign;
              } else {
                int ma = 1;
                for (const auto& f : rc.fields) {
                  int fa = typeAlignC(f.second.first);
                  if (fa > ma) ma = fa;
                }
                val = ma;
              }
            } else if (ident->name == "FieldCount") {
              val = (long long)rc.fields.size();
            } else {
              // HasField / FieldOffset / offsetof: 2º arg = nome do campo (string ou ident)
              std::string fname;
              if (c->args.size() == 2 && c->args[1]->kind == ExprKind::StringLit) {
                fname = static_cast<StringLitExpr*>(c->args[1].get())->value;
              } else if (c->args.size() == 2 && c->args[1]->kind == ExprKind::Ident) {
                fname = static_cast<IdentExpr*>(c->args[1].get())->name;
              } else {
                error(c->line, ident->name + "() espera (" + tname +
                                   ", \"nomeDoCampo\") ou (" + tname + ", campo)");
              }
              ClassInfo* fo = findFieldOwner(rc, fname);
              if (!fo) {
                if (ident->name == "HasField") {
                  val = 0;
                } else {
                  error(c->line, "campo '" + fname + "' não existe em '" +
                                     tname + "'");
                }
              } else {
                val = ident->name == "HasField"
                          ? 1
                          : (long long)fo->fields.at(fname).second;
              }
            }
            handled = true;
          }
        }
      }
      c->folded = true;
      c->foldValue = val;
      c->exprType = Type::makeInt(64);
      return c->exprType;
    }
    if (ident->name == "__hphl_str_eq" || ident->name == "__hphl_str_cmp") {
      // builtin de strings (v0.25.0, usado pelos helpers de derive): igualdade
      // de conteúdo e ordem lexicográfica; null é tratado como "" e null==null
      if (c->args.size() != 2)
        error(c->line, ident->name + "() espera exatamente 2 strings");
      for (auto& a : c->args) {
        Type at = checkExpr(a.get());
        if (at.kind != Type::Kind::String)
          error(a->line, ident->name + "() só aceita strings");
      }
      c->isStrEq = ident->name == "__hphl_str_eq";
      c->isStrCmp = ident->name == "__hphl_str_cmp";
      c->exprType = c->isStrEq ? Type::makeBool() : Type::makeInt(64);
      return c->exprType;
    }
    if (ident->name == "assert" || ident->name == "panic") {
      error(ident->line, "'" + ident->name + "' deve ser usado como instrução da linguagem, não como chamada de função");
    }
    // chamada de função global (possivelmente genérica — monomorfização)
    FunctionDecl* fn = nullptr;
    auto git = genericFuncs_.find(ident->name);
    if (git != genericFuncs_.end()) {
      FunctionDecl* tmpl = nullptr;
      for (auto* cand : git->second)
        if (cand->params.size() == c->args.size()) { tmpl = cand; break; }
      if (!tmpl)
        error(c->line, "função genérica '" + ident->name + "' não tem versão com " +
                           std::to_string(c->args.size()) + " argumento(s)");
      std::vector<Type> own;
      if (!c->genericArgs.empty()) {
        for (auto& ga : c->genericArgs) {
          own.push_back(resolveType(ga, c->line));
        }
        fn = genericFunctionInstance(tmpl, own, c->line);
      } else {
        own = inferTypeArgs(tmpl, c->args, c->line);
        fn = genericFunctionInstance(tmpl, own, c->line);
      }
    } else {
      fn = findFunction(ident->name, c->args.size(), c->line);
      if (fn && !c->genericArgs.empty())
        error(c->line, "'" + ident->name + "' não é genérica (remova <...>)");
    }
    if (!fn) error(c->line, "função desconhecida '" + ident->name + "'");
    c->resolved = fn;
    if (currentFunction_ && currentFunction_->isNoGc) {
      if (fn && !fn->isNoGc && !fn->isExtern && !fn->isSynthetic) {
        error(c->line, "chamada à função '" + fn->name + "' sem atributo [[no_gc]] não permitida em função [[no_gc]]");
      }
    }
    if (fn->isDeprecated && !isDeprecationSuppressed()) {
      std::string msg = "'" + fn->name + "' is deprecated";
      if (!fn->deprecatedReason.empty()) msg += ": " + fn->deprecatedReason;
      warn(c->line, msg);
    }
    for (size_t i = 0; i < c->args.size(); i++) {
      if (fn->isVarargs && i >= fn->params.size()) {
        checkExpr(c->args[i].get());
        continue;
      }
      // expected = tipo do parâmetro (permite inferir Some/Ok sem declarar o tipo)
      Type pt = resolveType(fn->params[i]->type, fn->params[i]->line);
      // argumento `out` é ESCRITA (não lê): o Ident do parâmetro 'out' direto
      // não precisa estar atribuído e passa a estar depois da chamada
      std::string outArg = fn->params[i]->byOut ? outDirectName(c->args[i].get()) : "";
      outWriteName_ = outArg;
      bool prevUninitSupp = uninitWriteSuppress_;
      if (fn->params[i]->byOut && c->args[i]->kind == ExprKind::Ident) uninitWriteSuppress_ = true;
      Type at = checkExpr(c->args[i].get(), pt);
      uninitWriteSuppress_ = prevUninitSupp;
      outWriteName_.clear();
      if (fn->params[i]->byOut && c->args[i]->kind == ExprKind::Ident) {
        uninitMarkAssigned(static_cast<IdentExpr*>(c->args[i].get())->name);
      }
      if (fn->params[i]->byOut) {
        if (!isAssignable(at, pt)) {
          error(c->args[i]->line, "incompatibilidade de tipos no argumento 'out' " + std::to_string(i + 1) +
                " da função '" + fn->name + "': esperado variável do tipo '" + typeName(pt) + "', recebido '" + typeName(at) + "'");
        }
      } else if (!isAssignable(pt, at)) {
        std::string tip;
        if (pt.isTypedPtr() && at.isHandle()) {
          tip = "; dica: você passou o handle diretamente; passe o endereço com addr_of(...) ou crie um array.";
        }
        error(c->args[i]->line, "incompatibilidade de tipos no argumento " + std::to_string(i + 1) +
              " da função '" + fn->name + "': esperado '" + typeName(pt) + "', recebido '" + typeName(at) + "'" + tip);
      }
      // checkExpr antes de requireLvalue: resolve flags (enum const, arr.Length,
      // propriedade etc.) que determinam se o argumento é lvalue real
      if (fn->params[i]->byRef || fn->params[i]->byOut)
        requireLvalue(c->args[i].get(),
                      std::string(fn->params[i]->byOut ? "'out'" : "'ref'"));
      if (!outArg.empty()) outMarkAssigned(outArg);
      if (fn->params[i]->byMove) {
        if (c->args[i]->kind == ExprKind::Ident) {
          std::string argName = static_cast<IdentExpr*>(c->args[i].get())->name;
          movedVars_.insert(argName);
        }
      }
    }
    c->exprType = resolveType(fn->returnType, c->line);
    // v0.46 / v2 LANG-V2-003: função `compiletime`/`const` com argumentos constantes → dobra
    if (fn->isCompiletime && !checkingCompiletimeFns_.count(fn) &&
        fn->params.size() == c->args.size()) {
      CtEnv ctEnv(1);
      collectConstCtEnv(ctEnv[0]);
      CtState ctSt;
      std::vector<CtVal> ctArgs;
      bool allConst = true;
      for (size_t i = 0; i < c->args.size(); i++) {
        auto av = evalCtExprV(c->args[i].get(), ctEnv, nullptr, 0, ctSt);
        if (!av) { allConst = false; break; }
        ctArgs.push_back(coerceCtVal(*av, fn->params[i]->type));
      }
      if (allConst) {
        ensureCompiletimeChecked(fn);
        CtState callSt;
        auto v = evalCompiletimeV(fn, ctArgs, 0, callSt);
        if (callSt.fuelExceeded) {
          error(c->line, "função const '" + fn->name +
                         "' excedeu o limite de passos em tempo de compilação (possível loop infinito)");
        }
        if (v) {
          CtVal coerced = coerceCtVal(*v, c->exprType);
          if (coerced.kind == CtVal::Kind::Float) {
            c->folded = true;
            c->foldIsFloat = true;
            c->foldFloat = coerced.d;
          } else if (coerced.kind == CtVal::Kind::Str) {
            c->folded = true;
            c->foldIsStr = true;
            c->foldStr = coerced.s;
          } else if (coerced.kind == CtVal::Kind::Int ||
                     coerced.kind == CtVal::Kind::Bool) {
            c->folded = true;
            c->foldValue = coerced.i;
          } else if (coerced.kind == CtVal::Kind::UInt) {
            c->folded = true;
            c->foldValue = (long long)coerced.u;
          }
        }
      }
    }
    if (fn->isAsync) {
      // função async: a chamada devolve task<T> e o corpo roda numa thread
      // (site de spawn no codegen); `await F()` / `t.Wait()` esperam
      c->isAsyncCall = true;
      c->exprType = Type::makeTask(c->exprType);
    }
    return c->exprType;
  }

  if (c->callee->kind == ExprKind::OptMember) {
    // `e?.metodo(args)` (spec §12): executa o método só se e != null;
    // resultado: referência (null-merged), Option<T> (None) ou void (skip)
    auto om = static_cast<OptMemberExpr*>(c->callee.get());
    Type objType = checkExpr(om->object.get());
    if (objType.kind != Type::Kind::Class)
      error(om->line, "'?.' exige referência de classe (nullable)");
    auto& ci = classes_[objType.name];
    FunctionDecl* m = findMethod(ci, om->member, c->args.size());
    if (!m)
      error(c->line, "método '" + om->member + "' não encontrado em '" +
                         objType.name + "'");
    {
      // v0.46: visibilidade private/protected
      auto mo = classes_.find(m->ownerClass);
      if (mo != classes_.end() && !canAccessMember(mo->second, m->access))
        error(c->line, "método '" + om->member + "' de '" + objType.name +
                           "' não é acessível aqui (" +
                           (m->access == Access::Private ? "privado" : "protegido") +
                           ")");
    }
    om->isField = false;
    om->resolved = m;
    if (m->isDeprecated && !isDeprecationSuppressed()) {
      std::string msg = "'" + m->name + "' is deprecated";
      if (!m->deprecatedReason.empty()) msg += ": " + m->deprecatedReason;
      warn(c->line, msg);
    }
    if (m->params.size() != c->args.size())
      error(c->line, "métodos com parâmetros opcionais ainda não são suportados com '?.'");
    for (size_t i = 0; i < c->args.size(); i++) {
      Type pt = resolveType(m->params[i]->type, m->params[i]->line);
      std::string outArg = m->params[i]->byOut ? outDirectName(c->args[i].get()) : "";
      outWriteName_ = outArg;
      bool prevUninitSupp = uninitWriteSuppress_;
      if (m->params[i]->byOut && c->args[i]->kind == ExprKind::Ident) uninitWriteSuppress_ = true;
      checkExpr(c->args[i].get(), pt);
      uninitWriteSuppress_ = prevUninitSupp;
      outWriteName_.clear();
      if (m->params[i]->byOut && c->args[i]->kind == ExprKind::Ident) {
        uninitMarkAssigned(static_cast<IdentExpr*>(c->args[i].get())->name);
      }
      if (m->params[i]->byRef || m->params[i]->byOut)
        requireLvalue(c->args[i].get(),
                      std::string(m->params[i]->byOut ? "'out'" : "'ref'"));
      if (!outArg.empty()) outMarkAssigned(outArg);
      if (m->params[i]->byMove) {
        if (c->args[i]->kind == ExprKind::Ident) {
          std::string argName = static_cast<IdentExpr*>(c->args[i].get())->name;
          movedVars_.insert(argName);
        }
      }
    }
    Type rt = resolveType(m->returnType, c->line);
    if (rt.kind == Type::Kind::Void)
      c->exprType = Type::makeVoid();
    else if (rt.kind == Type::Kind::Class || rt.kind == Type::Kind::String)
      c->exprType = rt; // referência null-merged
    else
      c->exprType = Type::makeOption(rt);
    return c->exprType;
  }

  if (c->callee->kind == ExprKind::Member) {
    auto mem = static_cast<MemberExpr*>(c->callee.get());
    // M10 (v0.44): `base.Metodo(...)` — resolve na BASE da classe corrente
    // (estático, sem dispatch virtual); o receiver implícito é `this`
    if (mem->isBaseCall) {
      if (!currentFunction_ || currentFunction_->ownerClass.empty())
        error(c->line, "'base.' só pode ser usado dentro de métodos de classe");
      std::string owner = currentFunction_->ownerClass;
      auto cit = classes_.find(owner);
      if (cit != classes_.end() && cit->second.base.empty())
        error(c->line, "'" + owner + "' não possui classe base");
      FunctionDecl* m = nullptr;
      if (cit != classes_.end()) {
        auto bit = classes_.find(cit->second.base);
        if (bit != classes_.end())
          m = findMethod(bit->second, mem->member, c->args.size(), c->line);
      }
      if (!m)
        error(c->line, "método '" + mem->member + "' não encontrado na base de '" +
                           owner + "'");
      if (m->isAbstract || !m->body)
        error(c->line, "não é possível chamar método abstract '" + mem->member + "' via 'base.'");
      {
        // v0.46: `base.Metodo()` respeita a visibilidade na base (privado
        // da base continua inacessível; protegido é permitido na derivada)
        auto mo = classes_.find(m->ownerClass);
        if (mo != classes_.end() && !canAccessMember(mo->second, m->access))
          error(c->line, "método '" + mem->member + "' da base não é acessível aqui (" +
                             (m->access == Access::Private ? "privado" : "protegido") +
                             ")");
      }
      c->resolved = m;
    if (currentFunction_ && currentFunction_->isNoGc) {
      if (m && !m->isNoGc && !m->isExtern && !m->isSynthetic) {
        error(c->line, "chamada ao método '" + m->name + "' sem atributo [[no_gc]] não permitida em função [[no_gc]]");
      }
    }
      if (currentFunction_ && currentFunction_->isNoGc) {
        if (m && !m->isNoGc && !m->isExtern && !m->isSynthetic) {
          error(c->line, "chamada ao método '" + m->name + "' sem atributo [[no_gc]] não permitida em função [[no_gc]]");
        }
      }
      if (m->isDeprecated && !isDeprecationSuppressed()) {
        std::string msg = "'" + m->name + "' is deprecated";
        if (!m->deprecatedReason.empty()) msg += ": " + m->deprecatedReason;
        warn(c->line, msg);
      }
      c->isBaseCall = true;
      for (auto& a : c->args) checkExpr(a.get());
      c->exprType = resolveType(m->returnType, c->line);
      return c->exprType;
    }
    Type objType = checkExpr(mem->object.get());
    // M11.7: chamada de método em possivelmente-null
    checkNullDeref(mem->object.get(), objType, c->line);
    // M11.9: método em objeto de arena resetada
    checkArenaUaf(mem->object.get(), c->line);
    // M11.8: TOCTOU — método em objeto com leitura sob lock vencida
    noteLockAccess(mem->object.get(), c->line);
    if (objType.kind == Type::Kind::Module) {
      FunctionDecl* f = moduleFunction(objType.name, mem->member, c->args.size(), c->line);
      if (!f) {
        if (objType.name == "std" || objType.name.rfind("std.", 0) == 0) {
          std::vector<SBType> kinds;
          for (auto& a : c->args) {
            Type at = checkExpr(a.get());
            if (at.isInteger()) kinds.push_back(SBType::Int);
            else if (at.kind == Type::Kind::Float) kinds.push_back(SBType::Float);
            else if (at.kind == Type::Kind::String) kinds.push_back(SBType::Str);
            else if (at.kind == Type::Kind::Ptr) kinds.push_back(SBType::Ptr); // FFI v2
            else if (at.kind == Type::Kind::Bool) kinds.push_back(SBType::Bool);
            else if (at.kind == Type::Kind::List) kinds.push_back(SBType::List);
            else kinds.push_back(SBType::Int);
          }
          int bi = findStdBuiltin(mem->member, c->args.size(), kinds);
          if (bi >= 0) {
            const StdBuiltin& sb = stdBuiltinTable()[(size_t)bi];
            c->stdBuiltin = bi;
            c->stdSymbol = sb.symbol;
            switch (sb.ret) {
              case SBType::Int: c->exprType = Type::makeInt(32); break;
              case SBType::Int64: c->exprType = Type::makeInt(64); break;
              case SBType::Float: c->exprType = Type::makeFloat(64); break;
              case SBType::Str: c->exprType = Type::makeString(); break;
              case SBType::Bool: c->exprType = Type::makeBool(); break;
              case SBType::List: c->exprType = Type::makeList(Type::makeString()); break;
              case SBType::ListInt: c->exprType = Type::makeList(Type::makeInt(32)); break;
              case SBType::Void: break;
              case SBType::Ptr: c->exprType = Type::makePtr(); break;
            }
            return c->exprType;
          }
        }
        error(c->line, "função '" + mem->member + "' não existe no módulo '" +
                           objType.name + "'");
      }
      c->resolved = f;
      if (f->isDeprecated && !isDeprecationSuppressed()) {
        std::string msg = "'" + f->name + "' is deprecated";
        if (!f->deprecatedReason.empty()) msg += ": " + f->deprecatedReason;
        warn(c->line, msg);
      }
      c->isModuleCall = true;
      for (size_t i = 0; i < c->args.size(); i++) {
        if (f->isVarargs && i >= f->params.size()) {
          checkExpr(c->args[i].get());
          continue;
        }
        Type pt = resolveType(f->params[i]->type, f->params[i]->line);
        std::string outArg = f->params[i]->byOut ? outDirectName(c->args[i].get()) : "";
        outWriteName_ = outArg;
        bool prevUninitSupp = uninitWriteSuppress_;
        if (f->params[i]->byOut && c->args[i]->kind == ExprKind::Ident) uninitWriteSuppress_ = true;
        Type at = checkExpr(c->args[i].get(), pt);
        uninitWriteSuppress_ = prevUninitSupp;
        outWriteName_.clear();
        if (f->params[i]->byOut && c->args[i]->kind == ExprKind::Ident) {
          uninitMarkAssigned(static_cast<IdentExpr*>(c->args[i].get())->name);
        }
        if (f->params[i]->byOut) {
          if (!isAssignable(at, pt)) {
            error(c->args[i]->line, "incompatibilidade de tipos no argumento 'out' " + std::to_string(i + 1) +
                  " da função '" + f->name + "': esperado variável do tipo '" + typeName(pt) + "', recebido '" + typeName(at) + "'");
          }
        } else if (!isAssignable(pt, at)) {
          std::string tip;
          if (pt.isTypedPtr() && at.isHandle()) {
            tip = "; dica: você passou o handle diretamente; passe o endereço com addr_of(...) ou crie um array.";
          }
          error(c->args[i]->line, "incompatibilidade de tipos no argumento " + std::to_string(i + 1) +
                " da função '" + f->name + "': esperado '" + typeName(pt) + "', recebido '" + typeName(at) + "'" + tip);
        }
        if (f->params[i]->byRef || f->params[i]->byOut)
          requireLvalue(c->args[i].get(),
                        std::string(f->params[i]->byOut ? "'out'" : "'ref'"));
        if (!outArg.empty()) outMarkAssigned(outArg);
        if (f->params[i]->byMove) {
        if (c->args[i]->kind == ExprKind::Ident) {
          std::string argName = static_cast<IdentExpr*>(c->args[i].get())->name;
          movedVars_.insert(argName);
        }
      }
      }
      c->exprType = resolveType(f->returnType, c->line);
      return c->exprType;
    }
    if (objType.kind == Type::Kind::String) {
      std::string m = mem->member;
      std::string biName = "";
      Type retType = Type::makeString();
      if (m == "Length") {
        if (!c->args.empty()) error(c->line, "string.Length() nao recebe argumentos");
        biName = "str_len";
        retType = Type::makeInt(32);
      } else if (m == "Substring" || m == "Substr") {
        if (c->args.size() == 1) {
          auto nLit = std::make_unique<IntLitExpr>();
          nLit->line = c->line;
          nLit->value = -1LL;
          nLit->exprType = Type::makeInt(32);
          c->args.push_back(std::move(nLit));
        } else if (c->args.size() != 2) {
          error(c->line, "string.Substring exige 1 ou 2 argumentos (start [, len])");
        }
        checkExpr(c->args[0].get(), Type::makeInt(32));
        checkExpr(c->args[1].get(), Type::makeInt(32));
        biName = "sub_str";
        retType = Type::makeString();
      } else if (m == "Contains") {
        if (c->args.size() != 1) error(c->line, "string.Contains exige 1 argumento");
        checkExpr(c->args[0].get(), Type::makeString());
        biName = "contains";
        retType = Type::makeBool();
      } else if (m == "IndexOf" || m == "indexOf") {
        if (c->args.size() != 1) error(c->line, "string.IndexOf exige 1 argumento");
        checkExpr(c->args[0].get(), Type::makeString());
        biName = "index_of";
        retType = Type::makeInt(32);
      } else if (m == "LastIndexOf" || m == "lastIndexOf") {
        if (c->args.size() != 1) error(c->line, "string.LastIndexOf exige 1 argumento");
        checkExpr(c->args[0].get(), Type::makeString());
        biName = "last_index_of";
        retType = Type::makeInt(32);
      } else if (m == "StartsWith" || m == "startsWith") {
        if (c->args.size() != 1) error(c->line, "string.StartsWith exige 1 argumento");
        checkExpr(c->args[0].get(), Type::makeString());
        biName = "starts_with";
        retType = Type::makeBool();
      } else if (m == "EndsWith" || m == "endsWith") {
        if (c->args.size() != 1) error(c->line, "string.EndsWith exige 1 argumento");
        checkExpr(c->args[0].get(), Type::makeString());
        biName = "ends_with";
        retType = Type::makeBool();
      } else if (m == "Trim") {
        if (!c->args.empty()) error(c->line, "string.Trim() nao recebe argumentos");
        biName = "trim";
        retType = Type::makeString();
      } else if (m == "ToUpper" || m == "toUpper" || m == "UpCase") {
        if (!c->args.empty()) error(c->line, "string.ToUpper() nao recebe argumentos");
        biName = "up_case";
        retType = Type::makeString();
      } else if (m == "ToLower" || m == "toLower" || m == "DownCase") {
        if (!c->args.empty()) error(c->line, "string.ToLower() nao recebe argumentos");
        biName = "down_case";
        retType = Type::makeString();
      } else if (m == "Replace") {
        if (c->args.size() != 2) error(c->line, "string.Replace exige 2 argumentos (antigo, novo)");
        checkExpr(c->args[0].get(), Type::makeString());
        checkExpr(c->args[1].get(), Type::makeString());
        biName = "replace";
        retType = Type::makeString();
      } else if (m == "Split") {
        if (c->args.size() != 1) error(c->line, "string.Split exige 1 argumento (delimitador)");
        checkExpr(c->args[0].get(), Type::makeString());
        biName = "split";
        retType = Type::makeList(Type::makeString());
      } else if (m == "CharAt" || m == "charAt") {
        if (c->args.size() != 1) error(c->line, "string.CharAt exige 1 argumento (indice)");
        checkExpr(c->args[0].get(), Type::makeInt(32));
        biName = "char_at";
        retType = Type::makeString();
      } else if (m == "CharCodeAt" || m == "charCodeAt" || m == "Ord") {
        if (c->args.empty()) {
          auto nLit = std::make_unique<IntLitExpr>();
          nLit->line = c->line;
          nLit->value = 0LL;
          nLit->exprType = Type::makeInt(32);
          c->args.push_back(std::move(nLit));
        } else if (c->args.size() == 1) {
          checkExpr(c->args[0].get(), Type::makeInt(32));
        } else {
          error(c->line, "string.CharCodeAt exige 0 ou 1 argumento");
        }
        biName = "ord";
        retType = Type::makeInt(32);
      } else if (m == "PadLeft") {
        if (c->args.size() != 2) error(c->line, "string.PadLeft exige 2 argumentos (tamanho, preenchimento)");
        checkExpr(c->args[0].get(), Type::makeInt(32));
        checkExpr(c->args[1].get(), Type::makeString());
        biName = "padLeft";
        retType = Type::makeString();
      } else if (m == "PadRight") {
        if (c->args.size() != 2) error(c->line, "string.PadRight exige 2 argumentos (tamanho, preenchimento)");
        checkExpr(c->args[0].get(), Type::makeInt(32));
        checkExpr(c->args[1].get(), Type::makeString());
        biName = "padRight";
        retType = Type::makeString();
      } else {
        error(c->line, "string nao possui metodo '" + m + "'");
      }

      std::vector<SBType> kinds;
      kinds.push_back(SBType::Str);
      for (size_t a = 0; a < c->args.size(); ++a) {
        Type at = c->args[a]->exprType;
        if (at.isInteger()) kinds.push_back(SBType::Int);
        else if (at.kind == Type::Kind::Float) kinds.push_back(SBType::Float);
        else if (at.kind == Type::Kind::String) kinds.push_back(SBType::Str);
        else if (at.kind == Type::Kind::Bool) kinds.push_back(SBType::Bool);
        else kinds.push_back(SBType::Int);
      }
      int bi = findStdBuiltin(biName, kinds.size(), kinds);
      if (bi < 0) {
        error(c->line, "builtin correspondente a string." + m + " nao encontrado");
      }
      const StdBuiltin& sb = stdBuiltinTable()[(size_t)bi];
      c->stdBuiltin = bi;
      c->stdSymbol = sb.symbol;
      c->isStringMethod = true;
      c->exprType = retType;
      return c->exprType;
    }
    if (objType.kind == Type::Kind::List) {
      if (mem->member == "Add") {
        if (currentFunction_ && currentFunction_->isNoGc) {
          error(c->line, "list.Add (pode realocar buffer no heap gerenciado) não permitido em função [[no_gc]]");
        }
        if (c->args.size() != 1) {
          error(c->line, "list.Add exige 1 argumento (valor)");
        }
        Type et = checkExpr(c->args[0].get(), *objType.elem);
        if (!isAssignable(*objType.elem, et)) {
          error(c->line, "tipo do argumento de Add incompatível com o elemento do list");
        }
        // v2 MEM-009: impedir escape de referencia escopada/stack Span em list.Add
        if (!c->args.empty()) {
          auto orig = exprScopedOriginForTarget(c->args[0].get(), *objType.elem);
          if (orig.origin != EscapeOrigin::None) {
            reportEscapeError(c->line, orig, "armazenamento em list");
          }
        }
        c->isListAdd = true;
        c->exprType = Type::makeVoid();
        return c->exprType;
      } else if (mem->member == "Pop") {
        if (c->args.size() != 0) {
          error(c->line, "list.Pop não recebe argumentos");
        }
        c->isListPop = true;
        c->exprType = *objType.elem;
        return c->exprType;
      } else if (mem->member == "Slice") {
        if (c->args.size() != 2) {
          error(c->line, "list.Slice exige 2 argumentos (start, len)");
        }
        if ((isStructType(*objType.elem) && !isContiguousStruct(*objType.elem)) ||
            listElemSizeOf(*objType.elem) != spanElemStrideOf(*objType.elem)) {
          error(c->line, "fatiamento (Slice) não suportado em list<struct> não-POD (elementos são boxed); use struct POD plano ou copie para array");
        }
        Type t1 = checkExpr(c->args[0].get(), Type::makeInt(32));
        Type t2 = checkExpr(c->args[1].get(), Type::makeInt(32));
        if (!t1.isInteger() || !t2.isInteger()) {
          error(c->line, "argumentos de list.Slice devem ser inteiros");
        }
        c->isSpanSlice = true;
        c->exprType = Type::makeSpan(*objType.elem);
        return c->exprType;
      }
      error(c->line, "list possui apenas 'Add(x)', 'Pop()' e 'Slice(start, len)' como métodos");
    }
    if (objType.kind == Type::Kind::Array) {
      if (mem->member == "Slice") {
        if (c->args.size() != 2) {
          error(c->line, "array.Slice exige 2 argumentos (start, len)");
        }
        Type t1 = checkExpr(c->args[0].get(), Type::makeInt(32));
        Type t2 = checkExpr(c->args[1].get(), Type::makeInt(32));
        if (!t1.isInteger() || !t2.isInteger()) {
          error(c->line, "argumentos de array.Slice devem ser inteiros");
        }
        c->isSpanSlice = true;
        c->exprType = Type::makeSpan(*objType.elem);
        return c->exprType;
      }
      error(c->line, "arrays possuem apenas 'Slice(start, len)' como método");
    }
    if (objType.kind == Type::Kind::Span) {
      if (mem->member == "Slice") {
        if (c->args.size() != 2) {
          error(c->line, "span.Slice exige 2 argumentos (start, len)");
        }
        Type t1 = checkExpr(c->args[0].get(), Type::makeInt(32));
        Type t2 = checkExpr(c->args[1].get(), Type::makeInt(32));
        if (!t1.isInteger() || !t2.isInteger()) {
          error(c->line, "argumentos de span.Slice devem ser inteiros");
        }
        c->isSpanSlice = true;
        c->exprType = objType;
        return c->exprType;
      }
      error(c->line, "span possui apenas 'Slice(start, len)' como método");
    }
    if (objType.kind == Type::Kind::Map) {
      if (mem->member == "Put") {
        if (currentFunction_ && currentFunction_->isNoGc) {
          error(c->line, "map.Put (pode realocar tabela no heap gerenciado) não permitido em função [[no_gc]]");
        }
        if (c->args.size() != 2) error(c->line, "map.Put exige 2 argumentos (chave, valor)");
        Type kt = checkExpr(c->args[0].get(), *objType.elem);
        Type vt = checkExpr(c->args[1].get(), *objType.elem2);
        if (!isAssignable(*objType.elem, kt)) error(c->line, "tipo da chave incompatível com o map");
        if (!isAssignable(*objType.elem2, vt)) error(c->line, "tipo do valor incompatível com o map");
        // v2 MEM-009: impedir escape de referencia escopada/stack Span em map.Put
        if (c->args.size() >= 2) {
          auto orig = exprScopedOriginForTarget(c->args[1].get(), *objType.elem2);
          if (orig.origin != EscapeOrigin::None) {
            reportEscapeError(c->line, orig, "armazenamento em map");
          }
        }
        c->isMapPut = true;
        c->exprType = Type::makeVoid();
        return c->exprType;
      } else if (mem->member == "Get") {
        if (c->args.size() != 1) error(c->line, "map.Get exige 1 argumento (chave)");
        Type kt = checkExpr(c->args[0].get(), *objType.elem);
        if (!isAssignable(*objType.elem, kt)) error(c->line, "tipo da chave incompatível com o map");
        c->isMapGet = true;
        c->exprType = *objType.elem2;
        return c->exprType;
      } else if (mem->member == "Contains") {
        if (c->args.size() != 1) error(c->line, "map.Contains exige 1 argumento (chave)");
        Type kt = checkExpr(c->args[0].get(), *objType.elem);
        if (!isAssignable(*objType.elem, kt)) error(c->line, "tipo da chave incompatível com o map");
        c->isMapContains = true;
        c->exprType = Type::makeBool();
        return c->exprType;
      } else if (mem->member == "Remove") {
        if (c->args.size() != 1) error(c->line, "map.Remove exige 1 argumento (chave)");
        Type kt = checkExpr(c->args[0].get(), *objType.elem);
        if (!isAssignable(*objType.elem, kt)) error(c->line, "tipo da chave incompatível com o map");
        c->isMapRemove = true;
        c->exprType = Type::makeBool();
        return c->exprType;
      } else if (mem->member == "Clear") {
        if (!c->args.empty()) error(c->line, "map.Clear não aceita argumentos");
        c->isMapClear = true;
        c->exprType = Type::makeVoid();
        return c->exprType;
      } else {
        error(c->line, "map não possui método '" + mem->member + "' (use Put, Get, Contains, Remove, Clear, Length)");
      }
    }
    if (objType.kind == Type::Kind::Set) {
      if (mem->member == "Add") {
        if (currentFunction_ && currentFunction_->isNoGc) {
          error(c->line, "set.Add (pode realocar tabela no heap gerenciado) não permitido em função [[no_gc]]");
        }
        if (c->args.size() != 1) error(c->line, "set.Add exige 1 argumento (elemento)");
        Type et = checkExpr(c->args[0].get(), *objType.elem);
        if (!isAssignable(*objType.elem, et)) error(c->line, "tipo do elemento incompatível com o set");
        auto orig = exprScopedOriginForTarget(c->args[0].get(), *objType.elem);
        if (orig.origin != EscapeOrigin::None) {
          reportEscapeError(c->line, orig, "armazenamento em set");
        }
        c->isSetAdd = true;
        c->exprType = Type::makeBool();
        return c->exprType;
      } else if (mem->member == "Contains") {
        if (c->args.size() != 1) error(c->line, "set.Contains exige 1 argumento (elemento)");
        Type et = checkExpr(c->args[0].get(), *objType.elem);
        if (!isAssignable(*objType.elem, et)) error(c->line, "tipo do elemento incompatível com o set");
        c->isSetContains = true;
        c->exprType = Type::makeBool();
        return c->exprType;
      } else if (mem->member == "Remove") {
        if (c->args.size() != 1) error(c->line, "set.Remove exige 1 argumento (elemento)");
        Type et = checkExpr(c->args[0].get(), *objType.elem);
        if (!isAssignable(*objType.elem, et)) error(c->line, "tipo do elemento incompatível com o set");
        c->isSetRemove = true;
        c->exprType = Type::makeBool();
        return c->exprType;
      } else if (mem->member == "Clear") {
        if (!c->args.empty()) error(c->line, "set.Clear não aceita argumentos");
        c->isSetClear = true;
        c->exprType = Type::makeVoid();
        return c->exprType;
      } else {
        error(c->line, "set não possui método '" + mem->member + "' (use Add, Contains, Remove, Clear, Length)");
      }
    }
    if (objType.kind == Type::Kind::Task) {
      if (mem->member == "Wait") {
        if (!c->args.empty()) {
          error(c->line, "task.Wait() não aceita argumentos");
        }
        c->isWait = true;
        c->exprType = objType.elem ? *objType.elem : Type::makeVoid();
        return c->exprType;
      }
      if (mem->member == "Cancel") {
        if (!c->args.empty()) {
          error(c->line, "task.Cancel() não aceita argumentos");
        }
        c->isTaskCancel = true;
        c->exprType = Type::makeVoid();
        return c->exprType;
      }
      error(c->line, "task possui apenas 'Wait()' e 'Cancel()' como métodos");
    }
    if (objType.kind == Type::Kind::Channel) {
      // `ch.Send(x)` / `ch.Receive()` (spec §10, M2): runtime, não é método
      if (mem->member == "Send") {
        if (c->args.size() != 1) {
          error(c->line, "channel.Send(x) espera exatamente 1 argumento");
        }
        Type et = checkExpr(c->args[0].get(), *objType.elem);
        if (!isAssignable(*objType.elem, et)) {
          error(c->line, "tipo do argumento de Send incompatível com o elemento do channel");
        }
        c->isChannelSend = true;
        c->exprType = Type::makeVoid();
        return c->exprType;
      }
      if (mem->member == "Receive") {
        if (!c->args.empty()) {
          error(c->line, "channel.Receive() não aceita argumentos");
        }
        c->isChannelReceive = true;
        c->exprType = objType.elem ? *objType.elem : Type::makeVoid();
        return c->exprType;
      }
      error(c->line, "channel possui apenas 'Send(x)' e 'Receive()' como métodos");
    }
    if (objType.kind == Type::Kind::Mutex) {
      // `m.Lock()` / `m.Unlock()` (v0.24.0): exclusão mútua por handle de runtime
      if (mem->member == "Lock") c->primOp = CallExpr::PrimOp::MutexLock;
      else if (mem->member == "Unlock") c->primOp = CallExpr::PrimOp::MutexUnlock;
      else error(c->line, "mutex possui apenas 'Lock()' e 'Unlock()' como métodos");
      if (!c->args.empty())
        error(c->line, "método de mutex não aceita argumentos");
      c->exprType = Type::makeVoid();
      return c->exprType;
    }
    if (objType.kind == Type::Kind::Semaphore) {
      // `s.Wait()` (decrementa; bloqueia em 0) / `s.Signal()` (incrementa)
      if (mem->member == "Wait") c->primOp = CallExpr::PrimOp::SemaphoreWait;
      else if (mem->member == "Signal") c->primOp = CallExpr::PrimOp::SemaphoreSignal;
      else error(c->line, "semaphore possui apenas 'Wait()' e 'Signal()' como métodos");
      if (!c->args.empty())
        error(c->line, "método de semaphore não aceita argumentos");
      c->exprType = Type::makeVoid();
      return c->exprType;
    }
    if (objType.kind == Type::Kind::Event) {
      // `e.Set()` (acende), `e.Reset()` (apaga), `e.Wait()` (bloqueia até aceso)
      if (mem->member == "Wait") c->primOp = CallExpr::PrimOp::EventWait;
      else if (mem->member == "Set") c->primOp = CallExpr::PrimOp::EventSet;
      else if (mem->member == "Reset") c->primOp = CallExpr::PrimOp::EventReset;
      else error(c->line, "event possui apenas 'Wait()', 'Set()' e 'Reset()' como métodos");
      if (!c->args.empty())
        error(c->line, "método de event não aceita argumentos");
      c->exprType = Type::makeVoid();
      return c->exprType;
    }
    if (objType.kind == Type::Kind::Barrier) {
      // `b.Wait()` (bloqueia até N participantes chegarem; depois libera todos)
      if (mem->member == "Wait") c->primOp = CallExpr::PrimOp::BarrierWait;
      else error(c->line, "barrier possui apenas 'Wait()' como método");
      if (!c->args.empty())
        error(c->line, "método de barrier não aceita argumentos");
      c->exprType = Type::makeVoid();
      return c->exprType;
    }
    if (objType.kind == Type::Kind::Option) {
      if (mem->member == "is_some" || mem->member == "IsSome") {
        if (!c->args.empty()) error(c->line, "Option.is_some() não aceita argumentos");
        c->isOptionIsSome = true;
        c->exprType = Type::makeBool();
        return c->exprType;
      }
      if (mem->member == "is_none" || mem->member == "IsNone") {
        if (!c->args.empty()) error(c->line, "Option.is_none() não aceita argumentos");
        c->isOptionIsNone = true;
        c->exprType = Type::makeBool();
        return c->exprType;
      }
      if (mem->member == "unwrap") {
        if (!c->args.empty()) error(c->line, "Option.unwrap() não aceita argumentos");
        c->isOptionUnwrap = true;
        c->exprType = objType.elem ? *objType.elem : Type::makeVoid();
        return c->exprType;
      }
      if (mem->member == "unwrap_or") {
        if (c->args.size() != 1) error(c->line, "Option.unwrap_or(default) exige 1 argumento");
        Type expectedElem = objType.elem ? *objType.elem : Type::makeVoid();
        Type dt = checkExpr(c->args[0].get(), expectedElem);
        if (!isAssignable(expectedElem, dt))
          error(c->args[0]->line, "tipo do valor padrão incompatível com o tipo da Option");
        c->isOptionUnwrapOr = true;
        c->exprType = expectedElem;
        return c->exprType;
      }
      error(c->line, "Option possui apenas 'is_some()', 'is_none()', 'unwrap()' e 'unwrap_or(default)' como métodos");
    }
    if (objType.kind == Type::Kind::Result) {
      if (mem->member == "is_ok" || mem->member == "IsOk") {
        if (!c->args.empty()) error(c->line, "Result.is_ok() não aceita argumentos");
        c->isResultIsOk = true;
        c->exprType = Type::makeBool();
        return c->exprType;
      }
      if (mem->member == "is_err" || mem->member == "IsErr" ||
          mem->member == "is_error" || mem->member == "IsError") {
        if (!c->args.empty()) error(c->line, "Result.is_err() não aceita argumentos");
        c->isResultIsErr = true;
        c->exprType = Type::makeBool();
        return c->exprType;
      }
      if (mem->member == "unwrap") {
        if (!c->args.empty()) error(c->line, "Result.unwrap() não aceita argumentos");
        c->isResultUnwrap = true;
        c->exprType = objType.elem ? *objType.elem : Type::makeVoid();
        return c->exprType;
      }
      if (mem->member == "unwrap_err" || mem->member == "UnwrapErr") {
        if (!c->args.empty()) error(c->line, "Result.unwrap_err() não aceita argumentos");
        c->isResultUnwrapErr = true;
        c->exprType = objType.elem2 ? *objType.elem2 : Type::makeVoid();
        return c->exprType;
      }
      if (mem->member == "unwrap_or") {
        if (c->args.size() != 1) error(c->line, "Result.unwrap_or(default) exige 1 argumento");
        if (objType.elem && objType.elem->kind == Type::Kind::Void)
          error(c->line, "unwrap_or não é suportado para Result<void, E>");
        Type expectedElem = objType.elem ? *objType.elem : Type::makeVoid();
        Type dt = checkExpr(c->args[0].get(), expectedElem);
        if (!isAssignable(expectedElem, dt))
          error(c->args[0]->line, "tipo do valor padrão incompatível com o tipo do Result");
        c->isResultUnwrapOr = true;
        c->exprType = expectedElem;
        return c->exprType;
      }
      error(c->line, "Result possui apenas 'is_ok()', 'is_err()', 'unwrap()', 'unwrap_err()' e 'unwrap_or(default)' como métodos");
    }
    if (objType.kind == Type::Kind::Enum) {
      // `NetworkState.Connected(3)` / `Mod.State.Loading(path, n)`: constrói célula
      auto* en = enums_[objType.name];
      int idx = findEnumEntry(en, mem->member);
      if (idx < 0) {
        // `e.Serialize()` �?? enum com derive Serializable �?? inteiro (tag)
        if (mem->member == "Serialize" && c->args.empty() &&
            derived(objType.name, "Serializable")) {
          c->isSerialize = true;
          c->serializeEnum = objType.name;
          c->exprType = Type::makeInt(64);
          return c->exprType;
        }
        // `Enum.FromInt(n)` �?? enum simples �?? Option<Enum> (Some/None)
        if (mem->member == "FromInt" && c->args.size() == 1) {
          // Enum rico: o indice nao basta para construir a variante (falta
          // o payload). Antes isto compilava e gerava uma celula de Option
          // com o inteiro no lugar do payload — o `Some(q)` seguinte lia um
          // ponteiro invalido.
          if (isRichEnum(objType.name))
            error(c->line, "'" + objType.name + ".FromInt' não é suportado: " +
                               "o enum tem variantes com dados e um índice não " +
                               "basta para construí-las");
          Type at = checkExpr(c->args[0].get());
          if (!at.isInteger())
            error(c->args[0]->line,
                  "'FromInt' exige argumento inteiro (índice da variante)");
          c->isFromInt = true;
          c->fromIntEnum = objType.name;
          c->exprType = Type::makeOption(objType);
          return c->exprType;
        }
        // `Enum.FromString(s)` — enum simples — Option<Enum> (Some/None)
        if (mem->member == "FromString" && c->args.size() == 1) {
          if (isRichEnum(objType.name))
            error(c->line, "'" + objType.name + ".FromString' não é suportado: " +
                               "o enum tem variantes com dados e uma string não " +
                               "basta para construí-las");
          Type at = checkExpr(c->args[0].get());
          if (at.kind != Type::Kind::String)
            error(c->args[0]->line,
                  "'FromString' exige argumento string (nome da variante)");
          int line = c->line;
          c->args[0] = makeEnumFromStringMatch(std::move(c->args[0]), objType, line);
          c->isEnumName = true;
          c->exprType = Type::makeOption(objType);
          return c->exprType;
        }
        // `e.Name()` / `e.ToString()` — enum (simples ou rico) — string com nome da variante
        if ((mem->member == "Name" || mem->member == "ToString") && c->args.empty()) {
          int line = c->line;
          auto matchExpr = makeEnumNameMatch(std::move(mem->object), objType, line);
          c->args.push_back(std::move(matchExpr));
          c->isEnumName = true;
          c->exprType = Type::makeString();
          return c->exprType;
        }
        // `Enum.Names()` — enum (simples ou rico) — array de strings com todos os nomes de variantes
        if (mem->member == "Names" && c->args.empty()) {
          int line = c->line;
          auto arr = std::make_unique<ArrayLitExpr>();
          arr->line = line;
          for (auto& entry : en->entries) {
            auto s = std::make_unique<StringLitExpr>();
            s->line = line;
            s->value = entry.name;
            s->exprType = Type::makeString();
            arr->elements.push_back(std::move(s));
          }
          arr->exprType = Type::makeArray(Type::makeString(), (int)en->entries.size());
          c->exprType = arr->exprType;
          c->args.push_back(std::move(arr));
          c->isEnumName = true;
          return c->exprType;
        }
        // v2 LANG-V2-002: métodos de instância e estáticos declarados no corpo do enum
        {
          bool isStaticRecv = false;
          if (mem->object->kind == ExprKind::Ident) {
            auto* oid = static_cast<IdentExpr*>(mem->object.get());
            if (oid->symbol.kind == SymbolKind::TypeName) isStaticRecv = true;
          } else if (mem->object->kind == ExprKind::Member) {
            auto* om = static_cast<MemberExpr*>(mem->object.get());
            if (om->isModuleTypeRef) isStaticRecv = true;
          }
          FunctionDecl* matched = nullptr;
          for (auto& em : en->methods) {
            if (em->name != mem->member) continue;
            if (em->isStatic != isStaticRecv) continue;
            size_t userArity = isStaticRecv ? em->params.size()
                                            : (em->params.size() > 0 ? em->params.size() - 1 : 0);
            if (userArity == c->args.size()) {
              matched = em.get();
              break;
            }
          }
          if (matched) {
            if (matched->access == Access::Private &&
                (!currentFunction_ || currentFunction_->ownerEnum != objType.name)) {
              error(c->line, "método privado '" + matched->name + "' do enum '" +
                                 en->name + "' não é acessível aqui");
            }
            if (!visibleFrom(matched->moduleName, matched->filePath, matched->access)) {
              error(c->line, "método internal '" + matched->name + "' do enum '" +
                                 en->name + "' não é visível fora do seu módulo");
            }
            if (currentFunction_ && currentFunction_->isNoGc && !matched->isNoGc) {
              error(c->line, "chamada ao método de enum '" + matched->name +
                                 "' sem [[no_gc]] não permitida em função [[no_gc]]");
            }
            if (matched->isDeprecated && !isDeprecationSuppressed()) {
              std::string msg = "'" + matched->name + "' is deprecated";
              if (!matched->deprecatedReason.empty()) msg += ": " + matched->deprecatedReason;
              warn(c->line, msg);
            }
            size_t paramOff = isStaticRecv ? 0 : 1; // params[0] é `this` em métodos de instância
            for (size_t i = 0; i < c->args.size(); i++) {
              Type pt = resolveType(matched->params[i + paramOff]->type, matched->params[i + paramOff]->line);
              Type at = checkExpr(c->args[i].get(), pt);
              if (!isAssignable(pt, at)) {
                error(c->args[i]->line,
                      "incompatibilidade de tipos no argumento " + std::to_string(i + 1) +
                          " do método de enum '" + matched->name + "': esperado '" +
                          typeName(pt) + "', recebido '" + typeName(at) + "'");
              }
            }
            c->resolved = matched;
            if (isStaticRecv) c->isModuleCall = true;
            else c->isEnumMethodCall = true;
            c->exprType = resolveType(matched->returnType, c->line);
            return c->exprType;
          }
        }
        error(c->line, "variante ou método '" + mem->member + "' não existe no enum '" +
                           objType.name + "'");
      }
      auto& entry = en->entries[idx];
      if (!entry.hasPayload) {
        error(c->line, "variante '" + entry.name + "' não tem dados; use " +
                           objType.name + "." + entry.name + " sem parênteses");
      }
      if (entry.params.size() != c->args.size())
        error(c->line, "variante '" + entry.name + "' espera " +
                           std::to_string(entry.params.size()) + " argumento(s), veio " +
                           std::to_string(c->args.size()));
      for (size_t i = 0; i < c->args.size(); i++) {
        Type t = checkExpr(c->args[i].get());
        if (!isAssignable(entry.params[i].type, t))
          error(c->args[i]->line, "argumento " + std::to_string(i + 1) +
                                      " da variante '" + entry.name +
                                      "' incompatível com o payload");
      }
      c->isEnumCtor = true;
      c->enumCtorEnum = objType.name;
      c->enumCtorIndex = idx;
      c->exprType = objType;
      return c->exprType;
    }
    if (objType.kind != Type::Kind::Class) {
      error(c->line, "chamada de método em tipo não-classe");
    }
    auto& ci = classes_[objType.name];
    FunctionDecl* m = findMethod(ci, mem->member, c->args.size(), c->line, &c->genericArgs);
    if (!m && ci.isInstance && !c->genericArgs.empty()) {
      // método genérico com tipos explícitos: `obj.M<T>(...)`
      auto& tci = classes_[ci.templateFrom];
      std::vector<Type> own;
      for (auto& ga : c->genericArgs) own.push_back(resolveType(ga, c->line));
      for (auto* cand : tci.methods) {
        if (cand->name == mem->member && cand->params.size() == c->args.size() &&
            cand->typeParams.size()) {
          m = cand;
          break;
        }
      }
      if (m) {
        std::vector<std::pair<std::string, Type>> cb;
        for (size_t i = 0; i < ci.typeParamNames.size(); i++)
          cb.push_back({ci.typeParamNames[i], ci.typeArgs[i]});
        m = methodInstance(m, objType.name, cb, own, c->line);
      }
    }
    if (!m) {
      error(c->line, "método '" + mem->member + "' não encontrado em '" + objType.name + "'");
    }
    {
      // v0.46: visibilidade private/protected do método chamado
      auto mo = classes_.find(m->ownerClass);
      if (mo != classes_.end() && !canAccessMember(mo->second, m->access))
        error(c->line, "método '" + mem->member + "' de '" + objType.name +
                           "' não é acessível aqui (" +
                           (m->access == Access::Private ? "privado" : "protegido") +
                           ")");
    }
    c->resolved = m;
    if (currentFunction_ && currentFunction_->isNoGc) {
      if (m && !m->isNoGc && !m->isExtern && !m->isSynthetic) {
        error(c->line, "chamada ao método '" + m->name + "' sem atributo [[no_gc]] não permitida em função [[no_gc]]");
      }
    }
    if (m->isDeprecated && !isDeprecationSuppressed()) {
      std::string msg = "'" + m->name + "' is deprecated";
      if (!m->deprecatedReason.empty()) msg += ": " + m->deprecatedReason;
      warn(c->line, msg);
    }
    // `actor` (v0.23.0): chamada EXTERNA ao estado próprio → serializada por
    // spinlock por objeto no runtime. Métodos do PRÓPRIO actor (this) sobre
    // `this` já estão sob o lock da chamada externa — sem re-lock (deadlock).
    // Métodos static não tocam o estado → chamada direta.
    if (ci.decl->isActor && !m->isStatic) {
      bool insideSame =
          currentFunction_ && currentFunction_->ownerClass == objType.name &&
          mem->object->kind == ExprKind::Ident &&
          static_cast<IdentExpr*>(mem->object.get())->name == "this";
      if (!insideSame) c->isActorCall = true;
    }
    for (size_t i = 0; i < c->args.size(); i++) {
      Type pt = resolveType(m->params[i]->type, m->params[i]->line);
      std::string outArg = m->params[i]->byOut ? outDirectName(c->args[i].get()) : "";
      outWriteName_ = outArg;
      bool prevUninitSupp = uninitWriteSuppress_;
      if (m->params[i]->byOut && c->args[i]->kind == ExprKind::Ident) uninitWriteSuppress_ = true;
      Type at = checkExpr(c->args[i].get(), pt);
      uninitWriteSuppress_ = prevUninitSupp;
      outWriteName_.clear();
      if (m->params[i]->byOut && c->args[i]->kind == ExprKind::Ident) {
        uninitMarkAssigned(static_cast<IdentExpr*>(c->args[i].get())->name);
      }
      if (m->params[i]->byOut) {
        if (!isAssignable(at, pt)) {
          error(c->args[i]->line, "incompatibilidade de tipos no argumento 'out' " + std::to_string(i + 1) +
                " do método '" + m->name + "': esperado variável do tipo '" + typeName(pt) + "', recebido '" + typeName(at) + "'");
        }
      } else if (!m->params[i]->byOut && !isAssignable(pt, at)) {
        std::string tip;
        if (pt.isTypedPtr() && at.isHandle()) {
          tip = "; dica: você passou o handle diretamente; passe o endereço com addr_of(...) ou crie um array.";
        }
        error(c->args[i]->line, "incompatibilidade de tipos no argumento " + std::to_string(i + 1) +
              " do método '" + m->name + "': esperado '" + typeName(pt) + "', recebido '" + typeName(at) + "'" + tip);
      }
      if (m->params[i]->byRef || m->params[i]->byOut)
        requireLvalue(c->args[i].get(),
                      std::string(m->params[i]->byOut ? "'out'" : "'ref'"));
      if (!outArg.empty()) outMarkAssigned(outArg);
      if (m->params[i]->byMove) {
        if (c->args[i]->kind == ExprKind::Ident) {
          std::string argName = static_cast<IdentExpr*>(c->args[i].get())->name;
          movedVars_.insert(argName);
        }
      }
    }
    c->exprType = resolveType(m->returnType, c->line);
    // A3: método async devolve task<T> (mesma regra de função async)
    if (m->isAsync) {
      c->isAsyncCall = true;
      c->exprType = Type::makeTask(c->exprType);
    }
    return c->exprType;
  }
  error(c->line, "callee inválido");
}

Type Semantic::checkAssign(AssignExpr* a) {
  if (a->target->kind == ExprKind::Index && static_cast<IndexExpr*>(a->target.get())->isRange) {
    error(a->line, "fatiamento de range não pode ser o alvo de atribuição direta (use atribuição nos elementos ou Span)");
  }
  if (a->target->kind != ExprKind::Ident && a->target->kind != ExprKind::Member &&
      a->target->kind != ExprKind::Index && a->target->kind != ExprKind::PtrAsOffset) {
    error(a->line, "alvo de atribuição deve ser variável, campo ou elemento de array");
  }
  // M10.4 Safety (spec §3): MOVE entre referências politizadas — `b = a`
  // transfere a posse; ler `a` depois vira USE AFTER MOVE, e o codegen
  // remove o slot da origem da limpeza (evita DOUBLE FREE por aliasing).
  // A marcação acontece DEPOIS de checar o valor (ler `a` no próprio move
  // é legítimo).
  // atribuição definida para 'out': `r = v` puro NÃO lê o alvo (é escrita);
  // compostas (`r += v`) e alvos de cadeia (`r.f = v`, `r[i] = v`) leem o
  // alvo/prefixo antes de escrever → nenhuma supressão
  outWriteName_ = (a->op == AssignOp::Plain) ? outDirectName(a->target.get()) : "";
  bool prevUninitSupp = uninitWriteSuppress_;
  if (a->op == AssignOp::Plain && a->target->kind == ExprKind::Ident) uninitWriteSuppress_ = true;
  inAssignLhs_ = true;
  Type targetType = checkExpr(a->target.get());
  inAssignLhs_ = false;
  uninitWriteSuppress_ = prevUninitSupp;
  outWriteName_.clear();
  bool targetAtomic = false;
  if (a->target->kind == ExprKind::Ident)
    targetAtomic = static_cast<IdentExpr*>(a->target.get())->symbol.atomic;
  else if (a->target->kind == ExprKind::Member)
    targetAtomic = static_cast<MemberExpr*>(a->target.get())->fieldAtomic;
  if (targetAtomic) {
    if (a->op == AssignOp::Mul || a->op == AssignOp::Div || a->op == AssignOp::Mod)
      error(a->line, "atomic suporta apenas '=', '+=' e '-=' (para as demais, use 'lock')");
  }
  // propriedade (spec §19): leitura exige get; escrita exige set; composta
  // ainda não é suportada (transforme em `x = x op v`)
  FunctionDecl* pSetter = nullptr;
  std::string pName;
  bool pTarget = false;
  if (a->target->kind == ExprKind::Member &&
      static_cast<MemberExpr*>(a->target.get())->isProperty) {
    pTarget = true;
    pSetter = static_cast<MemberExpr*>(a->target.get())->propSet;
    pName = static_cast<MemberExpr*>(a->target.get())->member;
  } else if (a->target->kind == ExprKind::Ident &&
             static_cast<IdentExpr*>(a->target.get())->isProperty) {
    pTarget = true;
    pSetter = static_cast<IdentExpr*>(a->target.get())->propSet;
    pName = static_cast<IdentExpr*>(a->target.get())->name;
  }
  if (pTarget) {
    if (!pSetter)
      error(a->line, "propriedade '" + pName + "' não possui 'set' (somente leitura)");
    if (a->op != AssignOp::Plain)
      error(a->line, "atribuição composta a propriedade não suportada; use '" +
                         pName + " = " + pName + " ...'");
    Type vt = checkExpr(a->value.get(), targetType);
    if (!isAssignable(targetType, vt))
      error(a->line, "atribuição de tipo incompatível à propriedade");
a->exprType = targetType;
    return a->exprType;
  }
  // escrita direta no parâmetro 'out' (qualquer forma de `=`): está atribuído
  if (a->target->kind == ExprKind::Ident) {
    auto sy = static_cast<IdentExpr*>(a->target.get())->symbol;
    if (isOutParam(sy)) outMarkAssigned(sy.name);
  }

  // M10.4 Safety/Concurrency (spec §3/§10): THREAD RACE — escrita em
  // variável GLOBAL dentro de spawn/parallel é corrida de dados, a menos que
  // a global seja `shared` (intenção explícita), `threadlocal` (sem
  // compartilhamento) ou `atomic` (RMW sincronizado)
  // M11.1: lógica extraída para checkGlobalRaceWrite — reutilizada por
  // ++/--, que antes escapavam da checagem (eram UnOp, não AssignExpr)
  checkGlobalRaceWrite(a->line, a->target.get());
  if (a->op == AssignOp::Plain) {
    // v2 LANG-V2-001: atribuição via indexador sobrecarregado `s[i] = v`
    if (a->target->kind == ExprKind::Index) {
      auto* ix = static_cast<IndexExpr*>(a->target.get());
      if (ix->object && ix->object->exprType.kind == Type::Kind::Class &&
          isStructType(ix->object->exprType)) {
        Type vt = checkExpr(a->value.get());
        FunctionDecl* setter = findStructOp(ix->object->exprType.name, "__op_idx_set",
                                            {ix->index->exprType, vt}, a->line);
        if (!setter) {
          error(a->line, "struct '" + ix->object->exprType.name +
                             "' não declara 'operator []=' compatível com (" +
                             typeName(ix->index->exprType) + ", " + typeName(vt) + ")");
        }
        if (currentFunction_ && currentFunction_->isNoGc && !setter->isNoGc) {
          error(a->line, "chamada a 'operator []=' sem [[no_gc]] não permitida em função [[no_gc]]");
        }
        a->opSetMethod = setter;
        a->exprType = vt;
        return vt;
      }
    }
    Type vt = checkExpr(a->value.get(), targetType);
    // M10.4 Safety (spec §3): MOVE entre referências politizadas — marcado
    // DEPOIS de checar o valor (ler a origem no próprio move é legítimo)
    if (a->target->kind == ExprKind::Ident && a->value->kind == ExprKind::Ident) {
      auto* tgt = static_cast<IdentExpr*>(a->target.get());
      auto* src = static_cast<IdentExpr*>(a->value.get());
      if (tgt->name != src->name && isRefPolicyLocal(tgt->name) &&
          isRefPolicyLocal(src->name)) {
        movedVars_.insert(src->name);
        movedVars_.erase(tgt->name); // destino recebe posse nova e válida
      }
    }
    // M11.7: estado possivelmente-null do alvo (`= null` marca; `= novo` limpa)
    if (a->target->kind == ExprKind::Ident) {
      auto* tgt = static_cast<IdentExpr*>(a->target.get());
      nullNoteAssign(tgt->name, targetType, a->value.get());
      uninitMarkAssigned(tgt->name);
    }
    // v2 MEM-009 (BUG-V2-013): nao-escape estatico em atribuicoes
    {
      auto orig = exprScopedOriginForTarget(a->value.get(), targetType);
      if (orig.origin != EscapeOrigin::None) {
        if (a->target->kind == ExprKind::Member) {
          reportEscapeError(a->line, orig, "atribuição a campo de objeto");
        } else if (a->target->kind == ExprKind::Index) {
          reportEscapeError(a->line, orig, "armazenamento em container/array");
        } else if (a->target->kind == ExprKind::Ident) {
          auto* tgt = static_cast<IdentExpr*>(a->target.get());
          SymbolInfo tsi;
          Type tt2;
          StoragePolicy tpol;
          size_t tgtScope = 0;
          if (lookup(tgt->name, tsi, tt2, &tpol, nullptr, &tgtScope)) {
            if (tsi.kind == SymbolKind::GlobalVar) {
              reportEscapeError(a->line, orig, "atribuição a variável global '" + tgt->name + "'");
            } else if (tsi.kind == SymbolKind::Field) {
              reportEscapeError(a->line, orig, "atribuição a campo '" + tgt->name + "'");
            } else if (orig.origin == EscapeOrigin::Scratch && (int)tgtScope < orig.scopeDepth) {
              reportEscapeError(a->line, orig, "atribuição a variável '" + tgt->name + "' fora do bloco scratch");
            } else {
              scopedOrigins_[tgt->name] = orig;
            }
          }
        }
      } else if (a->target->kind == ExprKind::Ident) {
        auto* tgt = static_cast<IdentExpr*>(a->target.get());
        auto it = scopedOrigins_.find(tgt->name);
        if (it != scopedOrigins_.end() &&
            it->second.origin != EscapeOrigin::Arena &&
            it->second.origin != EscapeOrigin::Pool) {
          scopedOrigins_.erase(it);
        }
      }
    }
    // B9: cópia de array agora suportada via codegen (loop de elementos)
    /* if (targetType.kind == Type::Kind::Array) {
      error(a->line, "cópia de array não implementada no Milestone 2 (atribua por elementos)");
    } */
    // B10: atribuição de list agora suportada via codegen (free old + assign new)
    // Permite `list<T> = {e1, e2, e3}` (array literal → list) quando os
    // elementos do array são compatíveis com o tipo da list.
    bool listLiteralOk = false;
    if (targetType.kind == Type::Kind::List && vt.kind == Type::Kind::Array &&
        a->value->kind == ExprKind::ArrayLit && targetType.elem) {
      auto* al = static_cast<ArrayLitExpr*>(a->value.get());
      for (auto& el : al->elements) {
        if (!isAssignable(*targetType.elem, el->exprType)) break;
      }
      listLiteralOk = true;
    }
    bool vectorLiteralOk = false;
    if (targetType.isVector() && a->value->kind == ExprKind::ArrayLit) {
      auto* al = static_cast<ArrayLitExpr*>(a->value.get());
      if ((int)al->elements.size() != targetType.vectorLanes) {
        error(a->line, "número de elementos no literal (" + std::to_string(al->elements.size()) +
                       ") não coincide com pistas do vetor (" + std::to_string(targetType.vectorLanes) + ")");
      }
      Type elemT = targetType;
      elemT.vectorLanes = 1;
      for (auto& el : al->elements) {
        Type et = checkExpr(el.get(), elemT);
        if (!isAssignable(elemT, et)) {
          error(a->line, "elemento de tipo incompatível no literal do vetor SIMD");
        }
      }
      a->value->exprType = targetType;
      vectorLiteralOk = true;
    }
    if (!listLiteralOk && !vectorLiteralOk && !isAssignable(targetType, vt)) {
      if (targetType.isSpan() && vt.kind == Type::Kind::List && vt.elem && isStructType(*vt.elem)) {
        error(a->line, "Span a partir de list<struct> não é suportado (elementos de struct são boxed); use struct[N] ou copie para array");
      }
      error(a->line, "atribuição de tipo incompatível (esperado '" +
                     typeName(targetType) + "', recebido '" + typeName(vt) + "')");
    }
    a->exprType = targetType;
    return targetType;
  }
  // operações compostas
  Type vt = checkExpr(a->value.get());
  // v2 LANG-V2-001: operadores compostos (`+=`, `-=`, `*=`, `/=`, `%=`) em struct
  // desaçucaram para `a = a.__op_*(b)`.
  if (targetType.kind == Type::Kind::Class && isStructType(targetType)) {
    const char* opName = nullptr;
    switch (a->op) {
      case AssignOp::Add: opName = "__op_add"; break;
      case AssignOp::Sub: opName = "__op_sub"; break;
      case AssignOp::Mul: opName = "__op_mul"; break;
      case AssignOp::Div: opName = "__op_div"; break;
      case AssignOp::Mod: opName = "__op_mod"; break;
      default: break;
    }
    if (opName) {
      FunctionDecl* om = findStructOp(targetType.name, opName, {vt}, a->line);
      if (om) {
        Type rt = resolveType(om->returnType, a->line);
        if (!isAssignable(targetType, rt)) {
          error(a->line, "resultado de operador composto incompatível com o tipo '" +
                             typeName(targetType) + "'");
        }
        if (currentFunction_ && currentFunction_->isNoGc && !om->isNoGc) {
          error(a->line, "operador composto sem [[no_gc]] não permitido em função [[no_gc]]");
        }
        a->opCompoundMethod = om;
        a->exprType = targetType;
        return targetType;
      }
    }
  }
  if (targetType.isVector()) {
    if (vt.isVector() && targetType.vectorLanes != vt.vectorLanes) {
      error(a->line, "dimensões de vetor incompatíveis na atribuição composta");
    }
    if (!isNumericBinary(targetType, vt)) {
      error(a->line, "atribuição composta exige tipos numéricos compatíveis");
    }
    a->exprType = targetType;
    return targetType;
  }
  if (!isNumericBinary(targetType, vt)) error(a->line, "atribuição composta exige números");
  a->exprType = targetType;
  return targetType;
}

// A2 (interface como tipo): verifica se a classe `clsCanon` implementa a
// interface `ifaceMangled`, seguindo a cadeia de base. `ifaceMangled` pode ser
// o nome canônico simples (interface não-genérica) ou o nome monomorfizado
// (ex.: "main.Repo[i32]"). Compara os type args resolvidos de cada interface
// implementada — templates nus (sem instância) nunca casam.
bool Semantic::implementsInterface(const std::string& clsCanon,
                                   const std::string& ifaceMangled) const {
  auto fit = classes_.find(ifaceMangled);
  if (fit != classes_.end() && fit->second.isTemplate && !fit->second.isInstance)
    return false; // referência a template nu: tipo incompleto, não casa
  std::set<std::string> visitedIfaces;
  std::function<bool(const std::string&)> matchOrSuperIface =
      [&](const std::string& m) -> bool {
    if (m == ifaceMangled) return true;
    auto mit = classes_.find(m);
    auto tit = classes_.find(ifaceMangled);
    if (mit != classes_.end() && tit != classes_.end() &&
        mit->second.isInstance && tit->second.isInstance &&
        mit->second.templateFrom == tit->second.templateFrom) {
      auto tmplIt = classes_.find(mit->second.templateFrom);
      if (tmplIt != classes_.end() &&
          mit->second.typeArgs.size() == tit->second.typeArgs.size()) {
        bool varOk = true;
        for (size_t k = 0; k < mit->second.typeArgs.size(); k++) {
          Variance v = k < tmplIt->second.decl->typeParams.size()
                           ? tmplIt->second.decl->typeParams[k].variance
                           : Variance::Invariant;
          if (v == Variance::Covariant) {
            if (!isAssignable(tit->second.typeArgs[k], mit->second.typeArgs[k])) {
              varOk = false; break;
            }
          } else if (v == Variance::Contravariant) {
            if (!isAssignable(mit->second.typeArgs[k], tit->second.typeArgs[k])) {
              varOk = false; break;
            }
          } else {
            if (!(mit->second.typeArgs[k] == tit->second.typeArgs[k])) {
              varOk = false; break;
            }
          }
        }
        if (varOk) return true;
      }
    }
    if (!visitedIfaces.insert(m).second) return false;
    if (mit != classes_.end() && mit->second.decl) {
      const ClassDecl* md = mit->second.decl;
      auto& pArgsList = mit->second.interfaceTypeArgs.empty() ? md->interfaceTypeArgs : mit->second.interfaceTypeArgs;
      Subst subst;
      bool hasSubst = false;
      if (mit->second.isInstance) {
        for (size_t ai = 0; ai < mit->second.typeParamNames.size() && ai < mit->second.typeArgs.size(); ai++) {
          subst[mit->second.typeParamNames[ai]] = mit->second.typeArgs[ai];
          hasSubst = true;
        }
      }
      for (size_t pi = 0; pi < md->interfaces.size(); pi++) {
        std::string pm = md->interfaces[pi];
        if (pi < pArgsList.size() && !pArgsList[pi].empty()) {
          std::vector<Type> resolvedArgs;
          for (auto pa : pArgsList[pi]) {
            if (hasSubst) pa = substType(pa, subst);
            resolvedArgs.push_back(pa);
          }
          pm = mangleClassName(pm, resolvedArgs);
        }
        if (matchOrSuperIface(pm)) return true;
      }
    }
    return false;
  };
  std::string cur = clsCanon;
  for (int guard = 0; guard < 64; guard++) {
    auto it = classes_.find(cur);
    if (it == classes_.end()) return false;
    const ClassDecl* d = it->second.decl;
    auto& ifArgsList = it->second.interfaceTypeArgs.empty() ? d->interfaceTypeArgs : it->second.interfaceTypeArgs;
    for (size_t i = 0; i < d->interfaces.size(); i++) {
      std::string m = d->interfaces[i];
      if (i < ifArgsList.size() && !ifArgsList[i].empty())
        m = mangleClassName(m, ifArgsList[i]);
      if (matchOrSuperIface(m)) return true;
    }
    if (it->second.base.empty()) return false;
    cur = it->second.base;
  }
  return false;
}

// Nome de tipo primitivo → Type (para `new int[10]`, `new int(0)`, etc.)
static Type primitiveTypeFromName(const std::string& name) {
  if (name == "int") return Type::makeInt(32);
  if (name == "float") return Type::makeFloat(32);
  if (name == "double") return Type::makeFloat(64);
  if (name == "bool") return Type::makeBool();
  if (name == "char") return Type::makeChar();
  if (name == "string") return Type::makeString();
  if (name == "u8") return Type::makeUInt(8);
  if (name == "u16") return Type::makeUInt(16);
  if (name == "u32") return Type::makeUInt(32);
  if (name == "u64") return Type::makeUInt(64);
  return Type::makeVoid(); // não é primitivo
}

void Semantic::checkNew(NewExpr* n) {
  // re-checagem do inicializador (`var x = new ...` é analisado 2x)
  if (n->resolved) return;
  if (currentFunction_ && currentFunction_->isNoGc) {
    if (n->className == "list" || n->className == "map" || n->className == "channel" || n->isArrayNew) {
      error(n->line, "alocação no heap gerenciado ('new " + n->className + "') não permitida em função [[no_gc]]");
    }
  }
  if (n->className == "list") {
    // `new list<T>()` / `new list<T>(cap)` — builtin do runtime (bug 1.4)
    n->isList = true;
    n->resolved = true;
    if (n->genericArgs.size() != 1) {
      error(n->line, "list<T> exige 1 argumento de tipo (o tipo do elemento)");
      n->exprType = Type::makeList(Type::makeVoid());
      return;
    }
    // canonicaliza o elemento (ex.: `Caixa<int>`/`Repo<int>` cru vira
    // `main.Caixa[i32]`); sem isso `list<X<Y>> = new list<X<Y>>()` falhava
    // por desigualdade de nomes cru vs. canônico
    n->exprType = Type::makeList(resolveType(n->genericArgs[0], n->line));
    for (auto& a : n->args) checkExpr(a.get());
    if (n->args.size() > 1)
      error(n->line, "new list<T>(cap) aceita no máximo 1 argumento (a capacidade)");
    return;
  }
  if (n->className == "map") {
    // `new map<K,V>()` — builtin do runtime
    if (currentFunction_ && currentFunction_->isNoGc) {
      error(n->line, "alocação de 'map' no heap gerenciado não permitida em função [[no_gc]]");
    }
    n->isList = false;
    n->isMap = true;
    n->resolved = true;
    if (n->genericArgs.size() != 2) {
      error(n->line, "map<K,V> exige 2 argumentos de tipo (chave e valor)");
      n->exprType = Type::makeMap(Type::makeVoid(), Type::makeVoid());
      return;
    }
    n->exprType = resolveType(Type::makeMap(n->genericArgs[0], n->genericArgs[1]), n->line);
    for (auto& a : n->args) checkExpr(a.get());
    return;
  }
  if (n->className == "set") {
    // `new set<T>()` — builtin do runtime (v2 LANG-V2-005)
    if (currentFunction_ && currentFunction_->isNoGc) {
      error(n->line, "alocação de 'set' no heap gerenciado não permitida em função [[no_gc]]");
    }
    n->isList = false;
    n->isSet = true;
    n->resolved = true;
    if (n->genericArgs.size() != 1) {
      error(n->line, "set<T> exige 1 argumento de tipo (o tipo do elemento)");
      n->exprType = Type::makeSet(Type::makeVoid());
      return;
    }
    n->exprType = resolveType(Type::makeSet(n->genericArgs[0]), n->line);
    for (auto& a : n->args) checkExpr(a.get());
    return;
  }
  if (n->isArrayNew) {
    // `new int[1000]` / `new Foo[10]` — array alocado na heap (bug 1.7)
    n->resolved = true;
    Type et = primitiveTypeFromName(n->className);
    if (et.kind == Type::Kind::Void) {
      et = resolveType(Type::makeClass(n->className), n->line);
      if (et.kind == Type::Kind::Class && et.name == n->className &&
          !classes_.count(et.name))
        error(n->line, "tipo desconhecido '" + n->className + "' no new de array");
    }
    n->exprType = Type::makeArray(et, n->arraySize);
    return;
  }
  if (n->className == "channel") {
    // `new channel<T>(cap)` (spec §10, M2): builtin do runtime — channel é
    // keyword, então o nome nunca colide com uma classe do usuário
    n->isChannel = true;
    n->resolved = true;
    if (n->genericArgs.size() != 1) {
      error(n->line, "channel<T> exige 1 argumento de tipo (o tipo do payload)");
      n->exprType = Type::makeChannel(Type::makeVoid());
      return;
    }
    // M11.3: canonicaliza o payload — o parse pode deixar o nome da classe
    // sem o prefixo de módulo (`Msg` vs canônico `main.Msg`), o que quebrava
    // a comparação de tipos no Send
    {
      Type pe = n->genericArgs[0];
      if (pe.kind == Type::Kind::Class && !classes_.count(pe.name)) {
        for (auto& kv : classes_) {
          const std::string& key = kv.first;
          if (key.size() > pe.name.size() &&
              key.compare(key.size() - pe.name.size(), pe.name.size(),
                          pe.name) == 0 &&
              key[key.size() - pe.name.size() - 1] == '.') {
            pe.name = key;
            break;
          }
        }
      }
      n->genericArgs[0] = pe;
      n->exprType = Type::makeChannel(pe);
    }
    // M11.3 Safety (spec §3/§10): CHANNEL SENDABLE — o payload do canal
    // atravessa threads; classe/coleção não-sendable não pode ser transportada
    if (!isSendableType(n->genericArgs[0])) {
      std::string tyName =
          n->genericArgs[0].kind == Type::Kind::Class
              ? n->genericArgs[0].name
              : typeKey(n->genericArgs[0]);
      error(n->line, "CHANNEL SENDABLE: canal transporta '" + tyName +
                         "' entre threads — use um tipo escalar/string ou " +
                         "derive 'Sendable' na declaração da classe");
    }
    if (n->args.size() > 1)
      error(n->line, "new channel<T>(cap) aceita no máximo 1 argumento (a capacidade)");
    long long cap = 16;
    if (n->args.size() == 1) {
      auto lit = dynamic_cast<IntLitExpr*>(n->args[0].get());
      if (!lit || lit->value <= 0)
        error(n->line, "capacidade do channel deve ser um literal inteiro > 0");
      else
        cap = lit->value;
    }
    n->channelCapacity = cap;
    return;
  }
  Type pt = primitiveTypeFromName(n->className);
  if (pt.kind != Type::Kind::Void) {
    // `new int(0)` / `new double(1.5)` / `new string("x")` — aloca um
    // primitivo na heap (bug 1.7). Retorna o tipo primitivo (valor).
    n->resolved = true;
    n->exprType = pt;
    for (auto& a : n->args) checkExpr(a.get());
    return;
  }
  Type t;
  if (!n->genericArgs.empty()) {
    // `new Caixa<int>(...)` �?? resolve o template com os tipos explícitos
    Type clsT = Type::makeClass(n->className);
    clsT.genericArgs = n->genericArgs;
    t = resolveType(clsT, n->line);
  } else {
    t = resolveType(Type::makeClass(n->className), n->line);
  }
  if (t.kind != Type::Kind::Class) {
    error(n->line, "'" + n->className + "' é enum, não classe");
  }
  n->className = t.name; // canônico (instância, quando genérica)
  auto it = classes_.find(n->className);
  ClassInfo& ci = it->second;
  if (currentFunction_ && currentFunction_->isNoGc && !ci.decl->isStruct) {
    error(n->line, "alocação de classe no heap gerenciado ('new " + ci.decl->name + "') não permitida em função [[no_gc]]");
  }
  if (ci.decl->isDeprecated && !isDeprecationSuppressed()) {
    std::string msg = "'" + ci.decl->name + "' is deprecated";
    if (!ci.decl->deprecatedReason.empty()) msg += ": " + ci.decl->deprecatedReason;
    warn(n->line, msg);
  }
  if (ci.decl->isInterface)
    error(n->line, "interface '" + n->className + "' não pode ser instanciada com new");
  if (ci.decl->isAbstract)
    error(n->line, "classe abstract '" + ci.decl->name + "' não pode ser instanciada com new");
  if (ci.isTemplate)
    error(n->line, "'" + ci.decl->name + "' é classe genérica: use 'new " +
                       ci.decl->name + "<Tipo>(...)' com os argumentos de tipo");
  // v2 LANG-V2-001/003: literal de struct `Vec3 { x: 1.0, y: 2.0, z: 3.0 }`
  if (n->isStructLit) {
    if (!ci.decl->isStruct) {
      error(n->line, "literal '{ campo: valor }' só é suportado para 'struct' (não '" +
                         ci.decl->name + "')");
    }
    std::set<std::string> seen;
    for (size_t i = 0; i < n->args.size(); i++) {
      const std::string& fnm = n->argNames[i];
      if (!seen.insert(fnm).second) {
        error(n->line, "campo '" + fnm + "' repetido no literal de struct '" + ci.decl->name + "'");
      }
      auto fit = ci.fields.find(fnm);
      if (fit == ci.fields.end()) {
        error(n->line, "struct '" + ci.decl->name + "' não possui campo '" + fnm + "'");
      }
      const Type& ftype = fit->second.first;
      Type at = checkExpr(n->args[i].get(), ftype);
      if (!isAssignable(ftype, at)) {
        error(n->args[i]->line, "tipo incompatível para o campo '" + fnm + "' de '" +
                                    ci.decl->name + "': esperado '" + typeName(ftype) +
                                    "', recebido '" + typeName(at) + "'");
      }
    }
    n->exprType = Type::makeClass(n->className);
    n->resolved = true;
    return;
  }
  // construtores de instância genérica: instancia cada ctor do template
  if (ci.ctors.empty() && ci.isInstance) {
    auto& tci = classes_[ci.templateFrom];
    if (!tci.ctors.empty()) {
      std::vector<std::pair<std::string, Type>> cb;
      for (size_t i = 0; i < ci.typeParamNames.size(); i++)
        cb.push_back({ci.typeParamNames[i], ci.typeArgs[i]});
      for (auto* tc : tci.ctors)
        ci.ctors.push_back(methodInstance(tc, n->className, cb, {}, n->line));
    }
  }
  bool named = false;
  for (auto& nm : n->argNames)
    if (!nm.empty()) named = true;
  if (named)
    for (auto& nm : n->argNames)
      if (nm.empty()) error(n->line, "misturou argumentos nomeados e posicionais em '" +
                                         n->className + "'");
  // overload de construtores: seleciona pela aridade (primeiro que casa, como
  // em findMethod); nomeados exigem tamanho exato
  FunctionDecl* sel = nullptr;
  for (auto* c : ci.ctors) {
    if (named) {
      if (c->params.size() == n->args.size()) { sel = c; break; }
    } else if (arityMatches(c, n->args.size())) { sel = c; break; }
  }
  if (named && !sel)
    error(n->line, "'" + n->className + "' não possui construtor para argumentos nomeados");
  if (!named && sel) {
    n->ctor = sel;
    if (sel->isDeprecated && !isDeprecationSuppressed()) {
      std::string msg = "'" + n->className + "' constructor is deprecated";
      if (!sel->deprecatedReason.empty()) msg += ": " + sel->deprecatedReason;
      warn(n->line, msg);
    }
  } else if (!named) {
    if (ci.ctors.empty()) {
      if (!n->args.empty()) {
        error(n->line, "'" + n->className + "' não possui construtor com argumentos");
      }
    } else {
      std::string ar;
      for (auto* c : ci.ctors) {
        if (!ar.empty()) ar += ", ";
        ar += std::to_string(requiredParams(c)) + " a " + std::to_string(c->params.size());
      }
      error(n->line, "construtor de '" + n->className + "' não aceita " +
                         std::to_string(n->args.size()) + " argumento(s) (aridades: " + ar + ")");
    }
  }
  if (named) {
    // construtor nomeado (spec §12): `LoadError(mensagem: "x", codigo: 12)`
    n->ctor = sel;
    if (sel->isDeprecated && !isDeprecationSuppressed()) {
      std::string msg = "'" + n->className + "' constructor is deprecated";
      if (!sel->deprecatedReason.empty()) msg += ": " + sel->deprecatedReason;
      warn(n->line, msg);
    }
    std::vector<std::unique_ptr<Expr>> ordered(n->args.size());
    std::set<std::string> used;
    for (size_t i = 0; i < n->args.size(); i++) {
      Type pt = resolveType(sel->params[i]->type, sel->params[i]->line);
      auto& nme = n->argNames[i];
      if (used.count(nme)) {
        error(n->line, "argumento nomeado '" + nme + "' repetido em '" + n->className + "'");
      }
      used.insert(nme);
      bool found = false;
      for (size_t j = 0; j < sel->params.size(); j++) {
        if (sel->params[j]->name != nme) continue;
        found = true;
        checkExpr(n->args[i].get(), resolveType(sel->params[j]->type,
                                                sel->params[j]->line));
        ordered[j] = std::move(n->args[i]);
        break;
      }
      if (!found)
        error(n->line, "parâmetro '" + nme + "' não existe no construtor de '" +
                           n->className + "'");
    }
    n->args = std::move(ordered);
  } else {
    for (auto& a : n->args) checkExpr(a.get());
  }
  n->resolved = true;
}

int Semantic::findEnumEntry(const EnumDecl* en, const std::string& path) const {
  std::string last = path;
  size_t dot = path.find_last_of('.');
  if (dot != std::string::npos) last = path.substr(dot + 1);
  for (size_t i = 0; i < en->entries.size(); i++)
    if (en->entries[i].name == last) return (int)i;
  return -1;
}

// ---------------------------------------------------------------------------
// match / pattern matching
// ---------------------------------------------------------------------------
// Checa um padrão ANINHADO contra um tipo esperado, declarando bindings no
// escopo do braço. Usada na raiz do match e dentro de payloads/campos/elementos.
void Semantic::checkNestedPattern(Pattern* p, const Type& want, int line) {
  switch (p->kind) {
    case Pattern::K::Wildcard:
      return;
    case Pattern::K::Const: {
      if (want.kind == Type::Kind::Enum) {
        // `Position(x: Dia.TERCA)` �?? resolve a variante para o valor
        int idx = findEnumEntry(enums_[want.name], p->path);
        if (idx < 0)
          error(line, "variante '" + p->path + "' não pertence ao enum '" + want.name + "'");
        if (enums_[want.name]->entries[idx].hasPayload)
          error(line, "variante com dados '" + p->path + "' exige padrão '(...)'");
        p->constValue = enums_[want.name]->entries[idx].value;
        return;
      }
      if (want.isOption() || want.isResult()) {
        // variante sem dados como constante: `None`, e `Ok`/`Err` de
        // Result<void, E> (não há o que desestruturar)
        if (want.isOption() && p->path == "None") {
          p->constValue = 0;
          return;
        }
        if (want.isResult() && (p->path == "Ok" || p->path == "Err")) {
          const Type* pay =
              p->path == "Ok" ? want.elem.get() : want.elem2.get();
          if (pay->kind != Type::Kind::Void)
            error(line, "padrão '" + p->path + "' exige '(...)' (variante com dados)");
          p->constValue = p->path == "Ok" ? 0 : 1;
          return;
        }
        error(line, "padrão '" + p->path + "' exige '(...)' (variante com dados)");
        return;
      }
      // `Mod.CONST` / `Mod.Sub.CONST` em sujeito escalar: resolve o valor
      // compile-time. Sem isto um caminho qualificado caía no default 0.
      if (!p->path.empty()) {
        long long num = 0;
        std::string str = "";
        bool isString = false;
        if (!resolveQualifiedConst(p->path, line, num, str, isString))
          error(line, "constante '" + p->path + "' não encontrada");
        if (isString) {
          if (want.kind != Type::Kind::String)
            error(line, "padrão de string exige sujeito string");
          p->kind = Pattern::K::StrConst;
          p->strValue = str;
          return;
        }
        if (!want.isInteger() && want.kind != Type::Kind::Char)
          error(line, "padrao constante exige inteiro ou char");
        p->constValue = num;
        return;
      }
      if (!want.isInteger() && want.kind != Type::Kind::Char)
        error(line, "padrao constante exige inteiro ou char");
      return;
    }
    case Pattern::K::StrConst:
      if (want.kind != Type::Kind::String)
        error(line, "padr�o de string exige sujeito string");
      return;
    case Pattern::K::Range:
      if (!want.isInteger() && want.kind != Type::Kind::Char)
        error(line, "faixa no padrao exige inteiro ou char");
      return;
    case Pattern::K::Bind: {
      // Variante de enum SEM qualificador: `SEG` num match sobre `Dia`.
      //
      // Sem isto o identificador solto virava BINDING (catch-all) e o
      // primeiro braço engolia todos os valores — silenciosamente. O caso
      // que denunciava: `match (q) { A => 1, B => 2, _ => 3 }` com
      // `B(int x)` imprimia 1 para `Q.B(5)`, porque `A` casava tudo.
      //
      // Só resolve quando o nome É uma variante do enum do sujeito; um
      // identificador que não é variante continua sendo binding (ex.:
      // `match (d) { x => ... }` liga o valor).
      if (want.kind == Type::Kind::Enum) {
        auto* en = enums_[want.name];
        int idx = findEnumEntry(en, p->bindName);
        if (idx >= 0) {
          auto& entry = en->entries[idx];
          if (entry.hasPayload)
            error(line, "variante '" + entry.name + "' tem dados; use '" +
                            want.name + "." + entry.name + "(...)'");
          p->kind = Pattern::K::Const;
          p->constValue = entry.value;
          p->path = want.name + "." + entry.name;
          return;
        }
      }
      // Identificador solto no padrão: se houver uma constante visível com
      // esse nome, ele é um padrão constante, não um binding. Locais mutáveis
      // (e nomes inexistentes) continuam funcionando como binding, então
      // shadowing de uma global mutável não muda de comportamento.
      SymbolInfo si;
      Type ct;
      StoragePolicy cpol;
      bool cIsConst = false;
      size_t cScope = 0;
      if (lookup(p->bindName, si, ct, &cpol, &cIsConst, &cScope) && cIsConst) {
        if (ct.isInteger() || ct.kind == Type::Kind::Char) {
          auto it = scopes_[cScope].constVals.find(p->bindName);
          if (it == scopes_[cScope].constVals.end())
            error(line, "constante '" + p->bindName +
                            "' não tem valor inteiro conhecido em tempo de compilação");
          if (!want.isInteger() && want.kind != Type::Kind::Char)
            error(line, "padrao constante exige inteiro ou char");
          p->kind = Pattern::K::Const;
          p->constValue = it->second;
          return;
        }
        if (ct.kind == Type::Kind::String) {
          auto it = scopes_[cScope].constStrVals.find(p->bindName);
          if (it == scopes_[cScope].constStrVals.end())
            error(line, "constante '" + p->bindName +
                            "' não tem valor string conhecido em tempo de compilação");
          if (want.kind != Type::Kind::String)
            error(line, "padrão de string exige sujeito string");
          p->kind = Pattern::K::StrConst;
          p->strValue = it->second;
          return;
        }
        error(line, "constante '" + p->bindName +
                        "' de tipo não suportado em padrão de match");
      }
      if (scopes_.back().symbols.count(p->bindName))
        error(line, "binding '" + p->bindName + "' repetido no braço");
      p->bindType = want;
      declareVar(p->bindName, want, StoragePolicy::Stack, false, line);
      return;
    }
    case Pattern::K::Variant: {
      if (want.kind == Type::Kind::Enum) {
        auto* en = enums_[want.name];
        int idx = findEnumEntry(en, p->path);
        if (idx < 0)
          error(line, "variante '" + p->path + "' não pertence ao enum '" + want.name + "'");
        auto& entry = en->entries[idx];
        if (!entry.hasPayload)
          error(line, "variante sem dados '" + entry.name + "' não usa padrão '(...)'; use " +
                         want.name + "." + entry.name);
        if (entry.params.size() != p->subs.size())
          error(line, "variante '" + entry.name + "' espera " +
                         std::to_string(entry.params.size()) + " padrão(ões), veio " +
                         std::to_string(p->subs.size()));
        p->constValue = entry.value; // tag
        p->entryIndex = idx;         // POSIÇÃO em entries (≠ tag quando há valor explícito)
        for (size_t i = 0; i < p->subs.size(); i++)
          checkNestedPattern(p->subs[i].get(), entry.params[i].type, line);
        return;
      }
      if (want.isOption() || want.isResult()) {
        if (p->path == "None" && want.isOption()) {
          if (!p->subs.empty())
            error(line, "'None' não aceita padrão '(...)'");
          p->constValue = 0;
          return;
        }
        if (p->path == "Some" && want.isOption()) {
          if (p->subs.size() != 1)
            error(line, "'Some(...)' espera 1 padrão");
          p->constValue = 1;
          checkNestedPattern(p->subs[0].get(), *want.elem, line);
          return;
        }
        if (p->path == "Ok" && want.isResult()) {
          bool voidPay = want.elem->kind == Type::Kind::Void;
          if (voidPay ? !p->subs.empty() : p->subs.size() != 1)
            error(line, voidPay ? "'Ok' de Result<void, E> não recebe '(..)'"
                                : "'Ok(...)' espera 1 padrão");
          p->constValue = 0;
          if (!voidPay) checkNestedPattern(p->subs[0].get(), *want.elem, line);
          return;
        }
        if (p->path == "Err" && want.isResult()) {
          bool isVoidPay = want.elem2->kind == Type::Kind::Void;
          if (isVoidPay && !p->subs.empty())
            error(line, "'Err' de Result<void, E> não recebe '(..)'");
          if (!isVoidPay && p->subs.size() != 1) error(line, "'Err(...)' espera 1 padrão");
          p->constValue = 1;
          if (!isVoidPay) checkNestedPattern(p->subs[0].get(), *want.elem2, line);
          return;
        }
        error(line, "padrão de variante '" + p->path + "' não pertence ao sujeito " +
                       (want.isOption() ? "Option" : "Result"));
      }
      error(line, "padrão de variante '" + p->path + "' exige sujeito enum, Option ou Result");
      return;
    }
    case Pattern::K::Struct: {
      if (want.kind != Type::Kind::Class || !classes_[want.name].decl->isStruct)
        error(line, "padrão de struct '" + p->path + "' exige sujeito struct");
      auto& ci = classes_[want.name];
      if (p->subNames.size() != p->subs.size()) {
        // inalcançável (parser mantém paralelos); defesa apenas
        error(line, "padrão de struct malformado");
      }
      for (size_t i = 0; i < p->subs.size(); i++) {
        Type ft = typeOfMember(ci, p->subNames[i], nullptr);
        if (ft.kind == Type::Kind::Void)
          error(line, "campo '" + p->subNames[i] + "' não existe em '" + want.name + "'");
        checkNestedPattern(p->subs[i].get(), ft, line);
      }
      return;
    }
    case Pattern::K::List: {
      if (want.kind == Type::Kind::List) {
        if (p->hasRest) {
          if (scopes_.back().symbols.count(p->restName))
            error(line, "binding '.." + p->restName + "' repetido no braço");
          p->restType = want;
          declareVar(p->restName, want, StoragePolicy::Stack, false, line);
        }
        for (auto& sub : p->subs)
          checkNestedPattern(sub.get(), *want.elem, line);
        return;
      }
      if (want.kind == Type::Kind::Array) {
        if (p->hasRest)
          error(line, "'..resto' só vale para list (arrays têm tamanho fixo)");
        if (p->subs.size() != (size_t)want.arraySize)
          error(line, "padrão de array '" + std::to_string(want.arraySize) +
                         "' deve ter exatamente " + std::to_string(want.arraySize) +
                         " elemento(s)");
        for (auto& sub : p->subs)
          checkNestedPattern(sub.get(), *want.elem, line);
        return;
      }
      error(line, "padrão de lista exige sujeito list ou array");
      return;
    }
  }
}

std::unique_ptr<Expr> Semantic::makeEnumNameMatch(std::unique_ptr<Expr> subject,
                                                  const Type& enumType, int line) {
  auto m = std::make_unique<MatchExpr>();
  m->line = line;
  m->subject = std::move(subject);
  EnumDecl* en = enums_[enumType.name];
  std::set<long long> seen; // aliases de valor: o primeiro nome vence
  for (auto& entry : en->entries) {
    if (!seen.insert(entry.value).second) continue;
    MatchArm arm;
    arm.line = line;
    auto p = std::make_unique<Pattern>();
    if (entry.hasPayload) {
      p->kind = Pattern::K::Variant;
      for (size_t i = 0; i < entry.params.size(); i++)
        p->add(std::make_unique<Pattern>()); // wildcard: payload ignorado
    } else {
      p->kind = Pattern::K::Const;
    }
    p->path = enumType.name + "." + entry.name;
    arm.pattern = std::move(p);
    auto lit = std::make_unique<StringLitExpr>();
    lit->value = entry.name;
    lit->line = line;
    arm.yield = std::move(lit);
    m->arms.push_back(std::move(arm));
  }
  // O sujeito já foi checado por quem chamou (print/toString/concat); só os
  // padrões e os yields precisam passar pelo checker.
  checkMatch(m.get(), Type::makeString(), true);
  return m;
}

std::unique_ptr<Expr> Semantic::makeEnumFromStringMatch(std::unique_ptr<Expr> subject,
                                                        const Type& enumType, int line) {
  auto m = std::make_unique<MatchExpr>();
  m->line = line;
  m->subject = std::move(subject);
  EnumDecl* en = enums_[enumType.name];
  Type optType = Type::makeOption(enumType);
  std::set<std::string> seenNames;
  for (auto& entry : en->entries) {
    if (!seenNames.insert(entry.name).second) continue;
    MatchArm arm;
    arm.line = line;
    auto p = std::make_unique<Pattern>();
    p->kind = Pattern::K::StrConst;
    p->strValue = entry.name;
    arm.pattern = std::move(p);

    auto someCtor = std::make_unique<OptCtorExpr>();
    someCtor->line = line;
    someCtor->variant = "Some";
    someCtor->exprType = optType;

    auto val = std::make_unique<MemberExpr>();
    val->line = line;
    val->isEnumConst = true;
    val->enumValue = entry.value;
    val->exprType = enumType;
    val->member = entry.name;
    someCtor->arg = std::move(val);

    arm.yield = std::move(someCtor);
    m->arms.push_back(std::move(arm));
  }
  // Braço curinga: _ => None
  MatchArm wildArm;
  wildArm.line = line;
  auto wildPat = std::make_unique<Pattern>();
  wildPat->kind = Pattern::K::Wildcard;
  wildArm.pattern = std::move(wildPat);
  auto noneCtor = std::make_unique<OptCtorExpr>();
  noneCtor->line = line;
  noneCtor->variant = "None";
  noneCtor->exprType = optType;
  wildArm.yield = std::move(noneCtor);
  m->arms.push_back(std::move(wildArm));

  checkMatch(m.get(), optType, true);
  return m;
}

Type Semantic::checkMatch(MatchExpr* m, const Type& expected, bool subjectChecked) {
  Type st = subjectChecked ? m->subject->exprType : checkExpr(m->subject.get());
  bool isStructSubj = st.kind == Type::Kind::Class && classes_[st.name].decl->isStruct;
  bool isListSubj = st.kind == Type::Kind::List;
  bool isArraySubj = st.kind == Type::Kind::Array;
  if (!st.isInteger() && st.kind != Type::Kind::Enum && !st.isOption() && !st.isResult() &&
      !isStructSubj && !isListSubj && !isArraySubj && st.kind != Type::Kind::String &&
      st.kind != Type::Kind::Char)
    error(m->line,
          "match exige sujeito inteiro, char, string, enum, Option, Result, struct, list ou array");

  bool isEnum = st.kind == Type::Kind::Enum;
  bool isOpt = st.isOption();
  bool isRes = st.isResult();
  EnumDecl* en = isEnum ? enums_[st.name] : nullptr;

  // v2 EDGE-001 (BUG-V2-009): Algoritmo de Matriz de Utilidade de Maranget
  // (referência: rustc_pattern_analysis/src/usefulness.rs).
  // Decompõe construtores recursivamente para garantir exaustividade real com
  // testemunha concreta e detecção de braços duplicados/inalcançáveis.
  struct PatCell {
    enum class Kind { Any, Ctor, IntRange, Str } kind = Kind::Any;
    long long tag = 0;       // variante / bool / struct(0) / array(0) / list len
    bool isListRest = false; // list [p0..pk-1, ..rest] (casa qualquer len >= k)
    long long lo = 0;        // IntRange inclusivo [lo, hi]
    long long hi = 0;
    std::string strVal;
    std::vector<PatCell> subs;

    static PatCell makeAny() { return PatCell{}; }
  };

  struct CtorDesc {
    long long tag = 0;
    std::string label;
    bool isTupleStyle = false;  // Variant(sub0, sub1)
    bool isStructStyle = false; // Struct { ... }
    bool isListStyle = false;   // [sub0, ...]
    bool listOpenTail = false;  // [..., ..]
    std::vector<Type> subTypes;
  };

  auto scalarDomain = [](const Type& t, long long& loOut, long long& hiOut) -> bool {
    if (t.kind == Type::Kind::Char) { loOut = 0; hiOut = 255; return true; }
    if (t.kind == Type::Kind::Int) {
      int w = t.bits > 0 ? t.bits : 64;
      if (w >= 64) { loOut = LLONG_MIN; hiOut = LLONG_MAX; }
      else { loOut = -(1LL << (w - 1)); hiOut = (1LL << (w - 1)) - 1; }
      return true;
    }
    if (t.kind == Type::Kind::UInt) {
      int w = t.bits > 0 ? t.bits : 64;
      if (w >= 64) return false; // u64 excede LLONG_MAX; tratado como domínio aberto
      loOut = 0;
      hiOut = (1LL << w) - 1;
      return true;
    }
    return false;
  };

  auto structFieldsOf = [&](const Type& t) -> std::vector<std::pair<std::string, Type>> {
    std::vector<std::pair<std::string, Type>> res;
    if (t.kind != Type::Kind::Class) return res;
    auto it = classes_.find(t.name);
    if (it == classes_.end() || !it->second.decl || !it->second.decl->isStruct) return res;
    for (auto& f : it->second.decl->fields) {
      Type ft = typeOfMember(it->second, f->name, nullptr);
      res.emplace_back(f->name, ft);
    }
    return res;
  };

  std::function<PatCell(const Pattern*, const Type&)> toPatCell =
      [&](const Pattern* p, const Type& t) -> PatCell {
    if (!p) return PatCell::makeAny();
    switch (p->kind) {
      case Pattern::K::Wildcard:
      case Pattern::K::Bind:
        return PatCell::makeAny();
      case Pattern::K::Const: {
        if (t.kind == Type::Kind::Enum || t.isOption() || t.isResult() ||
            t.kind == Type::Kind::Bool) {
          PatCell c;
          c.kind = PatCell::Kind::Ctor;
          c.tag = p->constValue;
          return c;
        }
        PatCell c;
        c.kind = PatCell::Kind::IntRange;
        c.lo = p->constValue;
        c.hi = p->constValue;
        return c;
      }
      case Pattern::K::Range: {
        PatCell c;
        c.kind = PatCell::Kind::IntRange;
        c.lo = p->rangeLo;
        c.hi = p->rangeHi;
        return c;
      }
      case Pattern::K::StrConst: {
        PatCell c;
        c.kind = PatCell::Kind::Str;
        c.strVal = p->strValue;
        return c;
      }
      case Pattern::K::Variant: {
        PatCell c;
        c.kind = PatCell::Kind::Ctor;
        c.tag = p->constValue;
        if (t.kind == Type::Kind::Enum) {
          auto* ed = enums_[t.name];
          int eidx = p->entryIndex;
          if (eidx >= 0 && (size_t)eidx < ed->entries.size()) {
            const auto& ent = ed->entries[eidx];
            for (size_t i = 0; i < p->subs.size() && i < ent.params.size(); i++)
              c.subs.push_back(toPatCell(p->subs[i].get(), ent.params[i].type));
          }
        } else if (t.isOption()) {
          if (p->constValue == 1 && !p->subs.empty() && t.elem)
            c.subs.push_back(toPatCell(p->subs[0].get(), *t.elem));
        } else if (t.isResult()) {
          const Type* pay = (p->constValue == 0) ? t.elem.get() : t.elem2.get();
          if (pay && pay->kind != Type::Kind::Void && !p->subs.empty())
            c.subs.push_back(toPatCell(p->subs[0].get(), *pay));
        }
        return c;
      }
      case Pattern::K::Struct: {
        PatCell c;
        c.kind = PatCell::Kind::Ctor;
        c.tag = 0;
        auto fields = structFieldsOf(t);
        c.subs.assign(fields.size(), PatCell::makeAny());
        for (size_t i = 0; i < p->subNames.size() && i < p->subs.size(); i++) {
          for (size_t fi = 0; fi < fields.size(); fi++) {
            if (fields[fi].first == p->subNames[i]) {
              c.subs[fi] = toPatCell(p->subs[i].get(), fields[fi].second);
              break;
            }
          }
        }
        return c;
      }
      case Pattern::K::List: {
        PatCell c;
        c.kind = PatCell::Kind::Ctor;
        c.isListRest = (t.kind == Type::Kind::List && p->hasRest);
        c.tag = (t.kind == Type::Kind::Array) ? 0 : (long long)p->subs.size();
        Type elemT = t.elem ? *t.elem : Type::makeVoid();
        for (auto& sub : p->subs) c.subs.push_back(toPatCell(sub.get(), elemT));
        return c;
      }
    }
    return PatCell::makeAny();
  };

  auto finiteCtorsOf = [&](const Type& t, std::vector<CtorDesc>& out) -> bool {
    out.clear();
    if (t.kind == Type::Kind::Enum) {
      auto* ed = enums_[t.name];
      std::set<long long> seenTags;
      for (auto& ent : ed->entries) {
        if (!seenTags.insert(ent.value).second) continue;
        CtorDesc d;
        d.tag = ent.value;
        d.label = ent.name;
        d.isTupleStyle = ent.hasPayload;
        if (ent.hasPayload) {
          for (auto& pm : ent.params) d.subTypes.push_back(pm.type);
        }
        out.push_back(std::move(d));
      }
      return true;
    }
    if (t.isOption()) {
      CtorDesc n; n.tag = 0; n.label = "None";
      CtorDesc s; s.tag = 1; s.label = "Some"; s.isTupleStyle = true;
      if (t.elem) s.subTypes.push_back(*t.elem);
      out.push_back(std::move(n));
      out.push_back(std::move(s));
      return true;
    }
    if (t.isResult()) {
      CtorDesc ok; ok.tag = 0; ok.label = "Ok";
      if (t.elem && t.elem->kind != Type::Kind::Void) {
        ok.isTupleStyle = true;
        ok.subTypes.push_back(*t.elem);
      }
      CtorDesc er; er.tag = 1; er.label = "Err";
      if (t.elem2 && t.elem2->kind != Type::Kind::Void) {
        er.isTupleStyle = true;
        er.subTypes.push_back(*t.elem2);
      }
      out.push_back(std::move(ok));
      out.push_back(std::move(er));
      return true;
    }
    if (t.kind == Type::Kind::Bool) {
      CtorDesc f; f.tag = 0; f.label = "false";
      CtorDesc tr; tr.tag = 1; tr.label = "true";
      out.push_back(std::move(f));
      out.push_back(std::move(tr));
      return true;
    }
    if (t.kind == Type::Kind::Class && classes_.count(t.name) &&
        classes_[t.name].decl && classes_[t.name].decl->isStruct) {
      CtorDesc d;
      d.tag = 0;
      d.label = classes_[t.name].decl->name;
      d.isStructStyle = true;
      auto fields = structFieldsOf(t);
      for (auto& f : fields) d.subTypes.push_back(f.second);
      out.push_back(std::move(d));
      return true;
    }
    if (t.kind == Type::Kind::Array && t.elem && t.arraySize >= 0) {
      CtorDesc d;
      d.tag = 0;
      d.isListStyle = true;
      for (int k = 0; k < t.arraySize; k++) d.subTypes.push_back(*t.elem);
      out.push_back(std::move(d));
      return true;
    }
    return false;
  };

  auto specializeMatCtor = [](const std::vector<std::vector<PatCell>>& mat,
                              const Type& colT, long long tag, size_t arity)
      -> std::vector<std::vector<PatCell>> {
    std::vector<std::vector<PatCell>> res;
    bool isDynList = (colT.kind == Type::Kind::List);
    for (const auto& row : mat) {
      if (row.empty()) continue;
      const PatCell& h = row[0];
      if (h.kind == PatCell::Kind::Any) {
        std::vector<PatCell> nr;
        nr.reserve(arity + row.size() - 1);
        for (size_t k = 0; k < arity; k++) nr.push_back(PatCell::makeAny());
        nr.insert(nr.end(), row.begin() + 1, row.end());
        res.push_back(std::move(nr));
      } else if (h.kind == PatCell::Kind::Ctor) {
        bool matches = false;
        if (isDynList) {
          matches = h.isListRest ? (h.subs.size() <= arity) : (h.tag == tag && h.subs.size() == arity);
        } else {
          matches = (h.tag == tag && h.subs.size() == arity);
        }
        if (matches) {
          std::vector<PatCell> nr;
          nr.reserve(arity + row.size() - 1);
          for (size_t k = 0; k < h.subs.size(); k++) nr.push_back(h.subs[k]);
          for (size_t k = h.subs.size(); k < arity; k++) nr.push_back(PatCell::makeAny());
          nr.insert(nr.end(), row.begin() + 1, row.end());
          res.push_back(std::move(nr));
        }
      }
    }
    return res;
  };

  auto formatCtorWitness = [](const CtorDesc& d, const std::vector<std::string>& subWits) -> std::string {
    if (d.isListStyle) {
      std::string s = "[";
      for (size_t i = 0; i < subWits.size(); i++) {
        if (i > 0) s += ", ";
        s += subWits[i];
      }
      if (d.listOpenTail) {
        if (!subWits.empty()) s += ", ";
        s += "..";
      }
      s += "]";
      return s;
    }
    if (d.isStructStyle) {
      std::string s = d.label + "(";
      for (size_t i = 0; i < subWits.size(); i++) {
        if (i > 0) s += ", ";
        s += subWits[i];
      }
      s += ")";
      return s;
    }
    if (d.isTupleStyle) {
      std::string s = d.label + "(";
      for (size_t i = 0; i < subWits.size(); i++) {
        if (i > 0) s += ", ";
        s += subWits[i];
      }
      s += ")";
      return s;
    }
    return d.label;
  };

  // Retorna true se `vec` é útil (não completamente coberto por `mat`).
  // Se `witsOut` != nullptr, preenche com um vetor de testemunhas (mesmo tamanho de `vec`).
  std::function<bool(const std::vector<std::vector<PatCell>>&,
                     const std::vector<PatCell>&,
                     const std::vector<Type>&,
                     std::vector<std::string>*)> patUseful =
      [&](const std::vector<std::vector<PatCell>>& mat,
          const std::vector<PatCell>& vec,
          const std::vector<Type>& colTypes,
          std::vector<std::string>* witsOut) -> bool {
    if (vec.empty()) {
      if (mat.empty()) {
        if (witsOut) witsOut->clear();
        return true;
      }
      return false;
    }
    const Type& ct = colTypes[0];
    const PatCell& p0 = vec[0];
    std::vector<Type> tailTypes(colTypes.begin() + 1, colTypes.end());
    std::vector<PatCell> tailVec(vec.begin() + 1, vec.end());

    // Caso 1: p0 é construtor específico
    if (p0.kind == PatCell::Kind::Ctor) {
      if (ct.kind == Type::Kind::List && p0.isListRest) {
        size_t maxP = p0.subs.size();
        for (const auto& r : mat) {
          if (!r.empty() && r[0].kind == PatCell::Kind::Ctor && r[0].subs.size() > maxP)
            maxP = r[0].subs.size();
        }
        Type elemT = ct.elem ? *ct.elem : Type::makeVoid();
        for (size_t len = p0.subs.size(); len <= maxP + 1; len++) {
          auto smat = specializeMatCtor(mat, ct, (long long)len, len);
          std::vector<PatCell> svec = p0.subs;
          while (svec.size() < len) svec.push_back(PatCell::makeAny());
          svec.insert(svec.end(), tailVec.begin(), tailVec.end());
          std::vector<Type> stypes(len, elemT);
          stypes.insert(stypes.end(), tailTypes.begin(), tailTypes.end());
          if (patUseful(smat, svec, stypes, nullptr)) return true;
        }
        return false;
      }
      // Construtor fixo (Enum/Option/Result/Bool/Struct/Array/List de tamanho exato)
      std::vector<Type> subTypes;
      if (ct.kind == Type::Kind::List) {
        subTypes.assign(p0.subs.size(), ct.elem ? *ct.elem : Type::makeVoid());
      } else {
        std::vector<CtorDesc> ctors;
        if (finiteCtorsOf(ct, ctors)) {
          for (auto& cd : ctors) {
            if (cd.tag == p0.tag) { subTypes = cd.subTypes; break; }
          }
        }
      }
      size_t arity = p0.subs.size();
      if (subTypes.size() < arity) subTypes.resize(arity, Type::makeInt(64));
      auto smat = specializeMatCtor(mat, ct, p0.tag, arity);
      std::vector<PatCell> svec = p0.subs;
      svec.insert(svec.end(), tailVec.begin(), tailVec.end());
      std::vector<Type> stypes(subTypes.begin(), subTypes.begin() + arity);
      stypes.insert(stypes.end(), tailTypes.begin(), tailTypes.end());
      return patUseful(smat, svec, stypes, nullptr);
    }

    // Caso 2: p0 é intervalo/constante inteira ou char
    if (p0.kind == PatCell::Kind::IntRange) {
      if (p0.lo > p0.hi) return false;
      // Particiona [p0.lo, p0.hi] nos pontos de fronteira das faixas de mat[:,0]
      std::vector<long long> cuts;
      cuts.push_back(p0.lo);
      for (const auto& r : mat) {
        if (!r.empty() && r[0].kind == PatCell::Kind::IntRange && r[0].lo <= r[0].hi) {
          long long a = std::max(p0.lo, r[0].lo);
          long long b = std::min(p0.hi, r[0].hi);
          if (a <= b) {
            cuts.push_back(a);
            if (b < p0.hi) cuts.push_back(b + 1);
          }
        }
      }
      std::sort(cuts.begin(), cuts.end());
      cuts.erase(std::unique(cuts.begin(), cuts.end()), cuts.end());
      for (size_t ci = 0; ci < cuts.size(); ci++) {
        long long segLo = cuts[ci];
        long long segHi = (ci + 1 < cuts.size()) ? (cuts[ci + 1] - 1) : p0.hi;
        if (segLo > segHi) continue;
        std::vector<std::vector<PatCell>> smat;
        for (const auto& r : mat) {
          if (r.empty()) continue;
          bool ok = (r[0].kind == PatCell::Kind::Any) ||
                    (r[0].kind == PatCell::Kind::IntRange && r[0].lo <= segLo && r[0].hi >= segHi);
          if (ok) smat.emplace_back(r.begin() + 1, r.end());
        }
        if (patUseful(smat, tailVec, tailTypes, nullptr)) return true;
      }
      return false;
    }

    // Caso 3: p0 é constante string
    if (p0.kind == PatCell::Kind::Str) {
      std::vector<std::vector<PatCell>> smat;
      for (const auto& r : mat) {
        if (r.empty()) continue;
        if (r[0].kind == PatCell::Kind::Any ||
            (r[0].kind == PatCell::Kind::Str && r[0].strVal == p0.strVal)) {
          smat.emplace_back(r.begin() + 1, r.end());
        }
      }
      return patUseful(smat, tailVec, tailTypes, nullptr);
    }

    // Caso 4: p0 é Any (wildcard / bind) — decomposição de exaustividade
    std::vector<CtorDesc> ctors;
    if (finiteCtorsOf(ct, ctors)) {
      for (const auto& cd : ctors) {
        size_t arity = cd.subTypes.size();
        auto smat = specializeMatCtor(mat, ct, cd.tag, arity);
        std::vector<PatCell> svec(arity, PatCell::makeAny());
        svec.insert(svec.end(), tailVec.begin(), tailVec.end());
        std::vector<Type> stypes = cd.subTypes;
        stypes.insert(stypes.end(), tailTypes.begin(), tailTypes.end());
        std::vector<std::string> subRes;
        if (patUseful(smat, svec, stypes, witsOut ? &subRes : nullptr)) {
          if (witsOut) {
            std::vector<std::string> subW(subRes.begin(), subRes.begin() + arity);
            witsOut->clear();
            witsOut->push_back(formatCtorWitness(cd, subW));
            witsOut->insert(witsOut->end(), subRes.begin() + arity, subRes.end());
          }
          return true;
        }
      }
      return false;
    }

    if (ct.kind == Type::Kind::List) {
      size_t maxP = 0;
      for (const auto& r : mat) {
        if (!r.empty() && r[0].kind == PatCell::Kind::Ctor && r[0].subs.size() > maxP)
          maxP = r[0].subs.size();
      }
      Type elemT = ct.elem ? *ct.elem : Type::makeVoid();
      for (size_t len = 0; len <= maxP + 1; len++) {
        auto smat = specializeMatCtor(mat, ct, (long long)len, len);
        std::vector<PatCell> svec(len, PatCell::makeAny());
        svec.insert(svec.end(), tailVec.begin(), tailVec.end());
        std::vector<Type> stypes(len, elemT);
        stypes.insert(stypes.end(), tailTypes.begin(), tailTypes.end());
        std::vector<std::string> subRes;
        if (patUseful(smat, svec, stypes, witsOut ? &subRes : nullptr)) {
          if (witsOut) {
            CtorDesc cd;
            cd.isListStyle = true;
            cd.listOpenTail = (len == maxP + 1);
            size_t showN = cd.listOpenTail ? maxP : len;
            std::vector<std::string> subW(subRes.begin(), subRes.begin() + showN);
            witsOut->clear();
            witsOut->push_back(formatCtorWitness(cd, subW));
            witsOut->insert(witsOut->end(), subRes.begin() + len, subRes.end());
          }
          return true;
        }
      }
      return false;
    }

    // Int/UInt/Char finito: verifica cobertura total de intervalos em [domLo, domHi]
    long long domLo = 0, domHi = 0;
    if (scalarDomain(ct, domLo, domHi)) {
      std::vector<std::pair<long long, long long>> spans;
      for (const auto& r : mat) {
        if (!r.empty() && r[0].kind == PatCell::Kind::IntRange && r[0].lo <= r[0].hi) {
          long long a = std::max(domLo, r[0].lo);
          long long b = std::min(domHi, r[0].hi);
          if (a <= b) spans.emplace_back(a, b);
        }
      }
      std::sort(spans.begin(), spans.end());
      bool complete = false;
      if (!spans.empty() && spans[0].first == domLo) {
        long long curHi = spans[0].second;
        for (size_t i = 1; i < spans.size(); i++) {
          if (curHi == LLONG_MAX || spans[i].first <= curHi + 1) {
            if (spans[i].second > curHi) curHi = spans[i].second;
          } else {
            break;
          }
        }
        if (curHi >= domHi) complete = true;
      }
      if (complete) {
        // Domínio inteiro coberto: testa cada segmento elementar com linhas relevantes
        std::vector<long long> cuts;
        cuts.push_back(domLo);
        for (const auto& sp : spans) {
          cuts.push_back(sp.first);
          if (sp.second < domHi) cuts.push_back(sp.second + 1);
        }
        std::sort(cuts.begin(), cuts.end());
        cuts.erase(std::unique(cuts.begin(), cuts.end()), cuts.end());
        for (size_t ci = 0; ci < cuts.size(); ci++) {
          long long segLo = cuts[ci];
          long long segHi = (ci + 1 < cuts.size()) ? (cuts[ci + 1] - 1) : domHi;
          if (segLo > segHi) continue;
          std::vector<std::vector<PatCell>> smat;
          for (const auto& r : mat) {
            if (r.empty()) continue;
            bool ok = (r[0].kind == PatCell::Kind::Any) ||
                      (r[0].kind == PatCell::Kind::IntRange && r[0].lo <= segLo && r[0].hi >= segHi);
            if (ok) smat.emplace_back(r.begin() + 1, r.end());
          }
          std::vector<std::string> subRes;
          if (patUseful(smat, tailVec, tailTypes, witsOut ? &subRes : nullptr)) {
            if (witsOut) {
              witsOut->clear();
              witsOut->push_back(std::to_string(segLo));
              witsOut->insert(witsOut->end(), subRes.begin(), subRes.end());
            }
            return true;
          }
        }
        return false;
      }
    }

    // Domínio aberto (string / u64 / int com lacunas): matriz padrão (linhas Any)
    std::vector<std::vector<PatCell>> defMat;
    for (const auto& r : mat) {
      if (!r.empty() && r[0].kind == PatCell::Kind::Any) {
        defMat.emplace_back(r.begin() + 1, r.end());
      }
    }
    std::vector<std::string> subRes;
    if (patUseful(defMat, tailVec, tailTypes, witsOut ? &subRes : nullptr)) {
      if (witsOut) {
        witsOut->clear();
        witsOut->push_back("_");
        witsOut->insert(witsOut->end(), subRes.begin(), subRes.end());
      }
      return true;
    }
    return false;
  };

  std::vector<std::vector<PatCell>> seenMatrix; // apenas braços SEM guarda
  std::set<long long> coveredPlain;             // variantes unitárias sem guarda (erro p/ duplicata)
  bool anyYield = false, anyBlock = false;
  Type yieldType;
  auto uninitBeforeMatch = uninitLocals_;
  std::set<std::pair<size_t, std::string>> uninitAfterMatch;
  bool anyNonTermArm = false;

  for (auto& arm : m->arms) {
    uninitLocals_ = uninitBeforeMatch;
    pushScope();
    // binding do sujeito: `x @ padrão`
    if (arm.hasSubjectBind) {
      arm.subjectBindType = st;
      if (arm.subjectBind != "_") {
        if (scopes_.back().symbols.count(arm.subjectBind))
          error(arm.line, "binding '" + arm.subjectBind + "' repetido no braço");
        declareVar(arm.subjectBind, st, StoragePolicy::Stack, false, arm.line);
      }
    }
    Pattern* p = arm.pattern.get();
    checkNestedPattern(p, st, arm.line);

    // Exaustividade e redundância (Maranget): checa utilidade do padrão contra
    // braços anteriores SEM guarda.
    PatCell cell = toPatCell(p, st);
    bool useful = patUseful(seenMatrix, {cell}, {st}, nullptr);
    if (!useful) {
      if (!arm.guard && (isEnum || isOpt || isRes) &&
          (p->kind == Pattern::K::Const || p->kind == Pattern::K::Variant) &&
          p->subs.empty() && coveredPlain.count(p->constValue)) {
        error(arm.line, "padrão duplicado no match (braço anterior sem guarda)");
      } else {
        warn(arm.line, "braço inalcançável/redundante no match (já coberto por braço anterior sem guarda)");
      }
    }
    if (!arm.guard) {
      seenMatrix.push_back({cell});
      if ((isEnum || isOpt || isRes) &&
          (p->kind == Pattern::K::Const || p->kind == Pattern::K::Variant) &&
          p->subs.empty()) {
        coveredPlain.insert(p->constValue);
      }
    }

    // guarda: `when <cond>`
    if (arm.guard) {
      Type gt = checkExpr(arm.guard.get());
      if (gt.kind != Type::Kind::Bool)
        error(arm.guard->line, "guarda 'when' deve ser bool");
    }

    // corpo
    if (arm.yield) {
      anyYield = true;
      Type yt = checkExpr(arm.yield.get(), expected);
      if (yt.kind == Type::Kind::Void)
        error(arm.yield->line, "braço '=>' de match não pode ser void");
      if (!yieldType.isUnknown() && yieldType != yt && !isAssignable(yieldType, yt) &&
          !isAssignable(yt, yieldType) && !isNumericBinary(yieldType, yt))
        error(arm.yield->line, "tipos dos braços do match diferem");
      if (yieldType.isUnknown()) yieldType = yt;
      arm.yieldType = yieldType;
      uninitAfterMatch.insert(uninitLocals_.begin(), uninitLocals_.end());
      anyNonTermArm = true;
    } else {
      anyBlock = true;
      Type armReturn =
          currentFunction_ ? currentFunction_->returnType : Type::makeVoid();
      for (auto& s : arm.body) checkStatement(s.get(), armReturn);
      if (!stmtListAlwaysReturns(arm.body)) {
        uninitAfterMatch.insert(uninitLocals_.begin(), uninitLocals_.end());
        anyNonTermArm = true;
      }
    }
    popScope();
  }
  uninitLocals_ = anyNonTermArm ? uninitAfterMatch : uninitBeforeMatch;

  if (anyYield && anyBlock)
    error(m->line, "braços do match misturam '=> expr' e bloco '{ ... }'");

  // Exaustividade via matriz de utilidade de Maranget: isUseful(seenMatrix, [_])
  std::vector<std::string> missingWitness;
  if (patUseful(seenMatrix, {PatCell::makeAny()}, {st}, &missingWitness)) {
    std::string wit = missingWitness.empty() ? "_" : missingWitness[0];
    error(m->line, "match não exaustivo: falta cobrir '" + wit + "' (adicione '_')");
  }

  (void)en;
  m->exprType = anyYield ? yieldType : Type::makeVoid();
  return m->exprType;
}

// ---------------------------------------------------------------------------
// Option/Result (spec seção 12)
// ---------------------------------------------------------------------------
// `Some(x)` / `None` / `Ok(x)` / `Err(e)` �?? células [tag][payload]; o TIPO vem
// do contexto (inicializador, return, argumento; `var x = Some(5)` exige tipo).
// `Result<void, E>`: `Ok`/`Ok()` são válidos sem payload.
// `e?.campo` �?? acesso condicional a referência de classe (spec §12). A forma de
// método (`e?.M()`) é tratada em checkCall (CallExpr acima do OptMemberExpr).
Type Semantic::checkOptMember(OptMemberExpr* om) {
  Type objType = checkExpr(om->object.get());
  if (objType.kind != Type::Kind::Class)
    error(om->line, "'?.' exige referência de classe (nullable); '" +
                        objType.name + "' não é classe");
  auto& ci = classes_[objType.name];
  Type ft = typeOfMember(ci, om->member, &om->fieldOffset);
  if (ft.kind == Type::Kind::Void)
    error(om->line, "'" + om->member + "' não é campo de '" + objType.name +
                        "' (se for método, use '(..)')");
  om->isField = true;
  if (ft.kind == Type::Kind::Class || ft.kind == Type::Kind::String)
    om->exprType = ft; // referência null-merged
  else
    om->exprType = Type::makeOption(ft);
  return om->exprType;
}

Type Semantic::checkOptIndex(OptIndexExpr* oi) {
  Type ot = checkExpr(oi->object.get());
  if (ot.kind != Type::Kind::Array && ot.kind != Type::Kind::List && ot.kind != Type::Kind::String) {
    error(oi->line, "'?[' exige array, list ou string");
  }
  Type it = checkExpr(oi->index.get());
  if (!it.isInteger()) {
    error(oi->line, "índice deve ser inteiro");
  }
  Type elemT = (ot.kind == Type::Kind::String) ? Type::makeChar() : *ot.elem;
  if (elemT.kind == Type::Kind::Class || elemT.kind == Type::Kind::String) {
    oi->exprType = elemT;
  } else {
    oi->exprType = Type::makeOption(elemT);
  }
  return oi->exprType;
}

Type Semantic::checkOptCtor(OptCtorExpr* o, const Type& expected) {
  if (o->variant == "None") {
    if (expected.isUnknown())
      error(o->line, "'None' sem tipo esperado; declare o tipo (Option<T>)");
    if (!expected.isOption())
      error(o->line, "'None' exige alvo Option<T>");
    o->exprType = expected;
    return expected;
  }
  if (o->variant == "Some") {
    if (expected.isUnknown())
      error(o->line, "'Some(x)' sem tipo esperado; declare o tipo (Option<T>)");
    if (!expected.isOption())
      error(o->line, "'Some(x)' exige alvo Option<T>");
    if (!o->arg)
      error(o->line, "'Some' exige '(...)' com o payload");
    Type it = checkExpr(o->arg.get(), *expected.elem);
    if (!isAssignable(*expected.elem, it))
      error(o->arg->line, "payload de 'Some' incompatível com Option<T>");
    o->exprType = expected;
    return expected;
  }
  // Ok / Err
  if (expected.isUnknown() || !expected.isResult())
    error(o->line, "'" + o->variant + "(x)' exige alvo Result<T, E>");
  const Type* want = o->variant == "Ok" ? expected.elem.get() : expected.elem2.get();
  if (want->kind == Type::Kind::Void) {
    // Result<void, E>: Ok/Err usados como sinal, sem payload
    if (o->arg)
      error(o->arg->line, "'" + o->variant + "' de Result<void, E> não recebe payload");
  } else {
    if (!o->arg)
      error(o->line, "'" + o->variant + "(x)' exige '(...)' com o payload");
    Type it = checkExpr(o->arg.get(), *want);
    if (!isAssignable(*want, it))
      error(o->arg->line, "payload de '" + o->variant + "' incompatível com Result<T, E>");
  }
  o->exprType = expected;
  return expected;
}

// `x?` �?? desembrulha Option/Result; no None/Err, o valor é devolvido como
// retorno da função (que precisa ser Option/Result da mesma forma).
Type Semantic::checkTry(TryExpr* t) {
  Type ot = checkExpr(t->operand.get());
  if (!ot.isOption() && !ot.isResult())
    error(t->line, "'?' só se aplica a Option ou Result");
  if (!currentFunction_ || currentFunction_->returnType.kind == Type::Kind::Void)
    error(t->line, "'?' exige função retornando Option ou Result");
  Type ret = resolveType(currentFunction_->returnType, currentFunction_->line);
  if (ot.isOption()) {
    if (!ret.isOption())
      error(t->line, "'?' sobre Option exige função que retorna Option");
  } else {
    if (!ret.isResult())
      error(t->line, "'?' sobre Result exige função que retorna Result");
    if (!isAssignable(*ret.elem2, *ot.elem2))
      error(t->line, "tipo de erro do Result incompatível com o retorno da função ('" +
                     typeName(*ot.elem2) + "' vs '" + typeName(*ret.elem2) + "')");
  }
  t->exprType = *ot.elem;
  return t->exprType;
}

// `a ?? padrao` �?? valor do Some(a) ou o padrão
Type Semantic::checkCoalesce(CoalesceExpr* c) {
  Type lt = checkExpr(c->lhs.get());
  Type rt = checkExpr(c->rhs.get());
  if (lt.isOption()) {
    if (!isAssignable(*lt.elem, rt))
      error(c->rhs->line, "lado direito do ?? deve ser do tipo do valor da Option");
    c->exprType = *lt.elem;
    return c->exprType;
  }
  if (lt.isResult()) {
    if (lt.elem && lt.elem->kind == Type::Kind::Void)
      error(c->lhs->line, "operador ?? não é suportado para Result<void, E>");
    if (!isAssignable(*lt.elem, rt))
      error(c->rhs->line, "lado direito do ?? deve ser do tipo do valor do Result");
    c->exprType = *lt.elem;
    return c->exprType;
  }
  // Bug 1.9: `tail ?? firstNo` com referência nulável (classe/string/list/...)
  // — o `??` também desambigua ponteiros nuláveis, não só Option<T>.
  bool nullableRef = lt.kind == Type::Kind::Class || lt.kind == Type::Kind::String ||
                     lt.kind == Type::Kind::List || lt.kind == Type::Kind::Map ||
                     lt.kind == Type::Kind::Set ||
                     lt.kind == Type::Kind::Task || lt.kind == Type::Kind::Channel;
  if (nullableRef) {
    if (!isAssignable(lt, rt))
      error(c->rhs->line, "lado direito do ?? deve ser compatível com o esquerdo");
    c->exprType = lt;
    return c->exprType;
  }
  error(c->lhs->line, "lado esquerdo do ?? deve ser Option<T>, Result<T, E> ou referência nulável");
  c->exprType = rt;
  return c->exprType;
}

void Semantic::checkArrayInit(Expr* init, const Type& target) {
  auto* al = static_cast<ArrayLitExpr*>(init);
  if (target.kind != Type::Kind::Array) {
    error(init->line, "inicializador de array para tipo não-array");
  }
  if ((int)al->elements.size() != target.arraySize) {
    error(init->line, "array espera " + std::to_string(target.arraySize) + " elemento(s), "
                      "obteve " + std::to_string(al->elements.size()));
  }
  for (auto& el : al->elements) {
    if (el->kind == ExprKind::ArrayLit) {
      checkArrayInit(el.get(), *target.elem); // sub-array (multidimensional)
    } else {
      Type et = checkExpr(el.get());
      if (!isAssignable(*target.elem, et)) {
        error(el->line, "elemento de tipo incompatível no array");
      }
    }
  }
  init->exprType = target;
}

PropInfo* Semantic::findProperty(ClassInfo& ci, const std::string& name) {
  auto it = ci.properties.find(name);
  if (it != ci.properties.end()) return &it->second;
  if (!ci.base.empty()) {
    auto bit = classes_.find(ci.base);
    if (bit != classes_.end()) return findProperty(bit->second, name);
  }
  return nullptr;
}

Type Semantic::typeOfMember(ClassInfo& ci, const std::string& member, int* offsetOut) {
  auto it = ci.fields.find(member);
  if (it != ci.fields.end()) {
    if (offsetOut) *offsetOut = it->second.second;
    return it->second.first;
  }
  // base
  if (!ci.base.empty()) {
    auto bit = classes_.find(ci.base);
    if (bit != classes_.end()) {
      Type t = typeOfMember(bit->second, member, offsetOut);
      if (t.kind != Type::Kind::Void) return t;
    }
  }
  return Type::makeVoid();
}

bool Semantic::isFieldAtomic(ClassInfo& ci, const std::string& member) {
  auto it = ci.fieldAtomic.find(member);
  if (it != ci.fieldAtomic.end()) return it->second;
  if (!ci.base.empty()) {
    auto bit = classes_.find(ci.base);
    if (bit != classes_.end()) return isFieldAtomic(bit->second, member);
  }
  return false;
}

MemoryOrder Semantic::fieldMemoryOrder(ClassInfo& ci, const std::string& member) {
  auto it = ci.fieldMemoryOrder.find(member);
  if (it != ci.fieldMemoryOrder.end()) return it->second;
  if (!ci.base.empty()) {
    auto bit = classes_.find(ci.base);
    if (bit != classes_.end()) return fieldMemoryOrder(bit->second, member);
  }
  return MemoryOrder::SeqCst;
}

// M10.4 Safety: variável local com política de ponteiro e tipo por
// referência (class/list/map/array) — candidata a move/double-free
bool Semantic::isRefPolicyLocal(const std::string& name) {
  SymbolInfo si;
  Type t;
  StoragePolicy pol;
  if (!lookup(name, si, t, &pol)) return false;
  if (si.kind != SymbolKind::LocalVar) return false;
  if (pol != StoragePolicy::Heap && pol != StoragePolicy::Arena &&
      pol != StoragePolicy::Pool && pol != StoragePolicy::Shared)
    return false;
  return t.kind == Type::Kind::Class || t.kind == Type::Kind::List ||
         t.kind == Type::Kind::Map || t.kind == Type::Kind::Set || t.kind == Type::Kind::Array;
}

// Classe onde o campo foi DECLARADO (percorre a cadeia de bases).
ClassInfo* Semantic::findFieldOwner(ClassInfo& ci, const std::string& name) {
  ClassInfo* cur = &ci;
  for (int guard = 0; guard < 64 && cur != nullptr; guard++) {
    auto it = cur->fields.find(name);
    if (it != cur->fields.end()) return cur;
    if (cur->base.empty()) break;
    auto bit = classes_.find(cur->base);
    if (bit == classes_.end()) break;
    cur = &bit->second;
  }
  return nullptr;
}

// private: só dentro da própria classe (mesma ClassDecl — instâncias
// genéricas compartilham o decl do template). protected: também nas derivadas.
// Funções sintetizadas pelo compilador (derive Equatable etc.) acessam tudo.
// M11.1 Safety (spec §3/§10): THREAD RACE — escrita em variável GLOBAL
// dentro de spawn/parallel é corrida de dados, a menos que a global seja
// `shared` (intenção explícita), `threadlocal` (sem compartilhamento) ou
// `atomic` (RMW sincronizado). Chamado por checkAssign (`=` e compostas) e
// pelo caminho de ++/--, que antes escapavam da checagem.
void Semantic::checkGlobalRaceWrite(int line, const Expr* target) {
  if (inSpawnDepth_ <= 0) return;
  StoragePolicy pol = StoragePolicy::Auto;
  bool isAtomic = false;
  bool isGlobalWrite = false;
  std::string gname;
  if (target->kind == ExprKind::Ident) {
    auto* id = static_cast<const IdentExpr*>(target);
    if (id->symbol.kind == SymbolKind::GlobalVar) {
      Type t2;
      SymbolInfo siCopy = id->symbol;
      if (lookup(id->name, siCopy, t2, &pol)) {
        isGlobalWrite = true;
        isAtomic = id->symbol.atomic;
        gname = id->name;
      }
    }
  } else if (target->kind == ExprKind::Member) {
    auto* m = static_cast<const MemberExpr*>(target);
    if (m->isGlobalRef && m->resolvedGlobal) {
      isGlobalWrite = true;
      pol = m->resolvedGlobal->storage;
      isAtomic = m->fieldAtomic;
      gname = m->resolvedGlobal->name;
    }
  }
  if (isGlobalWrite && pol != StoragePolicy::Shared &&
      pol != StoragePolicy::ThreadLocal && !isAtomic)
    error(line, "THREAD RACE: escrita na global '" + gname +
                       "' dentro de 'spawn'/'parallel' sem sincronização — "
                       "declare-a como 'shared " + gname + ";' (ou "
                       "'threadlocal'/'atomic')");
}

bool Semantic::canAccessMember(const ClassInfo& ownerCi, Access acc) {
  if (acc == Access::Public) return true;
  if (acc == Access::Internal)
    return ownerCi.decl->moduleName == curModule_ ||
           ownerCi.decl->filePath == curFile_;
  if (!currentFunction_) return false;
  if (currentFunction_->isSynthetic) return true;
  if (!currentFunction_->isMethod) return false;
  auto it = classes_.find(currentFunction_->ownerClass);
  if (it == classes_.end()) return false;
  const ClassInfo* cur = &it->second;
  if (acc == Access::Private) return cur->decl == ownerCi.decl;
  // protected: classe corrente ou qualquer ancestral dela
  for (int guard = 0; guard < 64 && cur != nullptr; guard++) {
    if (cur->decl == ownerCi.decl) return true;
    if (cur->base.empty()) break;
    auto bit = classes_.find(cur->base);
    if (bit == classes_.end()) break;
    cur = &bit->second;
  }
  return false;
}

// ---------------------------------------------------------------------------
// M10.1c (v0.46) / v2 LANG-V2-003: motor CTFE determinístico para `const`/`compiletime`
// Suporta: Int/UInt (com wraparound exato de largura), Float/double, Bool, Char,
// String (.Length, [i], +, ==, !=), Arrays constantes ([i], .Length), Structs
// literais (.campo), if/else-if/else, while/do-while/for, break/continue, switch,
// match, atribuições simples/compostas, ++/--, chamadas aninhadas const e fuel cap.
// ---------------------------------------------------------------------------

void Semantic::collectConstCtEnv(std::map<std::string, CtVal>& env) {
  for (auto& scope : scopes_) {
    for (auto& kv : scope.constVals) {
      CtVal cv;
      cv.kind = CtVal::Kind::Int;
      cv.i = kv.second;
      cv.bits = 64;
      auto vit = scope.varTypes.find(kv.first);
      if (vit != scope.varTypes.end()) cv = coerceCtVal(cv, vit->second);
      env[kv.first] = std::move(cv);
    }
    for (auto& kv : scope.constStrVals) {
      CtVal cv;
      cv.kind = CtVal::Kind::Str;
      cv.s = kv.second;
      env[kv.first] = std::move(cv);
    }
    for (auto& kv : scope.constCtVals) {
      env[kv.first] = kv.second;
    }
  }
}

Semantic::CtVal Semantic::coerceCtVal(const CtVal& v, const Type& t) const {
  CtVal r = v;
  switch (t.kind) {
    case Type::Kind::Int: {
      int bits = t.bits > 0 ? t.bits : 64;
      unsigned long long raw = v.asUnsigned();
      if (bits < 64) {
        unsigned long long mask = (1ULL << bits) - 1ULL;
        raw &= mask;
        if (raw & (1ULL << (bits - 1))) raw |= ~mask;
      }
      r.kind = CtVal::Kind::Int;
      r.i = (long long)raw;
      r.bits = bits;
      break;
    }
    case Type::Kind::UInt: {
      int bits = t.bits > 0 ? t.bits : 64;
      unsigned long long raw = v.asUnsigned();
      if (bits < 64) raw &= ((1ULL << bits) - 1ULL);
      r.kind = CtVal::Kind::UInt;
      r.u = raw;
      r.bits = bits;
      break;
    }
    case Type::Kind::Float: {
      int bits = t.bits > 0 ? t.bits : 64;
      double d = v.asFloat();
      if (bits <= 32) d = (double)(float)d;
      r.kind = CtVal::Kind::Float;
      r.d = d;
      r.bits = bits;
      break;
    }
    case Type::Kind::Bool:
      r.kind = CtVal::Kind::Bool;
      r.i = v.isZero() ? 0 : 1;
      r.bits = 8;
      break;
    case Type::Kind::Char:
      r.kind = CtVal::Kind::Int;
      r.i = (long long)(unsigned char)(v.asUnsigned() & 0xFFULL);
      r.bits = 8;
      break;
    case Type::Kind::Enum:
      r.kind = CtVal::Kind::Int;
      r.i = v.asSigned();
      r.bits = 64;
      break;
    case Type::Kind::Array:
      if (r.kind == CtVal::Kind::Array && t.elem) {
        for (auto& el : r.elems) el = coerceCtVal(el, *t.elem);
      }
      break;
    case Type::Kind::Class:
      if (r.kind == CtVal::Kind::Struct) {
        auto cit = classes_.find(t.name);
        if (cit != classes_.end()) {
          r.typeName = t.name;
          for (auto& [fn, fm] : cit->second.fields) {
            auto fit = r.fields.find(fn);
            if (fit != r.fields.end()) fit->second = coerceCtVal(fit->second, fm.first);
          }
        }
      }
      break;
    default:
      break;
  }
  return r;
}

std::unique_ptr<Expr> Semantic::ctValToExpr(const CtVal& v, const Type& t, int line) {
  switch (t.kind) {
    case Type::Kind::Int:
    case Type::Kind::UInt:
    case Type::Kind::Enum: {
      auto lit = std::make_unique<IntLitExpr>();
      lit->line = line;
      lit->exprType = t;
      lit->value = (v.kind == CtVal::Kind::UInt) ? (long long)v.u : v.asSigned();
      lit->isUnsigned = (t.kind == Type::Kind::UInt);
      return lit;
    }
    case Type::Kind::Bool: {
      auto lit = std::make_unique<BoolLitExpr>();
      lit->line = line;
      lit->exprType = t;
      lit->value = !v.isZero();
      return lit;
    }
    case Type::Kind::Char: {
      auto lit = std::make_unique<CharLitExpr>();
      lit->line = line;
      lit->exprType = t;
      lit->value = (char)(v.asUnsigned() & 0xFFULL);
      return lit;
    }
    case Type::Kind::Float: {
      auto lit = std::make_unique<FloatLitExpr>();
      lit->line = line;
      lit->exprType = t;
      lit->value = v.asFloat();
      lit->explicitBits = t.bits;
      return lit;
    }
    case Type::Kind::String: {
      if (v.kind != CtVal::Kind::Str) return nullptr;
      auto lit = std::make_unique<StringLitExpr>();
      lit->line = line;
      lit->exprType = t;
      lit->value = v.s;
      return lit;
    }
    case Type::Kind::Array: {
      if (v.kind != CtVal::Kind::Array || !t.elem) return nullptr;
      auto al = std::make_unique<ArrayLitExpr>();
      al->line = line;
      al->exprType = t;
      for (const auto& el : v.elems) {
        auto ee = ctValToExpr(el, *t.elem, line);
        if (!ee) return nullptr;
        al->elements.push_back(std::move(ee));
      }
      return al;
    }
    case Type::Kind::Class: {
      if (v.kind != CtVal::Kind::Struct) return nullptr;
      auto cit = classes_.find(t.name);
      if (cit == classes_.end() || !cit->second.decl || !cit->second.decl->isStruct)
        return nullptr;
      auto ne = std::make_unique<NewExpr>();
      ne->line = line;
      ne->exprType = t;
      ne->className = t.name;
      ne->isStructLit = true;
      ne->resolved = true;
      for (const auto& [fname, fmeta] : cit->second.fields) {
        auto fit = v.fields.find(fname);
        if (fit == v.fields.end()) continue;
        auto fe = ctValToExpr(fit->second, fmeta.first, line);
        if (!fe) return nullptr;
        ne->argNames.push_back(fname);
        ne->args.push_back(std::move(fe));
      }
      return ne;
    }
    default:
      return nullptr;
  }
}

std::optional<Semantic::CtVal>
Semantic::evalCtExprV(Expr* e, CtEnv& env, FunctionDecl* fn, int depth, CtState& st) {
  auto ctLookupMut = [](CtEnv& eenv, const std::string& name) -> CtVal* {
    for (auto it = eenv.rbegin(); it != eenv.rend(); ++it) {
      auto found = it->find(name);
      if (found != it->end()) return &found->second;
    }
    return nullptr;
  };
  std::function<CtVal(const Type&)> ctDefaultVal = [&](const Type& t) -> CtVal {
    CtVal v;
    switch (t.kind) {
      case Type::Kind::Int: v.kind = CtVal::Kind::Int; v.i = 0; v.bits = t.bits ? t.bits : 64; break;
      case Type::Kind::UInt: v.kind = CtVal::Kind::UInt; v.u = 0; v.bits = t.bits ? t.bits : 64; break;
      case Type::Kind::Float: v.kind = CtVal::Kind::Float; v.d = 0.0; v.bits = t.bits ? t.bits : 64; break;
      case Type::Kind::Bool: v.kind = CtVal::Kind::Bool; v.i = 0; v.bits = 8; break;
      case Type::Kind::Char: v.kind = CtVal::Kind::Int; v.i = 0; v.bits = 8; break;
      case Type::Kind::String: v.kind = CtVal::Kind::Str; v.s = ""; break;
      case Type::Kind::Array:
        v.kind = CtVal::Kind::Array;
        if (t.elem && t.arraySize > 0 && t.arraySize <= 65536) {
          v.elems.assign((size_t)t.arraySize, ctDefaultVal(*t.elem));
        }
        break;
      case Type::Kind::Class: {
        auto cit = classes_.find(t.name);
        if (cit != classes_.end() && cit->second.decl && cit->second.decl->isStruct) {
          v.kind = CtVal::Kind::Struct;
          v.typeName = t.name;
          for (const auto& [fname, fmeta] : cit->second.fields) {
            v.fields[fname] = ctDefaultVal(fmeta.first);
          }
        }
        break;
      }
      default: break;
    }
    return v;
  };
  if (!e) return std::nullopt;
  if (--st.fuel <= 0) {
    st.fuelExceeded = true;
    st.errorMsg = "limite de passos em compile-time excedido";
    return std::nullopt;
  }
  switch (e->kind) {
    case ExprKind::IntLit: {
      auto* il = static_cast<IntLitExpr*>(e);
      CtVal v;
      if (il->isUnsigned || e->exprType.kind == Type::Kind::UInt) {
        v.kind = CtVal::Kind::UInt;
        v.u = (unsigned long long)il->value;
        v.bits = e->exprType.bits > 0 ? e->exprType.bits : 64;
      } else {
        v.kind = CtVal::Kind::Int;
        v.i = il->value;
        v.bits = e->exprType.bits > 0 ? e->exprType.bits : 64;
      }
      return v;
    }
    case ExprKind::FloatLit: {
      auto* fl = static_cast<FloatLitExpr*>(e);
      CtVal v;
      v.kind = CtVal::Kind::Float;
      v.bits = (e->exprType.bits > 0) ? e->exprType.bits : (fl->explicitBits > 0 ? fl->explicitBits : 64);
      v.d = (v.bits <= 32) ? (double)(float)fl->value : fl->value;
      return v;
    }
    case ExprKind::CharLit: {
      CtVal v;
      v.kind = CtVal::Kind::Int;
      v.i = (long long)(unsigned char)static_cast<CharLitExpr*>(e)->value;
      v.bits = 8;
      return v;
    }
    case ExprKind::BoolLit: {
      CtVal v;
      v.kind = CtVal::Kind::Bool;
      v.i = static_cast<BoolLitExpr*>(e)->value ? 1 : 0;
      v.bits = 8;
      return v;
    }
    case ExprKind::StringLit: {
      CtVal v;
      v.kind = CtVal::Kind::Str;
      v.s = static_cast<StringLitExpr*>(e)->value;
      return v;
    }
    case ExprKind::ArrayLit: {
      auto* al = static_cast<ArrayLitExpr*>(e);
      CtVal v;
      v.kind = CtVal::Kind::Array;
      for (auto& el : al->elements) {
        auto ev = evalCtExprV(el.get(), env, fn, depth, st);
        if (!ev) return std::nullopt;
        if (e->exprType.kind == Type::Kind::Array && e->exprType.elem)
          v.elems.push_back(coerceCtVal(*ev, *e->exprType.elem));
        else
          v.elems.push_back(std::move(*ev));
      }
      return v;
    }
    case ExprKind::New: {
      auto* ne = static_cast<NewExpr*>(e);
      if (!ne->isStructLit) return std::nullopt;
      std::string cname = ne->exprType.kind == Type::Kind::Class ? ne->exprType.name : ne->className;
      auto cit = classes_.find(cname);
      if (cit == classes_.end() || !cit->second.decl || !cit->second.decl->isStruct)
        return std::nullopt;
      CtVal v = ctDefaultVal(ne->exprType.kind == Type::Kind::Class ? ne->exprType : Type::makeClass(cname));
      for (size_t i = 0; i < ne->args.size(); i++) {
        auto fv = evalCtExprV(ne->args[i].get(), env, fn, depth, st);
        if (!fv) return std::nullopt;
        if (i < ne->argNames.size() && !ne->argNames[i].empty()) {
          auto fit = cit->second.fields.find(ne->argNames[i]);
          if (fit != cit->second.fields.end())
            v.fields[ne->argNames[i]] = coerceCtVal(*fv, fit->second.first);
          else
            v.fields[ne->argNames[i]] = std::move(*fv);
        }
      }
      return v;
    }
    case ExprKind::Ident: {
      const std::string& nm = static_cast<IdentExpr*>(e)->name;
      if (auto* p = ctLookupMut(env, nm)) return *p;
      // Busca constantes nos escopos ativos (de dentro para fora)
      for (auto sit = scopes_.rbegin(); sit != scopes_.rend(); ++sit) {
        auto it = sit->constCtVals.find(nm);
        if (it != sit->constCtVals.end()) return it->second;
        auto it2 = sit->constVals.find(nm);
        if (it2 != sit->constVals.end()) {
          CtVal cv;
          cv.kind = CtVal::Kind::Int;
          cv.i = it2->second;
          auto vit = sit->varTypes.find(nm);
          if (vit != sit->varTypes.end()) cv = coerceCtVal(cv, vit->second);
          return cv;
        }
        auto it3 = sit->constStrVals.find(nm);
        if (it3 != sit->constStrVals.end()) {
          CtVal cv;
          cv.kind = CtVal::Kind::Str;
          cv.s = it3->second;
          return cv;
        }
      }
      return std::nullopt;
    }
    case ExprKind::Member: {
      auto* m = static_cast<MemberExpr*>(e);
      if (m->isEnumConst || m->isArrayLength) {
        CtVal v;
        v.kind = CtVal::Kind::Int;
        v.i = m->enumValue;
        v.bits = 64;
        return v;
      }
      if (m->isGlobalRef && m->resolvedGlobal) {
        if (!m->resolvedGlobal->isConst) {
          st.errorMsg = "'" + m->resolvedGlobal->name + "' não é constante";
          return std::nullopt;
        }
        if (m->resolvedGlobal->init) {
          auto it = scopes_.empty() ? std::map<std::string, CtVal>::iterator{} : scopes_[0].constCtVals.find(m->resolvedGlobal->name);
          if (!scopes_.empty() && it != scopes_[0].constCtVals.end()) return it->second;
          return evalCtExprV(m->resolvedGlobal->init.get(), env, fn, depth, st);
        }
        return std::nullopt;
      }
      if (m->object) {
        auto ov = evalCtExprV(m->object.get(), env, fn, depth, st);
        if (!ov) return std::nullopt;
        if ((m->isStringLength || m->member == "Length") && ov->kind == CtVal::Kind::Str) {
          CtVal v;
          v.kind = CtVal::Kind::Int;
          v.i = (long long)ov->s.size();
          v.bits = 32;
          return v;
        }
        if (m->member == "Length" && ov->kind == CtVal::Kind::Array) {
          CtVal v;
          v.kind = CtVal::Kind::Int;
          v.i = (long long)ov->elems.size();
          v.bits = 32;
          return v;
        }
        if (ov->kind == CtVal::Kind::Struct) {
          auto fit = ov->fields.find(m->member);
          if (fit != ov->fields.end()) return fit->second;
        }
      }
      return std::nullopt;
    }
    case ExprKind::Index: {
      auto* ix = static_cast<IndexExpr*>(e);
      if (ix->isRange) return std::nullopt;
      auto ov = evalCtExprV(ix->object.get(), env, fn, depth, st);
      auto iv = evalCtExprV(ix->index.get(), env, fn, depth, st);
      if (!ov || !iv) return std::nullopt;
      long long idx = iv->asSigned();
      if (ov->kind == CtVal::Kind::Str) {
        if (idx < 0 || (size_t)idx >= ov->s.size()) {
          st.errorMsg = "índice fora dos limites de string em compile-time";
          return std::nullopt;
        }
        CtVal v;
        v.kind = CtVal::Kind::Int;
        v.i = (long long)(unsigned char)ov->s[(size_t)idx];
        v.bits = 8;
        return v;
      }
      if (ov->kind == CtVal::Kind::Array) {
        if (idx < 0 || (size_t)idx >= ov->elems.size()) {
          st.errorMsg = "índice fora dos limites de array em compile-time";
          return std::nullopt;
        }
        return ov->elems[(size_t)idx];
      }
      return std::nullopt;
    }
    case ExprKind::Binary: {
      auto* b = static_cast<BinaryExpr*>(e);
      // curto-circuito para && e ||
      if (b->op == BinOp::And) {
        auto l = evalCtExprV(b->lhs.get(), env, fn, depth, st);
        if (!l) return std::nullopt;
        if (l->isZero()) {
          CtVal res; res.kind = CtVal::Kind::Bool; res.i = 0; res.bits = 8;
          return res;
        }
        auto r = evalCtExprV(b->rhs.get(), env, fn, depth, st);
        if (!r) return std::nullopt;
        CtVal res; res.kind = CtVal::Kind::Bool; res.i = r->isZero() ? 0 : 1; res.bits = 8;
        return res;
      }
      if (b->op == BinOp::Or) {
        auto l = evalCtExprV(b->lhs.get(), env, fn, depth, st);
        if (!l) return std::nullopt;
        if (!l->isZero()) {
          CtVal res; res.kind = CtVal::Kind::Bool; res.i = 1; res.bits = 8;
          return res;
        }
        auto r = evalCtExprV(b->rhs.get(), env, fn, depth, st);
        if (!r) return std::nullopt;
        CtVal res; res.kind = CtVal::Kind::Bool; res.i = r->isZero() ? 0 : 1; res.bits = 8;
        return res;
      }
      auto l = evalCtExprV(b->lhs.get(), env, fn, depth, st);
      auto r = evalCtExprV(b->rhs.get(), env, fn, depth, st);
      if (!l || !r) return std::nullopt;
      if (b->op == BinOp::MatMul) return std::nullopt;

      // Strings: +, ==, !=
      if (l->kind == CtVal::Kind::Str && r->kind == CtVal::Kind::Str) {
        if (b->op == BinOp::Add) {
          CtVal res; res.kind = CtVal::Kind::Str; res.s = l->s + r->s;
          return res;
        }
        if (b->op == BinOp::Eq || b->op == BinOp::Ne) {
          bool eq = (l->s == r->s);
          CtVal res; res.kind = CtVal::Kind::Bool; res.i = (b->op == BinOp::Eq ? eq : !eq) ? 1 : 0; res.bits = 8;
          return res;
        }
        return std::nullopt;
      }

      // Float
      if (l->kind == CtVal::Kind::Float || r->kind == CtVal::Kind::Float ||
          b->exprType.kind == Type::Kind::Float) {
        double ld = l->asFloat(), rd = r->asFloat();
        CtVal res;
        switch (b->op) {
          case BinOp::Add: res.kind = CtVal::Kind::Float; res.d = ld + rd; break;
          case BinOp::Sub: res.kind = CtVal::Kind::Float; res.d = ld - rd; break;
          case BinOp::Mul: res.kind = CtVal::Kind::Float; res.d = ld * rd; break;
          case BinOp::Div:
            if (rd == 0.0) { st.errorMsg = "divisão por zero em compile-time"; return std::nullopt; }
            res.kind = CtVal::Kind::Float; res.d = ld / rd; break;
          case BinOp::Eq: res.kind = CtVal::Kind::Bool; res.i = (ld == rd) ? 1 : 0; return res;
          case BinOp::Ne: res.kind = CtVal::Kind::Bool; res.i = (ld != rd) ? 1 : 0; return res;
          case BinOp::Lt: res.kind = CtVal::Kind::Bool; res.i = (ld < rd) ? 1 : 0; return res;
          case BinOp::Gt: res.kind = CtVal::Kind::Bool; res.i = (ld > rd) ? 1 : 0; return res;
          case BinOp::Le: res.kind = CtVal::Kind::Bool; res.i = (ld <= rd) ? 1 : 0; return res;
          case BinOp::Ge: res.kind = CtVal::Kind::Bool; res.i = (ld >= rd) ? 1 : 0; return res;
          default: return std::nullopt;
        }
        if (b->exprType.kind == Type::Kind::Float) res = coerceCtVal(res, b->exprType);
        return res;
      }

      // Int / UInt / Bool / Char
      bool isUnsigned = (b->exprType.kind == Type::Kind::UInt) ||
                        (l->kind == CtVal::Kind::UInt) ||
                        (r->kind == CtVal::Kind::UInt) ||
                        (b->lhs->exprType.kind == Type::Kind::UInt) ||
                        (b->rhs->exprType.kind == Type::Kind::UInt);
      int bits = (b->exprType.isInteger() && b->exprType.bits > 0) ? b->exprType.bits : 64;

      if (isUnsigned) {
        unsigned long long ul = l->asUnsigned(), ur = r->asUnsigned();
        CtVal res;
        switch (b->op) {
          case BinOp::Add: res.kind = CtVal::Kind::UInt; res.u = ul + ur; break;
          case BinOp::Sub: res.kind = CtVal::Kind::UInt; res.u = ul - ur; break;
          case BinOp::Mul: res.kind = CtVal::Kind::UInt; res.u = ul * ur; break;
          case BinOp::Div:
            if (ur == 0) { st.errorMsg = "divisão por zero em compile-time"; return std::nullopt; }
            res.kind = CtVal::Kind::UInt; res.u = ul / ur; break;
          case BinOp::Mod:
            if (ur == 0) { st.errorMsg = "módulo por zero em compile-time"; return std::nullopt; }
            res.kind = CtVal::Kind::UInt; res.u = ul % ur; break;
          case BinOp::BitAnd: res.kind = CtVal::Kind::UInt; res.u = ul & ur; break;
          case BinOp::BitOr:  res.kind = CtVal::Kind::UInt; res.u = ul | ur; break;
          case BinOp::BitXor: res.kind = CtVal::Kind::UInt; res.u = ul ^ ur; break;
          case BinOp::Shl:
            if (ur >= (unsigned long long)bits) { st.errorMsg = "shift fora dos limites em compile-time"; return std::nullopt; }
            res.kind = CtVal::Kind::UInt; res.u = ul << ur; break;
          case BinOp::Shr:
            if (ur >= (unsigned long long)bits) { st.errorMsg = "shift fora dos limites em compile-time"; return std::nullopt; }
            res.kind = CtVal::Kind::UInt; res.u = ul >> ur; break;
          case BinOp::Eq: res.kind = CtVal::Kind::Bool; res.i = (ul == ur) ? 1 : 0; return res;
          case BinOp::Ne: res.kind = CtVal::Kind::Bool; res.i = (ul != ur) ? 1 : 0; return res;
          case BinOp::Lt: res.kind = CtVal::Kind::Bool; res.i = (ul < ur) ? 1 : 0; return res;
          case BinOp::Gt: res.kind = CtVal::Kind::Bool; res.i = (ul > ur) ? 1 : 0; return res;
          case BinOp::Le: res.kind = CtVal::Kind::Bool; res.i = (ul <= ur) ? 1 : 0; return res;
          case BinOp::Ge: res.kind = CtVal::Kind::Bool; res.i = (ul >= ur) ? 1 : 0; return res;
          default: return std::nullopt;
        }
        res.bits = bits;
        if (b->exprType.isInteger()) res = coerceCtVal(res, b->exprType);
        return res;
      } else {
        long long sl = l->asSigned(), sr = r->asSigned();
        unsigned long long ul = (unsigned long long)sl, ur = (unsigned long long)sr;
        CtVal res;
        switch (b->op) {
          case BinOp::Add: res.kind = CtVal::Kind::Int; res.i = (long long)(ul + ur); break;
          case BinOp::Sub: res.kind = CtVal::Kind::Int; res.i = (long long)(ul - ur); break;
          case BinOp::Mul: res.kind = CtVal::Kind::Int; res.i = (long long)(ul * ur); break;
          case BinOp::Div:
            if (sr == 0 || (sl == LLONG_MIN && sr == -1)) {
              st.errorMsg = "divisão inválida em compile-time";
              return std::nullopt;
            }
            res.kind = CtVal::Kind::Int; res.i = sl / sr; break;
          case BinOp::Mod:
            if (sr == 0 || (sl == LLONG_MIN && sr == -1)) {
              st.errorMsg = "módulo inválido em compile-time";
              return std::nullopt;
            }
            res.kind = CtVal::Kind::Int; res.i = sl % sr; break;
          case BinOp::BitAnd: res.kind = CtVal::Kind::Int; res.i = sl & sr; break;
          case BinOp::BitOr:  res.kind = CtVal::Kind::Int; res.i = sl | sr; break;
          case BinOp::BitXor: res.kind = CtVal::Kind::Int; res.i = sl ^ sr; break;
          case BinOp::Shl:
            if (sr < 0 || sr >= bits) { st.errorMsg = "shift fora dos limites em compile-time"; return std::nullopt; }
            res.kind = CtVal::Kind::Int; res.i = (long long)(ul << sr); break;
          case BinOp::Shr:
            if (sr < 0 || sr >= bits) { st.errorMsg = "shift fora dos limites em compile-time"; return std::nullopt; }
            res.kind = CtVal::Kind::Int; res.i = sl >> sr; break;
          case BinOp::Eq: res.kind = CtVal::Kind::Bool; res.i = (sl == sr) ? 1 : 0; return res;
          case BinOp::Ne: res.kind = CtVal::Kind::Bool; res.i = (sl != sr) ? 1 : 0; return res;
          case BinOp::Lt: res.kind = CtVal::Kind::Bool; res.i = (sl < sr) ? 1 : 0; return res;
          case BinOp::Gt: res.kind = CtVal::Kind::Bool; res.i = (sl > sr) ? 1 : 0; return res;
          case BinOp::Le: res.kind = CtVal::Kind::Bool; res.i = (sl <= sr) ? 1 : 0; return res;
          case BinOp::Ge: res.kind = CtVal::Kind::Bool; res.i = (sl >= sr) ? 1 : 0; return res;
          default: return std::nullopt;
        }
        res.bits = bits;
        if (b->exprType.isInteger() && b->exprType.bits > 0) res = coerceCtVal(res, b->exprType);
        return res;
      }
    }
    case ExprKind::Unary: {
      auto* u = static_cast<UnaryExpr*>(e);
      switch (u->op) {
        case UnOp::Neg: {
          auto v = evalCtExprV(u->operand.get(), env, fn, depth, st);
          if (!v) return std::nullopt;
          if (v->kind == CtVal::Kind::Float) {
            CtVal r = *v; r.d = -r.d; return r;
          }
          CtVal r;
          r.kind = CtVal::Kind::Int;
          r.i = (long long)(0ULL - v->asUnsigned());
          r.bits = v->bits;
          return r;
        }
        case UnOp::Not: {
          auto v = evalCtExprV(u->operand.get(), env, fn, depth, st);
          if (!v) return std::nullopt;
          CtVal r; r.kind = CtVal::Kind::Bool; r.i = v->isZero() ? 1 : 0; r.bits = 8;
          return r;
        }
        case UnOp::BitNot: {
          auto v = evalCtExprV(u->operand.get(), env, fn, depth, st);
          if (!v) return std::nullopt;
          if (v->kind == CtVal::Kind::UInt) {
            CtVal r = *v;
            r.u = ~r.u;
            if (r.bits < 64) r.u &= ((1ULL << r.bits) - 1ULL);
            return r;
          }
          CtVal r = *v;
          r.kind = CtVal::Kind::Int;
          r.i = ~v->asSigned();
          return r;
        }
        case UnOp::PreInc:
        case UnOp::PreDec:
        case UnOp::PostInc:
        case UnOp::PostDec: {
          if (u->operand->kind != ExprKind::Ident) return std::nullopt;
          auto* slot = ctLookupMut(env, static_cast<IdentExpr*>(u->operand.get())->name);
          if (!slot) return std::nullopt;
          CtVal old = *slot;
          long long delta = (u->op == UnOp::PreInc || u->op == UnOp::PostInc) ? 1 : -1;
          if (slot->kind == CtVal::Kind::UInt) {
            slot->u = (unsigned long long)(slot->u + (unsigned long long)delta);
            if (slot->bits < 64) slot->u &= ((1ULL << slot->bits) - 1ULL);
          } else if (slot->kind == CtVal::Kind::Float) {
            slot->d += (double)delta;
          } else {
            slot->i = (long long)((unsigned long long)slot->i + (unsigned long long)delta);
          }
          return (u->op == UnOp::PreInc || u->op == UnOp::PreDec) ? *slot : old;
        }
      }
      return std::nullopt;
    }
    case ExprKind::Assign: {
      auto* a = static_cast<AssignExpr*>(e);
      auto rhs = evalCtExprV(a->value.get(), env, fn, depth, st);
      if (!rhs) return std::nullopt;
      CtVal* slot = nullptr;
      Type targetTy = a->target->exprType;
      if (a->target->kind == ExprKind::Ident) {
        slot = ctLookupMut(env, static_cast<IdentExpr*>(a->target.get())->name);
      } else if (a->target->kind == ExprKind::Member) {
        auto* m = static_cast<MemberExpr*>(a->target.get());
        if (m->object && m->object->kind == ExprKind::Ident) {
          if (auto* obj = ctLookupMut(env, static_cast<IdentExpr*>(m->object.get())->name)) {
            if (obj->kind == CtVal::Kind::Struct) slot = &obj->fields[m->member];
          }
        }
      } else if (a->target->kind == ExprKind::Index) {
        auto* ix = static_cast<IndexExpr*>(a->target.get());
        if (ix->object && ix->object->kind == ExprKind::Ident) {
          if (auto* obj = ctLookupMut(env, static_cast<IdentExpr*>(ix->object.get())->name)) {
            auto iv = evalCtExprV(ix->index.get(), env, fn, depth, st);
            if (!iv) return std::nullopt;
            long long idx = iv->asSigned();
            if (obj->kind == CtVal::Kind::Array && idx >= 0 && (size_t)idx < obj->elems.size())
              slot = &obj->elems[(size_t)idx];
          }
        }
      }
      if (!slot) return std::nullopt;
      CtVal newVal = *rhs;
      if (a->op != AssignOp::Plain) {
        if (slot->kind == CtVal::Kind::Float || rhs->kind == CtVal::Kind::Float) {
          double lv = slot->asFloat(), rv = rhs->asFloat();
          newVal.kind = CtVal::Kind::Float;
          switch (a->op) {
            case AssignOp::Add: newVal.d = lv + rv; break;
            case AssignOp::Sub: newVal.d = lv - rv; break;
            case AssignOp::Mul: newVal.d = lv * rv; break;
            case AssignOp::Div: if (rv == 0.0) return std::nullopt; newVal.d = lv / rv; break;
            default: return std::nullopt;
          }
        } else if (slot->kind == CtVal::Kind::Str && rhs->kind == CtVal::Kind::Str && a->op == AssignOp::Add) {
          newVal.kind = CtVal::Kind::Str;
          newVal.s = slot->s + rhs->s;
        } else if (slot->kind == CtVal::Kind::UInt) {
          unsigned long long lv = slot->u, rv = rhs->asUnsigned();
          newVal.kind = CtVal::Kind::UInt;
          newVal.bits = slot->bits;
          switch (a->op) {
            case AssignOp::Add: newVal.u = lv + rv; break;
            case AssignOp::Sub: newVal.u = lv - rv; break;
            case AssignOp::Mul: newVal.u = lv * rv; break;
            case AssignOp::Div: if (rv == 0) return std::nullopt; newVal.u = lv / rv; break;
            case AssignOp::Mod: if (rv == 0) return std::nullopt; newVal.u = lv % rv; break;
            default: return std::nullopt;
          }
        } else {
          long long lv = slot->asSigned(), rv = rhs->asSigned();
          unsigned long long ul = (unsigned long long)lv, ur = (unsigned long long)rv;
          newVal.kind = CtVal::Kind::Int;
          newVal.bits = slot->bits;
          switch (a->op) {
            case AssignOp::Add: newVal.i = (long long)(ul + ur); break;
            case AssignOp::Sub: newVal.i = (long long)(ul - ur); break;
            case AssignOp::Mul: newVal.i = (long long)(ul * ur); break;
            case AssignOp::Div: if (rv == 0 || (lv == LLONG_MIN && rv == -1)) return std::nullopt; newVal.i = lv / rv; break;
            case AssignOp::Mod: if (rv == 0 || (lv == LLONG_MIN && rv == -1)) return std::nullopt; newVal.i = lv % rv; break;
            default: return std::nullopt;
          }
        }
      }
      if (targetTy.kind != Type::Kind::Unknown && targetTy.kind != Type::Kind::Void)
        newVal = coerceCtVal(newVal, targetTy);
      *slot = newVal;
      return *slot;
    }
    case ExprKind::Ternary: {
      auto* t = static_cast<TernaryExpr*>(e);
      auto c = evalCtExprV(t->cond.get(), env, fn, depth, st);
      if (!c) return std::nullopt;
      return evalCtExprV((!c->isZero() ? t->thenExpr : t->elseExpr).get(), env, fn, depth, st);
    }
    case ExprKind::Cast: {
      auto* cs = static_cast<CastExpr*>(e);
      auto v = evalCtExprV(cs->operand.get(), env, fn, depth, st);
      if (!v) return std::nullopt;
      Type target = (cs->exprType.kind != Type::Kind::Unknown) ? cs->exprType : cs->target;
      return coerceCtVal(*v, target);
    }
    case ExprKind::Comptime: {
      auto* ct = static_cast<ComptimeExpr*>(e);
      if (ct->isEvaluated) {
        if (ct->expr && (ct->expr->kind == ExprKind::ArrayLit || ct->expr->kind == ExprKind::New))
          return evalCtExprV(ct->expr.get(), env, fn, depth, st);
        CtVal v;
        if (ct->exprType.kind == Type::Kind::Float) {
          v.kind = CtVal::Kind::Float; v.d = ct->floatVal; v.bits = ct->exprType.bits ? ct->exprType.bits : 64;
        } else if (ct->exprType.kind == Type::Kind::String) {
          v.kind = CtVal::Kind::Str; v.s = ct->strVal;
        } else if (ct->exprType.kind == Type::Kind::Bool) {
          v.kind = CtVal::Kind::Bool; v.i = (ct->boolVal || ct->intVal != 0) ? 1 : 0; v.bits = 8;
        } else if (ct->exprType.kind == Type::Kind::UInt) {
          v.kind = CtVal::Kind::UInt; v.u = (unsigned long long)ct->intVal; v.bits = ct->exprType.bits ? ct->exprType.bits : 64;
        } else {
          v.kind = CtVal::Kind::Int; v.i = ct->intVal; v.bits = ct->exprType.bits ? ct->exprType.bits : 64;
        }
        return v;
      }
      return evalCtExprV(ct->expr.get(), env, fn, depth, st);
    }
    case ExprKind::Call: {
      auto* c = static_cast<CallExpr*>(e);
      if (c->folded) {
        CtVal v;
        if (c->foldIsFloat) {
          v.kind = CtVal::Kind::Float; v.d = c->foldFloat; v.bits = c->exprType.bits ? c->exprType.bits : 64;
        } else if (c->foldIsStr) {
          v.kind = CtVal::Kind::Str; v.s = c->foldStr;
        } else if (c->exprType.kind == Type::Kind::Bool) {
          v.kind = CtVal::Kind::Bool; v.i = c->foldValue != 0 ? 1 : 0; v.bits = 8;
        } else if (c->exprType.kind == Type::Kind::UInt) {
          v.kind = CtVal::Kind::UInt; v.u = (unsigned long long)c->foldValue; v.bits = c->exprType.bits ? c->exprType.bits : 64;
        } else {
          v.kind = CtVal::Kind::Int; v.i = c->foldValue; v.bits = c->exprType.bits ? c->exprType.bits : 64;
        }
        return v;
      }
      if (!c->resolved) return std::nullopt;
      if (!c->resolved->isCompiletime) {
        st.errorMsg = "chamada à função não-const '" + c->resolved->name + "' em contexto constante";
        return std::nullopt;
      }
      ensureCompiletimeChecked(c->resolved);
      std::vector<CtVal> args;
      for (size_t i = 0; i < c->args.size(); i++) {
        auto av = evalCtExprV(c->args[i].get(), env, fn, depth, st);
        if (!av) return std::nullopt;
        if (i < c->resolved->params.size())
          args.push_back(coerceCtVal(*av, c->resolved->params[i]->type));
        else
          args.push_back(std::move(*av));
      }
      return evalCompiletimeV(c->resolved, args, depth + 1, st);
    }
    case ExprKind::Match: {
      auto* m = static_cast<MatchExpr*>(e);
      auto sv = evalCtExprV(m->subject.get(), env, fn, depth, st);
      if (!sv) return std::nullopt;
      std::function<bool(const Pattern*, const CtVal&, std::map<std::string, CtVal>&)> matchPat =
          [&](const Pattern* p, const CtVal& val, std::map<std::string, CtVal>& binds) -> bool {
        if (!p) return false;
        switch (p->kind) {
          case Pattern::K::Wildcard: return true;
          case Pattern::K::Bind:
            binds[p->bindName] = val;
            return true;
          case Pattern::K::Const:
            return val.asSigned() == p->constValue;
          case Pattern::K::StrConst:
            return val.kind == CtVal::Kind::Str && val.s == p->strValue;
          case Pattern::K::Range: {
            long long n = val.asSigned();
            return n >= p->rangeLo && n <= p->rangeHi;
          }
          case Pattern::K::Struct: {
            if (val.kind != CtVal::Kind::Struct) return false;
            for (size_t k = 0; k < p->subNames.size() && k < p->subs.size(); k++) {
              auto fit = val.fields.find(p->subNames[k]);
              if (fit == val.fields.end()) return false;
              if (!matchPat(p->subs[k].get(), fit->second, binds)) return false;
            }
            return true;
          }
          default:
            return false;
        }
      };
      for (auto& arm : m->arms) {
        std::map<std::string, CtVal> binds;
        if (!matchPat(arm.pattern.get(), *sv, binds)) continue;
        if (arm.hasSubjectBind) binds[arm.subjectBind] = *sv;
        env.push_back(std::move(binds));
        bool guardOk = true;
        if (arm.guard) {
          auto gv = evalCtExprV(arm.guard.get(), env, fn, depth, st);
          if (!gv) { env.pop_back(); return std::nullopt; }
          guardOk = !gv->isZero();
        }
        if (!guardOk) { env.pop_back(); continue; }
        if (arm.yield) {
          auto yv = evalCtExprV(arm.yield.get(), env, fn, depth, st);
          env.pop_back();
          return yv;
        }
        env.pop_back();
        return std::nullopt;
      }
      return std::nullopt;
    }
    default:
      return std::nullopt;
  }
}

bool Semantic::evalCtStmtV(Stmt* s, CtEnv& env, FunctionDecl* fn, int depth, CtState& st) {
  if (!s) return true;
  if (--st.fuel <= 0) {
    st.fuelExceeded = true;
    st.errorMsg = "limite de passos em compile-time excedido";
    return false;
  }
  switch (s->kind) {
    case StmtKind::Block:
      return evalCtBlockV(static_cast<BlockStmt*>(s), env, fn, depth, st, true);
    case StmtKind::VarDecl: {
      auto* vd = static_cast<StmtVarDecl*>(s);
      for (auto& dcl : vd->decls) {
        CtVal val;
        if (dcl->init) {
          auto ev = evalCtExprV(dcl->init.get(), env, fn, depth, st);
          if (!ev) return false;
          val = coerceCtVal(*ev, dcl->type);
        } else {
          std::function<CtVal(const Type&)> mkDef = [&](const Type& t) -> CtVal {
            CtVal v;
            switch (t.kind) {
              case Type::Kind::Int: v.kind = CtVal::Kind::Int; v.i = 0; v.bits = t.bits ? t.bits : 64; break;
              case Type::Kind::UInt: v.kind = CtVal::Kind::UInt; v.u = 0; v.bits = t.bits ? t.bits : 64; break;
              case Type::Kind::Float: v.kind = CtVal::Kind::Float; v.d = 0.0; v.bits = t.bits ? t.bits : 64; break;
              case Type::Kind::Bool: v.kind = CtVal::Kind::Bool; v.i = 0; v.bits = 8; break;
              case Type::Kind::Char: v.kind = CtVal::Kind::Int; v.i = 0; v.bits = 8; break;
              case Type::Kind::String: v.kind = CtVal::Kind::Str; v.s = ""; break;
              case Type::Kind::Array:
                v.kind = CtVal::Kind::Array;
                if (t.elem && t.arraySize > 0 && t.arraySize <= 65536)
                  v.elems.assign((size_t)t.arraySize, mkDef(*t.elem));
                break;
              case Type::Kind::Class: {
                auto cit = classes_.find(t.name);
                if (cit != classes_.end() && cit->second.decl && cit->second.decl->isStruct) {
                  v.kind = CtVal::Kind::Struct;
                  v.typeName = t.name;
                  for (const auto& [fname, fmeta] : cit->second.fields)
                    v.fields[fname] = mkDef(fmeta.first);
                }
                break;
              }
              default: break;
            }
            return v;
          };
          val = mkDef(dcl->type);
        }
        env.back()[dcl->name] = std::move(val);
      }
      return true;
    }
    case StmtKind::Return: {
      auto* r = static_cast<ReturnStmt*>(s);
      if (!r->value) {
        CtVal z; z.kind = CtVal::Kind::Int; z.i = 0;
        st.returnVal = z;
      } else {
        auto ev = evalCtExprV(r->value.get(), env, fn, depth, st);
        if (!ev) return false;
        st.returnVal = (fn && fn->hasReturnType) ? coerceCtVal(*ev, fn->returnType) : *ev;
      }
      st.flow = CtState::Flow::Return;
      return true;
    }
    case StmtKind::Break:
      st.flow = CtState::Flow::Break;
      return true;
    case StmtKind::Continue:
      st.flow = CtState::Flow::Continue;
      return true;
    case StmtKind::If: {
      auto* i = static_cast<IfStmt*>(s);
      auto c = evalCtExprV(i->cond.get(), env, fn, depth, st);
      if (!c) return false;
      if (!c->isZero()) {
        return evalCtStmtV(i->thenBranch.get(), env, fn, depth, st);
      } else if (i->elseBranch) {
        return evalCtStmtV(i->elseBranch.get(), env, fn, depth, st);
      }
      return true;
    }
    case StmtKind::While: {
      auto* w = static_cast<WhileStmt*>(s);
      while (true) {
        if (--st.fuel <= 0) {
          st.fuelExceeded = true;
          st.errorMsg = "limite de passos em loop compile-time excedido";
          return false;
        }
        auto c = evalCtExprV(w->cond.get(), env, fn, depth, st);
        if (!c) return false;
        if (c->isZero()) break;
        if (!evalCtStmtV(w->body.get(), env, fn, depth, st)) return false;
        if (st.flow == CtState::Flow::Return) return true;
        if (st.flow == CtState::Flow::Break) { st.flow = CtState::Flow::Normal; break; }
        if (st.flow == CtState::Flow::Continue) { st.flow = CtState::Flow::Normal; continue; }
      }
      return true;
    }
    case StmtKind::DoWhile: {
      auto* dw = static_cast<DoWhileStmt*>(s);
      while (true) {
        if (--st.fuel <= 0) {
          st.fuelExceeded = true;
          st.errorMsg = "limite de passos em loop compile-time excedido";
          return false;
        }
        if (!evalCtStmtV(dw->body.get(), env, fn, depth, st)) return false;
        if (st.flow == CtState::Flow::Return) return true;
        if (st.flow == CtState::Flow::Break) { st.flow = CtState::Flow::Normal; break; }
        if (st.flow == CtState::Flow::Continue) { st.flow = CtState::Flow::Normal; }
        auto c = evalCtExprV(dw->cond.get(), env, fn, depth, st);
        if (!c) return false;
        if (c->isZero()) break;
      }
      return true;
    }
    case StmtKind::For: {
      auto* f = static_cast<ForStmt*>(s);
      env.emplace_back();
      if (f->init && !evalCtStmtV(f->init.get(), env, fn, depth, st)) {
        env.pop_back();
        return false;
      }
      while (true) {
        if (--st.fuel <= 0) {
          env.pop_back();
          st.fuelExceeded = true;
          st.errorMsg = "limite de passos em loop compile-time excedido";
          return false;
        }
        if (f->cond) {
          auto c = evalCtExprV(f->cond.get(), env, fn, depth, st);
          if (!c) { env.pop_back(); return false; }
          if (c->isZero()) break;
        }
        if (!evalCtStmtV(f->body.get(), env, fn, depth, st)) {
          env.pop_back();
          return false;
        }
        if (st.flow == CtState::Flow::Return) { env.pop_back(); return true; }
        if (st.flow == CtState::Flow::Break) { st.flow = CtState::Flow::Normal; break; }
        if (st.flow == CtState::Flow::Continue) { st.flow = CtState::Flow::Normal; }
        if (f->step) {
          if (!evalCtExprV(f->step.get(), env, fn, depth, st)) {
            env.pop_back();
            return false;
          }
        }
      }
      env.pop_back();
      return true;
    }
    case StmtKind::Switch: {
      auto* sw = static_cast<SwitchStmt*>(s);
      auto sv = evalCtExprV(sw->subject.get(), env, fn, depth, st);
      if (!sv) return false;
      long long key = sv->asSigned();
      const std::vector<std::unique_ptr<Stmt>>* chosen = nullptr;
      for (const auto& c : sw->cases) {
        if (c.value == key) { chosen = &c.body; break; }
      }
      if (!chosen && !sw->defaultBody.empty()) chosen = &sw->defaultBody;
      if (chosen) {
        env.emplace_back();
        for (const auto& cs : *chosen) {
          if (!evalCtStmtV(cs.get(), env, fn, depth, st)) { env.pop_back(); return false; }
          if (st.flow == CtState::Flow::Return) { env.pop_back(); return true; }
          if (st.flow == CtState::Flow::Break) { st.flow = CtState::Flow::Normal; break; }
        }
        env.pop_back();
      }
      return true;
    }
    case StmtKind::ExprStmt: {
      auto* es = static_cast<ExprStmt*>(s);
      if (!evalCtExprV(es->expr.get(), env, fn, depth, st)) return false;
      return true;
    }
    default:
      return false;
  }
}

bool Semantic::evalCtBlockV(BlockStmt* b, CtEnv& env, FunctionDecl* fn, int depth,
                            CtState& st, bool pushScope) {
  if (!b) return true;
  if (pushScope) env.emplace_back();
  for (auto& s : b->stmts) {
    if (!evalCtStmtV(s.get(), env, fn, depth, st)) {
      if (pushScope) env.pop_back();
      return false;
    }
    if (st.flow != CtState::Flow::Normal) break;
  }
  if (pushScope) env.pop_back();
  return true;
}

std::optional<Semantic::CtVal> Semantic::evalCompiletimeV(
    FunctionDecl* fn, const std::vector<CtVal>& args, int depth, CtState& st) {
  if (depth > 64 || !fn || !fn->body) {
    if (depth > 64) st.errorMsg = "profundidade máxima de recursão compile-time excedida";
    return std::nullopt;
  }
  CtEnv env(1);
  collectConstCtEnv(env[0]);
  env.emplace_back();
  for (size_t i = 0; i < fn->params.size() && i < args.size(); i++)
    env.back()[fn->params[i]->name] = coerceCtVal(args[i], fn->params[i]->type);
  CtState::Flow savedFlow = st.flow;
  auto savedRet = st.returnVal;
  st.flow = CtState::Flow::Normal;
  st.returnVal.reset();
  bool ok = evalCtBlockV(fn->body.get(), env, fn, depth, st, false);
  auto res = st.returnVal;
  st.flow = savedFlow;
  st.returnVal = savedRet;
  if (!ok || !res) return std::nullopt;
  return res;
}

// Wrappers legados (compatibilidade com chamadores existentes)
std::optional<long long>
Semantic::evalCtExpr(Expr* e, std::map<std::string, long long>& env,
                     FunctionDecl* fn, int depth) {
  CtEnv cenv(1);
  collectConstCtEnv(cenv[0]);
  for (auto& kv : env) {
    CtVal cv; cv.kind = CtVal::Kind::Int; cv.i = kv.second; cv.bits = 64;
    cenv[0][kv.first] = cv;
  }
  CtState st;
  auto r = evalCtExprV(e, cenv, fn, depth, st);
  if (!r) return std::nullopt;
  if (r->kind == CtVal::Kind::Int || r->kind == CtVal::Kind::Bool) return r->i;
  if (r->kind == CtVal::Kind::UInt) return (long long)r->u;
  return std::nullopt;
}

bool Semantic::evalCtBlock(BlockStmt* b, std::map<std::string, long long>& env,
                           std::optional<long long>* result, FunctionDecl* fn,
                           int depth) {
  CtEnv cenv(1);
  collectConstCtEnv(cenv[0]);
  for (auto& kv : env) {
    CtVal cv; cv.kind = CtVal::Kind::Int; cv.i = kv.second; cv.bits = 64;
    cenv[0][kv.first] = cv;
  }
  CtState st;
  if (!evalCtBlockV(b, cenv, fn, depth, st, false)) return false;
  if (st.returnVal) *result = st.returnVal->asSigned();
  return true;
}

std::optional<long long> Semantic::evalCompiletime(
    FunctionDecl* fn, const std::vector<long long>& args, int depth) {
  std::vector<CtVal> cargs;
  for (auto a : args) {
    CtVal cv; cv.kind = CtVal::Kind::Int; cv.i = a; cv.bits = 64;
    cargs.push_back(cv);
  }
  CtState st;
  auto r = evalCompiletimeV(fn, cargs, depth, st);
  if (!r) return std::nullopt;
  return r->asSigned();
}

void Semantic::validateAtomicDecl(int line, const Type& t, bool atomic) {
  if (!atomic) return;
  if (!t.isInteger())
    error(line, "'atomic' é válido apenas para tipos inteiros (int, u8..u64, char)");
}

void Semantic::validateSoaType(const Type& t, int line) {
  if (!t.isSoa) return;
  if (t.kind != Type::Kind::Array && t.kind != Type::Kind::List) {
    error(line, "'soa' só pode ser aplicado a coleções (arrays ou listas)");
  }
  if (!t.elem) {
    error(line, "'soa' exige tipo de elemento definido");
  }
  const Type& elem = *t.elem;
  bool isStruct = false;
  if (elem.kind == Type::Kind::Class) {
    auto it = classes_.find(elem.name);
    if (it == classes_.end()) {
      for (auto& [k, ci] : classes_) {
        if (ci.decl && ci.decl->name == elem.name) {
          it = classes_.find(k);
          break;
        }
      }
    }
    if (it != classes_.end() && it->second.decl && it->second.decl->isStruct) {
      isStruct = true;
    }
  }
  if (!isStruct) {
    error(line, "'soa' exige um tipo struct como elemento da coleção");
  }
}

int Semantic::soaFieldBaseOffset(const std::string& structName, const std::string& fieldName, int capacity) const {
  if (capacity <= 0) capacity = 1;
  auto it = classes_.find(structName);
  if (it == classes_.end()) {
    for (auto& [k, ci] : classes_) {
      if (ci.decl && ci.decl->name == structName) {
        it = classes_.find(k);
        break;
      }
    }
  }
  if (it == classes_.end() || !it->second.decl) return 0;
  int offset = 0;
  for (auto& f : it->second.decl->fields) {
    if (f->name == fieldName) return offset;
    int elemSz = typeSizeC(f->type);
    if (elemSz < 1) elemSz = 1;
    int fieldArrayBytes = elemSz * capacity;
    fieldArrayBytes = (fieldArrayBytes + 15) & ~15;
    offset += fieldArrayBytes;
  }
  return offset;
}

int Semantic::soaTotalBytes(const std::string& structName, int capacity) const {
  if (capacity <= 0) capacity = 1;
  auto it = classes_.find(structName);
  if (it == classes_.end()) {
    for (auto& [k, ci] : classes_) {
      if (ci.decl && ci.decl->name == structName) {
        it = classes_.find(k);
        break;
      }
    }
  }
  if (it == classes_.end() || !it->second.decl) return 8 * capacity;
  int total = 0;
  for (auto& f : it->second.decl->fields) {
    int elemSz = typeSizeC(f->type);
    if (elemSz < 1) elemSz = 1;
    int fieldArrayBytes = elemSz * capacity;
    fieldArrayBytes = (fieldArrayBytes + 15) & ~15;
    total += fieldArrayBytes;
  }
  return total > 0 ? total : 8 * capacity;
}

FunctionDecl* Semantic::findMethod(ClassInfo& ci, const std::string& name, size_t argc,
                                   int line, const std::vector<Type>* explicitArgs) {
  if (ci.isInstance) {
    for (auto* m : ci.methods) {
      if (m->name == name && arityMatches(m, argc)) {
        if (explicitArgs && !explicitArgs->empty() && m->typeParams.empty())
          error(line, "'" + name + "' não é genérico (remova <...>)");
        return m;
      }
    }
    // instância de classe genérica: procura no template e instancia o método
    auto& tci = classes_[ci.templateFrom];
    FunctionDecl* fnd = nullptr;
    for (auto* m : tci.methods)
      if (m->name == name && arityMatches(m, argc)) { fnd = m; break; }
    if (!fnd) {
      if (!ci.base.empty()) {
        auto bit = classes_.find(ci.base);
        if (bit != classes_.end()) {
          if (auto* bm = findMethod(bit->second, name, argc, line, explicitArgs))
            return bm;
        }
      }
      if (ci.decl && !ci.decl->interfaces.empty()) {
        auto& ifArgsList = ci.interfaceTypeArgs.empty() ? ci.decl->interfaceTypeArgs : ci.interfaceTypeArgs;
        for (size_t ii = 0; ii < ci.decl->interfaces.size(); ii++) {
          std::string iname = ci.decl->interfaces[ii];
          if (ii < ifArgsList.size() && !ifArgsList[ii].empty()) {
            std::string mg = mangleClassName(iname, ifArgsList[ii]);
            if (!classes_.count(mg)) instantiateClassInfo(iname, ifArgsList[ii], line);
            iname = mg;
          }
          auto iit = classes_.find(iname);
          if (iit != classes_.end()) {
            if (auto* im = findMethod(iit->second, name, argc, line, explicitArgs))
              return im;
          }
        }
      }
      return nullptr;
    }
    std::vector<std::pair<std::string, Type>> cb;
    for (size_t i = 0; i < ci.typeParamNames.size(); i++)
      cb.push_back({ci.typeParamNames[i], ci.typeArgs[i]});
    if (fnd->typeParams.empty()) {
      if (explicitArgs && !explicitArgs->empty())
        error(line, "'" + name + "' não é genérico (remova <...>)");
      return methodInstance(fnd, mangleClassName(ci.templateFrom, ci.typeArgs), cb, {}, line);
    }
    // método genérico: exige tipos explícitos (M1 não infere métodos)
    if (!explicitArgs || explicitArgs->empty()) {
      std::string tps;
      for (auto& tp : fnd->typeParams) { if (!tps.empty()) tps += ","; tps += tp.name; }
      error(line, "método genérico '" + name + "' exige os tipos: <" + tps + ">");
    }
    std::vector<Type> own;
    for (auto& ga : *explicitArgs) own.push_back(resolveType(ga, line));
    return methodInstance(fnd, mangleClassName(ci.templateFrom, ci.typeArgs), cb, own, line);
  }
  for (auto* m : ci.methods) {
    if (m->name == name && arityMatches(m, argc)) {
      if (explicitArgs && !explicitArgs->empty() && m->typeParams.empty())
        error(line, "'" + name + "' não é genérico (remova <...>)");
      return m;
    }
  }
  if (!ci.base.empty()) {
    auto bit = classes_.find(ci.base);
    if (bit != classes_.end()) {
      if (auto* bm = findMethod(bit->second, name, argc, line, explicitArgs))
        return bm;
    }
  }
  // Busca em super-interfaces (para `interface Sub : Super` ou `abstract class A : I`
  // quando o método não foi redeclarado diretamente em A)
  if (ci.decl && !ci.decl->interfaces.empty()) {
    auto& ifArgsList = ci.interfaceTypeArgs.empty() ? ci.decl->interfaceTypeArgs : ci.interfaceTypeArgs;
    for (size_t ii = 0; ii < ci.decl->interfaces.size(); ii++) {
      std::string iname = ci.decl->interfaces[ii];
      if (ii < ifArgsList.size() && !ifArgsList[ii].empty()) {
        std::string mg = mangleClassName(iname, ifArgsList[ii]);
        if (!classes_.count(mg)) instantiateClassInfo(iname, ifArgsList[ii], line);
        iname = mg;
      }
      auto iit = classes_.find(iname);
      if (iit != classes_.end()) {
        if (auto* im = findMethod(iit->second, name, argc, line, explicitArgs))
          return im;
      }
    }
  }
  return nullptr;
}

FunctionDecl* Semantic::findFuncByNameAnyArity(const std::string& name, int line) {
  // `&fn` não passa aridade: o ponteiro é para a função inteira. Se houver
  // overloads, é ambíguo — a aridade não pode desambiguar aqui.
  std::vector<FunctionDecl*> cands;
  for (auto& fi : functions_) {
    auto* fn = fi.decl;
    if (fn->name == name && !fn->isMethod && !fn->isEnumMethod) cands.push_back(fn);
  }
  std::vector<FunctionDecl*> vis;
  for (auto* fn : cands)
    if (visibleFrom(fn->moduleName, fn->filePath, fn->access)) vis.push_back(fn);
  if (vis.empty()) return nullptr;
  if (vis.size() > 1)
    error(line, "'&" + name + "' é ambíguo (existe em" +
                    std::to_string(vis.size()) + " overloads); use nome qualificado");
  return vis[0];
}

FunctionDecl* Semantic::findStructOp(const std::string& clsCanon, const std::string& opName,
                                     const std::vector<Type>& argTypes, int line) {
  auto it = classes_.find(clsCanon);
  if (it == classes_.end()) return nullptr;
  FunctionDecl* assignableMatch = nullptr;
  for (auto* m : it->second.methods) {
    if (!m->isOperator || m->name != opName) continue;
    if (m->params.size() != argTypes.size()) continue;
    bool exact = true;
    bool assign = true;
    for (size_t i = 0; i < argTypes.size(); i++) {
      Type pt = resolveType(m->params[i]->type, line ? line : m->params[i]->line);
      if (!(pt == argTypes[i])) exact = false;
      if (!isAssignable(pt, argTypes[i])) { assign = false; break; }
    }
    if (exact) return m;
    if (assign && !assignableMatch) assignableMatch = m;
  }
  return assignableMatch;
}

FunctionDecl* Semantic::findFunction(const std::string& name, size_t argc, int line) {
  std::vector<FunctionDecl*> cands;
  for (auto& fi : functions_) {
    auto* fn = fi.decl;
    if (fn->name == name && !fn->isMethod && !fn->isEnumMethod && arityMatches(fn, argc))
      cands.push_back(fn);
  }
  std::vector<FunctionDecl*> vis;
  for (auto* fn : cands) {
    if (visibleFrom(fn->moduleName, fn->filePath, fn->access)) vis.push_back(fn);
  }
  if (vis.empty()) {
    if (!cands.empty())
      error(line, "função '" + name + "' é internal (não visível fora de seu módulo)");
    return nullptr;
  }
  if (vis.size() > 1) {
    std::string mods;
    for (auto* fn : vis) mods += " '" + fn->moduleName + "'";
    error(line, "função '" + name + "' é ambígua (definida em" + mods +
                    "); use nome qualificado (ex.: 'Mod." + name + "')");
  }
  return vis[0];
}

bool Semantic::arityMatches(const FunctionDecl* fn, size_t argc) const {
  if (fn->isVarargs) {
    size_t required = fn->params.size();
    for (size_t i = 0; i < fn->params.size(); i++) {
      if (fn->params[i]->defaultVal) { required = i; break; }
    }
    return argc >= required;
  }
  if (argc > fn->params.size()) return false;
  size_t required = fn->params.size();
  for (size_t i = 0; i < fn->params.size(); i++) {
    if (fn->params[i]->defaultVal) { required = i; break; }
  }
  return argc >= required;
}

size_t Semantic::requiredParams(const FunctionDecl* fn) const {
  for (size_t i = 0; i < fn->params.size(); i++)
    if (fn->params[i]->defaultVal) return i;
  return fn->params.size();
}

void Semantic::requireLvalue(Expr* e, const std::string& what) {
  bool ok = false;
  switch (e->kind) {
    case ExprKind::Ident: {
      auto* id = static_cast<IdentExpr*>(e);
      ok = !id->isProperty &&
           (id->symbol.kind == SymbolKind::LocalVar ||
            id->symbol.kind == SymbolKind::Param ||
            id->symbol.kind == SymbolKind::Field ||
            id->symbol.kind == SymbolKind::GlobalVar);
      break;
    }
    case ExprKind::Member: {
      auto* m = static_cast<MemberExpr*>(e);
      ok = !m->isProperty && !m->isEnumConst && !m->isArrayLength &&
           !m->isListLength && !m->isStringLength && !m->isModuleTypeRef && !m->isEnumCtor;
      break;
    }
    case ExprKind::Index:
      ok = !static_cast<IndexExpr*>(e)->isRange;
      break;
    default:
      break;
  }
  if (!ok)
    error(e->line, "argumento " + what + " precisa ser uma variável, campo ou "
                   "elemento de array (lvalue)");
  if (ok && e->kind == ExprKind::Ident && static_cast<IdentExpr*>(e)->symbol.atomic)
    error(e->line, "não é possível passar endereço de variável 'atomic' em " + what +
                   " (quebraria a atomicidade)");
  if (ok && e->kind == ExprKind::Member && static_cast<MemberExpr*>(e)->fieldAtomic)
    error(e->line, "não é possível passar endereço de campo 'atomic' em " + what +
                       " (quebraria a atomicidade)");
}

// ---------------------------------------------------------------------------
// Atribuição definida para 'out' (SPEC §5.2): ler um 'out' antes de atribuí-lo
// em TODOS os caminhos é erro — o callee não pode enxergar o valor antigo do
// lvalue do chamador. O conjunto outAssigned_ acompanha o fluxo (if/else
// interseção, loops conservadores — o corpo pode não rodar, try/catch: o corpo
// pode lançar, lock: throw escapa).
// ---------------------------------------------------------------------------
bool Semantic::isOutParam(const SymbolInfo& si) const {
  if (si.kind != SymbolKind::Param || si.slotIndex < 0) return false;
  if (!currentFunction_) return false;
  return (size_t)si.slotIndex < currentFunction_->params.size() &&
         currentFunction_->params[si.slotIndex]->byOut;
}

std::string Semantic::outDirectName(Expr* arg) {
  if (!arg || arg->kind != ExprKind::Ident) return "";
  SymbolInfo si;
  Type t;
  if (!lookup(static_cast<IdentExpr*>(arg)->name, si, t)) return "";
  return isOutParam(si) ? si.name : "";
}

void Semantic::outReadCheck(int line, const std::string& name) {
  if (!outAssigned_.count(name))
    error(line, "leitura do parâmetro 'out' '" + name +
                "' antes de atribuição definida (atribua '" + name +
                "' antes de ler)");
}

void Semantic::outMarkAssigned(const std::string& name) {
  outAssigned_.insert(name);
}

std::set<std::string> Semantic::outIntersect(const std::set<std::string>& a,
                                             const std::set<std::string>& b) const {
  std::set<std::string> r;
  std::set_intersection(a.begin(), a.end(), b.begin(), b.end(),
                        std::inserter(r, r.begin()));
  return r;
}

void Semantic::uninitMarkAssigned(const std::string& name) {
  SymbolInfo si;
  Type t;
  size_t foundScope = 0;
  if (lookup(name, si, t, nullptr, nullptr, &foundScope) &&
      si.kind == SymbolKind::LocalVar) {
    uninitLocals_.erase({foundScope, name});
  }
}

bool Semantic::stmtHasTopLevelBreak(const Stmt* s) const {
  if (!s) return false;
  switch (s->kind) {
    case StmtKind::Break:
      return true;
    case StmtKind::Block: {
      for (const auto& sub : static_cast<const BlockStmt*>(s)->stmts)
        if (stmtHasTopLevelBreak(sub.get())) return true;
      return false;
    }
    case StmtKind::If: {
      auto* i = static_cast<const IfStmt*>(s);
      return stmtHasTopLevelBreak(i->thenBranch.get()) ||
             stmtHasTopLevelBreak(i->elseBranch.get());
    }
    case StmtKind::Try: {
      auto* t = static_cast<const TryStmt*>(s);
      return stmtHasTopLevelBreak(t->body.get()) ||
             stmtHasTopLevelBreak(t->catchBody.get());
    }
    case StmtKind::Lock:
      return stmtHasTopLevelBreak(static_cast<const LockStmt*>(s)->body.get());
    case StmtKind::Scratch:
      return stmtHasTopLevelBreak(static_cast<const ScratchBlockStmt*>(s)->block.get());
    case StmtKind::ExprStmt: {
      auto* e = static_cast<const ExprStmt*>(s)->expr.get();
      if (e && e->kind == ExprKind::Match) {
        for (const auto& arm : static_cast<const MatchExpr*>(e)->arms) {
          for (const auto& st : arm.body)
            if (stmtHasTopLevelBreak(st.get())) return true;
        }
      }
      return false;
    }
    default:
      // loops e switch internos capturam o próprio break
      return false;
  }
}

bool Semantic::stmtListAlwaysReturns(const std::vector<std::unique_ptr<Stmt>>& stmts,
                                     bool includeLoopJumps) const {
  for (const auto& st : stmts) {
    if (alwaysReturns(st.get(), includeLoopJumps)) return true;
  }
  return false;
}

bool Semantic::alwaysReturns(const Stmt* s, bool includeLoopJumps) const {
  if (!s) return false;
  switch (s->kind) {
    case StmtKind::Return:
    case StmtKind::Throw:
    case StmtKind::Panic:
      return true;
    case StmtKind::Break:
    case StmtKind::Continue:
      return includeLoopJumps;
    case StmtKind::Block:
      return stmtListAlwaysReturns(static_cast<const BlockStmt*>(s)->stmts, includeLoopJumps);
    case StmtKind::If: {
      auto* i = static_cast<const IfStmt*>(s);
      return i->elseBranch && alwaysReturns(i->thenBranch.get(), includeLoopJumps) &&
             alwaysReturns(i->elseBranch.get(), includeLoopJumps);
    }
    case StmtKind::Switch: {
      auto* sw = static_cast<const SwitchStmt*>(s);
      if (sw->defaultBody.empty() || !stmtListAlwaysReturns(sw->defaultBody, false)) return false;
      for (const auto& c : sw->cases) {
        if (!stmtListAlwaysReturns(c.body, false)) return false;
      }
      return true;
    }
    case StmtKind::While: {
      auto* w = static_cast<const WhileStmt*>(s);
      if (w->cond && w->cond->kind == ExprKind::BoolLit &&
          static_cast<const BoolLitExpr*>(w->cond.get())->value &&
          !stmtHasTopLevelBreak(w->body.get())) {
        return true;
      }
      return false;
    }
    case StmtKind::For: {
      auto* f = static_cast<const ForStmt*>(s);
      bool infCond = (!f->cond) ||
                     (f->cond->kind == ExprKind::BoolLit &&
                      static_cast<const BoolLitExpr*>(f->cond.get())->value);
      return infCond && !stmtHasTopLevelBreak(f->body.get());
    }
    case StmtKind::DoWhile: {
      auto* dw = static_cast<const DoWhileStmt*>(s);
      if (alwaysReturns(dw->body.get(), false)) return true;
      if (dw->cond && dw->cond->kind == ExprKind::BoolLit &&
          static_cast<const BoolLitExpr*>(dw->cond.get())->value &&
          !stmtHasTopLevelBreak(dw->body.get())) {
        return true;
      }
      return false;
    }
    case StmtKind::Try: {
      auto* t = static_cast<const TryStmt*>(s);
      if (!alwaysReturns(t->body.get(), includeLoopJumps)) return false;
      if (t->hasCatch) return t->catchBody && alwaysReturns(t->catchBody.get(), includeLoopJumps);
      return true;
    }
    case StmtKind::Lock:
      return alwaysReturns(static_cast<const LockStmt*>(s)->body.get(), includeLoopJumps);
    case StmtKind::Scratch:
      return alwaysReturns(static_cast<const ScratchBlockStmt*>(s)->block.get(), includeLoopJumps);
    case StmtKind::ExprStmt: {
      auto* e = static_cast<const ExprStmt*>(s)->expr.get();
      if (!e) return false;
      if (e->kind == ExprKind::Call) {
        auto* c = static_cast<const CallExpr*>(e);
        if (c->resolved && c->resolved->isNoReturn) return true;
      }
      if (e->kind == ExprKind::Match) {
        auto* m = static_cast<const MatchExpr*>(e);
        if (m->arms.empty()) return false;
        for (const auto& arm : m->arms) {
          if (arm.yield) return false;
          if (!stmtListAlwaysReturns(arm.body, includeLoopJumps)) return false;
        }
        return true;
      }
      return false;
    }
    default:
      return false;
  }
}

bool Semantic::isStructType(const Type& t) const {
  if (t.kind == Type::Kind::Class) {
    auto it = classes_.find(t.name);
    return it != classes_.end() && it->second.decl && it->second.decl->isStruct;
  }
  return false;
}

bool Semantic::isContiguousStruct(const Type& t) const {
  if (t.kind != Type::Kind::Class) return false;
  auto it = classes_.find(t.name);
  if (it == classes_.end()) {
    auto sit = simpleClasses_.find(t.name);
    if (sit != simpleClasses_.end() && sit->second.size() == 1)
      it = classes_.find(sit->second[0]);
  }
  if (it == classes_.end()) return false;
  const ClassInfo& ci = it->second;
  if (!ci.decl || !ci.decl->isStruct || ci.decl->isInterface || ci.decl->isUnion)
    return false;
  if (ci.size <= 0) return false;
  std::string cur = it->first;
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
        return !isRichEnum(leaf.name);
      default:
        return false;
    }
  };
  while (!cur.empty() && depth++ < 16) {
    auto cit = classes_.find(cur);
    if (cit == classes_.end()) return false;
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

int Semantic::contiguousStructSize(const Type& t) const {
  if (!isContiguousStruct(t)) return 0;
  auto it = classes_.find(t.name);
  if (it == classes_.end()) {
    auto sit = simpleClasses_.find(t.name);
    if (sit != simpleClasses_.end() && sit->second.size() == 1)
      it = classes_.find(sit->second[0]);
  }
  return (it != classes_.end() && it->second.size > 0) ? it->second.size : 0;
}

int Semantic::listElemSizeOf(const Type& elem) const {
  int sz = contiguousStructSize(elem);
  if (sz > 0) return sz;
  return listElemSize(elem);
}

bool Semantic::listScanOf(const Type& elem) const {
  if (isContiguousStruct(elem)) return false;
  return listScan(elem);
}

int Semantic::spanElemStrideOf(const Type& elem) const {
  int sz = contiguousStructSize(elem);
  if (sz > 0) return sz;
  return spanElementStride(elem);
}

bool Semantic::isAssignable(const Type& target, const Type& value) const {
  if (target.kind == Type::Kind::Void && value.kind == Type::Kind::Void)
    return true; // Result<void, E>: payload interno de Ok é void
  if (value.kind == Type::Kind::Void) {
    // null: aceito por Option<T> (T?), ptr cru ou ponteiros/referências
    if (target.isOption()) return true;
    if (target.kind == Type::Kind::Ptr && !target.elem) return true;
    return target.isPointer() || target.kind == Type::Kind::String ||
           target.kind == Type::Kind::List || target.kind == Type::Kind::Map ||
           target.kind == Type::Kind::Set ||
           target.kind == Type::Kind::Task || target.kind == Type::Kind::Channel;
  }
  if (target == value) return true;
  if (target.isAtomic || value.isAtomic) {
    Type t1 = target; t1.isAtomic = false;
    Type t2 = value; t2.isAtomic = false;
    return isAssignable(t1, t2);
  }
  // Option<T>: aceita Option<T> compatível, ou aceita o próprio T (Some(T))
  if (target.isOption()) {
    if (value.isOption())
      return target.elem && value.elem ? isAssignable(*target.elem, *value.elem) : true;
    if (target.elem && isAssignable(*target.elem, value)) return true;
  }
  // v2 EDGE-003 (BUG-V2-011): containers mutáveis (Span<T>, list<T>, map<K,V>) são
  // INVARIANTES em seus argumentos de tipo — impede corrupção de heap (list<Dog> ->
  // list<Animal>) e corrupção de stride físico (list<i64> -> list<i32>, 8B vs 4B).
  if (target.isSpan()) {
    if (value.isSpan() && target.elem && value.elem) {
      return *target.elem == *value.elem;
    }
    if (value.kind == Type::Kind::Array && target.elem && value.elem) {
      return *target.elem == *value.elem;
    }
    if (value.kind == Type::Kind::List && target.elem && value.elem) {
      if ((isStructType(*value.elem) && !isContiguousStruct(*value.elem)) ||
          listElemSizeOf(*value.elem) != spanElemStrideOf(*value.elem))
        return false;
      return *target.elem == *value.elem;
    }
    if (value.isTypedPtr() && target.elem && value.elem) {
      return *target.elem == *value.elem;
    }
    return false;
  }
  if (target.kind == Type::Kind::List && value.kind == Type::Kind::List) {
    if (!target.elem && !value.elem) return true;
    if (!target.elem || !value.elem) return false;
    return *target.elem == *value.elem;
  }
  if (target.kind == Type::Kind::Set && value.kind == Type::Kind::Set) {
    if (!target.elem && !value.elem) return true;
    if (!target.elem || !value.elem) return false;
    return *target.elem == *value.elem;
  }
  if (target.kind == Type::Kind::Map && value.kind == Type::Kind::Map) {
    if (!target.elem || !value.elem || !target.elem2 || !value.elem2) return false;
    return *target.elem == *value.elem && *target.elem2 == *value.elem2;
  }
  // M10 (v0.44): subsumption — derivada é atribuível à base (referência)
  if (target.kind == Type::Kind::Class && value.kind == Type::Kind::Class &&
      target.name != value.name) {
    auto tit = classes_.find(target.name);
    auto vit = classes_.find(value.name);
    if (tit != classes_.end() && vit != classes_.end() &&
        tit->second.decl->isInterface && vit->second.decl->isInterface &&
        tit->second.isInstance && vit->second.isInstance &&
        tit->second.templateFrom == vit->second.templateFrom) {
      auto tmplIt = classes_.find(tit->second.templateFrom);
      if (tmplIt != classes_.end() &&
          tit->second.typeArgs.size() == vit->second.typeArgs.size()) {
        bool allMatch = true;
        for (size_t k = 0; k < tit->second.typeArgs.size(); k++) {
          Variance v = k < tmplIt->second.decl->typeParams.size()
                           ? tmplIt->second.decl->typeParams[k].variance
                           : Variance::Invariant;
          if (v == Variance::Covariant) {
            if (!isAssignable(tit->second.typeArgs[k], vit->second.typeArgs[k])) {
              allMatch = false; break;
            }
          } else if (v == Variance::Contravariant) {
            if (!isAssignable(vit->second.typeArgs[k], tit->second.typeArgs[k])) {
              allMatch = false; break;
            }
          } else {
            if (!(tit->second.typeArgs[k] == vit->second.typeArgs[k])) {
              allMatch = false; break;
            }
          }
        }
        if (allMatch) return true;
      }
    }
    if (tit != classes_.end() && tit->second.decl->isInterface) {
      // A2 (interface como tipo): referência de classe (com vtable para
      // dispatch) que a implementa; struct não tem vptr — rejeitado aqui
      // (erro genérico de incompatibilidade no chamador).
      if (vit == classes_.end() || vit->second.decl->isStruct) return false;
      return implementsInterface(value.name, target.name);
    }
    return derivesFrom(value.name, target.name);
  }
  if (target.kind == Type::Kind::Tensor && value.kind == Type::Kind::Tensor) {
    if (target.tensorDims != value.tensorDims) return false;
    if (!target.elem || !value.elem) return false;
    return isAssignable(*target.elem, *value.elem);
  }
  if (target.kind == Type::Kind::Tensor && value.kind == Type::Kind::Array) {
    if (value.arraySize != target.tensorElementCount()) return false;
    return isAssignable(*target.elem, *value.elem);
  }
  // M10.1b: tupla atribuível quando mesmo arity e cada elemento compatível
  if (target.kind == Type::Kind::Tuple && value.kind == Type::Kind::Tuple) {
    if (target.tupleElems.size() != value.tupleElems.size()) return false;
    for (size_t i = 0; i < target.tupleElems.size(); i++)
      if (!isAssignable(target.tupleElems[i], value.tupleElems[i])) return false;
    return true;
  }
  // Option<T>/Result<T,E>: atribuível quando os tipos internos são compatíveis
  if (target.isOption() && value.isOption())
    return isAssignable(*target.elem, *value.elem);
  if (target.isResult() && value.isResult())
    return isAssignable(*target.elem, *value.elem) &&
           isAssignable(*target.elem2, *value.elem2);
  if (target.kind == Type::Kind::Task && value.kind == Type::Kind::Task) {
    if (!target.elem && !value.elem) return true;
    if (!target.elem || !value.elem) return false;
    return isAssignable(*target.elem, *value.elem);
  }
  if (target.kind == Type::Kind::Channel && value.kind == Type::Kind::Channel) {
    if (!target.elem && !value.elem) return true;
    if (!target.elem || !value.elem) return false;
    return isAssignable(*target.elem, *value.elem);
  }
  // v0.95 (lambdas): `func` com retorno covariante e parâmetros contravariantes
  if (target.kind == Type::Kind::Func && value.kind == Type::Kind::Func) {
    if (!target.elem && !value.elem) {
      // ambos void: compara params abaixo
    } else if (!target.elem || !value.elem) {
      return false;
    } else if (!isAssignable(*target.elem, *value.elem)) {
      return false;
    }
    if (target.genericArgs.size() != value.genericArgs.size()) return false;
    for (size_t i = 0; i < target.genericArgs.size(); i++)
      if (!isAssignable(value.genericArgs[i], target.genericArgs[i]))
        return false;
    return true;
  }
  // v2 EDGE-004 (BUG-V2-012): literais inteiros não-tipados (bits == 0):
  // - para `ptr`, aceita APENAS o literal constante 0 (NULL estilo C); qualquer
  //   outro endereço inteiro exige cast explícito `(ptr)addr`.
  // - para inteiros tipados, valida que o valor literal cabe na faixa exata do
  //   tipo alvo (`u8 b = 255` ok, `u8 b = 256` ou `u8 b = -1` erro!).
  // - `enum` NÃO está nesta lista (exige cast `(Dia)0` ou `Dia.FromInt(0)`).
  if (value.kind == Type::Kind::Int && value.bits == 0) {
    if (target.kind == Type::Kind::Ptr) {
      return value.hasConstIntVal && value.constIntVal == 0;
    }
    if (target.isVector()) return false;
    if (target.kind == Type::Kind::Float) return true;
    if (target.kind == Type::Kind::Int) {
      if (!value.hasConstIntVal || target.bits <= 0 || target.bits >= 64) return true;
      long long lo = -(1LL << (target.bits - 1));
      long long hi = (target.bits < 8 || target.policy == OverflowPolicy::Saturate ||
                      target.policy == OverflowPolicy::Wrap)
                         ? ((1LL << target.bits) - 1)
                         : ((1LL << (target.bits - 1)) - 1);
      return value.constIntVal >= lo && value.constIntVal <= hi;
    }
    if (target.kind == Type::Kind::UInt) {
      if (!value.hasConstIntVal) return true;
      if (value.constIntVal < 0) return false;
      if (target.bits <= 0 || target.bits >= 64) return true;
      unsigned long long hi = (1ULL << target.bits) - 1;
      return (unsigned long long)value.constIntVal <= hi;
    }
    return false;
  }
  // numérico �?? numérico (M1: ampliações permitidas, casting explícito para estreitar)
  if (target.isNumeric() && value.isNumeric()) {
    if (target.isVector() || value.isVector()) {
      if (target.vectorLanes != value.vectorLanes) return false;
      if (target.kind != value.kind || target.bits != value.bits) return false;
      return true;
    }
    if (target.isInteger() && value.isInteger()) {
      if (target.kind == value.kind) return target.bits >= value.bits;
      // u8 -> i16/i32/i64, u16 -> i32/i64, u32 -> i64 são ampliações sem perda
      if (target.kind == Type::Kind::Int && value.kind == Type::Kind::UInt) {
        return target.bits > value.bits;
      }
      // signed -> unsigned ou narrowing sem cast explícito: rejeitado!
      return false;
    }
    if (target.kind == Type::Kind::Float && value.kind != Type::Kind::Float) return true;
    if (target.kind == Type::Kind::Float && value.kind == Type::Kind::Float) {
      return target.bits >= value.bits;
    }
    if (value.kind == Type::Kind::Float) return false;
    return true;
  }
  if (target.kind == Type::Kind::Bool && value.kind == Type::Kind::Bool) return true;
  // coerção bool -> int permitida para chamadas e flags inteiras
  if (target.isInteger() && value.kind == Type::Kind::Bool) return true;
  if (target.kind == Type::Kind::Char && value.kind == Type::Kind::Char) return target.bits >= value.bits;
  // FFI v2 & Zero-Cost Safety:
  // - Handles fantasma só aceitam o mesmo handle (ou null)
  if (target.kind == Type::Kind::Handle) {
    if (value.kind == Type::Kind::Handle) return target.name == value.name;
    return false;
  }
  // - Se o valor for Handle, nunca pode ser atribuído a Ptr, int, etc.
  if (value.kind == Type::Kind::Handle) return false;

  // - Ponteiros:
  if (target.kind == Type::Kind::Ptr) {
    // Literal constante 0 já tratado acima; aqui só ptr compatível ou string -> ptr cru
    if (value.kind == Type::Kind::Ptr) {
      if (!target.elem) return true; // ptr cru aceita qualquer ptr
      if (!value.elem) return false; // ptr cru não pode ir para ptr<T> sem cast
      return isAssignable(*target.elem, *value.elem);
    }
    // ptr cru aceita string (const char* para interop C)
    if (!target.elem && value.kind == Type::Kind::String) return true;
    return false;
  }
  // Inteiro 64-bit aceita ptr cru (para guardar endereço / impressão)
  if (!value.elem && (target.kind == Type::Kind::Int || target.kind == Type::Kind::UInt) &&
      target.bits >= 64 && value.kind == Type::Kind::Ptr) return true;
  return false;
}

bool Semantic::isNumericBinary(const Type& a, const Type& b) {
  if (a.isVector() || b.isVector()) {
    if (a.isVector() && b.isVector()) {
      return a.vectorLanes == b.vectorLanes && a.isNumeric() && b.isNumeric();
    }
    // Broadcasting: um vetor e um escalar numérico
    if (a.isVector() && b.isNumeric() && !b.isVector()) return true;
    if (b.isVector() && a.isNumeric() && !a.isVector()) return true;
    return false;
  }
  return a.isNumeric() && b.isNumeric();
}

Type Semantic::commonNumeric(const Type& a, const Type& b) {
  if (a.isVector() || b.isVector()) {
    if (a.isVector() && b.isVector()) {
      Type baseA = a; baseA.vectorLanes = 1;
      Type baseB = b; baseB.vectorLanes = 1;
      Type baseRes = commonNumeric(baseA, baseB);
      baseRes.vectorLanes = a.vectorLanes;
      baseRes.mathPolicy = (a.mathPolicy != MathPolicy::Default) ? a.mathPolicy : b.mathPolicy;
      baseRes.policy = (a.policy != OverflowPolicy::Default) ? a.policy : b.policy;
      return baseRes;
    }
    if (a.isVector()) {
      Type baseA = a; baseA.vectorLanes = 1;
      Type baseRes = commonNumeric(baseA, b);
      baseRes.vectorLanes = a.vectorLanes;
      baseRes.mathPolicy = a.mathPolicy;
      baseRes.policy = a.policy;
      return baseRes;
    }
    Type baseB = b; baseB.vectorLanes = 1;
    Type baseRes = commonNumeric(a, baseB);
    baseRes.vectorLanes = b.vectorLanes;
    baseRes.mathPolicy = b.mathPolicy;
    baseRes.policy = b.policy;
    return baseRes;
  }
  // regra simples: o mais "forte" vence (float > int, bits maiores vencem)
  auto rank = [](const Type& t) {
    if (t.kind == Type::Kind::Float) return 100000 + t.bits;
    if (t.kind == Type::Kind::Int || t.kind == Type::Kind::UInt) return t.bits;
    return 0;
  };
  Type r = rank(a) >= rank(b) ? a : b;
  if (r.kind == Type::Kind::Int || r.kind == Type::Kind::UInt || r.kind == Type::Kind::Float) {
    // overflow policy vem do operando esquerdo; 'promote' amplia para 64 bits
    if (r.isInteger() && a.policy != OverflowPolicy::Default) {
      r.policy = a.policy;
      if (r.policy == OverflowPolicy::Promote) r.bits = 64;
    }
    return r;
  }
  return Type::makeInt(64);
}

// ---------------------------------------------------------------------------
// Genéricos: monomorfização (implementação das instâncias)
// ---------------------------------------------------------------------------
std::string Semantic::typeKey(const Type& t) const {
  if (t.isVector()) {
    std::string b = (t.kind == Type::Kind::Float ? "f" : (t.kind == Type::Kind::UInt ? "u" : "i")) + std::to_string(t.bits);
    return "v" + std::to_string(t.vectorLanes) + "x" + b;
  }
  switch (t.kind) {
    case Type::Kind::Int: return "i" + std::to_string(t.bits);
    case Type::Kind::UInt: return "u" + std::to_string(t.bits);
    case Type::Kind::Float: return "f" + std::to_string(t.bits);
    case Type::Kind::Bool: return "b" + (t.bits != 8 ? std::to_string(t.bits) : "");
    case Type::Kind::Char: return "c" + (t.bits != 8 ? std::to_string(t.bits) : "");
    case Type::Kind::String: return "s" + (t.bits > 0 ? std::to_string(t.bits) : "");
    case Type::Kind::Void: return "v";
    case Type::Kind::Class:
      return "C" + t.name + (t.genericArgs.empty() ? "" : "(" + argsKey(t.genericArgs) + ")");
    case Type::Kind::Enum: return "E:" + t.name;
    case Type::Kind::Tensor: {
      std::string s = "tensor<" + (t.elem ? typeKey(*t.elem) : "?") + ",[";
      for (size_t i = 0; i < t.tensorDims.size(); i++) {
        if (i > 0) s += ",";
        s += std::to_string(t.tensorDims[i]);
      }
      s += "]>";
      return s;
    }
    case Type::Kind::Array: return "[" + typeKey(*t.elem) + "x" + std::to_string(t.arraySize) + "]";
    case Type::Kind::List: return "l(" + typeKey(*t.elem) + ")";
    case Type::Kind::Set: return "s(" + (t.elem ? typeKey(*t.elem) : "?") + ")";
    case Type::Kind::Map: return "m(" + (t.elem ? typeKey(*t.elem) : "?") + "," + (t.elem2 ? typeKey(*t.elem2) : "?") + ")";
    case Type::Kind::Option: return "o(" + typeKey(*t.elem) + ")";
    case Type::Kind::Task: return "k(" + (t.elem ? typeKey(*t.elem) : std::string("v")) + ")";
    case Type::Kind::Channel: return "ch(" + (t.elem ? typeKey(*t.elem) : std::string("v")) + ")";
    case Type::Kind::Mutex: return "mutex";
    case Type::Kind::Semaphore: return "semaphore";
    case Type::Kind::Event: return "event";
    case Type::Kind::Barrier: return "barrier";
    case Type::Kind::Result: return "r(" + typeKey(*t.elem) + "," + typeKey(*t.elem2) + ")";
    case Type::Kind::Func: {
      // v0.95 (lambdas): `func<R, P...>` → "f(ret,params...)"
      std::string s = "f(" + (t.elem ? typeKey(*t.elem) : std::string("v")) + ")";
      if (!t.genericArgs.empty()) s += "(" + argsKey(t.genericArgs) + ")";
      return s;
    }
    case Type::Kind::TypeVar: return "T:" + t.name;
    case Type::Kind::LitValue: return "lit" + std::to_string(t.arraySize); // M10
    case Type::Kind::Module: return "M:" + t.name;
    case Type::Kind::Ptr: return "ptr" + (t.elem ? "<" + typeKey(*t.elem) + ">" : "");
    case Type::Kind::Handle: return "H:" + t.name;
    case Type::Kind::Unknown: return "?";
  }
  return "?";
}

std::string Semantic::typeName(const Type& t) const {
  if (t.isVector()) {
    std::string base;
    if (t.kind == Type::Kind::Float) base = "float";
    else if (t.kind == Type::Kind::UInt) base = "u" + std::to_string(t.bits);
    else base = "int";
    std::string s = base + "<" + std::to_string(t.bits) + ", " + std::to_string(t.vectorLanes);
    if (t.mathPolicy == MathPolicy::Fast) s += ", fast";
    else if (t.mathPolicy == MathPolicy::Strict) s += ", strict";
    if (t.policy != OverflowPolicy::Default) s += ", " + std::string(overflowPolicyName(t.policy));
    s += ">";
    return s;
  }
  switch (t.kind) {
    case Type::Kind::Void: return "void";
    case Type::Kind::Int:
      if (t.bits == 0) {
        return t.hasConstIntVal ? ("literal inteiro " + std::to_string(t.constIntVal))
                                : "literal inteiro";
      }
      return t.bits == 32 ? "int" : "int<" + std::to_string(t.bits) + ">";
    case Type::Kind::UInt: return t.bits == 32 ? "uint" : "uint<" + std::to_string(t.bits) + ">";
    case Type::Kind::Float:
      if (t.bits == 0) return "literal float";
      return t.bits == 64 ? "double" : "float";
    case Type::Kind::Bool: return "bool";
    case Type::Kind::Char: return "char";
    case Type::Kind::String: return "string";
    case Type::Kind::Ptr: return t.elem ? "ptr<" + typeName(*t.elem) + ">" : "ptr";
    case Type::Kind::Handle: return t.name;
    case Type::Kind::Class: return t.name;
    case Type::Kind::Enum: return t.name;
    case Type::Kind::Array: return (t.elem ? typeName(*t.elem) : "?") + "[" + std::to_string(t.arraySize) + "]";
    case Type::Kind::List: return "list<" + (t.elem ? typeName(*t.elem) : "?") + ">";
    case Type::Kind::Set: return "set<" + (t.elem ? typeName(*t.elem) : "?") + ">";
    case Type::Kind::Map: return "map<" + (t.elem ? typeName(*t.elem) : "?") + ", " + (t.elem2 ? typeName(*t.elem2) : "?") + ">";
    case Type::Kind::Span: return "span<" + (t.elem ? typeName(*t.elem) : "?") + ">";
    case Type::Kind::Option: return (t.elem ? typeName(*t.elem) : "?") + "?";
    case Type::Kind::Task: return "task<" + (t.elem ? typeName(*t.elem) : "void") + ">";
    case Type::Kind::Channel: return "channel<" + (t.elem ? typeName(*t.elem) : "void") + ">";
    case Type::Kind::Result: return "Result<" + (t.elem ? typeName(*t.elem) : "void") + ", " + (t.elem2 ? typeName(*t.elem2) : "void") + ">";
    case Type::Kind::Func: return lambdaTypeName(t);
    default: return "?";
  }
}

std::string Semantic::argsKey(const std::vector<Type>& args) const {
  std::string s;
  for (size_t i = 0; i < args.size(); i++) {
    if (i) s += ",";
    s += typeKey(args[i]);
  }
  return s;
}

std::string Semantic::mangleClassName(const std::string& canon,
                                      const std::vector<Type>& args) const {
  std::string m = canon;
  for (auto& a : args) m += "[" + typeKey(a) + "]";
  return labelSafe(m);
}

// cria (ou reutiliza) a instância 'templateCanon[args]' da classe genérica
ClassInfo& Semantic::instantiateClassInfo(const std::string& templateCanon,
                                          const std::vector<Type>& args, int line) {
std::string mg = mangleClassName(templateCanon, args);
  auto it = classes_.find(mg);
  if (it != classes_.end()) return it->second;
  auto& t = classes_[templateCanon];
  if (!t.isTemplate)
    error(line, "'" + t.decl->name + "' não é classe genérica");
  if (args.size() != t.typeParamNames.size())
    error(line, "'" + t.decl->name + "' espera " + std::to_string(t.typeParamNames.size()) +
                    " argumento(s) de tipo, veio " + std::to_string(args.size()));
  for (size_t i = 0; i < t.decl->typeParams.size() && i < args.size(); i++) {
    auto& tp = t.decl->typeParams[i];
    for (auto& c : tp.constraints) {
      if (!satisfiesConstraint(args[i], c))
        error(line, "constraint '" + c + "' violada pelo argumento de tipo '" +
                        tp.name + "='" + typeKey(args[i]) + "'");
    }
  }
  ClassInfo ci;
  ci.decl = t.decl;
  ci.isInstance = true;
  ci.templateFrom = templateCanon;
  ci.typeParamNames = t.typeParamNames;
  ci.typeArgs = args;
  ci.base = t.base;
  // M10 (v0.45): instância tem vptr/base prefixo como classe comum
  ci.hasVptr = !ci.decl->isStruct;
  Subst subst;
  for (size_t i = 0; i < args.size(); i++) subst[t.typeParamNames[i]] = args[i];
  int offset = ci.hasVptr ? 8 : 0;
  for (auto& [fname, ft] : t.fields) {
    if (!subst.empty()) {
      Type st = substType(ft.first, subst);
      ci.fields[fname] = {st, offset};
      offset += typeSize(st);
    } else {
      ci.fields[fname] = {ft.first, offset};
      offset += typeSize(ft.first);
    }
    ci.fieldAtomic[fname] = t.fieldAtomic.count(fname) ? t.fieldAtomic[fname] : false;
    ci.fieldMemoryOrder[fname] = t.fieldMemoryOrder.count(fname) ? t.fieldMemoryOrder[fname] : MemoryOrder::SeqCst;
    ci.fieldAccess[fname] = t.fieldAccess.count(fname) ? t.fieldAccess[fname]
                                                       : Access::Public;
  }
  ci.interfaceTypeArgs.clear();
  auto& parentIfArgs = t.interfaceTypeArgs.empty() ? t.decl->interfaceTypeArgs : t.interfaceTypeArgs;
  for (auto& va : parentIfArgs) {
    std::vector<Type> sub;
    for (auto& a : va) sub.push_back(substType(a, subst));
    ci.interfaceTypeArgs.push_back(std::move(sub));
  }
  ci.size = offset == 0 ? 8 : offset;
  ci.layoutDone = true;
  ci.derives = t.derives;
  classes_[mg] = std::move(ci);
  auto& inst = classes_[mg];
  std::vector<std::pair<std::string, Type>> cb;
  for (size_t i = 0; i < inst.typeParamNames.size(); i++)
    cb.push_back({inst.typeParamNames[i], inst.typeArgs[i]});
  for (auto* tm : t.methods) {
    if (tm->typeParams.empty()) {
      auto* im = methodInstance(tm, mg, cb, {}, line);
      inst.methods.push_back(im);
    }
  }
  if (!inst.derives.empty()) synthDerivedHelpers(inst, true);
  return inst;
}

// ---------------------------------------------------------------------------
// v0.25.0: derive de traços em struct/class (Equatable/Comparable/Hashable/
// Cloneable/Reflectable) — sintetiza funções livres equ_/cmp_/hash_/clone_<canon>
// e, para classes não-genéricas, também os métodos Equals/CompareTo/Hash/Clone.
// Reflectable é exclusivo de class e sintetiza os 7 overrides de reflexão de
// variáveis (ver o bloco mais abaixo). As instâncias de genéricos
// (toInstances=true) ganham apenas os helpers livres (operadores ==, !=, <,
// <=, >, >= funcionam; métodos ficam para o M2+).
// ---------------------------------------------------------------------------
void Semantic::synthDerivedHelpers(ClassInfo& ci, bool toInstances) {
  const std::string canon = ci.isInstance ? mangleClassName(ci.decl->name, ci.typeArgs)
                                          : ci.decl->name;
  // chave canônica REAL em classes_ ("mod.Classe"): os métodos sintetizados
  // precisam dela em ownerClass para que `this.campo` resolva o layout (o
  // `canon` acima é o nome simples usado nos helpers livres equ_/cmp_/...).
  std::string ownerCanon = canon;
  for (auto& [k, c] : classes_)
    if (&c == &ci) { ownerCanon = k; break; }
  const int line = ci.decl->line;
  bool hasEqu = false, hasCmp = false, hasHash = false, hasClone = false;
  bool hasReflectable = false;
  for (auto& tr : ci.derives) {
    if (tr == "Equatable") hasEqu = true;
    else if (tr == "Comparable") hasCmp = true;
    else if (tr == "Hashable") hasHash = true;
    else if (tr == "Cloneable") hasClone = true;
    // M11.3: marcador puro — não sintetiza nada, só habilita a capacidade
    // `sendable` (isSendableType/canais/constraints)
    else if (tr == "Sendable") {}
    // v1.1: reflexão de variáveis (o contrato do tipo base `Script` do
    // engine): sintetiza os 7 overrides VarNames/VarKinds/VarGet/VarSet/
    // VarGetB/VarSetB/VarClassName. Só class — struct não tem métodos.
    else if (tr == "Reflectable") hasReflectable = true;
    else error(line, "traço '" + tr + "' não existe para struct/class "
                     "(disponíveis: Equatable, Comparable, Hashable, Cloneable, "
                     "Sendable, Reflectable)");
  }
  if (hasReflectable && ci.decl->isStruct && !toInstances) {
    error(line, "derive Reflectable só é válido em class (struct não tem "
                "métodos de reflexão)");
    hasReflectable = false; // não sintetiza em cima de um erro
  }

  // builders de AST para os corpos sintetizados
  auto evec1 = [](std::unique_ptr<Expr> a) {
    std::vector<std::unique_ptr<Expr>> v; v.push_back(std::move(a)); return v; };
  auto evec2 = [](std::unique_ptr<Expr> a, std::unique_ptr<Expr> b) {
    std::vector<std::unique_ptr<Expr>> v; v.push_back(std::move(a)); v.push_back(std::move(b)); return v; };
  auto svec1 = [](std::unique_ptr<Stmt> a) {
    std::vector<std::unique_ptr<Stmt>> v; v.push_back(std::move(a)); return v; };

  auto ident = [](std::string n) {
    auto e = std::make_unique<IdentExpr>(); e->name = std::move(n); return e; };
  auto this_ = []() { return std::make_unique<ThisExpr>(); };
  auto memb = [](std::unique_ptr<Expr> o, std::string m) {
    auto e = std::make_unique<MemberExpr>(); e->object = std::move(o);
    e->member = std::move(m); return e; };
  auto call = [](std::unique_ptr<Expr> c, std::vector<std::unique_ptr<Expr>> a) {
    auto e = std::make_unique<CallExpr>(); e->callee = std::move(c);
    e->args = std::move(a); return e; };
  auto callName = [&](const std::string& name, std::vector<std::unique_ptr<Expr>> a) {
    return call(ident(name), std::move(a)); };
  auto ilit = [](long long v) {
    auto e = std::make_unique<IntLitExpr>(); e->value = v; return e; };
  auto flit = [](double v) {
    auto e = std::make_unique<FloatLitExpr>(); e->value = v; return e; };
  auto strlit = [](std::string s) {
    auto e = std::make_unique<StringLitExpr>(); e->value = std::move(s); return e; };
  auto blit = [](bool v) {
    auto e = std::make_unique<BoolLitExpr>(); e->value = v; return e; };
  auto bin = [](BinOp op, std::unique_ptr<Expr> l, std::unique_ptr<Expr> r) {
    auto e = std::make_unique<BinaryExpr>(); e->op = op; e->lhs = std::move(l);
    e->rhs = std::move(r); return e; };
  auto unot = [](std::unique_ptr<Expr> o) {
    auto e = std::make_unique<UnaryExpr>(); e->op = UnOp::Not;
    e->operand = std::move(o); return e; };
  auto castI64 = [](std::unique_ptr<Expr> o) {
    auto e = std::make_unique<CastExpr>(); e->target = Type::makeInt(64);
    e->operand = std::move(o); return e; };
  auto castTo = [](Type t, std::unique_ptr<Expr> o) {
    auto e = std::make_unique<CastExpr>(); e->target = std::move(t);
    e->operand = std::move(o); return e; };
  auto ret = [](std::unique_ptr<Expr> v) {
    auto s = std::make_unique<ReturnStmt>(); s->value = std::move(v); return s; };
  auto exst = [](std::unique_ptr<Expr> e) {
    auto s = std::make_unique<ExprStmt>(); s->expr = std::move(e); return s; };
  auto ifs = [](std::unique_ptr<Expr> c, std::vector<std::unique_ptr<Stmt>> then) {
    auto s = std::make_unique<IfStmt>(); s->cond = std::move(c);
    auto blk = std::make_unique<BlockStmt>();
    for (auto& x : then) blk->stmts.push_back(std::move(x));
    s->thenBranch = std::move(blk);
    return s; };
  auto block = [](std::vector<std::unique_ptr<Stmt>> ss) {
    auto b = std::make_unique<BlockStmt>();
    for (auto& s : ss) b->stmts.push_back(std::move(s));
    return b; };
  auto mkParam = [canon, line](std::string n) {
    auto p = std::make_unique<Param>(); p->name = std::move(n);
    p->line = line; p->type = Type::makeClass(canon); return p; };
  auto mkParamT = [line](std::string n, Type t) {
    auto p = std::make_unique<Param>(); p->name = std::move(n);
    p->line = line; p->type = std::move(t); return p; };
  auto mkFn = [&](std::string name, Type rt) {
    auto fn = std::make_unique<FunctionDecl>();
    fn->name = std::move(name);
    fn->returnType = std::move(rt);
    fn->hasReturnType = true;
    fn->isSynthetic = true; // v0.46: helper de derive acessa membros privados
    fn->moduleName = ci.decl->moduleName;
    fn->filePath = ci.decl->filePath;
    fn->line = line;
    return fn; };
  auto reg = [&](std::unique_ptr<FunctionDecl> fn) {
    FunctionInfo fi; fi.decl = fn.get(); fi.moduleName = ci.decl->moduleName;
    functions_.push_back(fi);
    if (toInstances) instancesPending_.push_back(fn.get());
    return fn.release(); };
  auto regMethod = [&](std::unique_ptr<FunctionDecl> fn) {
    fn->isMethod = true;
    fn->isStatic = false;
    fn->ownerClass = ownerCanon;
    FunctionInfo fi; fi.decl = fn.get(); fi.moduleName = ci.decl->moduleName;
    functions_.push_back(fi);
    return fn.release(); };

  if (!toInstances) {
    for (auto* m : ci.methods) {
      bool clash = m->name == "Equals" || m->name == "CompareTo" ||
                   m->name == "Hash" || m->name == "Clone";
      if (hasReflectable && (m->name == "VarNames" || m->name == "VarKinds" ||
                             m->name == "VarGet" || m->name == "VarSet" ||
                             m->name == "VarGetB" || m->name == "VarSetB" ||
                             m->name == "VarGetI" || m->name == "VarSetI" ||
                             m->name == "VarGetS" || m->name == "VarSetS" ||
                             m->name == "VarGetV" || m->name == "VarSetV" ||
                             m->name == "VarGetC" || m->name == "VarSetC" ||
                             m->name == "VarGetE" || m->name == "VarSetE" ||
                             m->name == "VarGetA" || m->name == "VarSetA" ||
                             m->name == "VarEnumNames" ||
                             m->name == "VarClassName"))
        clash = true;
      if (clash)
        error(m->line, "'" + ci.decl->name + "' já declara o método '" + m->name +
                       "', que conflita com os traços do derive");
    }
  }

  auto checkFieldKinds = [&](const char* trait, Type ft, int fline,
                             bool allowHeapRef, bool allowString) {
    if (ft.kind == Type::Kind::List || ft.kind == Type::Kind::Array)
      error(fline, "derive " + std::string(trait) + " não suporta campo do tipo list/array");
    if (ft.kind == Type::Kind::Class) {
      auto ic = classes_.find(ft.name);
      if (ic == classes_.end()) return;
      if (!ic->second.decl->isStruct) {
        if (!allowHeapRef)
          error(fline, "derive " + std::string(trait) + " não suporta campo de "
                       "classe (referência) '" + ft.name + "' — use struct ou "
                       "remova o campo");
      } else if (ic->second.equFn == nullptr && trait[0] != 'c' /* clone */) {
        // struct por valor: exige o mesmo traço (os helpers encadeiam)
        if (trait[0] == 'E' && !derived(ft.name, "Equatable"))
          error(fline, "campo '" + ft.name + "' é struct sem derive Equatable "
                       "(derive Equatable na struct também)");
        if (trait[0] == 'C' && !(derived(ft.name, "Comparable") || ft.name == canon))
          error(fline, "campo '" + ft.name + "' é struct sem derive Comparable "
                       "(derive Comparable na struct também)");
      }
    }
  };

  // ---- Equatable: equ_<canon>(a, b) -> bool (campo a campo)
  if (hasEqu) {
    std::vector<std::unique_ptr<Stmt>> body;
    for (auto& f : ci.decl->fields) {
      auto fit = ci.fields.find(f->name);
      if (fit == ci.fields.end()) continue;
      Type ft = fit->second.first;
      checkFieldKinds("Equatable", ft, f->line, false, true);
      std::unique_ptr<Expr> neq;
      if (ft.kind == Type::Kind::Class &&
          classes_.count(ft.name) && classes_[ft.name].decl->isStruct)
        neq = unot(callName("equ_" + ft.name,
                            evec2(memb(ident("a"), f->name), memb(ident("b"), f->name))));
      else if (ft.kind == Type::Kind::String)
        neq = unot(callName("__hphl_str_eq",
                            evec2(memb(ident("a"), f->name), memb(ident("b"), f->name))));
      else
        neq = bin(BinOp::Ne, memb(ident("a"), f->name), memb(ident("b"), f->name));
      body.push_back(ifs(std::move(neq), svec1(ret(blit(false)))));
    }
    body.push_back(ret(blit(true)));
    auto fn = mkFn("equ_" + canon, Type::makeBool());
    fn->params.push_back(mkParam("a"));
    fn->params.push_back(mkParam("b"));
    fn->body = block(std::move(body));
    ci.equFn = reg(std::move(fn));
  }

  // ---- Comparable: cmp_<canon>(a, b) -> int<64> (-1/0/1)
  if (hasCmp) {
    std::vector<std::unique_ptr<Stmt>> body;
    int ki = 0;
    for (auto& f : ci.decl->fields) {
      auto fit = ci.fields.find(f->name);
      if (fit == ci.fields.end()) continue;
      Type ft = fit->second.first;
      checkFieldKinds("Comparable", ft, f->line, false, true);
      if (ft.kind == Type::Kind::Class &&
          classes_.count(ft.name) && classes_[ft.name].decl->isStruct) {
        std::string kn = "k" + std::to_string(ki++);
        auto vd = std::make_unique<VarDecl>();
        vd->name = kn; vd->type = Type::makeInt(64); vd->hasType = true;
        vd->init = callName("cmp_" + ft.name,
                            evec2(memb(ident("a"), f->name), memb(ident("b"), f->name)));
        auto svd = std::make_unique<StmtVarDecl>(); svd->decls.push_back(std::move(vd));
        body.push_back(std::move(svd));
        body.push_back(ifs(bin(BinOp::Lt, ident(kn), ilit(0)), svec1(ret(ilit(-1)))));
        body.push_back(ifs(bin(BinOp::Gt, ident(kn), ilit(0)), svec1(ret(ilit(1)))));
      } else if (ft.kind == Type::Kind::String) {
        std::string kn = "k" + std::to_string(ki++);
        auto vd = std::make_unique<VarDecl>();
        vd->name = kn; vd->type = Type::makeInt(64); vd->hasType = true;
        vd->init = callName("__hphl_str_cmp",
                            evec2(memb(ident("a"), f->name), memb(ident("b"), f->name)));
        auto svd = std::make_unique<StmtVarDecl>(); svd->decls.push_back(std::move(vd));
        body.push_back(std::move(svd));
        body.push_back(ifs(bin(BinOp::Lt, ident(kn), ilit(0)), svec1(ret(ilit(-1)))));
        body.push_back(ifs(bin(BinOp::Gt, ident(kn), ilit(0)), svec1(ret(ilit(1)))));
      } else {
        body.push_back(ifs(bin(BinOp::Lt, memb(ident("a"), f->name),
                               memb(ident("b"), f->name)), svec1(ret(ilit(-1)))));
        body.push_back(ifs(bin(BinOp::Gt, memb(ident("a"), f->name),
                               memb(ident("b"), f->name)), svec1(ret(ilit(1)))));
      }
    }
    body.push_back(ret(ilit(0)));
    auto fn = mkFn("cmp_" + canon, Type::makeInt(64));
    fn->params.push_back(mkParam("a"));
    fn->params.push_back(mkParam("b"));
    fn->body = block(std::move(body));
    ci.cmpFn = reg(std::move(fn));
  }

  // ---- Hashable: hash_<canon>(a) -> int<64> (FNV-1a sobre os campos por
  // valor; string/classes não contribuem no Milestone 2 — documentado)
  if (hasHash) {
    // 0x811c9dc5 equivalentes? — base FNV 64: FNV_offset_basis
    std::unique_ptr<Expr> acc;
    for (auto& f : ci.decl->fields) {
      auto fit = ci.fields.find(f->name);
      if (fit == ci.fields.end()) continue;
      Type ft = fit->second.first;
      checkFieldKinds("Hashable", ft, f->line, true, true);
      if (ft.kind == Type::Kind::Class || ft.kind == Type::Kind::String ||
          ft.kind == Type::Kind::Float)
        continue; // referências/strings/pontos flutuantes não contribuem (M2)
      std::unique_ptr<Expr> v = memb(ident("a"), f->name);
      if (ft.kind == Type::Kind::Enum)
        v = castI64(std::move(v));
      if (!acc)
        acc = std::move(v);
      else
        acc = bin(BinOp::BitXor, std::move(acc), std::move(v));
      acc = bin(BinOp::Mul, std::move(acc), ilit(1099511628211LL));
    }
    if (!acc) acc = ilit(0);
    auto fn = mkFn("hash_" + canon, Type::makeInt(64));
    fn->params.push_back(mkParam("a"));
    fn->body = block(svec1(ret(std::move(acc))));
    ci.hashFn = reg(std::move(fn));
  }

  // ---- Cloneable: clone_<canon>(a) -> <canon> (cópia rasa: referências e
  // strings compartilham; struct deixa de ser furada por cópia campo a campo)
  if (hasClone) {
    bool isStruct = ci.decl->isStruct && !ci.isInstance;
    // instâncias de struct genérica também são por valor
    if (ci.isInstance && !ci.decl->isStruct) isStruct = false;
    std::vector<std::unique_ptr<Stmt>> body;
    {
      auto vd = std::make_unique<VarDecl>();
      vd->name = "n";
      vd->hasType = true;
      vd->type = Type::makeClass(canon);
      if (isStruct) {
        vd->init = ident("a"); // struct: cópia por valor da origem
      } else {
        auto ne = std::make_unique<NewExpr>();
        ne->className = canon;
        vd->init = std::move(ne);
      }
      auto svd = std::make_unique<StmtVarDecl>(); svd->decls.push_back(std::move(vd));
      body.push_back(std::move(svd));
    }
    for (auto& f : ci.decl->fields) {
      auto fit = ci.fields.find(f->name);
      if (fit == ci.fields.end()) continue;
      auto as = std::make_unique<AssignExpr>();
      as->line = line; as->op = AssignOp::Plain;
      as->target = memb(ident("n"), f->name);
      as->value = memb(ident("a"), f->name);
      body.push_back(exst(std::move(as)));
    }
    body.push_back(ret(ident("n")));
    auto fn = mkFn("clone_" + canon, Type::makeClass(canon));
    fn->params.push_back(mkParam("a"));
    fn->body = block(std::move(body));
    ci.cloneFn = reg(std::move(fn));
  }

  // ---- Reflectable: reflexão de variáveis de script (contrato do tipo base
  // `Script` do engine). Só campos DECLARADOS na própria classe e PÚBLICOS;
  // kinds V1: 0 = double (64 bits), 1 = bool; outros tipos são omitidos.
  // Nomes/kinds são listas PARALELAS — o índice é o mesmo nos quatro
  // acessores. Só em classes não-genéricas: o método sintetizado é um
  // override de verdade, então cada campo vira um `if (i == idx)`.
  if (hasReflectable && !toInstances) {
    std::vector<const VarDecl*> refl;
    std::vector<int> reflKinds;
    for (auto& f : ci.decl->fields) {
      if (f->access != Access::Public) continue; // private = fora das listas
      auto fit = ci.fields.find(f->name);
      if (fit == ci.fields.end()) continue;
      Type ft = fit->second.first;
      auto isVec3 = [](const Type& t) {
        return t.kind == Type::Kind::Class && (t.name == "Vec3" || (t.name.size() >= 5 && t.name.rfind(".Vec3") == t.name.size() - 5));
      };
      auto isColor = [](const Type& t) {
        return t.kind == Type::Kind::Class && (t.name == "Color" || (t.name.size() >= 6 && t.name.rfind(".Color") == t.name.size() - 6));
      };
      auto isEntityRef = [](const Type& t) {
        return t.kind == Type::Kind::Class && (t.name == "EntityRef" || (t.name.size() >= 10 && t.name.rfind(".EntityRef") == t.name.size() - 10));
      };
      auto isAssetRef = [](const Type& t) {
        return t.kind == Type::Kind::Class && (t.name == "AssetRef" || (t.name.size() >= 9 && t.name.rfind(".AssetRef") == t.name.size() - 9));
      };
      if (ft.kind == Type::Kind::Float && ft.bits == 64) reflKinds.push_back(0);
      else if (ft.kind == Type::Kind::Bool) reflKinds.push_back(1);
      else if (ft.kind == Type::Kind::Int) reflKinds.push_back(2);
      else if (ft.kind == Type::Kind::String) reflKinds.push_back(3);
      else if (isVec3(ft)) reflKinds.push_back(4);
      else if (isColor(ft)) reflKinds.push_back(5);
      else if (isEntityRef(ft)) reflKinds.push_back(6);
      else if (isAssetRef(ft)) reflKinds.push_back(7);
      else if (ft.kind == Type::Kind::Enum && !isRichEnum(ft.name)) reflKinds.push_back(8);
      else continue; // tipo sem widget no inspector: omitido, não quebra
      refl.push_back(f.get());
    }

    auto listNew = [](Type elem) {
      auto vd = std::make_unique<VarDecl>();
      vd->name = "v";
      vd->hasType = true;
      vd->type = Type::makeList(elem);
      auto ne = std::make_unique<NewExpr>();
      ne->className = "list";
      ne->genericArgs.push_back(elem);
      ne->isList = true;
      ne->exprType = Type::makeList(elem);
      ne->resolved = true;
      vd->init = std::move(ne);
      auto svd = std::make_unique<StmtVarDecl>();
      svd->decls.push_back(std::move(vd));
      return svd; };

    // VarNames() -> list<string>
    {
      std::vector<std::unique_ptr<Stmt>> body;
      body.push_back(listNew(Type::makeString()));
      for (auto* f : refl)
        body.push_back(exst(call(memb(ident("v"), "Add"), evec1(strlit(f->name)))));
      body.push_back(ret(ident("v")));
      auto fn = mkFn("VarNames", Type::makeList(Type::makeString()));
      fn->body = block(std::move(body));
      ci.methods.push_back(regMethod(std::move(fn)));
    }

    // VarKinds() -> list<int> (0 = double, 1 = bool)
    {
      std::vector<std::unique_ptr<Stmt>> body;
      body.push_back(listNew(Type::makeInt(32)));
      for (int k : reflKinds)
        body.push_back(exst(call(memb(ident("v"), "Add"), evec1(ilit(k)))));
      body.push_back(ret(ident("v")));
      auto fn = mkFn("VarKinds", Type::makeList(Type::makeInt(32)));
      fn->body = block(std::move(body));
      ci.methods.push_back(regMethod(std::move(fn)));
    }

    // VarGet(int i) -> double / VarSet(int i, double v)
    {
      std::vector<std::unique_ptr<Stmt>> getBody;
      for (size_t idx = 0; idx < refl.size(); idx++)
        if (reflKinds[idx] == 0)
          getBody.push_back(ifs(bin(BinOp::Eq, ident("i"), ilit((long long)idx)),
                                svec1(ret(memb(this_(), refl[idx]->name)))));
      getBody.push_back(ret(flit(0.0)));
      auto get = mkFn("VarGet", Type::makeFloat(64));
      get->params.push_back(mkParamT("i", Type::makeInt(64)));
      get->body = block(std::move(getBody));
      ci.methods.push_back(regMethod(std::move(get)));

      std::vector<std::unique_ptr<Stmt>> setBody;
      for (size_t idx = 0; idx < refl.size(); idx++)
        if (reflKinds[idx] == 0) {
          auto as = std::make_unique<AssignExpr>();
          as->line = line; as->op = AssignOp::Plain;
          as->target = memb(this_(), refl[idx]->name);
          as->value = ident("v");
          setBody.push_back(ifs(bin(BinOp::Eq, ident("i"), ilit((long long)idx)),
                                svec1(exst(std::move(as)))));
        }
      auto set = mkFn("VarSet", Type::makeVoid());
      set->hasReturnType = false;
      set->params.push_back(mkParamT("i", Type::makeInt(64)));
      set->params.push_back(mkParamT("v", Type::makeFloat(64)));
      set->body = block(std::move(setBody));
      ci.methods.push_back(regMethod(std::move(set)));
    }

    // VarGetB(int i) -> bool / VarSetB(int i, bool v)
    {
      std::vector<std::unique_ptr<Stmt>> getBody;
      for (size_t idx = 0; idx < refl.size(); idx++)
        if (reflKinds[idx] == 1)
          getBody.push_back(ifs(bin(BinOp::Eq, ident("i"), ilit((long long)idx)),
                                svec1(ret(memb(this_(), refl[idx]->name)))));
      getBody.push_back(ret(blit(false)));
      auto get = mkFn("VarGetB", Type::makeBool());
      get->params.push_back(mkParamT("i", Type::makeInt(64)));
      get->body = block(std::move(getBody));
      ci.methods.push_back(regMethod(std::move(get)));

      std::vector<std::unique_ptr<Stmt>> setBody;
      for (size_t idx = 0; idx < refl.size(); idx++)
        if (reflKinds[idx] == 1) {
          auto as = std::make_unique<AssignExpr>();
          as->line = line; as->op = AssignOp::Plain;
          as->target = memb(this_(), refl[idx]->name);
          as->value = ident("v");
          setBody.push_back(ifs(bin(BinOp::Eq, ident("i"), ilit((long long)idx)),
                                svec1(exst(std::move(as)))));
        }
      auto set = mkFn("VarSetB", Type::makeVoid());
      set->hasReturnType = false;
      set->params.push_back(mkParamT("i", Type::makeInt(64)));
      set->params.push_back(mkParamT("v", Type::makeBool()));
      set->body = block(std::move(setBody));
      ci.methods.push_back(regMethod(std::move(set)));
    }

    // VarGetI(int i) -> int / VarSetI(int i, int v) (também cobre kind 8 = Enum)
    {
      std::vector<std::unique_ptr<Stmt>> getBody;
      for (size_t idx = 0; idx < refl.size(); idx++)
        if (reflKinds[idx] == 2 || reflKinds[idx] == 8)
          getBody.push_back(ifs(bin(BinOp::Eq, ident("i"), ilit((long long)idx)),
                                svec1(ret(castI64(memb(this_(), refl[idx]->name))))));
      getBody.push_back(ret(ilit(0)));
      auto get = mkFn("VarGetI", Type::makeInt(64));
      get->params.push_back(mkParamT("i", Type::makeInt(64)));
      get->body = block(std::move(getBody));
      ci.methods.push_back(regMethod(std::move(get)));

      std::vector<std::unique_ptr<Stmt>> setBody;
      for (size_t idx = 0; idx < refl.size(); idx++)
        if (reflKinds[idx] == 2 || reflKinds[idx] == 8) {
          auto fit = ci.fields.find(refl[idx]->name);
          Type ft = fit != ci.fields.end() ? fit->second.first : Type::makeInt(32);
          auto as = std::make_unique<AssignExpr>();
          as->line = line; as->op = AssignOp::Plain;
          as->target = memb(this_(), refl[idx]->name);
          as->value = castTo(ft, ident("v"));
          setBody.push_back(ifs(bin(BinOp::Eq, ident("i"), ilit((long long)idx)),
                                svec1(exst(std::move(as)))));
        }
      auto set = mkFn("VarSetI", Type::makeVoid());
      set->hasReturnType = false;
      set->params.push_back(mkParamT("i", Type::makeInt(64)));
      set->params.push_back(mkParamT("v", Type::makeInt(64)));
      set->body = block(std::move(setBody));
      ci.methods.push_back(regMethod(std::move(set)));
    }

    // VarGetS(int i) -> string / VarSetS(int i, string v) (cobre kind 3, e também kind 6 EntityRef.name / kind 7 AssetRef.path)
    {
      std::vector<std::unique_ptr<Stmt>> getBody;
      for (size_t idx = 0; idx < refl.size(); idx++) {
        if (reflKinds[idx] == 3)
          getBody.push_back(ifs(bin(BinOp::Eq, ident("i"), ilit((long long)idx)),
                                svec1(ret(memb(this_(), refl[idx]->name)))));
        else if (reflKinds[idx] == 6)
          getBody.push_back(ifs(bin(BinOp::Eq, ident("i"), ilit((long long)idx)),
                                svec1(ret(memb(memb(this_(), refl[idx]->name), "name")))));
        else if (reflKinds[idx] == 7)
          getBody.push_back(ifs(bin(BinOp::Eq, ident("i"), ilit((long long)idx)),
                                svec1(ret(memb(memb(this_(), refl[idx]->name), "path")))));
      }
      getBody.push_back(ret(strlit("")));
      auto get = mkFn("VarGetS", Type::makeString());
      get->params.push_back(mkParamT("i", Type::makeInt(64)));
      get->body = block(std::move(getBody));
      ci.methods.push_back(regMethod(std::move(get)));

      std::vector<std::unique_ptr<Stmt>> setBody;
      for (size_t idx = 0; idx < refl.size(); idx++) {
        if (reflKinds[idx] == 3) {
          auto as = std::make_unique<AssignExpr>();
          as->line = line; as->op = AssignOp::Plain;
          as->target = memb(this_(), refl[idx]->name);
          as->value = ident("v");
          setBody.push_back(ifs(bin(BinOp::Eq, ident("i"), ilit((long long)idx)),
                                svec1(exst(std::move(as)))));
        } else if (reflKinds[idx] == 6) {
          auto fit = ci.fields.find(refl[idx]->name);
          std::string erType = (fit != ci.fields.end()) ? fit->second.first.name : "EntityRef";
          auto ne = std::make_unique<NewExpr>();
          ne->className = erType;
          ne->args.push_back(ident("v"));
          auto as = std::make_unique<AssignExpr>();
          as->line = line; as->op = AssignOp::Plain;
          as->target = memb(this_(), refl[idx]->name);
          as->value = std::move(ne);
          setBody.push_back(ifs(bin(BinOp::Eq, ident("i"), ilit((long long)idx)),
                                svec1(exst(std::move(as)))));
        } else if (reflKinds[idx] == 7) {
          auto fit = ci.fields.find(refl[idx]->name);
          std::string arType = (fit != ci.fields.end()) ? fit->second.first.name : "AssetRef";
          auto ne = std::make_unique<NewExpr>();
          ne->className = arType;
          ne->args.push_back(ident("v"));
          auto as = std::make_unique<AssignExpr>();
          as->line = line; as->op = AssignOp::Plain;
          as->target = memb(this_(), refl[idx]->name);
          as->value = std::move(ne);
          setBody.push_back(ifs(bin(BinOp::Eq, ident("i"), ilit((long long)idx)),
                                svec1(exst(std::move(as)))));
        }
      }
      auto set = mkFn("VarSetS", Type::makeVoid());
      set->hasReturnType = false;
      set->params.push_back(mkParamT("i", Type::makeInt(64)));
      set->params.push_back(mkParamT("v", Type::makeString()));
      set->body = block(std::move(setBody));
      ci.methods.push_back(regMethod(std::move(set)));
    }

    // VarGetV(int i) -> Vec3 / VarSetV(int i, Vec3 v)
    {
      bool hasVec = !simpleClasses_["Vec3"].empty() || classes_.count("Vec3") || classes_.count("math3d.Vec3.Vec3");
      if (hasVec) {
        std::string vecType = simpleClasses_["Vec3"].empty() ? "Vec3" : simpleClasses_["Vec3"][0];
        std::vector<std::unique_ptr<Stmt>> getBody;
        for (size_t idx = 0; idx < refl.size(); idx++)
          if (reflKinds[idx] == 4) {
            auto fit = ci.fields.find(refl[idx]->name);
            if (fit != ci.fields.end()) vecType = fit->second.first.name;
            getBody.push_back(ifs(bin(BinOp::Eq, ident("i"), ilit((long long)idx)),
                                  svec1(ret(memb(this_(), refl[idx]->name)))));
          }
        auto defVec = std::make_unique<NewExpr>();
        defVec->className = vecType;
        defVec->args.push_back(flit(0.0));
        defVec->args.push_back(flit(0.0));
        defVec->args.push_back(flit(0.0));
        getBody.push_back(ret(std::move(defVec)));
        auto get = mkFn("VarGetV", Type::makeClass(vecType));
        get->params.push_back(mkParamT("i", Type::makeInt(64)));
        get->body = block(std::move(getBody));
        ci.methods.push_back(regMethod(std::move(get)));

        std::vector<std::unique_ptr<Stmt>> setBody;
        for (size_t idx = 0; idx < refl.size(); idx++)
          if (reflKinds[idx] == 4) {
            auto as = std::make_unique<AssignExpr>();
            as->line = line; as->op = AssignOp::Plain;
            as->target = memb(this_(), refl[idx]->name);
            as->value = ident("v");
            setBody.push_back(ifs(bin(BinOp::Eq, ident("i"), ilit((long long)idx)),
                                  svec1(exst(std::move(as)))));
          }
        auto set = mkFn("VarSetV", Type::makeVoid());
        set->hasReturnType = false;
        set->params.push_back(mkParamT("i", Type::makeInt(64)));
        set->params.push_back(mkParamT("v", Type::makeClass(vecType)));
        set->body = block(std::move(setBody));
        ci.methods.push_back(regMethod(std::move(set)));
      }
    }

    // VarGetC(int i) -> Color / VarSetC(int i, Color v) (kind 5)
    {
      bool hasColor = !simpleClasses_["Color"].empty() || classes_.count("Color") || classes_.count("engine.script.Script.Color") || classes_.count("math3d.Color.Color");
      if (hasColor) {
        std::string colType = simpleClasses_["Color"].empty() ? "Color" : simpleClasses_["Color"][0];
        std::vector<std::unique_ptr<Stmt>> getBody;
        for (size_t idx = 0; idx < refl.size(); idx++)
          if (reflKinds[idx] == 5) {
            auto fit = ci.fields.find(refl[idx]->name);
            if (fit != ci.fields.end()) colType = fit->second.first.name;
            getBody.push_back(ifs(bin(BinOp::Eq, ident("i"), ilit((long long)idx)),
                                  svec1(ret(memb(this_(), refl[idx]->name)))));
          }
        auto defCol = std::make_unique<NewExpr>();
        defCol->className = colType;
        defCol->args.push_back(flit(1.0));
        defCol->args.push_back(flit(1.0));
        defCol->args.push_back(flit(1.0));
        defCol->args.push_back(flit(1.0));
        getBody.push_back(ret(std::move(defCol)));
        auto get = mkFn("VarGetC", Type::makeClass(colType));
        get->params.push_back(mkParamT("i", Type::makeInt(64)));
        get->body = block(std::move(getBody));
        ci.methods.push_back(regMethod(std::move(get)));

        std::vector<std::unique_ptr<Stmt>> setBody;
        for (size_t idx = 0; idx < refl.size(); idx++)
          if (reflKinds[idx] == 5) {
            auto as = std::make_unique<AssignExpr>();
            as->line = line; as->op = AssignOp::Plain;
            as->target = memb(this_(), refl[idx]->name);
            as->value = ident("v");
            setBody.push_back(ifs(bin(BinOp::Eq, ident("i"), ilit((long long)idx)),
                                  svec1(exst(std::move(as)))));
          }
        auto set = mkFn("VarSetC", Type::makeVoid());
        set->hasReturnType = false;
        set->params.push_back(mkParamT("i", Type::makeInt(64)));
        set->params.push_back(mkParamT("v", Type::makeClass(colType)));
        set->body = block(std::move(setBody));
        ci.methods.push_back(regMethod(std::move(set)));
      }
    }

    // VarGetE(int i) -> EntityRef / VarSetE(int i, EntityRef v) (kind 6)
    {
      bool hasEr = !simpleClasses_["EntityRef"].empty() || classes_.count("EntityRef") || classes_.count("engine.script.Script.EntityRef");
      if (hasEr) {
        std::string erType = simpleClasses_["EntityRef"].empty() ? "EntityRef" : simpleClasses_["EntityRef"][0];
        std::vector<std::unique_ptr<Stmt>> getBody;
        for (size_t idx = 0; idx < refl.size(); idx++)
          if (reflKinds[idx] == 6) {
            auto fit = ci.fields.find(refl[idx]->name);
            if (fit != ci.fields.end()) erType = fit->second.first.name;
            getBody.push_back(ifs(bin(BinOp::Eq, ident("i"), ilit((long long)idx)),
                                  svec1(ret(memb(this_(), refl[idx]->name)))));
          }
        auto defEr = std::make_unique<NewExpr>();
        defEr->className = erType;
        defEr->args.push_back(strlit(""));
        getBody.push_back(ret(std::move(defEr)));
        auto get = mkFn("VarGetE", Type::makeClass(erType));
        get->params.push_back(mkParamT("i", Type::makeInt(64)));
        get->body = block(std::move(getBody));
        ci.methods.push_back(regMethod(std::move(get)));

        std::vector<std::unique_ptr<Stmt>> setBody;
        for (size_t idx = 0; idx < refl.size(); idx++)
          if (reflKinds[idx] == 6) {
            auto as = std::make_unique<AssignExpr>();
            as->line = line; as->op = AssignOp::Plain;
            as->target = memb(this_(), refl[idx]->name);
            as->value = ident("v");
            setBody.push_back(ifs(bin(BinOp::Eq, ident("i"), ilit((long long)idx)),
                                  svec1(exst(std::move(as)))));
          }
        auto set = mkFn("VarSetE", Type::makeVoid());
        set->hasReturnType = false;
        set->params.push_back(mkParamT("i", Type::makeInt(64)));
        set->params.push_back(mkParamT("v", Type::makeClass(erType)));
        set->body = block(std::move(setBody));
        ci.methods.push_back(regMethod(std::move(set)));
      }
    }

    // VarGetA(int i) -> AssetRef / VarSetA(int i, AssetRef v) (kind 7)
    {
      bool hasAr = !simpleClasses_["AssetRef"].empty() || classes_.count("AssetRef") || classes_.count("engine.script.Script.AssetRef");
      if (hasAr) {
        std::string arType = simpleClasses_["AssetRef"].empty() ? "AssetRef" : simpleClasses_["AssetRef"][0];
        std::vector<std::unique_ptr<Stmt>> getBody;
        for (size_t idx = 0; idx < refl.size(); idx++)
          if (reflKinds[idx] == 7) {
            auto fit = ci.fields.find(refl[idx]->name);
            if (fit != ci.fields.end()) arType = fit->second.first.name;
            getBody.push_back(ifs(bin(BinOp::Eq, ident("i"), ilit((long long)idx)),
                                  svec1(ret(memb(this_(), refl[idx]->name)))));
          }
        auto defAr = std::make_unique<NewExpr>();
        defAr->className = arType;
        defAr->args.push_back(strlit(""));
        getBody.push_back(ret(std::move(defAr)));
        auto get = mkFn("VarGetA", Type::makeClass(arType));
        get->params.push_back(mkParamT("i", Type::makeInt(64)));
        get->body = block(std::move(getBody));
        ci.methods.push_back(regMethod(std::move(get)));

        std::vector<std::unique_ptr<Stmt>> setBody;
        for (size_t idx = 0; idx < refl.size(); idx++)
          if (reflKinds[idx] == 7) {
            auto as = std::make_unique<AssignExpr>();
            as->line = line; as->op = AssignOp::Plain;
            as->target = memb(this_(), refl[idx]->name);
            as->value = ident("v");
            setBody.push_back(ifs(bin(BinOp::Eq, ident("i"), ilit((long long)idx)),
                                  svec1(exst(std::move(as)))));
          }
        auto set = mkFn("VarSetA", Type::makeVoid());
        set->hasReturnType = false;
        set->params.push_back(mkParamT("i", Type::makeInt(64)));
        set->params.push_back(mkParamT("v", Type::makeClass(arType)));
        set->body = block(std::move(setBody));
        ci.methods.push_back(regMethod(std::move(set)));
      }
    }

    // VarEnumNames(int i) -> list<string> (kind 8)
    {
      std::vector<std::unique_ptr<Stmt>> getBody;
      getBody.push_back(listNew(Type::makeString()));
      for (size_t idx = 0; idx < refl.size(); idx++) {
        if (reflKinds[idx] == 8) {
          auto fit = ci.fields.find(refl[idx]->name);
          if (fit != ci.fields.end()) {
            auto eit = enums_.find(fit->second.first.name);
            if (eit != enums_.end() && eit->second) {
              std::vector<std::unique_ptr<Stmt>> addStmts;
              for (const auto& entry : eit->second->entries) {
                addStmts.push_back(exst(call(memb(ident("v"), "Add"), evec1(strlit(entry.name)))));
              }
              addStmts.push_back(ret(ident("v")));
              getBody.push_back(ifs(bin(BinOp::Eq, ident("i"), ilit((long long)idx)), std::move(addStmts)));
            }
          }
        }
      }
      getBody.push_back(ret(ident("v")));
      auto fn = mkFn("VarEnumNames", Type::makeList(Type::makeString()));
      fn->params.push_back(mkParamT("i", Type::makeInt(64)));
      fn->body = block(std::move(getBody));
      ci.methods.push_back(regMethod(std::move(fn)));
    }

    // VarClassName() -> string (nome simples, como o header do drawer espera)
    {
      auto fn = mkFn("VarClassName", Type::makeString());
      fn->body = block(svec1(ret(strlit(ci.decl->name))));
      ci.methods.push_back(regMethod(std::move(fn)));
    }
  }

  // ---- métodos por convenção (só em classes não-genéricas)
  if (!toInstances) {
    if (hasEqu) {
      auto fn = mkFn("Equals", Type::makeBool());
      fn->params.push_back(mkParam("other"));
      fn->body = block(svec1(ret(callName("equ_" + canon, evec2(this_(), ident("other"))))));
      ci.methods.push_back(regMethod(std::move(fn)));
    }
    if (hasCmp) {
      auto fn = mkFn("CompareTo", Type::makeInt(64));
      fn->params.push_back(mkParam("other"));
      fn->body = block(svec1(ret(callName("cmp_" + canon, evec2(this_(), ident("other"))))));
      ci.methods.push_back(regMethod(std::move(fn)));
    }
    if (hasHash) {
      auto fn = mkFn("Hash", Type::makeInt(64));
      fn->body = block(svec1(ret(callName("hash_" + canon, evec1(this_())))));
      ci.methods.push_back(regMethod(std::move(fn)));
    }
    if (hasClone) {
      auto fn = mkFn("Clone", Type::makeClass(canon));
      fn->body = block(svec1(ret(callName("clone_" + canon, evec1(this_())))));
      ci.methods.push_back(regMethod(std::move(fn)));
    }
  }
}

// função global genérica: cria a instância com 'ownArgs' e agenda a checagem
FunctionDecl* Semantic::genericFunctionInstance(FunctionDecl* tmpl,
                                                const std::vector<Type>& ownArgs, int line) {
  if (ownArgs.size() != tmpl->typeParams.size())
    error(line, "'" + tmpl->name + "' espera " + std::to_string(tmpl->typeParams.size()) +
                    " argumento(s) de tipo, veio " + std::to_string(ownArgs.size()));
  checkConstraints(tmpl, ownArgs, line);
  std::string key = tmpl->name + "[" + argsKey(ownArgs) + "]";
  auto it = genericInstances_.find(key);
  if (it != genericInstances_.end()) return it->second;
  Subst subst;
  for (size_t i = 0; i < tmpl->typeParams.size(); i++) subst[tmpl->typeParams[i].name] = ownArgs[i];
  auto clone = cloneFunction(*tmpl, subst);
  FunctionDecl* p = clone.get();
  p->ownerClass.clear();
  p->isMethod = false;
  p->name = tmpl->name + labelSafe("[" + argsKey(ownArgs) + "]"); // label único por instância
  genericInstances_[key] = p;
  instancesKeep_.push_back(std::move(clone));
  instancesPending_.push_back(p);
  return p;
}

// método de classe genérica (ou genérico �?? ownArgs não-vazio): a instância do
// método herda os args da classe (classBinding: nome do param �?? tipo)
FunctionDecl* Semantic::methodInstance(FunctionDecl* tmpl, const std::string& ownerMangled,
                                       const std::vector<std::pair<std::string, Type>>& classBinding,
                                       const std::vector<Type>& ownArgs, int line) {
  if (ownArgs.size() != tmpl->typeParams.size()) {
    std::string tps;
    for (auto& tp : tmpl->typeParams) { if (!tps.empty()) tps += ","; tps += tp.name; }
    error(line, "método '" + tmpl->name + "' espera " +
                    std::to_string(tmpl->typeParams.size()) +
                    " argumento(s) de tipo (" + tps + "), veio " +
                    std::to_string(ownArgs.size()));
  }
  checkConstraints(tmpl, ownArgs, line);
  std::string key = tmpl->name + "@" + ownerMangled + "#";
  for (auto& [cname, ct] : classBinding) key += cname + "=" + typeKey(ct) + ";";
  key += "|" + argsKey(ownArgs);
  auto it = genericInstances_.find(key);
  if (it != genericInstances_.end()) return it->second;
  Subst subst;
  for (auto& [name, t] : classBinding) subst[name] = t;
  for (size_t i = 0; i < tmpl->typeParams.size(); i++)
    subst[tmpl->typeParams[i].name] = ownArgs[i];
  auto n = cloneFunction(*tmpl, subst);
  FunctionDecl* p = n.get();
  p->ownerClass = ownerMangled;
  p->isMethod = true;
  if (!ownArgs.empty())
    p->name = tmpl->name + labelSafe("[" + argsKey(ownArgs) + "]"); // label único
  genericInstances_[key] = p;
  instancesKeep_.push_back(std::move(n));
  instancesPending_.push_back(p);
  return p;
}

// inferência: unifica os tipos dos argumentos com os parâmetros (T �?? concreto)
std::vector<Type> Semantic::inferTypeArgs(FunctionDecl* tmpl,
                                          const std::vector<std::unique_ptr<Expr>>& args,
                                          int line) {
  if (args.size() != tmpl->params.size())
    error(line, "esperava " + std::to_string(tmpl->params.size()) +
                    " argumento(s) em '" + tmpl->name + "', veio " +
                    std::to_string(args.size()));
  std::map<std::string, Type> binds;
  for (size_t i = 0; i < args.size(); i++) {
    Type at = args[i]->exprType;
    if (at.kind == Type::Kind::Unknown) {
      // Some(...)/Ok(...) dependem do tipo esperado �?? não dão para inferir sozinhos
      if (args[i]->kind == ExprKind::OptCtor)
        error(line, "não foi possível inferir os tipos de '" + tmpl->name +
                    "' (Some/Ok sem tipo): informe-os explicitamente, ex.: '" +
                    tmpl->name + "<int>(...)'");
      at = checkExpr(args[i].get());
    }
    std::function<void(const Type&, const Type&)> unify =
        [&](const Type& pt, const Type& av) {
          if (pt.isTypeVar()) {
            auto it = binds.find(pt.name);
            if (it == binds.end()) binds[pt.name] = av;
            else if (!(it->second == av))
              error(line, "inferência inconsistente para '" + pt.name + "'");
          } else if (pt.kind == Type::Kind::Class && av.kind == Type::Kind::Class) {
            size_t n = std::min(pt.genericArgs.size(), av.genericArgs.size());
            for (size_t k = 0; k < n; k++) unify(pt.genericArgs[k], av.genericArgs[k]);
          } else if (pt.kind == Type::Kind::List && av.kind == Type::Kind::List) {
            unify(*pt.elem, *av.elem);
          } else if (pt.kind == Type::Kind::Option && av.isOption()) {
            unify(*pt.elem, *av.elem);
          } else if (pt.kind == Type::Kind::Result && av.isResult()) {
            unify(*pt.elem, *av.elem);
            unify(*pt.elem2, *av.elem2);
          }
        };
    unify(tmpl->params[i]->type, at);
  }
  std::vector<Type> out;
  for (auto& tp : tmpl->typeParams) {
    auto it = binds.find(tp.name);
    if (it == binds.end())
      error(line, "não foi possível inferir o tipo paramétrico '" + tp.name +
                      "' �?? informe os argumentos de tipo explicitamente: '" +
                      tmpl->name + "<...>(...)'");
    out.push_back(it->second);
  }
  return out;
}

// ---------------------------------------------------------------------------
// M10 (v0.44): polimorfismo — subsumption, slots virtuais e override
// ---------------------------------------------------------------------------

bool Semantic::derivesFrom(const std::string& derivedCanon,
                           const std::string& baseCanon) const {
  if (derivedCanon == baseCanon) return true;
  std::string cur = derivedCanon;
  for (int guard = 0; guard < 64; guard++) {
    auto it = classes_.find(cur);
    if (it == classes_.end() || it->second.base.empty()) return false;
    cur = it->second.base;
    if (cur == baseCanon) return true;
  }
  return false;
}

const ClassInfo* Semantic::classInfo(const std::string& canon) const {
  auto it = classes_.find(canon);
  return it == classes_.end() ? nullptr : &it->second;
}

int Semantic::vslotOf(const std::string& name, size_t arity) const {
  auto it = vslots_.find(name + "/" + std::to_string(arity));
  return it == vslots_.end() ? -1 : it->second;
}

bool Semantic::slotOverridden(int slot) const {
  auto it = vslotDeclCount_.find(slot);
  return it != vslotDeclCount_.end() && it->second >= 2;
}

// implementação do slot visível a partir de `startCanon` (subindo na cadeia)
FunctionDecl* Semantic::findOverrideIn(const std::string& startCanon, int slot) const {
  std::string key;
  for (auto& [k, s] : vslots_)
    if (s == slot) { key = k; break; }
  if (key.empty()) return nullptr;
  size_t slash = key.rfind('/');
  std::string name = key.substr(0, slash);
  size_t arity = (size_t)std::stoll(key.substr(slash + 1));
  std::string cur = startCanon;
  for (int guard = 0; guard < 64; guard++) {
    auto it = classes_.find(cur);
    if (it == classes_.end()) return nullptr;
    for (auto* m : it->second.methods)
      if (!m->isConstructor && !m->isStatic && !m->isAbstract && m->body &&
          m->name == name && m->params.size() == arity)
        return m;
    if (it->second.base.empty()) return nullptr;
    cur = it->second.base;
  }
  return nullptr;
}

std::vector<FunctionDecl*> Semantic::buildVtable(const std::string& startCanon) const {
  std::vector<FunctionDecl*> vt(vslots_.size(), nullptr);
  if (vt.empty()) return vt;
  std::string cur = startCanon;
  for (int guard = 0; guard < 64; guard++) {
    auto it = classes_.find(cur);
    if (it == classes_.end()) break;
    for (auto* m : it->second.methods) {
      if (!m || m->isConstructor || m->isStatic || m->isAbstract || !m->body) continue;
      auto sit = vslots_.find(m->name + "/" + std::to_string(m->params.size()));
      if (sit != vslots_.end()) {
        int slot = sit->second;
        if (slot >= 0 && slot < (int)vt.size() && vt[slot] == nullptr) {
          vt[slot] = m;
        }
      }
    }
    if (it->second.base.empty()) break;
    cur = it->second.base;
  }
  return vt;
}

// v2 / derive Equatable: sintetiza função livre equ_<canon>(a, b) -> bool para
// enums com dados (rich enums) que possuem `derive Equatable`. Usa match aninhado
// com checagem estrutural exaustiva de tag e payloads.
void Semantic::synthEnumDerivedHelpers(EnumDecl* en) {
  if (!en) return;
  bool hasEqu = false;
  for (const auto& d : en->derives) {
    if (d == "Equatable") hasEqu = true;
  }
  if (!hasEqu || !en->anyPayload) return;

  const int line = en->line;
  const std::string canon = en->name;
  Type enumT = Type::makeEnum(en->name);

  auto mkParamT = [line](std::string n, Type t) {
    auto p = std::make_unique<Param>(); p->name = std::move(n);
    p->line = line; p->type = std::move(t); return p; };
  auto mkFn = [&](std::string name, Type rt) {
    auto fn = std::make_unique<FunctionDecl>();
    fn->name = std::move(name);
    fn->returnType = std::move(rt);
    fn->hasReturnType = true;
    fn->isSynthetic = true;
    fn->moduleName = en->moduleName;
    fn->filePath = en->filePath;
    fn->line = line;
    return fn; };
  auto reg = [&](std::unique_ptr<FunctionDecl> fn) {
    FunctionInfo fi; fi.decl = fn.get(); fi.moduleName = en->moduleName;
    functions_.push_back(fi);
    return fn.release(); };
  auto ident = [line](std::string n) {
    auto e = std::make_unique<IdentExpr>(); e->name = std::move(n); e->line = line; return e; };
  auto blit = [line](bool v) {
    auto e = std::make_unique<BoolLitExpr>(); e->value = v; e->line = line; return e; };
  auto bin = [line](BinOp op, std::unique_ptr<Expr> l, std::unique_ptr<Expr> r) {
    auto e = std::make_unique<BinaryExpr>(); e->op = op; e->lhs = std::move(l);
    e->rhs = std::move(r); e->line = line; return e; };
  auto ret = [line](std::unique_ptr<Expr> v) {
    auto s = std::make_unique<ReturnStmt>(); s->value = std::move(v); s->line = line; return s; };
  auto block = [line](std::vector<std::unique_ptr<Stmt>> ss) {
    auto b = std::make_unique<BlockStmt>(); b->line = line;
    for (auto& s : ss) b->stmts.push_back(std::move(s));
    return b; };

  auto outerMatch = std::make_unique<MatchExpr>();
  outerMatch->line = line;
  outerMatch->subject = ident("a");

  int entryIdx = 0;
  for (const auto& entry : en->entries) {
    MatchArm arm;
    arm.line = line;
    auto p = std::make_unique<Pattern>();
    p->path = en->name + "." + entry.name;
    if (entry.hasPayload) {
      p->kind = Pattern::K::Variant;
      for (size_t i = 0; i < entry.params.size(); i++) {
        auto subP = std::make_unique<Pattern>();
        subP->kind = Pattern::K::Bind;
        subP->bindName = "a_" + std::to_string(entryIdx) + "_" + std::to_string(i);
        p->add(std::move(subP));
      }
    } else {
      p->kind = Pattern::K::Const;
    }
    arm.pattern = std::move(p);

    auto innerMatch = std::make_unique<MatchExpr>();
    innerMatch->line = line;
    innerMatch->subject = ident("b");

    MatchArm innerArm;
    innerArm.line = line;
    auto ip = std::make_unique<Pattern>();
    ip->path = en->name + "." + entry.name;
    if (entry.hasPayload) {
      ip->kind = Pattern::K::Variant;
      for (size_t i = 0; i < entry.params.size(); i++) {
        auto subP = std::make_unique<Pattern>();
        subP->kind = Pattern::K::Bind;
        subP->bindName = "b_" + std::to_string(entryIdx) + "_" + std::to_string(i);
        ip->add(std::move(subP));
      }
    } else {
      ip->kind = Pattern::K::Const;
    }
    innerArm.pattern = std::move(ip);

    if (!entry.hasPayload || entry.params.empty()) {
      innerArm.yield = blit(true);
    } else {
      std::unique_ptr<Expr> comp;
      for (size_t i = 0; i < entry.params.size(); i++) {
        auto eq = bin(BinOp::Eq,
                      ident("a_" + std::to_string(entryIdx) + "_" + std::to_string(i)),
                      ident("b_" + std::to_string(entryIdx) + "_" + std::to_string(i)));
        if (!comp) {
          comp = std::move(eq);
        } else {
          comp = bin(BinOp::And, std::move(comp), std::move(eq));
        }
      }
      innerArm.yield = std::move(comp);
    }
    innerMatch->arms.push_back(std::move(innerArm));

    MatchArm innerWild;
    innerWild.line = line;
    auto wildP = std::make_unique<Pattern>();
    wildP->kind = Pattern::K::Wildcard;
    innerWild.pattern = std::move(wildP);
    innerWild.yield = blit(false);
    innerMatch->arms.push_back(std::move(innerWild));

    arm.yield = std::move(innerMatch);
    outerMatch->arms.push_back(std::move(arm));
    entryIdx++;
  }

  std::vector<std::unique_ptr<Stmt>> body;
  body.push_back(ret(std::move(outerMatch)));

  auto fn = mkFn("equ_" + canon, Type::makeBool());
  fn->params.push_back(mkParamT("a", enumT));
  fn->params.push_back(mkParamT("b", enumT));
  fn->body = block(std::move(body));

  en->equFn = reg(std::move(fn));
}

// M10 (v0.44): layout recursivo — base primeiro (prefixo compatível para
// subsumption) e vptr como prefixo da raiz (offset 0); registra slots virtuais
void Semantic::layoutClass(ClassInfo& ci) {
  if (ci.layoutDone) return;
  if (ci.inLayout) {
    error(ci.decl->line, "herança circular detectada ao calcular o layout de '" + ci.decl->name + "'");
  }
  ci.inLayout = true;
  std::string m0 = curModule_, f0 = curFile_;
  curModule_ = ci.decl->moduleName;
  curFile_ = ci.decl->filePath;
  ci.hasVptr = !ci.decl->isStruct;

  // ABI-002: Union layout — todos os campos compartilham o offset 0
  if (ci.decl->isUnion) {
    int maxAlign = 1;
    int maxFieldSize = 0;
    for (auto& f : ci.decl->fields) {
      Type ft = resolveType(f->type, f->line);
      f->type = ft;
      bool isGcFieldType = (ft.kind == Type::Kind::String || ft.kind == Type::Kind::List ||
                            ft.kind == Type::Kind::Map || ft.kind == Type::Kind::Set ||
                            ft.kind == Type::Kind::Channel ||
                            ft.kind == Type::Kind::Task || ft.kind == Type::Kind::Func ||
                            (ft.kind == Type::Kind::Class && !isStructType(ft)));
      if (isGcFieldType) {
        error(f->line, "campo '" + f->name + "' de union não pode ser tipo gerenciado pelo GC");
      }
      int size = typeSizeC(ft);
      int align = ci.decl->isPacked ? 1 : typeAlignC(ft);
      if (ci.decl->customAlign > 0 && ci.decl->customAlign < align) {
        align = ci.decl->customAlign;
      }
      if (align > maxAlign) maxAlign = align;
      if (size > maxFieldSize) maxFieldSize = size;
      if (ci.fields.count(f->name)) error(f->line, "campo '" + f->name + "' duplicado");
      ci.fields[f->name] = {ft, 0};
      ci.fieldAtomic[f->name] = f->atomic;
      ci.fieldMemoryOrder[f->name] = f->memoryOrder;
      ci.fieldAccess[f->name] = f->access;
    }
    if (ci.decl->isPacked) {
      maxAlign = 1;
    } else if (ci.decl->customAlign > 0 && ci.decl->customAlign > maxAlign) {
      maxAlign = ci.decl->customAlign;
    }
    int totalSize = (maxFieldSize + maxAlign - 1) & ~(maxAlign - 1);
    ci.size = totalSize == 0 ? maxAlign : totalSize;
    ci.layoutDone = true;
    ci.inLayout = false;
    curModule_ = m0;
    curFile_ = f0;
    return;
  }

  int offset = 0;
  if (!ci.decl->isStruct) {
    if (!ci.base.empty()) {
      auto bit = classes_.find(ci.base);
      if (bit != classes_.end()) {
        layoutClass(bit->second);
        offset = bit->second.size;
      }
    } else {
      offset = 8; // vptr da raiz
    }
  }
  int maxAlign = 1;
  int bitUnitOffset = -1;
  int bitOffset = 0;
  int bitUnitSize = 0;
  for (auto& f : ci.decl->fields) {
    Type ft = resolveType(f->type, f->line);
    // M17: list<T> e map<K,V> como campos de classe agora suportados
    if (isPrimitiveSyncType(ft.kind)) {
      error(f->line, "primitiva de sincronização não pode ser campo de classe: "
                     "declare a variável em escopo de função (primitivas de sincronização exigem inicialização local pelo runtime)");
    }
    validateAtomicDecl(f->line, ft, f->atomic);
    if (f->isSoa) ft.isSoa = true;
    validateSoaType(ft, f->line);
    // layout(C) representa enum como tag de 32 bits; um enum rico é um handle
    // de célula (ponteiro) e seria truncado silenciosamente.
    // Nota: layoutClass roda antes da resolução de payloads (que preenche
    // anyPayload), então isRichEnum() ainda responderia false aqui — inspeciona
    // as entradas diretamente.
    if (ci.decl->isLayoutC && ft.kind == Type::Kind::Enum) {
      auto eit = enums_.find(ft.name);
      bool rich = eit != enums_.end() &&
                  std::any_of(eit->second->entries.begin(), eit->second->entries.end(),
                              [](const EnumEntry& e) { return e.hasPayload; });
      if (rich)
        error(f->line, "enum com dados não pode ser campo de struct layout(C); "
                       "o valor é um handle de célula, não uma tag de 32 bits");
    }
    // M10 (v0.45): dimensão simbólica só existe em templates — placeholder
    // (a instância recalcula o layout com o valor concreto)
    if (ft.kind == Type::Kind::Array && ft.arraySize == -1) {
      if (!ci.isTemplate)
        error(f->line, "dimensão simbólica de array fora de classe genérica");
      offset += 8; // placeholder: a instância refaz o layout
      if (ci.fields.count(f->name)) error(f->line, "campo '" + f->name + "' duplicado");
      ci.fields[f->name] = {ft, offset - 8};
      ci.fieldAtomic[f->name] = f->atomic;
      ci.fieldMemoryOrder[f->name] = f->memoryOrder;
      ci.fieldAccess[f->name] = f->access;
      continue;
    }
    int bitW = f->bitWidth;
    if (bitW == 0 && (ft.kind == Type::Kind::Int || ft.kind == Type::Kind::UInt) &&
        ft.bits > 0 && ft.bits < 8 * typeSizeC(ft)) {
      bitW = ft.bits;
    }
    if (ci.decl->isLayoutC && bitW > 0) {
      int unitSz = typeSizeC(ft);
      if (unitSz < 1) unitSz = 4;
      int align = ci.decl->isPacked ? 1 : typeAlignC(ft);
      if (ci.decl->customAlign > 0 && ci.decl->customAlign < align) {
        align = ci.decl->customAlign;
      }
      if (align > maxAlign) maxAlign = align;
      if (bitUnitOffset >= 0 && bitUnitSize == unitSz && (bitOffset + bitW) <= (bitUnitSize * 8)) {
        int bOff = bitOffset;
        bitOffset += bitW;
        ci.fieldBitfields[f->name] = {bitUnitOffset, bOff, bitW, bitUnitSize, ft.kind == Type::Kind::Int};
        ci.fields[f->name] = {ft, bitUnitOffset};
      } else {
        if (!ci.decl->isPacked) {
          offset = (offset + align - 1) & ~(align - 1);
        }
        bitUnitOffset = offset;
        bitUnitSize = unitSz;
        bitOffset = bitW;
        ci.fieldBitfields[f->name] = {bitUnitOffset, 0, bitW, bitUnitSize, ft.kind == Type::Kind::Int};
        ci.fields[f->name] = {ft, bitUnitOffset};
        offset += bitUnitSize;
      }
      ci.fieldAtomic[f->name] = f->atomic;
      ci.fieldMemoryOrder[f->name] = f->memoryOrder;
      ci.fieldAccess[f->name] = f->access;
      continue;
    } else {
      bitUnitOffset = -1;
      bitOffset = 0;
      bitUnitSize = 0;
    }
    int size = 0;
    int align = 1;
    if (ci.decl->isLayoutC) {
      size = typeSizeC(ft);
      if (ci.decl->isPacked) {
        align = 1;
      } else {
        align = typeAlignC(ft);
        if (ci.decl->customAlign > 0 && ci.decl->customAlign < align) {
          align = ci.decl->customAlign;
        }
      }
      if (align > maxAlign) maxAlign = align;
      offset = (offset + align - 1) & ~(align - 1);
    } else {
      size = typeSize(ft);
      if (ft.kind == Type::Kind::Enum) {
        auto eit = enums_.find(ft.name);
        if (eit != enums_.end()) {
          size_t maxArity = 0;
          bool hasAny = false;
          bool selfRec = false;
          for (const auto& en : eit->second->entries) {
            if (en.hasPayload) hasAny = true;
            if (en.params.size() > maxArity) maxArity = en.params.size();
            for (const auto& ep : en.params) {
              if (ep.type.name == ft.name || ep.type.name == eit->second->name) selfRec = true;
            }
          }
          if (hasAny && maxArity > 0 && maxArity <= 4 && !selfRec) {
            size = (int)((1 + maxArity) * 8);
          }
        }
      }
    }
    int fieldOff = offset;
    offset += size;
    if (ci.fields.count(f->name)) error(f->line, "campo '" + f->name + "' duplicado");
    ci.fields[f->name] = {ft, fieldOff};
    ci.fieldAtomic[f->name] = f->atomic;
    ci.fieldMemoryOrder[f->name] = f->memoryOrder;
    ci.fieldAccess[f->name] = f->access;
  }
  if (ci.decl->isLayoutC) {
    if (ci.decl->isPacked) {
      maxAlign = 1;
    } else if (ci.decl->customAlign > 0 && ci.decl->customAlign > maxAlign) {
      maxAlign = ci.decl->customAlign;
    }
    offset = (offset + maxAlign - 1) & ~(maxAlign - 1);
  }
  ci.size = offset == 0 ? 8 : offset;
  if (ci.decl->isStruct && !ci.decl->isLayoutC && ci.size < 8) ci.size = 8;
  if (!ci.decl->isStruct) {
    for (auto& m : ci.decl->methods) {
      if (m->isConstructor || m->isStatic) continue;
      std::string key = m->name + "/" + std::to_string(m->params.size());
      if (vslots_.find(key) == vslots_.end())
        vslots_[key] = (int)vslots_.size();
      int slot = vslots_[key];
      vslotDeclCount_[slot]++;
      if (ci.decl->isInterface || m->isAbstract) {
        if (vslotDeclCount_[slot] < 2) vslotDeclCount_[slot] = 2;
      }
    }
  }
  curModule_ = m0;
  curFile_ = f0;
  ci.inLayout = false;
  ci.layoutDone = true;
}

// M11.3 Safety (spec §3/§10): tipo pode atravessar threads com segurança?
// escalares/enum/string sim; classe só com `derive Sendable` (marcador);
// list/map herdam do elemento. Usado por constraints de generics e pela
// checagem de CHANNEL SENDABLE na criação de canais.
bool Semantic::isSendableType(const Type& t) {
  if (t.isNumeric() || t.kind == Type::Kind::Bool || t.kind == Type::Kind::Char ||
      t.kind == Type::Kind::Enum || t.kind == Type::Kind::String)
    return true;
  if (t.kind == Type::Kind::Class) {
    // o nome no Type pode vir sem o prefixo de módulo (canônico é "mod.Nome")
    if (derived(t.name, "Sendable")) return true;
    for (auto& kv : classes_) {
      const std::string& key = kv.first;
      if (key.size() > t.name.size() &&
          key.compare(key.size() - t.name.size(), t.name.size(), t.name) == 0 &&
          key[key.size() - t.name.size() - 1] == '.')
        return std::find(kv.second.derives.begin(), kv.second.derives.end(),
                         "Sendable") != kv.second.derives.end();
    }
    return false;
  }
  if ((t.kind == Type::Kind::List || t.kind == Type::Kind::Map || t.kind == Type::Kind::Set) && t.elem) {
    // list<T>/set<T>: elem é o payload; map<K,V>: elem=chave, elem2=valor
    if (!isSendableType(*t.elem)) return false;
    if (t.kind == Type::Kind::Map)
      return t.elem2 ? isSendableType(*t.elem2) : true;
    return true;
  }
  if (t.isOption()) {
    return !t.elem || isSendableType(*t.elem);
  }
  if (t.isResult()) {
    bool okSend = !t.elem || isSendableType(*t.elem);
    bool errSend = !t.elem2 || isSendableType(*t.elem2);
    return okSend && errSend;
  }
  return false;
}

// ---------------------------------------------------------------------------
// M11.7 Safety (spec §3): NULL ANALYSIS — rastreia locais Class/String que
// podem estar null (`= null`, cópia de possivelmente-null, resultado de `?.`)
// e rejeita acesso direto a campo/método sem checagem. O estado faz merge
// por ramos no `if` (mesmo modelo do movedVars_) e o ternário respeita a
// polaridade da condição (`s == null ? a : s` analisa cada braço certo).
// ---------------------------------------------------------------------------

// atualiza o estado de 'name' (Class/String) após atribuição/inicialização
void Semantic::nullNoteAssign(const std::string& name, const Type& t,
                              const Expr* value) {
  if (t.kind != Type::Kind::Class && t.kind != Type::Kind::String &&
      t.kind != Type::Kind::Option && t.kind != Type::Kind::Ptr) return;
  if (!value) {
    if (t.isOption()) {
      maybeNull_.insert(name);
      return;
    }
    // declaração sem init: classe nasce calloc'd (nunca null)
    maybeNull_.erase(name);
    return;
  }
  if (value->kind == ExprKind::NullLit) {
    maybeNull_.insert(name);
    return;
  }
  if (value->kind == ExprKind::Ident && maybeNull_.count(
          static_cast<const IdentExpr*>(value)->name)) {
    maybeNull_.insert(name);
    return;
  }
  // `?.` e `?[]` produzem possivelmente-null; `??` tem default (não-null)
  if (value->kind == ExprKind::OptMember || value->kind == ExprKind::OptIndex) {
    maybeNull_.insert(name);
    return;
  }
  maybeNull_.erase(name);
}

// 0 = não é comparação com null; 1 = `x != null`; 2 = `x == null`
int Semantic::nullCondPolarity(const Expr* cond, std::string& name) {
  if (!cond || cond->kind != ExprKind::Binary) return 0;
  auto* b = static_cast<const BinaryExpr*>(cond);
  if (b->op != BinOp::Eq && b->op != BinOp::Ne) return 0;
  const Expr* identSide = nullptr;
  if (b->rhs && b->rhs->kind == ExprKind::NullLit &&
      b->lhs->kind == ExprKind::Ident)
    identSide = b->lhs.get();
  else if (b->lhs && b->lhs->kind == ExprKind::NullLit &&
           b->rhs->kind == ExprKind::Ident)
    identSide = b->rhs.get();
  else
    return 0;
  name = static_cast<const IdentExpr*>(identSide)->name;
  return b->op == BinOp::Ne ? 1 : 2;
}

void Semantic::collectNullChecks(const Expr* cond,
                                 std::set<std::string>& nonNullTrue,
                                 std::set<std::string>& nullTrue,
                                 std::set<std::string>& nonNullFalse,
                                 std::set<std::string>& nullFalse) {
  if (!cond) return;
  if (cond->kind == ExprKind::Unary) {
    auto* u = static_cast<const UnaryExpr*>(cond);
    if (u->op == UnOp::Not) {
      collectNullChecks(u->operand.get(), nonNullFalse, nullFalse, nonNullTrue, nullTrue);
    }
    return;
  }
  if (cond->kind != ExprKind::Binary) return;
  auto* b = static_cast<const BinaryExpr*>(cond);
  if (b->op == BinOp::Eq || b->op == BinOp::Ne) {
    std::string nm;
    int pol = nullCondPolarity(cond, nm);
    if (pol == 1) {
      nonNullTrue.insert(nm);
      nullFalse.insert(nm);
    } else if (pol == 2) {
      nullTrue.insert(nm);
      nonNullFalse.insert(nm);
    }
    return;
  }
  if (b->op == BinOp::And) {
    std::set<std::string> aNT, aT, aNF, aF, bNT, bT, bNF, bF;
    collectNullChecks(b->lhs.get(), aNT, aT, aNF, aF);
    collectNullChecks(b->rhs.get(), bNT, bT, bNF, bF);
    nonNullTrue.insert(aNT.begin(), aNT.end());
    nonNullTrue.insert(bNT.begin(), bNT.end());
    nullTrue.insert(aT.begin(), aT.end());
    nullTrue.insert(bT.begin(), bT.end());
    return;
  }
  if (b->op == BinOp::Or) {
    std::set<std::string> aNT, aT, aNF, aF, bNT, bT, bNF, bF;
    collectNullChecks(b->lhs.get(), aNT, aT, aNF, aF);
    collectNullChecks(b->rhs.get(), bNT, bT, bNF, bF);
    nonNullFalse.insert(aNF.begin(), aNF.end());
    nonNullFalse.insert(bNF.begin(), bNF.end());
    nullFalse.insert(aF.begin(), aF.end());
    nullFalse.insert(bF.begin(), bF.end());
    return;
  }
}

// acesso direto a campo/método em possivelmente-null → erro
void Semantic::checkNullDeref(const Expr* obj, const Type& objType, int line) {
  if (obj->kind != ExprKind::Ident) return;
  if (objType.kind != Type::Kind::Class && objType.kind != Type::Kind::String)
    return;
  auto* id = static_cast<const IdentExpr*>(obj);
  if (!maybeNull_.count(id->name)) return;
  error(line, "NULL DEREF: '" + id->name +
                  "' pode ser null aqui — cheque antes ('" + id->name +
                  " != null'), use acesso condicional '?.' ou forneça um "
                  "default com coalescência");
}

// M11.8 Safety (spec §3/§10): LOCK DISCIPLINE / TOCTOU — acesso a campo/
// método de objeto cuja leitura protegida por lock VENCEU (bloco saiu) é
// time-of-check-to-time-of-use: o valor pode ter mudado. Re-embrulhe em
// `lock (obj)` ou copie para um local DENTRO do bloco.
void Semantic::noteLockAccess(const Expr* obj, int line) {
  if (obj->kind != ExprKind::Ident) return;
  auto* id = static_cast<const IdentExpr*>(obj);
  if (inLockDepth_ > 0 && !lockObjName_.empty() && id->name == lockObjName_) {
    lockBodyRead_ = true; // leitura sincronizada: válida e marca vencimento
    return;
  }
  if (inLockDepth_ == 0 && staleAfterLock_.count(id->name))
    error(line, "LOCK TOCTOU: '" + id->name +
                    "' foi lido sob lock que já terminou — o valor pode ter " +
                    "mudado desde então; acesse dentro de um novo " +
                    "'lock (" + id->name + ")' ou copie para um local dentro " +
                    "do bloco");
}

// M11.9 Safety (spec §3): USE AFTER FREE — acesso a local 'arena' depois de
// arena_reset(): o bloco inteiro foi devolvido e o próximo alloc recicla.
void Semantic::checkArenaUaf(const Expr* obj, int line) {
  if (obj->kind != ExprKind::Ident) return;
  auto* id = static_cast<const IdentExpr*>(obj);
  if (!arenaFreed_.count(id->name)) return;
  error(line, "USE AFTER FREE: '" + id->name +
                  "' vivia em arena resetada por arena_reset() — o bloco " +
                  "inteiro ficou inválido; declare um novo objeto 'arena'");
}

static bool isScalarNoEscapeType(const Type& t, const Semantic& sem) {
  switch (t.kind) {
    case Type::Kind::Int:
    case Type::Kind::UInt:
    case Type::Kind::Float:
    case Type::Kind::Bool:
    case Type::Kind::Char:
    case Type::Kind::Void:
      return true;
    case Type::Kind::Enum:
      return !sem.isRichEnum(t.name);
    default:
      return false;
  }
}

Semantic::ScopedOriginInfo Semantic::exprScopedOrigin(const Expr* e) const {
  if (!e) return {};
  if (e->exprType.kind != Type::Kind::Unknown && isScalarNoEscapeType(e->exprType, *this)) {
    return {};
  }
  switch (e->kind) {
    case ExprKind::Ident: {
      auto* id = static_cast<const IdentExpr*>(e);
      auto sit = scopedOrigins_.find(id->name);
      if (sit != scopedOrigins_.end() && sit->second.origin != EscapeOrigin::None) {
        return sit->second;
      }
      SymbolInfo si;
      Type t2;
      StoragePolicy pol;
      size_t scopeIdx = 0;
      if (const_cast<Semantic*>(this)->lookup(id->name, si, t2, &pol, nullptr, &scopeIdx)) {
        if (pol == StoragePolicy::Arena) return {EscapeOrigin::Arena, (int)scopeIdx, id->name};
        if (pol == StoragePolicy::Pool) return {EscapeOrigin::Pool, (int)scopeIdx, id->name};
      }
      return {};
    }
    case ExprKind::Member: {
      auto* m = static_cast<const MemberExpr*>(e);
      return exprScopedOrigin(m->object.get());
    }
    case ExprKind::Index: {
      auto* ix = static_cast<const IndexExpr*>(e);
      if (ix->isRange) {
        if (ix->object && ix->object->kind == ExprKind::Ident) {
          auto* id = static_cast<const IdentExpr*>(ix->object.get());
          SymbolInfo si;
          Type t2;
          StoragePolicy pol;
          size_t scopeIdx = 0;
          if (const_cast<Semantic*>(this)->lookup(id->name, si, t2, &pol, nullptr, &scopeIdx)) {
            if (si.kind == SymbolKind::LocalVar && t2.kind == Type::Kind::Array &&
                (pol == StoragePolicy::Stack || pol == StoragePolicy::Auto)) {
              return {EscapeOrigin::StackSpan, (int)scopeIdx, id->name};
            }
          }
        }
        return exprScopedOrigin(ix->object.get());
      }
      return {};
    }
    case ExprKind::Call: {
      auto* c = static_cast<const CallExpr*>(e);
      if (c->isSpanSlice && c->callee && c->callee->kind == ExprKind::Member) {
        const Expr* recv = static_cast<const MemberExpr*>(c->callee.get())->object.get();
        if (recv && recv->kind == ExprKind::Ident) {
          auto* id = static_cast<const IdentExpr*>(recv);
          SymbolInfo si;
          Type t2;
          StoragePolicy pol;
          size_t scopeIdx = 0;
          if (const_cast<Semantic*>(this)->lookup(id->name, si, t2, &pol, nullptr, &scopeIdx)) {
            if (si.kind == SymbolKind::LocalVar && t2.kind == Type::Kind::Array &&
                (pol == StoragePolicy::Stack || pol == StoragePolicy::Auto)) {
              return {EscapeOrigin::StackSpan, (int)scopeIdx, id->name};
            }
          }
        }
        return exprScopedOrigin(recv);
      }
      if (c->isSpanNew && !c->args.empty()) {
        const Expr* src = c->args[0].get();
        if (src && src->kind == ExprKind::Ident) {
          auto* id = static_cast<const IdentExpr*>(src);
          SymbolInfo si;
          Type t2;
          StoragePolicy pol;
          size_t scopeIdx = 0;
          if (const_cast<Semantic*>(this)->lookup(id->name, si, t2, &pol, nullptr, &scopeIdx)) {
            if (si.kind == SymbolKind::LocalVar && t2.kind == Type::Kind::Array &&
                (pol == StoragePolicy::Stack || pol == StoragePolicy::Auto)) {
              return {EscapeOrigin::StackSpan, (int)scopeIdx, id->name};
            }
          }
        }
        return exprScopedOrigin(src);
      }
      if (c->isEnumCtor) {
        for (const auto& arg : c->args) {
          auto o = exprScopedOrigin(arg.get());
          if (o.origin != EscapeOrigin::None) return o;
        }
      }
      return {};
    }
    case ExprKind::OptCtor: {
      auto* oc = static_cast<const OptCtorExpr*>(e);
      return exprScopedOrigin(oc->arg.get());
    }
    case ExprKind::TupleLit: {
      auto* tl = static_cast<const TupleLitExpr*>(e);
      for (const auto& el : tl->elements) {
        auto o = exprScopedOrigin(el.get());
        if (o.origin != EscapeOrigin::None) return o;
      }
      return {};
    }
    case ExprKind::Ternary: {
      auto* te = static_cast<const TernaryExpr*>(e);
      auto o = exprScopedOrigin(te->thenExpr.get());
      if (o.origin != EscapeOrigin::None) return o;
      return exprScopedOrigin(te->elseExpr.get());
    }
    case ExprKind::Cast: {
      auto* ce = static_cast<const CastExpr*>(e);
      return exprScopedOrigin(ce->operand.get());
    }
    case ExprKind::New: {
      if (scratchDepth_ > 0 && !isStructType(e->exprType)) {
        return {EscapeOrigin::Scratch, scratchScopeDepth_, "scratch"};
      }
      return {};
    }
    default:
      return {};
  }
}

Semantic::ScopedOriginInfo Semantic::exprScopedOriginForTarget(const Expr* e, const Type& targetType) const {
  if (e && targetType.kind == Type::Kind::Span && e->kind == ExprKind::Ident) {
    auto* id = static_cast<const IdentExpr*>(e);
    SymbolInfo si;
    Type t2;
    StoragePolicy pol;
    size_t scopeIdx = 0;
    if (const_cast<Semantic*>(this)->lookup(id->name, si, t2, &pol, nullptr, &scopeIdx)) {
      if (si.kind == SymbolKind::LocalVar && t2.kind == Type::Kind::Array &&
          (pol == StoragePolicy::Stack || pol == StoragePolicy::Auto)) {
        return {EscapeOrigin::StackSpan, (int)scopeIdx, id->name};
      }
    }
  }
  return exprScopedOrigin(e);
}

void Semantic::reportEscapeError(int line, const ScopedOriginInfo& info, const std::string& context) {
  switch (info.origin) {
    case EscapeOrigin::Arena:
      error(line, "ARENA ESCAPE: '" + info.sourceName +
                      "' vive em arena e escapa via " + context +
                      " (a arena é destruída no retorno)");
      break;
    case EscapeOrigin::Pool:
      error(line, "POOL ESCAPE: '" + info.sourceName +
                      "' vive em pool e escapa via " + context +
                      " (o slot volta ao freelist no retorno)");
      break;
    case EscapeOrigin::Scratch:
      error(line, "SCRATCH ESCAPE: '" + info.sourceName +
                      "' vive em bloco scratch e escapa via " + context +
                      " (a memória de scratch é resetada ao sair do bloco)");
      break;
    case EscapeOrigin::StackSpan:
      error(line, "SPAN ESCAPE: Span derivado do array local '" + info.sourceName +
                      "' não pode escapar via " + context +
                      " (dangling pointer após o fim do frame)");
      break;
    default:
      break;
  }
}

bool Semantic::satisfiesConstraint(const Type& arg, const std::string& constraint) {
  if (constraint == "class") {
    if (arg.kind == Type::Kind::Class) {
      auto it = classes_.find(arg.name);
      if (it != classes_.end() && it->second.decl->isStruct) return false;
      return true;
    }
    return arg.kind == Type::Kind::String || arg.kind == Type::Kind::Enum ||
           arg.kind == Type::Kind::List || arg.kind == Type::Kind::Map ||
           arg.kind == Type::Kind::Set ||
           arg.kind == Type::Kind::Func || arg.kind == Type::Kind::Task ||
           arg.kind == Type::Kind::Channel;
  }
  if (constraint == "struct") {
    if (arg.kind == Type::Kind::Class) {
      auto it = classes_.find(arg.name);
      return it != classes_.end() && it->second.decl->isStruct;
    }
    return arg.isNumeric() || arg.kind == Type::Kind::Bool ||
           arg.kind == Type::Kind::Char || arg.kind == Type::Kind::Enum;
  }
  if (constraint == "new()") {
    if (arg.kind != Type::Kind::Class) return false;
    auto it = classes_.find(arg.name);
    if (it == classes_.end()) return false;
    if (it->second.decl->isInterface || it->second.decl->isAbstract) return false;
    if (it->second.ctors.empty()) return true;
    for (auto* c : it->second.ctors) {
      if (c->params.empty()) return true;
    }
    return false;
  }
  // M10.1b: capacidades e `supports <op>`
  bool isScalar = arg.isNumeric() || arg.kind == Type::Kind::Bool ||
                  arg.kind == Type::Kind::Char || arg.kind == Type::Kind::Enum;
  if (constraint == "immutable")
    return isScalar; // mutáveis: string/class/list/map
  if (constraint == "sendable" || constraint == "shareable" ||
      constraint == "thread_safe")
    return isSendableType(arg); // M11.3: inclui classes com derive Sendable
  if (constraint.rfind("supports ", 0) == 0) {
    std::string op = constraint.substr(9);
    switch (arg.kind) {
      case Type::Kind::Int:
      case Type::Kind::UInt:
        return op == "+" || op == "-" || op == "*" || op == "/" || op == "%" ||
               op == "==" || op == "!=" || op == "<" || op == ">" ||
               op == "<=" || op == ">=";
      case Type::Kind::Float:
        return op == "+" || op == "-" || op == "*" || op == "/" ||
               op == "==" || op == "!=" || op == "<" || op == ">" ||
               op == "<=" || op == ">=";
      case Type::Kind::Bool:
        return op == "==" || op == "!=";
      case Type::Kind::Char:
        return op == "==" || op == "!=" || op == "<" || op == ">" ||
               op == "<=" || op == ">=";
      case Type::Kind::String:
        return op == "+" || op == "==" || op == "!=";
      default:
        // classes: ==/!= via derive Equatable
        if (arg.kind == Type::Kind::Class) {
          auto it = classes_.find(arg.name);
          if (it != classes_.end()) {
            for (auto& d : it->second.decl->derives)
              if ((op == "==" || op == "!=") && (d == "Equatable" || d == "IEquatable")) return true;
            if (op == "==" || op == "!=") return false;
          }
        }
        return false;
    }
  }

  // Trait constraints: Comparable/IComparable, Equatable/IEquatable, Hashable/IHashable, Cloneable/ICloneable
  if (constraint == "Comparable" || constraint == "IComparable") {
    if (arg.isNumeric() || arg.kind == Type::Kind::Char || arg.kind == Type::Kind::String) return true;
    if (arg.kind == Type::Kind::Enum) {
      auto it = enums_.find(arg.name);
      return it != enums_.end() &&
             (std::find(it->second->derives.begin(), it->second->derives.end(), "Comparable") != it->second->derives.end() ||
              std::find(it->second->derives.begin(), it->second->derives.end(), "IComparable") != it->second->derives.end());
    }
    if (arg.kind == Type::Kind::Class) {
      auto it = classes_.find(arg.name);
      if (it != classes_.end()) {
        for (auto& d : it->second.decl->derives)
          if (d == "Comparable" || d == "IComparable") return true;
        std::string canonC = (curModule_.empty() ? "main" : curModule_) + ".Comparable";
        std::string canonIC = (curModule_.empty() ? "main" : curModule_) + ".IComparable";
        if (implementsInterface(arg.name, "Comparable") || implementsInterface(arg.name, "IComparable") ||
            implementsInterface(arg.name, canonC) || implementsInterface(arg.name, canonIC))
          return true;
      }
      return false;
    }
    return false;
  }
  if (constraint == "Equatable" || constraint == "IEquatable") {
    if (arg.isNumeric() || arg.kind == Type::Kind::Bool || arg.kind == Type::Kind::Char || arg.kind == Type::Kind::String) return true;
    if (arg.kind == Type::Kind::Enum) return true;
    if (arg.kind == Type::Kind::Class) {
      auto it = classes_.find(arg.name);
      if (it != classes_.end()) {
        for (auto& d : it->second.decl->derives)
          if (d == "Equatable" || d == "IEquatable") return true;
        std::string canonE = (curModule_.empty() ? "main" : curModule_) + ".Equatable";
        std::string canonIE = (curModule_.empty() ? "main" : curModule_) + ".IEquatable";
        if (implementsInterface(arg.name, "Equatable") || implementsInterface(arg.name, "IEquatable") ||
            implementsInterface(arg.name, canonE) || implementsInterface(arg.name, canonIE))
          return true;
      }
      return false;
    }
    return false;
  }
  if (constraint == "Hashable" || constraint == "IHashable") {
    if (arg.isNumeric() || arg.kind == Type::Kind::Bool || arg.kind == Type::Kind::Char || arg.kind == Type::Kind::String) return true;
    if (arg.kind == Type::Kind::Class) {
      auto it = classes_.find(arg.name);
      if (it != classes_.end()) {
        for (auto& d : it->second.decl->derives)
          if (d == "Hashable" || d == "IHashable") return true;
        std::string canonH = (curModule_.empty() ? "main" : curModule_) + ".Hashable";
        std::string canonIH = (curModule_.empty() ? "main" : curModule_) + ".IHashable";
        if (implementsInterface(arg.name, "Hashable") || implementsInterface(arg.name, "IHashable") ||
            implementsInterface(arg.name, canonH) || implementsInterface(arg.name, canonIH))
          return true;
      }
      return false;
    }
    return false;
  }
  if (constraint == "Cloneable" || constraint == "ICloneable") {
    if (isScalar || arg.kind == Type::Kind::String) return true;
    if (arg.kind == Type::Kind::Class) {
      auto it = classes_.find(arg.name);
      if (it != classes_.end()) {
        for (auto& d : it->second.decl->derives)
          if (d == "Cloneable" || d == "ICloneable") return true;
        std::string canonCl = (curModule_.empty() ? "main" : curModule_) + ".Cloneable";
        std::string canonICl = (curModule_.empty() ? "main" : curModule_) + ".ICloneable";
        if (implementsInterface(arg.name, "Cloneable") || implementsInterface(arg.name, "ICloneable") ||
            implementsInterface(arg.name, canonCl) || implementsInterface(arg.name, canonICl))
          return true;
      }
      return false;
    }
    return false;
  }

  // constraint por nome: classe base, enum com derive, ou deriva de traço/interface
  if (arg.kind == Type::Kind::Enum) {
    auto it = enums_.find(arg.name);
    return it != enums_.end() &&
           std::find(it->second->derives.begin(), it->second->derives.end(), constraint) !=
               it->second->derives.end();
  }
  if (arg.kind == Type::Kind::Class) {
    auto it = classes_.find(arg.name);
    if (it == classes_.end()) return false;
    std::string canonC = constraint.find('.') == std::string::npos
                             ? (curModule_.empty() ? "main" : curModule_) + "." + constraint
                             : constraint;
    if (it->second.decl->name == constraint || arg.name == constraint || arg.name == canonC)
      return true;
    if (derivesFrom(arg.name, constraint) || derivesFrom(arg.name, canonC))
      return true;
    if (implementsInterface(arg.name, constraint) || implementsInterface(arg.name, canonC))
      return true;
    for (auto& d : it->second.decl->derives)
      if (d == constraint) return true;
    return false;
  }
  return false;
}

void Semantic::checkConstraints(FunctionDecl* tmpl, const std::vector<Type>& args, int line) {
  for (size_t i = 0; i < tmpl->typeParams.size(); i++) {
    auto& tp = tmpl->typeParams[i];
    if (tp.constraints.empty()) continue;
    for (auto& c : tp.constraints) {
      if (!satisfiesConstraint(args[i], c))
        error(line, "constraint '" + c + "' violada pelo argumento de tipo '" +
                        tmpl->typeParams[i].name + "='" + typeKey(args[i]) + "'");
    }
  }
}

void Semantic::analyze() {
  registerDeclarations();

  // M10 (v0.46): `specialize T;` — instanciação manual: resolve o tipo
  // (valida aridade/args) e força a monomorfização dos métodos da instância
  // mesmo sem uso posterior; erros de constraint/aridade saem aqui
  for (auto& d : prog_->decls) {
    if (d->kind != DeclKind::Specialize) continue;
    auto* sd = static_cast<SpecializeDecl*>(d.get());
    Type t = resolveType(sd->type, sd->line);
    if (t.kind != Type::Kind::Class)
      error(sd->line, "'specialize' exige classe genérica");
    auto& ci = classes_[t.name];
    if (!ci.isInstance)
      error(sd->line, "'specialize' exige argumentos de tipo "
                      "(ex.: 'specialize Buffer<int, 64>;')");
    auto& tci = classes_[ci.templateFrom];
    std::vector<std::pair<std::string, Type>> cb;
    for (size_t i = 0; i < ci.typeParamNames.size(); i++)
      cb.push_back({ci.typeParamNames[i], ci.typeArgs[i]});
    for (auto* tm : tci.methods)
      methodInstance(tm, t.name, cb, {}, sd->line);
  }

  // M10.1c (v0.46): `reflect T;` — marca a classe como refletida (spec §40);
  // os metadados são consultáveis em compilação (custo zero em runtime)
  for (auto& d : prog_->decls) {
    if (d->kind != DeclKind::Reflect) continue;
    auto* rd = static_cast<ReflectDecl*>(d.get());
    std::string canon = canonicalType(rd->typeName, rd->line);
    if (!classes_.count(canon))
      error(rd->line, "'reflect' exige classe/struct conhecida ('" +
                          rd->typeName + "' não encontrada)");
    classes_[canon].decl->reflected = true;
  }

  // Zero-Cost Safety / v2 LANG-V2-003: asserções estáticas em compile-time
  for (auto& d : prog_->decls) {
    if (d->kind != DeclKind::StaticAssert) continue;
    auto* sa = static_cast<StaticAssertDecl*>(d.get());
    std::string m0 = curModule_, f0 = curFile_;
    curModule_ = sa->moduleName;
    curFile_ = sa->filePath;
    checkExpr(sa->cond.get());
    CtEnv ctEnv(1);
    collectConstCtEnv(ctEnv[0]);
    CtState ctSt;
    auto val = evalCtExprV(sa->cond.get(), ctEnv, nullptr, 0, ctSt);
    if (!val || val->isZero()) {
      std::string msg = sa->message.empty() ? "static_assert falhou" : "static_assert falhou: " + sa->message;
      if (!ctSt.errorMsg.empty()) msg += " (" + ctSt.errorMsg + ")";
      error(sa->line, msg);
    }
    curModule_ = m0;
    curFile_ = f0;
  }

  checkFunctions();

  // instâncias de genéricos criadas durante a checagem são analisadas por sua
  // vez (cada check pode criar novas instâncias �?? laço até atingir ponto fixo)
  size_t i = 0;
  while (i < instancesPending_.size()) {
    FunctionDecl* fn = instancesPending_[i++];
    if (instancesChecked_.count(fn)) continue;
    instancesChecked_.insert(fn);
    checkFunction(fn);
  }
  // instâncias emitem código como as funções normais
  for (auto* p : instancesPending_) {
    FunctionInfo fi;
    fi.decl = p;
    fi.moduleName = p->moduleName;
    functions_.push_back(fi);
  }
  // HIR (M3): assinaturas + corpos desaçucarados das funções do programa fonte
  // (instâncias de genéricos e funções derivadas não entram no HIR — o codegen
  // as emite da AST)
  loweringToHir(hirProgram, prog_, *this);
}

void Semantic::optimizeHir() {
  hirOptimize(hirProgram, this);
}

} // namespace hphl
