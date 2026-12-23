/* Classic Bluetooth over the daemon's XPC service. It has a session of its
 * own: what the daemon does for a client ends with the client's session, so
 * neither this handler nor the Low Energy ones can end the other's work.
 *
 * The XPC queue only keeps messages, and asks the loop to read them. A call
 * that has to answer before it returns takes its own reply out of them. */
#include <errno.h>
#include <fcntl.h>
#include <float.h>
#include <sys/socket.h>
#include <unistd.h>

enum {
    ClassicMessageLimit = 1024,
    ClassicCallSeconds = 4,
    ClassicRequestSeconds = 45,
    /* The user may take 30 seconds for each question. */
    ClassicPairingSeconds = 120,
    ClassicAnswerSeconds = 30,
    ClassicRetrySeconds = 3,
    ClassicSocketBuffer = 256 * 1024,
};

typedef struct ClassicSession {
    xpc_connection_t connection;
    dispatch_queue_t queue;
    dispatch_semaphore_t invalidated;
    pthread_mutex_t lock;
    pthread_cond_t arrived;
    BluetoothMessage *messages, *last;
    size_t count;
    bool failed, posted;
} ClassicSession;

typedef enum {
    ClassicIgnore, ClassicConnect, ClassicPair, ClassicFindRecords, ClassicPublish, ClassicOpen, ClassicListen, ClassicSend, ClassicReceive
} ClassicOperation;

typedef struct ClassicRequest {
    struct ClassicRequest *next;
    uint64_t id, token;
    ClassicOperation operation;
    /* The device, or for a channel's own requests the channel. */
    char *name;
    TKPBluetoothProtocol protocol;
    uint16_t number;
    /* Nobody waits for it any more, but its result may have to be given back. */
    bool dropped;
    double deadline;
} ClassicRequest;

typedef struct ClassicPrompt {
    struct ClassicPrompt *next;
    uint64_t number;
    char *transaction;
    TKPBluetoothPairingKind kind;
    double deadline;
} ClassicPrompt;

/* One end of a socket pair; the program has the other. At most one packet is
 * on its way in each direction, so a slow reader holds the device back. */
typedef struct ClassicStream {
    struct ClassicStream *next;
    char *identifier;
    int fd;
    bool packets, sending, receiving, blocked;
    /* The program closed its end, but what it wrote before that may still be there. */
    bool closed;
    TKPWatchRef watch;
    TKPWatchEvents interests;
    CFDataRef input;
    size_t offset;
} ClassicStream;

static TKPBluetoothClassicHandler classic_handler;
static ClassicSession *classic_session;
static ClassicRequest *classic_requests;
static ClassicPrompt *classic_prompts;
static ClassicStream *classic_streams;
static TKPTimerRef classic_timer;
static uint64_t classic_next_id, classic_next_prompt;
/* Changes when everything ends, for loops that call out. */
static uint64_t classic_generation;
static double classic_next_session;
static bool classic_alive, classic_inquiring;

static void classic_tick(void *context);
static void classic_pump(void);

/* Session */

static void classic_posted(void *context) {
    (void)context;
    if (!classic_session) return;
    pthread_mutex_lock(&classic_session->lock);
    classic_session->posted = false;
    pthread_mutex_unlock(&classic_session->lock);
    classic_tick(NULL);
}

static void classic_receive(ClassicSession *session, xpc_object_t message) {
    xpc_type_t type = xpc_get_type(message);
    if (type != XPC_TYPE_ERROR && type != XPC_TYPE_DICTIONARY) return;
    pthread_mutex_lock(&session->lock);
    if (type == XPC_TYPE_ERROR) session->failed = true;
    else if (xpc_dictionary_get_uint64(message, "version") == 1) {
        BluetoothMessage *item = session->count < ClassicMessageLimit ? calloc(1, sizeof *item) : NULL;
        if (item) {
            item->message = xpc_retain(message);
            if (session->last) session->last->next = item; else session->messages = item;
            session->last = item;
            session->count++;
        } else session->failed = true;
    }
    bool post = !session->posted;
    session->posted = true;
    pthread_cond_signal(&session->arrived);
    pthread_mutex_unlock(&session->lock);
    if (post) backend->postCallback(classic_posted, NULL);
    if (message == XPC_ERROR_CONNECTION_INVALID) dispatch_semaphore_signal(session->invalidated);
}

static void classic_close_session(void) {
    ClassicSession *session = classic_session;
    classic_session = NULL;
    classic_alive = false;
    if (!session) return;
    /* As for the other session: the last event comes on the private queue,
     * which never waits for this thread. */
    xpc_connection_cancel(session->connection);
    dispatch_semaphore_wait(session->invalidated, DISPATCH_TIME_FOREVER);
    dispatch_sync(session->queue, ^{});
    xpc_release(session->connection);
    bluetooth_free_messages(session->messages);
    pthread_cond_destroy(&session->arrived);
    pthread_mutex_destroy(&session->lock);
    dispatch_release(session->invalidated);
    dispatch_release(session->queue);
    free(session);
}

static bool classic_failed(void) {
    pthread_mutex_lock(&classic_session->lock);
    bool failed = classic_session->failed;
    pthread_mutex_unlock(&classic_session->lock);
    return failed;
}

/* Sends a request and returns its number, or 0. */
static uint64_t classic_send(CFStringRef operation, CFDictionaryRef fields) {
    if (!classic_session) return 0;
    CFMutableDictionaryRef payload = native_dictionary(), empty = fields ? NULL : native_dictionary();
    CFDictionarySetValue(payload, operation, fields ? fields : empty);
    CFDataRef encoded = CFPropertyListCreateData(kCFAllocatorDefault, payload, kCFPropertyListBinaryFormat_v1_0, 0, NULL);
    if (empty) CFRelease(empty);
    CFRelease(payload);
    if (!encoded) return 0;
    uint64_t id = ++classic_next_id;
    xpc_object_t message = xpc_dictionary_create(NULL, NULL, 0);
    xpc_dictionary_set_uint64(message, "version", 1);
    xpc_dictionary_set_uint64(message, "request", id);
    xpc_dictionary_set_data(message, "payload", CFDataGetBytePtr(encoded), (size_t)CFDataGetLength(encoded));
    CFRelease(encoded);
    xpc_connection_send_message(classic_session->connection, message);
    xpc_release(message);
    return id;
}

