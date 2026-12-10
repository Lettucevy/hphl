// native/hphl_meshopt.cpp - Ponte FFI de Meshlets, Cluster LOD e Simplificacao para HP-HL.
#define _CRT_SECURE_NO_WARNINGS
#include <cstdint>
#include <cstddef>
#include <cstring>
#include <cmath>
#include <vector>
#include <algorithm>

#include "src/meshoptimizer.h"

#if defined(_WIN32)
#define HPHL_API extern "C" __declspec(dllexport)
#else
#define HPHL_API extern "C" __attribute__((visibility("default")))
#endif

// Decodifica float16 (IEEE 754 half-precision) para float32
static inline float HalfToFloat(uint16_t h) {
    uint32_t sign = ((uint32_t)(h & 0x8000)) << 16;
    uint32_t exp  = (h >> 10) & 0x1F;
    uint32_t mant = h & 0x3FF;
    if (exp == 0) {
        if (mant == 0) {
            uint32_t u = sign;
            float f; memcpy(&f, &u, 4); return f;
        }
        while ((mant & 0x400) == 0) {
            mant <<= 1;
            exp--;
        }
        exp++;
        mant &= 0x3FF;
    } else if (exp == 31) {
        uint32_t u = sign | 0x7F800000 | (mant << 13);
        float f; memcpy(&f, &u, 4); return f;
    }
    uint32_t u = sign | ((exp - 15 + 127) << 23) | (mant << 13);
    float f; memcpy(&f, &u, 4); return f;
}

// Layout binario exato do ClusterRecord do Prokion (64B alinhado para BDA):
//   offset 0..11 : center (f32x3)
//   offset 12..15: radius (f32)
//   offset 16..27: coneAxis (f32x3)
//   offset 28..31: coneCutoff (f32)
//   offset 32..35: clusterError (f32)
//   offset 36..39: parentError (f32)
//   offset 40..43: firstIndex (u32)
//   offset 44..47: triCount (u32, 64..128)
//   offset 48..51: meshHandle (u32)
//   offset 52..55: dagLevel (u32, 0=LOD0, 1=LOD1, 2=LOD2, 3=Impostor)
//   offset 56..63: vertexBdaAddr (u64)
#pragma pack(push, 1)
struct HphlClusterRecord {
    float center[3];
    float radius;
    float coneAxis[3];
    float coneCutoff;
    float clusterError;
    float parentError;
    uint32_t firstIndex;
    uint32_t triCount;
    uint32_t meshHandle;
    uint32_t dagLevel;
    uint64_t vertexBdaAddr;
};
#pragma pack(pop)

static_assert(sizeof(HphlClusterRecord) == 64, "HphlClusterRecord deve ter exatamente 64 bytes");

// --- API Primitiva Meshoptimizer ---

HPHL_API size_t Hphl_Meshopt_BuildMeshletsBound(size_t index_count, size_t max_vertices, size_t max_triangles) {
    return meshopt_buildMeshletsBound(index_count, max_vertices, max_triangles);
}

HPHL_API size_t Hphl_Meshopt_BuildMeshlets(
    void* meshlets,
    unsigned int* meshlet_vertices,
    unsigned char* meshlet_triangles,
    const unsigned int* indices,
    size_t index_count,
    const float* vertex_positions,
    size_t vertex_count,
    size_t vertex_positions_stride,
    size_t max_vertices,
    size_t max_triangles,
    double cone_weight
) {
    return meshopt_buildMeshlets(
        (meshopt_Meshlet*)meshlets,
        meshlet_vertices,
        meshlet_triangles,
        indices,
        index_count,
        vertex_positions,
        vertex_count,
        vertex_positions_stride,
        max_vertices,
        max_triangles,
        (float)cone_weight
    );
}

HPHL_API void Hphl_Meshopt_ComputeClusterBounds(
    const unsigned int* indices,
    size_t index_count,
    const float* vertex_positions,
    size_t vertex_count,
    size_t vertex_positions_stride,
    float* out_bounds8
) {
    meshopt_Bounds b = meshopt_computeClusterBounds(indices, index_count, vertex_positions, vertex_count, vertex_positions_stride);
    out_bounds8[0] = b.center[0];
    out_bounds8[1] = b.center[1];
    out_bounds8[2] = b.center[2];
    out_bounds8[3] = b.radius;
    out_bounds8[4] = b.cone_axis[0];
    out_bounds8[5] = b.cone_axis[1];
    out_bounds8[6] = b.cone_axis[2];
    out_bounds8[7] = b.cone_cutoff;
}

