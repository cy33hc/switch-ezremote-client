#ifndef COMMON_H
#define COMMON_H

#include <string>
#include <vector>
#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <string.h>

#define HTTP_SUCCESS(x) (x >= 200 && x < 300)
#define MIN(a,b) (((a)<(b))?(a):(b))
#define MAX(a,b) (((a)>(b))?(a):(b))

typedef struct
{
    uint16_t year;
    uint8_t month;
    uint8_t day;
    uint8_t dayOfWeek;
    uint8_t hours;
    uint8_t minutes;
    uint8_t seconds;
    uint32_t microsecond;
} DateTime;

// Helper for code that previously wrote into fixed DirEntry char arrays.
// Keeps the formatting expressions intact while storing into std::string.
static inline void DirEntrySetString(std::string &out, const char *fmt, ...)
{
    char buffer[1024];
    va_list args;
    va_start(args, fmt);
    vsnprintf(buffer, sizeof(buffer), fmt, args);
    va_end(args);
    out.assign(buffer);
}

struct DirEntry
{
    std::string directory;
    std::string name;
    char display_size[48];
    char display_date[48];
    // Unix-style permission string (e.g. "rwxr-xr-x"), derived from stat mode.
    // Used by the web UI file listing / properties dialog.
    char rights[12] = {0};
    std::string path;
    uint64_t file_size;
    bool isDir;
    bool isLink;
    DateTime modified;
    bool selectable;

    friend bool operator<(DirEntry const &a, DirEntry const &b)
    {
        return a.name < b.name;
    }

    static bool CompareEntries(const DirEntry &a, const DirEntry &b)
    {
        if (a.name == ".." && b.name != "..")
            return true;
        if (b.name == ".." && a.name != "..")
            return false;

        if (a.isDir && !b.isDir)
            return true;
        if (!a.isDir && b.isDir)
            return false;

        return strcasecmp(a.name.c_str(), b.name.c_str()) < 0;
    }

    static void Sort(std::vector<DirEntry> &list)
    {
        std::sort(list.begin(), list.end(), CompareEntries);
    }

    static void SetDisplaySize(DirEntry *entry)
    {
        if (entry->file_size < 1024)
        {
            sprintf(entry->display_size, "%ldB", entry->file_size);
        }
        else if (entry->file_size < 1024 * 1024)
        {
            sprintf(entry->display_size, "%.2fKB", entry->file_size * 1.0f / 1024);
        }
        else if (entry->file_size < 1024 * 1024 * 1024)
        {
            sprintf(entry->display_size, "%.2fMB", entry->file_size * 1.0f / (1024 * 1024));
        }
        else
        {
            sprintf(entry->display_size, "%.2fGB", entry->file_size * 1.0f / (1024 * 1024 * 1024));
        }
    }
};

#endif