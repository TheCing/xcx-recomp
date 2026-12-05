/* V269: whether the player flow gate lets a carrier with an enemy removal
   record pass (coop_native_player_flow.c packet()). Pure. */
#ifndef XCX_COOP_NATIVE_REMOVAL_GATE_H
#define XCX_COOP_NATIVE_REMOVAL_GATE_H
/* passthrough: the original's removal records are not judged (the original
   reader acknowledges a removal of an object it does not hold and does
   nothing else, 0xbbbe54..0xbbbf30 and 0xbaf85c). Other modes keep the
   milestone-2 rule: host outbound for an enemy it recorded as dead, guest
   inbound for one it holds or followed to its death. */
static inline int xcx_native_removal_gate(int passthrough,int outbound,unsigned role,int host_dead,int guest_holds){
    if(passthrough)return 1;
    if(outbound && role==1)return host_dead!=0;
    if(!outbound && role==2)return guest_holds!=0;
    return 0;
}
#endif
