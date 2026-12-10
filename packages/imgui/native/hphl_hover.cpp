#include "textedit/TextEditor.h"
#include "imgui.h"
#include <string>
#include <vector>
#include <unordered_map>
#include <sstream>
#include <cctype>
#include <algorithm>
#include <chrono>
#include <cmath>

extern "C" const char* Hphl_RiIcon(const char* name);

// ============================================================================
// HP-HL v1.4.0-dev Rich Semantic Type & Symbol Engine
// ============================================================================

struct PrimitiveTypeInfo {
    const char* name;
    int bytes;
    int bits;
    int align;
    const char* category;
    const char* overflow_mode;
    const char* fp_mode;
    const char* storage_class;
    const char* hardware_repr;
    const char* description;
};

static const PrimitiveTypeInfo g_PrimitiveTypes[] = {
    // Tipos Inteiros Padrão
    { "int", 8, 64, 8, "Inteiro c/ Sinal (64-bit)", "wrap (two's complement)", "N/A", "Pilha / Registrador (%rax..%r15)", "QWORD / i64 Nativo", "Tipo inteiro nativo de 64 bits padrão do HP-HL. Opera com aritmética rápida de complemento de dois com wrap em overflow." },
    { "int64", 8, 64, 8, "Inteiro c/ Sinal (64-bit)", "wrap (two's complement)", "N/A", "Pilha / Registrador (%rax..%r15)", "QWORD / i64 Nativo", "Inteiro com sinal de 64 bits com representação em complemento de dois." },
    { "i64", 8, 64, 8, "Inteiro c/ Sinal (64-bit)", "wrap (two's complement)", "N/A", "Pilha / Registrador (%rax..%r15)", "QWORD / i64 Nativo", "Abreviação moderna para int64." },
    { "int32", 4, 32, 4, "Inteiro c/ Sinal (32-bit)", "wrap (two's complement)", "N/A", "Pilha / Registrador (%eax..%r15d)", "DWORD / i32", "Inteiro de 32 bits compacto com aritmética wrap padrão." },
    { "i32", 4, 32, 4, "Inteiro c/ Sinal (32-bit)", "wrap (two's complement)", "N/A", "Pilha / Registrador (%eax..%r15d)", "DWORD / i32", "Abreviação moderna para int32." },
    { "int16", 2, 16, 2, "Inteiro c/ Sinal (16-bit)", "wrap (two's complement)", "N/A", "Pilha / Registrador (%ax..%r15w)", "WORD / i16", "Inteiro de 16 bits para estruturas compactas e buffers." },
    { "i16", 2, 16, 2, "Inteiro c/ Sinal (16-bit)", "wrap (two's complement)", "N/A", "Pilha / Registrador (%ax..%r15w)", "WORD / i16", "Abreviação moderna para int16." },
    { "int8", 1, 8, 1, "Inteiro c/ Sinal (8-bit)", "wrap (two's complement)", "N/A", "Pilha / Registrador (%al..%r15b)", "BYTE / i8", "Inteiro de 8 bits assinado (-128 a 127)." },
    { "i8", 1, 8, 1, "Inteiro c/ Sinal (8-bit)", "wrap (two's complement)", "N/A", "Pilha / Registrador (%al..%r15b)", "BYTE / i8", "Abreviação moderna para int8." },

    // Tipos Inteiros Sem Sinal
    { "uint", 8, 64, 8, "Inteiro s/ Sinal (64-bit)", "wrap (módulo 2^64)", "N/A", "Pilha / Registrador (%rax..%r15)", "QWORD / u64 Nativo", "Inteiro sem sinal de 64 bits (0 a 18.446.744.073.709.551.615)." },
    { "uint64", 8, 64, 8, "Inteiro s/ Sinal (64-bit)", "wrap (módulo 2^64)", "N/A", "Pilha / Registrador (%rax..%r15)", "QWORD / u64 Nativo", "Inteiro sem sinal de 64 bits." },
    { "u64", 8, 64, 8, "Inteiro s/ Sinal (64-bit)", "wrap (módulo 2^64)", "N/A", "Pilha / Registrador (%rax..%r15)", "QWORD / u64 Nativo", "Abreviação para uint64." },
    { "uint32", 4, 32, 4, "Inteiro s/ Sinal (32-bit)", "wrap (módulo 2^32)", "N/A", "Pilha / Registrador (%eax..%r15d)", "DWORD / u32", "Inteiro sem sinal de 32 bits (0 a 4.294.967.295)." },
    { "u32", 4, 32, 4, "Inteiro s/ Sinal (32-bit)", "wrap (módulo 2^32)", "N/A", "Pilha / Registrador (%eax..%r15d)", "DWORD / u32", "Abreviação para uint32." },
    { "uint16", 2, 16, 2, "Inteiro s/ Sinal (16-bit)", "wrap (módulo 2^16)", "N/A", "Pilha / Registrador (%ax..%r15w)", "WORD / u16", "Inteiro sem sinal de 16 bits (0 a 65.535)." },
    { "u16", 2, 16, 2, "Inteiro s/ Sinal (16-bit)", "wrap (módulo 2^16)", "N/A", "Pilha / Registrador (%ax..%r15w)", "WORD / u16", "Abreviação para uint16." },
    { "uint8", 1, 8, 1, "Inteiro s/ Sinal (8-bit)", "wrap (módulo 2^8)", "N/A", "Pilha / Registrador (%al..%r15b)", "BYTE / u8", "Byte sem sinal (0 a 255)." },
    { "u8", 1, 8, 1, "Inteiro s/ Sinal (8-bit)", "wrap (módulo 2^8)", "N/A", "Pilha / Registrador (%al..%r15b)", "BYTE / u8", "Abreviação para uint8." },
    { "byte", 1, 8, 1, "Byte Binário Bruto", "wrap (módulo 256)", "N/A", "Pilha / Registrador (%al..%r15b)", "BYTE / u8", "Tipo de 1 byte (8 bits) usado para manipulação binária, buffers e rede." },
    { "char", 1, 8, 1, "Caractere ASCII / UTF-8 Code Unit", "wrap", "N/A", "Pilha / Registrador (%al..%r15b)", "BYTE / i8", "Caractere de 1 byte ou unidade de código UTF-8." },
    { "bool", 1, 8, 1, "Booleano Lógico", "N/A", "N/A", "Pilha / Registrador (Flags/AL)", "BYTE (0=false, 1=true)", "Valor de verdade booleano de 1 byte (true ou false)." },

    // Ponto Flutuante
    { "double", 8, 64, 8, "Ponto Flutuante Dupla Precisão", "N/A", "fast (FMA, reciprocal approx, no-traps)", "Registrador SIMD (%xmm0..%xmm15)", "IEEE 754 Binary64 / Double", "Ponto flutuante de 64 bits padrão do HP-HL com precisão de ~15-17 dígitos decimais. Modo fast-math ativo por padrão." },
    { "float64", 8, 64, 8, "Ponto Flutuante Dupla Precisão", "N/A", "fast (FMA, reciprocal approx, no-traps)", "Registrador SIMD (%xmm0..%xmm15)", "IEEE 754 Binary64", "Ponto flutuante de 64 bits." },
    { "f64", 8, 64, 8, "Ponto Flutuante Dupla Precisão", "N/A", "fast (FMA, reciprocal approx, no-traps)", "Registrador SIMD (%xmm0..%xmm15)", "IEEE 754 Binary64", "Abreviação para float64 / double." },
    { "float", 4, 32, 4, "Ponto Flutuante Simples Precisão", "N/A", "fast (FMA, reciprocal approx, no-traps)", "Registrador SIMD (%xmm0..%xmm15)", "IEEE 754 Binary32 / Float", "Ponto flutuante de 32 bits de alta performance com ~7 dígitos decimais. Ideal para computação gráfica, física e shaders." },
    { "float32", 4, 32, 4, "Ponto Flutuante Simples Precisão", "N/A", "fast (FMA, reciprocal approx, no-traps)", "Registrador SIMD (%xmm0..%xmm15)", "IEEE 754 Binary32", "Ponto flutuante de 32 bits." },
    { "f32", 4, 32, 4, "Ponto Flutuante Simples Precisão", "N/A", "fast (FMA, reciprocal approx, no-traps)", "Registrador SIMD (%xmm0..%xmm15)", "IEEE 754 Binary32", "Abreviação para float32." },

    // SIMD Vectors
    { "float4", 16, 128, 16, "Vetor SIMD Hardware (4x Float32)", "N/A", "fast (Vetorizado SSE/AVX2)", "Registrador SIMD 128-bit (%xmm)", "SIMD <4 x float>", "Vetor SIMD empacotado de 16 bytes (128 bits) contendo 4 floats de 32 bits. Mapeia diretamente para registradores XMM e instruções AVX/SSE2 sem overhead." },
    { "float8", 32, 256, 32, "Vetor SIMD Hardware (8x Float32)", "N/A", "fast (Vetorizado AVX-256)", "Registrador SIMD 256-bit (%ymm)", "SIMD <8 x float>", "Vetor SIMD de 32 bytes (256 bits) com 8 floats de 32 bits processados em ciclo único com AVX2 FMA." },
    { "double2", 16, 128, 16, "Vetor SIMD Hardware (2x Double64)", "N/A", "fast (Vetorizado SSE/AVX)", "Registrador SIMD 128-bit (%xmm)", "SIMD <2 x double>", "Vetor SIMD de 16 bytes contendo 2 doubles de 64 bits." },
    { "double4", 32, 256, 32, "Vetor SIMD Hardware (4x Double64)", "N/A", "fast (Vetorizado AVX-256)", "Registrador SIMD 256-bit (%ymm)", "SIMD <4 x double>", "Vetor SIMD de 32 bytes contendo 4 doubles de 64 bits." },
    { "int4", 16, 128, 16, "Vetor SIMD Inteiro (4x Int32)", "wrap (vetorizado)", "N/A", "Registrador SIMD 128-bit (%xmm)", "SIMD <4 x i32>", "Vetor SIMD empacotado de 16 bytes contendo 4 inteiros de 32 bits." },

    // Ponteiros e Estruturas Fundamentais
    { "ptr", 8, 64, 8, "Ponteiro de Memória Nativa", "N/A", "N/A", "Pilha / Registrador (%rax..%r15)", "Ponteiro 64-bit / u64", "Endereço de memória bruta não gerenciada de 64 bits. Permite interoperabilidade de custo zero com C/C++, FFI e APIs Vulkan/Win32." },
    { "string", 8, 64, 8, "Objeto String Imutável", "N/A", "N/A", "GC Generational Heap (TLAB)", "Ponteiro GC Heap + UTF-8", "String imutável codificada em UTF-8. A referência ocupa 8 bytes na pilha/registrador e o payload é gerenciado pelo coletor de lixo generacional de baixa latência." },
    { "list", 8, 64, 8, "Lista Dinâmica Genérica (Array)", "N/A", "N/A", "GC Generational Heap (TLAB)", "Ponteiro GC Heap + Buffer", "Vetor dinâmico gerenciado pelo GC com amortização O(1) de inserção e acesso por índice O(1)." },
    { "map", 8, 64, 8, "Tabela Hash Associativa", "N/A", "N/A", "GC Generational Heap (TLAB)", "Ponteiro GC Heap + Buckets", "Tabela de espalhamento (hash map) genérica com busca e inserção de tempo amortizado O(1)." },
    { "span", 16, 128, 8, "View Fat-Pointer Não Gerenciada", "checked (bounds-checked)", "N/A", "Pilha (Ponteiro + Comprimento)", "Fat Pointer { ptr, int64 }", "Fatia de memória contígua (view zero-copy) de 16 bytes contendo ponteiro para o início e contador de elementos. Sem alocação no heap." },
    { "slice", 16, 128, 8, "View Fat-Pointer Não Gerenciada", "checked (bounds-checked)", "N/A", "Pilha (Ponteiro + Comprimento)", "Fat Pointer { ptr, int64 }", "Sinônimo para span: view de memória leve e segura." },
    { "channel", 8, 64, 8, "Canal de Comunicação CSP", "N/A", "N/A", "Runtime de Concorrência HP-HL", "Ponteiro para Fila Lock-Free", "Canal de sincronização e troca de mensagens entre tarefas assíncronas concorrentes." },
    { "task", 8, 64, 8, "Handle de Tarefa Assíncrona", "N/A", "N/A", "ThreadPool Task Scheduler", "Ponteiro de Tarefa Prometida", "Representa uma operação assíncrona iniciada via spawn ou async. Pode ser aguardada via await." },
    { "void", 0, 0, 1, "Tipo Vazio / Sem Retorno", "N/A", "N/A", "N/A", "Tipo Unitário", "Indica ausência de valor de retorno ou função pura por efeito colateral." },

    { nullptr, 0, 0, 0, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr }
};

