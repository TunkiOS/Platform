#if defined(__ANDROID__) && defined(TKP_ANDROID_SERVICES)
#include "TKPAndroidCore.h"
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <unistd.h>
#include <string.h>

struct __TKPTCPListener { int fd; uint16_t port; TKPWatchRef watch; void (*accepted)(void *); void *context; struct __TKPTCPListener *next; };
struct __TKPTCPStream { int fd; TKPWatchRef watch; void (*ready)(void *, TKPStreamEvents); void *context; struct __TKPTCPStream *next; };
static TKPTCPListenerRef listeners;
static TKPTCPStreamRef streams;
static void listener_ready(void *context, int fd, TKPWatchEvents events) {
    (void)fd; TKPTCPListenerRef listener = context;
    if ((events & kTKPWatchReadable) && listener->accepted) listener->accepted(listener->context);
}
static TKPStatus tcp_listen(uint16_t port, void (*accepted)(void *), void *context, TKPTCPListenerRef *out) {
    if (!out || !accepted) return kTKPStatusInvalid;
    if (TKPAndroidPermission(kTKPPermissionLocalNetwork) != kTKPPermissionStatusAllowed) return kTKPStatusUnavailable;
    int fd = socket(AF_INET6, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) return kTKPStatusUnavailable;
    int disabled = 0, enabled = 1;
    setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &disabled, sizeof disabled);
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &enabled, sizeof enabled);
    struct sockaddr_in6 address = { .sin6_family = AF_INET6, .sin6_addr = IN6ADDR_ANY_INIT, .sin6_port = htons(port) };
    socklen_t addressLength = sizeof address;
    if (bind(fd, (struct sockaddr *)&address, sizeof address) || listen(fd, SOMAXCONN) || getsockname(fd, (struct sockaddr *)&address, &addressLength)) { close(fd); return kTKPStatusUnavailable; }
    TKPTCPListenerRef listener = calloc(1, sizeof *listener);
    if (!listener) { close(fd); return kTKPStatusNoMemory; }
    listener->fd = fd; listener->port = ntohs(address.sin6_port); listener->accepted = accepted; listener->context = context;
    TKPStatus result = TKPAndroidBackend()->watchDescriptor(fd, kTKPWatchReadable, listener_ready, listener, &listener->watch);
    if (result != kTKPStatusSuccess) { close(fd); free(listener); return result; }
    listener->next = listeners; listeners = listener; *out = listener; return kTKPStatusSuccess;
}
static uint16_t listener_port(TKPTCPListenerRef listener) { return listener ? listener->port : 0; }
static void listener_close(TKPTCPListenerRef listener) {
    if (!listener) return;
    TKPAndroidBackend()->unwatchDescriptor(listener->watch); close(listener->fd);
    for (TKPTCPListenerRef *link = &listeners; *link; link = &(*link)->next) if (*link == listener) { *link = listener->next; break; }
    free(listener);
}
static TKPStatus stream_accept(TKPTCPListenerRef listener, TKPTCPStreamRef *out) {
    if (!listener || !out) return kTKPStatusInvalid;
    int fd = accept4(listener->fd, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
    if (fd < 0) return kTKPStatusUnavailable;
    TKPTCPStreamRef stream = calloc(1, sizeof *stream);
    if (!stream) { close(fd); return kTKPStatusNoMemory; }
    stream->fd = fd; stream->next = streams; streams = stream; *out = stream; return kTKPStatusSuccess;
}
static void stream_ready(void *context, int fd, TKPWatchEvents events) {
    TKPTCPStreamRef stream = context; TKPStreamEvents result = 0;
    if (events & kTKPWatchReadable) {
        char byte; ssize_t n = recv(fd, &byte, 1, MSG_PEEK | MSG_DONTWAIT);
        if (!n) result |= kTKPStreamPeerClosed;
        else if (n > 0) result |= kTKPStreamReadable;
        else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) result |= kTKPStreamError;
    }
    if (events & kTKPWatchWritable) result |= kTKPStreamWritable;
    if (events & kTKPWatchError) result |= kTKPStreamError;
    if (result && stream->ready) stream->ready(stream->context, result);
}
static void stream_watch(TKPTCPStreamRef stream, TKPStreamEvents interests, void (*ready)(void *, TKPStreamEvents), void *context) {
    if (!stream) return;
    if (stream->watch) { TKPAndroidBackend()->unwatchDescriptor(stream->watch); stream->watch = NULL; }
    stream->ready = ready; stream->context = context;
    if (!interests || !ready) return;
    TKPWatchEvents watch = 0;
    if (interests & (kTKPStreamReadable | kTKPStreamPeerClosed)) watch |= kTKPWatchReadable;
    if (interests & kTKPStreamWritable) watch |= kTKPWatchWritable;
    if (interests & kTKPStreamError) watch |= kTKPWatchError;
    TKPAndroidBackend()->watchDescriptor(stream->fd, watch, stream_ready, stream, &stream->watch);
}
static TKPStatus stream_read(TKPTCPStreamRef stream, void *buffer, size_t capacity, size_t *out) {
    if (!stream || (!buffer && capacity) || !out) return kTKPStatusInvalid;
    ssize_t n = recv(stream->fd, buffer, capacity, MSG_DONTWAIT);
    if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) return kTKPStatusUnavailable;
    *out = n < 0 ? 0 : (size_t)n; return kTKPStatusSuccess;
}
static TKPStatus stream_write(TKPTCPStreamRef stream, const void *buffer, size_t length, size_t *out) {
    if (!stream || (!buffer && length) || !out) return kTKPStatusInvalid;
    ssize_t n = send(stream->fd, buffer, length, MSG_DONTWAIT | MSG_NOSIGNAL);
    if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) return kTKPStatusUnavailable;
    *out = n < 0 ? 0 : (size_t)n; return kTKPStatusSuccess;
}
static void stream_output(TKPTCPStreamRef stream) { if (stream) shutdown(stream->fd, SHUT_WR); }
static void stream_close(TKPTCPStreamRef stream) {
    if (!stream) return;
    if (stream->watch) TKPAndroidBackend()->unwatchDescriptor(stream->watch);
    close(stream->fd);
    for (TKPTCPStreamRef *link = &streams; *link; link = &(*link)->next) if (*link == stream) { *link = stream->next; break; }
    free(stream);
}
TKPNetworkInterface TKPAndroidNetwork = { .size = sizeof(TKPNetworkInterface), .version = kTKPNetworkVersion,
    .listen = tcp_listen, .listenerPort = listener_port, .accept = stream_accept, .listenerClose = listener_close,
    .streamWatch = stream_watch, .streamRead = stream_read, .streamWrite = stream_write,
    .streamCloseOutput = stream_output, .streamClose = stream_close };
void TKPAndroidSetNetworkAdvertisement(const TKPNetworkInterface *table) {
    TKPAndroidNetwork.serviceRegister = table ? table->serviceRegister : NULL;
    TKPAndroidNetwork.serviceUpdate = table ? table->serviceUpdate : NULL;
    TKPAndroidNetwork.serviceStop = table ? table->serviceStop : NULL;
}
void TKPAndroidNetworkShutdown(void) {
    if (TKPAndroidNetwork.serviceStop) TKPAndroidNetwork.serviceStop();
    while (streams) stream_close(streams);
    while (listeners) listener_close(listeners);
}
#endif
