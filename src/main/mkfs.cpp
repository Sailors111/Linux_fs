#include "format.hpp"
#include "image_lock.hpp"
#include "parameters.hpp"

#include <cerrno>
#include <cstdio>
#include <unistd.h>

int main(int argc, char* argv[]) {
    if (argc > 2) {
        std::fprintf(stderr, "Usage: %s [IMAGE]\n", argv[0]);
        return 2;
    }
    const char* path = argc == 2 ? argv[1] : "disk.txt";
    int lock = lock_image(path);
    if (lock < 0) {
        std::perror(path);
        return 1;
    }
    int file_lock = lock_image_file(path);
    if ((file_lock < 0 && errno != ENOENT) || format_disk(path) != 0) {
        std::perror(path);
        return 1;
    }
    if (file_lock >= 0)
        ::close(file_lock);
    ::close(lock);
    std::printf("Formatted %s (%d bytes).\n", path, DISK_BYTES);
    return 0;
}
