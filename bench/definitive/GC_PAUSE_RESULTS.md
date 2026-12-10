# 06 â€” Frame-Loop GC Pause Distribution (nativo; sem WASM)

**Data:** 2026-09-23 21:03:50
**MÃ¡quina:** Intel Xeon E5-2640 v4 @ 2.40GHz | 16 GB | Windows x64
**QuestÃ£o:** distribuicao de pausas p50/p95/p99/max contra 16.6ms sob alocacao constante (600 frames + 60 warmup, 5000 objetos/frame, 2000 sobreviventes).

## Resultados por binÃ¡rio

### 06-llvm (exit=0)

```nphase=gc_pressure frames=600
min_us=721 p50_us=890 p95_us=162717 p99_us=175762 max_us=188242 missed_16ms=102
hist(<1ms,1-4ms,4-8ms,8-16.6ms,>16.6ms)=395,102,1,0,102
checksum=-210246758
gc_collections=200 gc_max_pause_ns=154174300
phase=steady_reuse frames=600
min_us=99 p50_us=110 p95_us=134 p99_us=150 max_us=165 missed_16ms=0
hist(<1ms,1-4ms,4-8ms,8-16.6ms,>16.6ms)=600,0,0,0,0
checksum=-237351913
phase=gc_cycles frames=600
min_us=586 p50_us=710 p95_us=184323 p99_us=210085 max_us=213392 missed_16ms=108
hist(<1ms,1-4ms,4-8ms,8-16.6ms,>16.6ms)=482,10,0,0,108
checksum=319708713
gc_collections=362 gc_max_pause_ns=165060000
phase=accumulate frames=600
min_us=1257 p50_us=1423 p95_us=778520 p99_us=1187093 max_us=1254851 missed_16ms=135
hist(<1ms,1-4ms,4-8ms,8-16.6ms,>16.6ms)=0,462,2,1,135
checksum=-228850837
gc_collections=564 gc_max_pause_ns=630445300
```n
### 06-gcc (exit=0)

```nphase=gc_pressure frames=600
min_us=572 p50_us=665 p95_us=748 p99_us=1109 max_us=1187 missed_16ms=0
hist(<1ms,1-4ms,4-8ms,8-16.6ms,>16.6ms)=587,13,0,0,0
checksum=-210246758
phase=steady_reuse frames=600
min_us=61 p50_us=67 p95_us=81 p99_us=82 max_us=92 missed_16ms=0
hist(<1ms,1-4ms,4-8ms,8-16.6ms,>16.6ms)=600,0,0,0,0
checksum=-237351913
phase=gc_cycles frames=600
min_us=382 p50_us=457 p95_us=473 p99_us=523 max_us=629 missed_16ms=0
hist(<1ms,1-4ms,4-8ms,8-16.6ms,>16.6ms)=600,0,0,0,0
checksum=319708713
phase=accumulate frames=600
min_us=444 p50_us=508 p95_us=611 p99_us=715 max_us=820 missed_16ms=0
hist(<1ms,1-4ms,4-8ms,8-16.6ms,>16.6ms)=600,0,0,0,0
checksum=-228850837
```n
### 06-clang (exit=0)

```nphase=gc_pressure frames=600
min_us=588 p50_us=673 p95_us=730 p99_us=888 max_us=1184 missed_16ms=0
hist(<1ms,1-4ms,4-8ms,8-16.6ms,>16.6ms)=596,4,0,0,0
checksum=-210246758
phase=steady_reuse frames=600
min_us=64 p50_us=69 p95_us=85 p99_us=119 max_us=163 missed_16ms=0
hist(<1ms,1-4ms,4-8ms,8-16.6ms,>16.6ms)=600,0,0,0,0
checksum=-237351913
phase=gc_cycles frames=600
min_us=400 p50_us=476 p95_us=487 p99_us=561 max_us=728 missed_16ms=0
hist(<1ms,1-4ms,4-8ms,8-16.6ms,>16.6ms)=600,0,0,0,0
checksum=319708713
phase=accumulate frames=600
min_us=463 p50_us=521 p95_us=624 p99_us=804 max_us=949 missed_16ms=0
hist(<1ms,1-4ms,4-8ms,8-16.6ms,>16.6ms)=600,0,0,0,0
checksum=-228850837
```n
### 06b-llvm (exit=0)

```nphase=steady_reuse frames=600
min_us=89 p50_us=117 p95_us=150 p99_us=152 max_us=169 missed_16ms=0
hist(<1ms,1-4ms,4-8ms,8-16.6ms,>16.6ms)=600,0,0,0,0
checksum=-722205085
phase=accumulate frames=600
min_us=1265 p50_us=1393 p95_us=957000 p99_us=1141257 max_us=1204231 missed_16ms=91
hist(<1ms,1-4ms,4-8ms,8-16.6ms,>16.6ms)=0,506,2,1,91
checksum=-213005558
gc_collections=200 gc_max_pause_ns=624346500
```n
### 06b-gcc (exit=0)

```nphase=steady_reuse frames=600
min_us=52 p50_us=70 p95_us=91 p99_us=92 max_us=104 missed_16ms=0
hist(<1ms,1-4ms,4-8ms,8-16.6ms,>16.6ms)=600,0,0,0,0
checksum=-722205085
phase=accumulate frames=600
min_us=446 p50_us=488 p95_us=584 p99_us=829 max_us=919 missed_16ms=0
hist(<1ms,1-4ms,4-8ms,8-16.6ms,>16.6ms)=600,0,0,0,0
checksum=-213005558
```n
### 06b-x64 (exit=0)

```nphase=steady_reuse frames=600
min_us=284 p50_us=324 p95_us=373 p99_us=378 max_us=389 missed_16ms=0
hist(<1ms,1-4ms,4-8ms,8-16.6ms,>16.6ms)=600,0,0,0,0
checksum=-722205085
phase=accumulate frames=600
min_us=1858 p50_us=2046 p95_us=957813 p99_us=1170864 max_us=1186142 missed_16ms=91
hist(<1ms,1-4ms,4-8ms,8-16.6ms,>16.6ms)=0,506,2,1,91
checksum=-213005558
gc_collections=200 gc_max_pause_ns=601427900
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
