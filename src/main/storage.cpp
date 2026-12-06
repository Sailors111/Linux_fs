#include "storage.hpp"

#include <cerrno>
#include <cstring>
#include <new>

struct BlockChange {
    Block before;
    Block after;
    int dirty;
};

int reserved_blocks = 0;

static int fail(Transaction& tx, int error) {
    if (!tx.error) tx.error = error;
    errno = tx.error;
    return -1;
}

int available_blocks(std::fstream& disk) {
    Block super;
    if (read_block(disk, SUPERBLOCK_ID, super) == 0) {
        unsigned int free = get_le(super.bytes + FREE_BLOCKS_OFFSET, 4);
        if (free <= BLOCK_COUNT - DATA_START) return static_cast<int>(free);
    }
    errno = EIO;
    return -1;
}

int begin_transaction(Transaction& tx, std::fstream& disk) {
    if (tx.changes) {
        errno = EBUSY;
        return -1;
    }
    tx = {};
    if (!disk.is_open() || !disk.good()) return fail(tx, EIO);
    tx.changes = new (std::nothrow) BlockChange*[BLOCK_COUNT]();
    if (!tx.changes) return fail(tx, ENOMEM);
    tx.disk = &disk;
    return 0;
}

void discard_transaction(Transaction& tx) {
    if (tx.changes) {
        for (int id = 0; id < BLOCK_COUNT; ++id) delete tx.changes[id];
        delete[] tx.changes;
    }
    tx = {};
}

// Each touched physical block has one original and one shared, tentative copy.
static Block* access_block(Transaction& tx, int id, int writing) {
    if (tx.error || !tx.changes || id < 0 || id >= BLOCK_COUNT) {
        fail(tx, EIO);
        return nullptr;
    }
    BlockChange*& change = tx.changes[id];
    if (!change) {
        change = new (std::nothrow) BlockChange;
        if (!change) {
            fail(tx, ENOMEM);
            return nullptr;
        }
        change->dirty = 0;
        if (read_block(*tx.disk, id, change->before)) {
            fail(tx, EIO);
            return nullptr;
        }
        change->after = change->before;
    }
    if (writing) change->dirty = 1;
    return &change->after;
}

int commit_transaction(Transaction& tx) {
    if (!tx.changes && !tx.error) fail(tx, EINVAL);
    int error = tx.error;
    if (!error) {
        int last_attempt = -1;
        for (int id = 0; id < BLOCK_COUNT; ++id) {
            BlockChange* change = tx.changes[id];
            if (!change || !change->dirty) continue;
            last_attempt = id;
            if (write_block(*tx.disk, id, change->after)) {
                error = EIO;
                break;
            }
        }
        if (last_attempt >= 0 && !tx.disk->flush()) error = EIO;
        if (error) {
            // Include the failed write: the device may have accepted part of that block.
            for (int id = last_attempt; id >= 0; --id) {
                BlockChange* change = tx.changes[id];
                if (change && change->dirty) {
                    tx.disk->clear();
                    write_block(*tx.disk, id, change->before);
                }
            }
            tx.disk->flush();
        }
    }
    discard_transaction(tx);
    if (error) {
        errno = error;
        return -1;
    }
    return 0;
}

// Both maps have their own count in the superblock. Finish validation before editing either.
static int change_allocation(Transaction& tx, int map_id, int& id, int allocate) {
    int is_inode = map_id == INODE_BITMAP_BLOCK;
    int first = is_inode ? 0 : DATA_START;
    int limit = is_inode ? INODE_COUNT : BLOCK_COUNT;
    int count_offset = is_inode ? FREE_INODES_OFFSET : FREE_BLOCKS_OFFSET;
    Block* map = access_block(tx, map_id, 1);
    Block* super = access_block(tx, SUPERBLOCK_ID, 1);
    if (!map || !super) return -1;
    unsigned int count = get_le(super->bytes + count_offset, 4);
    if (count > static_cast<unsigned int>(limit - first)) return fail(tx, EIO);
    if (allocate) {
        int reserve = is_inode ? 0 : reserved_blocks;
        if (static_cast<int>(count) <= reserve) return fail(tx, ENOSPC);
        for (id = first; id < limit && is_used(map->bytes, id); ++id) {}
        if (id == limit) return fail(tx, EIO);
        mark_used(map->bytes, id);
        --count;
    } else {
        if (id < first || id >= limit || !is_used(map->bytes, id) ||
            count == static_cast<unsigned int>(limit - first)) return fail(tx, EIO);
        map->bytes[id / 8] &= static_cast<unsigned char>(~(1U << (id % 8)));
        ++count;
    }
    put_le(super->bytes + count_offset, 4, count);
    return 0;
}

int alloc_inode(Transaction& tx, int& id) {
    return change_allocation(tx, INODE_BITMAP_BLOCK, id, 1);
}

static Block* inode_table_block(Transaction& tx, int id) {
    if (id < 0 || id >= INODE_COUNT) {
        fail(tx, EINVAL);
        return nullptr;
    }
    Block* map = access_block(tx, INODE_BITMAP_BLOCK, 0);
    if (!map) return nullptr;
    if (!is_used(map->bytes, id)) {
        fail(tx, ENOENT);
        return nullptr;
    }
    return access_block(tx, INODE_TABLE_START + id / INODES_PER_BLOCK, 1);
}

