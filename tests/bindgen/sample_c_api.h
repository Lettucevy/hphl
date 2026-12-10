#ifndef SAMPLE_C_API_H
#define SAMPLE_C_API_H

#include <stdint.h>
#include <stddef.h>

// Handle opaco
typedef struct VkDevice_T* VkDevice;
typedef struct VkInstance_T* VkInstance;

// Struct com padding e layout C
typedef struct Vertex {
    float x;
    float y;
    float z;
    uint32_t color;
} Vertex;

// Struct com bitfields
typedef struct StatusBits {
    uint8_t enabled : 1;
    uint8_t mode    : 3;
    uint8_t level   : 4;
} StatusBits;

// Union
typedef union Payload {
    int32_t integer_val;
    float float_val;
    uint8_t raw_bytes[4];
} Payload;

// Packed Struct
#pragma pack(push, 1)
typedef struct PacketHeader {
    uint8_t magic;
    uint32_t seq;
} PacketHeader;
#pragma pack(pop)

// Funções com chamadas FFI
int32_t CalculateSum(int32_t a, int32_t b);
void RenderVertices(VkDevice device, const Vertex* vertices, uint32_t count);
int32_t LogMessage(const char* prefix, ...);

#endif // SAMPLE_C_API_H
