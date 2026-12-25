// Replay New Game and loading failures against the current Windows translation.
#include "recomp_rt.h"
#include "../src/graphics/d3d11_runtime.h"
#include <assert.h>
#include <string.h>

static void replay(CPU *c, unsigned count, int mode) {
    uint8_t item[128]={0}, saved[128]={0}, flags[128]={0};
    assert(count <= sizeof flags);
    for (unsigned i=0; i<count; ++i)
        flags[i] = mode==0 ? 0 : (mode==1 || i%3!=1) ? 2 : 0;

    // The null child pointer takes the short path through the real callee.
    // Both that return and the unmarked branch arrive at 0x140b0d954.
    item[0x31]=2;
    wr32((uintptr_t)item+0x10,count);
    wr64((uintptr_t)item+0x18,(uintptr_t)flags);
    // A second pass after the epilogue would use the restored RBX as the
    // collection and dereference saved.flags[1] through a null pointer.
    wr32((uintptr_t)saved+0x10,3);
    c->rbx=(uintptr_t)saved;
    c->rdi=0;
    uint64_t sp=c->rsp;
    c->resume_rsp=sp;
    c->resume_at=0x1234;
    uint64_t args[]={(uintptr_t)item,0xffffffff};
    PSRecompGuestCall(c,0x140b0d910ULL,2,args);
    assert(!item[0x31] && c->rbx==(uintptr_t)saved && !c->rdi);
    assert(c->rsp==((sp-0x28)&~15ULL));
    assert(c->resume_rsp==sp && c->resume_at==0x1234);
    c->rsp=sp;
}

static void replay_settings_update(CPU *c, int count) {
    uint8_t item[128]={0}, owner[32]={0}, data[1024]={0};
    uint8_t ref[16]={0}, values[512]={0};
    uint8_t service[128]={0}, table[512]={0}, child[128]={0};
    uint8_t entries[4][128]={{0}}, empty[512]={0};
    wr64((uintptr_t)item+8,(uintptr_t)owner);
    wr64((uintptr_t)owner+8,(uintptr_t)data);
    wr64((uintptr_t)data+0x228,(uintptr_t)ref);
    wr64((uintptr_t)ref,(uintptr_t)values);
    wr64((uintptr_t)item+0x10,(uintptr_t)service);
    wr64((uintptr_t)service+0x28,(uintptr_t)table);
    // Missing and empty lists take the branch. A populated list reaches
    // the same PC by returning from a call, with the caller still active.
    assert(count>=-1 && count<=4);
    if (count>=0) wr64((uintptr_t)table+8,(uintptr_t)child);
    if (count>0) {
        child[0x1b]=(uint8_t)count;
        wr64((uintptr_t)child+0x10,(uintptr_t)entries[0]);
        for (int i=0;i<count;++i) {
            wr32((uintptr_t)entries[i]+0x14,3);
            if (i+1<count) wr64((uintptr_t)entries[i]+0x40,(uintptr_t)entries[i+1]);
        }
        // The populated path visits all 13 services at offsets 0x08..0x68.
        for (size_t i=0x10;i<=0x68;i+=8) wr64((uintptr_t)table+i,(uintptr_t)empty);
    }

    // Enter just before the two consecutive calls in the Test 113 trace.
    // Recreate the outer function's saved RBX, saved RDI and shadow space.
    uint64_t sp=c->rsp;
    c->resume_rsp=c->resume_at=0;
    c->rcx=c->rbx=(uintptr_t)item;
    c->r15=1234;
    c->r14=555;
    c->rdi=123;
    c->rsp=(sp-0x28)&~15ULL;
    PUSH(c,0xdead0001ULL);
    wr64(c->rsp+8,0x5678);
    PUSH(c,456ULL);
    c->rsp-=0x20;
    // 0x14014c845 is an epilogue reached via branch or call return. Skipping
    // it leaves RBX zero and the next function dereferences address 8.
    call_ind(c,0x14014c135ULL);
    assert(c->rsp==((sp-0x28)&~15ULL));
    assert(c->rbx==0x5678 && c->rdi==456 && c->r14==555 && c->r15==1234);
    assert(!c->resume_rsp && !c->resume_at);
    c->rsp=sp;
}

