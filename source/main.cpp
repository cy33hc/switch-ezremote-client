#include <cstdlib>

#include <switch.h>

#include "util.h"
#include "config.h"
#include "lang.h"
#include "gui.h"
#include "activity.h"
#include "dbglogger.h"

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

  // Give cancellable workers a moment to notice the shutdown and unwind.
  Activities::Shutdown();
  for (int i = 0; i < 50 && Activities::AnyRunning(); i++)
    svcSleepThread(100000000ull);

  Services::Exit();
  return 0;
}