// ============================================================================
// Builtin Functions & Packages Registry
// ============================================================================

struct BuiltinDocInfo {
    const char* name;
    const char* signature;
    const char* return_info;
    const char* module_or_pkg;
    const char* description;
};

static const BuiltinDocInfo g_BuiltinDocs[] = {
    { "print", "void print(string msg)", "void (0 bytes)", "std.core", "Escreve a string informada na saída padrão do console (stdout) sem quebra de linha automática." },
    { "println", "void println(string msg)", "void (0 bytes)", "std.core", "Escreve a string informada na saída padrão seguida de caractere de quebra de linha ('\\n')." },
    { "toString", "string toString(int/double/bool val)", "string (8 bytes ref)", "std.core", "Converte um tipo primitivo (inteiro, ponto flutuante ou booleano) em sua representação textual string alocada no GC." },
    { "file_exists", "bool file_exists(string path)", "bool (1 byte)", "std.io", "Verifica se o arquivo especificado existe no sistema de arquivos local." },
    { "read_file", "string read_file(string path)", "string (8 bytes ref)", "std.io", "Lê integralmente o conteúdo de um arquivo de texto no disco e retorna como string UTF-8." },
    { "write_file", "bool write_file(string path, string content)", "bool (1 byte)", "std.io", "Cria ou sobrescreve o arquivo no caminho informado gravando o conteúdo string fornecido." },
    { "remove_file", "bool remove_file(string path)", "bool (1 byte)", "std.io", "Exclui o arquivo informado no disco. Retorna true em caso de sucesso." },
    { "read_lines", "list<string> read_lines(string path)", "list<string> (8 bytes ref)", "std.io", "Lê o arquivo particionando suas linhas em uma lista de strings dinâmicas no heap." },
    { "list_dir", "list<string> list_dir(string path)", "list<string> (8 bytes ref)", "std.io", "Enumera os arquivos e diretórios filhos contidos no caminho informado." },
    { "str_len", "int str_len(string s)", "int (8 bytes)", "std.string", "Retorna a quantidade de caracteres / code units da string informada em tempo O(1)." },
    { "sub_str", "string sub_str(string s, int start, int count)", "string (8 bytes ref)", "std.string", "Extrai uma substring a partir do índice de início com o comprimento determinado." },
    { "index_of", "int index_of(string s, string sub)", "int (8 bytes)", "std.string", "Localiza a primeira ocorrência da substring. Retorna o índice de início ou -1 se não encontrar." },
    { "last_index_of", "int last_index_of(string s, string sub)", "int (8 bytes)", "std.string", "Localiza a última ocorrência da substring na cadeia." },
    { "starts_with", "bool starts_with(string s, string prefix)", "bool (1 byte)", "std.string", "Verifica se a cadeia de caracteres inicia com o prefixo informado." },
    { "ends_with", "bool ends_with(string s, string suffix)", "bool (1 byte)", "std.string", "Verifica se a cadeia de caracteres termina com o sufixo informado." },
    { "replace", "string replace(string s, string old_sub, string new_sub)", "string (8 bytes ref)", "std.string", "Substitui todas as ocorrências de um trecho por outro no texto." },
    { "split", "list<string> split(string s, string sep)", "list<string> (8 bytes ref)", "std.string", "Divide uma string em múltiplas partes utilizando o separador informado." },
    { "trim", "string trim(string s)", "string (8 bytes ref)", "std.string", "Remove espaços em branco no início e final da cadeia." },
    { "up_case", "string up_case(string s)", "string (8 bytes ref)", "std.string", "Converte todos os caracteres da string para letras maiúsculas." },
    { "down_case", "string down_case(string s)", "string (8 bytes ref)", "std.string", "Converte todos os caracteres da string para letras minúsculas." },
    { "parse_int", "int parse_int(string s)", "int (8 bytes)", "std.conv", "Converte uma representação textual de número inteiro para valor escalar de 64 bits." },
    { "parse_double", "double parse_double(string s)", "double (8 bytes)", "std.conv", "Converte uma representação textual decimal para ponto flutuante de 64 bits IEEE 754." },
    { "now_ms", "int now_ms()", "int (8 bytes)", "std.time", "Retorna o timestamp atual em milissegundos desde o epoch." },
    { "clock_ns", "int clock_ns()", "int (8 bytes)", "std.time", "Retorna a leitura do cronômetro de alta precisão em nanossegundos (para profiling e benchmarks)." },
    { "ord", "int ord(string s, int index)", "int (8 bytes)", "std.string", "Retorna o código ASCII/Unicode do caractere na posição index." },
    { "chr", "string chr(int code)", "string (8 bytes ref)", "std.string", "Gera uma string contendo o caractere do código numérico correspondente." },
    { "mem_alloc", "ptr mem_alloc(int bytes)", "ptr (8 bytes)", "std.memory", "Aloca um bloco contíguo de memória nativa não gerenciada pelo GC com o número exato de bytes." },
    { "mem_free", "void mem_free(ptr p)", "void (0 bytes)", "std.memory", "Libera um bloco de memória nativa alocado previamente via mem_alloc." },
    { "mem_copy", "void mem_copy(ptr dest, ptr src, int bytes)", "void (0 bytes)", "std.memory", "Copia 'bytes' contíguos de memória da origem para o destino de forma vetorizada." },
    { "mem_zero", "void mem_zero(ptr p, int bytes)", "void (0 bytes)", "std.memory", "Zera completamente 'bytes' contíguos de memória nativa." },
    { "mem_peek_u8", "int mem_peek_u8(ptr p, int offset)", "int (8 bytes)", "std.memory", "Lê um byte sem sinal no endereço (p + offset)." },
    { "mem_poke_u8", "void mem_poke_u8(ptr p, int offset, int val)", "void (0 bytes)", "std.memory", "Escreve um byte no endereço (p + offset)." },
    { "mem_peek_i32", "int mem_peek_i32(ptr p, int offset)", "int (8 bytes)", "std.memory", "Lê um inteiro assinado de 32 bits no endereço (p + offset)." },
    { "mem_poke_i32", "void mem_poke_i32(ptr p, int offset, int val)", "void (0 bytes)", "std.memory", "Escreve um inteiro de 32 bits no endereço (p + offset)." },
    { "mem_peek_f64", "double mem_peek_f64(ptr p, int offset)", "double (8 bytes)", "std.memory", "Lê um double de 64 bits IEEE 754 no endereço (p + offset)." },
    { "mem_poke_f64", "void mem_poke_f64(ptr p, int offset, double val)", "void (0 bytes)", "std.memory", "Escreve um double de 64 bits no endereço (p + offset)." },
    { "mem_peek_ptr", "ptr mem_peek_ptr(ptr p, int offset)", "ptr (8 bytes)", "std.memory", "Lê um ponteiro nativo de 64 bits no endereço (p + offset)." },
    { "mem_poke_ptr", "void mem_poke_ptr(ptr p, int offset, ptr val)", "void (0 bytes)", "std.memory", "Escreve um ponteiro de 64 bits no endereço (p + offset)." },
    { "SystemRun", "int SystemRun(string cmd)", "int (8 bytes)", "std.os", "Executa um comando no shell do sistema operacional e aguarda seu término, retornando o código de saída (exit code)." },
    { "assert", "void assert(bool cond)", "void (0 bytes)", "std.debug", "Valida uma expressão em tempo de execução; se falsa, dispara relatório de crash e encerra o processo com diagnóstico." },
    { "panic", "void panic(string msg)", "void (0 bytes)", "std.core", "Dispara um erro irrecuperável que gera crash.log, crash.dmp e pilha de chamadas detalhada." },

    { nullptr, nullptr, nullptr, nullptr, nullptr }
};

