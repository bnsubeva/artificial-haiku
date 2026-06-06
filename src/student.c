#define _POSIX_C_SOURCE 200809L

#include <arpa/inet.h>
#include <errno.h>
#include <limits.h>
#include <locale.h>
#include <netdb.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include <wchar.h>
#include <wctype.h>

#define MAX_WORD 256
#define MAX_LINE 1024
#define HAIKU_LINES 3

typedef struct WordNode {
    char word[MAX_WORD];
    struct WordNode *next;
} WordNode;

typedef struct WordQueue {
    WordNode *head;
    WordNode *tail;
    pthread_mutex_t lock;
    pthread_cond_t available;
} WordQueue;

typedef struct ReceiverArgs {
    const char *host;
    int port;
    WordQueue *queue;
} ReceiverArgs;

static volatile sig_atomic_t running = 1;
static const int pattern[HAIKU_LINES] = {5, 7, 5};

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

    signal(SIGPIPE, SIG_IGN);
}

static void queue_init(WordQueue *queue) {
    queue->head = NULL;
    queue->tail = NULL;
    pthread_mutex_init(&queue->lock, NULL);
    pthread_cond_init(&queue->available, NULL);
}

static void queue_push(WordQueue *queue, const char *word) {
    WordNode *node = malloc(sizeof(WordNode));
    if (node == NULL) {
        return;
    }

    snprintf(node->word, sizeof(node->word), "%s", word);
    node->next = NULL;

    pthread_mutex_lock(&queue->lock);
    if (queue->tail == NULL) {
        queue->head = node;
        queue->tail = node;
    } else {
        queue->tail->next = node;
        queue->tail = node;
    }
    pthread_cond_signal(&queue->available);
    pthread_mutex_unlock(&queue->lock);
}

static int queue_pop(WordQueue *queue, char *word_out, size_t word_size) {
    pthread_mutex_lock(&queue->lock);
    while (running && queue->head == NULL) {
        struct timespec timeout;
        clock_gettime(CLOCK_REALTIME, &timeout);
        timeout.tv_sec += 1;
        pthread_cond_timedwait(&queue->available, &queue->lock, &timeout);
    }

    if (queue->head == NULL) {
        pthread_mutex_unlock(&queue->lock);
        return 0;
    }

    WordNode *node = queue->head;
    queue->head = node->next;
    if (queue->head == NULL) {
        queue->tail = NULL;
    }
    pthread_mutex_unlock(&queue->lock);

    snprintf(word_out, word_size, "%s", node->word);
    free(node);
    return 1;
}

static int connect_to_host(const char *host, int port) {
    char port_text[16];
    snprintf(port_text, sizeof(port_text), "%d", port);

    struct addrinfo hints;
    struct addrinfo *result = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;

    int status = getaddrinfo(host, port_text, &hints, &result);
    if (status != 0) {
        fprintf(stderr, "getaddrinfo: %s\n", gai_strerror(status));
        return -1;
    }

    int fd = -1;
    for (struct addrinfo *addr = result; addr != NULL; addr = addr->ai_next) {
        fd = socket(addr->ai_family, addr->ai_socktype, addr->ai_protocol);
        if (fd < 0) {
            continue;
        }

        if (connect(fd, addr->ai_addr, addr->ai_addrlen) == 0) {
            break;
        }

        close(fd);
        fd = -1;
    }

    freeaddrinfo(result);
    return fd;
}

static void trim_newline(char *text) {
    size_t length = strlen(text);
    while (length > 0 && (text[length - 1] == '\n' || text[length - 1] == '\r')) {
        text[length - 1] = '\0';
        length--;
    }
}

static void *receive_words(void *arg) {
    ReceiverArgs *receiver = arg;

    while (running) {
        int fd = connect_to_host(receiver->host, receiver->port);
        if (fd < 0) {
            fprintf(stderr, "[student] master %s:%d unavailable\n", receiver->host, receiver->port);
            sleep(2);
            continue;
        }

        printf("[student] connected to master %s:%d\n", receiver->host, receiver->port);
        FILE *stream = fdopen(fd, "r");
        if (stream == NULL) {
            close(fd);
            sleep(1);
            continue;
        }

        char line[MAX_LINE];
        while (running && fgets(line, sizeof(line), stream) != NULL) {
            trim_newline(line);
            if (line[0] != '\0') {
                queue_push(receiver->queue, line);
            }
        }

        fclose(stream);
        if (running) {
            sleep(1);
        }
    }

    return NULL;
}

static void now_text(char *buffer, size_t size) {
    time_t now = time(NULL);
    struct tm local_time;
    localtime_r(&now, &local_time);
    strftime(buffer, size, "%Y-%m-%d %H:%M:%S", &local_time);
}

