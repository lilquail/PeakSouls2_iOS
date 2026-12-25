// Account-free tests for native client messages and Steam Guard state.
#include <assert.h>
#include <string.h>
#include "steam_auth.h"
#include "steam_wire.h"

#define BYTES(s) (PSBytes){(const uint8_t *)(s),sizeof(s)-1}
#define HOST(s) PSAuthEndpoint((s),sizeof(s)-1)
#define BEGIN(s) PSGuardBegin(&g,1,(s),sizeof(s),100)
static void routing(void) {
    assert(HOST("cmp1-sto1.steamserver.net:27019"));
    assert(HOST("cm-01.steamserver.net:443"));
    assert(!HOST("cm-01.steamserver.net.example.org:443"));
    assert(!HOST("cm-01.steamserver.net@foo:443"));
    assert(!HOST("cm-01.steamserver.net:443/"));
    assert(!HOST("cm-01.steamserver.net:0"));
    assert(!HOST("cm-01.steamserver.net:80"));
    assert(!HOST("cm-01.steamserver.net:443\0.foo"));
    assert(!HOST("cm-01..steamserver.net:443"));

    uint8_t reply[]={147,0,0,128,11,0,0,0,89,7,0,0,0,0,0,0,0,104,1,8,2};
    PSBytes in={reply,sizeof reply},payload;
    unsigned result;
    assert(PSAuthRead(in,6,&payload,&result)==PS_FRAME_IGNORE);
    assert(PSAuthRead(in,7,&payload,&result)==PS_FRAME_REPLY);
    assert(result==1 && payload.n==2 && payload.p[1]==2);
    reply[18]=5;
    assert(PSAuthRead(in,7,&payload,&result)==PS_FRAME_REPLY && result==5);
    for (unsigned i=0;i<19;i++)
        assert(PSAuthRead((PSBytes){reply,i},7,&payload,&result)==PS_FRAME_BAD);
    uint8_t multi[]={1,0,0,128,0,0,0,0,8,42,18,3,1,2,3};
    assert(PSAuthRead((PSBytes){multi,sizeof multi},7,&payload,&result)==PS_FRAME_MULTI);
    assert(result==42 && payload.n==3 && payload.p[2]==3);
    multi[11]=48;
    assert(PSAuthRead((PSBytes){multi,sizeof multi},7,&payload,&result)==PS_FRAME_BAD);
}

static void guard_exercise(void) {
    static const uint8_t begin[]={8,172,2,18,3,1,2,3,29,0,0,128,63,34,2,8,4};
    static const uint8_t mobile[]={8,45,40,1};
    static const uint8_t missingAccount[]={8,1,18,1,2,29,0,0,128,63,34,2,8,3};
    static const uint8_t first[]={8,172,2,18,3,1,2,3},second[]={8,45,18,3,1,2,3};
    static const uint8_t pending[]={8,0,26,0,34,0,40,1};
    static const uint8_t ready[]={26,1,'x',34,0,50,1,'y'};
    uint8_t out[80]={0};
    PSGuard g;
    assert(!PSGuardBegin(&g,1,missingAccount,sizeof missingAccount,0));
    assert(PSGuardBegin(&g,1,begin,sizeof begin,0) && g.method==PS_DEVICE_CONFIRM);
    assert(!PSGuardPoll(&g,999,out,sizeof out) && !PSGuardPoll(&g,1000,out,sizeof first-1));
    assert(PSGuardPoll(&g,1000,out,sizeof out)==sizeof first && !memcmp(out,first,sizeof first));
    assert(!PSGuardPoll(&g,1000,out,sizeof out) && PSGuardReply(&g,1,mobile,sizeof mobile,1000)==PS_GUARD_WAIT);
    assert(PSGuardPoll(&g,2000,out,sizeof out)==sizeof second && !memcmp(out,second,sizeof second));
    assert(PSGuardReply(&g,1,0,0,2000)==PS_GUARD_WAIT && !PSGuardPoll(&g,120000,out,sizeof out) && !g.client);
    assert(PSGuardBegin(&g,1,begin,sizeof begin,0) && PSGuardPoll(&g,1000,out,sizeof out) &&
           PSGuardReply(&g,5,0,0,1000)==PS_GUARD_STOP && !g.count && !g.client);
    assert(PSGuardBegin(&g,1,begin,sizeof begin,0) && PSGuardPoll(&g,13000,out,sizeof out) &&
           PSGuardReconnect(&g,13001) && g.deadline==120000 && !PSGuardPoll(&g,13999,out,sizeof out));
    assert(PSGuardPoll(&g,14000,out,sizeof out)==sizeof first && !memcmp(out,first,sizeof first) &&
           !PSGuardReconnect(&g,14001));
    assert(PSGuardReply(&g,1,pending,sizeof pending,14001)==PS_GUARD_WAIT && g.client==300);
    assert(PSGuardPoll(&g,15001,out,sizeof out) &&
           PSGuardReply(&g,1,ready,sizeof ready,15002)==PS_GUARD_HANDOFF && !g.client && !g.reconnected);
    PSGuardClear(&g);
}

