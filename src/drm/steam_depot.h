#pragma once
#include "steam_guard.h"
#include "gamefiles.h"

// Fixed limits for the public Scholar 9527516 depot. Allocate on the heap.
enum { PS_DEPOT_FILES=215, PS_DEPOT_CHUNKS=19555, PS_CHUNK_SIZE=1048576 };
typedef struct {
    uint64_t offset;
    uint8_t sha[20];
    uint32_t size,packed;
} PSDepotChunk;
typedef struct {
    char path[96];
    uint64_t size;
    unsigned first,count;
} PSDepotFile;
enum {
    PS_DEPOT_VALID, PS_DEPOT_FORMAT, PS_DEPOT_VERSION, PS_DEPOT_MAPPING,
    PS_DEPOT_FILENAME, PS_DEPOT_PATH, PS_DEPOT_LAYOUT
};
typedef struct {
    PSDepotFile files[PS_DEPOT_FILES];
    PSDepotChunk chunks[PS_DEPOT_CHUNKS];
    unsigned fileCount,chunkCount,issue;
} PSDepotPlan;

typedef unsigned (*PSDecodeName)(PSBytes,uint8_t *,unsigned,const void *);
typedef void (*PSDigest)(const void *,unsigned,uint8_t *);
int PSDepotParse(PSDepotPlan *,PSBytes,PSDecodeName,const void *);
int PSDepotMatches(const PSDepotPlan *,PSDigest sha256);

typedef struct {
    uint8_t state[PS_DEPOT_CHUNKS];
    unsigned file,next,pending;
    uint64_t completed;
} PSDepotTransfer;
// Mark only after a staged read matches or a verified write succeeds.
void PSDepotMark(PSDepotTransfer *,const PSDepotPlan *,unsigned index);
int PSDepotNext(PSDepotTransfer *,const PSDepotPlan *,unsigned *file,unsigned *index);
int PSDepotComplete(const PSDepotTransfer *);

int PSDepotHost(PSBytes);
void PSDepotHex(const uint8_t *bytes,unsigned n,char *out);

typedef struct { char file[64]; unsigned size; uint8_t sha[32]; } PSClientPackage;
int PSClientUpdate(PSBytes,PSClientPackage *);

// A ZIP member is always expanded into memory. Archive paths are never used
// as destination paths, including when extracting the Steam client.
typedef struct { PSBytes data; unsigned size,method; } PSZipEntry;
int PSZipFind(PSBytes archive,const char *name,PSZipEntry *);
int PSDepotVZip(PSBytes chunk,uint8_t *out,unsigned size);
