/* Holder-only interoperability for an already initialized local player. */
#ifndef XCX_COOP_NATIVE_PLAYER_BINDING_H
#define XCX_COOP_NATIVE_PLAYER_BINDING_H
#include "cpu.h"
#include <stdatomic.h>

typedef int (*XcxNativePlayerRead)(uint64_t,void *,size_t);
typedef uint64_t (*XcxNativePlayerResolve)(uint32_t);
typedef struct XcxNativePlayerBinding {
    uint64_t actor,component,object,control,native_id,local_peer,guest_tls;
    uint32_t handle;
    int32_t character_slot;
    /* V212: the same holder protocol for the local player's Skell (registry
       section 11): actor type 4, the Skell class vtable 0x1c553c8 and the
       control vtable the original +0x220 creation returned; the player-only
       actor flag bit 5 is not required. Zero keeps the type-3 player rules. */
    uint32_t skell;
    uint64_t control_vtable;
    /* V219: the player is riding a Skell (the caller read party selector 0
       for character_slot). A pilot's actor flags are 0x10000006: bit 5, the
       "controlled character" bit of a player on foot (0x1000002f), moved to
       the ridden Skell. V218 manual: after a fast travel both players arrived
       riding, the player-only bit-5 rule refused the re-attach, and the
       players layer quarantined for the session. The actor is identified by
       handle, type and party slot either way. Zero keeps the on-foot rule. */
    uint32_t riding;
    /* V308: the actor is an AI follower of this game's party (user's V307
       session: flags 0x1002000f, the attach refused by the bit-5 rule). Bit 5
       is the "controlled character" bit of this game's own player on foot; a
       follower never carries it. The actor is identified by handle, type and
       party slot as before. Zero keeps the player rule. */
    uint32_t follower;
} XcxNativePlayerBinding;
typedef struct XcxNativePlayerBindingState {
    /* Zero initialize once; never reset a consumed or uncertain attempt. */
    atomic_uint busy;
    unsigned attempted,phase,created_component; /* phase0 unused/rejected,1 attached,2 detached,3 uncertain */
    uint64_t owner_thread;
    XcxNativePlayerBinding binding;
} XcxNativePlayerBindingState;
enum XcxNativePlayerBindingResult {
    XCX_NATIVE_PLAYER_BINDING_DISABLED=0,
    XCX_NATIVE_PLAYER_BINDING_CONFIRMED=1,
    XCX_NATIVE_PLAYER_BINDING_ARGUMENT=-1,
    XCX_NATIVE_PLAYER_BINDING_USED=-2,
    XCX_NATIVE_PLAYER_BINDING_GUARD=-3,
    XCX_NATIVE_PLAYER_BINDING_BUSY=-4,
    XCX_NATIVE_PLAYER_BINDING_UNCERTAIN=-5
};
/* Caller retains the original registered type3 object's strong owner through
   detach, validates current local master/party/world/session and enters at that
   actor's own inline1edd94 hook. The read/resolve callbacks cannot mutate or
   invoke guest code. No automatic startup, replacement, actor creation, state
   initialization, role changes or native-ID writes occur here.

   Attach implements123e08..123e5c's empty-holder weak-owner protocol using the
   genuine SDK add/release functions. component==0 requires the actor slot to
   be empty; the exact f3edc network-only allocator/constructor/install/enable
   calls create it. An existing component must already be initialized/enabled.
   Next ordinary1feaf0 update performs publication.
   Detach needs the same live generation/component and exact pair; it clears
   only our pair then releases its weak owner. If this helper created the
   component, original1ed5c4 deletes it and clears the holder instead. Caller
   must detach BEFORE retiring its strong object owner or native controller.
   Both preserve Cpu and host FP control.
   Rejections make no writes; post-dispatch uncertainty is quarantined, never
   automatically retried. This does not establish global worker exclusion. */
int xcx_native_player_binding_attach(int,XcxNativePlayerBindingState *,Cpu *,
    uint64_t update_actor,const XcxNativePlayerBinding *,XcxNativePlayerRead,XcxNativePlayerResolve);
int xcx_native_player_binding_detach(int,XcxNativePlayerBindingState *,Cpu *,
    uint64_t update_actor,XcxNativePlayerRead,XcxNativePlayerResolve);
/* V219 diagnostic: which read-only check the last GUARD result came from
   (for example "call path", "actor flags", "network component", "holder not
   empty"; the groups are named in snapshot() and attach). A GUARD rejection
   made no write and no native call, so a caller may reset its state and try
   again on a later update. */
const char *xcx_native_player_binding_guard(void);
#endif
