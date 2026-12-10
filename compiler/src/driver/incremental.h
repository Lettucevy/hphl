#pragma once
#include <string>
#include <vector>
#include <unordered_map>
#include <unordered_set>
#include <memory>
#include "ast/ast.h"
#include "json/json.h"

namespace hphl {

struct CachedFileEntry {
  std::string filePath;       // caminho canônico/normalizado do arquivo .hphl
  long long mtime = 0;        // timestamp de última modificação
  long long size = 0;         // tamanho em bytes do arquivo
  std::string srcHash;        // SHA-256 do conteúdo integral
  std::string abiHash;        // SHA-256 das declarações públicas (interface/ABI)
  std::string objRelPath;     // caminho relativo do .o dentro de .cache/
  std::vector<std::string> imports; // caminhos de arquivos importados diretamente
};

class IncrementalCache {
public:
  IncrementalCache() = default;

  // Inicializa o cache incremental para um diretório base (ex.: pasta do projeto ou outBase),
  // alvo/backend ("x64" ou "llvm"), caminho do executável do compilador e nome do alvo/executável opcional.
  // Retorna true se inicializado com sucesso.
  bool init(const std::string& baseDir, const std::string& backend, const std::string& compilerExePath, const std::string& targetName = "");

  // Retorna o diretório raiz do cache (ex.: "build/.cache")
  const std::string& cacheDir() const { return cacheDir_; }

  // Retorna o subdiretório do backend (ex.: "build/.cache/x64")
  const std::string& backendDir() const { return backendDir_; }

  // Determina se o arquivo precisa ser recompilado com base em mtime, tamanho e SHA-256.
  // Preenche outSrcHash com o hash calculado do conteúdo.
  bool needsRecompile(const std::string& filePath, const std::string& srcContent, std::string& outSrcHash);

  // Computa o hash de interface pública (ABI Hash) para uma lista de declarações AST de um arquivo.
  static std::string computeAbiHash(const std::vector<const Decl*>& decls);

  // Propaga invalidação: dado o conjunto de arquivos diretamente modificados,
  // se o abiHash tiver mudado, adiciona os arquivos dependentes a outToRecompile.
  void propagateInvalidations(
      const std::unordered_set<std::string>& directlyModified,
      const std::unordered_map<std::string, std::string>& newAbiHashes,
      std::unordered_set<std::string>& outToRecompile);

  // Atualiza ou insere o registro de um arquivo no cache em memória.
  void recordFile(const std::string& filePath, long long mtime, long long size,
                  const std::string& srcHash, const std::string& abiHash,
                  const std::string& objRelPath, const std::vector<std::string>& imports);

  // Retorna o caminho de objeto .o correspondente a um arquivo-fonte .hphl.
  // Cria subdiretórios pais se necessário.
  std::string getObjectPath(const std::string& filePath) const;

  // Retorna a lista de todos os arquivos .o existentes no cache para os arquivos ativos.
  std::vector<std::string> getAllObjectPaths(const std::vector<std::string>& activeSourceFiles) const;

  // Salva o manifest.json em disco.
  bool saveManifest();

  // Limpa todo o cache em disco para o backend atual.
  bool clean();

  // Retorna o hash do compilador registrado
  const std::string& compilerHash() const { return compilerHash_; }

  // Consulta o registro existente de um arquivo (nullptr se inexistente)
  const CachedFileEntry* getEntry(const std::string& filePath) const;

  // Normaliza separadores de caminho (/ vs \)
  static std::string normalizePath(const std::string& p);

private:
  std::string baseDir_;
  std::string backend_;
  std::string cacheDir_;
  std::string backendDir_;
  std::string compilerHash_;
  std::string manifestPath_;
  bool isFresh_ = true; // true se o cache era novo/inválido
  std::unordered_map<std::string, CachedFileEntry> entries_;
};

// Retorna o caminho absoluto do executável do processo atual (hphlc.exe).
std::string getSelfExecutablePath();

} // namespace hphl
