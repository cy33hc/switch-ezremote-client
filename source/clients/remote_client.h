#ifndef REMOTECLIENT_H
#define REMOTECLIENT_H

#include <atomic>
#include <string>
#include <vector>
#include <stdlib.h>
#include "common.h"

enum RemoteActions
{
    REMOTE_ACTION_NONE = 0,
    REMOTE_ACTION_CUT = 1,
    REMOTE_ACTION_COPY = 2,
    REMOTE_ACTION_PASTE = 4,
    REMOTE_ACTION_DELETE = 8,
    REMOTE_ACTION_RENAME = 16,
    REMOTE_ACTION_NEW_FOLDER = 32,
    REMOTE_ACTION_DOWNLOAD = 64,
    REMOTE_ACTION_UPLOAD = 128,
    REMOTE_ACTION_INSTALL = 256,
    REMOTE_ACTION_EDIT = 512,
    REMOTE_ACTION_NEW_FILE = 1024,
    REMOTE_ACTION_EXTRACT = 2048,
    REMOTE_ACTION_RAW_READ = 4096,
    REMOTE_ACTION_ALL = 8191
};

enum ClientType
{
    CLIENT_TYPE_FTP,
    CLIENT_TYPE_SMB,
    CLIENT_TYPE_WEBDAV,
    CLIENT_TYPE_NFS,
    CLIENT_TYPE_HTTP_SERVER,
    CLINET_TYPE_UNKNOWN
};

// Streaming range delivery: cb receives each received block and returns the
// block length to continue, or 0 to abort the transfer.
typedef int (*RangeStreamCallback)(void *ctx, const void *data, uint64_t len);

class RemoteClient
{
public:
    RemoteClient(){};
    virtual ~RemoteClient(){};

    // Bytes moved by the transfer currently running on this connection. Kept
    // per instance so two concurrent transfers cannot overwrite each other.
    uint64_t TransferredBytes() const { return transferred_bytes_.load(std::memory_order_relaxed); }
    void ResetTransferredBytes() { transferred_bytes_.store(0, std::memory_order_relaxed); }
    void AddTransferredBytes(uint64_t n) { transferred_bytes_.fetch_add(n, std::memory_order_relaxed); }
    void SetTransferredBytes(uint64_t n) { transferred_bytes_.store(n, std::memory_order_relaxed); }

    // Total size of that same transfer, so progress = moved / total.
    uint64_t TotalBytes() const { return total_bytes_.load(std::memory_order_relaxed); }
    void SetTotalBytes(uint64_t n) { total_bytes_.store(n, std::memory_order_relaxed); }

    virtual int Connect(const std::string &url, const std::string &username, const std::string &password) = 0;
    virtual int Mkdir(const std::string &path) = 0;
    virtual int Rmdir(const std::string &path, bool recursive) = 0;
    virtual int Size(const std::string &path, uint64_t *size) = 0;
    virtual int Get(const std::string &outputfile, const std::string &path, uint64_t offset = 0) = 0;
    virtual int GetRange(const std::string &path, void *buffer, uint64_t size, uint64_t offset) = 0;
    // Streams [offset, offset + size) of path, delivering received bytes to
    // cb as they arrive. HTTP clients override this with a single streaming
    // request; the default fetches the range in piece-sized blocks via
    // GetRange and delivers those.
    virtual int GetRangeStream(const std::string &path, void *ctx, uint64_t offset, uint64_t size, RangeStreamCallback cb)
    {
        const uint64_t block = 1024 * 1024;
        char *buffer = (char *)malloc((size_t)block);
        if (buffer == nullptr)
            return 0;

        int ret = 1;
        for (uint64_t done = 0; done < size; done += block)
        {
            uint64_t len = MIN(block, size - done);
            if (GetRange(path, buffer, len, offset + done) != 1)
            {
                ret = 0;
                break;
            }
            if (cb(ctx, buffer, len) != (int)len)
            {
                ret = 0;
                break;
            }
        }

        free(buffer);
        return ret;
    }
    virtual int Put(const std::string &inputfile, const std::string &path, uint64_t offset = 0) = 0;
    virtual int Rename(const std::string &src, const std::string &dst) = 0;
    virtual int Delete(const std::string &path) = 0;
    virtual int Copy(const std::string &from, const std::string &to) = 0;
    virtual int Move(const std::string &from, const std::string &to) = 0;
    virtual bool FileExists(const std::string &path) = 0;
    virtual std::vector<DirEntry> ListDir(const std::string &path) = 0;
    virtual std::string GetPath(std::string path1, std::string path2) = 0;
    virtual int GetRange(void *fp, void *buffer, uint64_t size, uint64_t offset) = 0;
    virtual void *Open(const std::string &path, int flags) = 0;
    virtual void Close(void *fp) = 0;
    virtual bool IsConnected() = 0;
    virtual bool Ping() = 0;
    virtual const char *LastResponse() = 0;
    virtual int Quit() = 0;
    virtual ClientType clientType() = 0;
    virtual uint32_t SupportedActions() = 0;
    virtual bool SupportsRange(const std::string &path) { return false; }
    virtual bool SupportsResumeUpload(const std::string &path) { return false; }

protected:
    std::atomic<uint64_t> transferred_bytes_{0};
    std::atomic<uint64_t> total_bytes_{0};
};

#endif
