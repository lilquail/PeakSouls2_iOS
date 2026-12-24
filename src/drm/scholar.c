// All PE images are data. The controls have separate ARM64 entries.
#include "entry.h"
#include "winmodule.h"

static uint32_t word(const uint8_t *p) {
    return p[0] | ((uint32_t)p[1]<<8);
}
static uint32_t dword(const uint8_t *p) {
    return word(p) | (word(p+2)<<16);
}
static void store32(uint8_t *p, uint32_t v) {
    for (unsigned i=0;i<4;i++) p[i]=(uint8_t)(v>>(i*8));
}
static int inside(uint32_t address, uint32_t length, uint32_t start, uint32_t size) {
    return address>=start && length<=size && address-start<=size-length;
}
static int backed(const PSImagePlan *plan, uint32_t address, uint32_t length) {
    for (unsigned i=0;i<plan->count;i++) {
        const PSImageRegion *s=&plan->region[i];
        if (inside(address,length,s->address,s->bytes)) return 1;
    }
    return 0;
}

enum { PE_GENERAL, PE_DATA_DLL };
static int describe(PSImagePlan *plan, const uint8_t *p, unsigned bytes, uint64_t fileSize, int library) {
    if (bytes<64 || bytes>fileSize || fileSize>UINT32_MAX || word(p)!=0x5a4d) return 0;
    unsigned off=dword(p+60);
    if (off<64 || !inside(off,24+240,0,bytes)) return 0;
    const uint8_t *pe=p+off, *opt=pe+24, *dirs=opt+112;
    unsigned count=word(pe+6),headers=dword(opt+60),imageBytes=dword(opt+56);
    if (dword(pe)!=0x4550 || word(pe+4)!=0x8664 || word(pe+20)!=240 ||
        word(opt)!=0x20b || dword(opt+108)!=16 || dword(opt+32)!=4096 ||
        !count || count>PS_IMAGE_SECTIONS || headers>bytes || headers>imageBytes ||
        !inside(off+24+240,40*count,0,headers) ||
        imageBytes>PS_IMAGE_BYTES) return 0;
    unsigned lastFile=headers,lastEnd=headers,entry=dword(opt+16);
    int entryInCode=0;
    plan->base=dword(opt+24) | ((uint64_t)dword(opt+28)<<32);
    plan->entry=entry;
    plan->headers=headers;
    plan->count=count;
    plan->imageBytes=imageBytes;
    plan->tail=0;
    for (unsigned i=0;i<count;i++) {
        const uint8_t *s=opt+240+40*i;
        uint32_t size=dword(s+8),address=dword(s+12),raw=dword(s+16),file=dword(s+20);
        if (!size || !raw || file<lastFile || (uint64_t)file+raw>fileSize ||
            address<lastEnd || (address&4095) || (uint64_t)address+size>imageBytes)
            return 0;
        lastFile=file+raw;
        lastEnd=address+size;
        unsigned n=raw<size ? raw : size;
        plan->region[i]=(PSImageRegion){file,address,n,size,dword(s+36)};
        plan->tail+=size-n;
        if ((dword(s+36)&0x20000000) && inside(entry,1,address,n)) entryInCode=1;
    }
    unsigned descriptors=dword(dirs+12);
    if (descriptors<40 || descriptors>340u || descriptors%20) return 0;
    plan->descriptors=descriptors ? descriptors/20-1 : 0;
    plan->reloc=dword(dirs+5*8);
    plan->relocBytes=dword(dirs+5*8+4);
    plan->iat=dword(dirs+12*8);
    plan->iatBytes=dword(dirs+12*8+4);
    plan->imports=dword(dirs+8);
    plan->records=dword(dirs+3*8+4)/12;
    if (!entryInCode || plan->base>UINT64_MAX-imageBytes || plan->relocBytes<8 ||
        plan->relocBytes>PS_GAME_RELOCS ||
        !backed(plan,plan->reloc,plan->relocBytes)) return 0;
    if (library) {
        if (!(word(pe+22)&0x2000) ||
            dword(dirs+72) || dword(dirs+76) || dword(dirs+104) || dword(dirs+108) ||
            dword(dirs+4)<40 ||
            !backed(plan,dword(dirs),dword(dirs+4))) return 0;
        if (!descriptors) return !plan->imports && !plan->iat && !plan->iatBytes;
    }
    return plan->iatBytes>=16 && plan->iatBytes<=PS_GAME_IAT && !(plan->iatBytes&7) &&
           backed(plan,plan->imports,descriptors) &&
           backed(plan,plan->iat,plan->iatBytes);
}

