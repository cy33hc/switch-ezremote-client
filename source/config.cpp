#include <string>
#include <cstring>
#include <map>

#include "config.h"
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
char local_directory[255];
char remote_directory[255];
char app_ver[6];
char last_site[32];
char display_site[32];
char language[128];
int resume_file_size;
int transfer_retries;
int parallel_download_threads;
int max_edit_file_size;
std::vector<std::string> sites;
std::map<std::string, RemoteSettings> site_settings;
std::set<std::string> text_file_extensions;
std::set<std::string> image_file_extensions;
RemoteSettings *remote_settings;
RemoteClient *remoteclient;
std::vector<std::string> http_servers;
std::vector<std::string> langs;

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

        sprintf(language, "%s", ReadString(CONFIG_GLOBAL, CONFIG_LANGUAGE, ""));
        WriteString(CONFIG_GLOBAL, CONFIG_LANGUAGE, language);

        sprintf(local_directory, "%s", ReadString(CONFIG_GLOBAL, CONFIG_LOCAL_DIRECTORY, "/"));
        WriteString(CONFIG_GLOBAL, CONFIG_LOCAL_DIRECTORY, local_directory);

        sprintf(remote_directory, "%s", ReadString(CONFIG_GLOBAL, CONFIG_REMOTE_DIRECTORY, "/"));
        WriteString(CONFIG_GLOBAL, CONFIG_REMOTE_DIRECTORY, remote_directory);

        max_edit_file_size = ReadInt(CONFIG_GLOBAL, CONFIG_MAX_EDIT_FILE_SIZE, MAX_EDIT_FILE_SIZE);
        WriteInt(CONFIG_GLOBAL, CONFIG_MAX_EDIT_FILE_SIZE, max_edit_file_size);

        resume_file_size = ReadInt(CONFIG_GLOBAL, CONFIG_RESUME_FILE_SIZE, DEFAULT_RESUME_FILE_SIZE);
        if (resume_file_size < 0)
            resume_file_size = DEFAULT_RESUME_FILE_SIZE;
        WriteInt(CONFIG_GLOBAL, CONFIG_RESUME_FILE_SIZE, resume_file_size);

        transfer_retries = ReadInt(CONFIG_GLOBAL, CONFIG_TRANSFER_RETRIES, DEFAULT_TRANSFER_RETRIES);
        if (transfer_retries < 0)
            transfer_retries = DEFAULT_TRANSFER_RETRIES;
        else if (transfer_retries > 20)
            transfer_retries = 20;
        WriteInt(CONFIG_GLOBAL, CONFIG_TRANSFER_RETRIES, transfer_retries);

        parallel_download_threads = ReadInt(CONFIG_GLOBAL, CONFIG_PARALLEL_DOWNLOAD_THREADS, DEFAULT_PARALLEL_DOWNLOAD_THREADS);
        if (parallel_download_threads < 1)
            parallel_download_threads = DEFAULT_PARALLEL_DOWNLOAD_THREADS;
        else if (parallel_download_threads > MAX_PARALLEL_DOWNLOAD_THREADS)
            parallel_download_threads = MAX_PARALLEL_DOWNLOAD_THREADS;
        WriteInt(CONFIG_GLOBAL, CONFIG_PARALLEL_DOWNLOAD_THREADS, parallel_download_threads);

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

            SetClientType(&setting);
            site_settings.insert(std::make_pair(sites[i], setting));
        }

        sprintf(last_site, "%s", ReadString(CONFIG_GLOBAL, CONFIG_LAST_SITE, sites[0].c_str()));
        WriteString(CONFIG_GLOBAL, CONFIG_LAST_SITE, last_site);

        remote_settings = &site_settings[std::string(last_site)];

        WriteIniFile(CONFIG_INI_FILE);
        CloseIniFile();
    }

    void SaveConfig()
    {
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
        WriteString(CONFIG_GLOBAL, CONFIG_LAST_SITE, last_site);
        WriteIniFile(CONFIG_INI_FILE);
        CloseIniFile();
    }

    void SaveGlobalConfig()
    {
        OpenIniFile(CONFIG_INI_FILE);

        WriteString(CONFIG_GLOBAL, CONFIG_LANGUAGE, language);
        WriteInt(CONFIG_GLOBAL, CONFIG_RESUME_FILE_SIZE, resume_file_size);
        WriteInt(CONFIG_GLOBAL, CONFIG_TRANSFER_RETRIES, transfer_retries);
        WriteInt(CONFIG_GLOBAL, CONFIG_PARALLEL_DOWNLOAD_THREADS, parallel_download_threads);

        WriteIniFile(CONFIG_INI_FILE);
        CloseIniFile();

        Lang::SyncRequest();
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