static void approval(void) {
    guard_exercise();
    uint8_t response[]={8,123,18,2,0,1,29,0,0,32,64,40,13,34,2,8,1};
    PSGuard g;
    PSFrame packet;
    PSBytes none={0};
    for (unsigned n=0;n<sizeof response;n++) assert(!PSGuardBegin(&g,1,response,n,100));
    assert(!PSGuardBegin(&g,5,response,sizeof response,100));
    for (unsigned method=1;method<=4;method++) {
        response[16]=method;
        assert(BEGIN(response) && g.method==method && g.interval==2500);
        int requested=method==2 || method==3;
        assert(PSAuthFrame(&packet,PS_CODE,1,none,BYTES("ABCDE"),0,&g,100,0)==requested);
        assert(!PSAuthFrame(&packet,PS_CODE,1,none,BYTES("a!x"),0,&g,100,0));
        assert(!PSAuthFrame(&packet,PS_POLL,2,none,none,0,&g,2599,0));
        assert(PSAuthFrame(&packet,PS_POLL,2,none,none,0,&g,2600,0));
        assert(!PSAuthFrame(&packet,PS_POLL,2,none,none,0,&g,2700,0));
        assert(PSGuardReply(&g,1,(const uint8_t *)"\x28\x01",2,2700)==PS_GUARD_WAIT);
        assert(PSAuthFrame(&packet,PS_POLL,3,none,none,0,&g,5200,0));
        uint8_t stop[]={26,5,1};
        assert(PSGuardReply(&g,1,stop,sizeof stop,5200)==PS_GUARD_STOP);
        assert(!g.client && !g.request[1]);
    }
    response[16]=7;
    assert(!BEGIN(response));
    response[16]=4;
    assert(BEGIN(response));
    assert(!PSGuardPoll(&g,120100,packet.data,100));
    assert(!g.client);
    assert(BEGIN(response));
    assert(PSGuardPoll(&g,2600,packet.data,100));
    PSBytes msg=BYTES("\x1a\x02xx\x32\x02yy"),name,token;
    assert(PSGuardReply(&g,1,msg.p,msg.n,2900)==PS_GUARD_HANDOFF);
    assert(PSAuthRenewal(msg,&name,&token) && name.n==2 && token.n==2);
    assert(!PSAuthRenewal(BYTES("\x1a\x02xx"),&name,&token) && !name.p && !token.p);
    assert(!g.client && !g.request[1]);
    response[9]=192;
    response[10]=127;
    assert(!BEGIN(response)); // NaN
}

