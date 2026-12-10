/* =========================================================================
 * v2 RT-V2-005 (BUG-V2-020): Strings de Alta Performance + Hardening
 * - Comprimento O(1) via header GC ABI 200 (HPHL_HDR_EXACT_STR_BIT), 100%
 *   compativel com const char* C FFI sem deslocamento de ponteiro.
 * - Interning/SSO zero-alloc em .rodata: "", "true"/"false", ASCII 0..127,
 *   pequenos inteiros -16..255.
 * - Conversao rapida int/uint com tabela de 2 digitos (sem snprintf).
 * - hphl_str_concat_n: multi-concat em 1 unica alocacao.
 * - Hardening completo: null-checks em todas as funcoes, hphl_str_free
 *   nunca chama free() em literais .rodata, format suporta %s/%d/%lld/%f/%g.
 * ========================================================================= */
#define HPHL_SSO_MAX_LEN 23

static const char hphl_empty_str[1] = "";
static const char hphl_bool_true[]  = "true";
static const char hphl_bool_false[] = "false";

static const char hphl_ascii_strs[128][2] = {
    {0,0},{1,0},{2,0},{3,0},{4,0},{5,0},{6,0},{7,0},
    {8,0},{9,0},{10,0},{11,0},{12,0},{13,0},{14,0},{15,0},
    {16,0},{17,0},{18,0},{19,0},{20,0},{21,0},{22,0},{23,0},
    {24,0},{25,0},{26,0},{27,0},{28,0},{29,0},{30,0},{31,0},
    {32,0},{33,0},{34,0},{35,0},{36,0},{37,0},{38,0},{39,0},
    {40,0},{41,0},{42,0},{43,0},{44,0},{45,0},{46,0},{47,0},
    {48,0},{49,0},{50,0},{51,0},{52,0},{53,0},{54,0},{55,0},
    {56,0},{57,0},{58,0},{59,0},{60,0},{61,0},{62,0},{63,0},
    {64,0},{65,0},{66,0},{67,0},{68,0},{69,0},{70,0},{71,0},
    {72,0},{73,0},{74,0},{75,0},{76,0},{77,0},{78,0},{79,0},
    {80,0},{81,0},{82,0},{83,0},{84,0},{85,0},{86,0},{87,0},
    {88,0},{89,0},{90,0},{91,0},{92,0},{93,0},{94,0},{95,0},
    {96,0},{97,0},{98,0},{99,0},{100,0},{101,0},{102,0},{103,0},
    {104,0},{105,0},{106,0},{107,0},{108,0},{109,0},{110,0},{111,0},
    {112,0},{113,0},{114,0},{115,0},{116,0},{117,0},{118,0},{119,0},
    {120,0},{121,0},{122,0},{123,0},{124,0},{125,0},{126,0},{127,0}
};

static const char* const hphl_small_int_strs[272] = {
    "-16","-15","-14","-13","-12","-11","-10","-9","-8","-7","-6","-5","-4","-3","-2","-1",
    "0","1","2","3","4","5","6","7","8","9","10","11","12","13","14","15",
    "16","17","18","19","20","21","22","23","24","25","26","27","28","29","30","31",
    "32","33","34","35","36","37","38","39","40","41","42","43","44","45","46","47",
    "48","49","50","51","52","53","54","55","56","57","58","59","60","61","62","63",
    "64","65","66","67","68","69","70","71","72","73","74","75","76","77","78","79",
    "80","81","82","83","84","85","86","87","88","89","90","91","92","93","94","95",
    "96","97","98","99","100","101","102","103","104","105","106","107","108","109","110","111",
    "112","113","114","115","116","117","118","119","120","121","122","123","124","125","126","127",
    "128","129","130","131","132","133","134","135","136","137","138","139","140","141","142","143",
    "144","145","146","147","148","149","150","151","152","153","154","155","156","157","158","159",
    "160","161","162","163","164","165","166","167","168","169","170","171","172","173","174","175",
    "176","177","178","179","180","181","182","183","184","185","186","187","188","189","190","191",
    "192","193","194","195","196","197","198","199","200","201","202","203","204","205","206","207",
    "208","209","210","211","212","213","214","215","216","217","218","219","220","221","222","223",
    "224","225","226","227","228","229","230","231","232","233","234","235","236","237","238","239",
    "240","241","242","243","244","245","246","247","248","249","250","251","252","253","254","255"
};

