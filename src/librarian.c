#define _POSIX_C_SOURCE 200809L

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define BUFFER_SIZE 4096

static volatile sig_atomic_t running = 1;
static pthread_mutex_t log_lock = PTHREAD_MUTEX_INITIALIZER;
static const char *log_path = "haiku_library.log";

typedef struct ClientArgs {
    int fd;
    struct sockaddr_in address;
} ClientArgs;

static void handle_sigint(int sig) {
    (void)sig;
    running = 0;
}

static void install_signal_handlers(void) {
    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_handler = handle_sigint;
    sigemptyset(&action.sa_mask);
    sigaction(SIGINT, &action, NULL);
}

static void now_text(char *buffer, size_t size) {
    time_t now = time(NULL);
    struct tm local_time;
    localtime_r(&now, &local_time);
    strftime(buffer, size, "%Y-%m-%d %H:%M:%S", &local_time);
}

static void *handle_client(void *arg) {
    ClientArgs *client = arg;
    char *message = NULL;
    size_t message_size = 0;
    char buffer[BUFFER_SIZE];

    while (1) {
        ssize_t received = recv(client->fd, buffer, sizeof(buffer) - 1, 0);
        if (received <= 0) {
            break;
        }

        char *new_message = realloc(message, message_size + (size_t)received + 1);
        if (new_message == NULL) {
            free(message);
            close(client->fd);
            free(client);
            return NULL;
        }

        message = new_message;
        memcpy(message + message_size, buffer, (size_t)received);
        message_size += (size_t)received;
        message[message_size] = '\0';
    }

    close(client->fd);

    if (message != NULL && message_size > 0) {
        char timestamp[64];
        now_text(timestamp, sizeof(timestamp));

        pthread_mutex_lock(&log_lock);
        FILE *log_file = fopen(log_path, "a");
        if (log_file != NULL) {
            fprintf(log_file,
                    "===== Artificial Haiku =====\n"
                    "logged_at=%s\n"
                    "source=%s:%d\n"
                    "%s\n\n",
                    timestamp,
                    inet_ntoa(client->address.sin_addr),
                    ntohs(client->address.sin_port),
                    message);
            fclose(log_file);
            printf("[librarian] saved haiku from %s:%d\n",
                   inet_ntoa(client->address.sin_addr),
                   ntohs(client->address.sin_port));
        } else {
            perror("fopen log");
        }
        pthread_mutex_unlock(&log_lock);
    }

    free(message);
    free(client);
    return NULL;
}

static int create_server_socket(const char *host, int port) {
    int server_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (server_fd < 0) {
        perror("socket");
        return -1;
    }

    int reuse = 1;
    setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

    struct sockaddr_in address;
    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_port = htons((uint16_t)port);

    if (inet_pton(AF_INET, host, &address.sin_addr) != 1) {
        fprintf(stderr, "Invalid host/IP: %s\n", host);
        close(server_fd);
        return -1;
    }

    if (bind(server_fd, (struct sockaddr *)&address, sizeof(address)) < 0) {
        perror("bind");
        close(server_fd);
        return -1;
    }

    if (listen(server_fd, 16) < 0) {
        perror("listen");
        close(server_fd);
        return -1;
    }

    return server_fd;
}

static void usage(const char *program) {
    fprintf(stderr, "Usage: %s [--host IP] [--port PORT] [--log FILE]\n", program);
}

int main(int argc, char **argv) {
    install_signal_handlers();

    const char *host = "127.0.0.1";
    int port = 9000;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--host") == 0 && i + 1 < argc) {
            host = argv[++i];
        } else if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            port = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--log") == 0 && i + 1 < argc) {
            log_path = argv[++i];
        } else {
            usage(argv[0]);
            return 1;
        }
    }

    if (port <= 0 || port > 65535) {
        fprintf(stderr, "Port must be between 1 and 65535.\n");
        return 1;
    }

    int server_fd = create_server_socket(host, port);
    if (server_fd < 0) {
        return 1;
    }

    printf("[librarian] listening on %s:%d\n", host, port);
    printf("[librarian] logging to %s\n", log_path);

    while (running) {
        ClientArgs *client = calloc(1, sizeof(ClientArgs));
        if (client == NULL) {
            break;
        }

        socklen_t address_len = sizeof(client->address);
        client->fd = accept(server_fd, (struct sockaddr *)&client->address, &address_len);
        if (client->fd < 0) {
            free(client);
            if (errno == EINTR) {
                continue;
            }
            if (!running) {
                break;
            }
            perror("accept");
            continue;
        }

        pthread_t thread;
        if (pthread_create(&thread, NULL, handle_client, client) == 0) {
            pthread_detach(thread);
        } else {
            close(client->fd);
            free(client);
        }
    }

    close(server_fd);
    return 0;
}