static void interrupted_poll(void) {
    uint8_t begin[]={8,123,18,2,0,1,29,0,0,32,64,40,13,34,2,8,4};
    PSGuard g;
    PSFrame sent,retry;
    PSBytes none={0},body;
    unsigned status;
    assert(BEGIN(begin) && !PSGuardReconnect(&g,13000));
    assert(PSAuthFrame(&sent,PS_POLL,7,none,none,0,&g,13000,0));
    assert(PSGuardReconnect(&g,13010));
    assert(g.client==123 && g.account==13 && g.count==2 && !g.pending);
    assert(g.next==15500 && g.deadline==120100);
    assert(!PSAuthFrame(&retry,PS_POLL,8,none,none,0,&g,15499,0));
    assert(PSAuthFrame(&retry,PS_POLL,8,none,none,0,&g,15500,0));
    assert(sent.n==retry.n && memcmp(sent.data,retry.data,sent.n));
    assert(!memcmp(sent.data+sent.n-6,retry.data+retry.n-6,6));
    assert(!PSGuardReconnect(&g,15501)); // Only one replacement per challenge.
    uint8_t packet[]={147,0,0,128,11,0,0,0,89,7,0,0,0,0,0,0,0,104,1,8,0,26,0,34,0,40,1};
    PSBytes msg={packet,sizeof packet};
    assert(PSAuthRead(msg,8,&body,&status)==PS_FRAME_IGNORE);
    assert(!body.n && g.pending);
    packet[9]=8;
    assert(PSAuthRead(msg,8,&body,&status)==PS_FRAME_REPLY);
    assert(PSGuardReply(&g,status,body.p,body.n,15600)==PS_GUARD_WAIT && g.client==123);
    assert(PSAuthFrame(&retry,PS_POLL,9,none,none,0,&g,18100,0));
    assert(!PSGuardReconnect(&g,18150));
    PSBytes done=BYTES("\x08\x00\x12\x00\x1a\x02xx\x22\x00\x28\x01\x32\x02yy\x42\x00");
    assert(PSGuardReply(&g,1,done.p,done.n,18150)==PS_GUARD_HANDOFF);
    assert(!memcmp(&g,&(PSGuard){0},sizeof g));
    assert(PSGuardReply(&g,1,done.p,done.n,18151)==PS_GUARD_STOP);
    assert(BEGIN(begin) && PSGuardPoll(&g,2600,sent.data,80));
    assert(PSGuardReconnect(&g,45000) && PSGuardPoll(&g,45000,sent.data,80));
    assert(PSGuardReply(&g,1,done.p,done.n,120100)==PS_GUARD_STOP);
    assert(BEGIN(begin) && PSGuardPoll(&g,119999,sent.data,80));
    assert(!PSGuardReconnect(&g,119999) && !PSGuardReconnect(&g,120100));
    PSGuardClear(&g);
}

static void optional_fields(void) {
    uint8_t start[]={8,1,18,1,2,29,0,0,128,63,34,2,8,4};
    PSGuard g;
    uint8_t out[80];
    PSBytes name,token;
    PSBytes waiting[]={BYTES(""),BYTES("\x1a\x00"),BYTES("\x22\x02xx"),
                       BYTES("\x08\x00\x1a\x00\x22\x00\x28\x01\x32\x00")};
    for (unsigned i=0;i<sizeof waiting/sizeof *waiting;i++) {
        assert(BEGIN(start) && PSGuardPoll(&g,1100,out,sizeof out));
        assert(PSGuardReply(&g,1,waiting[i].p,waiting[i].n,1100)==PS_GUARD_WAIT);
        assert(!PSAuthRenewal(waiting[i],&name,&token) && !name.p && !token.p);
    }
    PSBytes bad[]={BYTES("\x08\x00\x08\x01"),BYTES("\x1a\x00\x1a\x02xx"),
                   BYTES("\x28\x02"),BYTES("\x1a\x02xx\x42\x01y"),BYTES("\x12\x01z"),
                   BYTES("\x1a\x02xx\x32\x00\x32\x01x"),BYTES("\x1a\x02xx\x32\x02y")};
    for (unsigned i=0;i<sizeof bad/sizeof *bad;i++) {
        assert(BEGIN(start) && PSGuardPoll(&g,1100,out,sizeof out));
        assert(PSGuardReply(&g,1,bad[i].p,bad[i].n,1200)==PS_GUARD_STOP);
        assert(!g.client && !g.pending);
    }
    assert(!PSAuthRenewal(BYTES("\x1a\x02xx\x32\x00\x32\x01y"),&name,&token));
    assert(!name.p && !token.p);
    uint8_t identified[]={8,1,18,1,2,29,0,0,128,63,34,2,8,4,40,13};
    PSBytes grant=BYTES("\x1a\x02xx\x32\x00");
    assert(BEGIN(start) && PSGuardPoll(&g,1100,out,sizeof out));
    assert(PSGuardReply(&g,1,grant.p,grant.n,1101)==PS_GUARD_STOP);
    assert(BEGIN(identified) && PSGuardPoll(&g,1100,out,sizeof out));
    assert(PSGuardReply(&g,1,grant.p,grant.n,1101)==PS_GUARD_UNNAMED);
    assert(!PSAuthRenewal(grant,&name,&token) && !name.p && !token.p);
}

