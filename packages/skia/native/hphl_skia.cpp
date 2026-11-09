#include <windows.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cmath>

// Skia C Types
typedef struct {
    void* colorspace;
    int32_t width;
    int32_t height;
    int32_t colorType;
    int32_t alphaType;
} sk_imageinfo_t;

typedef struct {
    float x;
    float y;
} sk_point_t;

typedef struct {
    float left;
    float top;
    float right;
    float bottom;
} sk_rect_t;

// SkiaSharp Function Pointers (6 arguments for sk_surface_new_raster_direct)
typedef void* (*fn_sk_surface_new_raster_direct)(const sk_imageinfo_t*, void*, size_t, const void*, void*, void*);
typedef void* (*fn_sk_surface_get_canvas)(void*);
typedef void  (*fn_sk_surface_unref)(void*);
typedef void  (*fn_sk_canvas_clear)(void*, unsigned int);
typedef void  (*fn_sk_canvas_draw_circle)(void*, float, float, float, const void*);
typedef void  (*fn_sk_canvas_draw_rect)(void*, const sk_rect_t*, const void*);
typedef void  (*fn_sk_canvas_draw_round_rect)(void*, const sk_rect_t*, float, float, const void*);
typedef void  (*fn_sk_canvas_draw_line)(void*, float, float, float, float, const void*);
typedef void  (*fn_sk_canvas_draw_path)(void*, const void*, const void*);
typedef void  (*fn_sk_canvas_draw_simple_text)(void*, const void*, size_t, int, float, float, const void*, const void*);
typedef void  (*fn_sk_canvas_save)(void*);
typedef void  (*fn_sk_canvas_restore)(void*);
typedef void  (*fn_sk_canvas_translate)(void*, float, float);
typedef void  (*fn_sk_canvas_scale)(void*, float, float);
typedef void  (*fn_sk_canvas_rotate_degrees)(void*, float);

typedef void* (*fn_sk_paint_new)();
typedef void  (*fn_sk_paint_delete)(void*);
typedef void  (*fn_sk_paint_set_color)(void*, unsigned int);
typedef void  (*fn_sk_paint_set_antialias)(void*, bool);
typedef void  (*fn_sk_paint_set_style)(void*, int);
typedef void  (*fn_sk_paint_set_stroke_width)(void*, float);
typedef void  (*fn_sk_paint_set_shader)(void*, void*);

typedef void* (*fn_sk_shader_new_linear_gradient)(const sk_point_t points[2], const unsigned int colors[], const float colorPos[], int colorCount, int tileMode, const void* localMatrix);
typedef void* (*fn_sk_shader_new_radial_gradient)(const sk_point_t* center, float radius, const unsigned int colors[], const float colorPos[], int colorCount, int tileMode, const void* localMatrix);
typedef void  (*fn_sk_shader_unref)(void*);

typedef void* (*fn_sk_path_new)();
typedef void  (*fn_sk_path_delete)(void*);
typedef void  (*fn_sk_path_reset)(void*);
typedef void  (*fn_sk_path_move_to)(void*, float, float);
typedef void  (*fn_sk_path_line_to)(void*, float, float);
typedef void  (*fn_sk_path_quad_to)(void*, float, float, float, float);
typedef void  (*fn_sk_path_cubic_to)(void*, float, float, float, float, float, float);
typedef void  (*fn_sk_path_close)(void*);

typedef void* (*fn_sk_font_new)();
typedef void  (*fn_sk_font_delete)(void*);
typedef void  (*fn_sk_font_set_size)(void*, float);
typedef float (*fn_sk_font_measure_text)(const void*, const void*, size_t, int, sk_rect_t*, const void*);

typedef void* (*fn_sk_image_new_raster_copy)(const sk_imageinfo_t*, const void*, size_t);
typedef void  (*fn_sk_canvas_draw_image_rect)(void*, const void*, const sk_rect_t*, const sk_rect_t*, const void*);
typedef void  (*fn_sk_canvas_clip_rect_with_operation)(void*, const sk_rect_t*, int, bool);
typedef void  (*fn_sk_image_unref)(void*);
typedef void* (*fn_sk_image_encode)(const void*);
typedef const void* (*fn_sk_data_get_data)(const void*);
typedef size_t (*fn_sk_data_get_size)(const void*);
typedef void  (*fn_sk_data_unref)(void*);

