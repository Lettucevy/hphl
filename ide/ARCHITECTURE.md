# Arquitetura do HP-HL Studio IDE v2.0

## 1. Visão Geral

O HP-HL Studio IDE opera como uma aplicação nativa de desktop de ciclo imediato/retained com renderização contínua a 60 quadros por segundo. A arquitetura é orientada a dados e desacoplada em três camadas principais:

```
+------------------------------------------------------------------------+
|                               Main.hphl                                |
|        (Criação de Window, Contexto UI e Ciclo de Renderização)        |
+------------------------------------+-----------------------------------+
                                     |
                                     v
+------------------------------------+-----------------------------------+
|                               IdeApp.hphl                              |
|   - Barra de Menus (Novo, Salvar, Compilar, Executar)                  |
|   - Painel de Arquivos (Explorador de Árvore)                          |
|   - Barra de Abas & Viewport do Editor de Texto                        |
|   - Painel Inferior de Terminal & Saída do Compilador                  |
|   - Barra de Status                                                    |
+------------------------------------+-----------------------------------+
                                     |
                                     v
+------------------------------------+-----------------------------------+
|                             EditorTab.hphl                             |
|      (Buffer de Linhas list<string>, Carregamento e Persistência)      |
+------------------------------------------------------------------------+
```

---

## 2. Subsistemas

### 2.1 Modelo de Documento e Buffer (`EditorTab`)
* Mantém o buffer de linhas (`list<string> lines`).
* Lê o conteúdo utilizando `read_lines(filePath)` nativo da biblioteca padrão.
* Se o arquivo não existir ou for novo, instancia um esqueleto padrão de módulo HP-HL v2.
* Grava de volta com segurança via `write_lines(filePath, lines)` e limpa a flag `dirty`.

### 2.2 Layout e Renderização (`IdeApp`)
* **Top Bar (26px):** Desenha a barra de menus suspensa usando os helpers `BeginMenuBar` e `MenuItem`.
* **Explorador Esquerdo (230px):** Lista os arquivos de interesse do projeto, permitindo troca dinâmica de abas.
* **Área Central do Editor:**
  * Aba superior com destaque de seleção ativa.
  * Gutter lateral (38px) com numeração sequencial das linhas.
  * Parser leve de tokens de texto na renderização para aplicar cores de syntax highlighting (azul para palavras-chave, verde para comentários, cinza claro para identificadores gerais).
* **Console Inferior (150px):** Exibe o histórico de builds e execuções realizadas via subprocessos do sistema.
* **Barra de Status Inferior (24px):** Notifica o programador sobre ações salvas, status de compilação e informações de arquitetura.

### 2.3 Compilação e Execução
* O método `BuildProject()` invoca o compilador `hphlc.exe` via comando de sistema nativo com os flags `-I packages` e `-O2`.
* O método `RunProject()` executa o binário resultante imediatamente e registra o código de retorno no console do editor.