// ============================================================================
// Expression Evaluator for Contextual Variable Values
// ============================================================================

struct EvalValue {
    enum Kind { None, Int, Float, Bool, String } kind = None;
    int64_t iVal = 0;
    double fVal = 0.0;
    bool bVal = false;
    std::string sVal = "";

    std::string ToString() const {
        if (kind == Int) return std::to_string(iVal);
        if (kind == Float) {
            char buf[64];
            snprintf(buf, sizeof(buf), "%.4g", fVal);
            return buf;
        }
        if (kind == Bool) return bVal ? "true" : "false";
        if (kind == String) return "\"" + sVal + "\"";
        return "";
    }

    bool IsNumeric() const { return kind == Int || kind == Float; }
    double AsFloat() const { return kind == Float ? fVal : (double)iVal; }
};

static inline std::string Trim(const std::string& s) {
    size_t start = s.find_first_not_of(" \t\r\n");
    if (start == std::string::npos) return "";
    size_t end = s.find_last_not_of(" \t\r\n");
    return s.substr(start, end - start + 1);
}

// Tokenizador leve para expressões de HP-HL
enum ExprTokType {
    EXPR_END, EXPR_INT, EXPR_FLOAT, EXPR_STR, EXPR_BOOL, EXPR_IDENT,
    EXPR_PLUS, EXPR_MINUS, EXPR_MUL, EXPR_DIV, EXPR_MOD,
    EXPR_LPAREN, EXPR_RPAREN, EXPR_OTHER
};

struct ExprToken {
    ExprTokType type;
    std::string text;
    int64_t iVal = 0;
    double fVal = 0.0;
    bool bVal = false;
};

static std::vector<ExprToken> TokenizeExpr(const std::string& expr) {
    std::vector<ExprToken> tokens;
    size_t i = 0;
    size_t n = expr.size();

    while (i < n) {
        char c = expr[i];
        if (isspace(c)) { i++; continue; }

        if (c == '"') {
            size_t j = i + 1;
            std::string s;
            while (j < n && expr[j] != '"') {
                if (expr[j] == '\\' && j + 1 < n) { s += expr[j + 1]; j += 2; }
                else { s += expr[j]; j++; }
            }
            if (j < n && expr[j] == '"') j++;
            ExprToken tok;
            tok.type = EXPR_STR;
            tok.text = s;
            tokens.push_back(tok);
            i = j;
            continue;
        }

        if (isdigit(c) || (c == '.' && i + 1 < n && isdigit(expr[i + 1]))) {
            size_t j = i;
            bool isFloat = false;
            while (j < n && (isdigit(expr[j]) || expr[j] == '.' || expr[j] == 'e' || expr[j] == 'E')) {
                if (expr[j] == '.') isFloat = true;
                j++;
            }
            std::string numStr = expr.substr(i, j - i);
            ExprToken tok;
            tok.text = numStr;
            try {
                if (isFloat) {
                    tok.type = EXPR_FLOAT;
                    tok.fVal = std::stod(numStr);
                } else {
                    tok.type = EXPR_INT;
                    tok.iVal = std::stoll(numStr);
                }
            } catch (...) {
                tok.type = EXPR_OTHER;
            }
            tokens.push_back(tok);
            i = j;
            continue;
        }

        if (isalpha(c) || c == '_') {
            size_t j = i;
            while (j < n && (isalnum(expr[j]) || expr[j] == '_')) j++;
            std::string id = expr.substr(i, j - i);
            ExprToken tok;
            tok.text = id;
            if (id == "true") {
                tok.type = EXPR_BOOL;
                tok.bVal = true;
            } else if (id == "false") {
                tok.type = EXPR_BOOL;
                tok.bVal = false;
            } else {
                tok.type = EXPR_IDENT;
            }
            tokens.push_back(tok);
            i = j;
            continue;
        }

        ExprToken tok;
        tok.text = std::string(1, c);
        if (c == '+') tok.type = EXPR_PLUS;
        else if (c == '-') tok.type = EXPR_MINUS;
        else if (c == '*') tok.type = EXPR_MUL;
        else if (c == '/') tok.type = EXPR_DIV;
        else if (c == '%') tok.type = EXPR_MOD;
        else if (c == '(') tok.type = EXPR_LPAREN;
        else if (c == ')') tok.type = EXPR_RPAREN;
        else tok.type = EXPR_OTHER;

        tokens.push_back(tok);
        i++;
    }

    ExprToken endTok;
    endTok.type = EXPR_END;
    tokens.push_back(endTok);
    return tokens;
}

class ExprParser {
public:
    ExprParser(const std::vector<ExprToken>& toks, const std::unordered_map<std::string, EvalValue>& vars)
        : m_tokens(toks), m_vars(vars), m_pos(0) {}

    EvalValue Parse() {
        return ParseExpr();
    }

private:
    const std::vector<ExprToken>& m_tokens;
    const std::unordered_map<std::string, EvalValue>& m_vars;
    size_t m_pos;

    const ExprToken& Peek() const {
        return m_tokens[m_pos < m_tokens.size() ? m_pos : m_tokens.size() - 1];
    }

    ExprToken Get() {
        const ExprToken& t = Peek();
        if (m_pos < m_tokens.size()) m_pos++;
        return t;
    }

    EvalValue ParseFactor() {
        const ExprToken& t = Peek();
        if (t.type == EXPR_PLUS) {
            Get();
            return ParseFactor();
        }
        if (t.type == EXPR_MINUS) {
            Get();
            EvalValue val = ParseFactor();
            if (val.kind == EvalValue::Int) { val.iVal = -val.iVal; return val; }
            if (val.kind == EvalValue::Float) { val.fVal = -val.fVal; return val; }
            return EvalValue();
        }
        if (t.type == EXPR_INT) {
            Get();
            EvalValue v; v.kind = EvalValue::Int; v.iVal = t.iVal; return v;
        }
        if (t.type == EXPR_FLOAT) {
            Get();
            EvalValue v; v.kind = EvalValue::Float; v.fVal = t.fVal; return v;
        }
        if (t.type == EXPR_STR) {
            Get();
            EvalValue v; v.kind = EvalValue::String; v.sVal = t.text; return v;
        }
        if (t.type == EXPR_BOOL) {
            Get();
            EvalValue v; v.kind = EvalValue::Bool; v.bVal = t.bVal; return v;
        }
        if (t.type == EXPR_IDENT) {
            Get();
            auto it = m_vars.find(t.text);
            if (it != m_vars.end()) return it->second;
            return EvalValue();
        }
        if (t.type == EXPR_LPAREN) {
            Get();
            EvalValue inside = ParseExpr();
            if (Peek().type == EXPR_RPAREN) Get();
            return inside;
        }
        return EvalValue();
    }