int PSImageDescribe(PSImagePlan *plan, const uint8_t *p, unsigned bytes, uint64_t fileSize) {
    return describe(plan,p,bytes,fileSize,PE_GENERAL);
}

// Only complete ranges inside one data section are eligible. Use the
// section's virtual size, never file padding or the gap before the next page.
uint8_t *PSImageAccess(const PSImageMemory *memory, uint64_t address, unsigned bytes, unsigned access) {
    if (!memory || !memory->plan || !memory->data || !bytes || access>PS_IMAGE_WRITE) return 0;
    const PSImagePlan *plan=memory->plan;
    if (memory->capacity!=plan->imageBytes || memory->base>UINT64_MAX-memory->capacity ||
        address<memory->base || address-memory->base>=memory->capacity) return 0;
    uint32_t rva=(uint32_t)(address-memory->base);
    if (bytes>memory->capacity-rva) return 0;
    uint32_t permission=access==PS_IMAGE_WRITE ? 0x80000000u : 0x40000000u;
    for (unsigned i=0;i<plan->count;i++) {
        const PSImageRegion *section=&plan->region[i];
        if (!inside(rva,bytes,section->address,section->size)) continue;
        if ((section->flags&0x20000000u) || !(section->flags&permission)) return 0;
        return memory->data+rva;
    }
    return 0;
}

int PSGamePlan(PSImagePlan *plan, const uint8_t *p, unsigned bytes, uint64_t fileSize) {
    PSGameLayout layout;
    return PSGameHeader(&layout,p,bytes,fileSize) && PSImageDescribe(plan,p,bytes,fileSize) &&
           plan->base==0x140000000ULL && plan->count==PS_IMAGE_SECTIONS &&
           plan->headers==PS_IMAGE_HEADERS && plan->imageBytes==PS_IMAGE_BYTES &&
           plan->descriptors==16 && plan->tail==2681328 && plan->records==layout.records;
}

int PSGameMap(const PSImagePlan *plan, uint8_t *image, unsigned capacity,
              PSImageResult *result, int fd, PSImageRead readAt) {
    if (capacity!=plan->imageBytes || !readAt(fd,0,image,plan->headers)) return 0;
    result->sections=0;
    for (unsigned i=0;i<plan->count;i++) {
        const PSImageRegion *s=&plan->region[i];
        if (s->bytes>s->size || !inside(s->address,s->size,0,capacity) ||
            !readAt(fd,s->file,image+s->address,s->bytes)) return 0;
        ++result->sections;
    }
    return 1;
}

int PSGameRelocate(const PSImagePlan *plan, uint8_t *image, PSImageResult *result, PSGameLayout *layout) {
    if (result->sections!=PS_IMAGE_SECTIONS || result->fixed) return 0;
    layout->records=plan->records;
    const uint8_t *table=image+plan->reloc;
    // Validate the entire block stream before using any block lengths.
    if (!PSGameTables(layout,table,PS_GAME_RELOCS,image+plan->iat,PS_GAME_IAT)) return 0;
    return PSImageRebase(plan,image,result,plan->base+(1ULL<<32)) && result->fixed==layout->pointers;
}

