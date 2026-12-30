#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <archive.h>
#include "common.h"
#include "config.h"
#include "windows.h"
#include "clients/remote_client.h"
#include "clients/apache.h"
#include "clients/archiveorg.h"
#include "clients/github.h"
#include "clients/iis.h"
#include "clients/myrient.h"
#include "clients/nginx.h"
#include "clients/npxserve.h"
#include "clients/rclone.h"
#include "clients/smbclient.h"
#include "clients/ftpclient.h"
#include "clients/webdav.h"
#include "util.h"
#include "lang.h"
#include "actions.h"
#include "zip_util.h"
#include "remote_pool.h"
#include "activity.h"

#define PARALLEL_DOWNLOAD_CHUNK_SIZE (1024 * 1024)
// Pieces in flight (queued, waiting to be written to disk) are capped at this
// many times the number of worker threads. Each worker additionally holds one
// staging buffer, so download memory stays bounded at roughly three chunk
// sizes per thread no matter how large the file is.
#define PARALLEL_DOWNLOAD_QUEUE_CHUNKS_PER_THREAD 2

// Resume sidecar format. The version, partition count and file size must all
// match the current configuration, otherwise the sidecar - and the part file -
// is discarded and the download starts over. Its presence also marks the part
// file as a parallel-download leftover: a parallel run always writes one, so a
// part file without a sidecar is a contiguous prefix from a single-stream run
// and can seed a parallel run with a different thread count.
#define PARALLEL_STATE_MAGIC 0x455A5044u // "EZPD"
#define PARALLEL_STATE_VERSION 1u

namespace Actions
{
    struct ThreadClient
    {
        std::shared_ptr<RemoteClient> held;

        // Defaults to the site the native UI is browsing; web copy jobs pass
        // their own site settings so a worker never uses the wrong connection.
        explicit ThreadClient(const RemoteSettings *settings = remote_settings)
        {
            if (settings != nullptr)
                held = RemotePool::AcquireShared(*settings);
            RemotePool::SetThreadClient(held.get());
        }

        ~ThreadClient()
        {
            RemotePool::SetThreadClient(nullptr);
        }
    };

    // Per-operation inputs for transfer threads, so a second operation can't overwrite the selection.
    struct TransferJob
    {
        std::vector<DirEntry> files;
        std::string target;
    };

    // Per-operation inputs for archive jobs, so two extract/compress
    // operations cannot overwrite each other's destination.
    struct ArchiveJob
    {
        std::vector<DirEntry> files;
        std::string target;
    };

    // Pairs a job with the libnx thread handle it runs on. The JobThread must
    // outlive its thread: libnx keeps a pointer to the Thread struct in the
    // thread's ThreadVars and uses it in threadExit (which runs after the
    // entry function returns), so the worker must not free it. Finished jobs
    // are parked in job_threads and reaped by ReapFinishedThreads() (called
    // from the UI loop), which waits for the exit, closes the handle (freeing
    // the stack) and deletes the job.
    struct JobThreadBase
    {
        Thread th;
        virtual ~JobThreadBase() {}
    };

    template <typename J>
    struct JobThread : JobThreadBase
    {
        J job;
    };

    static std::mutex job_threads_mutex;
    static std::vector<JobThreadBase *> job_threads;

    // The FTP keep-alive thread is a reusable handle, not an activity; it is
    // reaped the same way once it has exited.
    static Thread ftp_keep_alive_thid;
    static bool ftp_keep_alive_spawned = false;

    // Creates and starts a worker. On failure the caller still owns the job and
    // must delete it; on success the job is owned by the reaper.
    static bool StartJobThread(JobThreadBase *op, void (*entry)(void *))
    {
        if (R_FAILED(threadCreate(&op->th, entry, op, NULL, 0x100000, 0x3B, -2)))
            return false;
        if (R_FAILED(threadStart(&op->th)))
        {
            threadClose(&op->th);
            return false;
        }
        std::lock_guard<std::mutex> lk(job_threads_mutex);
        job_threads.push_back(op);
        return true;
    }

    static void ReapKeepAliveThread()
    {
        if (!ftp_keep_alive_spawned)
            return;
        if (R_FAILED(waitSingleHandle(ftp_keep_alive_thid.handle, 0)))
            return;
        threadWaitForExit(&ftp_keep_alive_thid);
        threadClose(&ftp_keep_alive_thid);
        ftp_keep_alive_spawned = false;
    }

    void ReapFinishedThreads()
    {
        std::vector<JobThreadBase *> done;
        {
            std::lock_guard<std::mutex> lk(job_threads_mutex);
            for (size_t i = 0; i < job_threads.size();)
            {
                JobThreadBase *op = job_threads[i];
                if (R_SUCCEEDED(waitSingleHandle(op->th.handle, 0)))
                {
                    done.push_back(op);
                    job_threads[i] = job_threads.back();
                    job_threads.pop_back();
                }
                else
                {
                    i++;
                }
            }
        }
        for (size_t i = 0; i < done.size(); i++)
        {
            threadWaitForExit(&done[i]->th);
            threadClose(&done[i]->th);
            delete done[i];
        }
        ReapKeepAliveThread();
    }

    struct ParallelJob
    {
        const char *src;
        std::string part_path; // target of the staggered pre-allocation
        uint64_t total_size;
        uint64_t num_parts;
        uint64_t part_size;    // partition width; the last one may be smaller
        uint64_t total_landed; // bytes written to the part file so far
        uint64_t landed[MAX_PARALLEL_DOWNLOAD_THREADS]; // bytes landed per partition
        char error[256];  // first failure reason, for the status message
        int file;       // shared part-file descriptor, opened by the caller
        int state_file; // shared progress sidecar descriptor, may be -1
        uint64_t activity_id; // the download thread's activity, for progress + cancel
        const RemoteSettings *settings; // site profile the workers pool connections from (null in URL mode)
        int retries;             // extra attempts per partition, clamped by the body
        bool url_mode;           // workers open their own BaseClient (plain URL jobs)
        std::string url_host;    // url_mode: scheme://host the workers connect to
        std::string url_referer; // url_mode: referer the workers send
        ParallelProgressFn progress_fn; // web jobs: hook instead of the activity feed
        void *progress_arg;
    };

    // Inputs for one parallel run; `settings`/`client` are unused in URL mode.
    struct ParallelRequest
    {
        const RemoteSettings *settings;
        RemoteClient *client;
        const char *src;
        const char *dest;
        uint64_t total_size;
        int num_threads; // clamped inside the body
        int retries;     // clamped inside the body
        ParallelProgressFn progress_fn;
        void *progress_arg;
        bool url_mode;
        std::string url_host;
        std::string url_referer;
    };

    // One worker per partition. resume_at is the first byte still missing in
    // the partition (start + the landed prefix from the state sidecar).
    struct ParallelPartArg
    {
        ParallelJob *job;
        int index;
        uint64_t start;
        uint64_t end;
        uint64_t resume_at;
    };

    struct ParallelPendingChunk
    {
        uint64_t part;   // partition the piece belongs to
        uint64_t offset; // absolute file offset of the piece
        uint64_t size;
        char *data; // malloc'd piece buffer owned by the queue
        ParallelPendingChunk *next;
    };

    // Resume sidecar: the landed prefix of every partition.
    struct ParallelState
    {
        uint32_t magic;
        uint32_t version;
        uint32_t num_parts;
        uint32_t reserved;
        uint64_t total_size; // the file this sidecar describes
        uint64_t landed[MAX_PARALLEL_DOWNLOAD_THREADS];
    };

    // Per-worker streaming context handed to the range callback.
    struct ParallelStreamCtx
    {
        ParallelJob *job;
        int part;
        uint64_t start;        // file offset the current attempt streams from
        uint64_t published;    // bytes of this attempt already queued for writing
        char *staging;         // PARALLEL_DOWNLOAD_CHUNK_SIZE buffer
        uint64_t staging_fill;
        bool aborted;          // the consumer asked to stop (cancel or abort)
    };

    static std::mutex parallel_mutex;
    // One pipeline at a time: the queue and allocation state below are global,
    // so a second parallel download waits for the first to finish.
    static std::mutex parallel_job_mutex;
    static std::mutex parallel_queue_mutex;
    static std::condition_variable parallel_queue_cv;
    static ParallelPendingChunk *parallel_queue_head;
    static ParallelPendingChunk *parallel_queue_tail;
    static uint64_t parallel_queue_count;
    static uint64_t parallel_queue_cap;
    static std::atomic<bool> parallel_abort{false};

    // Staggered pre-allocation coordinator. The part file is only ever grown
    // (zero-filled up to a partition's start offset), never shrunk, and the
    // writer keeps allocated in step with its writes under the same lock, so
    // a late extension can never cut off bytes another thread already wrote.
    static std::mutex parallel_alloc_mutex;
    static uint64_t parallel_allocated;

    // How the coordinator extends the part file, decided on the first
    // extension: 0 = not probed yet, 1 = ftruncate() on the open descriptor,
    // 2 = libnx fsFileSetSize() on a fresh read/write handle,
    // 3 = zero-fill fallback only.
    static int parallel_extend_mode = 0;

    // Workers that have not finished yet. The writer exits when the queue is
    // empty and no worker is left to feed it, even if the file is incomplete.
    static std::atomic<int> parallel_workers_remaining{0};

    static char parallel_error[256];

    // Blocks the worker until the UI answers the overwrite prompt. "Always
    // overwrite" switches this thread's policy for the rest of the job.
    static bool PromptOverwrite(const std::string &dest)
    {
        snprintf(confirm_message, 256, "%s %s?", lang_strings[STR_OVERWRITE], dest.c_str());
        confirm_kind = CONFIRM_KIND_OVERWRITE;
        confirm_state = CONFIRM_WAIT;

        while (confirm_state == CONFIRM_WAIT)
        {
            svcSleepThread(100000000ull);
        }

        if (confirm_state == CONFIRM_ALL)
        {
            Activities::SetOverwriteType(OVERWRITE_ALL);
            confirm_state = CONFIRM_YES;
        }
        else if (confirm_state == CONFIRM_CANCEL)
        {
            // Cancel stops the whole transfer: skip this file and abort
            // every remaining file in the current operation.
            Activities::Cancel(Activities::CurrentId());
            confirm_state = CONFIRM_NO;
        }

        return confirm_state == CONFIRM_YES;
    }

    static bool ConfirmExtractOverwrite(const std::string &path)
    {
        int overwrite = Activities::OverwriteType();
        if (overwrite == OVERWRITE_ALL)
            return true;
        if (overwrite == OVERWRITE_NONE)
            return false;
        return PromptOverwrite(path);
    }

    static int FtpCallback(int64_t xfered, void *arg)
    {
        if (arg != nullptr)
        {
            RemoteClient *client = static_cast<RemoteClient *>(arg);
            client->SetTransferredBytes((uint64_t)xfered);
            Activities::ProgressCurrent(client->TransferredBytes(), client->TotalBytes());
        }
        return 1;
    }

    void RefreshLocalFiles(bool apply_filter)
    {
        multi_selected_local_files.clear();
        local_files.clear();
        int err;
        if (strlen(local_filter) > 0 && apply_filter)
        {
            std::vector<DirEntry> temp_files = FS::ListDir(local_directory, &err);
            std::string lower_filter = Util::ToLower(local_filter);
            for (std::vector<DirEntry>::iterator it = temp_files.begin(); it != temp_files.end();)
            {
                std::string lower_name = Util::ToLower(it->name);
                if (lower_name.find(lower_filter) != std::string::npos || it->name == "..")
                {
                    local_files.push_back(*it);
                }
                ++it;
            }
            temp_files.clear();
        }
        else
        {
            local_files = FS::ListDir(local_directory, &err);
        }
        DirEntry::Sort(local_files);
        if (err != 0)
            snprintf(status_message, 1023, "%s", lang_strings[STR_FAIL_READ_LOCAL_DIR_MSG]);
    }

    void RefreshRemoteFiles(bool apply_filter)
    {
        if (!RemotePool::CurrentClient()->Ping())
        {
            RemotePool::CurrentClient()->Quit();
            snprintf(status_message, 1023, "%s", lang_strings[STR_CONNECTION_CLOSE_ERR_MSG]);
            return;
        }

        multi_selected_remote_files.clear();
        remote_files.clear();
        if (strlen(remote_filter) > 0 && apply_filter)
        {
            std::vector<DirEntry> temp_files = RemotePool::CurrentClient()->ListDir(remote_directory);
            std::string lower_filter = Util::ToLower(remote_filter);
            for (std::vector<DirEntry>::iterator it = temp_files.begin(); it != temp_files.end();)
            {
                std::string lower_name = Util::ToLower(it->name);
                if (lower_name.find(lower_filter) != std::string::npos || it->name == "..")
                {
                    remote_files.push_back(*it);
                }
                ++it;
            }
            temp_files.clear();
        }
        else
        {
            remote_files = RemotePool::CurrentClient()->ListDir(remote_directory);
        }
        DirEntry::Sort(remote_files);
        snprintf(status_message, 1023, "%s", RemotePool::CurrentClient()->LastResponse());
    }

