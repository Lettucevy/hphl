# meshoptimizer package for HP-HL

Port do **zeux/meshoptimizer** e **nvpro-samples/vk_lod_clusters** para HP-HL.

## Funcionalidades
- Geracao de Meshlets / Clusters de 64 a 128 triangulos para hardware de mesh shading e GPU-driven rasterization.
- Calculo exato de esfera de contorno (`center[3]`, `radius`) e cone de normais (`coneAxis[3]`, `coneCutoff`) para backface e frustum culling.
- Reordenamento de triangulos para maximizar localidade de cache de vertices (Vertex Cache & Overdraw Optimizer).
- Simplificacao de malha com preservacao de atributos (`meshopt_simplify` e `meshopt_simplifySloppy`) para geracao de Proxy BLAS e niveis de LOD continuos.
- Integracao de alto nivel com o `HybridUnifiedLOD` do Prokion Engine via `ClusterRecord` (64 bytes alinhado para Vulkan BDA).
