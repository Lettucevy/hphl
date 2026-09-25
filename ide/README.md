# HP-HL IDE v2.0

> Ambiente Integrado de Desenvolvimento (IDE) oficial, leve e de alta performance, escrito **100% nativo em HP-HL**.

A **HP-HL IDE** é o ambiente primário e oficial de edição, navegação e compilação para desenvolvedores HP-HL. Totalmente desacoplada de runtimes externos, ela substitui a antiga implementação baseada em C# Avalonia por um binário AOT nativo ultraleve (~420 KB) gerado via backend LLVM com renderização a 60 FPS via `hphl.ui` e `hphl.window`.

---

## ✨ Recursos

* **100% Nativo em HP-HL**: Exemplo completo de dogfooding da linguagem e de seus pacotes oficiais (`math3d`, `window`, `ui`).
* **Edição de Texto em Tempo Real**:
  * Inserção de caracteres ASCII e símbolos.
  * Suporte a `Tab` (indentação automática com 2 espaços).
  * Quebra de linha inteligente com `Enter`.
  * Remoção com `Backspace` e `Delete` (com mescla de linhas).
  * Cursor interativo com posicionamento por clique do mouse e navegação via setas direcionais, `Home` e `End`.
  * Auto-scroll para manter a linha do cursor sempre visível.
* **Explorador Dinâmico do Projeto**: Escaneamento automático de pastas com `list_dir(path)` exibindo módulos `.hphl`, manifestos `.hpkg`, níveis `.lvl` e documentações `.md`.
* **Gerenciamento de Abas**: Multi-arquivo com indicador visual de alterações pendentes (`*`).
* **Editor com Syntax Highlighting**: Cores temáticas para palavras-chave, controle de fluxo e comentários.
* **Console e Terminal Integrados**: Execução direta de comandos do compilador `hphlc` com relatório de status e código de retorno.
* **Atalhos Produtivos**:
  * `F7`: Compilar projeto via `hphlc -O2`.
  * `F5`: Compilar e executar imediatamente.
  * `Ctrl+S`: Salvar arquivo da aba ativa.

---

## 🛠️ Compilação

Para compilar a IDE nativamente:

```powershell
# A partir da pasta ide/
.\build_ide.ps1

# Ou a partir da raiz do repositório
powershell -ExecutionPolicy Bypass -File ide\build_ide.ps1
```

O binário nativo `ide/HPHL_IDE.exe` será gerado.

---

## 🏗️ Estrutura de Arquivos

```text
ide/
├── EditorTab.hphl     # Buffer de texto, manipulação de cursor, inserção e deleção
├── IdeApp.hphl        # Layout visual, explorador dinâmico, loop de entrada e renderização
├── Main.hphl          # Ponto de entrada, inicialização de Window e ciclo a 60 FPS
├── build_ide.ps1      # Script de compilação automatizada via hphlc
└── package.hpkg       # Manifesto de pacote padrão do HP-HL
```

