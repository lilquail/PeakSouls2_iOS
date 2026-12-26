#include "steam_auth.h"
#include "steam_wire.h"
#include "steam_depot.h"
#include "gamefiles.h"

// Client authentication only. Method names cannot come from the network,
// the game, imported DLLs, or a caller-provided string.
static const char *const methods[]={
    "", "Authentication.GetPasswordRSAPublicKey#1",
    "Authentication.BeginAuthSessionViaCredentials#1",
    "Authentication.UpdateAuthSessionWithSteamGuardCode#1",
    "Authentication.PollAuthSessionStatus#1"
};

int PSAuthEndpoint(const char *s,unsigned size) {
    if (!s || size<20 || size>100) return 0;
    unsigned split=0;
    while (split<size && s[split]!=':') {
        char c=s[split++];
        if (!(c>='a' && c<='z') && !(c>='0' && c<='9') && c!='-' && c!='.') return 0;
    }
    static const char suffix[]=".steamserver.net";
    if (split<sizeof suffix || split==size || size-split>6 ||
        __builtin_memcmp(s+split-sizeof suffix+1,suffix,sizeof suffix-1)) return 0;
    if (s[0]!='c' || s[1]!='m') return 0;
    for (unsigned i=1;i<split;i++) if (s[i]=='.' && s[i-1]=='.') return 0;
    unsigned port=0;
    for (unsigned i=split+1;i<size;i++) {
        if (s[i]<'0' || s[i]>'9') return 0;
        port=port*10+(unsigned)(s[i]-'0');
    }
    return port==443 || (port>=27014 && port<=27050);
}

// Connection Manager messages use the same protobuf envelope as sign-in.
static int cmHeader(WireOut *w,uint32_t type,uint64_t user,uint32_t session,uint64_t job,const char *method) {
    w->n=8;
    if (!wire_fixed64(w,1,user) || !wire_u64(w,2,(uint64_t)(int64_t)(int32_t)session)) return 0;
    if (job && !wire_fixed64(w,10,job)) return 0;
    if (method && (!wire_str(w,12,method) || !wire_u64(w,32,1))) return 0;
    ps_put32(w->p,type|0x80000000u);
    ps_put32(w->p+4,w->n-8);
    return 1;
}

typedef struct {
    uint32_t type;
    uint64_t user, target;
    uint32_t session, result;
    unsigned seen; // bit 0=user(1), 1=session(2), 2=target(11), 3=result(13)
    Input body;
} Envelope;

// Returns 1 for a valid protobuf envelope, 0 for a non-protobuf frame, -1 on error.
static int parseEnvelope(PSBytes data, Envelope *env, unsigned max_bytes) {
    *env = (Envelope){0};
    if (!data.p || data.n < 4 || data.n > max_bytes) return -1;
    uint32_t rawType = ps_le32(data.p);
    if (!(rawType & 0x80000000u)) return 0;
    if (data.n < 8) return -1;
    uint32_t n = ps_le32(data.p + 4);
    if (n > data.n - 8) return -1;
    env->type = rawType & 0x7fffffffu;
    Input hdr = {data.p + 8, n};
    env->body = (Input){data.p + 8 + n, data.n - 8 - n};
    while (hdr.n) {
        Field f;
        if (!field(&hdr, &f)) return -1;
        if (f.key == 1) {
            if ((env->seen & 1u) || f.wire != 1) return -1;
            env->seen |= 1u;
            env->user = ps_le64(f.bytes.p);
        } else if (f.key == 2) {
            if ((env->seen & 2u) || f.wire || (f.value > UINT32_MAX && f.value < 0xffffffff80000000ULL)) return -1;
            env->seen |= 2u;
            env->session = (uint32_t)f.value;
        } else if (f.key == 11) {
            if ((env->seen & 4u) || f.wire != 1) return -1;
            env->seen |= 4u;
            env->target = ps_le64(f.bytes.p);
        } else if (f.key == 13) {
            if ((env->seen & 8u) || f.wire || f.value > UINT32_MAX) return -1;
            env->seen |= 8u;
            env->result = (unsigned)f.value;
        }
    }
    return 1;
}