    void HandleChangeLocalDirectory(const DirEntry entry)
    {
        if (!entry.isDir)
            return;

        if (entry.name == "..")
        {
            std::string temp_path = entry.directory;
            if (temp_path.size() > 1)
            {
                if (temp_path.find_last_of("/") == 0)
                {
                    sprintf(local_directory, "/");
                }
                else
                {
                    sprintf(local_directory, "%s", temp_path.substr(0, temp_path.find_last_of("/")).c_str());
                }
            }
            sprintf(local_file_to_select, "%s", temp_path.substr(temp_path.find_last_of("/") + 1).c_str());
        }
        else
        {
            sprintf(local_directory, "%s", entry.path.c_str());
        }
        RefreshLocalFiles(false);
        if (entry.name != "..")
        {
            sprintf(local_file_to_select, "%s", local_files[0].name.c_str());
        }
        selected_action = ACTION_NONE;
    }

    void HandleChangeRemoteDirectory(const DirEntry entry)
    {
        if (!entry.isDir)
            return;

        if (!RemotePool::CurrentClient()->Ping())
        {
            RemotePool::CurrentClient()->Quit();
            snprintf(status_message, 1023, "%s", lang_strings[STR_CONNECTION_CLOSE_ERR_MSG]);
            return;
        }

        if (entry.name == "..")
        {
            std::string temp_path = entry.directory;
            if (temp_path.size() > 1)
            {
                if (temp_path.find_last_of("/") == 0)
                {
                    sprintf(remote_directory, "/");
                }
                else
                {
                    sprintf(remote_directory, "%s", temp_path.substr(0, temp_path.find_last_of("/")).c_str());
                }
            }
            sprintf(remote_file_to_select, "%s", temp_path.substr(temp_path.find_last_of("/") + 1).c_str());
        }
        else
        {
            sprintf(remote_directory, "%s", entry.path.c_str());
        }
        RefreshRemoteFiles(false);
        if (entry.name != "..")
        {
            sprintf(remote_file_to_select, "%s", remote_files[0].name.c_str());
        }
        if (selected_action != ACTION_APPLY_REMOTE_NATIVE_FILTER)
            selected_action = ACTION_NONE;
    }

    void HandleRefreshLocalFiles()
    {
        int prev_count = local_files.size();
        RefreshLocalFiles(false);
        int new_count = local_files.size();
        if (prev_count != new_count)
        {
            sprintf(local_file_to_select, "%s", local_files[0].name.c_str());
        }
        selected_action = ACTION_NONE;
    }

    void HandleRefreshRemoteFiles()
    {
        if (RemotePool::CurrentClient() != nullptr)
        {
            int prev_count = remote_files.size();
            RefreshRemoteFiles(false);
            int new_count = remote_files.size();
            if (prev_count != new_count)
            {
                sprintf(remote_file_to_select, "%s", remote_files[0].name.c_str());
            }
        }
        if (selected_action != ACTION_APPLY_REMOTE_NATIVE_FILTER)
            selected_action = ACTION_NONE;
    }

    void CreateNewLocalFolder(char *new_folder)
    {
        snprintf(status_message, 1023, "%s", "");
        std::string folder = std::string(new_folder);
        folder = Util::Rtrim(Util::Trim(folder, " "), "/");
        std::string path = FS::GetPath(local_directory, folder);
        FS::MkDirs(path);
        RefreshLocalFiles(false);
        sprintf(local_file_to_select, "%s", folder.c_str());
    }

    void CreateNewRemoteFolder(char *new_folder)
    {
        snprintf(status_message, 1023, "%s", "");
        std::string folder = std::string(new_folder);
        folder = Util::Rtrim(Util::Trim(folder, " "), "/");
        std::string path = RemotePool::CurrentClient()->GetPath(remote_directory, folder);
        if (RemotePool::CurrentClient()->Mkdir(path.c_str()))
        {
            RefreshRemoteFiles(false);
            sprintf(remote_file_to_select, "%s", folder.c_str());
        }
        else
        {
            snprintf(status_message, 1023, "%s - %s", lang_strings[STR_FAILED], RemotePool::CurrentClient()->LastResponse());
        }
    }

    void RenameLocalFolder(const char *old_path, const char *new_path)
    {
        snprintf(status_message, 1023, "%s", "");
        std::string new_name = std::string(new_path);
        new_name = Util::Rtrim(Util::Trim(new_name, " "), "/");
        std::string path = FS::GetPath(local_directory, new_name);
        FS::Rename(old_path, path);
        RefreshLocalFiles(false);
        sprintf(local_file_to_select, "%s", new_name.c_str());
    }

    void RenameRemoteFolder(const char *old_path, const char *new_path)
    {
        snprintf(status_message, 1023, "%s", "");
        std::string new_name = std::string(new_path);
        new_name = Util::Rtrim(Util::Trim(new_name, " "), "/");
        std::string path = FS::GetPath(remote_directory, new_name);
        if (RemotePool::CurrentClient()->Rename(old_path, path.c_str()))
        {
            RefreshRemoteFiles(false);
            sprintf(remote_file_to_select, "%s", new_name.c_str());
        }
        else
        {
            sprintf(status_message, "%s - %s", lang_strings[STR_FAILED], RemotePool::CurrentClient()->LastResponse());
        }
    }

    void DeleteSelectedLocalFilesThread(void *argp)
    {
        JobThread<TransferJob> *op = static_cast<JobThread<TransferJob> *>(argp);
        Activities::Guard activity(ACTIVITY_DELETE, STR_DELETING, ACTIVITY_NATIVE, ACTIVITY_LOCAL);
        std::vector<DirEntry> files = op->job.files;

        for (std::vector<DirEntry>::iterator it = files.begin(); it != files.end(); ++it)
        {
            Activities::ItemCurrent(it->path);
            FS::RmRecursive(it->path);
        }
        Windows::SetModalMode(false);
        selected_action = ACTION_REFRESH_LOCAL_FILES;
        return;
    }

    void DeleteSelectedLocalFiles()
    {
        JobThread<TransferJob> *op = new JobThread<TransferJob>();
        if (multi_selected_local_files.size() > 0)
            std::copy(multi_selected_local_files.begin(), multi_selected_local_files.end(), std::back_inserter(op->job.files));
        else
            op->job.files.push_back(selected_local_file);

        if (!StartJobThread(op, DeleteSelectedLocalFilesThread))
        {
            delete op;
            Windows::SetModalMode(false);
            selected_action = ACTION_REFRESH_LOCAL_FILES;
        }
    }

    void DeleteSelectedRemotesFilesThread(void *argp)
    {
        JobThread<TransferJob> *op = static_cast<JobThread<TransferJob> *>(argp);
        Activities::Guard activity(ACTIVITY_DELETE, STR_DELETING, ACTIVITY_NATIVE, ACTIVITY_REMOTE);
        std::vector<DirEntry> files = op->job.files;

        ThreadClient thread_client;
        if (thread_client.held == nullptr)
        {
            snprintf(status_message, 1023, "%s", lang_strings[STR_CONNECTION_CLOSE_ERR_MSG]);
            Windows::SetModalMode(false);
            return;
        }
        if (RemotePool::CurrentClient()->Ping())
        {
            for (std::vector<DirEntry>::iterator it = files.begin(); it != files.end(); ++it)
            {
                Activities::ItemCurrent(it->path);
                if (it->isDir)
                    RemotePool::CurrentClient()->Rmdir(it->path, true);
                else
                {
                    if (!RemotePool::CurrentClient()->Delete(it->path))
                    {
                        snprintf(status_message, 1023, "%s - %s", lang_strings[STR_FAILED], RemotePool::CurrentClient()->LastResponse());
                    }
                }
            }
            selected_action = ACTION_REFRESH_REMOTE_FILES;
        }
        else
        {
            RemotePool::CurrentClient()->Quit();
            snprintf(status_message, 1023, "%s", lang_strings[STR_CONNECTION_CLOSE_ERR_MSG]);
            Disconnect();
        }
        Windows::SetModalMode(false);
        return;
    }

    void DeleteSelectedRemotesFiles()
    {
        JobThread<TransferJob> *op = new JobThread<TransferJob>();
        if (multi_selected_remote_files.size() > 0)
            std::copy(multi_selected_remote_files.begin(), multi_selected_remote_files.end(), std::back_inserter(op->job.files));
        else
            op->job.files.push_back(selected_remote_file);

        if (!StartJobThread(op, DeleteSelectedRemotesFilesThread))
        {
            delete op;
            Windows::SetModalMode(false);
            selected_action = ACTION_REFRESH_REMOTE_FILES;
        }
    }

    static std::string PartialPath(const std::string &path)
    {
        return path + ".part";
    }

    // Clears the transient retry/resume notice on the activity tracker.
    static void ClearRetryMessage()
    {
        Activities::MessageCurrent("");
    }

    static void SetRetryMessage(int retry, int total_retries)
    {
        char message[256];
        snprintf(message, sizeof(message), "%s (%d/%d)", lang_strings[STR_RETRYING], retry, total_retries);
        Activities::MessageCurrent(message);
    }

    static void SetResumeMessage(uint64_t downloaded)
    {
        char message[256];
        if (downloaded >= 1024ull * 1024ull * 1024ull)
            snprintf(message, sizeof(message), "%s (%.2f GB)", lang_strings[STR_RESUMING_DOWNLOAD], downloaded / (1024.0 * 1024.0 * 1024.0));
        else if (downloaded >= 1024ull * 1024ull)
            snprintf(message, sizeof(message), "%s (%.2f MB)", lang_strings[STR_RESUMING_DOWNLOAD], downloaded / (1024.0 * 1024.0));
        else if (downloaded >= 1024ull)
            snprintf(message, sizeof(message), "%s (%.2f KB)", lang_strings[STR_RESUMING_DOWNLOAD], downloaded / 1024.0);
        else
            snprintf(message, sizeof(message), "%s (%llu B)", lang_strings[STR_RESUMING_DOWNLOAD], (unsigned long long)downloaded);
        Activities::MessageCurrent(message);
    }

    // Retry backoff in 100 ms slices so a cancel ends the wait; false when
    // stopped, true when the full interval elapsed.
    static bool SleepUnlessStopped(uint64_t microseconds)
    {
        while (microseconds > 0)
        {
            if (Activities::Stopped())
                return false;
            uint64_t slice = MIN((uint64_t)100000, microseconds);
            svcSleepThread((s64)slice);
            microseconds -= slice;
        }
        return true;
    }

    // Single-stream download with resume, on an explicit client (web copy
    // jobs); `retries` comes from the site snapshot, not the global settings.
    int DownloadFileResumable(RemoteClient *client, const char *src, const char *dest, uint64_t total_size, int retries)
    {
        std::string dest_path = dest;
        std::string part = PartialPath(dest_path);
        std::string state_path = part + ".state";
        int attempts = retries + 1;

        // A part file left behind by a parallel download holds scattered
        // pieces rather than a contiguous prefix, so its size is not a valid
        // resume offset here. Drop it together with its sidecar and start
        // over.
        if (FS::FileExists(state_path))
        {
            FS::Rm(state_path);
            FS::Rm(part);
        }

        int64_t existing_part = FS::GetSize(part);
        if (existing_part > 0 && (uint64_t)existing_part < total_size)
            SetResumeMessage((uint64_t)existing_part);
        else
            ClearRetryMessage();

        for (int attempt = 0; attempt < attempts; attempt++)
        {
            if (Activities::Stopped())
                return 0;

            int64_t existing = FS::GetSize(part);
            uint64_t offset = existing > 0 ? (uint64_t)existing : 0;
            if (offset > total_size)
            {
                // The remote size changed or an earlier server ignored the
                // range request. Start over rather than keep bad data.
                FS::Rm(part);
                offset = 0;
            }

            if (offset == total_size)
            {
                int ret = FS::Move(part, dest_path) ? 1 : 0;
                ClearRetryMessage();
                return ret;
            }

            FS::MkDirs(dest_path, true);
            client->Get(part, src, offset);
            int64_t after = FS::GetSize(part);
            if (after == (int64_t)total_size)
            {
                int ret = FS::Move(part, dest_path) ? 1 : 0;
                ClearRetryMessage();
                return ret;
            }

            if (Activities::Stopped())
                return 0;

            if (attempt + 1 < attempts)
            {
                SetRetryMessage(attempt + 1, retries);
                SleepUnlessStopped(1000000);
            }
        }

        return 0;
    }

