#include "files.hpp"
#include "format.hpp"
#include "image_lock.hpp"

#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/stat.h>
#include <unistd.h>

static const char HELP[] =
    "help             Show all supported commands and their usage.\n"
    "pwd              Print the current directory path.\n"
    "ls [PATH]        List visible directory entries or show a file. Defaults to '.'.\n"
    "cd [PATH]        Change directory. Omit PATH to go to your home directory.\n"
    "mkdir PATH       Create a directory.\n"
    "rmdir PATH       Remove an empty directory.\n"
    "opendir PATH     Open a directory and print its descriptor.\n"
    "closedir FD      Close an open directory descriptor.\n"
    "create PATH      Create an empty file.\n"
    "rm PATH          Remove a file after all its descriptors have been closed.\n"
    "open PATH        Open a file for reading and writing and print its descriptor.\n"
    "close FD         Write back pending changes and close the file descriptor.\n"
    "read FD [BYTES]  Read up to BYTES bytes. Omit BYTES to read to end of file.\n"
    "write FD TEXT    Write TEXT at the current position and advance the position.\n"
    "seek FD OFFSET   Set the read/write position to OFFSET bytes from the start.\n"
    "flush [FD]       Write back changes for one file, or all open files if omitted.\n"
    "whoami           Print the current user name.\n"
    "useradd NAME     Create a user and their home directory (root only).\n"
    "su NAME          Switch to NAME, close open descriptors, and enter their home.\n"
    "exit             Write back pending changes, close descriptors, and exit.\n"
    "\n"
    "FD is the numeric descriptor printed by open or opendir.\n"
    "Brackets mark optional arguments.";

static int invalid_argument() {
    errno = EINVAL;
    return -1;
}

// 只消耗单词后的一个分隔符，使 write 可以保留正文开头和结尾的空格。
static char* take_word(char*& rest) {
    char* word = rest + std::strspn(rest, " \t");
    rest = word + std::strcspn(word, " \t");
    if (*rest != '\0')
        *rest++ = '\0';
    return word;
}

static int number(const char* word, int& value) {
    char* end;
    errno = 0;
    long parsed = std::strtol(word, &end, 10);
    if (errno || *word == '\0' || *end != '\0' || parsed < 0 || parsed > INT_MAX)
        return invalid_argument();
    value = static_cast<int>(parsed);
    return 0;
}

static int is(const char* left, const char* right) {
    return std::strcmp(left, right) == 0;
}

static int handle_command(std::fstream& disk, OpenFiles& files, const char* command, char* args) {
    if (is(command, "flush") && !*args)
        return flush_handles(disk, files, -1);
    int fd;
    if (number(take_word(args), fd) != 0)
        return -1;
    if (is(command, "write"))
        return write_handle(disk, files, fd, args, static_cast<int>(std::strlen(args)));
    args += std::strspn(args, " \t");
    if (is(command, "read") || is(command, "seek")) {
        int count = -1;
        if ((*args || is(command, "seek")) && number(args, count) < 0)
            return -1;
        return is(command, "seek") ? seek_handle(files, fd, count) : read_handle(disk, files, fd, count);
    }
    if (*args)
        return invalid_argument();
    if (is(command, "flush"))
        return flush_handles(disk, files, fd);
    return close_handle(disk, files, fd, is(command, "closedir") ? TYPE_DIRECTORY : TYPE_FILE);
}