    EvalValue ParseTerm() {
        EvalValue left = ParseFactor();
        while (Peek().type == EXPR_MUL || Peek().type == EXPR_DIV || Peek().type == EXPR_MOD) {
            ExprTokType op = Get().type;
            EvalValue right = ParseFactor();
            if (!left.IsNumeric() || !right.IsNumeric()) return EvalValue();

            bool isF = (left.kind == EvalValue::Float || right.kind == EvalValue::Float);
            if (op == EXPR_MUL) {
                if (isF) { left.kind = EvalValue::Float; left.fVal = left.AsFloat() * right.AsFloat(); }
                else { left.kind = EvalValue::Int; left.iVal = left.iVal * right.iVal; }
            } else if (op == EXPR_DIV) {
                if (isF) {
                    double den = right.AsFloat();
                    left.kind = EvalValue::Float;
                    left.fVal = den != 0.0 ? (left.AsFloat() / den) : 0.0;
                } else {
                    if (right.iVal == 0) return EvalValue();
                    left.kind = EvalValue::Int;
                    left.iVal = left.iVal / right.iVal;
                }
            } else if (op == EXPR_MOD) {
                if (right.iVal == 0) return EvalValue();
                left.kind = EvalValue::Int;
                left.iVal = left.iVal % right.iVal;
            }
        }
        return left;
    }

    EvalValue ParseExpr() {
        EvalValue left = ParseTerm();
        while (Peek().type == EXPR_PLUS || Peek().type == EXPR_MINUS) {
            ExprTokType op = Get().type;
            EvalValue right = ParseTerm();

            if (op == EXPR_PLUS) {
                if (left.kind == EvalValue::String || right.kind == EvalValue::String) {
                    EvalValue v;
                    v.kind = EvalValue::String;
                    v.sVal = (left.kind == EvalValue::String ? left.sVal : left.ToString()) +
                             (right.kind == EvalValue::String ? right.sVal : right.ToString());
                    left = v;
                    continue;
                }
                if (!left.IsNumeric() || !right.IsNumeric()) return EvalValue();
                if (left.kind == EvalValue::Float || right.kind == EvalValue::Float) {
                    left.kind = EvalValue::Float;
                    left.fVal = left.AsFloat() + right.AsFloat();
                } else {
                    left.kind = EvalValue::Int;
                    left.iVal = left.iVal + right.iVal;
                }
            } else {
                if (!left.IsNumeric() || !right.IsNumeric()) return EvalValue();
                if (left.kind == EvalValue::Float || right.kind == EvalValue::Float) {
                    left.kind = EvalValue::Float;
                    left.fVal = left.AsFloat() - right.AsFloat();
                } else {
                    left.kind = EvalValue::Int;
                    left.iVal = left.iVal - right.iVal;
                }
            }
        }
        return left;
    }
};

static EvalValue EvaluateExpression(const std::string& exprStr, const std::unordered_map<std::string, EvalValue>& vars) {
    if (exprStr.empty()) return EvalValue();
    auto tokens = TokenizeExpr(exprStr);
    ExprParser parser(tokens, vars);
    return parser.Parse();
}

// ============================================================================
// Semantic Document Analyzer Cache
// ============================================================================

struct DocFieldInfo {
    std::string name;
    std::string type;
    int offset;
    int bytes;
};

struct DocClassInfo {
    std::string name;
    bool is_struct;
    bool is_soa;
    bool is_layout_c;
    std::string base_class;
    std::vector<std::string> interfaces;
    std::vector<DocFieldInfo> fields;
    std::vector<std::string> methods;
    int total_bytes;
    int line;
    std::string doc;
};

struct DocFuncInfo {
    std::string name;
    std::string return_type;
    int return_bytes;
    struct Param {
        std::string name;
        std::string type;
        std::string mode; // "value", "in", "out", "ref"
        int bytes;
    };
    std::vector<Param> params;
    bool is_async;
    bool is_comptime;
    bool is_extern;
    bool is_static;
    bool is_virtual;
    bool is_override;
    int line;
    std::string doc;
};

struct VarValueState {
    int line;              // Linha no arquivo (1-based)
    std::string value_str; // Ex: "0", "1", "2", "\"hello\""
    std::string expr_str;  // Expressão original: "num + 1" ou "(padrão inicial)"
};

struct DocVarInfo {
    std::string name;
    std::string type;
    std::string scope_func;
    int decl_line;
    std::string storage;
    std::string passing_mode;
    std::string overflow_mode;
    std::string fp_mode;
    std::string hardware_repr;
    int bytes;
    int bits;
    int align;
    std::string default_val;
    std::vector<VarValueState> value_history;
};

struct DocModuleInfo {
    std::string name;
    std::string file_path;
    std::vector<std::string> imported_modules;
    int line;
};

struct DocumentAnalysis {
    uint64_t version = 0;
    std::string current_module;
    std::vector<std::string> imports;
    std::unordered_map<std::string, DocClassInfo> classes;
    std::unordered_map<std::string, DocFuncInfo> functions;
    std::vector<DocVarInfo> local_vars;
};

static DocumentAnalysis g_DocAnalysis;

static const PrimitiveTypeInfo* FindPrimitiveType(const std::string& name) {
    for (int i = 0; g_PrimitiveTypes[i].name != nullptr; ++i) {
        if (name == g_PrimitiveTypes[i].name)
            return &g_PrimitiveTypes[i];
    }
    return nullptr;
}

static const BuiltinDocInfo* FindBuiltinDoc(const std::string& name) {
    for (int i = 0; g_BuiltinDocs[i].name != nullptr; ++i) {
        if (name == g_BuiltinDocs[i].name)
            return &g_BuiltinDocs[i];
    }
    return nullptr;
}

// Extrai tipo e políticas paramétricas (ex: int<32, wrap>, float<32, fast>, atomic<int, relaxed>)
static void ParseTypeDetails(const std::string& rawType, int& outBytes, int& outBits, int& outAlign,
                             std::string& outCategory, std::string& outOverflow, std::string& outFP,
                             std::string& outStorage, std::string& outHwRepr) {
    std::string base = rawType;
    std::string param;
    size_t lt = rawType.find('<');
    size_t gt = rawType.rfind('>');
    if (lt != std::string::npos && gt != std::string::npos && gt > lt) {
        base = rawType.substr(0, lt);
        param = rawType.substr(lt + 1, gt - lt - 1);
    }

    const PrimitiveTypeInfo* p = FindPrimitiveType(base);
    if (p) {
        outBytes = p->bytes;
        outBits = p->bits;
        outAlign = p->align;
        outCategory = p->category;
        outOverflow = p->overflow_mode;
        outFP = p->fp_mode;
        outStorage = p->storage_class;
        outHwRepr = p->hardware_repr;
    } else {
        outBytes = 8;
        outBits = 64;
        outAlign = 8;
        outCategory = "Tipo de Usuário / Estruturado";
        outOverflow = "N/A";
        outFP = "N/A";
        outStorage = "GC Heap / Pilha";
        outHwRepr = "Ponteiro 64-bit / Referência Heap";
    }

    if (!param.empty()) {
        if (base == "atomic") {
            outCategory = "Primitivo de Sincronização Atômica";
            outStorage = "Shared Memory / Heap";
            outOverflow = "Instrução Hardware LOCK CMPXCHG / XADD";
        }
        if (param.find("saturate") != std::string::npos) {
            outOverflow = "saturate (clamp no limite [MIN, MAX])";
        } else if (param.find("checked") != std::string::npos) {
            outOverflow = "checked (trap e crash dump em overflow)";
        } else if (param.find("wrap") != std::string::npos) {
            outOverflow = "wrap (two's complement aritmético)";
        }

        if (param.find("fast") != std::string::npos) {
            outFP = "fast-math (FMA contraction, reciprocal approx)";
        } else if (param.find("ieee") != std::string::npos) {
            outFP = "strict IEEE-754";
        }

        if (param.find("16") != std::string::npos && (base == "int" || base == "uint")) {
            outBytes = 2; outBits = 16; outAlign = 2;
        } else if (param.find("32") != std::string::npos && (base == "int" || base == "uint")) {
            outBytes = 4; outBits = 32; outAlign = 4;
        } else if (param.find("64") != std::string::npos && (base == "int" || base == "uint")) {
            outBytes = 8; outBits = 64; outAlign = 8;
        }
    }
}

static std::string GetDefaultValueForType(const std::string& type) {
    if (type == "int" || type == "int64" || type == "i64" ||
        type == "int32" || type == "i32" || type == "int16" || type == "i16" ||
        type == "int8" || type == "i8" || type == "uint" || type == "uint64" ||
        type == "u64" || type == "uint32" || type == "u32" || type == "uint16" ||
        type == "u16" || type == "uint8" || type == "u8" || type == "byte") {
        return "0";
    }
    if (type == "float" || type == "float32" || type == "f32" ||
        type == "double" || type == "float64" || type == "f64") {
        return "0.0";
    }
    if (type == "bool") return "false";
    if (type == "char") return "'\\0'";
    if (type == "string") return "\"\"";
    return "null";
}

// ============================================================================
// Lightweight Zero-Lag Document Parser & Contextual Simulator
// ============================================================================