    // Native UI wrapper: browsing client + the current site's retry count.
    static int DownloadFileResumableCurrent(const char *src, const char *dest, uint64_t total_size)
    {
        return DownloadFileResumable(RemotePool::CurrentClient(), src, dest, total_size,
                                     remote_settings->transfer_retries);
    }

    static void ParallelJobError(ParallelJob *job, const char *fmt, ...)
    {
        parallel_mutex.lock();
        if (job->error[0] == '\0')
        {
            va_list args;
            va_start(args, fmt);
            vsnprintf(job->error, sizeof(job->error), fmt, args);
            va_end(args);
        }
        parallel_mutex.unlock();
    }

    // Stops the pipeline and wakes every thread waiting on the queue.
    static void ParallelStop()
    {
        parallel_abort = true;
        parallel_queue_mutex.lock();
        parallel_queue_cv.notify_all();
        parallel_queue_mutex.unlock();
    }

    // True when the job should stop: shutdown or the job's activity cancelled
    // (the part/writer threads have no thread-local activity, so the id the
    // download thread captured is checked directly).
    static bool ParallelStopped(const ParallelJob *job)
    {
        return Activities::ShutdownRequested() || Activities::IsCancelled(job->activity_id);
    }

    // Retry backoff in 100 ms slices so a cancel ends the wait.
    static void ParallelSleepUnlessStopped(const ParallelJob *job, uint64_t microseconds)
    {
        while (microseconds > 0)
        {
            if (parallel_abort || ParallelStopped(job))
                return;
            uint64_t slice = MIN((uint64_t)100000, microseconds);
            svcSleepThread((s64)slice);
            microseconds -= slice;
        }
    }

    // Feeds the progress hook (web jobs) or the activity with the aggregate
    // landed count.
    static void ParallelProgressAdd(const ParallelJob *job)
    {
        if (job->progress_fn != nullptr)
        {
            job->progress_fn(job->progress_arg, job->total_landed);
            return;
        }

        if (job->activity_id != 0)
            Activities::Progress(job->activity_id, job->total_landed, job->total_size);
    }

    static void ParallelSetRetryMessage(const ParallelJob *job, int retry, int total_retries)
    {
        char message[256];
        snprintf(message, sizeof(message), "%s (%d/%d)", lang_strings[STR_RETRYING], retry, total_retries);
        if (job->activity_id != 0)
            Activities::Message(job->activity_id, message);
    }

    // FTP data connections fire the client's transfer callback every
    // callback-bytes block, which would overwrite the aggregated parallel
    // progress with this worker's per-chunk counter. Silence the callback
    // while the worker holds its pooled client and restore it before the
    // client is released back to the pool.
    struct FtpXferCallbackGuard
    {
        FtpClient *client;
        FtpCallbackXfer saved;

        FtpXferCallbackGuard(RemoteClient *remote)
            : client(nullptr), saved(nullptr)
        {
            if (remote != nullptr && remote->clientType() == CLIENT_TYPE_FTP)
            {
                client = (FtpClient *)remote;
                saved = client->GetCallbackXferFunction();
                client->SetCallbackXferFunction(nullptr);
            }
        }

        ~FtpXferCallbackGuard()
        {
            if (client != nullptr)
                client->SetCallbackXferFunction(saved);
        }
    };

    // Tries libnx's native fsFileSetSize() on a fresh read/write handle.
    // The write-only open used for part files maps to
    // FsOpenMode_Write|FsOpenMode_Append (the path-based truncate() opens with
    // the same flags); opening read/write here avoids the Append flag and goes
    // straight to the Horizon FS service.
    static bool ParallelSetSizeLibnx(const std::string &path, uint64_t target)
    {
        FsFileSystem *fs = nullptr;
        char fs_path[FS_MAX_PATH];
        if (fsdevTranslatePath(path.c_str(), &fs, fs_path) != 0 || fs == nullptr)
            return false;

        FsFile f;
        if (R_FAILED(fsFsOpenFile(fs, fs_path, FsOpenMode_Read | FsOpenMode_Write, &f)))
            return false;

        Result rc = fsFileSetSize(&f, (s64)target);
        fsFileClose(&f);
        return R_SUCCEEDED(rc);
    }

    // Coordinator: extends the part file so that target is inside it. It only
    // ever grows the file (never shrinks it) and is serialized with the
    // writer's piece writes under the same lock, so parallel_allocated always
    // equals the true file size and a late extension can never cut off bytes
    // another thread already wrote.
    //
    // Preferred extension is the filesystem's own size operation:
    //  1. ftruncate() on the part file's descriptor, which libnx maps to
    //     fsFileSetSize() on the descriptor the file was opened with.
    //  2. libnx fsFileSetSize() on a fresh read/write handle (in case the
    //     open descriptor's Append mode is the problem).
    // If both are rejected the file is grown by writing zeros at the end, the
    // same mechanism the resumable single-stream download relies on. The mode
    // that worked is remembered, so later extensions skip the failed attempts.
    static bool ParallelEnsureAllocated(ParallelJob *job, uint64_t target)
    {
        std::lock_guard<std::mutex> lk(parallel_alloc_mutex);
        if (target <= parallel_allocated)
            return true;

        if (parallel_extend_mode != 3)
        {
            bool extended = false;
            if (parallel_extend_mode == 0 || parallel_extend_mode == 1)
            {
                if (ftruncate(job->file, (off_t)target) == 0)
                {
                    parallel_extend_mode = 1;
                    extended = true;
                }
            }
            if (!extended && (parallel_extend_mode == 0 || parallel_extend_mode == 2))
            {
                if (ParallelSetSizeLibnx(job->part_path, target))
                {
                    parallel_extend_mode = 2;
                    extended = true;
                }
            }
            if (extended)
            {
                parallel_allocated = target;
                return true;
            }
            if (parallel_extend_mode == 0)
                parallel_extend_mode = 3; // both native paths rejected: zero-fill
        }

        // Zero-fill fallback: seek to the current end and write zeros in
        // blocks. The explicit zeros also leave no garbage behind in regions
        // whose pieces have not landed yet.
        uint8_t zeros[256 * 1024];
        memset(zeros, 0, sizeof(zeros));

        uint64_t pos = parallel_allocated;
        while (pos < target)
        {
            uint64_t n = MIN((uint64_t)sizeof(zeros), target - pos);
            if (FS::Seek(job->file, pos) != 0 ||
                (uint64_t)FS::Write(job->file, zeros, (uint32_t)n) != n)
            {
                // Resync to the real size before reporting the failure.
                int64_t on_disk = FS::GetSize(job->part_path);
                if (on_disk > 0)
                    parallel_allocated = (uint64_t)on_disk;
                return false;
            }
            pos += n;
        }

        parallel_allocated = target;
        return true;
    }

    // Publishes one piece to the FIFO write queue, blocking while the queue
    // is at capacity so download memory stays bounded. Pieces do not have to
    // be published in order: the writer lands each piece at its absolute
    // offset. On success this TAKES OWNERSHIP of `data` (the queue frees it
    // once the writer lands the piece); on failure the caller keeps it.
    // Returns false when the piece was not queued (job stopping, or OOM);
    // the caller then stops the transfer.
    static bool ParallelPublish(ParallelJob *job, uint64_t part, uint64_t offset,
                                char *data, uint64_t size)
    {
        ParallelPendingChunk *node = (ParallelPendingChunk *)malloc(sizeof(ParallelPendingChunk));
        if (node == nullptr)
        {
            ParallelJobError(job, "worker out of memory (queue piece)");
            ParallelStop();
            return false;
        }

        {
            std::unique_lock<std::mutex> lk(parallel_queue_mutex);
            while (parallel_queue_count >= parallel_queue_cap && !parallel_abort && !ParallelStopped(job))
                parallel_queue_cv.wait_for(lk, std::chrono::milliseconds(250));

            if (parallel_abort || ParallelStopped(job))
            {
                // Job stopping: drop the node; caller still owns `data`.
                free(node);
                return false;
            }

            node->part = part;
            node->offset = offset;
            node->size = size;
            node->data = data; // take ownership of the caller's buffer
            node->next = nullptr;
            if (parallel_queue_tail != nullptr)
                parallel_queue_tail->next = node;
            else
                parallel_queue_head = node;
            parallel_queue_tail = node;
            parallel_queue_count++;
            parallel_queue_cv.notify_all();
        }
        return true;
    }

    // Range callback: stages received bytes and publishes each finished
    // PARALLEL_DOWNLOAD_CHUNK_SIZE piece. Blocking here while the queue is
    // full is the backpressure - curl waits for the write callback, which
    // throttles the connection instead of buffering in memory.
    static int ParallelStreamData(void *ctxp, const void *data, uint64_t len)
    {
        ParallelStreamCtx *ctx = (ParallelStreamCtx *)ctxp;
        const char *src = (const char *)data;
        uint64_t remaining = len;

        if (parallel_abort || ParallelStopped(ctx->job))
        {
            ctx->aborted = true;
            return 0;
        }

        // Staging is allocated lazily and re-allocated after every published
        // piece, because ParallelPublish takes ownership of it.
        if (ctx->staging == nullptr)
        {
            ctx->staging = (char *)malloc(PARALLEL_DOWNLOAD_CHUNK_SIZE);
            if (ctx->staging == nullptr)
            {
                ParallelJobError(ctx->job, "worker %d out of memory (staging)", ctx->part);
                ParallelStop();
                ctx->aborted = true;
                return 0;
            }
        }

        while (remaining > 0)
        {
            uint64_t take = MIN(PARALLEL_DOWNLOAD_CHUNK_SIZE - ctx->staging_fill, remaining);
            memcpy(ctx->staging + ctx->staging_fill, src, (size_t)take);
            ctx->staging_fill += take;
            src += take;
            remaining -= take;

            if (ctx->staging_fill == PARALLEL_DOWNLOAD_CHUNK_SIZE)
            {
                char *full = ctx->staging;
                ctx->staging = nullptr; // ownership moves on success
                if (!ParallelPublish(ctx->job, (uint64_t)ctx->part, ctx->start + ctx->published,
                                     full, PARALLEL_DOWNLOAD_CHUNK_SIZE))
                {
                    ctx->staging = full; // not queued: we still own it
                    ctx->aborted = true;
                    return 0;
                }
                ctx->published += PARALLEL_DOWNLOAD_CHUNK_SIZE;
                ctx->staging_fill = 0;
                ctx->staging = (char *)malloc(PARALLEL_DOWNLOAD_CHUNK_SIZE);
                if (ctx->staging == nullptr)
                {
                    ParallelJobError(ctx->job, "worker %d out of memory (staging)", ctx->part);
                    ParallelStop();
                    ctx->aborted = true;
                    return 0;
                }
            }
        }

        return (int)len;
    }