static void replay_loading_return(CPU *c, uint64_t skip) {
    // Test 114 stopped on 0x141ce45dc -> 0x14155b614. Supply the guest's
    // saved frame and execute the real caller, restore block and tail jumps.
    uint64_t sp=c->rsp, frame=sp-0x600, top=frame+0xc0, saved=top+skip;
    uint64_t slots[0x33]={0};
    wr64(frame+0x98,(uintptr_t)slots);
    wr64(frame+0xb0,0x76543210);
    wr64(frame+0xb8,0x14155b614ULL);
    wr64(top+8,skip);
    static const unsigned order[]={2,7,13,9,4,6,8,15,1,14,10,0,12,11,5,3};
    uint64_t *regs[]={&c->rdi,&c->r9,&c->r10,&c->r13,&c->rsi,&c->rbx,&c->r11,
                      &c->r15,&c->r8,&c->rcx,&c->r14,&c->rax,&c->rdx,&c->r12};
    uint8_t expected[16][16];
    for (unsigned i=0;i<16;++i) {
        for (unsigned j=0;j<16;++j) expected[order[i]][j]=(uint8_t)(i*16+j);
        memcpy((void *)(uintptr_t)(saved+i*16),expected[order[i]],16);
    }
    memset(c->xmm,0,sizeof c->xmm);
    for (unsigned i=0;i<14;++i) wr64(saved+0x100+i*8,0xabc00000ULL+i);
    wr64(saved+0x170,0x14003b8a7ULL);
    wr64(saved+0x178,0xdead0001ULL);
    c->rsp=c->rbp=frame;
    call_ind(c,0x141ce45dcULL);
    assert(slots[0x30]==0x14003b8a7ULL && slots[0x31]==0x1400bda37ULL && slots[0x32]==0x140158fdaULL);
    assert(c->rsp==saved+0x180 && c->rbp==0x76543210);
    for (unsigned i=0;i<14;++i) assert(*regs[i]==0xabc00000ULL+i);
    assert(!memcmp(c->xmm,expected,sizeof expected));
    c->rsp=sp;
}

static void replay_loading_frame(CPU *c, unsigned alignment) {
    // Let the translated prologue build the frame itself. Each incoming
    // alignment selects a different path to the common restore routine.
    uint64_t original=c->rsp, sp=((original-0x400)&~15ULL)+alignment;
    uint64_t *regs[]={&c->rdi,&c->r9,&c->r10,&c->r13,&c->rsi,&c->rbx,&c->r11,
                      &c->r15,&c->r8,&c->rcx,&c->r14,&c->rax,&c->rdx,&c->r12,&c->rbp};
    for (unsigned i=0;i<15;++i) *regs[i]=0x12340000ULL+i;
    for (unsigned i=0;i<sizeof c->xmm;++i) ((uint8_t*)c->xmm)[i]=(uint8_t)(255-i);
    c->rsp=sp;
    // The guest writes a three-address return chain. End the fixture where
    // the next caller would resume, after both intermediate jumps.
    c->resume_at=0x140158fdaULL;
    c->resume_rsp=sp+24;
    call_ind(c,0x141cf1c5eULL);
    assert(c->rsp==sp+24 && c->ret_target==0x140158fdaULL);
    for (unsigned i=0;i<15;++i) assert(*regs[i]==0x12340000ULL+i);
    for (unsigned i=0;i<sizeof c->xmm;++i) assert(((uint8_t*)c->xmm)[i]==(uint8_t)(255-i));
    c->resume_at=c->resume_rsp=0;
    c->rsp=original;
}

static unsigned lists_released;
static void release_list(CPU *c) {
    assert(c->rdx);
    ++lists_released;
}

static void replay_visibility(CPU *c, uint32_t samples, int visible) {
    // The guest consumes the sample count and queues nodes that failed
    // the visibility test. Keep room for the guest's pending list.
    uint64_t list[4]={0};
    uint8_t node[0x60]={0}, manager[0x110]={0}, query[64]={0};
    wr64((uintptr_t)manager+0x90,(uintptr_t)list);
    wr64((uintptr_t)manager+0x98,(uintptr_t)list);
    wr64((uintptr_t)manager+0xa0,(uintptr_t)(list+4));
    wr64((uintptr_t)node,(uintptr_t)manager);
    wr64((uintptr_t)node+0x48,(uintptr_t)query);
    wr32((uintptr_t)query+0x18,3);
    wr32((uintptr_t)query+0x1c,samples);
    uint64_t sp=c->rsp, arg=(uintptr_t)node;
    PSRecompGuestCall(c,0x140be8c30ULL,1,&arg);
    assert(c->rsp==((sp-0x28)&~15ULL));
    assert(rd32(arg+0x40)==(visible ? 4u : 1u));
    assert(list[0]==(visible ? 0 : arg));
    c->rsp=sp;
}

