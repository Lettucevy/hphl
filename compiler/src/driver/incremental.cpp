#include "driver/incremental.h"
#include "loader/pkgfetch.h"
#include <filesystem>
#include <fstream>
#include <sstream>
#include <iostream>
#include <algorithm>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <unistd.h>
#include <limits.h>
#endif

namespace fs = std::filesystem;

namespace hphl {

std::string getSelfExecutablePath() {
#ifdef _WIN32
  char buf[MAX_PATH];
  DWORD len = GetModuleFileNameA(NULL, buf, MAX_PATH);
  if (len > 0) return std::string(buf, len);
#elif defined(__linux__)
  char buf[PATH_MAX];
  ssize_t len = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
  if (len > 0) {
    buf[len] = '\0';
    return std::string(buf);
  }
#endif
  return "";
}

std::string IncrementalCache::normalizePath(const std::string& p) {
  std::string out;
  try {
    out = fs::path(p).lexically_normal().string();
  } catch (...) {
    out = p;
  }
  for (char& c : out) {
    if (c == '\\') c = '/';
#ifdef _WIN32
    if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
#endif
  }
  // Remove "./" no início se houver
  if (out.rfind("./", 0) == 0) {
    out = out.substr(2);
  }
  return out;
}

bool IncrementalCache::init(const std::string& baseDir, const std::string& backend, const std::string& compilerExePath, const std::string& targetName) {
  baseDir_ = normalizePath(baseDir);
  backend_ = backend;
  cacheDir_ = baseDir_ + "/.cache";
  if (!targetName.empty()) {
    cacheDir_ += "/" + targetName;
  }
  backendDir_ = cacheDir_ + "/" + backend_;
  manifestPath_ = cacheDir_ + "/manifest_" + backend_ + ".json";

  std::error_code ec;
  fs::create_directories(backendDir_, ec);
  if (ec) {
    std::cerr << "hphlc: aviso: nao foi possivel criar diretorio de cache: " << backendDir_ << " (" << ec.message() << ")\n";
    return false;
  }

  // Hash do compilador
  std::string compExe = compilerExePath.empty() ? getSelfExecutablePath() : compilerExePath;
  if (!compExe.empty() && fs::exists(compExe)) {
    compilerHash_ = sha256File(compExe);
  }

  // Tenta carregar manifest existente
  if (fs::exists(manifestPath_)) {
    std::ifstream f(manifestPath_, std::ios::binary);
    if (f) {
      std::string jsonText((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
      f.close();

      try {
        JsonValue root = parseJson(jsonText);
        std::string cachedCompHash = root["compiler_hash"].asString();
        std::string cachedBackend = root["target"].asString();

        // Se o compilador mudou ou o backend não bate, invalida tudo para segurança
        if (!compilerHash_.empty() && cachedCompHash != compilerHash_) {
          std::cout << "hphlc: incremental: compilador hphlc atualizado, limpando cache stale\n";
          clean();
          fs::create_directories(backendDir_, ec);
          isFresh_ = true;
          return true;
        }

        if (cachedBackend == backend_) {
          const JsonValue& filesObj = root["files"];
          for (size_t i = 0; i < filesObj.memberCount(); i++) {
            const auto& m = filesObj.memberAt(i);
            const std::string& pathKey = m.first;
            const JsonValue& val = m.second;

            CachedFileEntry entry;
            entry.filePath = pathKey;
            entry.mtime = val["mtime"].asInt();
            entry.size = val["size"].asInt();
            entry.srcHash = val["src_hash"].asString();
            entry.abiHash = val["abi_hash"].asString();
            entry.objRelPath = val["obj_file"].asString();

            const JsonValue& imps = val["imports"];
            for (size_t j = 0; j < imps.size(); j++) {
              entry.imports.push_back(imps.at(j).asString());
            }

            entries_[pathKey] = entry;
          }
          isFresh_ = false;
        }
      } catch (...) {
        // Erro ao parsear manifest antigo: trata como novo
        isFresh_ = true;
        entries_.clear();
      }
    }
  }

  return true;
}

const CachedFileEntry* IncrementalCache::getEntry(const std::string& filePath) const {
  std::string norm = normalizePath(filePath);
  auto it = entries_.find(norm);
  if (it != entries_.end()) return &it->second;
  return nullptr;
}

bool IncrementalCache::needsRecompile(const std::string& filePath, const std::string& srcContent, std::string& outSrcHash) {
  std::string norm = normalizePath(filePath);
  outSrcHash = sha256Hex(srcContent);

  auto it = entries_.find(norm);
  if (it == entries_.end()) {
    return true; // Arquivo novo
  }

  const CachedFileEntry& entry = it->second;

  // Verifica se o arquivo .o realmente existe fisicamente no disco
  std::string objPath = backendDir_ + "/" + entry.objRelPath;
  if (!fs::exists(objPath)) {
    return true; // .o ausente, precisa gerar
  }

  // Checagem rápida O(1) de mtime e tamanho
  std::error_code ec;
  auto ftime = fs::last_write_time(filePath, ec);
  if (!ec) {
    long long currMtime = std::chrono::duration_cast<std::chrono::seconds>(ftime.time_since_epoch()).count();
    long long currSize = (long long)fs::file_size(filePath, ec);
    if (!ec && currMtime == entry.mtime && currSize == entry.size) {
      return false; // Metadados inalterados, cache hit imediato!
    }
  }

  // Se o mtime mudou, confirma pelo hash do conteúdo
  if (entry.srcHash == outSrcHash) {
    return false; // Conteúdo idêntico (ex.: timestamp atualizado por git/touch)
  }

  return true; // Conteúdo realmente mudou
}

static std::string formatTypeForAbi(const Type& t) {
  switch (t.kind) {
    case Type::Kind::Void: return "void";
    case Type::Kind::Int: return "int" + (t.bits != 64 ? std::to_string(t.bits) : "");
    case Type::Kind::UInt: return "uint" + (t.bits != 64 ? std::to_string(t.bits) : "");
    case Type::Kind::Float: return "float" + (t.bits != 64 ? std::to_string(t.bits) : "");
    case Type::Kind::Bool: return "bool";
    case Type::Kind::Char: return "char";
    case Type::Kind::String: return "string";
    case Type::Kind::Ptr: return "ptr" + (t.elem ? "<" + formatTypeForAbi(*t.elem) + ">" : "");
    case Type::Kind::Handle: return "handle:" + t.name;
    case Type::Kind::Class: {
      std::string s = "class:" + t.name;
      if (!t.genericArgs.empty()) {
        s += "<";
        for (size_t i = 0; i < t.genericArgs.size(); i++) {
          if (i > 0) s += ",";
          s += formatTypeForAbi(t.genericArgs[i]);
        }
        s += ">";
      }
      return s;
    }
    case Type::Kind::Enum: return "enum:" + t.name;
    case Type::Kind::Array:
      return formatTypeForAbi(t.elem ? *t.elem : Type()) + "[" + std::to_string(t.arraySize) + "]";
    case Type::Kind::List:
      return "list<" + formatTypeForAbi(t.elem ? *t.elem : Type()) + ">";
    case Type::Kind::Map:
      return "map<" + formatTypeForAbi(t.elem ? *t.elem : Type()) + "," + formatTypeForAbi(t.elem2 ? *t.elem2 : Type()) + ">";
    case Type::Kind::Tuple: {
      std::string s = "(";
      for (size_t i = 0; i < t.tupleElems.size(); i++) {
        if (i > 0) s += ",";
        s += formatTypeForAbi(t.tupleElems[i]);
      }
      s += ")";
      return s;
    }
    case Type::Kind::Option:
      return "option<" + formatTypeForAbi(t.elem ? *t.elem : Type()) + ">";
    case Type::Kind::Result:
      return "result<" + formatTypeForAbi(t.elem ? *t.elem : Type()) + "," + formatTypeForAbi(t.elem2 ? *t.elem2 : Type()) + ">";
    case Type::Kind::Task:
      return "task<" + formatTypeForAbi(t.elem ? *t.elem : Type()) + ">";
    case Type::Kind::Channel:
      return "channel<" + formatTypeForAbi(t.elem ? *t.elem : Type()) + ">";
    default:
      return t.name.empty() ? "unknown" : t.name;
  }
}

std::string IncrementalCache::computeAbiHash(const std::vector<const Decl*>& decls) {
  std::ostringstream ss;

  for (const Decl* d : decls) {
    if (!d) continue;

    if (d->kind == DeclKind::Function) {
      const auto* fn = static_cast<const FunctionDecl*>(d);
      if (fn->access == Access::Public) {
        ss << "fn:" << fn->name << ":" << formatTypeForAbi(fn->returnType) << "(";
        for (const auto& p : fn->params) {
          if (p) ss << p->name << ":" << formatTypeForAbi(p->type) << ",";
        }
        ss << ");\n";
      }
    } else if (d->kind == DeclKind::Class) {
      const auto* cl = static_cast<const ClassDecl*>(d);
      if (cl->access == Access::Public) {
        ss << "class:" << cl->name;
        if (!cl->base.empty()) ss << " extends " << cl->base;
        ss << "{\n";
        for (const auto& f : cl->fields) {
          if (f) {
            ss << "  field:" << f->name << ":" << formatTypeForAbi(f->type) << ":" << (int)f->access << ";\n";
          }
        }
        for (const auto& m : cl->methods) {
          if (m && m->access == Access::Public) {
            ss << "  method:" << m->name << ":" << formatTypeForAbi(m->returnType) << "(";
            for (const auto& p : m->params) {
              if (p) ss << p->name << ":" << formatTypeForAbi(p->type) << ",";
            }
            ss << ");\n";
          }
        }
        ss << "}\n";
      }
    } else if (d->kind == DeclKind::Enum) {
      const auto* en = static_cast<const EnumDecl*>(d);
      if (en->access == Access::Public) {
        ss << "enum:" << en->name << "{\n";
        for (const auto& e : en->entries) {
          ss << "  " << e.name << "=" << e.value << "(";
          for (const auto& p : e.params) {
            ss << p.name << ":" << formatTypeForAbi(p.type) << ",";
          }
          ss << ");\n";
        }
        ss << "}\n";
      }
    } else if (d->kind == DeclKind::GlobalVar) {
      const auto* gv = static_cast<const VarDecl*>(d);
      if (gv->access == Access::Public) {
        ss << "var:" << gv->name << ":" << formatTypeForAbi(gv->type) << ";\n";
      }
    }
  }

  std::string fullAbi = ss.str();
  if (fullAbi.empty()) return "empty_abi";
  return sha256Hex(fullAbi);
}

void IncrementalCache::propagateInvalidations(
    const std::unordered_set<std::string>& directlyModified,
    const std::unordered_map<std::string, std::string>& newAbiHashes,
    std::unordered_set<std::string>& outToRecompile) {

  // Conjunto de arquivos cuja interface pública (ABI) mudou
  std::unordered_set<std::string> abiBrokenFiles;
  for (const std::string& modFile : directlyModified) {
    std::string norm = normalizePath(modFile);
    outToRecompile.insert(norm);

    auto itOld = entries_.find(norm);
    auto itNew = newAbiHashes.find(norm);

    if (itOld == entries_.end() || itNew == newAbiHashes.end() || itOld->second.abiHash != itNew->second) {
      abiBrokenFiles.insert(norm);
    }
  }

  // Se a ABI não quebrou em nenhum arquivo, nenhum dependente precisa ser invalidado!
  if (abiBrokenFiles.empty()) {
    return;
  }

  // Varrer todos os arquivos do cache e verificar quem importa os que tiveram ABI quebrada
  bool changed = true;
  while (changed) {
    changed = false;
    for (const auto& pair : entries_) {
      const std::string& file = pair.first;
      const CachedFileEntry& entry = pair.second;

      if (outToRecompile.count(file)) continue;

      for (const std::string& imp : entry.imports) {
        std::string normImp = normalizePath(imp);
        if (abiBrokenFiles.count(normImp)) {
          outToRecompile.insert(file);
          // O próprio arquivo recompilado pode potencialmente alterar tipos derivados
          abiBrokenFiles.insert(file);
          changed = true;
          break;
        }
      }
    }
  }
}

void IncrementalCache::recordFile(const std::string& filePath, long long mtime, long long size,
                                 const std::string& srcHash, const std::string& abiHash,
                                 const std::string& objRelPath, const std::vector<std::string>& imports) {
  std::string norm = normalizePath(filePath);
  CachedFileEntry entry;
  entry.filePath = norm;
  entry.mtime = mtime;
  entry.size = size;
  entry.srcHash = srcHash;
  entry.abiHash = abiHash;
  entry.objRelPath = objRelPath;

  for (const auto& imp : imports) {
    entry.imports.push_back(normalizePath(imp));
  }

  entries_[norm] = entry;
}

std::string IncrementalCache::getObjectPath(const std::string& filePath) const {
  std::string norm = normalizePath(filePath);
  // Transforma caminho em nome plano seguro (substitui / e : por _)
  std::string cleanName = norm;
  for (char& c : cleanName) {
    if (c == '/' || c == '\\' || c == ':') c = '_';
  }
  if (cleanName.size() > 5 && cleanName.substr(cleanName.size() - 5) == ".hphl") {
    cleanName = cleanName.substr(0, cleanName.size() - 5);
  }
  return backendDir_ + "/" + cleanName + ".o";
}

std::vector<std::string> IncrementalCache::getAllObjectPaths(const std::vector<std::string>& activeSourceFiles) const {
  std::vector<std::string> objs;
  for (const std::string& sf : activeSourceFiles) {
    std::string norm = normalizePath(sf);
    auto it = entries_.find(norm);
    if (it != entries_.end() && !it->second.objRelPath.empty()) {
      std::string fullObj = backendDir_ + "/" + it->second.objRelPath;
      if (fs::exists(fullObj)) {
        objs.push_back(fullObj);
      }
    } else {
      // Fallback para getObjectPath
      std::string expected = getObjectPath(norm);
      if (fs::exists(expected)) {
        objs.push_back(expected);
      }
    }
  }
  return objs;
}

bool IncrementalCache::saveManifest() {
  JsonValue root = JsonValue::makeObject();
  root["compiler_hash"] = JsonValue::makeString(compilerHash_);
  root["target"] = JsonValue::makeString(backend_);

  JsonValue filesObj = JsonValue::makeObject();
  for (const auto& pair : entries_) {
    const CachedFileEntry& e = pair.second;
    JsonValue fObj = JsonValue::makeObject();
    fObj["mtime"] = JsonValue::makeInt(e.mtime);
    fObj["size"] = JsonValue::makeInt(e.size);
    fObj["src_hash"] = JsonValue::makeString(e.srcHash);
    fObj["abi_hash"] = JsonValue::makeString(e.abiHash);
    fObj["obj_file"] = JsonValue::makeString(e.objRelPath);

    JsonValue impsArr = JsonValue::makeArray();
    for (const auto& imp : e.imports) {
      impsArr.push(JsonValue::makeString(imp));
    }
    fObj["imports"] = impsArr;

    filesObj[pair.first] = fObj;
  }

  root["files"] = filesObj;

  std::ofstream out(manifestPath_, std::ios::binary);
  if (!out) {
    std::cerr << "hphlc: aviso: nao foi possivel gravar manifesto incremental: " << manifestPath_ << "\n";
    return false;
  }

  out << root.serialize() << "\n";
  out.close();
  return true;
}

bool IncrementalCache::clean() {
  entries_.clear();
  std::error_code ec;
  if (fs::exists(backendDir_)) {
    fs::remove_all(backendDir_, ec);
  }
  if (fs::exists(manifestPath_)) {
    fs::remove(manifestPath_, ec);
  }
  return true;
}

} // namespace hphl
