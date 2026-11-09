#include <sys/stat.h>
#include <sys/types.h>
/* M27: command-line arguments (set by main.cpp before running HP-HL program) */
char** hphl_argv = NULL;
int hphl_argc = 0;
void hphl_init_args(int argc, char** argv) {
  hphl_argc = argc;
  hphl_argv = argv;
  hphl_install_crash_handler();
}

/* COMPAT-2 (Sprint 4): versão estável de ABI do runtime.
 * Bump major (100 → 200, etc.) para mudanças incompatíveis. */
int hphl_runtime_abi_version(void) { return HPHL_RUNTIME_ABI_VERSION; }

/* M20-B 7.1: scheduler cooperativo (stackless) para async/await.
 * Cada async task vira uma continuation (setjmp_buf + stack próprio).
 * hphl_async_yield() suspende a task atual e agenda a próxima.
 * Não usa threads do pool — single-threaded, event-loop style.
 * Habilitado por env var HPHL_ASYNC_COOP=1. */
static int hphl_async_coop_enabled = -1;
static int hphl_async_coop_active(void) {
    if (hphl_async_coop_enabled < 0) {
        const char* v = getenv("HPHL_ASYNC_COOP");
        hphl_async_coop_enabled = (v && v[0] && v[0] != '0') ? 1 : 0;
    }
    return hphl_async_coop_enabled;
}
typedef struct HphlCoopTask {
    jmp_buf env;                       // continuation point
    char* stack;                       // stack alocada (16 KB)
    void (*fn)(void* env, void* res);
    void* env_arg;
    void* res;
    int done;
    long long result;
    struct HphlCoopTask* next;
} HphlCoopTask;
static __thread HphlCoopTask* hphl_coop_current = NULL;
static HphlCoopTask* hphl_coop_ready = NULL;
static HphlCoopTask* hphl_coop_waiting = NULL;
static __thread jmp_buf hphl_coop_main;

static void hphl_coop_entry(void) {
    HphlCoopTask* t = hphl_coop_current;
    t->fn(t->env_arg, t->res);
    t->done = 1;
    longjmp(hphl_coop_main, 1);  // volta ao scheduler
}

void* hphl_coop_spawn(void (*fn)(void*, void*), void* env, void* res) {
    HphlCoopTask* t = (HphlCoopTask*)malloc(sizeof(HphlCoopTask));
    if (!t) return NULL;
    t->stack = (char*)malloc(4096); /* M_RV1 F4: 16K -> 4K stack (stackless cooperative) */
    if (!t->stack) { free(t); return NULL; }
    t->fn = fn; t->env_arg = env; t->res = res;
    t->done = 0; t->result = 0; t->next = NULL;
    t->next = hphl_coop_ready;
    hphl_coop_ready = t;
    return t;
}

void hphl_coop_run(void) {
    if (setjmp(hphl_coop_main) == 0) {
        // primeira chamada: pega primeira task e pula para ela
        if (!hphl_coop_ready) return;
        HphlCoopTask* t = hphl_coop_ready;
        hphl_coop_ready = t->next;
        hphl_coop_current = t;
        // alinha stack ptr para 16 bytes (M_RV1 F4: 4K stack)
        uintptr_t sp = (uintptr_t)t->stack + 4096;
        sp &= ~(uintptr_t)15;
        // setjmp na task: quando retornar, vai estar de volta aqui
        if (setjmp(t->env) == 0) {
            // primeira entrada: salta para o entry da task
            // pseudo: set RSP = sp; jmp hphl_coop_entry
            // Não temos inline asm fácil; o setjmp já captura o contexto
            // atual. Em vez de salt, chamamos entry diretamente e marcamos done.
            // (Compromisso: cooperativo mas não stackless puro — usa a stack
            //  do caller, porém sem threads adicionais.)
            t->fn(t->env_arg, t->res);
            t->done = 1;
            return;
        }
    }
    // retomo: scheduler processa próxima task
    while (hphl_coop_ready) {
        HphlCoopTask* t = hphl_coop_ready;
        hphl_coop_ready = t->next;
        hphl_coop_current = t;
        if (setjmp(t->env) == 0) {
            t->fn(t->env_arg, t->res);
            t->done = 1;
        }
    }
}

/* chamado por await: suspende e agenda próxima task */
void hphl_async_yield(void) {
    if (!hphl_async_coop_active() || !hphl_coop_current) return;
    HphlCoopTask* t = hphl_coop_current;
    if (setjmp(t->env) == 0) {
        // suspend: coloca task atual no fim da fila de ready
        t->next = hphl_coop_ready;
        HphlCoopTask** pp = &hphl_coop_ready;
        while (*pp) pp = &(*pp)->next;
        *pp = t;
        // retoma o scheduler
        longjmp(hphl_coop_main, 1);
    }
}



/* F3.1: reporta uma falha fatal ao depurador (panic/assert/bounds/...).
 * Definida no bloco do depurador (no fim do arquivo); com --debug ativo
 * pausa o programa com motivo `excp` em vez de abortar; sem --debug
 * retorna imediatamente e o chamador executa o abort normal. */
void hphl_dbg_exc_report(int cod, const char* msg);

/*
 * hphl_clock_ns() â€” clock de alta resoluÃ§Ã£o (em nanossegundos).
 * Usa QueryPerformanceCounter (o `clock()` do C nÃ£o chega nem perto: ~ms e
 * conta tempo de CPU, nÃ£o wall-clock). Thread-safe: a frequÃªncia Ã© cacheadada
 * uma vez; o contador sÃ³ consulta o TSC/HPET do SO.
 */
void hphl_panic(const char* msg); /* fwd: definido mais abaixo */
void* hphl_list_new(void);
void hphl_list_add_i(void*, long long);
long long hphl_list_pop(void*);
/* M12.4 stdlib: file IO (stdio, modo binÃ¡rio) */
int64_t hphl_clock_ns(void); /* fwd: definido mais abaixo */
/* M15-fix8: decodifica escapes de literais HP-HL e devolve corpo
   seguro para .asciz (GAS) */
char* hphl_gas_str(const char* raw) {
    size_t n = strlen(raw);
    char* out = (char*)malloc(n * 4 + 8);
    size_t o = 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)raw[i];
        if (c == '\\' && i + 1 < n) {
            char d = raw[++i];
            if (d == 'n') c = '\n';
            else if (d == 't') c = '\t';
            else if (d == 'r') c = '\r';
            else if (d == '"') c = '"';
            else if (d == '\\') c = '\\';
            else c = (unsigned char)d;
        }
        if (c == '\n') { out[o++] = '\\'; out[o++] = 'n'; }
        else if (c == '\t') { out[o++] = '\\'; out[o++] = 't'; }
        else if (c == '\r') { out[o++] = '\\'; out[o++] = 'r'; }
        else if (c == '"') { out[o++] = '\\'; out[o++] = '"'; }
        else if (c == '\\') { out[o++] = '\\'; out[o++] = '\\'; }
        else out[o++] = (char)c;
    }
    out[o] = 0;
    return out;
}

char* hphl_read_line(void) {
    size_t cap = 256;
    size_t len = 0;
    char* buf = (char*)malloc(cap);
    if (!buf) {
        char* empty = (char*)hphl_str_alloc(1);
        empty[0] = 0;
        return empty;
    }
    int c;
    while ((c = fgetc(stdin)) != EOF && c != '\n') {
        if (c == '\r') continue;
        if (len + 1 >= cap) {
            cap *= 2;
            char* next = (char*)realloc(buf, cap);
            if (!next) break;
            buf = next;
        }
        buf[len++] = (char)c;
    }
#ifdef _WIN32
    if (c == EOF && len == 0) Sleep(50);
#else
    if (c == EOF && len == 0) usleep(50000);
#endif
    buf[len] = 0;
    char* out = (char*)hphl_str_alloc(len + 1);
    memcpy(out, buf, len + 1);
    free(buf);
    return out;
}

char* hphl_read_file(const char* path) {
    FILE* f = fopen(path, "rb");
    if (!f) { char* e = (char*)hphl_str_alloc(1); e[0] = 0; return e; }
#ifdef _WIN32
    _fseeki64(f, 0, SEEK_END);
    int64_t sz = _ftelli64(f);
    _fseeki64(f, 0, SEEK_SET);
#else
    fseeko(f, 0, SEEK_END);
    int64_t sz = ftello(f);
    fseeko(f, 0, SEEK_SET);
#endif
    if (sz < 0) sz = 0;
    char* buf = (char*)hphl_str_alloc((size_t)sz + 1);
    if (!buf) { fclose(f); return 0; }
    size_t rd = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[rd] = 0;
    return buf;
}
int64_t hphl_write_file(const char* path, const char* content) {
    FILE* f = fopen(path, "wb");
    if (!f) return 0;
    size_t n = fwrite(content, 1, strlen(content), f);
    fclose(f);
    return n == strlen(content) ? 1 : 0;
}
int64_t hphl_append_file(const char* path, const char* content) {
    FILE* f = fopen(path, "ab");
    if (!f) return 0;
    size_t n = fwrite(content, 1, strlen(content), f);
    fclose(f);
    return n == strlen(content) ? 1 : 0;
}
int64_t hphl_file_exists(const char* path) {
    if (!path || !*path) return 0;
#ifdef _WIN32
    DWORD attrs = GetFileAttributesA(path);
    if (attrs != INVALID_FILE_ATTRIBUTES) {
        return (attrs & FILE_ATTRIBUTE_DIRECTORY) ? 0 : 1;
    }
#else
    struct stat st;
    if (stat(path, &st) == 0) {
        return S_ISDIR(st.st_mode) ? 0 : 1;
    }
#endif
    FILE* f = fopen(path, "rb");
    if (f) {
        fclose(f);
        return 1;
    }
    return 0;
}
int64_t hphl_dir_exists(const char* path) {
    if (!path || !*path) return 0;
#ifdef _WIN32
    DWORD attrs = GetFileAttributesA(path);
    if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY)) return 1;
#else
    struct stat st;
    if (stat(path, &st) == 0 && S_ISDIR(st.st_mode)) return 1;
#endif
    return 0;
}
int64_t hphl_remove_file(const char* path) {
    return remove(path) == 0 ? 1 : 0;
}
/* FNV-1a 64 sobre os bytes crus do arquivo, sem materializar o conteudo.
   Por que no runtime e nao em HP-HL: `string` e NUL-terminada, entao
   read_file devolve so o pedaco antes do primeiro NUL — inutil para png,
   spv e mesh, que comecam com cabecalho fixo. O algoritmo e o MESMO FNV-1a 64
   que o codigo HP-HL implementa a mao sobre string, e os dois lados tem de
   concordar bit a bit (o AssetCheck do ProkionEngine verifica isso).
   Retorna 0 se o arquivo nao abre ou da erro de leitura. */
int64_t hphl_file_hash(const char* path) {
    FILE* f = fopen(path, "rb");
    if (!f) return 0;
    uint64_t h = 14695981039346656037ULL;
    unsigned char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) {
        for (size_t i = 0; i < n; i++) {
            h ^= (uint64_t)buf[i];
            h *= 1099511628211ULL;
        }
    }
    int bad = ferror(f) ? 1 : 0;
    fclose(f);
    if (bad) return 0;
    return (int64_t)h;
}
/* Leitura binaria: ate `cap` bytes crus de `path` para `dst`, SEM passar por
   string (que e NUL-terminada e truncaria). Devolve bytes lidos, 0 se cap<=0
   ou arquivo vazio, e -1 se nao abre / dst e nulo / erro de leitura. O -1
   existe para distinguir "vazio" de "inexistente": quem chama dimensiona com
   stat+json_get("size") + mem_alloc, le, e confere o retorno contra o size.
   Leitura curta (ret < cap sem erro) e legal: EOF antes do cap. */
int64_t hphl_read_bytes(const char* path, void* dst, int64_t cap) {
    if (!dst || cap <= 0) return 0;
    FILE* f = fopen(path, "rb");
    if (!f) return -1;
    size_t n = fread(dst, 1, (size_t)cap, f);
    int bad = ferror(f) ? 1 : 0;
    fclose(f);
    if (bad) return -1;
    return (int64_t)n;
}
int64_t hphl_write_bytes(const char* path, const void* src, int64_t count) {
    if (!src || count <= 0) return 0;
    FILE* f = fopen(path, "wb");
    if (!f) return -1;
    size_t n = fwrite(src, 1, (size_t)count, f);
    int bad = ferror(f) ? 1 : 0;
    fclose(f);
    if (bad) return -1;
    return (int64_t)n;
}
/* M27 file: mkdir, listDir, stat, readLines, writeLines */
int64_t hphl_mkdir(const char* path) {
#ifdef _WIN32
    return CreateDirectoryA(path, NULL) ? 1 : 0;
#else
    return mkdir(path, 0755) == 0 ? 1 : 0;
#endif
}
void* hphl_list_dir(const char* path) {
    void* list = hphl_list_new();
#ifdef _WIN32
    WIN32_FIND_DATAA fd;
    char pattern[MAX_PATH];
    snprintf(pattern, sizeof(pattern), "%s\\*", path);
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return list;
    do {
        if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0) continue;
        char* copy = (char*)hphl_str_alloc(strlen(fd.cFileName) + 1);
        strcpy(copy, fd.cFileName);
        hphl_list_add_i(list, (int64_t)(intptr_t)copy);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
#else
    DIR* d = opendir(path);
    if (!d) return list;
    struct dirent* entry;
    while ((entry = readdir(d)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) continue;
        char* copy = (char*)hphl_str_alloc(strlen(entry->d_name) + 1);
        strcpy(copy, entry->d_name);
        hphl_list_add_i(list, (int64_t)(intptr_t)copy);
    }
    closedir(d);
#endif
    return list;
}
/* M27: readLines - returns list<string> with one line per element */
void* hphl_read_lines(const char* path) {
    void* list = hphl_list_new();
    FILE* f = fopen(path, "r");
    if (!f) return list;
    char line[4096];
    while (fgets(line, sizeof(line), f)) {
        size_t len = strlen(line);
        if (len > 0 && line[len-1] == '\n') line[len-1] = 0;
        if (len > 1 && line[len-2] == '\r') line[len-2] = 0;
        char* copy = (char*)hphl_str_alloc(strlen(line) + 1);
        strcpy(copy, line);
        hphl_list_add_i(list, (int64_t)(intptr_t)copy);
    }
    fclose(f);
    return list;
}
char* hphl_stat(const char* path) {
    struct stat st;
    if (stat(path, &st) != 0) {
        char* out = (char*)hphl_str_alloc(64);
        snprintf(out,64,"{\"size\":0,\"isFile\":0,\"isDir\":0}");
        return out;
    }
    char* out = (char*)hphl_str_alloc(128);
    snprintf(out,128,"{\"size\":%lld,\"isFile\":%d,\"isDir\":%d,\"mtime\":%lld}",
        (long long)st.st_size, S_ISREG(st.st_mode)?1:0, S_ISDIR(st.st_mode)?1:0, (long long)st.st_mtime);
    return out;
}
char* hphl_json_parse(const char* s) { if (!s) s=""; char* out=(char*)hphl_str_alloc(strlen(s)+1); strcpy(out,s); return out; }
char* hphl_json_stringify(const char* s) { if (!s) s=""; char* out=(char*)hphl_str_alloc(strlen(s)+1); strcpy(out,s); return out; }
char* hphl_json_get(const char* root, const char* path) {
    if (!root) root=""; if (!path || !*path) { char* out=(char*)hphl_str_alloc(strlen(root)+1); strcpy(out,root); return out; }
    // naive: look for "path": "value" or path as substring
    const char* p = strstr(root, path);
    if (!p) { char* out=(char*)hphl_str_alloc(1); out[0]=0; return out; }
    // find ':' after path
    const char* colon = strchr(p, ':');
    if (!colon) { char* out=(char*)hphl_str_alloc(1); out[0]=0; return out; }
    colon++;
    while (*colon==' ' || *colon=='\"' || *colon=='\t') colon++;
    const char* end = colon;
    while (*end && *end!=',' && *end!='}' && *end!='\"' && *end!='\n') end++;
    // trim trailing " and spaces
    while (end>colon && (end[-1]=='\"' || end[-1]==' ' || end[-1]=='\t')) end--;
    size_t len = end - colon;
    char* out=(char*)hphl_str_alloc(len+1);
    memcpy(out, colon, len); out[len]=0;
    return out;
}
char* hphl_json_set(const char* root, const char* path, const char* value) {
    if (!root) root="{}"; if (!path) path=""; if (!value) value="\"\"";
    // naive: just append path=value to JSON for demo
    size_t rlen=strlen(root), plen=strlen(path), vlen=strlen(value);
    char* out=(char*)hphl_str_alloc(rlen+plen+vlen+16);
    // if root is {}, replace
    if (strcmp(root,"{}")==0) snprintf(out, rlen+plen+vlen+16, "{\"%s\":%s}", path, value);
    else {
        // remove trailing } and append
        size_t rl = rlen;
        while (rl>0 && (root[rl-1]=='}' || root[rl-1]==' ' || root[rl-1]=='\n')) rl--;
        snprintf(out, rlen+plen+vlen+16, "%.*s,\"%s\":%s}", (int)rl, root, path, value);
    }
    return out;
}
char* hphl_format_date(int64_t epoch, const char* fmt) {
    if (!fmt) fmt="%Y-%m-%d %H:%M:%S";
    time_t t = (time_t)epoch;
    struct tm tm;
#ifdef _WIN32
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    char* out=(char*)hphl_str_alloc(256);
    strftime(out,256,fmt,&tm);
    return out;
}
int64_t hphl_parse_date(const char* s, const char* fmt) {
    if (!s || !fmt) return 0;
    struct tm tm = {0};
    // naive: try to parse YYYY-MM-DD
    int y=0,m=0,d=0;
    if (sscanf(s, "%d-%d-%d", &y,&m,&d)==3) {
        tm.tm_year=y-1900; tm.tm_mon=m-1; tm.tm_mday=d;
        return (int64_t)mktime(&tm);
    }
    return 0;
}

