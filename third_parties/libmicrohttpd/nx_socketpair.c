/*
 * This file is part of the libmicrohttpd Switch port.
 *
 * socketpair() emulation for the Nintendo Switch (Horizon / libnx).
 *
 * Why this exists:
 *  - libmicrohttpd's inter-thread communication (ITC) backend wakes the
 *    daemon's polling thread by writing one byte to one end of a
 *    socketpair and polling the other end.  On POSIX systems that pair
 *    comes from socketpair().
 *  - Horizon has no AF_UNIX sockets, and libnx's socketpair() is a stub
 *    that fails with ENOTSUP (errno 88).  libnx also has no pipe() and no
 *    eventfd(), so socketpair is the only ITC backend libmicrohttpd can
 *    use on the console (--enable-itc=socketpair), and every connection's
 *    resume_itc and the daemon's own itc go through it.
 *  - The build therefore compiles libmicrohttpd with
 *    -Dsocketpair=nx_socketpair, so every socketpair() call inside the
 *    library (and in configure's link test) lands in this file instead.
 *    The shim object is folded into libmicrohttpd.a, so apps only need to
 *    link -lmicrohttpd -lnx.
 *
 * How it works:
 *  A "socketpair" is emulated with a connected TCP pair over the console's
 *  own network stack: one end binds to an ephemeral port and listens, the
 *  other end connects to it, and accept() yields the second descriptor.
 *  Both ends get TCP_NODELAY so the one-byte ITC wakeup is not delayed by
 *  Nagle's algorithm.
 *
 *  127.0.0.1 loopback is tried first (it works under some emulators), but
 *  on real hardware the loopback route fails outright, so the console's own
 *  IPv4 address - as reported by gethostid() - is used as a fallback.
 *  That requires the network to be up (socketInit() plus an active
 *  connection); without it MHD_start_daemon() fails, exactly as it would
 *  on a system without socketpair().
 *
 *  Callers may pass SOCK_NONBLOCK / SOCK_CLOEXEC bits in the 'type'
 *  argument (libmicrohttpd asks for SOCK_STREAM | SOCK_NONBLOCK).  The
 *  high flag bits are masked off before deciding what kind of socket is
 *  wanted, and O_NONBLOCK is applied via fcntl() when any such flag was
 *  requested - a caller expecting a non-blocking pair would otherwise hang
 *  on a blocking read.  Horizon has no exec(), so CLOEXEC is moot.
 */

#ifdef __SWITCH__

#include "nx_socketpair.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <stdint.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

/**
 * One attempt at a connected TCP pair: listen on @a bind_addr, connect a
 * second socket to @a connect_addr (both IPv4 addresses in host byte
 * order), and return the two descriptors.
 *
 * Horizon's socket calls do not always set errno when they fail, so every
 * failing step gets a plausible errno here - a caller that reports "failed,
 * errno 0 (Success)" helps nobody.
 *
 * @param bind_addr address to bind the listening socket to (INADDR_ANY or
 *        INADDR_LOOPBACK)
 * @param connect_addr address to connect the client socket to (the same
 *        address the listener ended up on)
 * @param sv array to receive the two descriptors
 * @return 0 on success, -1 on failure with errno set
 */
