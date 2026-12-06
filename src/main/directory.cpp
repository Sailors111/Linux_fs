#include "directory.hpp"
#include "storage.hpp"

#include <cerrno>
#include <cstdio>
#include <cstring>

int has_access(const Session& session, const Inode& inode, int mask) {
    if (session.uid == 0)
        return 1;
    int permissions = session.uid == inode.uid ? inode.permissions >> 3 : inode.permissions;
    return (permissions & mask) == mask;
}

static int fail_with(int code) {
    errno = code;
    return -1;
}

// 顺序扫描时，每个目录数据块只读一次。调用方从第 0 项开始递增访问。
static int read_directory_entry(std::fstream& disk, const Inode& directory, int index,
                                Block& block, DirEntry& entry) {
    const int per_block = BLOCK_SIZE / DIRENT_SIZE;
    int slot = index % per_block;
    if (slot == 0 && read_content_block(disk, directory, index / per_block, block) != 0) {
        errno = EIO;
        return -1;
    }
    if (decode_entry(block, slot, entry) != 0) {
        errno = EIO;
        return -1;
    }
    return 0;
}

// 返回 1 表示找到，0 表示未找到，-1 表示读取失败。未找到时 slot 是首个可复用位置。
static int find_child(std::fstream& disk, const Inode& directory, const char* name,
                      int& slot, int& child_id) {
    int entries = directory.length / DIRENT_SIZE;
    slot = entries;
    Block block;
    for (int entry = 0; entry < entries; ++entry) {
        DirEntry item;
        if (read_directory_entry(disk, directory, entry, block, item) != 0)
            return -1;
        if (item.name[0] == '\0' && slot == entries) {
            slot = entry;
        } else if (std::strcmp(item.name, name) == 0) {
            slot = entry;
            child_id = item.inode;
            return 1;
        }
    }
    return 0;
}

// 根据已经在磁盘上查到的路径分量更新 pwd 用的路径。
static int update_path(char* path, const char* name) {
    if (std::strcmp(name, ".") == 0)
        return 0;
    if (std::strcmp(name, "..") == 0) {
        char* slash = std::strrchr(path, '/');
        if (slash == path)
            path[1] = '\0';
        else
            *slash = '\0';
        return 0;
    }
    size_t end = std::strlen(path);
    size_t start = end == 1 ? end : end + 1;
    size_t length = std::strlen(name);
    if (start + length >= DIRECTORY_PATH_BYTES) {
        errno = ENAMETOOLONG;
        return -1;
    }
    if (start != end)
        path[end] = '/';
    std::memcpy(path + start, name, length + 1);
    return 0;
}

static int resolve_path(std::fstream& disk, Session& next, const char* path, Inode& target) {
    if (path == nullptr || *path == '\0') {
        errno = ENOENT;
        return -1;
    }
    if (*path == '/') {
        next.cwd_inode = ROOT_INODE;
        std::strcpy(next.cwd_path, "/");
    }
    if (read_inode(disk, next.cwd_inode, target) != 0 || target.type != TYPE_DIRECTORY) {
        errno = EIO;
        return -1;
    }
    while (*path != '\0') {
        path += std::strspn(path, "/");
        size_t length = std::strcspn(path, "/");
        if (length == 0)
            break;
        if (length >= NAME_BYTES) {
            errno = ENAMETOOLONG;
            return -1;
        }
        char name[NAME_BYTES] = {};
        std::memcpy(name, path, length);
        path += length;
        if (!has_access(next, target, 1))
            return fail_with(EACCES);
        int slot;
        int found = find_child(disk, target, name, slot, next.cwd_inode);
        if (found < 0)
            return -1;
        if (found == 0)
            return fail_with(ENOENT);
        if (read_inode(disk, next.cwd_inode, target) != 0) {
            errno = EIO;
            return -1;
        }
        if (*path == '/' && target.type != TYPE_DIRECTORY) {
            errno = ENOTDIR;
            return -1;
        }
        if (update_path(next.cwd_path, name) != 0)
            return -1;
    }
    return 0;
}

int lookup_path(std::fstream& disk, const Session& session, const char* path, int& id, Inode& inode) {
    Session location = session;
    if (resolve_path(disk, location, path, inode) != 0)
        return -1;
    id = location.cwd_inode;
    return 0;
}

int change_directory(std::fstream& disk, Session& session, const char* path) {
    Session next = session;
    Inode target;
    if (resolve_path(disk, next, path, target) != 0)
        return -1;
    if (target.type != TYPE_DIRECTORY) {
        errno = ENOTDIR;
        return -1;
    }
    if (!has_access(session, target, 1))
        return fail_with(EACCES);
    session = next;
    return 0;
}

int list_path(std::fstream& disk, const Session& session, const char* path) {
    Session location = session;
    Inode target;
    if (resolve_path(disk, location, path, target) != 0)
        return -1;
    if (target.type == TYPE_FILE)
        return std::puts(path) == EOF ? -1 : 0;
    if (!has_access(session, target, 5))
        return fail_with(EACCES);

    Block block;
    int entries = target.length / DIRENT_SIZE;
    for (int index = 0; index < entries; ++index) {
        DirEntry item;
        if (read_directory_entry(disk, target, index, block, item) != 0)
            return -1;
        if (item.name[0] != '\0' && item.name[0] != '.' && std::puts(item.name) == EOF)
            return -1;
    }
    return 0;
}

