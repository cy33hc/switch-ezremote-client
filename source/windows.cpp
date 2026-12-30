#include <switch.h>
#include <stdio.h>
#include <cstdlib>
#include <algorithm>
#include <set>
#include "windows.h"
#include "fs.h"
#include "config.h"
#include "gui.h"
#include "actions.h"
#include "activity.h"
#include "util.h"
#include "lang.h"
#include "ime_dialog.h"
#include "IconsFontAwesome6.h"
#include "textures.h"

extern "C"
{
#include "inifile.h"
}

#define MAX_IMAGE_WIDTH 1280
#define MAX_IMAGE_HEIGHT 720

bool paused = false;
int view_mode;
static float scroll_direction = 0.0f;
static int selected_local_position = -1;
static int selected_remote_position = -1;

static ime_callback_t ime_callback = nullptr;
static ime_callback_t ime_after_update = nullptr;
static ime_callback_t ime_before_update = nullptr;
static ime_callback_t ime_cancelled = nullptr;
static std::vector<std::string> *ime_multi_field;
static char *ime_single_field;
static int ime_field_size;
static char resume_size_text[16];
static char retries_text[16];
static char parallel_threads_text[16];

bool handle_updates = false;
std::vector<DirEntry> local_files;
std::vector<DirEntry> remote_files;
std::set<DirEntry> multi_selected_local_files;
std::set<DirEntry> multi_selected_remote_files;
std::vector<DirEntry> local_paste_files;
std::vector<DirEntry> remote_paste_files;
ACTIONS paste_action;
DirEntry selected_local_file;
DirEntry selected_remote_file;
ACTIONS selected_action;
char status_message[1024];
char local_file_to_select[256];
char remote_file_to_select[256];
char local_filter[64];
char remote_filter[64];
char editor_text[1024];
int selected_browser = 0;
int saved_selected_browser;
// Activities dialog / quit-warning state (the old single-activity progress
// dialog and its globals are gone; the tracker in activity.cpp owns this).
bool show_activities = false;
bool quit_pending = false;
static bool focus_activities_button = false;
static uint64_t last_seen_activity_id = 0;
bool set_focus_to_local = false;
bool set_focus_to_remote = false;
bool set_focus_to_connect = false;
char extract_zip_folder[256];
char zip_file_path[384];
bool show_settings = false;

// Editor variables
std::vector<std::string> edit_buffer;
bool editor_inprogress = false;
char edit_line[1024];
int edit_line_num = 0;
char label[256];
bool editor_modified = false;
char edit_file[256];
int edit_line_to_select = -1;
std::string copy_text;
int apply_native_filter_state;

// Images varaibles
bool view_image= false;
Tex texture;

bool show_pkg_info = false;
std::map<std::string, std::string> sfo_params;

// Overwrite dialog variables
bool dont_prompt_overwrite = false;
bool dont_prompt_overwrite_cb = false;
int confirm_transfer_state = -1;
int overwrite_type = OVERWRITE_PROMPT;

int confirm_state = CONFIRM_NONE;
int confirm_kind = CONFIRM_KIND_YESNO;
char confirm_message[256];
ACTIONS action_to_take = ACTION_NONE;
PadState padstate;

namespace Windows
{

    void Init()
    {
        remoteclient = nullptr;

        sprintf(local_file_to_select, "..");
        sprintf(remote_file_to_select, "..");
        sprintf(status_message, "");
        sprintf(local_filter, "");
        sprintf(remote_filter, "");
        dont_prompt_overwrite = false;
        confirm_transfer_state = -1;
        confirm_kind = CONFIRM_KIND_YESNO;
        dont_prompt_overwrite_cb = false;
        overwrite_type = OVERWRITE_PROMPT;
        apply_native_filter_state = 2;

        Actions::RefreshLocalFiles(false);
    }

    void HandleWindowInput()
    {
        ImGuiIO &io = ImGui::GetIO();
        (void)io;

        if (ImGui::IsKeyPressed(ImGuiKey_A) && !paused)
        {
            if (selected_browser & LOCAL_BROWSER && selected_local_file.name != "..")
            {
                auto search_item = multi_selected_local_files.find(selected_local_file);
                if (search_item != multi_selected_local_files.end())
                {
                    multi_selected_local_files.erase(search_item);
                }
                else
                {
                    multi_selected_local_files.insert(selected_local_file);
                }
            }
            if (selected_browser & REMOTE_BROWSER && selected_remote_file.name != "..")
            {
                auto search_item = multi_selected_remote_files.find(selected_remote_file);
                if (search_item != multi_selected_remote_files.end())
                {
                    multi_selected_remote_files.erase(search_item);
                }
                else
                {
                    multi_selected_remote_files.insert(selected_remote_file);
                }
            }
        }

        if (ImGui::IsKeyPressed(ImGuiKey_GamepadR1) && !paused)
        {
            if(remoteclient != nullptr && remoteclient->IsConnected())
            {
                set_focus_to_remote = true;
            }
            else
            {
                set_focus_to_connect = true;
            }
        }

        if (ImGui::IsKeyPressed(ImGuiKey_GamepadL1) && !paused)
        {
            set_focus_to_local = true;
        }

        if (ImGui::IsKeyPressed(ImGuiKey_GamepadStart) && !paused)
        {
            selected_action = ACTION_DISCONNECT_AND_EXIT;
        }
    }

    void SetModalMode(bool modal)
    {
        paused = modal;
    }

    std::string getUniqueZipFilename()
    {
        std::string zipfolder;
        std::string zipname;
        std::vector<DirEntry> files;
        if (multi_selected_local_files.size() > 0)
            std::copy(multi_selected_local_files.begin(), multi_selected_local_files.end(), std::back_inserter(files));
        else
            files.push_back(selected_local_file);

        zipfolder = files.begin()->directory;

        if (files.size() == 1)
        {
            zipname = files.begin()->name;
        }
        else if (files.begin()->directory == "/")
        {
            zipname = "new_zip";
        }
        else
        {
            zipname = files.begin()->directory;
            zipname = zipname.substr(zipname.find_last_of("/") + 1);
        }

        std::string zip_path;
        if (zipfolder == "/")
            zip_path = zipfolder + zipname;
        else
            zip_path = zipfolder + "/" + zipname;
        int i = 0;
        while (true)
        {
            std::string temp_path;
            i > 0 ? temp_path = zip_path + "(" + std::to_string(i) + ").zip" : temp_path = zip_path + ".zip";
            if (!FS::FileExists(temp_path))
                return temp_path;
            i++;
        }
    }

    std::string getExtractFolder()
    {
        std::string zipfolder;
        std::vector<DirEntry> files;
        bool local_browser_selected = saved_selected_browser & LOCAL_BROWSER;
        bool remote_browser_selected = saved_selected_browser & REMOTE_BROWSER;

        if (local_browser_selected)
        {
            if (multi_selected_local_files.size() > 0)
                std::copy(multi_selected_local_files.begin(), multi_selected_local_files.end(), std::back_inserter(files));
            else
                files.push_back(selected_local_file);
        }
        else
        {
            if (multi_selected_remote_files.size() > 0)
                std::copy(multi_selected_remote_files.begin(), multi_selected_remote_files.end(), std::back_inserter(files));
            else
                files.push_back(selected_remote_file);
        }


        std::string filename = files.begin()->name;
        size_t dot_pos = filename.find_last_of(".");
        zipfolder = std::string(local_directory) + (Util::EndsWith(local_directory, "/") ? "" : "/") + filename.substr(0, dot_pos);
        return zipfolder;
    }

    void ConnectionPanel()
    {
        ImGuiStyle *style = &ImGui::GetStyle();
        ImVec4 *colors = style->Colors;

        if (paused || ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel))
        {
            set_focus_to_connect = false;
        }