int PSImageRebase(const PSImagePlan *plan, uint8_t *image, PSImageResult *result, uint64_t base) {
    if (result->sections!=plan->count || result->fixed || base>UINT64_MAX-plan->imageBytes) return 0;
    const uint8_t *table=image+plan->reloc;
    uint32_t next=0,section=0;
    for (unsigned pos=0;pos<plan->relocBytes;) {
        if (plan->relocBytes-pos<8) return 0;
        uint32_t page=dword(table+pos),size=dword(table+pos+4);
        if ((page&4095) || page>=plan->imageBytes || size<8 || (size&3) || size>plan->relocBytes-pos)
            return 0;
        for (unsigned i=pos+8;i<pos+size;i+=2) {
            uint32_t item=word(table+i);
            if (!(item>>12)) continue;
            if ((item>>12)!=10) return 0;
            uint32_t slot=page+(item&4095);
            // This build's DIR64 slots are ordered. Reject duplicates, gaps,
            // straddles and self-modification of the relocation table.
            if (slot<next || (slot<plan->reloc+plan->relocBytes && slot+8>plan->reloc)) return 0;
            while (section<plan->count && slot>=plan->region[section].address+plan->region[section].size)
                ++section;
            if (section==plan->count ||
                !inside(slot,8,plan->region[section].address,plan->region[section].size)) return 0;
            uint64_t original=dword(image+slot) | ((uint64_t)dword(image+slot+4)<<32);
            uint64_t value=original+(base-plan->base);
            store32(image+slot,(uint32_t)value);
            store32(image+slot+4,(uint32_t)(value>>32));
            ++result->fixed;
            next=slot+8;
        }
        pos+=size;
    }
    return 1;
}

// The build verifies this name table against the final Mach-O symbol table.
// Recognizing an import never installs a function pointer in the guest IAT.
static const struct { char dll[32], api[64]; } handlers[]={
#include "handlers.inc"
};

static int stringLength(const PSImagePlan *plan,const uint8_t *image,unsigned rva,unsigned limit) {
    if (rva>=plan->imageBytes) return 0;
    for (unsigned i=0;i<limit && i<plan->imageBytes-rva;i++) {
        unsigned ch=image[rva+i];
        if (!ch) return backed(plan,rva,i+1) ? (int)i : 0;
        if (ch<32 || ch>126) break;
    }
    return 0;
}
static int equal(const uint8_t *value,const char *name,int fold) {
    for (unsigned i=0;;i++) {
        unsigned v=value[i];
        if (fold && v>='A' && v<='Z') v+='a'-'A';
        unsigned n=(unsigned)name[i];
        if (fold && n>='A' && n<='Z') n+='a'-'A';
        if (v!=n) return 0;
        if (!v) return 1;
    }
}

int PSGameImports(const PSImagePlan *plan, const uint8_t *image, PSImageResult *result) {
    return result->fixed==95733 && PSImageScan(plan,image,result,0,0) && result->imports==408;
}

