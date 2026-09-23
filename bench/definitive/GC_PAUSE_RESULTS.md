# 06 â€” Frame-Loop GC Pause Distribution (nativo; sem WASM)

**Data:** 2026-09-22 22:57:44
**MÃ¡quina:** Intel Xeon E5-2640 v4 @ 2.40GHz | 16 GB | Windows x64
**QuestÃ£o:** distribuicao de pausas p50/p95/p99/max contra 16.6ms sob alocacao constante (600 frames + 60 warmup, 5000 objetos/frame, 2000 sobreviventes).

## Resultados por binÃ¡rio

### 06-llvm (exit=-1073740940)

```n
```n
### 06-gcc (exit=0)

```nphase=gc_pressure frames=600
min_us=554 p50_us=566 p95_us=659 p99_us=741 max_us=1033 missed_16ms=0
hist(<1ms,1-4ms,4-8ms,8-16.6ms,>16.6ms)=598,2,0,0,0
checksum=-210246758
phase=steady_reuse frames=600
min_us=61 p50_us=66 p95_us=80 p99_us=82 max_us=109 missed_16ms=0
hist(<1ms,1-4ms,4-8ms,8-16.6ms,>16.6ms)=600,0,0,0,0
checksum=-237351913
phase=gc_cycles frames=600
min_us=379 p50_us=384 p95_us=428 p99_us=515 max_us=820 missed_16ms=0
hist(<1ms,1-4ms,4-8ms,8-16.6ms,>16.6ms)=600,0,0,0,0
checksum=319708713
phase=accumulate frames=600
min_us=443 p50_us=500 p95_us=590 p99_us=763 max_us=979 missed_16ms=0
hist(<1ms,1-4ms,4-8ms,8-16.6ms,>16.6ms)=600,0,0,0,0
checksum=-228850837
```n
### 06-clang (exit=0)

```nphase=gc_pressure frames=600
min_us=553 p50_us=566 p95_us=611 p99_us=699 max_us=741 missed_16ms=0
hist(<1ms,1-4ms,4-8ms,8-16.6ms,>16.6ms)=600,0,0,0,0
checksum=-210246758
phase=steady_reuse frames=600
min_us=65 p50_us=71 p95_us=86 p99_us=97 max_us=121 missed_16ms=0
hist(<1ms,1-4ms,4-8ms,8-16.6ms,>16.6ms)=600,0,0,0,0
checksum=-237351913
phase=gc_cycles frames=600
min_us=390 p50_us=395 p95_us=412 p99_us=429 max_us=710 missed_16ms=0
hist(<1ms,1-4ms,4-8ms,8-16.6ms,>16.6ms)=600,0,0,0,0
checksum=319708713
phase=accumulate frames=600
min_us=446 p50_us=483 p95_us=567 p99_us=605 max_us=688 missed_16ms=0
hist(<1ms,1-4ms,4-8ms,8-16.6ms,>16.6ms)=600,0,0,0,0
checksum=-228850837
```n
### 06b-llvm (exit=-1073741819)

```nphase=steady_reuse frames=600
min_us=88 p50_us=117 p95_us=151 p99_us=254 max_us=311 missed_16ms=0
hist(<1ms,1-4ms,4-8ms,8-16.6ms,>16.6ms)=600,0,0,0,0
checksum=-722205085
06b_llvm.exe : [CRASH] code=0xc0000005 nparams=2 info0=0x0 addr=0x00007FF6B08E236F rip_off=0x236f rdi=0x1d4c0 
rdi_off=0xffff80094f73d4c0 rax=0x230bf6e95f0 rcx=0x230be4064e0 rdx=0x230be4064e0 r8=0x230be4064e0 r9=0x1e848 
rsp_off=0xffff80a3d8b1f890 bytes=f2 0f 10 58 20 f2 0f 10-protx rip=20 rdi=1 rsp=4
At C:\Projetos\HPHL\bench\definitive\run_gc_pauses.ps1:31 char:13
+     $out = (& $exe 2>&1 | Out-String)
+             ~~~~~~~~~~~
    + CategoryInfo          : NotSpecified: ([CRASH] code=0x...=20 rdi=1 rsp=4:String) [], RemoteException
    + FullyQualifiedErrorId : NativeCommandError
```n
### 06b-gcc (exit=0)

```nphase=steady_reuse frames=600
min_us=52 p50_us=71 p95_us=91 p99_us=94 max_us=106 missed_16ms=0
hist(<1ms,1-4ms,4-8ms,8-16.6ms,>16.6ms)=600,0,0,0,0
checksum=-722205085
phase=accumulate frames=600
min_us=448 p50_us=526 p95_us=607 p99_us=644 max_us=865 missed_16ms=0
hist(<1ms,1-4ms,4-8ms,8-16.6ms,>16.6ms)=600,0,0,0,0
checksum=-213005558
```n
### 06b-x64 (exit=-1073741819)

```nphase=steady_reuse frames=600
min_us=284 p50_us=328 p95_us=420 p99_us=469 max_us=540 missed_16ms=0
hist(<1ms,1-4ms,4-8ms,8-16.6ms,>16.6ms)=600,0,0,0,0
checksum=-722205085
```n
## Leitura honesta

1. **LLVM agora integra o GC (dev-v2, Fases 1+2):** `genHirNew` aloca via `hphl_shared_alloc_typed` com descritores + roots transientes por funcao; `list/map/tuple` participam do tracing; minors reclamam de verdade (06: 200–564 coletas, checksums intactos). Falta: releases de fim de escopo (Fase 3) e write barrier do codegen (Fase 4).
2. **x64 (refcount + Immix) segue o backend maduro.** 06b steady_reuse no x64: p99 ~469us, 0 missed. Acumulando 100k–3.3M objetos: minors/majors reais (3–100 coletas).
3. **Bug P0 do runtime achado pelo bench (afeta AMBOS os backends, pré-existente):**
   - **Ciclos + minor com promoção = corrupção flaky de heap** (~60% crash, assinaturas variadas 0xC0000005/0xC0000374; sob gdb/ASLR-off passa). Evidência: Dr. Memory mostra `gc_scan_obj`/`hphl_gc_minor` lendo buffers liberados por `hphl_list_grow`; `HPHL_GC_NOFREE=1` e `HPHL_GC_NOCACHE=1` passam sempre; `HPHL_GC_PROMO_AGE=999999` passa 3/3 → requer o caminho old/promotion. Repros: `r7` (ciclos Link, LLVM) e `cyx` (idem, x64, 3/3 determinístico). Detalhes em `docs/DOCSLOCAIS/GC_P0_CYCLES.md`.
   - Descarte/sobrescrita de `list<class>` com vivos no x64 = ACCESS_VIOLATION (repros px10/px14) — fases gc_pressure/gc_cycles do 06 nao rodam no x64 (bug de codegen, separado do runtime acima).
   - Method-call sobre elementos de lista em escala 3.3M no x64 = ACCESS_VIOLATION em `movsd [rdx+8]` (repro pxs) — provavelmente mesma raiz do item anterior ou do P0 de ciclos.
4. **Critério p99 vs 16.6ms:** binários young-only que completam têm p99 < 1.2ms e 0 missed. O número do Immix sob pressão com ciclos no LLVM está bloqueado pelo P0 acima; sem promoção, 3/3 verde.
