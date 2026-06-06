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

#define MAX_CLIENTS 128
#define MAX_LINE 1024

typedef struct Master {
    char name[64];
    char dictionary_path[256];
    char **words;
    size_t word_count;
    double interval_seconds;
    int port;
    int server_fd;
    int clients[MAX_CLIENTS];
    size_t client_count;
    int running;
    pthread_t accept_thread;
    pthread_t send_thread;
    pthread_mutex_t lock;
    struct Master *next;
} Master;

static Master *masters = NULL;
static pthread_mutex_t masters_lock = PTHREAD_MUTEX_INITIALIZER;
static volatile sig_atomic_t service_running = 1;

static void handle_sigint(int sig) {
    (void)sig;
    service_running = 0;
}

static void install_signal_handlers(void) {
    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_handler = handle_sigint;
    sigemptyset(&action.sa_mask);
    sigaction(SIGINT, &action, NULL);

    signal(SIGPIPE, SIG_IGN);
}

static char *duplicate_string(const char *text) {
    size_t length = strlen(text) + 1;
    char *copy = malloc(length);
    if (copy != NULL) {
        memcpy(copy, text, length);
    }
    return copy;
}

static void trim_newline(char *text) {
    size_t length = strlen(text);
    while (length > 0 && (text[length - 1] == '\n' || text[length - 1] == '\r')) {
        text[length - 1] = '\0';
        length--;
    }
}

static int load_dictionary(const char *path, char ***words_out, size_t *count_out) {
    FILE *file = fopen(path, "r");
    if (file == NULL) {
        perror("fopen dictionary");
        return -1;
    }

    char **words = NULL;
    size_t count = 0;
    size_t capacity = 0;
    char line[MAX_LINE];

    while (fgets(line, sizeof(line), file) != NULL) {
        trim_newline(line);
        if (line[0] == '\0') {
            continue;
        }

        if (count == capacity) {
            size_t new_capacity = capacity == 0 ? 16 : capacity * 2;
            char **new_words = realloc(words, new_capacity * sizeof(char *));
            if (new_words == NULL) {
                fclose(file);
                for (size_t i = 0; i < count; i++) {
                    free(words[i]);
                }
                free(words);
                return -1;
            }
            words = new_words;
            capacity = new_capacity;
        }

        words[count] = duplicate_string(line);
        if (words[count] == NULL) {
            fclose(file);
            for (size_t i = 0; i < count; i++) {
                free(words[i]);
            }
            free(words);
            return -1;
        }
        count++;
    }

    fclose(file);
    if (count == 0) {
        free(words);
        fprintf(stderr, "Dictionary '%s' is empty.\n", path);
        return -1;
    }

    *words_out = words;
    *count_out = count;
    return 0;
}

static void sleep_seconds(Master *master, double seconds) {
    if (seconds < 0) {
        seconds = 0;
    }

    const double check_interval = 0.1;
    double remaining = seconds;
    while (master->running && remaining > 0) {
        double step = remaining < check_interval ? remaining : check_interval;
        struct timespec request;
        request.tv_sec = (time_t)step;
        request.tv_nsec = (long)((step - request.tv_sec) * 1000000000.0);
        nanosleep(&request, NULL);
        remaining -= step;
    }
}

static void remove_client_locked(Master *master, size_t index) {
    close(master->clients[index]);
    master->clients[index] = master->clients[master->client_count - 1];
    master->client_count--;
}

static int send_all(int fd, const char *message, size_t length) {
    size_t sent_total = 0;
    while (sent_total < length) {
        ssize_t sent = send(fd, message + sent_total, length - sent_total, 0);
        if (sent < 0 && errno == EINTR) {
            continue;
        }
        if (sent <= 0) {
            return -1;
        }
        sent_total += (size_t)sent;
    }
    return 0;
}

static void *accept_clients(void *arg) {
    Master *master = arg;

    while (master->running) {
        struct sockaddr_in client_addr;
        socklen_t client_len = sizeof(client_addr);
        int client_fd = accept(master->server_fd, (struct sockaddr *)&client_addr, &client_len);

        if (client_fd < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (!master->running) {
                break;
            }
            perror("accept");
            continue;
        }

        pthread_mutex_lock(&master->lock);
        if (master->client_count < MAX_CLIENTS) {
            master->clients[master->client_count++] = client_fd;
            printf("[%s] student connected from %s:%d\n",
                   master->name,
                   inet_ntoa(client_addr.sin_addr),
                   ntohs(client_addr.sin_port));
        } else {
            close(client_fd);
            fprintf(stderr, "[%s] too many students, connection refused\n", master->name);
        }
        pthread_mutex_unlock(&master->lock);
    }

    return NULL;
}

