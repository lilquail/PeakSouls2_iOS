#include "steam_depot.h"
#include "steam_wire.h"
#include <stddef.h>

extern void qsort(void *,size_t,size_t,int (*)(const void *,const void *));
extern void *malloc(size_t);
extern void free(void *);

static uint32_t u32(const uint8_t *p) {
    uint32_t v;
    __builtin_memcpy(&v,p,4);
    return v;
}
static unsigned u16(const uint8_t *p) { return p[0]+256u*p[1]; }
static int equal(Input b,const char *s) {
    return b.n==__builtin_strlen(s) && !__builtin_memcmp(b.p,s,b.n);
}
static int digit(unsigned c) { return c>='0' && c<='9'; }
static int lower(unsigned c) { return c>='a' && c<='z'; }

void PSDepotHex(const uint8_t *p,unsigned n,char *out) {
    static const char digits[]="0123456789abcdef";
    for (unsigned i=0;i<n;++i) {
        *out++=digits[p[i]>>4];
        *out++=digits[p[i]&15];
    }
    *out=0;
}

int PSDepotHost(PSBytes host) {
    const char suffix[]=".steamcontent.com";
    if (!host.p || host.n<sizeof suffix || host.n>96 ||
        __builtin_memcmp(host.p+host.n-(sizeof suffix-1),suffix,sizeof suffix-1)) return 0;
    for (unsigned i=0;i<=host.n-sizeof suffix;i++) {
        unsigned c=host.p[i];
        if (!lower(c) && !digit(c) && c!='-') return 0;
    }
    return 1;
}

// Steam content_manifest.proto, little-endian v5 sections.
static int section(Input *data,uint32_t magic,Input *out) {
    if (data->n<8 || u32(data->p)!=magic) return 0;
    unsigned n=u32(data->p+4);
    if (n>data->n-8) return 0;
    *out=(Input){data->p+8,n};
    data->p+=8+n;
    data->n-=8+n;
    return 1;
}

static int readChunk(Input in,PSDepotChunk *chunk) {
    unsigned seen=0;
    *chunk=(PSDepotChunk){0};
    while (in.n) {
        Field f;
        if (!field(&in,&f)) return 0;
        if (f.key>5) continue;
        if (seen&(1u<<f.key)) return 0;
        seen|=1u<<f.key;
        if (f.key==1) {
            if (f.wire!=2 || f.bytes.n!=20) return 0;
            __builtin_memcpy(chunk->sha,f.bytes.p,20);
        } else if (f.key==2) {
            if (f.wire!=5) return 0;
        } else if (f.wire) return 0;
        else if (f.key==3) chunk->offset=f.value;
        else if (f.key==4) {
            if (f.value>PS_CHUNK_SIZE) return 0;
            chunk->size=(unsigned)f.value;
        } else {
            if (f.value>2*PS_CHUNK_SIZE || f.value<32 || f.value%16) return 0;
            chunk->packed=(unsigned)f.value;
        }
    }
    return (seen&2) && chunk->size && chunk->packed;
}

static int byOffset(const void *a,const void *b) {
    uint64_t x=((const PSDepotChunk *)a)->offset,y=((const PSDepotChunk *)b)->offset;
    return (x>y)-(x<y);
}
static int byPath(const void *a,const void *b) {
    return __builtin_strcmp(((const PSDepotFile *)a)->path,((const PSDepotFile *)b)->path);
}

static int gamePath(char *out,const uint8_t *name,unsigned n) {
    if (n<=5 || __builtin_memcmp(name,"Game",4) || (name[4]!='\\' && name[4]!='/')) return 0;
    unsigned start=0;
    for (unsigned i=0;i<n;i++) {
        unsigned c=name[i];
        if (c=='\\' || c=='/') {
            if (i==start) return 0;
            start=i+1;
            c='/';
        } else if (!lower(c) && !digit(c) && !(c>='A' && c<='Z') && c!='_' &&
                   !(c=='.' && i!=start)) return 0;
        out[i]=(char)c;
    }
    out[n]=0;
    return start<n;
}

