#ifndef XCX_COOP_NATIVE_ACTION_EQUIPPED_H
#define XCX_COOP_NATIVE_ACTION_EQUIPPED_H
#include <stdint.h>

/* Captured native equipped descriptors, not permission derived from a packet.
   The authority also checks both current owners' complete resource bodies and
   each callback's initialized dependencies before the original handler runs. */
typedef struct XcxNativeEquippedArt {
    uint16_t id,family,kind,history,field74,targets;
    uint8_t charge[2],effect,actor_flag;
} XcxNativeEquippedArt;
static inline const XcxNativeEquippedArt *xcx_native_equipped_art(unsigned index){
    static const XcxNativeEquippedArt arts[5]={
        {64,8,1,1,1,0,{1,2},1,0},
        {19,2,8,5,3,2,{5,6},1,0},
        {17,2,3,2,1,0,{15,15},0,0},
        {69,8,8,6,6,3,{7,8},1,1},
        {18,2,3,2,2,0,{1,2},0,0}
    };
    return index<=2?&arts[index]:index==6?&arts[3]:index==7?&arts[4]:0;
}
#endif