static const char hphl_digits_200[200] =
    "0001020304050607080910111213141516171819"
    "2021222324252627282930313233343536373839"
    "4041424344454647484950515253545556575859"
    "6061626364656667686970717273747576777879"
    "8081828384858687888990919293949596979899";

static inline size_t hphl_str_len_fast(const char* s) {
    if (!s || !s[0]) return 0;
    int64_t exact = hphl_str_exact_len(s);
    if (exact >= 0) return (size_t)exact;
    return strlen(s);
}

int hphl_is_sso(const char* s) {
    if (!s) return 0;
    if (s == hphl_empty_str || s == hphl_bool_true || s == hphl_bool_false) return 1;
    if (s >= &hphl_ascii_strs[0][0] && s < &hphl_ascii_strs[0][0] + sizeof(hphl_ascii_strs)) return 1;
    for (int i = 0; i < 272; i++) {
        if (s == hphl_small_int_strs[i]) return 1;
    }
    int64_t exact = hphl_str_exact_len(s);
    return (exact >= 0 && exact <= HPHL_SSO_MAX_LEN) ? 1 : 0;
}

static inline char* hphl_str_from_1byte(unsigned char c) {
    if (c < 128) return (char*)hphl_ascii_strs[c];
    char* r = (char*)hphl_str_alloc_exact(1);
    if (!r) return (char*)hphl_empty_str;
    r[0] = (char)c;
    r[1] = '\0';
    return r;
}

static size_t hphl_u64_to_buf(unsigned long long u, char* end_ptr) {
    char* p = end_ptr;
    while (u >= 100) {
        unsigned idx = (unsigned)((u % 100) * 2);
        u /= 100;
        p -= 2;
        p[0] = hphl_digits_200[idx];
        p[1] = hphl_digits_200[idx + 1];
    }
    if (u >= 10) {
        unsigned idx = (unsigned)(u * 2);
        p -= 2;
        p[0] = hphl_digits_200[idx];
        p[1] = hphl_digits_200[idx + 1];
    } else {
        *--p = (char)('0' + (unsigned)u);
    }
    return (size_t)(end_ptr - p);
}

void* hphl_split(const char* s, const char* sep) {
    void* list = hphl_list_new();
    if (!s) return list;
    if (!sep) sep = "";
    size_t ls = hphl_str_len_fast(sep);
    if (ls == 0) {
        for (const char* p = s; *p; p++) {
            char* piece = hphl_str_from_1byte((unsigned char)*p);
            hphl_list_add_i(list, (int64_t)(intptr_t)piece);
        }
        return list;
    }
    const char* start = s;
    const char* p;
    while ((p = strstr(start, sep)) != 0) {
        size_t plen = (size_t)(p - start);
        char* piece;
        if (plen == 0) {
            piece = (char*)hphl_empty_str;
        } else if (plen == 1 && (unsigned char)start[0] < 128) {
            piece = (char*)hphl_ascii_strs[(unsigned char)start[0]];
        } else {
            piece = (char*)hphl_str_alloc_exact(plen);
            if (!piece) { hphl_panic("split: sem memoria"); return list; }
            memcpy(piece, start, plen);
            piece[plen] = 0;
        }
        hphl_list_add_i(list, (int64_t)(intptr_t)piece);
        start = p + ls;
    }
    size_t llen = strlen(start);
    char* last;
    if (llen == 0) {
        last = (char*)hphl_empty_str;
    } else if (llen == 1 && (unsigned char)start[0] < 128) {
        last = (char*)hphl_ascii_strs[(unsigned char)start[0]];
    } else {
        last = (char*)hphl_str_alloc_exact(llen);
        if (!last) { hphl_panic("split: sem memoria"); return list; }
        memcpy(last, start, llen + 1);
    }
    hphl_list_add_i(list, (int64_t)(intptr_t)last);
    return list;
}

