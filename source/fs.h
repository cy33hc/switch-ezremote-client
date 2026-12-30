#ifndef LAUNCHER_FS_H
#define LAUNCHER_FS_H

#pragma once
#include <string.h>
#include <string>
#include <vector>

#include <cstdint>
#define MAX_PATH_LENGTH 1024
#include "common.h"
namespace FS
{
    std::string GetPath(const std::string &path1, const std::string &path2);

    void MkDirs(const std::string &path, bool prev = false);

    void Rm(const std::string &file);
    void RmDir(const std::string &path);
    int RmRecursive(const std::string &path);

    int64_t GetSize(const std::string &path);

    bool FileExists(const std::string &path);
    bool FolderExists(const std::string &path);

    // 1 when the path is a folder, 0 when it is a file, -1 when it does not exist.
    int IsFolder(const std::string &path);

    bool Rename(const std::string &from, const std::string &to);

    // creates file (if it exists, truncates size to 0)
    int Create(const std::string &path);

    // creates the file (truncating it if it exists) and opens it in read/write
    int OpenRW(const std::string &path);

    // open existing file in read/write without truncating it, fails if the
    // file does not exist. Used for random-access writes at arbitrary offsets.
    int OpenUpdate(const std::string &path);

    // open existing file for reading, fails if the file does not exist
    int OpenRead(const std::string &path);

    // open file for writing, next write will append data to end of it
    int Append(const std::string &path);

    void Close(int fd);

    // returns 0 on success, -1 on error
    int64_t Seek(int fd, uint64_t offset);
    // blocks until size bytes are read, an error occurs or EOF is reached;
    // returns the number of bytes read, or -1 on error
    int Read(int fd, void *buffer, uint32_t size);
    // blocks until size bytes are written or an error occurs; returns the
    // number of bytes written, or -1 on error
    int Write(int fd, const void *buffer, uint32_t size);

    std::vector<char> Load(const std::string &path);
    // false when the file could not be opened or the write came up short
    bool Save(const std::string &path, const void *data, uint32_t size);

    std::vector<std::string> ListFiles(const std::string &path);
    std::vector<DirEntry> ListDir(const std::string &path, int *err);

    void Sort(std::vector<DirEntry> &list);

    int hasEndSlash(const char *path);

    bool Copy(const std::string &from, const std::string &to);
    bool Move(const std::string &from, const std::string &to);

    bool LoadText(std::vector<std::string> *lines, const std::string &path);
    bool SaveText(std::vector<std::string> *lines, const std::string &path);
    int Head(const std::string &path, void* buffer, uint16_t len);

    // Creates and returns a uniquely named empty staging file under DATA_PATH (caller removes it).
    std::string CreateTempFile(const std::string &prefix);

    std::string GetFileExt(const std::string &filename);
}

#endif