// Decodificacao de imagens (PNG/WebP/JPEG/GIF/BMP/ICO) pelo codec nativo do
// Skia. Usada pelo decodificador de texturas da engine, que antes so lia o
// cabecalho dos containers WebP e preenchia o restante com um xadrez
// procedural (o "checker verde" de textura ausente).
typedef void* (*fn_sk_data_new_with_copy)(const void*, size_t);
typedef void* (*fn_sk_data_new_from_file)(const char*);
typedef void* (*fn_sk_image_new_from_encoded)(const void*, const void*);
typedef int32_t (*fn_sk_image_get_width)(const void*);
typedef int32_t (*fn_sk_image_get_height)(const void*);
typedef bool (*fn_sk_image_read_pixels)(const void*, sk_imageinfo_t*, void*, size_t, int, int, int);

// Global Function Pointers
static fn_sk_surface_new_raster_direct g_sk_surface_new_raster_direct = NULL;
static fn_sk_surface_get_canvas        g_sk_surface_get_canvas = NULL;
static fn_sk_surface_unref             g_sk_surface_unref = NULL;
static fn_sk_canvas_clear              g_sk_canvas_clear = NULL;
static fn_sk_canvas_draw_circle        g_sk_canvas_draw_circle = NULL;
static fn_sk_canvas_draw_rect          g_sk_canvas_draw_rect = NULL;
static fn_sk_canvas_draw_round_rect    g_sk_canvas_draw_round_rect = NULL;
static fn_sk_canvas_draw_line          g_sk_canvas_draw_line = NULL;
static fn_sk_canvas_draw_path          g_sk_canvas_draw_path = NULL;
static fn_sk_canvas_draw_simple_text   g_sk_canvas_draw_simple_text = NULL;
static fn_sk_canvas_save               g_sk_canvas_save = NULL;
static fn_sk_canvas_restore            g_sk_canvas_restore = NULL;
static fn_sk_canvas_translate          g_sk_canvas_translate = NULL;
static fn_sk_canvas_scale              g_sk_canvas_scale = NULL;
static fn_sk_canvas_rotate_degrees     g_sk_canvas_rotate_degrees = NULL;
static fn_sk_canvas_draw_image_rect    g_sk_canvas_draw_image_rect = NULL;
static fn_sk_canvas_clip_rect_with_operation g_sk_canvas_clip_rect_with_operation = NULL;

static fn_sk_paint_new                 g_sk_paint_new = NULL;
static fn_sk_paint_delete              g_sk_paint_delete = NULL;
static fn_sk_paint_set_color           g_sk_paint_set_color = NULL;
static fn_sk_paint_set_antialias       g_sk_paint_set_antialias = NULL;
static fn_sk_paint_set_style           g_sk_paint_set_style = NULL;
static fn_sk_paint_set_stroke_width    g_sk_paint_set_stroke_width = NULL;
static fn_sk_paint_set_shader          g_sk_paint_set_shader = NULL;

static fn_sk_shader_new_linear_gradient g_sk_shader_new_linear_gradient = NULL;
static fn_sk_shader_new_radial_gradient g_sk_shader_new_radial_gradient = NULL;
static fn_sk_shader_unref               g_sk_shader_unref = NULL;

static fn_sk_path_new                  g_sk_path_new = NULL;
static fn_sk_path_delete               g_sk_path_delete = NULL;
static fn_sk_path_reset                g_sk_path_reset = NULL;
static fn_sk_path_move_to              g_sk_path_move_to = NULL;
static fn_sk_path_line_to              g_sk_path_line_to = NULL;
static fn_sk_path_quad_to              g_sk_path_quad_to = NULL;
static fn_sk_path_cubic_to             g_sk_path_cubic_to = NULL;
static fn_sk_path_close                g_sk_path_close = NULL;

static fn_sk_font_new                  g_sk_font_new = NULL;
static fn_sk_font_delete               g_sk_font_delete = NULL;
static fn_sk_font_set_size             g_sk_font_set_size = NULL;
static fn_sk_font_measure_text         g_sk_font_measure_text = NULL;

static fn_sk_image_new_raster_copy     g_sk_image_new_raster_copy = NULL;
static fn_sk_image_unref               g_sk_image_unref = NULL;
static fn_sk_image_encode              g_sk_image_encode = NULL;
static fn_sk_data_get_data             g_sk_data_get_data = NULL;
static fn_sk_data_get_size             g_sk_data_get_size = NULL;
static fn_sk_data_unref                g_sk_data_unref = NULL;

