#include "manager/https.h"

#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <switch.h>
#include <sys/socket.h>
#include <unistd.h>

#define CONNECT_TIMEOUT_MS 10000
#define READ_TIMEOUT_MS 15000
#define MAX_REDIRECTS 5

typedef struct {
    SslConnection connection;
    int socket;     /* Ours, or -1. */
    int ssl_socket; /* The copy the ssl service made, or -1. */
    bool open;      /* connection needs closing. */
} TlsStream;

static SslContext g_context;

bool httpsInitialize(void) {
    if (R_FAILED(socketInitializeDefault())) {
        return false;
    }
    if (R_SUCCEEDED(sslInitialize(1))) {
        if (R_SUCCEEDED(sslCreateContext(&g_context, SslVersion_Auto))) {
            return true;
        }
        sslExit();
    }
    socketExit();
    return false;
}

void httpsExit(void) {
    sslContextClose(&g_context);
    sslExit();
    socketExit();
}

/* Connects without waiting longer than CONNECT_TIMEOUT_MS. Returns -1. */
static int connectTo(const char* host) {
    const struct addrinfo hints = {.ai_family = AF_INET,
                                   .ai_socktype = SOCK_STREAM};
    struct addrinfo* list = NULL;
    if (getaddrinfo(host, "443", &hints, &list) != 0 || !list) {
        return -1;
    }
    int fd = socket(list->ai_family, list->ai_socktype, list->ai_protocol);
    if (fd >= 0) {
        const int flags = fcntl(fd, F_GETFL, 0);
        bool connected = false;
        if (flags >= 0 && fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0) {
            connected = connect(fd, list->ai_addr, list->ai_addrlen) == 0;
            if (!connected && errno == EINPROGRESS) {
                struct pollfd wait = {.fd = fd, .events = POLLOUT};
                int failure = 0;
                socklen_t length = sizeof(failure);
                connected = poll(&wait, 1, CONNECT_TIMEOUT_MS) == 1 &&
                            getsockopt(fd, SOL_SOCKET, SO_ERROR, &failure,
                                       &length) == 0 &&
                            failure == 0;
            }
            connected = connected && fcntl(fd, F_SETFL, flags) == 0;
        }
        if (!connected) {
            close(fd);
            fd = -1;
        }
    }
    freeaddrinfo(list);
    return fd;
}

static void tlsClose(TlsStream* stream) {
    /* The service's copy of the socket goes before the connection. */
    if (stream->ssl_socket >= 0) {
        close(stream->ssl_socket);
    }
    if (stream->open) {
        sslConnectionClose(&stream->connection);
    }
    if (stream->socket >= 0) {
        close(stream->socket);
    }
    *stream = (TlsStream){.socket = -1, .ssl_socket = -1};
}

static Result tlsHandshake(TlsStream* stream, const char* host) {
    SslConnection* c = &stream->connection;
    Result rc = sslContextCreateConnection(&g_context, c);
    if (R_FAILED(rc)) {
        return rc;
    }
    stream->open = true;
    stream->ssl_socket = socketSslConnectionSetSocketDescriptor(c,
                                                                stream->socket);
    /* ENOENT means that the service returned no copy, which is fine. */
    if (stream->ssl_socket < 0 && errno != ENOENT) {
        return MAKERESULT(Module_Libnx, LibnxError_IoError);
    }
    rc = sslConnectionSetHostName(c, host, (u32)strlen(host));
    if (R_SUCCEEDED(rc)) {
        rc = sslConnectionSetVerifyOption(c, SslVerifyOption_PeerCa |
                                                 SslVerifyOption_HostName |
                                                 SslVerifyOption_DateCheck);
    }
    if (R_SUCCEEDED(rc)) {
        rc = sslConnectionDoHandshake(c, NULL, NULL, NULL, 0);
    }
    return rc;
}

static int tlsRead(void* context, void* buffer, size_t size) {
    TlsStream* stream = context;
    s32 pending = 0;
    if (R_FAILED(sslConnectionPending(&stream->connection, &pending))) {
        return -1;
    }
    if (pending <= 0) {
        u32 events = 0;
        if (R_FAILED(sslConnectionPoll(&stream->connection, SslPollEvent_Read,
                                       &events, READ_TIMEOUT_MS))) {
            return -1;
        }
    }
    u32 got = 0;
    if (R_FAILED(sslConnectionRead(&stream->connection, buffer, (u32)size,
                                   &got))) {
        return -1;
    }
    return (int)got;
}

static bool sendRequest(TlsStream* stream, const HttpUrl* url) {
    static char request[HTTP_URL_MAX + HTTP_HOST_MAX + 128];
    const int length = snprintf(request, sizeof(request),
                                "GET %s HTTP/1.1\r\n"
                                "Host: %s\r\n"
                                "User-Agent: sw2-home-tiles\r\n"
                                "Accept: */*\r\n"
                                "Connection: close\r\n\r\n",
                                url->path, url->host);
    if (length <= 0 || length >= (int)sizeof(request)) {
        return false;
    }
    u32 sent = 0;
    while (sent < (u32)length) {
        u32 written = 0;
        if (R_FAILED(sslConnectionWrite(&stream->connection, request + sent,
                                        (u32)length - sent, &written)) ||
            written == 0) {
            return false;
        }
        sent += written;
    }
    return true;
}

static bool isRedirect(int status) {
    return status == 301 || status == 302 || status == 303 || status == 307 ||
           status == 308;
}

bool httpsGet(const char* url, uint64_t max_size, HttpSink sink, void* context,
              char* error, size_t error_cap) {
    static char current[HTTP_URL_MAX];
    static HttpReader reader;
    static HttpResponse head;
    if (snprintf(current, sizeof(current), "%s", url) >= (int)sizeof(current)) {
        (void)snprintf(error, error_cap, "address too long");
        return false;
    }
    for (int hop = 0; hop <= MAX_REDIRECTS; hop++) {
        HttpUrl target;
        if (!httpParseUrl(current, &target)) {
            (void)snprintf(error, error_cap, "unsupported address");
            return false;
        }
        TlsStream stream = {.socket = connectTo(target.host), .ssl_socket = -1};
        if (stream.socket < 0) {
            (void)snprintf(error, error_cap, "cannot reach %s", target.host);
            return false;
        }
        const Result rc = tlsHandshake(&stream, target.host);
        if (R_FAILED(rc)) {
            (void)snprintf(error, error_cap, "secure connection failed (0x%x)",
                           (unsigned)rc);
            tlsClose(&stream);
            return false;
        }
        httpReaderInit(&reader, (HttpSource){&stream, tlsRead});
        bool ok = sendRequest(&stream, &target) &&
                  httpReadHead(&reader, &head);
        if (!ok) {
            (void)snprintf(error, error_cap, "no answer from %s", target.host);
        } else if (isRedirect(head.status) && head.location[0] != '\0') {
            tlsClose(&stream);
            memcpy(current, head.location, sizeof(current));
            continue;
        } else if (head.status != 200) {
            (void)snprintf(error, error_cap, "%s answered %d", target.host,
                           head.status);
            ok = false;
        } else if (!httpReadBody(&reader, &head, max_size, sink, context)) {
            (void)snprintf(error, error_cap, "the download was interrupted");
            ok = false;
        }
        tlsClose(&stream);
        return ok;
    }
    (void)snprintf(error, error_cap, "too many redirects");
    return false;
}