static void AnalyzeDocument(TextEditor* editor) {
    if (!editor) return;
    uint64_t ver = editor->GetDocumentVersion();
    if (ver == g_DocAnalysis.version && ver != 0)
        return;

    g_DocAnalysis.version = ver;
    g_DocAnalysis.current_module = "main";
    g_DocAnalysis.imports.clear();
    g_DocAnalysis.classes.clear();
    g_DocAnalysis.functions.clear();
    g_DocAnalysis.local_vars.clear();

    int totalLines = (int)editor->GetTotalLines();
    std::string lastComment = "";
    std::string currentScopeFunc = "<global>";
    std::string currentScopeClass = "";
    int braceDepth = 0;

    std::unordered_map<std::string, EvalValue> currentVars;

    for (int l = 0; l < totalLines; ++l) {
        std::string raw = editor->GetLineTextAt(l);
        std::string line = Trim(raw);

        if (line.empty()) {
            lastComment.clear();
            continue;
        }

        // Rastrear profundidade de chaves {} para escopos de bloco
        for (char c : line) {
            if (c == '{') braceDepth++;
            else if (c == '}') {
                braceDepth--;
                if (braceDepth <= 0) {
                    braceDepth = 0;
                    currentScopeFunc = "<global>";
                    currentScopeClass = "";
                    currentVars.clear();
                }
            }
        }

        if (line.rfind("//", 0) == 0) {
            std::string c = Trim(line.substr(2));
            if (!lastComment.empty()) lastComment += " ";
            lastComment += c;
            continue;
        }

        // module <name>;
        if (line.rfind("module ", 0) == 0) {
            size_t semi = line.find(';');
            if (semi != std::string::npos) {
                g_DocAnalysis.current_module = Trim(line.substr(7, semi - 7));
            }
            lastComment.clear();
            continue;
        }

        // import <name>;
        if (line.rfind("import ", 0) == 0) {
            size_t semi = line.find(';');
            if (semi != std::string::npos) {
                g_DocAnalysis.imports.push_back(Trim(line.substr(7, semi - 7)));
            }
            lastComment.clear();
            continue;
        }

        // class or struct
        bool isClass = (line.find("class ") != std::string::npos);
        bool isStruct = (line.find("struct ") != std::string::npos);
        if (isClass || isStruct) {
            size_t kwPos = isClass ? line.find("class ") : line.find("struct ");
            size_t nameStart = kwPos + (isClass ? 6 : 7);
            while (nameStart < line.size() && isspace(line[nameStart])) nameStart++;

            size_t nameEnd = nameStart;
            while (nameEnd < line.size() && (isalnum(line[nameEnd]) || line[nameEnd] == '_')) nameEnd++;

            if (nameEnd > nameStart) {
                std::string cName = line.substr(nameStart, nameEnd - nameStart);
                DocClassInfo cls;
                cls.name = cName;
                cls.is_struct = isStruct;
                cls.is_soa = (line.find("soa") != std::string::npos);
                cls.is_layout_c = (line.find("layout(C)") != std::string::npos);
                cls.line = l + 1;
                cls.doc = lastComment;
                cls.total_bytes = 0;

                size_t colon = line.find(':', nameEnd);
                if (colon != std::string::npos) {
                    size_t bEnd = line.find('{', colon);
                    if (bEnd == std::string::npos) bEnd = line.size();
                    cls.base_class = Trim(line.substr(colon + 1, bEnd - colon - 1));
                }

                g_DocAnalysis.classes[cName] = cls;
                currentScopeClass = cName;
            }
            lastComment.clear();
            continue;
        }

        // Campos de struct/classe
        if (!currentScopeClass.empty() && line.find('(') == std::string::npos && line.find(';') != std::string::npos) {
            std::string fline = line;
            if (fline.rfind("public ", 0) == 0) fline = fline.substr(7);
            else if (fline.rfind("private ", 0) == 0) fline = fline.substr(8);
            size_t eq = fline.find('=');
            if (eq != std::string::npos) fline = fline.substr(0, eq);
            size_t sc = fline.find(';');
            if (sc != std::string::npos) fline = fline.substr(0, sc);
            fline = Trim(fline);

            size_t lastSp = fline.rfind(' ');
            if (lastSp != std::string::npos) {
                std::string fType = Trim(fline.substr(0, lastSp));
                std::string fName = Trim(fline.substr(lastSp + 1));
                if (!fName.empty() && (isalpha(fName[0]) || fName[0] == '_')) {
                    DocFieldInfo fi;
                    fi.name = fName;
                    fi.type = fType;
                    int b = 8, bits = 64, al = 8;
                    std::string cat, ov, fp, st, hw;
                    ParseTypeDetails(fType, b, bits, al, cat, ov, fp, st, hw);
                    fi.bytes = b;
                    auto& cls = g_DocAnalysis.classes[currentScopeClass];
                    fi.offset = cls.total_bytes;
                    cls.total_bytes += b;
                    cls.fields.push_back(fi);
                }
            }
        }

        // Assinatura de funções e métodos: void MyFunc(...) { ou int Foo(...)
        size_t parenOpen = line.find('(');
        size_t parenClose = line.find(')', parenOpen);
        if (parenOpen != std::string::npos && parenClose != std::string::npos && (line.find('{') != std::string::npos || l + 1 < totalLines)) {
            std::string beforeParen = Trim(line.substr(0, parenOpen));
            size_t namePos = beforeParen.rfind(' ');
            if (namePos != std::string::npos) {
                std::string fName = Trim(beforeParen.substr(namePos + 1));
                std::string retType = Trim(beforeParen.substr(0, namePos));
                if (retType.rfind("public ", 0) == 0) retType = Trim(retType.substr(7));
                if (retType.rfind("static ", 0) == 0) retType = Trim(retType.substr(7));

                if (!fName.empty() && (isalpha(fName[0]) || fName[0] == '_') &&
                    fName != "if" && fName != "while" && fName != "for" && fName != "switch") {
                    DocFuncInfo fn;
                    fn.name = fName;
                    fn.return_type = retType;
                    int b = 8, bits = 64, al = 8;
                    std::string cat, ov, fp, st, hw;
                    ParseTypeDetails(retType, b, bits, al, cat, ov, fp, st, hw);
                    fn.return_bytes = b;
                    fn.line = l + 1;
                    fn.doc = lastComment;
                    fn.is_async = (line.find("async") != std::string::npos);
                    fn.is_comptime = (line.find("comptime") != std::string::npos);
                    fn.is_extern = (line.find("extern") != std::string::npos);
                    fn.is_static = (line.find("static") != std::string::npos);
                    fn.is_virtual = (line.find("virtual") != std::string::npos);
                    fn.is_override = (line.find("override") != std::string::npos);

                    // Parse parâmetros
                    std::string paramsStr = line.substr(parenOpen + 1, parenClose - parenOpen - 1);
                    std::stringstream ss(paramsStr);
                    std::string ptoken;
                    while (std::getline(ss, ptoken, ',')) {
                        ptoken = Trim(ptoken);
                        if (ptoken.empty()) continue;
                        std::string mode = "por valor (cópia stack/registrador)";
                        if (ptoken.rfind("in ", 0) == 0) { mode = "in (zero-copy const ref)"; ptoken = Trim(ptoken.substr(3)); }
                        else if (ptoken.rfind("out ", 0) == 0) { mode = "out (referência de saída)"; ptoken = Trim(ptoken.substr(4)); }
                        else if (ptoken.rfind("ref ", 0) == 0) { mode = "ref (referência bidirecional)"; ptoken = Trim(ptoken.substr(4)); }

                        size_t psp = ptoken.rfind(' ');
                        if (psp != std::string::npos) {
                            std::string pType = Trim(ptoken.substr(0, psp));
                            std::string pName = Trim(ptoken.substr(psp + 1));
                            DocFuncInfo::Param param;
                            param.name = pName;
                            param.type = pType;
                            param.mode = mode;
                            int pb = 8, pbits = 64, pal = 8;
                            std::string pcat, pov, pfp, pst, phw;
                            ParseTypeDetails(pType, pb, pbits, pal, pcat, pov, pfp, pst, phw);
                            param.bytes = pb;
                            fn.params.push_back(param);

                            // Registrar parâmetro no escopo da função
                            DocVarInfo vi;
                            vi.name = pName;
                            vi.type = pType;
                            vi.scope_func = fName;
                            vi.decl_line = l + 1;
                            vi.passing_mode = mode;
                            vi.storage = (mode.find("zero-copy") != std::string::npos) ? "Referência Ponteiro (8 bytes)" : "Pilha / Registrador";
                            vi.overflow_mode = pov;
                            vi.fp_mode = pfp;
                            vi.hardware_repr = phw;
                            vi.bytes = pb;
                            vi.bits = pbits;
                            vi.align = pal;
                            vi.default_val = GetDefaultValueForType(pType);

                            VarValueState vvs;
                            vvs.line = l + 1;
                            vvs.value_str = "(parâmetro de entrada)";
                            vvs.expr_str = "(argumento de chamada)";
                            vi.value_history.push_back(vvs);

                            g_DocAnalysis.local_vars.push_back(vi);
                        }
                    }

                    g_DocAnalysis.functions[fName] = fn;
                    currentScopeFunc = fName;
                    if (!currentScopeClass.empty()) {
                        g_DocAnalysis.classes[currentScopeClass].methods.push_back(fName);
                    }
                    lastComment.clear();
                    continue;
                }
            }
        }

        // ====================================================================
        // Identificação de Declarações e Atribuições Locais com Rastreamento
        // ====================================================================

        // 1. Atribuições Incrementais e Operadores (num = num + 1, num += 5, num++, num--)
        bool matchedAssignment = false;

        // Caso num++ ou ++num ou num-- ou --num
        if (line.find("++") != std::string::npos || line.find("--") != std::string::npos) {
            bool isInc = (line.find("++") != std::string::npos);
            std::string opStr = isInc ? "++" : "--";
            size_t opPos = line.find(opStr);
            std::string targetVar = "";

            if (opPos > 0 && (isalnum(line[opPos - 1]) || line[opPos - 1] == '_')) {
                // Postfix: num++
                size_t startV = opPos - 1;
                while (startV > 0 && (isalnum(line[startV - 1]) || line[startV - 1] == '_')) startV--;
                targetVar = line.substr(startV, opPos - startV);
            } else if (opPos + 2 < line.size() && (isalpha(line[opPos + 2]) || line[opPos + 2] == '_')) {
                // Prefix: ++num
                size_t startV = opPos + 2;
                size_t endV = startV;
                while (endV < line.size() && (isalnum(line[endV]) || line[endV] == '_')) endV++;
                targetVar = line.substr(startV, endV - startV);
            }

            if (!targetVar.empty()) {
                for (auto& vi : g_DocAnalysis.local_vars) {
                    if (vi.name == targetVar && (vi.scope_func == currentScopeFunc || currentScopeFunc == "<global>")) {
                        EvalValue cur = currentVars[targetVar];
                        if (cur.kind == EvalValue::Int) {
                            cur.iVal += (isInc ? 1 : -1);
                        } else if (cur.kind == EvalValue::Float) {
                            cur.fVal += (isInc ? 1.0 : -1.0);
                        } else {
                            cur.kind = EvalValue::Int;
                            cur.iVal = (isInc ? 1 : -1);
                        }
                        currentVars[targetVar] = cur;

                        VarValueState vvs;
                        vvs.line = l + 1;
                        vvs.value_str = cur.ToString();
                        vvs.expr_str = targetVar + (isInc ? " + 1" : " - 1");
                        vi.value_history.push_back(vvs);
                        matchedAssignment = true;
                        break;
                    }
                }
            }
        }

        // Caso atribuição comum: num = expr; ou num += expr; num -= expr;
        if (!matchedAssignment && line.find('=') != std::string::npos && line.find("==") == std::string::npos && line.find("!=") == std::string::npos && line.find("<=") == std::string::npos && line.find(">=") == std::string::npos) {
            size_t eqPos = line.find('=');
            std::string lhs = Trim(line.substr(0, eqPos));
            std::string rhs = "";
            size_t semi = line.find(';', eqPos);
            if (semi != std::string::npos) rhs = Trim(line.substr(eqPos + 1, semi - eqPos - 1));
            else rhs = Trim(line.substr(eqPos + 1));

            // Checar se é operador composto: +=, -=, *=, /=
            bool isCompound = false;
            char compoundOp = ' ';
            if (!lhs.empty() && (lhs.back() == '+' || lhs.back() == '-' || lhs.back() == '*' || lhs.back() == '/')) {
                compoundOp = lhs.back();
                lhs = Trim(lhs.substr(0, lhs.size() - 1));
                isCompound = true;
            }

            // Checar se o LHS é uma variável já declarada no escopo
            DocVarInfo* foundVar = nullptr;
            for (auto& vi : g_DocAnalysis.local_vars) {
                if (vi.name == lhs && (vi.scope_func == currentScopeFunc || currentScopeFunc == "<global>")) {
                    foundVar = &vi;
                    break;
                }
            }

            if (foundVar) {
                // É uma atribuição a variável existente!
                std::string fullExpr = rhs;
                if (isCompound) {
                    fullExpr = lhs + " " + std::string(1, compoundOp) + " (" + rhs + ")";
                }

                EvalValue result = EvaluateExpression(fullExpr, currentVars);
                std::string valStr = result.kind != EvalValue::None ? result.ToString() : rhs;
                if (result.kind != EvalValue::None) currentVars[lhs] = result;

                VarValueState vvs;
                vvs.line = l + 1;
                vvs.value_str = valStr;
                vvs.expr_str = fullExpr;
                foundVar->value_history.push_back(vvs);
                matchedAssignment = true;
            }
        }

        // 2. Declaração de Novas Variáveis: [Type] [name] [= expr]; ou [Type] [name];
        if (!matchedAssignment && line.find('(') == std::string::npos && (line.find(';') != std::string::npos || line.find("for ") != std::string::npos)) {
            std::string stmt = line;
            if (stmt.rfind("for ", 0) == 0) {
                size_t p1 = stmt.find('(');
                size_t sc1 = stmt.find(';', p1);
                if (p1 != std::string::npos && sc1 != std::string::npos) {
                    stmt = stmt.substr(p1 + 1, sc1 - p1 - 1);
                }
            }

            std::string declPart = stmt;
            std::string initExpr = "";
            size_t eqPos = declPart.find('=');
            if (eqPos != std::string::npos) {
                size_t semi = declPart.find(';', eqPos);
                if (semi != std::string::npos) initExpr = Trim(declPart.substr(eqPos + 1, semi - eqPos - 1));
                else initExpr = Trim(declPart.substr(eqPos + 1));
                declPart = Trim(declPart.substr(0, eqPos));
            } else {
                size_t sc = declPart.find(';');
                if (sc != std::string::npos) declPart = Trim(declPart.substr(0, sc));
            }

            std::string storage = "Pilha (Registrador CPU / Stack Frame)";
            if (declPart.rfind("scratch ", 0) == 0) {
                storage = "Scratchpad Arena (Frame Bump-Pointer O(1))";
                declPart = Trim(declPart.substr(8));
            } else if (declPart.rfind("threadlocal ", 0) == 0) {
                storage = "Thread-Local Storage (TLS Dedicado por Worker)";
                declPart = Trim(declPart.substr(12));
            } else if (declPart.rfind("shared ", 0) == 0) {
                storage = "Memória Compartilhada / Shared Heap";
                declPart = Trim(declPart.substr(7));
            } else if (declPart.rfind("const ", 0) == 0) {
                storage = "Constante / Literal (.rdata ou Imediato)";
                declPart = Trim(declPart.substr(6));
            }

            // Separar [Tipo] [Nome]
            size_t lastSp = declPart.rfind(' ');
            if (lastSp == std::string::npos) lastSp = declPart.rfind('\t');

            if (lastSp != std::string::npos) {
                std::string vType = Trim(declPart.substr(0, lastSp));
                std::string vName = Trim(declPart.substr(lastSp + 1));

                // Validação sintática do identificador
                if (!vName.empty() && (isalpha(vName[0]) || vName[0] == '_') &&
                    vName != "return" && vName != "break" && vName != "continue" && vName != "else") {

                    DocVarInfo vi;
                    vi.name = vName;
                    vi.type = vType;
                    vi.scope_func = currentScopeFunc;
                    vi.decl_line = l + 1;
                    vi.storage = storage;
                    vi.passing_mode = "Local / Escopo";
                    int b = 8, bits = 64, al = 8;
                    std::string cat, ov, fp, st, hw;
                    ParseTypeDetails(vType, b, bits, al, cat, ov, fp, st, hw);
                    vi.overflow_mode = ov;
                    vi.fp_mode = fp;
                    vi.hardware_repr = hw;
                    vi.bytes = b;
                    vi.bits = bits;
                    vi.align = al;
                    vi.default_val = GetDefaultValueForType(vType);

                    // Inicialização ou valor padrão
                    VarValueState vvs;
                    vvs.line = l + 1;

                    if (!initExpr.empty()) {
                        EvalValue ev = EvaluateExpression(initExpr, currentVars);
                        if (ev.kind != EvalValue::None) {
                            vvs.value_str = ev.ToString();
                            currentVars[vName] = ev;
                        } else {
                            vvs.value_str = initExpr;
                        }
                        vvs.expr_str = initExpr;
                    } else {
                        // Sem inicializador -> valor padrão de HP-HL (0, 0.0, false, "")
                        vvs.value_str = vi.default_val;
                        vvs.expr_str = "(padrão inicial)";
                        if (vvs.value_str == "0") currentVars[vName] = EvalValue{EvalValue::Int, 0};
                        else if (vvs.value_str == "0.0") currentVars[vName] = EvalValue{EvalValue::Float, 0, 0.0};
                        else if (vvs.value_str == "false") currentVars[vName] = EvalValue{EvalValue::Bool, 0, 0.0, false};
                        else if (vvs.value_str == "\"\"") currentVars[vName] = EvalValue{EvalValue::String, 0, 0.0, false, ""};
                    }

                    vi.value_history.push_back(vvs);
                    g_DocAnalysis.local_vars.push_back(vi);
                }
            }
        }

        lastComment.clear();
    }
}

