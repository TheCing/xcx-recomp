// Host check of runtime/session_answers.c (the answer table for the game's online checks): owners and
// rows, the order rows are tried in, clashes, and the entry hook's answer by check and return address. Run by
// tests/session_answers_test.py. No game files; the sites are made up except Simulated Online's own four.
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "../runtime/session_answers.c"

#define T SESSION_TEST_CHECK   // the check most cases ask about

// ---- stubs for what session_answers.c reaches
static int ext_on;
int online_ext_on(void) { return ext_on; }
static RtLoaded main_mod = {"main", 0x7000000000ull, 0x3000000ull, 0, 0, 0, 0, 0, 0};
const RtLoaded *ldr_module(int i) { return i == 0 ? &main_mod : NULL; }
static char last_log[512];
static int logs;
void rt_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(last_log, sizeof last_log, fmt, ap);
    va_end(ap);
    logs++;
}

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s (log: %s)\n", __FILE__, __LINE__, #c, last_log); fails++; } } while (0)

static void reset(void) {
    memset(owners, 0, sizeof owners), owner_count = 0;
    memset(rows, 0, sizeof rows), row_count = 0;
    memset(seen.keys, 0, sizeof seen.keys), memset(clashed.keys, 0, sizeof clashed.keys);
    seen.full_said = clashed.full_said = 0;
    ext_on = 1;
}

static Cpu cpu0;   // a call with nothing in particular in its registers
static int yes(Cpu *c, uint32_t site) { (void)c, (void)site; return 1; }
static int no(Cpu *c, uint32_t site) { (void)c, (void)site; return 0; }
static int mine;   // "our own call is running"
static int ours(Cpu *c, uint32_t site) { (void)c, (void)site; return mine; }
// A row that tells calls from one caller apart, as a co-op engine's do: by an argument register (x2 names an AI
// follower's party entry, 1-3) and by a return address its caller saved on the stack (sp + 0x18).
static int follower_call(Cpu *c, uint32_t site) {
    if (site != 0xc3b70 || !c) return 0;
    uint64_t saved;
    memcpy(&saved, (const void *)(uintptr_t)(c->sp + 0x18), 8);
    return c->x[2] >= 1 && c->x[2] <= 3 && saved == 0x7000562cb8ull;
}

// The hook as the generated function runs it: x30 the return address, 1 = answered with x0.
static int ask_with(uint64_t ret, uint64_t x2, uint64_t sp, uint64_t *x0) {
    Cpu c;
    memset(&c, 0, sizeof c);
    c.x[30] = ret, c.x[2] = x2, c.sp = sp;
    c.x[0] = 0xdead;
    int r = rt_session_test(&c);
    *x0 = c.x[0];
    return r;
}
static int ask(uint64_t ret, uint64_t *x0) { return ask_with(ret, 0, 0, x0); }