static int validate_name(const char* name) {
    if (name == nullptr || name[0] == '\0' || std::strcmp(name, ".") == 0 ||
        std::strcmp(name, "..") == 0 || std::strchr(name, '/') != nullptr)
        return fail_with(EINVAL);
    if (std::strlen(name) >= NAME_BYTES)
        return fail_with(ENAMETOOLONG);
    for (int i = 0; name[i] != '\0'; ++i) {
        unsigned char ch = static_cast<unsigned char>(name[i]);
        if (ch < 32 || ch == 127)
            return fail_with(EINVAL);
    }
    return 0;
}

struct NamedChild {
    int parent_id;
    Inode parent;
    char name[NAME_BYTES];
    int slot;
    int inode_id;
};

// 检查父目录的写和执行权限；返回值与 find_child 相同。
static int locate_child(std::fstream& disk, const Session& session, const char* path,
                        int type, NamedChild& child) {
    if (type != TYPE_FILE && type != TYPE_DIRECTORY)
        return fail_with(EINVAL);
    if (path == nullptr || *path == '\0')
        return fail_with(ENOENT);
    const char* end = path + std::strlen(path);
    if (end[-1] == '/' && type == TYPE_FILE)
        return fail_with(ENOTDIR);
    while (end > path && end[-1] == '/')
        --end;
    if (end == path)
        return fail_with(EBUSY);
    const char* start = end;
    while (start > path && start[-1] != '/')
        --start;
    if (end - start >= NAME_BYTES)
        return fail_with(ENAMETOOLONG);
    std::memcpy(child.name, start, end - start);
    child.name[end - start] = '\0';
    if (validate_name(child.name) != 0)
        return -1;

    char parent_path[DIRECTORY_PATH_BYTES];
    if (start == path) {
        std::strcpy(parent_path, ".");
    } else {
        if (start - path >= DIRECTORY_PATH_BYTES)
            return fail_with(ENAMETOOLONG);
        std::memcpy(parent_path, path, start - path);
        parent_path[start - path] = '\0';
    }
    if (lookup_path(disk, session, parent_path, child.parent_id, child.parent) != 0)
        return -1;
    if (child.parent.type != TYPE_DIRECTORY)
        return fail_with(ENOTDIR);
    if (!has_access(session, child.parent, 3))
        return fail_with(EACCES);
    return find_child(disk, child.parent, child.name, child.slot, child.inode_id);
}

// 增加或清空父目录的一个槽位，同时维护父目录内容长度。
static int write_child_entry(Transaction& tx, NamedChild& child, const DirEntry& entry) {
    int length = (child.slot + 1) * DIRENT_SIZE;
    if (length > child.parent.length && resize_inode(tx, child.parent, length) != 0)
        return -1;
    const int per_block = BLOCK_SIZE / DIRENT_SIZE;
    int logical = child.slot / per_block;
    Block block;
    if (load_data(tx, child.parent, logical, block) != 0)
        return -1;
    encode_entry(block, child.slot % per_block, entry);
    if (store_data(tx, child.parent, logical, block) != 0)
        return -1;
    if (entry.name[0] == '\0' && length == child.parent.length) {
        // 删除尾部条目后越过连续空槽，让最后一个空数据块及时回收。
        int remaining = child.slot;
        while (remaining > 0) {
            int index = remaining - 1;
            if (index / per_block != logical) {
                logical = index / per_block;
                if (load_data(tx, child.parent, logical, block) != 0)
                    return -1;
            }
            DirEntry item;
            if (decode_entry(block, index % per_block, item) != 0)
                return fail_with(EIO);
            if (item.name[0] != '\0')
                break;
            --remaining;
        }
        if (resize_inode(tx, child.parent, remaining * DIRENT_SIZE) != 0)
            return -1;
    }
    return store_inode(tx, child.parent_id, child.parent);
}

static int insert_node(std::fstream& disk, const Session& session, NamedChild& child, int type,
                       int user_home) {
    Transaction tx = {};
    if (begin_transaction(tx, disk) != 0)
        return -1;
    int result = alloc_inode(tx, child.inode_id);
    if (result == 0) {
        Inode inode = {};
        inode.type = type;
        inode.uid = user_home ? child.inode_id : session.uid;
        inode.permissions = type == TYPE_DIRECTORY ? 070 : 060;
        if (type == TYPE_DIRECTORY) {
            Block contents = {};
            const DirEntry self = {child.inode_id, "."};
            const DirEntry parent = {child.parent_id, ".."};
            encode_entry(contents, 0, self);
            encode_entry(contents, 1, parent);
            result = resize_inode(tx, inode, 2 * DIRENT_SIZE);
            if (result == 0)
                result = store_data(tx, inode, 0, contents);
        }
        if (result == 0)
            result = store_inode(tx, child.inode_id, inode);
        if (result == 0) {
            DirEntry entry = {};
            entry.inode = child.inode_id;
            std::strcpy(entry.name, child.name);
            result = write_child_entry(tx, child, entry);
        }
    }
    if (result != 0) {
        discard_transaction(tx);
        return -1;
    }
    return commit_transaction(tx);
}

