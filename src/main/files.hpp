#pragma once

#include "directory.hpp"

struct FCB;

struct OpenHandle {
    FCB* file;
    int offset;
};

struct OpenFiles {
    FCB* by_inode[INODE_COUNT];
    int counts[INODE_COUNT];
    OpenHandle handles[HANDLE_LIMIT];
};

int open_path(std::fstream& disk, const Session& session, OpenFiles& files, const char* path, int type);
int close_handle(std::fstream& disk, OpenFiles& files, int fd, int type);
int flush_handles(std::fstream& disk, OpenFiles& files, int fd); // -1 刷新全部
int close_all(std::fstream& disk, OpenFiles& files);
int seek_handle(OpenFiles& files, int fd, int offset);
int read_handle(std::fstream& disk, OpenFiles& files, int fd, int count);
int write_handle(std::fstream& disk, OpenFiles& files, int fd, const char* bytes, int count);
