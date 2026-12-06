#pragma once

#include "disk.hpp"

struct Session {
    int cwd_inode;
    char cwd_path[DIRECTORY_PATH_BYTES];
    int uid;
    char username[NAME_BYTES];
};

int has_access(const Session& session, const Inode& inode, int mask);
int lookup_path(std::fstream& disk, const Session& session, const char* path, int& id, Inode& inode);
int create_node(std::fstream& disk, const Session& session, const char* path, int type);
int remove_node(std::fstream& disk, const Session& session, const char* path, int type,
                const int open_counts[INODE_COUNT]);
int add_user(std::fstream& disk, const Session& session, const char* name);
int select_user(std::fstream& disk, Session& session, const char* name);

// 成功时更新当前目录并返回 0。失败时保留原目录，通过 errno 指出原因。
int change_directory(std::fstream& disk, Session& session, const char* path);

// 逐行显示目录的可见条目；路径指向普通文件时显示该路径。
int list_path(std::fstream& disk, const Session& session, const char* path);