HPHL_API double Hphl_Meshopt_SimplifyScale(
    const float* vertex_positions,
    size_t vertex_count,
    size_t vertex_positions_stride
) {
    return (double)meshopt_simplifyScale(vertex_positions, vertex_count, vertex_positions_stride);
}

HPHL_API size_t Hphl_Meshopt_Simplify(
    unsigned int* destination,
    const unsigned int* indices,
    size_t index_count,
    const float* vertex_positions,
    size_t vertex_count,
    size_t vertex_positions_stride,
    size_t target_index_count,
    double target_error,
    unsigned int options,
    double* out_result_error
) {
    float resErr = 0.0f;
    size_t ret = meshopt_simplify(
        destination,
        indices,
        index_count,
        vertex_positions,
        vertex_count,
        vertex_positions_stride,
        target_index_count,
        (float)target_error,
        options,
        &resErr
    );
    if (out_result_error) *out_result_error = (double)resErr;
    return ret;
}

HPHL_API size_t Hphl_Meshopt_SimplifySloppy(
    unsigned int* destination,
    const unsigned int* indices,
    size_t index_count,
    const float* vertex_positions,
    size_t vertex_count,
    size_t vertex_positions_stride,
    size_t target_index_count,
    double target_error,
    double* out_result_error
) {
    float resErr = 0.0f;
    size_t ret = meshopt_simplifySloppy(
        destination,
        indices,
        index_count,
        vertex_positions,
        vertex_count,
        vertex_positions_stride,
        target_index_count,
        (float)target_error,
        &resErr
    );
    if (out_result_error) *out_result_error = (double)resErr;
    return ret;
}

// --- API de Alto Nivel Integrada ao Prokion Engine ---
//
// Converte uma malha em clusters / meshlets de 64..128 triangulos:
// 1. Descompacta posicoes se forem CompactVertex (stride 20, f16 em 0,2,4);
// 2. Particiona em meshlets maximizando coerencia espacial e cone de normais (backface culling);
// 3. Reordena indices in-place para que cada cluster seja contiguo no buffer de indices;
// 4. Calcula esfera de contorno exata e cone normal para cada cluster;
// 5. Preenche os ClusterRecords (64B) no buffer de clusters com BDA e metadados de LOD;
// 6. Retorna a contagem de clusters gerados.
HPHL_API int Hphl_Meshopt_BuildClusters(
    const void* verts,
    int isCompact20,
    int nv,
    unsigned int* indices,
    int ni,
    int meshHandle,
    uint64_t vbAddr,
    void* clusterHost,
    int clusterStart,
    int clusterCap,
    int maxTrisPerCluster,
    double coneWeight
) {
    if (!verts || nv <= 0 || !indices || ni < 3 || !clusterHost) return 0;
    if (clusterStart < 0 || clusterStart >= clusterCap) return 0;

    int maxTri = maxTrisPerCluster;
    if (maxTri < 32) maxTri = 64;
    if (maxTri > 256) maxTri = 128;
    size_t maxVerts = 128;

    // 1. Extrai posicoes em float32
    std::vector<float> positions(nv * 3);
    if (isCompact20) {
        const uint8_t* base = (const uint8_t*)verts;
        for (int i = 0; i < nv; ++i) {
            const uint16_t* halfs = (const uint16_t*)(base + i * 20);
            positions[i * 3 + 0] = HalfToFloat(halfs[0]);
            positions[i * 3 + 1] = HalfToFloat(halfs[1]);
            positions[i * 3 + 2] = HalfToFloat(halfs[2]);
        }
    } else {
        memcpy(positions.data(), verts, nv * 3 * sizeof(float));
    }

    float scale = meshopt_simplifyScale(positions.data(), nv, 12);
    if (scale <= 0.0001f) scale = 1.0f;

    // 2. Particiona em meshlets usando meshoptimizer
    size_t maxMeshlets = meshopt_buildMeshletsBound(ni, maxVerts, maxTri);
    std::vector<meshopt_Meshlet> meshlets(maxMeshlets);
    std::vector<unsigned int> meshletVertices(ni);
    std::vector<unsigned char> meshletTriangles(ni);

    size_t meshletCount = meshopt_buildMeshlets(
        meshlets.data(),
        meshletVertices.data(),
        meshletTriangles.data(),
        indices,
        ni,
        positions.data(),
        nv,
        12,
        maxVerts,
        maxTri,
        (float)coneWeight
    );

    if (meshletCount == 0) return 0;

    // 3. Reordena indices in-place para que cada cluster seja contiguo
    std::vector<unsigned int> reordered;
    reordered.reserve(ni);

    HphlClusterRecord* records = (HphlClusterRecord*)clusterHost;
    int curCluster = clusterStart;

    for (size_t m = 0; m < meshletCount && curCluster < clusterCap; ++m) {
        const meshopt_Meshlet& ml = meshlets[m];
        uint32_t firstIdx = (uint32_t)reordered.size();
        uint32_t triCount = ml.triangle_count;

        for (uint32_t t = 0; t < triCount; ++t) {
            uint32_t v0 = meshletVertices[ml.vertex_offset + meshletTriangles[ml.triangle_offset + t * 3 + 0]];
            uint32_t v1 = meshletVertices[ml.vertex_offset + meshletTriangles[ml.triangle_offset + t * 3 + 1]];
            uint32_t v2 = meshletVertices[ml.vertex_offset + meshletTriangles[ml.triangle_offset + t * 3 + 2]];
            reordered.push_back(v0);
            reordered.push_back(v1);
            reordered.push_back(v2);
        }

        meshopt_Bounds b = meshopt_computeClusterBounds(
            &reordered[firstIdx],
            triCount * 3,
            positions.data(),
            nv,
            12
        );

        HphlClusterRecord& rec = records[curCluster];
        rec.center[0] = b.center[0];
        rec.center[1] = b.center[1];
        rec.center[2] = b.center[2];
        rec.radius = (b.radius > 0.001f) ? b.radius : 0.001f;

        rec.coneAxis[0] = b.cone_axis[0];
        rec.coneAxis[1] = b.cone_axis[1];
        rec.coneAxis[2] = b.cone_axis[2];
        rec.coneCutoff = b.cone_cutoff;

        // Erro geometrico relativo do cluster em espaco de objeto (LOD0 tem erro 0)
        rec.clusterError = 0.0f;
        rec.parentError = rec.radius * 0.25f;

        rec.firstIndex = firstIdx;
        rec.triCount = triCount;
        rec.meshHandle = (uint32_t)meshHandle;
        rec.dagLevel = 0;
        rec.vertexBdaAddr = vbAddr;

        curCluster++;
    }

    // Copia indices reordenados de volta para o buffer
    if (reordered.size() == (size_t)ni) {
        memcpy(indices, reordered.data(), ni * sizeof(unsigned int));
    }

    return curCluster - clusterStart;
}

