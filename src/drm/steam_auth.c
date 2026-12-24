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

static int raw(PSFrame *f,const void *p,unsigned n) {
    if (!p || n>sizeof f->data-f->n) return 0;
    __builtin_memcpy(f->data+f->n,p,n);
    f->n+=n;
    return 1;
}
static int number(PSFrame *f,uint64_t v) {
    do {
        uint8_t c=(v&127)|(v>=128 ? 128 : 0);
        if (!raw(f,&c,1)) return 0;
        v>>=7;
    } while (v);
    return 1;
}
static int integer(PSFrame *f,unsigned k,uint64_t v) {
    return number(f,k*8) && number(f,v);
}
static int fixed(PSFrame *f,unsigned k,uint64_t v) {
    return number(f,k*8+1) && raw(f,&v,8);
}
static int bytes(PSFrame *f,unsigned k,const void *p,unsigned n) {
    return number(f,k*8+2) && number(f,n) && raw(f,p,n);
}
static int text(PSFrame *f,unsigned k,const char *s) {
    unsigned n=0;
    while (s[n]) ++n;
    return bytes(f,k,s,n);
}
int PSAuthFrame(PSFrame *f,unsigned op,uint64_t job,PSBytes name,PSBytes secret,
                uint64_t stamp,PSGuard *g,uint64_t now,int remember) {
    f->n=0;
    if (op>PS_POLL || (op && !job)) return 0;
    uint32_t type=0x80000000u|(op ? 9804u : 9805u);
    f->n=8;
    if (!fixed(f,1,0) || !integer(f,2,0)) return 0;
    if (op && (!fixed(f,10,job) || !text(f,12,methods[op]) || !integer(f,32,1))) return 0;
    uint32_t header=f->n-8;
    __builtin_memcpy(f->data,&type,4);
    __builtin_memcpy(f->data+4,&header,4);
    if (!op) return integer(f,1,65581);
    if (op==PS_POLL) {
        if (!g) return 0;
        unsigned n=PSGuardPoll(g,now,f->data+f->n,sizeof f->data-f->n);
        f->n+=n;
        return n!=0;
    }
    if (op==PS_CODE) {
        if (!g || !g->account || !g->client || now>=g->deadline ||
            (g->method!=PS_DEVICE_CODE && g->method!=PS_EMAIL_CODE) || secret.n!=5 || !secret.p) return 0;
        for (unsigned i=0;i<5;i++) {
            unsigned c=secret.p[i];
            if (!(c>='0' && c<='9') && !(c>='A' && c<='Z')) return 0;
        }
        return integer(f,1,g->client) && fixed(f,2,g->account) && bytes(f,3,secret.p,5) && integer(f,4,g->method);
    }
    if (!name.p || !name.n || name.n>64) return 0;
    if (op==PS_KEY) return bytes(f,1,name.p,name.n);
    // Only the base64 encoding of a 2048-bit RSA ciphertext belongs here.
    if (!stamp || secret.n!=344 || !secret.p) return 0;
    PSFrame device={0};
    return text(&device,1,"PeakSouls on iPhone") && integer(&device,2,1) &&
        bytes(f,2,name.p,name.n) && bytes(f,3,secret.p,secret.n) && integer(f,4,stamp) &&
        integer(f,5,!!remember) && integer(f,6,1) && integer(f,7,!!remember) &&
        text(f,8,"Unknown") && bytes(f,9,device.data,device.n);
}