int PSAuthFrame(PSFrame *f,unsigned op,uint64_t job,PSBytes name,PSBytes secret,
                uint64_t stamp,PSGuard *g,uint64_t now,int remember) {
    f->n=0;
    if (op>PS_POLL || (op && !job)) return 0;
    WireOut w={f->data,0,sizeof f->data};
    if (!cmHeader(&w, op ? 9804u : 9805u, 0, 0, op ? job : 0, op ? methods[op] : 0)) return 0;
    int ok=0;
    if (!op) {
        ok=wire_u64(&w,1,65581);
    } else if (op==PS_POLL) {
        if (!g) return 0;
        unsigned n=PSGuardPoll(g,now,w.p+w.n,w.cap-w.n);
        w.n+=n;
        ok=n!=0;
    } else if (op==PS_CODE) {
        if (!g || !g->account || !g->client || now>=g->deadline ||
            (g->method!=PS_DEVICE_CODE && g->method!=PS_EMAIL_CODE) || secret.n!=5 || !secret.p) return 0;
        for (unsigned i=0;i<5;i++) {
            unsigned c=secret.p[i];
            if (!(c>='0' && c<='9') && !(c>='A' && c<='Z')) return 0;
        }
        ok=wire_u64(&w,1,g->client) && wire_fixed64(&w,2,g->account) &&
           wire_bytes(&w,3,secret.p,5) && wire_u64(&w,4,g->method);
    } else if (!name.p || !name.n || name.n>64) {
        return 0;
    } else if (op==PS_KEY) {
        ok=wire_bytes(&w,1,name.p,name.n);
    } else if (stamp && secret.n==344 && secret.p) {
        // Only the base64 encoding of a 2048-bit RSA ciphertext belongs here.
        uint8_t devBuf[64];
        WireOut dev={devBuf,0,sizeof devBuf};
        ok=wire_str(&dev,1,"PeakSouls on iPhone") && wire_u64(&dev,2,1) &&
           wire_bytes(&w,2,name.p,name.n) && wire_bytes(&w,3,secret.p,secret.n) && wire_u64(&w,4,stamp) &&
           wire_u64(&w,5,!!remember) && wire_u64(&w,6,1) && wire_u64(&w,7,!!remember) &&
           wire_str(&w,8,"Unknown") && wire_bytes(&w,9,dev.p,dev.n);
    }
    if (ok) f->n=w.n;
    return ok;
}

// Construct a PKCS#1 public key for Apple's Security framework. No private
// key operation or in-house cryptography.
int PSAuthKey(PSBytes body,PSRSAKey *k) {
    Input in={body.p,body.n};
    unsigned seen=0;
    if (!in.p || in.n>4096) return 0;
    while (in.n) {
        Field f;
        if (!field(&in,&f)) return 0;
        if (f.key>3) continue;
        if (seen&(1u<<f.key)) return 0;
        seen|=1u<<f.key;
        if (f.key==1) {
            if (f.wire!=2 || f.bytes.n!=512) return 0;
            for (unsigned i=0;i<256;i++) {
                int a=ps_hex_nibble(f.bytes.p[2*i],1),b=ps_hex_nibble(f.bytes.p[2*i+1],1);
                if (a<0 || b<0) return 0;
                k->der[9+i]=(uint8_t)(a*16+b);
            }
            if (!(k->der[9]&128) || !(k->der[264]&1)) return 0;
        } else if (f.key==2) {
            if (f.wire!=2 || !(ps_bytes_eq(f.bytes,"010001") || ps_bytes_eq(f.bytes,"10001"))) return 0;
        } else {
            if (f.wire || !f.value) return 0;
            k->timestamp=f.value;
        }
    }
    const uint8_t start[]={0x30,0x82,1,10,2,0x82,1,1,0},end[]={2,3,1,0,1};
    __builtin_memcpy(k->der,start,sizeof start);
    __builtin_memcpy(k->der+265,end,sizeof end);
    return seen==14;
}

// Borrowed views only. An absent account name is never eligible for saving.
int PSAuthRenewal(PSBytes body,PSBytes *account,PSBytes *renewal) {
    Input in={body.p,body.n};
    *account=*renewal=(PSBytes){0};
    PSBytes name={0},token={0};
    if (!in.p || in.n>65536) return 0;
    while (in.n) {
        Field f;
        if (!field(&in,&f)) return 0;
        if (f.key==3 || f.key==6) {
            PSBytes *v=f.key==3 ? &token : &name;
            if (f.wire!=2 || v->p || f.bytes.n>(f.key==3 ? 8192u : 64u)) return 0;
            *v=(PSBytes){f.bytes.p,f.bytes.n};
        }
    }
    if (!token.n || !name.n) return 0;
    *account=name;
    *renewal=token;
    return 1;
}