static void classic_cancel(uint64_t id) {
    if (!classic_session) return;
    xpc_object_t message = xpc_dictionary_create(NULL, NULL, 0);
    xpc_dictionary_set_uint64(message, "version", 1);
    xpc_dictionary_set_uint64(message, "cancel", id);
    xpc_connection_send_message(classic_session->connection, message);
    xpc_release(message);
}

static void classic_observe(void) {
    CFMutableDictionaryRef fields = native_dictionary();
    CFDictionarySetValue(fields, CFSTR("enabled"), kCFBooleanTrue);
    classic_send(CFSTR("setClassicCallback"), fields);
    CFRelease(fields);
}

static bool classic_ready(void) {
    if (!darwin_started) return false;
    if (classic_session) {
        if (!classic_failed()) return true;
        /* With a handler, the loop tells of the loss first. */
        if (classic_handler.size) return false;
        classic_close_session();
        classic_next_session = backend->monotonicTime() + ClassicRetrySeconds;
    }
    if (backend->monotonicTime() < classic_next_session) return false;
    classic_next_session = backend->monotonicTime() + ClassicRetrySeconds;
    ClassicSession *session = calloc(1, sizeof *session);
    if (!session) return false;
    session->queue = dispatch_queue_create("org.tunki.platform.darwin.bluetooth.classic", DISPATCH_QUEUE_SERIAL);
    session->connection = xpc_connection_create_mach_service("org.pureswift.bluetoothd", session->queue, 0);
    if (!session->connection) { dispatch_release(session->queue); free(session); return false; }
    session->invalidated = dispatch_semaphore_create(0);
    pthread_mutex_init(&session->lock, NULL);
    pthread_cond_init(&session->arrived, NULL);
    xpc_connection_set_event_handler(session->connection, ^(xpc_object_t message) { classic_receive(session, message); });
    xpc_connection_resume(session->connection);
    classic_session = session;
    if (classic_handler.size) classic_observe();
    return true;
}

/* Messages */

static CFPropertyListRef classic_copy_payload(xpc_object_t message) {
    size_t length = 0;
    const void *bytes = xpc_dictionary_get_data(message, "payload", &length);
    if (!bytes || !length || length > 1048576) return NULL;
    CFDataRef data = CFDataCreate(kCFAllocatorDefault, bytes, (CFIndex)length);
    CFPropertyListRef payload = data ? CFPropertyListCreateWithData(kCFAllocatorDefault, data, kCFPropertyListImmutable, NULL, NULL) : NULL;
    if (data) CFRelease(data);
    return payload;
}

static CFTypeRef classic_value(CFTypeRef payload, CFStringRef name) { return native_get(native_get(payload, name), CFSTR("_0")); }

static TKPStatus classic_status(CFTypeRef payload, bool failed) {
    if (!failed) return payload ? kTKPStatusSuccess : kTKPStatusUnavailable;
    CFTypeRef message = native_get(payload, CFSTR("message"));
    if (!message) return kTKPStatusUnavailable;
    if (CFEqual(message, CFSTR("invalidParameter")) || CFEqual(message, CFSTR("invalidHandle"))) return kTKPStatusInvalid;
    return CFEqual(message, CFSTR("unauthorized")) ? kTKPStatusPermissionDenied : kTKPStatusUnavailable;
}

/* Waits for a request's reply. No handler is called meanwhile. */
static TKPStatus classic_call(CFStringRef operation, CFDictionaryRef fields, double seconds, CFPropertyListRef *reply) {
    if (reply) *reply = NULL;
    uint64_t id = classic_ready() ? classic_send(operation, fields) : 0;
    if (!id) return kTKPStatusUnavailable;
    ClassicSession *session = classic_session;
    BluetoothMessage *found = NULL;
    struct timespec start, now;
    clock_gettime(CLOCK_MONOTONIC, &start);
    pthread_mutex_lock(&session->lock);
    for (;;) {
        BluetoothMessage **slot = &session->messages, *previous = NULL;
        while (*slot && (xpc_dictionary_get_bool((*slot)->message, "event") || xpc_dictionary_get_uint64((*slot)->message, "request") != id)) {
            previous = *slot;
            slot = &previous->next;
        }
        if ((found = *slot)) {
            *slot = found->next;
            if (session->last == found) session->last = previous;
            session->count--;
            found->next = NULL;
            break;
        }
        clock_gettime(CLOCK_MONOTONIC, &now);
        double left = seconds - (double)(now.tv_sec - start.tv_sec) - (double)(now.tv_nsec - start.tv_nsec) / 1e9;
        if (session->failed || left <= 0) break;
        struct timespec wait = {(time_t)left, (long)((left - (double)(time_t)left) * 1e9)};
        pthread_cond_timedwait_relative_np(&session->arrived, &session->lock, &wait);
    }
    bool failed = session->failed;
    pthread_mutex_unlock(&session->lock);
    if (!found) {
        if (!failed) classic_cancel(id);
        return kTKPStatusUnavailable;
    }
    CFPropertyListRef payload = classic_copy_payload(found->message);
    TKPStatus status = classic_status(payload, xpc_dictionary_get_bool(found->message, "failed"));
    bluetooth_free_messages(found);
    if (reply && status == kTKPStatusSuccess) *reply = payload;
    else if (payload) CFRelease(payload);
    return status;
}

static TKPStatus classic_simple(CFStringRef operation, CFMutableDictionaryRef fields) {
    TKPStatus status = classic_call(operation, fields, ClassicCallSeconds, NULL);
    if (fields) CFRelease(fields);
    return status;
}

/* A device's address is sent as the daemon writes it. */
static char *classic_copy_address(const char *device) {
    if (!device || strlen(device) != 17) return NULL;
    char *address = strdup(device);
    for (char *c = address; c && *c; c++) if (*c >= 'a' && *c <= 'f') *c = (char)(*c - 'a' + 'A');
    return address;
}
static CFMutableDictionaryRef classic_device_fields(const char *device) {
    char *address = classic_copy_address(device);
    if (!address) return NULL;
    CFMutableDictionaryRef fields = native_dictionary();
    native_put_string(fields, CFSTR("peer"), address);
    free(address);
    return fields;
}
static void classic_put_channel(CFMutableDictionaryRef fields, TKPBluetoothProtocol protocol, uint16_t number) {
    CFDictionarySetValue(fields, CFSTR("transport"), protocol == kTKPBluetoothProtocolRFCOMM ? CFSTR("rfcomm") : CFSTR("l2cap"));
    native_put_integer(fields, CFSTR("number"), number);
}
static bool classic_is_protocol(TKPBluetoothProtocol protocol) {
    return protocol == kTKPBluetoothProtocolRFCOMM || protocol == kTKPBluetoothProtocolL2CAP;
}
static bool classic_is_number(TKPBluetoothProtocol protocol, uint16_t number) {
    return protocol == kTKPBluetoothProtocolRFCOMM ? number >= 1 && number <= 30 : (number & 0x0101) == 1;
}

