#ifndef LAUNCHER_CONFIG_H
#define LAUNCHER_CONFIG_H

#include <string>
#include <vector>
#include <algorithm>
#include <map>
#include <set>
#include "clients/remote_client.h"

#define APP_ID "ezremote-client"
#define DATA_PATH "/switch/" APP_ID
#define CONFIG_INI_FILE DATA_PATH "/config.ini"
#define TMP_EDITOR_FILE DATA_PATH "/tmp_editor.txt"
#define TMP_IMAGE_PATH DATA_PATH "/tmp_image"
#define TMP_FOLDER_PATH DATA_PATH "/tmp"
#define CACERT_FILE "romfs:/certs/cacert.pem"
// The web UI build emits into web/dist, which CMake packs into the NRO's
// romfs; the HTTP server's "/" root context maps onto that folder.
#define WEB_ASSETS_DIR "romfs:/web"

#define CONFIG_GLOBAL "Global"

#define CONFIG_DEFAULT_STYLE_NAME "Default"
#define CONFIG_SWAP_XO "swap_xo"
#define CONFIG_SHOW_ACTIVITY_DIALOG "show_activity_dialog"
#define CONFIG_SHOW_HIDDEN_FILES "show_hidden_files"
#define CONFIG_MAX_EDIT_FILE_SIZE "max_edit_file_size"
#define CONFIG_TMP_FOLDER_PATH "temp_folder"

#define CONFIG_REMOTE_SERVER "remote_server"
#define CONFIG_REMOTE_SERVER_USER "remote_server_user"
#define CONFIG_REMOTE_SERVER_PASSWORD "remote_server_password"
#define CONFIG_REMOTE_HTTP_SERVER_TYPE "remote_server_http_server_type"
#define CONFIG_REMOTE_DEFAULT_DIRECTORY "remote_server_default_directory"

#define CONFIG_LAST_SITE "last_site"
// The web UI selects a site independently of the native UI's last_site.
#define CONFIG_WEB_LAST_SITE "web_last_site"

#define CONFIG_HTTP_SERVER "HttpServer"
#define CONFIG_HTTP_SERVER_COMPRESSED_FILE_PATH "compressed_files_path"
#define CONFIG_HTTP_SERVER_WEB_PASSWORD "web_password"

// Debrid API keys, stored encrypted under [Global] like the site passwords.
#define CONFIG_ALLDEBRID_API_KEY "alldebrid_api_key"
#define CONFIG_REALDEBRID_API_KEY "realdebrid_api_key"

#define CONFIG_FAVORITE_URLS "favorite_urls"
#define MAX_FAVORITE_URLS 30

#define CONFIG_LOCAL_DIRECTORY "local_directory"
#define CONFIG_REMOTE_DIRECTORY "remote_directory"

#define HTTP_SERVER_APACHE "Apache"
#define HTTP_SERVER_MS_IIS "Microsoft IIS"
#define HTTP_SERVER_NGINX "Nginx"
#define HTTP_SERVER_NPX_SERVE "Serve"
#define HTTP_SERVER_RCLONE "RClone"
#define HTTP_SERVER_ARCHIVEORG "Archive.org"
#define HTTP_SERVER_MYRIENT "Myrient"
#define HTTP_SERVER_GITHUB "Github"

#define CONFIG_LANGUAGE "language"
#define CONFIG_RESUME_FILE_SIZE "resume_file_size"
#define CONFIG_TRANSFER_RETRIES "transfer_retries"
#define CONFIG_PARALLEL_DOWNLOAD_THREADS "parallel_download_threads"
#define DEFAULT_RESUME_FILE_SIZE (100 * 1024 * 1024)
#define DEFAULT_TRANSFER_RETRIES 3
#define DEFAULT_PARALLEL_DOWNLOAD_THREADS 2
#define POOL_MAX_CHECKED_OUT 12
#define POOL_MAX_PER_SITE POOL_MAX_CHECKED_OUT
#define MAX_PARALLEL_DOWNLOAD_THREADS 6
#define MAX_EDIT_FILE_SIZE 32768

struct RemoteSettings
{
    char site_name[32];
    char server[256];
    char username[33];
    char password[512];
    char http_server_type[24];
    // Web UI: the folder a site opens in when no path is given.
    char default_directory[256];
    ClientType type;
    int parallel_download_threads;
    int resume_file_size;
    int transfer_retries;
};

extern bool swap_xo;
extern bool show_activity_dialog;
extern bool show_hidden_files;
extern std::vector<std::string> sites;
extern std::vector<std::string> http_servers;
extern std::vector<std::string> langs;
extern std::map<std::string, RemoteSettings> site_settings;
extern std::set<std::string> text_file_extensions;
extern std::set<std::string> image_file_extensions;
extern char local_directory[255];
extern char remote_directory[255];
extern char temp_folder[256];
// Debrid API keys: decrypted in memory, encrypted in config.ini.
extern char alldebrid_api_key[64];
extern char realdebrid_api_key[64];
extern char app_ver[6];
extern char last_site[32];
extern char web_last_site[32];
extern char display_site[32];
extern char language[128];
extern char favorite_urls[MAX_FAVORITE_URLS][512];
extern RemoteSettings *remote_settings;
extern RemoteClient *remoteclient;
extern int max_edit_file_size;

namespace CONFIG
{
    void LoadConfig();
    void SaveConfig();
    void SetClientType(RemoteSettings *settings);
    void SaveGlobalConfig();
    // Persists one site profile (the web servers dialog edits any site).
    void SaveSiteConfig(const std::string &site);
    // Persists just the web UI's selected site name.
    void SaveWebSite(const std::string &site);
    void SaveFavoriteUrl(int index, char *url);
    // Web UI password stored encrypted in [HttpServer]; the HTTP server owns
    // the runtime copy and the session cookies.
    std::string GetWebPassword();
    void SetWebPassword(const std::string &plain);
}
#endif
