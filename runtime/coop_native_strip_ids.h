/* V268: which retired enemy ids have their removal records cut out of an
   outbound carrier that failed its framing (coop_native_player_flow.c
   xcx_native_player_flow_strip_removal). Pure. */
#ifndef XCX_COOP_NATIVE_STRIP_IDS_H
#define XCX_COOP_NATIVE_STRIP_IDS_H
#include <stdint.h>
/* Keeps, in order, the ids for which passes(id) is 0 and returns their number.
   passes: the id is a shared natural enemy that died or left, whose original
   removal the outbound admission lets through. */
static inline unsigned xcx_native_strip_ids(uint64_t *ids,unsigned count,int (*passes)(uint64_t)){
    unsigned kept=0;
    for(unsigned i=0;i<count;i++)if(!passes || !passes(ids[i]))ids[kept++]=ids[i];
    return kept;
}
#endif
