# HP-HL — Plano de Contenção de Crashes (sem perder velocidade)

> Status: Fase 0 implementada. Última atualização: 05/10/2026.
> Escopo: compilador (`hphlc` x64 + LLVM), runtime C (GC, strings, coleções, FFI),
> pacotes (`window`, `vulkan`, `imgui`, `skia`) e apps (HP-HL IDE, ProkionEditor/Player).
> Restrição: **single-thread rápido continua rápido** — checks caros só no slow-path,
> no modo debug, ou amostrados.

---

## 1. Onde estamos crashando hoje (evidência, não achismo)

Dois signatures se repetem nos `crash.log` atuais:

### C1 — `0xC0000005` no Editor (`cmp [rax+8],rcx`)
- `RDI = 0xffffff88` (-120), `RAX` parece ponteiro de heap, `RCX/RSI` outro ponteiro.
- `SourceLocation` aponta para o topo do arquivo (linha de `import`), ou seja:
  o mapeamento linha-PC ainda é grosseiro — sabemos o módulo, não a linha exata.
- Padrão compatível com 3 causas já vistas neste projeto:
  1. **GC conservador tocando memória não-comprometida** (gap entre segmentos,
     `hasGCHdr` lendo `p-8` sem `VirtualQuery`);
  2. **Índice OOB em lista/array** (`RDI` negativo pequeno = índice ou count corrompido);
  3. **Uso após free via thread-cache** (`hdr[1]` com tamanho do bin, não tamanho real).
- Agravante: `RenderVK.hphl` + `EditorApp.hphl` com diffs não-commitados —
  viewport render-to-texture + ImGui em plena migração.

### C2 — `0xC00000FD` stack overflow (recursão, `call` em loop)
- `RSP` colado no fim da stack, padrão de **recursão sem caso base**
  ou **alloca em loop** (já vimos `alloca` de bool-temp em loop estourar stack no LLVM).
- Windows x64 tem stack padrão de 1 MB — loop a 2500+ FPS com cópias de `Mat4`
  na stack estoura em segundos se o frame não for isolado em função (`Step()`/`DrawFrame()`).

Conclusão: não é "um bug", é **ausência de camadas de contenção**. Cada camada abaixo
custa ~0 quando bem feita (é assim que JVM/Go/V8 fazem).

---

## 2. O que a indústria faz (pesquisa)

### JVM HotSpot (Oracle, `troubleshoot-system-crashes`)
- **Guard pages + shadow pages**: reserva N páginas no fim da stack; métodos gerados
  fazem probe de stack a distância fixa antes de chamar nativo. `StackOverflowError`
  Java é recuperável; só nativo estoura fatal.
  `-XX:StackShadowPages`, `-Xss` são tunáveis.
- **Implicit null checks**: em vez de `if (p == null)` antes de cada acesso, deixa o
  OS dar `SIGSEGV` e o handler verifica se o endereço está na "zero page" —
  **custo zero no fast-path**, conversão em `NullPointerException` precisa.
- **`hs_err_pid.log`**: dump determinístico (PC, registradores, stack, heap summary,
  versão exata) — equivalente ao nosso `crash.log`, porém com símbolos resolvidos.
- Fonte: docs.oracle.com `Troubleshoot System Crashes`, `Handle Exceptions using HotSpot VM`.

### Go runtime (`mgc.go`, `panic.go`, `signal_unix.go`)
- **GC preciso (type-accurate)**: bitmaps de ponteiros por tipo, sem scan conservador.
  `invalidptr=1` crasha de propósito se achar ponteiro inválido em slot de ponteiro.
- **sigpanic**: `SIGSEGV` por nil-deref vira `panic` recuperável com stack trace Go.
- **Stack guard**: `stackguard0` + `morestack` — crescimento segmentado.
- **cgocheck=1 (default)**: check barato de ponteiros cgo; modo 2 (lento) só sob flag.
- Fonte: `go/src/runtime/mgc.go`, `pkg.go.dev/runtime`.

### V8 (Chrome, `src/sandbox/`, `src/execution/stack-guard.cc`)
- **Sandbox in-process**: heap confinado em região virtual com guard regions;
  corrupção dentro da sandbox = crash "inofensivo" filtrado pelo **crash filter**.
- **Stack-guard + interrupt**: checagem de limite no prólogo (1 `cmp`).
- **PageAllocator com `kNoAccess`**: páginas não-comprometidas nunca são tocadas.
- Fonte: `v8/src/sandbox/README.md`, `stack-guard.cc`.

