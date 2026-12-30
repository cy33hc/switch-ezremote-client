#include <string>
#include <cstring>
#include <map>

extern "C"
{
#include <pthread.h>
}

#include "config.h"
#include "server/http_server.h"
#include "fs.h"
#include "lang.h"
#include "base64.h"

extern "C"
{
#include "crypt.h"
#include "inifile.h"
}

unsigned char cipher_key[32] = {'s', '5', 'v', '8', 'y', '/', 'B', '?', 'E', '(', 'H', '+', 'M', 'b', 'Q', 'e', 'T', 'h', 'W', 'm', 'Z', 'q', '4', 't', '7', 'w', '9', 'z', '$', 'C', '&', 'F'};
unsigned char cipher_iv[16] = {'Y', 'p', '3', 's', '6', 'v', '9', 'y', '$', 'B', '&', 'E', ')', 'H', '@', 'M'};

bool swap_xo;
bool show_activity_dialog = true;
bool show_hidden_files;
char local_directory[255];
char remote_directory[255];
char temp_folder[256];
char alldebrid_api_key[64];
char realdebrid_api_key[64];
char app_ver[6];
char last_site[32];
char web_last_site[32];
char display_site[32];
char language[128];
char favorite_urls[MAX_FAVORITE_URLS][512];
int max_edit_file_size;
std::vector<std::string> sites;
std::map<std::string, RemoteSettings> site_settings;
std::set<std::string> text_file_extensions;
std::set<std::string> image_file_extensions;
RemoteSettings *remote_settings;
RemoteClient *remoteclient;
std::vector<std::string> http_servers;
std::vector<std::string> langs;

// Serializes ini writes: HTTP threads and the native UI both save configs and the ini layer isn't re-entrant.
static pthread_mutex_t g_config_mutex = PTHREAD_MUTEX_INITIALIZER;

namespace CONFIG
{
    static int Encrypt(const std::string &text, std::string &encrypt_text)
    {
        std::vector<unsigned char> tmp_encrypt_text(text.length() + 16);
        int encrypt_text_len = 0;
        int ret = openssl_encrypt((unsigned char *)text.c_str(), text.length(), cipher_key, cipher_iv, tmp_encrypt_text.data(), &encrypt_text_len);
        if (ret == 0)
            return 0;
        return Base64::Encode(std::string((const char *)tmp_encrypt_text.data(), encrypt_text_len), encrypt_text);
    }

    static int Decrypt(const std::string &text, std::string &decrypt_text)
    {
        std::string tmp_decode_text;
        if (Base64::Decode(text, tmp_decode_text) == 0)
            return 0;

        std::vector<unsigned char> tmp_decrypt_text(tmp_decode_text.length() + 1);
        int decrypt_text_len = 0;
        int ret = openssl_decrypt((unsigned char *)tmp_decode_text.data(), tmp_decode_text.length(), cipher_key, cipher_iv, tmp_decrypt_text.data(), &decrypt_text_len);
        if (ret == 0)
            return 0;

        decrypt_text.assign((const char *)tmp_decrypt_text.data(), decrypt_text_len);
        return 1;
    }

