#include "format.hpp"
#include "disk.hpp"

#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/stat.h>
#include <unistd.h>

static int directory_entries(int inode_id) {
    return inode_id == ROOT_INODE ? 4 : 2;
}

static int write_initial_image(std::fstream& disk) {
    for (int id = 0; id < BLOCK_COUNT; ++id) {
        Block block = {};
        if (id == SUPERBLOCK_ID) {
            encode_initial_superblock(block);
        } else if (id == INODE_BITMAP_BLOCK) {
            for (int inode_id = ROOT_INODE; inode_id <= HOME_INODE; ++inode_id) {
                mark_used(block.bytes, inode_id);
            }
        } else if (id == BLOCK_BITMAP_BLOCK) {
            for (int used = 0; used <= DATA_START + HOME_INODE; ++used) {
                mark_used(block.bytes, used);
            }
        } else if (id == INODE_TABLE_START) {
            for (int inode_id = ROOT_INODE; inode_id <= HOME_INODE; ++inode_id) {
                Inode inode = {};
                inode.type = TYPE_DIRECTORY;
                inode.permissions = inode_id == ADMIN_INODE ? 070 : 075;
                inode.uid = 0;
                inode.length = directory_entries(inode_id) * DIRENT_SIZE;
                inode.direct[0] = DATA_START + inode_id;
                encode_inode(block, inode_id, inode);
            }
        } else if (id >= DATA_START && id <= DATA_START + HOME_INODE) {
            int inode_id = id - DATA_START;
            const DirEntry entries[] = {
                {inode_id, "."}, {ROOT_INODE, ".."}, {ADMIN_INODE, "root"}, {HOME_INODE, "home"}
            };
            for (int slot = 0; slot < directory_entries(inode_id); ++slot) {
                encode_entry(block, slot, entries[slot]);
            }
        }
        if (write_block(disk, id, block) != 0) {
            return -1;
        }
    }
    disk.flush();
    return disk ? valid_image(disk) : -1;
}

static int check_destination(const char* path) {
    struct stat status;
    if (lstat(path, &status) < 0) {
        return errno == ENOENT ? 0 : -1;
    }
    if (!S_ISREG(status.st_mode)) {
        errno = EINVAL;
        return -1;
    }
    return 0;
}

int format_disk(const char* path) {
    if (path == 0 || path[0] == '\0') {
        errno = EINVAL;
        return -1;
    }
    if (check_destination(path) != 0) {
        return -1;
    }

    // A sibling temporary file lets rename publish the complete image in one step.
    const char pattern[] = ".mkfs-XXXXXX";
    char temporary[PATH_MAX];
    const char* slash = std::strrchr(path, '/');
    unsigned long prefix = slash == 0 ? 0 : static_cast<unsigned long>(slash + 1 - path);
    if (prefix + sizeof(pattern) > sizeof(temporary)) {
        errno = ENAMETOOLONG;
        return -1;
    }
    std::memcpy(temporary, path, prefix);
    std::memcpy(temporary + prefix, pattern, sizeof(pattern));
    int descriptor = mkstemp(temporary);
    if (descriptor < 0) {
        return -1;
    }

    std::fstream disk(temporary, std::ios::in | std::ios::out | std::ios::binary);
    int result = write_initial_image(disk);
    disk.close();
    if (result != 0 || !disk) {
        result = -1;
        errno = EIO;
    } else {
        result = fsync(descriptor);
    }
    int saved_error = errno;
    if (::close(descriptor) < 0 && result == 0) {
        result = -1;
        saved_error = errno;
    }
    if (result == 0) {
        result = check_destination(path);
        if (result == 0) {
            result = std::rename(temporary, path);
        }
        saved_error = errno;
    }
    if (result != 0) {
        ::unlink(temporary);
        errno = saved_error;
    }
    return result;
}