    // Worker body: streams one partition through its range request and
    // publishes the pieces. Runs under ParallelPartThread, which accounts for
    // the worker slot on the way out.
    static void ParallelPartRun(ParallelPartArg *arg)
    {
        ParallelJob *job = arg->job;

        // Nothing to do for a partition beyond the file size, or one the
        // state sidecar already fully landed.
        if (arg->resume_at >= arg->end)
            return;

        // Staggered pre-allocation: extend the part file up to this
        // partition's start offset before any connection is opened, so the
        // range request never idles while the disk zero-fills. The
        // coordinator only grows the file, so extensions running out of
        // order are harmless.
        if (!ParallelEnsureAllocated(job, arg->start))
        {
            ParallelJobError(job, "part %d: cannot pre-allocate to %llu: %s",
                             arg->index, (unsigned long long)arg->start, strerror(errno));
            ParallelStop();
            return;
        }

        // URL-mode workers open their own connection; pooled ones take the site's.
        BaseClient url_client;
        if (job->url_mode)
        {
            url_client.SetReferer(job->url_referer);
            url_client.Connect(job->url_host.c_str(), "", "");
        }

        std::unique_ptr<ThreadClient> thread_client;
        if (!job->url_mode)
        {
            thread_client.reset(new ThreadClient(job->settings));
            if (thread_client->held == nullptr)
            {
                // This partition cannot be downloaded; the job ends incomplete
                // and the part file stays behind for the next resume.
                ParallelJobError(job, "no connection available for worker %d", arg->index);
                return;
            }
        }

        RemoteClient *client = job->url_mode ? static_cast<RemoteClient *>(&url_client)
                                             : RemotePool::CurrentClient();

        // Declared after the connections so the callback is restored before the
        // pooled client is released back to the pool.
        FtpXferCallbackGuard xfercb_guard(client);

        // Staging is owned by the stream context and allocated lazily inside
        // ParallelStreamData, because ParallelPublish takes ownership of each
        // full piece. Nothing to pre-allocate or free here.

        const int retries = job->retries;
        const int attempts = retries + 1;
        uint64_t next_offset = arg->resume_at;
        bool streamed = false;

        for (int attempt = 0; attempt < attempts && !streamed; attempt++)
        {
            if (parallel_abort || ParallelStopped(job))
                break;

            ParallelStreamCtx ctx;
            ctx.job = job;
            ctx.part = arg->index;
            ctx.start = next_offset;
            ctx.published = 0;
            ctx.staging = nullptr;
            ctx.staging_fill = 0;
            ctx.aborted = false;

            if (client->GetRangeStream(job->src, &ctx, next_offset, arg->end - next_offset,
                                       ParallelStreamData) == 1)
            {
                // Publish the tail piece; it is partial only at the file end.
                if (ctx.staging_fill == 0)
                {
                    free(ctx.staging); // drop any empty buffer
                    ctx.staging = nullptr;
                    streamed = true;
                }
                else
                {
                    char *tail = ctx.staging;
                    ctx.staging = nullptr;
                    if (ParallelPublish(job, (uint64_t)arg->index, ctx.start + ctx.published,
                                        tail, ctx.staging_fill))
                        streamed = true; // queue owns `tail`
                    else
                        free(tail);      // not queued: free it here
                }
                break;
            }

            if (ctx.aborted || parallel_abort || ParallelStopped(job))
            {
                free(ctx.staging); // worker still owns the partial buffer
                break;             // cancelled or aborted, not a transfer failure
            }

            ParallelJobError(job, "part %d at %llu: %s",
                             arg->index, (unsigned long long)next_offset, client->LastResponse());
            if (attempt + 1 < attempts)
            {
                ParallelSetRetryMessage(job, attempt + 1, retries);
                ParallelSleepUnlessStopped(job, 1000000);
            }

            // Resume after the last piece that reached the queue; the writer
            // still lands those pieces, so the retry only covers the gap.
            next_offset = ctx.start + ctx.published;
            free(ctx.staging); // drop the unpublished partial buffer before retry
        }
    }

    static void ParallelPartThread(void *argp)
    {
        ParallelPartRun((ParallelPartArg *)argp);

        // Account for this worker before waking the writer: once the queue is
        // empty and no worker is left, the job cannot finish any further.
        parallel_workers_remaining.fetch_sub(1);
        std::lock_guard<std::mutex> lk(parallel_queue_mutex);
        parallel_queue_cv.notify_all();
    }

    // Consumer: lands pieces as they arrive, in any order. Each piece is
    // written at its absolute offset under the allocation coordinator lock,
    // which keeps the allocated size in step with the writes so a staggered
    // pre-allocation can never shrink the file underneath landed data.
    static void ParallelWriterThread(void *argp)
    {
        ParallelJob *job = (ParallelJob *)argp;
        ParallelState state;
        state.magic = PARALLEL_STATE_MAGIC;
        state.version = PARALLEL_STATE_VERSION;
        state.num_parts = (uint32_t)job->num_parts;
        state.reserved = 0;
        state.total_size = job->total_size;

        while (true)
        {
            ParallelPendingChunk *node = nullptr;
            {
                std::unique_lock<std::mutex> lk(parallel_queue_mutex);
                while (!parallel_abort && !ParallelStopped(job) &&
                       job->total_landed < job->total_size &&
                       parallel_queue_head == nullptr &&
                       parallel_workers_remaining.load() > 0)
                    parallel_queue_cv.wait_for(lk, std::chrono::milliseconds(250));

                if (parallel_abort || ParallelStopped(job) || job->total_landed >= job->total_size)
                    break;
                if (parallel_queue_head == nullptr)
                    break; // no worker left and nothing queued: job stays incomplete

                // Plain FIFO: pieces may land out of order; each write is
                // self-contained at its own offset.
                node = parallel_queue_head;
                parallel_queue_head = node->next;
                if (parallel_queue_head == nullptr)
                    parallel_queue_tail = nullptr;
                parallel_queue_count--;
                // A slot just opened: workers blocked in ParallelPublish can
                // continue.
                parallel_queue_cv.notify_all();
            }

            uint64_t offset = node->offset;
            uint64_t size = node->size;

            bool wrote = false;
            {
                std::lock_guard<std::mutex> lk(parallel_alloc_mutex);
                wrote = (FS::Seek(job->file, offset) == 0) &&
                        ((uint64_t)FS::Write(job->file, node->data, (uint32_t)size) == size);
                if (wrote)
                {
                    if (offset + size > parallel_allocated)
                        parallel_allocated = offset + size;
                }
            }

            if (!wrote)
            {
                ParallelJobError(job, "piece at %llu: write failed: %s",
                                 (unsigned long long)offset, strerror(errno));
                free(node->data);
                free(node);
                ParallelStop();
                break;
            }

            // Within a partition pieces arrive in stream order and the queue
            // is FIFO, so the landed count is always a contiguous prefix.
            job->landed[node->part] = offset + size - node->part * job->part_size;
            job->total_landed += size;

            ParallelProgressAdd(job);

            if (job->state_file >= 0)
            {
                // Rewrite the whole sidecar; a torn write would only cost a
                // resume, never data.
                memcpy(state.landed, job->landed, sizeof(state.landed));
                FS::Seek(job->state_file, 0);
                FS::Write(job->state_file, &state, (uint32_t)sizeof(state));
            }

            free(node->data);
            free(node);

            // The queue just shrank: workers blocked for room can publish.
            parallel_queue_mutex.lock();
            parallel_queue_cv.notify_all();
            parallel_queue_mutex.unlock();
        }

        // Drop anything still queued so no piece buffer leaks (abort/stop
        // paths; on a clean finish the queue is already empty).
        {
            std::unique_lock<std::mutex> lk(parallel_queue_mutex);
            ParallelPendingChunk *node = parallel_queue_head;
            while (node != nullptr)
            {
                ParallelPendingChunk *next = node->next;
                free(node->data);
                free(node);
                node = next;
            }
            parallel_queue_head = nullptr;
            parallel_queue_tail = nullptr;
            parallel_queue_count = 0;
        }
    }

    // Single-stream fallback; URL jobs open their own connection.
    static int DownloadFileParallelFallback(const ParallelRequest &req, uint64_t total_size, int retries)
    {
        if (!req.url_mode)
            return DownloadFileResumable(req.client, req.src, req.dest, total_size, retries);

        BaseClient client;
        client.SetReferer(req.url_referer);
        client.Connect(req.url_host.c_str(), "", "");
        return DownloadFileResumable(&client, req.src, req.dest, total_size, retries);
    }

    // Pooled workers connect via `settings`; the client itself is only used by
    // the single-stream fallbacks.
    static int DownloadFileParallelBody(const ParallelRequest &req)
    {
        const char *src = req.src;
        const char *dest = req.dest;
        const uint64_t total_size = req.total_size;

        std::string dest_path = dest;
        std::string part = PartialPath(dest_path);
        std::string state_path = part + ".state";
        parallel_error[0] = '\0';

        int num_threads = req.num_threads;
        if (num_threads < 1)
            num_threads = 1;
        if (num_threads > MAX_PARALLEL_DOWNLOAD_THREADS)
            num_threads = MAX_PARALLEL_DOWNLOAD_THREADS;

        int retries = req.retries;
        if (retries < 0)
            retries = 0;
        else if (retries > 20)
            retries = 20;

        const uint64_t part_size = (total_size + (uint64_t)num_threads - 1) / (uint64_t)num_threads;

        FS::MkDirs(dest_path, true);

        // Read the resume sidecar. It is only trusted when it matches the
        // current layout (magic, version, partition count, file size) and
        // the part file still holds every landed byte.
        ParallelState st;
        memset(&st, 0, sizeof(st));
        bool resume = false;
        bool sidecar_present = FS::FileExists(state_path);
        uint64_t state_sum = 0;

        if (sidecar_present && FS::GetSize(state_path) == (int64_t)sizeof(ParallelState))
        {
            int f = FS::OpenRead(state_path);
            if (f >= 0)
            {
                if (FS::Read(f, &st, (uint32_t)sizeof(st)) == (int)sizeof(st) &&
                    st.magic == PARALLEL_STATE_MAGIC &&
                    st.version == PARALLEL_STATE_VERSION &&
                    st.num_parts == (uint32_t)num_threads &&
                    st.total_size == total_size)
                {
                    bool valid = true;
                    uint64_t max_end = 0;
                    for (int i = 0; i < num_threads; i++)
                    {
                        uint64_t pstart = (uint64_t)i * part_size;
                        uint64_t pend = MIN(pstart + part_size, total_size);
                        uint64_t psize = pend > pstart ? pend - pstart : 0;
                        if (st.landed[i] > psize)
                        {
                            valid = false;
                            break;
                        }
                        state_sum += st.landed[i];
                        if (pstart + st.landed[i] > max_end)
                            max_end = pstart + st.landed[i];
                    }

                    int64_t part_size_on_disk = FS::GetSize(part);
                    if (valid && state_sum == total_size && part_size_on_disk == (int64_t)total_size)
                    {
                        // Every piece landed before the previous run renamed
                        // it: finish the job.
                        FS::Close(f);
                        int ret = FS::Move(part, dest_path) ? 1 : 0;
                        if (ret)
                            FS::Rm(state_path);
                        ClearRetryMessage();
                        return ret;
                    }

                    resume = valid && state_sum < total_size && part_size_on_disk >= (int64_t)max_end;
                }
                FS::Close(f);
            }
        }

        int part_file = -1;
        if (resume)
        {
            part_file = FS::OpenUpdate(part);
            if (part_file < 0)
            {
                // A leftover file that cannot even be opened is discarded and
                // the download starts over.
                FS::Rm(state_path);
                FS::Rm(part);
                resume = false;
            }
        }

        if (!resume)
        {
            // Without a usable sidecar, a leftover part file is a contiguous
            // prefix from a single-stream resumable run (a parallel run always
            // leaves a sidecar behind). Derive this run's partition progress
            // from it: partitions the prefix already covers need no download
            // and the rest resume from the prefix end.
            int64_t on_disk = FS::GetSize(part);
            uint64_t prefix = on_disk > 0 ? (uint64_t)on_disk : 0;

            if (sidecar_present)
            {
                // Leftover of a parallel run whose layout this run cannot
                // reuse (different thread count, changed remote size, or a
                // torn sidecar). Its pieces landed out of order, so the part
                // file is not a contiguous prefix: discard both and start
                // over.
                FS::Rm(state_path);
                FS::Rm(part);
                prefix = 0;
            }
            else if (prefix > 0 && prefix == total_size)
            {
                // A finished single-stream download whose rename never ran.
                ClearRetryMessage();
                return FS::Move(part, dest_path) ? 1 : 0;
            }
            else if (prefix > total_size)
            {
                // Stale prefix from a larger earlier version of the file:
                // discard it, matching the single-stream resume path.
                FS::Rm(part);
                prefix = 0;
            }

            memset(&st, 0, sizeof(st));
            st.magic = PARALLEL_STATE_MAGIC;
            st.version = PARALLEL_STATE_VERSION;
            st.num_parts = (uint32_t)num_threads;
            st.total_size = total_size;

            state_sum = 0;
            if (prefix > 0)
            {
                for (int i = 0; i < num_threads; i++)
                {
                    uint64_t pstart = (uint64_t)i * part_size;
                    uint64_t pend = MIN(pstart + part_size, total_size);
                    uint64_t covered = prefix >= pend ? pend - pstart
                                                      : (prefix > pstart ? prefix - pstart : 0);
                    st.landed[i] = covered;
                    state_sum += covered;
                }
                part_file = FS::OpenUpdate(part);
            }
            else
            {
                part_file = FS::Create(part);
            }

            if (part_file < 0)
            {
                // The part file cannot be reused or created. Fall back to the
                // single-stream resumable download.
                FS::Rm(state_path);
                FS::Rm(part);
                return DownloadFileParallelFallback(req, total_size, retries);
            }

            // The sidecar is mandatory: every parallel run must leave one
            // behind, otherwise a later run cannot tell scattered pieces from
            // a contiguous prefix.
            int f = FS::Create(state_path);
            if (f < 0)
            {
                FS::Close(part_file);
                FS::Rm(part);
                return DownloadFileParallelFallback(req, total_size, retries);
            }
            FS::Write(f, &st, (uint32_t)sizeof(st));
            FS::Close(f);
        }

        if (part_file < 0)
        {
            snprintf(parallel_error, sizeof(parallel_error), "cannot open part file: %s", strerror(errno));
            return 0;
        }

        int state_file = FS::OpenUpdate(state_path);

        // The sidecar (or the converted single-stream prefix) accounts for
        // the bytes already on disk.
        uint64_t already = state_sum;

        if (already > 0)
            SetResumeMessage(already);
        else
            ClearRetryMessage();

        {
            int64_t on_disk = FS::GetSize(part);
            std::lock_guard<std::mutex> lk(parallel_alloc_mutex);
            parallel_allocated = on_disk > 0 ? (uint64_t)on_disk : 0;
        }

        parallel_abort = false;
        parallel_workers_remaining.store(num_threads);

        {
            std::lock_guard<std::mutex> lk(parallel_queue_mutex);
            parallel_queue_head = nullptr;
            parallel_queue_tail = nullptr;
            parallel_queue_count = 0;
            parallel_queue_cap = (uint64_t)num_threads * PARALLEL_DOWNLOAD_QUEUE_CHUNKS_PER_THREAD;
        }

        ParallelJob job;
        job.src = src;
        job.part_path = part;
        job.total_size = total_size;
        job.num_parts = (uint64_t)num_threads;
        job.part_size = part_size;
        job.total_landed = already;
        memcpy(job.landed, st.landed, sizeof(job.landed));
        job.error[0] = '\0';
        job.file = part_file;
        job.state_file = state_file;
        // Captured on the download thread, whose activity the part/writer
        // threads report into and which a cancel stops.
        job.activity_id = Activities::CurrentId();
        job.settings = req.settings;
        job.retries = retries;
        job.url_mode = req.url_mode;
        job.url_host = req.url_host;
        job.url_referer = req.url_referer;
        job.progress_fn = req.progress_fn;
        job.progress_arg = req.progress_arg;

        // One writer lands pieces as they arrive, in any order; one worker
        // per partition streams its range and publishes the pieces.
        Thread writer_thread;
        bool writer_ok = false;
        if (!R_FAILED(threadCreate(&writer_thread, ParallelWriterThread, &job,
                                   NULL, 0x100000, 0x3B, -2)))
        {
            writer_ok = !R_FAILED(threadStart(&writer_thread));
            if (!writer_ok)
                threadClose(&writer_thread);
        }

        if (!writer_ok)
        {
            // Without the writer nothing can be landed. Fall back to the
            // single-stream resumable download. The part file must go too:
            // pieces land out of order, so it is not a valid prefix for the
            // single-stream resume path.
            FS::Close(part_file);
            if (state_file >= 0)
                FS::Close(state_file);
            FS::Rm(state_path);
            FS::Rm(part);
            return DownloadFileParallelFallback(req, total_size, retries);
        }

        ParallelPartArg args[MAX_PARALLEL_DOWNLOAD_THREADS];
        Thread thread_ids[MAX_PARALLEL_DOWNLOAD_THREADS];
        int num_workers = 0;
        for (int i = 0; i < num_threads; i++)
        {
            args[i].job = &job;
            args[i].index = i;
            args[i].start = (uint64_t)i * part_size;
            args[i].end = MIN(args[i].start + part_size, total_size);
            args[i].resume_at = args[i].start + job.landed[i];

            // Claim the worker slot before the thread can run, so a worker
            // that fails to start is still accounted for.
            int res = threadCreate(&thread_ids[(size_t)num_workers], ParallelPartThread,
                                   &args[(size_t)i], NULL, 0x100000, 0x3B, -2);
            if (R_FAILED(res))
            {
                ParallelJobError(&job, "failed to start worker %d", i);
                parallel_workers_remaining.fetch_sub(1);
                std::lock_guard<std::mutex> lk(parallel_queue_mutex);
                parallel_queue_cv.notify_all();
                continue;
            }
            res = threadStart(&thread_ids[(size_t)num_workers]);
            if (R_FAILED(res))
            {
                threadClose(&thread_ids[(size_t)num_workers]);
                ParallelJobError(&job, "failed to start worker %d", i);
                parallel_workers_remaining.fetch_sub(1);
                std::lock_guard<std::mutex> lk(parallel_queue_mutex);
                parallel_queue_cv.notify_all();
                continue;
            }
            num_workers++;
        }

        // Workers stop once their partition is streamed or the job aborts;
        // the writer stops once every piece has landed, the job aborts, or no
        // worker is left to feed it.
        for (int i = 0; i < num_workers; i++)
        {
            threadWaitForExit(&thread_ids[(size_t)i]);
            threadClose(&thread_ids[(size_t)i]);
        }
        threadWaitForExit(&writer_thread);
        threadClose(&writer_thread);

        FS::Close(part_file);
        if (state_file >= 0)
            FS::Close(state_file);

        bool all_done = (job.total_landed == total_size) && !ParallelStopped(&job);

        if (all_done)
        {
            int ret = FS::Move(part, dest_path) ? 1 : 0;
            if (ret)
                FS::Rm(state_path);
            ClearRetryMessage();
            return ret;
        }

        // Keep the part file and state file so the next run can resume from
        // the first missing piece of each partition.
        if (job.error[0] != '\0')
            snprintf(parallel_error, sizeof(parallel_error), "%s", job.error);
        return 0;
    }

