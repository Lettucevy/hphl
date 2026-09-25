# HP-HL Studio IDE v2.0

> Ambiente Integrado de Desenvolvimento (IDE) oficial, leve e de alta performance, escrito **100% nativo em HP-HL**.

O **HP-HL Studio** foi construído para servir como o ambiente primário de edição, navegação e compilação para desenvolvedores HP-HL. Ele substitui a antiga implementação baseada em C# Avalonia por um binário AOT ultraleve (~400 KB) compilado diretamente pelo backend LLVM da linguagem.

---

## ✨ Recursos

* **100% Escrito em HP-HL**: Demonstração completa de dogfooding da linguagem e dos seus pacotes oficiais.
* **Interface Gráfica com `hphl.ui`**: Menus imediatos, painéis encaixáveis, abas de arquivos e renderização de fontes e formas geométricas aceleradas.
* **Gerenciamento de Abas**: Suporte a múltiplos arquivos abertos simultaneamente, com detecção de estado modificado (`dirty`).
* **Editor de Código com Syntax Highlighting**: Realce de sintaxe em tempo real para palavras-chave (`module`, `import`, `class`, `struct`, `public`, `void`) e comentários.
* **Explorador de Arquivos do Projeto**: Navegação rápida entre arquivos do core, da stdlib e de pacotes oficiais (`packages/`).
* **Console e Terminal Integrados**: Execução direta de comandos do compilador `hphlc` com captura do código de saída do processo.
* **Atalhos Produtivos**:
  * `F7`: Compilar projeto com otimizações (`-O2`).
  * `F5`: Compilar e rodar o executável gerado.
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

O compilador `hphlc` com backend LLVM gerará o executável nativo `ide/HPHLStudio.exe`.

---

## 🏗️ Estrutura de Arquivos

```text
ide/
├── EditorTab.hphl     # Modelo de documento, buffer de linhas e operações de disco
├── IdeApp.hphl        # Aplicação principal, gerenciamento de janelas e layout dos painéis
├── Main.hphl          # Ponto de entrada (Main), inicialização da janela e loop de 60 FPS
├── build_ide.ps1      # Script de compilação automatizada via hphlc
└── package.hpkg       # Manifesto de pacote padrão do HP-HL
```
