#include "steam_guard.h"

#include "steam_wire.h"

void PSGuardClear(PSGuard *g) {
    volatile uint8_t *p=(volatile uint8_t *)g;
    for (unsigned i=0;i<sizeof *g;i++) p[i]=0;
}

static int confirmation(Input in,unsigned *method) {
    int seen=0;
    while (in.n) {
        Field f;
        if (!field(&in,&f)) return 0;
        if (f.key==1) {
            if (seen || f.wire) return 0;
            seen=1;
            if (f.value<=PS_DEVICE_CONFIRM && f.value>*method) *method=(unsigned)f.value;
        }
    }
    return seen;
}

// Prefer a device prompt to entering a code. Direct polling is allowed only
// when the server explicitly lists None. Never silently accept agreements.
int PSGuardBegin(PSGuard *g,unsigned result,const uint8_t *data,unsigned size,uint64_t now) {
    PSGuardClear(g);
    if (result!=1 || !data || !size || size>16384 || now>UINT64_MAX-120000) return 0;
    Input in={data,size},request={0};
    unsigned method=0;
    uint64_t account=0;
    float seconds=0;
    uint64_t client=0;
    while (in.n) {
        Field f;
        if (!field(&in,&f)) return 0;
        switch (f.key) {
        case 1:
            if (f.wire || client || !f.value) return 0;
            client=f.value;
            break;
        case 2:
            if (f.wire!=2 || request.n || !f.bytes.n || f.bytes.n>sizeof g->request) return 0;
            request=f.bytes;
            break;
        case 3:
            if (f.wire!=5 || seconds) return 0;
            __builtin_memcpy(&seconds,f.bytes.p,4); // Both targets are little endian.
            if (!(seconds>0 && seconds<=60)) return 0;
            break;
        case 4:
            if (f.wire!=2 || !confirmation(f.bytes,&method)) return 0;
            break;
        case 5:
            if (f.wire || account || !f.value) return 0;
            account=f.value;
            break;
        case 7: case 8:
            if (f.wire!=2 || f.bytes.n) return 0;
            break;
        }
    }
    if (!method || !client || !request.n || !seconds) return 0;
    if ((method==PS_EMAIL_CODE || method==PS_DEVICE_CODE) && !account) return 0;
    g->method=method;
    g->account=account;
    g->client=client;
    g->count=request.n;
    __builtin_memcpy(g->request,request.p,request.n);
    double ms=(double)seconds*1000;
    g->interval=ms<1000 ? 1000 : (unsigned)ms+((unsigned)ms<ms);
    g->next=now+g->interval;
    g->deadline=now+120000;
    return 1;
}

// PollAuthSessionStatus request. The caller owns and must clear the output.
unsigned PSGuardPoll(PSGuard *g,uint64_t now,uint8_t *out,unsigned capacity) {
    if (!g->client || now>=g->deadline || !g->count || g->count>sizeof g->request) {
        PSGuardClear(g);
        return 0;
    }
    if (g->pending || now<g->next || !out) return 0;
    unsigned n=4+g->count;
    for (uint64_t k=g->client;k>=128;k>>=7) ++n;
    if (capacity<n) return 0;
    uint64_t id=g->client;
    *out++=8;
    while (id>=128) { *out++=(uint8_t)(128|(id&127)); id>>=7; }
    *out++=(uint8_t)id;
    *out++=18;
    *out++=(uint8_t)g->count;
    __builtin_memcpy(out,g->request,g->count);
    g->pending=1;
    g->next=now; // Remember the actual send time, even after a long app switch.
    return n;
}

// Only an interrupted status poll can be replaced. Keep the original
// challenge, poll interval and deadline. Never restart credential submission.
int PSGuardReconnect(PSGuard *g,uint64_t now) {
    if (!g->pending || g->reconnected || !g->client || !g->count || now<g->next ||
        now>=g->deadline || g->interval>=g->deadline-g->next) return 0;
    g->pending=0;
    g->reconnected=1;
    g->next+=g->interval;
    return 1;
}