    // Parallel partitioned download: a second job waits for the first because
    // the pipeline state is global; the wait is cancellable.
    static int DownloadFileParallelLocked(const ParallelRequest &req)
    {
        const uint64_t pipeline_wait_id = Activities::CurrentId();
        while (!parallel_job_mutex.try_lock())
        {
            if (Activities::ShutdownRequested() || Activities::IsCancelled(pipeline_wait_id))
                return 0;
            svcSleepThread(250000000ull); // 250 ms
        }
        Activities::MessageCurrent("");

        int ret = DownloadFileParallelBody(req);
        parallel_job_mutex.unlock();
        return ret;
    }

    // Native UI: current site + browsing client, activity feed for progress.
    static int DownloadFileParallelCurrent(const char *src, const char *dest, uint64_t total_size)
    {
        ParallelRequest req;
        req.settings = remote_settings;
        req.client = RemotePool::CurrentClient();
        req.src = src;
        req.dest = dest;
        req.total_size = total_size;
        req.num_threads = remote_settings->parallel_download_threads;
        req.retries = remote_settings->transfer_retries;
        req.progress_fn = nullptr;
        req.progress_arg = nullptr;
        req.url_mode = false;
        return DownloadFileParallelLocked(req);
    }

    // Web server: explicit site snapshot + pooled client, progress hook.
    int DownloadFileParallel(const RemoteSettings *settings, RemoteClient *client, const char *src,
                             const char *dest, uint64_t total_size, ParallelProgressFn progress_fn, void *progress_arg)
    {
        ParallelRequest req;
        req.settings = settings;
        req.client = client;
        req.src = src;
        req.dest = dest;
        req.total_size = total_size;
        req.num_threads = settings->parallel_download_threads;
        req.retries = settings->transfer_retries;
        req.progress_fn = progress_fn;
        req.progress_arg = progress_arg;
        req.url_mode = false;
        return DownloadFileParallelLocked(req);
    }

    // Web download_url jobs: a resolved plain URL, own connection per worker.
    int DownloadFileParallelUrl(const char *host, const char *referer, const char *src, const char *dest,
                                uint64_t total_size, int num_threads, int retries,
                                ParallelProgressFn progress_fn, void *progress_arg)
    {
        ParallelRequest req;
        req.settings = nullptr;
        req.client = nullptr;
        req.src = src;
        req.dest = dest;
        req.total_size = total_size;
        req.num_threads = num_threads;
        req.retries = retries;
        req.progress_fn = progress_fn;
        req.progress_arg = progress_arg;
        req.url_mode = true;
        req.url_host = host != nullptr ? host : "";
        req.url_referer = referer != nullptr ? referer : "";
        return DownloadFileParallelLocked(req);
    }

    // Uploads through "<dest>.part" and resumes from the remote temporary
    // file's current size when the client supports offset writes. The partial
    // remote file is kept on failure.
    static int UploadFileResumable(const char *src, const char *dest, uint64_t total_size)
    {
        RemoteClient *client = RemotePool::CurrentClient();
        std::string part = PartialPath(dest);
        int attempts = remote_settings->transfer_retries + 1;
        ClearRetryMessage();

        for (int attempt = 0; attempt < attempts; attempt++)
        {
            if (Activities::Stopped())
                return 0;

            uint64_t remote_size = 0;
            uint64_t offset = client->Size(part, &remote_size) ? remote_size : 0;
            if (offset > total_size)
            {
                client->Delete(part);
                offset = 0;
            }

            if (offset < total_size)
            {
                int ret = client->Put(src, part, offset);
                if (ret < 0)
                {
                    // The client rejected resuming (e.g. WebDAV PATCH is not
                    // supported). Do not retry the same unsupported operation.
                    ClearRetryMessage();
                    return 0;
                }

                uint64_t after = 0;
                bool after_ok = client->Size(part, &after);
                if ((after_ok && after == total_size) || (ret && !after_ok))
                    offset = total_size;
            }

            if (offset == total_size)
            {
                if (client->Rename(part, dest))
                {
                    ClearRetryMessage();
                    return 1;
                }
                // Some servers refuse to replace an existing destination.
                // Only remove it when the rename actually needs that.
                if (client->FileExists(dest))
                {
                    client->Delete(dest);
                    if (client->Rename(part, dest))
                    {
                        ClearRetryMessage();
                        return 1;
                    }
                }
            }

            if (Activities::Stopped())
                return 0;

            if (attempt + 1 < attempts)
            {
                SetRetryMessage(attempt + 1, remote_settings->transfer_retries);
                SleepUnlessStopped(1000000);
            }
        }

        return 0;
    }

    int UploadFile(const char *src, const char *dest)
    {
        int ret;
        int64_t filesize;
        ClearRetryMessage();
        if (!RemotePool::CurrentClient()->Ping())
        {
            RemotePool::CurrentClient()->Quit();
            sprintf(status_message, "%s", lang_strings[STR_CONNECTION_CLOSE_ERR_MSG]);
            return 0;
        }

        int overwrite = Activities::OverwriteType();
        if (overwrite == OVERWRITE_PROMPT && RemotePool::CurrentClient()->FileExists(dest))
        {
            PromptOverwrite(dest);
        }
        else if (overwrite == OVERWRITE_NONE && RemotePool::CurrentClient()->FileExists(dest))
        {
            confirm_state = CONFIRM_NO;
        }
        else
        {
            confirm_state = CONFIRM_YES;
        }

        if (confirm_state == CONFIRM_YES)
        {
            int64_t local_size = FS::GetSize(src);
            if (local_size > (int64_t)remote_settings->resume_file_size &&
                RemotePool::CurrentClient()->SupportsResumeUpload(dest))
                return UploadFileResumable(src, dest, (uint64_t)local_size);

            return RemotePool::CurrentClient()->Put(src, dest);
        }

        return 1;
    }

    int Upload(const DirEntry &src, const char *dest)
    {
        if (Activities::Stopped())
            return 1;

        int ret;
        if (src.isDir)
        {
            int err;
            std::vector<DirEntry> entries = FS::ListDir(src.path, &err);
            RemotePool::CurrentClient()->Mkdir(dest);
            for (int i = 0; i < entries.size(); i++)
            {
                if (Activities::Stopped())
                    return 1;

                int path_length = strlen(dest) + entries[i].name.size() + 2;
                char *new_path = (char *)malloc(path_length);
                snprintf(new_path, path_length, "%s%s%s", dest, FS::hasEndSlash(dest) ? "" : "/", entries[i].name.c_str());

                if (entries[i].isDir)
                {
                    if (entries[i].name == "..")
                        continue;

                    RemotePool::CurrentClient()->Mkdir(new_path);
                    ret = Upload(entries[i], new_path);
                    if (ret <= 0)
                    {
                        free(new_path);
                        return ret;
                    }
                }
                else
                {
                    Activities::ItemCurrent(entries[i].path);
                    ret = UploadFile(entries[i].path.c_str(), new_path);
                    if (ret <= 0)
                    {
                        snprintf(status_message, 1023, "%s %s", lang_strings[STR_FAIL_UPLOAD_MSG], entries[i].path.c_str());
                        free(new_path);
                        return ret;
                    }
                }
                free(new_path);
            }
        }
        else
        {
            int path_length = strlen(dest) + src.name.size() + 2;
            char *new_path = (char *)malloc(path_length);
            snprintf(new_path, path_length, "%s%s%s", dest, FS::hasEndSlash(dest) ? "" : "/", src.name.c_str());
            Activities::ItemCurrent(src.name);
            ret = UploadFile(src.path.c_str(), new_path);
            if (ret <= 0)
            {
                free(new_path);
                snprintf(status_message, 1023, "%s %s", lang_strings[STR_FAIL_UPLOAD_MSG], src.name.c_str());
                return 0;
            }
            free(new_path);
        }
        return 1;
    }

