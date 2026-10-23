#include <sys/stat.h>
#include <sys/types.h>
/* M27: command-line arguments (set by main.cpp before running HP-HL program) */
char** hphl_argv = NULL;
int hphl_argc = 0;
void hphl_init_args(int argc, char** argv) { hphl_argc = argc; hphl_argv = argv; }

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
    FILE* f = fopen(path, "rb");
    if (!f) return 0;
    fclose(f);
    return 1;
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

#ifdef _WIN32
/* Fase 0 (contenção de crashes): classificação barata, sem syscall no fast-path.
 * Só executa dentro do handler (processo já morrendo), então VirtualQuery é ok. */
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
/* Classifica o crash em categorias acionáveis. Não toca em heap, só registradores. */
static const char* hphl_classify_crash(unsigned long code,
    unsigned long long fault, unsigned long long rsp,
    int faultCommitted, int stackCommitted) {
  if (code == 0xC00000FD) return "STACK_OVERFLOW";
  if (code == 0xC0000374) return "HEAP_CORRUPTION";
  if (code == 0xC000001D || code == 0xC0000090 || code == 0xC0000091) return "BAD_INSTRUCTION";
  if (code == 0xC0000005) {
    if (fault < 0x10000ULL) return "NULL_DEREF";
    if (!faultCommitted) {
      /* Fault perto da stack = estourou guard page; longe = OOB em gap não-comprometido */
      unsigned long long d = fault > rsp ? fault - rsp : rsp - fault;
      if (d < 256 * 1024ULL || !stackCommitted) return "STACK_GUARD_OR_OOB";
      return "HEAP_OOB_UNCOMMITTED";
    }
    return "ACCESS_VIOLATION";
  }
  return "UNKNOWN";
}
LONG WINAPI hphl_crash_handler(EXCEPTION_POINTERS* ep) {
  HMODULE self = NULL;
  GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, (LPCSTR)ep->ExceptionRecord->ExceptionAddress, &self);
  unsigned long long rip = (unsigned long long)ep->ContextRecord->Rip;
  unsigned char* p = (unsigned char*)ep->ContextRecord->Rip;
  MEMORY_BASIC_INFORMATION mbiRip, mbiRdi, mbiRsp;
  /* Fase 1.4: este fprintf cru tem ~30 args e é o maior consumidor de stack
   * do handler. Sob STACK_OVERFLOW ele mesmo causa nested fault — pular. */
  int noStackTop = ((unsigned long)ep->ExceptionRecord->ExceptionCode == 0xC00000FD);
  if (!noStackTop) {
    VirtualQuery((LPCVOID)ep->ContextRecord->Rip, &mbiRip, sizeof(mbiRip));
    VirtualQuery((LPCVOID)ep->ContextRecord->Rdi, &mbiRdi, sizeof(mbiRdi));
    VirtualQuery((LPCVOID)ep->ContextRecord->Rsp, &mbiRsp, sizeof(mbiRsp));
    fprintf(stderr, "[CRASH] code=0x%lx nparams=%lu info0=0x%llx addr=0x%p rip_off=0x%llx rdi=0x%llx rdi_off=0x%llx rax=0x%llx rcx=0x%llx rdx=0x%llx r8=0x%llx r9=0x%llx rsp_off=0x%llx bytes=%02x %02x %02x %02x %02x %02x %02x %02x-protx rip=%lx rdi=%lx rsp=%lx\n",
            (unsigned long)ep->ExceptionRecord->ExceptionCode,
            (unsigned long)ep->ExceptionRecord->NumberParameters,
            (unsigned long long)ep->ExceptionRecord->ExceptionInformation[0],
            (void*)ep->ExceptionRecord->ExceptionAddress,
            (unsigned long long)((char*)ep->ContextRecord->Rip - (char*)self),
            (unsigned long long)ep->ContextRecord->Rdi,
            (unsigned long long)((char*)ep->ContextRecord->Rdi - (char*)self),
            (unsigned long long)ep->ContextRecord->Rax,
            (unsigned long long)ep->ContextRecord->Rcx,
            (unsigned long long)ep->ContextRecord->Rdx,
            (unsigned long long)ep->ContextRecord->R8,
            (unsigned long long)ep->ContextRecord->R9,
            p[0], p[1], p[2], p[3], p[4], p[5], p[6], p[7],
            (unsigned long)mbiRip.Protect, (unsigned long)mbiRdi.Protect, (unsigned long)mbiRsp.Protect);
    fflush(stderr);
  } else {
    memset(&mbiRip, 0, sizeof mbiRip);
    memset(&mbiRdi, 0, sizeof mbiRdi);
    memset(&mbiRsp, 0, sizeof mbiRsp);
  }

  // Resumo legível: o dump cru de registradores abaixo é útil para quem
  // depura o runtime, mas o programador HP-HL precisa saber o que aconteceu
  // e onde. Usa a linha corrente publicada pelo codegen.
  // Fase 1.1 (null-check implícito): sem branch no fast-path — o trap do OS
  // vira NullDereference preciso aqui no handler (estilo HotSpot/V8).
  unsigned long ecode_early = (unsigned long)ep->ExceptionRecord->ExceptionCode;
  unsigned long long fault_early = 0;
  const char* access_early = "-";
  if (ep->ExceptionRecord->NumberParameters >= 1) {
    unsigned long long i0 = (unsigned long long)ep->ExceptionRecord->ExceptionInformation[0];
    if (i0 == 0) access_early = "leitura";
    else if (i0 == 1) access_early = "escrita";
    else if (i0 == 8) access_early = "execucao";
  }
  if (ep->ExceptionRecord->NumberParameters >= 2)
    fault_early = (unsigned long long)ep->ExceptionRecord->ExceptionInformation[1];
  /* Fase 1.4: sob STACK_OVERFLOW a stack está esgotada — qualquer fprintf
   * verboso no stderr pode sofrer nested fault antes do crash.log existir.
   * Nesse caso pula o resumo (o log tem tudo) e vai direto ao arquivo. */
  int noStack = (ecode_early == 0xC00000FD);
  if (!noStack) {
    const char* where = hphl_err_where();
    const char* kind = "erro fatal";
    switch (ecode_early) {
      case 0xC0000005:
        if (fault_early < 0x10000ULL)
          kind = "NullDereference (ponteiro nulo)";
        else
          kind = "acesso invalido de memoria (ACCESS VIOLATION)";
        break;
      case 0xC00000FD: kind = "estouro de pilha (STACK OVERFLOW)"; break;
      case 0xC000001D: kind = "instrucao ilegal (falha de float/overflow)"; break;
      case 0xC0000135: kind = "STATUS_DLL_NOT_FOUND"; break;
      case 0xC0000139: kind = "ponto de entrada nao encontrado"; break;
      case 0xC0000374: kind = "heap corrompido (STATUS_HEAP_CORRUPTION)"; break;
      case 0x80000003: kind = "breakpoint/ud2 executado (codigo invalido)"; break;
      case 0x80000004: kind = "excesso de ponto flutuante"; break;
      case 0xC0000006: kind = "STATUS_IN_PAGE_ERROR"; break;
      default: break;
    }
    if (ecode_early == 0xC0000005 && fault_early < 0x10000ULL) {
      fprintf(stderr,
              "hphl: NullDereference%s: tentativa de %s no endereco 0x%llx\n"
              "     Cheque FFI retornando null, lista/mapa vazio ou campo nao inicializado.\n"
              "     Detalhes em crash.log (rode tools/symbolize.ps1).\n",
              where, access_early, fault_early);
    } else {
      fprintf(stderr,
              "hphl: %s%s\n"
              "     Se for 'acesso invalido de memoria', a causa quase sempre e um\n"
              "     ponteiro nulo ou indice fora do intervalo checado em codigo nativo\n"
              "     (FFI/codegen). Use -O0 ou --null-checks para ver a linha exata.\n",
              kind, where);
    }
    fflush(stderr);
  }

  // M34 + Fase 0 (crash.log v2): diagnóstico persistente com classificação acionável.
  FILE* flog = fopen("crash.log", "w");
  if (!flog) flog = fopen("hphl_crash.log", "w");
  if (flog) {
    /* Fase 1.4: unbuffered — se o dump da stack sofrer nested fault
     * (stack já esgotada), o cabeçalho classificável sobrevive mesmo
     * sem fclose. */
    setvbuf(flog, NULL, _IONBF, 0);
    unsigned long ecode = ecode_early;
    unsigned long long fault = fault_early, ripOff = (unsigned long long)((char*)ep->ContextRecord->Rip - (char*)self);
    const char* access = "-";
    if (!strcmp(access_early, "leitura")) access = "read";
    else if (!strcmp(access_early, "escrita")) access = "write";
    else if (!strcmp(access_early, "execucao")) access = "dep-exec";
    MEMORY_BASIC_INFORMATION mbiFault;
    int faultCommitted = 0;
    const char *faultState = "?", *faultType = "-", *faultProt = "?";
    if (ecode == 0xC0000005 && fault) {
      if (VirtualQuery((LPCVOID)fault, &mbiFault, sizeof(mbiFault))) {
        faultCommitted = (mbiFault.State == MEM_COMMIT);
        faultState = hphl_mem_state_str(mbiFault.State);
        faultType = hphl_mem_type_str(mbiFault.Type);
        faultProt = hphl_page_prot_str(mbiFault.Protect);
      }
    }
    int stackCommitted = (mbiRsp.State == MEM_COMMIT);
    const char* cls = hphl_classify_crash(ecode, fault,
        (unsigned long long)ep->ContextRecord->Rsp, faultCommitted, stackCommitted);
    char modPath[260]; modPath[0] = '\0';
    if (self) GetModuleFileNameA(self, modPath, sizeof modPath - 1);
    fprintf(flog, "=== HP-HL CRASH REPORT v2 ===\n");
    if (noStack)
      fprintf(flog, "SourceLocation:   (stack esgotada — usar RIP Offset + symbolize.ps1)\n");
    else
      fprintf(flog, "SourceLocation:   %s\n",
              (hphl_err_where()[0] ? hphl_err_where() + 2 : "(desconhecida)"));
    fprintf(flog, "Classification:   %s\n", cls);
    fprintf(flog, "ExceptionCode:    0x%08lx\n", ecode);
    fprintf(flog, "ExceptionAddress: 0x%p\n", (void*)ep->ExceptionRecord->ExceptionAddress);
    fprintf(flog, "FaultAddress:     0x%llx\n", fault);
    fprintf(flog, "AccessType:       %s\n", access);
    fprintf(flog, "FaultPage:        %s/%s/%s\n", faultState, faultProt, faultType);
    fprintf(flog, "Module:           %s\n", modPath[0] ? modPath : "(?)");
    fprintf(flog, "RuntimeTag:       hphl-rt-%s\n",
#ifdef HPHL_VERSION
            HPHL_VERSION
#else
            "1.4.0-dev"
#endif
            );
    {
      const char* e;
      e = getenv("HPHL_SAFE"); fprintf(flog, "Env HPHL_SAFE=%s\n", e ? e : "(unset)");
      e = getenv("HPHL_GC_PRESSURE"); fprintf(flog, "Env HPHL_GC_PRESSURE=%s\n", e ? e : "(unset)");
      e = getenv("HPHL_UNBUFFERED"); fprintf(flog, "Env HPHL_UNBUFFERED=%s\n", e ? e : "(unset)");
    }
    fprintf(flog, "RIP Offset:       0x%llx\n", ripOff);
    fprintf(flog, "RAX: 0x%016llx  RBX: 0x%016llx  RCX: 0x%016llx  RDX: 0x%016llx\n",
            (unsigned long long)ep->ContextRecord->Rax, (unsigned long long)ep->ContextRecord->Rbx,
            (unsigned long long)ep->ContextRecord->Rcx, (unsigned long long)ep->ContextRecord->Rdx);
    fprintf(flog, "RSI: 0x%016llx  RDI: 0x%016llx  RBP: 0x%016llx  RSP: 0x%016llx\n",
            (unsigned long long)ep->ContextRecord->Rsi, (unsigned long long)ep->ContextRecord->Rdi,
            (unsigned long long)ep->ContextRecord->Rbp, (unsigned long long)ep->ContextRecord->Rsp);
    fprintf(flog, "R8:  0x%016llx  R9:  0x%016llx  R10: 0x%016llx  R11: 0x%016llx\n",
            (unsigned long long)ep->ContextRecord->R8, (unsigned long long)ep->ContextRecord->R9,
            (unsigned long long)ep->ContextRecord->R10, (unsigned long long)ep->ContextRecord->R11);
    fprintf(flog, "R12: 0x%016llx  R13: 0x%016llx  R14: 0x%016llx  R15: 0x%016llx\n",
            (unsigned long long)ep->ContextRecord->R12, (unsigned long long)ep->ContextRecord->R13,
            (unsigned long long)ep->ContextRecord->R14, (unsigned long long)ep->ContextRecord->R15);
    fprintf(flog, "RIP Bytes: %02x %02x %02x %02x %02x %02x %02x %02x\n\n",
            p[0], p[1], p[2], p[3], p[4], p[5], p[6], p[7]);
    fprintf(flog, "--- Call Stack Quadwords (RSP top 32) ---\n");
    unsigned long long* sp = (unsigned long long*)ep->ContextRecord->Rsp;
    for (int i = 0; i < 32; i++) {
      MEMORY_BASIC_INFORMATION mbi;
      if (VirtualQuery(&sp[i], &mbi, sizeof(mbi)) && mbi.State == MEM_COMMIT) {
        fprintf(flog, "[RSP+%03x] 0x%016llx\n", i * 8, sp[i]);
      }
    }
    /* Dica acionável por classe (espelha docs/CRASH_CONTAINMENT.md Fase 0). */
    if (!strcmp(cls, "NULL_DEREF"))
      fprintf(flog, "Hint: fault < 64KB = deref de nulo. Rode com HPHL_SAFE=1 ou -O0 para linha exata; cheque FFI retornando null.\n");
    else if (!strcmp(cls, "STACK_OVERFLOW"))
      fprintf(flog, "Hint: 0xC00000FD = stack esgotada. Procure recursao sem base ou alloca em loop; isole frame em funcao Step()/DrawFrame(). Rode: powershell -File tools/symbolize.ps1 crash.log\n");
    else if (!strcmp(cls, "HEAP_OOB_UNCOMMITTED"))
      fprintf(flog, "Hint: fault em gap nao-comprometido (GC scan ou OOB). Suspeitos: hasGCHdr sem VirtualQuery, thread-cache com hdr[1] do bin, indice negativo (RDI pequeno/negativo). Rode: powershell -File tools/symbolize.ps1 crash.log\n");
    else if (!strcmp(cls, "STACK_GUARD_OR_OOB"))
      fprintf(flog, "Hint: fault perto da stack. Pode ser overflow de guard page ou OOB com indice proximo ao RSP. Verifique alloca > 4KB sem probe e arrays na stack.\n");
    else
      fprintf(flog, "Hint: rode powershell -File tools/symbolize.ps1 crash.log para interpretar este log.\n");
    fflush(flog);
    fclose(flog);
  }
  return EXCEPTION_CONTINUE_SEARCH;
}
#else
static void hphl_posix_crash_handler(int sig, siginfo_t* info, void* ucontext) {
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
  fprintf(stderr, "[CRASH] signal=%d addr=%p rip=0x%llx rsp=0x%llx rbp=0x%llx\n",
          sig, addr, rip, rsp, rbp);
  fflush(stderr);
  signal(sig, SIG_DFL);
  raise(sig);
}
#endif

