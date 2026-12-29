/*
 * mhd_switch_test.c - example app: minimal libmicrohttpd smoke test for
 * the Switch.
 *
 * Starts an HTTP server on port 8080 (all IPv4 interfaces), serves one
 * page, and exits when + is pressed.
 *
 * Build (needs the library installed first - third_parties/libmicrohttpd/
 * build.sh does that, and the ezremote-client-builder image already has
 * it), from the repo root:
 *
 *   . /opt/devkitpro/switchvars.sh
 *   aarch64-none-elf-gcc \
 *       -march=armv8-a+crc+crypto -mtune=cortex-a57 -mtp=soft -fPIE \
 *       -ftls-model=local-exec -O2 -ffunction-sections $CPPFLAGS \
 *       third_parties/libmicrohttpd/mhd_switch_test.c -o mhd_switch_test.elf \
 *       -fPIE -specs=/opt/devkitpro/libnx/switch.specs $LDFLAGS \
 *       -lmicrohttpd -lnx
 *   nacptool --create "MHD Switch Test" "ezremote" "1.0" mhd_switch_test.nacp
 *   elf2nro mhd_switch_test.elf mhd_switch_test.nro \
 *       --nacp=mhd_switch_test.nacp \
 *       --icon=/opt/devkitpro/libnx/default_icon.jpg
 *
 * To test: copy the NRO to sdmc:/switch/ (or send it with nxlink), run it
 * from hbmenu, then browse to http://SWITCH-IP:8080/ from another device
 * on the same network.
 *
 * Diagnostics, because the console screen shows nothing on its own:
 *  - every startup stage is appended to sdmc:/mhd_test.log (stdio is
 *    retargeted to the SD card by libnx) and flushed immediately, so the
 *    last line says how far the app got even if it crashes;
 *  - console output (including MHD's own error log, routed here via
 *    MHD_OPTION_EXTERNAL_LOGGER) streams back when launched through
 *    `nxlink -s`;
 *  - the daemon options follow the set known to work on hardware
 *    (Chiral-FTP): thread-per-connection + internal polling thread +
 *    poll backend, an explicit 128 KiB thread stack, and a short
 *    connection timeout.
 *
 * Service init order follows the proven ezremote client: socket
 * initialization BEFORE nxlinkStdio() (nxlinkConnectToHost creates a
 * socket itself), and file I/O only after the services are up.
 *
 * Note: the daemon's ITC (and every connection's resume_itc) goes through
 * the socketpair shim (nx_socketpair.c, next to this file), which needs
 * the network to be up - so connect to Wi-Fi before launching if the
 * daemon fails to start.
 */
#include <switch.h>

#include <arpa/inet.h>
#include <microhttpd.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define TEST_PORT 8080
#define TEST_LOG "sdmc:/mhd_test.log"

static FILE *logf;

/**
 * Report a startup stage to the console and, if the SD log is open, to
 * sdmc:/mhd_test.log (flushed, so it survives a crash).
 */
static void
stage (const char *fmt, ...)
{
  char buf[256];
  va_list ap;

  va_start (ap, fmt);
  vsnprintf (buf, sizeof (buf), fmt, ap);
  va_end (ap);

  printf ("%s\n", buf);
  if (NULL != logf)
    {
      fprintf (logf, "%s\n", buf);
      fflush (logf);
    }
}

/**
 * MHD's error log (MHD_USE_ERROR_LOG), into the console - which nxlink
 * streams back to the dev machine.  MHD says a lot more about why it is
 * unhappy than its return value does.
 */
static void
mhd_log (void *cls, const char *fm, va_list ap)
{
  (void) cls;
  fputs ("MHD: ", stdout);
  vfprintf (stdout, fm, ap);
  fflush (stdout);
}

