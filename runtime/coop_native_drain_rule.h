/* V272: when the host's action batch is drained for the players alone
   (coop_native_action_drain.c rt_native_action_drain). Pure. */
#ifndef XCX_COOP_NATIVE_DRAIN_RULE_H
#define XCX_COOP_NATIVE_DRAIN_RULE_H
#include <stdint.h>
/* How long a batch is left for the shared drain while shared enemies exist
   and none is bound. A spawn or load stalls the game for a fraction of a
   second (V271 session: about 500 ms); a state that lasts this long is not a
   stall, and the players' own actions must not wait behind it for good. */
enum { XCX_DRAIN_SHARED_WAIT = 2000 };
/* result: the shared drain's result (0: it did nothing); bound: shared enemies
   it found bound this instant; present: slots holding a shared enemy at all;
   waited: how long, in ms, shared enemies have been present with none bound.
   The players' drain forwards the players' and the Skell's records and drops
   every other record of the batch, so it takes a batch only when no shared
   enemy exists whose records the batch could hold, or when the wait is over. */
static inline int xcx_native_drain_players_alone(int result,unsigned bound,int passthrough,unsigned present,uint64_t waited){
    if(result || bound || !passthrough)return 0;
    return !present || waited>=XCX_DRAIN_SHARED_WAIT;
}
/* The actors a packed action batch names (the id leads the body of every
   0x2xxxx record: counters 0x20205, events 0x20302, targets 0x20203,
   reservations 0x20513). Returns 1 when waits(id) answers 1 for one of them. */
#include <string.h>
#include <stddef.h>
static inline int xcx_native_drain_batch_waits(const void *bytes,size_t size,int (*waits)(uint64_t)){
    const unsigned char *p=bytes;size_t off=16;
    if(!bytes || !waits || size<24)return 0;
    while(off+8<=size){
        uint32_t h;memcpy(&h,p+off,4);size_t len=((h>>8)&255u)*8u;
        if(len>size-off-8)return 0;
        if((h&0xff0000u)==0x20000u && len>=8){uint64_t id;memcpy(&id,p+off+8,8);if(waits(id))return 1;}
        off+=8+len;
    }
    return 0;
}
#endif