static int hexByte(uint8_t c) {
    if (c>='0' && c<='9') return c-'0';
    if (c>='a' && c<='f') return c-'a'+10;
    if (c>='A' && c<='F') return c-'A'+10;
    return -1;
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
                int a=hexByte(f.bytes.p[2*i]),b=hexByte(f.bytes.p[2*i+1]);
                if (a<0 || b<0) return 0;
                k->der[9+i]=(uint8_t)(a*16+b);
            }
            if (!(k->der[9]&128) || !(k->der[264]&1)) return 0;
        } else if (f.key==2) {
            if (f.wire!=2 || !((f.bytes.n==6 && !__builtin_memcmp(f.bytes.p,"010001",6)) ||
                                (f.bytes.n==5 && !__builtin_memcmp(f.bytes.p,"10001",5)))) return 0;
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
    if (!job || !data.p || data.n<8 || data.n>1024*1024) return PS_FRAME_BAD;
    uint32_t type,length;
    __builtin_memcpy(&type,data.p,4);
    __builtin_memcpy(&length,data.p+4,4);
    if (!(type&0x80000000u) || length>data.n-8) return PS_FRAME_BAD;
    type&=0x7fffffffu;
    Input in={data.p+8,length};
    data.p+=8+length;
    data.n-=8+length;
    if (type==1) {
        in=(Input){data.p,data.n};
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
    if (type!=147) return PS_FRAME_IGNORE;
    uint64_t id=0;
    int seen=0;
    while (in.n) {
        Field f;
        if (!field(&in,&f)) return PS_FRAME_BAD;
        if (f.key==11) {
            if (f.wire!=1 || id) return PS_FRAME_BAD;
            __builtin_memcpy(&id,f.bytes.p,8);
        } else if (f.key==13) {
            if (seen || f.wire || f.value>UINT32_MAX) return PS_FRAME_BAD;
            seen=1;
            *result=(unsigned)f.value;
        }
    }
    if (id!=job) return PS_FRAME_IGNORE;
    if (!seen) return PS_FRAME_BAD;
    *body=data;
    return PS_FRAME_REPLY;
}

// Connection Manager messages use the same protobuf envelope as sign-in.
// Only the client logon packet can contain an approved renewal.
static int cmHeader(PSFrame *f,uint32_t type,uint64_t user,uint32_t session,uint64_t job,const char *method) {
    f->n=8;
    if (!fixed(f,1,user) || !integer(f,2,(uint64_t)(int64_t)(int32_t)session)) return 0;
    if (job && !fixed(f,10,job)) return 0;
    if (method && (!text(f,12,method) || !integer(f,32,1))) return 0;
    type|=0x80000000u;
    uint32_t n=f->n-8;
    __builtin_memcpy(f->data,&type,4);
    __builtin_memcpy(f->data+4,&n,4);
    return 1;
}

int PSCMCanDownload(const PSCM *cm) {
    return cm->user && cm->session && cm->library==PS_LIBRARY_LISTED &&
        cm->ticketState==PS_TICKET_RECEIVED && cm->ticketLength>=50 &&
        cm->ticketLength<=sizeof cm->ticket && !cm->query && !cm->ticketJob;
}

int PSCMContentRequest(PSFrame *f,const PSCM *cm,unsigned action,uint64_t job) {
    f->n=0;
    if (!PSCMCanDownload(cm) || !job || job==UINT64_MAX) return 0;
    if (action==PS_DEPOT_KEY)
        return cmHeader(f,5438,cm->user,cm->session,job,0) &&
            integer(f,1,PS_SCHOLAR_DEPOT) && integer(f,2,PS_SCHOLAR_APP_ID);
    return action==PS_MANIFEST_CODE &&
        cmHeader(f,151,cm->user,cm->session,job,"ContentServerDirectory.GetManifestRequestCode#1") &&
        integer(f,1,PS_SCHOLAR_APP_ID) && integer(f,2,PS_SCHOLAR_DEPOT) &&
        integer(f,3,PS_SCHOLAR_MANIFEST);
}

int PSCMTokenRequest(PSFrame *f,const PSCM *cm,PSBytes host,uint64_t job) {
    f->n=0;
    return PSCMCanDownload(cm) && job && job!=UINT64_MAX && PSDepotHost(host) &&
        cmHeader(f,151,cm->user,cm->session,job,"ContentServerDirectory.GetCDNAuthToken#1") &&
        integer(f,1,PS_SCHOLAR_DEPOT) && bytes(f,2,host.p,host.n) && integer(f,3,PS_SCHOLAR_APP_ID);
}

int PSCMContentReply(const PSCM *cm,PSBytes packet,unsigned action,uint64_t job,PSDepotAccess *out) {
    if (!PSCMCanDownload(cm) || !job || action>PS_CDN_TOKEN) return PS_FRAME_BAD;
    if (!packet.p || packet.n<8) return PS_FRAME_IGNORE;
    uint32_t type,n;
    __builtin_memcpy(&type,packet.p,4);
    if (type!=(0x80000000u|(action==PS_DEPOT_KEY ? 5439u : 147u))) return PS_FRAME_IGNORE;
    __builtin_memcpy(&n,packet.p+4,4);
    if (n>packet.n-8) return PS_FRAME_BAD;
    Input header={packet.p+8,n},body={packet.p+8+n,packet.n-8-n};
    uint64_t target=0,user=0;
    unsigned seen=0,status=0;
    uint32_t session=0;
    while (header.n) {
        Field f;
        if (!field(&header,&f)) return PS_FRAME_BAD;
        if (f.key!=1 && f.key!=2 && f.key!=11 && f.key!=13) continue;
        if (seen&(1u<<f.key)) return PS_FRAME_BAD;
        seen|=1u<<f.key;
        if (f.key==1 || f.key==11) {
            if (f.wire!=1) return PS_FRAME_BAD;
            __builtin_memcpy(f.key==1 ? &user : &target,f.bytes.p,8);
        } else {
            if (f.wire) return PS_FRAME_BAD;
            if (f.key==2) session=(uint32_t)f.value;
            else status=f.value==1;
        }
    }
    if (target!=job) return PS_FRAME_IGNORE;
    if ((user && user!=cm->user) || (session && session!=cm->session) ||
        (action!=PS_DEPOT_KEY && !status)) return PS_FRAME_BAD;
    seen=0;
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
    uint32_t length,app,issued,expires;
    uint64_t owner;
    __builtin_memcpy(&length,ticket.p,4);
    __builtin_memcpy(&owner,ticket.p+8,8);
    __builtin_memcpy(&app,ticket.p+16,4);
    __builtin_memcpy(&issued,ticket.p+32,4);
    __builtin_memcpy(&expires,ticket.p+36,4);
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
    uint8_t addr[]={13,0,0,0,0};
    __builtin_memcpy(addr+1,&instance,4);
    return cmHeader(f,5514,0x0110000100000000ULL,0,0,0) &&
        integer(f,1,65581) && integer(f,2,instance) && integer(f,5,1771) &&
        text(f,6,"english") && integer(f,7,(uint32_t)-600) && integer(f,8,!!remember) &&
        bytes(f,11,addr,sizeof addr) && bytes(f,50,name.p,name.n) &&
        text(f,96,"PeakSouls on iPhone") && integer(f,102,1) && bytes(f,108,renewal.p,renewal.n);
}

int PSCMCommand(PSFrame *f,PSCM *cm,unsigned action,uint64_t job) {
    f->n=0;
    if (!cm->user || !cm->session) return 0;
    if (action==PS_CM_LOOKUP) {
        if (!job || job==UINT64_MAX || cm->query || !cmHeader(f,151,cm->user,cm->session,job,"Player.GetOwnedGames#1") ||
            !integer(f,1,cm->user) || !integer(f,4,PS_SCHOLAR_APP_ID) || !integer(f,9,0)) return 0;
        cm->query=job;
        cm->library=PS_LIBRARY_PENDING;
        cm->libraryError=0;
        cm->ticketJob=cm->ticketState=cm->ticketResult=0;
        return 1;
    }
    if (action==PS_CM_OWNERSHIP) {
        if (!job || job==UINT64_MAX || cm->ticketJob || cm->query || cm->library!=PS_LIBRARY_LISTED ||
            !cmHeader(f,857,cm->user,cm->session,job,0) || !integer(f,1,PS_SCHOLAR_APP_ID)) return 0;
        cm->ticketJob=job;
        cm->ticketState=PS_TICKET_PENDING;
        cm->ticketResult=0;
        return 1;
    }
    if (action==PS_CM_HEARTBEAT) return cmHeader(f,703,cm->user,cm->session,0,0) && integer(f,1,1);
    return action==PS_CM_DISCONNECT && cmHeader(f,706,cm->user,cm->session,0,0);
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
    if (!packet.p || packet.n<4 || packet.n>1048576) return PS_CM_BAD;
    uint32_t type,n;
    __builtin_memcpy(&type,packet.p,4);
    if (!(type&0x80000000u)) return PS_CM_SKIP;
    type&=0x7fffffffu;
    if (type!=751 && type!=757 && type!=147 && type!=703 && type!=858) return PS_CM_SKIP;
    if (packet.n<8) return PS_CM_BAD;
    __builtin_memcpy(&n,packet.p+4,4);
    if (n>packet.n-8) return PS_CM_BAD;
    Input header={packet.p+8,n},body={packet.p+8+n,packet.n-8-n};
    uint64_t user=0,target=0;
    uint32_t sid=0;
    unsigned seen=0;
    while (header.n) {
        Field f;
        if (!field(&header,&f)) return PS_CM_BAD;
        if (f.key==1) {
            if ((seen&1) || f.wire!=1) return PS_CM_BAD;
            seen|=1;
            __builtin_memcpy(&user,f.bytes.p,8);
        } else if (f.key==2) {
            if ((seen&2) || f.wire || (f.value>UINT32_MAX && f.value<0xffffffff80000000ULL)) return PS_CM_BAD;
            seen|=2;
            sid=(uint32_t)f.value;
        } else if (type==858 && f.key==11) {
            if ((seen&4) || f.wire!=1) return PS_CM_BAD;
            seen|=4;
            __builtin_memcpy(&target,f.bytes.p,8);
        }
    }
    if (type==703 || type==147 || type==858) {
        if (!cm->user || !cm->session) return PS_CM_SKIP;
        if ((user && user!=cm->user) || (sid && sid!=cm->session)) return PS_CM_BAD;
        if (type==858) {
            if (!cm->ticketJob || target!=cm->ticketJob) return PS_CM_SKIP;
            return ownershipReply(cm,body);
        }
        if (type==703) return PS_CM_PULSE;
        if (!cm->query) return PS_CM_SKIP;
        PSBytes reply;
        unsigned result;
        int kind=PSAuthRead(packet,cm->query,&reply,&result);
        if (kind==PS_FRAME_IGNORE) return PS_CM_SKIP;
        if (kind!=PS_FRAME_REPLY) return PS_CM_BAD;
        cm->query=0;
        cm->library=result==1 ? libraryResult(reply) : PS_LIBRARY_FAILED;
        cm->libraryError=result==1 ? 0 : result;
        return PS_CM_LIBRARY;
    }
    unsigned beat=0,legacy=0;
    seen=0;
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
    if (cm->session || !sid || (user>>56)!=1 || ((user>>52)&15)!=1 || !(uint32_t)user ||
        (cm->expected && cm->expected!=user)) return PS_CM_BAD;
    cm->user=user;
    cm->session=sid;
    cm->heartbeat=legacy ? legacy : beat;
    if (cm->heartbeat<5 || cm->heartbeat>120) cm->heartbeat=20;
    return PS_CM_ONLINE;
}