// ============================================================================
// Render Tooltip Card Widgets (Modern UI Styling)
// ============================================================================

static void RenderBadge(const char* label, ImVec4 bgCol, ImVec4 textCol = ImVec4(1, 1, 1, 1)) {
    ImGui::PushStyleColor(ImGuiCol_Button, bgCol);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, bgCol);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, bgCol);
    ImGui::PushStyleColor(ImGuiCol_Text, textCol);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(6.0f, 2.0f));
    ImGui::SmallButton(label);
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(4);
}

static void BeginCardHeader(const char* iconName, const char* title, const char* badgeText, ImVec4 badgeCol) {
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f, 10.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 8.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(0.055f, 0.055f, 0.055f, 0.98f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.165f, 0.792f, 0.090f, 0.85f));
    ImGui::BeginTooltip();

    // Top Header Line: Icon + Title + Category Badge
    ImGui::TextColored(ImVec4(0.165f, 0.792f, 0.090f, 1.0f), "%s ", Hphl_RiIcon(iconName));
    ImGui::SameLine();
    ImGui::TextColored(ImVec4(0.98f, 0.98f, 0.98f, 1.0f), "%s", title);
    ImGui::SameLine();
    ImGui::Spacing();
    ImGui::SameLine();
    RenderBadge(badgeText, badgeCol);
    ImGui::Separator();
}

