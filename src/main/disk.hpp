#pragma once

#include <fstream>
#include "parameters.hpp"

struct Block {
    unsigned char bytes[BLOCK_SIZE];
};

struct SuperBlock {
    char magic[4];
    int version;
    int block_size;
    int block_count;
    int inode_size;
    int inode_count;
    int inode_bitmap_block;
    int block_bitmap_block;
    int inode_table_start;
    int data_start;
    int root_inode;
    int free_inodes;
    int free_blocks;
};

struct InodeBitmap {
    unsigned char bits[(INODE_COUNT + 7) / 8];
};

struct BlockBitmap {
    unsigned char bits[(BLOCK_COUNT + 7) / 8];
};

struct Inode {
    int type;
    int permissions;
    int uid;
    int length;
    int direct[DIRECT_COUNT];
    int indirect;
};

struct DirEntry {
    int inode;
    char name[NAME_BYTES];
};

struct DataBlock {
    Block contents;
    int dirty;
};

// All block, inode and directory reads return 0 on success and -1 on failure.
int read_block(std::fstream& disk, int id, Block& block);
int write_block(std::fstream& disk, int id, const Block& block);
int read_inode(std::fstream& disk, int id, Inode& inode);
int decode_inode(const Block& block, int slot, Inode& inode);
int read_content_block(std::fstream& disk, const Inode& inode, int logical, Block& block);
int valid_image(std::fstream& disk);

unsigned int get_le(const unsigned char* bytes, int width);
void put_le(unsigned char* bytes, int width, unsigned int value);
int is_used(const unsigned char* bitmap, int id);
void encode_initial_superblock(Block& block);
void mark_used(unsigned char* bitmap, int id);
void encode_inode(Block& block, int slot, const Inode& inode);
void encode_entry(Block& block, int slot, const DirEntry& entry);
int decode_entry(const Block& block, int slot, DirEntry& entry);
