#include <fstream>
#include <regex>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <curl/curl.h>
#include "common.h"
#include "config.h"
#include "clients/remote_client.h"
#include "clients/webdav.h"
#include "activity.h"
#include "pugixml/pugiext.hpp"
#include "fs.h"
#include "lang.h"
#include "util.h"
#include "windows.h"

static const char *months[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};

std::string WebDAVClient::GetHttpUrl(std::string url)
{
    std::string http_url = std::regex_replace(url, std::regex("webdav://"), "http://");
    http_url = std::regex_replace(http_url, std::regex("webdavs://"), "https://");
    return http_url;
}

int WebDAVClient::Connect(const std::string &host, const std::string &user, const std::string &pass)
{
    username_ = user;
    password_ = pass;
    std::string url = GetHttpUrl(host);
    return BaseClient::Connect(url, user, pass);
}

bool WebDAVClient::SupportsRange(const std::string &path)
{
    CHTTPClient::HeadersMap headers;
    CHTTPClient::HttpResponse res;
    std::string encoded_url = this->host_url + CHTTPClient::EncodeUrl(GetFullPath(path));

    if (client->Head(encoded_url, headers, res) && HTTP_SUCCESS(res.iCode))
    {
        auto accept_ranges = res.mapHeadersLowercase.find("accept-ranges");
        return accept_ranges != res.mapHeadersLowercase.end() &&
               accept_ranges->second.find("bytes") != std::string::npos;
    }

    return false;
}

bool WebDAVClient::SupportsResumeUpload(const std::string &path)
{
    CHTTPClient::HeadersMap headers;
    CHTTPClient::HttpResponse res;
    // OPTIONS on a not-yet-created file can return 404. Ask the base
    // collection instead so the check reflects server capabilities.
    std::string options_path = this->base_path.empty() ? "/" : this->base_path;
    std::string encoded_url = this->host_url + CHTTPClient::EncodeUrl(options_path);

    if (!client->CustomRequest("OPTIONS", encoded_url, headers, res) || !HTTP_SUCCESS(res.iCode))
        return false;

    auto allow = res.mapHeadersLowercase.find("allow");
    if (allow != res.mapHeadersLowercase.end() &&
        (allow->second.find("PATCH") != std::string::npos || allow->second.find("patch") != std::string::npos))
        return true;

    auto accept_patch = res.mapHeadersLowercase.find("accept-patch");
    if (accept_patch != res.mapHeadersLowercase.end() &&
        (accept_patch->second.find("octet-stream") != std::string::npos ||
         accept_patch->second.find("patch") != std::string::npos))
        return true;

    return false;
}

bool WebDAVClient::PropFind(const std::string &path, int depth, CHTTPClient::HttpResponse &res)
{
    CHTTPClient::HeadersMap headers;
    headers["Accept"] = "*/*";
    headers["Depth"] = std::to_string(depth);
    std::string encoded_path = this->host_url + CHTTPClient::EncodeUrl(GetFullPath(path));

    return client->CustomRequest("PROPFIND", encoded_path, headers, res);
}

int WebDAVClient::Size(const std::string &path, uint64_t *size)
{
    CHTTPClient::HttpResponse res;

    if (PropFind(path, 1, res))
    {
        pugi::xml_document document;
        document.load_buffer(res.strBody.data(), res.strBody.size());
        auto multistatus = document.select_node("*[local-name()='multistatus']").node();
        auto responses = multistatus.select_nodes("*[local-name()='response']");
        for (auto response : responses)
        {
            pugi::xml_node href = response.node().select_node("*[local-name()='href']").node();
            std::string resource_path = CHTTPClient::DecodeUrl(href.first_child().value(), false);

            auto target_path_without_sep = GetFullPath(path);
            if (!target_path_without_sep.empty() && target_path_without_sep.back() == '/')
                target_path_without_sep.resize(target_path_without_sep.length() - 1);
            auto resource_path_without_sep = resource_path.erase(resource_path.find_last_not_of('/') + 1);
            size_t pos = resource_path_without_sep.find(this->host_url);
            if (pos != std::string::npos)
                resource_path_without_sep.erase(pos, this->host_url.length());

            if (resource_path_without_sep != target_path_without_sep)
                continue;

            auto propstat = response.node().select_node("*[local-name()='propstat']").node();
            auto prop = propstat.select_node("*[local-name()='prop']").node();
            std::string content_length = prop.select_node("*[local-name()='getcontentlength']").node().first_child().value();

            *size = (uint64_t)atoll(content_length.c_str());
            return 1;
        }
    }
    else
    {
        sprintf(this->response, "%s", res.errMessage.c_str());
    }

    return 0;
}

