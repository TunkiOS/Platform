/* A nonblocking socket pair bridges the public byte stream to the daemon's
 * credit-based SDU operations. The PAL event pump owns the bridge, and one
 * outstanding receive plus one outstanding send per channel bound buffering. */
#include <errno.h>
#include <fcntl.h>
#include <float.h>
#include <sys/socket.h>
#include <unistd.h>

typedef struct NativeChannel {
    struct NativeChannel *next;
    char *identifier;
    char *peer;
    int fd;
    uint16_t remoteMTU;
    bool sending, receiving;
    CFDataRef input;
    size_t inputOffset;
} NativeChannel;

static NativeChannel *native_channels;
static TKPL2CAPHandler native_channel_handler;
static uint64_t native_channel_epoch;
static bool native_channel_psms[128];

static NativeChannel *native_channel_find(const char *identifier) {
    for (NativeChannel *channel = native_channels; identifier && channel; channel = channel->next)
        if (!strcmp(identifier, channel->identifier)) return channel;
    return NULL;
}

static CFMutableDictionaryRef native_channel_fields(const char *identifier) {
    CFMutableDictionaryRef fields = native_dictionary();
    native_put_string(fields, CFSTR("channel"), identifier);
    return fields;
}

static void native_channel_close_remote(const char *identifier) {
    if (!bluetooth_native) return;
    CFMutableDictionaryRef fields = native_channel_fields(identifier);
    native_send(CFSTR("closeLEChannel"), fields, NativeIgnore, 0, NULL, NULL, false);
    CFRelease(fields);
}

static void native_channel_free(NativeChannel *channel, bool closeRemote) {
    NativeChannel **slot = &native_channels;
    while (*slot && *slot != channel) slot = &(*slot)->next;
    if (*slot) *slot = channel->next;
    if (closeRemote) native_channel_close_remote(channel->identifier);
    close(channel->fd);
    if (channel->input) CFRelease(channel->input);
    free(channel->identifier);
    free(channel->peer);
    free(channel);
}

static void native_channel_disconnect(const char *peer) {
    for (NativeChannel *channel = native_channels, *next; channel; channel = next) {
        next = channel->next;
        if (!strcmp(peer, channel->peer)) native_channel_free(channel, false);
    }
}

static void native_channel_clear(void) {
    while (native_channels) native_channel_free(native_channels, false);
    memset(native_channel_psms, 0, sizeof native_channel_psms);
}

static uint64_t native_channel_request(CFStringRef operation, CFDictionaryRef fields, NativeOperation kind,
                                       uint64_t token, const char *peer, const char *identifier, uint16_t psm) {
    uint64_t sent = native_send(operation, fields, kind, token, peer, identifier, false);
    if (sent) {
        native_requests->instance = psm;
        native_requests->instanceEpoch = native_channel_epoch;
        if (kind == NativeChannelReceive) native_requests->deadline = DBL_MAX;
    }
    return sent;
}

static void native_channel_unlisten(uint16_t psm) {
    CFMutableDictionaryRef fields = native_dictionary();
    native_put_integer(fields, CFSTR("psm"), psm);
    native_send(CFSTR("unlistenLEChannel"), fields, NativeIgnore, 0, NULL, NULL, false);
    CFRelease(fields);
}

static void native_l2cap_set_handler(const TKPL2CAPHandler *handler) {
    if (!handler) {
        while (native_channels) native_channel_free(native_channels, true);
        for (unsigned i = 0; i < 128; i++)
            if (native_channel_psms[i]) native_channel_unlisten((uint16_t)(0x80 + i));
        memset(native_channel_psms, 0, sizeof native_channel_psms);
        native_channel_epoch++;
    }
    memset(&native_channel_handler, 0, sizeof native_channel_handler);
    if (handler) memcpy(&native_channel_handler, handler, handler->size < sizeof native_channel_handler ? handler->size : sizeof native_channel_handler);
}

static TKPStatus native_l2cap_publish(uint64_t token, bool secure) {
    if (!bluetooth_native || !native_channel_handler.published) return kTKPStatusUnavailable;
    CFMutableDictionaryRef fields = native_dictionary();
    CFDictionarySetValue(fields, CFSTR("secure"), secure ? kCFBooleanTrue : kCFBooleanFalse);
    uint64_t sent = native_channel_request(CFSTR("publishLEChannel"), fields, NativeChannelPublish, token, NULL, NULL, 0);
    CFRelease(fields);
    return sent ? kTKPStatusSuccess : kTKPStatusUnavailable;
}

static TKPStatus native_l2cap_unpublish(uint64_t token, uint16_t psm) {
    if (psm < 0x80 || psm > 0xff || !native_channel_psms[psm - 0x80]) return kTKPStatusInvalid;
    CFMutableDictionaryRef fields = native_dictionary();
    native_put_integer(fields, CFSTR("psm"), psm);
    uint64_t sent = native_channel_request(CFSTR("unlistenLEChannel"), fields, NativeChannelUnpublish, token, NULL, NULL, psm);
    CFRelease(fields);
    return sent ? kTKPStatusSuccess : kTKPStatusUnavailable;
}