static int
pair_via (uint32_t bind_addr, uint32_t connect_addr, int sv[2])
{
  struct sockaddr_in addr;
  socklen_t len = sizeof (addr);
  int listener = -1;
  int client = -1;
  int server = -1;
  int on = 1;
  int saved;

  memset (&addr, 0, sizeof (addr));
  addr.sin_family = AF_INET;
  addr.sin_port = 0; /* let the stack pick a free port */
  addr.sin_addr.s_addr = htonl (bind_addr);

  errno = 0;
  if ((listener = socket (AF_INET, SOCK_STREAM, 0)) < 0)
    goto fail;
  if (0 != bind (listener, (struct sockaddr *) &addr, sizeof (addr)))
    goto fail;
  if (0 != listen (listener, 1))
    goto fail;
  /* The port the stack picked. */
  if (0 != getsockname (listener, (struct sockaddr *) &addr, &len))
    goto fail;

  addr.sin_addr.s_addr = htonl (connect_addr);
  if ((client = socket (AF_INET, SOCK_STREAM, 0)) < 0)
    goto fail;
  if (0 != connect (client, (struct sockaddr *) &addr, sizeof (addr)))
    goto fail;
  if ((server = accept (listener, NULL, NULL)) < 0)
    goto fail;
  close (listener);

  /* The point of the pair is an immediate wakeup, so do not let Nagle sit
   * on the one byte that carries it. */
  (void) setsockopt (client, IPPROTO_TCP, TCP_NODELAY, &on, sizeof (on));
  (void) setsockopt (server, IPPROTO_TCP, TCP_NODELAY, &on, sizeof (on));

  sv[0] = client;
  sv[1] = server;
  return 0;

 fail:
  saved = errno ? errno : ECONNREFUSED;
  if (listener >= 0)
    close (listener);
  if (client >= 0)
    close (client);
  if (server >= 0)
    close (server);
  errno = saved;
  return -1;
}

/**
 * Emulate socketpair() over a connected TCP pair; see the file comment.
 *
 * @param domain must be AF_UNIX / AF_LOCAL (the only family libmicrohttpd
 *        asks for); AF_INET is accepted too
 * @param type SOCK_STREAM, optionally with SOCK_NONBLOCK / SOCK_CLOEXEC
 *        flag bits OR'ed in
 * @param protocol ignored
 * @param sv array to receive the two descriptors
 * @return 0 on success, -1 on failure with errno set (POSIX semantics -
 *         libmicrohttpd tests the result with '!socketpair(...)')
 */
int
nx_socketpair (int domain, int type, int protocol, int sv[2])
{
  uint32_t host;
  int base;
  int extra;

  (void) protocol;

  /* Callers ask for AF_UNIX / AF_LOCAL; we answer with the closest thing
   * available. */
  if ((AF_UNIX != domain) && (AF_INET != domain))
    {
      errno = EAFNOSUPPORT;
      return -1;
    }

  /* The type argument carries flags as well as a type: libmicrohttpd asks
   * for SOCK_STREAM | SOCK_NONBLOCK (and may add SOCK_CLOEXEC).  Those
   * flag bits are high ones, so mask them off before deciding what kind of
   * socket is wanted - comparing the whole argument against SOCK_STREAM
   * would reject the request outright. */
  base = type & 0x0f;
  extra = type & ~0x0f;
  if (SOCK_STREAM != base)
    {
      errno = EPROTOTYPE;
      return -1;
    }

  if (0 != pair_via (INADDR_LOOPBACK, INADDR_LOOPBACK, sv))
    {
      /* Out through the real interface and back in.  Only possible with a
       * network connection, and gethostid() is how libnx reports the
       * console's own IPv4 address (in network byte order). */
      host = ntohl ((uint32_t) gethostid ());
      if ((0 == host)
          || (INADDR_LOOPBACK == host)
          || (0 != pair_via (INADDR_ANY, host, sv)))
        {
          if (0 == errno)
            errno = ENOSYS;
          return -1;
        }
    }

  /* Any flag at all means the caller wanted the non-blocking pair. */
  if (0 != extra)
    {
      int i;

      for (i = 0; i < 2; i++)
        {
          int fl = fcntl (sv[i], F_GETFL, 0);

          if (fl >= 0)
            (void) fcntl (sv[i], F_SETFL, fl | O_NONBLOCK);
        }
    }
  return 0;
}

#else

/* Not the Switch: this translation unit exists only to fill the platform
 * gap, and an empty translation unit is not valid C. */
typedef int nx_socketpair_unused_unit;

#endif /* __SWITCH__ */