static int mapping(PSDepotPlan *plan,Input in,int encrypted,PSDecodeName decode,const void *key) {
    PSDepotFile file={.first=plan->chunkCount};
    Input name={0};
    unsigned flags=0,seen=0;
    while (in.n) {
        Field f;
        if (!field(&in,&f)) return 0;
        if (f.key<=3) {
            if (seen&(1u<<f.key)) return 0;
            seen|=1u<<f.key;
        }
        switch (f.key) {
        case 1:
            if (f.wire!=2 || !f.bytes.n || f.bytes.n>512) return 0;
            name=f.bytes;
            break;
        case 2:
            if (f.wire || f.value>PS_SCHOLAR_BYTES) return 0;
            file.size=f.value;
            break;
        case 3:
            if (f.wire || (f.value && f.value!=64)) return 0;
            flags=(unsigned)f.value;
            break;
        case 6:
            if (f.wire!=2 || plan->chunkCount>=PS_DEPOT_CHUNKS ||
                !readChunk(f.bytes,&plan->chunks[plan->chunkCount])) return 0;
            plan->chunkCount++;
            file.count++;
            break;
        case 7: if (f.wire!=2 || f.bytes.n) return 0; break; // No links.
        }
    }
    if (flags==64) return !file.count && !file.size; // Create parents from checked file paths only.
    if (!name.p || !file.count || plan->fileCount>=PS_DEPOT_FILES) return 0;
    uint8_t plain[128];
    if (encrypted) {
        plan->issue=PS_DEPOT_FILENAME;
        if (!decode) return 0;
        // Steam's network manifest uses line-wrapped Base64. The desktop
        // cache has already decoded these names. Keep the Base64 decoder
        // strict for everything except the wire format's CR and LF.
        uint8_t encoded[512];
        unsigned used=0;
        for (unsigned i=0;i<name.n;i++) {
            uint8_t c=name.p[i];
            if (c!='\r' && c!='\n') encoded[used++]=c;
        }
        if (!used) return 0;
        unsigned n=decode((PSBytes){encoded,used},plain,sizeof plain,key);
        if (!n || n>sizeof plain) return 0;
        while (n && !plain[n-1]) --n;
        name=(Input){plain,n};
    }
    plan->issue=PS_DEPOT_PATH;
    if (name.n>=sizeof file.path || !gamePath(file.path,name.p,name.n)) return 0;
    plan->issue=PS_DEPOT_MAPPING;
    PSDepotChunk *chunks=plan->chunks+file.first;
    qsort(chunks,file.count,sizeof *chunks,byOffset);
    uint64_t offset=0;
    for (unsigned i=0;i<file.count;i++) {
        if (chunks[i].offset!=offset) return 0;
        offset+=chunks[i].size;
    }
    if (file.size!=offset) return 0;
    plan->files[plan->fileCount++]=file;
    return 1;
}

int PSDepotParse(PSDepotPlan *plan,PSBytes data,PSDecodeName decode,const void *key) {
    plan->fileCount=plan->chunkCount=0;
    plan->issue=PS_DEPOT_FORMAT;
    Input in={data.p,data.n},payload,meta,sig;
    if (!data.p || data.n>2*1024*1024 || !section(&in,0x71f617d0,&payload) ||
        !section(&in,0x1f4812be,&meta) || !section(&in,0x1b81b817,&sig) ||
        in.n!=4 || u32(in.p)!=0x32c415ab) return 0;
    uint64_t values[6]={0};
    unsigned seen=0;
    while (meta.n) {
        Field f;
        if (!field(&meta,&f)) return 0;
        if (f.key>5) continue;
        if (f.wire || (seen&(1u<<f.key))) return 0;
        seen|=1u<<f.key;
        values[f.key]=f.value;
    }
    plan->issue=PS_DEPOT_VERSION;
    if (values[1]!=PS_SCHOLAR_DEPOT || values[2]!=PS_SCHOLAR_MANIFEST ||
        values[4]>1 || values[5]!=PS_SCHOLAR_BYTES) return 0;
    plan->issue=PS_DEPOT_MAPPING;
    while (payload.n) {
        Field f;
        if (!field(&payload,&f) || f.key!=1 || f.wire!=2 ||
            !mapping(plan,f.bytes,(int)values[4],decode,key)) return 0;
    }
    plan->issue=PS_DEPOT_LAYOUT;
    if (plan->fileCount!=PS_DEPOT_FILES || plan->chunkCount!=PS_DEPOT_CHUNKS) return 0;
    qsort(plan->files,plan->fileCount,sizeof *plan->files,byPath);
    uint64_t total=0;
    for (unsigned i=0;i<plan->fileCount;i++) {
        if (i && !byPath(plan->files+i-1,plan->files+i)) return 0;
        total+=plan->files[i].size;
    }
    if (total!=PS_SCHOLAR_BYTES) return 0;
    plan->issue=PS_DEPOT_VALID;
    return 1;
}

