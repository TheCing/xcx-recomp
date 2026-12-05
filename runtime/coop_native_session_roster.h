/* Read-only admission for original manager event0x515 reliable messages. */
#ifndef XCX_COOP_NATIVE_SESSION_ROSTER_H
#define XCX_COOP_NATIVE_SESSION_ROSTER_H
#include "coop_native_session_assembly.h"
/* Caller retains session, controller and backend peer on their serialized
   owner boundary. Slot3 is weak; the native manager's owning vector must
   still contain the child. Recheck immediately before native dispatch.
   No native calls, writes, allocation, reference acquisition or network IO.
   Receive accepts only the current sequence, bounded partial assembly, and
   original channel0 startup metadata. An explicitly installed combat
   authority may additionally admit one complete72-byte guest damage frame;
   a separate opt-in action authority handles complete bounded player-event batches.
   incomplete gameplay bodies and unknown future queued messages refuse.
   Send additionally compares every emitted fragment with its native queue.
   1 permits this exact packet; 0 refuses it. */
int xcx_native_session_roster_admit(uint64_t controller,uint64_t session,
    uint64_t peer,uint64_t peer_control,uint64_t local,uint64_t remote,
    const void *bytes,size_t size,XcxNativeSessionRead);
int xcx_native_session_roster_send_admit(uint64_t controller,uint64_t session,
    uint64_t peer,uint64_t peer_control,uint64_t local,uint64_t remote,
    const void *bytes,size_t size,XcxNativeSessionRead);
/* Same owned/coherent checks as receive admission, with the combat authority
   callback marked PRE_DISPATCH. Invoke immediately before the original
   reliable native parser, never as a replacement for its sequence handling. */
int xcx_native_session_roster_dispatch_admit(uint64_t controller,uint64_t session,
    uint64_t peer,uint64_t peer_control,uint64_t local,uint64_t remote,
    const void *bytes,size_t size,XcxNativeSessionRead);
/* RECEIVE or PRE_DISPATCH only, with the same complete-packet admission.
   Clear defeat_actor on entry; commit its owned actor ID only after a complete
   fresh defeat frame and coherent second snapshot. Old sequences, metadata,
   ACKs and ordinary actions return zero there. No persistent history is added.
   A fresh defeat cannot share this carrier with another fresh player action,
   because that action could change the idle state before native queue drain. */
int xcx_native_session_roster_defeat_admit(unsigned phase,uint64_t controller,uint64_t session,
    uint64_t peer,uint64_t peer_control,uint64_t local,uint64_t remote,
    const void *bytes,size_t size,XcxNativeSessionRead,uint64_t *defeat_actor);
/* Diagnostic only: the check that last refused a roster on this thread and
   the native sequences it compared. Never authority. */
const char *xcx_native_session_roster_reason(unsigned *value,unsigned *expected);
const char *xcx_native_session_roster_detail(void);
/* Experimental passthrough flag (0 by default; the runtime sets it from
   native_admission = passthrough) and the count of decisions it overrode. */
extern int xcx_native_roster_passthrough;
extern unsigned xcx_native_roster_passthrough_count;
/* V200 diagnostic: called once per complete gameplay message the roster
   checks (before any authority), with the local peer, phase and sequence.
   Read-only; NULL (default) disables it. */
extern void (*xcx_native_roster_frame_observer)(unsigned local_peer,unsigned phase,uint16_t sequence,const void *bytes,size_t size);
/* Before the original sender appends one complete combat frame to native TX.
   Same owned queue snapshot and authority; no enqueue, sequence increment or
   reservation occurs here. The owner invokes the native consumer immediately. */
int xcx_native_session_roster_enqueue_admit(uint64_t controller,uint64_t session,
    uint64_t peer,uint64_t peer_control,uint64_t local,uint64_t remote,
    const void *frame,size_t size,XcxNativeSessionRead);
/* Immediate owner-thread observation around one original native enqueue.
   A ticket is neither authority nor a reservation, and must not outlive the
   caller's retained owner scope. Prepare clears it on failure. Confirm uses
   retained-message authority and requires exactly one new sequence and the
   unchanged envelope at the newest native TX position. It does not consume
   the ticket, dispatch gameplay, or prove transport delivery. */
/* In-flight reliable TX messages one peer may hold (the native deque). */
/* V208: snapshot capacity of the original reliable TX/RX queues (was 8). */
enum { XCX_NATIVE_ROSTER_TX_MESSAGES = 32 };
typedef struct XcxNativeEnqueueTicket {
    uint64_t child,child_control;
    uint16_t sequence;
    unsigned count;
} XcxNativeEnqueueTicket;
int xcx_native_session_roster_enqueue_prepare(uint64_t controller,uint64_t session,
    uint64_t peer,uint64_t peer_control,uint64_t local,uint64_t remote,
    const void *frame,size_t size,XcxNativeSessionRead,XcxNativeEnqueueTicket *);
int xcx_native_session_roster_enqueue_confirm(uint64_t controller,uint64_t session,
    uint64_t peer,uint64_t peer_control,uint64_t local,uint64_t remote,
    const void *frame,size_t size,XcxNativeSessionRead,const XcxNativeEnqueueTicket *);
#endif
