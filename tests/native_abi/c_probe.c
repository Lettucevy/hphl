#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>

#ifdef _WIN32
  #define EXPORT __declspec(dllexport)
#else
  #define EXPORT __attribute__((visibility("default")))
#endif

// 1. Struct <= 8B (passagem em registrador)
typedef struct {
    int32_t x;
    int32_t y;
} Point2D;

// 2. Struct > 8B (passagem por referência de cópia / ponteiro sret)
typedef struct {
    int32_t a;
    int32_t b;
    int64_t c;
    double d;
} BigRecord;

// 3. Bitfields C
typedef struct {
    uint8_t flag_a : 1;
    uint8_t flag_b : 3;
    uint8_t flag_c : 4;
} ByteFlags;

typedef struct {
    uint32_t version : 4;
    uint32_t kind    : 8;
    uint32_t length  : 20;
} HeaderBits;

// 4. Union C
typedef union {
    int32_t i;
    float f;
    uint8_t b[4];
} PodUnion;

// 5. Packed Struct
#pragma pack(push, 1)
typedef struct {
    uint8_t tag;
    uint32_t value;
} PackedHeader;
#pragma pack(pop)

// === Funções de Query de Layout (para comparar com sizeof/offsetof do HP-HL) ===

EXPORT size_t c_sizeof_point2d(void) { return sizeof(Point2D); }
EXPORT size_t c_sizeof_bigrecord(void) { return sizeof(BigRecord); }
EXPORT size_t c_sizeof_byteflags(void) { return sizeof(ByteFlags); }
EXPORT size_t c_sizeof_headerbits(void) { return sizeof(HeaderBits); }
EXPORT size_t c_sizeof_podunion(void) { return sizeof(PodUnion); }
EXPORT size_t c_sizeof_packedheader(void) { return sizeof(PackedHeader); }

EXPORT size_t c_offsetof_point2d_y(void) { return offsetof(Point2D, y); }
EXPORT size_t c_offsetof_bigrecord_c(void) { return offsetof(BigRecord, c); }
EXPORT size_t c_offsetof_bigrecord_d(void) { return offsetof(BigRecord, d); }
EXPORT size_t c_offsetof_packedheader_val(void) { return offsetof(PackedHeader, value); }

// === Funções com passagem de Struct por Valor ===

EXPORT Point2D c_add_points(Point2D p1, Point2D p2) {
    Point2D res;
    res.x = p1.x + p2.x;
    res.y = p1.y + p2.y;
    return res;
}

EXPORT int32_t c_sum_point(Point2D p) {
    return p.x + p.y;
}

EXPORT BigRecord c_process_bigrecord(BigRecord r, int32_t delta) {
    BigRecord out;
    out.a = r.a + delta;
    out.b = r.b + delta;
    out.c = r.c + delta;
    out.d = r.d + (double)delta;
    return out;
}

EXPORT double c_sum_bigrecord(BigRecord r) {
    return (double)(r.a + r.b + r.c) + r.d;
}

// === Funções com Bitfields ===

EXPORT uint8_t c_pack_byteflags(uint8_t a, uint8_t b, uint8_t c) {
    ByteFlags bf;
    bf.flag_a = a;
    bf.flag_b = b;
    bf.flag_c = c;
    return *(uint8_t*)&bf;
}

EXPORT int32_t c_verify_byteflags(ByteFlags bf) {
    return (int32_t)bf.flag_a * 100 + (int32_t)bf.flag_b * 10 + (int32_t)bf.flag_c;
}

EXPORT uint32_t c_verify_headerbits(HeaderBits hb) {
    return hb.version + hb.kind * 100 + hb.length;
}

// === Funções com Unions ===

EXPORT PodUnion c_make_union_int(int32_t val) {
    PodUnion u;
    u.i = val;
    return u;
}

EXPORT uint8_t c_get_union_byte(PodUnion u, int32_t idx) {
    if (idx < 0 || idx >= 4) return 0;
    return u.b[idx];
}

// === Funções Variádicas ===

EXPORT int32_t c_sum_varargs(int32_t count, ...) {
    va_list args;
    va_start(args, count);
    int32_t total = 0;
    for (int i = 0; i < count; i++) {
        total += va_arg(args, int32_t);
    }
    va_end(args);
    return total;
}

EXPORT double c_sum_varargs_mix(int32_t count, ...) {
    va_list args;
    va_start(args, count);
    double total = 0.0;
    for (int i = 0; i < count; i++) {
        total += va_arg(args, double);
    }
    va_end(args);
    return total;
}

// === Callbacks ===

typedef int32_t (*BinOpCb)(int32_t, int32_t);

EXPORT int32_t c_call_binary_op(BinOpCb cb, int32_t a, int32_t b) {
    if (!cb) return -1;
    return cb(a, b);
}