/* Fase 1.4: garante stack para o handler rodar mesmo com a stack do programa
 * esgotada (sem isso, 0xC00000FD morre silencioso sem crash.log — confirmado
 * em teste sintético). Custo zero em execução normal: só reserva garantia. */
void hphl_reserve_handler_stack(void) {
#ifdef _WIN32
  ULONG sz = 64 * 1024;
  SetThreadStackGuarantee(&sz);
#else
  (void)0;
#endif
}

/* Fase 1.4: o unhandled filter NUNCA é alcançado sob STACK_OVERFLOW no binário
 * HP-HL (provado via probe: VEH roda, filter não — o dispatch morre na travessia
 * SEH com a stack esgotada). Solução: o VEH (primeiro da cadeia) grava direto o
 * crash.log mínimo de SO. Só trata 0xC00000FD; o resto segue para o filter. */
#ifdef _WIN32
static LONG WINAPI hphl_veh_solog(EXCEPTION_POINTERS* ep) {
  if ((unsigned long)ep->ExceptionRecord->ExceptionCode != 0xC00000FD)
    return EXCEPTION_CONTINUE_SEARCH;
  HMODULE self = NULL;
  GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                     (LPCSTR)ep->ExceptionRecord->ExceptionAddress, &self);
  FILE* flog = fopen("crash.log", "w");
  if (!flog) flog = fopen("hphl_crash.log", "w");
  if (flog) {
    setvbuf(flog, NULL, _IONBF, 0);
    char modPath[260]; modPath[0] = '\0';
    if (self) GetModuleFileNameA(self, modPath, sizeof modPath - 1);
    fprintf(flog, "=== HP-HL CRASH REPORT v2 ===\n");
    fprintf(flog, "SourceLocation:   (stack esgotada — usar RIP Offset + symbolize.ps1)\n");
    fprintf(flog, "Classification:   STACK_OVERFLOW\n");
    fprintf(flog, "ExceptionCode:    0xC00000FD\n");
    fprintf(flog, "ExceptionAddress: 0x%p\n", (void*)ep->ExceptionRecord->ExceptionAddress);
    fprintf(flog, "FaultAddress:     0x0\n");
    fprintf(flog, "AccessType:       overflow\n");
    fprintf(flog, "FaultPage:        GUARD/-/- \n");
    fprintf(flog, "Module:           %s\n", modPath[0] ? modPath : "(?)");
    fprintf(flog, "RuntimeTag:       hphl-rt-"
#ifdef HPHL_VERSION
            HPHL_VERSION
#else
            "1.4.0-dev"
#endif
            "\n");
    fprintf(flog, "RIP Offset:       0x%llx\n",
            (unsigned long long)((char*)ep->ContextRecord->Rip - (char*)self));
    fprintf(flog, "RSP at fault:     0x%llx\n", (unsigned long long)ep->ContextRecord->Rsp);
    fprintf(flog, "RIP Bytes: %02x %02x %02x %02x %02x %02x %02x %02x\n",
            ((unsigned char*)ep->ContextRecord->Rip)[0],
            ((unsigned char*)ep->ContextRecord->Rip)[1],
            ((unsigned char*)ep->ContextRecord->Rip)[2],
            ((unsigned char*)ep->ContextRecord->Rip)[3],
            ((unsigned char*)ep->ContextRecord->Rip)[4],
            ((unsigned char*)ep->ContextRecord->Rip)[5],
            ((unsigned char*)ep->ContextRecord->Rip)[6],
            ((unsigned char*)ep->ContextRecord->Rip)[7]);
    fprintf(flog, "Hint: 0xC00000FD = stack esgotada. Procure recursao sem base ou alloca em loop; isole frame em funcao Step()/DrawFrame(). Rode: powershell -File tools/symbolize.ps1 crash.log\n");
    fclose(flog);
  }
  return EXCEPTION_CONTINUE_SEARCH;
}
#endif

