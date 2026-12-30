#include <arpa/inet.h>
#include <cstdlib>
#include <unistd.h>

#include <switch.h>

#include "util.h"
#include "config.h"
#include "lang.h"
#include "gui.h"
#include "activity.h"
#include "dbglogger.h"
#include "server/http_server.h"

static SetLanguage lang;

namespace Services
{
  int Init(void)
  {
    plInitialize(PlServiceType_User);
    romfsInit();
    socketInitializeDefault();
    nxlinkStdio();
    setInitialize();
    u64 lang_code = -1;
    setGetSystemLanguage(&lang_code);
    setMakeLanguage(lang_code, &lang);
    setExit();

    CONFIG::LoadConfig();
    Lang::SetSystemLangIndex(lang);
    Lang::SetTranslation(lang);
    GUI::Init(GUI::GetFontTypeForLanguage());
    plExit();

    // Web UI + JSON API server (libmicrohttpd, port 9090).  The network is
    // already up via socketInitializeDefault() above; Start() returns once
    // the listener is up (or the start failed).
    if (!HttpServer::Start())
      printf("HTTP server could not start on port %d\n", http_server_port);
    else
    {
      // gethostid() yields the console's IP once the network is associated.
      uint32_t ip = ntohl(gethostid());
      printf("HTTP server up: http://%u.%u.%u.%u:%d/\n",
             (ip >> 24) & 0xff, (ip >> 16) & 0xff, (ip >> 8) & 0xff, ip & 0xff,
             http_server_port);
    }

    return 0;
  }

  void Exit(void)
  {
    GUI::Exit();
    romfsExit();
    socketExit();
  }
} // namespace Services

int main(int argc, char* argv[])
{
  Services::Init();
  // dbglogger network logging over UDP multicast (239.255.0.100:30000).
  // Start the PC listener first, e.g.:
  //   socat udp4-recv:30000,ip-add-membership=239.255.0.100:0.0.0.0 -
  // dbglogger_init();

  GUI::RenderLoop();

  // Shut the HTTP server down before tearing down activities/services.
  HttpServer::Stop();
  // Give cancellable workers a moment to notice the shutdown and unwind.
  Activities::Shutdown();
  for (int i = 0; i < 50 && Activities::AnyRunning(); i++)
    svcSleepThread(100000000ull);

  Services::Exit();
  return 0;
}
