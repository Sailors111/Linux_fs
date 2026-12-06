#include "image_lock.hpp"

#include <cerrno>
#include <climits>
#include <cstdio>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

static int exclusive(int fd) {
    if (fd >= 0 && flock(fd, LOCK_EX | LOCK_NB) < 0) {
        int error = errno;
        ::close(fd);
        errno = error;
        return -1;
    }
    return fd;
}

int lock_image(const char* path) {
    char lock_path[PATH_MAX];
    if (!*path) {
        errno = EINVAL;
        return -1;
    }
    int size = std::snprintf(lock_path, sizeof(lock_path), "%s.lock", path);
    if (size < 0 || size >= static_cast<int>(sizeof(lock_path))) {
        errno = ENAMETOOLONG;
        return -1;
    }
    return exclusive(::open(lock_path, O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600));
}

int lock_image_file(const char* path) {
    int fd = ::open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0)
        return -1;
    struct stat status;
    int result = fstat(fd, &status);
    if (result < 0 || !S_ISREG(status.st_mode)) {
        int error = result < 0 ? errno : EINVAL;
        ::close(fd);
        errno = error;
        return -1;
    }
    return exclusive(fd);
}