    void UploadFilesThread(void *argp)
    {
        JobThread<TransferJob> *op = static_cast<JobThread<TransferJob> *>(argp);
        Activities::Guard activity(ACTIVITY_UPLOAD, STR_UPLOADING, ACTIVITY_NATIVE, ACTIVITY_REMOTE);
        std::vector<DirEntry> files = op->job.files;
        std::string target = op->job.target;

        ThreadClient thread_client;
        if (thread_client.held == nullptr)
        {
            snprintf(status_message, 1023, "%s", lang_strings[STR_CONNECTION_CLOSE_ERR_MSG]);
            Windows::SetModalMode(false);
            return;
        }

        for (std::vector<DirEntry>::iterator it = files.begin(); it != files.end(); ++it)
        {
            if (Activities::Stopped())
                break;

            if (it->isDir)
            {
                char new_dir[512];
                sprintf(new_dir, "%s%s%s", target.c_str(), FS::hasEndSlash(target.c_str()) ? "" : "/", it->name.c_str());
                Upload(*it, new_dir);
            }
            else
            {
                Upload(*it, target.c_str());
            }
        }
        multi_selected_local_files.clear();
        Windows::SetModalMode(false);
        selected_action = ACTION_REFRESH_REMOTE_FILES;
        return;
    }

    void UploadFiles()
    {
        JobThread<TransferJob> *op = new JobThread<TransferJob>();
        if (multi_selected_local_files.size() > 0)
            std::copy(multi_selected_local_files.begin(), multi_selected_local_files.end(), std::back_inserter(op->job.files));
        else
            op->job.files.push_back(selected_local_file);
        op->job.target = remote_directory;

        if (!StartJobThread(op, UploadFilesThread))
        {
            delete op;
            multi_selected_local_files.clear();
            Windows::SetModalMode(false);
            selected_action = ACTION_REFRESH_REMOTE_FILES;
        }
    }

    int DownloadFile(const char *src, const char *dest)
    {
        int ret;
        ClearRetryMessage();
        parallel_error[0] = '\0';
        uint64_t total_size = 0;
        ret = RemotePool::CurrentClient()->Size(src, &total_size);
        if (ret == 0)
        {
            RemotePool::CurrentClient()->Quit();
            snprintf(status_message, 1023, "%s", lang_strings[STR_CONNECTION_CLOSE_ERR_MSG]);
            return ret;
        }

        int overwrite = Activities::OverwriteType();
        if (overwrite == OVERWRITE_PROMPT && FS::FileExists(dest))
        {
            PromptOverwrite(dest);
        }
        else if (overwrite == OVERWRITE_NONE && FS::FileExists(dest))
        {
            confirm_state = CONFIRM_NO;
        }
        else
        {
            confirm_state = CONFIRM_YES;
        }

        if (confirm_state == CONFIRM_YES)
        {
            if (total_size > (uint64_t)remote_settings->resume_file_size && total_size > 0 &&
                RemotePool::CurrentClient()->SupportsRange(src))
            {
                if (remote_settings->parallel_download_threads > 1)
                    return DownloadFileParallelCurrent(src, dest, total_size);
                return DownloadFileResumableCurrent(src, dest, total_size);
            }
            return RemotePool::CurrentClient()->Get(dest, src);
        }

        return 1;
    }

    int Download(const DirEntry &src, const char *dest)
    {
        if (Activities::Stopped())
            return 1;

        int ret;
        if (src.isDir)
        {
            int err;
            std::vector<DirEntry> entries = RemotePool::CurrentClient()->ListDir(src.path);
            FS::MkDirs(dest);
            for (int i = 0; i < entries.size(); i++)
            {
                if (Activities::Stopped())
                    return 1;

                int path_length = strlen(dest) + entries[i].name.size() + 2;
                char *new_path = (char *)malloc(path_length);
                snprintf(new_path, path_length, "%s%s%s", dest, FS::hasEndSlash(dest) ? "" : "/", entries[i].name.c_str());

                if (entries[i].isDir)
                {
                    if (entries[i].name == "..")
                        continue;

                    FS::MkDirs(new_path);
                    ret = Download(entries[i], new_path);
                    if (ret <= 0)
                    {
                        free(new_path);
                        return ret;
                    }
                }
                else
                {
                    Activities::ItemCurrent(entries[i].path);
                    ret = DownloadFile(entries[i].path.c_str(), new_path);
                    if (ret <= 0)
                    {
                        if (parallel_error[0] != '\0')
                            snprintf(status_message, 1023, "%s %s - %s", lang_strings[STR_FAIL_DOWNLOAD_MSG], entries[i].path.c_str(), parallel_error);
                        else
                            snprintf(status_message, 1023, "%s %s", lang_strings[STR_FAIL_DOWNLOAD_MSG], entries[i].path.c_str());
                        free(new_path);
                        return ret;
                    }
                }
                free(new_path);
            }
        }
        else
        {
            int path_length = strlen(dest) + src.name.size() + 2;
            char *new_path = (char *)malloc(path_length);
            snprintf(new_path, path_length, "%s%s%s", dest, FS::hasEndSlash(dest) ? "" : "/", src.name.c_str());
            Activities::ItemCurrent(src.path);
            ret = DownloadFile(src.path.c_str(), new_path);
            if (ret <= 0)
            {
                free(new_path);
                if (parallel_error[0] != '\0')
                    snprintf(status_message, 1023, "%s %s - %s", lang_strings[STR_FAIL_DOWNLOAD_MSG], src.path.c_str(), parallel_error);
                else
                    snprintf(status_message, 1023, "%s %s", lang_strings[STR_FAIL_DOWNLOAD_MSG], src.path.c_str());
                return 0;
            }
            free(new_path);
        }
        return 1;
    }

    void DownloadFilesThread(void *argp)
    {
        JobThread<TransferJob> *op = static_cast<JobThread<TransferJob> *>(argp);
        Activities::Guard activity(ACTIVITY_DOWNLOAD, STR_DOWNLOADING, ACTIVITY_NATIVE, ACTIVITY_REMOTE);
        std::vector<DirEntry> files = op->job.files;
        std::string target = op->job.target;

        ThreadClient thread_client;
        if (thread_client.held == nullptr)
        {
            snprintf(status_message, 1023, "%s", lang_strings[STR_CONNECTION_CLOSE_ERR_MSG]);
            Windows::SetModalMode(false);
            return;
        }

        for (std::vector<DirEntry>::iterator it = files.begin(); it != files.end(); ++it)
        {
            if (Activities::Stopped())
                break;

            Activities::ItemCurrent(it->path);
            if (it->isDir)
            {
                char new_dir[512];
                sprintf(new_dir, "%s%s%s", target.c_str(), FS::hasEndSlash(target.c_str()) ? "" : "/", it->name.c_str());
                Download(*it, new_dir);
            }
            else
            {
                Download(*it, target.c_str());
            }
        }
        multi_selected_remote_files.clear();
        Windows::SetModalMode(false);
        selected_action = ACTION_REFRESH_LOCAL_FILES;
        return;
    }

    void DownloadFiles()
    {
        sprintf(status_message, "%s", "");
        JobThread<TransferJob> *op = new JobThread<TransferJob>();
        if (multi_selected_remote_files.size() > 0)
            std::copy(multi_selected_remote_files.begin(), multi_selected_remote_files.end(), std::back_inserter(op->job.files));
        else
            op->job.files.push_back(selected_remote_file);
        op->job.target = local_directory;

        if (!StartJobThread(op, DownloadFilesThread))
        {
            delete op;
            multi_selected_remote_files.clear();
            Windows::SetModalMode(false);
            selected_action = ACTION_REFRESH_LOCAL_FILES;
        }
    }

    void KeepAliveThread(void *argp)
    {
        long idle;
        while (true)
        {
            if (RemotePool::CurrentClient() != nullptr && RemotePool::CurrentClient()->clientType() == CLIENT_TYPE_FTP)
            {
                FtpClient *ftpclient = (FtpClient *)RemotePool::CurrentClient();
                idle = ftpclient->GetIdleTime();
                if (idle > 60000000)
                {
                    if (!ftpclient->Noop())
                    {
                        ftpclient->Quit();
                        snprintf(status_message, 1023, lang_strings[STR_REMOTE_TERM_CONN_MSG]);
                        return;
                    }
                }
                svcSleepThread(5000000000ull);
            }
            else
                return;
        }
    }

    void ExtractZipThread(void *argp)
    {
        JobThread<ArchiveJob> *op = static_cast<JobThread<ArchiveJob> *>(argp);
        Activities::Guard activity(ACTIVITY_EXTRACT, STR_EXTRACTING, ACTIVITY_NATIVE, ACTIVITY_LOCAL);
        std::vector<DirEntry> files = op->job.files;
        std::string target = op->job.target;

        FS::MkDirs(target.c_str());

        for (std::vector<DirEntry>::iterator it = files.begin(); it != files.end(); ++it)
        {
            if (Activities::Stopped())
                break;
            if (!it->isDir)
            {
                Activities::ItemCurrent("\"" + it->path + "\" to \"" + target + "\"");
                int ret = ZipUtil::Extract(*it, target.c_str(), nullptr, ConfirmExtractOverwrite);
                if (ret == 0)
                {
                    sprintf(status_message, "%s %s", lang_strings[STR_FAILED_TO_EXTRACT], it->name.c_str());
                    svcSleepThread(100000000ull);
                }
            }
        }
        multi_selected_local_files.clear();
        Windows::SetModalMode(false);
        selected_action = ACTION_REFRESH_LOCAL_FILES;
        return NULL;
    }

    void ExtractLocalZips()
    {
        sprintf(status_message, "%s", "");
        JobThread<ArchiveJob> *op = new JobThread<ArchiveJob>();
        if (multi_selected_local_files.size() > 0)
            std::copy(multi_selected_local_files.begin(), multi_selected_local_files.end(), std::back_inserter(op->job.files));
        else
            op->job.files.push_back(selected_local_file);
        op->job.target = extract_zip_folder;

        if (!StartJobThread(op, ExtractZipThread))
        {
            delete op;
            multi_selected_local_files.clear();
            Windows::SetModalMode(false);
        }
    }

    void ExtractRemoteZipThread(void *argp)
    {
        JobThread<ArchiveJob> *op = static_cast<JobThread<ArchiveJob> *>(argp);
        Activities::Guard activity(ACTIVITY_EXTRACT, STR_EXTRACTING, ACTIVITY_NATIVE, ACTIVITY_REMOTE);
        std::vector<DirEntry> files = op->job.files;
        std::string target = op->job.target;

        ThreadClient thread_client;
        if (thread_client.held == nullptr)
        {
            snprintf(status_message, 1023, "%s", lang_strings[STR_CONNECTION_CLOSE_ERR_MSG]);
            Windows::SetModalMode(false);
            return;
        }
        FS::MkDirs(target.c_str());

        for (std::vector<DirEntry>::iterator it = files.begin(); it != files.end(); ++it)
        {
            if (Activities::Stopped())
                break;
            if (!it->isDir)
            {
                Activities::ItemCurrent("\"" + it->path + "\" to \"" + target + "\"");
                int ret = ZipUtil::Extract(*it, target.c_str(), RemotePool::CurrentClient(), ConfirmExtractOverwrite);
                if (ret == 0)
                {
                    sprintf(status_message, "%s %s", lang_strings[STR_FAILED_TO_EXTRACT], it->name.c_str());
                    svcSleepThread(100000000ull);
                }
            }
        }
        multi_selected_remote_files.clear();
        Windows::SetModalMode(false);
        selected_action = ACTION_REFRESH_LOCAL_FILES;
        return;
    }

    void ExtractRemoteZips()
    {
        sprintf(status_message, "%s", "");
        JobThread<ArchiveJob> *op = new JobThread<ArchiveJob>();
        if (multi_selected_remote_files.size() > 0)
            std::copy(multi_selected_remote_files.begin(), multi_selected_remote_files.end(), std::back_inserter(op->job.files));
        else
            op->job.files.push_back(selected_remote_file);
        op->job.target = extract_zip_folder;

        if (!StartJobThread(op, ExtractRemoteZipThread))
        {
            delete op;
            multi_selected_remote_files.clear();
            Windows::SetModalMode(false);
        }
    }

