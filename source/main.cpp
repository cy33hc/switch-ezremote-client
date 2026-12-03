#include <cstdlib>

#include <switch.h>

#include "util.h"
#include "config.h"
#include "lang.h"
#include "gui.h"
// #include "dbglogger.h"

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
	// dbglogger_init();
	// dbglogger_log("If you see this you've set up dbglogger correctly.");

  GUI::RenderLoop();

  Services::Exit();
  return 0;
}