static int importTables(const PSImagePlan *plan, const uint8_t *image, PSImageResult *result,
                       PSImageBinding *bindings, unsigned capacity, unsigned *modules, int padded) {
    if (result->sections!=plan->count || result->imports) return 0;
    result->moduleSlot=result->ansiSlot=result->procSlot=result->librarySlot=0;
    const uint8_t *descriptors=image+plan->imports;
    unsigned starts[32],stops[32];
    if (plan->descriptors>32) return 0;
    for (unsigned i=0;i<20;i++) if (descriptors[20*plan->descriptors+i]) return 0;
    for (unsigned i=0;i<plan->descriptors;++i) {
        const uint8_t *d=descriptors+i*20;
        unsigned lookup=dword(d),name=dword(d+12),slot=dword(d+16);
        if (!stringLength(plan,image,name,64) || !lookup || !inside(slot,8,plan->iat,plan->iatBytes) ||
            ((slot-plan->iat)&7)) return 0;
        const uint8_t *dll=image+name;
        int kernel=equal(dll,"kernel32.dll",1);
        int steam=equal(dll,"steam_api64.dll",1);
        int audio=equal(dll,"fmodex64.dll",1) || equal(dll,"fmod_event64.dll",1);
        starts[i]=slot;
        for (;;lookup+=8,slot+=8) {
            if (!backed(plan,lookup,8) || !inside(slot,8,plan->iat,plan->iatBytes)) return 0;
            uint32_t lo=dword(image+lookup),hi=dword(image+lookup+4);
            if (lo!=dword(image+slot) || hi!=dword(image+slot+4)) return 0;
            if (!(lo|hi)) break;
            unsigned match=0;
            if (hi==0x80000000 && lo<=65535) ++result->ordinals;
            else {
                if (hi || lo>=plan->imageBytes-2 || !stringLength(plan,image,lo+2,256)) return 0;
                if (kernel) {
                    const uint8_t *api=image+lo+2;
                    if (equal(api,"GetModuleHandleW",0)) result->moduleSlot=slot;
                    else if (equal(api,"GetModuleHandleA",0)) result->ansiSlot=slot;
                    else if (equal(api,"GetProcAddress",0)) result->procSlot=slot;
                    else if (equal(api,"LoadLibraryA",0)) result->librarySlot=slot;
                }
                for (unsigned j=0;j<sizeof handlers/sizeof *handlers;j++) {
                    if (equal(dll,handlers[j].dll,1) && equal(image+lo+2,handlers[j].api,0)) {
                        match=j+1;
                        break;
                    }
                }
            }
            if (bindings) {
                if (result->imports>=capacity) return 0;
                if (modules) modules[result->imports]=name;
                bindings[result->imports]=(PSImageBinding){slot,match};
            }
            if (++result->imports>408) return 0;
            if (match) ++result->matched;
            else if (steam) ++result->steam;
            else if (audio) ++result->audio;
            else ++result->windows;
        }
        stops[i]=slot+8;
        if (starts[i]==slot) return 0;
        for (unsigned j=0;j<i;j++)
            if (starts[i]<stops[j] && starts[j]<stops[i]) return 0;
    }
    if ((result->imports+plan->descriptors)*8==plan->iatBytes) return 1;
    // Some UI providers leave zero-filled alignment gaps between thunks.
    // The descriptor ranges above must still be disjoint and terminated.
    if (!padded) return 0;
    for (unsigned r=plan->iat;r<plan->iat+plan->iatBytes;r+=8) {
        unsigned i=0;
        while (i<plan->descriptors && (r<starts[i] || r>=stops[i])) ++i;
        if (i==plan->descriptors && (dword(image+r) || dword(image+r+4))) return 0;
    }
    return 1;
}

static int scanImports(const PSImagePlan *plan,const uint8_t *image,PSImageResult *result,
                       PSImageBinding *bindings,unsigned capacity,unsigned *modules) {
    return importTables(plan,image,result,bindings,capacity,modules,0);
}

int PSImageScan(const PSImagePlan *plan,const uint8_t *image,PSImageResult *result,
                PSImageBinding *bindings,unsigned capacity) {
    return scanImports(plan,image,result,bindings,capacity,0);
}

static int codeTarget(const PSImagePlan *p,unsigned rva) {
    for (unsigned i=0;i<p->count;i++) {
        const PSImageRegion *s=p->region+i;
        if (inside(rva,1,s->address,s->bytes)) return (s->flags&0xa0000000u)==0x20000000u;
    }
    return 0;
}

// Test 40. Only these adjacent libraries are inputs. Guest import strings
// never become file paths, host pointers or executable code.
enum { GAME, STEAM_API, FMOD_EVENT, FMOD_EX, GROUP_SLOTS=PS_GROUP_LOCAL+PS_GROUP_SYSTEM };
static const struct {
    char name[24];
    unsigned fileBytes, imageBytes, fixups, slots, exports;
    uint64_t preferred;
} groupFiles[PS_GROUP_IMAGES]={
    {"darksoulsii.exe",28200992,PS_IMAGE_BYTES,95733,408,0,0x140000000ULL},
    {"steam_api64.dll",119720,135168,311,84,57,0x3b400000ULL},
    {"fmod_event64.dll",513536,540672,1741,219,492,0x180000000ULL},
    {"fmodex64.dll",1555968,1859584,2644,167,705,0x180000000ULL},
};
typedef struct {
    uint8_t *slot;
    uint64_t original, target;
} GroupSlot;

