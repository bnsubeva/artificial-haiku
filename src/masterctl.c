#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static void usage(const char *program) {
    fprintf(stderr,
            "Usage: %s [--fifo PATH] COMMAND [ARGUMENTS...]\n"
            "Commands: add, remove, list, stop\n",
            program);
}

int main(int argc, char **argv) {
    const char *fifo_path = "/tmp/haiku-master.fifo";
    int command_start = 1;

    if (argc >= 3 && strcmp(argv[1], "--fifo") == 0) {
        fifo_path = argv[2];
        command_start = 3;
    }

    if (command_start >= argc) {
        usage(argv[0]);
        return 1;
    }

    int fifo_fd = open(fifo_path, O_WRONLY | O_NONBLOCK);
    if (fifo_fd < 0) {
        if (errno == ENXIO || errno == ENOENT) {
            fprintf(stderr, "Haiku Master daemon is not running.\n");
        } else {
            perror("open control fifo");
        }
        return 1;
    }

    for (int i = command_start; i < argc; i++) {
        if (i > command_start && dprintf(fifo_fd, " ") < 0) {
            close(fifo_fd);
            return 1;
        }
        if (dprintf(fifo_fd, "%s", argv[i]) < 0) {
            close(fifo_fd);
            return 1;
        }
    }

    if (dprintf(fifo_fd, "\n") < 0) {
        close(fifo_fd);
        return 1;
    }

    close(fifo_fd);
    return 0;
}
