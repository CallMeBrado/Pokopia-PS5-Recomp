/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Exercise the actual uploader in an empty host directory. The transport
 * below captures HTTP in memory. No socket or reporting thread is created. */
#include <assert.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#undef GAME_DATA_DIR
#define GAME_DATA_DIR "."
#define PORT_TEST_STAGE
#undef GAME_REPORT_PROJECT
#define GAME_REPORT_PROJECT "synthetic-test"

static char request[1024 * 1024];
static size_t request_size;
static unsigned attempts;
static int response;
static const char *reply;

static int test_socket(int domain, int type, int protocol)
{
    assert(domain == AF_INET && type == SOCK_STREAM && protocol == 0);
    ++attempts;
    request_size = 0;
    reply = response == 200 ? "HTTP/1.1 200 OK\r\n\r\n{}" : "HTTP/1.1 503 Unavailable\r\n\r\n";
    return open("synthetic.log", O_RDWR); /* A valid fd for fcntl and close. */
}

static int test_connect(int fd, const struct sockaddr *to, socklen_t len)
{
    assert(fd >= 0 && len == sizeof(struct sockaddr_in));
    assert(((const struct sockaddr_in *)to)->sin_addr.s_addr == htonl(INADDR_LOOPBACK));
    return 0;
}

static int test_poll(struct pollfd *fds, nfds_t n, int timeout)
{
    assert(n == 1 && timeout > 0);
    fds[0].revents = fds[0].events;
    return 1;
}

static ssize_t test_send(int fd, const void *buf, size_t n, int flags)
{
    assert(fd >= 0 && !flags && request_size + n < sizeof request);
    memcpy(request + request_size, buf, n);
    request_size += n;
    request[request_size] = 0;
    return (ssize_t)n;
}

static ssize_t test_recv(int fd, void *buf, size_t n, int flags)
{
    assert(fd >= 0 && !flags);
    if (n > strlen(reply)) n = strlen(reply);
    memcpy(buf, reply, n);
    reply += n;
    return (ssize_t)n;
}

#define socket test_socket
#define connect test_connect
#define send test_send
#define recv test_recv
#define poll test_poll
#include "telemetry.c"
#undef poll
#undef recv
#undef send
#undef connect
#undef socket

unsigned pokopia_render_height_running = 1080;

void game_hook_stage(char *dest, size_t size)
{
    snprintf(dest, size, "1-1");
}

static const char *body(void)
{
    const char *len = strstr(request, "Content-Length: ");
    const char *json = strstr(request, "\r\n\r\n");
    assert(strstr(request, "POST /api/v1/ingest HTTP/1.1") == request && json && len);
    json += 4;
    assert(strtoul(len + strlen("Content-Length: "), NULL, 10) == strlen(json));
    assert(*json == '{' && json[strlen(json) - 1] == '}');
    return json;
}

static void append(const char *s)
{
    FILE *file = fopen(log_path, "ab");
    assert(file && fputs(s, file) >= 0 && !fclose(file));
}

static void large_log(void)
{
    FILE *file = fopen(log_path, "wb");
    assert(file);
    fputs("startup-marker\n", file);
    for (int i = 0; i < 25000; ++i)
        fputs("loading resources and compiling graphics\n", file);
    fputs("ERROR: early fault\nWarning: file unavailable\n", file);
    for (int i = 0; i < 2500; ++i)
        fputs("normal status line during play\n", file);
    fputs("Error: Software keyboard: private-typed\nWarning: COOKIE: private-cookie\n"
          "Failed token=private-token\nError: https://invalid.example/private-url\n"
          "tail-marker\nWarning: split", file);
    assert(ftell(file) > FINAL_TAIL && !fclose(file));

    port_report_present(60);
    port_report_missing("abcd1234abcd1234", 0);
    port_report_missing("abcd1234abcd1234", 0);
    port_report_missing("abcd1234abcd1235", 6);
    observe_diagnostics(1000);
    for (unsigned second = 2; second <= 6; ++second) {
        for (int i = 0; i < 40; ++i) port_report_present(60);
        observe_diagnostics(1000 * second);
    }
    assert(diag.dirty && diag.low == 1 && diag.warnings == 1 && diag.errors == 1);
    assert(diag.missed == 1 && diag.slow);
    response = 503;
    report();
    assert(attempts == 1 && !log_sent && diag.dirty && !routine_bytes && report_failed);
    const char *json = body();
    assert(strstr(json, "\"stage\":\"1-1\"") && strstr(json, "\"fps\":40.0"));
    assert(strstr(json, "\"missing_shaders\":1") && strstr(json, "\"low_fps\":1"));
    assert(strstr(json, "\"warnings\":1") && strstr(json, "\"errors\":1"));
    assert(strstr(json, "Missing shader abcd1234abcd1234"));
    /* The start of the log, then a gap, then its end. */
    assert(strstr(json, "startup-marker\\nloading") && strstr(json, "[...]\\n") && strstr(json, "startup-marker") < strstr(json, "[...]"));
    const char *priority = strstr(json, "early fault");
    const char *tail = strstr(json, "tail-marker");
    assert(priority && tail && priority < tail);
    assert(!strstr(json, "private-") && !strstr(json, "split"));
    response = 200;
    server_ip = htonl(INADDR_LOOPBACK);
    report();
    assert(attempts == 2 && !diag.dirty && !diag.alert_size && log_sent > LOG_CHUNK && !report_failed);
    assert(strstr(body(), "early fault") && strstr(body(), "tail-marker"));
    append(" warning\n");
    observe_diagnostics(7000);
    assert(diag.warnings == 2);
    report();
    assert(strstr(body(), "split warning") && !strstr(body(), "tail-marker"));

    routine_bytes = LOG_SESSION_CAP;
    append("regular-after-cap\n");
    report();
    assert(!strstr(body(), "regular-after-cap"));
    append("FAIL priority-after-cap\n");
    observe_diagnostics(8000);
    report();
    assert(strstr(body(), "priority-after-cap") && strstr(body(), "\"errors\":2"));
}