typedef struct {
    PSImageMemory images[PS_GROUP_IMAGES];
    PSImagePlan plans[3];
    unsigned fixups[3];
    PSImageBinding bindings[408];
    unsigned modules[408];
    GroupSlot slots[GROUP_SLOTS];
    unsigned char exUsers[705];
    uint8_t libraries[135168+540672+1859584];
} GroupWork;

unsigned PSGroupSize(void) { return sizeof(GroupWork); }

int PSGroupRead(void *workspace,unsigned index,int fd,uint64_t size,PSImageRead readAt) {
    if (!workspace || !index || index>=PS_GROUP_IMAGES || size!=groupFiles[index].fileBytes) return 0;
    GroupWork *w=workspace;
    PSImageMemory *v=w->images+index;
    uint8_t header[PS_GAME_PAGE];
    PSImagePlan *p=w->plans+index-1;
    if (v->data || !readAt(fd,0,header,sizeof header) ||
        !describe(p,header,sizeof header,size,PE_DATA_DLL) || p->base!=groupFiles[index].preferred ||
        p->imageBytes!=groupFiles[index].imageBytes) return 0;
    uint8_t *image=w->libraries;
    for (unsigned i=1;i<index;i++) image+=groupFiles[i].imageBytes;
    PSImageResult result={0};
    uint64_t base=p->base+((index==FMOD_EX ? 2ULL : 1ULL)<<32);
    if (!PSGameMap(p,image,p->imageBytes,&result,fd,readAt)) return 0;
    // The coordinated stream may have changed between the two header reads.
    for (unsigned i=0;i<p->headers;i++) if (image[i]!=header[i]) return 0;
    if (!PSImageRebase(p,image,&result,base) || result.fixed!=groupFiles[index].fixups) return 0;
    w->fixups[index-1]=result.fixed;
    *v=(PSImageMemory){p,image,base,p->imageBytes};
    return 1;
}

typedef struct {
    unsigned start,size,addresses,strings,indices,count;
} GroupExports;

static int nameOrder(const uint8_t *a,const uint8_t *b) {
    while (*a && *a==*b) { ++a; ++b; }
    return (int)*a-(int)*b;
}

static int namedExports(const PSImageMemory *v,const char *library,unsigned expected,GroupExports *out) {
    const PSImagePlan *p=v->plan;
    const uint8_t *data=v->data;
    const uint8_t *dirs=data+dword(data+60)+24+112;
    unsigned start=dword(dirs),size=dword(dirs+4);
    if (size<40 || !backed(p,start,size)) return 0;
    const uint8_t *d=data+start;
    unsigned name=dword(d+12),n=dword(d+24);
    unsigned a=dword(d+28),s=dword(d+32),o=dword(d+36);
    if (!stringLength(p,data,name,64) || !equal(data+name,library,1) ||
        !n || n>4096 || (expected && n!=expected) || dword(d+20)!=n ||
        !backed(p,a,n*4) || !backed(p,s,n*4) || !backed(p,o,n*2)) return 0;
    const uint8_t *previous=0;
    for (unsigned i=0;i<n;i++) {
        unsigned r=dword(data+s+4*i);
        if (!stringLength(p,data,r,256) || word(data+o+2*i)>=n ||
            (previous && nameOrder(previous,data+r)>=0)) return 0;
        previous=data+r;
    }
    *out=(GroupExports){start,size,a,s,o,n};
    return 1;
}