### .NET / Rust (referência rápida)
- .NET: `FailFast` para corrupção, NullRef vira `NullReferenceException` via hardware trap.
- Rust: ownership elimina use-after-free; bounds check com elisão via LLVM (BCE) —
  mesma técnica do nosso `emitListIndexBase`.

**Princípio comum**: fast-path sem branches, falha convertida em erro preciso via
trap de hardware + tabela de PC para linha + modo estrito opcional para dev.

---

## 3. Plano em 5 fases (ordem = impacto / risco)

### Fase 0 — Diagnóstico preciso [IMPLEMENTADA em 05/10/2026]
1. `crash.log` v2: `Classification`, `FaultAddress`, `AccessType`, `FaultPage`,
   `Module`, `RuntimeTag`, env fingerprint + hint por classe. Ver `core.c`.
2. `tools/symbolize.ps1`: interpreta v2 (degrada para v1), resolve RIP offset via objdump.
3. Critério de saída: próximo crash diz a classe + hint em vez de dump cru. OK.

### Fase 1 — Hardening zero-cost no codegen (custo ~0, ganho imediato)
1. **Null-check implícito**: manter loads diretos; no handler, fault abaixo de 64KB
   vira `NullDereference em <arquivo:linha>`. Nenhum `if` extra no loop quente.
2. **Bounds-check hoisting audit**: `list[i]` em `for (i in 0..n)` com `n <= len`
   provado tem 1 check no preheader, 0 no loop. Teste que falha se houver
   `call hphl_list_check` dentro do loop.
3. **Stack probe no x64 backend**: `alloca > 4KB` emite probe estilo `__chkstk`.
4. **Handler com stack reservada**: em `0xC00000FD` real nenhum log é escrito hoje
   (handler precisa de stack e ela esgotou — confirmado em teste sintético).
   Reservar stack para o handler (equivalente a `_resetstkoflw`).
5. Critério de saída: benchmarks `01–05` variam menos que 2%, suites verdes.

### Fase 2 — Modo estrito para dev [IMPLEMENTADA em 05/10/2026]
- `HPHL_SAFE=1`: fills `0xCD` (alloc) / `0xDD` (free) no thread-cache, check
  double-free O(len) no `tc_free`, invalidptr-like no scan preciso (só dispara
  dentro do heap range — vtable/código fora do heap passam), `gc-verify` ligado
  por implicação, asserts com arquivo:linha. Release tem custo zero (lido 1x).
- Achado real: `gc_map` é infra morta (zero chamadas a `gc_map_add`) — o check
  `young-sem-mapa` era falso-positivo estrutural em 66 testes. Verify agora checa
  o que o design garante (NULL, dup, magic, gen-bits). Falso-positivo do invalidptr
  com vtable refinado via `isPlausibleGC`.
- `HPHL_SANITIZE=address,undefined`: recompila runtime (`runtime_asan.o` separado,
  sem misturar) e linka com sanitizers. **Só Ubuntu/CI**: MinGW Windows não tem
  `libasan`/`libubsan`. CI: job `strict` (smoke SAFE+pressure+ASan, ubuntu) e
  `strict-windows` (suites sob SAFE e PRESSURE).
- Validação: normal 134/134 ×2, SAFE 134/134 ×2, PRESSURE 134/134.

### Fase 3 — Isolamento (editor nunca morre por causa da cena)
1. **Viewport em processo separado**: `ProkionEditor.exe` (ImGui) e `ProkionViewport.exe`
   (cena Vulkan) via shared-memory texture. Cena crashou = banner "reiniciar viewport",
   cena preservada via snapshot.
2. Passo barato primeiro: `App.Tick` com catch no editor (Stop + log, sem fechar janela).
3. `ImGuiImage` validada: textura inválida = quad magenta, nunca `0xC0000005`.

### Fase 4 — Prevenção no compilador (médio prazo)
1. **Precise GC roots por tipo** (fim do scan conservador): bitmap de ponteiros por
   struct/class no HIR — elimina falsos-positivos (`"package."` lido como ponteiro).
2. Limite de frame size por função no codegen (split automático acima de 16KB de locals).

---

