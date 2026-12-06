#include "files.hpp"
#include "storage.hpp"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <new>

// 同一个 inode 共用缓存；每次 open 的偏移独立保存在 OpenHandle 中。
struct FCB {
    int id;
    Inode committed;
    int length;
    int dirty;
    DataBlock* blocks[MAX_FILE_BLOCKS];
};

static int fail(int error) {
    errno = error;
    return -1;
}

static OpenHandle* get_handle(OpenFiles& files, int fd, int type) {
    if (fd < 0 || fd >= HANDLE_LIMIT || files.handles[fd].file == nullptr) {
        errno = EBADF;
        return nullptr;
    }
    OpenHandle* handle = &files.handles[fd];
    if (type != 0 && handle->file->committed.type != type) {
        errno = type == TYPE_DIRECTORY ? ENOTDIR : EISDIR;
        return nullptr;
    }
    return handle;
}

int open_path(std::fstream& disk, const Session& session, OpenFiles& files, const char* path, int type) {
    int id;
    Inode inode;
    if (lookup_path(disk, session, path, id, inode) < 0)
        return -1;
    if (inode.type != type)
        return fail(type == TYPE_DIRECTORY ? ENOTDIR : EISDIR);
    if (!has_access(session, inode, type == TYPE_DIRECTORY ? 5 : 6))
        return fail(EACCES);

    int fd = 0;
    while (fd < HANDLE_LIMIT && files.handles[fd].file != nullptr)
        ++fd;
    if (fd == HANDLE_LIMIT)
        return fail(EMFILE);
    if (files.by_inode[id] == nullptr) {
        FCB* file = new (std::nothrow) FCB{};
        if (file == nullptr)
            return fail(ENOMEM);
        file->id = id;
        file->committed = inode;
        file->length = inode.length;
        files.by_inode[id] = file;
    }
    files.handles[fd] = {files.by_inode[id], 0};
    ++files.counts[id];
    return fd;
}

static DataBlock* get_block(std::fstream& disk, FCB& file, int logical) {
    if (file.blocks[logical] == nullptr) {
        DataBlock* cached = new (std::nothrow) DataBlock{};
        if (cached == nullptr) {
            errno = ENOMEM;
            return nullptr;
        }
        if (logical * BLOCK_SIZE < file.committed.length &&
            read_content_block(disk, file.committed, logical, cached->contents) < 0) {
            delete cached;
            errno = EIO;
            return nullptr;
        }
        file.blocks[logical] = cached;
    }
    return file.blocks[logical];
}

static int allocated_for(int length) {
    int contents = (length + BLOCK_SIZE - 1) / BLOCK_SIZE;
    return contents + (contents > DIRECT_COUNT ? 1 : 0);
}

int write_handle(std::fstream& disk, OpenFiles& files, int fd, const char* bytes, int count) {
    OpenHandle* handle = get_handle(files, fd, TYPE_FILE);
    if (handle == nullptr)
        return -1;
    if (count < 0 || count > MAX_FILE_BYTES - handle->offset)
        return fail(EFBIG);
    if (count == 0)
        return 0;

    FCB& file = *handle->file;
    int end = handle->offset + count;
    int growth = end > file.length ? allocated_for(end) - allocated_for(file.length) : 0;
    if (growth > 0) {
        int free = available_blocks(disk);
        if (free < 0)
            return -1;
        if (growth > free - reserved_blocks)
            return fail(ENOSPC);
    }
    // 先获取本次涉及的全部缓存块，读取或内存分配失败时不留下半次写入。
    for (int i = handle->offset / BLOCK_SIZE; i <= (end - 1) / BLOCK_SIZE; ++i) {
        if (get_block(disk, file, i) == nullptr)
            return -1;
    }
    while (handle->offset < end) {
        int within = handle->offset % BLOCK_SIZE;
        int size = BLOCK_SIZE - within;
        if (size > end - handle->offset)
            size = end - handle->offset;
        DataBlock& block = *file.blocks[handle->offset / BLOCK_SIZE];
        std::memcpy(block.contents.bytes + within, bytes, size);
        handle->offset += size;
        bytes += size;
        block.dirty = 1;
    }
    if (end > file.length)
        file.length = end;
    reserved_blocks += growth;
    file.dirty = 1;
    return 0;
}

