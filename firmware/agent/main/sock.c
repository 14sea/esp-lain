/* TCP client connections for scripts (lwIP sockets). No TLS here: scripts talk to devices and plain services. */
#include <errno.h>
#include <string.h>
#include "lwip/netdb.h"
#include "lwip/sockets.h"
#include "board.h"
#include "net.h"

#define SOCKS 4
#define RECV_MAX 16384
#define SLICE_MS 50         /* the longest wait between two checks of the time limit */

static int s_fd[SOCKS] = {-1, -1, -1, -1};
static int s_pending = -1;      /* the table entry of a connect that is in progress, or -1 */

static void sock_free(int id)
{
    if (s_fd[id] >= 0)
        close(s_fd[id]);
    s_fd[id] = -1;
}

/* A connect that the time limit of the script interrupted leaves its socket in the table, and the script never got
 * its number. The next tcp.connect calls this first. */
static void drop_pending(void)
{
    if (s_pending >= 0)
        sock_free(s_pending);
    s_pending = -1;
}

static int sock_arg(sal_State *S, int arg)
{
    int64_t id = sal_checkinteger(S, arg);
    if (id < 1 || id > SOCKS || s_fd[id - 1] < 0)
        sal_error(S, "this is not an open connection");
    return (int)id - 1;
}

/* Waits until the socket is readable (or writable). Returns 1 = ready, 0 = timeout. Stops the script at its time limit. */
static int wait_fd(sal_State *S, int fd, bool for_write, int64_t timeout_ms)
{
    while (timeout_ms > 0) {
        int left = ag_script_left(S);
        int slice = timeout_ms < SLICE_MS ? (int)timeout_ms : SLICE_MS;
        struct timeval tv;
        fd_set set;
        if (slice > left)
            slice = left;
        tv.tv_sec = 0;
        tv.tv_usec = slice * 1000;
        FD_ZERO(&set);
        FD_SET(fd, &set);
        if (select(fd + 1, for_write ? NULL : &set, for_write ? &set : NULL, NULL, &tv) > 0)
            return 1;
        timeout_ms -= slice;
    }
    return 0;
}

/* tcp.connect(host, port [, timeout_ms]) -> connection number */
static int f_connect(sal_State *S, int nargs)
{
    struct addrinfo hints, *res = NULL;
    const char *host = sal_checklstring(S, 1, NULL);
    int64_t port = sal_checkinteger(S, 2), timeout = sal_optinteger(S, nargs, 3, 5000);
    char service[8];
    int id, fd, err = 0;
    socklen_t elen = sizeof err;

    drop_pending();
    if (port < 1 || port > 65535)
        sal_error(S, "the port must be 1 to 65535");
    if (!net_up())
        return board_fail(S, "Wi-Fi is not connected");
    for (id = 0; id < SOCKS && s_fd[id] >= 0; id++)
        ;
    if (id == SOCKS)
        return board_fail(S, "all %d connections are in use; close one first", SOCKS);
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    snprintf(service, sizeof service, "%d", (int)port);
    ag_script_left(S);      /* the name lookup below cannot be interrupted: do not start it when the time is over */
    if (getaddrinfo(host, service, &hints, &res) != 0 || !res)       /* the name lookup can take some seconds */
        return board_fail(S, "cannot find the address of this host");
    fd = socket(res->ai_family, res->ai_socktype, 0);
    if (fd < 0) {
        freeaddrinfo(res);
        return board_fail(S, "cannot create a socket");
    }
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
    s_fd[id] = fd;
    if (connect(fd, res->ai_addr, res->ai_addrlen) != 0 && errno != EINPROGRESS) {
        freeaddrinfo(res);
        sock_free(id);
        return board_fail(S, "the connection failed: %s", strerror(errno));
    }
    freeaddrinfo(res);
    s_pending = id;     /* an exit at the time limit inside wait_fd leaves the socket in the table: drop_pending frees it */
    if (!wait_fd(S, fd, true, timeout)) {
        s_pending = -1;
        sock_free(id);
        return board_fail(S, "timeout");
    }
    s_pending = -1;
    if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &elen) != 0 || err != 0) {
        sock_free(id);
        return board_fail(S, "the connection failed: %s", strerror(err ? err : errno));
    }
    sal_pushinteger(S, id + 1);
    return 1;
}

/* tcp.send(conn, data) -> number of bytes */
static int f_send(sal_State *S, int nargs)
{
    int id = sock_arg(S, 1);
    size_t len, done = 0;
    const char *data = sal_checklstring(S, 2, &len);
    (void)nargs;
    while (done < len) {
        ssize_t n;
        if (!wait_fd(S, s_fd[id], true, 10000))
            return board_fail(S, "timeout after %d bytes", (int)done);
        n = send(s_fd[id], data + done, len - done, 0);
        if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK)
            return board_fail(S, "the connection is closed: %s", strerror(errno));
        if (n > 0)
            done += (size_t)n;
    }
    sal_pushinteger(S, (int64_t)len);
    return 1;
}

/* tcp.recv(conn [, max [, timeout_ms]]) -> string with 1 to max bytes; nil, "timeout"; nil, "closed" */
static int f_recv(sal_State *S, int nargs)
{
    int id = sock_arg(S, 1);
    int64_t max = sal_optinteger(S, nargs, 2, 4096), timeout = sal_optinteger(S, nargs, 3, 5000);
    char *buf;
    ssize_t n;
    if (max < 1 || max > RECV_MAX)
        sal_error(S, "max must be 1 to %d", RECV_MAX);
    if (!wait_fd(S, s_fd[id], false, timeout))
        return board_fail(S, "timeout");
    buf = board_tmp((size_t)max);
    if (!buf)
        return board_fail(S, "not enough memory");
    n = recv(s_fd[id], buf, (size_t)max, 0);
    if (n == 0)
        return board_fail(S, "closed");
    if (n < 0)
        return board_fail(S, errno == EAGAIN || errno == EWOULDBLOCK ? "timeout" : "closed");
    sal_pushlstring(S, buf, (size_t)n);
    return 1;
}

static int f_close(sal_State *S, int nargs)
{
    (void)nargs;
    sock_free(sock_arg(S, 1));
    return 0;
}

static const sal_Reg tcp_funcs[] = {{"connect", f_connect}, {"send", f_send}, {"recv", f_recv}, {"close", f_close}, {NULL, NULL}};

void sock_setup_script(ag_Agent *A, sal_State *S)
{
    int i;
    for (i = 0; i < SOCKS; i++)     /* a new script state starts with no connections */
        sock_free(i);
    s_pending = -1;
    sal_register(S, "tcp", tcp_funcs);
    ag_adddoc(A, "tcp.connect", "(host, port [, timeout_ms])", "Opens a TCP connection (no TLS). Returns a connection number, or nil and a message. At most 4 connections. Default timeout 5000 ms.");
    ag_adddoc(A, "tcp.send", "(conn, data)", "Sends all bytes of data. Returns the number of bytes, or nil and a message.");
    ag_adddoc(A, "tcp.recv", "(conn [, max [, timeout_ms]])", "Waits for data and returns 1 to max bytes (default 4096) as a string; or nil, \"timeout\"; or nil, \"closed\".");
    ag_adddoc(A, "tcp.close", "(conn)", "Closes a connection.");
}
