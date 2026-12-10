#include "sample_c_api.h"
#include <stdio.h>
#include <stdarg.h>

__declspec(dllexport) int32_t CalculateSum(int32_t a, int32_t b) {
    return a + b;
}

__declspec(dllexport) void RenderVertices(VkDevice device, const Vertex* vertices, uint32_t count) {
    (void)device;
    (void)vertices;
    (void)count;
}

__declspec(dllexport) int32_t LogMessage(const char* prefix, ...) {
    va_list args;
    va_start(args, prefix);
    int res = vprintf(prefix, args);
    va_end(args);
    return res;
}