    void LoadConfig()
    {
        if (!FS::FolderExists(DATA_PATH))
        {
            FS::MkDirs(DATA_PATH);
        }

        http_servers = {HTTP_SERVER_APACHE, HTTP_SERVER_MS_IIS, HTTP_SERVER_NGINX, HTTP_SERVER_NPX_SERVE, HTTP_SERVER_RCLONE, HTTP_SERVER_ARCHIVEORG, HTTP_SERVER_MYRIENT, HTTP_SERVER_GITHUB};
        sites = {"Site 1", "Site 2", "Site 3", "Site 4", "Site 5", "Site 6", "Site 7", "Site 8", "Site 9", "Site 10",
                 "Site 11", "Site 12", "Site 13", "Site 14", "Site 15", "Site 16", "Site 17", "Site 18", "Site 19", "Site 20"};
        text_file_extensions = { ".txt", ".ini", ".log", ".json", ".xml", ".html", ".xhtml", ".conf", ".config" };
        image_file_extensions = { ".gif", ".bmp", ".jpg", ".jpeg", ".png", ".webp" };
        langs = { "Default", "Arabic", "Catalan", "Croatian", "Dutch", "English", "Euskera", "French", "Galego", "German", "Greek", 
                  "Hungarian", "Indonesian", "Italiano", "Japanese", "Korean", "Norwegian", "Polish", "Portuguese_BR", "Russian", "Romanian", "Ryukyuan", "Spanish", "Turkish",
                  "Simplified Chinese", "Traditional Chinese", "Thai", "Ukrainian","Vietnamese"};

        OpenIniFile(CONFIG_INI_FILE);

        // Load global config
        swap_xo = ReadBool(CONFIG_GLOBAL, CONFIG_SWAP_XO, false);
        WriteBool(CONFIG_GLOBAL, CONFIG_SWAP_XO, swap_xo);

        show_activity_dialog = ReadBool(CONFIG_GLOBAL, CONFIG_SHOW_ACTIVITY_DIALOG, true);
        WriteBool(CONFIG_GLOBAL, CONFIG_SHOW_ACTIVITY_DIALOG, show_activity_dialog);

        show_hidden_files = ReadBool(CONFIG_GLOBAL, CONFIG_SHOW_HIDDEN_FILES, false);
        WriteBool(CONFIG_GLOBAL, CONFIG_SHOW_HIDDEN_FILES, show_hidden_files);

        // Debrid API keys: stored encrypted like the site passwords; a stored
        // value that fails to decrypt is treated as legacy plaintext and
        // re-encrypted on the way back out.
        std::string stored_alldebrid_key = ReadString(CONFIG_GLOBAL, CONFIG_ALLDEBRID_API_KEY, "");
        if (!stored_alldebrid_key.empty())
        {
            std::string decrypted_key;
            if (Decrypt(stored_alldebrid_key, decrypted_key) == 0)
                decrypted_key = stored_alldebrid_key;
            snprintf(alldebrid_api_key, sizeof(alldebrid_api_key), "%s", decrypted_key.c_str());
            std::string encrypted_key;
            if (Encrypt(alldebrid_api_key, encrypted_key) == 0)
                encrypted_key = alldebrid_api_key;
            WriteString(CONFIG_GLOBAL, CONFIG_ALLDEBRID_API_KEY, encrypted_key.c_str());
        }

        std::string stored_realdebrid_key = ReadString(CONFIG_GLOBAL, CONFIG_REALDEBRID_API_KEY, "");
        if (!stored_realdebrid_key.empty())
        {
            std::string decrypted_key;
            if (Decrypt(stored_realdebrid_key, decrypted_key) == 0)
                decrypted_key = stored_realdebrid_key;
            snprintf(realdebrid_api_key, sizeof(realdebrid_api_key), "%s", decrypted_key.c_str());
            std::string encrypted_key;
            if (Encrypt(realdebrid_api_key, encrypted_key) == 0)
                encrypted_key = realdebrid_api_key;
            WriteString(CONFIG_GLOBAL, CONFIG_REALDEBRID_API_KEY, encrypted_key.c_str());
        }

        sprintf(language, "%s", ReadString(CONFIG_GLOBAL, CONFIG_LANGUAGE, ""));
        WriteString(CONFIG_GLOBAL, CONFIG_LANGUAGE, language);

        sprintf(local_directory, "%s", ReadString(CONFIG_GLOBAL, CONFIG_LOCAL_DIRECTORY, "/"));
        WriteString(CONFIG_GLOBAL, CONFIG_LOCAL_DIRECTORY, local_directory);

        sprintf(remote_directory, "%s", ReadString(CONFIG_GLOBAL, CONFIG_REMOTE_DIRECTORY, "/"));
        WriteString(CONFIG_GLOBAL, CONFIG_REMOTE_DIRECTORY, remote_directory);

        sprintf(temp_folder, ReadString(CONFIG_GLOBAL, CONFIG_TMP_FOLDER_PATH, TMP_FOLDER_PATH));
        WriteString(CONFIG_GLOBAL, CONFIG_TMP_FOLDER_PATH, temp_folder);

        if (!FS::FolderExists(temp_folder))
        {
            FS::MkDirs(temp_folder);
        }

        max_edit_file_size = ReadInt(CONFIG_GLOBAL, CONFIG_MAX_EDIT_FILE_SIZE, MAX_EDIT_FILE_SIZE);
        WriteInt(CONFIG_GLOBAL, CONFIG_MAX_EDIT_FILE_SIZE, max_edit_file_size);

        // The compressed-files folder for web downloads; defaults to the temp
        // folder, which always exists. The global itself lives in the HTTP server.
        snprintf(compressed_file_path, sizeof(compressed_file_path), "%s",
                 ReadString(CONFIG_HTTP_SERVER, CONFIG_HTTP_SERVER_COMPRESSED_FILE_PATH, TMP_FOLDER_PATH));
        WriteString(CONFIG_HTTP_SERVER, CONFIG_HTTP_SERVER_COMPRESSED_FILE_PATH, compressed_file_path);

        for (int i = 0; i < sites.size(); i++)
        {
            RemoteSettings setting;
            sprintf(setting.site_name, "%s", sites[i].c_str());

            sprintf(setting.server, "%s", ReadString(sites[i].c_str(), CONFIG_REMOTE_SERVER, ""));
            WriteString(sites[i].c_str(), CONFIG_REMOTE_SERVER, setting.server);

            sprintf(setting.username, "%s", ReadString(sites[i].c_str(), CONFIG_REMOTE_SERVER_USER, ""));
            WriteString(sites[i].c_str(), CONFIG_REMOTE_SERVER_USER, setting.username);

            std::string stored_password = ReadString(sites[i].c_str(), CONFIG_REMOTE_SERVER_PASSWORD, "");
            std::string decrypted_password;
            std::string encrypted_password;
            if (!stored_password.empty())
            {
                if (Decrypt(stored_password, decrypted_password) == 0)
                    decrypted_password = stored_password;
                snprintf(setting.password, sizeof(setting.password), "%s", decrypted_password.c_str());
                if (Encrypt(setting.password, encrypted_password) == 0)
                    encrypted_password = setting.password;
            }
            else
            {
                setting.password[0] = '\0';
            }
            WriteString(sites[i].c_str(), CONFIG_REMOTE_SERVER_PASSWORD, encrypted_password.c_str());

            sprintf(setting.http_server_type, "%s", ReadString(sites[i].c_str(), CONFIG_REMOTE_HTTP_SERVER_TYPE, HTTP_SERVER_APACHE));
            WriteString(sites[i].c_str(), CONFIG_REMOTE_HTTP_SERVER_TYPE, setting.http_server_type);

            sprintf(setting.default_directory, "%s", ReadString(sites[i].c_str(), CONFIG_REMOTE_DEFAULT_DIRECTORY, "/"));
            WriteString(sites[i].c_str(), CONFIG_REMOTE_DEFAULT_DIRECTORY, setting.default_directory);

            setting.resume_file_size = ReadInt(sites[i].c_str(), CONFIG_RESUME_FILE_SIZE, DEFAULT_RESUME_FILE_SIZE);
            if (setting.resume_file_size < 0)
                setting.resume_file_size = DEFAULT_RESUME_FILE_SIZE;
            WriteInt(sites[i].c_str(), CONFIG_RESUME_FILE_SIZE, setting.resume_file_size);

            setting.transfer_retries = ReadInt(sites[i].c_str(), CONFIG_TRANSFER_RETRIES, DEFAULT_TRANSFER_RETRIES);
            if (setting.transfer_retries < 0)
                setting.transfer_retries = DEFAULT_TRANSFER_RETRIES;
            else if (setting.transfer_retries > 20)
                setting.transfer_retries = 20;
            WriteInt(sites[i].c_str(), CONFIG_TRANSFER_RETRIES, setting.transfer_retries);

            setting.parallel_download_threads = ReadInt(sites[i].c_str(), CONFIG_PARALLEL_DOWNLOAD_THREADS, DEFAULT_PARALLEL_DOWNLOAD_THREADS);
            if (setting.parallel_download_threads < 1)
                setting.parallel_download_threads = DEFAULT_PARALLEL_DOWNLOAD_THREADS;
            else if (setting.parallel_download_threads > MAX_PARALLEL_DOWNLOAD_THREADS)
                setting.parallel_download_threads = MAX_PARALLEL_DOWNLOAD_THREADS;
            WriteInt(sites[i].c_str(), CONFIG_PARALLEL_DOWNLOAD_THREADS, setting.parallel_download_threads);

            SetClientType(&setting);
            site_settings.insert(std::make_pair(sites[i], setting));
        }

        sprintf(last_site, "%s", ReadString(CONFIG_GLOBAL, CONFIG_LAST_SITE, sites[0].c_str()));
        WriteString(CONFIG_GLOBAL, CONFIG_LAST_SITE, last_site);

        // The web UI selects a site independently of the native UI's last_site.
        sprintf(web_last_site, "%s", ReadString(CONFIG_GLOBAL, CONFIG_WEB_LAST_SITE, last_site));
        if (site_settings.find(std::string(web_last_site)) == site_settings.end())
            sprintf(web_last_site, "%s", last_site);
        WriteString(CONFIG_GLOBAL, CONFIG_WEB_LAST_SITE, web_last_site);

        for (int i = 0; i < MAX_FAVORITE_URLS; i++)
        {
            char index[12];
            snprintf(index, sizeof(index), "%d", i);
            snprintf(favorite_urls[i], sizeof(favorite_urls[i]), "%s", ReadString(CONFIG_FAVORITE_URLS, index, ""));
            WriteString(CONFIG_FAVORITE_URLS, index, favorite_urls[i]);
        }

        remote_settings = &site_settings[std::string(last_site)];

        WriteIniFile(CONFIG_INI_FILE);
        CloseIniFile();
    }

