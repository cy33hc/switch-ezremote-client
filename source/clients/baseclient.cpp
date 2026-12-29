#include <fstream>
#include <unistd.h>
#include <curl/curl.h>
#include "common.h"
#include "clients/remote_client.h"
#include "clients/baseclient.h"
#include "activity.h"
#include "config.h"
#include "fs.h"
#include "lang.h"
#include "util.h"
#include "windows.h"

BaseClient::BaseClient(){};

BaseClient::~BaseClient()
{
    if (client != nullptr)
        delete client;
};

int BaseClient::DownloadProgressCallback(void* ptr, double dTotalToDownload, double dNowDownloaded, double dTotalToUpload, double dNowUploaded)
{
    CHTTPClient::ProgressFnStruct *progress_data = (CHTTPClient::ProgressFnStruct*) ptr;
    // A null owner marks a range request whose progress must not be
    // mistaken for the main transfer's progress.
    if (progress_data == nullptr || progress_data->pOwner == nullptr)
        return 0;

    // pOwner is the client instance (RemoteClient), so two concurrent
    // transfers on pooled connections cannot overwrite each other's counters.
    RemoteClient *client = static_cast<RemoteClient *>(progress_data->pOwner);
    client->SetTransferredBytes((uint64_t)dNowDownloaded);
    client->SetTotalBytes((uint64_t)dTotalToDownload);
    bytes_transfered = (uint64_t)dNowDownloaded; // legacy progress bar until Phase 3
    Activities::ProgressCurrent(client->TransferredBytes(), client->TotalBytes());
    return 0;
}

int BaseClient::UploadProgressCallback(void* ptr, double dTotalToDownload, double dNowDownloaded, double dTotalToUpload, double dNowUploaded)
{
    CHTTPClient::ProgressFnStruct *progress_data = (CHTTPClient::ProgressFnStruct*) ptr;
    if (progress_data == nullptr || progress_data->pOwner == nullptr)
        return 0;

    RemoteClient *client = static_cast<RemoteClient *>(progress_data->pOwner);
    client->SetTransferredBytes((uint64_t)dNowUploaded);
    client->SetTotalBytes((uint64_t)dTotalToUpload);
    bytes_transfered = (uint64_t)dNowUploaded; // legacy progress bar until Phase 3
    Activities::ProgressCurrent(client->TransferredBytes(), client->TotalBytes());
    return 0;
}

int BaseClient::Connect(const std::string &url, const std::string &username, const std::string &password)
{
    this->host_url = url;
    size_t scheme_pos = url.find("://");
    size_t root_pos = url.find("/", scheme_pos + 3);
    if (root_pos != std::string::npos)
    {
        this->host_url = url.substr(0, root_pos);
        this->base_path = url.substr(root_pos);
    }
    client = new CHTTPClient([](const std::string& log){});
    client->SetBasicAuth(username, password);
    client->InitSession(true, CHTTPClient::SettingsFlag::NO_FLAGS);
    client->SetCertificateFile(CACERT_FILE);
    client->SetBufferSize(512 * 1024);
    client->SetStallTimeout(45);

    if (Ping())
        this->connected = true;
    return 1;
}

int BaseClient::Mkdir(const std::string &path)
{
    sprintf(this->response, "%s", lang_strings[STR_UNSUPPORTED_OPERATION_MSG]);
    return 0;
}

int BaseClient::Rmdir(const std::string &path, bool recursive)
{
    sprintf(this->response, "%s", lang_strings[STR_UNSUPPORTED_OPERATION_MSG]);
    return 0;
}