int PSAuthRead(PSBytes data,uint64_t job,PSBytes *body,unsigned *result) {
    *result=0;
    *body=(PSBytes){0};
    Envelope env;
    if (!job || parseEnvelope(data, &env, 1024*1024)!=1) return PS_FRAME_BAD;
    if (env.type==1) {
        Input in=env.body;
        unsigned expanded=0;
        while (in.n) {
            Field f;
            if (!field(&in,&f)) return PS_FRAME_BAD;
            if (f.key==1) {
                if (f.wire || expanded || f.value>1024*1024) return PS_FRAME_BAD;
                expanded=(unsigned)f.value;
            } else if (f.key==2) {
                if (f.wire!=2 || body->n) return PS_FRAME_BAD;
                *body=(PSBytes){f.bytes.p,f.bytes.n};
            }
        }
        *result=expanded;
        return body->n ? PS_FRAME_MULTI : PS_FRAME_BAD;
    }
    if (env.type!=147) return PS_FRAME_IGNORE;
    if (!(env.seen & 4u) || env.target!=job) return PS_FRAME_IGNORE;
    if (!(env.seen & 8u)) return PS_FRAME_BAD;
    *result=env.result;
    *body=(PSBytes){env.body.p,env.body.n};
    return PS_FRAME_REPLY;
}

int PSCMCanDownload(const PSCM *cm) {
    return cm->user && cm->session && cm->library==PS_LIBRARY_LISTED &&
        cm->ticketState==PS_TICKET_RECEIVED && cm->ticketLength>=50 &&
        cm->ticketLength<=sizeof cm->ticket && !cm->query && !cm->ticketJob;
}

int PSCMContentRequest(PSFrame *f,const PSCM *cm,unsigned action,uint64_t job) {
    f->n=0;
    if (!PSCMCanDownload(cm) || !job || job==UINT64_MAX) return 0;
    WireOut w={f->data,0,sizeof f->data};
    int ok=0;
    if (action==PS_DEPOT_KEY)
        ok=cmHeader(&w,5438,cm->user,cm->session,job,0) &&
            wire_u64(&w,1,PS_SCHOLAR_DEPOT) && wire_u64(&w,2,PS_SCHOLAR_APP_ID);
    else if (action==PS_MANIFEST_CODE)
        ok=cmHeader(&w,151,cm->user,cm->session,job,"ContentServerDirectory.GetManifestRequestCode#1") &&
            wire_u64(&w,1,PS_SCHOLAR_APP_ID) && wire_u64(&w,2,PS_SCHOLAR_DEPOT) &&
            wire_u64(&w,3,PS_SCHOLAR_MANIFEST);
    if (ok) f->n=w.n;
    return ok;
}

int PSCMTokenRequest(PSFrame *f,const PSCM *cm,PSBytes host,uint64_t job) {
    f->n=0;
    if (!PSCMCanDownload(cm) || !job || job==UINT64_MAX || !PSDepotHost(host)) return 0;
    WireOut w={f->data,0,sizeof f->data};
    int ok=cmHeader(&w,151,cm->user,cm->session,job,"ContentServerDirectory.GetCDNAuthToken#1") &&
        wire_u64(&w,1,PS_SCHOLAR_DEPOT) && wire_bytes(&w,2,host.p,host.n) && wire_u64(&w,3,PS_SCHOLAR_APP_ID);
    if (ok) f->n=w.n;
    return ok;
}

