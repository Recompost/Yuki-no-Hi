/* Save states: the poll wrappers of resumable functions (generated code
 * only; apart from savestate.c so runtime tests do not link shadow.c). */
#include "sh4.h"

void sh4rt_ss_at_poll(sh4_ctx *c, uint32_t entry, uint32_t site);   /* savestate.c */
extern int sh4rt_ss_in_poll[], sh4rt_fiber_idx;
/* marks the host fiber as inside a tracked poll (an interrupt handler run by
 * the poll restores the outer value; the fiber is the same after it) */
#define IN_POLL(call) do { int i_ = sh4rt_fiber_idx, o_ = sh4rt_ss_in_poll[i_]; \
    sh4rt_ss_in_poll[i_] = 1; call; sh4rt_ss_in_poll[i_] = o_; } while (0)

void sh4rt_ss_poll(sh4_ctx *c, uint32_t entry, uint32_t site) {
    sh4rt_ss_at_poll(c, entry, site);
    IN_POLL(sh4_poll(c));
}

int sh4rt_ss_poll_entry(sh4_ctx *c, uint32_t entry, sh4_func self) {
    sh4rt_ss_at_poll(c, entry, 1u);
    int r;
    IN_POLL(r = sh4_poll_entry(c, entry, self));
    return r;
}

void sh4rt_ss_sleep(sh4_ctx *c, uint32_t entry, uint32_t site, uint32_t pc) {
    sh4rt_ss_at_poll(c, entry, site);
    IN_POLL(sh4_sleep(c, pc));
}