int main(void) {
    const uint64_t B = main_mod.base;
    uint64_t x0;

    // Nothing registered: every caller keeps the game's answer.
    reset();
    CHECK(session_answer_for(&cpu0, T, 0x1234, NULL) == SESSION_KEEP);
    CHECK(!ask(B + 0x1234, &x0) && x0 == 0xdead);

    // Owners: the same name is the same owner; there is room for eight.
    reset();
    int a = session_answer_owner("deny list"), b = session_answer_owner("allow list");
    CHECK(a == 0 && b == 1 && session_answer_owner("deny list") == 0);
    CHECK(session_answer_owner("") == -1 && session_answer_owner(NULL) == -1);
    char names[8][8];
    for (int i = 2; i < 8; i++) {
        snprintf(names[i], sizeof names[i], "o%d", i);
        CHECK(session_answer_owner(names[i]) == i);
    }
    CHECK(session_answer_owner("one too many") == -1);

    // Rows: up, down, keep; a bad answer or an unknown owner is refused.
    reset();
    a = session_answer_owner("A");
    CHECK(session_answer_row(a, T, 0x100, SESSION_UP, NULL, 0, "up"));
    CHECK(session_answer_row(a, T, 0x200, SESSION_DOWN, NULL, 0, "down"));
    CHECK(session_answer_row(a, T, 0x300, SESSION_KEEP, NULL, 0, "the game's"));
    CHECK(!session_answer_row(a, T, 0x400, 2, NULL, 0, "bad"));
    CHECK(!session_answer_row(5, T, 0x400, SESSION_UP, NULL, 0, "nobody's"));
    CHECK(!session_answer_row(-1, T, 0x400, SESSION_UP, NULL, 0, "nobody's"));
    const char *who = NULL;
    CHECK(session_answer_for(&cpu0, T, 0x100, &who) == SESSION_UP && !strcmp(who, "A"));
    CHECK(session_answer_for(&cpu0, T, 0x200, NULL) == SESSION_DOWN);
    CHECK(session_answer_for(&cpu0, T, 0x300, &who) == SESSION_KEEP && !strcmp(who, "A"));
    CHECK(session_answer_for(&cpu0, T, 0x500, &who) == SESSION_KEEP && !strcmp(who, "nobody"));

    // The hook: answers while an add-on's session is on, keyed by return address; x0 is the answer.
    CHECK(ask(B + 0x100, &x0) == 1 && x0 == 1);
    CHECK(ask(B + 0x200, &x0) == 1 && x0 == 0);
    CHECK(ask(B + 0x300, &x0) == 0 && x0 == 0xdead);   // keep: the game's code runs
    CHECK(ask(B + 0x500, &x0) == 0 && x0 == 0xdead);
    CHECK(ask(0x1000, &x0) == 0 && x0 == 0xdead);           // a caller outside main: the game's
    CHECK(ask(B + main_mod.size, &x0) == 0);
    ext_on = 0;
    CHECK(ask(B + 0x100, &x0) == 0 && x0 == 0xdead);       // no add-on session: the game answers, rows or not
    ext_on = 1;

    // Each caller is logged once per answer it gets.
    reset();
    a = session_answer_owner("A");
    session_answer_row(a, T, 0x100, SESSION_UP, NULL, 0, "up");
    logs = 0;
    ask(B + 0x100, &x0), ask(B + 0x100, &x0), ask(B + 0x104, &x0), ask(B + 0x104, &x0);
    CHECK(logs == 2);
    session_answer_row(a, T, 0x104, SESSION_DOWN, ours, SESSION_ROW_OWN_CALLS, "now and then");
    mine = 1;
    ask(B + 0x104, &x0), ask(B + 0x104, &x0);
    CHECK(logs == 3 && x0 == 0 && strstr(last_log, "main+0x45e710 from main+0x104 gets down"));
    mine = 0;
    ask(B + 0x104, &x0);
    CHECK(logs == 3);

    // A row's when(): skipped while it says no.
    reset();
    a = session_answer_owner("A");
    session_answer_row(a, T, 0x100, SESSION_DOWN, no, 0, "never");
    CHECK(session_answer_for(&cpu0, T, 0x100, NULL) == SESSION_KEEP);
    session_answer_row(a, T, 0x100, SESSION_UP, yes, 0, "always");
    CHECK(session_answer_for(&cpu0, T, 0x100, NULL) == SESSION_UP);

    // Three owners at one caller: own-call rows first, then the rest in registration order; a clash is logged once.
    reset();
    int deny = session_answer_owner("deny list"), allow = session_answer_owner("allow list");
    int sim = session_answer_owner("Simulated Online");
    session_answer_row(deny, T, 0x95ae0, SESSION_KEEP, NULL, 0, "the provider's");
    session_answer_row(allow, T, 0x95ae0, SESSION_UP, NULL, 0, "listed");
    session_answer_row(sim, T, 0x95ae0, SESSION_DOWN, ours, SESSION_ROW_OWN_CALLS, "our buff");
    mine = 0;
    logs = 0;
    CHECK(session_answer_for(&cpu0, T, 0x95ae0, &who) == SESSION_KEEP && !strcmp(who, "deny list"));
    CHECK(logs == 1 && strstr(last_log, "comes first"));
    CHECK(session_answer_for(&cpu0, T, 0x95ae0, NULL) == SESSION_KEEP && logs == 1);   // the clash only once
    mine = 1;
    CHECK(session_answer_for(&cpu0, T, 0x95ae0, &who) == SESSION_DOWN && !strcmp(who, "Simulated Online"));
    CHECK(ask(B + 0x95ae0, &x0) == 1 && x0 == 0);
    mine = 0;
    // Owners that agree don't clash.
    session_answer_row(deny, T, 0x6aa04, SESSION_DOWN, NULL, 0, "offline growth");
    session_answer_row(sim, T, 0x6aa04, SESSION_DOWN, yes, 0, "offline growth");
    logs = 0;
    CHECK(session_answer_for(&cpu0, T, 0x6aa04, &who) == SESSION_DOWN && !strcmp(who, "deny list") && logs == 0);

    // Registration order holds among plain rows whoever registers later; an own-call row registered last still wins.
    reset();
    int first = session_answer_owner("first"), second = session_answer_owner("second");
    session_answer_row(second, T, 0x10, SESSION_DOWN, NULL, 0, "");
    session_answer_row(first, T, 0x10, SESSION_UP, NULL, 0, "");
    CHECK(session_answer_for(&cpu0, T, 0x10, &who) == SESSION_DOWN && !strcmp(who, "second"));
    session_answer_row(first, T, 0x10, SESSION_UP, yes, SESSION_ROW_OWN_CALLS, "");
    CHECK(session_answer_for(&cpu0, T, 0x10, &who) == SESSION_UP && !strcmp(who, "first"));

    // A row reads the call: an argument register and a value on the caller's stack.
    reset();
    int engine = session_answer_owner("engine");
    session_answer_row(engine, T, 0xc3b70, SESSION_DOWN, follower_call, 0, "an AI follower's model");
    uint64_t stack[8] = {0};
    stack[3] = 0x7000562cb8ull;   // sp + 0x18
    uint64_t sp = (uint64_t)(uintptr_t)stack;
    CHECK(ask_with(B + 0xc3b70, 2, sp, &x0) == 1 && x0 == 0);       // follower in entry 2, the saved address matches
    CHECK(ask_with(B + 0xc3b70, 0, sp, &x0) == 0 && x0 == 0xdead);  // entry 0 (the leader): the game's
    stack[3] = 0x7000111111ull;
    CHECK(ask_with(B + 0xc3b70, 2, sp, &x0) == 0 && x0 == 0xdead);  // another saved address: the game's

    // The table holds 256 rows.
    reset();
    a = session_answer_owner("A");
    int ok = 0;
    for (int i = 0; i < 300; i++) ok += session_answer_row(a, T, (uint32_t)(0x1000 + 4 * i), SESSION_UP, NULL, 0, "");
    CHECK(ok == 256);
    CHECK(session_answer_for(&cpu0, T, 0x1000 + 4 * 255, NULL) == SESSION_UP
          && session_answer_for(&cpu0, T, 0x1000 + 4 * 256, NULL) == SESSION_KEEP);
    session_answers_log();

    // An own-calls row answers alone: the plain rows at its caller are not asked, and no clash is logged.
    reset();
    int own = session_answer_owner("own"), plain = session_answer_owner("plain");
    session_answer_row(own, T, 0x20, SESSION_DOWN, yes, SESSION_ROW_OWN_CALLS, "");
    session_answer_row(plain, T, 0x20, SESSION_UP, NULL, 0, "");
    logs = 0;
    CHECK(session_answer_for(&cpu0, T, 0x20, &who) == SESSION_DOWN && !strcmp(who, "own") && logs == 0);

    // Each owner's answer at a caller is logged, even when another owner gave the same answer there before.
    reset();
    int ra = session_answer_owner("A"), rb = session_answer_owner("B");
    session_answer_row(ra, T, 0x30, SESSION_DOWN, NULL, 0, "");
    session_answer_row(rb, T, 0x30, SESSION_DOWN, ours, SESSION_ROW_OWN_CALLS, "");
    logs = 0, mine = 0;
    ask(B + 0x30, &x0);
    mine = 1;
    ask(B + 0x30, &x0);
    CHECK(logs == 2 && strstr(last_log, "(B)"));
    mine = 0;
    // A new session logs its callers again.
    session_answers_log();
    logs = 0;
    ask(B + 0x30, &x0);
    CHECK(logs == 1 && strstr(last_log, "(A)"));
    // A row that can't be a return address is refused, and says why.
    logs = 0;
    CHECK(!session_answer_row(ra, T, 0x31, SESSION_UP, NULL, 0, "") && logs == 1 && strstr(last_log, "4-aligned"));
    CHECK(!session_answer_row(ra, T, 0x34, 7, NULL, 0, "") && strstr(last_log, "not up, down or keep"));
    CHECK(!session_answer_row(5, T, 0x34, SESSION_UP, NULL, 0, "") && strstr(last_log, "no such owner"));
    CHECK(!session_answer_row(ra, 0, 0x34, SESSION_UP, NULL, 0, "") && strstr(last_log, "no check"));
    CHECK(!session_answer_row(ra, T + 2, 0x34, SESSION_UP, NULL, 0, "") && strstr(last_log, "not a function"));

    // Rows name their check: the same caller asking two checks gets each check's own answer, clashes and log lines
    // are per check, and a hook on another check asks through session_answer_call with its own offset.
    reset();
    enum { CONNECTED = 0xc8960 };   // a made-up second check
    int g = session_answer_owner("guard"), co = session_answer_owner("co-op");
    session_answer_row(g, T, 0x40, SESSION_DOWN, NULL, 0, "session test from 0x40");
    session_answer_row(co, CONNECTED, 0x40, SESSION_UP, NULL, 0, "connected from 0x40");
    logs = 0;
    CHECK(session_answer_for(&cpu0, T, 0x40, &who) == SESSION_DOWN && !strcmp(who, "guard"));
    CHECK(session_answer_for(&cpu0, CONNECTED, 0x40, &who) == SESSION_UP && !strcmp(who, "co-op"));
    CHECK(session_answer_for(&cpu0, 0xc8908, 0x40, &who) == SESSION_KEEP && !strcmp(who, "nobody"));
    CHECK(logs == 0);   // different checks: no clash
    session_answer_row(g, CONNECTED, 0x40, SESSION_DOWN, NULL, 0, "a second opinion");
    CHECK(session_answer_for(&cpu0, CONNECTED, 0x40, NULL) == SESSION_UP && logs == 1 &&
          strstr(last_log, "main+0xc8960 from main+0x40: co-op answers up"));
    CHECK(session_answer_for(&cpu0, T, 0x40, NULL) == SESSION_DOWN && logs == 1);   // the session test's row stands
    Cpu call;
    memset(&call, 0, sizeof call);
    call.x[30] = B + 0x40;
    logs = 0;
    CHECK(session_answer_call(&call, CONNECTED) == SESSION_UP && logs == 1 &&
          strstr(last_log, "main+0xc8960 from main+0x40 gets up (co-op)"));
    CHECK(session_answer_call(&call, T) == SESSION_DOWN && logs == 2);   // the same caller, another check: logged too
    CHECK(session_answer_call(&call, CONNECTED) == SESSION_UP && logs == 2);   // once per check and caller
    ext_on = 0;
    CHECK(session_answer_call(&call, CONNECTED) == SESSION_KEEP && logs == 2);   // no add-on's session: the game's
    ext_on = 1;

    // More callers than the log notes: each logged once until the set is full, then one line says so.
    reset();
    logs = 0;
    for (int i = 0; i < SEEN_MAX + 100; i++) ask(B + 0x1000 + 4 * (uint64_t)i, &x0);
    CHECK(logs == SEEN_MAX + 1 && strstr(last_log, "no more"));
    ask(B + 0x1000 + 4 * (uint64_t)(SEEN_MAX + 200), &x0);
    CHECK(logs == SEEN_MAX + 1);   // said once
    ask(B + 0x1000, &x0);
    CHECK(logs == SEEN_MAX + 1);   // a noted caller stays quiet

    printf("%s: %d failed\n", fails ? "FAIL" : "ok", fails);
    return fails != 0;
}