static int groupExports(const PSImageMemory *v,unsigned index,GroupExports *out) {
    return namedExports(v,groupFiles[index].name,groupFiles[index].exports,out);
}

static unsigned findTarget(const PSImageMemory *v,const GroupExports *e,const uint8_t *name,
                           unsigned *symbol,int *data) {
    unsigned lo=0,hi=e->count;
    while (lo<hi) {
        unsigned mid=lo+(hi-lo)/2;
        int order=nameOrder(name,v->data+dword(v->data+e->strings+4*mid));
        if (order<0) hi=mid;
        else if (order>0) lo=mid+1;
        else {
            unsigned ordinal=word(v->data+e->indices+2*mid);
            unsigned rva=dword(v->data+e->addresses+4*ordinal);
            if (!rva || inside(rva,1,e->start,e->size)) return 0;
            if (!codeTarget(v->plan,rva)) {
                if (!data || !PSImageAccess(v,v->base+rva,1,PS_IMAGE_READ)) return 0;
                *data=1;
            }
            *symbol=mid;
            return rva;
        }
    }
    return 0;
}

static unsigned groupTarget(const PSImageMemory *v,const GroupExports *e,const uint8_t *name,
                            unsigned *symbol) {
    return findTarget(v,e,name,symbol,0);
}

int PSGroupPresence(void *workspace,PSGuestState *cpu,PSPresence *s) {
    if (!workspace || !cpu || !s) return 0;
    GroupWork *w=workspace;
    const PSImageMemory *v=w->images+STEAM_API;
    GroupExports exports;
    if (!v->data || !groupExports(v,STEAM_API,&exports)) return 0;
    unsigned symbol;
    unsigned entry=groupTarget(v,&exports,(const uint8_t *)"SteamAPI_IsSteamRunning",&symbol);
    PSImageResult scan={.sections=v->plan->count};
    if (!entry || !scanImports(v->plan,v->data,&scan,w->bindings,408,w->modules)) return 0;
    PSPresenceSlots slots={0};
    for (unsigned i=0;i<scan.imports;i++) {
        unsigned slot=w->bindings[i].slot;
        if (dword(v->data+slot+4)) continue;
        const uint8_t *module=v->data+w->modules[i],*api=v->data+dword(v->data+slot)+2;
        if (equal(module,"advapi32.dll",1) && equal(api,"RegOpenKeyExA",0)) slots.key=slot;
        if (equal(module,"kernel32.dll",1) && equal(api,"OpenProcess",0)) slots.process=slot;
    }
    return slots.key && slots.process && PSCheckPresence(v,entry,&slots,cpu,s);
}

static int windowsProvider(const uint8_t *module) {
    static const char names[][24]={"kernel32.dll","winmm.dll","ws2_32.dll","user32.dll",
        "advapi32.dll","shell32.dll","dxgi.dll","ole32.dll","oleaut32.dll","d3d11.dll",
        "dinput8.dll","xinput1_3.dll","wsock32.dll","msacm32.dll"};
    for (unsigned i=0;i<sizeof names/sizeof *names;i++) if (equal(module,names[i],1)) return 1;
    return 0;
}

static uint64_t slotValue(const uint8_t *p) {
    return dword(p) | ((uint64_t)dword(p+4)<<32);
}

static void setSlot(uint8_t *p,uint64_t value) {
    store32(p,(uint32_t)value);
    store32(p+4,(uint32_t)(value>>32));
}