static void replay_render_query(CPU *c, unsigned alignment, unsigned missing) {
    // Record a real 0x25 Begin, then submit it inside a 0x38 child list.
    // Failure paths include a cleared wrapper and a ring entry with no backend.
    uint8_t holder[128]={0}, ctx[0x410]={0}, writer[0x300]={0}, reader[0xc00]={0};
    uint8_t device[0xd00]={0}, immediate[64]={0}, q[128]={0}, backend[64]={0};
    uint64_t sp=c->rsp, flag=0, storage[16]={0}, pkt=(uintptr_t)storage+alignment;
    uint64_t args[]={(uintptr_t)holder,(uintptr_t)ctx,(uintptr_t)&flag};
    wr64((uintptr_t)ctx+0x3f0,(uintptr_t)writer);
    wr64((uintptr_t)writer,0x1411db4b8ULL);
    wr32((uintptr_t)writer+0x268+0x14,128);
    wr64((uintptr_t)writer+0x268+0x38,pkt+96);
    wr64((uintptr_t)writer+0x268+0x40,pkt);
    uint64_t wrapper=missing==1 ? 0 : (uintptr_t)q;
    wr64((uintptr_t)holder+8,wrapper);
    if (missing!=2) wr64((uintptr_t)q+0x20,(uintptr_t)backend);
    wr64((uintptr_t)reader,(uintptr_t)device);
    wr64((uintptr_t)device+0xce0,(uintptr_t)immediate);
    PSRecompGuestCall(c,0x140b8d280ULL,3,args);
    uint32_t header=rd32(pkt);
    assert((header&0xffff)==0x25 && ((header>>21)&511)==16);
    assert(rd64(pkt+4+((header>>16)&31))==wrapper);
    uint64_t next=pkt+16;
    if (missing) {
        wr32(next,0x125u|(4u<<16)|(16u<<21)); // paired End
        wr64(next+8,wrapper);
        next+=16;
    }
    wr32(next,0xff);

    uint64_t pool=0, vtable[14]={0}, allocator=(uintptr_t)vtable;
    vtable[13]=PSRecompHostFn(release_list,"release_list");
    uint64_t inner[12]={(uintptr_t)&pool,(uintptr_t)&allocator,pkt};
    uint64_t child=(uintptr_t)inner;
    uint64_t parent[]={0x38u|(4u<<16)|(24u<<21),(uintptr_t)&child,1,0xff};
    uint64_t outer[12]={0,0,(uintptr_t)parent};
    uint64_t pair[]={(uintptr_t)reader,(uintptr_t)outer};
    lists_released=0;
    c->rsp=sp;
    PSRecompGuestCall(c,0x140b4ecb0ULL,2,pair);
    assert(c->rsp==((sp-0x28)&~15ULL));
    assert(lists_released==1 && rd32((uintptr_t)reader+0xb54)==0);
    assert(q[0x28]==(missing ? 0 : 1));
    if (missing) {
        uint32_t visible[2]={0,0x12345678};
        uint64_t state[]={wrapper,1}, poll[]={(uintptr_t)state,(uintptr_t)visible};
        c->rsp=sp;
        assert((PSRecompGuestCall(c,0x140ff4cb0ULL,2,poll)&0xff)==1);
        assert(!state[1] && visible[0]==PS_D3D11_VISIBLE_SAMPLES && visible[1]==0x12345678);
        replay_visibility(c,visible[0],1);
    }
    c->rsp=sp;
}

static void no_target(CPU *c) { c->rax=0; }

static void replay_attack_update(CPU *c, int param_lookup, unsigned mask) {
    // Test 116. The three slots enter the shared update through a branch,
    // a direct call return, or a call return followed by a short jump.
    uint8_t owner[0x240]={0}, action[0x68]={0}, settings[0xe0]={0}, slots[0x40]={0};
    uint8_t output[0x1700]={0}, manager[0x20]={0}, tables[0xba0]={0};
    uint8_t table[0xe0]={0}, row[0x400]={0};
    uint64_t vtable[40]={0}, self=(uintptr_t)owner;
    vtable[0x130/8]=PSRecompHostFn(no_target,"no_target");
    wr64(self,(uintptr_t)vtable);
    wr64(self+0x38,(uintptr_t)settings);
    wr64(self+0x230,(uintptr_t)output);
    owner[0x54]=(uint8_t)param_lookup;
    wr64((uintptr_t)action+0x48,(uintptr_t)settings);
    wr64((uintptr_t)action+0x60,(uintptr_t)slots);
    wr32((uintptr_t)action+0x24,0x3f800000);
    for (unsigned i=0;i<3;i++) wr32((uintptr_t)slots+0x2c+i*4,(mask>>i)&1);

    // Supply one matching record for each lookup without needing a save.
    const uint64_t global=0x1416148f0ULL, previous=rd64(global);
    wr64(global,(uintptr_t)manager);
    if (param_lookup) {
        wr64((uintptr_t)manager+0x10,(uintptr_t)tables);
        for (unsigned off=0x10;off<=0x50;off+=0x10)
            wr64((uintptr_t)tables+0xb40+off,(uintptr_t)table);
        wr64((uintptr_t)table+0xd8,(uintptr_t)row);
        wr16((uintptr_t)row+0x0a,1);
        wr32((uintptr_t)row+0x40,1);
        wr32((uintptr_t)row+0x44,0x100);
        wr32((uintptr_t)row+0x100,1);
    }

    uint64_t sp=c->rsp, args[]={(uintptr_t)&self,(uintptr_t)action,0};
    // If the continuation runs again after the guest epilogue, RBX is
    // already 1 and the load at 0x141b0bd0e faults at 0x25.
    c->rbx=1;
    c->r12=2;
    c->r15=3;
    c->resume_at=0x1234;
    c->resume_rsp=sp;
    PSRecompGuestCall(c,0x140392b20ULL,3,args);
    assert(c->rsp==((sp-0x28)&~15ULL));
    assert(c->rbx==1 && c->r12==2 && c->r15==3);
    assert(c->resume_at==0x1234 && c->resume_rsp==sp);
    for (unsigned i=0;i<3;i++)
        assert(rd32((uintptr_t)output+0xf08+i*0xc0)==((mask>>i)&1));
    wr64(global,previous);
    c->resume_at=c->resume_rsp=0;
    c->rsp=sp;
}