int BaseClient::Size(const std::string &path, uint64_t *size)
{
    CHTTPClient::HeadersMap headers;
    CHTTPClient::HttpResponse res;
    range_supported = false;

    std::string encoded_url = this->host_url + CHTTPClient::EncodeUrl(GetFullPath(path));
    if (client->Head(encoded_url, headers, res))
    {
        if (HTTP_SUCCESS(res.iCode))
        {
            std::string content_length = res.mapHeadersLowercase["content-length"];
            if (content_length.length() > 0)
                *size = (uint64_t)atoll(content_length.c_str());

            auto accept_ranges = res.mapHeadersLowercase.find("accept-ranges");
            if (accept_ranges != res.mapHeadersLowercase.end() &&
                accept_ranges->second.find("bytes") != std::string::npos)
                range_supported = true;

            return 1;
        }
        else // Server doesn't support HEAD request. Try get range with 0 bytes and grab size from the response header 
             // example: Content-Range: bytes 0-10/4372785
        {
            CHTTPClient::HttpResponse range_res;
            CHTTPClient::HeadersMap range_headers;
            range_headers["Range"] = "bytes=0-1";
            if (client->Get(encoded_url, range_headers, range_res))
            {
                if (HTTP_SUCCESS(range_res.iCode))
                {
                    std::string content_range = range_res.mapHeaders["Content-Range"];
                    std::vector<std::string> range_parts = Util::Split(content_range, "/");
                    if (range_parts.size() == 2)
                    {
                        *size = (uint64_t)atoll(range_parts[1].c_str());
                        range_supported = true;
                        return 1;
                    }
                }
            }
        }
    }
    else
    {
        sprintf(this->response, "%s", res.errMessage.c_str());
    }
    return 0;
}

bool BaseClient::SupportsRange(const std::string &path)
{
    return range_supported;
}

int BaseClient::Get(const std::string &outputfile, const std::string &path, uint64_t offset)
{
    long status;
    bytes_transfered = 0;
    prev_tick = Util::GetTick();
    if (!Size(path, &bytes_to_download))
    {
        sprintf(this->response, "%s", lang_strings[STR_FAIL_DOWNLOAD_MSG]);
        return 0;
    }

    SetTotalBytes(bytes_to_download);
    ResetTransferredBytes();
    client->SetProgressFnCallback(static_cast<RemoteClient *>(this), DownloadProgressCallback);
    std::string encoded_url = this->host_url + CHTTPClient::EncodeUrl(GetFullPath(path));

    if (!client->DownloadFile(outputfile, encoded_url, status, offset))
    {
        sprintf(this->response, "%ld - %s", status, lang_strings[STR_FAIL_DOWNLOAD_MSG]);
        return 0;
    }

    if (offset > 0 && status != 206)
    {
        // A 200 means the server ignored the Range request and appended the
        // whole file. Restore the original partial file instead of deleting
        // it so the caller can retry from the last valid offset.
        if (status == 200)
        {
            if (FS::GetSize(outputfile) >= (int64_t)offset)
            {
                if (truncate(outputfile.c_str(), (off_t)offset) != 0)
                    remove(outputfile.c_str());
            }
            else
            {
                remove(outputfile.c_str());
            }
        }
        // For other non-206 statuses CHTTPClient has already removed the file.
        sprintf(this->response, "%ld - %s", status, lang_strings[STR_FAIL_DOWNLOAD_MSG]);
        return 0;
    }

    return 1;
}

namespace
{
    // Receives a range response body straight into the caller's buffer. The
    // callback overload of CHTTPClient::Get streams the body here directly,
    // whereas the plain overload first grows a full copy in
    // HttpResponse::strBody and then has to be copied again.
    struct RangeBufferSink
    {
        void *buffer;
        uint64_t capacity;
        uint64_t written;
    };

    size_t RangeBufferWriteCallback(void *ptr, size_t size, size_t nmemb, void *userdata)
    {
        RangeBufferSink *sink = (RangeBufferSink *)userdata;
        size_t len = size * nmemb;
        if (sink->written + len > sink->capacity)
            return 0; // more data than the range asked for: abort
        memcpy((char *)sink->buffer + sink->written, ptr, len);
        sink->written += len;
        return len;
    }

    // Streams a range response body straight into the caller's callback: each
    // received block is forwarded as it arrives instead of being accumulated,
    // so a large range never buffers the whole body in memory.
    struct RangeStreamSink
    {
        void *ctx;
        RangeStreamCallback cb;
        uint64_t capacity;
        uint64_t received;
    };

    size_t RangeStreamWriteCallback(void *ptr, size_t size, size_t nmemb, void *userdata)
    {
        RangeStreamSink *sink = (RangeStreamSink *)userdata;
        uint64_t len = (uint64_t)size * nmemb;
        if (sink->received + len > sink->capacity)
            return 0; // more data than the range asked for: abort
        if (sink->cb(sink->ctx, ptr, len) != (int)len)
            return 0; // the consumer aborted the transfer
        sink->received += len;
        return (size_t)len;
    }
}