    void SaveConfig()
    {
        pthread_mutex_lock(&g_config_mutex);
        OpenIniFile(CONFIG_INI_FILE);

        std::string encrypted_password;
        if (strlen(remote_settings->password) > 0)
        {
            if (Encrypt(remote_settings->password, encrypted_password) == 0)
                encrypted_password = remote_settings->password;
        }
        else
        {
            encrypted_password = remote_settings->password;
        }

        WriteString(last_site, CONFIG_REMOTE_SERVER, remote_settings->server);
        WriteString(last_site, CONFIG_REMOTE_SERVER_USER, remote_settings->username);
        WriteString(last_site, CONFIG_REMOTE_SERVER_PASSWORD, encrypted_password.c_str());
        WriteString(last_site, CONFIG_REMOTE_HTTP_SERVER_TYPE, remote_settings->http_server_type);
        WriteInt(last_site, CONFIG_RESUME_FILE_SIZE, remote_settings->resume_file_size);
        WriteInt(last_site, CONFIG_TRANSFER_RETRIES, remote_settings->transfer_retries);
        WriteInt(last_site, CONFIG_PARALLEL_DOWNLOAD_THREADS, remote_settings->parallel_download_threads);
        WriteString(CONFIG_GLOBAL, CONFIG_LAST_SITE, last_site);
        WriteIniFile(CONFIG_INI_FILE);
        CloseIniFile();
        pthread_mutex_unlock(&g_config_mutex);
    }