/* Requests that finish later */

static void classic_free_request(ClassicRequest *request) { free(request->name); free(request); }

static uint64_t classic_begin(CFStringRef operation, CFDictionaryRef fields, ClassicOperation kind, uint64_t token, const char *name,
                              TKPBluetoothProtocol protocol, uint16_t number, double seconds) {
    ClassicRequest *request = calloc(1, sizeof *request);
    if (request && name && !(request->name = strdup(name))) { free(request); request = NULL; }
    uint64_t id = request ? classic_send(operation, fields) : 0;
    if (!id) { if (request) classic_free_request(request); return 0; }
    request->id = id;
    request->token = token;
    request->operation = kind;
    request->protocol = protocol;
    request->number = number;
    request->deadline = seconds > 0 ? backend->monotonicTime() + seconds : DBL_MAX;
    request->next = classic_requests;
    classic_requests = request;
    return id;
}

/* Consumes `fields`. */
static TKPStatus classic_start(CFStringRef operation, CFMutableDictionaryRef fields, ClassicOperation kind, uint64_t token, const char *device,
                               TKPBluetoothProtocol protocol, uint16_t number, double seconds) {
    TKPStatus status = kTKPStatusSuccess;
    if (!classic_handler.size) status = kTKPStatusInvalid;
    for (ClassicRequest *request = classic_requests; request; request = request->next)
        if (!request->dropped && request->operation <= ClassicListen && request->token == token) status = kTKPStatusInvalid;
    if (status == kTKPStatusSuccess && (!classic_ready() || !classic_begin(operation, fields, kind, token, device, protocol, number, seconds)))
        status = kTKPStatusUnavailable;
    CFRelease(fields);
    return status;
}

static void classic_channel_send(CFStringRef operation, const char *identifier) {
    CFMutableDictionaryRef fields = native_channel_fields(identifier);
    classic_send(operation, fields);
    CFRelease(fields);
}

/* Channels */

static void classic_unwatch(ClassicStream *stream) {
    if (stream->watch) backend->unwatchDescriptor(stream->watch);
    stream->watch = NULL;
    stream->interests = 0;
}
static void classic_free_stream(ClassicStream *stream, bool tell) {
    ClassicStream **slot = &classic_streams;
    while (*slot && *slot != stream) slot = &(*slot)->next;
    if (*slot) *slot = stream->next;
    classic_unwatch(stream);
    if (tell) classic_channel_send(CFSTR("closeClassicChannel"), stream->identifier);
    close(stream->fd);
    if (stream->input) CFRelease(stream->input);
    free(stream->identifier);
    free(stream);
}

static ClassicStream *classic_find_stream(const char *identifier) {
    for (ClassicStream *stream = classic_streams; identifier && stream; stream = stream->next)
        if (!strcmp(stream->identifier, identifier)) return stream;
    return NULL;
}

/* Joins a channel to a new socket pair, and returns the program's end or -1.
 * Local sockets have no packets with an end of file here, so an L2CAP channel
 * gets datagrams: once it is closed, reading fails with ECONNRESET. */
static int classic_join(const char *identifier, bool packets, uint16_t incoming, uint16_t outgoing) {
    int descriptors[2], one = 1, buffer = ClassicSocketBuffer, in = incoming, out = outgoing;
    if (!identifier || classic_find_stream(identifier) || socketpair(AF_UNIX, packets ? SOCK_DGRAM : SOCK_STREAM, 0, descriptors) != 0) return -1;
    bool ready = fcntl(descriptors[0], F_SETFL, O_NONBLOCK) == 0;
    for (int i = 0; i < 2; i++)
        ready = ready && fcntl(descriptors[i], F_SETFD, FD_CLOEXEC) == 0 && setsockopt(descriptors[i], SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one) == 0;
    /* What a socket may send is the largest packet, so one too large for the device fails at once. */
    if (packets)
        ready = ready && incoming && outgoing && setsockopt(descriptors[0], SOL_SOCKET, SO_SNDBUF, &in, sizeof in) == 0 &&
            setsockopt(descriptors[1], SOL_SOCKET, SO_SNDBUF, &out, sizeof out) == 0 &&
            setsockopt(descriptors[0], SOL_SOCKET, SO_RCVBUF, &buffer, sizeof buffer) == 0 &&
            setsockopt(descriptors[1], SOL_SOCKET, SO_RCVBUF, &buffer, sizeof buffer) == 0;
    ClassicStream *stream = ready ? calloc(1, sizeof *stream) : NULL;
    if (stream && !(stream->identifier = strdup(identifier))) { free(stream); stream = NULL; }
    if (!stream) { close(descriptors[0]); close(descriptors[1]); return -1; }
    stream->fd = descriptors[0];
    stream->packets = packets;
    stream->next = classic_streams;
    classic_streams = stream;
    return descriptors[1];
}

static void classic_flush(ClassicStream *stream) {
    stream->blocked = false;
    if (!stream->input) return;
    size_t length = (size_t)CFDataGetLength(stream->input);
    while (stream->offset < length) {
        ssize_t sent = send(stream->fd, CFDataGetBytePtr(stream->input) + stream->offset, length - stream->offset, 0);
        if (sent < 0 && errno == EINTR) continue;
        if (sent < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == ENOBUFS)) { stream->blocked = true; return; }
        if (sent < 0) { stream->closed = true; break; }
        stream->offset += (size_t)sent;
    }
    CFRelease(stream->input);
    stream->input = NULL;
    stream->offset = 0;
}

static void classic_stream_ready(void *context, int descriptor, TKPWatchEvents events) {
    (void)context; (void)events;
    for (ClassicStream *stream = classic_streams; stream; stream = stream->next)
        if (stream->fd == descriptor) { classic_pump(); return; }
}