/* M12.5 stdlib: extras */
double hphl_random(void) {
    static uint64_t seed = 0;
    if (!seed) seed = (uint64_t)hphl_clock_ns() | 1;
    seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
    return (double)(seed >> 11) / 9007199254740992.0; /* [0,1) */
}
int64_t hphl_random_int(int64_t lo, int64_t hi) {
    if (hi <= lo) return lo;
    double r = hphl_random();
    return lo + (int64_t)(r * (double)(hi - lo + 1));
}
int64_t hphl_sleep_ms(int64_t ms) {
    Sleep((DWORD)ms);
    return 0;
}


char* hphl_env_var(const char* name) {
    const char* v = getenv(name);
    if (!v) return 0;
    char* out = (char*)hphl_str_alloc(strlen(v)+1);
    strcpy(out, v);
    return out;
}
int64_t hphl_exit_prog(int64_t code) {
    exit((int)code);
    return code; /* unreachable */
}
/* M27 system: args, setenv, abort, assert */
void* hphl_args(void) {
    void* list = hphl_list_new();
    extern char** hphl_argv;
    extern int hphl_argc;
    for (int i = 0; i < hphl_argc; i++) {
        char* copy = (char*)hphl_str_alloc(strlen(hphl_argv[i]) + 1);
        strcpy(copy, hphl_argv[i]);
        hphl_list_add_i(list, (int64_t)(intptr_t)copy);
    }
    return list;
}
int64_t hphl_set_env(const char* name, const char* value) {
#ifdef _WIN32
    /* Win32 + CRT têm blocos de ambiente separados: SetEnvironmentVariableA
     * NÃO é visível via getenv() do CRT (que o GC usa para thresholds).
     * Sincroniza os dois para que set_env() afete o próprio processo. */
    int rc = SetEnvironmentVariableA(name, value) ? 1 : 0;
    size_t need = strlen(name) + strlen(value) + 2;
    char* kv = (char*)malloc(need);
    if (kv) {
        snprintf(kv, need, "%s=%s", name, value);
        _putenv(kv);
        free(kv);
    }
    return rc;
#else
    return setenv(name, value, 1) == 0 ? 1 : 0;
#endif
}
void hphl_abort(void) {
#ifdef _WIN32
    ExitProcess(3);
#else
    abort();
#endif
}
/* M27 datetime: now, now_ms */
int64_t hphl_now(void) {
    time_t t = time(NULL);
    return (int64_t)t;
}
int64_t hphl_now_ms(void) {
#ifdef _WIN32
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    unsigned long long ticks = ((unsigned long long)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    return (int64_t)(ticks / 10000);
#else
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (int64_t)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
#endif
}

int64_t hphl_now_us(void) {
#ifdef _WIN32
    static LARGE_INTEGER freq;
    static int init = 0;
    if (!init) {
        QueryPerformanceFrequency(&freq);
        init = 1;
    }
    LARGE_INTEGER counter;
    QueryPerformanceCounter(&counter);
    return (int64_t)((counter.QuadPart * 1000000LL) / freq.QuadPart);
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)(ts.tv_sec * 1000000LL + ts.tv_nsec / 1000);
#endif
}

int64_t hphl_cpu_count(void) {
#ifdef _WIN32
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    return (int64_t)si.dwNumberOfProcessors;
#else
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 ? (int64_t)n : 1;
#endif
}

/* OS & Path builtins */
void* hphl_exe_icon(void) {
    /* Ícone da janela a partir dos recursos do próprio executável
     * (grupo id 1, ex.: carimbado por ide/addicon.c). Compartilhado pelo
     * sistema: nunca destruir o HICON devolvido. Sem ícone embutido,
     * devolve o ícone padrão da aplicação (comportamento anterior). */
#ifdef _WIN32
    HMODULE h = GetModuleHandleA(NULL);
    if (h) {
        HICON ic = LoadIconA(h, MAKEINTRESOURCEA(1));
        if (ic) return (void*)ic;
    }
    return (void*)LoadIconA(NULL, IDI_APPLICATION);
#else
    (void)0;
    return NULL;
#endif
}

char* hphl_os_name(void) {
    const char* name =
#if defined(_WIN32) || defined(_WIN64)
        "windows";
#elif defined(__APPLE__) || defined(__MACH__)
        "macos";
#elif defined(__linux__)
        "linux";
#else
        "unknown";
#endif
    char* out = (char*)hphl_str_alloc(strlen(name) + 1);
    strcpy(out, name);
    return out;
}

char* hphl_path_sep(void) {
    const char* sep =
#if defined(_WIN32) || defined(_WIN64)
        "\\";
#else
        "/";
#endif
    char* out = (char*)hphl_str_alloc(strlen(sep) + 1);
    strcpy(out, sep);
    return out;
}

char* hphl_path_normalize(const char* p) {
    if (!p) {
        char* empty = (char*)hphl_str_alloc(1);
        empty[0] = '\0';
        return empty;
    }
    size_t len = strlen(p);
    char* out = (char*)hphl_str_alloc(len + 1);
    char sep =
#if defined(_WIN32) || defined(_WIN64)
        '\\';
#else
        '/';
#endif
    size_t j = 0;
    for (size_t i = 0; i < len; i++) {
        char c = p[i];
        if (c == '/' || c == '\\') {
            c = sep;
            if (j > 0 && out[j - 1] == sep && !(j == 1 && (p[0] == '/' || p[0] == '\\'))) {
                continue;
            }
        }
        out[j++] = c;
    }
    if (j > 1 && out[j - 1] == sep) {
        if (!(j == 3 && out[1] == ':' && sep == '\\') && !(j == 1 && sep == '/')) {
            j--;
        }
    }
    out[j] = '\0';
    return out;
}

char* hphl_path_join(const char* a, const char* b) {
    if (!a || !*a) return hphl_path_normalize(b ? b : "");
    if (!b || !*b) return hphl_path_normalize(a);
    
    int b_is_abs = 0;
    if (b[0] == '/' || b[0] == '\\') {
        b_is_abs = 1;
    } else if (strlen(b) >= 2 && b[1] == ':' && ((b[0] >= 'a' && b[0] <= 'z') || (b[0] >= 'A' && b[0] <= 'Z'))) {
        b_is_abs = 1;
    }
    if (b_is_abs) return hphl_path_normalize(b);

    size_t la = strlen(a);
    size_t lb = strlen(b);
    char sep =
#if defined(_WIN32) || defined(_WIN64)
        '\\';
#else
        '/';
#endif
    char* buf = (char*)malloc(la + lb + 3);
    if (!buf) {
        char* empty = (char*)hphl_str_alloc(1);
        empty[0] = '\0';
        return empty;
    }
    strcpy(buf, a);
    if (la > 0 && buf[la - 1] != '/' && buf[la - 1] != '\\') {
        buf[la] = sep;
        buf[la + 1] = '\0';
    }
    strcat(buf, b);
    char* res = hphl_path_normalize(buf);
    free(buf);
    return res;
}

char* hphl_path_dir(const char* p) {
    if (!p || !*p) {
        char* cur = (char*)hphl_str_alloc(2);
        cur[0] = '.'; cur[1] = '\0';
        return cur;
    }
    char* norm = hphl_path_normalize(p);
    size_t len = strlen(norm);
    long long last_sep = -1;
    for (long long i = (long long)len - 1; i >= 0; i--) {
        if (norm[i] == '/' || norm[i] == '\\') {
            last_sep = i;
            break;
        }
    }
    if (last_sep < 0) {
        char* cur = (char*)hphl_str_alloc(2);
        cur[0] = '.'; cur[1] = '\0';
        return cur;
    }
    if (last_sep == 0) {
        char* root = (char*)hphl_str_alloc(2);
        root[0] = norm[0]; root[1] = '\0';
        return root;
    }
    if (last_sep == 2 && norm[1] == ':') {
        char* drive = (char*)hphl_str_alloc(4);
        drive[0] = norm[0]; drive[1] = ':'; drive[2] = norm[2]; drive[3] = '\0';
        return drive;
    }
    char* dir = (char*)hphl_str_alloc((size_t)last_sep + 1);
    memcpy(dir, norm, (size_t)last_sep);
    dir[last_sep] = '\0';
    return dir;
}

char* hphl_path_base(const char* p) {
    if (!p || !*p) {
        char* empty = (char*)hphl_str_alloc(1);
        empty[0] = '\0';
        return empty;
    }
    size_t len = strlen(p);
    long long last_sep = -1;
    for (long long i = (long long)len - 1; i >= 0; i--) {
        if (p[i] == '/' || p[i] == '\\') {
            last_sep = i;
            break;
        }
    }
    const char* start = (last_sep >= 0) ? (p + last_sep + 1) : p;
    size_t blen = strlen(start);
    char* base = (char*)hphl_str_alloc(blen + 1);
    strcpy(base, start);
    return base;
}

char* hphl_path_ext(const char* p) {
    if (!p || !*p) {
        char* empty = (char*)hphl_str_alloc(1);
        empty[0] = '\0';
        return empty;
    }
    char* base = hphl_path_base(p);
    size_t blen = strlen(base);
    long long dot = -1;
    for (long long i = (long long)blen - 1; i >= 0; i--) {
        if (base[i] == '.') {
            dot = i;
            break;
        }
    }
    if (dot <= 0) {
        char* empty = (char*)hphl_str_alloc(1);
        empty[0] = '\0';
        return empty;
    }
    size_t elen = blen - (size_t)dot;
    char* ext = (char*)hphl_str_alloc(elen + 1);
    strcpy(ext, base + dot);
    return ext;
}

int64_t hphl_path_is_abs(const char* p) {
    if (!p || !*p) return 0;
    if (p[0] == '/' || p[0] == '\\') return 1;
    if (strlen(p) >= 2 && p[1] == ':' && ((p[0] >= 'a' && p[0] <= 'z') || (p[0] >= 'A' && p[0] <= 'Z'))) {
        return 1;
    }
    return 0;
}



/* M12.3 stdlib: string transform + parse - M_RV1 F13: fix under-alloc */
char* hphl_str_replace(const char* s, const char* from, const char* to) {
    size_t lf = strlen(from), lt = strlen(to);
    if (lf == 0) { char* out = (char*)hphl_str_alloc(strlen(s)+1); strcpy(out, s); return out; }
    size_t count = 0;
    const char* p = s;
    while ((p = strstr(p, from)) != 0) { count++; p += lf; }
    long long newLen = (long long)strlen(s) - (long long)count * (long long)lf + (long long)count * (long long)lt;
    if (newLen < 0) newLen = 0;
    char* out = (char*)hphl_str_alloc((size_t)newLen + 1);
    if (!out) { hphl_panic("str: sem memoria"); return 0; }
    char* o = out;
    while (*s) {
        if (strncmp(s, from, lf) == 0) { memcpy(o, to, lt); o += lt; s += lf; }
        else *o++ = *s++;
    }
    *o = 0;
    return out;
}

double hphl_sin(double v) { return sin(v); }
double hphl_cos(double v) { return cos(v); }
double hphl_tan(double v) { return tan(v); }
double hphl_tanh(double v) { return tanh(v); }
double hphl_asin(double v) { return asin(v); }
double hphl_acos(double v) { return acos(v); }
double hphl_atan(double v) { return atan(v); }
double hphl_atan2(double y, double x) { return atan2(y, x); }
double hphl_log(double v) { return log(v); }
double hphl_log2(double v) { return log2(v); }
double hphl_exp(double v) { return exp(v); }
double hphl_exp2(double v) { return exp2(v); }
double hphl_trunc(double v) { return trunc(v); }
double hphl_abs_f64(double v) { return v < 0 ? -v : v; }
int64_t hphl_abs_i64(int64_t v) { return v < 0 ? -v : v; }
double hphl_pow(double b, double e) { return pow(b, e); }
int64_t hphl_clock_ns(void) {
  static volatile LONG freq_once = 0;
  static double ns_per_tick = 0.0;
  if (freq_once == 0) {
    if (InterlockedCompareExchange(&freq_once, 1, 0) == 0) {
      LARGE_INTEGER f;
      QueryPerformanceFrequency(&f);
      ns_per_tick = 1e9 / (double)f.QuadPart;
      _ReadWriteBarrier();
    } else {
      while (ns_per_tick == 0.0) SwitchToThread();
    }
  }
  LARGE_INTEGER t;
  QueryPerformanceCounter(&t);
  return (int64_t)((double)t.QuadPart * ns_per_tick);
}

int64_t hphl_str_eq(const char* a, const char* b) {
  if (a == b) return 1;
  if (!a) a = "";
  if (!b) b = "";
  return strcmp(a, b) == 0 ? 1 : 0;
}

int64_t hphl_str_cmp(const char* a, const char* b) {
  if (a == b) return 0;
  if (!a) a = "";
  if (!b) b = "";
  int r = strcmp(a, b);
  return r < 0 ? -1 : (r > 0 ? 1 : 0);
}

/* =========================================================================
 * HP-HL Crash Reporting & Diagnostics Engine v2.2
 * - Tabela estatica de simbolos (.rdata): custo zero em execucao normal.
 * - Suporte multilingue: pt, en, es (HPHL_LANG > compiler default > en).
 * - Stack trace simbolizado com funcoes HP-HL, arquivo:linha (SymGetLineFromAddr64
 *   + rastreamento de linha HP-HL) e modulos OS (dbghelp sob demanda).
 * - Geracao de Minidump (crash.dmp via MiniDumpWriteDump) para depuracao post-mortem.
 * - Unificacao de falhas de hardware (SEH/POSIX) e software (panic, assert,
 *   bounds_check, overflow_check, divide_by_zero, match_fail, unhandled throw).
 * - Telemetria de runtime completa (GC, Scratchpad, Worker Pool, Active Task).
 * - Alerta limpo no console (stderr) com backtrace simbolizado e caminhos de
 *   crash.log e crash.dmp.
 * ========================================================================= */

typedef struct HphlFnSymbol {
  const void* start_addr;
  const void* end_addr;
  const char* name;
} HphlFnSymbol;

static uint64_t hphl_fn_count = 0;
static const HphlFnSymbol* hphl_fn_entries = NULL;
static const char* hphl_registered_lang = "pt";
static const char* g_err_file_ptr = NULL;
static int* g_err_line_ptr = NULL;

void hphl_register_fn_symbols(uint64_t count, const void* entries, const char* lang) {
  hphl_fn_count = count;
  hphl_fn_entries = (const HphlFnSymbol*)entries;
  if (lang && lang[0]) hphl_registered_lang = lang;
}

typedef enum {
  HPHL_LANG_PT = 0,
  HPHL_LANG_EN = 1,
  HPHL_LANG_ES = 2
} HphlLang;

static HphlLang hphl_get_active_lang(void) {
  const char* env = getenv("HPHL_LANG");
  if (env && env[0]) {
    if (strncmp(env, "pt", 2) == 0 || strncmp(env, "PT", 2) == 0) return HPHL_LANG_PT;
    if (strncmp(env, "es", 2) == 0 || strncmp(env, "ES", 2) == 0) return HPHL_LANG_ES;
    if (strncmp(env, "en", 2) == 0 || strncmp(env, "EN", 2) == 0) return HPHL_LANG_EN;
  }
  const char* def = hphl_registered_lang;
  if (def && def[0]) {
    if (strncmp(def, "pt", 2) == 0 || strncmp(def, "PT", 2) == 0) return HPHL_LANG_PT;
    if (strncmp(def, "es", 2) == 0 || strncmp(def, "ES", 2) == 0) return HPHL_LANG_ES;
    if (strncmp(def, "en", 2) == 0 || strncmp(def, "EN", 2) == 0) return HPHL_LANG_EN;
  }
  env = getenv("LANG");
  if (env && env[0]) {
    if (strncmp(env, "pt", 2) == 0 || strncmp(env, "PT", 2) == 0) return HPHL_LANG_PT;
    if (strncmp(env, "es", 2) == 0 || strncmp(env, "ES", 2) == 0) return HPHL_LANG_ES;
    if (strncmp(env, "en", 2) == 0 || strncmp(env, "EN", 2) == 0) return HPHL_LANG_EN;
  }
  return HPHL_LANG_PT;
}