    void SaveGlobalConfig()
    {
        pthread_mutex_lock(&g_config_mutex);
        OpenIniFile(CONFIG_INI_FILE);

        WriteString(CONFIG_GLOBAL, CONFIG_LANGUAGE, language);
        WriteBool(CONFIG_GLOBAL, CONFIG_SHOW_ACTIVITY_DIALOG, show_activity_dialog);
        WriteBool(CONFIG_GLOBAL, CONFIG_SHOW_HIDDEN_FILES, show_hidden_files);
        WriteString(CONFIG_GLOBAL, CONFIG_TMP_FOLDER_PATH, temp_folder);
        WriteString(CONFIG_HTTP_SERVER, CONFIG_HTTP_SERVER_COMPRESSED_FILE_PATH, compressed_file_path);
        WriteString(CONFIG_GLOBAL, CONFIG_WEB_LAST_SITE, web_last_site);
        // Resume size, retries and parallel download threads are per server,
        // so persist them for the current site as well (the settings popup
        // edits them).
        WriteInt(last_site, CONFIG_RESUME_FILE_SIZE, remote_settings->resume_file_size);
        WriteInt(last_site, CONFIG_TRANSFER_RETRIES, remote_settings->transfer_retries);
        WriteInt(last_site, CONFIG_PARALLEL_DOWNLOAD_THREADS, remote_settings->parallel_download_threads);

        // Debrid API keys persist encrypted; an empty key clears the value.
        std::string encrypted_api_key;
        if (strlen(alldebrid_api_key) > 0)
        {
            if (Encrypt(alldebrid_api_key, encrypted_api_key) == 0)
                encrypted_api_key = alldebrid_api_key;
        }
        WriteString(CONFIG_GLOBAL, CONFIG_ALLDEBRID_API_KEY, encrypted_api_key.c_str());

        encrypted_api_key.clear();
        if (strlen(realdebrid_api_key) > 0)
        {
            if (Encrypt(realdebrid_api_key, encrypted_api_key) == 0)
                encrypted_api_key = realdebrid_api_key;
        }
        WriteString(CONFIG_GLOBAL, CONFIG_REALDEBRID_API_KEY, encrypted_api_key.c_str());

        WriteIniFile(CONFIG_INI_FILE);
        CloseIniFile();
        pthread_mutex_unlock(&g_config_mutex);

        Lang::SyncRequest();
    }