int64_t hphl_parse_int(const char* s) {
    if (!s) return 0;
    while (*s == ' ' || *s == '\t') s++;
    int neg = 0;
    if (*s == '-') { neg = 1; s++; }
    else if (*s == '+') s++;
    if (*s < '0' || *s > '9') return 0;
    uint64_t v = 0;
    while (*s >= '0' && *s <= '9') v = v * 10u + (uint64_t)(*s++ - '0');
    return neg ? (int64_t)(0u - v) : (int64_t)v;
}

double hphl_parse_f64(const char* s) {
    if (!s) return 0.0;
    return strtod(s, 0);
}

int64_t hphl_is_numeric(const char* s) {
    if (!s) return 0;
    while (*s == ' ' || *s == '\t') s++;
    char* end;
    strtod(s, &end);
    while (*end == ' ' || *end == '\t') end++;
    return *end == 0 && end != s ? 1 : 0;
}

/* M12.2 + RT-V2-005: string queries em O(1) para strings gerenciadas */
int64_t hphl_str_len(const char* s) { return (int64_t)hphl_str_len_fast(s); }

/* Atribui por valor uma C string para um slot `string`. */
void hphl_str_assign(char** dst, const char* src) {
    if (!dst) return;
    if (!src || !src[0]) { *dst = (char*)hphl_empty_str; return; }
    size_t len = hphl_str_len_fast(src);
    char* out = (char*)hphl_str_alloc_exact(len);
    if (!out) return;
    memcpy(out, src, len);
    out[len] = 0;
    *dst = out;
}

char* hphl_str_sub(const char* s, int64_t start, int64_t n) {
    if (!s || !s[0]) return (char*)hphl_empty_str;
    size_t len = hphl_str_len_fast(s);
    if (start < 0) start = 0;
    if ((size_t)start >= len) return (char*)hphl_empty_str;
    if (n < 0 || (size_t)start + (size_t)n > len) n = (int64_t)(len - (size_t)start);
    if (n <= 0) return (char*)hphl_empty_str;
    if (n == 1) return hphl_str_from_1byte((unsigned char)s[start]);
    char* out = (char*)hphl_str_alloc_exact((size_t)n);
    if (!out) { hphl_panic("str: sem memoria"); return 0; }
    memcpy(out, s + start, (size_t)n);
    out[n] = 0;
    return out;
}

int64_t hphl_str_index_of(const char* s, const char* needle) {
    if (!s || !needle) return -1;
    const char* p = strstr(s, needle);
    return p ? (int64_t)(p - s) : -1;
}

/* M27: charAt(s, i) - returns single-char string at position i (or empty) */
char* hphl_str_char_at(const char* s, int64_t i) {
    if (!s || i < 0) return (char*)hphl_empty_str;
    size_t len = hphl_str_len_fast(s);
    if ((size_t)i >= len) return (char*)hphl_empty_str;
    return hphl_str_from_1byte((unsigned char)s[i]);
}

/* RT-V2-005: s[i] em O(1) para strings gerenciadas (elimina O(N^2) em loops!) */
int64_t hphl_str_char_index(const char* s, int64_t i) {
    if (!s || i < 0) return 0;
    int64_t exact = hphl_str_exact_len(s);
    if (exact >= 0) {
        return (i < exact) ? (int64_t)(unsigned char)s[i] : 0;
    }
    for (int64_t k = 0; k < i; k++) {
        if (s[k] == '\0') return 0;
    }
    return (int64_t)(unsigned char)s[i];
}

int64_t hphl_str_ord(const char* s) {
    return hphl_str_char_index(s, 0);
}
int64_t hphl_str_ord_at(const char* s, int64_t i) {
    return hphl_str_char_index(s, i);
}
char* hphl_str_chr(int64_t c) {
    return hphl_str_from_1byte((unsigned char)(c & 0xFF));
}

