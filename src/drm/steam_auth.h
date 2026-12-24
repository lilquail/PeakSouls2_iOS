#pragma once
#include "steam_guard.h"
typedef struct { uint8_t data[9216]; unsigned n; } PSFrame;
typedef struct {
    uint8_t der[270];
    uint64_t timestamp;
} PSRSAKey;

enum { PS_HELLO,PS_KEY,PS_BEGIN,PS_CODE,PS_POLL };
int PSAuthFrame(PSFrame *,unsigned action,uint64_t job,PSBytes name,PSBytes secret,
                uint64_t stamp,PSGuard *,uint64_t now,int remember);
int PSAuthKey(PSBytes,PSRSAKey *);
int PSAuthRenewal(PSBytes,PSBytes *,PSBytes *);
int PSAuthEndpoint(const char *,unsigned size);
enum { PS_FRAME_BAD=-1, PS_FRAME_IGNORE, PS_FRAME_REPLY, PS_FRAME_MULTI };
int PSAuthRead(PSBytes,uint64_t job,PSBytes *body,unsigned *result);

// Native Steam connection. No account data is exposed to the offline guest.
enum { PS_LIBRARY_UNKNOWN, PS_LIBRARY_PENDING, PS_LIBRARY_LISTED, PS_LIBRARY_ABSENT,
       PS_LIBRARY_SHARED, PS_LIBRARY_FAILED };
enum { PS_TICKET_NONE, PS_TICKET_PENDING, PS_TICKET_RECEIVED, PS_TICKET_FAILED, PS_TICKET_TIMEOUT };
typedef struct {
    uint64_t expected, user, query;
    uint32_t session, heartbeat, library, libraryError;
    uint64_t ticketJob;
    uint32_t ticketState, ticketResult;
    uint32_t ticketLength;
    uint8_t ticket[1024];
} PSCM;
enum { PS_CM_BAD=-1, PS_CM_SKIP, PS_CM_ONLINE, PS_CM_LIBRARY, PS_CM_END, PS_CM_PULSE, PS_CM_TICKET };
enum { PS_CM_LOOKUP, PS_CM_HEARTBEAT, PS_CM_DISCONNECT, PS_CM_OWNERSHIP };
int PSCMLogon(PSFrame *,PSBytes name,PSBytes renewal,uint32_t instance,int remember);
int PSCMCommand(PSFrame *,PSCM *,unsigned action,uint64_t job);
int PSCMExpireQuery(PSCM *);
int PSCMRead(PSCM *,PSBytes frame,unsigned *status);
int PSCMSaved(PSBytes record,PSBytes *account,PSBytes *renewal);
// Only for ownership tickets already received on a verified Steam connection.
// The game's own verification still receives the full, unmodified ticket.
uint32_t PSCMTicketExpiry(PSBytes ticket,uint64_t user);
int PSCMResumeTicket(PSCM *,PSBytes ticket,uint64_t now);

// Content jobs use the live CM session only. Never persist their responses.
enum { PS_DEPOT_KEY, PS_MANIFEST_CODE, PS_CDN_TOKEN };
typedef struct { uint8_t key[32]; uint64_t code; char token[2049]; } PSDepotAccess;
int PSCMCanDownload(const PSCM *);
int PSCMContentRequest(PSFrame *,const PSCM *,unsigned action,uint64_t job);
int PSCMTokenRequest(PSFrame *,const PSCM *,PSBytes host,uint64_t job);
int PSCMContentReply(const PSCM *,PSBytes,unsigned action,uint64_t job,PSDepotAccess *);