int BaseClient::GetRange(const std::string &path, void *buffer, uint64_t size, uint64_t offset)
{
    CHTTPClient::HttpResponse res;
    CHTTPClient::HeadersMap headers;

    char range_header[128];
    sprintf(range_header, "bytes=%llu-%llu", offset, offset + size - 1);
    headers["Range"] = range_header;

    RangeBufferSink sink;
    sink.buffer = buffer;
    sink.capacity = size;
    sink.written = 0;

    // Override any progress callback Get() installed on this (possibly pooled)
    // client: a null owner makes the range request's progress unreported —
    // those bytes belong to the partitioned job, not a single-file activity.
    client->SetProgressFnCallback(nullptr, DownloadProgressCallback);

    std::string encoded_url = this->host_url + CHTTPClient::EncodeUrl(GetFullPath(path));
    if (!client->Get(encoded_url, headers, res, (void *)RangeBufferWriteCallback, &sink))
    {
        sprintf(this->response, "%s", res.errMessage.c_str());
        return 0;
    }

    if (offset > 0 && res.iCode != 206)
    {
        // The server ignored the Range request and answered with the whole
        // file. The bytes it would write at this offset are wrong.
        sprintf(this->response, "%d - %s", res.iCode, lang_strings[STR_FAIL_DOWNLOAD_MSG]);
        return 0;
    }

    if (sink.written != size)
    {
        // Short read: the requested range was not fully delivered.
        sprintf(this->response, "%s", lang_strings[STR_FAIL_DOWNLOAD_MSG]);
        return 0;
    }

    return 1;
}

int BaseClient::GetRangeStreamUrl(const std::string &url, void *ctx, uint64_t offset, uint64_t size, RangeStreamCallback cb)
{
    if (size == 0)
        return 1;

    CHTTPClient::HttpResponse res;
    CHTTPClient::HeadersMap headers;

    char range_header[128];
    sprintf(range_header, "bytes=%llu-%llu", offset, offset + size - 1);
    headers["Range"] = range_header;

    RangeStreamSink sink;
    sink.ctx = ctx;
    sink.cb = cb;
    sink.capacity = size;
    sink.received = 0;

    // Override any progress callback Get() installed on this (possibly pooled)
    // client: a null owner makes the range request's progress unreported —
    // those bytes belong to the partitioned job, not a single-file activity.
    client->SetProgressFnCallback(nullptr, DownloadProgressCallback);

    if (!client->Get(url, headers, res, (void *)RangeStreamWriteCallback, &sink))
    {
        sprintf(this->response, "%s", res.errMessage.c_str());
        return 0;
    }

    if (offset > 0 && res.iCode != 206)
    {
        // The server ignored the Range request and answered with the whole
        // file. The streamed bytes are not the requested range.
        sprintf(this->response, "%d - %s", res.iCode, lang_strings[STR_FAIL_DOWNLOAD_MSG]);
        return 0;
    }

    if (sink.received != size)
    {
        // Short read: the requested range was not fully delivered.
        sprintf(this->response, "%s", lang_strings[STR_FAIL_DOWNLOAD_MSG]);
        return 0;
    }

    return 1;
}

int BaseClient::GetRangeStream(const std::string &path, void *ctx, uint64_t offset, uint64_t size, RangeStreamCallback cb)
{
    if (size == 0)
        return 1;

    std::string encoded_url = this->host_url + CHTTPClient::EncodeUrl(GetFullPath(path));
    return GetRangeStreamUrl(encoded_url, ctx, offset, size, cb);
}

int BaseClient::Put(const std::string &inputfile, const std::string &path, uint64_t offset)
{
    sprintf(this->response, "%s", lang_strings[STR_UNSUPPORTED_OPERATION_MSG]);
    return 0;
}

int BaseClient::Rename(const std::string &src, const std::string &dst)
{
    sprintf(this->response, "%s", lang_strings[STR_UNSUPPORTED_OPERATION_MSG]);
    return 0;
}

int BaseClient::Delete(const std::string &path)
{
    sprintf(this->response, "%s", lang_strings[STR_UNSUPPORTED_OPERATION_MSG]);
    return 0;
}

int BaseClient::Copy(const std::string &from, const std::string &to)
{
    sprintf(this->response, "%s", lang_strings[STR_UNSUPPORTED_OPERATION_MSG]);
    return 0;
}

int BaseClient::Move(const std::string &from, const std::string &to)
{
    sprintf(this->response, "%s", lang_strings[STR_UNSUPPORTED_OPERATION_MSG]);
    return 0;
}