/* M27 + BUG-V2-020: lastIndexOf com null-check, O(1) len e busca reversa */
int64_t hphl_str_last_index_of(const char* s, const char* needle) {
    if (!s || !needle) return -1;
    size_t ls = hphl_str_len_fast(s), ln = hphl_str_len_fast(needle);
    if (ln == 0 || ln > ls) return -1;
    for (size_t i = ls - ln + 1; i > 0; i--) {
        size_t pos = i - 1;
        if (s[pos] == needle[0] && memcmp(s + pos, needle, ln) == 0) {
            return (int64_t)pos;
        }
    }
    return -1;
}

int64_t hphl_str_contains(const char* s, const char* needle) {
    if (!s || !needle) return 0;
    return strstr(s, needle) ? 1 : 0;
}
int64_t hphl_str_starts(const char* s, const char* pre) {
    if (!s || !pre) return 0;
    size_t lp = hphl_str_len_fast(pre);
    if (lp == 0) return 1;
    return strncmp(s, pre, lp) == 0 ? 1 : 0;
}
int64_t hphl_str_ends(const char* s, const char* suf) {
    if (!s || !suf) return 0;
    size_t ls = hphl_str_len_fast(s), lf = hphl_str_len_fast(suf);
    if (lf > ls) return 0;
    if (lf == 0) return 1;
    return memcmp(s + ls - lf, suf, lf) == 0 ? 1 : 0;
}
char* hphl_str_up(const char* s) {
    if (!s || !s[0]) return (char*)hphl_empty_str;
    size_t n = hphl_str_len_fast(s);
    char* out = (char*)hphl_str_alloc_exact(n);
    if (!out) { hphl_panic("str: sem memoria"); return 0; }
    for (size_t i = 0; i < n; i++) out[i] = (char)toupper((unsigned char)s[i]);
    out[n] = 0;
    return out;
}
char* hphl_str_down(const char* s) {
    if (!s || !s[0]) return (char*)hphl_empty_str;
    size_t n = hphl_str_len_fast(s);
    char* out = (char*)hphl_str_alloc_exact(n);
    if (!out) { hphl_panic("str: sem memoria"); return 0; }
    for (size_t i = 0; i < n; i++) out[i] = (char)tolower((unsigned char)s[i]);
    out[n] = 0;
    return out;
}
char* hphl_str_trim(const char* s) {
    if (!s) return (char*)hphl_empty_str;
    size_t orig = hphl_str_len_fast(s);
    size_t lo = 0;
    while (lo < orig && (s[lo] == ' ' || s[lo] == '\t' || s[lo] == '\r' || s[lo] == '\n')) lo++;
    size_t hi = orig;
    while (hi > lo && (s[hi - 1] == ' ' || s[hi - 1] == '\t' || s[hi - 1] == '\r' || s[hi - 1] == '\n')) hi--;
    size_t len = hi - lo;
    if (len == 0) return (char*)hphl_empty_str;
    if (len == 1) return hphl_str_from_1byte((unsigned char)s[lo]);
    char* out = (char*)hphl_str_alloc_exact(len);
    if (!out) { hphl_panic("str: sem memoria"); return 0; }
    memcpy(out, s + lo, len);
    out[len] = 0;
    return out;
}

int64_t hphl_min_i64(int64_t a, int64_t b) { return a < b ? a : b; }
int64_t hphl_max_i64(int64_t a, int64_t b) { return a > b ? a : b; }
double hphl_pi(void) { return 3.14159265358979323846; }
double hphl_e(void) { return 2.71828182845904523536; }
double hphl_floor(double v) { return floor(v); }
double hphl_ceil(double v) { return ceil(v); }
double hphl_round(double v) { return round(v); }
double hphl_fmod(double a, double b) { return fmod(a, b); }
double hphl_sqrt(double v) { return sqrt(v); }