/* Whether the channel goes on. */
static bool classic_pump_stream(ClassicStream *stream) {
    static uint8_t bytes[65536];
    classic_flush(stream);
    if (!stream->sending) {
        ssize_t length = recv(stream->fd, bytes, stream->packets ? sizeof bytes : 4096, 0);
        if (length < 0 && (stream->closed || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR))) return false;
        if (length == 0 && !stream->packets) return false;
        if (length >= 0) {
            CFMutableDictionaryRef fields = native_channel_fields(stream->identifier);
            native_put_bytes(fields, CFSTR("data"), bytes, (size_t)length);
            stream->sending = classic_begin(CFSTR("sendClassicChannel"), fields, ClassicSend, 0, stream->identifier, 0, 0, 0) != 0;
            CFRelease(fields);
            if (!stream->sending) return false;
        }
    }
    if (!stream->input && !stream->receiving && !stream->closed) {
        CFMutableDictionaryRef fields = native_channel_fields(stream->identifier);
        stream->receiving = classic_begin(CFSTR("receiveClassicChannel"), fields, ClassicReceive, 0, stream->identifier, 0, 0, 0) != 0;
        CFRelease(fields);
        if (!stream->receiving) return false;
    }
    /* A datagram socket looks writable while the other end is full, so the timer tries that again. */
    TKPWatchEvents interests = (stream->sending ? 0 : kTKPWatchReadable) | (stream->blocked && !stream->packets ? kTKPWatchWritable : 0);
    if (interests != stream->interests) {
        classic_unwatch(stream);
        if (interests && backend->watchDescriptor(stream->fd, interests, classic_stream_ready, NULL, &stream->watch) == kTKPStatusSuccess)
            stream->interests = interests;
    }
    return true;
}

static void classic_pump(void) {
    for (ClassicStream *stream = classic_streams, *next; stream; stream = next) {
        next = stream->next;
        if (!classic_pump_stream(stream)) classic_free_stream(stream, true);
    }
}

static void classic_opened(uint64_t token, const char *device, TKPBluetoothProtocol protocol, uint16_t number, CFTypeRef value, TKPStatus status) {
    TKPBluetoothChannel channel = {.size = sizeof channel, .request = token, .device = device, .protocol = protocol, .number = number, .fd = -1, .status = status};
    char *identifier = native_copy_string(native_get(value, CFSTR("identifier")));
    if (status == kTKPStatusSuccess) {
        channel.number = (uint16_t)native_integer(native_get(value, CFSTR("number")), number);
        channel.incomingMTU = (uint16_t)native_integer(native_get(value, CFSTR("incomingMTU")), 0);
        channel.outgoingMTU = (uint16_t)native_integer(native_get(value, CFSTR("outgoingMTU")), 0);
        if (classic_handler.channelOpened) channel.fd = classic_join(identifier, protocol == kTKPBluetoothProtocolL2CAP, channel.incomingMTU, channel.outgoingMTU);
        if (channel.fd < 0) {
            channel.status = kTKPStatusUnavailable;
            if (identifier) classic_channel_send(CFSTR("closeClassicChannel"), identifier);
        }
    }
    free(identifier);
    /* An incoming channel that can't be given is no news. */
    if (classic_handler.channelOpened && (token || channel.fd >= 0)) classic_handler.channelOpened(classic_handler.context, &channel);
}

/* Replies */

static void classic_records(ClassicRequest *request, CFTypeRef list, TKPStatus status) {
    if (!classic_handler.recordsFound) return;
    CFIndex count = status == kTKPStatusSuccess ? native_count(list) : 0;
    TKPBluetoothServiceRecord *records = count ? calloc((size_t)count, sizeof *records) : NULL;
    if (count && !records) { status = kTKPStatusNoMemory; count = 0; }
    size_t used = 0;
    for (CFIndex i = 0; i < count; i++) {
        CFTypeRef data = CFArrayGetValueAtIndex(list, i);
        if (CFGetTypeID(data) == CFDataGetTypeID()) records[used++] = (TKPBluetoothServiceRecord){CFDataGetBytePtr(data), (size_t)CFDataGetLength(data)};
    }
    classic_handler.recordsFound(classic_handler.context, request->token, request->name, records, used, status);
    free(records);
}

/* Gives back what a request made after nobody waited for it. */
static void classic_discard(ClassicRequest *request, CFTypeRef payload) {
    CFMutableDictionaryRef fields = native_dictionary();
    if (request->operation == ClassicOpen) {
        CFTypeRef identifier = native_get(classic_value(payload, CFSTR("classicChannel")), CFSTR("identifier"));
        if (identifier) { CFDictionarySetValue(fields, CFSTR("channel"), identifier); classic_send(CFSTR("closeClassicChannel"), fields); }
    } else if (request->operation == ClassicPublish) {
        CFTypeRef record = classic_value(payload, CFSTR("classicRecord"));
        if (record) { CFDictionarySetValue(fields, CFSTR("record"), record); classic_send(CFSTR("unpublishClassicRecord"), fields); }
    } else if (request->operation == ClassicListen) {
        int64_t number = native_integer(classic_value(payload, CFSTR("classicChannelNumber")), 0);
        if (number) { classic_put_channel(fields, request->protocol, (uint16_t)number); classic_send(CFSTR("unlistenClassicChannel"), fields); }
    }
    CFRelease(fields);
}