// Cria versao simplificada da malha para Proxy BLAS / LOD distante
HPHL_API int Hphl_Meshopt_BuildProxyIndices(
    const void* verts,
    int isCompact20,
    int nv,
    const unsigned int* srcIndices,
    int srcNi,
    unsigned int* dstIndices,
    double targetRatio,
    double targetError,
    double* outResultError
) {
    if (!verts || nv <= 0 || !srcIndices || srcNi < 3 || !dstIndices) return 0;

    std::vector<float> positions(nv * 3);
    if (isCompact20) {
        const uint8_t* base = (const uint8_t*)verts;
        for (int i = 0; i < nv; ++i) {
            const uint16_t* halfs = (const uint16_t*)(base + i * 20);
            positions[i * 3 + 0] = HalfToFloat(halfs[0]);
            positions[i * 3 + 1] = HalfToFloat(halfs[1]);
            positions[i * 3 + 2] = HalfToFloat(halfs[2]);
        }
    } else {
        memcpy(positions.data(), verts, nv * 3 * sizeof(float));
    }

    size_t targetTriCount = (size_t)((double)(srcNi / 3) * targetRatio);
    if (targetTriCount < 2) targetTriCount = 2;
    size_t targetIndices = targetTriCount * 3;

    float resErr = 0.0f;
    size_t simplifiedCount = meshopt_simplify(
        dstIndices,
        srcIndices,
        srcNi,
        positions.data(),
        nv,
        12,
        targetIndices,
        (float)targetError,
        0,
        &resErr
    );

    // Se simplificacao estrita nao conseguir reduzir o suficiente, tenta sloppy
    if (simplifiedCount > targetIndices * 1.5) {
        float sloppyErr = 0.0f;
        size_t sloppyCount = meshopt_simplifySloppy(
            dstIndices,
            srcIndices,
            srcNi,
            positions.data(),
            nv,
            12,
            targetIndices,
            (float)targetError,
            &sloppyErr
        );
        if (sloppyCount > 0 && sloppyCount < simplifiedCount) {
            simplifiedCount = sloppyCount;
            resErr = sloppyErr;
        }
    }

    if (outResultError) *outResultError = (double)resErr;
    return (int)simplifiedCount;
}