static int dispatch(std::fstream& disk, Session& session, OpenFiles& files, const char* command, char* args) {
    if (is(command, "cd")) {
        if (*args)
            return change_directory(disk, session, args);
        char home[sizeof("/home/") + NAME_BYTES];
        if (session.uid == 0)
            std::strcpy(home, "/root");
        else
            std::snprintf(home, sizeof(home), "/home/%s", session.username);
        return change_directory(disk, session, home);
    }
    if (is(command, "ls"))
        return list_path(disk, session, *args ? args : ".");
    if (is(command, "mkdir") || is(command, "create"))
        return create_node(disk, session, args, is(command, "mkdir") ? TYPE_DIRECTORY : TYPE_FILE);
    if (is(command, "rmdir") || is(command, "rm"))
        return remove_node(disk, session, args, is(command, "rmdir") ? TYPE_DIRECTORY : TYPE_FILE, files.counts);
    if (is(command, "open") || is(command, "opendir")) {
        int fd = open_path(disk, session, files, args, is(command, "open") ? TYPE_FILE : TYPE_DIRECTORY);
        if (fd < 0)
            return -1;
        return std::printf("%d\n", fd) < 0 ? -1 : 0;
    }
    if (is(command, "read") || is(command, "write") || is(command, "seek") ||
        is(command, "close") || is(command, "closedir") || is(command, "flush"))
        return handle_command(disk, files, command, args);
    if (is(command, "useradd"))
        return add_user(disk, session, args);
    if (is(command, "su")) {
        Session next = session;
        if (select_user(disk, next, args) < 0 || close_all(disk, files) < 0)
            return -1;
        session = next;
        return 0;
    }
    if (*args)
        return invalid_argument();
    if (is(command, "whoami"))
        return std::puts(session.username) == EOF ? -1 : 0;
    if (is(command, "pwd"))
        return std::puts(session.cwd_path) == EOF ? -1 : 0;
    if (is(command, "help"))
        return std::puts(HELP) == EOF ? -1 : 0;
    std::fprintf(stderr, "Unknown command '%s'. Type help for available commands.\n", command);
    return 0;
}

static int run_shell(std::fstream& disk) {
    Session session = {ROOT_INODE, "/", 0, "root"};
    OpenFiles files = {};
    static char line[MAX_FILE_BYTES + DIRECTORY_PATH_BYTES + 64];
    while (1) {
        if (isatty(STDIN_FILENO)) {
            std::printf("%s:%s $ ", session.username, session.cwd_path);
            std::fflush(stdout);
        }
        if (std::fgets(line, sizeof(line), stdin) == nullptr)
            break;
        if (std::strchr(line, '\n') == nullptr && !std::feof(stdin)) {
            int ch = std::getchar();
            while (ch != '\n' && ch != EOF)
                ch = std::getchar();
            std::fprintf(stderr, "Command line too long\n");
            continue;
        }
        size_t end = std::strlen(line);
        if (end > 0 && line[end - 1] == '\n')
            line[--end] = '\0';
        if (end > 0 && line[end - 1] == '\r')
            line[end - 1] = '\0';
        char* args = line;
        char* command = take_word(args);
        if (!*command)
            continue;
        args += std::strspn(args, " \t");
        if (!is(command, "write")) {
            size_t length = std::strlen(args);
            while (length && (args[length - 1] == ' ' || args[length - 1] == '\t'))
                args[--length] = '\0';
        }
        if (is(command, "exit") && !*args) {
            if (close_all(disk, files) == 0)
                return 0;
            std::perror("exit");
        } else if (dispatch(disk, session, files, command, args) < 0) {
            std::fprintf(stderr, "%s: %s%s%s\n", command, args, *args ? ": " : "", std::strerror(errno));
        }
        std::fflush(stdout);
    }
    if (close_all(disk, files) != 0) {
        std::perror("flush");
        return 1;
    }
    return std::ferror(stdin) ? 1 : 0;
}

static int mount_image(std::fstream& disk, const char* path) {
    struct stat status;
    if (lstat(path, &status) < 0) {
        if (errno != ENOENT || format_disk(path) != 0)
            return -1;
    }
    int file_lock = lock_image_file(path);
    if (file_lock < 0)
        return -1;
    disk.open(path, std::ios::in | std::ios::out | std::ios::binary);
    if (disk.is_open() && valid_image(disk) == 0)
        return file_lock;
    int error = disk.is_open() ? EINVAL : errno;
    ::close(file_lock);
    errno = error;
    return -1;
}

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
    std::fstream disk;
    int file_lock = mount_image(disk, path);
    if (file_lock < 0) {
        std::perror(path);
        return 1;
    }
    int status = run_shell(disk);
    disk.close();
    ::close(file_lock);
    ::close(lock);
    return status;
}