int create_node(std::fstream& disk, const Session& session, const char* path, int type) {
    NamedChild child = {};
    int found = locate_child(disk, session, path, type, child);
    if (found < 0)
        return -1;
    if (found)
        return fail_with(EEXIST);
    return insert_node(disk, session, child, type, 0);
}

static int check_empty(std::fstream& disk, const Inode& directory) {
    Block block;
    for (int i = 0; i < directory.length / DIRENT_SIZE; ++i) {
        DirEntry item;
        if (read_directory_entry(disk, directory, i, block, item) != 0)
            return -1;
        if (item.name[0] && std::strcmp(item.name, ".") && std::strcmp(item.name, ".."))
            return fail_with(ENOTEMPTY);
    }
    return 0;
}

// 磁盘 inode 没有链接计数。旧镜像可能在多个目录项中引用同一个普通文件。
static int has_another_name(std::fstream& disk, const NamedChild& child) {
    Block bitmap;
    if (read_block(disk, INODE_BITMAP_BLOCK, bitmap) != 0)
        return fail_with(EIO);
    for (int id = 0; id < INODE_COUNT; ++id) {
        if (!is_used(bitmap.bytes, id))
            continue;
        Inode directory;
        if (read_inode(disk, id, directory) != 0)
            return fail_with(EIO);
        if (directory.type != TYPE_DIRECTORY)
            continue;
        Block block;
        for (int slot = 0; slot < directory.length / DIRENT_SIZE; ++slot) {
            DirEntry item;
            if (read_directory_entry(disk, directory, slot, block, item) != 0)
                return -1;
            if ((id != child.parent_id || slot != child.slot) && item.inode == child.inode_id &&
                item.name[0] && std::strcmp(item.name, ".") && std::strcmp(item.name, ".."))
                return 1;
        }
    }
    return 0;
}

int remove_node(std::fstream& disk, const Session& session, const char* path, int type,
                const int open_counts[INODE_COUNT]) {
    NamedChild child = {};
    int found = locate_child(disk, session, path, type, child);
    if (found < 0)
        return -1;
    if (!found)
        return fail_with(ENOENT);
    if (child.inode_id <= HOME_INODE)
        return fail_with(EPERM);
    Inode inode;
    if (read_inode(disk, child.inode_id, inode) != 0)
        return fail_with(EIO);
    if (child.parent_id == HOME_INODE && inode.type == TYPE_DIRECTORY && inode.uid == child.inode_id)
        return fail_with(EPERM);
    if (inode.type != type)
        return fail_with(type == TYPE_DIRECTORY ? ENOTDIR : EISDIR);
    if (child.inode_id == session.cwd_inode || (open_counts && open_counts[child.inode_id]))
        return fail_with(EBUSY);
    if (type == TYPE_DIRECTORY && check_empty(disk, inode) != 0)
        return -1;
    int keep_inode = has_another_name(disk, child);
    if (keep_inode < 0)
        return -1;
    Transaction tx = {};
    if (begin_transaction(tx, disk) != 0)
        return -1;
    const DirEntry empty = {};
    if (write_child_entry(tx, child, empty) != 0 ||
        (!keep_inode && free_inode(tx, child.inode_id) != 0)) {
        discard_transaction(tx);
        return -1;
    }
    return commit_transaction(tx);
}

int add_user(std::fstream& disk, const Session& session, const char* name) {
    if (session.uid != 0)
        return fail_with(EPERM);
    if (validate_name(name) != 0)
        return -1;
    if (std::strcmp(name, "root") == 0)
        return fail_with(EEXIST);
    char path[NAME_BYTES + sizeof("/home/")];
    std::snprintf(path, sizeof(path), "/home/%s", name);
    NamedChild child = {};
    int found = locate_child(disk, session, path, TYPE_DIRECTORY, child);
    if (found < 0)
        return -1;
    if (found)
        return fail_with(EEXIST);
    return insert_node(disk, session, child, TYPE_DIRECTORY, 1);
}

int select_user(std::fstream& disk, Session& session, const char* name) {
    if (validate_name(name) != 0)
        return -1;
    Session next = {};
    char path[NAME_BYTES + sizeof("/home/")];
    int administrator = std::strcmp(name, "root") == 0;
    if (administrator)
        std::strcpy(path, "/root");
    else
        std::snprintf(path, sizeof(path), "/home/%s", name);
    Inode home;
    if (resolve_path(disk, next, path, home) != 0)
        return -1;
    if (home.type != TYPE_DIRECTORY || (administrator && next.cwd_inode != ADMIN_INODE) ||
        (!administrator && (next.cwd_inode <= HOME_INODE || home.uid != next.cwd_inode)))
        return fail_with(ENOENT);
    next.uid = administrator ? 0 : home.uid;
    if (!has_access(next, home, 1))
        return fail_with(EACCES);
    std::strcpy(next.username, name);
    session = next;
    return 0;
}