static void classic_reply(ClassicRequest *request, CFTypeRef payload, bool failed) {
    TKPStatus status = classic_status(payload, failed);
    if (request->dropped) { if (status == kTKPStatusSuccess) classic_discard(request, payload); return; }
    void *context = classic_handler.context;
    switch (request->operation) {
    case ClassicConnect:
        if (classic_handler.connected) classic_handler.connected(context, request->token, request->name, status);
        break;
    case ClassicPair:
        if (classic_handler.paired) classic_handler.paired(context, request->token, request->name, status);
        break;
    case ClassicFindRecords: classic_records(request, classic_value(payload, CFSTR("classicRecords")), status); break;
    case ClassicPublish:
        if (classic_handler.recordPublished) {
            int64_t record = failed ? 0 : native_integer(classic_value(payload, CFSTR("classicRecord")), 0);
            classic_handler.recordPublished(context, request->token, (uint64_t)record, status);
        }
        break;
    case ClassicListen:
        if (classic_handler.listening) {
            int64_t number = failed ? request->number : native_integer(classic_value(payload, CFSTR("classicChannelNumber")), request->number);
            classic_handler.listening(context, request->token, request->protocol, (uint16_t)number, status);
        }
        break;
    case ClassicOpen: classic_opened(request->token, request->name, request->protocol, request->number, classic_value(payload, CFSTR("classicChannel")), status); break;
    case ClassicSend: case ClassicReceive: {
        ClassicStream *stream = classic_find_stream(request->name);
        if (!stream) break;
        if (status != kTKPStatusSuccess) { classic_free_stream(stream, true); break; }
        if (request->operation == ClassicSend) { stream->sending = false; break; }
        stream->receiving = false;
        CFTypeRef data = classic_value(payload, CFSTR("data"));
        /* An empty packet would look like the channel's end. */
        if (data && !stream->closed && CFGetTypeID(data) == CFDataGetTypeID() && CFDataGetLength(data)) stream->input = CFRetain(data);
        break;
    }
    case ClassicIgnore: break;
    }
}

/* Pairing */

static void classic_free_prompt(ClassicPrompt *prompt) { free(prompt->transaction); free(prompt); }

static void classic_answer(const char *transaction, bool accepted, const char *pin, int64_t passkey) {
    CFMutableDictionaryRef fields = native_dictionary();
    native_put_string(fields, CFSTR("transaction"), transaction);
    CFDictionarySetValue(fields, CFSTR("accepted"), accepted ? kCFBooleanTrue : kCFBooleanFalse);
    if (pin) native_put_string(fields, CFSTR("pin"), pin);
    if (passkey >= 0) native_put_integer(fields, CFSTR("passkey"), passkey);
    classic_send(CFSTR("classicPairingAnswer"), fields);
    CFRelease(fields);
}

static void classic_ask(CFTypeRef fields) {
    static const struct { CFStringRef name; TKPBluetoothPairingKind kind; } kinds[] = {
        {CFSTR("pin"), kTKPBluetoothPairingPIN}, {CFSTR("passkey"), kTKPBluetoothPairingPasskey}, {CFSTR("confirm"), kTKPBluetoothPairingConfirm},
        {CFSTR("authorize"), kTKPBluetoothPairingAuthorize}, {CFSTR("displayPasskey"), kTKPBluetoothPairingDisplayPasskey},
        {CFSTR("displayPIN"), kTKPBluetoothPairingDisplayPIN},
    };
    char *transaction = native_copy_string(native_get(fields, CFSTR("transaction"))), *device = native_copy_string(native_get(fields, CFSTR("peer")));
    char *pin = native_copy_string(native_get(fields, CFSTR("pin")));
    CFTypeRef name = native_get(fields, CFSTR("kind"));
    TKPBluetoothPairingKind kind = 0;
    for (size_t i = 0; name && i < sizeof kinds / sizeof *kinds; i++) if (CFEqual(name, kinds[i].name)) kind = kinds[i].kind;
    ClassicPrompt *prompt = transaction && device && kind && classic_handler.pairingRequested ? calloc(1, sizeof *prompt) : NULL;
    if (prompt) {
        uint64_t number = prompt->number = ++classic_next_prompt;
        prompt->kind = kind;
        if (kind == kTKPBluetoothPairingDisplayPasskey || kind == kTKPBluetoothPairingDisplayPIN) {
            /* The daemon only wants to know that it is shown. */
            classic_answer(transaction, true, NULL, -1);
            free(prompt);
        } else {
            prompt->transaction = transaction;
            transaction = NULL;
            prompt->deadline = backend->monotonicTime() + ClassicAnswerSeconds;
            prompt->next = classic_prompts;
            classic_prompts = prompt;
        }
        classic_handler.pairingRequested(classic_handler.context, number, device, kind, (uint32_t)native_integer(native_get(fields, CFSTR("number")), 0), pin);
    } else if (transaction) classic_answer(transaction, false, NULL, -1);
    free(transaction); free(device); free(pin);
}

static ClassicPrompt **classic_find_prompt(uint64_t number, const char *transaction) {
    ClassicPrompt **slot = &classic_prompts;
    while (*slot && (transaction ? strcmp((*slot)->transaction, transaction) != 0 : (*slot)->number != number)) slot = &(*slot)->next;
    return slot;
}

/* Ends a question without the user's answer. */
static void classic_withdraw(ClassicPrompt **slot, bool answer) {
    ClassicPrompt *prompt = *slot;
    uint64_t number = prompt->number;
    *slot = prompt->next;
    if (answer) classic_answer(prompt->transaction, false, NULL, -1);
    classic_free_prompt(prompt);
    if (classic_handler.pairingEnded) classic_handler.pairingEnded(classic_handler.context, number);
}

/* Events */

static void classic_visit_device(CFTypeRef value, void (*visit)(void *context, const TKPBluetoothDevice *device), void *context) {
    char *address = native_copy_string(native_get(value, CFSTR("peer"))), *name = native_copy_string(native_get(value, CFSTR("name")));
    CFTypeRef list = native_get(value, CFSTR("services")), rssi = native_get(value, CFSTR("rssi"));
    size_t count = (size_t)native_count(list), used = 0;
    char **services = count ? calloc(count, sizeof *services) : NULL;
    for (size_t i = 0; services && i < count; i++) if ((services[used] = native_copy_string(CFArrayGetValueAtIndex(list, (CFIndex)i)))) used++;
    TKPBluetoothDevice device = {
        .size = sizeof device, .address = address, .name = name, .deviceClass = (uint32_t)native_integer(native_get(value, CFSTR("deviceClass")), 0),
        .rssi = (int32_t)native_integer(rssi, 0), .rssiKnown = rssi != NULL,
        .paired = native_get(value, CFSTR("paired")) == kCFBooleanTrue, .connected = native_get(value, CFSTR("connected")) == kCFBooleanTrue,
        .services = (const char *const *)services, .serviceCount = used,
    };
    if (address && visit) visit(context, &device);
    while (used) free(services[--used]);
    free(services); free(address); free(name);
}

