#pragma once

// Versão do compilador (semver). Atualizar a cada release junto com CHANGELOG.md
// e o CHANGELOG.md [Unreleased]. Fonte única de verdade para --version, LSP
// serverInfo, mensagens de erro e RuntimeTag do crash.log.
// Convenção: "-dev" enquanto a milestone (v2) ainda está em desenvolvimento;
// ex: "1.4.0-dev" = rumo à v2, ainda não é release.
#define HPHL_VERSION "1.8.0-dev"