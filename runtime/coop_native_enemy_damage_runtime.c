#include "coop_native_admission.h"
#include "coop_native_enemy_damage_runtime.h"
#include "coop_native_enemy_damage.h"
#include "coop_native_enemy_damage_callbacks.h"
#include "cfg.h"
#include "host.h"
#include "platform/platform.h"
#include <string.h>

enum { MAX_REQUESTS=8, TRACE_LIMIT=64 };
static const char *refusal="native enemy damage disabled";
static unsigned admitted[2],refused[2];
static uint16_t admitted_sequences[2][TRACE_LIMIT];
static const char *reported[2][12];
const char *xcx_native_enemy_damage_runtime_refusal(void){return refusal;}
static int config(const char *key,const char *value){const char *p=cfg_get(key);return p&&!strcmp(p,value);}
static int enabled(void){
    return config("XCX_NATIVE_ENEMY_DAMAGE","living")&&config("XCX_NATIVE_ENEMY_ACTIONS","reserved")&&
        config("XCX_NATIVE_ACTIONS","basic")&&config("XCX_NATIVE_COMBAT","living")&&
        config("XCX_COOP_MODE","off")&&
        (config("XCX_NATIVE_SESSION","host")||config("XCX_NATIVE_SESSION","guest"));
}
static int held(const char *why){refusal=why?why:"enemy damage prerequisite unavailable";return 0;}
typedef struct DamageSample {
    XcxNativeEnemyDamageOwnerSample owner;
    XcxNativeEnemyDamageCallbacksSample callbacks;
} DamageSample;
static int authorize_checked(const XcxNativeCombatContext *context,const XcxNativeCombatFrame *frame,
    int32_t *hp,uint64_t *pending){
    if(!enabled())return held("native enemy damage disabled");
    unsigned count=context->damage_prefix_count;
    uint64_t earlier=context->damage_prefix_amount;
    if(count>=MAX_REQUESTS || (!count && (earlier || context->damage_prefix_target)) ||
       (count && (context->phase==XCX_NATIVE_COMBAT_SEND || context->retained_queue ||
        context->damage_prefix_target!=frame->target_id || earlier<count ||
        earlier>(uint64_t)count*INT32_MAX)))
        return held("enemy damage carrier prefix");
    DamageSample before,after;const char *why=NULL;Cpu *cpu=kern_cpu();
    memset(&before,0,sizeof before);memset(&after,0,sizeof after);*pending=0;*hp=0;
    if(!xcx_native_enemy_damage_owner_sample(cpu,context,frame,&before.owner,&why)||
       !xcx_native_enemy_damage_callbacks_sample(context,&before.owner,&before.callbacks,&why))return held(why);
    *hp=before.owner.target.hp;
    /* The roster gate supplies earlier complete fresh hits from this carrier.
       Count each amount once alongside existing native jobs; hypothetical
       copies would hold safe hits indefinitely as the player's HP falls.
       SEND does not execute guest callbacks or spend the recipient budget. */
    /* EXPERIMENT (relaxed): a hit on a downed recipient is admitted without
       the positive-HP budget; the original damage job skips a depleted target. */
    int downed_relaxed=(config("XCX_NATIVE_ADMISSION","relaxed")||config("XCX_NATIVE_ADMISSION","passthrough")) && *hp==0 && frame->amount>0;
    if(before.owner.recipient && !downed_relaxed){
        if(!before.owner.fresh||*hp<=0||frame->amount<=0||
           !xcx_native_combat_queue_sample(before.owner.target.handle,pending,&why))return held(why);
        uint64_t room=(uint64_t)*hp-1;
        /* Non-lethal hits keep the positive budget. A lethal hit is admitted
           only alone: no queued native damage job and no earlier hit in this
           carrier, so exactly one original job crosses zero. Otherwise it waits
           (transient) until the native queue drains. */
        int lethal_alone=!*pending && !earlier && !count && (uint64_t)frame->amount>room;
        if(!lethal_alone && (*pending>=room || earlier>=room-*pending ||
           (uint64_t)frame->amount>room-*pending-earlier))
            return held("enemy damage positive HP queued budget");
    }
    /* Bracket all callback resources and the queue with the exact owner. No
       native execution or external mutation occurs in an admission callback. */
    if(!xcx_native_enemy_damage_callbacks_sample(context,&before.owner,&after.callbacks,&why)||
       !xcx_native_enemy_damage_owner_sample(cpu,context,frame,&after.owner,&why))return held(why);
    if(memcmp(&before,&after,sizeof before))return held("enemy damage combined snapshot changed");
    refusal="native enemy damage admitted";return 1;
}
static int authorize_guarded(void *unused,const XcxNativeCombatContext *context,const XcxNativeCombatFrame *frame,
    const unsigned char *bytes,size_t size){
    (void)unused;int32_t hp=0;uint64_t pending=0;int result=authorize_checked(context,frame,&hp,&pending);
    unsigned role=(unsigned)context->local_peer-1;
    /* The host's view of the guest's HP trails the guest's own: V125 sent
       three hits at "70 HP"; the first defeated the guest and the later two
       reached a downed recipient and wedged the reliable stream. After one
       fresh lethal publication, hold other fresh hits on that target until the
       host sees its HP change (zero once defeated, or higher once revived). */
    static struct { uint64_t target; int32_t hp; uint16_t sequence; } lethal;
    if(result && context->phase==XCX_NATIVE_COMBAT_SEND && !context->retained_queue){
        if(lethal.target==frame->target_id && hp>lethal.hp)lethal.target=0;
        if(lethal.target==frame->target_id && context->sequence!=lethal.sequence){
            result=held("enemy damage lethal hit already in flight");
        }else if(frame->amount>=hp && hp>0){
            lethal.target=frame->target_id;lethal.hp=hp;lethal.sequence=context->sequence;
        }
    }
    if(role>1||!strcmp(refusal,"native enemy damage disabled"))return result;
    if(result){
        if(!context->retained_queue&&context->phase!=XCX_NATIVE_COMBAT_RECEIVE&&admitted[role]<TRACE_LIMIT){
            /* Repeated SEND validation is not a new delivered message. Keep
               the bounded evidence available for later native sequences. */
            for(unsigned i=0;i<admitted[role];i++)if(admitted_sequences[role][i]==context->sequence)return result;
            static const char digits[]="0123456789abcdef";char hex[145];
            if(size>72)return held("enemy damage diagnostic envelope bounds");
            for(size_t i=0;i<size;i++){hex[2*i]=digits[bytes[i]>>4];hex[2*i+1]=digits[bytes[i]&15];}hex[2*size]=0;
            admitted_sequences[role][admitted[role]++]=context->sequence;
            rt_log("native enemy damage admitted: ms %llu role %s phase %u sequence %u source %llx target %llx amount %d control %08x hp %d pending %llu bytes %u hex %s; original reliable dispatch only, not a damage receipt",
                (unsigned long long)plat_now_ms(),role?"guest":"host",context->phase,context->sequence,
                (unsigned long long)frame->source_id,(unsigned long long)frame->target_id,frame->amount,frame->control,hp,
                (unsigned long long)pending,(unsigned)size,hex);
        }
    }else if(refused[role]<12){
        for(unsigned i=0;i<refused[role];i++)if(!strcmp(reported[role][i],refusal))return result;
        reported[role][refused[role]++]=refusal;
        rt_log("native enemy damage refused: ms %llu role %s phase %u sequence %u retained %u first-reason %s; hp %d pending %llu amount %d prefix-count %u prefix-amount %llu; admission does not alter native state",
            (unsigned long long)plat_now_ms(),role?"guest":"host",context->phase,context->sequence,context->retained_queue,refusal,
            hp,(unsigned long long)pending,frame->amount,context->damage_prefix_count,
            (unsigned long long)context->damage_prefix_amount);
    }
    return result;
}
/* Passthrough (experimental): the guarded authority still runs and keeps its
   bookkeeping; a gameplay refusal is logged and the frame goes to the original
   multiplayer handlers. A disabled feature still refuses. The admission
   wrapper already checked framing, peer direction and ID namespaces. */
static int authorize(void *unused,const XcxNativeCombatContext *context,const XcxNativeCombatFrame *frame,
    const unsigned char *bytes,size_t size){
    int accepted=authorize_guarded(unused,context,frame,bytes,size);
    static unsigned notes;
    if(accepted!=1 && strcmp(refusal,"native enemy damage disabled") && xcx_native_passthrough_note(&notes,"enemy damage authority",refusal))accepted=1;
    return accepted;
}
void rt_native_enemy_damage_register(void){
    if(enabled()&&xcx_native_enemy_damage_set_authority(authorize,NULL))
        rt_log("native enemy damage: owned host enemy to guest human admission enabled; original callbacks and positive HP queue budget");
}