static fn_sk_data_new_with_copy        g_sk_data_new_with_copy = NULL;
static fn_sk_data_new_from_file        g_sk_data_new_from_file = NULL;
static fn_sk_image_new_from_encoded    g_sk_image_new_from_encoded = NULL;
static fn_sk_image_get_width           g_sk_image_get_width = NULL;
static fn_sk_image_get_height          g_sk_image_get_height = NULL;
static fn_sk_image_read_pixels         g_sk_image_read_pixels = NULL;

// Rendering State
static HMODULE g_hSkia = NULL;
static bool    g_skiaApiReady = false;
static void*   g_surface = NULL;
static void*   g_canvas = NULL;
static void*   g_defaultFont = NULL;
static uint32_t* g_pixels = NULL;
static int     g_width = 0;
static int     g_height = 0;
static BITMAPINFO g_bmi;

static bool LoadSkiaSharp() {
    if (g_skiaApiReady) return true;
    if (!g_hSkia) {
        g_hSkia = LoadLibraryA("libSkiaSharp.dll");
        if (!g_hSkia) g_hSkia = LoadLibraryA("packages\\skia\\libSkiaSharp.dll");
        if (!g_hSkia) g_hSkia = LoadLibraryA("..\\packages\\skia\\libSkiaSharp.dll");
        if (!g_hSkia) return false;
    }

    char modPath[MAX_PATH] = {0};
    GetModuleFileNameA(g_hSkia, modPath, sizeof(modPath));
    printf("[hphl_skia] Loaded Skia DLL from: %s\n", modPath);
    fflush(stdout);

    #define LOAD_PROC(name) g_##name = (fn_##name)GetProcAddress(g_hSkia, #name); if (!g_##name) { fprintf(stderr, "[hphl_skia] simbolo ausente: %s\n", #name); return false; }
    LOAD_PROC(sk_surface_new_raster_direct);
    LOAD_PROC(sk_surface_get_canvas);
    LOAD_PROC(sk_surface_unref);
    LOAD_PROC(sk_canvas_clear);
    LOAD_PROC(sk_canvas_draw_circle);
    LOAD_PROC(sk_canvas_draw_rect);
    LOAD_PROC(sk_canvas_draw_round_rect);
    LOAD_PROC(sk_canvas_draw_line);
    LOAD_PROC(sk_canvas_draw_path);
    LOAD_PROC(sk_canvas_draw_simple_text);
    LOAD_PROC(sk_canvas_save);
    LOAD_PROC(sk_canvas_restore);
    LOAD_PROC(sk_canvas_translate);
    LOAD_PROC(sk_canvas_scale);
    LOAD_PROC(sk_canvas_rotate_degrees);

    LOAD_PROC(sk_paint_new);
    LOAD_PROC(sk_paint_delete);
    LOAD_PROC(sk_paint_set_color);
    LOAD_PROC(sk_paint_set_antialias);
    LOAD_PROC(sk_paint_set_style);
    LOAD_PROC(sk_paint_set_stroke_width);
    LOAD_PROC(sk_paint_set_shader);

    LOAD_PROC(sk_shader_new_linear_gradient);
    LOAD_PROC(sk_shader_new_radial_gradient);
    LOAD_PROC(sk_shader_unref);

    LOAD_PROC(sk_path_new);
    LOAD_PROC(sk_path_delete);
    LOAD_PROC(sk_path_reset);
    LOAD_PROC(sk_path_move_to);
    LOAD_PROC(sk_path_line_to);
    LOAD_PROC(sk_path_quad_to);
    LOAD_PROC(sk_path_cubic_to);
    LOAD_PROC(sk_path_close);

    LOAD_PROC(sk_font_new);
    LOAD_PROC(sk_font_delete);
    LOAD_PROC(sk_font_set_size);
    LOAD_PROC(sk_font_measure_text);

    LOAD_PROC(sk_canvas_draw_image_rect);
    LOAD_PROC(sk_canvas_clip_rect_with_operation);

    LOAD_PROC(sk_image_new_raster_copy);
    LOAD_PROC(sk_image_unref);
    LOAD_PROC(sk_image_encode);
    LOAD_PROC(sk_data_get_data);
    LOAD_PROC(sk_data_get_size);
    LOAD_PROC(sk_data_unref);
    #undef LOAD_PROC

    g_skiaApiReady = true;
    return true;
}