// Pin the exact install independently of filename encryption and wire order.
// SHA-256 over sorted path + NUL, LE64 file size, then each chunk's SHA-1
// and LE32 size in offset order. No game files or Steam secrets in the IPA.
int PSDepotMatches(const PSDepotPlan *plan,PSDigest sha256) {
    static const char expected[]="da15f571cd350d032ccd41a2d09018df5731a60d00d70af9daa16f463f83ac37";
    if (plan->fileCount!=PS_DEPOT_FILES || plan->chunkCount!=PS_DEPOT_CHUNKS) return 0;
    uint8_t *bytes=malloc(sizeof *plan);
    if (!bytes) return 0;
    uint8_t *p=bytes,digest[32];
    for (unsigned i=0;i<plan->fileCount;i++) {
        const PSDepotFile *f=plan->files+i;
        size_t n=__builtin_strlen(f->path)+1;
        __builtin_memcpy(p,f->path,n); p+=n;
        __builtin_memcpy(p,&f->size,8); p+=8;
        for (unsigned j=0;j<f->count;j++) {
            const PSDepotChunk *chunk=plan->chunks+f->first+j;
            __builtin_memcpy(p,chunk->sha,20); p+=20;
            __builtin_memcpy(p,&chunk->size,4); p+=4;
        }
    }
    sha256(bytes,(unsigned)(p-bytes),digest);
    free(bytes);
    char hex[65];
    PSDepotHex(digest,32,hex);
    return !__builtin_memcmp(hex,expected,64);
}

enum { MISSING, REQUESTED, VERIFIED };
void PSDepotMark(PSDepotTransfer *t,const PSDepotPlan *plan,unsigned index) {
    if (index>=plan->chunkCount || t->state[index]==VERIFIED) return;
    if (t->state[index]==REQUESTED) --t->pending;
    t->state[index]=VERIFIED;
    t->completed+=plan->chunks[index].size;
}

int PSDepotNext(PSDepotTransfer *t,const PSDepotPlan *plan,unsigned *file,unsigned *index) {
    while (t->pending<6 && t->file<plan->fileCount) {
        const PSDepotFile *f=plan->files+t->file;
        if (t->next==f->count) { ++t->file; t->next=0; continue; }
        unsigned i=f->first+t->next++;
        if (t->state[i]!=MISSING) continue;
        t->state[i]=REQUESTED;
        ++t->pending;
        *file=t->file;
        *index=i;
        return 1;
    }
    return 0;
}

int PSDepotComplete(const PSDepotTransfer *t) {
    return !t->pending && t->completed==PS_SCHOLAR_BYTES;
}

