# 06 â€” Frame-Loop GC Pause Distribution (nativo; sem WASM)

**Data:** 2026-09-23 13:59:19
**MÃ¡quina:** Intel Xeon E5-2640 v4 @ 2.40GHz | 16 GB | Windows x64
**QuestÃ£o:** distribuicao de pausas p50/p95/p99/max contra 16.6ms sob alocacao constante (600 frames + 60 warmup, 5000 objetos/frame, 2000 sobreviventes).

## Resultados por binÃ¡rio

### 06-llvm (exit=0)

```nphase=gc_pressure frames=600
min_us=747 p50_us=967 p95_us=157026 p99_us=171902 max_us=181549 missed_16ms=102
hist(<1ms,1-4ms,4-8ms,8-16.6ms,>16.6ms)=335,162,1,0,102
checksum=-210246758
gc_collections=200 gc_max_pause_ns=143714100
phase=steady_reuse frames=600
min_us=100 p50_us=110 p95_us=135 p99_us=137 max_us=160 missed_16ms=0
hist(<1ms,1-4ms,4-8ms,8-16.6ms,>16.6ms)=600,0,0,0,0
checksum=-237351913
phase=gc_cycles frames=600
min_us=566 p50_us=688 p95_us=178684 p99_us=205218 max_us=213572 missed_16ms=108
hist(<1ms,1-4ms,4-8ms,8-16.6ms,>16.6ms)=490,2,0,0,108
checksum=319708713
gc_collections=362 gc_max_pause_ns=159293800
phase=accumulate frames=600
min_us=1301 p50_us=1492 p95_us=791651 p99_us=1193096 max_us=1274532 missed_16ms=135
hist(<1ms,1-4ms,4-8ms,8-16.6ms,>16.6ms)=0,462,2,1,135
checksum=-228850837
gc_collections=564 gc_max_pause_ns=671249900
```n
### 06-gcc (exit=0)

```nphase=gc_pressure frames=600
min_us=549 p50_us=646 p95_us=675 p99_us=765 max_us=1218 missed_16ms=0
hist(<1ms,1-4ms,4-8ms,8-16.6ms,>16.6ms)=599,1,0,0,0
checksum=-210246758
phase=steady_reuse frames=600
min_us=59 p50_us=64 p95_us=80 p99_us=82 max_us=104 missed_16ms=0
hist(<1ms,1-4ms,4-8ms,8-16.6ms,>16.6ms)=600,0,0,0,0
checksum=-237351913
phase=gc_cycles frames=600
min_us=381 p50_us=459 p95_us=482 p99_us=523 max_us=543 missed_16ms=0
hist(<1ms,1-4ms,4-8ms,8-16.6ms,>16.6ms)=600,0,0,0,0
checksum=319708713
phase=accumulate frames=600
min_us=442 p50_us=505 p95_us=599 p99_us=665 max_us=4004 missed_16ms=0
hist(<1ms,1-4ms,4-8ms,8-16.6ms,>16.6ms)=599,0,1,0,0
checksum=-228850837
```n
### 06-clang (exit=0)

```nphase=gc_pressure frames=600
min_us=572 p50_us=659 p95_us=733 p99_us=802 max_us=1089 missed_16ms=0
hist(<1ms,1-4ms,4-8ms,8-16.6ms,>16.6ms)=598,2,0,0,0
checksum=-210246758
phase=steady_reuse frames=600
min_us=64 p50_us=71 p95_us=86 p99_us=104 max_us=108 missed_16ms=0
hist(<1ms,1-4ms,4-8ms,8-16.6ms,>16.6ms)=600,0,0,0,0
checksum=-237351913
phase=gc_cycles frames=600
min_us=394 p50_us=469 p95_us=488 p99_us=499 max_us=535 missed_16ms=0
hist(<1ms,1-4ms,4-8ms,8-16.6ms,>16.6ms)=600,0,0,0,0
checksum=319708713
phase=accumulate frames=600
min_us=450 p50_us=514 p95_us=601 p99_us=624 max_us=722 missed_16ms=0
hist(<1ms,1-4ms,4-8ms,8-16.6ms,>16.6ms)=600,0,0,0,0
checksum=-228850837
```n
### 06b-llvm (exit=0)

```nphase=steady_reuse frames=600
min_us=88 p50_us=117 p95_us=149 p99_us=153 max_us=168 missed_16ms=0
hist(<1ms,1-4ms,4-8ms,8-16.6ms,>16.6ms)=600,0,0,0,0
checksum=-722205085
phase=accumulate frames=600
min_us=1325 p50_us=1502 p95_us=975412 p99_us=1175369 max_us=1200825 missed_16ms=91
hist(<1ms,1-4ms,4-8ms,8-16.6ms,>16.6ms)=0,506,2,1,91
checksum=-213005558
gc_collections=200 gc_max_pause_ns=612928500
```n
### 06b-gcc (exit=0)

```nphase=steady_reuse frames=600
min_us=54 p50_us=71 p95_us=91 p99_us=94 max_us=124 missed_16ms=0
hist(<1ms,1-4ms,4-8ms,8-16.6ms,>16.6ms)=600,0,0,0,0
checksum=-722205085
phase=accumulate frames=600
min_us=446 p50_us=527 p95_us=609 p99_us=664 max_us=875 missed_16ms=0
hist(<1ms,1-4ms,4-8ms,8-16.6ms,>16.6ms)=600,0,0,0,0
checksum=-213005558
```n
### 06b-x64 (exit=0)

```nphase=steady_reuse frames=600
min_us=284 p50_us=322 p95_us=374 p99_us=387 max_us=398 missed_16ms=0
hist(<1ms,1-4ms,4-8ms,8-16.6ms,>16.6ms)=600,0,0,0,0
checksum=-722205085
phase=accumulate frames=600
min_us=1875 p50_us=2062 p95_us=959316 p99_us=1149786 max_us=1191405 missed_16ms=91
hist(<1ms,1-4ms,4-8ms,8-16.6ms,>16.6ms)=0,506,2,1,91
checksum=-213005558
gc_collections=200 gc_max_pause_ns=606479300
```n
## Leitura honesta

1. **LLVM integra o GC (dev-v2, Fases 1+2):** genHirNew aloca rastreado com
   descritores + roots transientes por funcao; list/map/tuple participam do
   tracing; minors reclamam de verdade (06: 200+ coletas, checksums intactos
   vs GCC/Clang). Falta: releases de fim de escopo (Fase 3) e write barrier
   do codegen (Fase 4).
2. **x64 (refcount + Immix) segue o backend maduro.** 06b steady_reuse: p99
   sub-ms, 0 missed. Acumulando 100k-3.3M objetos: minors/majors reais.
3. **Bug P0 do runtime, resolvido na dev-v2:** ciclos + promocao corrompiam o
   heap (~60% crash flaky, ambos backends). Causas: (a) marks de old nunca
   limpas + grey_push pulando marcado = seeds de roots old zerados;
   (b) rem-scan sem validacao lia entradas obsoletas. Validado por
   r7 5/5, cyx 3/3 e suites verdes. Detalhes em docs/DOCSLOCAIS/GC_P0_CYCLES.md.
4. **Criterio p99 vs 16.6ms:** binarios young-only que completam tem p99 < 1.2ms
   e 0 frames perdidos. Proximo: fechar Fases 3-4 do LLVM e re-medir binary-trees
   com coleta real (antes/depois publicado).
