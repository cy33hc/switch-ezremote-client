#include "fs.h"
#include "activity.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <filesystem>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

#include "config.h"
#include "util.h"
#include "lang.h"
#include "windows.h"

namespace FS
{
    int hasEndSlash(const char *path)
    {
        return path[strlen(path) - 1] == '/';
    }

    void MkDirs(const std::string &ppath, bool prev)
    {
        std::string path = ppath;
        if (!prev)
        {
            path.push_back('/');
        }
        auto ptr = path.begin();
        while (true)
        {
            ptr = std::find(ptr, path.end(), '/');
            if (ptr == path.end())
                break;

            char last = *ptr;
            *ptr = 0;
            int err = mkdir(path.c_str(), 0777);
            *ptr = last;
            ++ptr;
        }
    }

    void Rm(const std::string &file)
    {
        remove(file.c_str());
    }

    void RmDir(const std::string &path)
    {
        rmdir(path.c_str());
    }

    int64_t GetSize(const std::string &path)
    {
        struct stat file_stat = {0};
        int err = stat(path.c_str(), &file_stat);
        if (err < 0)
        {
            return -1;
        }
        return file_stat.st_size;
    }

    bool FileExists(const std::string &path)
    {
        struct stat file_stat = {0};
        return (stat(path.c_str(), std::addressof(file_stat)) == 0 && S_ISREG(file_stat.st_mode));
    }

    bool FolderExists(const std::string &path)
    {
        struct stat dir_stat = {0};
        return (stat(path.c_str(), &dir_stat) == 0);
    }

    int IsFolder(const std::string &path)
    {
        struct stat dir_stat = {0};
        if (stat(path.c_str(), &dir_stat) != 0)
            return -1;
        if (S_ISDIR(dir_stat.st_mode))
            return 1;
        return 0;
    }

    bool Rename(const std::string &from, const std::string &to)
    {
        int res = rename(from.c_str(), to.c_str());

        return res == 0;
    }

    int Create(const std::string &path)
    {
        int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0666);