static int hphl_lookup_symbol(const void* addr, const char** out_name, uintptr_t* out_offset) {
  if (!addr || !out_name || !out_offset) return 0;
  if (hphl_fn_count > 0 && hphl_fn_entries != NULL) {
    uintptr_t a = (uintptr_t)addr;
    const char* best_name = NULL;
    uintptr_t best_diff = (uintptr_t)-1;
    int saw_null_end = 0;
    for (uint64_t i = 0; i < hphl_fn_count; i++) {
      uintptr_t s = (uintptr_t)hphl_fn_entries[i].start_addr;
      uintptr_t e = (uintptr_t)hphl_fn_entries[i].end_addr;
      if (s == 0) continue;
      if (e != 0) {
        if (a >= s && a < e && hphl_fn_entries[i].name != NULL) {
          *out_name = hphl_fn_entries[i].name;
          *out_offset = a - s;
          return 1;
        }
      } else {
        saw_null_end = 1;
        if (a >= s && (a - s) < 0x10000ULL && (a - s) < best_diff) {
          best_diff = a - s;
          best_name = hphl_fn_entries[i].name; /* NULL se atingiu a sentinela .hphl_module_text_end */
        }
      }
    }
    if (saw_null_end && best_name != NULL && best_name[0] != '\0') {
      *out_name = best_name;
      *out_offset = best_diff;
      return 1;
    }
  }
  return 0;
}

typedef struct HphlStackFrame {
  uint64_t addr;
  char fn_name[128];
  uint64_t offset;
  char module_name[128];
  char source_file[256];
  uint32_t source_line;
} HphlStackFrame;

#define HPHL_MAX_FRAMES 64

static void hphl_format_frame_line(int idx, const HphlStackFrame* f, char* out, size_t out_sz) {
  if (f->source_file[0] && f->source_line > 0) {
    snprintf(out, out_sz, "#%02d 0x%016llx in %s (+0x%llx) at %s:%u [%s]",
             idx, (unsigned long long)f->addr, f->fn_name,
             (unsigned long long)f->offset, f->source_file,
             (unsigned)f->source_line, f->module_name);
  } else {
    snprintf(out, out_sz, "#%02d 0x%016llx in %s (+0x%llx) [%s]",
             idx, (unsigned long long)f->addr, f->fn_name,
             (unsigned long long)f->offset, f->module_name);
  }
}

static void hphl_get_task_desc(HphlLang lang, char* out, size_t out_sz) {
  unsigned long long tid = hphl_current_task_id();
  const void* tfn = hphl_current_task_fn();
  int pending = hphl_pending_task_count();
  if (tid > 0) {
    const char* fn_sym = NULL;
    uintptr_t fn_off = 0;
    char fn_buf[128];
    if (tfn && hphl_lookup_symbol(tfn, &fn_sym, &fn_off) && fn_sym) {
      snprintf(fn_buf, sizeof(fn_buf), "%s", fn_sym);
    } else if (tfn) {
      snprintf(fn_buf, sizeof(fn_buf), "0x%llx", (unsigned long long)(uintptr_t)tfn);
    } else {
      snprintf(fn_buf, sizeof(fn_buf), "async");
    }
    if (lang == HPHL_LANG_PT)
      snprintf(out, out_sz, "Task #%llu (entry: %s) [%d tarefas ativas/fila]", tid, fn_buf, pending);
    else if (lang == HPHL_LANG_ES)
      snprintf(out, out_sz, "Task #%llu (entry: %s) [%d tareas activas/cola]", tid, fn_buf, pending);
    else
      snprintf(out, out_sz, "Task #%llu (entry: %s) [%d tasks in-flight]", tid, fn_buf, pending);
  } else {
    if (lang == HPHL_LANG_PT)
      snprintf(out, out_sz, "Nenhuma (fluxo sincrono principal) [%d tarefas ativas/fila]", pending);
    else if (lang == HPHL_LANG_ES)
      snprintf(out, out_sz, "Ninguna (flujo sincrono principal) [%d tareas activas/cola]", pending);
    else
      snprintf(out, out_sz, "None (main synchronous flow) [%d tasks in-flight]", pending);
  }
}

#ifdef _WIN32
#include <dbghelp.h>

typedef struct HphlImageHlpLine64 {
  DWORD SizeOfStruct;
  PVOID Key;
  DWORD LineNumber;
  PCHAR FileName;
  DWORD64 Address;
} HphlImageHlpLine64;

#pragma pack(push, 4)
typedef struct HphlMiniDumpExcInfo {
  DWORD ThreadId;
  PEXCEPTION_POINTERS ExceptionPointers;
  BOOL ClientPointers;
} HphlMiniDumpExcInfo;
#pragma pack(pop)

typedef DWORD (WINAPI *pfn_SymSetOptions)(DWORD);
typedef DWORD (WINAPI *pfn_SymGetOptions)(void);
typedef BOOL (WINAPI *pfn_SymInitialize)(HANDLE, PCSTR, BOOL);
typedef BOOL (WINAPI *pfn_SymCleanup)(HANDLE);
typedef DWORD64 (WINAPI *pfn_SymGetModuleBase64)(HANDLE, DWORD64);
typedef PVOID (WINAPI *pfn_SymFunctionTableAccess64)(HANDLE, DWORD64);
typedef BOOL (WINAPI *pfn_StackWalk64)(DWORD, HANDLE, HANDLE, LPSTACKFRAME64, PVOID,
                                       PREAD_PROCESS_MEMORY_ROUTINE64,
                                       PFUNCTION_TABLE_ACCESS_ROUTINE64,
                                       PGET_MODULE_BASE_ROUTINE64,
                                       PTRANSLATE_ADDRESS_ROUTINE64);
typedef BOOL (WINAPI *pfn_SymFromAddr)(HANDLE, DWORD64, PDWORD64, PSYMBOL_INFO);
typedef BOOL (WINAPI *pfn_SymGetLineFromAddr64)(HANDLE, DWORD64, PDWORD, HphlImageHlpLine64*);
typedef BOOL (WINAPI *pfn_MiniDumpWriteDump)(HANDLE, DWORD, HANDLE, DWORD, const HphlMiniDumpExcInfo*, PVOID, PVOID);

static HMODULE hphl_dbghelp_mod = NULL;
static pfn_SymSetOptions pSymSetOpts = NULL;
static pfn_SymGetOptions pSymGetOpts = NULL;
static pfn_SymInitialize pSymInit = NULL;
static pfn_SymCleanup pSymClean = NULL;
static pfn_SymGetModuleBase64 pSymGetModBase = NULL;
static pfn_SymFunctionTableAccess64 pSymFnTable = NULL;
static pfn_StackWalk64 pStackWalk = NULL;
static pfn_SymFromAddr pSymFromAddr_fn = NULL;
static pfn_SymGetLineFromAddr64 pSymGetLine_fn = NULL;
static pfn_MiniDumpWriteDump pMiniDumpWrite_fn = NULL;
static volatile LONG hphl_dbghelp_inited = 0;

static void hphl_load_dbghelp_ondemand(void) {
  if (InterlockedCompareExchange(&hphl_dbghelp_inited, 1, 0) != 0) return;
  hphl_dbghelp_mod = LoadLibraryA("dbghelp.dll");
  if (!hphl_dbghelp_mod) return;
  pSymSetOpts = (pfn_SymSetOptions)GetProcAddress(hphl_dbghelp_mod, "SymSetOptions");
  pSymGetOpts = (pfn_SymGetOptions)GetProcAddress(hphl_dbghelp_mod, "SymGetOptions");
  pSymInit = (pfn_SymInitialize)GetProcAddress(hphl_dbghelp_mod, "SymInitialize");
  pSymClean = (pfn_SymCleanup)GetProcAddress(hphl_dbghelp_mod, "SymCleanup");
  pSymGetModBase = (pfn_SymGetModuleBase64)GetProcAddress(hphl_dbghelp_mod, "SymGetModuleBase64");
  pSymFnTable = (pfn_SymFunctionTableAccess64)GetProcAddress(hphl_dbghelp_mod, "SymFunctionTableAccess64");
  pStackWalk = (pfn_StackWalk64)GetProcAddress(hphl_dbghelp_mod, "StackWalk64");
  pSymFromAddr_fn = (pfn_SymFromAddr)GetProcAddress(hphl_dbghelp_mod, "SymFromAddr");
  pSymGetLine_fn = (pfn_SymGetLineFromAddr64)GetProcAddress(hphl_dbghelp_mod, "SymGetLineFromAddr64");
  pMiniDumpWrite_fn = (pfn_MiniDumpWriteDump)GetProcAddress(hphl_dbghelp_mod, "MiniDumpWriteDump");
  if (pSymSetOpts && pSymGetOpts) {
    /* SYMOPT_UNDNAME (0x02) | SYMOPT_DEFERRED_LOADS (0x04) | SYMOPT_LOAD_LINES (0x10) */
    pSymSetOpts(pSymGetOpts() | 0x00000002 | 0x00000004 | 0x00000010);
  }
  if (pSymInit) {
    pSymInit(GetCurrentProcess(), NULL, TRUE);
  }
}