// Observe the published tables in the linked ARM64 check. Only the two
// FMOD mappings are visible to the interpreter. Roll back on every exit.
__attribute__((noinline)) static int verifyGroup(GroupWork *w,PSGroupStats *s,PSGuestState *cpu,
                                                 PSFmodTargets *t,const uint8_t *create,const uint8_t *debug) {
    unsigned hits=0,untouched=0,restored=0;
    for (unsigned i=0;i<GROUP_SLOTS;i++) {
        GroupSlot *x=w->slots+i;
        if (x->target) hits+=slotValue(x->slot)==x->target;
        else untouched+=slotValue(x->slot)==x->original;
    }
    int linked=hits==PS_GROUP_LOCAL && untouched==PS_GROUP_SYSTEM;
    int ok=0;
    if (linked) {
        t->create=slotValue(create);
        t->debug=slotValue(debug);
        ok=PSCheckFmod(w->images+FMOD_EVENT,t,cpu,s);
    }
    for (unsigned i=0;i<GROUP_SLOTS;i++) {
        GroupSlot *x=w->slots+i;
        if (x->target) setSlot(x->slot,x->original);
        restored+=slotValue(x->slot)==x->original;
    }
    s->bound+=hits;
    s->restored+=restored;
    s->system=untouched;
    if (!linked || restored!=GROUP_SLOTS) return 0;
    if (!ok) s->step=8;
    return ok;
}

static int bindGroup(GroupWork *w,PSGroupStats *s,PSGuestState *cpu) {
    PSFmodTargets t={0};
    const uint8_t *create=0,*debug=0;
    GroupExports providers[PS_GROUP_IMAGES];
    s->step=2;
    for (unsigned i=0;i<PS_GROUP_IMAGES;i++) {
        const PSImageMemory *v=w->images+i;
        s->file=i;
        if (!v->data || !v->plan || v->capacity!=groupFiles[i].imageBytes ||
            v->base>PS_KERNEL_BASE-v->capacity || (i && !groupExports(v,i,providers+i))) return 0;
        for (unsigned j=0;j<i;j++) {
            const PSImageMemory *other=w->images+j;
            if (v->base<other->base+other->capacity && other->base<v->base+v->capacity) return 0;
        }
    }
    s->imports=s->shared=s->steam=s->event=s->audio=s->viaEvent=0;
    for (unsigned i=0;i<sizeof w->exUsers;i++) w->exUsers[i]=0;
    for (unsigned i=0;i<PS_GROUP_IMAGES;i++) {
        const PSImageMemory *v=w->images+i;
        PSImageResult scan={0};
        scan.sections=v->plan->count;
        s->file=i;
        s->step=3;
        if (!scanImports(v->plan,v->data,&scan,w->bindings,408,w->modules) ||
            scan.imports!=groupFiles[i].slots) return 0;
        s->step=4;
        for (unsigned j=0;j<scan.imports;j++) {
            const uint8_t *module=v->data+w->modules[j];
            GroupSlot *x=w->slots+s->imports++;
            x->slot=v->data+w->bindings[j].slot;
            x->original=slotValue(x->slot);
            x->target=0;
            unsigned dest=1;
            while (dest<PS_GROUP_IMAGES && !equal(module,groupFiles[dest].name,1)) ++dest;
            if (dest==PS_GROUP_IMAGES) {
                if (!windowsProvider(module)) return 0;
                if (i==FMOD_EVENT && equal(module,"kernel32.dll",1) && x->original<=UINT32_MAX &&
                    equal(v->data+x->original+2,"InitializeCriticalSection",0))
                    t.lockSlot=v->base+w->bindings[j].slot;
                continue;
            }
            if ((i!=GAME && !(i==FMOD_EVENT && dest==FMOD_EX)) || x->original>UINT32_MAX)
                return 0;
            unsigned symbol;
            const PSImageMemory *provider=w->images+dest;
            unsigned rva=groupTarget(provider,providers+dest,v->data+x->original+2,&symbol);
            if (!rva) return 0;
            x->target=provider->base+rva;
            const uint8_t *api=v->data+x->original+2;
            if (i==GAME && dest==FMOD_EVENT && equal(api,"FMOD_EventSystem_Create",0)) create=x->slot;
            if (i==GAME && dest==FMOD_EX && equal(api,"FMOD_Debug_SetLevel",0)) debug=x->slot;
            if (i==FMOD_EVENT && equal(api,"?getGlobals@SystemI@FMOD@@SA?AW4FMOD_RESULT@@PEAPEAVGlobal@2@@Z",0)) {
                t.globalsSlot=v->base+w->bindings[j].slot;
                t.globals=x->target;
            }
            if (dest==STEAM_API) ++s->steam;
            else if (dest==FMOD_EVENT) ++s->event;
            else {
                if (i==GAME) ++s->audio;
                else ++s->viaEvent;
                unsigned bit=i==GAME ? 1 : 2;
                if (w->exUsers[symbol]&bit) return 0;
                w->exUsers[symbol]|=bit;
                if (w->exUsers[symbol]==3) ++s->shared;
            }
        }
    }
    s->file=0;
    s->step=5;
    if (s->imports!=GROUP_SLOTS || s->steam!=16 || s->event!=48 || s->audio!=47 ||
        s->viaEvent!=127 || s->shared!=21) return 0;
    if (!create || !debug || !t.globalsSlot || !t.lockSlot) return 0;
    for (unsigned i=0;i<2;++i) {
        unsigned id=FMOD_EVENT+i,symbol;
        const PSImageMemory *v=w->images+id;
        unsigned get=groupTarget(v,providers+id,(const uint8_t *)"FMOD_File_GetDiskBusy",&symbol);
        unsigned set=groupTarget(v,providers+id,(const uint8_t *)"FMOD_File_SetDiskBusy",&symbol);
        if (!get || !set) return 0;
        t.get[i]=v->base+get;
        t.set[i]=v->base+set;
    }
    // All four tables validated. Only local slots get temporary guest VAs.
    for (unsigned i=0;i<GROUP_SLOTS;i++) {
        GroupSlot *x=w->slots+i;
        if (x->target) setSlot(x->slot,x->target);
    }
    s->step=7;
    return verifyGroup(w,s,cpu,&t,create,debug);
}