// Read the single flat bins_win64 section of Valve's client update VDF.
static void skipSpace(Input *p) {
    while (p->n && (*p->p==' ' || *p->p=='\t' || *p->p=='\r' || *p->p=='\n')) { p->p++; p->n--; }
}
static int quoted(Input *p,Input *value) {
    skipSpace(p);
    if (p->n<2 || *p->p!='"') return 0;
    unsigned end=1;
    while (end<p->n && p->p[end]!='"') ++end;
    if (end>=p->n) return 0;
    *value=(Input){p->p+1,end-1};
    p->p+=end+1;
    p->n-=end+1;
    return 1;
}
static int hex(unsigned c) {
    return digit(c) ? (int)c-'0' : c>='a' && c<='f' ? (int)c-'a'+10 : -1;
}
int PSClientUpdate(PSBytes data,PSClientPackage *pkg) {
    const char sectionName[]="\"bins_win64\"",prefix[]="bins_win64.zip.";
    if (!data.p || data.n>65536) return 0;
    Input p={data.p,data.n};
    while (p.n>=sizeof sectionName && __builtin_memcmp(p.p,sectionName,sizeof sectionName-1)) {
        ++p.p; --p.n;
    }
    if (p.n<sizeof sectionName) return 0;
    p.p+=sizeof sectionName-1;
    p.n-=sizeof sectionName-1;
    skipSpace(&p);
    if (!p.n || *p.p!='{') return 0;
    p.p++; p.n--;
    *pkg=(PSClientPackage){0};
    unsigned seen=0;
    for (;;) {
        skipSpace(&p);
        if (p.n && *p.p=='}') return seen==7 && pkg->size>4096;
        Input k,v;
        if (!quoted(&p,&k) || !quoted(&p,&v)) return 0;
        if (equal(k,"file")) {
            if ((seen&1) || v.n!=sizeof prefix-1+40 || __builtin_memcmp(v.p,prefix,sizeof prefix-1)) return 0;
            for (unsigned i=sizeof prefix-1;i<v.n;i++) if (hex(v.p[i])<0) return 0;
            __builtin_memcpy(pkg->file,v.p,v.n);
            seen|=1;
        } else if (equal(k,"size")) {
            if ((seen&2) || v.n>9) return 0;
            for (unsigned i=0;i<v.n;i++) {
                if (!digit(v.p[i])) return 0;
                pkg->size=pkg->size*10+v.p[i]-'0';
            }
            if (pkg->size>128*1024*1024) return 0;
            seen|=2;
        } else if (equal(k,"sha2")) {
            if ((seen&4) || v.n!=64) return 0;
            for (unsigned i=0;i<32;i++) {
                int a=hex(v.p[i*2]),b=hex(v.p[i*2+1]);
                if (a<0 || b<0) return 0;
                pkg->sha[i]=(uint8_t)(a*16+b);
            }
            seen|=4;
        }
    }
}

// Bounded, single-disk ZIP32. Read lengths from the central directory so
// local entries using trailing data descriptors work too.
int PSZipFind(PSBytes zip,const char *name,PSZipEntry *entry) {
    if (!zip.p || zip.n<22) return 0;
    const uint8_t *end=zip.p+zip.n-22;
    if (u32(end)!=0x06054b50 || u32(end+4) || u16(end+20)) return 0;
    unsigned count=u16(end+10),pos=u32(end+16);
    if (count!=u16(end+8) || (!name && count!=1) || count>1024 ||
        pos>zip.n-22 || u32(end+12)!=zip.n-22-pos) return 0;
    unsigned central=pos;
    int found=0;
    for (unsigned i=0;i<count;i++) {
        if (zip.n-22-pos<46) return 0;
        const uint8_t *row=zip.p+pos;
        unsigned n=u16(row+28),length=46+n+u16(row+30)+u16(row+32);
        if (u32(row)!=0x02014b50 || length>zip.n-22-pos) return 0;
        pos+=length;
        if (name && !equal((Input){row+46,n},name)) continue;
        unsigned offset=u32(row+42),packed=u32(row+20),size=u32(row+24),method=u16(row+10);
        if (found || (u16(row+8)&1) || (method && method!=8) || !size ||
            (!method && packed!=size) || offset>central || central-offset<30) return 0;
        const uint8_t *local=zip.p+offset;
        unsigned header=30+n+u16(local+28);
        if (u32(local)!=0x04034b50 || u16(local+8)!=method || u16(local+26)!=n ||
            header>central-offset || __builtin_memcmp(local+30,row+46,n) ||
            packed>central-offset-header) return 0;
        *entry=(PSZipEntry){{local+header,packed},size,method};
        found=1;
    }
    return found && pos==zip.n-22;
}
