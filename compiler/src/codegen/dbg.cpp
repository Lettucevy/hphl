// Auto-generated from codegen.cpp
#include "codegen.h"
#include "stdlib/stdbuiltins.h"
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>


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
std::string Codegen::optimizeAsm(const std::string &text) {
  auto trimStart = [](const std::string &s) -> std::string {
    size_t i = 0;
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t'))
      i++;
    return s.substr(i);
  };
  // split into lines
  std::vector<std::string> lines;
  std::string cur;
  for (char c : text) {
    if (c == '\n') {
      lines.push_back(cur);
      cur.clear();
    } else
      cur += c;
  }
  if (!cur.empty())
    lines.push_back(cur);
  // M14.4: r10 collapse DESABILITADO novamente â€” o pareamento leaq/movq-r10
  // quebrava quando instruÃ§Ãµes intermediÃ¡rias separavam o grupo (ex.: step
  // de for: store em (%r10) com r10 nunca carregado â†’ Ã­ndice de loop
  // travado). Bench mostrou ganho marginal vs risco de correÃ§Ã£o (v0.55.1 jÃ¡
  // havia desabilitado por regressÃ£o em hello). Mantido apenas dropDeadCopies.
  std::vector<std::string> res;
  for (auto &line : lines) {
    std::string t = trimStart(line);
    if (t.size() >= 7 && t.rfind("movq", 0) == 0) {
      // AT&T-aware parser: separar movq src, dst
      size_t comma = t.find(',');
      if (comma == std::string::npos) {
        res.push_back(line);
        continue;
      }
      std::string beforeComma = t.substr(0, comma);
      std::string afterComma = t.substr(comma + 1);
      // src = token após movq, dst = após vírgula
      size_t srcStart = beforeComma.find_last_of(' ');
      if (srcStart == std::string::npos) {
        res.push_back(line);
        continue;
      }
      std::string src = beforeComma.substr(srcStart + 1);
      std::string dst = afterComma;
      // remover espaços/tabs das extremidades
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
      // Coalesce: movq A,%rcx; movq %rcx,B → movq A,B
      if (src != dst && src.size() >= 2 && src[0] == '%') {
        // Check if dst is memory (contains '(') - não podemos armazenar
        // registrador em memória
        if (dst.find('(') != std::string::npos) {
          res.push_back(line);
          continue;
        }
        res.push_back("  movq " + src + ", " + dst);
      } else {
        res.push_back(line);
      }
    } else {
      res.push_back(line);
    }
  }
  // dropDeadCopies: remover movq cujo src == dst OU se destino já foi movido
  // (implementação simplificada: apenas src == dst é removido)
  std::string out;
  for (auto &l : res)
    out += l + "\n";
  return out;
}

std::string Codegen::foldSetccJump(const std::string &text) {
  // Pattern to fold:
  //   cmpq ...                   (cmpq $imm, %reg OR cmpq %reg, %reg)
  //   setCC %al                  (e.g., setl)
  //   movzbl %al, %eax           (zero-extend to rax)
  //   testq %rax, %rax
  //   jZ label                   (jz or jnz â€” jumps based on ZF after test)
  // â†’ cmpq ... / jCC' label
  //
  // Logic:
  //   testq sets ZF=1 when al==0 (i.e., when CC is FALSE)
  //   jz  jumps when ZF=1 â†’ jumps when CC is FALSE â†’ need j<NOT CC>
  //   jnz jumps when ZF=0 â†’ jumps when CC is TRUE  â†’ need j<CC>
  //
  // setCC â†’ jCC mapping:
  //   seteâ†’je, setneâ†’jne, setlâ†’jl, setleâ†’jle, setgâ†’jg, setgeâ†’jge
  // Inversion: jeâ†”jne, jlâ†”jge, jleâ†”jg

  // Split into lines
  std::vector<std::string> lines;
  std::string cur;
  for (char c : text) {
    if (c == '\n') {
      lines.push_back(cur);
      cur.clear();
    } else
      cur += c;
  }
  if (!cur.empty())
    lines.push_back(cur);

  // Mapping: setCC condition â†’ jump condition
  // setCC is like "setl", "sete", "setne", "setg", "setle", "setge", "setb",
  // "setbe", "seta", "setae"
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
        if ((t0.rfind("cmpq", 0) == 0 || t0.rfind("comisd", 0) == 0) &&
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
            result.push_back(lines[i]);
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
            result.push_back(lines[i]);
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
    result.push_back(lines[i]);
  }

  std::string out;
  for (auto &l : result)
    out += l + "\n";
  return out;
}