static void EndCardHeader() {
    ImGui::EndTooltip();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(3);
}

// ============================================================================
// Public Entry Point: Hphl_RenderHoverInspector
// ============================================================================

static bool IsIgnoredKeywordOrType(const std::string& w) {
    static const std::unordered_set<std::string> s_Ignored = {
        "int", "int64", "int32", "int16", "int8", "i64", "i32", "i16", "i8",
        "uint", "uint64", "uint32", "uint16", "uint8", "u64", "u32", "u16", "u8",
        "byte", "char", "bool", "double", "float", "float64", "float32", "f64", "f32",
        "float4", "float8", "double2", "double4", "int4",
        "ptr", "string", "list", "map", "span", "slice", "channel", "task", "void",
        "class", "struct", "enum", "interface", "module", "import",
        "return", "if", "else", "while", "for", "in", "switch", "case", "break", "continue", "default",
        "new", "delete", "defer", "public", "private", "protected", "static", "const", "extern",
        "comptime", "async", "await", "sizeof", "alignof", "typeof",
        "null", "true", "false", "and", "or", "not", "atomic"
    };
    return s_Ignored.count(w) > 0;
}

static int CountWordOccurrences(TextEditor* editor, const std::string& word) {
    if (word.empty()) return 0;
    int count = 0;
    int totalLines = (int)editor->GetTotalLines();
    for (int line = 0; line < totalLines; line++) {
        std::string lineStr = editor->GetLineTextAt(line);
        size_t pos = 0;
        while ((pos = lineStr.find(word, pos)) != std::string::npos) {
            bool leftOk = (pos == 0) || (!isalnum((unsigned char)lineStr[pos - 1]) && lineStr[pos - 1] != '_');
            size_t end = pos + word.size();
            bool rightOk = (end >= lineStr.size()) || (!isalnum((unsigned char)lineStr[end]) && lineStr[end] != '_');
            if (leftOk && rightOk) {
                count++;
            }
            pos = end;
        }
    }
    return count;
}

