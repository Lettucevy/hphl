/* addicon.c - carimba um arquivo .ico como ícone principal de um .exe
 * via UpdateResource (RT_GROUP_ICON id 1 + RT_ICON por imagem).
 *
 * Uso: addicon.exe <alvo.exe> <icone.ico>
 * Retorna 0 em sucesso; imprime o erro em stderr caso contrário.
 *
 * Compilar (MSYS2 UCRT64): gcc -O2 -o addicon.exe addicon.c
 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#pragma pack(push, 1)
typedef struct {
    uint16_t reserved;
    uint16_t type;
    uint16_t count;
} IcoDir;

typedef struct {
    uint8_t  width;
    uint8_t  height;
    uint8_t  colors;
    uint8_t  reserved;
    uint16_t planes;
    uint16_t bitcount;
    uint32_t bytesInRes;
    uint32_t imageOffset;
} IcoDirEntry;

typedef struct {
    uint16_t reserved;
    uint16_t type;
    uint16_t count;
} GrpDir;

typedef struct {
    uint8_t  width;
    uint8_t  height;
    uint8_t  colors;
    uint8_t  reserved;
    uint16_t planes;
    uint16_t bitcount;
    uint32_t bytesInRes;
    uint16_t id;
} GrpDirEntry;
#pragma pack(pop)

int main(int argc, char** argv) {
    if (argc != 3) {
        fprintf(stderr, "Uso: addicon.exe <alvo.exe> <icone.ico>\n");
        return 2;
    }
    const char* exePath = argv[1];
    const char* icoPath = argv[2];

    FILE* f = fopen(icoPath, "rb");
    if (!f) { fprintf(stderr, "addicon: nao abriu '%s'\n", icoPath); return 1; }
    fseek(f, 0, SEEK_END);
    long fsize = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (fsize < (long)sizeof(IcoDir)) { fclose(f); fprintf(stderr, "addicon: ico curto demais\n"); return 1; }
    unsigned char* data = (unsigned char*)malloc((size_t)fsize);
    if (!data) { fclose(f); fprintf(stderr, "addicon: sem memoria\n"); return 1; }
    if (fread(data, 1, (size_t)fsize, f) != (size_t)fsize) { fclose(f); free(data); fprintf(stderr, "addicon: falha de leitura\n"); return 1; }
    fclose(f);

    IcoDir* dir = (IcoDir*)data;
    int imgCount = dir->count; // copiar antes de qualquer free (dir vive em data)
    if (dir->reserved != 0 || dir->type != 1 || imgCount == 0 || imgCount > 64) {
        free(data);
        fprintf(stderr, "addicon: cabecalho .ico invalido (reserved=%u type=%u count=%u)\n",
                dir->reserved, dir->type, dir->count);
        return 1;
    }
    if (fsize < (long)(sizeof(IcoDir) + dir->count * sizeof(IcoDirEntry))) {
        free(data);
        fprintf(stderr, "addicon: diretorio .ico alem do fim do arquivo\n");
        return 1;
    }
    IcoDirEntry* entries = (IcoDirEntry*)(data + sizeof(IcoDir));
    for (int i = 0; i < dir->count; i++) {
        uint64_t end = (uint64_t)entries[i].imageOffset + entries[i].bytesInRes;
        if (entries[i].bytesInRes == 0 || end > (uint64_t)fsize) {
            free(data);
            fprintf(stderr, "addicon: imagem %d fora dos limites do arquivo\n", i);
            return 1;
        }
    }

    size_t grpSize = sizeof(GrpDir) + dir->count * sizeof(GrpDirEntry);
    unsigned char* grp = (unsigned char*)malloc(grpSize);
    if (!grp) { free(data); fprintf(stderr, "addicon: sem memoria\n"); return 1; }
    GrpDir* gdir = (GrpDir*)grp;
    gdir->reserved = 0;
    gdir->type = 1;
    gdir->count = dir->count;
    GrpDirEntry* gentries = (GrpDirEntry*)(grp + sizeof(GrpDir));
    for (int i = 0; i < dir->count; i++) {
        gentries[i].width      = entries[i].width;
        gentries[i].height     = entries[i].height;
        gentries[i].colors     = entries[i].colors;
        gentries[i].reserved   = 0;
        gentries[i].planes     = entries[i].planes;
        gentries[i].bitcount   = entries[i].bitcount;
        gentries[i].bytesInRes = entries[i].bytesInRes;
        gentries[i].id         = (uint16_t)(i + 1);
    }

    HANDLE h = BeginUpdateResourceA(exePath, FALSE);
    if (!h) {
        free(data); free(grp);
        fprintf(stderr, "addicon: BeginUpdateResource falhou (%lu)\n", GetLastError());
        return 1;
    }
    for (int i = 0; i < dir->count; i++) {
        if (!UpdateResourceA(h, RT_ICON, MAKEINTRESOURCEA(i + 1),
                             MAKELANGID(LANG_NEUTRAL, SUBLANG_NEUTRAL),
                             data + entries[i].imageOffset, entries[i].bytesInRes)) {
            fprintf(stderr, "addicon: UpdateResource RT_ICON %d falhou (%lu)\n", i + 1, GetLastError());
            EndUpdateResourceA(h, TRUE);
            free(data); free(grp);
            return 1;
        }
    }
    if (!UpdateResourceA(h, RT_GROUP_ICON, MAKEINTRESOURCEA(1),
                         MAKELANGID(LANG_NEUTRAL, SUBLANG_NEUTRAL), grp, (DWORD)grpSize)) {
        fprintf(stderr, "addicon: UpdateResource RT_GROUP_ICON falhou (%lu)\n", GetLastError());
        EndUpdateResourceA(h, TRUE);
        free(data); free(grp);
        return 1;
    }
    if (!EndUpdateResourceA(h, FALSE)) {
        fprintf(stderr, "addicon: EndUpdateResource falhou (%lu)\n", GetLastError());
        free(data); free(grp);
        return 1;
    }
    free(data); free(grp);
    printf("addicon: icone aplicado em '%s' (%d imagens)\n", exePath, imgCount);
    return 0;
}
