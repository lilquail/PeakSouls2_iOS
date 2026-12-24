#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "steam_depot.h"

#define BYTES(s) (PSBytes){(const uint8_t *)(s),sizeof(s)-1}

static uint8_t buffer[2*1024*1024];
static PSDepotPlan plan;
static PSDepotTransfer transfer;

static PSBytes load(const char *path) {
    FILE *f=fopen(path,"rb");
    assert(f);
    unsigned n=(unsigned)fread(buffer,1,sizeof buffer,f);
    assert(feof(f) && n);
    fclose(f);
    return (PSBytes){buffer,n};
}

static unsigned plainName(PSBytes in,uint8_t *out,unsigned capacity,const void *key) {
    (void)key;
    // The strict decoder must receive only the Base64 bytes of each test blob.
    if (in.n && in.p[0]=='A') {
        if (in.n!=64 && in.n!=128) return 0;
        for (unsigned i=0;i<in.n;i++) if (in.p[i]!='A') return 0;
        memcpy(out,in.n==128 ? "Game\\file000.dat" : "Game\\file001.dat",17);
        return 17;
    }
    assert(in.n<capacity);
    memcpy(out,in.p,in.n);
    out[in.n]=0;
    return in.n+1;
}

static void dummyDigest(const void *data,unsigned n,uint8_t *hash) {
    assert(n==215*(sizeof "Game/file000.dat"+8)+PS_DEPOT_CHUNKS*24);
    assert(!memcmp(data,"Game/file000.dat",sizeof "Game/file000.dat"));
    memset(hash,0,32);
}

static void depot(void) {
    PSBytes input=load("test.manifest");
    assert(!PSDepotParse(&plan,input,0,0)); // Encrypted names need a decoder.
    assert(plan.issue==PS_DEPOT_FILENAME);
    assert(!PSDepotParse(&plan,(PSBytes){buffer,input.n-1},plainName,0));
    assert(plan.issue==PS_DEPOT_FORMAT);
    uint8_t *name=buffer+8;
    while (name<buffer+input.n-16 && memcmp(name,"Game\\file214.dat",16)) ++name;
    assert(name<buffer+input.n-16);
    memcpy(name,"Game\\..\\x214.dat",16);
    assert(!PSDepotParse(&plan,input,plainName,0));
    assert(plan.issue==PS_DEPOT_PATH);
    memcpy(name,"Game\\file214.dat",16);
    uint8_t *wrapped=buffer;
    while (wrapped<buffer+input.n-12 && memcmp(wrapped,"AAAAAAAAAAAA",12)) ++wrapped;
    assert(wrapped<buffer+input.n-12);
    wrapped[5]='!';
    assert(!PSDepotParse(&plan,input,plainName,0) && plan.issue==PS_DEPOT_FILENAME);
    wrapped[5]='A';
    assert(PSDepotParse(&plan,input,plainName,0));
    assert(plan.issue==PS_DEPOT_VALID);
    assert(!PSDepotMatches(&plan,dummyDigest)); // Structural validity alone cannot authorize an install.
    assert(!strcmp(plan.files[0].path,"Game/file000.dat"));
    assert(plan.files[0].size>UINT32_MAX && plan.chunks[plan.files[0].first+9000].offset>UINT32_MAX);
    // Simulate resuming with sparse writes on both sides of missing chunks.
    for (unsigned i=0;i<plan.chunkCount;i+=2) PSDepotMark(&transfer,&plan,i);
    unsigned file,idx[6];
    for (unsigned i=0;i<6;i++) {
        assert(PSDepotNext(&transfer,&plan,&file,idx+i) && !file && (idx[i]&1));
    }
    unsigned index;
    assert(!PSDepotNext(&transfer,&plan,&file,&index) && transfer.pending==6);
    for (unsigned i=6;i>0;i--) {
        PSDepotMark(&transfer,&plan,idx[i-1]);
        PSDepotMark(&transfer,&plan,idx[i-1]);
    }
    assert(!transfer.pending && !PSDepotComplete(&transfer));
    while (PSDepotNext(&transfer,&plan,&file,&index)) {
        assert(index&1);
        assert(index>=plan.files[file].first && index<plan.files[file].first+plan.files[file].count);
        PSDepotMark(&transfer,&plan,index);
    }
    assert(PSDepotComplete(&transfer));
}

static void steam(void) {
    assert(PSDepotHost(BYTES("cache1-sto2.steamcontent.com")));
    assert(!PSDepotHost(BYTES("example.org@cache.steamcontent.com")));
    assert(!PSDepotHost(BYTES("cache.steamcontent.com.example.org")));
    assert(!PSDepotHost(BYTES("cache/other.steamcontent.com")));
    PSClientPackage package;
    char vdf[]="\"bins_win64\" {\n\"file\" \"bins_win64.zip.0123456789abcdef0123456789abcdef01234567\""
        "\"size\" \"7654321\" \"sha2\" \"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\" }";
    assert(PSClientUpdate(BYTES(vdf),&package) && package.size==7654321 && package.sha[31]==239);
    *strstr(vdf,"012345")='/';
    assert(!PSClientUpdate(BYTES(vdf),&package));
    PSZipEntry entry;
    PSBytes zip=load("test.zip");
    assert(!PSZipFind(zip,0,&entry));
    assert(!PSZipFind(zip,"missing",&entry));
    assert(PSZipFind(zip,"steamclient64.dll",&entry) && entry.method==8 && entry.size==7170);
    for (unsigned i=0;i<zip.n;i++) assert(!PSZipFind((PSBytes){buffer,i},"steamclient64.dll",&entry));
    memset(buffer+zip.n-6,0xff,4);
    assert(!PSZipFind(zip,"steamclient64.dll",&entry));
    PSBytes vz=load("test.vz");
    uint8_t out[9*1024];
    assert(PSDepotVZip(vz,out,sizeof out));
    for (unsigned i=0;i<sizeof out;i+=9) assert(!memcmp(out+i,"PeakSouls",9));
    assert(!PSDepotVZip(vz,out,sizeof out-1));
    buffer[vz.n-1]=0;
    assert(!PSDepotVZip(vz,out,sizeof out));
}

int main(void) {
    depot();
    steam();
    return 0;
}