std::vector<DirEntry> WebDAVClient::ListDir(const std::string &path)
{
    CHTTPClient::HttpResponse res;
    std::vector<DirEntry> out;
    DirEntry entry;
    Util::SetupPreviousFolder(path, &entry);
    out.push_back(entry);

    if (PropFind(path, 1, res))
    {
        pugi::xml_document document;
        document.load_buffer(res.strBody.data(), res.strBody.size());
        auto multistatus = document.select_node("*[local-name()='multistatus']").node();
        auto responses = multistatus.select_nodes("*[local-name()='response']");
        for (auto response : responses)
        {
            pugi::xml_node href = response.node().select_node("*[local-name()='href']").node();
            std::string resource_path = CHTTPClient::DecodeUrl(href.first_child().value(), false);

            auto target_path_without_sep = GetFullPath(path);
            if (!target_path_without_sep.empty() && target_path_without_sep.back() == '/')
                target_path_without_sep.resize(target_path_without_sep.length() - 1);
            auto resource_path_without_sep = resource_path.erase(resource_path.find_last_not_of('/') + 1);
            size_t pos = resource_path_without_sep.find(this->host_url);
            if (pos != std::string::npos)
                resource_path_without_sep.erase(pos, this->host_url.length());

            if (resource_path_without_sep == target_path_without_sep)
                continue;

            pos = resource_path_without_sep.find_last_of('/');
            auto name = resource_path_without_sep.substr(pos + 1);
            auto propstat = response.node().select_node("*[local-name()='propstat']").node();
            auto prop = propstat.select_node("*[local-name()='prop']").node();
            std::string creation_date = prop.select_node("*[local-name()='creationdate']").node().first_child().value();
            std::string content_length = prop.select_node("*[local-name()='getcontentlength']").node().first_child().value();
            std::string m_date = prop.select_node("*[local-name()='getlastmodified']").node().first_child().value();
            std::string resource_type = prop.select_node("*[local-name()='resourcetype']").node().first_child().name();

            DirEntry entry;
            entry = DirEntry();
            entry.selectable = true;
            DirEntrySetString(entry.directory, "%s", path.c_str());
            DirEntrySetString(entry.name, "%s", name.c_str());

            if (path.length() == 1 and path[0] == '/')
            {
                DirEntrySetString(entry.path, "%s%s", path.c_str(), name.c_str());
            }
            else
            {
                DirEntrySetString(entry.path, "%s/%s", path.c_str(), name.c_str());
            }

            entry.isDir = resource_type.find("collection") != std::string::npos;
            entry.file_size = 0;
            if (!entry.isDir)
            {
                entry.file_size = atoll(content_length.c_str());
                DirEntry::SetDisplaySize(&entry);
            }
            else
            {
                sprintf(entry.display_size, "%s", lang_strings[STR_FOLDER]);
            }

            char modified_date[32];
            char *p_char = NULL;
            sprintf(modified_date, "%s", m_date.c_str());
            p_char = strchr(modified_date, ' ');
            if (p_char)
            {
                char month[5];
                sscanf(p_char, "%d %s %d %d:%d:%d", &entry.modified.day, month, &entry.modified.year, &entry.modified.hours, &entry.modified.minutes, &entry.modified.seconds);
                for (int k = 0; k < 12; k++)
                {
                    if (strcmp(month, months[k]) == 0)
                    {
                        entry.modified.month = k + 1;
                        break;
                    }
                }
            }
            out.push_back(entry);
        }
    }
    else
    {
        sprintf(this->response, "%s", res.errMessage.c_str());
        return out;
    }

    return out;
}

static size_t WebDAVPatchRead(void *ptr, size_t size, size_t nmemb, void *userdata)
{
    int fd = *(int *)userdata;
    ssize_t n;
    do
    {
        n = read(fd, ptr, size * nmemb);
    } while (n < 0 && errno == EINTR);
    return n > 0 ? (size_t)n : 0;
}