/* RT-V2-005: conversão rápida escalar -> string (0 alloc p/ -16..255, bool, ASCII) */
char* hphl_str_from_int(long long v) {
    if (v >= -16 && v <= 255) {
        return (char*)hphl_small_int_strs[v + 16];
    }
    char buf[32];
    char* end = buf + sizeof(buf);
    unsigned long long u = (v < 0) ? (0ULL - (unsigned long long)v) : (unsigned long long)v;
    size_t len = hphl_u64_to_buf(u, end);
    char* start = end - len;
    if (v < 0) {
        *--start = '-';
        len++;
    }
    char* s = (char*)hphl_str_alloc_exact(len);
    if (!s) return NULL;
    memcpy(s, start, len);
    s[len] = '\0';
    return s;
}

char* hphl_str_from_uint(unsigned long long v) {
    if (v <= 255ULL) {
        return (char*)hphl_small_int_strs[v + 16];
    }
    char buf[32];
    char* end = buf + sizeof(buf);
    size_t len = hphl_u64_to_buf(v, end);
    char* start = end - len;
    char* s = (char*)hphl_str_alloc_exact(len);
    if (!s) return NULL;
    memcpy(s, start, len);
    s[len] = '\0';
    return s;
}

char* hphl_str_from_float(double v) {
    char buf[48];
    int len = snprintf(buf, sizeof(buf), "%g", v);
    if (len < 0) len = 0;
    if (len == 0) return (char*)hphl_empty_str;
    if (len == 1) return hphl_str_from_1byte((unsigned char)buf[0]);
    char* s = (char*)hphl_str_alloc_exact((size_t)len);
    if (!s) return NULL;
    memcpy(s, buf, (size_t)len + 1);
    return s;
}

char* hphl_str_from_bool(int b) {
    return (char*)(b ? hphl_bool_true : hphl_bool_false);
}

char* hphl_str_from_char(int c) {
    return hphl_str_from_1byte((unsigned char)(c & 0xFF));
}

extern int hphl_is_scratch_ptr(void* p);

/* BUG-V2-020: NUNCA chamar free() em ponteiro não-GC (literais .rodata / internados) */
void hphl_str_free(char* s) {
    if (!s) return;
    if (hphl_is_scratch_ptr(s)) return;
    if (hphl_gc_is_managed(s)) hphl_gc_free_managed(s);
}

/* concatenação binária com O(1) len e zero-alloc para lados vazios */
char* hphl_str_concat(const char* a, const char* b) {
    if (!a) a = "";
    if (!b) b = "";
    size_t na = hphl_str_len_fast(a), nb = hphl_str_len_fast(b);
    size_t total = na + nb;
    if (total == 0) return (char*)hphl_empty_str;
    if (na == 0) return (char*)b;
    if (nb == 0) return (char*)a;
    char* out = (char*)hphl_str_alloc_exact(total);
    if (!out) {
        fprintf(stderr, "hphl: out of memory em concatenação de strings\n");
        exit(1);
    }
    memcpy(out, a, na);
    memcpy(out + na, b, nb);
    out[total] = 0;
    return out;
}

/* RT-V2-005: concatenação multi-argumento em 1 única alocação */
char* hphl_str_concat_n(int64_t n, const char** parts) {
    if (n <= 0 || !parts) return (char*)hphl_empty_str;
    size_t stack_lens[32];
    size_t total = 0;
    int64_t non_empty_cnt = 0;
    int64_t last_non_empty = -1;
    for (int64_t i = 0; i < n; i++) {
        const char* p = parts[i];
        size_t l = p ? hphl_str_len_fast(p) : 0;
        if (i < 32) stack_lens[i] = l;
        if (l > 0) {
            total += l;
            non_empty_cnt++;
            last_non_empty = i;
        }
    }
    if (total == 0) return (char*)hphl_empty_str;
    if (non_empty_cnt == 1) return (char*)parts[last_non_empty];
    char* out = (char*)hphl_str_alloc_exact(total);
    if (!out) {
        fprintf(stderr, "hphl: out of memory em concatenação multi-string\n");
        exit(1);
    }
    char* dst = out;
    for (int64_t i = 0; i < n; i++) {
        const char* p = parts[i];
        if (!p) continue;
        size_t l = (i < 32) ? stack_lens[i] : hphl_str_len_fast(p);
        if (l > 0) {
            memcpy(dst, p, l);
            dst += l;
        }
    }
    *dst = '\0';
    return out;
}

