/* uvco-owned portability and validation adapter. Original vendor bytes remain
 * unchanged. Full ASan/UBSan instrumentation is retained. See docs/design-kcp.md. */
#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include "ikcp.h"
#undef IOFFSETOF
#define IOFFSETOF(TYPE, MEMBER) offsetof(TYPE, MEMBER)
#include "ikcp.c"
#include "uvco/kcp/detail/adapter.h"

uvco_kcp_cb *uvco_ikcp_create(uint32_t conv, void *user) {
    return ikcp_create((IUINT32)conv, user);
}

void uvco_ikcp_release(uvco_kcp_cb *kcp) {
    if (kcp != NULL) {
        ikcp_release(kcp);
    }
}

int uvco_ikcp_configure(uvco_kcp_cb *kcp, int mtu, int send_wnd, int recv_wnd, int interval,
                        int fast_resend, int no_congestion, int stream, uint32_t dead_link,
                        uvco_kcp_output_fn output) {
    if (ikcp_setmtu(kcp, mtu) < 0) {
        return -1;
    }
    ikcp_wndsize(kcp, send_wnd, recv_wnd);
    ikcp_nodelay(kcp, 1, interval, fast_resend, no_congestion);
    kcp->stream = stream ? 1 : 0;
    kcp->dead_link = (IUINT32)dead_link;
    ikcp_setoutput(kcp, output);
    return 0;
}

uint32_t uvco_ikcp_conv(uvco_kcp_cb const *kcp) {
    return (uint32_t)kcp->conv;
}

size_t uvco_ikcp_waitsnd(uvco_kcp_cb const *kcp) {
    int const waiting = ikcp_waitsnd(kcp);
    return waiting > 0 ? (size_t)waiting : 0u;
}

int uvco_ikcp_dead_link(uvco_kcp_cb const *kcp) {
    return kcp->state == (IUINT32)-1 ? 1 : 0;
}

int uvco_ikcp_input(uvco_kcp_cb *kcp, char const *data, size_t size) {
    if (size > (size_t)LONG_MAX) {
        return -1;
    }
    return ikcp_input(kcp, data, (long)size);
}

void uvco_ikcp_update(uvco_kcp_cb *kcp, uint32_t current) {
    ikcp_update(kcp, (IUINT32)current);
}

void uvco_ikcp_flush(uvco_kcp_cb *kcp) {
    ikcp_flush(kcp);
}

uint32_t uvco_ikcp_check(uvco_kcp_cb const *kcp, uint32_t current) {
    return (uint32_t)ikcp_check(kcp, (IUINT32)current);
}

int uvco_ikcp_send(uvco_kcp_cb *kcp, char const *buffer, int len) {
    return ikcp_send(kcp, buffer, len);
}

int uvco_ikcp_recv(uvco_kcp_cb *kcp, char *buffer, int len) {
    return ikcp_recv(kcp, buffer, len);
}

int uvco_ikcp_inspect_recv(uvco_kcp_cb const *kcp, size_t limit, size_t *out_size) {
    struct IQUEUEHEAD const *p;
    IKCPSEG const *head;
    IUINT32 expected;
    size_t cap;
    size_t total = 0;

    if (iqueue_is_empty(&kcp->rcv_queue)) {
        return -1;
    }

    head = iqueue_entry(kcp->rcv_queue.next, IKCPSEG, node);
    if (kcp->stream != 0) {
        if (head->frg != 0) {
            return -2;
        }
        *out_size = (size_t)head->len;
        return 0;
    }

    cap = limit < (size_t)INT_MAX ? limit : (size_t)INT_MAX;
    expected = head->frg;
    for (p = kcp->rcv_queue.next; p != &kcp->rcv_queue; p = p->next) {
        IKCPSEG const *seg = iqueue_entry(p, IKCPSEG, node);
        if (seg->frg != expected) {
            return -2;
        }
        if ((size_t)seg->len > cap - total) {
            return -3;
        }
        total += (size_t)seg->len;
        if (expected == 0) {
            *out_size = total;
            return 0;
        }
        --expected;
    }
    return -1;
}
