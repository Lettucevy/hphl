# Arquitetura da HP-HL IDE pre-release v0.2

## 1. Visão Geral

A HP-HL IDE opera como uma aplicação nativa de desktop de ciclo imediato/retained com renderização contínua a 60 quadros por segundo. A arquitetura é orientada a dados e desacoplada em três camadas principais:

```
+------------------------------------------------------------------------+
|                               Main.hphl                                |
|  (Criação de Window, Contexto UI e Ciclo de Renderização. Abre arquivos |
|   passados em args() usando a pasta do primeiro como workspace.)        |
+------------------------------------+-----------------------------------+
                                     |
                                     v
+------------------------------------+-----------------------------------+
|                               IdeApp.hphl                              |
|   - Barra de Menus (Novo, Salvar, Atualizar, Compilar, Executar)       |
|   - Painel de Arquivos (Explorador Dinâmico via list_dir)              |
|   - Barra de Abas (Com indicador dirty '*')                            |
|   - Viewport do Editor de Texto com Cursor Interativo                  |
|   - Painel Inferior de Terminal & Saída do Compilador                  |
|   - Barra de Status com Linha/Coluna em tempo real                     |
+------------------------------------+-----------------------------------+
                                     |
                                     v
+------------------------------------+-----------------------------------+
|                             EditorTab.hphl                             |
|      (Buffer de Linhas, Inserção, Deleção, Cursor e Auto-Scroll)       |
+------------------------------------------------------------------------+
```

---

## 2. Subsistemas

### 2.1 Modelo de Documento e Buffer (`EditorTab`)
* Mantém o buffer de linhas (`list<string> lines`) e coordenadas do cursor (`cursorLine`, `cursorCol`).
* Métodos de edição atômicos:
  * `InsertChar(charCode)`: Adiciona caracteres ASCII na posição atual e avança o cursor.
  * `InsertNewline()`: Divide a linha atual no cursor e abre uma nova linha abaixo.
  * `Backspace()`: Remove o caractere à esquerda ou mescla com a linha anterior.
  * `Delete()`: Remove o caractere à direita ou une a próxima linha.
  * Navegação completa: `MoveLeft()`, `MoveRight()`, `MoveUp()`, `MoveDown()`, `MoveHome()`, `MoveEnd()`.
* Carrega via `read_lines(filePath)` e persiste com `write_lines(filePath, lines)` limpando a flag `dirty`.

### 2.2 Gerenciamento de Entrada e Teclado
* A camada `packages/window` captura eventos de mensagens do Win32 (`WM_CHAR`, `WM_KEYDOWN`, `WM_KEYUP`).
* Caracteres digitáveis são enfileirados em `input.typedChars` e teclas virtuais em `input.pressedKeys`.
* O método `HandleInput()` do `IdeApp` processa digitação, teclas de navegação, atalhos globais (Ctrl+S, F5, F7) e cliques do mouse para posicionar o cursor.

### 2.3 Caches e limites anti-vazamento (`IdeViewModel`)

Para manter a memória estável com renderização contínua a 60 FPS:

* **Campos de cache** (resolvidos 1x no construtor ou quando arquivos mudam):
  * Ícones: `iconFile`, `iconFileCode`, `iconCpu`, `iconPackage`, `iconFolder`,
    `iconTerminal`, `iconError`, `iconBug`, `iconCheck`, `iconGit`, `iconPlay`,
    `iconHammer`, `iconSearch`, `iconClose`, `iconRefresh`.
  * Explorador: `explorerFolders`, `explorerRootFiles`/`explorerRootNames` e
    `explorerItemFolder`/`explorerItemName` (paralelas a `project.files`),
    mais `explorerCacheKey` (`"<root>|<fileCount>"`).
  * Polling de log: `lastLogPollMs` (releitura do `ide_run.log` a cada 200 ms).
  * Labels/IDs do explorador: `explorerItemLabel`/`explorerItemCtx` e
    `explorerRootLabels`/`explorerRootCtx` (zero concat por frame nos itens).
  * Autocomplete: `autoKeywordsLower` (tabela minúscula paralela a
    `autoKeywords`, construída em `InitAutoKeywords()`).
* **Métodos**:
  * `EnsureExplorerCache()` — reagrupa arquivos por pasta só quando a chave
    muda; frames apenas leem os campos (nunca `list<string> x = vm.campo`).
  * `ExplorerRelPath(f)` — caminho relativo ao `rootPath` sem alocação extra.
  * `TrimConsole()` — retém no máximo 800 linhas de `consoleOutput`; chamado
    em `Update()` (O(1) por frame) para cobrir todos os caminhos de `Add`.
  * `ExtractPrefixAtCursor()` — varredura por índices com `ord()` + no máximo
    2 `sub_str` (antes: O(n) `char_at` + concats por tecla).
  * `FindInActiveEditor()` / `ReplaceAllInActiveEditor()` — linhas via
    `split(content, "\n")` em C em vez de reconstrução char a char.
* **Janela do terminal** (`BottomPanelView`): renderiza no máximo as últimas
  250 linhas; cada linha com localização gera 1 botão `>> Ir`, as demais
  nenhum `toString` por frame.

### 2.4 Layout e Renderização
* **Top Bar (26px):** Desenha a barra de menus suspensa com botões funcionais.
* **Explorador Esquerdo (230px):** Lista os arquivos descobertos dinamicamente pelo método `RefreshProjectFiles()`.
* **Área Central do Editor:**
  * Abas com indicador de alteração (`*`).
  * Gutter lateral com numeração de linha e separador vertical.
  * Renderização de texto monospaçado com realce de sintaxe colorido.
  * Cursor piscante renderizado com base no tempo de sistema (`now_ms()`).
* **Console Inferior (140px):** Exibe logs de compilação do `hphlc` e retornos de processos.
* **Barra de Status Inferior (24px):** Notifica status de arquivos, linha e coluna atual do cursor, e versão do runtime.