char* hphl_str_pad_left(const char* s, int64_t n, const char* fill) {
    if (!s) s = "";
    if (!fill || !*fill) fill = " ";
    size_t slen = hphl_str_len_fast(s);
    if (n <= 0 && slen == 0) return (char*)hphl_empty_str;
    if ((int64_t)slen >= n) {
        char* out = (char*)hphl_str_alloc_exact(slen);
        memcpy(out, s, slen + 1);
        return out;
    }
    size_t pad = (size_t)(n - (int64_t)slen);
    char f = fill[0];
    char* out = (char*)hphl_str_alloc_exact((size_t)n);
    if (!out) { hphl_panic("str: sem memoria"); return 0; }
    memset(out, f, pad);
    memcpy(out + pad, s, slen + 1);
    return out;
}

char* hphl_str_pad_right(const char* s, int64_t n, const char* fill) {
    if (!s) s = "";
    if (!fill || !*fill) fill = " ";
    size_t slen = hphl_str_len_fast(s);
    if (n <= 0 && slen == 0) return (char*)hphl_empty_str;
    if ((int64_t)slen >= n) {
        char* out = (char*)hphl_str_alloc_exact(slen);
        memcpy(out, s, slen + 1);
        return out;
    }
    size_t pad = (size_t)(n - (int64_t)slen);
    char f = fill[0];
    char* out = (char*)hphl_str_alloc_exact((size_t)n);
    if (!out) { hphl_panic("str: sem memoria"); return 0; }
    memcpy(out, s, slen);
    memset(out + slen, f, pad);
    out[n] = 0;
    return out;
}

/* M_RV1 G1 + BUG-V2-020: format suporta %s, %d, %lld, %f, %g e %% */
static int hphl_is_fmt_spec(const char* p, size_t* spec_len) {
    if (p[0] != '%') return 0;
    if (p[1] == 's' || p[1] == 'd' || p[1] == 'i' || p[1] == 'u' ||
        p[1] == 'f' || p[1] == 'g' || p[1] == 'c') {
        *spec_len = 2;
        return 1;
    }
    if (p[1] == 'l' && p[2] == 'l' && (p[3] == 'd' || p[3] == 'u')) {
        *spec_len = 4;
        return 1;
    }
    if (p[1] == 'l' && (p[2] == 'd' || p[2] == 'u' || p[2] == 'f')) {
        *spec_len = 3;
        return 1;
    }
    return 0;
}

char* hphl_str_format(const char* fmt, const char* arg) {
    if (!fmt) fmt = "";
    if (!arg) arg = "";
    size_t alen = hphl_str_len_fast(arg);
    size_t out_len = 0;
    for (const char* q = fmt; *q; ) {
        size_t sl = 0;
        if (q[0] == '%' && q[1] == '%') {
            out_len++;
            q += 2;
        } else if (hphl_is_fmt_spec(q, &sl)) {
            out_len += alen;
            q += sl;
        } else {
            out_len++;
            q++;
        }
    }
    if (out_len == 0) return (char*)hphl_empty_str;
    char* out = (char*)hphl_str_alloc_exact(out_len);
    if (!out) { hphl_panic("str: sem memoria"); return 0; }
    char* o = out;
    for (const char* p = fmt; *p; ) {
        size_t sl = 0;
        if (p[0] == '%' && p[1] == '%') {
            *o++ = '%';
            p += 2;
        } else if (hphl_is_fmt_spec(p, &sl)) {
            if (alen > 0) { memcpy(o, arg, alen); o += alen; }
            p += sl;
        } else {
            *o++ = *p++;
        }
    }
    *o = 0;
    return out;
}

char* hphl_str_format_int(const char* fmt, int64_t v) {
    char* tmp = hphl_str_from_int((long long)v);
    return hphl_str_format(fmt, tmp);
}

char* hphl_str_format_float(const char* fmt, double v) {
    char tmp[64];
    snprintf(tmp, sizeof(tmp), "%g", v);
    return hphl_str_format(fmt, tmp);
}