// Fase 3 (x64 perf): peephole sobre o .text final. Todas as regras são
// locais e conservadoras — qualquer call, ret, jump, label ou diretiva é
// barreira (o scan nunca atravessa). Regras:
//   R1: mov[qsd] %r, %r (self-move) → deleta.
//   R3: movq $I, %rcx + <op> %rcx, %rax → <op> $I, %rax (op com forma
//       imediata: add/sub/and/or/xor/imul), se %rcx não for lido nem antes
//       nem depois. cmp/test fora de propósito: "cmpq %rcx, %rcx" e
//       "testq %rcx, %rcx" comparam o registro com ele mesmo, e trocar o
//       primeiro operando pelo imediato muda o predicado.
//   R4: leaq MEM, %r ... mov[qsd] SRC, (%r) → mov[qsd] SRC, MEM, se %r não
//       for tocado no intervalo (sem call/label no meio).
//   R5: mov[qsd] MEM, %r ... mov[qsd] MEM, %r (mesmo MEM e reg) → deleta o
//       segundo load, se MEM e %r não forem escritos no intervalo e não
//       houver call/label (o valor ainda está no registrador).
std::string Codegen::peepholeX64(const std::string &text) {
  auto trimStart = [](const std::string &s) -> std::string {
    size_t i = 0;
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t'))
      i++;
    return s.substr(i);
  };
  auto trim = [](std::string s) -> std::string {
    size_t l = 0, r = s.size();
    while (l < r && (s[l] == ' ' || s[l] == '\t'))
      l++;
    while (l < r && (s[r - 1] == ' ' || s[r - 1] == '\t'))
      r--;
    return s.substr(l, r - l);
  };
  std::vector<std::string> lines;
  std::string cur;
  for (char c : text) {
    if (c == '\n') {
      lines.push_back(cur);
      cur.clear();
    } else
      cur += c;
  }
  if (!cur.empty())
    lines.push_back(cur);

  struct Op {
    std::string mnem;
    std::string a;
    std::string b;
    bool hasB;
  };
  auto parse = [&](const std::string &line, Op &op) -> bool {
    std::string t = trimStart(line);
    if (t.empty() || t[0] == '#' || t[0] == '.')
      return false;
    if (t.back() == ':')
      return false;
    size_t sp = t.find_first_of(" \t");
    if (sp == std::string::npos) {
      op.mnem = t;
      op.hasB = false;
      return true;
    }
    op.mnem = t.substr(0, sp);
    std::string rest = trim(t.substr(sp + 1));
    size_t comma = rest.find(',');
    if (comma == std::string::npos) {
      op.a = rest;
      op.hasB = false;
      return true;
    }
    op.a = trim(rest.substr(0, comma));
    op.b = trim(rest.substr(comma + 1));
    op.hasB = true;
    return true;
  };
  auto isReg = [](const std::string &s) -> bool {
    return s.size() >= 2 && s[0] == '%';
  };
  auto isMem = [](const std::string &s) -> bool {
    return !s.empty() && s.back() == ')';
  };
  auto isControl = [](const std::string &m) -> bool {
    if (m.empty())
      return true;
    if (m[0] == 'j' || m == "call" || m == "callq" || m == "ret" || m == "retq")
      return true;
    return false;
  };
  // Registradores lidos/escritos por instrução (modelo conservador Win64:
  // calls já são barreira e nem chegam aqui).
  auto readsReg = [&](const Op &op, const std::string &r) -> bool {
    if (!isReg(r))
      return false;
    const std::string &m = op.mnem;
    if (m == "movq" || m == "movsd" || m == "movl" || m == "movaps" ||
        m == "movapd" || m == "movups" || m == "movupd" || m == "movss" ||
        m == "leaq" || m == "lea") {
      if (!op.hasB)
        return false;
      if (op.a == r)
        return true; // fonte
      if (isMem(op.b) && op.b.find(r) != std::string::npos)
        return true; // base/índice
      if (isMem(op.a) && op.a.find(r) != std::string::npos)
        return true;
      return false;
    }
    if (m == "cmpq" || m == "cmp" || m == "testq" || m == "test" ||
        m == "comisd" || m == "ucomisd" || m == "cmpsd") {
      return op.a == r || (op.hasB && op.b == r) ||
             (isMem(op.a) && op.a.find(r) != std::string::npos) ||
             (op.hasB && isMem(op.b) && op.b.find(r) != std::string::npos);
    }
    // ALU de 2 operandos lê ambos (add/sub/imul/and/or/xor/...).
    if (op.hasB && (op.a == r || op.b == r))
      return true;
    if (isMem(op.a) && op.a.find(r) != std::string::npos)
      return true;
    if (op.hasB && isMem(op.b) && op.b.find(r) != std::string::npos)
      return true;
    if (!op.hasB && op.a == r)
      return true; // inc/dec/not/neg/push...
    return false;
  };
  auto writesReg = [&](const Op &op, const std::string &r) -> bool {
    if (!isReg(r))
      return false;
    const std::string &m = op.mnem;
    if (m == "cmpq" || m == "cmp" || m == "testq" || m == "test" ||
        m == "comisd" || m == "ucomisd" || m == "cmpsd")
      return false;
    if ((m == "movq" || m == "movsd" || m == "movl" || m == "movaps" ||
         m == "movapd" || m == "movups" || m == "movupd" || m == "movss" ||
         m == "leaq" || m == "lea" || m == "movzbl" || m == "movzbq" ||
         m == "movslq" || m == "movswl") &&
        op.hasB)
      return op.b == r;
    if (op.hasB && op.b == r)
      return true; // destino ALU
    if (!op.hasB && op.a == r) {
      if (m == "incq" || m == "inc" || m == "decq" || m == "dec" ||
          m == "notq" || m == "not" || m == "negq" || m == "neg" ||
          m == "popq" || m == "pop")
        return true;
    }
    if ((m == "addq" || m == "subq") && op.hasB && isReg(op.a) && op.a == r)
      return true;
    return false;
  };
  auto writesMem = [&](const Op &op, const std::string &mem) -> bool {
    if (!isMem(mem))
      return false;
    const std::string &m = op.mnem;
    if ((m == "movq" || m == "movsd" || m == "movl" || m == "movss" ||
         m == "movaps" || m == "movapd" || m == "movups" || m == "movupd") &&
        op.hasB && op.b == mem)
      return true;
    // stores via registrador de endereço desconhecido podem aliasar: qualquer
    // store em memória é barreira para R5 (conservador).
    if (op.hasB && isMem(op.b) &&
        (m.rfind("mov", 0) == 0 || m.rfind("stos", 0) == 0))
      return true;
    return false;
  };
  auto touchesRsp = [&](const Op &op) -> bool {
    return readsReg(op, "%rsp") || writesReg(op, "%rsp");
  };
  // Imediato cabe em instr. ALU com imm (imm32 sign-extended)? Formas como
  // $1099511628211 (FNV prime do Hash) NÃO são encodáveis — sem o gate, o
  // GAS quebra com "operand type mismatch for `imul'".
  auto fitsI32 = [](const std::string &s) -> bool {
    if (s.empty() || s[0] != '$')
      return false;
    try {
      long long v = std::stoll(s.substr(1), nullptr, 0);
      return v >= -2147483648LL && v <= 2147483647LL;
    } catch (...) {
      return false;
    }
  };

  std::vector<bool> drop(lines.size(), false);
  for (size_t i = 0; i < lines.size(); i++) {
    if (drop[i])
      continue;
    Op o;
    if (!parse(lines[i], o))
      continue;
    // R1: self-move.
    if ((o.mnem == "movq" || o.mnem == "movsd" || o.mnem == "movl") && o.hasB &&
        o.a == o.b) {
      drop[i] = true;
      continue;
    }
    // R3: movq $I, %rcx + op %rcx, %rax → op $I, %rax.
    if (o.mnem == "movq" && !isReg(o.a) && fitsI32(o.a) && o.b == "%rcx") {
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
        // Só ops cuja forma imediata preserva o predicado. `cmpq` e
        // `testq` NÃO entram: o parágrafo original é `cmpq %rcx, %rcx` /
        // `testq %rcx, %rcx` (ou seja, comparação consigo mesmo = zero), e
        // trocar por `cmpq $I, %rcx` / `testq $I, %rcx` muda o significado
        // — vira comparação com I e AND bit a bit. Foi exatamente o que
        // fez `loop % 97` dar DivisaoPorZero com divisor 97 no x64.
        bool foldable =
            (p.mnem == "addq" || p.mnem == "subq" || p.mnem == "andq" ||
             p.mnem == "orq" || p.mnem == "xorq" || p.mnem == "imulq") &&
            p.a == "%rcx" && isReg(p.b);
        if (foldable) {
          // %rcx não pode ser lido DEPOIS de j, antes de ser redefinido:
          // apagar o `movq $I, %rcx` deixaria o registro com lixo para o
          // leitor seguinte. É o caso de `x % 97`: o check é
          // `testq %rcx, %rcx` e o `idivq %rcx` seguinte lê %rcx — sem esta
          // varredura a dobra apagava o mov e a divisão ia por lixo.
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
          // %rcx nao pode ser lido entre i e j (só há o próprio uso em j).
          lines[j] = "  " + p.mnem + " " + o.a + ", " + p.b;
          drop[i] = true;
        }
        break;
      }
      continue;
    }
    // R4: leaq MEM, %r ... mov SRC, (%r) → mov SRC, MEM.
    //
    // M32: so vale quando `(%r)` e um endereco FIXO. Se `r` e um CURSOR
    // (incrementado perto do uso, como na copia de bloco inline), cada
    // `(%r)` aponta para um elemento diferente e a dobra estraga a
    // semantica: o store vira sempre no primeiro elemento e o resto do
    // array fica lixo.
    //
    // Concretamente, `int[3] cp = arr;` gerava
    //     leaq -24(%rbp), %rdx        ; destino (cursor)
    //     movq $3, %r8
    //     .Lacp_0:
    //     movq (%rcx), %r10
    //     addq $8, %rcx
    //     movq %r10, (%rdx)           ; <- R4 reescrevia para -72(%rbp)
    //     addq $8, %rdx               ; cursor avanca DEPOIS do store
    //     jne .Lacp_0
    // Resultado: cp[0]==30 e cp[2]==lixo — arr[0] copiado tres vezes para o
    // mesmo slot. `arr?[0]`, que o lowering desugara para temp array + copia,
    // devolvia o ULTIMO elemento (30 em vez de 10).
    //
    // O `addq` vem DEPOIS do store, entao olhar so para a frente nao basta:
    // preciso olhar a janela inteira do par (ate 12 linhas, como o resto das
    // regras) e ver se `reg` e algum momento Advanced entre o leaq e o fim
    // da janela. Isso e conservador no sentido seguro: uma regra que
    // deixa de dobrar, nunca dobra errado.
    if ((o.mnem == "leaq" || o.mnem == "lea") && o.hasB && isMem(o.a) &&
        isReg(o.b)) {
      std::string mem = o.a, reg = o.b;
      // o registro e cursor movel? procura escrita de `reg` na janela toda
      bool cursorMoves = false;
      for (size_t j = i + 1; j < lines.size() && j < i + 12; j++) {
        Op p;
        if (!parse(lines[j], p))
          continue;
        if (isControl(p.mnem) && p.mnem != "jne" && p.mnem != "jnz" &&
            p.mnem != "jmp")
          break;
        if (p.hasB && p.b == reg &&
            (p.mnem == "addq" || p.mnem == "subq" || p.mnem == "add" ||
             p.mnem == "sub" || p.mnem == "leaq" || p.mnem == "lea" ||
             p.mnem == "inc" || p.mnem == "incq" || p.mnem == "dec" ||
             p.mnem == "decq")) {
          cursorMoves = true;
          break;
        }
        if (p.hasB && p.b == reg && p.mnem != "movq" && p.mnem != "mov" &&
            p.mnem != "movl" && p.mnem != "movsd") {
          cursorMoves = true;
          break;
        }
        if (p.hasB && p.b == "(" + reg + ")" &&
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
        if (isControl(p.mnem))
          break;
        if (touchesRsp(p))
          break;
        if (readsReg(p, reg) || writesReg(p, reg)) {
          if (p.hasB && isMem(p.b) && p.b == "(" + reg + ")" &&
              (p.mnem == "movq" || p.mnem == "movsd" || p.mnem == "movl" ||
               p.mnem == "movss")) {
            // Dobra o store no endereco fixo, mas NAO apaga o leaq: o
            // registrador pode continuar vivo depois (ex.: `leaq bloco,
            // %rax` seguido de store do vptr e `movq %rax, slot`). A regra
            // antiga dropava o leaq sem checar liveness e deixava %rax com
            // o valor anterior — `new Struct` virava NULL no x64.
            lines[j] = "  " + p.mnem + " " + p.a + ", " + mem;
          }
          break;
        }
      }
      continue;
    }
    // R5: mov MEM, %r ... mov MEM, %r (reload redundante) → deleta o 2º.
    if ((o.mnem == "movq" || o.mnem == "movsd" || o.mnem == "movl" ||
         o.mnem == "movss") &&
        o.hasB && isMem(o.a) && isReg(o.b)) {
      std::string mem = o.a, reg = o.b;
      for (size_t j = i + 1; j < lines.size() && j < i + 12; j++) {
        Op p;
        if (!parse(lines[j], p))
          continue;
        if (isControl(p.mnem))
          break;
        if (touchesRsp(p))
          break;
        if (writesReg(p, reg))
          break;
        if (writesMem(p, mem))
          break;
        if (p.hasB && ((p.mnem == "movq" || p.mnem == "movsd" ||
                        p.mnem == "movl" || p.mnem == "movss") &&
                       p.a == mem && p.b == reg)) {
          drop[j] = true;
          break;
        }
      }
      continue;
    }
    // R6: mov REG_A, REG_B ... mov REG_B, REG_A (ping-pong redundante) → deleta
    // o 2º.
    if ((o.mnem == "movq" || o.mnem == "movsd" || o.mnem == "movl" ||
         o.mnem == "movss") &&
        o.hasB && isReg(o.a) && isReg(o.b) && o.a != o.b) {
      std::string regA = o.a, regB = o.b;
      for (size_t j = i + 1; j < lines.size() && j < i + 6; j++) {
        Op p;
        if (!parse(lines[j], p))
          continue;
        if (isControl(p.mnem))
          break;
        if (writesReg(p, regA) || writesReg(p, regB))
          break;
        if (p.hasB && (p.mnem == o.mnem) && p.a == regB && p.b == regA) {
          drop[j] = true;
          break;
        }
      }
      continue;
    }
    // R7: mov REG_A, REG_B ... mov REG_B, MEM → mov REG_A, MEM (store direto da
    // fonte).
    if ((o.mnem == "movsd" || o.mnem == "movq" || o.mnem == "movl") && o.hasB &&
        isReg(o.a) && isReg(o.b) && o.a != o.b) {
      std::string src = o.a, tmp = o.b;
      for (size_t j = i + 1; j < lines.size() && j < i + 4; j++) {
        Op p;
        if (!parse(lines[j], p))
          continue;
        if (isControl(p.mnem))
          break;
        if (writesReg(p, src))
          break;
        if (p.hasB && p.mnem == o.mnem && p.a == tmp && isMem(p.b)) {
          lines[j] = "  " + p.mnem + " " + src + ", " + p.b;
          break;
        }
        break;
      }
      continue;
    }
  }
  std::string out2;
  for (size_t i = 0; i < lines.size(); i++)
    if (!drop[i])
      out2 += lines[i] + "\n";
  return out2;
}

} // namespace hphl