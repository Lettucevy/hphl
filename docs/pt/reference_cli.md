# Manual de Referência da CLI (`hphlc` — `1.8.0-dev`)

**ID do Documento:** `HPHL-REF-CLI-1.8-PT`  
**Versão Aplicável:** `1.8.0-dev` (Pre-Release) · Fonte Canônica: [`compiler/src/main.cpp`](../../compiler/src/main.cpp)

> [!WARNING]
> **PRÉ-LANÇAMENTO EXPERIMENTAL (`1.8.0-dev`):** Flags de linha de comando e perfis padrão podem mudar antes da `2.0.0`. Sempre valide as opções ativas no seu binário com `hphlc --help` e `hphlc --version`.

---

## 1. Sinopse de Comandos

```text
hphlc <arquivo.hphl> [opções]
hphlc --project <arquivo.hpproj> [opções]
hphlc --package <dir> [opções]
hphlc <fetch|install|publish> [args]
hphlc --lsp | --dap
hphlc -v | --version | -h | --help
```

---

## 2. Especificação Completa de Flags

### 2.1 Controle de Saída e Execução

| Flag | Argumentos | Padrão | Comportamento e Restrições |
| :--- | :--- | :--- | :--- |
| `-o <caminho>` | Caminho de arquivo | `<entrada>.exe` (Win) / `<entrada>` (POSIX) | Define o caminho do executável, objeto ou assembly de saída. |
| `--run` | — | Desligado | Compila, linka e executa imediatamente o binário resultante, repassando seu código de saída. Incompatível com `--no-link` e `--backend ir`. |
| `--no-link` | — | Desligado | Interrompe após gerar assembly (`.s`) ou objeto (`.o`) sem invocar o linker do sistema. |
| `--keep-asm` | — | Desligado | Mantém o arquivo intermediário `.s` (x64) ou `.ll` (LLVM) ao lado do binário. |
| `--shared` | — | Desligado | Linka a saída como biblioteca dinâmica/compartilhada (`.dll` / `.so` / `.dylib`). |

### 2.2 Backend, Otimização e Empacotamento de Binários

| Flag | Argumentos | Padrão | Comportamento e Restrições |
| :--- | :--- | :--- | :--- |
| `--backend <nome>` | `x64` \| `llvm` \| `ir` | `x64` | `x64`: codegen GAS x86-64 direto. `llvm`: codegen nativo via API C++ do LLVM. `ir`: emite apenas `.ll` textual (sem executável). |
| `-O0`, `-O1`, `-O2`, `-O3` | — | `-O0` | Nível de otimização do pipeline LLVM. Ignorado no backend `x64` se `--backend llvm` não estiver ativo. |
| `-Os`, `-Oz` | — | Desligado | Otimização de tamanho de binário no LLVM (`-Os`: equilibrado; `-Oz`: tamanho mínimo agressivo). |
| `--release` | — | Desligado | Perfil composto de release: ativa `--backend llvm`, `-O3`, dead-stripping no linker (`--gc-sections`), remoção de símbolos (`--strip`) e omite bloat de debug de crash-dump. |
| `--strip` | — | Desligado | Remove tabelas de símbolos e debug do binário final (`-s`). |
| `--split-debug` | — | Desligado | Extrai símbolos de debug para `<saida>.debug` via `objcopy` e faz strip no binário principal. |
| `--cpu <arch>` | `x86-64`, `x86-64-v2`, `x86-64-v3`, `native`, … | `x86-64-v2` | Microarquitetura alvo para seleção de instruções (SSE4.2/POPCNT em `v2`; AVX2/FMA em `v3`; CPU local em `native`). |
| `--lto` | — | Desligado | Link-Time Optimization: funde o bitcode LLVM do runtime (`runtime.bc`) no módulo do usuário para inlining entre fronteiras. Exige `--backend llvm`, `-O1+` e alvo nativo do host. |

> [!CAUTION]
> **Aviso de Portabilidade de CPU:** Usar `--cpu native` ou `--cpu x86-64-v3` emite instruções AVX2/BMI que causam `SIGILL` / `STATUS_ILLEGAL_INSTRUCTION` em CPUs mais antigas. Mantenha o padrão `x86-64-v2` para binários distribuíveis.

### 2.3 Compilação Cruzada (Cross-Compilation)

| Flag | Argumentos | Padrão | Comportamento e Restrições |
| :--- | :--- | :--- | :--- |
| `--target <triple>` | Triple alvo | Triple do host | Ativa compilação cruzada via LLVM. Triples suportados incluem `wasm32-unknown-unknown`, `aarch64-linux-gnu`, `aarch64-pc-windows-msvc`, `x86_64-unknown-linux-gnu`, `x86_64-pc-windows-gnu`. |
| `--target-os <os>` | `windows` \| `linux` \| `macos` | SO do host | Sobrescreve o predicado de sistema operacional para compilação condicional. |

### 2.4 Depuração, Diagnósticos e Inspeção de IR

