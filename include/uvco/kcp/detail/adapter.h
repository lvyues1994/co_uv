#pragma once
#ifndef UVCO_HAS_KCP
#error "KCP is optional: enable UVCO_ENABLE_KCP and link uvco::kcp"
#endif

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct IKCPCB uvco_kcp_cb;
typedef int (*uvco_kcp_output_fn)(char const *buf, int len, uvco_kcp_cb *kcp, void *user);

uvco_kcp_cb *uvco_ikcp_create(uint32_t conv, void *user);
void uvco_ikcp_release(uvco_kcp_cb *kcp);
int uvco_ikcp_configure(uvco_kcp_cb *kcp, int mtu, int send_wnd, int recv_wnd, int interval,
                        int fast_resend, int no_congestion, int stream, uint32_t dead_link,
                        uvco_kcp_output_fn output);
uint32_t uvco_ikcp_conv(uvco_kcp_cb const *kcp);
size_t uvco_ikcp_waitsnd(uvco_kcp_cb const *kcp);
int uvco_ikcp_dead_link(uvco_kcp_cb const *kcp);
int uvco_ikcp_input(uvco_kcp_cb *kcp, char const *data, size_t size);
void uvco_ikcp_update(uvco_kcp_cb *kcp, uint32_t current);
void uvco_ikcp_flush(uvco_kcp_cb *kcp);
uint32_t uvco_ikcp_check(uvco_kcp_cb const *kcp, uint32_t current);
int uvco_ikcp_send(uvco_kcp_cb *kcp, char const *buffer, int len);
int uvco_ikcp_recv(uvco_kcp_cb *kcp, char *buffer, int len);

/* Inspects rcv_queue without signed-int overflow or unvalidated fragment splicing:
 *   0 : complete message/unit ready, *out_size set
 *  -1 : empty or waiting for remaining fragments (EAGAIN)
 *  -2 : non-contiguous fragment sequence in rcv_queue (EPROTO)
 *  -3 : accumulated fragment bytes exceed limit (EMSGSIZE)
 */
int uvco_ikcp_inspect_recv(uvco_kcp_cb const *kcp, size_t limit, size_t *out_size);

#ifdef __cplusplus
}
#endif