// Progress callback context for the resumable PATCH upload: the client whose
// counters are fed, plus the resume offset this attempt continues from.
struct WebDAVPatchProgressCtx
{
    WebDAVClient *client;
    uint64_t base;
};

static int WebDAVPatchProgress(void *clientp, curl_off_t dltotal, curl_off_t dlnow,
                               curl_off_t ultotal, curl_off_t ulnow)
{
    WebDAVPatchProgressCtx *ctx = (WebDAVPatchProgressCtx *)clientp;
    // ulnow is this attempt's cumulative upload; the base carries the resume
    // offset so the counter reflects the whole file.
    uint64_t now = ctx->base + (uint64_t)ulnow;
    ctx->client->SetTransferredBytes(now);
    bytes_transfered = now; // legacy progress bar until Phase 3
    Activities::ProgressCurrent(now, ctx->client->TotalBytes());
    return 0;
}

int WebDAVClient::PatchUpload(const std::string &inputfile, const std::string &path, uint64_t offset)
{
    int64_t total_size = FS::GetSize(inputfile);
    if (total_size < 0 || offset > (uint64_t)total_size)
    {
        snprintf(this->response, sizeof(this->response), "%s", lang_strings[STR_FAIL_UPLOAD_MSG]);
        return 0;
    }

    int fp = open(inputfile.c_str(), O_RDONLY);
    if (fp < 0)
    {
        snprintf(this->response, sizeof(this->response), "%s", lang_strings[STR_FAIL_UPLOAD_MSG]);
        return 0;
    }

    if (lseek(fp, (off_t)offset, SEEK_SET) == (off_t)-1)
    {
        close(fp);
        snprintf(this->response, sizeof(this->response), "%s", lang_strings[STR_FAIL_UPLOAD_MSG]);
        return 0;
    }

    CURL *curl = curl_easy_init();
    if (curl == nullptr)
    {
        close(fp);
        snprintf(this->response, sizeof(this->response), "%s", lang_strings[STR_FAIL_UPLOAD_MSG]);
        return 0;
    }

    std::string encoded_url = this->host_url + CHTTPClient::EncodeUrl(GetFullPath(path));
    char range_header[128];
    snprintf(range_header, sizeof(range_header), "Content-Range: bytes %llu-%llu/%llu",
             (unsigned long long)offset, (unsigned long long)(total_size - 1), (unsigned long long)total_size);

    struct curl_slist *headers = nullptr;
    headers = curl_slist_append(headers, range_header);
    headers = curl_slist_append(headers, "Content-Type: application/octet-stream");
    headers = curl_slist_append(headers, "Expect:");

    bytes_transfered = offset;
    prev_tick = Util::GetTick();
    SetTotalBytes((uint64_t)total_size);
    // Progress starts at the resume point so the bar shows overall progress.
    SetTransferredBytes(offset);

    curl_easy_setopt(curl, CURLOPT_URL, encoded_url.c_str());
    curl_easy_setopt(curl, CURLOPT_UPLOAD, 1L);
    curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, "PATCH");
    curl_easy_setopt(curl, CURLOPT_READFUNCTION, WebDAVPatchRead);
    curl_easy_setopt(curl, CURLOPT_READDATA, &fp);
    curl_easy_setopt(curl, CURLOPT_INFILESIZE_LARGE, (curl_off_t)(total_size - offset));
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, WebDAVPatchProgress);
    WebDAVPatchProgressCtx patch_ctx;
    patch_ctx.client = this;
    patch_ctx.base = offset;
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &patch_ctx);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 30L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 45L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 0L);
    curl_easy_setopt(curl, CURLOPT_CAINFO, CACERT_FILE);
    if (!username_.empty())
    {
        curl_easy_setopt(curl, CURLOPT_USERNAME, username_.c_str());
        curl_easy_setopt(curl, CURLOPT_PASSWORD, password_.c_str());
    }

    CURLcode result = curl_easy_perform(curl);
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);

    int ret = 0;
    if (result == CURLE_OK && HTTP_SUCCESS(status))
    {
        bytes_transfered = total_size;
        SetTransferredBytes((uint64_t)total_size);
        Activities::ProgressCurrent(TransferredBytes(), TotalBytes());
        ret = 1;
    }
    else if (status == 400 || status == 405 || status == 409 || status == 415 || status == 501)
    {
        // Server does not implement partial PATCH uploads.
        snprintf(this->response, sizeof(this->response), "%ld - %s", status, lang_strings[STR_UNSUPPORTED_OPERATION_MSG]);
        ret = -1;
    }
    else
    {
        snprintf(this->response, sizeof(this->response), "%ld - %s", status, lang_strings[STR_FAIL_UPLOAD_MSG]);
    }

    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);
    close(fp);
    return ret;
}