static void replay_parameter_lookup(CPU *c, unsigned incoming_zf, int match) {
    // Build 2169AE7D, Majula. The compare at 14035840e and the branch
    // at 140358415 are in separate translated functions. A stale ZF of
    // one makes a populated table look absent and faults at address 0x10.
    uint8_t manager[0x20]={0}, tables[0x3e0]={0}, result[0x30]={0};
    uint8_t resources[4][0xe0]={{0}}, params[4][0x500]={{0}};
    const uint64_t global=0x1416148f0ULL, previous=rd64(global), sp=c->rsp;
    wr64(global,(uintptr_t)manager);
    wr64((uintptr_t)manager+0x18,(uintptr_t)tables);
    for (unsigned i=0;i<4;i++) {
        wr64((uintptr_t)tables+0x3a0+0x10*i,(uintptr_t)resources[i]);
        wr64((uintptr_t)resources[i]+0xd8,(uintptr_t)params[i]);
        wr16((uintptr_t)params[i]+0x0a,1);
        wr32((uintptr_t)params[i]+0x40,42);
        wr32((uintptr_t)params[i]+0x44,0x100);
        // Negative child IDs keep the follow-up scan local to the row.
        memset(params[i]+0x100,0xff,sizeof params[i]-0x100);
    }
    uint64_t args[]={(uintptr_t)result,match ? 42 : 43};
    c->carried_zf=incoming_zf;
    PSRecompGuestCall(c,0x14039f910ULL,2,args);
    assert(c->rsp==((sp-0x28)&~15ULL));
    assert(rd32((uintptr_t)result)==args[1]);
    for (unsigned i=0;i<4;i++)
        assert(rd64((uintptr_t)result+8+8*i)==(match ? (uintptr_t)params[i]+0x100 : 0));
    wr64(global,previous);
    c->rsp=sp;
}

int main(int argc, char **argv) {
    if (argc!=3) return 2;
    PSRecompInit(argv[1],NULL);
    if (!PSRecompLoadImage(argv[2])) return 3;
    CPU *c=PSRecompCreateCPU(8u<<20);
    assert(c);
    replay(c,6,2);
    replay(c,1,0);
    replay(c,1,1);
    replay(c,7,2);
    replay(c,10,1);
    replay(c,120,2);
    for (int count=-1;count<=4;++count) replay_settings_update(c,count);
    replay_loading_return(c,0x10);
    replay_loading_return(c,0x18);
    replay_loading_frame(c,0);
    replay_loading_frame(c,8);
    assert(rd32(0x1415e0584ULL)==10);
    replay_visibility(c,1,0);
    replay_visibility(c,10,0);
    replay_visibility(c,11,1);
    replay_visibility(c,PS_D3D11_VISIBLE_SAMPLES,1);
    for (unsigned missing=0;missing<3;++missing) {
        replay_render_query(c,0,missing);
        replay_render_query(c,4,missing);
    }
    for (unsigned mask=0;mask<8;mask++) {
        replay_attack_update(c,0,mask);
        replay_attack_update(c,1,mask);
    }
    for (unsigned zf=0;zf<=1;zf++) {
        replay_parameter_lookup(c,zf,1);
        replay_parameter_lookup(c,zf,0);
    }
    PSRecompDestroyCPU(c);
    return 0;
}
