#define _POSIX_C_SOURCE 200809L
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>
#define MAX_CLIENTS 64
#define BUFFER_SIZE 4096

typedef struct {
    int fd;
    int id;
    int role;
    unsigned char line[BUFFER_SIZE];
    size_t line_used;
    size_t bytes;
    char label;
    struct timeval first_byte;
    int has_data;
    size_t sync_received;
} Client;

static volatile sig_atomic_t stopped = 0;

static int completed_a = 0;
static int completed_b = 0;
static double rate_a = 0.0;
static double rate_b = 0.0;

static void stop_handler(int signal_number)
{
    (void)signal_number;
    stopped = 1;
}

static int write_all(int fd, const void *data, size_t length)
{
    const unsigned char *ptr = data;

    while (length > 0) {
        ssize_t n = write(fd, ptr, length);

        if (n < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }

        if (n == 0)
            return -1;

        ptr += n;
        length -= (size_t)n;
    }

    return 0;
}

static int nonblocking(int fd)
{
    int flags = fcntl(fd, F_GETFL);

    if (flags == -1)
        return -1;

    return fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

static int print_line(Client *client)
{
    char prefix[64];

    int length = snprintf(prefix, sizeof(prefix),
                          "Client %d: ", client->id);

    if (length < 0 || (size_t)length >= sizeof(prefix))
        return -1;

    if (write_all(STDOUT_FILENO, prefix, (size_t)length) == -1 ||
        write_all(STDOUT_FILENO, client->line,
                  client->line_used) == -1 ||
        write_all(STDOUT_FILENO, "\n", 1) == -1)
        return -1;

    client->line_used = 0;
    return 0;
}

static int process_text(Client *client,
                        const unsigned char *data,
                        size_t length)
{
    if (!client->has_data) {
        gettimeofday(&client->first_byte, NULL);
        client->has_data = 1;
    }

    for (size_t i = 0; i < length; i++) {
        unsigned char ch = data[i];

        if (ch == '\n') {
            if (client->line_used > 0 &&
                print_line(client) == -1)
                return -1;
        }
        else if (ch != '\r') {
            unsigned char upper =
                (unsigned char)toupper(ch);

            if (client->label == 0 &&
                (upper == 'A' || upper == 'B'))
                client->label = (char)upper;

            client->bytes++;

            if (client->line_used == BUFFER_SIZE &&
                print_line(client) == -1)
                return -1;

            client->line[client->line_used++] = upper;
        }
    }

    return 0;
}

static void print_statistics(Client *client)
{
    if (client->line_used > 0)
        (void)print_line(client);

    if (!client->has_data)
        return;

    struct timeval end;
    gettimeofday(&end, NULL);

    double seconds =
        (double)(end.tv_sec - client->first_byte.tv_sec) +
        (double)(end.tv_usec - client->first_byte.tv_usec)
        / 1000000.0;

    if (seconds < 0.000001)
        seconds = 0.000001;

    double speed = (double)client->bytes / seconds;

    fprintf(stderr,
            "Client %d (%c): %lu bytes, %.3f s, "
            "%.1f bytes/s\n",
            client->id,
            client->label ? client->label : '?',
            (unsigned long)client->bytes,
            seconds,
            speed);

    if (client->label == 'A') {
        rate_a = speed;
        completed_a = 1;
    }
    else if (client->label == 'B') {
        rate_b = speed;
        completed_b = 1;
    }

    if (completed_a && completed_b) {
        if (rate_a > rate_b)
            fprintf(stderr,
                    "Faster in this run: client A\n");
        else if (rate_b > rate_a)
            fprintf(stderr,
                    "Faster in this run: client B\n");
        else
            fprintf(stderr,
                    "Equal rates in this run\n");

        completed_a = 0;
        completed_b = 0;
    }
}

static int sync_input(Client clients[],
                      int index, int *stage)
{
    static const char *parts[] = {
        NULL, "Hello ", "good day\n", "World\n"
    };

    static const size_t lengths[] = {
        0, 6, 9, 6
    };

    unsigned char buffer[BUFFER_SIZE];
    Client *client = &clients[index];

    ssize_t n = read(client->fd, buffer, sizeof(buffer));

    if (n == 0)
        return 1;

    if (n < 0) {
        if (errno == EINTR ||
            errno == EAGAIN ||
            errno == EWOULDBLOCK)
            return 0;

        return -1;
    }

    if (client->role == 0) {
        if (n != 1 || (buffer[0] != 1 && buffer[0] != 2))
            return -1;

        for (int i = 0; i < MAX_CLIENTS; i++) {
            if (i != index &&
                clients[i].fd != -1 &&
                clients[i].role == buffer[0])
                return -1;
        }

        client->role = buffer[0];
        fprintf(stderr,
                "Sync client %d registered\n",
                client->role);

        int first = -1;
        int second = -1;

        for (int i = 0; i < MAX_CLIENTS; i++) {
            if (clients[i].role == 1)
                first = i;

            if (clients[i].role == 2)
                second = i;
        }

        if (*stage == 0 && first != -1 && second != -1) {
            *stage = 1;
            unsigned char ack = 1;
            if (write_all(clients[first].fd, &ack, 1) == -1)
                return -1;
        }

        return 0;
    }

    int expected_role = (*stage == 2) ? 2 : 1;

    if (*stage < 1 || *stage > 3 ||
        client->role != expected_role)
        return -1;

    if ((size_t)n > lengths[*stage] -
                    client->sync_received ||
        memcmp(buffer,
               parts[*stage] + client->sync_received,
               (size_t)n) != 0)
        return -1;

    for (ssize_t i = 0; i < n; i++)
        buffer[i] = (unsigned char)toupper(buffer[i]);

    if (write_all(STDOUT_FILENO, buffer, (size_t)n) == -1)
        return -1;

    client->sync_received += (size_t)n;

    if (client->sync_received == lengths[*stage]) {
        client->sync_received = 0;

        if (*stage == 1 || *stage == 2) {
            int next_role = (*stage == 1) ? 2 : 1;
            (*stage)++;

            for (int i = 0; i < MAX_CLIENTS; i++) {
                if (clients[i].fd != -1 &&
                    clients[i].role == next_role) {
                    unsigned char ack = 1;

                    if (write_all(clients[i].fd, &ack, 1) == -1)
                        return -1;

                    break;
                }
            }
        }
        else {
            *stage = 4;
            fprintf(stderr,
                    "Sync demonstration completed\n");
        }
    }

    return 0;
}

static void disconnect_client(Client *client, int sync_mode)
{
    if (!sync_mode)
        print_statistics(client);

    fprintf(stderr,
            "Client %d disconnected\n", client->id);

    close(client->fd);

    client->fd = -1;
    client->role = 0;
    client->line_used = 0;
    client->bytes = 0;
    client->label = 0;
    client->has_data = 0;
    client->sync_received = 0;
}

static int run_server(int listener, int sync_mode)
{
    struct pollfd fds[MAX_CLIENTS + 1];
    Client clients[MAX_CLIENTS];

    int next_id = 1;
    int accepted = 0;
    int disconnected = 0;
    int stage = 0;
    int status = EXIT_SUCCESS;

    memset(clients, 0, sizeof(clients));

    for (int i = 0; i < MAX_CLIENTS; i++)
        clients[i].fd = -1;

    while (!stopped) {
        fds[0].fd = listener;
        fds[0].events = POLLIN;
        fds[0].revents = 0;

        for (int i = 0; i < MAX_CLIENTS; i++) {
            fds[i + 1].fd = clients[i].fd;
            fds[i + 1].events =
                clients[i].fd != -1 ? POLLIN : 0;
            fds[i + 1].revents = 0;
        }

        int ready = poll(fds, MAX_CLIENTS + 1, -1);

        if (ready == -1) {
            if (errno == EINTR)
                continue;

            perror("poll");
            status = EXIT_FAILURE;
            break;
        }

        if ((fds[0].revents & POLLIN) &&
            (!sync_mode || accepted < 2)) {

            for (;;) {
                if (sync_mode && accepted >= 2)
                    break;

                int slot = -1;

                for (int i = 0; i < MAX_CLIENTS; i++) {
                    if (clients[i].fd == -1) {
                        slot = i;
                        break;
                    }
                }

                if (slot == -1)
                    break;

                int fd = accept(listener, NULL, NULL);

                if (fd == -1) {
                    if (errno == EINTR)
                        continue;

                    if (errno == EAGAIN ||
                        errno == EWOULDBLOCK)
                        break;

                    perror("accept");
                    status = EXIT_FAILURE;
                    goto cleanup;
                }

                if (nonblocking(fd) == -1) {
                    perror("nonblocking client");
                    close(fd);
                    continue;
                }

                memset(&clients[slot], 0,
                       sizeof(clients[slot]));

                clients[slot].fd = fd;
                clients[slot].id = next_id++;

                accepted++;

                fprintf(stderr,
                        "Client %d connected (fd=%d)\n",
                        clients[slot].id, fd);
            }
        }

        for (int i = 0; i < MAX_CLIENTS; i++) {
            Client *client = &clients[i];

            if (client->fd == -1)
                continue;

            short events = fds[i + 1].revents;

            if (!(events & (POLLIN | POLLHUP | POLLERR)))
                continue;

            if (sync_mode) {
                int result = sync_input(clients, i, &stage);

                if (result == -1) {
                    fprintf(stderr,
                            "Sync protocol error\n");
                    status = EXIT_FAILURE;
                    goto cleanup;
                }

                if (result == 1) {
                    if ((client->role == 1 && stage < 4) ||
                        (client->role == 2 && stage < 3)) {
                        status = EXIT_FAILURE;
                        goto cleanup;
                    }

                    disconnect_client(client, 1);
                    disconnected++;
                }
            }
            else {
                unsigned char buffer[BUFFER_SIZE];

                ssize_t n = read(client->fd,
                                 buffer, sizeof(buffer));

                if (n == 0) {
                    disconnect_client(client, 0);
                }
                else if (n < 0) {
                    if (errno != EINTR &&
                        errno != EAGAIN &&
                        errno != EWOULDBLOCK) {
                        perror("read");
                        disconnect_client(client, 0);
                    }
                }
                else {
                    if (process_text(client, buffer,
                                     (size_t)n) == -1) {
                        perror("print");
                        status = EXIT_FAILURE;
                        goto cleanup;
                    }
                }
            }
        }

        if (sync_mode && stage == 4 &&
            disconnected == 2)
            break;
    }

cleanup:
    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (clients[i].fd != -1)
            close(clients[i].fd);
    }

    return status;
}