void hphl_install_crash_handler(void) {
#ifdef _WIN32
  hphl_reserve_handler_stack();
  AddVectoredExceptionHandler(1, hphl_veh_solog);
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
    char m[256];
    snprintf(m, sizeof m, "Indice %lld fora dos limites do array (tamanho %lld)%s",
             index, size, hphl_err_where());
    fprintf(stderr, "hphl: %s\n", m);
    hphl_dbg_exc_report(1, m);
    exit(1);
  }
}

/* overflow policies (Milestone 2): 'checked' — resultado fora da faixa da
   largura do tipo (em bits) Ã© erro de runtime */
void hphl_overflow_check(long long v, long long min, long long max) {
  if (v < min || v > max) {
    char m[256];
    snprintf(m, sizeof m,
             "overflow em operaÃ§Ã£o inteira (valor %lld fora de [%lld, %lld])",
             v, min, max);
    fprintf(stderr, "hphl: %s\n", m);
    hphl_dbg_exc_report(3, m);
    exit(1);
  }
}

/* float overflow checked: verifica se resultado Ã© inf ou NaN */
void hphl_float_overflow_check(double* v) {
  if (isinf(*v) || isnan(*v)) {
    char m[256];
    snprintf(m, sizeof m, "overflow em operaÃ§Ã£o float (valor %s)",
             isinf(*v) ? (copysign(1.0, *v) > 0 ? "+inf" : "-inf") : "NaN");
    fprintf(stderr, "hphl: %s\n", m);
    hphl_dbg_exc_report(4, m);
    exit(1);
  }
}

