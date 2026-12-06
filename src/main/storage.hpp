#pragma once

#include "disk.hpp"

struct BlockChange;
struct Transaction {
    std::fstream* disk;
    BlockChange** changes;
    int error;
};

extern int reserved_blocks;
int available_blocks(std::fstream& disk);

// Initialize with Transaction tx = {}; commit and discard both release its memory.
int begin_transaction(Transaction& tx, std::fstream& disk);
void discard_transaction(Transaction& tx);
int commit_transaction(Transaction& tx);
int alloc_inode(Transaction& tx, int& id);
int free_inode(Transaction& tx, int id);
int store_inode(Transaction& tx, int id, const Inode& inode);
int resize_inode(Transaction& tx, Inode& inode, int length);
int load_data(Transaction& tx, const Inode& inode, int logical, Block& block);
int store_data(Transaction& tx, const Inode& inode, int logical, const Block& block);