        return fd;
    }

    int OpenRW(const std::string &path)
    {
        int fd = open(path.c_str(), O_RDWR | O_CREAT | O_TRUNC, 0666);
        return fd;
    }

    int OpenUpdate(const std::string &path)
    {
        int fd = open(path.c_str(), O_RDWR);
        return fd;
    }

    int OpenRead(const std::string &path)
    {
        int fd = open(path.c_str(), O_RDONLY);
        return fd;
    }

    int Append(const std::string &path)
    {
        int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0666);
        return fd;
    }

    int64_t Seek(int fd, uint64_t offset)
    {
        off_t const pos = lseek(fd, (off_t)offset, SEEK_SET);
        if (pos == (off_t)-1)
            return -1;
        return 0;
    }

    int Read(int fd, void *buffer, uint32_t size)
    {
        char *buf = static_cast<char *>(buffer);
        uint32_t total = 0;
        while (total < size)
        {
            ssize_t const n = read(fd, buf + total, size - total);
            if (n < 0)
            {
                if (errno == EINTR)
                    continue;
                return -1;
            }
            if (n == 0)
                break; // EOF
            total += static_cast<uint32_t>(n);
        }
        return static_cast<int>(total);
    }

    int Write(int fd, const void *buffer, uint32_t size)
    {
        const char *buf = static_cast<const char *>(buffer);
        uint32_t total = 0;
        while (total < size)
        {
            ssize_t const n = write(fd, buf + total, size - total);
            if (n < 0)
            {
                if (errno == EINTR)
                    continue;
                return -1;
            }
            if (n == 0)
                break;
            total += static_cast<uint32_t>(n);
        }
        return static_cast<int>(total);
    }

    void Close(int fd)
    {
        close(fd);
    }

    std::vector<char> Load(const std::string &path)
    {
        int fd = open(path.c_str(), O_RDONLY);
        if (fd < 0)
            return std::vector<char>(0);

        off_t const file_size = lseek(fd, 0, SEEK_END);
        if (file_size < 0)
        {
            close(fd);
            return std::vector<char>(0);
        }
        lseek(fd, 0, SEEK_SET);

        std::vector<char> data(static_cast<size_t>(file_size));

        size_t total = 0;
        char *buf = data.data();
        while (total < data.size())
        {
            ssize_t const n = read(fd, buf + total, data.size() - total);
            if (n < 0)
            {
                if (errno == EINTR)
                    continue;
                close(fd);
                return std::vector<char>(0);
            }
            if (n == 0)
                break; // EOF
            total += static_cast<size_t>(n);
        }
        close(fd);
        data.resize(total);

        return data;
    }

    bool LoadText(std::vector<std::string> *lines, const std::string &path)
    {
        int fd = open(path.c_str(), O_RDONLY);
        if (fd < 0)
            return false;

        lines->clear();

        char buffer[1024];
        std::vector<char> line = std::vector<char>(0);
        while (true)
        {
            ssize_t const bytes_read = read(fd, buffer, sizeof(buffer));
            if (bytes_read < 0)
            {
                if (errno == EINTR)
                    continue;
                close(fd);
                return false;
            }
            if (bytes_read == 0)
                break; // EOF

            for (ssize_t i = 0; i < bytes_read; i++)
            {
                if (buffer[i] != '\r' && buffer[i] != '\n')
                {
                    line.push_back(buffer[i]);
                }
                else
                {
                    lines->push_back(std::string(line.data(), line.size()));
                    line = std::vector<char>(0);
                    if (buffer[i] == '\r' && i + 1 < bytes_read && buffer[i + 1] == '\n')
                        i++;
                }
            }
        }
        if (line.size()>0)
            lines->push_back(std::string(line.data(), line.size()));
 
        close(fd);
        if (lines->size() == 0)
            lines->push_back("");
        return true;
    }

    bool SaveText(std::vector<std::string> *lines, const std::string &path)
    {
        int fd = OpenRW(path);
        if (fd < 0)
            return false;

        char nl[1] = {'\n'};
        for (size_t i = 0; i < lines->size(); i++)
        {
            Write(fd, lines->at(i).c_str(), static_cast<uint32_t>(lines->at(i).length()));
            Write(fd, nl, 1);
        }

        Close(fd);

        return true;
    }

    bool Save(const std::string &path, const void *data, uint32_t size)
    {
        int fd = open(path.c_str(), O_RDWR | O_CREAT | O_TRUNC, 0666);
        if (fd < 0)
            return false;

        const char *data8 = static_cast<const char *>(data);
        uint32_t remaining = size;
        while (remaining != 0)
        {
            ssize_t const written = write(fd, data8, remaining);
            if (written < 0)
            {
                if (errno == EINTR)
                    continue;
                close(fd);
                return false;
            }
            if (written == 0)
                break;
            data8 += written;
            remaining -= static_cast<uint32_t>(written);
        }
        close(fd);
        return true;
    }

    std::vector<DirEntry> ListDir(const std::string &ppath, int *err)
    {
        std::vector<DirEntry> out;
        DirEntry entry = DirEntry();
        std::string path = ppath;

        DirEntrySetString(entry.directory, "%s", path.c_str());
        DirEntrySetString(entry.name, "..");
        sprintf(entry.display_size, "%s", lang_strings[STR_FOLDER]);
        DirEntrySetString(entry.path, "%s", path.c_str());
        entry.file_size = 0;
        entry.isDir = true;
        entry.selectable = false;
        out.push_back(entry);

        DIR *fd = opendir(path.c_str());
        *err = 0;
        if (fd == NULL)
        {
            *err = 1;
            return out;
        }

        while (true)
        {
            struct dirent *dirent;
            DirEntry entry = DirEntry();
            entry.selectable = true;
            dirent = readdir(fd);
            if (dirent == NULL)
            {
                closedir(fd);
                return out;
            }
            else
            {
                DirEntrySetString(entry.directory, "%s", path.c_str());
                DirEntrySetString(entry.name, "%s", dirent->d_name);

                if (hasEndSlash(path.c_str()))
                {
                    DirEntrySetString(entry.path, "%s%s", path.c_str(), dirent->d_name);
                }
                else
                {
                    DirEntrySetString(entry.path, "%s/%s", path.c_str(), dirent->d_name);
                }
                struct stat file_stat = {0};
                stat(entry.path.c_str(), &file_stat);
                // Derive the 9-character permission string (rwxrwxrwx) from the
                // stat mode, matching the web UI's expected rights format.
                // S_IRUSR is the top permission bit, so shifting it right walks
                // user/group/other r,w,x in order.
                for (int ri = 0; ri < 9; ri++)
                    entry.rights[ri] = (file_stat.st_mode & (S_IRUSR >> ri)) ? "rwx"[ri % 3] : '-';
                entry.rights[9] = '\0';
                struct tm tm = *localtime(&file_stat.st_mtim.tv_sec);
                entry.modified.day = tm.tm_mday;
                entry.modified.month = tm.tm_mon + 1;
                entry.modified.year = tm.tm_year + 1900;
                entry.modified.hours = tm.tm_hour;
                entry.modified.minutes = tm.tm_min;
                entry.modified.seconds = tm.tm_sec;
                entry.file_size = file_stat.st_size;

                if (dirent->d_type & DT_DIR)
                {
                    entry.isDir = true;
                    entry.file_size = 0;
                    sprintf(entry.display_size, lang_strings[STR_FOLDER]);
                }
                else
                {
                    if (entry.file_size < 1024)
                    {
                        sprintf(entry.display_size, "%lldB", entry.file_size);
                    }
                    else if (entry.file_size < 1024 * 1024)
                    {
                        sprintf(entry.display_size, "%.2fKB", entry.file_size * 1.0f / 1024);
                    }
                    else if (entry.file_size < 1024 * 1024 * 1024)
                    {
                        sprintf(entry.display_size, "%.2fMB", entry.file_size * 1.0f / (1024 * 1024));
                    }
                    else
                    {
                        sprintf(entry.display_size, "%.2fGB", entry.file_size * 1.0f / (1024 * 1024 * 1024));
                    }
                    entry.isDir = false;
                }
                out.push_back(entry);
            }
        }
        closedir(fd);

        return out;
    }

    std::vector<std::string> ListFiles(const std::string &path)
    {
        DIR *fd = opendir(path.c_str());
        if (fd == NULL)
            return std::vector<std::string>(0);

        std::vector<std::string> out;
        while (true)
        {
            struct dirent *dirent;
            dirent = readdir(fd);
            if (dirent == NULL)
            {
                closedir(fd);
                return out;
            }

            if (dirent->d_type & DT_DIR)
            {
                std::vector<std::string> files = FS::ListFiles(path + "/" + dirent->d_name);
                for (std::vector<std::string>::iterator it = files.begin(); it != files.end();)
                {
                    out.push_back(std::string(dirent->d_name) + "/" + *it);
                    ++it;
                }
            }
            else
            {
                out.push_back(dirent->d_name);
            }
        }
        closedir(fd);
        return out;
    }

    int RmRecursive(const std::string &path)
    {
        if (Activities::Stopped())
            return 1;
        
        DIR *dfd = opendir(path.c_str());
        if (dfd != NULL)
        {
            struct dirent *dir = NULL;
            do
            {
                dir = readdir(dfd);
                if (dir == NULL)
                {
                    continue;
                }

                char new_path[512];
                snprintf(new_path, 512, "%s%s%s", path.c_str(), hasEndSlash(path.c_str()) ? "" : "/", dir->d_name);

                if (dir->d_type & DT_DIR)
                {
                    int ret = RmRecursive(new_path);
                    if (ret <= 0)
                    {
                        sprintf(status_message, "%s %s", lang_strings[STR_FAIL_DEL_DIR_MSG], new_path);
                        closedir(dfd);
                        return ret;
                    }
                }
                else
                {
                    Activities::ItemCurrent(new_path);
                    int ret = remove(new_path);
                    if (ret < 0)
                    {
                        sprintf(status_message, "%s %s", lang_strings[STR_FAIL_DEL_FILE_MSG], new_path);
                        closedir(dfd);
                        return ret;
                    }
                }
            } while (dir != NULL && !Activities::Stopped());

            closedir(dfd);

            if (Activities::Stopped())
                return 0;

            int ret = rmdir(path.c_str());
            if (ret < 0)
            {
                sprintf(status_message, "%s %s", lang_strings[STR_FAIL_DEL_DIR_MSG], path.c_str());
                return ret;
            }
        }
        else
        {
            int ret = remove(path.c_str());
            if (ret < 0)
            {
                sprintf(status_message, "%s %s", lang_strings[STR_FAIL_DEL_FILE_MSG], path.c_str());
                return ret;
            }
        }

        return 1;
    }

    std::string GetPath(const std::string &ppath1, const std::string &ppath2)
    {
        std::string path1 = ppath1;
        std::string path2 = ppath2;
        path2 = Util::Rtrim(Util::Trim(path2, " "), "/");
        return path1 + "/" + path2;
    }

    int Head(const std::string &path, void *buffer, uint16_t len)
    {
        int file = OpenRead(path);
        if (file < 0)
            return 0;
        int ret = Read(file, buffer, len);
        if (ret != static_cast<int>(len))
        {
            Close(file);
            return 0;
        }
        Close(file);
        return 1;
    }

    bool Copy(const std::string &from, const std::string &to)
    {
        MkDirs(to, true);
        int src = OpenRead(from);
        if (src < 0)
        {
            return false;
        }

        int64_t total_size = GetSize(from);
        if (total_size < 0)
        {
            Close(src);
            return false;
        }

        int dest = Create(to);
        if (dest < 0)
        {
            Close(src);
            return false;
        }

        int bytes_read = 0;
        uint64_t copied = 0;
        const uint32_t buf_size = 0x10000;
        unsigned char *buf = new unsigned char[buf_size];

        do
        {
            if (Activities::Stopped())
            {
                delete[] buf;
                Close(src);
                Close(dest);
                return false;
            }

            bytes_read = Read(src, buf, buf_size);
            if (bytes_read < 0)
            {
                delete[] buf;
                Close(src);
                Close(dest);
                return false;
            }

            int bytes_written = Write(dest, buf, static_cast<uint32_t>(bytes_read));
            if (bytes_written != bytes_read)
            {
                delete[] buf;
                Close(src);
                Close(dest);
                return false;
            }

            copied += (uint64_t)bytes_read;
            Activities::ProgressCurrent(copied, (uint64_t)total_size);
        } while (copied < (uint64_t)total_size);

        delete[] buf;
        Close(src);
        Close(dest);
        return true;
    }

    bool Move(const std::string &from, const std::string &to)
    {
        if (from.compare(to) == 0)
            return true;

        if (FileExists(to))
            Rm(to);

        errno = 0;
        int ret = rename(from.c_str(), to.c_str());
        if (ret != 0 && (errno == EXDEV || errno == EEXIST))
        {
            bool res = Copy(from, to);
            if (res)
                Rm(from);
            else
                return res;
        }

        return true;
    }

    std::string GetFileExt(const std::string &filename) {
        std::string ext = std::filesystem::path(filename).extension();
        std::transform(ext.begin(), ext.end(), ext.begin(), ::toupper);
        return ext;
    }

    std::string CreateTempFile(const std::string &prefix)
    {
        // Process-wide counter keeps concurrent staging filenames unique.
        static std::atomic<unsigned long> counter{0};

        const unsigned long seq = ++counter;
        const std::string path = std::string(DATA_PATH) + "/" + prefix + "_" + std::to_string(seq);

        const int fd = Create(path);
        if (fd < 0)
            return std::string();
        Close(fd);
        return path;
    }
}