## 4. O que NÃO fazer (para não perder velocidade)
- `if (p == null)` antes de cada load no release (trap do OS é mais rápido).
- `VirtualQuery` sem cache no loop de scan (syscall ~1000 ciclos; cache 4KB ~3 ciclos).
- Bounds check dentro de loop vetorizável (mata AVX2/SLP — manter hoisting).
- Zerar heap inteira em release (só headers; payload via fast-zero AVX existente).
- Compilar runtime sem `-O3 -mavx2` (regressão já medida).

---

## 5. Resultado da Fase 0 (05/10/2026)
- `compiler/src/runtime/core/core.c`: `hphl_classify_crash()` + `crash.log` v2.
- `tools/symbolize.ps1`: novo, validado contra log v1 legado (fallback OK, sem parse
  error no PowerShell 5.1).
- `tools/build.ps1`: OK. `test.ps1 -Suite positive`: **134 passed, 0 failed**.
  `test.ps1 -Suite llvm`: **134 passed, 0 failed**.
- Binário de teste contém `CRASH REPORT v2` (confirmado via strings no `.exe`).
- Descoberta: em `0xC00000FD` real nenhum log é escrito (handler sem stack) —
  motiva o item 4 da Fase 1.

## 6. Resultado da Fase 1 (05/10/2026)
- **1.1 Null-check implícito**: `hphl: NullDereference (arquivo:linha): tentativa de
  leitura/escrita no endereco 0x...` direto no stderr, sem branch no fast-path.
- **1.2 Auditoria LICM**: `tools/check_licm.ps1` + fixture
  `tests/scripts/licm_audit.hphl` — falha se `hphl_list_check` sair do cold path
  ou se o buffer items for recarregado no corpo do laço. Validado OK.
- **1.3 Stack probe x64**: `emitStackProbe()` em `codegen.h`, aplicado nos dois
  prólogos (`codegen_main.cpp`, `expr_hir.cpp`); só acima de 4KB, read-only
  (write zeraria locais — pego e corrigido em teste com frame de 600 ints,
  soma 179700 exata, exit 0).
- **1.4 Stack reservada p/ handler + log de SO via VEH (RESOLVIDO)**:
  `SetThreadStackGuarantee(64KB)` na main e workers, log unbuffered, caminho
  `noStack` sem `fprintf` pesado. Investigação provou via probe que o unhandled
  filter **nunca é alcançado** sob SO no binário HP-HL (o VEH roda, o filter não —
  o dispatch morre na travessia SEH; reserve 8MB vs 2MB descartado como causa).
  Solução: `hphl_veh_solog` (primeiro da cadeia) grava direto o `crash.log` v2
  mínimo de `STACK_OVERFLOW` (RIP Offset, RSP, RuntimeTag, hint). Validado
  end-to-end em binário HP-HL real (`Boom` recursivo → `Classification: STACK_OVERFLOW`).
- Suites: **134/134 positive, 134/134 llvm**. Commit `Fase 1`.

## 7. Resultado da Fase 2.1 e Roadmap Futuro de Diagnósticos (08/11/2026)
- **Fase 2.1 Concluída**:
  - `crash.log` v2.1 com diagnósticos concretos e human-readable primeiro (Overview, Call Stack simbolizado, Telemetria do GC/Scratchpad/Pool, Recomendações acionáveis) e dados de hardware no fim (Registradores, Proteção de Páginas, Bytes RIP, RSP Quadwords).
  - Tabela passiva de símbolos em `.rdata` com zero custo de CPU em execução normal.
  - Suporte multilíngue completo (`pt`, `en`, `es`) respeitando `HPHL_LANG` / `--language`.
  - Banner limpo e em caixa no `stderr` com o caminho absoluto do log.
- **Roadmap Futuro Anotado**:
  - *Runtime*: Backtrace simbolizado em `panic` e `assert` via `RtlCaptureContext`.
  - *Runtime*: Geração de Minidump (`crash.dmp`) a custo zero via `MiniDumpWriteDump`.
  - *Runtime*: Mapeamento de linha exata por frame (`SymGetLineFromAddr64`).
  - *Runtime*: Crash handler enriquecido para Linux / macOS (`sigaction` + `dladdr`).
  - *Compilador*: Mensagens de erro coloridas (estilo Rust/Clang) com gutter e sublinhado (`^^^^^`).
  - *Compilador*: Catálogo de códigos de erro (`[E0142]`) e flag `hphlc --explain <código>`.
  - *Compilador*: Recuperação de erros sintáticos para múltiplos erros por compilação.
  - *Linguagem*: Tipo `Result<T, E>` nativo e operador de propagação `?`.