int main(int argc, char *argv[])
{
    int sync_mode = 0;

    if (argc == 2 && strcmp(argv[1], "--sync") == 0)
        sync_mode = 1;
    else if (argc != 1) {
        fprintf(stderr,
                "Usage: %s [--sync]\n", argv[0]);
        return EXIT_FAILURE;
    }

    char path[sizeof(((struct sockaddr_un *)0)->sun_path)];

    int length = snprintf(path, sizeof(path),
                          "/tmp/task31_%ld.sock",
                          (long)getuid());

    if (length < 0 || (size_t)length >= sizeof(path)) {
        fprintf(stderr, "Socket path too long\n");
        return EXIT_FAILURE;
    }

    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_handler = stop_handler;
    sigemptyset(&action.sa_mask);

    sigaction(SIGINT, &action, NULL);
    sigaction(SIGTERM, &action, NULL);
    sigaction(SIGHUP, &action, NULL);

    signal(SIGPIPE, SIG_IGN);

    int listener = socket(AF_UNIX, SOCK_STREAM, 0);

    if (listener == -1) {
        perror("socket");
        return EXIT_FAILURE;
    }

    if (nonblocking(listener) == -1) {
        perror("fcntl");
        close(listener);
        return EXIT_FAILURE;
    }

    struct sockaddr_un address;
    memset(&address, 0, sizeof(address));

    address.sun_family = AF_UNIX;
    memcpy(address.sun_path, path, (size_t)length + 1);

    if (bind(listener, (struct sockaddr *)&address,
             sizeof(address)) == -1) {
        perror("bind");
        close(listener);
        return EXIT_FAILURE;
    }

    if (listen(listener, MAX_CLIENTS) == -1) {
        perror("listen");
        close(listener);
        unlink(path);
        return EXIT_FAILURE;
    }

    printf("Server PID: %ld\n", (long)getpid());
    printf("Socket: %s\n", path);
    printf("Mode: %s\n",
           sync_mode ? "synchronized" : "poll");
    printf("Waiting for clients...\n");
    fflush(stdout);

    int status = run_server(listener, sync_mode);

    close(listener);
    unlink(path);

    return status;
}