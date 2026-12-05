#include "coop_enemy_hp_gate.h"

int xcx_coop_enemy_hp_gate(const XcxCoopEnemyHpGateInput *input,
    XcxCoopEnemyHpGatePermit *permit) {
    if (permit) permit->damage=0;
    if (!input || !permit) return XCX_COOP_HP_GATE_ARGUMENT;
    if (input->max_hp<=0 || input->current_hp<=0 || input->current_hp>input->max_hp ||
        input->target_hp<=0 || input->target_hp>=input->current_hp ||
        (int64_t)input->target_hp*5<(int64_t)input->max_hp*4)
        return XCX_COOP_HP_GATE_HP;
    /* Ordinary damage eligibility, existing pause/readiness exclusions, and
       the selective-cleanup marker. d2.bit6 is d0-word.bit22. */
    if (!(input->actor_flags&(1u<<3)) ||
        (input->actor_flags&((1u<<6)|(1u<<16)|(1u<<22))) ||
        input->cleanup_flags>255 || (input->cleanup_flags&6))
        return XCX_COOP_HP_GATE_FLAGS;
    if (!input->update_actor || input->cached_owner!=input->update_actor)
        return XCX_COOP_HP_GATE_OWNER;
    if (input->callback) return XCX_COOP_HP_GATE_CALLBACK;
    if (input->getter_ready!=1) return XCX_COOP_HP_GATE_GETTER;
    /* FPCR.RMode22..23; exception enables8..12 and15. DN/FZ do not affect
       these strictly positive normal finite values and remain permitted. */
    if (input->native_fpcr&((3ull<<22)|(31ull<<8)|(1ull<<15)))
        return XCX_COOP_HP_GATE_FP;
    if (input->threshold>100 || input->latch>1 ||
        (input->threshold>76 && input->latch!=1))
        return XCX_COOP_HP_GATE_THRESHOLD;
    permit->damage=input->current_hp-input->target_hp;
    return XCX_COOP_HP_GATE_PERMITTED;
}