| Flag | Argumentos | Padrão | Comportamento e Restrições |
| :--- | :--- | :--- | :--- |
| `--debug` | — | Desligado | Emite instrumentação e tabelas de linha para debug (modo primário para DAP no `x64`). |
| `--null-checks` | — | Desligado | Insere checagens explícitas de desreferência nula emitindo pânicos descritivos em vez de Access Violation / Segfault. |
| `--dump-hir` | — | Desligado | Imprime a High-Level IR em stdout e encerra com código `0`. |
| `--dump-mir` | — | Desligado | Imprime a Mid-Level IR (blocos básicos + código de três endereços) em stdout e encerra com código `0`. |
| `--ssa` | — | Desligado | Combinado com `--dump-mir`: constrói e imprime a forma SSA (nós phi). |
| `--language <lang>` | `en` \| `ptbr` \| `es` | `en` | Seleciona o idioma das mensagens de diagnóstico e erros do compilador. |

### 2.5 Projetos, Compilação Incremental e Pacotes

| Flag / Subcomando | Argumentos | Padrão | Comportamento e Restrições |
| :--- | :--- | :--- | :--- |
| `--project <arquivo.hpproj>` | Manifesto | — | Compila um projeto multi-arquivo/multi-tarefa definido por um manifesto `.hpproj`. |
| `--task <nome>` | Nome da tarefa | Todas | Compila apenas a tarefa especificada no manifesto `.hpproj`. |
| `-I <dir>` | Diretório | — | Adiciona um diretório de busca de módulos `import` (repetível). |
| `-f`, `--force`, `--rebuild` | — | Desligado | Ignora checagens de atualização por timestamp/hash e força recompilação completa. |
| `--incremental` | — | Desligado | Ativa cache incremental baseado em hash de conteúdo. |
| `--jobs <N>` | Inteiro `>= 0` | `0` (automático) | Limita o número de workers paralelos de compilação (`0` = núcleos do hardware). |
| `--package <dir>` | Diretório | — | Compila um pacote contendo `package.hpkg`. |
| `--frozen-lockfile` | — | Desligado | Falha o build se `hphl.lock` divergir de `package.hpkg` (reprodutibilidade em CI). |
| `fetch <nome@ver>` | Especificação | — | Baixa uma versão de pacote para o cache local. |
| `install` | — | — | Resolve e instala dependências de `package.hpkg` no diretório atual. |
| `publish [dir] [--out <reg>]` | Dir e registro | `.` | Empacota e publica um módulo em um diretório de registro local/alvo. |

### 2.6 Servidores de Protocolo IDE & Informações

| Flag | Comportamento |
| :--- | :--- |
| `--lsp` | Inicia o servidor Language Server Protocol sobre `stdin`/`stdout`. |
| `--dap` | Inicia o servidor Debug Adapter Protocol sobre `stdin`/`stdout`. |
| `-v`, `--version` | Exibe a string de versão do `hphlc` (`1.8.0-dev`) e encerra com `0`. |
| `-h`, `--help` | Exibe o resumo de uso da CLI e encerra com `0`. |

---

## 3. Códigos de Saída (Exit Codes)

| Código | Significado | Procedimento |
| :---: | :--- | :--- |
| **`0`** | Sucesso (compilação, dump de IR, `--version`, `--help` ou programa sob `--run` retornando `0`). | Prosseguir. |
| **`1`** | Erro de compilação (sintaxe, semântica, tipo, FFI, `@nogc`, arquivo ausente) ou falha de linkagem. | Consultar código `E####` em stderr e [`reference_diagnostics.md`](reference_diagnostics.md). |
| **`N != 0`** | Sob `--run`, espelha o código de retorno não-zero ou sinal de falha do processo filho. | Verificar saída do programa ou `crash.log` ([`CRASH_CONTAINMENT.md`](../CRASH_CONTAINMENT.md)). |

---

## 4. Perfis Operacionais Padrão

```bash
# 1. Ciclo rápido local editar-compilar-executar (x64 nativo)
hphlc app.hphl --run

# 2. Build defensivo de debug com checagem de nulos e símbolos DAP
hphlc app.hphl --debug --null-checks -o app_dbg.exe

# 3. Build de release de máxima performance (LLVM -O3 + dead-strip + strip)
hphlc app.hphl --release -o app.exe

# 4. Performance máxima com LTO do runtime e instruções da CPU local
hphlc app.hphl --backend llvm -O3 --lto --cpu native --strip -o app_fast.exe

# 5. Menor tamanho de binário com símbolos de debug separados
hphlc app.hphl --backend llvm -Oz --split-debug -o app_min.exe

# 6. Compilação para módulo WebAssembly
hphlc web/snake.hphl --backend llvm -O2 --target wasm32-unknown-unknown -o web/snake.wasm

# 7. Inspecionar LLVM IR gerado sem linkar
hphlc app.hphl --backend ir -O2 --keep-asm
```