// Carrega apenas os simbolos de decodificacao. Separado de LoadSkiaSharp para
// que a decodificacao de texturas funcione mesmo quando a engine nao criou um
// SkiaCanvas (o editor le texturas antes de qualquer init de canvas).
static bool LoadDecodeProcs() {
    if (!g_hSkia) {
        g_hSkia = LoadLibraryA("libSkiaSharp.dll");
        if (!g_hSkia) {
            // O hphl_skia.dll pode estar num diretorio que nao e o cwd (build
            // do editor, testes, P/Invoke). Procura o codec ao lado dele.
            HMODULE self = GetModuleHandleA("hphl_skia.dll");
            if (self) {
                char selfPath[MAX_PATH] = {0};
                DWORD n = GetModuleFileNameA(self, selfPath, MAX_PATH);
                if (n > 0) {
                    char* slash = strrchr(selfPath, '\\');
                    if (slash) {
                        slash[1] = '\0';
                        strncat(selfPath, "libSkiaSharp.dll", MAX_PATH - strlen(selfPath) - 1);
                        g_hSkia = LoadLibraryA(selfPath);
                    }
                }
            }
        }
        if (!g_hSkia) g_hSkia = LoadLibraryA("packages\\skia\\libSkiaSharp.dll");
        if (!g_hSkia) g_hSkia = LoadLibraryA("..\\packages\\skia\\libSkiaSharp.dll");
        if (!g_hSkia) {
            fprintf(stderr, "[hphl_skia] libSkiaSharp.dll nao encontrada\n");
            return false;
        }
    }
    if (!g_sk_data_new_with_copy)
        g_sk_data_new_with_copy = (fn_sk_data_new_with_copy)GetProcAddress(g_hSkia, "sk_data_new_with_copy");
    if (!g_sk_data_new_from_file)
        g_sk_data_new_from_file = (fn_sk_data_new_from_file)GetProcAddress(g_hSkia, "sk_data_new_from_file");
    if (!g_sk_image_new_from_encoded)
        g_sk_image_new_from_encoded = (fn_sk_image_new_from_encoded)GetProcAddress(g_hSkia, "sk_image_new_from_encoded");
    if (!g_sk_image_get_width)
        g_sk_image_get_width = (fn_sk_image_get_width)GetProcAddress(g_hSkia, "sk_image_get_width");
    if (!g_sk_image_get_height)
        g_sk_image_get_height = (fn_sk_image_get_height)GetProcAddress(g_hSkia, "sk_image_get_height");
    if (!g_sk_image_read_pixels)
        g_sk_image_read_pixels = (fn_sk_image_read_pixels)GetProcAddress(g_hSkia, "sk_image_read_pixels");
    if (!g_sk_image_unref)
        g_sk_image_unref = (fn_sk_image_unref)GetProcAddress(g_hSkia, "sk_image_unref");
    if (!g_sk_data_unref)
        g_sk_data_unref = (fn_sk_data_unref)GetProcAddress(g_hSkia, "sk_data_unref");
    return g_sk_image_new_from_encoded && g_sk_image_get_width && g_sk_image_get_height &&
           g_sk_image_read_pixels && g_sk_image_unref && g_sk_data_unref;
}

static void RecreateSurface(int w, int h) {
    printf("[hphl_skia] RecreateSurface: w=%d, h=%d\n", w, h);
    fflush(stdout);
    if (w <= 0 || h <= 0) return;
    if (g_surface) {
        g_sk_surface_unref(g_surface);
        g_surface = NULL;
    }
    if (g_pixels) {
        free(g_pixels);
        g_pixels = NULL;
    }

    g_width = w;
    g_height = h;

    size_t size = (size_t)w * (size_t)h * 4;
    g_pixels = (uint32_t*)malloc(size);

    memset(&g_bmi, 0, sizeof(g_bmi));
    g_bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    g_bmi.bmiHeader.biWidth = w;
    g_bmi.bmiHeader.biHeight = -h; // Top-down
    g_bmi.bmiHeader.biPlanes = 1;
    g_bmi.bmiHeader.biBitCount = 32;
    g_bmi.bmiHeader.biCompression = BI_RGB;

    sk_imageinfo_t info;
    memset(&info, 0, sizeof(info));
    info.colorspace = NULL;
    info.width = w;
    info.height = h;
    info.colorType = 6; // BGRA_8888 (matches Windows DIB)
    info.alphaType = 2; // PREMUL

    g_surface = g_sk_surface_new_raster_direct(&info, g_pixels, (size_t)w * 4, NULL, NULL, NULL);
    if (g_surface) {
        g_canvas = g_sk_surface_get_canvas(g_surface);
    }
}