// A foreground transition or remote interaction never proves approval.
// HANDOFF only tells a future client adapter to consume the original reply.
// The client must still confirm logon, connection and ownership separately.
unsigned PSGuardReply(PSGuard *g,unsigned result,const uint8_t *data,unsigned size,uint64_t now) {
    uint64_t changed=0;
    unsigned next=PS_GUARD_STOP;
    Input in={data,size};
    unsigned seen=0,renewal=0,name=0;
    if (!g->pending || result!=1 || now<g->next || now>=g->deadline ||
        (!data && size) || size>65536) goto end;
    while (in.n) {
        Field f;
        if (!field(&in,&f)) goto end;
        if (f.key>8) continue;
        if (seen&(1u<<f.key)) goto end;
        seen|=1u<<f.key;
        // Optional scalars and strings may be explicitly encoded at their
        // defaults. Neither interaction nor an access token proves completion.
        if (f.key==1) {
            if (f.wire) goto end;
            changed=f.value;
        } else if (f.key==5) {
            if (f.wire || f.value>1) goto end;
        } else {
            if (f.wire!=2) goto end;
            if ((f.key==8 || f.key==2) && f.bytes.n) goto end;
            if (f.key==3) renewal=f.bytes.n;
            if (f.key==6) name=f.bytes.n;
        }
    }
    if (renewal) {
        if (renewal>8192 || name>64) goto end;
        if (name) next=PS_GUARD_HANDOFF;
        else if (g->account) next=PS_GUARD_UNNAMED;
        goto end;
    }
    if (g->interval>=g->deadline-now) goto end;
    if (changed) g->client=changed;
    g->pending=0;
    g->next=now+g->interval;
    return PS_GUARD_WAIT;
end:
    PSGuardClear(g);
    return next;
}

// Generated test values only. No transport and no live account input.
unsigned PSGuardExercise(void) {
    static const uint8_t begin[]={8,172,2,18,3,1,2,3,29,0,0,128,63,34,2,8,4};
    static const uint8_t mobile[]={8,45,40,1};
    static const uint8_t missingAccount[]={8,1,18,1,2,29,0,0,128,63,34,2,8,3};
    static const uint8_t first[]={8,172,2,18,3,1,2,3},second[]={8,45,18,3,1,2,3};
    uint8_t out[80]={0};
    PSGuard g;
    unsigned checks=0;
    if (!PSGuardBegin(&g,1,missingAccount,sizeof missingAccount,0)) ++checks;
    if (PSGuardBegin(&g,1,begin,sizeof begin,0) && g.method==PS_DEVICE_CONFIRM) ++checks;
    if (!PSGuardPoll(&g,999,out,sizeof out) && !PSGuardPoll(&g,1000,out,sizeof first-1)) ++checks;
    const uint64_t now=1000;
    if (PSGuardPoll(&g,now,out,sizeof out)==sizeof first && !__builtin_memcmp(out,first,sizeof first)) ++checks;
    if (!PSGuardPoll(&g,now,out,sizeof out) &&
        PSGuardReply(&g,1,mobile,sizeof mobile,now)==PS_GUARD_WAIT) ++checks;
    if (PSGuardPoll(&g,now+1000,out,sizeof out)==sizeof second && !__builtin_memcmp(out,second,sizeof second)) ++checks;
    if (PSGuardReply(&g,1,0,0,now+1000)==PS_GUARD_WAIT && !PSGuardPoll(&g,120000,out,sizeof out) && !g.client) ++checks;
    if (PSGuardBegin(&g,1,begin,sizeof begin,0) && PSGuardPoll(&g,1000,out,sizeof out) &&
        PSGuardReply(&g,5,0,0,1000)==PS_GUARD_STOP && !g.count && !g.client) ++checks;
    static const uint8_t pending[]={8,0,26,0,34,0,40,1};
    static const uint8_t ready[]={26,1,'x',34,0,50,1,'y'};
    if (PSGuardBegin(&g,1,begin,sizeof begin,0) && PSGuardPoll(&g,13000,out,sizeof out) &&
        PSGuardReconnect(&g,13001) && g.deadline==120000 && !PSGuardPoll(&g,13999,out,sizeof out)) ++checks;
    if (PSGuardPoll(&g,14000,out,sizeof out)==sizeof first && !__builtin_memcmp(out,first,sizeof first) &&
        !PSGuardReconnect(&g,14001)) ++checks;
    if (PSGuardReply(&g,1,pending,sizeof pending,14001)==PS_GUARD_WAIT && g.client==300) ++checks;
    if (PSGuardPoll(&g,15001,out,sizeof out) &&
        PSGuardReply(&g,1,ready,sizeof ready,15002)==PS_GUARD_HANDOFF && !g.client && !g.reconnected) ++checks;
    PSGuardClear(&g);
    return checks;
}