int BaseClient::Head(const std::string &path, void *buffer, uint64_t size)
{
    CHTTPClient::HttpResponse res;
    CHTTPClient::HeadersMap headers;

    char range_header[128];
    sprintf(range_header, "bytes=%lu-%lu", 0L, size - 1);
    headers["Range"] = range_header;

    std::string encoded_url = this->host_url + CHTTPClient::EncodeUrl(GetFullPath(path));
    if (client->Get(encoded_url, headers, res))
    {
        uint64_t len = MIN(size, res.strBody.size());
        memcpy(buffer, res.strBody.data(), len);
        return 1;
    }
    else
    {
        sprintf(this->response, "%s", res.errMessage.c_str());
    }
    return 0;
}

bool BaseClient::FileExists(const std::string &path)
{
    uint64_t file_size;
    return Size(path, &file_size);
}

std::vector<DirEntry> BaseClient::ListDir(const std::string &path)
{
    std::vector<DirEntry> out;
    DirEntry entry;
    Util::SetupPreviousFolder(path, &entry);
    out.push_back(entry);

    return out;
}

std::string BaseClient::GetPath(std::string ppath1, std::string ppath2)
{
    std::string path1 = ppath1;
    std::string path2 = ppath2;
    path1 = Util::Trim(Util::Trim(path1, " "), "/");
    path2 = Util::Trim(Util::Trim(path2, " "), "/");
    path1 = this->base_path + ((this->base_path.length() > 0) ? "/" : "") + path1 + "/" + path2;
    if (path1[0] != '/')
        path1 = "/" + path1;
    return path1;
}

std::string BaseClient::GetFullPath(std::string ppath1)
{
    std::string path1 = ppath1;
    path1 = Util::Trim(Util::Trim(path1, " "), "/");
    path1 = this->base_path + "/" + path1;
    Util::ReplaceAll(path1, "//", "/");
    return path1;
}

bool BaseClient::IsConnected()
{
    return this->connected;
}

bool BaseClient::Ping()
{
    CHTTPClient::HttpResponse res;
    CHTTPClient::HeadersMap headers;

    std::string encoded_url = this->host_url + CHTTPClient::EncodeUrl(GetFullPath("/"));
    if (client->Head(encoded_url, headers, res))
    {
        return true;
    }
    else
    {
        sprintf(this->response, "%s", res.errMessage.c_str());
    }
    return false;
}

const char *BaseClient::LastResponse()
{
    return this->response;
}

int BaseClient::Quit()
{
    if (client != nullptr)
    {
        client->CleanupSession();
        delete client;
        client = nullptr;
    }
    return 1;
}

ClientType BaseClient::clientType()
{
    return CLIENT_TYPE_HTTP_SERVER;
}

uint32_t BaseClient::SupportedActions()
{
    return REMOTE_ACTION_DOWNLOAD | REMOTE_ACTION_INSTALL | REMOTE_ACTION_EXTRACT;
}

std::string BaseClient::Escape(const std::string &url)
{
    CURL *curl = curl_easy_init();
    if (curl)
    {
        char *output = curl_easy_escape(curl, url.c_str(), url.length());
        if (output)
        {
            std::string encoded_url = std::string(output);
            curl_free(output);
            return encoded_url;
        }
        curl_easy_cleanup(curl);
    }
    return "";
}

std::string BaseClient::UnEscape(const std::string &url)
{
    CURL *curl = curl_easy_init();
    if (curl)
    {
        int decode_len;
        char *output = curl_easy_unescape(curl, url.c_str(), url.length(), &decode_len);
        if (output)
        {
            std::string decoded_url = std::string(output, decode_len);
            curl_free(output);
            return decoded_url;
        }
        curl_easy_cleanup(curl);
    }
    return "";
}

void *BaseClient::Open(const std::string &path, int flags)
{
    sprintf(this->response, "%s", lang_strings[STR_UNSUPPORTED_OPERATION_MSG]);
    return nullptr;
}

void BaseClient::Close(void *fp)
{
    sprintf(this->response, "%s", lang_strings[STR_UNSUPPORTED_OPERATION_MSG]);
}

int BaseClient::GetRange(void *fp, void *buffer, uint64_t size, uint64_t offset)
{
    sprintf(this->response, "%s", lang_strings[STR_UNSUPPORTED_OPERATION_MSG]);
    return -1;
}