#ifdef __cplusplus
extern "C" {
#endif

__declspec(dllexport) bool Hphl_Skia_Init(void* hwnd, int width, int height) {
    if (!LoadSkiaSharp()) {
        return false;
    }
    RecreateSurface(width, height);
    if (!g_defaultFont) {
        g_defaultFont = g_sk_font_new();
        g_sk_font_set_size(g_defaultFont, 16.0f);
    }
    return g_surface != NULL;
}

__declspec(dllexport) void Hphl_Skia_Resize(int width, int height) {
    if (width > 0 && height > 0 && (width != g_width || height != g_height)) {
        RecreateSurface(width, height);
    }
}

__declspec(dllexport) void Hphl_Skia_Clear(unsigned int argb) {
    if (g_canvas) {
        g_sk_canvas_clear(g_canvas, argb);
    }
}

__declspec(dllexport) void Hphl_Skia_DrawCircle(double cx, double cy, double radius, void* paint) {
    if (g_canvas && paint) {
        g_sk_canvas_draw_circle(g_canvas, (float)cx, (float)cy, (float)radius, paint);
    }
}

__declspec(dllexport) void Hphl_Skia_DrawRect(double x, double y, double w, double h, void* paint) {
    if (g_canvas && paint) {
        sk_rect_t r = { (float)x, (float)y, (float)(x + w), (float)(y + h) };
        g_sk_canvas_draw_rect(g_canvas, &r, paint);
    }
}

__declspec(dllexport) void Hphl_Skia_DrawRoundRect(double x, double y, double w, double h, double rx, double ry, void* paint) {
    if (g_canvas && paint) {
        sk_rect_t r = { (float)x, (float)y, (float)(x + w), (float)(y + h) };
        g_sk_canvas_draw_round_rect(g_canvas, &r, (float)rx, (float)ry, paint);
    }
}

__declspec(dllexport) void Hphl_Skia_DrawLine(double x0, double y0, double x1, double y1, void* paint) {
    if (g_canvas && paint) {
        g_sk_canvas_draw_line(g_canvas, (float)x0, (float)y0, (float)x1, (float)y1, paint);
    }
}

__declspec(dllexport) void Hphl_Skia_DrawText(const char* text, double x, double y, double fontSize, void* paint) {
    if (g_canvas && text && paint) {
        if (g_defaultFont) {
            g_sk_font_set_size(g_defaultFont, (float)fontSize);
            g_sk_canvas_draw_simple_text(g_canvas, text, strlen(text), 0 /* UTF-8 */, (float)x, (float)y, g_defaultFont, paint);
        }
    }
}

__declspec(dllexport) void Hphl_Skia_DrawPath(void* path, void* paint) {
    if (g_canvas && path && paint) {
        g_sk_canvas_draw_path(g_canvas, path, paint);
    }
}

__declspec(dllexport) void Hphl_Skia_Save() {
    if (g_canvas) g_sk_canvas_save(g_canvas);
}

__declspec(dllexport) void Hphl_Skia_Restore() {
    if (g_canvas) g_sk_canvas_restore(g_canvas);
}

__declspec(dllexport) void Hphl_Skia_Translate(double dx, double dy) {
    if (g_canvas) g_sk_canvas_translate(g_canvas, (float)dx, (float)dy);
}

__declspec(dllexport) void Hphl_Skia_Scale(double sx, double sy) {
    if (g_canvas) g_sk_canvas_scale(g_canvas, (float)sx, (float)sy);
}

__declspec(dllexport) void Hphl_Skia_Rotate(double degrees, double px, double py) {
    if (g_canvas) {
        g_sk_canvas_translate(g_canvas, (float)px, (float)py);
        g_sk_canvas_rotate_degrees(g_canvas, (float)degrees);
        g_sk_canvas_translate(g_canvas, (float)-px, (float)-py);
    }
}

__declspec(dllexport) void* Hphl_Skia_CreatePaint() {
    if (!LoadSkiaSharp()) return NULL;
    void* p = g_sk_paint_new();
    if (p) {
        g_sk_paint_set_antialias(p, true);
    }
    return p;
}

__declspec(dllexport) void Hphl_Skia_DestroyPaint(void* paint) {
    if (paint && g_sk_paint_delete) {
        g_sk_paint_delete(paint);
    }
}

__declspec(dllexport) void Hphl_Skia_PaintSetColor(void* paint, unsigned int argb) {
    if (paint && g_sk_paint_set_color) {
        g_sk_paint_set_color(paint, argb);
    }
}

__declspec(dllexport) void Hphl_Skia_PaintSetAlpha(void* paint, int alpha) {
    if (paint && g_sk_paint_set_color) {
        // preserve rgb, change alpha
        // Skia colors are ARGB 0xAARRGGBB
    }
}

__declspec(dllexport) void Hphl_Skia_PaintSetAntiAlias(void* paint, bool aa) {
    if (paint && g_sk_paint_set_antialias) {
        g_sk_paint_set_antialias(paint, aa);
    }
}

__declspec(dllexport) void Hphl_Skia_PaintSetStroke(void* paint, bool stroke, double strokeWidth) {
    if (paint && g_sk_paint_set_style && g_sk_paint_set_stroke_width) {
        g_sk_paint_set_style(paint, stroke ? 1 : 0); // 0 = Fill, 1 = Stroke
        g_sk_paint_set_stroke_width(paint, (float)strokeWidth);
    }
}

__declspec(dllexport) void Hphl_Skia_PaintSetLinearGradient(void* paint, double x0, double y0, double x1, double y1, unsigned int c0, unsigned int c1) {
    if (paint && g_sk_shader_new_linear_gradient && g_sk_paint_set_shader) {
        sk_point_t pts[2] = { { (float)x0, (float)y0 }, { (float)x1, (float)y1 } };
        unsigned int colors[2] = { c0, c1 };
        float pos[2] = { 0.0f, 1.0f };
        void* shader = g_sk_shader_new_linear_gradient(pts, colors, pos, 2, 0 /* Clamp */, NULL);
        if (shader) {
            g_sk_paint_set_shader(paint, shader);
            g_sk_shader_unref(shader);
        }
    }
}

__declspec(dllexport) void Hphl_Skia_PaintSetRadialGradient(void* paint, double cx, double cy, double radius, unsigned int c0, unsigned int c1) {
    if (paint && g_sk_shader_new_radial_gradient && g_sk_paint_set_shader) {
        sk_point_t center = { (float)cx, (float)cy };
        unsigned int colors[2] = { c0, c1 };
        float pos[2] = { 0.0f, 1.0f };
        void* shader = g_sk_shader_new_radial_gradient(&center, (float)radius, colors, pos, 2, 0 /* Clamp */, NULL);
        if (shader) {
            g_sk_paint_set_shader(paint, shader);
            g_sk_shader_unref(shader);
        }
    }
}

__declspec(dllexport) void* Hphl_Skia_CreatePath() {
    if (!LoadSkiaSharp()) return NULL;
    return g_sk_path_new();
}

__declspec(dllexport) void Hphl_Skia_DestroyPath(void* path) {
    if (path && g_sk_path_delete) {
        g_sk_path_delete(path);
    }
}

__declspec(dllexport) void Hphl_Skia_PathReset(void* path) {
    if (path && g_sk_path_reset) g_sk_path_reset(path);
}

__declspec(dllexport) void Hphl_Skia_PathMoveTo(void* path, double x, double y) {
    if (path && g_sk_path_move_to) g_sk_path_move_to(path, (float)x, (float)y);
}

__declspec(dllexport) void Hphl_Skia_PathLineTo(void* path, double x, double y) {
    if (path && g_sk_path_line_to) g_sk_path_line_to(path, (float)x, (float)y);
}

__declspec(dllexport) void Hphl_Skia_PathQuadTo(void* path, double cx, double cy, double x, double y) {
    if (path && g_sk_path_quad_to) g_sk_path_quad_to(path, (float)cx, (float)cy, (float)x, (float)y);
}

__declspec(dllexport) void Hphl_Skia_PathCubicTo(void* path, double c0x, double c0y, double c1x, double c1y, double x, double y) {
    if (path && g_sk_path_cubic_to) g_sk_path_cubic_to(path, (float)c0x, (float)c0y, (float)c1x, (float)c1y, (float)x, (float)y);
}

__declspec(dllexport) void Hphl_Skia_PathClose(void* path) {
    if (path && g_sk_path_close) g_sk_path_close(path);
}

__declspec(dllexport) void Hphl_Skia_DrawPixels(const uint32_t* pixels, int srcW, int srcH, double dstX, double dstY, double dstW, double dstH) {
    if (!g_canvas || !pixels || srcW <= 0 || srcH <= 0 || !g_sk_image_new_raster_copy || !g_sk_canvas_draw_image_rect) return;
    sk_imageinfo_t info;
    memset(&info, 0, sizeof(info));
    info.colorspace = NULL;
    info.width = srcW;
    info.height = srcH;
    info.colorType = 4; // RGBA_8888
    info.alphaType = 3; // UNPREMUL
    void* img = g_sk_image_new_raster_copy(&info, pixels, (size_t)srcW * 4);
    if (img) {
        sk_rect_t srcRect = { 0.0f, 0.0f, (float)srcW, (float)srcH };
        sk_rect_t dstRect = { (float)dstX, (float)dstY, (float)(dstX + dstW), (float)(dstY + dstH) };
        g_sk_canvas_draw_image_rect(g_canvas, img, &srcRect, &dstRect, NULL);
        if (g_sk_image_unref) g_sk_image_unref(img);
    }
}

__declspec(dllexport) void Hphl_Skia_ClipRect(double x, double y, double w, double h) {
    if (!g_canvas || !g_sk_canvas_clip_rect_with_operation) return;
    sk_rect_t r = { (float)x, (float)y, (float)(x + w), (float)(y + h) };
    g_sk_canvas_clip_rect_with_operation(g_canvas, &r, 1 /* Intersect */, true);
}

__declspec(dllexport) double Hphl_Skia_MeasureText(const char* text, double fontSize) {
    if (!text) return 0.0;
    if (!g_defaultFont || !g_sk_font_measure_text) return (double)(strlen(text) * fontSize * 0.55);
    g_sk_font_set_size(g_defaultFont, (float)fontSize);
    return (double)g_sk_font_measure_text(g_defaultFont, text, strlen(text), 0 /* UTF-8 */, NULL, NULL);
}

__declspec(dllexport) bool Hphl_Skia_SaveImagePng(const uint32_t* pixels, int w, int h, const char* filePath) {
    if (!LoadSkiaSharp()) { fprintf(stderr, "[hphl_skia] SaveImagePng: LoadSkiaSharp falhou\n"); return false; }
    if (!pixels || w <= 0 || h <= 0 || !filePath || !g_sk_image_new_raster_copy || !g_sk_image_encode || !g_sk_data_get_data || !g_sk_data_get_size) { fprintf(stderr, "[hphl_skia] SaveImagePng: argumentos/simbolos invalidos\n"); return false; }
    sk_imageinfo_t info;
    memset(&info, 0, sizeof(info));
    info.colorspace = NULL;
    info.width = w;
    info.height = h;
    info.colorType = 4; // RGBA_8888
    info.alphaType = 3; // UNPREMUL
    void* img = g_sk_image_new_raster_copy(&info, pixels, (size_t)w * 4);
    if (!img) { fprintf(stderr, "[hphl_skia] SaveImagePng: sk_image_new_raster_copy nulo\n"); return false; }
    void* data = g_sk_image_encode(img);
    if (g_sk_image_unref) g_sk_image_unref(img);
    if (!data) { fprintf(stderr, "[hphl_skia] SaveImagePng: sk_image_encode nulo\n"); return false; }
    const void* bytes = g_sk_data_get_data(data);
    size_t size = g_sk_data_get_size(data);
    bool ok = false;
    FILE* f = fopen(filePath, "wb");
    if (f) {
        if (fwrite(bytes, 1, size, f) == size) ok = true;
        fclose(f);
    }
    if (g_sk_data_unref) g_sk_data_unref(data);
    return ok;
}

__declspec(dllexport) bool Hphl_Skia_DecodeImageMemory(const void* data, int length, int* outW, int* outH, void** outPixels) {
    if (!data || length <= 0 || !outW || !outH || !outPixels) return false;
    *outW = 0;
    *outH = 0;
    *outPixels = NULL;
    if (!LoadDecodeProcs()) return false;
    if (!g_sk_data_new_with_copy) return false;

    void* skData = g_sk_data_new_with_copy(data, (size_t)length);
    if (!skData) return false;
    void* image = g_sk_image_new_from_encoded(skData, NULL);
    g_sk_data_unref(skData);
    if (!image) return false;

    int w = (int)g_sk_image_get_width(image);
    int h = (int)g_sk_image_get_height(image);
    if (w <= 0 || h <= 0 || w > 32768 || h > 32768) {
        g_sk_image_unref(image);
        return false;
    }

    void* pixels = malloc((size_t)w * (size_t)h * 4);
    if (!pixels) {
        g_sk_image_unref(image);
        return false;
    }

    sk_imageinfo_t info;
    memset(&info, 0, sizeof(info));
    info.colorspace = NULL;
    info.width = w;
    info.height = h;
    info.colorType = 4; // RGBA_8888
    info.alphaType = 3; // UNPREMUL
    bool ok = g_sk_image_read_pixels(image, &info, pixels, (size_t)w * 4, 0, 0, 0 /* allow cache */);
    g_sk_image_unref(image);
    if (!ok) {
        free(pixels);
        return false;
    }

    *outW = w;
    *outH = h;
    *outPixels = pixels;
    return true;
}

__declspec(dllexport) bool Hphl_Skia_DecodeImageFile(const char* path, int* outW, int* outH, void** outPixels) {
    if (!path || !outW || !outH || !outPixels) return false;
    *outW = 0;
    *outH = 0;
    *outPixels = NULL;
    if (!LoadDecodeProcs() || !g_sk_data_new_from_file) return false;

    void* skData = g_sk_data_new_from_file(path);
    if (!skData) return false;
    void* image = g_sk_image_new_from_encoded(skData, NULL);
    g_sk_data_unref(skData);
    if (!image) return false;

    int w = (int)g_sk_image_get_width(image);
    int h = (int)g_sk_image_get_height(image);
    if (w <= 0 || h <= 0 || w > 32768 || h > 32768) {
        g_sk_image_unref(image);
        return false;
    }

    void* pixels = malloc((size_t)w * (size_t)h * 4);
    if (!pixels) {
        g_sk_image_unref(image);
        return false;
    }

    sk_imageinfo_t info;
    memset(&info, 0, sizeof(info));
    info.colorspace = NULL;
    info.width = w;
    info.height = h;
    info.colorType = 4; // RGBA_8888
    info.alphaType = 3; // UNPREMUL
    bool ok = g_sk_image_read_pixels(image, &info, pixels, (size_t)w * 4, 0, 0, 0 /* allow cache */);
    g_sk_image_unref(image);
    if (!ok) {
        free(pixels);
        return false;
    }

    *outW = w;
    *outH = h;
    *outPixels = pixels;
    return true;
}

__declspec(dllexport) void Hphl_Skia_FreeBuffer(void* buffer) {
    if (buffer) free(buffer);
}

__declspec(dllexport) void Hphl_Skia_Present(void* hwnd) {
    if (!hwnd || !g_pixels || g_width <= 0 || g_height <= 0) return;
    HWND hWnd = (HWND)hwnd;
    HDC hdc = GetDC(hWnd);
    if (hdc) {
        SetDIBitsToDevice(hdc, 0, 0, g_width, g_height, 0, 0, 0, g_height, g_pixels, &g_bmi, DIB_RGB_COLORS);
        ReleaseDC(hWnd, hdc);
    }
}

__declspec(dllexport) void Hphl_Skia_Shutdown() {
    if (g_defaultFont && g_sk_font_delete) {
        g_sk_font_delete(g_defaultFont);
        g_defaultFont = NULL;
    }
    if (g_surface && g_sk_surface_unref) {
        g_sk_surface_unref(g_surface);
        g_surface = NULL;
        g_canvas = NULL;
    }
    if (g_pixels) {
        free(g_pixels);
        g_pixels = NULL;
    }
    if (g_hSkia) {
        FreeLibrary(g_hSkia);
        g_hSkia = NULL;
    }
}

#ifdef __cplusplus
}
#endif