static void crash_and_retry(void)
{
    append("Warning: password=private-value\nFatal signal=7\ncrash-tail-marker\n");
    response = 503;
    unsigned prior = attempts;
    pokopia_telemetry_final(0, 7);
    assert(attempts == prior + 1);
    const char *json = body();
    assert(strstr(json, "\"state\":\"crashed\"") && strstr(json, "Fatal signal 7"));
    assert(strstr(json, "\"stage\":\"1-1\"") && strstr(json, "crash-tail-marker"));
    assert(!strstr(json, "startup-marker") && !strstr(json, "private-"));
    static char saved[FINAL_CAPACITY + 1];
    FILE *pending = fopen(PENDING_REPORT, "rb");
    assert(pending);
    size_t n = fread(saved, 1, sizeof saved, pending);
    assert(n > 0 && n <= FINAL_CAPACITY && !fclose(pending));
    assert(n == strlen(json) && !memcmp(saved, json, n));
    retry_crash_report();
    assert(attempts == prior + 2 && !access(PENDING_REPORT, F_OK));
    response = 200;
    retry_crash_report();
    assert(attempts == prior + 3 && !strcmp(body(), saved));
    assert(access(PENDING_REPORT, F_OK) != 0);
    queue_crash_report(saved, n);
    install_id[0] = 'e'; /* unrelated installation */
    retry_crash_report();
    assert(attempts == prior + 3 && access(PENDING_REPORT, F_OK) != 0);
    install_id[0] = 'a';
    queue_crash_report(saved, n - 1); /* incomplete write */
    retry_crash_report();
    assert(attempts == prior + 3 && access(PENDING_REPORT, F_OK) != 0);
    pokopia_telemetry_final(1, 0);
    assert(strstr(body(), "\"state\":\"closed\"") && access(PENDING_REPORT, F_OK) != 0);
}

static void consent(void)
{
    unsigned prior = attempts;
    port_report_consent(0);
    clear_diagnostics();
    append("Warning: disabled-period"); /* Consent boundary inside a line. */
    port_report_missing("1234567890abcdef", 1);
    assert(!atomic_load(&signals.shader_count));
    server_ip = htonl(INADDR_LOOPBACK);
    report();
    pokopia_telemetry_final(0, 7);
    assert(attempts == prior && access(PENDING_REPORT, F_OK) != 0);
    port_report_consent(1);
    pokopia_telemetry_final(0, 7); /* consent change not yet processed */
    assert(attempts == prior && access(PENDING_REPORT, F_OK) != 0);
    assert(atomic_exchange(&opted_out, false));
    clear_diagnostics();
    append("continued\nWARNING: resumed\n");
    observe_diagnostics(9000);
    assert(diag.warnings == 1 && !diag.errors && !diag.missed);
    server_ip = htonl(INADDR_LOOPBACK);
    report();
    assert(attempts == prior + 1 && strstr(body(), "resumed") && !strstr(body(), "disabled-period"));
    pokopia_telemetry_final(0, 7);
    assert(attempts == prior + 2 && !strstr(body(), "disabled-period") && !strstr(body(), "continued")
           && strstr(body(), "resumed"));
    clear_diagnostics(); /* boundary after a complete line */
    append("WARNING: first full line\n");
    observe_diagnostics(10000);
    assert(diag.warnings == 1 && strstr(diag.last_issue, "first full line"));
    assert(access(PENDING_REPORT, F_OK) != 0);
}

int main(void)
{
    char directory[] = "report-test-XXXXXX";
    assert(mkdtemp(directory) && !chdir(directory));
    strcpy(log_path, "synthetic.log");
    memset(install_id, 'a', sizeof install_id - 1);
    memset(session_id, 'b', sizeof session_id - 1);
    strcpy(host, "localhost");
    started = time(NULL);
    server_ip = htonl(INADDR_LOOPBACK);
    reporting = true;
    atomic_store(&opt_in, true);
    large_log();
    crash_and_retry();
    consent();
    assert(!unlink(log_path) && !chdir("..") && !rmdir(directory));
    return 0;
}
