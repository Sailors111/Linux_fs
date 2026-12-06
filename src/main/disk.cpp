#include "disk.hpp"

#include <cstring>

// Disk fields have fixed widths and little-endian order, independent of struct padding.
unsigned int get_le(const unsigned char* bytes, int width) {
    unsigned int value = 0;
    for (int i = width - 1; i >= 0; --i) {
        value = (value << 8) | bytes[i];
    }
    return value;
}

void put_le(unsigned char* bytes, int width, unsigned int value) {
    for (int i = 0; i < width; ++i) {
        bytes[i] = static_cast<unsigned char>(value & 255U);
        value >>= 8;
    }
}

static int is_data_address(int id) {
    return id >= DATA_START && id < BLOCK_COUNT;
}

int is_used(const unsigned char* bitmap, int id) {
    return (bitmap[id / 8] >> (id % 8)) & 1;
}

void mark_used(unsigned char* bitmap, int id) {
    bitmap[id / 8] |= static_cast<unsigned char>(1U << (id % 8));
}

int read_block(std::fstream& disk, int id, Block& block) {
    if (id < 0 || id >= BLOCK_COUNT || !disk.is_open()) {
        return -1;
    }
    disk.seekg(static_cast<long>(id) * BLOCK_SIZE);
    disk.read(reinterpret_cast<char*>(block.bytes), BLOCK_SIZE);
    return disk ? 0 : -1;
}

int write_block(std::fstream& disk, int id, const Block& block) {
    if (id < 0 || id >= BLOCK_COUNT || !disk.is_open()) {
        return -1;
    }
    disk.seekp(static_cast<long>(id) * BLOCK_SIZE);
    disk.write(reinterpret_cast<const char*>(block.bytes), BLOCK_SIZE);
    return disk ? 0 : -1;
}

void encode_initial_superblock(Block& block) {
    const SuperBlock initial = {
        {'L', 'F', 'S', '1'}, FORMAT_VERSION, BLOCK_SIZE, BLOCK_COUNT,
        INODE_SIZE, INODE_COUNT, INODE_BITMAP_BLOCK, BLOCK_BITMAP_BLOCK,
        INODE_TABLE_START, DATA_START, ROOT_INODE, INODE_COUNT - 3, BLOCK_COUNT - DATA_START - 3
    };
    std::memset(block.bytes, 0, BLOCK_SIZE);
    std::memcpy(block.bytes, initial.magic, sizeof(initial.magic));
    put_le(block.bytes + 4, 4, initial.version);
    put_le(block.bytes + 8, 4, initial.block_size);
    put_le(block.bytes + 12, 4, initial.block_count);
    put_le(block.bytes + 16, 4, initial.inode_size);
    put_le(block.bytes + 20, 4, initial.inode_count);
    put_le(block.bytes + 24, 4, initial.inode_bitmap_block);
    put_le(block.bytes + 28, 4, initial.block_bitmap_block);
    put_le(block.bytes + 32, 4, initial.inode_table_start);
    put_le(block.bytes + 36, 4, initial.data_start);
    put_le(block.bytes + 40, 4, initial.root_inode);
    put_le(block.bytes + FREE_INODES_OFFSET, 4, initial.free_inodes);
    put_le(block.bytes + FREE_BLOCKS_OFFSET, 4, initial.free_blocks);
}

void encode_inode(Block& block, int slot, const Inode& inode) {
    if (slot < 0 || slot >= INODES_PER_BLOCK) {
        return;
    }
    unsigned char* bytes = block.bytes + slot * INODE_SIZE;
    std::memset(bytes, 0, INODE_SIZE);
    bytes[0] = static_cast<unsigned char>(inode.type);
    bytes[1] = static_cast<unsigned char>(inode.permissions);
    put_le(bytes + 2, 2, inode.uid);
    put_le(bytes + 4, 4, inode.length);
    for (int i = 0; i < DIRECT_COUNT; ++i) {
        put_le(bytes + 8 + i * ADDRESS_BYTES, ADDRESS_BYTES, inode.direct[i]);
    }
    put_le(bytes + 8 + DIRECT_COUNT * ADDRESS_BYTES, ADDRESS_BYTES, inode.indirect);
}

int read_inode(std::fstream& disk, int id, Inode& inode) {
    if (id < 0 || id >= INODE_COUNT) {
        return -1;
    }
    Block block;
    if (read_block(disk, INODE_BITMAP_BLOCK, block) || !is_used(block.bytes, id) ||
        read_block(disk, INODE_TABLE_START + id / INODES_PER_BLOCK, block)) {
        return -1;
    }
    return decode_inode(block, id % INODES_PER_BLOCK, inode);
}

