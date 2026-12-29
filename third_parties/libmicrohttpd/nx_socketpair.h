#ifndef NX_SOCKETPAIR_H
#define NX_SOCKETPAIR_H

/*
 * socketpair() emulation for the Nintendo Switch (Horizon / libnx).
 * See nx_socketpair.c for why this exists and how it works.
 *
 * libmicrohttpd is built with -Dsocketpair=nx_socketpair, so this is the
 * function every socketpair() call inside the library (and in configure's
 * link test) resolves to.  Apps do not call it directly.
 */

#ifdef __SWITCH__

int nx_socketpair (int domain, int type, int protocol, int sv[2]);

#endif /* __SWITCH__ */

#endif /* NX_SOCKETPAIR_H */