static void framing(void) {
    PSBytes none={0},name=BYTES("fixture");
    PSFrame f;
    assert(PSAuthFrame(&f,PS_HELLO,0,none,none,0,0,0,0));
    assert(f.data[3]==128 && f.n==23);
    assert(PSAuthFrame(&f,PS_KEY,99,name,none,0,0,0,0));
    assert(f.data[0]==76 && f.data[1]==38);
    assert(!PSAuthFrame(&f,PS_BEGIN,99,name,BYTES("plaintext"),12,0,0,0));
    assert(!PSAuthFrame(&f,PS_KEY,0,name,none,0,0,0,0));
    assert(!PSAuthFrame(&f,75,99,name,none,0,0,0,0));
    uint8_t key[525]={10,128,4};
    memset(key+3,'f',512);
    memcpy(key+515,"\x12\x06" "010001" "\x18\x01",10);
    PSRSAKey decoded;
    assert(PSAuthKey((PSBytes){key,sizeof key},&decoded));
    assert(decoded.timestamp==1 && decoded.der[9]==255 && decoded.der[269]==1);
    key[3]='z';
    assert(!PSAuthKey((PSBytes){key,sizeof key},&decoded));
}

static void native_session(void) {
    PSFrame out;
    PSBytes name,grant;
    assert(!PSCMSaved(BYTES(""),&name,&grant));
    assert(!PSCMSaved(BYTES("\x05short"),&name,&grant));
    assert(!PSCMSaved(BYTES("\x00xx"),&name,&grant));
    assert(PSCMSaved(BYTES("\x04testfixture"),&name,&grant) && name.n==4 && grant.n==7);
    assert(!PSCMLogon(&out,name,grant,0,1) && !out.n);
    assert(PSCMLogon(&out,name,grant,123,1));
    assert(out.data[0]==0x8a && out.data[1]==21 && out.data[3]==128);
    unsigned skip=8+out.data[4], checked=0;
    Input body={out.data+skip,out.n-skip};
    while (body.n) {
        Field f;
        assert(field(&body,&f));
        assert(f.key!=51 && f.key!=84 && f.key!=101);
        if (f.key==50 && f.bytes.n==4 && !memcmp(f.bytes.p,"test",4)) checked|=1;
        if (f.key==108 && f.bytes.n==7 && !memcmp(f.bytes.p,"fixture",7)) checked|=2;
        if (f.key==8 && f.value==1) checked|=4;
    }
    assert(checked==7);
    uint8_t accepted[]={239,2,0,128,11,0,0,0,9,33,0,0,0,1,0,16,1,16,73,8,1,16,30,24,10};
    PSBytes input={accepted,sizeof accepted};
    PSCM cm={0};
    unsigned status;
    assert(!PSCMCommand(&out,&cm,PS_CM_LOOKUP,7));
    for (unsigned i=0;i<21;i++) {
        assert(PSCMRead(&cm,(PSBytes){accepted,i},&status)!=PS_CM_ONLINE);
        assert(!cm.user && !cm.session);
    }
    cm.expected=42;
    assert(PSCMRead(&cm,input,&status)==PS_CM_BAD && !cm.session);
    cm.expected=0;
    accepted[20]=5;
    assert(PSCMRead(&cm,input,&status)==PS_CM_END && status==5 && !cm.session);
    accepted[20]=1;
    assert(PSCMRead(&cm,input,&status)==PS_CM_ONLINE && status==1 && cm.heartbeat==30);
    assert(cm.user==0x0110000100000021ULL && cm.session==73);
    assert(PSCMRead(&cm,input,&status)==PS_CM_BAD);
    assert(PSCMCommand(&out,&cm,PS_CM_LOOKUP,7));
    assert(out.data[0]==151 && cm.query==7 && cm.library==PS_LIBRARY_PENDING);
    skip=8+out.data[4];
    body=(Input){out.data+skip,out.n-skip};
    Field fieldValue;
    assert(field(&body,&fieldValue) && fieldValue.key==1 && fieldValue.value==cm.user);
    assert(field(&body,&fieldValue) && fieldValue.key==4 && fieldValue.value==335300);
    assert(field(&body,&fieldValue) && fieldValue.key==9 && !fieldValue.value && !body.n);
    assert(!PSCMCommand(&out,&cm,PS_CM_LOOKUP,8));
    uint8_t response[]={147,0,0,128,11,0,0,0,89,6,0,0,0,0,0,0,0,104,1,8,1,18,4,8,196,187,20};
    PSBytes owned={response,sizeof response};
    assert(PSCMRead(&cm,owned,&status)==PS_CM_SKIP && cm.query==7);
    response[9]=7;
    assert(PSCMRead(&cm,owned,&status)==PS_CM_LIBRARY && cm.library==PS_LIBRARY_LISTED && !cm.query);
    assert(PSCMRead(&cm,owned,&status)==PS_CM_SKIP);
    assert(!PSCMCommand(&out,&cm,PS_CM_OWNERSHIP,0));
    assert(PSCMCommand(&out,&cm,PS_CM_OWNERSHIP,12));
    assert(cm.ticketState==PS_TICKET_PENDING && cm.ticketJob==12);
    assert(out.data[0]==89 && out.data[1]==3 && out.data[3]==128 && out.data[4]==20);
    body=(Input){out.data+28,out.n-28};
    assert(field(&body,&fieldValue) && fieldValue.key==1 && fieldValue.value==335300 && !body.n);
    assert(!PSCMCommand(&out,&cm,PS_CM_OWNERSHIP,13));
    uint8_t ticket[]={90,3,0,128,9,0,0,0,89,11,0,0,0,0,0,0,0,8,1,16,196,187,20,26,2,1,2};
    PSBytes grantReply={ticket,sizeof ticket};
    assert(PSCMRead(&cm,grantReply,&status)==PS_CM_SKIP && cm.ticketJob==12);
    ticket[9]=12;
    assert(PSCMRead(&cm,(PSBytes){ticket,sizeof ticket-1},&status)==PS_CM_BAD && cm.ticketJob==12);
    assert(PSCMRead(&cm,grantReply,&status)==PS_CM_TICKET && cm.ticketState==PS_TICKET_RECEIVED);
    assert(!cm.ticketJob && PSCMRead(&cm,grantReply,&status)==PS_CM_SKIP);
    assert(PSCMCommand(&out,&cm,PS_CM_OWNERSHIP,17));
    assert(PSCMExpireQuery(&cm) && !PSCMExpireQuery(&cm) && cm.ticketState==PS_TICKET_TIMEOUT);
    ticket[9]=17;
    assert(PSCMRead(&cm,grantReply,&status)==PS_CM_SKIP && cm.library==PS_LIBRARY_LISTED);
    for (unsigned i=0;i<3;i++) {
        ticket[9]=(uint8_t)(13+i);
        ticket[18]=i==0 ? 15 : 1;
        ticket[20]=i==1 ? 197 : 196;
        if (i==2) grantReply.n=23;
        assert(PSCMCommand(&out,&cm,PS_CM_OWNERSHIP,ticket[9]));
        assert(PSCMRead(&cm,grantReply,&status)==PS_CM_TICKET && cm.ticketState==PS_TICKET_FAILED);
        assert(cm.ticketResult==ticket[18]);
    }
    assert(PSCMCommand(&out,&cm,PS_CM_LOOKUP,8));
    assert(!cm.ticketState && !PSCMCommand(&out,&cm,PS_CM_OWNERSHIP,11));
    response[9]=8;
    response[24]++;
    assert(PSCMRead(&cm,owned,&status)==PS_CM_LIBRARY && cm.library==PS_LIBRARY_FAILED);
    assert(PSCMCommand(&out,&cm,PS_CM_LOOKUP,9));
    response[9]=9;
    response[20]=0;
    owned.n=21;
    assert(PSCMRead(&cm,owned,&status)==PS_CM_LIBRARY && cm.library==PS_LIBRARY_ABSENT);
    assert(PSCMCommand(&out,&cm,PS_CM_LOOKUP,10));
    response[9]=10;
    response[18]=15;
    assert(PSCMRead(&cm,owned,&status)==PS_CM_LIBRARY && cm.library==PS_LIBRARY_FAILED && cm.libraryError==15);
    assert(PSCMCommand(&out,&cm,PS_CM_HEARTBEAT,0));
    assert(out.data[0]==191 && out.data[1]==2);
    assert(PSCMRead(&cm,(PSBytes){out.data,out.n},&status)==PS_CM_PULSE);
    assert(PSCMCommand(&out,&cm,PS_CM_DISCONNECT,0) && out.data[0]==194);
    accepted[0]=245;
    accepted[20]=6;
    assert(PSCMRead(&cm,input,&status)==PS_CM_END && status==6);
    assert(!cm.user && !cm.session && !cm.library && !PSCMCommand(&out,&cm,PS_CM_LOOKUP,7));
}