static void capitalize_first_letter(char *text, size_t capacity) {
    mbstate_t state;
    memset(&state, 0, sizeof(state));

    wchar_t first;
    size_t old_length = mbrtowc(&first, text, MB_CUR_MAX, &state);
    if (old_length == (size_t)-1 || old_length == (size_t)-2 || old_length == 0) {
        return;
    }

    wchar_t uppercase = towupper(first);
    char encoded[MB_LEN_MAX];
    memset(&state, 0, sizeof(state));
    size_t new_length = wcrtomb(encoded, uppercase, &state);
    if (new_length == (size_t)-1) {
        return;
    }

    size_t text_length = strlen(text);
    if (text_length - old_length + new_length + 1 > capacity) {
        return;
    }

    if (new_length != old_length) {
        memmove(text + new_length, text + old_length, text_length - old_length + 1);
    }
    memcpy(text, encoded, new_length);
}

static void send_to_librarian(const char *host, int port, const char *student_name, char lines[HAIKU_LINES][MAX_LINE]) {
    int fd = connect_to_host(host, port);
    if (fd < 0) {
        fprintf(stderr, "[student] librarian unavailable\n");
        return;
    }

    char timestamp[64];
    now_text(timestamp, sizeof(timestamp));

    dprintf(fd,
            "student=%s\nreceived_at=%s\n%s\n%s\n%s\n---END---\n",
            student_name,
            timestamp,
            lines[0],
            lines[1],
            lines[2]);
    close(fd);
}

static void compose_haiku(WordQueue *queue, const char *student_name, const char *librarian_host, int librarian_port) {
    char line_words[7][MAX_WORD];
    char haiku[HAIKU_LINES][MAX_LINE];
    int line_index = 0;
    int word_index = 0;

    while (running) {
        char word[MAX_WORD];
        if (!queue_pop(queue, word, sizeof(word))) {
            continue;
        }

        snprintf(line_words[word_index], sizeof(line_words[word_index]), "%s", word);
        word_index++;

        if (word_index == pattern[line_index]) {
            haiku[line_index][0] = '\0';
            size_t used = 0;
            for (int i = 0; i < word_index; i++) {
                if (i > 0 && used < sizeof(haiku[line_index]) - 1) {
                    haiku[line_index][used++] = ' ';
                }

                size_t available = sizeof(haiku[line_index]) - used - 1;
                size_t word_length = strlen(line_words[i]);
                size_t copy_length = word_length < available ? word_length : available;
                memcpy(haiku[line_index] + used, line_words[i], copy_length);
                used += copy_length;
                haiku[line_index][used] = '\0';
            }

            capitalize_first_letter(haiku[line_index], sizeof(haiku[line_index]));
            puts(haiku[line_index]);
            line_index++;
            word_index = 0;

            if (line_index == HAIKU_LINES) {
                puts("");
                if (librarian_host != NULL) {
                    send_to_librarian(librarian_host, librarian_port, student_name, haiku);
                }
                line_index = 0;
            }
        }
    }
}

static void usage(const char *program) {
    fprintf(stderr,
            "Usage: %s HOST PORT... [--name NAME] [--librarian HOST PORT] [--no-librarian]\n",
            program);
}

int main(int argc, char **argv) {
    if (argc < 3) {
        usage(argv[0]);
        return 1;
    }

    setlocale(LC_CTYPE, "");
    install_signal_handlers();

    const char *host = argv[1];
    const char *student_name = "student";
    const char *librarian_host = "127.0.0.1";
    int librarian_port = 9000;
    int no_librarian = 0;

    int *ports = calloc((size_t)argc, sizeof(int));
    ReceiverArgs *receiver_args = calloc((size_t)argc, sizeof(ReceiverArgs));
    if (ports == NULL || receiver_args == NULL) {
        free(ports);
        free(receiver_args);
        return 1;
    }

    int port_count = 0;
    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--name") == 0 && i + 1 < argc) {
            student_name = argv[++i];
        } else if (strcmp(argv[i], "--librarian") == 0 && i + 2 < argc) {
            librarian_host = argv[++i];
            librarian_port = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--no-librarian") == 0) {
            no_librarian = 1;
        } else {
            int port = atoi(argv[i]);
            if (port <= 0 || port > 65535) {
                usage(argv[0]);
                free(ports);
                free(receiver_args);
                return 1;
            }
            ports[port_count++] = port;
        }
    }

    if (port_count == 0) {
        usage(argv[0]);
        free(ports);
        free(receiver_args);
        return 1;
    }

    if (!no_librarian && (librarian_port <= 0 || librarian_port > 65535)) {
        fprintf(stderr, "Librarian port must be between 1 and 65535.\n");
        free(ports);
        free(receiver_args);
        return 1;
    }

    WordQueue queue;
    queue_init(&queue);

    for (int i = 0; i < port_count; i++) {
        receiver_args[i].host = host;
        receiver_args[i].port = ports[i];
        receiver_args[i].queue = &queue;
        pthread_t thread;
        if (pthread_create(&thread, NULL, receive_words, &receiver_args[i]) == 0) {
            pthread_detach(thread);
        }
    }

    compose_haiku(&queue, student_name, no_librarian ? NULL : librarian_host, librarian_port);

    pthread_cond_broadcast(&queue.available);
    free(ports);
    return 0;
}