int seek_handle(OpenFiles& files, int fd, int offset) {
    OpenHandle* handle = get_handle(files, fd, TYPE_FILE);
    if (handle == nullptr)
        return -1;
    if (offset < 0 || offset > handle->file->length)
        return fail(EINVAL);
    handle->offset = offset;
    return 0;
}

int read_handle(std::fstream& disk, OpenFiles& files, int fd, int count) {
    OpenHandle* handle = get_handle(files, fd, TYPE_FILE);
    if (handle == nullptr)
        return -1;
    FCB& file = *handle->file;
    int remaining = file.length - handle->offset;
    if (count >= 0 && count < remaining)
        remaining = count;
    while (remaining > 0) {
        DataBlock* block = get_block(disk, file, handle->offset / BLOCK_SIZE);
        if (block == nullptr)
            return -1;
        int within = handle->offset % BLOCK_SIZE;
        int size = BLOCK_SIZE - within;
        if (size > remaining)
            size = remaining;
        if (std::fwrite(block->contents.bytes + within, 1, size, stdout) != static_cast<size_t>(size))
            return -1;
        handle->offset += size;
        remaining -= size;
    }
    return std::putchar('\n') == EOF ? -1 : 0;
}

static int flush_file(std::fstream& disk, FCB& file) {
    if (!file.dirty)
        return 0;
    Transaction tx = {};
    if (begin_transaction(tx, disk) < 0)
        return -1;
    Inode next = file.committed;
    int claim = allocated_for(file.length) - allocated_for(next.length);
    reserved_blocks -= claim;
    int result = resize_inode(tx, next, file.length);
    for (int i = 0; result == 0 && i < MAX_FILE_BLOCKS; ++i) {
        if (file.blocks[i] != nullptr && file.blocks[i]->dirty)
            result = store_data(tx, next, i, file.blocks[i]->contents);
    }
    if (result == 0 && file.committed.length != file.length)
        result = store_inode(tx, file.id, next);
    if (result == 0)
        result = commit_transaction(tx);
    else
        discard_transaction(tx);
    if (result != 0) {
        reserved_blocks += claim;
        return -1;
    }
    file.committed = next;
    file.dirty = 0;
    for (int i = 0; i < MAX_FILE_BLOCKS; ++i) {
        if (file.blocks[i] != nullptr)
            file.blocks[i]->dirty = 0;
    }
    return 0;
}

int flush_handles(std::fstream& disk, OpenFiles& files, int fd) {
    if (fd != -1) {
        OpenHandle* handle = get_handle(files, fd, 0);
        return handle == nullptr ? -1 : flush_file(disk, *handle->file);
    }
    for (int id = 0; id < INODE_COUNT; ++id) {
        if (files.by_inode[id] != nullptr && flush_file(disk, *files.by_inode[id]) < 0)
            return -1;
    }
    return 0;
}

int close_handle(std::fstream& disk, OpenFiles& files, int fd, int type) {
    OpenHandle* handle = get_handle(files, fd, type);
    if (handle == nullptr || flush_file(disk, *handle->file) < 0)
        return -1;
    FCB* file = handle->file;
    *handle = {};
    if (--files.counts[file->id] == 0) {
        files.by_inode[file->id] = nullptr;
        for (int i = 0; i < MAX_FILE_BLOCKS; ++i)
            delete file->blocks[i];
        delete file;
    }
    return 0;
}

int close_all(std::fstream& disk, OpenFiles& files) {
    if (flush_handles(disk, files, -1) < 0)
        return -1;
    for (int fd = 0; fd < HANDLE_LIMIT; ++fd) {
        if (files.handles[fd].file != nullptr)
            close_handle(disk, files, fd, 0); // 全部缓存已成功写回
    }
    return 0;
}
