/*
 * test_server.c -- Tests for sending file responses.
 */

#include <stdlib.h>
#include <sys/socket.h>

/* The functions under test are static */
#include "../src/server.c"

static int failures = 0;

#define CHECK(cond, msg) do { \
    if (!(cond)) { \
        printf("FAIL: %s\n", msg); \
        failures++; \
    } \
} while (0)

/* ------------------------------------------------------------------ */
/* Helpers                                                             */
/* ------------------------------------------------------------------ */

/*
 * Set up a connection, over a socketpair, that is about to send an
 * unlinked temp file of actual_size bytes as a claimed_size response.
 * Returns NULL on failure.
 */
static conn_t *
setup_send(int epfd, off_t actual_size, off_t claimed_size, int *peer)
{
    char path[] = "/tmp/cserve_test_XXXXXX";
    int file = mkstemp(path);
    if (file < 0)
        return NULL;
    unlink(path);

    int sv[2];
    if (ftruncate(file, actual_size) < 0
        || socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, sv) < 0) {
        close(file);
        return NULL;
    }

    conn_t *conn = cs_conn_alloc();
    conn->fd                 = sv[0];
    conn->state              = CONN_WRITING_RESPONSE;
    conn->response.status    = 200;
    conn->response.file_fd   = file;
    conn->response.file_size = claimed_size;
    struct epoll_event ev = { .events = EPOLLIN, .data.ptr = conn };
    epoll_ctl(epfd, EPOLL_CTL_ADD, conn->fd, &ev);
    *peer = sv[1];
    return conn;
}

/* ------------------------------------------------------------------ */
/* Tests                                                               */
/* ------------------------------------------------------------------ */

static int
test_send_progress_defers_timeout(void)
{
    int epfd = epoll_create1(0), peer;
    off_t size = 64 * 1024 * 1024;  /* more than a socket buffers */
    conn_t *conn = setup_send(epfd, size, size, &peer);
    if (conn == NULL) {
        printf("SKIP: test_send_progress_defers_timeout\n");
        return 0;
    }

    conn->last_active_ms = 0;
    conn_write_response(epfd, conn);
    CHECK(conn->state == CONN_WRITING_RESPONSE,
          "send-progress: response still in progress");
    CHECK(conn->last_active_ms != 0,
          "send-progress: sending counts as activity");

    /* The peer reads nothing, so another attempt makes no progress */
    conn->last_active_ms = 0;
    conn_write_response(epfd, conn);
    CHECK(conn->last_active_ms == 0,
          "send-progress: a stalled peer still times out");

    conn_close(epfd, conn);
    close(peer);
    close(epfd);
    return 0;
}

static int
test_send_truncated_file(void)
{
    int epfd = epoll_create1(0), peer;
    conn_t *conn = setup_send(epfd, 10, 1000, &peer);
    if (conn == NULL) {
        printf("SKIP: test_send_truncated_file\n");
        return 0;
    }

    alarm(5);   /* the failure mode is an endless loop */
    conn_write_response(epfd, conn);
    alarm(0);

    char buf[64];
    CHECK(read(peer, buf, sizeof(buf)) == 10,
          "truncated: what there was got sent");
    CHECK(read(peer, buf, sizeof(buf)) == 0,
          "truncated: connection closed");
    CHECK(cs_conn_active_count() == 0,
          "truncated: connection returned to pool");

    close(peer);
    close(epfd);
    return 0;
}

/* ------------------------------------------------------------------ */

int
main(void)
{
    cs_log_set_level(LOG_OFF);
    cs_conn_pool_init(2);

    int t = 0, f_before;

#define RUN(fn) do { \
    f_before = failures; fn(); \
    printf("%s: " #fn "\n", failures == f_before ? "PASS" : "FAIL"); \
    t++; \
} while (0)

    RUN(test_send_progress_defers_timeout);
    RUN(test_send_truncated_file);

#undef RUN

    printf("test_server: %d tests, %d failures\n", t, failures);
    return failures > 0 ? 1 : 0;
}