int store_inode(Transaction& tx, int id, const Inode& inode) {
    Block* table = inode_table_block(tx, id);
    if (!table) return -1;
    encode_inode(*table, id % INODES_PER_BLOCK, inode);
    return 0;
}

static int allocate_block(Transaction& tx, int& id) {
    if (change_allocation(tx, BLOCK_BITMAP_BLOCK, id, 1)) return -1;
    Block* block = access_block(tx, id, 1);
    if (!block) return -1;
    std::memset(block->bytes, 0, BLOCK_SIZE);
    return 0;
}

static Block* allocated_block(Transaction& tx, int id, int writing) {
    Block* map = access_block(tx, BLOCK_BITMAP_BLOCK, 0);
    if (!map) return nullptr;
    if (id < DATA_START || id >= BLOCK_COUNT || !is_used(map->bytes, id)) {
        fail(tx, EIO);
        return nullptr;
    }
    return access_block(tx, id, writing);
}

static int data_address(Transaction& tx, const Inode& inode, int logical, int& id) {
    if (inode.length <= 0 || inode.length > MAX_FILE_BYTES || logical < 0 ||
        logical > (inode.length - 1) / BLOCK_SIZE) return fail(tx, EINVAL);
    if (logical < DIRECT_COUNT) {
        id = inode.direct[logical];
    } else {
        Block* index = allocated_block(tx, inode.indirect, 0);
        if (!index) return -1;
        id = get_le(index->bytes + (logical - DIRECT_COUNT) * ADDRESS_BYTES, ADDRESS_BYTES);
    }
    if (id == inode.indirect) return fail(tx, EIO);
    return 0;
}

int load_data(Transaction& tx, const Inode& inode, int logical, Block& block) {
    int id;
    if (data_address(tx, inode, logical, id)) return -1;
    Block* content = allocated_block(tx, id, 0);
    if (!content) return -1;
    block = *content;
    return 0;
}

int store_data(Transaction& tx, const Inode& inode, int logical, const Block& block) {
    int id;
    if (data_address(tx, inode, logical, id)) return -1;
    Block* content = allocated_block(tx, id, 1);
    if (!content) return -1;
    *content = block;
    return 0;
}

static int resize_block_map(Transaction& tx, Inode& inode, int old_count, int new_count) {
    Block* index = nullptr;
    if (old_count > DIRECT_COUNT || new_count > DIRECT_COUNT) {
        if (old_count <= DIRECT_COUNT && allocate_block(tx, inode.indirect)) return -1;
        index = allocated_block(tx, inode.indirect, 1);
        if (!index) return -1;
    }
    for (int logical = old_count; logical < new_count; ++logical) {
        int id;
        if (allocate_block(tx, id)) return -1;
        if (logical < DIRECT_COUNT) inode.direct[logical] = id;
        else put_le(index->bytes + (logical - DIRECT_COUNT) * ADDRESS_BYTES, ADDRESS_BYTES, id);
    }
    for (int logical = old_count - 1; logical >= new_count; --logical) {
        int id;
        if (data_address(tx, inode, logical, id) ||
            change_allocation(tx, BLOCK_BITMAP_BLOCK, id, 0)) return -1;
        if (logical < DIRECT_COUNT) inode.direct[logical] = NO_BLOCK;
        else put_le(index->bytes + (logical - DIRECT_COUNT) * ADDRESS_BYTES, ADDRESS_BYTES, NO_BLOCK);
    }
    if (old_count > DIRECT_COUNT && new_count <= DIRECT_COUNT) {
        if (change_allocation(tx, BLOCK_BITMAP_BLOCK, inode.indirect, 0)) return -1;
        inode.indirect = NO_BLOCK;
    }
    return 0;
}

int resize_inode(Transaction& tx, Inode& inode, int length) {
    if (tx.error || !tx.changes) return fail(tx, EINVAL);
    if (length < 0) return fail(tx, EINVAL);
    if (length > MAX_FILE_BYTES) return fail(tx, EFBIG);
    if (inode.length < 0 || inode.length > MAX_FILE_BYTES) return fail(tx, EIO);
    if (inode.length == length) return 0;
    Inode resized = inode;
    int old_count = (inode.length + BLOCK_SIZE - 1) / BLOCK_SIZE;
    int new_count = (length + BLOCK_SIZE - 1) / BLOCK_SIZE;
    if (old_count != new_count && resize_block_map(tx, resized, old_count, new_count)) return -1;
    int boundary = length < inode.length ? length : inode.length;
    if (boundary % BLOCK_SIZE != 0) {
        int id;
        if (data_address(tx, resized, boundary / BLOCK_SIZE, id)) return -1;
        Block* last = allocated_block(tx, id, 1);
        if (!last) return -1;
        int offset = boundary % BLOCK_SIZE;
        std::memset(last->bytes + offset, 0, BLOCK_SIZE - offset);
    }
    resized.length = length;
    inode = resized;
    return 0;
}

int free_inode(Transaction& tx, int id) {
    if (id == ROOT_INODE) return fail(tx, EBUSY);
    Block* table = inode_table_block(tx, id);
    if (!table) return -1;
    int slot = id % INODES_PER_BLOCK;
    Inode inode;
    if (decode_inode(*table, slot, inode)) return fail(tx, EIO);
    if (resize_inode(tx, inode, 0) || change_allocation(tx, INODE_BITMAP_BLOCK, id, 0)) return -1;
    std::memset(table->bytes + slot * INODE_SIZE, 0, INODE_SIZE);
    return 0;
}
