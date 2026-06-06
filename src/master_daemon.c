#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

static void usage(const char *program) {
    fprintf(stderr,
            "Usage: %s [--fifo PATH] [--pid PATH] [--log PATH] "
            "[--master NAME:DICTIONARY:INTERVAL:PORT]...\n",
            program);
}

static int write_pid_file(const char *path) {
    FILE *file = fopen(path, "w");
    if (file == NULL) {
        return -1;
    }
    fprintf(file, "%ld\n", (long)getpid());
    fclose(file);
    return 0;
}

static int daemonize(void) {
    pid_t pid = fork();
    if (pid < 0) {
        return -1;
    }
    if (pid > 0) {
        exit(EXIT_SUCCESS);
    }

    if (setsid() < 0) {
        return -1;
    }

    signal(SIGHUP, SIG_IGN);
    pid = fork();
    if (pid < 0) {
        return -1;
    }
    if (pid > 0) {
        exit(EXIT_SUCCESS);
    }

    umask(0);
    return 0;
}

int main(int argc, char **argv) {
    const char *fifo_path = "/tmp/haiku-master.fifo";
    const char *pid_path = "/tmp/haiku-master.pid";
    const char *log_path = "haiku_master.log";
    int master_arg_start = 1;

    while (master_arg_start < argc) {
        if (strcmp(argv[master_arg_start], "--fifo") == 0 && master_arg_start + 1 < argc) {
            fifo_path = argv[master_arg_start + 1];
            master_arg_start += 2;
        } else if (strcmp(argv[master_arg_start], "--pid") == 0 && master_arg_start + 1 < argc) {
            pid_path = argv[master_arg_start + 1];
            master_arg_start += 2;
        } else if (strcmp(argv[master_arg_start], "--log") == 0 && master_arg_start + 1 < argc) {
            log_path = argv[master_arg_start + 1];
            master_arg_start += 2;
        } else {
            break;
        }
    }

    for (int i = master_arg_start; i < argc; i += 2) {
        if (strcmp(argv[i], "--master") != 0 || i + 1 >= argc) {
            usage(argv[0]);
            return 1;
        }
    }

    char service_path[PATH_MAX];
    if (realpath("./haiku_master_service", service_path) == NULL) {
        perror("realpath haiku_master_service");
        return 1;
    }

    char absolute_log_path[PATH_MAX];
    if (log_path[0] == '/') {
        if (strlen(log_path) >= sizeof(absolute_log_path)) {
            fprintf(stderr, "Log path is too long.\n");
            return 1;
        }
        snprintf(absolute_log_path, sizeof(absolute_log_path), "%s", log_path);
    } else {
        char current_directory[PATH_MAX];
        if (getcwd(current_directory, sizeof(current_directory)) == NULL) {
            perror("getcwd");
            return 1;
        }
        if (strlen(current_directory) + strlen(log_path) + 2 > sizeof(absolute_log_path)) {
            fprintf(stderr, "Log path is too long.\n");
            return 1;
        }
        strcpy(absolute_log_path, current_directory);
        strcat(absolute_log_path, "/");
        strcat(absolute_log_path, log_path);
    }

    if (daemonize() < 0) {
        perror("daemonize");
        return 1;
    }

    unlink(fifo_path);
    if (mkfifo(fifo_path, 0600) < 0) {
        return 1;
    }

    if (write_pid_file(pid_path) < 0) {
        unlink(fifo_path);
        return 1;
    }

    int fifo_fd = open(fifo_path, O_RDWR);
    int log_fd = open(absolute_log_path, O_WRONLY | O_CREAT | O_APPEND, 0644);
    int null_fd = open("/dev/null", O_RDONLY);
    if (fifo_fd < 0 || log_fd < 0 || null_fd < 0) {
        unlink(fifo_path);
        unlink(pid_path);
        return 1;
    }

    char **service_argv = calloc((size_t)(argc - master_arg_start + 2), sizeof(char *));
    if (service_argv == NULL) {
        unlink(fifo_path);
        unlink(pid_path);
        return 1;
    }

    int service_argc = 0;
    service_argv[service_argc++] = service_path;
    for (int i = master_arg_start; i < argc; i++) {
        service_argv[service_argc++] = argv[i];
    }
    service_argv[service_argc] = NULL;

    pid_t child = fork();
    if (child == 0) {
        dup2(fifo_fd, STDIN_FILENO);
        dup2(log_fd, STDOUT_FILENO);
        dup2(log_fd, STDERR_FILENO);
        close(null_fd);
        close(fifo_fd);
        close(log_fd);
        execv(service_path, service_argv);
        _exit(127);
    }

    if (child < 0) {
        free(service_argv);
        unlink(fifo_path);
        unlink(pid_path);
        return 1;
    }

    dup2(null_fd, STDIN_FILENO);
    dup2(log_fd, STDOUT_FILENO);
    dup2(log_fd, STDERR_FILENO);
    close(null_fd);
    close(log_fd);

    int status;
    while (waitpid(child, &status, 0) < 0 && errno == EINTR) {
    }

    close(fifo_fd);
    unlink(fifo_path);
    unlink(pid_path);
    free(service_argv);
    return 0;
}