int PSCMContentReply(const PSCM *cm,PSBytes packet,unsigned action,uint64_t job,PSDepotAccess *out) {
    if (!PSCMCanDownload(cm) || !job || action>PS_CDN_TOKEN) return PS_FRAME_BAD;
    Envelope env;
    int r=parseEnvelope(packet, &env, UINT32_MAX);
    if (r<=0) return r<0 ? PS_FRAME_BAD : PS_FRAME_IGNORE;
    if (env.type!=(action==PS_DEPOT_KEY ? 5439u : 147u) || env.target!=job) return PS_FRAME_IGNORE;
    if ((env.user && env.user!=cm->user) || (env.session && env.session!=cm->session) ||
        (action!=PS_DEPOT_KEY && (!(env.seen & 8u) || env.result!=1))) return PS_FRAME_BAD;
    Input body=env.body;
    unsigned seen=0;
    const uint8_t *key=0;
    Input token={0};
    uint64_t value=0;
    while (body.n) {
        Field f;
        if (!field(&body,&f)) return PS_FRAME_BAD;
        if (f.key>(action==PS_DEPOT_KEY ? 3u : 1u)) continue;
        if (seen&(1u<<f.key)) return PS_FRAME_BAD;
        seen|=1u<<f.key;
        if (action==PS_CDN_TOKEN) {
            if (f.wire!=2 || !f.bytes.n || f.bytes.n>=sizeof out->token) return PS_FRAME_BAD;
            token=f.bytes;
            for (unsigned i=0;i<token.n;i++)
                if (token.p[i]<33 || token.p[i]>126 || token.p[i]=='#') return PS_FRAME_BAD;
        } else if (f.key==3) {
            if (f.wire!=2 || f.bytes.n!=32) return PS_FRAME_BAD;
            key=f.bytes.p;
        } else if (f.wire) return PS_FRAME_BAD;
        else if (f.key==1) value=f.value;
        else if (f.value!=PS_SCHOLAR_DEPOT) return PS_FRAME_BAD;
    }
    if (action==PS_DEPOT_KEY) {
        if (seen!=14 || value!=1 || !key) return PS_FRAME_BAD;
        __builtin_memcpy(out->key,key,32);
    } else if (action==PS_CDN_TOKEN) {
        if (!token.n) return PS_FRAME_BAD;
        __builtin_memcpy(out->token,token.p,token.n);
        out->token[token.n]=0;
    } else {
        if (!value) return PS_FRAME_BAD;
        out->code=value;
    }
    return PS_FRAME_REPLY;
}

int PSCMSaved(PSBytes record,PSBytes *name,PSBytes *renewal) {
    *name=*renewal=(PSBytes){0};
    if (!record.p || record.n<3 || record.n>8257) return 0;
    unsigned n=record.p[0];
    if (!n || n>64 || n+1>=record.n || record.n-1-n>8192) return 0;
    *name=(PSBytes){record.p+1,n};
    *renewal=(PSBytes){record.p+1+n,record.n-1-n};
    return 1;
}

// SteamKit Resources/Structs/steam3_appticket.hsl, OWNERSHIPTICKET.
// Read the little-endian metadata only to restrict reuse. The source must
// be this process's matched CM reply, never a file or a caller's import.
uint32_t PSCMTicketExpiry(PSBytes ticket,uint64_t user) {
    if (!user || !ticket.p || ticket.n<50+128 || ticket.n>sizeof ((PSCM *)0)->ticket) return 0;
    uint32_t length=ps_le32(ticket.p), app=ps_le32(ticket.p+16);
    uint32_t issued=ps_le32(ticket.p+32), expires=ps_le32(ticket.p+36);
    uint64_t owner=ps_le64(ticket.p+8);
    if (length!=ticket.n-128 || owner!=user || app!=PS_SCHOLAR_APP_ID ||
        !issued || expires<=issued) return 0;
    return expires;
}

int PSCMResumeTicket(PSCM *cm,PSBytes ticket,uint64_t now) {
    // A reconnect still needs a new, positive library response for this user.
    if (!cm->session || cm->library!=PS_LIBRARY_LISTED || cm->query || cm->ticketJob ||
        cm->ticketState!=PS_TICKET_NONE || !now || now>=PSCMTicketExpiry(ticket,cm->user)) return 0;
    __builtin_memcpy(cm->ticket,ticket.p,ticket.n);
    cm->ticketLength=ticket.n;
    cm->ticketState=PS_TICKET_RECEIVED;
    cm->ticketResult=1;
    return 1;
}