static void *send_words(void *arg) {
    Master *master = arg;
    size_t word_index = 0;

    while (master->running) {
        char message[MAX_LINE + 2];
        snprintf(message, sizeof(message), "%s\n", master->words[word_index]);
        word_index = (word_index + 1) % master->word_count;

        pthread_mutex_lock(&master->lock);
        size_t i = 0;
        while (i < master->client_count) {
            if (send_all(master->clients[i], message, strlen(message)) < 0) {
                remove_client_locked(master, i);
            } else {
                i++;
            }
        }
        pthread_mutex_unlock(&master->lock);

        sleep_seconds(master, master->interval_seconds);
    }

    return NULL;
}

static int create_server_socket(int port) {
    int server_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (server_fd < 0) {
        perror("socket");
        return -1;
    }

    int reuse = 1;
    if (setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse)) < 0) {
        perror("setsockopt");
        close(server_fd);
        return -1;
    }

    struct sockaddr_in address;
    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_ANY);
    address.sin_port = htons((uint16_t)port);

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

static Master *find_master_locked(const char *name) {
    for (Master *current = masters; current != NULL; current = current->next) {
        if (strcmp(current->name, name) == 0) {
            return current;
        }
    }
    return NULL;
}

static int port_in_use_locked(int port) {
    for (Master *current = masters; current != NULL; current = current->next) {
        if (current->port == port) {
            return 1;
        }
    }
    return 0;
}

static int add_master(const char *name, const char *dictionary_path, double interval, int port) {
    if (interval <= 0 || port <= 0 || port > 65535) {
        fprintf(stderr, "Interval must be positive and port must be between 1 and 65535.\n");
        return -1;
    }

    pthread_mutex_lock(&masters_lock);
    int invalid = find_master_locked(name) != NULL || port_in_use_locked(port);
    pthread_mutex_unlock(&masters_lock);

    if (invalid) {
        fprintf(stderr, "Master name or port is already in use.\n");
        return -1;
    }

    Master *master = calloc(1, sizeof(Master));
    if (master == NULL) {
        return -1;
    }

    snprintf(master->name, sizeof(master->name), "%s", name);
    snprintf(master->dictionary_path, sizeof(master->dictionary_path), "%s", dictionary_path);
    master->interval_seconds = interval;
    master->port = port;
    master->running = 1;
    master->server_fd = -1;
    pthread_mutex_init(&master->lock, NULL);

    if (load_dictionary(dictionary_path, &master->words, &master->word_count) < 0) {
        pthread_mutex_destroy(&master->lock);
        free(master);
        return -1;
    }

    master->server_fd = create_server_socket(port);
    if (master->server_fd < 0) {
        for (size_t i = 0; i < master->word_count; i++) {
            free(master->words[i]);
        }
        free(master->words);
        pthread_mutex_destroy(&master->lock);
        free(master);
        return -1;
    }

    if (pthread_create(&master->accept_thread, NULL, accept_clients, master) != 0) {
        perror("pthread_create");
        master->running = 0;
        close(master->server_fd);
        for (size_t i = 0; i < master->word_count; i++) {
            free(master->words[i]);
        }
        free(master->words);
        pthread_mutex_destroy(&master->lock);
        free(master);
        return -1;
    }

    if (pthread_create(&master->send_thread, NULL, send_words, master) != 0) {
        perror("pthread_create");
        master->running = 0;
        shutdown(master->server_fd, SHUT_RDWR);
        close(master->server_fd);
        pthread_join(master->accept_thread, NULL);
        for (size_t i = 0; i < master->word_count; i++) {
            free(master->words[i]);
        }
        free(master->words);
        pthread_mutex_destroy(&master->lock);
        free(master);
        return -1;
    }

    pthread_mutex_lock(&masters_lock);
    master->next = masters;
    masters = master;
    pthread_mutex_unlock(&masters_lock);

    printf("[%s] listening on port %d\n", master->name, master->port);
    return 0;
}

static void free_master(Master *master) {
    master->running = 0;
    shutdown(master->server_fd, SHUT_RDWR);
    close(master->server_fd);

    pthread_join(master->accept_thread, NULL);
    pthread_join(master->send_thread, NULL);

    pthread_mutex_lock(&master->lock);
    for (size_t i = 0; i < master->client_count; i++) {
        close(master->clients[i]);
    }
    pthread_mutex_unlock(&master->lock);

    for (size_t i = 0; i < master->word_count; i++) {
        free(master->words[i]);
    }
    free(master->words);
    pthread_mutex_destroy(&master->lock);
    printf("[%s] stopped\n", master->name);
    free(master);
}

