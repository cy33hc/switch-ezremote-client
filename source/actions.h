#ifndef ACTIONS_H
#define ACTIONS_H

#include <switch.h>
#include "common.h"

struct RemoteSettings;
class RemoteClient;

#define CONFIRM_NONE -1
#define CONFIRM_WAIT 0
#define CONFIRM_YES 1
#define CONFIRM_NO 2
#define CONFIRM_ALL 3
#define CONFIRM_CANCEL 4

#define CONFIRM_KIND_YESNO 0
#define CONFIRM_KIND_OVERWRITE 1

enum ACTIONS
{
    ACTION_NONE = 0,
    ACTION_UPLOAD,
    ACTION_DOWNLOAD,
    ACTION_DELETE_LOCAL,
    ACTION_DELETE_REMOTE,
    ACTION_RENAME_LOCAL,
    ACTION_RENAME_REMOTE,
    ACTION_NEW_LOCAL_FOLDER,
    ACTION_NEW_REMOTE_FOLDER,
    ACTION_CHANGE_LOCAL_DIRECTORY,
    ACTION_CHANGE_REMOTE_DIRECTORY,
    ACTION_APPLY_LOCAL_FILTER,
    ACTION_APPLY_REMOTE_FILTER,
    ACTION_REFRESH_LOCAL_FILES,
    ACTION_REFRESH_REMOTE_FILES,
    ACTION_SHOW_LOCAL_PROPERTIES,
    ACTION_SHOW_REMOTE_PROPERTIES,
    ACTION_LOCAL_SELECT_ALL,
    ACTION_REMOTE_SELECT_ALL,
    ACTION_LOCAL_CLEAR_ALL,
    ACTION_REMOTE_CLEAR_ALL,
    ACTION_CONNECT,
    ACTION_DISCONNECT,
    ACTION_DISCONNECT_AND_EXIT,
    ACTION_EXTRACT_LOCAL_ZIP,
    ACTION_EXTRACT_REMOTE_ZIP,
    ACTION_CREATE_LOCAL_ZIP,
    ACTION_LOCAL_CUT,
    ACTION_LOCAL_COPY,
    ACTION_LOCAL_PASTE,
    ACTION_LOCAL_EDIT,
    ACTION_REMOTE_CUT,
    ACTION_REMOTE_COPY,
    ACTION_REMOTE_PASTE,
    ACTION_REMOTE_EDIT,
    ACTION_NEW_LOCAL_FILE,
    ACTION_NEW_REMOTE_FILE,
    ACTION_VIEW_LOCAL_IMAGE,
    ACTION_VIEW_REMOTE_IMAGE,
    ACTION_APPLY_REMOTE_NATIVE_FILTER
};

enum OverWriteType
{
    OVERWRITE_NONE = 0,
    OVERWRITE_PROMPT,
    OVERWRITE_ALL
};

namespace Actions
{

    // Creates the client that matches a site's URL scheme, without connecting.
    RemoteClient *CreateRemoteClient(RemoteSettings *settings);

    // ---- web-server helpers ----
    // Take the client/site explicitly instead of the browsing client, so HTTP
    // worker threads can run transfers on pooled connections. A progress hook
    // replaces the activity feed for web jobs.
    typedef void (*ParallelProgressFn)(void *arg, uint64_t landed);

    // Single-stream download with resume; retries comes from the site snapshot.
    int DownloadFileResumable(RemoteClient *client, const char *src, const char *dest, uint64_t total_size, int retries);
    // Partitioned download over the site's pooled connections.
    int DownloadFileParallel(const RemoteSettings *settings, RemoteClient *client, const char *src, const char *dest,
                             uint64_t total_size, ParallelProgressFn progress_fn, void *progress_arg);
    // Partitioned download of a resolved plain URL; each worker opens its own
    // connection to `host` with `referer`.
    int DownloadFileParallelUrl(const char *host, const char *referer, const char *src, const char *dest,
                                uint64_t total_size, int num_threads, int retries,
                                ParallelProgressFn progress_fn, void *progress_arg);

    // Remote tree walks for the web server (files/folders without server-side
    // tree operations; cancellation flows through the clients' transfers).
    bool DeleteRemoteTree(RemoteClient *client, const std::string &path, int depth = 0);
    bool CopyRemoteTree(RemoteClient *client, const std::string &src, const std::string &dest, bool is_dir, int depth = 0);

    void RefreshLocalFiles(bool apply_filter);
    void RefreshRemoteFiles(bool apply_filter);
    void HandleChangeLocalDirectory(const DirEntry entry);
    void HandleChangeRemoteDirectory(const DirEntry entry);
    void HandleRefreshLocalFiles();
    void HandleRefreshRemoteFiles();
    void CreateNewLocalFolder(char *new_folder);
    void CreateNewRemoteFolder(char *new_folder);
    void RenameLocalFolder(const char *old_path, const char *new_path);
    void RenameRemoteFolder(const char *old_path, const char *new_path);
    void DeleteSelectedLocalFilesThread(void *argp);
    void DeleteSelectedLocalFiles();
    void DeleteSelectedRemotesFilesThread(void *argp);
    void DeleteSelectedRemotesFiles();
    void UploadFilesThread(void *argp);
    void UploadFiles();
    void DownloadFilesThread(void *argp);
    void DownloadFiles();
    void Connect();
    void Disconnect();
    void SelectAllLocalFiles();
    void SelectAllRemoteFiles();
    void ExtractZipThread(void *argp);
    void ExtractLocalZips();
    void ExtractRemoteZipThread(void *argp);
    void ExtractRemoteZips();
    void MakeZipThread(void *argp);
    void MakeLocalZip();
    void MoveLocalFilesThread(void *argp);
    void MoveLocalFiles();
    void CopyLocalFilesThread(void *argp);
    void CopyLocalFiles();
    void MoveRemoteFilesThread(void *argp);
    void MoveRemoteFiles();
    void CopyRemoteFilesThread(void *argp);
    void CopyRemoteFiles();
    void CreateLocalFile(char *filename);
    void CreateRemoteFile(char *filename);
    // Joins, closes and frees operation threads that have exited. Called once
    // per UI frame.
    void ReapFinishedThreads();
}

#endif