int WebDAVClient::Put(const std::string &inputfile, const std::string &path, uint64_t offset)
{
    if (offset > 0)
        return PatchUpload(inputfile, path, offset);

    bytes_transfered = 0;
    prev_tick = Util::GetTick();

    int64_t upload_total = FS::GetSize(inputfile);
    if (upload_total > 0)
    {
        SetTotalBytes((uint64_t)upload_total);
        ResetTransferredBytes();
    }

    client->SetProgressFnCallback(static_cast<RemoteClient *>(this), UploadProgressCallback);
    std::string encode_url = this->host_url + CHTTPClient::EncodeUrl(GetFullPath(path));
    long status;

    if (client->UploadFile(inputfile, encode_url, status))
    {
        if (HTTP_SUCCESS(status))
        {
            return 1;
        }
    }

    return 0;
}

int WebDAVClient::Mkdir(const std::string &path)
{
    CHTTPClient::HeadersMap headers;
    CHTTPClient::HttpResponse res;

    headers["Accept"] =  "*/*";
    headers["Connection"] = "Keep-Alive";
    std::string encode_url = this->host_url + CHTTPClient::EncodeUrl(GetFullPath(path));

    if (client->CustomRequest("MKCOL", encode_url, headers, res))
    {
        if (HTTP_SUCCESS(res.iCode))
            return 1;
    }

    return 0;
}

int WebDAVClient::Rmdir(const std::string &path, bool recursive)
{
    return Delete(path);
}

int WebDAVClient::Rename(const std::string &src, const std::string &dst)
{
    return Move(src, dst);
}

int WebDAVClient::Delete(const std::string &path)
{
    CHTTPClient::HeadersMap headers;
    CHTTPClient::HttpResponse res;

    headers["Accept"] =  "*/*";
    headers["Connection"] = "Keep-Alive";
    std::string encode_url = this->host_url + CHTTPClient::EncodeUrl(GetFullPath(path));

    if (client->CustomRequest("DELETE", encode_url, headers, res))
    {
        if (HTTP_SUCCESS(res.iCode))
            return 1;
    }
    
    return 0;

}

int WebDAVClient::Copy(const std::string &from, const std::string &to)
{
    CHTTPClient::HeadersMap headers;
    CHTTPClient::HttpResponse res;

    headers["Accept"] =  "*/*";
    // Destination must be an absolute, URL-encoded URI.
    headers["Destination"] = this->host_url + CHTTPClient::EncodeUrl(GetFullPath(to));
    headers["Overwrite"] = "T";
    std::string encode_url = this->host_url + CHTTPClient::EncodeUrl(GetFullPath(from));

    if (client->CustomRequest("COPY", encode_url, headers, res))
    {
        if (HTTP_SUCCESS(res.iCode))
            return 1;
    }

    snprintf(this->response, sizeof(this->response), "%d - %s", res.iCode, res.errMessage.c_str());
    return 0;
}

int WebDAVClient::Move(const std::string &from, const std::string &to)
{
    CHTTPClient::HeadersMap headers;
    CHTTPClient::HttpResponse res;

    headers["Accept"] =  "*/*";
    // Destination must be an absolute, URL-encoded URI.
    headers["Destination"] = this->host_url + CHTTPClient::EncodeUrl(GetFullPath(to));
    headers["Overwrite"] = "T";
    std::string encode_url = this->host_url + CHTTPClient::EncodeUrl(GetFullPath(from));

    if (client->CustomRequest("MOVE", encode_url, headers, res))
    {
        if (HTTP_SUCCESS(res.iCode))
            return 1;
    }

    snprintf(this->response, sizeof(this->response), "%d - %s", res.iCode, res.errMessage.c_str());
    return 0;
}

ClientType WebDAVClient::clientType()
{
    return CLIENT_TYPE_WEBDAV;
}

uint32_t WebDAVClient::SupportedActions()
{
    return REMOTE_ACTION_ALL ^ REMOTE_ACTION_RAW_READ;
}