/* Returns whether the controller may have changed. */
static bool classic_event(CFTypeRef payload) {
    CFTypeRef value;
    if (native_get(payload, CFSTR("classicControllerChanged")) || native_get(payload, CFSTR("adapter")) || native_get(payload, CFSTR("adapters"))) return true;
    if ((value = classic_value(payload, CFSTR("classicDeviceFound")))) classic_visit_device(value, classic_handler.deviceFound, classic_handler.context);
    else if ((value = classic_value(payload, CFSTR("classicDeviceChanged")))) classic_visit_device(value, classic_handler.deviceChanged, classic_handler.context);
    else if ((value = native_get(payload, CFSTR("classicDeviceRemoved")))) {
        char *address = native_copy_string(native_get(value, CFSTR("peer")));
        if (address && classic_handler.deviceRemoved) classic_handler.deviceRemoved(classic_handler.context, address);
        free(address);
    } else if ((value = native_get(payload, CFSTR("classicInquiryFinished")))) {
        if (!classic_inquiring) return false;
        classic_inquiring = false;
        if (classic_handler.inquiryFinished)
            classic_handler.inquiryFinished(classic_handler.context, native_get(value, CFSTR("error")) ? kTKPStatusUnavailable : kTKPStatusSuccess);
    } else if ((value = native_get(payload, CFSTR("classicPairingPrompt")))) classic_ask(value);
    else if ((value = native_get(payload, CFSTR("classicPairingEnded")))) {
        char *transaction = native_copy_string(native_get(value, CFSTR("transaction")));
        ClassicPrompt **slot = transaction ? classic_find_prompt(0, transaction) : NULL;
        if (slot && *slot) classic_withdraw(slot, false);
        free(transaction);
    } else if ((value = classic_value(payload, CFSTR("classicChannelOpened")))) {
        char *address = native_copy_string(native_get(value, CFSTR("peer")));
        CFTypeRef transport = native_get(value, CFSTR("transport"));
        if (address && transport)
            classic_opened(0, address, CFEqual(transport, CFSTR("rfcomm")) ? kTKPBluetoothProtocolRFCOMM : kTKPBluetoothProtocolL2CAP, 0, value, kTKPStatusSuccess);
        free(address);
    }
    return false;
}

static ClassicRequest *classic_take(uint64_t id) {
    ClassicRequest **slot = &classic_requests;
    while (*slot && (*slot)->id != id) slot = &(*slot)->next;
    ClassicRequest *request = *slot;
    if (request) *slot = request->next;
    return request;
}

static bool classic_message(xpc_object_t message) {
    classic_alive = true;
    CFPropertyListRef payload = classic_copy_payload(message);
    bool changed = false;
    if (xpc_dictionary_get_bool(message, "event")) changed = payload && classic_event(payload);
    else {
        ClassicRequest *request = classic_take(xpc_dictionary_get_uint64(message, "request"));
        if (request) { classic_reply(request, payload, xpc_dictionary_get_bool(message, "failed")); classic_free_request(request); }
    }
    if (payload) CFRelease(payload);
    return changed;
}

/* The daemon went away, and with it all it did for this session. */
static void classic_lost(void) {
    uint64_t generation = classic_generation;
    bool alive = classic_alive, inquiring = classic_inquiring;
    classic_inquiring = false;
    classic_close_session();
    classic_next_session = backend->monotonicTime() + ClassicRetrySeconds;
    while (classic_streams) classic_free_stream(classic_streams, false);
    /* A request that a callback makes from here on is refused, as there is no session. */
    while (classic_requests && generation == classic_generation) {
        ClassicRequest *request = classic_take(classic_requests->id);
        classic_reply(request, NULL, true);
        classic_free_request(request);
    }
    while (classic_prompts && generation == classic_generation) classic_withdraw(&classic_prompts, false);
    if (inquiring && generation == classic_generation && classic_handler.inquiryFinished) classic_handler.inquiryFinished(classic_handler.context, kTKPStatusUnavailable);
    if (alive && generation == classic_generation && classic_handler.controllerChanged) classic_handler.controllerChanged(classic_handler.context);
}

static void classic_expire(void) {
    uint64_t generation = classic_generation;
    double now = backend->monotonicTime();
    for (ClassicRequest *request = classic_requests; request;) {
        if (now < request->deadline) { request = request->next; continue; }
        /* It stays, dropped, for a result that was already on its way. */
        ClassicRequest told = *request;
        told.name = request->name ? strdup(request->name) : NULL;
        request->dropped = true;
        request->deadline = DBL_MAX;
        classic_cancel(request->id);
        classic_reply(&told, NULL, true);
        free(told.name);
        if (generation != classic_generation) return;
        request = classic_requests;
    }
    for (ClassicPrompt **slot = &classic_prompts; *slot;) {
        if (now < (*slot)->deadline) { slot = &(*slot)->next; continue; }
        classic_withdraw(slot, true);
        if (generation != classic_generation) return;
        slot = &classic_prompts;
    }
}

static void classic_tick(void *context) {
    (void)context;
    if (!classic_session) { if (classic_handler.size) classic_ready(); return; }
    uint64_t generation = classic_generation;
    pthread_mutex_lock(&classic_session->lock);
    BluetoothMessage *messages = classic_session->messages;
    classic_session->messages = classic_session->last = NULL;
    classic_session->count = 0;
    bool failed = classic_session->failed, changed = false;
    pthread_mutex_unlock(&classic_session->lock);
    for (BluetoothMessage *message = messages; message && generation == classic_generation; message = message->next)
        changed = classic_message(message->message) || changed;
    bluetooth_free_messages(messages);
    if (generation != classic_generation) return;
    if (failed) { classic_lost(); return; }
    if (changed && classic_handler.controllerChanged) classic_handler.controllerChanged(classic_handler.context);
    if (generation != classic_generation) return;
    classic_expire();
    if (generation == classic_generation) classic_pump();
}

/* The table */

static void classic_reset(void) {
    classic_generation++;
    classic_close_session();
    while (classic_streams) classic_free_stream(classic_streams, false);
    while (classic_requests) classic_free_request(classic_take(classic_requests->id));
    while (classic_prompts) { ClassicPrompt *next = classic_prompts->next; classic_free_prompt(classic_prompts); classic_prompts = next; }
    if (classic_timer) { backend->timerCancel(classic_timer); classic_timer = NULL; }
    memset(&classic_handler, 0, sizeof classic_handler);
    classic_inquiring = false;
    classic_next_session = 0;
}