    void MakeZipThread(void *argp)
    {
        JobThread<ArchiveJob> *op = static_cast<JobThread<ArchiveJob> *>(argp);
        Activities::Guard activity(ACTIVITY_COMPRESS, STR_COMPRESSING, ACTIVITY_NATIVE, ACTIVITY_LOCAL);
        std::vector<DirEntry> files = op->job.files;
        std::string target = op->job.target;

        int res;
        struct archive *a = archive_write_new();

        if (a != NULL)
        {
            archive_write_set_format_zip(a);
            res = archive_write_open_filename(a, target.c_str());
            if (res < ARCHIVE_OK)
            {
                sprintf(status_message, "%s", "archive_write_open_filename failed");
                goto finish;
            }

            for (std::vector<DirEntry>::iterator it = files.begin(); it != files.end(); ++it)
            {
                if (Activities::Stopped())
                    break;

                Activities::ItemCurrent(it->path);
                if (it->path != it->directory && it->path.size() > it->directory.size())
                    res = ZipUtil::ZipAddPath(a, it->path, it->directory.size() + 1);
                else
                    res = -1;

                if (res <= 0)
                {
                    sprintf(status_message, "%s", lang_strings[STR_ERROR_CREATE_ZIP]);
                    svcSleepThread(1000000000ull);
                    goto finish;
                }
            }
        }
        else
        {
            sprintf(status_message, "%s", lang_strings[STR_ERROR_CREATE_ZIP]);
        }

    finish:
        if (a != nullptr)
            archive_write_free(a);
        multi_selected_local_files.clear();
        Windows::SetModalMode(false);
        selected_action = ACTION_REFRESH_LOCAL_FILES;
        return NULL;
    }

    void MakeLocalZip()
    {
        sprintf(status_message, "%s", "");

        JobThread<ArchiveJob> *op = new JobThread<ArchiveJob>();
        if (multi_selected_local_files.size() > 0)
            std::copy(multi_selected_local_files.begin(), multi_selected_local_files.end(), std::back_inserter(op->job.files));
        else
            op->job.files.push_back(selected_local_file);
        op->job.target = zip_file_path;

        if (!StartJobThread(op, MakeZipThread))
        {
            delete op;
            multi_selected_local_files.clear();
            Windows::SetModalMode(false);
        }
    }

    RemoteClient *CreateRemoteClient(RemoteSettings *settings)
    {
        if (strncmp(settings->server, "webdavs://", 10) == 0 || strncmp(settings->server, "webdav://", 9) == 0)
            return new WebDAVClient();

        if (strncmp(settings->server, "https://", 8) == 0 || strncmp(settings->server, "http://", 7) == 0)
        {
            if (strcmp(settings->http_server_type, HTTP_SERVER_APACHE) == 0)
                return new ApacheClient();
            if (strcmp(settings->http_server_type, HTTP_SERVER_MS_IIS) == 0)
                return new IISClient();
            if (strcmp(settings->http_server_type, HTTP_SERVER_NGINX) == 0)
                return new NginxClient();
            if (strcmp(settings->http_server_type, HTTP_SERVER_NPX_SERVE) == 0)
                return new NpxServeClient();
            if (strcmp(settings->http_server_type, HTTP_SERVER_RCLONE) == 0)
                return new RCloneClient();
            if (strcmp(settings->http_server_type, HTTP_SERVER_ARCHIVEORG) == 0)
                return new ArchiveOrgClient();
            if (strcmp(settings->http_server_type, HTTP_SERVER_MYRIENT) == 0)
                return new MyrientClient();
            if (strcmp(settings->http_server_type, HTTP_SERVER_GITHUB) == 0)
                return new GithubClient();
            return nullptr;
        }

        if (strncmp(settings->server, "smb://", 6) == 0)
            return new SmbClient();

        if (strncmp(settings->server, "ftp://", 6) == 0)
        {
            FtpClient *client = new FtpClient();
            client->SetConnmode(FtpClient::pasv);
            client->SetCallbackBytes(256000);
            client->SetCallbackXferFunction(FtpCallback);
            // The callback reports through this client instance, so concurrent
            // transfers on pooled connections cannot overwrite each other.
            client->SetCallbackArg(client);
            return client;
        }

        return nullptr;
    }

    void Connect()
    {
        CONFIG::SaveConfig();

        // Drop any idle pooled sessions and the previous browsing client before
        // opening the new site.
        RemotePool::Clear();
        if (remoteclient != nullptr)
        {
            remoteclient->Quit();
            delete remoteclient;
            remoteclient = nullptr;
        }

        remoteclient = CreateRemoteClient(remote_settings);
        if (remoteclient == nullptr)
        {
            snprintf(status_message, 1023, "%s", lang_strings[STR_PROTOCOL_NOT_SUPPORTED]);
            selected_action = ACTION_NONE;
            return;
        }

        if (remoteclient->Connect(remote_settings->server, remote_settings->username, remote_settings->password))
        {
            RefreshRemoteFiles(false);
            snprintf(status_message, 1023, "%s", remoteclient->LastResponse());

            if (remoteclient->clientType() == CLIENT_TYPE_FTP)
            {
                ReapKeepAliveThread();
                if (!ftp_keep_alive_spawned &&
                    !R_FAILED(threadCreate(&ftp_keep_alive_thid, KeepAliveThread, NULL, NULL, 0x10000, 0x3B, -2)))
                {
                    if (!R_FAILED(threadStart(&ftp_keep_alive_thid)))
                        ftp_keep_alive_spawned = true;
                    else
                        threadClose(&ftp_keep_alive_thid);
                }
            }
        }
        else
        {
            snprintf(status_message, 1023, "%s", lang_strings[STR_FAIL_TIMEOUT_MSG]);
            if (remoteclient != nullptr)
            {
                remoteclient->Quit();
                delete remoteclient;
                remoteclient = nullptr;
            }
        }
        if (selected_action != ACTION_APPLY_REMOTE_NATIVE_FILTER)
            selected_action = ACTION_NONE;
    }

    void Disconnect()
    {
        RemotePool::Clear();
        if (remoteclient != nullptr)
        {
            remoteclient->Quit();
            delete remoteclient;
            remoteclient = nullptr;
            multi_selected_remote_files.clear();
            remote_files.clear();
            sprintf(remote_directory, "/");
            snprintf(status_message, 1023, "");
        }
    }

    void SelectAllLocalFiles()
    {
        for (int i = 0; i < local_files.size(); i++)
        {
            if (local_files[i].name != "..")
                multi_selected_local_files.insert(local_files[i]);
        }
    }

    void SelectAllRemoteFiles()
    {
        for (int i = 0; i < remote_files.size(); i++)
        {
            if (remote_files[i].name != "..")
                multi_selected_remote_files.insert(remote_files[i]);
        }
    }

    int CopyOrMoveLocalFile(const char *src, const char *dest, bool isCopy)
    {
        int ret;
        int overwrite = Activities::OverwriteType();
        if (overwrite == OVERWRITE_PROMPT && FS::FileExists(dest))
        {
            PromptOverwrite(dest);
        }
        else if (overwrite == OVERWRITE_NONE && FS::FileExists(dest))
        {
            confirm_state = CONFIRM_NO;
        }
        else
        {
            confirm_state = CONFIRM_YES;
        }

        if (confirm_state == CONFIRM_YES)
        {
            if (isCopy)
                return FS::Copy(src, dest);
            else
                return FS::Move(src, dest);
        }

        return 1;
    }

    int CopyOrMove(const DirEntry &src, const char *dest, bool isCopy)
    {
        if (Activities::Stopped())
            return 1;

        int ret;
        if (src.isDir)
        {
            int err;
            if (!isCopy && !FS::FolderExists(dest))
            {
                errno = 0;
                int ret = rename(src.path.c_str(), dest);
                if (ret != 0 && errno != EXDEV && errno != EEXIST)
                {
                    return 0;
                }
            }

            std::vector<DirEntry> entries = FS::ListDir(src.path, &err);
            FS::MkDirs(dest);
            for (int i = 0; i < entries.size(); i++)
            {
                if (Activities::Stopped())
                    return 1;

                int path_length = strlen(dest) + entries[i].name.size() + 2;
                char *new_path = (char *)malloc(path_length);
                snprintf(new_path, path_length, "%s%s%s", dest, FS::hasEndSlash(dest) ? "" : "/", entries[i].name.c_str());

                if (entries[i].isDir)
                {
                    if (entries[i].name == "..")
                    {
                        free(new_path);
                        continue;
                    }

                    ret = CopyOrMove(entries[i], new_path, isCopy);
                    if (ret <= 0)
                    {
                        free(new_path);
                        return ret;
                    }
                }
                else
                {
                    Activities::ItemCurrent(entries[i].path);
                    ret = CopyOrMoveLocalFile(entries[i].path.c_str(), new_path, isCopy);
                    if (ret <= 0)
                    {
                        snprintf(status_message, 1023, "%s %s", isCopy ? lang_strings[STR_FAIL_COPY_MSG] : lang_strings[STR_FAIL_MOVE_MSG], entries[i].path.c_str());
                        free(new_path);
                        return ret;
                    }
                }
                free(new_path);
            }

            if (!isCopy && FS::FolderExists(src.path))
            {
                FS::RmDir(src.path);
            }
        }
        else
        {
            int path_length = strlen(dest) + src.name.size() + 2;
            char *new_path = (char *)malloc(path_length);
            snprintf(new_path, path_length, "%s%s%s", dest, FS::hasEndSlash(dest) ? "" : "/", src.name.c_str());
            Activities::ItemCurrent(src.name);
            ret = CopyOrMoveLocalFile(src.path.c_str(), new_path, isCopy);
            if (ret <= 0)
            {
                free(new_path);
                snprintf(status_message, 1023, "%s %s", isCopy ? lang_strings[STR_FAIL_COPY_MSG] : lang_strings[STR_FAIL_MOVE_MSG], src.name.c_str());
                return 0;
            }
            free(new_path);
        }
        return 1;
    }

    static bool LocalPathExists(const std::string &path)
    {
        return FS::FileExists(path.c_str()) || FS::FolderExists(path.c_str());
    }

    // Copying an item into its own directory must not overwrite the source.
    // Like the ps4 client, create "name (2).ext", "name (3).ext", ...
    static std::string UniqueLocalName(const std::string &dir, const std::string &name)
    {
        std::string sep = FS::hasEndSlash(dir.c_str()) ? "" : "/";
        if (!LocalPathExists(dir + sep + name))
            return name;

        size_t dot = name.find_last_of('.');
        std::string base = (dot == std::string::npos || dot == 0) ? name : name.substr(0, dot);
        std::string ext = (dot == std::string::npos || dot == 0) ? "" : name.substr(dot);

        for (int index = 2; index < 10000; index++)
        {
            char candidate[512];
            snprintf(candidate, sizeof(candidate), "%s (%d)%s", base.c_str(), index, ext.c_str());
            if (!LocalPathExists(dir + sep + candidate))
                return std::string(candidate);
        }

        return name;
    }

    void MoveLocalFilesThread(void *argp)
    {
        JobThread<TransferJob> *op = static_cast<JobThread<TransferJob> *>(argp);
        Activities::Guard activity(ACTIVITY_MOVE, STR_MOVING, ACTIVITY_NATIVE, ACTIVITY_LOCAL);
        std::vector<DirEntry> files = op->job.files;
        std::string target = op->job.target;

        for (std::vector<DirEntry>::iterator it = files.begin(); it != files.end(); ++it)
        {
            if (Activities::Stopped())
                break;

            if (it->directory == target)
                continue;

            if (it->isDir)
            {
                if (target.compare(0, it->path.size(), it->path) == 0)
                {
                    snprintf(status_message, 1023, "%s", lang_strings[STR_CANT_MOVE_TO_SUBDIR_MSG]);
                    continue;
                }
                char new_dir[512];
                sprintf(new_dir, "%s%s%s", target.c_str(), FS::hasEndSlash(target.c_str()) ? "" : "/", it->name.c_str());
                CopyOrMove(*it, new_dir, false);
            }
            else
            {
                CopyOrMove(*it, target.c_str(), false);
            }
        }
        local_paste_files.clear();
        Windows::SetModalMode(false);
        selected_action = ACTION_REFRESH_LOCAL_FILES;
        return;
    }

    void MoveLocalFiles()
    {
        snprintf(status_message, 1023, "%s", "");
        JobThread<TransferJob> *op = new JobThread<TransferJob>();
        op->job.files.assign(local_paste_files.begin(), local_paste_files.end());
        op->job.target = local_directory;

        if (!StartJobThread(op, MoveLocalFilesThread))
        {
            delete op;
            local_paste_files.clear();
            Windows::SetModalMode(false);
        }
    }