    void SaveSiteConfig(const std::string &site)
    {
        pthread_mutex_lock(&g_config_mutex);

        std::map<std::string, RemoteSettings>::iterator it = site_settings.find(site);
        if (it == site_settings.end())
        {
            pthread_mutex_unlock(&g_config_mutex);
            return;
        }

        RemoteSettings *setting = &it->second;
        OpenIniFile(CONFIG_INI_FILE);

        std::string encrypted_text;
        if (strlen(setting->password) > 0)
            Encrypt(setting->password, encrypted_text);
        else
            encrypted_text = setting->password;

        WriteString(site.c_str(), CONFIG_REMOTE_SERVER, setting->server);
        WriteString(site.c_str(), CONFIG_REMOTE_SERVER_USER, setting->username);
        WriteString(site.c_str(), CONFIG_REMOTE_SERVER_PASSWORD, encrypted_text.c_str());
        WriteString(site.c_str(), CONFIG_REMOTE_HTTP_SERVER_TYPE, setting->http_server_type);
        WriteString(site.c_str(), CONFIG_REMOTE_DEFAULT_DIRECTORY, setting->default_directory);
        WriteInt(site.c_str(), CONFIG_RESUME_FILE_SIZE, setting->resume_file_size);
        WriteInt(site.c_str(), CONFIG_TRANSFER_RETRIES, setting->transfer_retries);
        WriteInt(site.c_str(), CONFIG_PARALLEL_DOWNLOAD_THREADS, setting->parallel_download_threads);

        WriteIniFile(CONFIG_INI_FILE);
        CloseIniFile();
        pthread_mutex_unlock(&g_config_mutex);
    }

    // Persists just the selected site name (the web servers dialog can move
    // the selection without touching the profile itself).
    void SaveWebSite(const std::string &site)
    {
        pthread_mutex_lock(&g_config_mutex);
        OpenIniFile(CONFIG_INI_FILE);
        WriteString(CONFIG_GLOBAL, CONFIG_WEB_LAST_SITE, site.c_str());
        WriteIniFile(CONFIG_INI_FILE);
        CloseIniFile();
        pthread_mutex_unlock(&g_config_mutex);
    }

    void SaveFavoriteUrl(int index, char *url)
    {
        if (index < 0 || index >= MAX_FAVORITE_URLS)
            return;

        pthread_mutex_lock(&g_config_mutex);
        OpenIniFile(CONFIG_INI_FILE);
        char idx[12];
        snprintf(idx, sizeof(idx), "%d", index);
        WriteString(CONFIG_FAVORITE_URLS, idx, url);
        WriteIniFile(CONFIG_INI_FILE);
        CloseIniFile();
        pthread_mutex_unlock(&g_config_mutex);
    }

    // Web UI password persistence: stored encrypted like site passwords; GetWebPassword decrypts, SetWebPassword encrypts.
    std::string GetWebPassword()
    {
        pthread_mutex_lock(&g_config_mutex);
        OpenIniFile(CONFIG_INI_FILE);
        std::string stored = ReadString(CONFIG_HTTP_SERVER, CONFIG_HTTP_SERVER_WEB_PASSWORD, "");
        CloseIniFile();
        pthread_mutex_unlock(&g_config_mutex);

        if (stored.empty())
            return "";

        std::string plain;
        if (Decrypt(stored, plain) == 0)
            return "";
        return plain;
    }

    void SetWebPassword(const std::string &plain)
    {
        std::string encrypted;
        if (!plain.empty())
        {
            Encrypt(plain, encrypted);
            if (encrypted.empty())
                return; // encryption failed: keep whatever is stored
        }

        pthread_mutex_lock(&g_config_mutex);
        OpenIniFile(CONFIG_INI_FILE);
        WriteString(CONFIG_HTTP_SERVER, CONFIG_HTTP_SERVER_WEB_PASSWORD, encrypted.c_str());
        WriteIniFile(CONFIG_INI_FILE);
        CloseIniFile();
        pthread_mutex_unlock(&g_config_mutex);
    }

    void SetClientType(RemoteSettings *setting)
    {
        if (strncmp(setting->server, "smb://", 6) == 0)
        {
            setting->type = CLIENT_TYPE_SMB;
        }
        else if (strncmp(setting->server, "ftp://", 6) == 0)
        {
            setting->type = CLIENT_TYPE_FTP;
        }
        else if (strncmp(setting->server, "webdav://", 9) == 0 || strncmp(setting->server, "webdavs://", 10) == 0)
        {
            setting->type = CLIENT_TYPE_WEBDAV;
        }
        else if (strncmp(setting->server, "http://", 7) == 0 || strncmp(setting->server, "https://", 8) == 0)
        {
            setting->type = CLIENT_TYPE_HTTP_SERVER;
        }
        else if (strncmp(setting->server, "nfs://", 6) == 0)
        {
            setting->type = CLIENT_TYPE_NFS;
        }
        else
        {
            setting->type = CLINET_TYPE_UNKNOWN;
        }
    }
}