static void classic_set_handler(const TKPBluetoothClassicHandler *handler) {
    if (!darwin_started || !handler || handler->size < offsetof(TKPBluetoothClassicHandler, controllerChanged)) {
        if (classic_handler.size) classic_reset();
        return;
    }
    bool first = !classic_handler.size;
    /* What the last handler asked for isn't the new one's. */
    for (ClassicRequest *request = classic_requests; request; request = request->next) {
        if (request->dropped || request->operation > ClassicListen) continue;
        request->dropped = true;
        request->deadline = DBL_MAX;
        classic_cancel(request->id);
    }
    while (classic_prompts) {
        ClassicPrompt *prompt = classic_prompts;
        classic_prompts = prompt->next;
        classic_answer(prompt->transaction, false, NULL, -1);
        classic_free_prompt(prompt);
    }
    memset(&classic_handler, 0, sizeof classic_handler);
    memcpy(&classic_handler, handler, handler->size < sizeof classic_handler ? handler->size : sizeof classic_handler);
    if (!classic_timer) backend->timerCreate(0.05, true, classic_tick, NULL, &classic_timer);
    if (classic_session && first) classic_observe();
    else classic_ready();
}

/* A controller that is there but turned off, or else the one that has the given address. */
static char *classic_copy_adapter(const char *address) {
    CFPropertyListRef reply;
    if (classic_call(CFSTR("listAdapters"), NULL, ClassicCallSeconds, &reply) != kTKPStatusSuccess) return NULL;
    CFTypeRef adapters = classic_value(reply, CFSTR("adapters"));
    char *found = NULL;
    for (CFIndex i = 0; !found && i < native_count(adapters); i++) {
        CFTypeRef adapter = CFArrayGetValueAtIndex(adapters, i);
        if (native_get(adapter, CFSTR("available")) != kCFBooleanTrue) continue;
        char *identifier = native_copy_string(native_get(adapter, CFSTR("identifier")));
        if (identifier && strlen(identifier) >= 17 &&
            (address ? !strncasecmp(identifier, address, 17) : native_get(adapter, CFSTR("enabled")) == kCFBooleanFalse)) found = identifier;
        else free(identifier);
    }
    CFRelease(reply);
    return found;
}

static TKPStatus classic_controller(void (*visit)(void *context, const TKPBluetoothController *controller), void *context) {
    if (!visit) return kTKPStatusInvalid;
    CFPropertyListRef reply;
    classic_call(CFSTR("classicController"), NULL, ClassicCallSeconds, &reply);
    CFTypeRef value = classic_value(reply, CFSTR("classicController"));
    TKPBluetoothController controller = {.size = sizeof controller};
    char *address = native_copy_string(native_get(value, CFSTR("address"))), *name = native_copy_string(native_get(value, CFSTR("name")));
    if (address) {
        controller.powered = true;
        controller.deviceClass = (uint32_t)native_integer(native_get(value, CFSTR("deviceClass")), 0);
        controller.discoverable = native_get(value, CFSTR("discoverable")) == kCFBooleanTrue;
    } else if ((address = classic_copy_adapter(NULL))) address[17] = 0;
    if (reply) CFRelease(reply);
    controller.address = address;
    controller.name = name ? name : "";
    if (address) visit(context, &controller);
    TKPStatus status = address ? kTKPStatusSuccess : kTKPStatusUnavailable;
    free(address); free(name);
    return status;
}

static TKPStatus classic_set_powered(bool powered) {
    CFPropertyListRef reply;
    classic_call(CFSTR("classicController"), NULL, ClassicCallSeconds, &reply);
    char *address = native_copy_string(native_get(classic_value(reply, CFSTR("classicController")), CFSTR("address")));
    if (reply) CFRelease(reply);
    char *identifier = powered == (address != NULL) ? NULL : classic_copy_adapter(address);
    TKPStatus status = address && powered ? kTKPStatusSuccess : kTKPStatusUnavailable;
    if (!address && !powered && (identifier = classic_copy_adapter(NULL))) {
        /* It is off already. */
        free(identifier);
        identifier = NULL;
        status = kTKPStatusSuccess;
    }
    if (identifier) {
        CFMutableDictionaryRef fields = native_dictionary();
        native_put_string(fields, CFSTR("identifier"), identifier);
        CFDictionarySetValue(fields, CFSTR("enabled"), powered ? kCFBooleanTrue : kCFBooleanFalse);
        /* The controller is set up again before this ends. */
        status = classic_call(CFSTR("setAdapterEnabled"), fields, 10, NULL);
        CFRelease(fields);
    }
    free(identifier); free(address);
    return status;
}

static TKPStatus classic_set_name(const char *name) {
    if (!name) return kTKPStatusInvalid;
    CFMutableDictionaryRef fields = native_dictionary();
    native_put_string(fields, CFSTR("name"), name);
    return classic_simple(CFSTR("setLocalName"), fields);
}

static TKPStatus classic_set_discoverable(bool discoverable) {
    CFMutableDictionaryRef fields = native_dictionary();
    CFDictionarySetValue(fields, CFSTR("enabled"), discoverable ? kCFBooleanTrue : kCFBooleanFalse);
    return classic_simple(CFSTR("setClassicDiscoverable"), fields);
}

static TKPStatus classic_devices(void (*visit)(void *context, const TKPBluetoothDevice *device), void *context) {
    if (!visit) return kTKPStatusInvalid;
    CFPropertyListRef reply;
    TKPStatus status = classic_call(CFSTR("listClassicDevices"), NULL, ClassicCallSeconds, &reply);
    CFTypeRef devices = classic_value(reply, CFSTR("classicDevices"));
    for (CFIndex i = 0; i < native_count(devices); i++) classic_visit_device(CFArrayGetValueAtIndex(devices, i), visit, context);
    if (reply) CFRelease(reply);
    return status;
}

static TKPStatus classic_start_inquiry(void) {
    TKPStatus status = classic_simple(CFSTR("startClassicInquiry"), NULL);
    if (status == kTKPStatusSuccess) classic_inquiring = true;
    return status;
}
static void classic_stop_inquiry(void) {
    if (classic_inquiring) classic_simple(CFSTR("stopClassicInquiry"), NULL);
    classic_inquiring = false;
}

