# Arquitetura e Gerenciamento de Pacotes no HP-HL (SDK v1 & v2)

Este documento especifica a arquitetura oficial do sistema de pacotes, módulos externos e distribuição de bibliotecas da linguagem **HP-HL**, cobrindo o comportamento do SDK atual (**v1.4.0-dev**) e o planejamento para o **SDK v2**.

---

## 1. Visão Geral

O ecossistema do HP-HL adota um modelo híbrido e eficiente de gerenciamento de dependências, inspirado na simplicidade do **Cargo** (Rust), na familiaridade visual do **NuGet** (Visual Studio) e no controle de alto desempenho exigido por motores de jogos e sistemas críticos.

Os pacotes no HP-HL são divididos em duas categorias:
1. **Pacotes Oficiais (Core Ecosystem):** Módulos mantidos pelo time central da linguagem (ex: `vulkan`, `imgui`, `skia`, `window`, `math3d`, `audio`, `tensor`, `autograd`, `nn`, `cv`, `llm`, `rl`, `net`, `sql`, `meshoptimizer`, `dlss`, `nrd`, `system`). São distribuídos via repositório oficial no GitHub e gerenciados com 1 clique pela IDE.
2. **Pacotes de Terceiros e da Comunidade:** Bibliotecas, engines, drivers ou plugins criados por desenvolvedores externos. Não exigem cadastro central obrigatório: basta arrastar a pasta do pacote para o diretório de pacotes do SDK para que fiquem instantaneamente disponíveis em qualquer projeto.

---

## 2. Estrutura de Diretórios no SDK

O instalador do SDK do HP-HL no Windows padroniza a instalação na raiz do disco:

```
C:\HPHL\
├── bin\                      # Binários executáveis (hphlc.exe, HPHL_IDE.exe, ferramentas)
├── include\                  # Cabeçalhos do runtime C (runtime.h, runtime_api.h)
├── lib\                      # Bibliotecas estáticas do compilador e LLVM
├── docs\                     # Documentação offline e tutoriais
└── packages\                 # REPOSITÓRIO GLOBAL DE PACOTES (Oficiais e Comunidade)
    ├── vulkan\
    ├── imgui\
    ├── skia\
    ├── math3d\
    ├── audio\
    ├── tensor\
    ├── net\
    ├── sql\
    └── [pacotes_de_terceiros]\ # Pastas arrastadas pela comunidade
```

### Por que `C:\HPHL\packages`?
* **Ponto Único da Máquina:** Todos os projetos de um desenvolvedor podem reutilizar os mesmos pacotes instalados sem duplicar centenas de megabytes de código ou DLLs nativas em cada pasta.
* **Resolução Universal:** O compilador `hphlc.exe` e os manifestos `hpproj.json` incluem `-I C:\HPHL\packages` por padrão, tornando o comando `import nome_pacote;` imediatamente funcional.
* **Facilidade para Desenvolvedores:** Desenvolvedores que criam pacotes não precisam compilar instaladores complexos: basta compartilhar a pasta do pacote para que outros usuários a arrastem para `C:\HPHL\packages`.

---

## 3. Pacotes Oficiais: Download e Instalação

### Distribuição via GitHub
Os pacotes oficiais residem no repositório oficial do GitHub do HP-HL:
`https://github.com/velaface/hphl` (ou submodule / release de pacotes).

### Pela IDE (Navegador de Pacotes)
A **HP-HL IDE pre-release v0.2** possui um **Package Browser** dedicado (acessível pelo menu `Opções > Navegador de Pacotes`, pela barra de ferramentas `Pacotes` ou pelo atalho `Ctrl+Shift+B`):

1. **Aba "Navegar (Browse)":** Exibe o catálogo completo de pacotes oficiais, filtráveis por categoria (*Gráficos & Jogos*, *IA & Deep Learning*, *Rede & Banco de Dados*, *Sistema*).
2. **Instalação com 1 Clique:** Clicar em **Instalar no Projeto**:
   * Adiciona o pacote ao array `"packages"` do manifesto `hpproj.json` e injeta automaticamente o diretório do pacote em `HPHL_LIBDIR` e `PATH` ao compilar/executar.
   * Registra as DLLs nativas necessárias (ex: `cimgui.dll`, `cskia.dll`, `hphl_audio.dll`, `sqlite3.dll`) no array `"copyDlls"`.
   * Salva as configurações no disco e sincroniza as DLLs.
3. **Sincronização de DLLs:** O botão **Sincronizar DLLs** copia automaticamente os binários dinâmicos compilados para a pasta de saída do projeto (`build/bin/`), garantindo que o `.exe` rode sem erros de "DLL não encontrada".