static void ownership_on_reconnect(void) {
    // Opaque test data for the metadata filter only. The game still verifies
    // the signature on real ownership tickets on every launch.
    const uint64_t user=0x0110000100000021ULL;
    uint8_t bytes[50+128]={50,0,0,0,4,0,0,0,33,0,0,0,1,0,16,1,196,29,5,0};
    bytes[32]=10;
    bytes[36]=100;
    PSBytes prior={bytes,sizeof bytes};
    assert(PSCMTicketExpiry(prior,user)==100);
    assert(!PSCMTicketExpiry(prior,user+1));
    assert(!PSCMTicketExpiry((PSBytes){0},user));
    for (unsigned n=0;n<sizeof bytes;n++) assert(!PSCMTicketExpiry((PSBytes){bytes,n},user));
    bytes[16]++;
    assert(!PSCMTicketExpiry(prior,user));
    bytes[16]--;
    bytes[32]=100;
    assert(!PSCMTicketExpiry(prior,user));
    bytes[32]=10;

    PSCM cm={.user=user,.library=PS_LIBRARY_LISTED};
    assert(!PSCMResumeTicket(&cm,prior,50));
    cm.session=7;
    for (unsigned library=PS_LIBRARY_UNKNOWN;library<=PS_LIBRARY_FAILED;library++) {
        cm.library=library;
        if (library!=PS_LIBRARY_LISTED) assert(!PSCMResumeTicket(&cm,prior,50));
    }
    cm.library=PS_LIBRARY_LISTED;
    cm.user++;
    assert(!PSCMResumeTicket(&cm,prior,50));
    cm.user=user;
    assert(!PSCMResumeTicket(&cm,prior,0));
    assert(!PSCMResumeTicket(&cm,prior,100));
    assert(!PSCMResumeTicket(&cm,prior,101));
    cm.query=3;
    assert(!PSCMResumeTicket(&cm,prior,50));
    cm.query=0;
    cm.ticketState=PS_TICKET_FAILED;
    assert(!PSCMResumeTicket(&cm,prior,50));
    cm.ticketState=PS_TICKET_NONE;
    assert(!PSCMCanDownload(&cm));
    assert(PSCMResumeTicket(&cm,prior,99));
    assert(cm.ticketLength==sizeof bytes && !memcmp(cm.ticket,bytes,sizeof bytes));
    assert(!PSCMResumeTicket(&cm,prior,99));
    assert(PSCMCanDownload(&cm));
    cm.session=0;
    assert(!PSCMCanDownload(&cm));
}

