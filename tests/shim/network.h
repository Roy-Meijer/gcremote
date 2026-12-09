/* Host-test shim: libogc net_* calls on BSD sockets, loopback only. */
#ifndef SHIM_NETWORK_H
#define SHIM_NETWORK_H
#include <stdio.h>
#include <string.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <errno.h>
#include "gctypes.h"

#ifndef HOST_CTRL_PORT
#define HOST_CTRL_PORT 2121
#endif
#define INVALID_SOCKET (-1)

/* Like the console: at most 16 sockets (lwIP MEMP_NUM_NETCONN in libogc2). Counted so the test
 * log shows the peak and anything left open at exit. */
#include <stdlib.h>
static int shim_open, shim_peak, shim_refused, shim_reported;
static void shim_report(void) { fprintf(stderr, "SHIM sockets open at exit: %d, peak: %d, refused: %d\n", shim_open, shim_peak, shim_refused); }
static inline int shim_take(void)
{
	if (!shim_reported) { shim_reported = 1; atexit(shim_report); }
	int n = __atomic_add_fetch(&shim_open, 1, __ATOMIC_SEQ_CST);
	if (n > 16) { __atomic_sub_fetch(&shim_open, 1, __ATOMIC_SEQ_CST); __atomic_add_fetch(&shim_refused, 1, __ATOMIC_SEQ_CST); return -1; }
	int p;
	while (n > (p = __atomic_load_n(&shim_peak, __ATOMIC_SEQ_CST)) && !__atomic_compare_exchange_n(&shim_peak, &p, n, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) ;
	return 0;
}
static int shim_sock_err[1024];               /* the reason a TCP connection broke, see net_recv */
static inline void shim_new_fd(int s) { if (s >= 0 && s < 1024) shim_sock_err[s] = 0; }
static inline s32 net_socket(u32 d, u32 t, u32 p)
{
	(void)d; (void)p;
	if (shim_take()) return -1;
	int s = socket(AF_INET, t == SOCK_DGRAM ? SOCK_DGRAM : SOCK_STREAM, 0);
	int one = 1;
	if (s >= 0) setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
	shim_new_fd(s);
	return s;
}
static inline s32 net_bind(s32 s, struct sockaddr *a, socklen_t l)
{
	struct sockaddr_in *in = (struct sockaddr_in *)a;
	in->sin_addr.s_addr = htonl(INADDR_LOOPBACK);          /* never expose the test server */
	if (ntohs(in->sin_port) == 21) in->sin_port = htons(HOST_CTRL_PORT);
	if (ntohs(in->sin_port) == 22) in->sin_port = htons(HOST_CTRL_PORT + 1);       /* 2121 -> 2122 */
	if (ntohs(in->sin_port) == 137) in->sin_port = htons(HOST_CTRL_PORT + 16);     /* 2121 -> 2137 (NetBIOS names) */
	return bind(s, a, l) ? -1 : 0;
}
static inline s32 net_listen(s32 s, u32 backlog) { return listen(s, backlog) ? -1 : 0; }
static inline s32 net_connect(s32 s, struct sockaddr *a, socklen_t l) { return connect(s, a, l) ? -1 : 0; }
static inline s32 net_accept(s32 s, struct sockaddr *a, socklen_t *l)
{
	int c = accept(s, a, l);
	if (c >= 0 && shim_take()) { close(c); return -1; }      /* the console resets such a connection */
	shim_new_fd(c);
	return c;
}
static inline s32 net_send(s32 s, const void *d, s32 n, u32 f) { (void)f; return send(s, d, n, MSG_NOSIGNAL); }
/* Like libogc2: on a TCP socket net_recv gives 0 both at the end of the data and when the connection was reset or aborted
 * (netconn_recv returns no buffer); the reason is kept and SO_ERROR reads it, 0 after a normal end. */
static inline s32 net_recv(s32 s, void *d, s32 n, u32 f)
{
	(void)f;
	int r = recv(s, d, n, 0), type = 0;
	socklen_t tl = sizeof(type);
	if (r < 0 && errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK && s >= 0 && s < 1024
	    && !getsockopt(s, SOL_SOCKET, SO_TYPE, &type, &tl) && type == SOCK_STREAM) {
		shim_sock_err[s] = errno;
		return 0;
	}
	return r;
}
static inline s32 net_getsockopt(s32 s, u32 level, u32 opt, void *v, socklen_t *l)
{
	if (level == SOL_SOCKET && opt == SO_ERROR && s >= 0 && s < 1024 && shim_sock_err[s] && v && l && *l >= sizeof(int)) {
		*(int *)v = shim_sock_err[s];
		return 0;
	}
	return getsockopt(s, level, opt, v, l) ? -1 : 0;
}
static inline s32 net_sendto(s32 s, const void *d, s32 n, u32 f, struct sockaddr *to, socklen_t tl) { (void)f; return sendto(s, d, n, 0, to, tl); }
static inline s32 net_recvfrom(s32 s, void *d, s32 n, u32 f, struct sockaddr *from, socklen_t *fl) { (void)f; return recvfrom(s, d, n, 0, from, fl); }
static inline s32 net_setsockopt(s32 s, u32 level, u32 opt, const void *v, socklen_t l) { return setsockopt(s, level, opt, v, l); }
static inline u32 net_gethostip(void) { return htonl(INADDR_LOOPBACK); }
static inline s32 net_close(s32 s)
{
	if (s >= 0 && s < 1024) shim_sock_err[s] = 0;
	__atomic_sub_fetch(&shim_open, 1, __ATOMIC_SEQ_CST);
	return close(s);
}
/* libogc2's net_shutdown() closes the socket outright; any use would be a bug on the console */
static inline s32 net_shutdown(s32 s, u32 how) { (void)s; (void)how; fprintf(stderr, "ERROR: net_shutdown used (it closes the socket on the console)\n"); abort(); }
static inline s32 net_select(s32 n, fd_set *r, fd_set *w, fd_set *e, struct timeval *tv) { return select(n, r, w, e, tv); }
static inline char *inet_ntoa_r(struct in_addr a, char *buf, int len) { return (char *)inet_ntop(AF_INET, &a, buf, len); }
static int shim_bba_looks;                    /* GCREMOTE_TEST_NET_FAIL=N: the adapter is found from the N+1st look on */
static inline int shim_bba_present(void)
{
	return !getenv("GCREMOTE_TEST_NET_FAIL") || ++shim_bba_looks > atoi(getenv("GCREMOTE_TEST_NET_FAIL"));
}
/* libogc2's if_configex sets its "started" flag before it can fail: a second call returns 0 without having set
 * anything up (and without touching the addresses), so a program that calls it again after -1 runs with 0.0.0.0 */
static inline s32 if_config(char *ip, char *nm, char *gw, bool dhcp)
{
	static int started;
	if (started) return 0;
	started = 1;
	if (getenv("GCREMOTE_TEST_NET_FAIL") && shim_bba_looks <= atoi(getenv("GCREMOTE_TEST_NET_FAIL"))) return -1;   /* no adapter at this moment */
	(void)dhcp;
	strcpy(ip, "127.0.0.1"); strcpy(nm, "255.0.0.0"); strcpy(gw, "127.0.0.1");
	return 0;
}
/* libogc2's netif names: the Broadband Adapter is "en" and its index 1 (the test build has just that one) */
static inline char *if_indextoname(unsigned ifindex, char *ifname)
{
	if (ifindex != 1) return NULL;
	strcpy(ifname, "en0");
	return ifname;
}
#endif