int PSCMLogon(PSFrame *f,PSBytes name,PSBytes renewal,uint32_t instance,int remember) {
    f->n=0;
    if (!name.p || !name.n || name.n>64 || !renewal.p || !renewal.n || renewal.n>8192 || !instance) return 0;
    // A distinct login ID avoids sharing the desktop's instance. Do not send
    // a hardware identifier, a private IP, a password or a Steam Guard code.
    uint8_t addr[5]={13};
    ps_put32(addr+1,instance);
    WireOut w={f->data,0,sizeof f->data};
    int ok=cmHeader(&w,5514,0x0110000100000000ULL,0,0,0) &&
        wire_u64(&w,1,65581) && wire_u64(&w,2,instance) && wire_u64(&w,5,1771) &&
        wire_str(&w,6,"english") && wire_u64(&w,7,(uint32_t)-600) && wire_u64(&w,8,!!remember) &&
        wire_bytes(&w,11,addr,sizeof addr) && wire_bytes(&w,50,name.p,name.n) &&
        wire_str(&w,96,"PeakSouls on iPhone") && wire_u64(&w,102,1) && wire_bytes(&w,108,renewal.p,renewal.n);
    if (ok) f->n=w.n;
    return ok;
}

int PSCMCommand(PSFrame *f,PSCM *cm,unsigned action,uint64_t job) {
    f->n=0;
    if (!cm->user || !cm->session) return 0;
    WireOut w={f->data,0,sizeof f->data};
    if (action==PS_CM_LOOKUP) {
        if (!job || job==UINT64_MAX || cm->query || !cmHeader(&w,151,cm->user,cm->session,job,"Player.GetOwnedGames#1") ||
            !wire_u64(&w,1,cm->user) || !wire_u64(&w,4,PS_SCHOLAR_APP_ID) || !wire_u64(&w,9,0)) return 0;
        f->n=w.n;
        cm->query=job;
        cm->library=PS_LIBRARY_PENDING;
        cm->libraryError=0;
        cm->ticketJob=cm->ticketState=cm->ticketResult=0;
        return 1;
    }
    if (action==PS_CM_OWNERSHIP) {
        if (!job || job==UINT64_MAX || cm->ticketJob || cm->query || cm->library!=PS_LIBRARY_LISTED ||
            !cmHeader(&w,857,cm->user,cm->session,job,0) || !wire_u64(&w,1,PS_SCHOLAR_APP_ID)) return 0;
        f->n=w.n;
        cm->ticketJob=job;
        cm->ticketState=PS_TICKET_PENDING;
        cm->ticketResult=0;
        return 1;
    }
    int ok=0;
    if (action==PS_CM_HEARTBEAT) ok=cmHeader(&w,703,cm->user,cm->session,0,0) && wire_u64(&w,1,1);
    else if (action==PS_CM_DISCONNECT) ok=cmHeader(&w,706,cm->user,cm->session,0,0);
    if (ok) f->n=w.n;
    return ok;
}

int PSCMExpireQuery(PSCM *cm) {
    if (cm->ticketJob) {
        cm->ticketState=PS_TICKET_TIMEOUT;
        cm->ticketJob=0;
    } else if (cm->query) {
        cm->library=PS_LIBRARY_FAILED;
        cm->query=0;
    } else return 0;
    return 1;
}

// Only interpret the filtered library row. This is informational and is
// never a substitute for the game's own Steamworks subscription check.
static unsigned libraryResult(PSBytes data) {
    Input in={data.p,data.n};
    unsigned count=0,seen=0,game=0,shared=0;
    while (in.n) {
        Field f;
        if (!field(&in,&f)) return PS_LIBRARY_FAILED;
        if (f.key==1) {
            if (seen || f.wire || f.value>1) return PS_LIBRARY_FAILED;
            seen=1;
            count=(unsigned)f.value;
        } else if (f.key==2) {
            if (game || f.wire!=2) return PS_LIBRARY_FAILED;
            Input row=f.bytes;
            int family=0;
            while (row.n) {
                Field col;
                if (!field(&row,&col)) return PS_LIBRARY_FAILED;
                if (col.key==1) {
                    if (game || col.wire || col.value!=PS_SCHOLAR_APP_ID) return PS_LIBRARY_FAILED;
                    game=1;
                } else if (col.key==21) {
                    if (family || col.wire || col.value>1) return PS_LIBRARY_FAILED;
                    family=1;
                    shared=(unsigned)col.value;
                }
            }
            if (!game) return PS_LIBRARY_FAILED;
        }
    }
    if ((!game && !seen) || (seen && count!=game)) return PS_LIBRARY_FAILED;
    return !game ? PS_LIBRARY_ABSENT : shared ? PS_LIBRARY_SHARED : PS_LIBRARY_LISTED;
}