---

## 4. Pacotes de Terceiros e da Comunidade: Modelo Drag & Drop

Para pacotes criados por terceiros que não fazem parte do repositório central:

1. **Como Instalar um Pacote de Terceiro:**
   * O usuário recebe ou baixa a pasta do pacote (ex: `meu_motor_fisico` ou `discord_rpc`).
   * Abre a pasta global de pacotes clicando no botão **`[ 📂 Pasta SDK (C:\HPHL\packages) ]`** na barra superior do Navegador de Pacotes da IDE (ou navegando até `C:\HPHL\packages` no Windows Explorer).
   * **Arrasta e solta** a pasta do pacote para dentro de `C:\HPHL\packages`.
2. **Reconhecimento Automático:**
   * A IDE e o compilador reconhecem a pasta imediatamente.
   * O código agora pode simplesmente chamar:
     ```hphl
     import meu_motor_fisico;
     ```
3. **Visualização no Explorador da IDE:**
   * No painel esquerdo da IDE (*Explorador de Arquivos*), a árvore exibe o nó `📦 Dependências (N)`.
   * O pacote recém-adicionado pode ser selecionado e inspecionado visualmente.

---

## 5. Anatomia de um Pacote HP-HL (`package.hpkg`)

Todo pacote deve possuir uma pasta com seu nome e, opcionalmente, um manifesto `package.hpkg` contendo seus metadados:

### Exemplo de Estrutura de Arquivos:
```
C:\HPHL\packages\meu_modulo\
├── package.hpkg          # Metadados do pacote (Nome, Versão, Autor, Licença)
├── lib.hphl              # Ponto de entrada exportado pelo pacote
├── modulo_interno.hphl   # Módulos e classes auxiliares
└── bin\
    └── meu_modulo.dll    # (Opcional) DLL nativa C/C++ vinculada via FFI
```

### Exemplo de Manifesto `package.hpkg`:
```
package {
  name: "meu_modulo",
  version: "1.0.0",
  description: "Biblioteca de física e colisões 3D para HP-HL",
  author: "Nome do Autor / Comunidade",
  license: "MIT"
}
```

### Exemplo de Ponto de Entrada `lib.hphl`:
```hphl
module meu_modulo;

public class FisicoMundo {
  public double gravidade;
  public FisicoMundo() {
    this.gravidade = -9.81;
  }
  public void SimularPasso(double dt) {
    // Cálculo de física
  }
}
```

---

## 6. Integração com o Compilador e `hpproj.json`

### Diretórios de Include Padrão
Quando um projeto HP-HL é criado ou configurado, o arquivo `hpproj.json` define:

```json
{
  "name": "MeuJogo",
  "version": "1.0.0",
  "entry": "main.hphl",
  "backend": "llvm",
  "opt": 2,
  "packages": [
    "vulkan",
    "math3d",
    "meu_modulo"
  ],
  "includeDirs": [
    "C:\\HPHL\\packages",
    "C:\\Projetos\\HPHL\\packages",
    "."
  ],
  "copyDlls": [
    { "package": "vulkan", "dll": "vulkan-1.dll" }
  ]
}
```

### Linha de Comando do Compilador
O compilador `hphlc.exe` recebe as pastas como flags `-I`:
```powershell
hphlc.exe main.hphl -o build/bin/MeuJogo.exe -I C:\HPHL\packages -I .
```

---

## 7. Roteiro para o SDK v2 (Roadmap Oficial)

Para o lançamento do **SDK v2**, o ecossistema de pacotes expandirá com as seguintes funcionalidades:

| Funcionalidade | Descrição | Status Planejado |
| :--- | :--- | :--- |
| **CLI `hphl pkg`** | Comandos de linha de terminal: `hphl pkg install <nome>`, `hphl pkg update`, `hphl pkg remove`. | **SDK v2** |
| **Download Git Direto** | Suporte a URLs diretas: `hphl pkg install github.com/autor/repo`. | **SDK v2** |
| **Verificação Criptográfica** | Validação de integridade via **SHA-512** e assinaturas digitais **Ed25519** (mecanismo já nativo no compilador HP-HL). | **SDK v2** |
| **Indexador Web Comunitário** | Registro online de pacotes da comunidade pesquisável pela web e sincronizado na IDE. | **SDK v2** |
| **Gerenciamento de Versões Semânticas** | Resolução automática de conflitos de dependências (SemVer `^1.0.0`, `>=2.1.0`). | **SDK v2** |
| **Instalador Oficial do SDK v2** | Assistente `.exe` que já cria e configura `C:\HPHL\packages` com permissões de usuário e atalhos na barra do sistema. | **SDK v2** |