extern "C" void Hphl_RenderHoverInspector(TextEditor* editor, float originX, float originY, float textStart, float charAdvX, float charAdvY) {
    if (!editor) return;

    static auto s_HoverStartTime = std::chrono::steady_clock::now();
    static std::string s_LastWord = "";
    static TextEditor::Coordinates s_LastCoord(-1, -1);

    ImVec2 mousePos = ImGui::GetMousePos();
    TextEditor::Coordinates coords = editor->ScreenPosToCoordinates(mousePos);
    int lineIdx = coords.mLine;
    if (lineIdx < 0 || lineIdx >= (int)editor->GetTotalLines())
        return;

    std::string lineStr = editor->GetLineTextAt(lineIdx);
    if (lineStr.empty())
        return;

    int charIdx = coords.mColumn;
    if (charIdx < 0) charIdx = 0;
    if (charIdx >= (int)lineStr.size()) charIdx = (int)lineStr.size() - 1;

    // Se o mouse estiver logo após o identificador (ex: "num| "), recua 1 posição
    if (!isalnum((unsigned char)lineStr[charIdx]) && lineStr[charIdx] != '_' && charIdx > 0 &&
        (isalnum((unsigned char)lineStr[charIdx - 1]) || lineStr[charIdx - 1] == '_')) {
        charIdx--;
    }

    if (!isalnum((unsigned char)lineStr[charIdx]) && lineStr[charIdx] != '_') {
        s_LastWord.clear();
        return;
    }

    int startIdx = charIdx;
    while (startIdx > 0 && (isalnum((unsigned char)lineStr[startIdx - 1]) || lineStr[startIdx - 1] == '_')) {
        startIdx--;
    }

    int endIdx = charIdx;
    while (endIdx < (int)lineStr.size() && (isalnum((unsigned char)lineStr[endIdx]) || lineStr[endIdx] == '_')) {
        endIdx++;
    }

    std::string word = lineStr.substr(startIdx, endIdx - startIdx);
    word = Trim(word);

    if (word.empty() || (!isalpha((unsigned char)word[0]) && word[0] != '_')) {
        s_LastWord.clear();
        return;
    }

    // Só deve aparecer hint de hover no NOME de variáveis, classes, structs e métodos.
    // Tipos primitivos e palavras-chave (int, struct, class, float, bool, etc.) são ignorados.
    if (IsIgnoredKeywordOrType(word)) {
        s_LastWord.clear();
        return;
    }

    TextEditor::Coordinates coord(lineIdx, startIdx);

    auto now = std::chrono::steady_clock::now();
    if (word != s_LastWord || coord.mLine != s_LastCoord.mLine) {
        s_LastWord = word;
        s_LastCoord = coord;
        s_HoverStartTime = now;
        return;
    }

    // Debounce de 180 ms para hover suave e responsivo
    auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - s_HoverStartTime).count();
    if (elapsedMs < 180)
        return;

    // Atualiza árvore semântica do documento ativo
    AnalyzeDocument(editor);

    int hoverLine = lineIdx + 1; // 1-based

    // 1. Procurar nas Variáveis Locais / Parâmetros do Escopo Atual (encontrando a declaração mais próxima)
    const DocVarInfo* bestVar = nullptr;
    for (const auto& vi : g_DocAnalysis.local_vars) {
        if (vi.name == word) {
            if (vi.decl_line <= hoverLine) {
                bestVar = &vi;
            } else if (!bestVar) {
                bestVar = &vi;
            }
        }
    }

    if (bestVar) {
        const auto& vi = *bestVar;
        bool isParam = (vi.passing_mode.find("in (") != std::string::npos ||
                        vi.passing_mode.find("out (") != std::string::npos ||
                        vi.passing_mode.find("ref (") != std::string::npos ||
                        vi.passing_mode.find("cópia stack") != std::string::npos);

        BeginCardHeader("file", vi.name.c_str(), isParam ? "PARÂMETRO" : "VARIÁVEL LOCAL", ImVec4(0.12f, 0.40f, 0.75f, 0.85f));

        // Determinar o Valor Contextual na linha onde o mouse está passando
        std::string contextualVal = vi.default_val;
        std::string contextualExpr = "";
        int assignedLine = vi.decl_line;

        if (!vi.value_history.empty()) {
            // Encontrar o último estado válido registrado até a linha do hover
            for (const auto& st : vi.value_history) {
                if (st.line <= hoverLine) {
                    contextualVal = st.value_str;
                    contextualExpr = st.expr_str;
                    assignedLine = st.line;
                } else {
                    break;
                }
            }
        }

            // Exibição em destaque do Valor Contextual
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.35f, 0.95f, 0.55f, 1.0f));
            if (hoverLine < vi.decl_line) {
                ImGui::Text("● Valor Contextual: %s (não declarada nesta linha)", vi.default_val.c_str());
            } else if (hoverLine == assignedLine && !contextualExpr.empty() && contextualExpr != "(padrão inicial)") {
                ImGui::Text("● Valor Contextual: %s", contextualVal.c_str());
                ImGui::SameLine();
                ImGui::TextDisabled(" (atualizado nesta linha: %s)", contextualExpr.c_str());
            } else if (contextualExpr == "(padrão inicial)") {
                ImGui::Text("● Valor Contextual: %s (inicializado com valor padrão)", contextualVal.c_str());
            } else {
                ImGui::Text("● Valor Contextual: %s", contextualVal.c_str());
                if (assignedLine > 0 && assignedLine != hoverLine) {
                    ImGui::SameLine();
                    ImGui::TextDisabled(" (definido na Ln %d)", assignedLine);
                }
            }
            ImGui::PopStyleColor();
            ImGui::Spacing();

            // Grid de Métricas de Tipo, Memória e Hardware
            ImGui::TextColored(ImVec4(0.45f, 0.80f, 1.0f, 1.0f), "● Tipo: %s", vi.type.c_str());
            ImGui::TextColored(ImVec4(0.85f, 0.85f, 0.90f, 1.0f), "● Layout de Memória: %d Bytes (%d bits) | Alinhamento: %d Bytes", vi.bytes, vi.bits, vi.align);
            ImGui::TextColored(ImVec4(0.95f, 0.75f, 0.30f, 1.0f), "● Comportamento Aritmético: %s", vi.overflow_mode.c_str());
            if (vi.fp_mode != "N/A") {
                ImGui::TextColored(ImVec4(0.30f, 0.90f, 0.50f, 1.0f), "● Modo Ponto Flutuante: %s", vi.fp_mode.c_str());
            }
            ImGui::TextColored(ImVec4(0.70f, 0.75f, 0.85f, 1.0f), "● Alocação / Armazenamento: %s", vi.storage.c_str());
            ImGui::TextColored(ImVec4(0.50f, 0.70f, 0.95f, 1.0f), "● Hardware / Registrador: %s", vi.hardware_repr.c_str());

            if (vi.passing_mode.find("zero-copy") != std::string::npos) {
                ImGui::TextColored(ImVec4(0.30f, 0.85f, 0.95f, 1.0f), "● Passagem: in (Referência Constante Custo Zero - Sem Cópia)");
            }
            int refCount = CountWordOccurrences(editor, vi.name);
            ImGui::Separator();
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.35f, 0.85f, 1.0f, 1.0f));
            if (vi.decl_line > 0) {
                ImGui::Text("● Criada/Declarada na Linha %d (%s)", vi.decl_line, vi.scope_func == "<global>" ? "escopo de arquivo" : ("função '" + vi.scope_func + "'").c_str());
            }
            ImGui::Text("● Referências no Documento: %d ocorrências", refCount);
            ImGui::PopStyleColor();
            ImGui::TextDisabled("Atalhos: F12 = Ir para Definição | Shift+F12 = Todas as Referências");

            EndCardHeader();
            return;
        }

    // 2. Procurar em Classes e Structs
    auto cit = g_DocAnalysis.classes.find(word);
    if (cit != g_DocAnalysis.classes.end()) {
        const auto& cls = cit->second;
        const char* kindBadge = cls.is_struct ? "STRUCT (TIPO VALOR)" : "CLASSE (GC MANAGED)";
        ImVec4 badgeCol = cls.is_struct ? ImVec4(0.20f, 0.60f, 0.40f, 0.85f) : ImVec4(0.60f, 0.25f, 0.70f, 0.85f);
        BeginCardHeader("package", cls.name.c_str(), kindBadge, badgeCol);

        if (!cls.doc.empty()) {
            ImGui::TextColored(ImVec4(0.75f, 0.85f, 0.75f, 1.0f), "// %s", cls.doc.c_str());
            ImGui::Separator();
        }

        if (cls.is_struct) {
            ImGui::TextColored(ImVec4(0.40f, 0.85f, 0.50f, 1.0f), "Tamanho Total do Payload: %d Bytes (Inline na pilha ou arrays)", cls.total_bytes);
            if (cls.is_soa) ImGui::TextColored(ImVec4(0.95f, 0.75f, 0.30f, 1.0f), "Layout: Structure-of-Arrays (SoA) SIMD Vetorizado");
            if (cls.is_layout_c) ImGui::TextColored(ImVec4(0.40f, 0.80f, 1.0f, 1.0f), "Layout: C-Compatible ABI / Zero Padding Padronizado");
        } else {
            ImGui::TextColored(ImVec4(0.75f, 0.45f, 0.95f, 1.0f), "Tipo Referência GC: 8B Ponteiro Stack + 16B Header GC + %dB Payload Heap", cls.total_bytes);
            if (!cls.base_class.empty()) ImGui::Text("Herança: extends %s", cls.base_class.c_str());
        }

        if (!cls.fields.empty()) {
            ImGui::Spacing();
            ImGui::TextColored(ImVec4(0.90f, 0.90f, 0.90f, 1.0f), "Campos e Deslocamentos (Memory Layout):");
            for (const auto& fi : cls.fields) {
                ImGui::BulletText("+%02d bytes: %s %s (%d B)", fi.offset, fi.type.c_str(), fi.name.c_str(), fi.bytes);
            }
        }

        if (!cls.methods.empty()) {
            ImGui::Spacing();
            ImGui::TextColored(ImVec4(0.45f, 0.80f, 1.0f, 1.0f), "Métodos da Classe (%d):", (int)cls.methods.size());
            for (const auto& mName : cls.methods) {
                auto mfit = g_DocAnalysis.functions.find(mName);
                if (mfit != g_DocAnalysis.functions.end()) {
                    ImGui::BulletText("%s %s(...)", mfit->second.return_type.c_str(), mName.c_str());
                } else {
                    ImGui::BulletText("%s()", mName.c_str());
                }
            }
        }

        int refCount = CountWordOccurrences(editor, cls.name);
        ImGui::Separator();
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.35f, 0.85f, 1.0f, 1.0f));
        if (cls.line > 0) {
            ImGui::Text("● Declarada na Linha %d (de onde foi criada)", cls.line);
        }
        ImGui::Text("● Referências no Documento: %d ocorrências", refCount);
        ImGui::PopStyleColor();
        ImGui::TextDisabled("Atalhos: F12 = Ir para Definição | Shift+F12 = Todas as Referências");

        EndCardHeader();
        return;
    }

    // 3. Procurar em Funções e Métodos Declarados
    auto fit = g_DocAnalysis.functions.find(word);
    if (fit != g_DocAnalysis.functions.end()) {
        const auto& fn = fit->second;
        BeginCardHeader("settings", fn.name.c_str(), "FUNÇÃO / MÉTODO", ImVec4(0.85f, 0.55f, 0.15f, 0.85f));

        if (!fn.doc.empty()) {
            ImGui::TextColored(ImVec4(0.75f, 0.85f, 0.75f, 1.0f), "// %s", fn.doc.c_str());
            ImGui::Separator();
        }

        // Assinatura Completa
        ImGui::TextColored(ImVec4(0.45f, 0.80f, 1.0f, 1.0f), "%s %s(", fn.return_type.c_str(), fn.name.c_str());
        for (size_t p = 0; p < fn.params.size(); ++p) {
            ImGui::SameLine();
            ImGui::TextColored(ImVec4(0.95f, 0.85f, 0.45f, 1.0f), "%s %s%s", fn.params[p].type.c_str(), fn.params[p].name.c_str(), (p + 1 < fn.params.size()) ? ", " : "");
        }
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(0.45f, 0.80f, 1.0f, 1.0f), ")");

        ImGui::Spacing();
        ImGui::TextColored(ImVec4(0.85f, 0.85f, 0.90f, 1.0f), "● Retorno: %s (%d Bytes)", fn.return_type.c_str(), fn.return_bytes);
        if (fn.is_async) ImGui::TextColored(ImVec4(0.30f, 0.90f, 0.70f, 1.0f), "● Modificador async: Corrotina não bloqueante, retorna task");
        if (fn.is_comptime) ImGui::TextColored(ImVec4(0.95f, 0.40f, 0.40f, 1.0f), "● Modificador comptime: Avaliada pelo compilador em tempo de compilação");
        if (fn.is_extern) ImGui::TextColored(ImVec4(0.40f, 0.80f, 1.0f, 1.0f), "● Modificador extern: Ligação direta C ABI / FFI sem custos");

        int refCount = CountWordOccurrences(editor, fn.name);
        ImGui::Separator();
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.35f, 0.85f, 1.0f, 1.0f));
        if (fn.line > 0) {
            ImGui::Text("● Declarada na Linha %d (de onde foi criada)", fn.line);
        }
        ImGui::Text("● Referências no Documento: %d ocorrências", refCount);
        ImGui::PopStyleColor();
        ImGui::TextDisabled("Atalhos: F12 = Ir para Definição | Shift+F12 = Todas as Referências");

        EndCardHeader();
        return;
    }

    // 4. Procurar nas Funções Built-in da Biblioteca Padrão
    const BuiltinDocInfo* bDoc = FindBuiltinDoc(word);
    if (bDoc) {
        BeginCardHeader("settings", bDoc->name, "FUNÇÃO BUILTIN HP-HL", ImVec4(0.80f, 0.40f, 0.20f, 0.85f));
        ImGui::TextColored(ImVec4(0.95f, 0.85f, 0.45f, 1.0f), "%s", bDoc->signature);
        ImGui::TextColored(ImVec4(0.60f, 0.75f, 0.95f, 1.0f), "Retorno: %s  |  Módulo: %s", bDoc->return_info, bDoc->module_or_pkg);
        ImGui::Separator();
        ImGui::TextWrapped("%s", bDoc->description);
        EndCardHeader();
        return;
    }

    // 6. Procurar em Módulos Importados
    for (const auto& imp : g_DocAnalysis.imports) {
        if (imp == word || imp.find("." + word) != std::string::npos) {
            BeginCardHeader("package", word.c_str(), "MÓDULO / PACOTE", ImVec4(0.75f, 0.25f, 0.55f, 0.85f));
            ImGui::TextColored(ImVec4(0.45f, 0.80f, 1.0f, 1.0f), "Caminho do Módulo: %s", imp.c_str());
            ImGui::Spacing();
            ImGui::TextColored(ImVec4(0.85f, 0.85f, 0.90f, 1.0f), "Módulo importado via instrução 'import'. Todos os símbolos públicos exportados estão acessíveis nesta unidade de compilação.");
            EndCardHeader();
            return;
        }
    }
}
