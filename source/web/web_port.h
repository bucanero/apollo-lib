/*
*   Platform layer for the Apollo web server
*
*   Each platform sets:
*     WEB_WORKERS          request threads (0 = the listener thread serves requests itself)
*     WEB_STACK_SIZE       thread stack size in bytes (0 = system default)
*     WEB_HAVE_POLL        1 if poll() works on sockets, else select() is used
*     WEB_DEFAULT_DEVICES  devices listed at "/" by web_simple_handler (NULL = use opendir("/"))
*     WEB_CLIENT_SNDBUF    send buffer size for each client socket (0 = system default)
*
*   and provides web_close, and the web_thread_* / web_mutex_* / web_cond_*
*   functions (pthreads). A platform without pthreads (PS3, Vita, PSP) adds its
*   own versions here, like dbglogger's systhread.c does.
*
*   The generic POSIX settings at the end also build on Linux and macOS, for
*   testing the server on a computer.
*/

#ifndef _APOLLO_WEB_PORT_H_
#define _APOLLO_WEB_PORT_H_

#include <errno.h>
#include <unistd.h>
#include <sys/types.h>

#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <pthread.h>

#if defined(_arch_dreamcast)
// KOS: one SH-4 core and 16 MB of RAM. Two workers, so one slow client (or a
// browser's spare connection that never sends a request) can't hold up the rest.
#define WEB_WORKERS          2
#define WEB_STACK_SIZE       (128*1024)
#define WEB_HAVE_POLL        1
#define WEB_DEFAULT_DEVICES  NULL
// KOS sends up to the whole send buffer (64 KB by default) in one burst, and a
// lost packet then waits for its 2 s retransmit timer: smaller bursts lose less
#define WEB_CLIENT_SNDBUF    (8*1024)

#elif defined(__PS2__)
// ps2sdk: lwIP sockets through newlib's fd glue; no poll()
#define WEB_WORKERS          2
#define WEB_STACK_SIZE       (256*1024)
#define WEB_HAVE_POLL        0
#define WEB_CLIENT_SNDBUF    0
static const char* web_ps2_devices[] = { "mc0:", "mc1:", "mass:", NULL };
#define WEB_DEFAULT_DEVICES  web_ps2_devices

#else
// other POSIX systems (Linux, macOS: for local testing)
#define WEB_WORKERS          4
#define WEB_STACK_SIZE       0
#define WEB_HAVE_POLL        1
#define WEB_DEFAULT_DEVICES  NULL
#ifndef WEB_CLIENT_SNDBUF
#  define WEB_CLIENT_SNDBUF  0
#endif
#endif

static inline void web_close(int fd)
{
	shutdown(fd, SHUT_RDWR);
	close(fd);
}

typedef pthread_t       web_thread_t;
typedef pthread_mutex_t web_mutex_t;
typedef pthread_cond_t  web_cond_t;

static inline int web_thread_create(web_thread_t* thread, void* (*func)(void*), void* arg)
{
	int ret;
	pthread_attr_t attr;

	pthread_attr_init(&attr);
	if (WEB_STACK_SIZE)
		pthread_attr_setstacksize(&attr, WEB_STACK_SIZE);

	ret = pthread_create(thread, &attr, func, arg);
	pthread_attr_destroy(&attr);

	return (ret == 0);
}

static inline void web_thread_join(web_thread_t thread)
{
	pthread_join(thread, NULL);
}

#define web_mutex_init(m)     pthread_mutex_init(m, NULL)
#define web_mutex_destroy(m)  pthread_mutex_destroy(m)
#define web_mutex_lock(m)     pthread_mutex_lock(m)
#define web_mutex_unlock(m)   pthread_mutex_unlock(m)
#define web_cond_init(c)      pthread_cond_init(c, NULL)
#define web_cond_destroy(c)   pthread_cond_destroy(c)
#define web_cond_wait(c, m)   pthread_cond_wait(c, m)
#define web_cond_signal(c)    pthread_cond_signal(c)
#define web_cond_broadcast(c) pthread_cond_broadcast(c)

#if WEB_HAVE_POLL
#  include <poll.h>
#else
#  include <sys/time.h>
#  include <sys/select.h>
#endif

// Address to listen on: INADDR_ANY, or e.g. -DWEB_BIND_ADDR=INADDR_LOOPBACK for local tests
#ifndef WEB_BIND_ADDR
#  define WEB_BIND_ADDR  INADDR_ANY
#endif

#ifdef MSG_NOSIGNAL
#  define WEB_SEND_FLAGS  MSG_NOSIGNAL
#else
#  define WEB_SEND_FLAGS  0
#endif

// Non-blocking sends, so a stalled client can time out. Without MSG_DONTWAIT
// send() blocks as usual.
#ifdef MSG_DONTWAIT
#  define WEB_SEND_NOWAIT  MSG_DONTWAIT
#else
#  define WEB_SEND_NOWAIT  0
#endif

static inline int web_would_block(void)
{
	return (errno == EWOULDBLOCK || errno == EAGAIN);
}

// Waits until fd is readable: > 0 readable, 0 on timeout, < 0 on error
static inline int web_wait_readable(int fd, int timeout_ms)
{
#if WEB_HAVE_POLL
	struct pollfd pfd = { .fd = fd, .events = POLLIN, .revents = 0 };

	return poll(&pfd, 1, timeout_ms);
#else
	fd_set rfds;
	struct timeval tv = { .tv_sec = timeout_ms / 1000, .tv_usec = (timeout_ms % 1000) * 1000 };

	FD_ZERO(&rfds);
	FD_SET(fd, &rfds);
	return select(fd + 1, &rfds, NULL, NULL, &tv);
#endif
}

// Waits until fd can take more data: > 0 writable, 0 on timeout, < 0 on error
static inline int web_wait_writable(int fd, int timeout_ms)
{
#if WEB_HAVE_POLL
	struct pollfd pfd = { .fd = fd, .events = POLLOUT, .revents = 0 };

	return poll(&pfd, 1, timeout_ms);
#else
	fd_set wfds;
	struct timeval tv = { .tv_sec = timeout_ms / 1000, .tv_usec = (timeout_ms % 1000) * 1000 };

	FD_ZERO(&wfds);
	FD_SET(fd, &wfds);
	return select(fd + 1, NULL, &wfds, NULL, &tv);
#endif
}

#endif /* !_APOLLO_WEB_PORT_H_ */