/* divisÃ£o por zero sob polÃ­tica 'checked' */
void hphl_divide_by_zero(void) {
  // "panic:" para ficar idêntico ao caminho LLVM (hphl_panic), de modo que o
  // programador veja a mesma linha nos dois backends.
  fprintf(stderr, "hphl: panic: DivisaoPorZero: divisor e zero%s\n", hphl_err_where());
  hphl_dbg_exc_report(5, "DivisaoPorZero: divisor e zero");
  exit(1);
}

/* match terminou sem nenhum braÃ§o (inalcanÃ§Ã¡vel se exaustivo; acontece se
   todas as guardas 'when' de um sujeito sem '_' falharem) */
void hphl_match_fail(void) {
  fprintf(stderr, "hphl: match nÃ£o correspondeu a nenhum braÃ§o\n");
  hphl_dbg_exc_report(6, "match nÃ£o correspondeu a nenhum braÃ§o");
  exit(1);
}

/* ==== Localizacao de erro ====
 * O modulo gerado mantem um global de linha corrente e registra o ponteiro
 * uma vez (hphl_err_register). Cada statement faz so um store de i32 nesse
 * global -- sem call no caminho quente -- e o runtime anexa "arquivo:linha"
 * as mensagens de bounds check, null check e panic. E o que transforma
 * "Indice 5 fora dos limites" em "... (src\\main.hphl:42)". */
static const char* g_err_file_ptr;
static int* g_err_line_ptr;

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
  exit(1);
}

/* assert(cond) — invariante de desenvolvimento; falha fatal.
 * Fase 2: anexa arquivo:linha publicados pelo codegen. */
void hphl_assert(long long cond, const char* msg) {
  if (!cond) {
    char m[512];
    snprintf(m, sizeof m, "assert falhou: %s%s", msg ? msg : "(sem mensagem)", hphl_err_where());
    fprintf(stderr, "hphl: %s\n", m);
    hphl_dbg_exc_report(8, m);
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
    fprintf(stderr, "hphl: throw sem 'catch' ativo\n");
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