static TKPStatus native_l2cap_open(uint64_t token, const char *peer, uint16_t psm) {
    if (!psm || psm > 0xff) return kTKPStatusInvalid;
    NativeDevice *device = native_find(peer);
    if (!device || !bluetooth_native || !native_channel_handler.opened) return kTKPStatusUnavailable;
    CFMutableDictionaryRef fields = native_link_fields(device);
    native_put_integer(fields, CFSTR("psm"), psm);
    CFDictionarySetValue(fields, CFSTR("secure"), kCFBooleanFalse);
    uint64_t sent = native_channel_request(CFSTR("openLEChannel"), fields, NativeChannelOpen, token, peer, NULL, psm);
    CFRelease(fields);
    return sent ? kTKPStatusSuccess : kTKPStatusUnavailable;
}

static bool native_channel_info(uint64_t token, const char *peer, const char *identifier, uint16_t psm) {
    CFMutableDictionaryRef fields = native_channel_fields(identifier);
    uint64_t sent = native_channel_request(CFSTR("leChannelInfo"), fields, NativeChannelInfo, token, peer, identifier, psm);
    CFRelease(fields);
    return sent != 0;
}

static void native_channel_opened(uint64_t token, const char *peer, const char *identifier, uint16_t psm, uint16_t mtu) {
    TKPStatus status = kTKPStatusUnavailable;
    int descriptors[2] = {-1, -1};
    NativeChannel *channel = NULL;
    size_t active = 0;
    for (NativeChannel *current = native_channels; current; current = current->next) active++;
    /* Each bridge can hold a receive and a send request. Keep room for GATT
     * and control requests within the daemon's bounded session queue. */
    if (active >= 32) status = kTKPStatusNoMemory;
    else if (native_channel_handler.opened && native_find(peer) && mtu >= 23 &&
        !native_channel_find(identifier) &&
        socketpair(AF_UNIX, SOCK_STREAM, 0, descriptors) == 0) {
        int one = 1;
        if (fcntl(descriptors[0], F_SETFL, O_NONBLOCK) == 0 &&
            fcntl(descriptors[0], F_SETFD, FD_CLOEXEC) == 0 &&
            fcntl(descriptors[1], F_SETFD, FD_CLOEXEC) == 0 &&
            setsockopt(descriptors[0], SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one) == 0) {
            channel = calloc(1, sizeof *channel);
            if (channel) {
                channel->identifier = strdup(identifier);
                channel->peer = strdup(peer);
                if (channel->identifier && channel->peer) {
                    channel->fd = descriptors[0];
                    channel->remoteMTU = mtu;
                    channel->next = native_channels;
                    native_channels = channel;
                    status = kTKPStatusSuccess;
                } else {
                    free(channel->identifier); free(channel->peer); free(channel);
                    channel = NULL;
                }
            }
        }
    }
    if (status != kTKPStatusSuccess) {
        if (descriptors[0] >= 0) close(descriptors[0]);
        if (descriptors[1] >= 0) close(descriptors[1]);
        descriptors[1] = -1;
        native_channel_close_remote(identifier);
    }
    if (native_channel_handler.opened)
        native_channel_handler.opened(native_channel_handler.context, token, peer, psm, descriptors[1], status);
}

static bool native_channel_event(CFTypeRef payload) {
    CFTypeRef fields = native_get(payload, CFSTR("incomingChannel"));
    if (!fields) return false;
    NativeDevice *device = native_find_connection(native_get(fields, CFSTR("connection")));
    char *identifier = native_copy_string(native_get(fields, CFSTR("channel")));
    int64_t psm = native_integer(native_get(fields, CFSTR("psm")), -1);
    if (identifier) {
        if (!device || psm < 0x80 || psm > 0xff || !native_channel_psms[psm - 0x80] ||
            !native_channel_handler.opened || !native_channel_info(0, device->identifier, identifier, (uint16_t)psm))
            native_channel_close_remote(identifier);
        free(identifier);
    }
    return true;
}