static int checkLayouts(void *workspace,const PSImagePlan *plan,uint8_t *exe,PSGroupStats *s,PSGuestState *cpu) {
    GroupWork *w=workspace;
    if (!s) return 0;
    s->step=1;
    if (!w || !plan || !exe || s->layouts || plan->imageBytes!=PS_IMAGE_BYTES ||
        plan->base!=groupFiles[GAME].preferred) return 0;
    w->images[GAME]=(PSImageMemory){plan,exe,plan->base+(1ULL<<32),PS_IMAGE_BYTES};
    s->mapped=1;
    if (s->fixed!=groupFiles[GAME].fixups) return 0;
    for (unsigned i=1;i<PS_GROUP_IMAGES;i++) {
        if (!w->images[i].data) { s->file=i; s->step=1; return 0; }
        ++s->mapped;
        s->fixed+=w->fixups[i-1];
    }
    if (!bindGroup(w,s,cpu)) return 0;
    ++s->layouts;
    // Both FMOD DLLs prefer the same base. Swap their placement, rebasing
    // from the current location. The EXE and Steam API DLL stay put.
    s->step=6;
    for (unsigned i=FMOD_EVENT;i<=FMOD_EX;i++) {
        PSImageMemory *v=w->images+i;
        PSImagePlan *p=w->plans+i-1;
        PSImageResult moved={0};
        moved.sections=p->count;
        s->file=i;
        uint64_t next=p->base+((i==FMOD_EVENT ? 2ULL : 1ULL)<<32);
        p->base=v->base;
        if (!PSImageRebase(p,v->data,&moved,next) || moved.fixed!=groupFiles[i].fixups) return 0;
        v->base=next;
    }
    if (!bindGroup(w,s,cpu)) return 0;
    ++s->layouts;
    s->file=s->step=0;
    return 1;
}

int PSCheckGroup(void *workspace,const PSImagePlan *plan,uint8_t *exe,PSGroupStats *s,PSGuestState *cpu) {
    if (!cpu) return 0;
    int ok=checkLayouts(workspace,plan,exe,s,cpu);
    __builtin_memset(cpu,0,sizeof *cpu);
    return ok;
}