static int cmEnd(PSCM *cm) {
    *cm=(PSCM){0};
    return PS_CM_END;
}

// ClientGetAppOwnershipTicketResponse (steammessages_clientserver.proto).
// Store the Valve-signed ownership ticket in PSCM for PSLaunchScholarDirect.
// Never log or include ticket bytes in UI text or launch reports.
static int ownershipReply(PSCM *cm,Input body) {
    unsigned seen=0,result=0,app=0,bytes=0;
    const uint8_t *ticketPtr=0;
    while (body.n) {
        Field f;
        if (!field(&body,&f)) return PS_CM_BAD;
        if (f.key>3) continue;
        if (seen&(1u<<f.key)) return PS_CM_BAD;
        seen|=1u<<f.key;
        if (f.key==3) {
            if (f.wire!=2) return PS_CM_BAD;
            ticketPtr=f.bytes.p;
            bytes=f.bytes.n;
        } else {
            if (f.wire || f.value>UINT32_MAX) return PS_CM_BAD;
            if (f.key==1) result=(unsigned)f.value;
            else app=(unsigned)f.value;
        }
    }
    cm->ticketJob=0;
    cm->ticketResult=result;
    cm->ticketLength=0;
    if (result==1 && app==PS_SCHOLAR_APP_ID && ticketPtr && bytes>=1 && bytes<=sizeof cm->ticket) {
        __builtin_memcpy(cm->ticket,ticketPtr,bytes);
        cm->ticketLength=bytes;
        cm->ticketState=PS_TICKET_RECEIVED;
    } else {
        cm->ticketState=PS_TICKET_FAILED;
    }
    return PS_CM_TICKET;
}

int PSCMRead(PSCM *cm,PSBytes packet,unsigned *status) {
    *status=0;
    Envelope env;
    int r=parseEnvelope(packet, &env, 1048576);
    if (r<=0) return r<0 ? PS_CM_BAD : PS_CM_SKIP;
    uint32_t type=env.type;
    if (type!=751 && type!=757 && type!=147 && type!=703 && type!=858) return PS_CM_SKIP;
    if (type==703 || type==147 || type==858) {
        if (!cm->user || !cm->session) return PS_CM_SKIP;
        if ((env.user && env.user!=cm->user) || (env.session && env.session!=cm->session)) return PS_CM_BAD;
        if (type==858) {
            if (!cm->ticketJob || !(env.seen & 4u) || env.target!=cm->ticketJob) return PS_CM_SKIP;
            return ownershipReply(cm,env.body);
        }
        if (type==703) return PS_CM_PULSE;
        if (!cm->query || !(env.seen & 4u) || env.target!=cm->query) return PS_CM_SKIP;
        if (!(env.seen & 8u)) return PS_CM_BAD;
        cm->query=0;
        cm->library=env.result==1 ? libraryResult((PSBytes){env.body.p,env.body.n}) : PS_LIBRARY_FAILED;
        cm->libraryError=env.result==1 ? 0 : env.result;
        return PS_CM_LIBRARY;
    }
    unsigned beat=0,legacy=0,seen=0;
    Input body=env.body;
    while (body.n) {
        Field f;
        if (!field(&body,&f)) return PS_CM_BAD;
        if (f.key>3) continue;
        if ((seen&(1u<<f.key)) || f.wire || f.value>UINT32_MAX) return PS_CM_BAD;
        seen|=1u<<f.key;
        if (f.key==1) *status=(unsigned)f.value;
        if (f.key==2) legacy=(unsigned)f.value;
        if (f.key==3) beat=(unsigned)f.value;
    }
    if (type==757 || *status!=1) return cmEnd(cm);
    if (cm->session || !env.session || (env.user>>56)!=1 || ((env.user>>52)&15)!=1 || !(uint32_t)env.user ||
        (cm->expected && cm->expected!=env.user)) return PS_CM_BAD;
    cm->user=env.user;
    cm->session=env.session;
    cm->heartbeat=legacy ? legacy : beat;
    if (cm->heartbeat<5 || cm->heartbeat>120) cm->heartbeat=20;
    return PS_CM_ONLINE;
}
