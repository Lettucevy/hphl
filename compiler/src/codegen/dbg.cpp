// Auto-generated from codegen.cpp
#include "codegen.h"
#include "stdlib/stdbuiltins.h"
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string_view>


/* M27: hphl_set_class_desc â€” called at startup to register class bitmaps. */
extern "C" int hphl_set_class_desc(int size, int nbytes,
                                   const unsigned char *bm);

// Opera sobre o .text final como uma lista de linhas, aplicando
// transformaÃ§Ãµes locais de janela deslizante. A ordem dos passes Ã©
// importante: foldSetccJump elimina blocos de 5 instruÃ§Ãµes que podem ser 1
// jump condicional; dropDeadCopies remove movimentos cuja origem e destino sÃ£o
// iguais (jÃ¡ movidos posteriormente) e o registro de destino jÃ¡ nÃ£o era
// usado; coalescing une movimentos encadeados que poderiam ser diretos.

namespace hphl {
void Codegen::splitLinesFast(const std::string& text, std::vector<std::string>& lines) {
  lines.clear();
  lines.reserve(text.size() / 25);
  size_t start = 0;
  size_t n = text.size();
  while (start < n) {
    size_t end = text.find('\n', start);
    if (end == std::string::npos) {
      size_t len = n - start;
      if (len > 0 && text[n - 1] == '\r') len--;
      lines.emplace_back(text.data() + start, len);
      break;
    }
    size_t len = end - start;
    if (len > 0 && text[start + len - 1] == '\r') len--;
    lines.emplace_back(text.data() + start, len);
    start = end + 1;
  }
}

std::string Codegen::joinLinesFast(const std::vector<std::string>& lines) {
  size_t total = 0;
  for (const auto& l : lines) total += l.size() + 1;
  std::string out;
  out.reserve(total);
  for (const auto& l : lines) {
    out.append(l);
    out.push_back('\n');
  }
  return out;
}

void Codegen::optimizeAsmInPlace(std::vector<std::string> &lines) {
  auto trimStart = [](const std::string &s) -> std::string {
    size_t i = 0;
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t'))
      i++;
    return s.substr(i);
  };
  std::vector<std::string> res;
  res.reserve(lines.size());
  for (auto &line : lines) {
    std::string t = trimStart(line);
    if (t.size() >= 7 && t.rfind("movq", 0) == 0) {
      size_t comma = std::string::npos;
      int paren = 0;
      for (size_t k = 0; k < t.size(); ++k) {
        if (t[k] == '(') paren++;
        else if (t[k] == ')') { if (paren > 0) paren--; }
        else if (t[k] == ',' && paren == 0) { comma = k; break; }
      }
      if (comma == std::string::npos) {
        res.push_back(std::move(line));
        continue;
      }
      std::string beforeComma = t.substr(0, comma);
      std::string afterComma = t.substr(comma + 1);
      size_t srcStart = beforeComma.find_last_of(' ');
      if (srcStart == std::string::npos) {
        res.push_back(std::move(line));
        continue;
      }
      std::string src = beforeComma.substr(srcStart + 1);
      std::string dst = afterComma;
      auto trim = [](std::string &s) {
        size_t l = 0, r = s.size();
        while (l < r && (s[l] == ' ' || s[l] == '\t'))
          l++;
        while (l < r && (s[r - 1] == ' ' || s[r - 1] == '\t'))
          r--;
        s = s.substr(l, r - l);
      };
      trim(src);
      trim(dst);
      if (src != dst && src.size() >= 2 && src[0] == '%') {
        if (dst.find('(') != std::string::npos) {
          res.push_back(std::move(line));
          continue;
        }
        res.push_back("  movq " + src + ", " + dst);
      } else {
        res.push_back(std::move(line));
      }
    } else {
      res.push_back(std::move(line));
    }
  }
  lines = std::move(res);
}

std::string Codegen::optimizeAsm(const std::string &text) {
  std::vector<std::string> lines;
  splitLinesFast(text, lines);
  optimizeAsmInPlace(lines);
  return joinLinesFast(lines);
}

void Codegen::foldSetccJumpInPlace(std::vector<std::string> &lines) {
  auto setCondToJump = [](const std::string &setCc) -> std::string {
    // setCc is like "l", "e", "ne", "g", "le", "ge", "b", "be", "a", "ae"
    if (setCc == "e")
      return "e";
    if (setCc == "ne")
      return "ne";
    if (setCc == "l")
      return "l";
    if (setCc == "le")
      return "le";
    if (setCc == "g")
      return "g";
    if (setCc == "ge")
      return "ge";
    if (setCc == "b")
      return "b";
    if (setCc == "be")
      return "be";
    if (setCc == "a")
      return "a";
    if (setCc == "ae")
      return "ae";
    return "";
  };
  auto invertCond = [](const std::string &cond) -> std::string {
    if (cond == "e")
      return "ne";
    if (cond == "ne")
      return "e";
    if (cond == "l")
      return "ge";
    if (cond == "le")
      return "g";
    if (cond == "g")
      return "le";
    if (cond == "ge")
      return "l";
    if (cond == "b")
      return "ae";
    if (cond == "be")
      return "a";
    if (cond == "a")
      return "be";
    if (cond == "ae")
      return "b";
    return "";
  };

  std::vector<std::string> result;
  for (size_t i = 0; i < lines.size(); i++) {
    // look for a 5-line window: cmpq, setCC, movzbl, testq, jZ
    if (i + 4 < lines.size()) {
      const std::string &l0 = lines[i];     // cmpq
      const std::string &l1 = lines[i + 1]; // setCC %al
      const std::string &l2 = lines[i + 2]; // movzbl %al, %eax
      const std::string &l3 = lines[i + 3]; // testq %rax, %rax
      const std::string &l4 = lines[i + 4]; // jz/jnz label
      // trim para robustez (optimizeAsm pode reemitir com/sem espaÃ§os)
      auto trim = [](const std::string &s) {
        size_t i = 0;
        while (i < s.size() && (s[i] == ' ' || s[i] == '\t'))
          i++;
        return s.substr(i);
      };
      std::string t0 = trim(l0), t1 = trim(l1), t2 = trim(l2), t3 = trim(l3),
                  t4 = trim(l4);
      // Basic check: l0 cmpq/comisd, l1 set, l2 movzbl, l3 testq, l4 j
      if (t0.size() >= 4 && t1.size() >= 3 && t2.size() >= 6 &&
          t3.size() >= 5 && t4.size() >= 1) {
        if ((t0.rfind("cmpq", 0) == 0 || t0.rfind("cmpl", 0) == 0 ||
             t0.rfind("comisd", 0) == 0 || t0.rfind("comiss", 0) == 0 ||
             t0.rfind("ucomisd", 0) == 0 || t0.rfind("ucomiss", 0) == 0) &&
            t1.rfind("set", 0) == 0 && t2.rfind("movzbl", 0) == 0 &&
            t3.rfind("testq", 0) == 0 && t4[0] == 'j') {
          // Extract set condition from t1 (e.g., "setl %al" â†’ "l")
          std::string setAfter = t1.substr(3); // "l %al"
          size_t setStart = setAfter.find_first_not_of(' ');
          std::string setCond = setAfter.substr(setStart);
          size_t setEnd = setCond.find_first_of(' ');
          if (setEnd != std::string::npos)
            setCond = setCond.substr(0, setEnd);

          // Extract jump condition and target from t4 (e.g., "jz .label")
          size_t jumpIdx = t4.find_first_of(" \t");
          std::string jumpOp = t4.substr(0, jumpIdx); // "jz" or "jnz"
          std::string jumpTarget =
              (jumpIdx != std::string::npos) ? t4.substr(jumpIdx + 1) : "";

          // Get the equivalent jump condition for the set condition
          std::string equivJump = setCondToJump(setCond);
          if (equivJump.empty()) {
            // Unknown condition â€” leave the lines as-is
            result.push_back(std::move(lines[i]));
            continue;
          }

          // je == jz, jne == jnz (aliases apÃ³s testq)
          if (jumpOp == "je")
            jumpOp = "jz";
          if (jumpOp == "jne")
            jumpOp = "jnz";
          // Determine the correct folded jump
          std::string foldedJump;
          if (jumpOp == "jz") {
            // jz = jump if CC is false â†’ invert the condition
            std::string invCond = invertCond(equivJump);
            if (!invCond.empty())
              foldedJump = "j" + invCond + " " + jumpTarget;
            else
              foldedJump = jumpOp + " " + jumpTarget; // fallback
          } else if (jumpOp == "jnz") {
            // jnz = jump if CC is true â†’ keep the condition
            foldedJump = "j" + equivJump + " " + jumpTarget;
          } else {
            // Unknown jump opcode â€” leave as-is (don't fold)
            result.push_back(std::move(lines[i]));
            continue;
          }

          // Keep the cmp (t0) â€” it sets the flags we need
          result.push_back(t0);
          result.push_back(foldedJump);
          i += 4; // skip the 4 folded lines (cmpq already handled via push)
          continue;
        }
      }
    }
    result.push_back(std::move(lines[i]));
  }
  lines = std::move(result);
}

std::string Codegen::foldSetccJump(const std::string &text) {
  std::vector<std::string> lines;
  splitLinesFast(text, lines);
  foldSetccJumpInPlace(lines);
  return joinLinesFast(lines);
}

void Codegen::peepholeX64InPlace(std::vector<std::string> &lines) {
  auto startsWith = [](std::string_view s, std::string_view pref) -> bool {
    return s.size() >= pref.size() && s.compare(0, pref.size(), pref) == 0;
  };
  auto trimStart = [](std::string_view s) -> std::string_view {
    size_t i = 0;
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t'))
      i++;
    return s.substr(i);
  };
  auto trim = [](std::string_view s) -> std::string_view {
    size_t l = 0, r = s.size();
    while (l < r && (s[l] == ' ' || s[l] == '\t'))
      l++;
    while (l < r && (s[r - 1] == ' ' || s[r - 1] == '\t'))
      r--;
    return s.substr(l, r - l);
  };
  struct Op {
    std::string_view mnem;
    std::string_view a;
    std::string_view b;
    std::string_view c;
    bool hasB = false;
    bool hasC = false;
  };
  auto parse = [&](std::string_view line, Op &op) -> bool {
    std::string_view t = trimStart(line);
    if (t.empty() || t[0] == '#' || t[0] == '.')
      return false;
    if (t.back() == ':')
      return false;
    size_t sp = t.find_first_of(" \t");
    if (sp == std::string_view::npos) {
      op.mnem = t;
      op.a = {};
      op.b = {};
      op.c = {};
      op.hasB = false;
      op.hasC = false;
      return true;
    }
    op.mnem = t.substr(0, sp);
    std::string_view rest = trim(t.substr(sp + 1));
    if (rest.empty()) {
      op.a = {};
      op.b = {};
      op.c = {};
      op.hasB = false;
      op.hasC = false;
      return true;
    }

    // Separa operandos por vírgula FORA de parênteses (suporta operandos de memória
    // indexados como disp(base, index, scale))
    std::string_view ops[3];
    int opCount = 0;
    int parenDepth = 0;
    size_t start = 0;
    for (size_t k = 0; k < rest.size(); ++k) {
      char ch = rest[k];
      if (ch == '(') {
        parenDepth++;
      } else if (ch == ')') {
        if (parenDepth > 0) parenDepth--;
      } else if (ch == ',' && parenDepth == 0) {
        if (opCount < 3) {
          ops[opCount++] = trim(rest.substr(start, k - start));
        }
        start = k + 1;
      }
    }
    if (opCount < 3) {
      ops[opCount++] = trim(rest.substr(start));
    }

    if (opCount == 1) {
      op.a = ops[0];
      op.b = {};
      op.c = {};
      op.hasB = false;
      op.hasC = false;
    } else if (opCount == 2) {
      op.a = ops[0];
      op.b = ops[1];
      op.c = {};
      op.hasB = true;
      op.hasC = false;
    } else if (opCount >= 3) {
      op.a = ops[0];
      op.b = ops[1];
      op.c = ops[2];
      op.hasB = true;
      op.hasC = true;
    } else {
      op.a = {};
      op.b = {};
      op.c = {};
      op.hasB = false;
      op.hasC = false;
    }
    return true;
  };
  auto isReg = [](std::string_view s) -> bool {
    return s.size() >= 2 && s[0] == '%';
  };
  auto isMem = [](std::string_view s) -> bool {
    return !s.empty() && s.back() == ')';
  };
  auto isDerefOf = [](std::string_view mem, std::string_view reg) -> bool {
    return mem.size() == reg.size() + 2 && mem.front() == '(' && mem.back() == ')' &&
           mem.compare(1, reg.size(), reg) == 0;
  };
  auto isControl = [](std::string_view m) -> bool {
    if (m.empty())
      return true;
    if (m[0] == 'j' || m == "call" || m == "callq" || m == "ret" || m == "retq")
      return true;
    return false;
  };

  auto regId = [](std::string_view r) -> int {
    if (r.size() < 3 || r[0] != '%') return -1;
    char c1 = r[1];
    if (c1 == 'r') {
      char c2 = r[2];
      if (c2 >= '0' && c2 <= '9') {
        if (c2 == '8' && (r.size() == 3 || (r.size() == 4 && (r[3] == 'd' || r[3] == 'w' || r[3] == 'b')))) return 8;
        if (c2 == '9' && (r.size() == 3 || (r.size() == 4 && (r[3] == 'd' || r[3] == 'w' || r[3] == 'b')))) return 9;
        if (c2 == '1' && r.size() >= 4 && r[3] >= '0' && r[3] <= '5' &&
            (r.size() == 4 || (r.size() == 5 && (r[4] == 'd' || r[4] == 'w' || r[4] == 'b')))) {
          return 10 + (r[3] - '0');
        }
        return -1;
      }
      if (r == "%rax") return 0;
      if (r == "%rbx") return 1;
      if (r == "%rcx") return 2;
      if (r == "%rdx") return 3;
      if (r == "%rsi") return 4;
      if (r == "%rdi") return 5;
      if (r == "%rbp") return 6;
      if (r == "%rsp") return 7;
      return -1;
    }
    if (c1 == 'e') {
      if (r == "%eax") return 0;
      if (r == "%ebx") return 1;
      if (r == "%ecx") return 2;
      if (r == "%edx") return 3;
      if (r == "%esi") return 4;
      if (r == "%edi") return 5;
      if (r == "%ebp") return 6;
      if (r == "%esp") return 7;
      return -1;
    }
    if (c1 == 'x' || c1 == 'y') {
      if (r.size() >= 5 && r[2] == 'm' && r[3] == 'm') {
        int idx = 0;
        for (size_t k = 4; k < r.size(); k++) {
          if (r[k] < '0' || r[k] > '9') return -1;
          idx = idx * 10 + (r[k] - '0');
        }
        if (idx >= 0 && idx < 16) return 16 + idx;
      }
      return -1;
    }
    if (r == "%ax" || r == "%al" || r == "%ah") return 0;
    if (r == "%bx" || r == "%bl" || r == "%bh") return 1;
    if (r == "%cx" || r == "%cl" || r == "%ch") return 2;
    if (r == "%dx" || r == "%dl" || r == "%dh") return 3;
    if (r == "%si" || r == "%sil") return 4;
    if (r == "%di" || r == "%dil") return 5;
    if (r == "%bp" || r == "%bpl") return 6;
    if (r == "%sp" || r == "%spl") return 7;
    return -1;
  };

  auto sameReg = [&](std::string_view a, std::string_view b) -> bool {
    if (a == b) return true;
    int idA = regId(a);
    int idB = regId(b);
    if (idA != -1 && idB != -1) return idA == idB;
    return false;
  };

  auto rootRegName = [](int id) -> std::string_view {
    static constexpr std::string_view roots[] = {
      "%rax", "%rbx", "%rcx", "%rdx", "%rsi", "%rdi", "%rbp", "%rsp",
      "%r8",  "%r9",  "%r10", "%r11", "%r12", "%r13", "%r14", "%r15"
    };
    if (id >= 0 && id < 16) return roots[id];
    return {};
  };

  auto memUsesReg = [&](std::string_view mem, std::string_view r) -> bool {
    if (!isMem(mem)) return false;
    int id = regId(r);
    if (id >= 0 && id < 16) {
      return mem.find(rootRegName(id)) != std::string_view::npos;
    }
    return mem.find(r) != std::string_view::npos;
  };

  // Registradores lidos/escritos por instrução com resolução de aliases
  auto readsReg = [&](const Op &op, std::string_view r) -> bool {
    if (!isReg(r))
      return false;
    int targetId = regId(r);
    std::string_view m = op.mnem;

    // Leituras implícitas
    if (m == "cqto" || m == "cqo" || m == "cdq" || m == "cltd") {
      if (targetId == 0) return true; // lê RAX
    }
    if (m == "idivq" || m == "divq" || m == "idivl" || m == "divl") {
      if (targetId == 0 || targetId == 3) return true; // lê RAX e RDX
    }
    if (!op.hasB && (m == "imulq" || m == "imull")) {
      if (targetId == 0) return true; // lê RAX
    }
    if (m == "pushq" || m == "push" || m == "popq" || m == "pop") {
      if (targetId == 7) return true; // lê RSP
    }
    if (m == "rep" || startsWith(m, "stos") || startsWith(m, "movs")) {
      // BUG-V2-042: rep stos*/movs* lê implicitamente RAX/RCX/RSI/RDI
      if (targetId == 0 || targetId == 2 || targetId == 4 || targetId == 5) return true;
    }

    // Mov e Lea: não leem destino se for registrador
    if (m == "movq" || m == "movsd" || m == "movl" || m == "movaps" ||
        m == "movapd" || m == "movups" || m == "movupd" || m == "movss" ||
        m == "movb" || m == "movw" || m == "movzbl" || m == "movzbq" ||
        m == "movzwl" || m == "movzwq" || m == "movslq" || m == "movsbq" ||
        m == "movswq" || m == "movsbl" || m == "leaq" || m == "lea") {
      if (!op.hasB)
        return false;
      if (isReg(op.a) && sameReg(op.a, r))
        return true;
      if (isMem(op.a) && memUsesReg(op.a, r))
        return true;
      if (isMem(op.b) && memUsesReg(op.b, r))
        return true;
      return false;
    }

    // Comparações e Testes
    if (m == "cmpq" || m == "cmp" || m == "cmpl" || m == "cmpw" || m == "cmpb" ||
        m == "testq" || m == "test" || m == "testl" || m == "testw" || m == "testb" ||
        m == "comisd" || m == "ucomisd" || m == "comiss" || m == "ucomiss") {
      if (isReg(op.a) && sameReg(op.a, r))
        return true;
      if (isMem(op.a) && memUsesReg(op.a, r))
        return true;
      if (op.hasB && isReg(op.b) && sameReg(op.b, r))
        return true;
      if (op.hasB && isMem(op.b) && memUsesReg(op.b, r))
        return true;
      return false;
    }

    // Instruções de 1 operando
    if (!op.hasB) {
      if (startsWith(m, "set") || startsWith(m, "pop"))
        return false; // set* e pop não leem o registrador destino
      if (isReg(op.a) && sameReg(op.a, r))
        return true;
      if (isMem(op.a) && memUsesReg(op.a, r))
        return true;
      return false;
    }

    // Instruções de 3 operandos (ex: imulq $imm, %src, %dst)
    if (op.hasC) {
      if (isReg(op.a) && sameReg(op.a, r)) return true;
      if (isMem(op.a) && memUsesReg(op.a, r)) return true;
      if (isReg(op.b) && sameReg(op.b, r)) return true;
      if (isMem(op.b) && memUsesReg(op.b, r)) return true;
      if (isMem(op.c) && memUsesReg(op.c, r)) return true;
      return false;
    }

    // ALU de 2 operandos lê ambos (add/sub/imul/and/or/xor/shl...)
    if (isReg(op.a) && sameReg(op.a, r))
      return true;
    if (isMem(op.a) && memUsesReg(op.a, r))
      return true;
    if (isReg(op.b) && sameReg(op.b, r))
      return true;
    if (isMem(op.b) && memUsesReg(op.b, r))
      return true;
    return false;
  };

  auto writesReg = [&](const Op &op, std::string_view r) -> bool {
    if (!isReg(r))
      return false;
    int targetId = regId(r);
    std::string_view m = op.mnem;

    // Comparações e testes nunca escrevem registradores
    if (m == "cmpq" || m == "cmp" || m == "cmpl" || m == "cmpw" || m == "cmpb" ||
        m == "testq" || m == "test" || m == "testl" || m == "testw" || m == "testb" ||
        m == "comisd" || m == "ucomisd" || m == "comiss" || m == "ucomiss")
      return false;

    // Escritas implícitas
    if (m == "cqto" || m == "cqo" || m == "cdq" || m == "cltd" || m == "cwd") {
      return targetId == 3; // escreve RDX
    }
    if (m == "idivq" || m == "divq" || m == "idivl" || m == "divl") {
      return targetId == 0 || targetId == 3; // escreve RAX e RDX
    }
    if (!op.hasB && (m == "imulq" || m == "imull")) {
      return targetId == 0 || targetId == 3; // 1-op imul escreve RAX e RDX
    }
    if (m == "pushq" || m == "push" || m == "popq" || m == "pop") {
      if (targetId == 7) return true; // escreve RSP
    }
    if (m == "rep" || startsWith(m, "stos") || startsWith(m, "movs")) {
      // BUG-V2-042: rep stos*/movs* avança RDI/RSI e zera RCX
      if (targetId == 2 || targetId == 4 || targetId == 5) return true;
    }

    // Instruções de 3 operandos (ex: imulq $imm, %src, %dst): destino é op.c
    if (op.hasC && isReg(op.c)) {
      return sameReg(op.c, r);
    }

    // Instruções de 2 operandos: destino é op.b
    if (op.hasB && !op.hasC && isReg(op.b)) {
      return sameReg(op.b, r);
    }

    // Instruções de 1 operando que escrevem em op.a
    if (!op.hasB && isReg(op.a)) {
      if (startsWith(m, "inc") || startsWith(m, "dec") ||
          startsWith(m, "not") || startsWith(m, "neg") ||
          startsWith(m, "pop") || startsWith(m, "set")) {
        return sameReg(op.a, r);
      }
    }

    return false;
  };
  auto writesMem = [&](const Op &op, std::string_view mem) -> bool {
    if (!isMem(mem))
      return false;
    std::string_view m = op.mnem;
    // BUG-V2-042: rep stos*/movs* escreve em endereço dinâmico (%rdi)
    if (m == "rep" || startsWith(m, "stos") || startsWith(m, "movs"))
      return true;
    // Comparações e testes nunca escrevem memória
    if (startsWith(m, "cmp") || startsWith(m, "test") ||
        startsWith(m, "comis") || startsWith(m, "ucomis"))
      return false;
    if (op.hasC && isMem(op.c))
      return true;
    if (op.hasB && !op.hasC && isMem(op.b))
      return true;
    if (!op.hasB && isMem(op.a)) {
      if (startsWith(m, "inc") || startsWith(m, "dec") ||
          startsWith(m, "not") || startsWith(m, "neg") ||
          startsWith(m, "pop") || startsWith(m, "stos"))
        return true;
    }
    return false;
  };
  auto touchesRsp = [&](const Op &op) -> bool {
    return readsReg(op, "%rsp") || writesReg(op, "%rsp");
  };
  // Parser rápido de imediato $N (sem heap alloc nem std::stoll/try-catch)
  auto parseImmI64 = [](std::string_view s, long long &outVal) -> bool {
    if (s.size() < 2 || s[0] != '$') return false;
    size_t pos = 1;
    bool neg = false;
    if (s[pos] == '-') { neg = true; pos++; }
    else if (s[pos] == '+') { pos++; }
    if (pos >= s.size()) return false;
    unsigned long long acc = 0;
    if (pos + 2 <= s.size() && s[pos] == '0' && (s[pos + 1] == 'x' || s[pos + 1] == 'X')) {
      pos += 2;
      if (pos >= s.size()) return false;
      for (; pos < s.size(); pos++) {
        char ch = s[pos];
        unsigned d = 0;
        if (ch >= '0' && ch <= '9') d = (unsigned)(ch - '0');
        else if (ch >= 'a' && ch <= 'f') d = 10u + (unsigned)(ch - 'a');
        else if (ch >= 'A' && ch <= 'F') d = 10u + (unsigned)(ch - 'A');
        else return false;
        if (acc > (0xFFFFFFFFFFFFFFFFULL >> 4)) return false;
        acc = (acc << 4) | d;
      }
    } else {
      for (; pos < s.size(); pos++) {
        char ch = s[pos];
        if (ch < '0' || ch > '9') return false;
        unsigned d = (unsigned)(ch - '0');
        if (acc > (9223372036854775807ULL - d) / 10ULL) {
          if (!(neg && acc == 922337203685477580ULL && d == 8)) return false;
        }
        acc = acc * 10ULL + d;
      }
    }
    outVal = neg ? -(long long)acc : (long long)acc;
    return true;
  };
  // Imediato cabe em instr. ALU com imm (imm32 sign-extended)? Formas como
  // $1099511628211 (FNV prime do Hash) NÃO são encodáveis — sem o gate, o
  // GAS quebra com "operand type mismatch for `imul'".
  auto fitsI32 = [&](std::string_view s) -> bool {
    long long v = 0;
    if (!parseImmI64(s, v)) return false;
    return v >= -2147483648LL && v <= 2147483647LL;
  };

  auto isLabelOrDir = [&](std::string_view line) -> bool {
    std::string_view t = trimStart(line);
    if (t.empty() || t[0] == '#') return false;
    return t.back() == ':' || t[0] == '.';
  };

  std::vector<uint8_t> drop(lines.size(), 0);
  for (size_t i = 0; i < lines.size(); i++) {
    if (drop[i])
      continue;
    Op o;
    if (!parse(lines[i], o))
      continue;
    // R0: jmp LBL seguido imediatamente por outro jmp LBL ou pelo próprio LBL:
    if (o.mnem == "jmp" && !o.hasB && !o.a.empty()) {
      for (size_t j = i + 1; j < lines.size(); j++) {
        if (drop[j]) continue;
        std::string_view tj = trim(lines[j]);
        if (tj.empty() || tj[0] == '#') continue;
        if ((tj.size() == o.a.size() + 1 && tj.back() == ':' && tj.compare(0, o.a.size(), o.a) == 0) ||
            (tj.size() == o.a.size() + 4 && startsWith(tj, "jmp ") && tj.compare(4, o.a.size(), o.a) == 0)) {
          drop[i] = 1;
        }
        break;
      }
      if (drop[i]) continue;
    }
    // R0b: addq $N, %rsp seguido (até 6 instrs sem uso de %rsp) por subq $N, %rsp → cancela ambos
    if (o.mnem == "addq" && o.hasB && !o.hasC && o.b == "%rsp" && !o.a.empty() && o.a[0] == '$') {
      int steps = 0;
      for (size_t j = i + 1; j < lines.size() && steps < 6; j++) {
        if (drop[j]) continue;
        std::string_view tj = trimStart(lines[j]);
        if (tj.empty() || tj[0] == '#') continue;
        if (isLabelOrDir(lines[j])) break;
        Op p;
        if (!parse(lines[j], p)) break;
        if (p.mnem == "subq" && p.hasB && !p.hasC && p.b == "%rsp" && p.a == o.a) {
          drop[i] = 1;
          drop[j] = 1;
          break;
        }
        if (isControl(p.mnem) || p.mnem == "leave" || touchesRsp(p) ||
            lines[j].find("rsp") != std::string::npos ||
            lines[j].find("esp") != std::string::npos ||
            p.mnem == "rep") {
          break;
        }
        steps++;
      }
      if (drop[i]) continue;
    }
    // R0c: combina subq $A, %rsp + subq $B, %rsp (ou addq + addq) consecutivos
    if ((o.mnem == "subq" || o.mnem == "addq") && o.hasB && !o.hasC && o.b == "%rsp" &&
        !o.a.empty() && o.a[0] == '$') {
      for (size_t j = i + 1; j < lines.size(); j++) {
        if (drop[j]) continue;
        std::string_view tj = trimStart(lines[j]);
        if (tj.empty() || tj[0] == '#') continue;
        if (isLabelOrDir(lines[j])) break;
        Op p;
        if (parse(lines[j], p) && p.mnem == o.mnem && p.hasB && !p.hasC &&
            p.b == "%rsp" && !p.a.empty() && p.a[0] == '$') {
          long long va = 0, vb = 0;
          if (parseImmI64(o.a, va) && parseImmI64(p.a, vb) &&
              va > 0 && vb > 0 && va + vb <= 2147483647LL) {
            std::string rep;
            rep.reserve(24);
            rep += "  ";
            rep += o.mnem;
            rep += " $";
            rep += std::to_string(va + vb);
            rep += ", %rsp";
            lines[j] = std::move(rep);
            drop[i] = 1;
          }
        }
        break;
      }
      if (drop[i]) continue;
    }
    // R9: movq $IMM, %rA (ou xorl %eXX, %eXX) + movq %rA, MEM/REG (com %rA morto depois)
    //     → movq $IMM, MEM/REG diretamente.
    if ((o.mnem == "movq" && o.hasB && !o.hasC && fitsI32(o.a) && isReg(o.b) &&
         regId(o.b) >= 0 && regId(o.b) < 16 && !sameReg(o.b, "%rsp") && !sameReg(o.b, "%rbp")) ||
        (o.mnem == "xorl" && o.hasB && !o.hasC && isReg(o.a) && o.a == o.b &&
         regId(o.a) >= 0 && regId(o.a) < 16 && !sameReg(o.a, "%rsp") && !sameReg(o.a, "%rbp"))) {
      bool fromXor = (o.mnem == "xorl");
      std::string_view immStr = fromXor ? std::string_view("$0") : o.a;
      std::string_view regStr = fromXor ? rootRegName(regId(o.a)) : o.b;
      size_t nextJ = i + 1;
      while (nextJ < lines.size()) {
        if (!drop[nextJ]) {
          std::string_view tn = trimStart(lines[nextJ]);
          if (!tn.empty() && tn[0] != '#') break;
        }
        nextJ++;
      }
      if (nextJ < lines.size() && !isLabelOrDir(lines[nextJ])) {
        Op p;
        if (parse(lines[nextJ], p) && p.mnem == "movq" && p.hasB && !p.hasC && p.a == regStr &&
            ((isMem(p.b) && !memUsesReg(p.b, regStr)) ||
             (isReg(p.b) && p.b != regStr && regId(p.b) >= 0 && regId(p.b) < 16))) {
          bool regDead = false;
          bool flagsClobbered = !fromXor;
          for (size_t k = nextJ + 1; k < lines.size() && k < nextJ + 12; k++) {
            if (drop[k]) continue;
            if (isLabelOrDir(lines[k])) break;
            Op q;
            if (!parse(lines[k], q)) continue;
            if (!flagsClobbered) {
              if ((q.mnem[0] == 'j' && q.mnem != "jmp") ||
                  startsWith(q.mnem, "set") || startsWith(q.mnem, "cmov") ||
                  startsWith(q.mnem, "adc") || startsWith(q.mnem, "sbb")) {
                break;
              }
              if (startsWith(q.mnem, "cmp") || startsWith(q.mnem, "test") ||
                  startsWith(q.mnem, "comis") || startsWith(q.mnem, "ucomis") ||
                  startsWith(q.mnem, "add") || startsWith(q.mnem, "sub") ||
                  startsWith(q.mnem, "xor") || startsWith(q.mnem, "and") ||
                  startsWith(q.mnem, "or")) {
                flagsClobbered = true;
              }
            }
            if (q.mnem == "call" || q.mnem == "callq" || q.mnem == "ret" ||
                q.mnem == "retq" || q.mnem == "jmp" || q.mnem == "leave" ||
                q.mnem == "rep") {
              break;
            }
            if (q.mnem[0] == 'j') {
              if (!startsWith(q.a, ".Lnull_fail")) break;
              continue;
            }
            if (readsReg(q, regStr)) break;
            if (writesReg(q, regStr)) {
              if (q.mnem == "movq" || q.mnem == "movl" || q.mnem == "leaq" ||
                  q.mnem == "movslq" || q.mnem == "movzbq" || q.mnem == "movzbl" ||
                  q.mnem == "cvtsd2siq" || q.mnem == "xorl") {
                regDead = true;
              }
              break;
            }
          }
          if (regDead && (flagsClobbered || !fromXor)) {
            std::string rep;
            rep.reserve(9 + immStr.size() + p.b.size());
            rep += "  movq ";
            rep += immStr;
            rep += ", ";
            rep += p.b;
            lines[nextJ] = std::move(rep);
            drop[i] = 1;
            continue;
          }
        }
      }
    }
    // R1: self-move. `movl %eax, %eax` NAO e no-op: a forma de 32 bits zera
    // os bits altos de %rax (zero-extensao). E justamente o que o codegen
    // usa para truncar UInt<32>; apagar a instrucao reintroduzia o bug de
    // `u32 x = a << 26` guardar 58 bits no slot de 64 bits.
    if ((o.mnem == "movq" || o.mnem == "movsd") && o.hasB && !o.hasC && o.a == o.b) {
      drop[i] = 1;
      continue;
    }
    // R3: movq $I, %rcx + op %rcx, %rax → op $I, %rax.
    if (o.mnem == "movq" && o.hasB && !o.hasC && !isReg(o.a) && fitsI32(o.a) && o.b == "%rcx") {
      for (size_t j = i + 1; j < lines.size() && j < i + 6; j++) {
        Op p;
        if (!parse(lines[j], p))
          continue; // comentário: atravessa
        if (isControl(p.mnem))
          break;
        if (!p.hasB) {
          if (readsReg(p, "%rcx") || writesReg(p, "%rcx"))
            break;
          continue;
        }
        bool foldable =
            (p.mnem == "addq" || p.mnem == "subq" || p.mnem == "andq" ||
             p.mnem == "orq" || p.mnem == "xorq" || p.mnem == "imulq") &&
            p.a == "%rcx" && isReg(p.b);
        if (foldable) {
          bool rcxLive = false;
          for (size_t k = j + 1; k < lines.size() && k < j + 8; k++) {
            Op q;
            if (!parse(lines[k], q))
              continue; // comentário: atravessa
            if (isControl(q.mnem))
              break; // barreira
            if (writesReg(q, "%rcx"))
              break; // redefinido: morreu aqui
            if (readsReg(q, "%rcx")) {
              rcxLive = true;
              break;
            }
          }
          if (rcxLive)
            break; // não dobra, mantém o mov
          std::string rep;
          rep.reserve(5 + p.mnem.size() + o.a.size() + p.b.size());
          rep += "  ";
          rep += p.mnem;
          rep += ' ';
          rep += o.a;
          rep += ", ";
          rep += p.b;
          lines[j] = std::move(rep);
          drop[i] = 1;
        }
        break;
      }
      continue;
    }
    // R4: leaq MEM, %r ... mov SRC, (%r) → mov SRC, MEM.
    if ((o.mnem == "leaq" || o.mnem == "lea") && o.hasB && !o.hasC && isMem(o.a) &&
        isReg(o.b)) {
      std::string_view mem = o.a, reg = o.b;
      if (memUsesReg(mem, reg) || mem.find(',') != std::string_view::npos)
        continue;
      bool cursorMoves = false;
      for (size_t j = i + 1; j < lines.size() && j < i + 12; j++) {
        Op p;
        if (!parse(lines[j], p))
          continue;
        if (isControl(p.mnem) && p.mnem != "jne" && p.mnem != "jnz" &&
            p.mnem != "jmp")
          break;
        if (p.hasB && !p.hasC && p.b == reg &&
            (p.mnem == "addq" || p.mnem == "subq" || p.mnem == "add" ||
             p.mnem == "sub" || p.mnem == "leaq" || p.mnem == "lea" ||
             p.mnem == "inc" || p.mnem == "incq" || p.mnem == "dec" ||
             p.mnem == "decq")) {
          cursorMoves = true;
          break;
        }
        if (p.hasB && !p.hasC && p.b == reg && p.mnem != "movq" && p.mnem != "mov" &&
            p.mnem != "movl" && p.mnem != "movsd") {
          cursorMoves = true;
          break;
        }
        if (p.hasB && !p.hasC && isDerefOf(p.b, reg) &&
            (p.mnem == "addq" || p.mnem == "subq")) {
          cursorMoves = true;
          break;
        }
      }
      if (cursorMoves)
        continue; // R4 nao se aplica
      for (size_t j = i + 1; j < lines.size() && j < i + 12; j++) {
        Op p;
        if (!parse(lines[j], p))
          continue;
        if (isControl(p.mnem) || writesReg(p, "%rsp"))
          break;
        bool baseModified = false;
        for (int id = 0; id < 16; id++) {
          std::string_view br = rootRegName(id);
          if (memUsesReg(mem, br) && writesReg(p, br)) {
            baseModified = true;
            break;
          }
        }
        if (baseModified) break;
        if (readsReg(p, reg) || writesReg(p, reg)) {
          if (p.hasB && !p.hasC && isMem(p.b) && isDerefOf(p.b, reg) &&
              (p.mnem == "movq" || p.mnem == "movsd" || p.mnem == "movl" ||
               p.mnem == "movss")) {
            std::string rep;
            rep.reserve(5 + p.mnem.size() + p.a.size() + mem.size());
            rep += "  ";
            rep += p.mnem;
            rep += ' ';
            rep += p.a;
            rep += ", ";
            rep += mem;
            lines[j] = std::move(rep);
          }
          break;
        }
      }
      continue;
    }
    // R5: mov MEM, %r ... mov MEM, %r (reload redundante) → deleta o 2º.
    if ((o.mnem == "movq" || o.mnem == "movsd" || o.mnem == "movl" ||
         o.mnem == "movss") &&
        o.hasB && !o.hasC && isMem(o.a) && isReg(o.b) && !memUsesReg(o.a, o.b)) {
      std::string_view mem = o.a, reg = o.b;
      for (size_t j = i + 1; j < lines.size() && j < i + 12; j++) {
        if (drop[j]) continue;
        if (isLabelOrDir(lines[j])) break;
        Op p;
        if (!parse(lines[j], p))
          continue;
        if (isControl(p.mnem) || writesReg(p, "%rsp"))
          break;
        if (p.hasB && !p.hasC && p.mnem == o.mnem && p.a == mem && p.b == reg) {
          drop[j] = 1;
          continue;
        }
        if (writesReg(p, reg))
          break;
        if (writesMem(p, mem))
          break;
        bool baseModified = false;
        for (int id = 0; id < 16; id++) {
          std::string_view br = rootRegName(id);
          if (memUsesReg(mem, br) && writesReg(p, br)) {
            baseModified = true;
            break;
          }
        }
        if (baseModified) break;
      }
    }
    // R5b: mov %r, MEM ... mov MEM, %r (store seguido de reload do mesmo slot) → deleta o reload.
    if ((o.mnem == "movq" || o.mnem == "movsd") && o.hasB && !o.hasC && isReg(o.a) && isMem(o.b)) {
      std::string_view reg = o.a, mem = o.b;
      for (size_t j = i + 1; j < lines.size() && j < i + 10; j++) {
        if (drop[j]) continue;
        if (isLabelOrDir(lines[j])) break;
        Op p;
        if (!parse(lines[j], p)) continue;
        if (isControl(p.mnem) || writesReg(p, "%rsp")) break;
        if (p.hasB && !p.hasC && p.mnem == o.mnem && p.a == mem && p.b == reg) {
          drop[j] = 1;
          continue;
        }
        if (p.hasB && !p.hasC && p.mnem == o.mnem && p.a == mem && isReg(p.b) && p.b != reg) {
          bool stopAfter = memUsesReg(mem, p.b);
          std::string rep;
          rep.reserve(5 + p.mnem.size() + reg.size() + p.b.size());
          rep += "  ";
          rep += p.mnem;
          rep += ' ';
          rep += reg;
          rep += ", ";
          rep += p.b;
          lines[j] = std::move(rep);
          if (stopAfter) break;
          continue;
        }
        if (writesReg(p, reg) || writesMem(p, mem)) break;
        bool baseModified = false;
        for (int id = 0; id < 16; id++) {
          std::string_view br = rootRegName(id);
          if (memUsesReg(mem, br) && writesReg(p, br)) {
            baseModified = true;
            break;
          }
        }
        if (baseModified) break;
      }
      continue;
    }
    // R6 & R7: mov REG_A, REG_B ...
    if ((o.mnem == "movq" || o.mnem == "movsd" || o.mnem == "movl" ||
         o.mnem == "movss") &&
        o.hasB && !o.hasC && isReg(o.a) && isReg(o.b) && o.a != o.b) {
      std::string_view regA = o.a, regB = o.b;
      for (size_t j = i + 1; j < lines.size() && j < i + 6; j++) {
        if (drop[j]) continue;
        if (isLabelOrDir(lines[j])) break;
        Op p;
        if (!parse(lines[j], p))
          continue;
        if (isControl(p.mnem) || writesReg(p, "%rsp"))
          break;
        if (p.hasB && !p.hasC && (p.mnem == o.mnem) && p.a == regB && p.b == regA) {
          drop[j] = 1;
          continue;
        }
        if (j <= i + 3 && p.hasB && !p.hasC && p.mnem == o.mnem && p.a == regB && isMem(p.b) &&
            (o.mnem == "movsd" || o.mnem == "movq" || o.mnem == "movl")) {
          std::string rep;
          rep.reserve(5 + p.mnem.size() + regA.size() + p.b.size());
          rep += "  ";
          rep += p.mnem;
          rep += ' ';
          rep += regA;
          rep += ", ";
          rep += p.b;
          lines[j] = std::move(rep);
          break;
        }
        if (writesReg(p, regA) || writesReg(p, regB))
          break;
      }
      // R8b: cópia morta de registrador (movq/movsd %rA, %rB onde %rB é sobrescrito antes de ser lido)
      if ((o.mnem == "movq" || o.mnem == "movsd") &&
          !sameReg(regB, "%rsp") && !sameReg(regB, "%rbp")) {
        bool dstDead = false;
        for (size_t k = i + 1; k < lines.size() && k < i + 12; k++) {
          if (drop[k]) continue;
          if (isLabelOrDir(lines[k])) break;
          Op q;
          if (!parse(lines[k], q)) continue;
          if (q.mnem == "call" || q.mnem == "callq" || q.mnem == "ret" ||
              q.mnem == "retq" || q.mnem == "jmp" || q.mnem == "leave" ||
              q.mnem == "rep") {
            break;
          }
          if (q.mnem[0] == 'j') {
            if (!startsWith(q.a, ".Lnull_fail")) break;
            continue;
          }
          if (readsReg(q, regB)) break;
          if (writesReg(q, regB)) {
            if (q.mnem == "movq" || q.mnem == "movsd" || q.mnem == "movl" ||
                q.mnem == "movss" || q.mnem == "leaq" || q.mnem == "movslq" ||
                q.mnem == "movzbq" || q.mnem == "movzbl" || q.mnem == "cvtsi2sdq" ||
                q.mnem == "cvtsd2siq" || q.mnem == "cvtss2sd" || q.mnem == "cvtsd2ss") {
              dstDead = true;
            }
            break;
          }
        }
        if (dstDead) {
          drop[i] = 1;
        }
      }
      continue;
    }
    // R8: movq/movsd MEM, %rA seguido de movq/movsd %rA, %rB
    if ((o.mnem == "movq" || o.mnem == "movsd" || o.mnem == "movl" || o.mnem == "movss") &&
        o.hasB && !o.hasC && isMem(o.a) && isReg(o.b)) {
      size_t nextJ = i + 1;
      while (nextJ < lines.size()) {
        if (!drop[nextJ]) {
          std::string_view tn = trimStart(lines[nextJ]);
          if (!tn.empty() && tn[0] != '#') break;
        }
        nextJ++;
      }
      if (nextJ < lines.size() && !isLabelOrDir(lines[nextJ])) {
        Op p;
        if (parse(lines[nextJ], p) && p.hasB && !p.hasC && p.mnem == o.mnem && p.a == o.b && isReg(p.b) && p.b != o.b) {
          std::string_view regA = o.b;
          std::string_view regB = p.b;
          bool regADead = false;
          for (size_t k = nextJ + 1; k < lines.size() && k < nextJ + 15; k++) {
            if (drop[k]) continue;
            if (isLabelOrDir(lines[k])) break;
            Op q;
            if (!parse(lines[k], q)) continue;
            if (q.mnem == "call" || q.mnem == "callq" || q.mnem == "ret" || q.mnem == "retq" ||
                q.mnem == "leave" || q.mnem == "rep") break;
            if (q.mnem == "jmp") break;
            if (q.mnem[0] == 'j') {
              if (!startsWith(q.a, ".Lnull_fail")) break;
              continue; // salta para panic stub em .coldText: nunca lê regA
            }
            if (readsReg(q, regA)) break;
            if (writesReg(q, regA)) {
              regADead = true;
              break;
            }
          }
          if (regADead) {
            std::string rep;
            rep.reserve(5 + o.mnem.size() + o.a.size() + regB.size());
            rep += "  ";
            rep += o.mnem;
            rep += ' ';
            rep += o.a;
            rep += ", ";
            rep += regB;
            lines[i] = std::move(rep);
            drop[nextJ] = 1;
            continue;
          }
        }
      }
    }
    // R9 (v2 CG-006): movq $0, %r -> xorl %r32, %r32 (2B vs 7B, quebra dependência)
    if (o.mnem == "movq" && o.hasB && !o.hasC && o.a == "$0" && isReg(o.b)) {
      std::string_view r32;
      if (o.b == "%rax") r32 = "%eax";
      else if (o.b == "%rcx") r32 = "%ecx";
      else if (o.b == "%rdx") r32 = "%edx";
      else if (o.b == "%rbx") r32 = "%ebx";
      else if (o.b == "%rsi") r32 = "%esi";
      else if (o.b == "%rdi") r32 = "%edi";
      else if (o.b == "%r8")  r32 = "%r8d";
      else if (o.b == "%r9")  r32 = "%r9d";
      else if (o.b == "%r10") r32 = "%r10d";
      else if (o.b == "%r11") r32 = "%r11d";
      if (!r32.empty()) {
        bool flagsUsed = false;
        for (size_t j = i + 1; j < lines.size(); j++) {
          if (drop[j]) continue;
          if (isLabelOrDir(lines[j])) break;
          Op q;
          if (!parse(lines[j], q)) continue;
          if ((q.mnem[0] == 'j' && q.mnem != "jmp") ||
              startsWith(q.mnem, "set") || startsWith(q.mnem, "cmov") ||
              startsWith(q.mnem, "adc") || startsWith(q.mnem, "sbb")) {
            flagsUsed = true;
          }
          break;
        }
        if (!flagsUsed) {
          std::string rep;
          rep.reserve(9 + r32.size() * 2);
          rep += "  xorl ";
          rep += r32;
          rep += ", ";
          rep += r32;
          lines[i] = std::move(rep);
        }
      }
    }
  }

  std::vector<std::string> clean;
  clean.reserve(lines.size());
  for (size_t i = 0; i < lines.size(); i++) {
    if (!drop[i])
      clean.push_back(std::move(lines[i]));
  }
  lines = std::move(clean);
}

std::string Codegen::peepholeX64(const std::string &text) {
  std::vector<std::string> lines;
  splitLinesFast(text, lines);
  peepholeX64InPlace(lines);
  return joinLinesFast(lines);
}



} // namespace hphl