static int remove_master(const char *name) {
    pthread_mutex_lock(&masters_lock);
    Master **link = &masters;
    while (*link != NULL && strcmp((*link)->name, name) != 0) {
        link = &(*link)->next;
    }

    if (*link == NULL) {
        pthread_mutex_unlock(&masters_lock);
        fprintf(stderr, "Master '%s' not found.\n", name);
        return -1;
    }

    Master *removed = *link;
    *link = removed->next;
    pthread_mutex_unlock(&masters_lock);

    free_master(removed);
    return 0;
}

static void list_masters(void) {
    pthread_mutex_lock(&masters_lock);
    if (masters == NULL) {
        puts("No active masters.");
    }

    for (Master *current = masters; current != NULL; current = current->next) {
        pthread_mutex_lock(&current->lock);
        size_t clients = current->client_count;
        pthread_mutex_unlock(&current->lock);
        printf("%s: port=%d interval=%.2f dictionary=%s students=%zu\n",
               current->name,
               current->port,
               current->interval_seconds,
               current->dictionary_path,
               clients);
    }
    pthread_mutex_unlock(&masters_lock);
}

static void stop_all_masters(void) {
    while (1) {
        pthread_mutex_lock(&masters_lock);
        Master *current = masters;
        if (current != NULL) {
            masters = current->next;
        }
        pthread_mutex_unlock(&masters_lock);

        if (current == NULL) {
            break;
        }
        free_master(current);
    }
}

static int parse_master_arg(char *arg, char **name, char **dictionary, double *interval, int *port) {
    char *last_colon = strrchr(arg, ':');
    if (last_colon == NULL) {
        return -1;
    }
    *last_colon = '\0';
    *port = atoi(last_colon + 1);

    char *middle_colon = strrchr(arg, ':');
    if (middle_colon == NULL) {
        return -1;
    }
    *middle_colon = '\0';
    *interval = atof(middle_colon + 1);

    char *first_colon = strchr(arg, ':');
    if (first_colon == NULL) {
        return -1;
    }
    *first_colon = '\0';

    *name = arg;
    *dictionary = first_colon + 1;
    return **name != '\0' && **dictionary != '\0' && *port > 0;
}

static void print_help(void) {
    puts("Commands:");
    puts("  add NAME DICTIONARY INTERVAL PORT");
    puts("  remove NAME");
    puts("  list");
    puts("  quit");
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    install_signal_handlers();

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--master") == 0 && i + 1 < argc) {
            char *copy = duplicate_string(argv[++i]);
            char *name = NULL;
            char *dictionary = NULL;
            double interval = 0;
            int port = 0;

            if (copy == NULL || !parse_master_arg(copy, &name, &dictionary, &interval, &port)) {
                fprintf(stderr, "Use --master NAME:DICTIONARY:INTERVAL:PORT\n");
                free(copy);
                stop_all_masters();
                return 1;
            }

            if (add_master(name, dictionary, interval, port) < 0) {
                free(copy);
                stop_all_masters();
                return 1;
            }
            free(copy);
        } else {
            fprintf(stderr, "Usage: %s [--master NAME:DICTIONARY:INTERVAL:PORT]...\n", argv[0]);
            return 1;
        }
    }

    print_help();
    char line[MAX_LINE];
    while (service_running) {
        printf("master-service> ");
        fflush(stdout);

        if (fgets(line, sizeof(line), stdin) == NULL) {
            break;
        }
        trim_newline(line);
        if (line[0] == '\0') {
            continue;
        }

        char command[32];
        char name[64];
        char dictionary[256];
        double interval;
        int port;

        if (sscanf(line, "add %63s %255s %lf %d", name, dictionary, &interval, &port) == 4) {
            add_master(name, dictionary, interval, port);
        } else if (sscanf(line, "remove %63s", name) == 1 && strncmp(line, "remove", 6) == 0) {
            remove_master(name);
        } else if (sscanf(line, "%31s", command) == 1 && strcmp(command, "list") == 0) {
            list_masters();
        } else if (sscanf(line, "%31s", command) == 1 &&
                   (strcmp(command, "quit") == 0 || strcmp(command, "exit") == 0 || strcmp(command, "stop") == 0)) {
            break;
        } else {
            print_help();
        }
    }

    stop_all_masters();
    return 0;
}
