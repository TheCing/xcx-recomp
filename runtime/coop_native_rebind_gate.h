/* V267: what the player flow gate does with a carrier while this game's world
   is being rebuilt (coop_native_player_flow.c packet()). Pure. */
#ifndef XCX_COOP_NATIVE_REBIND_GATE_H
#define XCX_COOP_NATIVE_REBIND_GATE_H
enum { XCX_REBIND_HOLD_PROPERTIES=0, XCX_REBIND_ROSTER_ONLY=1 };
/* properties: the carrier has a player or enemy property section (records,
   acknowledgements, fragments, controls, removals); opaque: it has Skell
   records, acknowledgements or controls; fresh_defeat: its reliable part holds
   a defeat the property state must follow. Only a carrier with none of these
   is the reliable channel alone. */
static inline int xcx_native_rebind_gate(int properties,int opaque,int fresh_defeat){
    return (!properties && !opaque && !fresh_defeat)?XCX_REBIND_ROSTER_ONLY:XCX_REBIND_HOLD_PROPERTIES;
}
#endif
