#pragma once
#include <stdint.h>
typedef struct { const uint8_t *p; unsigned n; } PSBytes;

// An in-memory device confirmation challenge, never a signed-in session.
// Times use the same monotonic clock in milliseconds. One poll at a time.
typedef struct {
    uint64_t client, next, deadline, account;
    unsigned interval, count, pending, method;
    uint8_t request[64];
    unsigned reconnected;
} PSGuard;

enum { PS_DIRECT=1, PS_EMAIL_CODE, PS_DEVICE_CODE, PS_DEVICE_CONFIRM };
enum { PS_GUARD_STOP, PS_GUARD_WAIT, PS_GUARD_HANDOFF, PS_GUARD_UNNAMED };
void PSGuardClear(PSGuard *);
int PSGuardBegin(PSGuard *,unsigned result,const uint8_t *,unsigned size,uint64_t now);
unsigned PSGuardPoll(PSGuard *,uint64_t now,uint8_t *,unsigned capacity);
int PSGuardReconnect(PSGuard *,uint64_t now);
unsigned PSGuardReply(PSGuard *,unsigned result,const uint8_t *,unsigned size,uint64_t now);
enum { PS_GUARD_TESTS=12 };
unsigned PSGuardExercise(void);