int decode_inode(const Block& block, int slot, Inode& inode) {
    if (slot < 0 || slot >= INODES_PER_BLOCK) {
        return -1;
    }
    const unsigned char* bytes = block.bytes + slot * INODE_SIZE;
    unsigned int length = get_le(bytes + 4, 4);
    if ((bytes[0] != TYPE_FILE && bytes[0] != TYPE_DIRECTORY) || length > MAX_FILE_BYTES ||
        (bytes[0] == TYPE_DIRECTORY && length % DIRENT_SIZE != 0)) {
        return -1;
    }
    Inode result = {};
    result.type = bytes[0];
    result.permissions = bytes[1];
    result.uid = get_le(bytes + 2, 2);
    result.length = static_cast<int>(length);
    int blocks_needed = (result.length + BLOCK_SIZE - 1) / BLOCK_SIZE;
    for (int i = 0; i < DIRECT_COUNT; ++i) {
        int address = get_le(bytes + 8 + i * ADDRESS_BYTES, ADDRESS_BYTES);
        if ((i < blocks_needed || address != NO_BLOCK) && !is_data_address(address)) {
            return -1;
        }
        result.direct[i] = address;
    }
    result.indirect = get_le(bytes + 8 + DIRECT_COUNT * ADDRESS_BYTES, ADDRESS_BYTES);
    if ((blocks_needed > DIRECT_COUNT || result.indirect != NO_BLOCK) &&
        !is_data_address(result.indirect)) {
        return -1;
    }
    inode = result;
    return 0;
}

int read_content_block(std::fstream& disk, const Inode& inode, int logical, Block& block) {
    if (inode.length <= 0 || inode.length > MAX_FILE_BYTES ||
        logical < 0 || logical > (inode.length - 1) / BLOCK_SIZE) {
        return -1;
    }
    Block bitmap;
    if (read_block(disk, BLOCK_BITMAP_BLOCK, bitmap)) {
        return -1;
    }
    int address;
    if (logical < DIRECT_COUNT) {
        address = inode.direct[logical];
    } else {
        Block index;
        if (!is_data_address(inode.indirect) || !is_used(bitmap.bytes, inode.indirect) ||
            read_block(disk, inode.indirect, index)) {
            return -1;
        }
        address = get_le(index.bytes + (logical - DIRECT_COUNT) * ADDRESS_BYTES, ADDRESS_BYTES);
    }
    if (!is_data_address(address) || !is_used(bitmap.bytes, address) || address == inode.indirect) {
        return -1;
    }
    return read_block(disk, address, block);
}

void encode_entry(Block& block, int slot, const DirEntry& entry) {
    if (slot < 0 || slot >= BLOCK_SIZE / DIRENT_SIZE) {
        return;
    }
    unsigned char* bytes = block.bytes + slot * DIRENT_SIZE;
    put_le(bytes, ADDRESS_BYTES, entry.inode);
    std::memset(bytes + ADDRESS_BYTES, 0, NAME_BYTES);
    int i = 0;
    while (i < NAME_BYTES - 1 && entry.name[i] != '\0') {
        bytes[ADDRESS_BYTES + i] = static_cast<unsigned char>(entry.name[i]);
        ++i;
    }
}

int decode_entry(const Block& block, int slot, DirEntry& entry) {
    if (slot < 0 || slot >= BLOCK_SIZE / DIRENT_SIZE) {
        return -1;
    }
    const unsigned char* bytes = block.bytes + slot * DIRENT_SIZE;
    const unsigned char* name = bytes + ADDRESS_BYTES;
    if (name[0] == 0) {
        entry = {};
        return 0;
    }
    int id = get_le(bytes, ADDRESS_BYTES);
    int length = 0;
    while (length < NAME_BYTES && name[length] != 0) {
        if (name[length] == '/') {
            return -1;
        }
        ++length;
    }
    if (id >= INODE_COUNT || length == NAME_BYTES) {
        return -1;
    }
    entry.inode = id;
    std::memset(entry.name, 0, NAME_BYTES);
    std::memcpy(entry.name, name, length);
    return 0;
}

static int count_free(const Block& bitmap, int count) {
    int free_count = 0;
    for (int id = 0; id < count; ++id) {
        if (!is_used(bitmap.bytes, id)) {
            ++free_count;
        }
    }
    return free_count;
}

int valid_image(std::fstream& disk) {
    if (!disk.is_open()) {
        return -1;
    }
    disk.seekg(0, std::ios::end);
    if (disk.tellg() != DISK_BYTES) {
        return -1;
    }
    Block superblock, expected, inode_bitmap, block_bitmap;
    encode_initial_superblock(expected);
    if (read_block(disk, SUPERBLOCK_ID, superblock) ||
        std::memcmp(superblock.bytes, expected.bytes, FREE_INODES_OFFSET) != 0 ||
        read_block(disk, INODE_BITMAP_BLOCK, inode_bitmap) ||
        read_block(disk, BLOCK_BITMAP_BLOCK, block_bitmap)) {
        return -1;
    }
    // The first 44 bytes describe the format. The two free counts vary with allocations.
    if (get_le(superblock.bytes + FREE_INODES_OFFSET, 4) != static_cast<unsigned int>(count_free(inode_bitmap, INODE_COUNT)) ||
        get_le(superblock.bytes + FREE_BLOCKS_OFFSET, 4) != static_cast<unsigned int>(count_free(block_bitmap, BLOCK_COUNT))) {
        return -1;
    }
    for (int id = 0; id < DATA_START; ++id) {
        if (!is_used(block_bitmap.bytes, id)) {
            return -1;
        }
    }
    Inode root;
    Block contents;
    if (read_inode(disk, ROOT_INODE, root) || root.type != TYPE_DIRECTORY ||
        root.length < 2 * DIRENT_SIZE || read_content_block(disk, root, 0, contents)) {
        return -1;
    }
    return 0;
}