static bool native_channel_reply(NativeRequest *request, CFTypeRef payload, bool failed) {
    if (request->operation < NativeChannelPublish || request->operation > NativeChannelReceive) return false;
    bool stale = request->instanceEpoch != native_channel_epoch;
    TKPStatus status = failed ? kTKPStatusUnavailable : kTKPStatusSuccess;
    uint16_t psm = (uint16_t)request->instance;
    switch (request->operation) {
    case NativeChannelPublish: {
        int64_t allocated = native_integer(native_get(native_get(payload, CFSTR("psm")), CFSTR("_0")), -1);
        if (!failed && allocated >= 0x80 && allocated <= 0xff) {
            psm = (uint16_t)allocated;
            if (stale) native_channel_unlisten(psm);
            else native_channel_psms[psm - 0x80] = true;
        } else status = kTKPStatusUnavailable;
        if (!stale && native_channel_handler.published)
            native_channel_handler.published(native_channel_handler.context, request->token, psm, status);
        break;
    }
    case NativeChannelUnpublish:
        if (!failed && !stale && psm >= 0x80 && psm <= 0xff) native_channel_psms[psm - 0x80] = false;
        if (!stale && native_channel_handler.unpublished)
            native_channel_handler.unpublished(native_channel_handler.context, request->token, psm, status);
        break;
    case NativeChannelOpen: {
        char *identifier = native_copy_string(native_get(native_get(payload, CFSTR("channel")), CFSTR("_0")));
        if (!failed && identifier && !stale && native_channel_info(request->token, request->device, identifier, psm)) {
            free(identifier);
            break;
        }
        if (identifier) native_channel_close_remote(identifier);
        free(identifier);
        if (!stale && native_channel_handler.opened)
            native_channel_handler.opened(native_channel_handler.context, request->token, request->device, psm, -1, kTKPStatusUnavailable);
        break;
    }
    case NativeChannelInfo: {
        CFTypeRef info = native_get(payload, CFSTR("leChannelInfo"));
        int64_t mtu = native_integer(native_get(info, CFSTR("remoteMTU")), 0);
        if (!failed && !stale && mtu >= 23 && mtu <= UINT16_MAX) {
            native_channel_opened(request->token, request->device, request->attribute, psm, (uint16_t)mtu);
        } else {
            native_channel_close_remote(request->attribute);
            if (!stale && native_channel_handler.opened)
                native_channel_handler.opened(native_channel_handler.context, request->token, request->device, psm, -1, kTKPStatusUnavailable);
        }
        break;
    }
    case NativeChannelSend:
    case NativeChannelReceive: {
        NativeChannel *channel = native_channel_find(request->attribute);
        if (!channel) break;
        if (failed || stale) { native_channel_free(channel, true); break; }
        if (request->operation == NativeChannelSend) channel->sending = false;
        else {
            channel->receiving = false;
            CFTypeRef value = native_get(native_get(payload, CFSTR("data")), CFSTR("_0"));
            if (!value || CFGetTypeID(value) != CFDataGetTypeID() || channel->input) {
                native_channel_free(channel, true); break;
            }
            channel->input = CFRetain(value);
            channel->inputOffset = 0;
        }
        break;
    }
    default: break;
    }
    return true;
}

static bool native_channel_flush(NativeChannel *channel) {
    if (!channel->input) return true;
    size_t length = (size_t)CFDataGetLength(channel->input);
    if (channel->inputOffset < length) {
        ssize_t sent = send(channel->fd, CFDataGetBytePtr(channel->input) + channel->inputOffset, length - channel->inputOffset, 0);
        if (sent < 0) return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
        channel->inputOffset += (size_t)sent;
    }
    if (channel->inputOffset == length) {
        CFRelease(channel->input);
        channel->input = NULL;
        channel->inputOffset = 0;
    }
    return true;
}

static bool native_channel_pump_one(NativeChannel *channel) {
    if (!native_channel_flush(channel)) return false;
    if (!channel->sending) {
        uint8_t bytes[4096];
        size_t limit = channel->remoteMTU < sizeof bytes ? channel->remoteMTU : sizeof bytes;
        ssize_t length = recv(channel->fd, bytes, limit, 0);
        if (length == 0) return false;
        if (length < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) return false;
        if (length > 0) {
            CFMutableDictionaryRef fields = native_channel_fields(channel->identifier);
            native_put_bytes(fields, CFSTR("data"), bytes, (size_t)length);
            uint64_t sent = native_channel_request(CFSTR("sendLEChannel"), fields, NativeChannelSend, 0, NULL, channel->identifier, 0);
            CFRelease(fields);
            if (!sent) return false;
            channel->sending = true;
        }
    }
    if (!channel->input && !channel->receiving) {
        CFMutableDictionaryRef fields = native_channel_fields(channel->identifier);
        uint64_t sent = native_channel_request(CFSTR("receiveLEChannel"), fields, NativeChannelReceive, 0, NULL, channel->identifier, 0);
        CFRelease(fields);
        if (!sent) return false;
        channel->receiving = true;
    }
    return true;
}

static void native_channel_pump(void) {
    for (NativeChannel *channel = native_channels, *next; channel; channel = next) {
        next = channel->next;
        if (!native_channel_pump_one(channel)) native_channel_free(channel, true);
    }
}

static const TKPL2CAPInterface darwin_l2cap = {
    .size = sizeof(TKPL2CAPInterface), .setHandler = native_l2cap_set_handler,
    .publish = native_l2cap_publish, .unpublish = native_l2cap_unpublish, .open = native_l2cap_open,
};