        static char title[64];
        sprintf(title, "ezRemote %s", lang_strings[STR_CONNECTION_SETTINGS]);
        BeginGroupPanel(title, ImVec2(1265, 100));
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 10);
        char id[256];
        std::string hidden_password = (strlen(remote_settings->password) > 0) ? std::string("*******") : "";

        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 4);
        bool is_connected = remoteclient != nullptr && remoteclient->IsConnected();

        if (ImGui::IsWindowAppearing() || set_focus_to_connect)
        {
            ImGui::SetKeyboardFocusHere();
            set_focus_to_connect = false;
        }

        sprintf(id, "%s###connectbutton", is_connected ? lang_strings[STR_DISCONNECT] : lang_strings[STR_CONNECT]);
        if (ImGui::Button(id, ImVec2(140, 0)))
        {
            selected_action = is_connected ? ACTION_DISCONNECT : ACTION_CONNECT;
        }
        if (ImGui::IsItemHovered())
        {
            ImGui::BeginTooltip();
            ImGui::Text("%s", is_connected ? lang_strings[STR_DISCONNECT] : lang_strings[STR_CONNECT]);
            ImGui::EndTooltip();
        }
        ImGui::SameLine();

        if (is_connected)
        {
            ImGui::PushItemFlag(ImGuiItemFlags_Disabled, true);
            ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * 0.3f);
        }

        ImGui::SetNextItemWidth(80);
        if (ImGui::BeginCombo("##Site", display_site, ImGuiComboFlags_PopupAlignLeft | ImGuiComboFlags_HeightLargest | ImGuiComboFlags_NoArrowButton))
        {
            static char site_id[64];
            static char site_display[512];
            for (int n = 0; n < sites.size(); n++)
            {
                const bool is_selected = strcmp(sites[n].c_str(), last_site) == 0;
                sprintf(site_id, "%s %d", lang_strings[STR_SITE], n + 1);
                sprintf(site_display, "%s %d    %s", lang_strings[STR_SITE], n + 1, site_settings[sites[n]].server);
                if (ImGui::Selectable(site_display, is_selected))
                {
                    sprintf(last_site, "%s", sites[n].c_str());
                    sprintf(display_site, "%s", site_id);
                    remote_settings = &site_settings[sites[n]];
                }

                // Set the initial focus when opening the combo (scrolling + keyboard navigation focus)
                if (is_selected)
                    ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }
        if (is_connected)
        {
            ImGui::PopItemFlag();
            ImGui::PopStyleVar();
        }
        ImGui::SameLine();

        ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.0f, 1.0f));
        sprintf(id, "%s##server", remote_settings->server);
        int width = 450;
        if (remote_settings->type == CLIENT_TYPE_NFS)
            width = 700;
        else if (remote_settings->type == CLIENT_TYPE_HTTP_SERVER)
            width = 380;

        if (ImGui::Button(id, ImVec2(width, 0)))
        {
            ime_single_field = remote_settings->server;
            ResetImeCallbacks();
            ime_field_size = 255;
            ime_callback = SingleValueImeCallback;
            ime_after_update = AferServerChangeCallback;
            Dialog::initImeDialog(lang_strings[STR_SERVER], remote_settings->server, 255, SwkbdType_Normal, 0, 0);
            gui_mode = GUI_MODE_IME;
        }
        ImGui::SameLine();

        if (remote_settings->type == CLIENT_TYPE_HTTP_SERVER)
        {
            ImGui::SetNextItemWidth(110);
            if (ImGui::BeginCombo("##HttpServer", remote_settings->http_server_type, ImGuiComboFlags_PopupAlignLeft | ImGuiComboFlags_HeightLargest | ImGuiComboFlags_NoArrowButton))
            {
                for (int n = 0; n < http_servers.size(); n++)
                {
                    const bool is_selected = strcmp(http_servers[n].c_str(), remote_settings->http_server_type) == 0;
                    if (ImGui::Selectable(http_servers[n].c_str(), is_selected))
                    {
                        sprintf(remote_settings->http_server_type, "%s", http_servers[n].c_str());
                    }
                    // Set the initial focus when opening the combo (scrolling + keyboard navigation focus)
                    if (is_selected)
                        ImGui::SetItemDefaultFocus();
                }
                ImGui::EndCombo();
            }
        }

        if (remote_settings->type != CLIENT_TYPE_NFS)
        {
            ImGui::SameLine();
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 5);
            ImGui::TextColored(colors[ImGuiCol_ButtonHovered], "%s:", lang_strings[STR_USERNAME]);
            sprintf(id, "%s##username", remote_settings->username);
            ImGui::SameLine();
            if (ImGui::Button(id, ImVec2(100, 0)))
            {
                ime_single_field = remote_settings->username;
                ResetImeCallbacks();
                ime_field_size = 32;
                ime_callback = SingleValueImeCallback;
                Dialog::initImeDialog(lang_strings[STR_USERNAME], remote_settings->username, 32, SwkbdType_All, 0, 0);
                gui_mode = GUI_MODE_IME;
            }
            ImGui::SameLine();

            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 5);
            ImGui::TextColored(colors[ImGuiCol_ButtonHovered], "%s:", lang_strings[STR_PASSWORD]);
            ImGui::SameLine();
            sprintf(id, "%s##password", hidden_password.c_str());
            if (ImGui::Button(id, ImVec2(60, 0)))
            {
                ime_single_field = remote_settings->password;
                ResetImeCallbacks();
                ime_field_size = 127;
                ime_callback = SingleValueImeCallback;
                Dialog::initImeDialog(lang_strings[STR_PASSWORD], remote_settings->password, 127, SwkbdType_All, 0, 0);
                gui_mode = GUI_MODE_IME;
            }
        }
        ImGui::PopStyleVar();

        ImGui::SameLine();
        ImGui::SetCursorPosX(1205);
        if (focus_activities_button)
        {
            ImGui::SetKeyboardFocusHere();
            focus_activities_button = false;
        }

        // A new activity blinks the button for a moment, since the dialog no
        // longer opens by itself when that setting is off.
        static bool activity_seeded = false;
        static uint64_t last_known_activity_id = 0;
        static uint64_t flash_until = 0;

        Activity latest_activity;
        bool have_activity = Activities::Latest(&latest_activity);
        if (!activity_seeded)
        {
            // Adopt whatever already exists at startup without flashing.
            activity_seeded = true;
            if (have_activity)
                last_known_activity_id = latest_activity.id;
        }
        else if (have_activity && latest_activity.id != last_known_activity_id)
        {
            flash_until = Util::GetTick() + 2500000; // 2.5 s
            last_known_activity_id = latest_activity.id;
        }

        // Pulse for as long as any activity runs, plus a short blink for one
        // that finished before it was noticed.
        uint64_t activity_now = Util::GetTick();
        if (flash_until != 0 && activity_now >= flash_until)
            flash_until = 0;

        bool activity_running = Activities::AnyRunning();
        bool pulsing = activity_running || (flash_until != 0 && !show_activities);

        if (pulsing)
        {
            bool bright = ((int)(ImGui::GetTime() * 2.0) & 1) == 0;
            ImVec4 idle = ImGui::GetStyle().Colors[ImGuiCol_Button];
            ImGui::PushStyleColor(ImGuiCol_Button, bright ? ImVec4(0.85f, 0.45f, 0.15f, idle.w) : idle);
        }

        if (ImGui::Button(ICON_FA_CLOCK, ImVec2(25, 0)))
        {
            show_activities = true;
        }
        if (pulsing)
            ImGui::PopStyleColor();

        if (show_activities)
        {
            Activity latest;
            if (Activities::Latest(&latest))
                last_seen_activity_id = latest.id;
        }

        if (ImGui::IsItemHovered())
        {
            ImGui::BeginTooltip();
            ImGui::Text("%s", lang_strings[STR_ACTIVITIES]);
            ImGui::EndTooltip();
        }

        ImGui::SameLine();
        ImGui::SetCursorPosX(1240);
        if (ImGui::Button(ICON_FA_GEAR, ImVec2(25, 0)))
        {
            show_settings = true;
        }
        if (ImGui::IsItemHovered())
        {
            ImGui::BeginTooltip();
            ImGui::Text("%s", lang_strings[STR_SETTINGS]);
            ImGui::EndTooltip();
        }

        ImGui::Dummy(ImVec2(0, 10));
        EndGroupPanel();
    }

    void BrowserPanel()
    {
        ImGuiStyle *style = &ImGui::GetStyle();
        ImVec4 *colors = style->Colors;
        selected_browser = 0;

        ImGui::Dummy(ImVec2(0, 5));
        BeginGroupPanel(lang_strings[STR_LOCAL], ImVec2(628, 420));
        ImGui::Dummy(ImVec2(0, 10));

        float posX = ImGui::GetCursorPosX();
        ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.0f, 1.0f));
        ImGui::TextColored(colors[ImGuiCol_ButtonHovered], "%s:", lang_strings[STR_DIRECTORY]);
        ImGui::SameLine();
        ImVec2 size = ImGui::CalcTextSize(local_directory);
        ImGui::SetCursorPosX(posX + 110);
        ImGui::PushID("local_directory##local");
        if (ImGui::Button(local_directory, ImVec2(375, 0)))
        {
            ime_single_field = local_directory;
            ResetImeCallbacks();
            ime_field_size = 255;
            ime_after_update = AfterLocalFileChangesCallback;
            ime_callback = SingleValueImeCallback;
            Dialog::initImeDialog(lang_strings[STR_DIRECTORY], local_directory, 256, SwkbdType_All, 0, 0);
            gui_mode = GUI_MODE_IME;
        }
        ImGui::PopID();
        ImGui::PopStyleVar();
        if (size.x > 275 && ImGui::IsItemHovered())
        {
            ImGui::BeginTooltip();
            ImGui::Text(local_directory);
            ImGui::EndTooltip();
        }
        ImGui::SameLine();

        ImGui::PushID("refresh##local");
        if (ImGui::Button(lang_strings[STR_REFRESH], ImVec2(110, 25)))
        {
            selected_action = ACTION_REFRESH_LOCAL_FILES;
        }
        if (ImGui::IsItemHovered())
        {
            ImGui::BeginTooltip();
            ImGui::Text(lang_strings[STR_REFRESH]);
            ImGui::EndTooltip();
        }
        ImGui::PopID();

        ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.0f, 1.0f));
        ImGui::TextColored(colors[ImGuiCol_ButtonHovered], "%s:", lang_strings[STR_FILTER]);
        ImGui::SameLine();
        ImGui::SetCursorPosX(posX + 110);
        ImGui::PushID("local_filter##local");
        if (ImGui::Button(local_filter, ImVec2(375, 0)))
        {
            ime_single_field = local_filter;
            ResetImeCallbacks();
            ime_field_size = 63;
            ime_callback = SingleValueImeCallback;
            Dialog::initImeDialog(lang_strings[STR_FILTER], local_filter, 63, SwkbdType_All, 0, 0);
            gui_mode = GUI_MODE_IME;
        }
        ImGui::PopID();
        ImGui::PopStyleVar();
        ImGui::SameLine();

        ImGui::PushID("search##local");
        if (ImGui::Button(lang_strings[STR_SEARCH], ImVec2(110, 25)))
        {
            selected_action = ACTION_APPLY_LOCAL_FILTER;
        }
        ImGui::PopID();
        if (ImGui::IsItemHovered())
        {
            ImGui::BeginTooltip();
            ImGui::Text(lang_strings[STR_SEARCH]);
            ImGui::EndTooltip();
        }

        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 10);

        ImGui::BeginChild("Local##ChildWindow", ImVec2(609, 420));
        ImGui::Separator();
        ImGui::Columns(2, "Local##Columns", true);
        int i = 0;
        if (set_focus_to_local)
        {
            set_focus_to_local = false;
            ImGui::SetWindowFocus();
        }

        for (int j = 0; j < local_files.size(); j++)
        {
            DirEntry item = local_files[j];
            
            ImGui::SetColumnWidth(-1, 460);
            ImGui::PushID(i);
            auto search_item = multi_selected_local_files.find(item);
            if (search_item != multi_selected_local_files.end())
            {
                ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(0, 255, 0, 255));
            }
            if (ImGui::Selectable(item.name.c_str(), false, ImGuiSelectableFlags_SpanAllColumns, ImVec2(609, 0)))
            {
                selected_local_file = item;
                saved_selected_browser = LOCAL_BROWSER;
                if (item.isDir)
                {
                    selected_action = ACTION_CHANGE_LOCAL_DIRECTORY;
                }
                else
                {
                    std::string filename = Util::ToLower(selected_local_file.name);
                    size_t dot_pos = filename.find_last_of(".");
                    if (dot_pos != std::string::npos)
                    {
                        std::string ext = filename.substr(dot_pos);
                        if (image_file_extensions.find(ext) != image_file_extensions.end())
                        {
                            selected_action = ACTION_VIEW_LOCAL_IMAGE;
                        }
                        else if (text_file_extensions.find(ext) != text_file_extensions.end())
                        {
                            selected_action = ACTION_LOCAL_EDIT;
                        }
                    }
                }
            }
            ImGui::PopID();
            if (ImGui::IsItemFocused())
            {
                selected_local_file = item;
            }
            if (ImGui::IsItemHovered())
            {
                if (ImGui::CalcTextSize(item.name.c_str()).x > 450)
                {
                    ImGui::BeginTooltip();
                    ImGui::Text("%s", item.name.c_str());
                    ImGui::EndTooltip();
                }
                if (ImGui::IsKeyPressed(ImGuiKey_GamepadDpadUp) && !paused)
                {
                    if (j == 0)
                    {
                        selected_local_position = local_files.size()-1;
                        scroll_direction = 0.0f;
                    }
                }
                else if (ImGui::IsKeyPressed(ImGuiKey_GamepadDpadDown) && !paused)
                {
                    if (j == local_files.size()-1)
                    {
                        selected_local_position = 0;
                        scroll_direction = 1.0f;
                    }
                }
            }
            if (ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows))
            {
                if (strcmp(local_file_to_select, item.name.c_str()) == 0)
                {
                    SetNavFocusHere();
                    ImGui::SetScrollHereY(0.5f);
                    sprintf(local_file_to_select, "");
                }
                if (selected_local_position == j && !paused)
                {
                    SetNavFocusHere();
                    ImGui::SetScrollHereY(scroll_direction);
                    selected_local_position = -1;
                }
                selected_browser |= LOCAL_BROWSER;
            }
            ImGui::NextColumn();
            ImGui::SetColumnWidth(-1, 120);
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetColumnWidth() - ImGui::CalcTextSize(item.display_size).x - ImGui::GetScrollX() - ImGui::GetStyle().ItemSpacing.x);
            ImGui::Text(item.display_size);
            if (search_item != multi_selected_local_files.end())
            {
                ImGui::PopStyleColor();
            }
            ImGui::NextColumn();
            ImGui::Separator();
            i++;
        }
        ImGui::Columns(1);
        ImGui::EndChild();
        EndGroupPanel();
        ImGui::SameLine();

        BeginGroupPanel(lang_strings[STR_REMOTE], ImVec2(628, 420));
        ImGui::Dummy(ImVec2(0, 10));
        posX = ImGui::GetCursorPosX();
        ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.0f, 1.0f));
        ImGui::TextColored(colors[ImGuiCol_ButtonHovered], "%s:", lang_strings[STR_DIRECTORY]);
        ImGui::SameLine();
        size = ImGui::CalcTextSize(remote_directory);
        ImGui::SetCursorPosX(posX + 110);
        ImGui::PushID("remote_directory##remote");
        if (ImGui::Button(remote_directory, ImVec2(375, 0)))
        {
            ime_single_field = remote_directory;
            ResetImeCallbacks();
            ime_field_size = 255;
            ime_after_update = AfterRemoteFileChangesCallback;
            ime_callback = SingleValueImeCallback;
            Dialog::initImeDialog(lang_strings[STR_DIRECTORY], remote_directory, 256, SwkbdType_All, 0, 0);
            gui_mode = GUI_MODE_IME;
        }
        ImGui::PopID();
        ImGui::PopStyleVar();
        if (size.x > 275 && ImGui::IsItemHovered())
        {
            ImGui::BeginTooltip();
            ImGui::Text(remote_directory);
            ImGui::EndTooltip();
        }

        ImGui::SameLine();
        ImGui::PushID("refresh##remote");
        if (ImGui::Button(lang_strings[STR_REFRESH], ImVec2(110, 25)))
        {
            selected_action = ACTION_REFRESH_REMOTE_FILES;
        }
        ImGui::PopID();
        if (ImGui::IsItemHovered())
        {
            ImGui::BeginTooltip();
            ImGui::Text(lang_strings[STR_REFRESH]);
            ImGui::EndTooltip();
        }

        ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.0f, 1.0f));
        ImGui::TextColored(colors[ImGuiCol_ButtonHovered], "%s:", lang_strings[STR_FILTER]);
        ImGui::SameLine();
        ImGui::SetCursorPosX(posX + 110);
        ImGui::PushID("remote_filter##remote");
        if (ImGui::Button(remote_filter, ImVec2(375, 0)))
        {
            ime_single_field = remote_filter;
            ResetImeCallbacks();
            ime_field_size = 63;
            ime_callback = SingleValueImeCallback;
            Dialog::initImeDialog(lang_strings[STR_FILTER], remote_filter, 63, SwkbdType_All, 0, 0);
            gui_mode = GUI_MODE_IME;
        };
        ImGui::PopID();
        ImGui::PopStyleVar();
        ImGui::SameLine();

        ImGui::PushID("search##remote");
        if (ImGui::Button(lang_strings[STR_SEARCH], ImVec2(110, 25)))
        {
            selected_action = ACTION_APPLY_REMOTE_FILTER;
        }
        ImGui::PopID();
        if (ImGui::IsItemHovered())
        {
            ImGui::BeginTooltip();
            ImGui::Text(lang_strings[STR_SEARCH]);
            ImGui::EndTooltip();
        }

        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 10);
        ImGui::BeginChild(ImGui::GetID("Remote##ChildWindow"), ImVec2(609, 420));
        if (set_focus_to_remote)
        {
            set_focus_to_remote = false;
            ImGui::SetWindowFocus();
        }
        ImGui::Separator();
        ImGui::Columns(2, "Remote##Columns", true);
        i = 99999;
        for (int j = 0; j < remote_files.size(); j++)
        {
            DirEntry item = remote_files[j];

            ImGui::SetColumnWidth(-1, 460);
            auto search_item = multi_selected_remote_files.find(item);
            if (search_item != multi_selected_remote_files.end())
            {
                ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(0, 255, 0, 255));
            }
            ImGui::PushID(i);
            if (ImGui::Selectable(item.name.c_str(), false, ImGuiSelectableFlags_SpanAllColumns, ImVec2(609, 0)))
            {
                selected_remote_file = item;
                saved_selected_browser = REMOTE_BROWSER;
                if (item.isDir)
                {
                    selected_action = ACTION_CHANGE_REMOTE_DIRECTORY;
                }
                else
                {
                    std::string filename = Util::ToLower(selected_remote_file.name);
                    size_t dot_pos = filename.find_last_of(".");
                    if (dot_pos != std::string::npos)
                    {
                        std::string ext = filename.substr(dot_pos);
                        if (image_file_extensions.find(ext) != image_file_extensions.end())
                        {
                            selected_action = ACTION_VIEW_REMOTE_IMAGE;
                        }
                        else if (text_file_extensions.find(ext) != text_file_extensions.end())
                        {
                            selected_action = ACTION_REMOTE_EDIT;
                        }
                    }
                }
            }
            if (ImGui::IsItemFocused())
            {
                selected_remote_file = item;
            }
            if (ImGui::IsItemHovered())
            {
                if (ImGui::CalcTextSize(item.name.c_str()).x > 450)
                {
                    ImGui::BeginTooltip();
                    ImGui::Text("%s", item.name.c_str());
                    ImGui::EndTooltip();
                }
                if (ImGui::IsKeyPressed(ImGuiKey_GamepadDpadUp) && !paused)
                {
                    if (j == 0)
                    {
                        selected_remote_position = remote_files.size()-1;
                        scroll_direction = 0.0f;
                    }
                }
                else if (ImGui::IsKeyPressed(ImGuiKey_GamepadDpadDown) && !paused)
                {
                    if (j == remote_files.size()-1)
                    {
                        selected_remote_position = 0;
                        scroll_direction = 1.0f;
                    }
                }
            }
            ImGui::PopID();
            if (ImGui::IsItemFocused())
            {
                selected_remote_file = item;
            }
            if (ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows))
            {
                if (strcmp(remote_file_to_select, item.name.c_str()) == 0)
                {
                    SetNavFocusHere();
                    ImGui::SetScrollHereY(0.5f);
                    sprintf(remote_file_to_select, "");
                }
                if (selected_remote_position == j && !paused)
                {
                    SetNavFocusHere();
                    ImGui::SetScrollHereY(scroll_direction);
                    selected_remote_position = -1;
                }
                selected_browser |= REMOTE_BROWSER;
            }
            ImGui::NextColumn();
            ImGui::SetColumnWidth(-1, 120);
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetColumnWidth() - ImGui::CalcTextSize(item.display_size).x - ImGui::GetScrollX() - ImGui::GetStyle().ItemSpacing.x);
            ImGui::Text(item.display_size);
            if (search_item != multi_selected_remote_files.end())
            {
                ImGui::PopStyleColor();
            }
            ImGui::NextColumn();
            ImGui::Separator();
            i++;
        }
        ImGui::Columns(1);
        ImGui::EndChild();
        EndGroupPanel();

        if (ImGui::IsKeyPressed(ImGuiKey_GamepadL2) && !paused)
        {
            if (selected_browser & LOCAL_BROWSER)
            {
                selected_local_file = local_files[0];
                selected_action = ACTION_CHANGE_LOCAL_DIRECTORY;
            }
            else if (selected_browser & REMOTE_BROWSER)
            {
                if (remoteclient != nullptr && remote_files.size() > 0)
                {
                    selected_remote_file = remote_files[0];
                    selected_action = ACTION_CHANGE_REMOTE_DIRECTORY;
                }
            }
        }
    }

    void StatusPanel()
    {
        ImGui::Dummy(ImVec2(0, 5));
        BeginGroupPanel(lang_strings[STR_MESSAGES], ImVec2(1265, 100));
        ImVec2 pos = ImGui::GetCursorPos();
        ImGui::Dummy(ImVec2(925, 30));
        ImGui::SetCursorPos(pos);
        ImGui::PushTextWrapPos(925);
        if (strncmp(status_message, "4", 1) == 0 || strncmp(status_message, "3", 1) == 0)
        {
            ImGui::TextColored(ImVec4(1.0f, 0.0f, 0.0f, 1.0f), status_message);
        }
        else
        {
            ImGui::Text(status_message);
        }
        ImGui::PopTextWrapPos();
        ImGui::SameLine();
        EndGroupPanel();
    }

    int getSelectableFlag(uint32_t remote_action)
    {
        int flag = ImGuiSelectableFlags_Disabled;
        bool local_browser_selected = saved_selected_browser & LOCAL_BROWSER;
        bool remote_browser_selected = saved_selected_browser & REMOTE_BROWSER;

        if ((local_browser_selected && selected_local_file.selectable) ||
            (remote_browser_selected && selected_remote_file.selectable &&
             remoteclient != nullptr && (remoteclient->SupportedActions() & remote_action)))
        {
            flag = ImGuiSelectableFlags_None;
        }

        return flag;
    }

    void ShowActionsDialog()
    {
        ImGuiIO &io = ImGui::GetIO();
        (void)io;
        ImGuiStyle *style = &ImGui::GetStyle();
        ImVec4 *colors = style->Colors;
        int flags;

        if (ImGui::IsKeyDown(ImGuiKey_GamepadFaceUp) && !paused)
        {
            if (!paused)
                saved_selected_browser = selected_browser;

            if (saved_selected_browser > 0)
            {
                SetModalMode(true);
                ImGui::OpenPopup(lang_strings[STR_ACTIONS]);
            }
        }

        bool local_browser_selected = saved_selected_browser & LOCAL_BROWSER;
        bool remote_browser_selected = saved_selected_browser & REMOTE_BROWSER;
        if (local_browser_selected)
        {
            ImGui::SetNextWindowPos(ImVec2(210, 190));
        }
        else if (remote_browser_selected)
        {
            ImGui::SetNextWindowPos(ImVec2(830, 250));
        }
        ImGui::SetNextWindowSizeConstraints(ImVec2(230, 150), ImVec2(230, 450), NULL, NULL);
        if (ImGui::BeginPopupModal(lang_strings[STR_ACTIONS], NULL, ImGuiWindowFlags_AlwaysAutoResize))
        {
            ImGui::PushID("Select All##settings");
            if (ImGui::Selectable(lang_strings[STR_SELECT_ALL], false, ImGuiSelectableFlags_DontClosePopups, ImVec2(220, 0)))
            {
                SetModalMode(false);
                if (local_browser_selected)
                    selected_action = ACTION_LOCAL_SELECT_ALL;
                else if (remote_browser_selected)
                    selected_action = ACTION_REMOTE_SELECT_ALL;
                ImGui::CloseCurrentPopup();
            }
            ImGui::PopID();
            ImGui::Separator();

            ImGui::PushID("Clear All##settings");
            if (ImGui::Selectable(lang_strings[STR_CLEAR_ALL], false, ImGuiSelectableFlags_DontClosePopups, ImVec2(220, 0)))
            {
                SetModalMode(false);
                if (local_browser_selected)
                    selected_action = ACTION_LOCAL_CLEAR_ALL;
                else if (remote_browser_selected)
                    selected_action = ACTION_REMOTE_CLEAR_ALL;
                ImGui::CloseCurrentPopup();
            }
            ImGui::PopID();
            ImGui::Separator();

            if (local_browser_selected)
            {
                ImGui::PushID("Cut##settings");
                if (ImGui::Selectable(lang_strings[STR_CUT], false, ImGuiSelectableFlags_DontClosePopups, ImVec2(220, 0)))
                {
                    selected_action = ACTION_LOCAL_CUT;
                    SetModalMode(false);
                    ImGui::CloseCurrentPopup();
                }
                ImGui::PopID();
                ImGui::Separator();
            
                ImGui::PushID("Copy##settings");
                if (ImGui::Selectable(lang_strings[STR_COPY], false, ImGuiSelectableFlags_DontClosePopups, ImVec2(220, 0)))
                {
                    selected_action = ACTION_LOCAL_COPY;
                    SetModalMode(false);
                    ImGui::CloseCurrentPopup();
                }
                ImGui::PopID();
                ImGui::Separator();

                ImGui::PushID("Paste##settings");
                flags = ImGuiSelectableFlags_Disabled;
                if (local_browser_selected && local_paste_files.size())
                    flags = ImGuiSelectableFlags_None;
                if (ImGui::Selectable(lang_strings[STR_PASTE], false, flags | ImGuiSelectableFlags_DontClosePopups, ImVec2(220, 0)))
                {
                    SetModalMode(false);
                    selected_action = ACTION_LOCAL_PASTE;
                    confirm_transfer_state = 0;
                    dont_prompt_overwrite_cb = dont_prompt_overwrite;
                    ImGui::CloseCurrentPopup();
                }
                if (ImGui::IsItemHovered())
                {
                    int height = local_browser_selected ? (local_paste_files.size() * 30) + 42 : (remote_paste_files.size() * 30) + 42;
                    ImGui::SetNextWindowSize(ImVec2(500, height));
                    ImGui::BeginTooltip();
                    int text_width = ImGui::CalcTextSize(lang_strings[STR_FILES]).x;
                    int file_pos = ImGui::GetCursorPosX() + text_width + 15;
                    ImGui::Text("%s: %s", lang_strings[STR_TYPE], paste_action == ACTION_LOCAL_CUT ? lang_strings[STR_CUT] : lang_strings[STR_COPY]);
                    ImGui::Text("%s:", lang_strings[STR_FILES]);
                    ImGui::SameLine();
                    std::vector<DirEntry> files = local_paste_files;
                    for (std::vector<DirEntry>::iterator it = files.begin(); it != files.end(); ++it)
                    {
                        ImGui::SetCursorPosX(file_pos);
                        ImGui::Text("%s", it->path.c_str());
                    }
                    ImGui::EndTooltip();
                }
                ImGui::PopID();
                ImGui::Separator();
            }

            ImGui::PushID("Delete##settings");
            if (ImGui::Selectable(lang_strings[STR_DELETE], false, getSelectableFlag(REMOTE_ACTION_DELETE) | ImGuiSelectableFlags_DontClosePopups, ImVec2(220, 0)))
            {
                confirm_kind = CONFIRM_KIND_YESNO;
                confirm_state = CONFIRM_WAIT;
                sprintf(confirm_message, lang_strings[STR_DEL_CONFIRM_MSG]);
                if (local_browser_selected)
                    action_to_take = ACTION_DELETE_LOCAL;
                else if (remote_browser_selected)
                    action_to_take = ACTION_DELETE_REMOTE;
            }
            ImGui::PopID();
            ImGui::Separator();

            flags = getSelectableFlag(REMOTE_ACTION_RENAME);
            if ((local_browser_selected && multi_selected_local_files.size() > 1) ||
                (remote_browser_selected && multi_selected_remote_files.size() > 1))
                flags = ImGuiSelectableFlags_None;
            ImGui::PushID("Rename##settings");
            if (ImGui::Selectable(lang_strings[STR_RENAME], false, flags | ImGuiSelectableFlags_DontClosePopups, ImVec2(220, 0)))
            {
                if (local_browser_selected)
                    selected_action = ACTION_RENAME_LOCAL;
                else if (remote_browser_selected)
                    selected_action = ACTION_RENAME_REMOTE;
                SetModalMode(false);
                ImGui::CloseCurrentPopup();
            }
            ImGui::PopID();
            ImGui::Separator();

            flags = ImGuiSelectableFlags_None;
            if (remote_browser_selected && remoteclient != nullptr && !(remoteclient->SupportedActions() & REMOTE_ACTION_NEW_FOLDER))
            {
                flags = ImGuiSelectableFlags_Disabled;
            }
            ImGui::PushID("New Folder##settings");
            if (ImGui::Selectable(lang_strings[STR_NEW_FOLDER], false, flags | ImGuiSelectableFlags_DontClosePopups, ImVec2(220, 0)))
            {
                if (local_browser_selected)
                    selected_action = ACTION_NEW_LOCAL_FOLDER;
                else if (remote_browser_selected)
                    selected_action = ACTION_NEW_REMOTE_FOLDER;
                SetModalMode(false);
                ImGui::CloseCurrentPopup();
            }
            ImGui::PopID();
            ImGui::Separator();

            ImGui::PushID("New File##settings");
            flags = ImGuiSelectableFlags_None;
            if (remote_browser_selected && remoteclient != nullptr && !(remoteclient->SupportedActions() & REMOTE_ACTION_NEW_FILE))
            {
                flags = ImGuiSelectableFlags_Disabled;
            }
            if (ImGui::Selectable(lang_strings[STR_NEW_FILE], false, flags | ImGuiSelectableFlags_DontClosePopups, ImVec2(220, 0)))
            {
                if (local_browser_selected)
                    selected_action = ACTION_NEW_LOCAL_FILE;
                else if (remote_browser_selected)
                    selected_action = ACTION_NEW_REMOTE_FILE;
                SetModalMode(false);
                ImGui::CloseCurrentPopup();
            }
            ImGui::PopID();
            ImGui::Separator();

            ImGui::PushID("Edit##settings");
            flags = ImGuiSelectableFlags_None;
            if ((remote_browser_selected && remoteclient != nullptr && (!(remoteclient->SupportedActions() & REMOTE_ACTION_EDIT) || selected_remote_file.isDir)) ||
                (local_browser_selected && selected_local_file.isDir))
            {
                flags = ImGuiSelectableFlags_Disabled;
            }
            if (ImGui::Selectable(lang_strings[STR_EDIT], false, flags | ImGuiSelectableFlags_DontClosePopups, ImVec2(220, 0)))
            {
                if (local_browser_selected)
                {
                    selected_action = ACTION_LOCAL_EDIT;
                }
                else
                {
                    selected_action = ACTION_REMOTE_EDIT;
                }
                SetModalMode(false);
                ImGui::CloseCurrentPopup();
            }
            ImGui::PopID();
            ImGui::Separator();

            ImGui::PushID("Extract##settings");
            if (ImGui::Selectable(lang_strings[STR_EXTRACT], false, ImGuiSelectableFlags_DontClosePopups, ImVec2(220, 0)))
            {
                ResetImeCallbacks();
                sprintf(extract_zip_folder, "%s", getExtractFolder().c_str());
                ime_single_field = extract_zip_folder;
                ime_field_size = 255;
                ime_callback = SingleValueImeCallback;
                if (local_browser_selected)
                    ime_after_update = AfterExtractFolderCallback;
                else
                    ime_after_update = AfterExtractRemoteFolderCallback;
                Dialog::initImeDialog(lang_strings[STR_EXTRACT_LOCATION], extract_zip_folder, 255, SwkbdType_All, 0, 0);
                gui_mode = GUI_MODE_IME;
                SetModalMode(false);
                ImGui::CloseCurrentPopup();
            }
            ImGui::PopID();
            ImGui::Separator();

            flags = ImGuiSelectableFlags_Disabled;
            if (local_browser_selected)
            {
                ImGui::PushID("Compress##settings");
                if (ImGui::Selectable(lang_strings[STR_COMPRESS], false, getSelectableFlag(REMOTE_ACTION_NONE) | ImGuiSelectableFlags_DontClosePopups, ImVec2(220, 0)))
                {
                    std::string zipname;
                    std::string zipfolder;

                    ResetImeCallbacks();
                    sprintf(zip_file_path, "%s", getUniqueZipFilename().c_str());
                    ime_single_field = zip_file_path;
                    ime_field_size = 383;
                    ime_callback = SingleValueImeCallback;
                    ime_after_update = AfterZipFileCallback;
                    Dialog::initImeDialog(lang_strings[STR_ZIP_FILE_PATH], zip_file_path, 383, SwkbdType_All, 0, 0);
                    gui_mode = GUI_MODE_IME;
                    SetModalMode(false);
                    ImGui::CloseCurrentPopup();
                }
                ImGui::PopID();
                ImGui::Separator();

                flags = getSelectableFlag(REMOTE_ACTION_UPLOAD);
                if (local_browser_selected && remoteclient != nullptr && !(remoteclient->SupportedActions() & REMOTE_ACTION_UPLOAD))
                {
                    flags = ImGuiSelectableFlags_Disabled;
                }
                ImGui::PushID("Upload##settings");
                if (ImGui::Selectable(lang_strings[STR_UPLOAD], false, flags | ImGuiSelectableFlags_DontClosePopups, ImVec2(220, 0)))
                {
                    SetModalMode(false);
                    selected_action = ACTION_UPLOAD;
                    confirm_transfer_state = 0;
                    dont_prompt_overwrite_cb = dont_prompt_overwrite;
                    ImGui::CloseCurrentPopup();
                }
                ImGui::PopID();
                ImGui::Separator();
            }

            if (remote_browser_selected)
            {
                ImGui::PushID("Download##settings");
                if (ImGui::Selectable(lang_strings[STR_DOWNLOAD], false, getSelectableFlag(REMOTE_ACTION_DOWNLOAD) | ImGuiSelectableFlags_DontClosePopups, ImVec2(220, 0)))
                {
                    SetModalMode(false);
                    selected_action = ACTION_DOWNLOAD;
                    confirm_transfer_state = 0;
                    dont_prompt_overwrite_cb = dont_prompt_overwrite;
                    ImGui::CloseCurrentPopup();
                }
                ImGui::PopID();
                ImGui::Separator();
            }

            flags = ImGuiSelectableFlags_Disabled;
            if (local_browser_selected || remote_browser_selected)
                flags = ImGuiSelectableFlags_None;
            ImGui::PushID("Properties##settings");
            if (ImGui::Selectable(lang_strings[STR_PROPERTIES], false, flags | ImGuiSelectableFlags_DontClosePopups, ImVec2(220, 0)))
            {
                if (local_browser_selected)
                    selected_action = ACTION_SHOW_LOCAL_PROPERTIES;
                else if (remote_browser_selected)
                    selected_action = ACTION_SHOW_REMOTE_PROPERTIES;
                SetModalMode(false);
                ImGui::CloseCurrentPopup();
            }
            ImGui::PopID();
            ImGui::Separator();

            ImGui::PushID("Cancel##settings");
            if (ImGui::Selectable(lang_strings[STR_CANCEL], false, ImGuiSelectableFlags_DontClosePopups, ImVec2(220, 0)))
            {
                SetModalMode(false);
                ImGui::CloseCurrentPopup();
            }
            ImGui::PopID();
            if (ImGui::IsWindowAppearing())
            {
                ImGui::SetItemDefaultFocus();
            }

            if (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false))
            {
                SetModalMode(false);
                ImGui::CloseCurrentPopup();
            }

            ImGui::EndPopup();
        }

        if (confirm_state == CONFIRM_WAIT)
        {
            bool overwrite_prompt = (confirm_kind == CONFIRM_KIND_OVERWRITE);
            float dialog_width = overwrite_prompt ? 720.0f : 500.0f;

            ImGui::OpenPopup(lang_strings[STR_CONFIRM]);
            ImGui::SetNextWindowSizeConstraints(ImVec2(dialog_width, 100), ImVec2(dialog_width, 200), NULL, NULL);
            ImGuiViewport *viewport = ImGui::GetMainViewport();
            ImGui::SetNextWindowPos(
                ImVec2(viewport->Pos.x + viewport->Size.x * 0.5f,
                       viewport->Pos.y + viewport->Size.y * 0.5f),
                ImGuiCond_Always, ImVec2(0.5f, 0.5f));
            if (ImGui::BeginPopupModal(lang_strings[STR_CONFIRM], NULL, ImGuiWindowFlags_AlwaysAutoResize))
            {
                ImGui::PushTextWrapPos(ImGui::GetCursorPos().x + dialog_width - 20);
                ImGui::Text("%s", confirm_message);
                ImGui::PopTextWrapPos();
                ImGui::NewLine();
                ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 5);

                if (overwrite_prompt)
                {
                    // The worker thread owns the operation; the prompt only
                    // answers it, so no action should be dispatched from here.
                    selected_action = ACTION_NONE;
                    float buttons_width = 120 + 140 + 200 + 120 + ImGui::GetStyle().ItemSpacing.x * 3;
                    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (ImGui::GetContentRegionAvail().x - buttons_width) * 0.5f);
                    if (ImGui::IsWindowAppearing())
                    {
                        ImGui::SetKeyboardFocusHere();
                    }
                    if (ImGui::Button(lang_strings[STR_SKIP], ImVec2(120, 0)))
                    {
                        confirm_state = CONFIRM_NO;
                        SetModalMode(false);
                        ImGui::CloseCurrentPopup();
                    }
                    ImGui::SameLine();
                    if (ImGui::Button(lang_strings[STR_OVERWRITE], ImVec2(140, 0)))
                    {
                        confirm_state = CONFIRM_YES;
                        SetModalMode(false);
                        ImGui::CloseCurrentPopup();
                    }
                    ImGui::SameLine();
                    if (ImGui::Button(lang_strings[STR_ALWAYS_OVERWRITE], ImVec2(200, 0)))
                    {
                        confirm_state = CONFIRM_ALL;
                        SetModalMode(false);
                        ImGui::CloseCurrentPopup();
                    }
                    ImGui::SameLine();
                    if (ImGui::Button(lang_strings[STR_CANCEL], ImVec2(120, 0)))
                    {
                        confirm_state = CONFIRM_CANCEL;
                        SetModalMode(false);
                        ImGui::CloseCurrentPopup();
                    }
                }
                else
                {
                    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 165);
                    if (ImGui::Button(lang_strings[STR_NO], ImVec2(60, 0)))
                    {
                        confirm_state = CONFIRM_NO;
                        selected_action = ACTION_NONE;
                        SetModalMode(false);
                        ImGui::CloseCurrentPopup();
                    };
                    ImGui::SameLine();
                    if (ImGui::Button(lang_strings[STR_YES], ImVec2(60, 0)))
                    {
                        confirm_state = CONFIRM_YES;
                        selected_action = action_to_take;
                        SetModalMode(false);
                        ImGui::CloseCurrentPopup();
                    }
                }
                ImGui::EndPopup();
            }
        }

        if (confirm_transfer_state == 0 && !dont_prompt_overwrite)
        {
            ImGui::OpenPopup(lang_strings[STR_OVERWRITE_OPTIONS]);
            ImGui::SetNextWindowSizeConstraints(ImVec2(480, 100), ImVec2(480, 400), NULL, NULL);
            ImGuiViewport *viewport = ImGui::GetMainViewport();
            ImGui::SetNextWindowPos(
                ImVec2(viewport->Pos.x + viewport->Size.x * 0.5f,
                       viewport->Pos.y + viewport->Size.y * 0.5f),
                ImGuiCond_Always, ImVec2(0.5f, 0.5f));
            if (ImGui::BeginPopupModal(lang_strings[STR_OVERWRITE_OPTIONS], NULL, ImGuiWindowFlags_AlwaysAutoResize))
            {
                ImGui::RadioButton(lang_strings[STR_DONT_OVERWRITE], &overwrite_type, 0);
                ImGui::RadioButton(lang_strings[STR_ASK_FOR_CONFIRM], &overwrite_type, 1);
                ImGui::RadioButton(lang_strings[STR_DONT_ASK_CONFIRM], &overwrite_type, 2);
                ImGui::Separator();
                ImGui::Checkbox("##AlwaysUseOption", &dont_prompt_overwrite_cb);
                ImGui::SameLine();
                ImGui::PushTextWrapPos(ImGui::GetCursorPos().x + 465);
                ImGui::Text(lang_strings[STR_ALLWAYS_USE_OPTION]);
                ImGui::PopTextWrapPos();
                ImGui::Separator();

                ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 140);
                ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 5);
                if (ImGui::Button(lang_strings[STR_CANCEL], ImVec2(100, 0)))
                {
                    confirm_transfer_state = 2;
                    dont_prompt_overwrite_cb = dont_prompt_overwrite;
                    selected_action = ACTION_NONE;
                    ImGui::CloseCurrentPopup();
                };
                if (ImGui::IsWindowAppearing())
                {
                    ImGui::SetItemDefaultFocus();
                }
                ImGui::SameLine();
                if (ImGui::Button(lang_strings[STR_CONTINUE], ImVec2(100, 0)))
                {
                    confirm_transfer_state = 1;
                    dont_prompt_overwrite = dont_prompt_overwrite_cb;
                    ImGui::CloseCurrentPopup();
                }
                ImGui::EndPopup();
            }
        }
    }

    void ShowPropertiesDialog(DirEntry item)
    {
        ImGuiIO &io = ImGui::GetIO();
        (void)io;
        ImGuiStyle *style = &ImGui::GetStyle();
        ImVec4 *colors = style->Colors;
        SetModalMode(true);
        ImGui::OpenPopup(lang_strings[STR_PROPERTIES]);

        ImGui::SetNextWindowPos(ImVec2(380, 250));
        ImGui::SetNextWindowSizeConstraints(ImVec2(500, 80), ImVec2(500, 250), NULL, NULL);
        if (ImGui::BeginPopupModal(lang_strings[STR_PROPERTIES], NULL, ImGuiWindowFlags_AlwaysAutoResize))
        {
            ImGui::TextColored(colors[ImGuiCol_ButtonHovered], "%s:", lang_strings[STR_TYPE]);
            ImGui::SameLine();
            ImGui::SetCursorPosX(105);
            ImGui::Text(item.isDir ? lang_strings[STR_FOLDER] : lang_strings[STR_FILE]);
            ImGui::Separator();

            ImGui::TextColored(colors[ImGuiCol_ButtonHovered], "%s:", lang_strings[STR_NAME]);
            ImGui::SameLine();
            ImGui::SetCursorPosX(105);
            ImGui::TextWrapped("%s", item.name.c_str());
            ImGui::Separator();

            ImGui::TextColored(colors[ImGuiCol_ButtonHovered], "%s:", lang_strings[STR_SIZE]);
            ImGui::SameLine();
            ImGui::SetCursorPosX(105);
            ImGui::Text("%lld   (%s)", item.file_size, item.display_size);
            ImGui::Separator();

            ImGui::TextColored(colors[ImGuiCol_ButtonHovered], "%s:", lang_strings[STR_DATE]);
            ImGui::SameLine();
            ImGui::SetCursorPosX(105);
            ImGui::Text("%02d/%02d/%d %02d:%02d:%02d", item.modified.day, item.modified.month, item.modified.year,
                        item.modified.hours, item.modified.minutes, item.modified.seconds);
            ImGui::Separator();

            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 190);
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 5);
            if (ImGui::Button(lang_strings[STR_CLOSE], ImVec2(100, 0)))
            {
                SetModalMode(false);
                selected_action = ACTION_NONE;
                ImGui::CloseCurrentPopup();
            }

            if (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false))
            {
                SetModalMode(false);
                selected_action = ACTION_NONE;
                ImGui::CloseCurrentPopup();
            }

            ImGui::EndPopup();
        }
    }

    static int RunningActivityCount()
    {
        std::vector<Activity> list = Activities::Snapshot();
        int running = 0;
        for (size_t i = 0; i < list.size(); i++)
        {
            if (list[i].state == ACTIVITY_RUNNING)
                running++;
        }
        return running;
    }

    // Confirmation shown when the user quits while background work is running.
    void ShowQuitWarningDialog()
    {
        if (!quit_pending)
            return;

        SetModalMode(true);
        ImGui::OpenPopup("Quit##quit_warning");

        ImGui::SetNextWindowPos(ImVec2(340, 250));
        ImGui::SetNextWindowSizeConstraints(ImVec2(600, 90), ImVec2(600, 220), NULL, NULL);
        if (ImGui::BeginPopupModal("Quit##quit_warning", NULL, ImGuiWindowFlags_AlwaysAutoResize))
        {
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 585);
            ImGui::TextWrapped("%d background activity is still running.", RunningActivityCount());
            ImGui::TextWrapped("Quitting now will stop it and may leave a partial file.");
            ImGui::PopTextWrapPos();
            ImGui::Separator();

            if (ImGui::Button("Quit anyway##quit_yes", ImVec2(280, 0)))
            {
                quit_pending = false;
                Actions::Disconnect();
                done = true;
                selected_action = ACTION_NONE;
            }
            ImGui::SameLine();
            if (ImGui::Button("Cancel##quit_no", ImVec2(280, 0)))
            {
                quit_pending = false;
                selected_action = ACTION_NONE;
                SetModalMode(false);
                ImGui::CloseCurrentPopup();
            }
            if (ImGui::IsWindowAppearing())
                ImGui::SetItemDefaultFocus();

            if (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false))
            {
                quit_pending = false;
                selected_action = ACTION_NONE;
                SetModalMode(false);
                ImGui::CloseCurrentPopup();
            }

            ImGui::EndPopup();
        }
    }

    void ShowActivitiesDialog()
    {
        if (!show_activities)
            return;

        ImGuiStyle *style = &ImGui::GetStyle();
        ImVec4 *colors = style->Colors;

        SetModalMode(true);
        // The popup id carries the translated title, so language changes need
        // matching ids on both OpenPopup and BeginPopupModal.
        char activities_id[512];
        snprintf(activities_id, sizeof(activities_id), "%s##activities", lang_strings[STR_ACTIVITIES]);
        ImGui::OpenPopup(activities_id);

        ImGui::SetNextWindowPos(ImVec2(140, 90));
        const float kActivitiesMinHeight = 180.0f;
        ImGui::SetNextWindowSizeConstraints(ImVec2(1000, kActivitiesMinHeight), ImVec2(1000, 600), NULL, NULL);
        if (ImGui::BeginPopupModal(activities_id, NULL, ImGuiWindowFlags_AlwaysAutoResize))
        {
            const bool appearing = ImGui::IsWindowAppearing();
            std::vector<Activity> list = Activities::Snapshot();
            const uint64_t now = Util::GetTick();

            if (list.empty())
            {
                ImGui::TextDisabled("Nothing has run yet.");
            }
            else
            {
                ImGui::Columns(5, "activities##Columns", true);
                for (int i = (int) list.size() - 1; i >= 0; i--)
                {
                    const Activity &item = list[i];

                    ImGui::SetColumnWidth(-1, 78);
                    ImGui::Text("%s", Activities::OriginName(item.origin));

                    ImGui::NextColumn();
                    ImGui::SetColumnWidth(-1, 105);
                    ImGui::Text("%s", Activities::KindName(item.kind));

                    ImGui::NextColumn();
                    ImGui::SetColumnWidth(-1, 445);
                    ImGui::TextWrapped("%s", item.label.c_str());
                    if (!item.item.empty())
                    {
                        // The item the activity is working on right now.
                        ImGui::SetWindowFontScale(0.75f);
                        ImGui::TextDisabled("%s", item.item.c_str());
                        ImGui::SetWindowFontScale(1.0f);
                    }
                    if (!item.message.empty())
                    {
                        // Retry/resume notice for the current item.
                        ImGui::SetWindowFontScale(0.75f);
                        ImGui::TextColored(ImVec4(1.0f, 0.65f, 0.0f, 1.0f), "%s", item.message.c_str());
                        ImGui::SetWindowFontScale(1.0f);
                    }
                    if (item.state == ACTIVITY_RUNNING && item.total > 0)
                    {
                        float fraction = item.done * 1.0f / (float) item.total;
                        ImGui::ProgressBar(fraction, ImVec2(-1, 6), "");
                        // Transfer rate under the bar, 3 decimals in MB/s.
                        if (item.speed > 0)
                        {
                            ImGui::SetWindowFontScale(0.75f);
                            ImGui::TextDisabled("%.3f MB/s", item.speed / 1048576.0);
                            ImGui::SetWindowFontScale(1.0f);
                        }
                    }

                    ImGui::NextColumn();
                    ImGui::SetColumnWidth(-1, 165);
                    ImVec4 color = colors[ImGuiCol_Text];
                    if (item.state == ACTIVITY_RUNNING)
                        color = ImVec4(0.85f, 0.73f, 0.49f, 1.0f);
                    else if (item.state == ACTIVITY_FAILED)
                        color = ImVec4(0.95f, 0.30f, 0.30f, 1.0f);
                    else if (item.state == ACTIVITY_PARTIAL)
                        color = ImVec4(0.95f, 0.62f, 0.20f, 1.0f);
                    else if (item.state == ACTIVITY_DONE)
                        color = ImVec4(0.34f, 0.65f, 0.29f, 1.0f);
                    if (item.state == ACTIVITY_CANCELLED && item.items_total > 0)
                        ImGui::TextColored(color, "%s %u/%u", Activities::StateName(item.state), item.items_done, item.items_total);
                    else
                        ImGui::TextColored(color, "%s", Activities::StateName(item.state));
                    if (item.state == ACTIVITY_RUNNING && item.cancellable)
                    {
                        ImGui::PushID((int) item.id);
                        if (item.cancel)
                        {
                            // Requested; waiting for the worker to notice.
                            ImGui::TextDisabled("%s", lang_strings[STR_CANCELLING]);
                        }
                        else if (ImGui::SmallButton(lang_strings[STR_CANCEL]))
                        {
                            Activities::Cancel(item.id);
                        }
                        ImGui::PopID();
                    }

                    ImGui::NextColumn();
                    ImGui::SetColumnWidth(-1, 78);
                    ImGui::Text("%.0fs", ((item.finished > 0 ? item.finished : now) - item.started) / 1000000.0);
                    ImGui::NextColumn();
                    ImGui::Separator();
                }
                ImGui::Columns(1);
            }

            // Two 270 px buttons with a gap, centred in the 1000 px window.
            const float button_row = ImGui::GetCursorPosY() + 5.0f;
            const float pinned_row = kActivitiesMinHeight - ImGui::GetFrameHeight() - style->WindowPadding.y;
            ImGui::SetCursorPosY(button_row < pinned_row ? pinned_row : button_row);
            ImGui::SetCursorPosX((ImGui::GetWindowWidth() - 550.0f) * 0.5f);
            char clear_id[512];
            snprintf(clear_id, sizeof(clear_id), "%s##activities_clear", lang_strings[STR_CLEAR_COMPLETED]);
            if (ImGui::Button(clear_id, ImVec2(270, 0)))
            {
                Activities::ClearFinished();
            }
            ImGui::SameLine();
            if (appearing)
                ImGui::SetKeyboardFocusHere();
            char close_id[512];
            snprintf(close_id, sizeof(close_id), "%s##activities_close", lang_strings[STR_CLOSE]);
            if (ImGui::Button(close_id, ImVec2(270, 0)))
            {
                show_activities = false;
                SetModalMode(false);
                ImGui::CloseCurrentPopup();
            }
            if (appearing)
                ImGui::SetItemDefaultFocus();

            if (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false))
            {
                show_activities = false;
                SetModalMode(false);
                ImGui::CloseCurrentPopup();
            }

            ImGui::EndPopup();
        }
    }

    void ShowEditorDialog()
    {
        if (!paused)
            saved_selected_browser = selected_browser;

            if (editor_inprogress)
        {
            ImGuiIO &io = ImGui::GetIO();
            (void)io;
            ImGuiStyle *style = &ImGui::GetStyle();
            ImVec4 *colors = style->Colors;

            SetModalMode(true);
            ImGui::OpenPopup(lang_strings[STR_EDITOR]);

            ImGui::SetNextWindowPos(ImVec2(0, 0));
            ImGui::SetNextWindowSizeConstraints(ImVec2(1280, 720), ImVec2(1280, 720), NULL, NULL);
            if (ImGui::BeginPopupModal(lang_strings[STR_EDITOR], NULL, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoScrollbar))
            {
                ImVec2 cur_pos = ImGui::GetCursorPos();
                char id[128];
                sprintf(id, "%s##editor", lang_strings[STR_CLOSE]);
                if (ImGui::Button(id, ImVec2(635, 0)))
                {
                    editor_inprogress = false;
                    SetModalMode(false);
                    ImGui::CloseCurrentPopup();
                }
                ImGui::SameLine();
                sprintf(id, "%s##editor", lang_strings[STR_SAVE]);
                if (ImGui::Button(id, ImVec2(635, 0)))
                {
                    bool local_browser_selected = saved_selected_browser & LOCAL_BROWSER;
                    bool remote_browser_selected = saved_selected_browser & REMOTE_BROWSER;
                    if (local_browser_selected)
                    {
                        FS::SaveText(&edit_buffer, selected_local_file.path);
                        selected_action = ACTION_REFRESH_LOCAL_FILES;
                    }
                    else
                    {
                        FS::SaveText(&edit_buffer, TMP_EDITOR_FILE);
                        if (remoteclient != nullptr)
                        {
                            remoteclient->Put(TMP_EDITOR_FILE, selected_remote_file.path);
                            selected_action = ACTION_REFRESH_REMOTE_FILES;
                        }
                    }
                    editor_inprogress = false;
                    SetModalMode(false);
                    ImGui::CloseCurrentPopup();
                }

                ImGui::Separator();
                ImGui::BeginChild("Editor##ChildWindow", ImVec2(1270, 595));
                int j = 0;
                static int insert_item = -1;
                for (std::vector<std::string>::iterator it = edit_buffer.begin(); it != edit_buffer.end(); it++)
                {
                    ImGui::Text("%s", ICON_FA_CARET_RIGHT);
                    ImGui::SameLine();

                    sprintf(id, "%d##editor", j);
                    ImGui::PushID(id);
                    ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.0f, 1.0f));
                    if (ImGui::Selectable(it->c_str(), false, ImGuiSelectableFlags_DontClosePopups, ImVec2(1275, 0)))
                    {
                        edit_line_num = j;
                        snprintf(edit_line, 1023, "%s", it->c_str());
                        ResetImeCallbacks();
                        ime_single_field = edit_line;
                        ime_field_size = 1023;
                        ime_after_update = AfterEditorCallback;
                        ime_callback = SingleValueImeCallback;
                        Dialog::initImeDialog(lang_strings[STR_EDIT], edit_line, 1023, SwkbdType_All, 0, 0);
                        gui_mode = GUI_MODE_IME;
                    }
                    ImGui::PopStyleVar();
                    ImGui::PopID();
                    if ((gui_mode != GUI_MODE_IME && j == edit_line_num) || edit_line_to_select == j)
                    {
                        SetNavFocusHere();
                        edit_line_num = -1;
                        edit_line_to_select = -1;
                    }
                    if (ImGui::IsItemHovered())
                    {
                        if (ImGui::CalcTextSize(it->c_str()).x > 1275)
                        {
                            ImGui::BeginTooltip();
                            ImGui::Text("%s", it->c_str());
                            ImGui::EndTooltip();
                        }
                    }
                    if (ImGui::IsItemFocused())
                    {
                        if (ImGui::IsKeyPressed(ImGuiKey_GamepadR1, false))
                        {
                            insert_item = j;
                            editor_modified = true;
                        }
                        else if (ImGui::IsKeyPressed(ImGuiKey_GamepadL1, false))
                        {
                            edit_buffer.erase(it--);
                            editor_modified = true;
                            edit_line_to_select = j;
                        }
                        else if (ImGui::IsKeyPressed(ImGuiKey_A, false))
                        {
                            copy_text = std::string(it->c_str());
                        }
                        else if (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceUp, false))
                        {
                            editor_modified = true;
                            it->clear();
                            it->append(copy_text);
                            edit_line_to_select = j;
                        }
                    }
                    j++;
                }
                if (insert_item > -1)
                {
                    if (insert_item == edit_buffer.size() - 1)
                        edit_buffer.push_back(std::string());
                    else
                        edit_buffer.insert(edit_buffer.begin() + insert_item + 1, std::string());
                }
                insert_item = -1;
                ImGui::EndChild();

                ImGui::Text("%s%s", (editor_modified ? "**" : ""), edit_file);
                ImGui::Separator();
                ImGui::Text("L1 - %s        R1 - %s        Y - %s        X - %s", lang_strings[STR_DELETE_LINE], lang_strings[STR_INSERT_LINE],
                            lang_strings[STR_COPY_LINE], lang_strings[STR_PASTE_LINE]);

                ImGui::EndPopup();
            }
        }
    }

    void ShowSettingsDialog()
    {
        if (show_settings)
        {
            ImGuiIO &io = ImGui::GetIO();
            (void)io;
            ImGuiStyle *style = &ImGui::GetStyle();
            ImVec4 *colors = style->Colors;

            SetModalMode(true);
            ImGui::OpenPopup(lang_strings[STR_SETTINGS]);

            ImGuiViewport *viewport = ImGui::GetMainViewport();
            ImGui::SetNextWindowPos(
                ImVec2(viewport->Pos.x + viewport->Size.x - 20.0f, viewport->Pos.y + 75.0f),
                ImGuiCond_Always, ImVec2(1.0f, 0.0f));
            ImGui::SetNextWindowSizeConstraints(ImVec2(700, 80), ImVec2(700, 560), NULL, NULL);
            if (ImGui::BeginPopupModal(lang_strings[STR_SETTINGS], NULL, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoScrollbar))
            {
                char id[192];
                ImVec2 field_size;
                float width;
                float posX = ImGui::GetCursorPosX();

                ImGui::TextColored(colors[ImGuiCol_ButtonHovered], "%s", lang_strings[STR_GLOBAL]);
                ImGui::Separator();
                ImGui::SetCursorPosX(posX + 5);
                ImGui::Text("%s", lang_strings[STR_LANGUAGE]);
                ImGui::SameLine();
                ImGui::SetCursorPosX(posX + 460);
                ImGui::SetNextItemWidth(200);
                if (ImGui::BeginCombo("##Language", language, ImGuiComboFlags_PopupAlignLeft | ImGuiComboFlags_HeightLargest))
                {
                    for (int n = 0; n < langs.size(); n++)
                    {
                        const bool is_selected = strcmp(langs[n].c_str(), language) == 0;
                        ImGui::SetCursorPosX(ImGui::GetCursorPosX()+3);
                        if (ImGui::Selectable(langs[n].c_str(), is_selected, ImGuiSelectableFlags_None, ImVec2(180, 0)))
                        {
                            if (strcmp(language, langs[n].c_str()) != 0)
                            {
                                sprintf(language, "%s", langs[n].c_str());
                                // Applied at the start of the next frame, where it
                                // is safe to rebuild the language strings and fonts.
                                Lang::RequestReload();
                            }
                        }

                        // Set the initial focus when opening the combo (scrolling + keyboard navigation focus)
                        if (is_selected)
                            ImGui::SetItemDefaultFocus();
                    }
                    ImGui::EndCombo();
                }

                ImGui::SetCursorPosX(posX + 5);
                ImGui::Text("%s", lang_strings[STR_SHOW_ACTIVITIES_DIALOG]);
                ImGui::SameLine();
                ImGui::SetCursorPosX(posX + 460);
                ImGui::Checkbox("##show_activity_dialog", &show_activity_dialog);

                ImGui::TextColored(colors[ImGuiCol_ButtonHovered], "%s", lang_strings[STR_SERVER]);
                ImGui::Separator();
                ImGui::SetCursorPosX(posX + 5);
                ImGui::Text("%s", lang_strings[STR_RESUME_FILE_SIZE]);
                ImGui::SameLine();
                ImGui::SetCursorPosX(posX + 460);
                char size_value[32];
                sprintf(size_value, "%d MB##resumesize", remote_settings->resume_file_size / (1024 * 1024));
                if (ImGui::Button(size_value, ImVec2(200, 0)))
                {
                    ResetImeCallbacks();
                    sprintf(resume_size_text, "%d", remote_settings->resume_file_size / (1024 * 1024));
                    ime_single_field = resume_size_text;
                    ime_field_size = 9;
                    ime_callback = SingleValueImeCallback;
                    ime_after_update = AfterResumeSizeCallback;
                    Dialog::initImeDialog(lang_strings[STR_RESUME_FILE_SIZE], resume_size_text, ime_field_size, SwkbdType_NumPad, 0, 0);
                    gui_mode = GUI_MODE_IME;
                }

                ImGui::SetCursorPosX(posX + 5);
                ImGui::Text("%s", lang_strings[STR_RETRIES]);
                ImGui::SameLine();
                ImGui::SetCursorPosX(posX + 460);
                char retries_value[32];
                sprintf(retries_value, "%d##retries", remote_settings->transfer_retries);
                if (ImGui::Button(retries_value, ImVec2(200, 0)))
                {
                    ResetImeCallbacks();
                    sprintf(retries_text, "%d", remote_settings->transfer_retries);
                    ime_single_field = retries_text;
                    ime_field_size = 3;
                    ime_callback = SingleValueImeCallback;
                    ime_after_update = AfterRetriesCallback;
                    Dialog::initImeDialog(lang_strings[STR_RETRIES], retries_text, ime_field_size, SwkbdType_NumPad, 0, 0);
                    gui_mode = GUI_MODE_IME;
                }

                ImGui::SetCursorPosX(posX + 5);
                ImGui::Text("%s", lang_strings[STR_PARALLEL_DOWNLOADS]);
                ImGui::SameLine();
                ImGui::SetCursorPosX(posX + 460);
                char parallel_value[32];
                sprintf(parallel_value, "%d##parallel", remote_settings->parallel_download_threads);
                if (ImGui::Button(parallel_value, ImVec2(200, 0)))
                {
                    ResetImeCallbacks();
                    sprintf(parallel_threads_text, "%d", remote_settings->parallel_download_threads);
                    ime_single_field = parallel_threads_text;
                    ime_field_size = 3;
                    ime_callback = SingleValueImeCallback;
                    ime_after_update = AfterParallelThreadsCallback;
                    Dialog::initImeDialog(lang_strings[STR_PARALLEL_DOWNLOADS], parallel_threads_text, ime_field_size, SwkbdType_NumPad, 0, 0);
                    gui_mode = GUI_MODE_IME;
                }

                ImGui::Separator();

                ImGui::TextColored(colors[ImGuiCol_ButtonHovered], "%s", lang_strings[STR_ALLDEBRID]);
                ImGui::Separator();
                ImGui::SetCursorPosX(posX + 5);
                ImGui::Text("%s", lang_strings[STR_API_KEY]);
                ImGui::SameLine();
                ImGui::SetCursorPosX(posX + 460);
                // Masked like the connection window's password field; the
                // swkbd edits the decrypted global in place.
                if (strlen(alldebrid_api_key) > 0)
                    sprintf(id, "********##alldebrid_api_key");
                else
                    sprintf(id, "##alldebrid_api_key");
                if (ImGui::Button(id, ImVec2(200, 0)))
                {
                    ResetImeCallbacks();
                    ime_single_field = alldebrid_api_key;
                    ime_field_size = 63;
                    ime_callback = SingleValueImeCallback;
                    Dialog::initImeDialog(lang_strings[STR_API_KEY], alldebrid_api_key, 63, SwkbdType_All, 0, 0);
                    gui_mode = GUI_MODE_IME;
                }

                ImGui::TextColored(colors[ImGuiCol_ButtonHovered], "%s", lang_strings[STR_REALDEBRID]);
                ImGui::Separator();
                ImGui::SetCursorPosX(posX + 5);
                ImGui::Text("%s", lang_strings[STR_API_KEY]);
                ImGui::SameLine();
                ImGui::SetCursorPosX(posX + 460);
                if (strlen(realdebrid_api_key) > 0)
                    sprintf(id, "********##realdebrid_api_key");
                else
                    sprintf(id, "##realdebrid_api_key");
                if (ImGui::Button(id, ImVec2(200, 0)))
                {
                    ResetImeCallbacks();
                    ime_single_field = realdebrid_api_key;
                    ime_field_size = 63;
                    ime_callback = SingleValueImeCallback;
                    Dialog::initImeDialog(lang_strings[STR_API_KEY], realdebrid_api_key, 63, SwkbdType_All, 0, 0);
                    gui_mode = GUI_MODE_IME;
                }

                sprintf(id, "%s##settings", lang_strings[STR_CLOSE]);
                if (ImGui::Button(id, ImVec2(680, 0)))
                {
                    show_settings = false;
                    CONFIG::SaveGlobalConfig();
                    SetModalMode(false);
                    ImGui::CloseCurrentPopup();
                }
                if (ImGui::IsWindowAppearing())
                {
                    ImGui::SetItemDefaultFocus();
                }
                ImGui::SameLine();

                if (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false))
                {
                    show_settings = false;
                    CONFIG::SaveGlobalConfig();
                    SetModalMode(false);
                    ImGui::CloseCurrentPopup();
                }

                ImGui::EndPopup();
            }
        }
    }

    void ShowImageDialog()
    {
        if (view_image)
        {
            ImGuiIO &io = ImGui::GetIO();
            (void)io;
            ImGuiStyle *style = &ImGui::GetStyle();
            ImVec4 *colors = style->Colors;

            ImVec2 image_size;
            ImVec2 image_pos;
            ImVec2 view_size;
            image_size.x = texture.width;
            image_size.y = texture.height;
            if (texture.width > MAX_IMAGE_WIDTH || texture.height > MAX_IMAGE_HEIGHT)
            {
                if (texture.width > texture.height)
                {
                    image_size.x = MAX_IMAGE_WIDTH;
                    image_size.y = (texture.height * 1.0f / texture.width * 1.0f) * MAX_IMAGE_WIDTH;
                }
                else
                {
                    image_size.y = MAX_IMAGE_HEIGHT;
                    image_size.x = (texture.width * 1.0f / texture.height * 1.0f) * MAX_IMAGE_HEIGHT;
                }
            }
            view_size.x = image_size.x;
            view_size.y = image_size.y;
            image_pos.x = (1280 - view_size.x) / 2;
            image_pos.y = (720 - view_size.y) / 2;

            SetModalMode(true);
            ImGui::OpenPopup(lang_strings[STR_VIEW_IMAGE]);

            ImGui::SetNextWindowPos(image_pos);
            ImGui::SetNextWindowSizeConstraints(image_size, view_size, NULL, NULL);
            if (ImGui::BeginPopupModal(lang_strings[STR_VIEW_IMAGE], NULL, ImGuiWindowFlags_NoTitleBar|ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_AlwaysAutoResize))
            {
                ImGui::SetCursorPos(ImVec2(0,0));
                ImGui::Image(reinterpret_cast<ImTextureID>(texture.id), image_size);
                if (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false))
                {
                    view_image = false;
                    SetModalMode(false);
                    Textures::Free(texture);
                    ImGui::CloseCurrentPopup();
                }
                ImGui::EndPopup();
            }
        }
    }

    void MainWindow()
    {
        Windows::SetupWindow();
        ImGuiIO &io = ImGui::GetIO();
        (void)io;
        ImGui::SetMouseCursor(ImGuiMouseCursor_None);

        if (ImGui::Begin("ezRemote Client", nullptr, ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoScrollbar))
        {
            ConnectionPanel();
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 3);
            BrowserPanel();
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 3);
            StatusPanel();
            ShowSettingsDialog();

            // Surface a new activity instead of the old progress dialog.
            static uint64_t last_activity_id = 0;
            Activity newest;
            if (Activities::Latest(&newest) && newest.id != last_activity_id)
            {
                last_activity_id = newest.id;
                if (show_activity_dialog)
                    show_activities = true;
            }

            if (confirm_state == CONFIRM_WAIT)
            {
                if (show_activities)
                {
                    show_activities = false;
                    SetModalMode(false);
                }
            }
            else
            {
                ShowActivitiesDialog();
            }
            ShowQuitWarningDialog();
            ShowActionsDialog();
            ShowEditorDialog();
            ShowImageDialog();

            static bool browser_was_selected = false;
            bool browser_selected = selected_browser != 0;
            bool popup_open = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
            if (!paused && !popup_open && browser_was_selected && !browser_selected)
            {
                // Leaving a browser pane moves focus to whichever button
                // matters: the activity one after unseen work, else Connect.
                Activity latest;
                bool unseen = Activities::Latest(&latest) && latest.id != last_seen_activity_id;
                if (unseen)
                    focus_activities_button = true;
                else
                    set_focus_to_connect = true;
            }
            browser_was_selected = browser_selected;
        }
        ImGui::End();
    }

    void ExecuteActions()
    {
        switch (selected_action)
        {
        case ACTION_CHANGE_LOCAL_DIRECTORY:
            Actions::HandleChangeLocalDirectory(selected_local_file);
            break;
        case ACTION_CHANGE_REMOTE_DIRECTORY:
            Actions::HandleChangeRemoteDirectory(selected_remote_file);
            break;
        case ACTION_REFRESH_LOCAL_FILES:
            Actions::HandleRefreshLocalFiles();
            break;
        case ACTION_REFRESH_REMOTE_FILES:
            Actions::HandleRefreshRemoteFiles();
            break;
        case ACTION_APPLY_LOCAL_FILTER:
            Actions::RefreshLocalFiles(true);
            selected_action = ACTION_NONE;
            break;
        case ACTION_APPLY_REMOTE_FILTER:
            Actions::RefreshRemoteFiles(true);
            selected_action = ACTION_NONE;
            break;
        case ACTION_NEW_LOCAL_FOLDER:
        case ACTION_NEW_REMOTE_FOLDER:
        case ACTION_NEW_LOCAL_FILE:
        case ACTION_NEW_REMOTE_FILE:
            if (gui_mode != GUI_MODE_IME)
            {
                sprintf(editor_text, "");
                ime_single_field = editor_text;
                ResetImeCallbacks();
                ime_field_size = 128;
                ime_after_update = AfterFolderNameCallback;
                ime_cancelled = CancelActionCallBack;
                ime_callback = SingleValueImeCallback;
                Dialog::initImeDialog(lang_strings[STR_NEW_FOLDER], editor_text, 128, SwkbdType_All, 0, 0);
                gui_mode = GUI_MODE_IME;
            }
            break;
        case ACTION_DELETE_LOCAL:
            selected_action = ACTION_NONE;
            Actions::DeleteSelectedLocalFiles();
            break;
        case ACTION_DELETE_REMOTE:
            selected_action = ACTION_NONE;
            Actions::DeleteSelectedRemotesFiles();
            break;
        case ACTION_UPLOAD:
            sprintf(status_message, "%s", "");
            if (dont_prompt_overwrite || (!dont_prompt_overwrite && confirm_transfer_state == 1))
            {
                confirm_transfer_state = -1;
                selected_action = ACTION_NONE;
                Actions::UploadFiles();
            }
            break;
        case ACTION_DOWNLOAD:
            sprintf(status_message, "%s", "");
            if (dont_prompt_overwrite || (!dont_prompt_overwrite && confirm_transfer_state == 1))
            {
                confirm_transfer_state = -1;
                selected_action = ACTION_NONE;
                Actions::DownloadFiles();
            }
            break;
        case ACTION_EXTRACT_LOCAL_ZIP:
            if (dont_prompt_overwrite || (!dont_prompt_overwrite && confirm_transfer_state == 1))
            {
                sprintf(status_message, "%s", "");
                confirm_transfer_state = -1;
                selected_action = ACTION_NONE;
                Actions::ExtractLocalZips();
            }
            break;
        case ACTION_EXTRACT_REMOTE_ZIP:
            if (dont_prompt_overwrite || (!dont_prompt_overwrite && confirm_transfer_state == 1))
            {
                sprintf(status_message, "%s", "");
                confirm_transfer_state = -1;
                selected_action = ACTION_NONE;
                Actions::ExtractRemoteZips();
            }
            break;
        case ACTION_CREATE_LOCAL_ZIP:
            sprintf(status_message, "%s", "");
            selected_action = ACTION_NONE;
            Actions::MakeLocalZip();
            break;
        case ACTION_RENAME_LOCAL:
            if (gui_mode != GUI_MODE_IME)
            {
                sprintf(editor_text, "%s", selected_local_file.name.c_str());
                ime_single_field = editor_text;
                ResetImeCallbacks();
                ime_field_size = 128;
                ime_after_update = AfterFolderNameCallback;
                ime_cancelled = CancelActionCallBack;
                ime_callback = SingleValueImeCallback;
                Dialog::initImeDialog(lang_strings[STR_RENAME], editor_text, 128, SwkbdType_All, 0, 0);
                gui_mode = GUI_MODE_IME;
            }
            break;
        case ACTION_RENAME_REMOTE:
            if (gui_mode != GUI_MODE_IME)
            {
                sprintf(editor_text, "%s", selected_remote_file.name.c_str());
                ime_single_field = editor_text;
                ResetImeCallbacks();
                ime_field_size = 128;
                ime_after_update = AfterFolderNameCallback;
                ime_cancelled = CancelActionCallBack;
                ime_callback = SingleValueImeCallback;
                Dialog::initImeDialog(lang_strings[STR_RENAME], editor_text, 128, SwkbdType_All, 0, 0);
                gui_mode = GUI_MODE_IME;
            }
            break;
        case ACTION_SHOW_LOCAL_PROPERTIES:
            ShowPropertiesDialog(selected_local_file);
            break;
        case ACTION_SHOW_REMOTE_PROPERTIES:
            ShowPropertiesDialog(selected_remote_file);
            break;
        case ACTION_LOCAL_SELECT_ALL:
            Actions::SelectAllLocalFiles();
            selected_action = ACTION_NONE;
            break;
        case ACTION_REMOTE_SELECT_ALL:
            Actions::SelectAllRemoteFiles();
            selected_action = ACTION_NONE;
            break;
        case ACTION_LOCAL_CLEAR_ALL:
            multi_selected_local_files.clear();
            selected_action = ACTION_NONE;
            break;
        case ACTION_REMOTE_CLEAR_ALL:
            multi_selected_remote_files.clear();
            selected_action = ACTION_NONE;
            break;
        case ACTION_CONNECT:
            sprintf(status_message, "%s", "");
            Actions::Connect();
            if(remoteclient != nullptr && remoteclient->IsConnected())
            {
                set_focus_to_remote = true;
            }
            break;
        case ACTION_DISCONNECT:
            sprintf(status_message, "%s", "");
            Actions::Disconnect();
            break;
        case ACTION_DISCONNECT_AND_EXIT:
            if (Activities::AnyRunning())
            {
                // Keep the connection alive while the warning is up; the
                // running work may still be using it. "Quit anyway" in the
                // warning dialog disconnects and exits.
                quit_pending = true;
            }
            else
            {
                Actions::Disconnect();
                done = true;
            }
            break;
        case ACTION_LOCAL_CUT:
        case ACTION_LOCAL_COPY:
            paste_action = selected_action;
            local_paste_files.clear();
            if (multi_selected_local_files.size() > 0)
                std::copy(multi_selected_local_files.begin(), multi_selected_local_files.end(), std::back_inserter(local_paste_files));
            else
                local_paste_files.push_back(selected_local_file);
            multi_selected_local_files.clear();
            selected_action = ACTION_NONE;
            break;
        case ACTION_LOCAL_PASTE:
            sprintf(status_message, "%s", "");
            if (dont_prompt_overwrite || (!dont_prompt_overwrite && confirm_transfer_state == 1))
            {
                confirm_transfer_state = -1;
                selected_action = ACTION_NONE;
                if (paste_action == ACTION_LOCAL_CUT)
                    Actions::MoveLocalFiles();
                else if (paste_action == ACTION_LOCAL_COPY)
                    Actions::CopyLocalFiles();
            }
            break;
        case ACTION_VIEW_LOCAL_IMAGE:
            if (Textures::LoadImageFile(selected_local_file.path, texture))
            {
                view_image = true;
            }
            selected_action = ACTION_NONE;
            break;
        case ACTION_VIEW_REMOTE_IMAGE:
            {
                std::string image_file = TMP_IMAGE_PATH + FS::GetFileExt(selected_remote_file.name);
                remoteclient->Get(image_file, selected_remote_file.path);
                if (Textures::LoadImageFile(image_file, texture))
                {
                    view_image = true;
                }
            }
            selected_action = ACTION_NONE;
            break;
        case ACTION_LOCAL_EDIT:
            if (selected_local_file.file_size > max_edit_file_size)
                sprintf(status_message, "%s %d", lang_strings[STR_MAX_EDIT_FILE_SIZE_MSG], max_edit_file_size);
            else
            {
                snprintf(edit_file, 255, "%s", selected_local_file.path.c_str());
                FS::LoadText(&edit_buffer, selected_local_file.path);
                editor_inprogress = true;
            }
            editor_modified = false;
            selected_action = ACTION_NONE;
            break;
        case ACTION_REMOTE_EDIT:
            if (selected_remote_file.file_size > max_edit_file_size)
                sprintf(status_message, "%s %d", lang_strings[STR_MAX_EDIT_FILE_SIZE_MSG], max_edit_file_size);
            else if (remoteclient != nullptr && remoteclient->Get(TMP_EDITOR_FILE, selected_remote_file.path))
            {
                snprintf(edit_file, 255, "%s", selected_remote_file.path.c_str());
                FS::LoadText(&edit_buffer, TMP_EDITOR_FILE);
                editor_inprogress = true;
            }
            editor_modified = false;
            selected_action = ACTION_NONE;
            break;
        case ACTION_APPLY_REMOTE_NATIVE_FILTER:
            ime_single_field = remote_filter;
            ResetImeCallbacks();
            ime_field_size = 31;
            ime_callback = SingleValueImeCallback;
            ime_after_update = AfterRemoteNativeFilterCallback;
            ime_cancelled = AfterRemoteNativeFilterCancelCallback;
            Dialog::initImeDialog(lang_strings[STR_FILTER], remote_filter, 31, SwkbdType_All, 0, 0);
            gui_mode = GUI_MODE_IME;
            selected_action = ACTION_NONE;
            break;
        default:
            break;
        }
    }

    void ResetImeCallbacks()
    {
        ime_callback = nullptr;
        ime_after_update = nullptr;
        ime_before_update = nullptr;
        ime_cancelled = nullptr;
        ime_field_size = 1;
    }

    void HandleImeInput()
    {
        if (Dialog::isImeDialogRunning())
        {
            int ime_result = Dialog::updateImeDialog();
            if (ime_result == IME_DIALOG_RESULT_FINISHED || ime_result == IME_DIALOG_RESULT_CANCELED)
            {
                if (ime_result == IME_DIALOG_RESULT_FINISHED)
                {
                    if (ime_before_update != nullptr)
                    {
                        ime_before_update(ime_result);
                    }

                    if (ime_callback != nullptr)
                    {
                        ime_callback(ime_result);
                    }

                    if (ime_after_update != nullptr)
                    {
                        ime_after_update(ime_result);
                    }
                }
                else if (ime_cancelled != nullptr)
                {
                    ime_cancelled(ime_result);
                }

                ResetImeCallbacks();
                gui_mode = GUI_MODE_BROWSER;
            }
        }
    }

    void SingleValueImeCallback(int ime_result)
    {
        if (ime_result == IME_DIALOG_RESULT_FINISHED)
        {
            char *new_value = (char *)Dialog::getImeDialogInputText();
            snprintf(ime_single_field, ime_field_size, "%s", new_value);
        }
    }

    void MultiValueImeCallback(int ime_result)
    {
        if (ime_result == IME_DIALOG_RESULT_FINISHED)
        {
            char *new_value = (char *)Dialog::getImeDialogInputText();
            char *initial_value = (char *)Dialog::getImeDialogInitialText();
            if (strlen(initial_value) == 0)
            {
                ime_multi_field->push_back(std::string(new_value));
            }
            else
            {
                for (int i = 0; i < ime_multi_field->size(); i++)
                {
                    if (strcmp((*ime_multi_field)[i].c_str(), initial_value) == 0)
                    {
                        (*ime_multi_field)[i] = std::string(new_value);
                    }
                }
            }
        }
    }

    void NullAfterValueChangeCallback(int ime_result) {}

    void AfterLocalFileChangesCallback(int ime_result)
    {
        selected_action = ACTION_REFRESH_LOCAL_FILES;
    }

    void AfterRemoteFileChangesCallback(int ime_result)
    {
        selected_action = ACTION_REFRESH_REMOTE_FILES;
    }

    void AfterFolderNameCallback(int ime_result)
    {
        if (selected_action == ACTION_NEW_LOCAL_FOLDER)
        {
            Actions::CreateNewLocalFolder(editor_text);
        }
        else if (selected_action == ACTION_NEW_REMOTE_FOLDER)
        {
            Actions::CreateNewRemoteFolder(editor_text);
        }
        else if (selected_action == ACTION_RENAME_LOCAL)
        {
            Actions::RenameLocalFolder(selected_local_file.path.c_str(), editor_text);
        }
        else if (selected_action == ACTION_RENAME_REMOTE)
        {
            Actions::RenameRemoteFolder(selected_remote_file.path.c_str(), editor_text);
        }
        else if (selected_action == ACTION_NEW_LOCAL_FILE)
        {
            Actions::CreateLocalFile(editor_text);
        }
        else if (selected_action == ACTION_NEW_REMOTE_FILE)
        {
            Actions::CreateRemoteFile(editor_text);
        }
        selected_action = ACTION_NONE;
    }

    void CancelActionCallBack(int ime_result)
    {
        selected_action = ACTION_NONE;
    }

    void AfterResumeSizeCallback(int ime_result)
    {
        long mb = strtol(resume_size_text, nullptr, 10);
        if (mb < 0)
            mb = 0;
        if (mb > 2000)
            mb = 2000;
        remote_settings->resume_file_size = (int)(mb * 1024 * 1024);
    }

    void AfterRetriesCallback(int ime_result)
    {
        int retries = atoi(retries_text);
        if (retries < 0)
            retries = 0;
        if (retries > 20)
            retries = 20;
        remote_settings->transfer_retries = retries;
    }

    void AfterParallelThreadsCallback(int ime_result)
    {
        int threads = atoi(parallel_threads_text);
        if (threads < 1)
            threads = 1;
        if (threads > MAX_PARALLEL_DOWNLOAD_THREADS)
            threads = MAX_PARALLEL_DOWNLOAD_THREADS;
        remote_settings->parallel_download_threads = threads;
    }

    void AfterExtractFolderCallback(int ime_result)
    {
        selected_action = ACTION_EXTRACT_LOCAL_ZIP;
        confirm_transfer_state = 0;
        dont_prompt_overwrite_cb = dont_prompt_overwrite;
    }

    void AfterExtractRemoteFolderCallback(int ime_result)
    {
        selected_action = ACTION_EXTRACT_REMOTE_ZIP;
        confirm_transfer_state = 0;
        dont_prompt_overwrite_cb = dont_prompt_overwrite;
    }

    void AfterZipFileCallback(int ime_result)
    {
        selected_action = ACTION_CREATE_LOCAL_ZIP;
    }

    void AferServerChangeCallback(int ime_result)
    {
        if (ime_result == IME_DIALOG_RESULT_FINISHED)
        {
            CONFIG::SetClientType(remote_settings);
            if (strncasecmp(remote_settings->server, "https://archive.org/", 20) == 0)
            {
                sprintf(remote_settings->http_server_type, "%s", HTTP_SERVER_ARCHIVEORG);
            }
            else if (strncasecmp(remote_settings->server, "https://myrient.erista.me/", 26) == 0)
            {
                sprintf(remote_settings->http_server_type, "%s", HTTP_SERVER_MYRIENT);
            }
            else if (strncasecmp(remote_settings->server, "https://github.com/", 19) == 0)
            {
                snprintf(remote_settings->http_server_type, 24, "%s", HTTP_SERVER_GITHUB);
            }
        }
    }

    void AfterEditorCallback(int ime_result)
    {
        if (ime_result == IME_DIALOG_RESULT_FINISHED)
        {
            std::string str = std::string(edit_line);
            edit_buffer[edit_line_num] = str;
            editor_modified = true;
        }
    }


    void AfterRemoteNativeFilterCallback(int ime_result)
    {
        if (ime_result == IME_DIALOG_RESULT_FINISHED)
        {
            apply_native_filter_state = 1;
            selected_action = ACTION_REFRESH_REMOTE_FILES;
        }
    }

    void AfterRemoteNativeFilterCancelCallback(int ime_result)
    {
        apply_native_filter_state = 0;
        selected_action = ACTION_REFRESH_REMOTE_FILES;
    }
}