static void depot_jobs(void) {
    PSCM cm={.user=42,.session=73,.library=PS_LIBRARY_LISTED};
    PSFrame packet;
    PSDepotAccess grant={0};
    assert(!PSCMContentRequest(&packet,&cm,PS_DEPOT_KEY,5));
    cm.ticketState=PS_TICKET_RECEIVED;
    cm.ticketLength=50;
    cm.library=PS_LIBRARY_SHARED;
    assert(!PSCMCanDownload(&cm));
    cm.library=PS_LIBRARY_LISTED;
    cm.session=0;
    assert(!PSCMCanDownload(&cm));
    cm.session=73;
    assert(!PSCMContentRequest(&packet,&cm,PS_DEPOT_KEY,0));
    assert(PSCMContentRequest(&packet,&cm,PS_DEPOT_KEY,5));
    assert(packet.data[0]==62 && packet.data[1]==21);
    Input in={packet.data+28,packet.n-28};
    Field f;
    assert(field(&in,&f) && f.key==1 && f.value==335301);
    assert(field(&in,&f) && f.key==2 && f.value==335300 && !in.n);
    uint8_t key[59]={63,21,0,128,11,0,0,0,89,5,0,0,0,0,0,0,0,16,73,8,1,16,197,187,20,26,32,123};
    PSBytes reply={key,sizeof key};
    assert(PSCMContentReply(&cm,reply,PS_DEPOT_KEY,6,&grant)==PS_FRAME_IGNORE);
    key[18]=74;
    assert(PSCMContentReply(&cm,reply,PS_DEPOT_KEY,5,&grant)==PS_FRAME_BAD);
    key[18]=73;
    key[20]=15;
    assert(PSCMContentReply(&cm,reply,PS_DEPOT_KEY,5,&grant)==PS_FRAME_BAD);
    key[20]=1;
    key[22]=196;
    assert(PSCMContentReply(&cm,reply,PS_DEPOT_KEY,5,&grant)==PS_FRAME_BAD);
    key[22]=197;
    for (unsigned i=0;i<sizeof key;i++)
        assert(PSCMContentReply(&cm,(PSBytes){key,i},PS_DEPOT_KEY,5,&grant)!=PS_FRAME_REPLY);
    assert(grant.key[0]==0);
    assert(PSCMContentReply(&cm,reply,PS_DEPOT_KEY,5,&grant)==PS_FRAME_REPLY && grant.key[0]==123);
    assert(PSCMContentRequest(&packet,&cm,PS_MANIFEST_CODE,6));
    assert(packet.data[0]==151);
    unsigned skip=8+packet.data[4];
    in=(Input){packet.data+skip,packet.n-skip};
    assert(field(&in,&f) && f.key==1 && f.value==335300);
    assert(field(&in,&f) && f.key==2 && f.value==335301);
    assert(field(&in,&f) && f.key==3 && f.value==2962083928887153929ULL && !in.n);
    uint8_t code[]={147,0,0,128,11,0,0,0,89,6,0,0,0,0,0,0,0,104,1,8,0};
    reply=(PSBytes){code,sizeof code};
    assert(PSCMContentReply(&cm,reply,PS_MANIFEST_CODE,6,&grant)==PS_FRAME_BAD);
    code[20]=11;
    code[18]=15;
    assert(PSCMContentReply(&cm,reply,PS_MANIFEST_CODE,6,&grant)==PS_FRAME_BAD && !grant.code);
    code[18]=1;
    assert(PSCMContentReply(&cm,reply,PS_MANIFEST_CODE,6,&grant)==PS_FRAME_REPLY && grant.code==11);
    assert(!PSCMTokenRequest(&packet,&cm,BYTES("cache.steamcontent.com/other"),7));
    assert(PSCMTokenRequest(&packet,&cm,BYTES("cache1-sto2.steamcontent.com"),7));
    uint8_t token[]={147,0,0,128,11,0,0,0,89,7,0,0,0,0,0,0,0,104,1,10,3,'a','=','b',16,33};
    reply=(PSBytes){token,sizeof token};
    assert(PSCMContentReply(&cm,reply,PS_CDN_TOKEN,7,&grant)==PS_FRAME_REPLY && !strcmp(grant.token,"a=b"));
    token[23]='\n';
    assert(PSCMContentReply(&cm,reply,PS_CDN_TOKEN,7,&grant)==PS_FRAME_BAD);
}

int main(void) {
    depot_jobs();
    ownership_on_reconnect();
    routing();
    approval();
    interrupted_poll();
    optional_fields();
    native_session();
    framing();
    return 0;
}
