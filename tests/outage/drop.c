/* SPDX-License-Identifier: MIT */
/* LD_PRELOAD fault injector: between DROP_START_S and DROP_END_S seconds after load, every
 * outgoing UDP datagram to port 5684 (CoAP over DTLS) is dropped while the send still reports
 * success, as on a link that fails beyond the first hop. Incoming traffic is left alone: with
 * nothing sent, the server has nothing to answer. Time is measured with CLOCK_MONOTONIC from
 * the moment the library is loaded. */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <netinet/in.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <time.h>
#include <stdio.h>
#include <errno.h>

static double t0;
static double now(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return ts.tv_sec + ts.tv_nsec / 1e9; }
__attribute__((constructor)) static void init(void) { t0 = now(); }
static int dropping(void)
{
	double t = now() - t0;
	double a = atof(getenv("DROP_START_S") ? getenv("DROP_START_S") : "1e9");
	double b = atof(getenv("DROP_END_S") ? getenv("DROP_END_S") : "1e9");
	return t >= a && t < b;
}
static int is_coap(int fd)
{
	struct sockaddr_storage ss; socklen_t l = sizeof ss; int type; socklen_t tl = sizeof type;
	if (getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &tl) || type != SOCK_DGRAM) return 0;
	if (getpeername(fd, (struct sockaddr *)&ss, &l)) return 0;
	if (ss.ss_family == AF_INET) return ntohs(((struct sockaddr_in *)&ss)->sin_port) == 5684;
	if (ss.ss_family == AF_INET6) return ntohs(((struct sockaddr_in6 *)&ss)->sin6_port) == 5684;
	return 0;
}
static int is_coap_to(int fd, const struct sockaddr *to)
{
	int type;
	socklen_t tl = sizeof type;

	if (!to) return is_coap(fd);
	if (getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &tl) || type != SOCK_DGRAM) return 0;
	if (to->sa_family == AF_INET) return ntohs(((const struct sockaddr_in *)to)->sin_port) == 5684;
	if (to->sa_family == AF_INET6) return ntohs(((const struct sockaddr_in6 *)to)->sin6_port) == 5684;
	return 0;
}
ssize_t send(int fd, const void *b, size_t n, int f)
{
	static ssize_t (*r)(int, const void *, size_t, int); if (!r) r = dlsym(RTLD_NEXT, "send");
	if (dropping() && is_coap(fd)) return n;
	return r(fd, b, n, f);
}
ssize_t sendto(int fd, const void *b, size_t n, int f, const struct sockaddr *to, socklen_t tl)
{
	static ssize_t (*r)(int, const void *, size_t, int, const struct sockaddr *, socklen_t); if (!r) r = dlsym(RTLD_NEXT, "sendto");
	if (dropping() && is_coap_to(fd, to)) return n;
	return r(fd, b, n, f, to, tl);
}
ssize_t sendmsg(int fd, const struct msghdr *m, int f)
{
	static ssize_t (*r)(int, const struct msghdr *, int); if (!r) r = dlsym(RTLD_NEXT, "sendmsg");
	if (dropping() && is_coap_to(fd, m->msg_name)) { size_t n = 0; for (size_t i = 0; i < m->msg_iovlen; i++) n += m->msg_iov[i].iov_len; return n; }
	return r(fd, m, f);
}