    void CopyLocalFilesThread(void *argp)
    {
        JobThread<TransferJob> *op = static_cast<JobThread<TransferJob> *>(argp);
        Activities::Guard activity(ACTIVITY_COPY, STR_COPYING, ACTIVITY_NATIVE, ACTIVITY_LOCAL);
        std::vector<DirEntry> files = op->job.files;
        std::string target = op->job.target;

        for (std::vector<DirEntry>::iterator it = files.begin(); it != files.end(); ++it)
        {
            if (Activities::Stopped())
                break;

            bool same_folder = (it->directory == target);
            std::string dest_name = it->name;
            if (same_folder)
                dest_name = UniqueLocalName(target, it->name);

            std::string new_path = target +
                                   (FS::hasEndSlash(target.c_str()) ? "" : "/") + dest_name;

            if (it->isDir)
            {
                if (!same_folder && target.compare(0, it->path.size(), it->path) == 0)
                {
                    snprintf(status_message, 1023, "%s", lang_strings[STR_CANT_COPY_TO_SUBDIR_MSG]);
                    continue;
                }
                CopyOrMove(*it, new_path.c_str(), true);
            }
            else if (same_folder)
            {
                CopyOrMoveLocalFile(it->path.c_str(), new_path.c_str(), true);
            }
            else
            {
                CopyOrMove(*it, target.c_str(), true);
            }
        }
        local_paste_files.clear();
        Windows::SetModalMode(false);
        selected_action = ACTION_REFRESH_LOCAL_FILES;
        return;
    }

    void CopyLocalFiles()
    {
        snprintf(status_message, 1023, "%s", "");
        JobThread<TransferJob> *op = new JobThread<TransferJob>();
        op->job.files.assign(local_paste_files.begin(), local_paste_files.end());
        op->job.target = local_directory;

        if (!StartJobThread(op, CopyLocalFilesThread))
        {
            delete op;
            local_paste_files.clear();
            Windows::SetModalMode(false);
        }
    }

    int CopyOrMoveRemoteFile(const std::string &src, const std::string &dest, bool isCopy)
    {
        int ret;
        int overwrite = Activities::OverwriteType();
        if (overwrite == OVERWRITE_PROMPT && RemotePool::CurrentClient()->FileExists(dest))
        {
            PromptOverwrite(dest);
        }
        else if (overwrite == OVERWRITE_NONE && RemotePool::CurrentClient()->FileExists(dest))
        {
            confirm_state = CONFIRM_NO;
        }
        else
        {
            confirm_state = CONFIRM_YES;
        }

        if (confirm_state == CONFIRM_YES)
        {
            if (isCopy)
                return RemotePool::CurrentClient()->Copy(src, dest);
            else
                return RemotePool::CurrentClient()->Move(src, dest);
        }

        return 1;
    }

    void MoveRemoteFilesThread(void *argp)
    {
        JobThread<TransferJob> *op = static_cast<JobThread<TransferJob> *>(argp);
        Activities::Guard activity(ACTIVITY_MOVE, STR_MOVING, ACTIVITY_NATIVE, ACTIVITY_REMOTE);
        std::vector<DirEntry> files = op->job.files;
        std::string target = op->job.target;

        ThreadClient thread_client;
        if (thread_client.held == nullptr)
        {
            snprintf(status_message, 1023, "%s", lang_strings[STR_CONNECTION_CLOSE_ERR_MSG]);
            Windows::SetModalMode(false);
            return;
        }
        for (std::vector<DirEntry>::iterator it = files.begin(); it != files.end(); ++it)
        {
            if (Activities::Stopped())
                break;

            if (it->directory == target)
                continue;

            char new_path[1024];
            sprintf(new_path, "%s%s%s", target.c_str(), FS::hasEndSlash(target.c_str()) ? "" : "/", it->name.c_str());
            if (it->isDir)
            {
                if (target.compare(0, it->path.size(), it->path) == 0)
                {
                    snprintf(status_message, 1023, "%s", lang_strings[STR_CANT_MOVE_TO_SUBDIR_MSG]);
                    continue;
                }
            }

            Activities::ItemCurrent(it->path);
            int res = CopyOrMoveRemoteFile(it->path, new_path, false);
            if (res == 0)
                snprintf(status_message, 1023, "%s - %s", it->name.c_str(), lang_strings[STR_FAIL_COPY_MSG]);
        }
        remote_paste_files.clear();
        Windows::SetModalMode(false);
        selected_action = ACTION_REFRESH_REMOTE_FILES;
        return;
    }

    void MoveRemoteFiles()
    {
        snprintf(status_message, 1023, "%s", "");
        JobThread<TransferJob> *op = new JobThread<TransferJob>();
        op->job.files.assign(remote_paste_files.begin(), remote_paste_files.end());
        op->job.target = remote_directory;

        if (!StartJobThread(op, MoveRemoteFilesThread))
        {
            delete op;
            remote_paste_files.clear();
            Windows::SetModalMode(false);
        }
    }

    int CopyRemotePath(const DirEntry &src, const char *dest)
    {
        if (Activities::Stopped())
            return 1;

        int ret;
        if (src.isDir)
        {
            int err;
            std::vector<DirEntry> entries = RemotePool::CurrentClient()->ListDir(src.path);
            RemotePool::CurrentClient()->Mkdir(dest);
            for (int i = 0; i < entries.size(); i++)
            {
                if (Activities::Stopped())
                    return 1;

                int path_length = strlen(dest) + entries[i].name.size() + 2;
                char *new_path = (char *)malloc(path_length);
                snprintf(new_path, path_length, "%s%s%s", dest, FS::hasEndSlash(dest) ? "" : "/", entries[i].name.c_str());

                if (entries[i].isDir)
                {
                    if (entries[i].name == "..")
                        continue;

                    RemotePool::CurrentClient()->Mkdir(new_path);
                    ret = CopyRemotePath(entries[i], new_path);
                    if (ret <= 0)
                    {
                        free(new_path);
                        return ret;
                    }
                }
                else
                {
                    Activities::ItemCurrent(entries[i].path);
                    ret = CopyOrMoveRemoteFile(entries[i].path, new_path, true);
                    if (ret <= 0)
                    {
                        snprintf(status_message, 1023, "%s %s", lang_strings[STR_FAIL_COPY_MSG], entries[i].path.c_str());
                        free(new_path);
                        return ret;
                    }
                }
                free(new_path);
            }
        }
        else
        {
            int path_length = strlen(dest) + src.name.size() + 2;
            char *new_path = (char *)malloc(path_length);
            snprintf(new_path, path_length, "%s%s%s", dest, FS::hasEndSlash(dest) ? "" : "/", src.name.c_str());
            Activities::ItemCurrent(src.name);
            ret = CopyOrMoveRemoteFile(src.path, new_path, true);
            if (ret <= 0)
            {
                free(new_path);
                snprintf(status_message, 1023, "%s %s", lang_strings[STR_FAIL_COPY_MSG], src.name.c_str());
                return 0;
            }
            free(new_path);
        }
        return 1;
    }

    void CopyRemoteFilesThread(void *argp)
    {
        JobThread<TransferJob> *op = static_cast<JobThread<TransferJob> *>(argp);
        Activities::Guard activity(ACTIVITY_COPY, STR_COPYING, ACTIVITY_NATIVE, ACTIVITY_REMOTE);
        std::vector<DirEntry> files = op->job.files;
        std::string target = op->job.target;

        ThreadClient thread_client;
        if (thread_client.held == nullptr)
        {
            snprintf(status_message, 1023, "%s", lang_strings[STR_CONNECTION_CLOSE_ERR_MSG]);
            Windows::SetModalMode(false);
            return;
        }
        for (std::vector<DirEntry>::iterator it = files.begin(); it != files.end(); ++it)
        {
            if (Activities::Stopped())
                break;

            if (it->directory == target)
                continue;

            char new_path[1024];
            sprintf(new_path, "%s%s%s", target.c_str(), FS::hasEndSlash(target.c_str()) ? "" : "/", it->name.c_str());
            if (it->isDir)
            {
                if (target.compare(0, it->path.size(), it->path) == 0)
                {
                    snprintf(status_message, 1023, "%s", lang_strings[STR_CANT_COPY_TO_SUBDIR_MSG]);
                    continue;
                }
                int res = CopyRemotePath(*it, new_path);
                if (res == 0)
                    snprintf(status_message, 1023, "%s - %s", it->name.c_str(), lang_strings[STR_FAIL_COPY_MSG]);
            }
            else
            {
                int res = CopyRemotePath(*it, target.c_str());
                if (res == 0)
                    snprintf(status_message, 1023, "%s - %s", it->name.c_str(), lang_strings[STR_FAIL_COPY_MSG]);
            }
        }
        remote_paste_files.clear();
        Windows::SetModalMode(false);
        selected_action = ACTION_REFRESH_REMOTE_FILES;
        return;
    }

    void CopyRemoteFiles()
    {
        snprintf(status_message, 1023, "%s", "");
        JobThread<TransferJob> *op = new JobThread<TransferJob>();
        op->job.files.assign(remote_paste_files.begin(), remote_paste_files.end());
        op->job.target = remote_directory;

        if (!StartJobThread(op, CopyRemoteFilesThread))
        {
            delete op;
            remote_paste_files.clear();
            Windows::SetModalMode(false);
        }
    }

    void CreateLocalFile(char *filename)
    {
        std::string new_file = FS::GetPath(local_directory, filename);
        std::string temp_file = new_file;
        int i = 1;
        while (true)
        {
            if (!FS::FileExists(temp_file))
                break;
            temp_file = new_file + "." + std::to_string(i);
            i++;
        }
        int f = FS::Create(temp_file);
        FS::Close(f);
        RefreshLocalFiles(false);
        sprintf(local_file_to_select, "%s", temp_file.c_str());
    }

    void CreateRemoteFile(char *filename)
    {
        std::string new_file = FS::GetPath(remote_directory, filename);
        std::string temp_file = new_file;
        int i = 1;
        while (true)
        {
            if (!RemotePool::CurrentClient()->FileExists(temp_file))
                break;
            temp_file = new_file + "." + std::to_string(i);
            i++;
        }

        time_t seconds;
        seconds = time(NULL);
        std::string local_tmp = std::string(DATA_PATH) + "/" + std::to_string(seconds);
        int f = FS::Create(local_tmp);
        FS::Close(f);
        RemotePool::CurrentClient()->Put(local_tmp, temp_file);
        FS::Rm(local_tmp);
        RefreshRemoteFiles(false);
        sprintf(remote_file_to_select, "%s", temp_file.c_str());
    }

    // ---------- client-parameterized remote tree helpers (web server) ----------
    // For HTTP worker threads: take the client explicitly instead of CurrentClient().

    // Depth cap for remote tree walks (a symlink loop would otherwise recurse
    // until the stack dies), same as the local CopyTree/MoveTree.
    static const int kMaxRemoteTreeDepth = 64;

    static std::string RemoteChildPath(const std::string &folder, const std::string &name)
    {
        std::string path = folder;
        if (!path.empty() && path[path.size() - 1] != '/')
            path += "/";
        return path + name;
    }

    static bool IsSelfOrParentEntry(const std::string &name)
    {
        return strcmp(name.c_str(), ".") == 0 || strcmp(name.c_str(), "..") == 0;
    }

    bool DeleteRemoteTree(RemoteClient *client, const std::string &path, int depth)
    {
        if (client == nullptr || depth > kMaxRemoteTreeDepth)
            return false;

        // The walk happens here instead of the client's own Rmdir(path, true):
        // those implementations write to the native activity/status globals.
        std::vector<DirEntry> entries = client->ListDir(path);
        for (size_t i = 0; i < entries.size(); i++)
        {
            const DirEntry &entry = entries[i];
            if (IsSelfOrParentEntry(entry.name))
                continue;

            if (entry.isDir)
            {
                if (!DeleteRemoteTree(client, entry.path, depth + 1))
                    return false;
            }
            else if (!client->Delete(entry.path))
            {
                return false;
            }
        }

        // recursive=true: clients' Rmdir(path, false) DELETEs ".." and fails; the walk above emptied the folder.
        return client->Rmdir(path, true) != 0;
    }

    bool CopyRemoteTree(RemoteClient *client, const std::string &src, const std::string &dest, bool is_dir, int depth)
    {
        if (client == nullptr || depth > kMaxRemoteTreeDepth)
            return false;

        if (!is_dir)
        {
            // Only WebDAV has a server-side Copy, so every other writable
            // client streams the file through a local staging file.
            const std::string stage = FS::CreateTempFile("web_remote");
            if (stage.empty())
                return false;

            const bool ok = client->Get(stage, src) != 0 && client->Put(stage, dest) != 0;
            FS::Rm(stage);
            return ok;
        }

        if (!client->Mkdir(dest))
            return false;

        std::vector<DirEntry> entries = client->ListDir(src);
        for (size_t i = 0; i < entries.size(); i++)
        {
            const DirEntry &entry = entries[i];
            if (IsSelfOrParentEntry(entry.name))
                continue;

            if (!CopyRemoteTree(client, entry.path, RemoteChildPath(dest, entry.name), entry.isDir, depth + 1))
                return false;
        }
        return true;
    }

}