static enum MHD_Result
answer (void *cls,
        struct MHD_Connection *connection,
        const char *url,
        const char *method,
        const char *version,
        const char *upload_data,
        size_t *upload_data_size,
        void **con_cls)
{
  static const char page[] =
    "Hello from libmicrohttpd on the Nintendo Switch!\n";
  struct MHD_Response *response;
  enum MHD_Result ret;

  (void) cls;
  (void) url;
  (void) method;
  (void) version;
  (void) upload_data;
  (void) upload_data_size;
  (void) con_cls;

  response = MHD_create_response_from_buffer (sizeof (page) - 1,
                                              (void *) page,
                                              MHD_RESPMEM_MUST_COPY);
  if (NULL == response)
    return MHD_NO;
  ret = MHD_queue_response (connection, MHD_HTTP_OK, response);
  MHD_destroy_response (response);
  return ret;
}

int
main (void)
{
  struct MHD_Daemon *daemon;
  struct sockaddr_in addr;
  uint32_t ip;
  PadState pad;

  socketInitializeDefault ();
  /* Redirect stdout/stderr to the dev machine when launched via nxlink;
   * harmless otherwise.  Must come AFTER socket initialization:
   * nxlinkConnectToHost() creates a socket itself. */
  nxlinkStdio ();
  logf = fopen (TEST_LOG, "w");
  stage ("stage 1: sockets up, nxlink stdio redirected");

  /* Input: the default gamepad (reads handheld-mode input as well as the
   * first connected controller), so + stops the server. */
  padConfigureInput (1, HidNpadStyleSet_NpadStandard);
  padInitializeDefault (&pad);
  stage ("stage 2: input up");

  /* Bind explicitly to IPv4 INADDR_ANY: the default "any" address MHD
   * picks for a bare port number is an IPv6 one, and the console's socket
   * service may not accept it. */
  memset (&addr, 0, sizeof (addr));
  addr.sin_family = AF_INET;
  addr.sin_port = htons (TEST_PORT);
  addr.sin_addr.s_addr = INADDR_ANY;

  stage ("stage 3: starting daemon on port %d", TEST_PORT);
  daemon = MHD_start_daemon (MHD_USE_THREAD_PER_CONNECTION
                             | MHD_USE_INTERNAL_POLLING_THREAD
                             | MHD_USE_POLL
                             | MHD_USE_ERROR_LOG,
                             0,
                             NULL, NULL,
                             &answer, NULL,
                             /* First, or MHD logs its early messages
                              * somewhere we cannot see them. */
                             MHD_OPTION_EXTERNAL_LOGGER, &mhd_log, NULL,
                             /* Said outright rather than inherited; 128
                              * KiB is also what the toolchain's default
                              * thread stack turns out to be. */
                             MHD_OPTION_THREAD_STACK_SIZE,
                             (size_t) (128 * 1024),
                             /* A stuck connection should not be able to
                              * hold the page up for long. */
                             MHD_OPTION_CONNECTION_TIMEOUT,
                             (unsigned int) 15,
                             MHD_OPTION_SOCK_ADDR_LEN,
                             (socklen_t) sizeof (addr),
                             (const struct sockaddr *) &addr,
                             MHD_OPTION_END);
  if (NULL == daemon)
    {
      stage ("stage 3 FAILED: MHD_start_daemon returned NULL "
             "(is the network up? the socketpair shim needs it)");
      svcSleepThread (5000000000L);
      if (NULL != logf)
        fclose (logf);
      socketExit ();
      return 1;
    }

  ip = ntohl ((uint32_t) gethostid ());
  stage ("stage 4: daemon up, browse to http://%u.%u.%u.%u:%u/",
         (ip >> 24) & 0xff, (ip >> 16) & 0xff, (ip >> 8) & 0xff,
         ip & 0xff, TEST_PORT);

  while (appletMainLoop ())
    {
      padUpdate (&pad);
      if (0 != (padGetButtons (&pad) & HidNpadButton_Plus))
        break;
      svcSleepThread (100000000L); /* 100 ms */
    }

  stage ("stage 5: stopping daemon");
  MHD_stop_daemon (daemon);
  stage ("stage 6: done");
  if (NULL != logf)
    fclose (logf);
  socketExit ();
  return 0;
}