static TKPStatus classic_device_call(CFStringRef operation, const char *device) {
    CFMutableDictionaryRef fields = classic_device_fields(device);
    return fields ? classic_simple(operation, fields) : kTKPStatusInvalid;
}
static TKPStatus classic_disconnect(const char *device) { return classic_device_call(CFSTR("disconnectClassic"), device); }
static TKPStatus classic_cancel_pairing(const char *device) { return classic_device_call(CFSTR("cancelClassicPairing"), device); }
static TKPStatus classic_unpair(const char *device) { return classic_device_call(CFSTR("unpairClassic"), device); }

static TKPStatus classic_connect(uint64_t token, const char *device) {
    CFMutableDictionaryRef fields = classic_device_fields(device);
    return fields ? classic_start(CFSTR("connectClassic"), fields, ClassicConnect, token, device, 0, 0, ClassicRequestSeconds) : kTKPStatusInvalid;
}
static TKPStatus classic_pair(uint64_t token, const char *device) {
    CFMutableDictionaryRef fields = classic_device_fields(device);
    if (!fields) return kTKPStatusInvalid;
    /* A keyboard and a display: the handler can show, ask and compare. */
    native_put_integer(fields, CFSTR("io"), 4);
    CFDictionarySetValue(fields, CFSTR("authenticated"), kCFBooleanFalse);
    return classic_start(CFSTR("pairClassic"), fields, ClassicPair, token, device, 0, 0, ClassicPairingSeconds);
}

static TKPStatus classic_reply_pairing(uint64_t number, bool accepted, const char *pin, uint32_t passkey) {
    ClassicPrompt **slot = classic_find_prompt(number, NULL), *prompt = *slot;
    if (!prompt) return kTKPStatusInvalid;
    bool isPIN = prompt->kind == kTKPBluetoothPairingPIN, isPasskey = prompt->kind == kTKPBluetoothPairingPasskey;
    if (accepted && ((isPIN && (!pin || !*pin || strlen(pin) > 16)) || (isPasskey && passkey > 999999))) return kTKPStatusInvalid;
    *slot = prompt->next;
    classic_answer(prompt->transaction, accepted, accepted && isPIN ? pin : NULL, accepted && isPasskey ? (int64_t)passkey : -1);
    classic_free_prompt(prompt);
    return kTKPStatusSuccess;
}

static TKPStatus classic_find_records(uint64_t token, const char *device, const char *service) {
    CFMutableDictionaryRef fields = classic_device_fields(device);
    if (!fields) return kTKPStatusInvalid;
    if (service) native_put_string(fields, CFSTR("service"), service);
    return classic_start(CFSTR("findClassicRecords"), fields, ClassicFindRecords, token, device, 0, 0, ClassicRequestSeconds);
}
static TKPStatus classic_publish_record(uint64_t token, const TKPBluetoothServiceRecord *record) {
    if (!record || !record->bytes || !record->length || record->length > UINT16_MAX) return kTKPStatusInvalid;
    CFMutableDictionaryRef fields = native_dictionary();
    native_put_bytes(fields, CFSTR("record"), record->bytes, record->length);
    return classic_start(CFSTR("publishClassicRecord"), fields, ClassicPublish, token, NULL, 0, 0, ClassicRequestSeconds);
}
static TKPStatus classic_unpublish_record(uint64_t record) {
    if (!record || record > UINT32_MAX) return kTKPStatusInvalid;
    CFMutableDictionaryRef fields = native_dictionary();
    native_put_integer(fields, CFSTR("record"), (int64_t)record);
    return classic_simple(CFSTR("unpublishClassicRecord"), fields);
}

static TKPStatus classic_open_channel(uint64_t token, const char *device, TKPBluetoothProtocol protocol, uint16_t number, const char *service, bool secure) {
    if (!classic_is_protocol(protocol) || (number ? !classic_is_number(protocol, number) : protocol != kTKPBluetoothProtocolRFCOMM || !service)) return kTKPStatusInvalid;
    CFMutableDictionaryRef fields = classic_device_fields(device);
    if (!fields) return kTKPStatusInvalid;
    classic_put_channel(fields, protocol, number);
    if (service) native_put_string(fields, CFSTR("service"), service);
    CFDictionarySetValue(fields, CFSTR("secure"), secure ? kCFBooleanTrue : kCFBooleanFalse);
    return classic_start(CFSTR("openClassicChannel"), fields, ClassicOpen, token, device, protocol, number, ClassicRequestSeconds);
}
static TKPStatus classic_listen(uint64_t token, TKPBluetoothProtocol protocol, uint16_t number, bool secure) {
    if (!classic_is_protocol(protocol) || (number && !classic_is_number(protocol, number))) return kTKPStatusInvalid;
    CFMutableDictionaryRef fields = native_dictionary();
    classic_put_channel(fields, protocol, number);
    CFDictionarySetValue(fields, CFSTR("secure"), secure ? kCFBooleanTrue : kCFBooleanFalse);
    return classic_start(CFSTR("listenClassicChannel"), fields, ClassicListen, token, NULL, protocol, number, ClassicRequestSeconds);
}
static TKPStatus classic_stop_listening(TKPBluetoothProtocol protocol, uint16_t number) {
    if (!classic_is_protocol(protocol) || !classic_is_number(protocol, number)) return kTKPStatusInvalid;
    CFMutableDictionaryRef fields = native_dictionary();
    classic_put_channel(fields, protocol, number);
    return classic_simple(CFSTR("unlistenClassicChannel"), fields);
}

static const TKPBluetoothClassicInterface darwin_classic = {
    .size = sizeof(TKPBluetoothClassicInterface), .setHandler = classic_set_handler,
    .controller = classic_controller, .setPowered = classic_set_powered, .setName = classic_set_name, .setDiscoverable = classic_set_discoverable,
    .devices = classic_devices, .startInquiry = classic_start_inquiry, .stopInquiry = classic_stop_inquiry,
    .connect = classic_connect, .disconnect = classic_disconnect,
    .pair = classic_pair, .cancelPairing = classic_cancel_pairing, .unpair = classic_unpair, .replyPairing = classic_reply_pairing,
    .findRecords = classic_find_records, .publishRecord = classic_publish_record, .unpublishRecord = classic_unpublish_record,
    .openChannel = classic_open_channel, .listen = classic_listen, .stopListening = classic_stop_listening,
};