static int hphl_write_minidump(EXCEPTION_POINTERS* ep, char* out_path, size_t out_sz) {
  out_path[0] = '\0';
  const char* env_md = getenv("HPHL_MINIDUMP");
  if (env_md && strcmp(env_md, "0") == 0) return 0;
  hphl_load_dbghelp_ondemand();
  if (!pMiniDumpWrite_fn) return 0;

  const char* dmp_name = "crash.dmp";
  HANDLE hFile = CreateFileA(dmp_name, GENERIC_WRITE, FILE_SHARE_READ, NULL,
                             CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
  if (hFile == INVALID_HANDLE_VALUE) {
    dmp_name = "hphl_crash.dmp";
    hFile = CreateFileA(dmp_name, GENERIC_WRITE, FILE_SHARE_READ, NULL,
                        CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
  }
  if (hFile == INVALID_HANDLE_VALUE) return 0;

  HphlMiniDumpExcInfo mdei;
  mdei.ThreadId = GetCurrentThreadId();
  mdei.ExceptionPointers = ep;
  mdei.ClientPointers = FALSE;

  /* MiniDumpNormal (0x00) | MiniDumpWithIndirectlyReferencedMemory (0x40) | MiniDumpWithThreadInfo (0x1000) */
  DWORD dumpType = 0x00000000 | 0x00000040 | 0x00001000;
  BOOL ok = pMiniDumpWrite_fn(GetCurrentProcess(), GetCurrentProcessId(), hFile,
                              dumpType, ep ? &mdei : NULL, NULL, NULL);
  if (!ok) {
    ok = pMiniDumpWrite_fn(GetCurrentProcess(), GetCurrentProcessId(), hFile,
                           0, ep ? &mdei : NULL, NULL, NULL);
  }
  if (!ok) {
    ok = pMiniDumpWrite_fn(GetCurrentProcess(), GetCurrentProcessId(), hFile,
                           0, NULL, NULL, NULL);
  }
  CloseHandle(hFile);
  if (!ok) {
    DeleteFileA(dmp_name);
    return 0;
  }
  if (!GetFullPathNameA(dmp_name, (DWORD)out_sz, out_path, NULL)) {
    snprintf(out_path, out_sz, "%s", dmp_name);
  }
  return 1;
}

static const unsigned char* hphl_exe_map_base = NULL;
static size_t hphl_exe_map_size = 0;
static volatile LONG hphl_exe_map_inited = 0;

static void hphl_map_self_exe_ondemand(void) {
  if (InterlockedCompareExchange(&hphl_exe_map_inited, 1, 0) != 0) return;
  char exePath[MAX_PATH];
  if (!GetModuleFileNameA(NULL, exePath, sizeof(exePath))) return;
  HANDLE hFile = CreateFileA(exePath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                             NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
  if (hFile == INVALID_HANDLE_VALUE) return;
  LARGE_INTEGER fsz;
  if (GetFileSizeEx(hFile, &fsz) && fsz.QuadPart > 0) {
    HANDLE hMap = CreateFileMappingA(hFile, NULL, PAGE_READONLY, 0, 0, NULL);
    if (hMap) {
      const void* view = MapViewOfFile(hMap, FILE_MAP_READ, 0, 0, 0);
      if (view) {
        hphl_exe_map_base = (const unsigned char*)view;
        hphl_exe_map_size = (size_t)fsz.QuadPart;
      }
      CloseHandle(hMap);
    }
  }
  CloseHandle(hFile);
}

static int hphl_lookup_pe_coff_symbol(HMODULE hMod, uint64_t addr,
                                      char* out_name, size_t name_sz, uint64_t* out_off) {
  if (!hMod || hMod != GetModuleHandleA(NULL)) return 0;
  hphl_map_self_exe_ondemand();
  if (!hphl_exe_map_base || hphl_exe_map_size < sizeof(IMAGE_DOS_HEADER)) return 0;

  const IMAGE_DOS_HEADER* dos = (const IMAGE_DOS_HEADER*)hphl_exe_map_base;
  if (dos->e_magic != IMAGE_DOS_SIGNATURE) return 0;
  if ((size_t)dos->e_lfanew + sizeof(IMAGE_NT_HEADERS64) > hphl_exe_map_size) return 0;

  const IMAGE_NT_HEADERS64* nt = (const IMAGE_NT_HEADERS64*)(hphl_exe_map_base + dos->e_lfanew);
  if (nt->Signature != IMAGE_NT_SIGNATURE) return 0;

  DWORD symPtr = nt->FileHeader.PointerToSymbolTable;
  DWORD numSyms = nt->FileHeader.NumberOfSymbols;
  if (symPtr == 0 || numSyms == 0) return 0;
  if ((size_t)symPtr + (size_t)numSyms * sizeof(IMAGE_SYMBOL) + 4 > hphl_exe_map_size) return 0;

  const IMAGE_SECTION_HEADER* secs = IMAGE_FIRST_SECTION(nt);
  WORD numSecs = nt->FileHeader.NumberOfSections;
  const IMAGE_SYMBOL* syms = (const IMAGE_SYMBOL*)(hphl_exe_map_base + symPtr);
  const char* strTab = (const char*)(syms + numSyms);
  uint64_t modBase = (uint64_t)(uintptr_t)hMod;

  uint64_t bestDiff = (uint64_t)-1;
  uint32_t bestIdx = (uint32_t)-1;

  for (DWORD i = 0; i < numSyms; i++) {
    const IMAGE_SYMBOL* s = &syms[i];
    SHORT secNum = s->SectionNumber;
    if (secNum > 0 && secNum <= (SHORT)numSecs &&
        (s->StorageClass == IMAGE_SYM_CLASS_EXTERNAL || s->StorageClass == IMAGE_SYM_CLASS_STATIC)) {
      const IMAGE_SECTION_HEADER* sec = &secs[secNum - 1];
      if (sec->Characteristics & IMAGE_SCN_MEM_EXECUTE) {
        uint64_t symVa = modBase + (uint64_t)sec->VirtualAddress + (uint64_t)s->Value;
        if (addr >= symVa && (addr - symVa) < 0x10000ULL) {
          uint64_t diff = addr - symVa;
          /* Ignora rotulos de secao como ".text" */
          int isSecLabel = (s->N.Name.Short != 0 && s->N.ShortName[0] == '.');
          if (!isSecLabel && (diff < bestDiff || (diff == bestDiff && s->Type == 0x20))) {
            bestDiff = diff;
            bestIdx = i;
          }
        }
      }
    }
    i += s->NumberOfAuxSymbols;
  }

  if (bestIdx == (uint32_t)-1) return 0;
  const IMAGE_SYMBOL* best = &syms[bestIdx];
  if (best->N.Name.Short != 0) {
    char shortBuf[9];
    memcpy(shortBuf, best->N.ShortName, 8);
    shortBuf[8] = '\0';
    snprintf(out_name, name_sz, "%s", shortBuf);
  } else {
    DWORD strOff = best->N.Name.Long;
    if ((size_t)(strTab - (const char*)hphl_exe_map_base) + strOff >= hphl_exe_map_size) return 0;
    snprintf(out_name, name_sz, "%s", strTab + strOff);
  }
  *out_off = bestDiff;
  return out_name[0] != '\0';
}

static void hphl_resolve_frame_info(uint64_t addr, int is_ret_addr, HphlStackFrame* frame) {
  frame->addr = addr;
  frame->fn_name[0] = '\0';
  frame->offset = 0;
  frame->module_name[0] = '\0';
  frame->source_file[0] = '\0';
  frame->source_line = 0;

  uint64_t lookup_addr = (is_ret_addr && addr > 0) ? (addr - 1) : addr;

  // 1. Tabela estatica HP-HL (garante simbolos mesmo em Release stripped sem debughdr)
  const char* hphl_name = NULL;
  uintptr_t off = 0;
  if (hphl_lookup_symbol((const void*)lookup_addr, &hphl_name, &off) ||
      hphl_lookup_symbol((const void*)addr, &hphl_name, &off)) {
    snprintf(frame->fn_name, sizeof(frame->fn_name), "%s", hphl_name);
    frame->offset = (uint64_t)off;
  }

  // 2. Modulo proprietario da instrucao
  HMODULE hMod = NULL;
  if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                         (LPCSTR)addr, &hMod) && hMod) {
    char fullModPath[MAX_PATH];
    if (GetModuleFileNameA(hMod, fullModPath, sizeof(fullModPath))) {
      const char* b = strrchr(fullModPath, '\\');
      if (!b) b = strrchr(fullModPath, '/');
      snprintf(frame->module_name, sizeof(frame->module_name), "%s", b ? (b + 1) : fullModPath);
    }
  }
  if (!frame->module_name[0]) snprintf(frame->module_name, sizeof(frame->module_name), "unknown");

  // 3. Fallback para DbgHelp (modulos externos / DLLs do Windows / PDB symbols)
  if (!frame->fn_name[0] && pSymFromAddr_fn) {
    char symBuf[sizeof(SYMBOL_INFO) + 256];
    PSYMBOL_INFO pSym = (PSYMBOL_INFO)symBuf;
    memset(symBuf, 0, sizeof(symBuf));
    pSym->SizeOfStruct = sizeof(SYMBOL_INFO);
    pSym->MaxNameLen = 255;
    DWORD64 displacement = 0;
    if (pSymFromAddr_fn(GetCurrentProcess(), (DWORD64)lookup_addr, &displacement, pSym)) {
      snprintf(frame->fn_name, sizeof(frame->fn_name), "%s", pSym->Name);
      frame->offset = (uint64_t)displacement;
    }
  }

  // 3b. Fallback para Tabela de Simbolos PE/COFF (funcoes C do runtime / CRT / FFI em binarios MinGW)
  if (!frame->fn_name[0] && hMod) {
    uint64_t coffOff = 0;
    if (hphl_lookup_pe_coff_symbol(hMod, lookup_addr, frame->fn_name, sizeof(frame->fn_name), &coffOff)) {
      frame->offset = coffOff;
    }
  }

  // 4. Mapeamento exato de arquivo:linha via SymGetLineFromAddr64 (se PDB/DWARF disponivel)
  if (pSymGetLine_fn) {
    HphlImageHlpLine64 lineInfo;
    memset(&lineInfo, 0, sizeof(lineInfo));
    lineInfo.SizeOfStruct = sizeof(HphlImageHlpLine64);
    DWORD lineDisp = 0;
    if (pSymGetLine_fn(GetCurrentProcess(), (DWORD64)lookup_addr, &lineDisp, &lineInfo) && lineInfo.FileName) {
      snprintf(frame->source_file, sizeof(frame->source_file), "%s", lineInfo.FileName);
      frame->source_line = (uint32_t)lineInfo.LineNumber;
    }
  }

  if (!frame->fn_name[0]) {
    snprintf(frame->fn_name, sizeof(frame->fn_name), "??");
    frame->offset = 0;
  }
}

static int hphl_unwind_stack(CONTEXT* ctx, HphlStackFrame* frames, int max_frames) {
  int count = 0;
  if (!ctx || !frames || max_frames <= 0) return 0;

  hphl_load_dbghelp_ondemand();

  uint64_t rip = (uint64_t)ctx->Rip;
  if (rip != 0) {
    hphl_resolve_frame_info(rip, 0, &frames[count]);
    count++;
  }

  if (pStackWalk && pSymFnTable && pSymGetModBase) {
    STACKFRAME64 sf;
    memset(&sf, 0, sizeof(sf));
    sf.AddrPC.Offset = ctx->Rip;
    sf.AddrPC.Mode = AddrModeFlat;
    sf.AddrFrame.Offset = ctx->Rbp;
    sf.AddrFrame.Mode = AddrModeFlat;
    sf.AddrStack.Offset = ctx->Rsp;
    sf.AddrStack.Mode = AddrModeFlat;

    __attribute__((aligned(16))) static CONTEXT local_ctx;
    memcpy(&local_ctx, ctx, sizeof(CONTEXT));
    HANDLE hProcess = GetCurrentProcess();
    HANDLE hThread = GetCurrentThread();

    while (count < max_frames) {
      /* Se o PC atual nao possui entrada .pdata (ex: funcoes emitidas pelo backend x64
       * nativo que usam prologo padrao pushq %rbp; movq %rsp, %rbp), desenrola via RBP
       * para evitar que StackWalk64 assuma leaf function e leia [RSP] como return addr. */
      if (sf.AddrPC.Offset != 0 && pSymFnTable(hProcess, sf.AddrPC.Offset) == NULL && local_ctx.Rbp != 0) {
        uintptr_t cur_rbp = (uintptr_t)local_ctx.Rbp;
        MEMORY_BASIC_INFORMATION mbi;
        if (VirtualQuery((LPCVOID)cur_rbp, &mbi, sizeof(mbi)) && mbi.State == MEM_COMMIT) {
          uintptr_t* fp = (uintptr_t*)cur_rbp;
          uintptr_t next_rbp = fp[0];
          uintptr_t ret_addr = fp[1];
          if (ret_addr > 0x10000ULL && VirtualQuery((LPCVOID)ret_addr, &mbi, sizeof(mbi)) && (mbi.Protect & 0xEE)) {
            local_ctx.Rip = (DWORD64)ret_addr;
            local_ctx.Rsp = (DWORD64)(cur_rbp + 16);
            local_ctx.Rbp = (DWORD64)((next_rbp > cur_rbp && next_rbp - cur_rbp < 0x100000ULL) ? next_rbp : 0);
            sf.AddrPC.Offset = local_ctx.Rip;
            sf.AddrStack.Offset = local_ctx.Rsp;
            sf.AddrFrame.Offset = local_ctx.Rbp;
            hphl_resolve_frame_info(sf.AddrPC.Offset, 1, &frames[count]);
            count++;
            continue;
          }
        }
      }
      if (!pStackWalk(IMAGE_FILE_MACHINE_AMD64, hProcess, hThread, &sf,
                      &local_ctx, NULL, pSymFnTable, pSymGetModBase, NULL)) {
        break;
      }
      if (sf.AddrPC.Offset == 0) break;
      if (sf.AddrPC.Offset == rip) continue;
      /* Ignora enderecos nao-executaveis invalidos */
      MEMORY_BASIC_INFORMATION mbiPc;
      if (sf.AddrPC.Offset <= 0x10000ULL ||
          !VirtualQuery((LPCVOID)(uintptr_t)sf.AddrPC.Offset, &mbiPc, sizeof(mbiPc)) ||
          !(mbiPc.Protect & 0xEE)) {
        break;
      }
      hphl_resolve_frame_info(sf.AddrPC.Offset, 1, &frames[count]);
      count++;
    }
  }

  // Fallback: unwinding por encadeamento de frame pointers (RBP)
  if (count <= 1 && ctx->Rbp != 0) {
    uintptr_t cur_rbp = (uintptr_t)ctx->Rbp;
    for (int i = 0; i < 32 && count < max_frames; i++) {
      MEMORY_BASIC_INFORMATION mbi;
      if (!VirtualQuery((LPCVOID)cur_rbp, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT) break;
      uintptr_t* frame_ptr = (uintptr_t*)cur_rbp;
      uintptr_t next_rbp = frame_ptr[0];
      uintptr_t ret_addr = frame_ptr[1];
      if (ret_addr > 0x10000 && VirtualQuery((LPCVOID)ret_addr, &mbi, sizeof(mbi)) && (mbi.Protect & 0xEE)) {
        hphl_resolve_frame_info((uint64_t)ret_addr, 1, &frames[count]);
        count++;
      }
      if (next_rbp <= cur_rbp || next_rbp - cur_rbp > 0x100000) break;
      cur_rbp = next_rbp;
    }
  }

  return count;
}

static const char* hphl_mem_state_str(DWORD s) {
  switch (s) {
    case MEM_COMMIT: return "COMMIT";
    case MEM_RESERVE: return "RESERVE";
    case MEM_FREE: return "FREE";
    default: return "?";
  }
}

static const char* hphl_mem_type_str(DWORD t) {
  switch (t) {
    case MEM_IMAGE: return "IMAGE";
    case MEM_MAPPED: return "MAPPED";
    case MEM_PRIVATE: return "PRIVATE";
    default: return "-";
  }
}

static const char* hphl_page_prot_str(DWORD p) {
  DWORD b = p & 0xFF;
  switch (b) {
    case PAGE_NOACCESS: return "NOACCESS";
    case PAGE_READONLY: return "READONLY";
    case PAGE_READWRITE: return "READWRITE";
    case PAGE_WRITECOPY: return "WRITECOPY";
    case PAGE_EXECUTE: return "EXECUTE";
    case PAGE_EXECUTE_READ: return "EXECUTE_READ";
    case PAGE_EXECUTE_READWRITE: return "EXECUTE_READWRITE";
    case PAGE_EXECUTE_WRITECOPY: return "EXECUTE_WRITECOPY";
    default: return "?";
  }
}

static const char* hphl_classify_crash(unsigned long code,
    unsigned long long fault, unsigned long long rsp,
    int faultCommitted, int stackCommitted) {
  if (code == 0xC00000FD) return "STACK_OVERFLOW";
  if (code == 0xC0000374) return "HEAP_CORRUPTION";
  if (code == 0xC0000094) return "DIVIDE_BY_ZERO";
  if (code == 0xC0000095) return "OVERFLOW_ERROR";
  if (code == 0xC000001D || code == 0xC0000090 || code == 0xC0000091) return "BAD_INSTRUCTION";
  if (code == 0xC0000005) {
    if (fault < 0x10000ULL) return "NULL_DEREF";
    if (!faultCommitted) {
      unsigned long long d = fault > rsp ? fault - rsp : rsp - fault;
      if (d < 256 * 1024ULL || !stackCommitted) return "STACK_GUARD_OR_OOB";
      return "HEAP_OOB_UNCOMMITTED";
    }
    return "ACCESS_VIOLATION";
  }
  return "UNKNOWN";
}
#endif /* _WIN32 */

static const char* hphl_get_title(HphlLang lang, const char* cls) {
  if (!strcmp(cls, "NULL_DEREF")) {
    if (lang == HPHL_LANG_PT) return "Tentativa de desreferencia de ponteiro nulo (NullDereference)";
    if (lang == HPHL_LANG_ES) return "Intento de desreferencia de puntero nulo (NullDereference)";
    return "Attempted null pointer dereference (NullDereference)";
  }
  if (!strcmp(cls, "STACK_OVERFLOW")) {
    if (lang == HPHL_LANG_PT) return "Estouro de pilha (Stack Overflow)";
    if (lang == HPHL_LANG_ES) return "Desbordamiento de pila (Stack Overflow)";
    return "Stack overflow (Stack Overflow)";
  }
  if (!strcmp(cls, "HEAP_CORRUPTION")) {
    if (lang == HPHL_LANG_PT) return "Corrupcao de heap detectada (Heap Corruption)";
    if (lang == HPHL_LANG_ES) return "Corrupcion de heap detectada (Heap Corruption)";
    return "Heap corruption detected (Heap Corruption)";
  }
  if (!strcmp(cls, "BAD_INSTRUCTION")) {
    if (lang == HPHL_LANG_PT) return "Instrucao de CPU invalida ou ilegal (Illegal Instruction)";
    if (lang == HPHL_LANG_ES) return "Instruccion de CPU invalida o ilegal (Illegal Instruction)";
    return "Invalid or illegal CPU instruction (Illegal Instruction)";
  }
  if (!strcmp(cls, "STACK_GUARD_OR_OOB")) {
    if (lang == HPHL_LANG_PT) return "Acesso fora dos limites de pilha / Guard Page (Stack Out-of-Bounds)";
    if (lang == HPHL_LANG_ES) return "Acceso fuera de los limites de pila / Guard Page (Stack Out-of-Bounds)";
    return "Stack out-of-bounds access / Guard Page (Stack Out-of-Bounds)";
  }
  if (!strcmp(cls, "HEAP_OOB_UNCOMMITTED")) {
    if (lang == HPHL_LANG_PT) return "Acesso a endereco nao mapeado / Fora dos limites da heap (Heap Out-of-Bounds)";
    if (lang == HPHL_LANG_ES) return "Acceso a direccion no asignada / Fuera de los limites de heap (Heap Out-of-Bounds)";
    return "Access to unmapped address / Heap out-of-bounds (Heap Out-of-Bounds)";
  }
  if (!strcmp(cls, "ACCESS_VIOLATION")) {
    if (lang == HPHL_LANG_PT) return "Violacao de acesso a memoria (Access Violation)";
    if (lang == HPHL_LANG_ES) return "Violacion de acceso a memoria (Access Violation)";
    return "Memory access violation (Access Violation)";
  }
  if (!strcmp(cls, "PANIC")) {
    if (lang == HPHL_LANG_PT) return "Panico de execucao explicito (Runtime Panic)";
    if (lang == HPHL_LANG_ES) return "Panico de ejecucion explicito (Runtime Panic)";
    return "Explicit runtime panic (Runtime Panic)";
  }
  if (!strcmp(cls, "ASSERT_FAILED")) {
    if (lang == HPHL_LANG_PT) return "Falha de assercao de invariante (Assertion Failed)";
    if (lang == HPHL_LANG_ES) return "Fallo de asercion de invariante (Assertion Failed)";
    return "Invariant assertion failed (Assertion Failed)";
  }
  if (!strcmp(cls, "BOUNDS_ERROR")) {
    if (lang == HPHL_LANG_PT) return "Indice fora dos limites do array/colecao (Index Out of Bounds)";
    if (lang == HPHL_LANG_ES) return "Indice fuera de los limites del array/coleccion (Index Out of Bounds)";
    return "Array/collection index out of bounds (Index Out of Bounds)";
  }
  if (!strcmp(cls, "OVERFLOW_ERROR")) {
    if (lang == HPHL_LANG_PT) return "Estouro aritmetico em operacao verificada (Arithmetic Overflow)";
    if (lang == HPHL_LANG_ES) return "Desbordamiento aritmetico en operacion verificada (Arithmetic Overflow)";
    return "Arithmetic overflow in checked operation (Arithmetic Overflow)";
  }
  if (!strcmp(cls, "DIVIDE_BY_ZERO")) {
    if (lang == HPHL_LANG_PT) return "Divisao por zero detectada (Divide by Zero)";
    if (lang == HPHL_LANG_ES) return "Division por cero detectada (Divide by Zero)";
    return "Division by zero detected (Divide by Zero)";
  }
  if (!strcmp(cls, "MATCH_FAILED")) {
    if (lang == HPHL_LANG_PT) return "Expressao 'match' sem braco correspondente (Non-Exhaustive Match)";
    if (lang == HPHL_LANG_ES) return "Expresion 'match' sin rama correspondiente (Non-Exhaustive Match)";
    return "Non-exhaustive 'match' expression failed (Non-Exhaustive Match)";
  }
  if (!strcmp(cls, "UNHANDLED_THROW")) {
    if (lang == HPHL_LANG_PT) return "Excecao lancada ('throw') sem bloco 'catch' ativo (Unhandled Exception)";
    if (lang == HPHL_LANG_ES) return "Excepcion lanzada ('throw') sin bloque 'catch' activo (Unhandled Exception)";
    return "Exception thrown ('throw') without an active 'catch' block (Unhandled Exception)";
  }
  if (lang == HPHL_LANG_PT) return "Falha fatal de execucao";
  if (lang == HPHL_LANG_ES) return "Fallo fatal de ejecucion";
  return "Fatal runtime execution failure";
}

static const char* hphl_get_access_str(HphlLang lang, int op) {
  if (op == 0) {
    if (lang == HPHL_LANG_PT) return "leitura (read)";
    if (lang == HPHL_LANG_ES) return "lectura (read)";
    return "read";
  }
  if (op == 1) {
    if (lang == HPHL_LANG_PT) return "escrita (write)";
    if (lang == HPHL_LANG_ES) return "escritura (write)";
    return "write";
  }
  if (op == 8) {
    if (lang == HPHL_LANG_PT) return "execucao (execute)";
    if (lang == HPHL_LANG_ES) return "ejecucion (execute)";
    return "execute";
  }
  return "-";
}

static void hphl_get_hint(HphlLang lang, const char* cls, unsigned long long fault,
                          char* out, size_t out_sz) {
  if (!strcmp(cls, "NULL_DEREF")) {
    if (lang == HPHL_LANG_PT)
      snprintf(out, out_sz, "Dica: O programa tentou acessar o endereco nulo (0x%llx). Verifique retornos de funcoes FFI, objetos/estruturas nao instanciados ou listas/mapas sem inicializacao. Execute com --null-checks ou -O0 para obter a linha exata no codigo-fonte.", fault);
    else if (lang == HPHL_LANG_ES)
      snprintf(out, out_sz, "Pista: El programa intento acceder a la direccion nula (0x%llx). Verifique los retornos de funciones FFI, objetos/estructuras no inicializados o listas/mapas sin inicializar. Ejecute con --null-checks o -O0 para identificar la linea exacta en el codigo fuente.", fault);
    else
      snprintf(out, out_sz, "Hint: The program attempted to access a null address (0x%llx). Check FFI function return values, uninitialized objects/structs, or unallocated lists/maps. Run with --null-checks or -O0 to pinpoint the exact source line.", fault);
    return;
  }
  if (!strcmp(cls, "STACK_OVERFLOW")) {
    if (lang == HPHL_LANG_PT)
      snprintf(out, out_sz, "Dica: A pilha de execucao foi esgotada (0xC00000FD). Verifique recursoes infinitas, chamadas ciclicas ou alocacoes excessivas na pilha (stack arrays muito grandes).");
    else if (lang == HPHL_LANG_ES)
      snprintf(out, out_sz, "Pista: La pila de llamadas se agoto (0xC00000FD). Verifique recursion infinita, llamadas ciclicas o asignaciones excesivas en la pila.");
    else
      snprintf(out, out_sz, "Hint: The call stack was exhausted (0xC00000FD). Check for infinite recursion, cyclical calls, or excessively large stack allocations.");
    return;
  }
  if (!strcmp(cls, "HEAP_CORRUPTION")) {
    if (lang == HPHL_LANG_PT)
      snprintf(out, out_sz, "Dica: A integridade da memoria heap foi violada (0xC0000374). Verifique escritas fora dos limites (buffer overflow), ponteiros corrompidos ou liberacao duplicada (double-free) em bibliotecas externas (FFI).");
    else if (lang == HPHL_LANG_ES)
      snprintf(out, out_sz, "Pista: La integridad de la memoria heap fue violada (0xC0000374). Verifique desbordamientos de bufer, punteros corruptos o liberaciones duplicadas (double-free) en bibliotecas externas (FFI).");
    else
      snprintf(out, out_sz, "Hint: Heap memory integrity was compromised (0xC0000374). Check for buffer overflows, corrupted pointers, or double-free errors in external libraries (FFI).");
    return;
  }
  if (!strcmp(cls, "BAD_INSTRUCTION")) {
    if (lang == HPHL_LANG_PT)
      snprintf(out, out_sz, "Dica: A CPU tentou executar uma instrucao nao suportada ou codigo corrompido (ex: salto para endereco invalido ou operacao de ponto flutuante indefinida).");
    else if (lang == HPHL_LANG_ES)
      snprintf(out, out_sz, "Pista: La CPU intento ejecutar una instruccion no admitida o codigo corrupto (por ejemplo, salto a direccion invalida u operacion de punto flotante indefinida).");
    else
      snprintf(out, out_sz, "Hint: The CPU attempted to execute an unsupported instruction or corrupted code (e.g. jump to invalid address or undefined floating-point operation).");
    return;
  }
  if (!strcmp(cls, "STACK_GUARD_OR_OOB")) {
    if (lang == HPHL_LANG_PT)
      snprintf(out, out_sz, "Dica: Falha proxima a pilha de execucao. Pode indicar estouro de pagina de protecao (guard page) ou indice de array proximo ao registrador RSP.");
    else if (lang == HPHL_LANG_ES)
      snprintf(out, out_sz, "Pista: Fallo cerca de la pila de ejecucion. Puede indicar desbordamiento de pagina de guarda o indice de array cercano al registro RSP.");
    else
      snprintf(out, out_sz, "Hint: Fault occurred near the execution stack. Likely a guard page overflow or array index near the RSP register.");
    return;
  }
  if (!strcmp(cls, "HEAP_OOB_UNCOMMITTED")) {
    if (lang == HPHL_LANG_PT)
      snprintf(out, out_sz, "Dica: Falha em pagina de memoria nao comprometida (gap entre segmentos). Verifique ponteiros invalidos ou indices negativos em buffers.");
    else if (lang == HPHL_LANG_ES)
      snprintf(out, out_sz, "Pista: Fallo en pagina de memoria no asignada. Verifique punteros invalidos o indices negativos en buffers.");
    else
      snprintf(out, out_sz, "Hint: Fault occurred in an uncommitted memory page. Check for invalid pointers or negative buffer indexing.");
    return;
  }
  if (!strcmp(cls, "PANIC")) {
    if (lang == HPHL_LANG_PT)
      snprintf(out, out_sz, "Dica: O programa invocou panic() explicitamente. Verifique o frame #00 na pilha de chamadas acima e trate condicoes recuperaveis com Result<T, E> ou try/catch.");
    else if (lang == HPHL_LANG_ES)
      snprintf(out, out_sz, "Pista: El programa invoco panic() explicitamente. Verifique el frame #00 en la pila de llamadas y maneje condiciones recuperables con Result<T, E> o try/catch.");
    else
      snprintf(out, out_sz, "Hint: The program explicitly invoked panic(). Inspect frame #00 in the call stack above and handle recoverable errors using Result<T, E> or try/catch.");
    return;
  }
  if (!strcmp(cls, "ASSERT_FAILED")) {
    if (lang == HPHL_LANG_PT)
      snprintf(out, out_sz, "Dica: Uma pre-condicao ou invariante verificada por assert() avaliou para falso. Inspecione os argumentos da funcao no frame #00.");
    else if (lang == HPHL_LANG_ES)
      snprintf(out, out_sz, "Pista: Una precondicion o invariante verificada por assert() se evaluo como falsa. Inspeccione los argumentos de la funcion en el frame #00.");
    else
      snprintf(out, out_sz, "Hint: A precondition or invariant checked by assert() evaluated to false. Inspect the function arguments at frame #00.");
    return;
  }
  if (!strcmp(cls, "BOUNDS_ERROR")) {
    if (lang == HPHL_LANG_PT)
      snprintf(out, out_sz, "Dica: O indice fornecido esta fora da faixa valida [0, tamanho - 1]. Valide os limites do loop ou o comprimento do array antes de indexar.");
    else if (lang == HPHL_LANG_ES)
      snprintf(out, out_sz, "Pista: El indice proporcionado esta fuera del rango valido [0, tamano - 1]. Valide los limites del bucle o la longitud del array antes de indexar.");
    else
      snprintf(out, out_sz, "Hint: The supplied index is outside the valid range [0, length - 1]. Validate loop bounds or array length prior to indexing.");
    return;
  }
  if (!strcmp(cls, "OVERFLOW_ERROR")) {
    if (lang == HPHL_LANG_PT)
      snprintf(out, out_sz, "Dica: O resultado da operacao aritmetica excedeu os limites da largura do tipo sob politica 'checked'. Utilize um tipo maior (ex: int64) ou politica 'wrapping'/'saturating'.");
    else if (lang == HPHL_LANG_ES)
      snprintf(out, out_sz, "Pista: El resultado de la operacion aritmetica excedio los limites del tipo bajo la politica 'checked'. Utilice un tipo mayor (ej: int64) o politica 'wrapping'/'saturating'.");
    else
      snprintf(out, out_sz, "Hint: The arithmetic operation exceeded the type width bounds under 'checked' policy. Use a wider type (e.g. int64) or 'wrapping'/'saturating' policy.");
    return;
  }
  if (!strcmp(cls, "DIVIDE_BY_ZERO")) {
    if (lang == HPHL_LANG_PT)
      snprintf(out, out_sz, "Dica: Tentativa de divisao ou modulo por zero. Verifique se o denominador e diferente de zero antes da operacao.");
    else if (lang == HPHL_LANG_ES)
      snprintf(out, out_sz, "Pista: Intento de division o modulo por cero. Verifique que el denominador sea distinto de cero antes de la operacion.");
    else
      snprintf(out, out_sz, "Hint: Attempted division or modulo by zero. Ensure the denominator is non-zero before dividing.");
    return;
  }
  if (!strcmp(cls, "MATCH_FAILED")) {
    if (lang == HPHL_LANG_PT)
      snprintf(out, out_sz, "Dica: Nenhum braco do 'match' correspondeu ao valor avaliado. Adicione um braco curinga ('_') para garantir exaustividade.");
    else if (lang == HPHL_LANG_ES)
      snprintf(out, out_sz, "Pista: Ninguna rama del 'match' coincidio con el valor evaluado. Agregue una rama comodin ('_') para garantizar exhaustividad.");
    else
      snprintf(out, out_sz, "Hint: No 'match' arm matched the evaluated value. Add a wildcard arm ('_') to ensure exhaustiveness.");
    return;
  }
  if (!strcmp(cls, "UNHANDLED_THROW")) {
    if (lang == HPHL_LANG_PT)
      snprintf(out, out_sz, "Dica: Uma excecao foi lancada via 'throw' fora de qualquer bloco 'try { ... } catch'. Envolva a chamada em um bloco try/catch.");
    else if (lang == HPHL_LANG_ES)
      snprintf(out, out_sz, "Pista: Se lanzo una excepcion mediante 'throw' fuera de cualquier bloque 'try { ... } catch'. Envuelva la llamada en un bloque try/catch.");
    else
      snprintf(out, out_sz, "Hint: An exception was thrown via 'throw' without an enclosing 'try { ... } catch' block. Wrap the call in a try/catch block.");
    return;
  }
  if (lang == HPHL_LANG_PT)
    snprintf(out, out_sz, "Dica: Acesso invalido a memoria no endereco 0x%llx. Verifique limites de colecoes, ponteiros pendentes ou execute com --null-checks.", fault);
  else if (lang == HPHL_LANG_ES)
    snprintf(out, out_sz, "Pista: Acceso invalido a memoria en la direccion 0x%llx. Verifique limites de colecciones, punteros pendientes o ejecute con --null-checks.", fault);
  else
    snprintf(out, out_sz, "Hint: Invalid memory access at address 0x%llx. Check collection bounds, dangling pointers, or run with --null-checks.", fault);
}

static void hphl_get_thread_desc(HphlLang lang, int wid, unsigned long pid, unsigned long tid,
                                 char* out, size_t out_sz) {
  if (wid >= 0) {
    if (lang == HPHL_LANG_PT)
      snprintf(out, out_sz, "Thread de Trabalho (Worker #%d) [PID: %lu, TID: %lu]", wid, pid, tid);
    else if (lang == HPHL_LANG_ES)
      snprintf(out, out_sz, "Hilo de Trabajo (Worker #%d) [PID: %lu, TID: %lu]", wid, pid, tid);
    else
      snprintf(out, out_sz, "Worker Thread #%d [PID: %lu, TID: %lu]", wid, pid, tid);
  } else {
    if (lang == HPHL_LANG_PT)
      snprintf(out, out_sz, "Thread Principal (Main Thread) [PID: %lu, TID: %lu]", pid, tid);
    else if (lang == HPHL_LANG_ES)
      snprintf(out, out_sz, "Hilo Principal (Main Thread) [PID: %lu, TID: %lu]", pid, tid);
    else
      snprintf(out, out_sz, "Main Thread [PID: %lu, TID: %lu]", pid, tid);
  }
}

#ifdef _WIN32
static void hphl_emit_windows_crash_report(
    const char* cls, const char* custom_msg, unsigned long ecode,
    EXCEPTION_POINTERS* ep, const void* caller_pc) {
  HphlLang lang = hphl_get_active_lang();
  int wid = hphl_current_worker_id();
  DWORD pid = GetCurrentProcessId();
  DWORD tid = GetCurrentThreadId();
  char thread_str[256];
  hphl_get_thread_desc(lang, wid, (unsigned long)pid, (unsigned long)tid, thread_str, sizeof(thread_str));

  char task_str[256];
  hphl_get_task_desc(lang, task_str, sizeof(task_str));

  CONTEXT* ctx = ep ? ep->ContextRecord : NULL;
  unsigned long long rip = caller_pc ? (unsigned long long)(uintptr_t)caller_pc : (ctx ? (unsigned long long)ctx->Rip : 0ULL);
  unsigned long long rsp = ctx ? (unsigned long long)ctx->Rsp : 0ULL;
  unsigned long long fault = 0;
  int access_op = -1;
  if (ep && ep->ExceptionRecord && !caller_pc) {
    if (ep->ExceptionRecord->NumberParameters >= 1)
      access_op = (int)ep->ExceptionRecord->ExceptionInformation[0];
    if (ep->ExceptionRecord->NumberParameters >= 2)
      fault = (unsigned long long)ep->ExceptionRecord->ExceptionInformation[1];
  }

  HMODULE self = NULL;
  if (rip != 0) {
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       (LPCSTR)(uintptr_t)rip, &self);
  }
  char modPath[MAX_PATH]; modPath[0] = '\0';
  if (self) GetModuleFileNameA(self, modPath, sizeof(modPath) - 1);
  if (!modPath[0]) snprintf(modPath, sizeof(modPath), "(unknown)");

  unsigned long long ripOff = self ? (rip - (unsigned long long)(uintptr_t)self) : rip;

  MEMORY_BASIC_INFORMATION mbiRip, mbiFault, mbiRsp;
  memset(&mbiRip, 0, sizeof(mbiRip));
  memset(&mbiFault, 0, sizeof(mbiFault));
  memset(&mbiRsp, 0, sizeof(mbiRsp));

  int faultCommitted = 0;
  if (fault >= 0x10000ULL) {
    if (VirtualQuery((LPCVOID)fault, &mbiFault, sizeof(mbiFault))) {
      faultCommitted = (mbiFault.State == MEM_COMMIT);
    }
  }
  int stackCommitted = 0;
  if (rsp != 0 && VirtualQuery((LPCVOID)rsp, &mbiRsp, sizeof(mbiRsp))) {
    stackCommitted = (mbiRsp.State == MEM_COMMIT);
  }
  if (rip != 0) {
    VirtualQuery((LPCVOID)rip, &mbiRip, sizeof(mbiRip));
  }

  unsigned char ripBytes[8] = {0};
  if (rip >= 0x10000ULL && mbiRip.State == MEM_COMMIT &&
      (mbiRip.Protect & (PAGE_READONLY | PAGE_READWRITE | PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE))) {
    memcpy(ripBytes, (const void*)(uintptr_t)rip, 8);
  }

  if (!cls || !cls[0]) {
    cls = hphl_classify_crash(ecode, fault, rsp, faultCommitted, stackCommitted);
  }
  const char* title = hphl_get_title(lang, cls);
  const char* access_str = hphl_get_access_str(lang, access_op);
  (void)access_str;

  char hint_buf[512];
  hphl_get_hint(lang, cls, fault, hint_buf, sizeof(hint_buf));

  static HphlStackFrame raw_frames[HPHL_MAX_FRAMES];
  static HphlStackFrame frames[HPHL_MAX_FRAMES];
  int rawCount = 0;
  int frameCount = 0;

  if (ecode == 0xC00000FD) {
    hphl_load_dbghelp_ondemand();
    hphl_resolve_frame_info(rip, 0, &frames[0]);
    frameCount = 1;
  } else if (ctx) {
    rawCount = hphl_unwind_stack(ctx, raw_frames, HPHL_MAX_FRAMES);
    int startIdx = 0;
    if (caller_pc != NULL) {
      uint64_t target_pc = (uint64_t)(uintptr_t)caller_pc;
      int found = -1;
      for (int i = 0; i < rawCount; i++) {
        if (raw_frames[i].addr == target_pc ||
            (raw_frames[i].addr >= target_pc - 16 && raw_frames[i].addr <= target_pc + 16)) {
          found = i;
          break;
        }
      }
      if (found >= 0) {
        startIdx = found;
      } else {
        /* Insere o caller_pc exato como frame #00 e descarta frames internos do runtime */
        hphl_resolve_frame_info(target_pc, 1, &frames[frameCount++]);
        for (int i = 0; i < rawCount; i++) {
          const char* fn = raw_frames[i].fn_name;
          if (strncmp(fn, "hphl_", 5) != 0 && strcmp(fn, "??") != 0) {
            startIdx = i;
            break;
          }
          startIdx = i + 1;
        }
      }
    }
    for (int i = startIdx; i < rawCount && frameCount < HPHL_MAX_FRAMES; i++) {
      frames[frameCount++] = raw_frames[i];
    }
    if (frameCount == 0 && caller_pc != NULL) {
      hphl_resolve_frame_info((uint64_t)(uintptr_t)caller_pc, 1, &frames[frameCount++]);
    }
  }

  /* Se o frame #00 nao tiver source_file de DWARF/PDB, usa g_err_file_ptr / g_err_line_ptr do codegen HP-HL */
  if (frameCount > 0 && !frames[0].source_file[0] &&
      g_err_file_ptr && g_err_file_ptr[0] && g_err_line_ptr && *g_err_line_ptr > 0) {
    snprintf(frames[0].source_file, sizeof(frames[0].source_file), "%s", g_err_file_ptr);
    frames[0].source_line = (uint32_t)(*g_err_line_ptr);
  }

  const char* raw_loc = hphl_err_where();
  char loc_clean[256] = {0};
  if (raw_loc && raw_loc[0]) {
    if (raw_loc[0] == ' ' && raw_loc[1] == '(') {
      strncpy(loc_clean, raw_loc + 2, sizeof(loc_clean) - 1);
      char* cp = strrchr(loc_clean, ')');
      if (cp) *cp = '\0';
    } else {
      strncpy(loc_clean, raw_loc, sizeof(loc_clean) - 1);
    }
  } else if (frameCount > 0 && frames[0].source_file[0] && frames[0].source_line > 0) {
    snprintf(loc_clean, sizeof(loc_clean), "%s:%u", frames[0].source_file, (unsigned)frames[0].source_line);
  }

  char loc_full[512];
  if (loc_clean[0]) {
    if (frameCount > 0 && frames[0].fn_name[0] && strcmp(frames[0].fn_name, "??") != 0) {
      snprintf(loc_full, sizeof(loc_full), "%s in %s (+0x%llx)", loc_clean, frames[0].fn_name, (unsigned long long)frames[0].offset);
    } else {
      snprintf(loc_full, sizeof(loc_full), "%s", loc_clean);
    }
  } else {
    if (frameCount > 0 && frames[0].fn_name[0] && strcmp(frames[0].fn_name, "??") != 0) {
      snprintf(loc_full, sizeof(loc_full), "%s (+0x%llx) [%s]", frames[0].fn_name, (unsigned long long)frames[0].offset, frames[0].module_name);
    } else {
      snprintf(loc_full, sizeof(loc_full), "0x%llx [%s]", rip, modPath);
    }
  }

  long long gc_colls = hphl_gc_stats_collections();
  long long gc_freed = hphl_gc_stats_freed();
  int in_scratch = hphl_in_scratch();
  long long workers = (long long)hphl_active_worker_pool_size();

  char absDmpPath[MAX_PATH];
  int hasMinidump = hphl_write_minidump(ep, absDmpPath, sizeof(absDmpPath));

  char absLogPath[MAX_PATH];
  if (!GetFullPathNameA("crash.log", MAX_PATH, absLogPath, NULL)) {
    snprintf(absLogPath, sizeof(absLogPath), "crash.log");
  }

  FILE* flog = fopen("crash.log", "w");
  if (!flog) flog = fopen("hphl_crash.log", "w");
  if (flog) {
    setvbuf(flog, NULL, _IONBF, 0);

    fprintf(flog, "================================================================================\n");
    fprintf(flog, "                           HP-HL CRASH REPORT (v2.2)\n");
    fprintf(flog, "================================================================================\n");
    fprintf(flog, "[1] DIAGNOSTIC OVERVIEW / RESUMO DO DIAGNOSTICO\n");
    fprintf(flog, "--------------------------------------------------------------------------------\n");
    fprintf(flog, "Classification:   %s\n", cls);
    fprintf(flog, "ExceptionCode:    0x%08lx\n", ecode);
    if (custom_msg && custom_msg[0]) {
      fprintf(flog, "FailureMessage:   %s\n", custom_msg);
    }
    fprintf(flog, "SourceLocation:   %s\n", loc_full);
    fprintf(flog, "RIP Offset:       0x%llx\n", ripOff);
    fprintf(flog, "FaultAddress:     0x%llx\n", fault);
    fprintf(flog, "AccessType:       %s\n", (access_op == 0 ? "read" : (access_op == 1 ? "write" : (access_op == 8 ? "dep-exec" : "-"))));
    fprintf(flog, "FaultPage:        %s/%s/%s\n",
            hphl_mem_state_str(mbiFault.State),
            hphl_page_prot_str(mbiFault.Protect),
            hphl_mem_type_str(mbiFault.Type));
    fprintf(flog, "Module:           %s\n", modPath);
    fprintf(flog, "Thread:           %s\n", thread_str);
    fprintf(flog, "ActiveTask:       %s\n", task_str);
    if (hasMinidump) {
      fprintf(flog, "Minidump:         %s\n", absDmpPath);
    }
    fprintf(flog, "RootCause:        %s\n", title);
    fprintf(flog, "RuntimeTag:       hphl-rt-"
#ifdef HPHL_VERSION
            HPHL_VERSION
#else
            "2.2.0"
#endif
            "\n");
    {
      const char* e;
      e = getenv("HPHL_SAFE"); fprintf(flog, "Env HPHL_SAFE=%s\n", e ? e : "(unset)");
      e = getenv("HPHL_GC_PRESSURE"); fprintf(flog, "Env HPHL_GC_PRESSURE=%s\n", e ? e : "(unset)");
      e = getenv("HPHL_UNBUFFERED"); fprintf(flog, "Env HPHL_UNBUFFERED=%s\n", e ? e : "(unset)");
      e = getenv("HPHL_LANG"); fprintf(flog, "Env HPHL_LANG=%s\n", e ? e : "(unset)");
    }
    fprintf(flog, "\n");

    fprintf(flog, "[2] SYMBOLIZED CALL STACK / PILHA DE CHAMADAS\n");
    fprintf(flog, "--------------------------------------------------------------------------------\n");
    if (frameCount == 0) {
      fprintf(flog, "  (nenhum frame disponivel)\n");
    } else {
      for (int i = 0; i < frameCount; i++) {
        char fline[640];
        hphl_format_frame_line(i, &frames[i], fline, sizeof(fline));
        fprintf(flog, "%s\n", fline);
      }
    }
    fprintf(flog, "\n");

    fprintf(flog, "[3] RUNTIME TELEMETRY / TELEMETRIA DO RUNTIME\n");
    fprintf(flog, "--------------------------------------------------------------------------------\n");
    if (lang == HPHL_LANG_PT) {
      fprintf(flog, "Coletor de Lixo (GC):    Coletas: %lld | Memoria Total Liberada: %lld bytes\n", gc_colls, gc_freed);
      fprintf(flog, "Alocador Scratchpad:     %s\n", in_scratch ? "Ativo" : "Inativo");
      fprintf(flog, "Pool de Tarefas (Spawn): %lld workers ativos | %s\n", workers, task_str);
    } else if (lang == HPHL_LANG_ES) {
      fprintf(flog, "Recolector de Basura:    Colecciones: %lld | Memoria Liberada: %lld bytes\n", gc_colls, gc_freed);
      fprintf(flog, "Asignador Scratchpad:    %s\n", in_scratch ? "Activo" : "Inactivo");
      fprintf(flog, "Pool de Tareas (Spawn):  %lld workers activos | %s\n", workers, task_str);
    } else {
      fprintf(flog, "Garbage Collector (GC):  Collections: %lld | Memory Freed: %lld bytes\n", gc_colls, gc_freed);
      fprintf(flog, "Scratchpad Allocator:    %s\n", in_scratch ? "Active" : "Inactive");
      fprintf(flog, "Task Worker Pool:        %lld workers active | %s\n", workers, task_str);
    }
    fprintf(flog, "\n");

    fprintf(flog, "[4] ACTIONABLE ADVICE / RECOMENDACOES\n");
    fprintf(flog, "--------------------------------------------------------------------------------\n");
    fprintf(flog, "%s\n", hint_buf);
    fprintf(flog, "\n");

    if (ctx) {
      fprintf(flog, "================================================================================\n");
      fprintf(flog, "                  LOW-LEVEL RAW HARDWARE DUMP / DADOS BRUTOS\n");
      fprintf(flog, "================================================================================\n");
      fprintf(flog, "[5] CPU REGISTERS / REGISTRADORES DA CPU\n");
      fprintf(flog, "--------------------------------------------------------------------------------\n");
      fprintf(flog, "RAX: 0x%016llx  RBX: 0x%016llx  RCX: 0x%016llx  RDX: 0x%016llx\n",
              (unsigned long long)ctx->Rax, (unsigned long long)ctx->Rbx,
              (unsigned long long)ctx->Rcx, (unsigned long long)ctx->Rdx);
      fprintf(flog, "RSI: 0x%016llx  RDI: 0x%016llx  RBP: 0x%016llx  RSP: 0x%016llx\n",
              (unsigned long long)ctx->Rsi, (unsigned long long)ctx->Rdi,
              (unsigned long long)ctx->Rbp, (unsigned long long)ctx->Rsp);
      fprintf(flog, "R8:  0x%016llx  R9:  0x%016llx  R10: 0x%016llx  R11: 0x%016llx\n",
              (unsigned long long)ctx->R8, (unsigned long long)ctx->R9,
              (unsigned long long)ctx->R10, (unsigned long long)ctx->R11);
      fprintf(flog, "R12: 0x%016llx  R13: 0x%016llx  R14: 0x%016llx  R15: 0x%016llx\n",
              (unsigned long long)ctx->R12, (unsigned long long)ctx->R13,
              (unsigned long long)ctx->R14, (unsigned long long)ctx->R15);
      fprintf(flog, "RIP: 0x%016llx  EFLAGS: 0x%08lx\n\n",
              (unsigned long long)ctx->Rip, (unsigned long)ctx->EFlags);

      fprintf(flog, "[6] MEMORY PROTECTION & RIP BYTES\n");
      fprintf(flog, "--------------------------------------------------------------------------------\n");
      fprintf(flog, "RIP Page:   %s/%s/%s\n",
              hphl_mem_state_str(mbiRip.State), hphl_page_prot_str(mbiRip.Protect), hphl_mem_type_str(mbiRip.Type));
      fprintf(flog, "Fault Page: %s/%s/%s\n",
              hphl_mem_state_str(mbiFault.State), hphl_page_prot_str(mbiFault.Protect), hphl_mem_type_str(mbiFault.Type));
      fprintf(flog, "Stack Page: %s/%s/%s\n",
              hphl_mem_state_str(mbiRsp.State), hphl_page_prot_str(mbiRsp.Protect), hphl_mem_type_str(mbiRsp.Type));
      fprintf(flog, "RIP Bytes:  %02x %02x %02x %02x %02x %02x %02x %02x\n\n",
              ripBytes[0], ripBytes[1], ripBytes[2], ripBytes[3],
              ripBytes[4], ripBytes[5], ripBytes[6], ripBytes[7]);

      fprintf(flog, "[7] CALL STACK QUADWORDS (RSP TOP 32)\n");
      fprintf(flog, "--------------------------------------------------------------------------------\n");
      unsigned long long* sp = (unsigned long long*)rsp;
      for (int i = 0; i < 32; i++) {
        MEMORY_BASIC_INFORMATION mbi;
        if (VirtualQuery(&sp[i], &mbi, sizeof(mbi)) && mbi.State == MEM_COMMIT) {
          fprintf(flog, "[RSP+%03x] 0x%016llx\n", i * 8, sp[i]);
        }
      }
      fprintf(flog, "================================================================================\n");
    }

    fflush(flog);
    fclose(flog);
  }

  const char* lbl_msg = (lang == HPHL_LANG_PT ? "Mensagem" : (lang == HPHL_LANG_ES ? "Mensaje" : "Message"));
  const char* lbl_location = (lang == HPHL_LANG_PT ? "Local" : (lang == HPHL_LANG_ES ? "Ubicacion" : "Location"));
  const char* lbl_thread = (lang == HPHL_LANG_PT ? "Thread" : (lang == HPHL_LANG_ES ? "Hilo" : "Thread"));
  const char* lbl_task = (lang == HPHL_LANG_PT ? "Tarefa" : (lang == HPHL_LANG_ES ? "Tarea" : "Task"));
  const char* lbl_details = (lang == HPHL_LANG_PT ? "Detalhes" : (lang == HPHL_LANG_ES ? "Detalles" : "Details"));

  fprintf(stderr,
    "\n+------------------------------------------------------------------------------+\n"
    "| HP-HL CRASH: %s\n", title);
  if (custom_msg && custom_msg[0]) {
    fprintf(stderr, "| %-9s: %s\n", lbl_msg, custom_msg);
  }
  fprintf(stderr,
    "| %-9s: %s\n"
    "| %-9s: %s\n",
    lbl_location, loc_full,
    lbl_thread, thread_str);
  if (hphl_current_task_id() > 0 || hphl_pending_task_count() > 0) {
    fprintf(stderr, "| %-9s: %s\n", lbl_task, task_str);
  }
  if (frameCount > 0) {
    int showFrames = frameCount < 8 ? frameCount : 8;
    fprintf(stderr, "| %-9s:\n", "Stack");
    for (int i = 0; i < showFrames; i++) {
      char fline[640];
      hphl_format_frame_line(i, &frames[i], fline, sizeof(fline));
      fprintf(stderr, "|   %s\n", fline);
    }
    if (frameCount > showFrames) {
      fprintf(stderr, "|   ... (+%d frames in crash.log)\n", frameCount - showFrames);
    }
  }
  fprintf(stderr, "| %-9s: %s\n", lbl_details, absLogPath);
  if (hasMinidump) {
    fprintf(stderr, "| %-9s: %s\n", "Minidump", absDmpPath);
  }
  fprintf(stderr, "+------------------------------------------------------------------------------+\n\n");
  fflush(stderr);
}

LONG WINAPI hphl_crash_handler(EXCEPTION_POINTERS* ep) {
  static volatile LONG in_handler = 0;
  if (InterlockedCompareExchange(&in_handler, 1, 0) != 0) {
    fprintf(stderr, "\n[FATAL] Nested exception in hphl_crash_handler!\n");
    return EXCEPTION_CONTINUE_SEARCH;
  }
  unsigned long ecode = (ep && ep->ExceptionRecord) ? (unsigned long)ep->ExceptionRecord->ExceptionCode : 0xE0000001UL;
  hphl_emit_windows_crash_report(NULL, NULL, ecode, ep, NULL);
  TerminateProcess(GetCurrentProcess(), (UINT)ecode);
  return EXCEPTION_CONTINUE_SEARCH;
}

static LONG WINAPI hphl_veh_dispatcher(EXCEPTION_POINTERS* ep) {
  if (!ep || !ep->ExceptionRecord) return EXCEPTION_CONTINUE_SEARCH;
  unsigned long code = (unsigned long)ep->ExceptionRecord->ExceptionCode;
  if (code == 0xC0000005 || code == 0xC00000FD || code == 0xC000001D ||
      code == 0xC0000374 || code == 0xC0000090 || code == 0xC0000091 ||
      code == 0xC0000094 || code == 0xC0000095 ||
      code == 0x80000003 || code == 0xC0000006) {
    return hphl_crash_handler(ep);
  }
  return EXCEPTION_CONTINUE_SEARCH;
}

static void hphl_report_software_crash(const char* cls, const char* custom_msg, const void* caller_pc) {
  static volatile LONG in_sw_crash = 0;
  if (InterlockedCompareExchange(&in_sw_crash, 1, 0) != 0) return;

  __attribute__((aligned(16))) static CONTEXT sw_ctx;
  memset(&sw_ctx, 0, sizeof(sw_ctx));
  sw_ctx.ContextFlags = CONTEXT_FULL;
  RtlCaptureContext(&sw_ctx);

  EXCEPTION_RECORD er;
  memset(&er, 0, sizeof(er));
  er.ExceptionCode = 0xE0485048UL; /* 'HPH' software exception tag */
  er.ExceptionAddress = (PVOID)(caller_pc ? caller_pc : (const void*)(uintptr_t)sw_ctx.Rip);

  EXCEPTION_POINTERS ep;
  ep.ExceptionRecord = &er;
  ep.ContextRecord = &sw_ctx;

  hphl_emit_windows_crash_report(cls, custom_msg, er.ExceptionCode, &ep, caller_pc);
}
#else
#include <unistd.h>

static int hphl_posix_unwind(uintptr_t rip, uintptr_t rbp, const void* caller_pc,
                             HphlStackFrame* frames, int max_frames) {
  int count = 0;
  uintptr_t first_pc = caller_pc ? (uintptr_t)caller_pc : rip;
  if (first_pc != 0 && count < max_frames) {
    memset(&frames[count], 0, sizeof(HphlStackFrame));
    frames[count].addr = (uint64_t)first_pc;
    const char* fn = NULL;
    uintptr_t off = 0;
    uintptr_t lookup = caller_pc ? (first_pc - 1) : first_pc;
    if (hphl_lookup_symbol((const void*)lookup, &fn, &off) ||
        hphl_lookup_symbol((const void*)first_pc, &fn, &off)) {
      snprintf(frames[count].fn_name, sizeof(frames[count].fn_name), "%s", fn);
      frames[count].offset = (uint64_t)off;
    } else {
      snprintf(frames[count].fn_name, sizeof(frames[count].fn_name), "??");
    }
    snprintf(frames[count].module_name, sizeof(frames[count].module_name), "binary");
    if (g_err_file_ptr && g_err_file_ptr[0] && g_err_line_ptr && *g_err_line_ptr > 0) {
      snprintf(frames[count].source_file, sizeof(frames[count].source_file), "%s", g_err_file_ptr);
      frames[count].source_line = (uint32_t)(*g_err_line_ptr);
    }
    count++;
  }
  uintptr_t cur_rbp = rbp;
  for (int i = 0; i < 32 && count < max_frames && cur_rbp != 0; i++) {
    if (cur_rbp & (sizeof(uintptr_t) - 1)) break;
    uintptr_t* fp = (uintptr_t*)cur_rbp;
    uintptr_t next_rbp = fp[0];
    uintptr_t ret_addr = fp[1];
    if (ret_addr <= 0x1000) break;
    if (ret_addr != first_pc) {
      memset(&frames[count], 0, sizeof(HphlStackFrame));
      frames[count].addr = (uint64_t)ret_addr;
      const char* fn = NULL;
      uintptr_t off = 0;
      if (hphl_lookup_symbol((const void*)(ret_addr - 1), &fn, &off) ||
          hphl_lookup_symbol((const void*)ret_addr, &fn, &off)) {
        snprintf(frames[count].fn_name, sizeof(frames[count].fn_name), "%s", fn);
        frames[count].offset = (uint64_t)off;
      } else {
        snprintf(frames[count].fn_name, sizeof(frames[count].fn_name), "??");
      }
      snprintf(frames[count].module_name, sizeof(frames[count].module_name), "binary");
      count++;
    }
    if (next_rbp <= cur_rbp || next_rbp - cur_rbp > 0x100000) break;
    cur_rbp = next_rbp;
  }
  return count;
}

static void hphl_emit_posix_crash_report(const char* cls, const char* custom_msg, int sig,
                                         void* fault_addr, unsigned long long rip,
                                         unsigned long long rsp, unsigned long long rbp,
                                         const void* caller_pc) {
  HphlLang lang = hphl_get_active_lang();
  int wid = hphl_current_worker_id();
  unsigned long pid = (unsigned long)getpid();
  unsigned long tid = (unsigned long)(uintptr_t)pthread_self();
  char thread_str[256];
  hphl_get_thread_desc(lang, wid, pid, tid, thread_str, sizeof(thread_str));

  char task_str[256];
  hphl_get_task_desc(lang, task_str, sizeof(task_str));

  const char* title = hphl_get_title(lang, cls);
  char hint_buf[512];
  hphl_get_hint(lang, cls, (unsigned long long)(uintptr_t)fault_addr, hint_buf, sizeof(hint_buf));

  static HphlStackFrame frames[HPHL_MAX_FRAMES];
  int frameCount = hphl_posix_unwind((uintptr_t)rip, (uintptr_t)rbp, caller_pc, frames, HPHL_MAX_FRAMES);

  char loc_full[512];
  if (frameCount > 0 && frames[0].source_file[0] && frames[0].source_line > 0) {
    snprintf(loc_full, sizeof(loc_full), "%s:%u in %s (+0x%llx)",
             frames[0].source_file, (unsigned)frames[0].source_line,
             frames[0].fn_name, (unsigned long long)frames[0].offset);
  } else if (frameCount > 0 && strcmp(frames[0].fn_name, "??") != 0) {
    snprintf(loc_full, sizeof(loc_full), "%s (+0x%llx)", frames[0].fn_name, (unsigned long long)frames[0].offset);
  } else {
    snprintf(loc_full, sizeof(loc_full), "0x%llx", rip);
  }

  long long gc_colls = hphl_gc_stats_collections();
  long long gc_freed = hphl_gc_stats_freed();
  int in_scratch = hphl_in_scratch();
  long long workers = (long long)hphl_active_worker_pool_size();

  FILE* flog = fopen("crash.log", "w");
  if (flog) {
    fprintf(flog, "================================================================================\n");
    fprintf(flog, "                        HP-HL CRASH REPORT (v2.2 POSIX)\n");
    fprintf(flog, "================================================================================\n");
    fprintf(flog, "[1] DIAGNOSTIC OVERVIEW / RESUMO DO DIAGNOSTICO\n");
    fprintf(flog, "--------------------------------------------------------------------------------\n");
    fprintf(flog, "Classification:   %s\n", cls);
    fprintf(flog, "Signal:           %d\n", sig);
    if (custom_msg && custom_msg[0]) {
      fprintf(flog, "FailureMessage:   %s\n", custom_msg);
    }
    fprintf(flog, "SourceLocation:   %s\n", loc_full);
    fprintf(flog, "FaultAddress:     %p\n", fault_addr);
    fprintf(flog, "Thread:           %s\n", thread_str);
    fprintf(flog, "ActiveTask:       %s\n", task_str);
    fprintf(flog, "RootCause:        %s\n\n", title);

    fprintf(flog, "[2] SYMBOLIZED CALL STACK / PILHA DE CHAMADAS\n");
    fprintf(flog, "--------------------------------------------------------------------------------\n");
    for (int i = 0; i < frameCount; i++) {
      char fline[640];
      hphl_format_frame_line(i, &frames[i], fline, sizeof(fline));
      fprintf(flog, "%s\n", fline);
    }
    fprintf(flog, "\n[3] RUNTIME TELEMETRY / TELEMETRIA DO RUNTIME\n");
    fprintf(flog, "--------------------------------------------------------------------------------\n");
    fprintf(flog, "GC Collections: %lld | Memory Freed: %lld bytes | Scratchpad: %d | Workers: %lld\n",
            gc_colls, gc_freed, in_scratch, workers);
    fprintf(flog, "\n[4] ACTIONABLE ADVICE / RECOMENDACOES\n");
    fprintf(flog, "--------------------------------------------------------------------------------\n");
    fprintf(flog, "%s\n\n", hint_buf);
    fprintf(flog, "[5] CPU REGISTERS\n");
    fprintf(flog, "RIP/PC: 0x%016llx  RSP/SP: 0x%016llx  RBP/FP: 0x%016llx\n", rip, rsp, rbp);
    fprintf(flog, "================================================================================\n");
    fclose(flog);
  }

  fprintf(stderr,
    "\n+------------------------------------------------------------------------------+\n"
    "| HP-HL CRASH: %s\n", title);
  if (custom_msg && custom_msg[0]) {
    fprintf(stderr, "| Message  : %s\n", custom_msg);
  }
  fprintf(stderr,
    "| Location : %s\n"
    "| Thread   : %s\n",
    loc_full, thread_str);
  if (hphl_current_task_id() > 0 || hphl_pending_task_count() > 0) {
    fprintf(stderr, "| Task     : %s\n", task_str);
  }
  if (frameCount > 0) {
    int showFrames = frameCount < 8 ? frameCount : 8;
    fprintf(stderr, "| Stack    :\n");
    for (int i = 0; i < showFrames; i++) {
      char fline[640];
      hphl_format_frame_line(i, &frames[i], fline, sizeof(fline));
      fprintf(stderr, "|   %s\n", fline);
    }
  }
  fprintf(stderr,
    "| Details  : crash.log\n"
    "+------------------------------------------------------------------------------+\n\n");
  fflush(stderr);
}

static void hphl_posix_crash_handler(int sig, siginfo_t* info, void* ucontext) {
  static volatile int in_posix_handler = 0;
  if (__sync_lock_test_and_set(&in_posix_handler, 1) != 0) {
    _exit(128 + sig);
  }
  void* addr = info ? info->si_addr : NULL;
  unsigned long long rip = 0, rsp = 0, rbp = 0;
#if defined(__x86_64__) || defined(__amd64__)
  #if defined(__APPLE__)
    ucontext_t* uc = (ucontext_t*)ucontext;
    if (uc && uc->uc_mcontext) {
      rip = uc->uc_mcontext->__ss.__rip;
      rsp = uc->uc_mcontext->__ss.__rsp;
      rbp = uc->uc_mcontext->__ss.__rbp;
    }
  #elif defined(REG_RIP)
    ucontext_t* uc = (ucontext_t*)ucontext;
    if (uc) {
      rip = (unsigned long long)uc->uc_mcontext.gregs[REG_RIP];
      rsp = (unsigned long long)uc->uc_mcontext.gregs[REG_RSP];
      rbp = (unsigned long long)uc->uc_mcontext.gregs[REG_RBP];
    }
  #endif
#elif defined(__aarch64__)
  #if defined(__APPLE__)
    ucontext_t* uc = (ucontext_t*)ucontext;
    if (uc && uc->uc_mcontext) {
      rip = uc->uc_mcontext->__ss.__pc;
      rsp = uc->uc_mcontext->__ss.__sp;
      rbp = uc->uc_mcontext->__ss.__fp;
    }
  #else
    ucontext_t* uc = (ucontext_t*)ucontext;
    if (uc) {
      rip = (unsigned long long)uc->uc_mcontext.pc;
      rsp = (unsigned long long)uc->uc_mcontext.sp;
      rbp = (unsigned long long)uc->uc_mcontext.regs[29];
    }
  #endif
#endif

  const char* cls = "UNKNOWN";
  if (sig == SIGSEGV || sig == SIGBUS) {
    cls = ((uintptr_t)addr < 0x10000ULL) ? "NULL_DEREF" : "ACCESS_VIOLATION";
  } else if (sig == SIGFPE) {
    cls = "DIVIDE_BY_ZERO";
  } else if (sig == SIGILL) {
    cls = "BAD_INSTRUCTION";
  }

  hphl_emit_posix_crash_report(cls, NULL, sig, addr, rip, rsp, rbp, NULL);
  signal(sig, SIG_DFL);
  raise(sig);
}

static void hphl_report_software_crash(const char* cls, const char* custom_msg, const void* caller_pc) {
  static volatile int in_sw_crash = 0;
  if (__sync_lock_test_and_set(&in_sw_crash, 1) != 0) return;
  uintptr_t rbp = (uintptr_t)__builtin_frame_address(0);
  uintptr_t rip = caller_pc ? (uintptr_t)caller_pc : 0;
  hphl_emit_posix_crash_report(cls, custom_msg, 0, NULL, (unsigned long long)rip, 0, (unsigned long long)rbp, caller_pc);
}
#endif

/* Fase 1.4: garante stack para o handler rodar mesmo com a stack do programa esgotada. */
void hphl_reserve_handler_stack(void) {
#ifdef _WIN32
  ULONG sz = 64 * 1024;
  SetThreadStackGuarantee(&sz);
#else
  (void)0;
#endif
}

void hphl_install_crash_handler(void) {
  static volatile LONG installed = 0;
  if (InterlockedCompareExchange(&installed, 1, 0) != 0) return;
#ifdef _WIN32
  SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
  hphl_reserve_handler_stack();
  AddVectoredExceptionHandler(1, hphl_veh_dispatcher);
  SetUnhandledExceptionFilter(hphl_crash_handler);
#else
  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_sigaction = hphl_posix_crash_handler;
  sa.sa_flags = SA_SIGINFO | SA_NODEFER | SA_RESETHAND;
  sigemptyset(&sa.sa_mask);
  sigaction(SIGSEGV, &sa, NULL);
  sigaction(SIGBUS, &sa, NULL);
  sigaction(SIGFPE, &sa, NULL);
  sigaction(SIGILL, &sa, NULL);
  sigaction(SIGABRT, &sa, NULL);
#endif
}

/* M14.4: handler instalado sempre (não só no boot do pool de spawn) —
 * diagnóstico de access violation em qualquer programa gerado.
 * stdout unbuffered: prints sobrevivem a abort/crash para depuração. */
__attribute__((constructor)) void hphl_crash_handler_init(void) {
  hphl_install_crash_handler();
  /* stdout unbuffered so sob HPHL_UNBUFFERED=1 (debug: prints sobrevivem a abort) */
  if (getenv("HPHL_UNBUFFERED")) setvbuf(stdout, NULL, _IONBF, 0);
}

static void hphl_print_core(const char* fmt, long long v) {
  printf(fmt, v);
}

void hphl_print_int(long long v) {
  hphl_print_core("%lld", v);
  fflush(stdout);
}

void hphl_print_uint(unsigned long long v) {
  printf("%llu", v);
  fflush(stdout);
}

void hphl_print_float(double v) {
  printf("%g", v);
  fflush(stdout);
}

void hphl_print_bool(int b) {
  printf(b ? "true" : "false");
  fflush(stdout);
}

void hphl_print_char(int c) {
  printf("%c", (char)c);
  fflush(stdout);
}

void hphl_print_string(const char* s) {
  if (!s) s = "(null)";
  printf("%s", s);
  fflush(stdout);
}


/* bounds check de indexaÃ§Ã£o de arrays (Milestone 2) */
void hphl_bounds_check(long long index, long long size) {
  if (index < 0 || index >= size) {
    const void* caller_pc = __builtin_return_address(0);
    char m[256];
    snprintf(m, sizeof m, "Indice %lld fora dos limites do array (tamanho %lld)%s",
             index, size, hphl_err_where());
    fprintf(stderr, "hphl: %s\n", m);
    hphl_dbg_exc_report(1, m);
    hphl_report_software_crash("BOUNDS_ERROR", m, caller_pc);
    exit(1);
  }
}

/* overflow policies (Milestone 2): 'checked' — resultado fora da faixa da
   largura do tipo (em bits) Ã© erro de runtime */
void hphl_overflow_check(long long v, long long min, long long max) {
  if (v < min || v > max) {
    const void* caller_pc = __builtin_return_address(0);
    char m[256];
    snprintf(m, sizeof m,
             "overflow em operaÃ§Ã£o inteira (valor %lld fora de [%lld, %lld])",
             v, min, max);
    fprintf(stderr, "hphl: %s\n", m);
    hphl_dbg_exc_report(3, m);
    hphl_report_software_crash("OVERFLOW_ERROR", m, caller_pc);
    exit(1);
  }
}

/* float overflow checked: verifica se resultado Ã© inf ou NaN */
void hphl_float_overflow_check(double* v) {
  if (isinf(*v) || isnan(*v)) {
    const void* caller_pc = __builtin_return_address(0);
    char m[256];
    snprintf(m, sizeof m, "overflow em operaÃ§Ã£o float (valor %s)",
             isinf(*v) ? (copysign(1.0, *v) > 0 ? "+inf" : "-inf") : "NaN");
    fprintf(stderr, "hphl: %s\n", m);
    hphl_dbg_exc_report(4, m);
    hphl_report_software_crash("OVERFLOW_ERROR", m, caller_pc);
    exit(1);
  }
}

/* divisÃ£o por zero sob polÃ­tica 'checked' */
void hphl_divide_by_zero(void) {
  const void* caller_pc = __builtin_return_address(0);
  char m[256];
  snprintf(m, sizeof m, "panic: DivisaoPorZero: divisor e zero%s", hphl_err_where());
  fprintf(stderr, "hphl: %s\n", m);
  hphl_dbg_exc_report(5, "DivisaoPorZero: divisor e zero");
  hphl_report_software_crash("DIVIDE_BY_ZERO", m, caller_pc);
  exit(1);
}

/* match terminou sem nenhum braÃ§o (inalcanÃ§Ã¡vel se exaustivo; acontece se
   todas as guardas 'when' de um sujeito sem '_' falharem) */
void hphl_match_fail(void) {
  const void* caller_pc = __builtin_return_address(0);
  const char* m = "match nÃ£o correspondeu a nenhum braÃ§o";
  fprintf(stderr, "hphl: %s\n", m);
  hphl_dbg_exc_report(6, m);
  hphl_report_software_crash("MATCH_FAILED", m, caller_pc);
  exit(1);
}

/* ==== Localizacao de erro ====
 * O modulo gerado mantem um global de linha corrente e registra o ponteiro
 * uma vez (hphl_err_register). Cada statement faz so um store de i32 nesse
 * global -- sem call no caminho quente -- e o runtime anexa "arquivo:linha"
 * as mensagens de bounds check, null check e panic. E o que transforma
 * "Indice 5 fora dos limites" em "... (src\\main.hphl:42)". */

/* Chamado UMA vez pelo modulo gerado, apontando para os globais que ele
 * mantem. Assim o store por statement e so um mov de 4 bytes. */
void hphl_err_register(const char* file, int* lineSlot) {
  g_err_file_ptr = file;
  g_err_line_ptr = lineSlot;
}

void hphl_err_set_location(const char* file, int line) {
  (void)file;
  if (g_err_line_ptr) *g_err_line_ptr = line;
}

void hphl_err_clear_location(void) {
  if (g_err_line_ptr) *g_err_line_ptr = 0;
}

const char* hphl_err_where(void) {
  static __thread char buf[600];
  buf[0] = '\0';
  if (!g_err_file_ptr || !g_err_line_ptr) return buf;
  int line = *g_err_line_ptr;
  if (!g_err_file_ptr[0] || line <= 0) return buf;
  snprintf(buf, sizeof buf, " (%s:%d)", g_err_file_ptr, line);
  return buf;
}

/* panic("...") — falha crítica do programa */
void hphl_panic(const char* msg) {
  const void* caller_pc = __builtin_return_address(0);
  char m[512];
  /* Se a mensagem já traz arquivo:linha (NullReferenceError), não duplica. */
  const char* paren = msg ? strrchr(msg, '(') : NULL;
  int hasLoc = (paren != NULL && strchr(paren, ':') != NULL);
  if (hasLoc) {
    snprintf(m, sizeof m, "panic: %s", msg ? msg : "(sem mensagem)");
  } else {
    snprintf(m, sizeof m, "panic: %s%s", msg ? msg : "(sem mensagem)", hphl_err_where());
  }
  fprintf(stderr, "hphl: %s\n", m);
  hphl_dbg_exc_report(7, m);
  const char* cls = "PANIC";
  if (msg && strncmp(msg, "NullReferenceError", 18) == 0) {
    cls = "NULL_DEREF";
  } else if (msg && strncmp(msg, "DivisaoPorZero", 14) == 0) {
    cls = "DIVIDE_BY_ZERO";
  } else if (msg && strncmp(msg, "IndexOutOfBounds", 16) == 0) {
    cls = "BOUNDS_ERROR";
  } else if (msg && strncmp(msg, "throw sem 'catch'", 17) == 0) {
    cls = "UNHANDLED_THROW";
  }
  hphl_report_software_crash(cls, m, caller_pc);
  exit(1);
}

/* assert(cond) — invariante de desenvolvimento; falha fatal.
 * Fase 2: anexa arquivo:linha publicados pelo codegen. */
void hphl_assert(long long cond, const char* msg) {
  if (!cond) {
    const void* caller_pc = __builtin_return_address(0);
    char m[512];
    snprintf(m, sizeof m, "assert falhou: %s%s", msg ? msg : "(sem mensagem)", hphl_err_where());
    fprintf(stderr, "hphl: %s\n", m);
    hphl_dbg_exc_report(8, m);
    hphl_report_software_crash("ASSERT_FAILED", m, caller_pc);
    exit(1);
  }
}

/* ---------------------------------------------------------------------------
 * Exceções do backend LLVM IR / multi-backend (C9): try/throw com cadeia de
 * handlers por thread. Registro [rip][rsp][rbp][prev][payload].
 * Em x86_64, hphl_exc_begin / hphl_exc_restore usam assembly naked específico
 * da ABI (Windows x64 passa em %rcx; System V AMD64 passa em %rdi).
 * Em outras arquiteturas (AArch64, WASM), utiliza jmp_buf inline (setjmp/longjmp).
 * ------------------------------------------------------------------------ */
typedef struct HphlExc {
  uint64_t rip;            /* 0x00: continuação do hphl_exc_begin no caller */
  uint64_t rsp;            /* 0x08: RSP do caller no momento do call */
  uint64_t rbp;            /* 0x10: RBP do caller (frame pointer) */
  struct HphlExc* prev;    /* 0x18: handler externo (cadeia TLS) */
  void* payload;           /* 0x20: valor do throw corrente */
  jmp_buf jb;              /* fallback setjmp/longjmp para arch não-x86 */
} HphlExc;

_Thread_local static HphlExc* hphl_exc_current = NULL;

void* hphl_exc_new(void) {
  HphlExc* e = (HphlExc*)calloc(1, sizeof(HphlExc));
  if (!e) {
    fprintf(stderr, "hphl: out of memory em hphl_exc_new\n");
    exit(1);
  }
  return e;
}

void hphl_exc_free(void* p) { free(p); }

void hphl_exc_push(void* p) {
  HphlExc* e = (HphlExc*)p;
  e->prev = hphl_exc_current;
  hphl_exc_current = e;
}

void hphl_exc_end(void* p) {
  HphlExc* e = (HphlExc*)p;
  if (hphl_exc_current == e) hphl_exc_current = e->prev;
}

void* hphl_exc_payload(void* p) { return ((HphlExc*)p)->payload; }

#if defined(_WIN32) && (defined(__x86_64__) || defined(_M_X64))
__attribute__((naked)) int hphl_exc_begin(void* rec) {
  __asm__ volatile(
    "movq %rcx, %r11\n\t"
    "movq %rbp, 16(%r11)\n\t"
    "leaq 8(%rsp), %rax\n\t"
    "movq %rax, 8(%r11)\n\t"
    "movq (%rsp), %rax\n\t"
    "movq %rax, 0(%r11)\n\t"
    "xorl %eax, %eax\n\t"
    "retq"
  );
}
__attribute__((naked)) void hphl_exc_restore(void* rec) {
  __asm__ volatile(
    "movq %rcx, %r11\n\t"
    "movq 16(%r11), %rbp\n\t"
    "movq 8(%r11), %rsp\n\t"
    "movq 0(%r11), %r11\n\t"
    "movq $1, %rax\n\t"
    "jmpq *%r11"
  );
}
#elif (defined(__x86_64__) || defined(__amd64__))
__attribute__((naked)) int hphl_exc_begin(void* rec) {
  __asm__ volatile(
    "movq %rdi, %r11\n\t"
    "movq %rbp, 16(%r11)\n\t"
    "leaq 8(%rsp), %rax\n\t"
    "movq %rax, 8(%r11)\n\t"
    "movq (%rsp), %rax\n\t"
    "movq %rax, 0(%r11)\n\t"
    "xorl %eax, %eax\n\t"
    "retq"
  );
}
__attribute__((naked)) void hphl_exc_restore(void* rec) {
  __asm__ volatile(
    "movq %rdi, %r11\n\t"
    "movq 16(%r11), %rbp\n\t"
    "movq 8(%r11), %rsp\n\t"
    "movq 0(%r11), %r11\n\t"
    "movq $1, %rax\n\t"
    "jmpq *%r11"
  );
}
#else
int hphl_exc_begin(void* rec) {
  HphlExc* e = (HphlExc*)rec;
  return setjmp(e->jb);
}
void hphl_exc_restore(void* rec) {
  HphlExc* e = (HphlExc*)rec;
  longjmp(e->jb, 1);
}
#endif

void hphl_throw(void* payload) {
  HphlExc* e = hphl_exc_current;
  if (!e) {
    const void* caller_pc = __builtin_return_address(0);
    char m[256];
    snprintf(m, sizeof m, "throw sem 'catch' ativo%s", hphl_err_where());
    fprintf(stderr, "hphl: throw sem 'catch' ativo\n");
    hphl_dbg_exc_report(9, m);
    hphl_report_software_crash("UNHANDLED_THROW", m, caller_pc);
    exit(1);
  }
  e->payload = payload;
  hphl_exc_current = e->prev;
  hphl_exc_restore(e);
  fprintf(stderr, "hphl: hphl_exc_restore retornou (não deveria)\n");
  exit(1);
}

void* hphl_box_i64(long long v) {
  void* p = malloc(8);
  if (!p) {
    fprintf(stderr, "hphl: out of memory em hphl_box_i64\n");
    exit(1);
  }
  *(long long*)p = v;
  return p;
}

long long hphl_unbox_i64(void* p) { return *(long long*)p; }

#define HPHL_SLAB_CHUNK_SIZE (64 * 1024 * 1024)

typedef struct HphlSlabChunk {
  struct HphlSlabChunk* next;
} HphlSlabChunk;

#if defined(__GNUC__) || defined(__clang__)
#define HPHL_THREAD_LOCAL __thread
#elif defined(_MSC_VER)
#define HPHL_THREAD_LOCAL __declspec(thread)
#else
#define HPHL_THREAD_LOCAL _Thread_local
#endif

static HPHL_THREAD_LOCAL char* g_struct_slab_cur = NULL;
static HPHL_THREAD_LOCAL char* g_struct_slab_end = NULL;
static HPHL_THREAD_LOCAL HphlSlabChunk* g_struct_chunks = NULL;

void* hphl_struct_alloc(size_t n) {
  size_t sz = (n + 15) & ~15;
  if (sz == 0) sz = 16;
  if (__builtin_expect(g_struct_slab_cur + sz <= g_struct_slab_end, 1)) {
    char* p = g_struct_slab_cur;
    g_struct_slab_cur += sz;
#if defined(__AVX2__)
    if (sz == 32) {
      __asm__ volatile (
        "vpxor %%ymm0, %%ymm0, %%ymm0\n\t"
        "vmovdqu %%ymm0, (%0)\n\t"
        : : "r"(p) : "ymm0", "memory"
      );
      return p;
    }
    if (sz == 48) {
      __asm__ volatile (
        "vpxor %%ymm0, %%ymm0, %%ymm0\n\t"
        "vmovdqu %%ymm0, (%0)\n\t"
        "vmovdqu %%xmm0, 32(%0)\n\t"
        : : "r"(p) : "ymm0", "memory"
      );
      return p;
    }
    if (sz == 64) {
      __asm__ volatile (
        "vpxor %%ymm0, %%ymm0, %%ymm0\n\t"
        "vmovdqu %%ymm0, (%0)\n\t"
        "vmovdqu %%ymm0, 32(%0)\n\t"
        : : "r"(p) : "ymm0", "memory"
      );
      return p;
    }
#endif
#if defined(__x86_64__) || defined(_M_X64)
    if (sz == 16) {
      __asm__ volatile (
        "xorq %%rax, %%rax\n\t"
        "movq %%rax, (%0)\n\t"
        "movq %%rax, 8(%0)\n\t"
        : : "r"(p) : "rax", "memory"
      );
      return p;
    }
    if (sz == 32) {
      __asm__ volatile (
        "xorq %%rax, %%rax\n\t"
        "movq %%rax, (%0)\n\t"
        "movq %%rax, 8(%0)\n\t"
        "movq %%rax, 16(%0)\n\t"
        "movq %%rax, 24(%0)\n\t"
        : : "r"(p) : "rax", "memory"
      );
      return p;
    }
    if (sz == 48) {
      __asm__ volatile (
        "xorq %%rax, %%rax\n\t"
        "movq %%rax, (%0)\n\t"
        "movq %%rax, 8(%0)\n\t"
        "movq %%rax, 16(%0)\n\t"
        "movq %%rax, 24(%0)\n\t"
        "movq %%rax, 32(%0)\n\t"
        "movq %%rax, 40(%0)\n\t"
        : : "r"(p) : "rax", "memory"
      );
      return p;
    }
#endif
    memset(p, 0, sz);
    return p;
  }
  size_t alloc_sz = (sz > HPHL_SLAB_CHUNK_SIZE) ? sz + sizeof(HphlSlabChunk) : HPHL_SLAB_CHUNK_SIZE;
  HphlSlabChunk* chunk = (HphlSlabChunk*)malloc(alloc_sz);
  if (!chunk) return calloc(1, sz);
  chunk->next = g_struct_chunks;
  g_struct_chunks = chunk;
  g_struct_slab_cur = (char*)chunk + sizeof(HphlSlabChunk);
  g_struct_slab_end = (char*)chunk + alloc_sz;
  char* p = g_struct_slab_cur;
  g_struct_slab_cur += sz;
  memset(p, 0, sz);
  return p;
}

/* cópia por valor de struct: bloco novo e independente (hphl_struct_copy).
 * NOTA: cada ramo copia EXATAMENTE n bytes. Ramos inexatos (ex: copiar 32B
 * para n<32) corrompem o destino quando ele é um alloca de n bytes (SROA/LTO)
 * em vez de um slot de slab. */
void* hphl_struct_copy(const void* src, size_t n) {
  /* Struct copy e' um valor independente que pode escapar (campo, indice de
   * lista, return). O slab bump de hphl_struct_alloc nunca libera: um loop
   * com list<Struct>.Add/return crescia linearmente (~7 GB no editor).
   * Alocamos no heap rastreado pelo GC, com SCAN_ALL (o payload pode conter
   * ponteiros GC: string, list, objeto, struct aninhada). O bloco de origem
   * e' pinado como root transiente durante a alocacao, porque o GC roda
   * ANTES de registrar o destino e src pode viver so' num registrador/SSA. */
  void* keep = (void*)src;
  int pin = (src && hphl_gc_is_managed(keep));
  if (pin) hphl_gc_push_root1(&keep);
  void* p = hphl_gc_alloc_array(n);
  if (p && n && src) {
#if defined(__AVX2__)
    if (n == 32) {
      __asm__ volatile (
        "vmovdqu (%1), %%ymm0\n\t"
        "vmovdqu %%ymm0, (%0)\n\t"
        :
        : "r"(p), "r"(src)
        : "ymm0", "memory"
      );
      goto done;
    }
#elif defined(__x86_64__) || defined(_M_X64)
    if (n == 24) {
      __asm__ volatile (
        "movq (%1), %%rax\n\t"
        "movq %%rax, (%0)\n\t"
        "movq 8(%1), %%rax\n\t"
        "movq %%rax, 8(%0)\n\t"
        "movq 16(%1), %%rax\n\t"
        "movq %%rax, 16(%0)\n\t"
        :
        : "r"(p), "r"(src)
        : "rax", "memory"
      );
      goto done;
    }
#endif
#if defined(__x86_64__) || defined(_M_X64)
    if (n == 16) {
      __asm__ volatile (
        "movq (%1), %%rax\n\t"
        "movq %%rax, (%0)\n\t"
        "movq 8(%1), %%rax\n\t"
        "movq %%rax, 8(%0)\n\t"
        :
        : "r"(p), "r"(src)
        : "rax", "memory"
      );
      goto done;
    }
    if (n == 8) {
      __asm__ volatile (
        "movq (%1), %%rax\n\t"
        "movq %%rax, (%0)\n\t"
        :
        : "r"(p), "r"(src)
        : "rax", "memory"
      );
      goto done;
    }
#endif
    memcpy(p, src, n);
  }
done:
  if (pin) hphl_gc_pop_roots1();
  return p;
}

/* cópia por valor de struct POD (sem referências GC):
 * Aloca bloco no GC com HPHL_HDR_NOSCAN_BIT para que o coletor NUNCA
 * inspecione seus campos numéricos, e copia src ANTES do registro GC
 * (dispensando hphl_gc_is_managed / push_root / zeroing redundante). */
void* hphl_struct_copy_pod(const void* src, size_t n) {
  return hphl_shared_alloc_pod_copy(src, n);
}

void* hphl_struct_save(void) {
  return (void*)g_struct_slab_cur;
}

void hphl_struct_restore(void* mark) {
  g_struct_slab_cur = (char*)mark;
}

/* ---------------------------------------------------------------------------
 * `threadlocal` (spec Â§10, M2): variÃ¡vel global com um slot por thread.
 * Todo o programa roda no main ou em threads criadas via CreateThread
 * (tarefas), entÃ£o um Ã­ndice TLS por processo serve: hphl_tls_setup(bytes)
 * Ã© chamado no prÃ³logo de Main (registra o tamanho do bloco e aloca o Ã­ndice)
 * e hphl_tls_block() devolve o bloco da thread corrente â€” allocado sob
 * demanda, zerado, e nunca liberado (o processo inteiro vive junto).
 * ------------------------------------------------------------------------ */
static DWORD hphl_tls_index = TLS_OUT_OF_INDEXES;
static int hphl_tls_bytes = 0;

void hphl_tls_setup(int bytes) {
  if (hphl_tls_index == TLS_OUT_OF_INDEXES)
    hphl_tls_index = TlsAlloc();
  hphl_tls_bytes = bytes;
}

void* hphl_tls_block(void) {
  if (hphl_tls_index == TLS_OUT_OF_INDEXES) return NULL; /* sem setup: Main */
  void* b = TlsGetValue(hphl_tls_index);
  if (!b) {
    b = calloc(1, (size_t)hphl_tls_bytes);
    if (!b) {
      fprintf(stderr, "hphl: out of memory em bloco threadlocal\n");
      exit(1);
    }
    TlsSetValue(hphl_tls_index, b);
  }
  return b;
}

