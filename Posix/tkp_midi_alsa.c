/*
 * The "org.tunki.midi" extension for the POSIX platform library, on top of
 * the ALSA sequencer.
 *
 * libasound is opened at run time and the few functions used are looked up
 * by name, with their prototypes declared here, so the library builds
 * without ALSA headers and loads on a system without ALSA. When the library
 * or the sequencer is missing, `tkp_posix_midi` returns null and the
 * extension is absent.
 *
 * Endpoint identifiers: an ALSA port is addressed by a client number and a
 * port number, each 1 to 255 for anything this layer exposes (client 0 is
 * the system's own). The address is `client * 256 + port`. A source's
 * identifier is that number, a destination's identifier is its negation, so
 * the identifiers are nonzero and also differ between the two directions of
 * a port that can both send and receive.
 *
 * The program has one sequencer client, named after the program, with one
 * internal port. Subscriptions from sources end at that port, and messages
 * to destinations leave from it. The internal port is subscribed to the
 * system announce port, whose events report ports appearing and going.
 * Incoming events are read when the sequencer's descriptor is ready, from
 * inside the platform's `pumpEvents`.
 */
#include "TKP.h"
#include "TKPMIDI.h"

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdbool.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* ---- The part of ALSA's public interface this file uses ---- */

typedef void *seq_handle;      /* snd_seq_t * */
typedef void *client_info;     /* snd_seq_client_info_t * */
typedef void *port_info;       /* snd_seq_port_info_t * */
typedef void *midi_codec;      /* snd_midi_event_t * */

/* snd_seq_event_t as documented: 28 bytes, the payload a 12-byte union. */
typedef struct seq_event {
    unsigned char type;
    unsigned char flags;
    unsigned char tag;
    unsigned char queue;
    uint32_t time[2];
    unsigned char source_client, source_port;
    unsigned char dest_client, dest_port;
    unsigned char data[12];
} seq_event;

enum {
    OPEN_DUPLEX = 3,
    OPEN_NONBLOCK = 1,

    CAP_READ = 1 << 0,
    CAP_WRITE = 1 << 1,
    CAP_SUBS_READ = 1 << 5,
    CAP_SUBS_WRITE = 1 << 6,

    PORT_TYPE_MIDI_GENERIC = 1 << 1,
    PORT_TYPE_HARDWARE = 1 << 16,
    PORT_TYPE_APPLICATION = 1 << 20,

    CLIENT_TYPE_USER = 1,

    FLAG_TIME_REAL = 1 << 0,
    FLAG_LENGTH_VARIABLE = 1 << 2,
    FLAG_LENGTH_MASK = 3 << 2,

    ADDRESS_SUBSCRIBERS = 254,
    QUEUE_DIRECT = 253,

    EVENT_START_QUEUE = 30,
    EVENT_CLIENT_START = 60,
    EVENT_PORT_CHANGE = 65,
    EVENT_SYSEX = 130,
    EVENT_NONE = 255,

    SYSTEM_CLIENT = 0,
    ANNOUNCE_PORT = 1,
};

static struct alsa {
    int (*open)(seq_handle *, const char *, int, int);
    int (*close)(seq_handle);
    int (*set_client_name)(seq_handle, const char *);
    int (*client_id)(seq_handle);
    int (*create_simple_port)(seq_handle, const char *, unsigned int, unsigned int);
    int (*delete_simple_port)(seq_handle, int);
    int (*connect_from)(seq_handle, int, int, int);
    int (*disconnect_from)(seq_handle, int, int, int);
    int (*client_info_malloc)(client_info *);
    void (*client_info_free)(client_info);
    void (*client_info_set_client)(client_info, int);
    int (*client_info_get_client)(const client_info);
    int (*client_info_get_type)(const client_info);
    const char *(*client_info_get_name)(client_info);
    int (*query_next_client)(seq_handle, client_info);
    int (*port_info_malloc)(port_info *);
    void (*port_info_free)(port_info);
    void (*port_info_set_client)(port_info, int);
    void (*port_info_set_port)(port_info, int);
    int (*port_info_get_port)(const port_info);
    unsigned int (*port_info_get_capability)(const port_info);
    unsigned int (*port_info_get_type)(const port_info);
    const char *(*port_info_get_name)(const port_info);
    int (*query_next_port)(seq_handle, port_info);
    int (*poll_descriptors_count)(seq_handle, short);
    int (*poll_descriptors)(seq_handle, struct pollfd *, unsigned int, short);
    int (*event_input)(seq_handle, seq_event **);
    int (*event_output)(seq_handle, seq_event *);
    int (*event_output_direct)(seq_handle, seq_event *);
    int (*drain_output)(seq_handle);
    int (*alloc_queue)(seq_handle);
    int (*control_queue)(seq_handle, int, int, int, seq_event *);
    int (*codec_new)(size_t, midi_codec *);
    void (*codec_free)(midi_codec);
    void (*codec_no_status)(midi_codec, int);
    void (*codec_reset_encode)(midi_codec);
    long (*codec_encode)(midi_codec, const unsigned char *, long, seq_event *);
    long (*codec_decode)(midi_codec, unsigned char *, long, const seq_event *);
} alsa;

/* Looks up one function; false when the library lacks it. */
static bool lookup(void *library, void *slot, const char *name) {
    void *symbol = dlsym(library, name);
    memcpy(slot, &symbol, sizeof symbol);
    return symbol != NULL;
}

static bool load_alsa(void) {
    void *library = dlopen("libasound.so.2", RTLD_NOW | RTLD_LOCAL);
    if (!library) return false;
    bool ok = true;
#define BIND(field, name) ok = lookup(library, &alsa.field, name) && ok
    BIND(open, "snd_seq_open");
    BIND(close, "snd_seq_close");
    BIND(set_client_name, "snd_seq_set_client_name");
    BIND(client_id, "snd_seq_client_id");
    BIND(create_simple_port, "snd_seq_create_simple_port");
    BIND(delete_simple_port, "snd_seq_delete_simple_port");
    BIND(connect_from, "snd_seq_connect_from");
    BIND(disconnect_from, "snd_seq_disconnect_from");
    BIND(client_info_malloc, "snd_seq_client_info_malloc");
    BIND(client_info_free, "snd_seq_client_info_free");
    BIND(client_info_set_client, "snd_seq_client_info_set_client");
    BIND(client_info_get_client, "snd_seq_client_info_get_client");
    BIND(client_info_get_type, "snd_seq_client_info_get_type");
    BIND(client_info_get_name, "snd_seq_client_info_get_name");
    BIND(query_next_client, "snd_seq_query_next_client");
    BIND(port_info_malloc, "snd_seq_port_info_malloc");
    BIND(port_info_free, "snd_seq_port_info_free");
    BIND(port_info_set_client, "snd_seq_port_info_set_client");
    BIND(port_info_set_port, "snd_seq_port_info_set_port");
    BIND(port_info_get_port, "snd_seq_port_info_get_port");
    BIND(port_info_get_capability, "snd_seq_port_info_get_capability");
    BIND(port_info_get_type, "snd_seq_port_info_get_type");
    BIND(port_info_get_name, "snd_seq_port_info_get_name");
    BIND(query_next_port, "snd_seq_query_next_port");
    BIND(poll_descriptors_count, "snd_seq_poll_descriptors_count");
    BIND(poll_descriptors, "snd_seq_poll_descriptors");
    BIND(event_input, "snd_seq_event_input");
    BIND(event_output, "snd_seq_event_output");
    BIND(event_output_direct, "snd_seq_event_output_direct");
    BIND(drain_output, "snd_seq_drain_output");
    BIND(alloc_queue, "snd_seq_alloc_queue");
    BIND(control_queue, "snd_seq_control_queue");
    BIND(codec_new, "snd_midi_event_new");
    BIND(codec_free, "snd_midi_event_free");
    BIND(codec_no_status, "snd_midi_event_no_status");
    BIND(codec_reset_encode, "snd_midi_event_reset_encode");
    BIND(codec_encode, "snd_midi_event_encode");
    BIND(codec_decode, "snd_midi_event_decode");
#undef BIND
    if (!ok) dlclose(library);
    return ok;
}

/* ---- State ---- */

/* A port this program created for others to see. */
typedef struct virtual_port {
    int port;
    TKPMIDIDirection direction;
    struct virtual_port *next;
} virtual_port;

/* A system exclusive message that has arrived in pieces from one source. */
typedef struct partial_sysex {
    int32_t source;
    uint8_t *bytes;
    size_t length, capacity;
    struct partial_sysex *next;
} partial_sysex;

/* The longest system exclusive message that is reassembled from pieces. */
#define MAX_SYSEX_LENGTH (4u << 20)
#define MAX_WATCHED 4

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static const TKPInterface *platform;
static seq_handle seq;
static int own_client = -1, own_port = -1;
static midi_codec encoder, decoder;
static int queue = -1;
static double queue_base;
static TKPMIDIHandler handler;
static bool has_handler;
static virtual_port *virtuals;
static partial_sysex *partials;
static TKPWatchRef watches[MAX_WATCHED];
static int watched;
static bool opened_once;

static int32_t source_id(int client, int port) { return client * 256 + port; }
static int32_t destination_id(int client, int port) { return -(client * 256 + port); }

/* Splits an identifier into its address; false when it names nothing valid. */
static bool decode_id(int32_t id, bool destination, int *client, int *port) {
    if (destination ? id >= 0 : id <= 0) return false;
    int32_t address = destination ? -id : id;
    *client = address >> 8;
    *port = address & 255;
    return address < 65536 && *client != SYSTEM_CLIENT;
}

static virtual_port *find_virtual(int port) {
    for (virtual_port *v = virtuals; v; v = v->next) if (v->port == port) return v;
    return NULL;
}

/* The program's name, for the sequencer client. */
static void program_name(char *out, size_t size) {
    int fd = open("/proc/self/comm", O_RDONLY);
    ssize_t n = fd >= 0 ? read(fd, out, size - 1) : -1;
    if (fd >= 0) close(fd);
    if (n > 0 && out[n - 1] == '\n') n--;
    if (n <= 0) { strncpy(out, "tunki", size - 1); n = 5; }
    out[n] = 0;
}

/* Opens the sequencer and the program's client, once; false when unavailable. */
static bool open_sequencer(void) {
    if (opened_once) return seq != NULL;
    opened_once = true;
    if (!load_alsa()) return false;
    seq_handle handle = NULL;
    if (alsa.open(&handle, "default", OPEN_DUPLEX, OPEN_NONBLOCK) < 0 || !handle) return false;
    char name[64];
    program_name(name, sizeof name);
    alsa.set_client_name(handle, name);
    int port = alsa.create_simple_port(handle, "Tunki", CAP_READ | CAP_WRITE | CAP_SUBS_WRITE,
                                       PORT_TYPE_MIDI_GENERIC | PORT_TYPE_APPLICATION);
    midi_codec in = NULL, out = NULL;
    if (port < 0 || alsa.codec_new(256, &in) < 0 || alsa.codec_new(32, &out) < 0) {
        if (in) alsa.codec_free(in);
        alsa.close(handle);
        return false;
    }
    /* Every message is delivered with its own status byte. */
    alsa.codec_no_status(out, 1);
    encoder = in;
    decoder = out;
    own_client = alsa.client_id(handle);
    own_port = port;
    alsa.connect_from(handle, port, SYSTEM_CLIENT, ANNOUNCE_PORT);
    seq = handle;
    return true;
}

/* ---- Enumeration ---- */

typedef struct listed_endpoint {
    int32_t id;
    TKPMIDIDirection direction;
    bool virtual_endpoint;
    char name[80];
    char device[80];
} listed_endpoint;

static void copy_text(char *out, size_t size, const char *text) {
    strncpy(out, text ? text : "", size - 1);
    out[size - 1] = 0;
}

static void midi_enumerate(void (*visit)(void *, const TKPMIDIEndpointInfo *), void *context) {
    if (!visit) return;
    listed_endpoint *entries = NULL;
    size_t count = 0, capacity = 0;
    pthread_mutex_lock(&lock);
    client_info client = NULL;
    port_info port = NULL;
    if (seq && alsa.client_info_malloc(&client) == 0) {
        if (alsa.port_info_malloc(&port) == 0) {
            alsa.client_info_set_client(client, -1);
            while (alsa.query_next_client(seq, client) >= 0) {
                int client_number = alsa.client_info_get_client(client);
                if (client_number == SYSTEM_CLIENT) continue;
                bool own = client_number == own_client;
                bool user_client = alsa.client_info_get_type(client) == CLIENT_TYPE_USER;
                alsa.port_info_set_client(port, client_number);
                alsa.port_info_set_port(port, -1);
                while (alsa.query_next_port(seq, port) >= 0) {
                    int port_number = alsa.port_info_get_port(port);
                    if (own && !find_virtual(port_number)) continue;
                    unsigned int caps = alsa.port_info_get_capability(port);
                    unsigned int type = alsa.port_info_get_type(port);
                    if (!(type & PORT_TYPE_MIDI_GENERIC)) continue;
                    bool readable = (caps & CAP_READ) && (caps & CAP_SUBS_READ);
                    bool writable = (caps & CAP_WRITE) && (caps & CAP_SUBS_WRITE);
                    for (int pass = 0; pass < 2; pass++) {
                        if (!(pass == 0 ? readable : writable)) continue;
                        if (count == capacity) {
                            size_t grown = capacity ? capacity * 2 : 16;
                            listed_endpoint *bigger = realloc(entries, grown * sizeof *entries);
                            if (!bigger) break;
                            entries = bigger;
                            capacity = grown;
                        }
                        listed_endpoint *e = &entries[count++];
                        e->direction = pass == 0 ? kTKPMIDISource : kTKPMIDIDestination;
                        e->id = pass == 0 ? source_id(client_number, port_number) : destination_id(client_number, port_number);
                        e->virtual_endpoint = user_client && !(type & PORT_TYPE_HARDWARE);
                        copy_text(e->name, sizeof e->name, alsa.port_info_get_name(port));
                        copy_text(e->device, sizeof e->device, alsa.client_info_get_name(client));
                    }
                }
            }
            alsa.port_info_free(port);
        }
        alsa.client_info_free(client);
    }
    pthread_mutex_unlock(&lock);

    for (size_t i = 0; i < count; i++) {
        TKPMIDIEndpointInfo info = {
            .size = sizeof info,
            .endpoint = entries[i].id,
            .direction = entries[i].direction,
            .name = entries[i].name,
            .device = entries[i].device[0] ? entries[i].device : NULL,
            .virtualEndpoint = entries[i].virtual_endpoint,
        };
        visit(context, &info);
    }
    free(entries);
}

/* ---- Receiving ---- */

/* A message ready to give to the handler. */
typedef struct message {
    int32_t endpoint;
    uint8_t small[16];
    uint8_t *bytes;     /* the message: `small` or an allocation */
    size_t length;
    bool allocated;
} message;

static partial_sysex *find_partial(int32_t source) {
    for (partial_sysex *p = partials; p; p = p->next) if (p->source == source) return p;
    return NULL;
}

static void drop_partial(partial_sysex *target) {
    for (partial_sysex **link = &partials; *link; link = &(*link)->next) {
        if (*link == target) { *link = target->next; free(target->bytes); free(target); return; }
    }
}

/* Adds a piece of system exclusive data; true when it completed a message, moved into `out`. */
static bool add_sysex_piece(int32_t source, const uint8_t *piece, size_t length, message *out) {
    partial_sysex *p = find_partial(source);
    if (length && piece[0] == 0xF0) {
        if (p) drop_partial(p);
        p = calloc(1, sizeof *p);
        if (!p) return false;
        p->source = source;
        p->next = partials;
        partials = p;
    }
    if (!p) return false;
    if (p->length + length > MAX_SYSEX_LENGTH) { drop_partial(p); return false; }
    if (p->length + length > p->capacity) {
        size_t wanted = p->capacity ? p->capacity : 256;
        while (wanted < p->length + length) wanted *= 2;
        uint8_t *bigger = realloc(p->bytes, wanted);
        if (!bigger) { drop_partial(p); return false; }
        p->bytes = bigger;
        p->capacity = wanted;
    }
    memcpy(p->bytes + p->length, piece, length);
    p->length += length;
    if (!length || piece[length - 1] != 0xF7) return false;
    out->bytes = p->bytes;
    out->length = p->length;
    out->allocated = true;
    p->bytes = NULL;
    drop_partial(p);
    return true;
}

typedef enum { kReadNone, kReadSkip, kReadMessage, kReadChanged } read_result;

/* Takes one event from the sequencer and turns it into a message, if it carries one. */
static read_result read_event(message *out) {
    seq_event *ev = NULL;
    int result = alsa.event_input(seq, &ev);
    if (result == -EAGAIN || (result < 0 && result != -ENOSPC) || !ev) return kReadNone;
    if (result == -ENOSPC) return kReadSkip;
    if (ev->source_client == SYSTEM_CLIENT) {
        return ev->type >= EVENT_CLIENT_START && ev->type <= EVENT_PORT_CHANGE ? kReadChanged : kReadSkip;
    }
    int32_t source = source_id(ev->source_client, ev->source_port);
    /* Data at the internal port is from a connected source; at a virtual port, it is for that port. */
    out->endpoint = ev->dest_port == own_port ? source : destination_id(own_client, ev->dest_port);
    out->bytes = out->small;
    out->allocated = false;
    if (ev->type == EVENT_SYSEX) {
        uint32_t length;
        const uint8_t *data;
        memcpy(&length, ev->data, sizeof length);
        memcpy(&data, ev->data + 4, sizeof data);
        if ((ev->flags & FLAG_LENGTH_MASK) != FLAG_LENGTH_VARIABLE || !data) return kReadSkip;
        /* Pieces of one message are kept apart by where they are going as well as where from. */
        int32_t key = out->endpoint == source ? source : out->endpoint * 65536 + source;
        return add_sysex_piece(key, data, length, out) ? kReadMessage : kReadSkip;
    }
    long length = alsa.codec_decode(decoder, out->small, sizeof out->small, ev);
    if (length <= 0) return kReadSkip;
    out->length = (size_t)length;
    return kReadMessage;
}

/* The sequencer's descriptor is readable: hand everything that arrived to the handler. */
static void on_ready(void *context, int descriptor, TKPWatchEvents events) {
    (void)context; (void)descriptor; (void)events;
    for (;;) {
        message out = { 0 };
        pthread_mutex_lock(&lock);
        read_result result = seq ? read_event(&out) : kReadNone;
        TKPMIDIHandler current = handler;
        bool active = has_handler;
        pthread_mutex_unlock(&lock);
        if (result == kReadNone) return;
        if (!active) { if (out.allocated) free(out.bytes); continue; }
        if (result == kReadChanged) {
            if (current.endpointsChanged) current.endpointsChanged(current.context);
        } else if (result == kReadMessage) {
            if (current.received) current.received(current.context, out.endpoint, platform->monotonicTime(), out.bytes, out.length);
            if (out.allocated) free(out.bytes);
        }
    }
}

static void midi_set_handler(const TKPMIDIHandler *new_handler) {
    pthread_mutex_lock(&lock);
    for (int i = 0; i < watched; i++) platform->unwatchDescriptor(watches[i]);
    watched = 0;
    if (new_handler && seq) {
        handler = *new_handler;
        has_handler = true;
        struct pollfd fds[MAX_WATCHED];
        int count = alsa.poll_descriptors_count(seq, POLLIN);
        if (count > MAX_WATCHED) count = MAX_WATCHED;
        if (count > 0) count = alsa.poll_descriptors(seq, fds, (unsigned int)count, POLLIN);
        for (int i = 0; i < count; i++) {
            if (platform->watchDescriptor(fds[i].fd, kTKPWatchReadable, on_ready, NULL, &watches[watched]) == kTKPStatusSuccess) watched++;
        }
    } else {
        has_handler = false;
        memset(&handler, 0, sizeof handler);
    }
    pthread_mutex_unlock(&lock);
}

/* ---- Connections ---- */

static TKPStatus status_for(int error) {
    return error == -ENOMEM ? kTKPStatusNoMemory : kTKPStatusUnavailable;
}

static TKPStatus midi_connect(int32_t source) {
    int client, port;
    if (!decode_id(source, false, &client, &port)) return kTKPStatusInvalid;
    pthread_mutex_lock(&lock);
    TKPStatus status = kTKPStatusUnavailable;
    if (seq && (client != own_client || find_virtual(port))) {
        int result = alsa.connect_from(seq, own_port, client, port);
        status = result >= 0 || result == -EBUSY ? kTKPStatusSuccess : status_for(result);
    }
    pthread_mutex_unlock(&lock);
    return status;
}

static void midi_disconnect(int32_t source) {
    int client, port;
    if (!decode_id(source, false, &client, &port)) return;
    pthread_mutex_lock(&lock);
    if (seq) alsa.disconnect_from(seq, own_port, client, port);
    pthread_mutex_unlock(&lock);
}

/* ---- Sending ---- */

/* Makes sure the real-time queue exists and runs; the lock is held. */
static bool ensure_queue(void) {
    if (queue >= 0) return true;
    int id = alsa.alloc_queue(seq);
    if (id < 0) return false;
    queue_base = platform->monotonicTime();
    if (alsa.control_queue(seq, id, EVENT_START_QUEUE, 0, NULL) < 0 || alsa.drain_output(seq) < 0) return false;
    queue = id;
    return true;
}

/*
 * Delivers one event now, or at `timestamp` through a queue running on the
 * real-time clock. A time that has already passed is delivered at once.
 */
static int deliver(seq_event *ev, double timestamp) {
    double ahead = timestamp > 0 ? timestamp - platform->monotonicTime() : 0;
    if (ahead > 0 && ensure_queue()) {
        double at = timestamp - queue_base;
        ev->queue = (unsigned char)queue;
        ev->flags |= FLAG_TIME_REAL;
        ev->time[0] = (uint32_t)at;
        ev->time[1] = (uint32_t)((at - (double)(uint32_t)at) * 1e9);
        int result = alsa.event_output(seq, ev);
        return result < 0 ? result : alsa.drain_output(seq);
    }
    ev->queue = QUEUE_DIRECT;
    return alsa.event_output_direct(seq, ev);
}

/*
 * Splits a byte stream into messages and delivers each. Source and
 * destination addresses are filled in by the caller through `template`.
 */
static TKPStatus send_stream(const seq_event *template, double timestamp, const uint8_t *data, size_t length) {
    if (!data || !length) return kTKPStatusInvalid;
    alsa.codec_reset_encode(encoder);
    size_t offset = 0;
    while (offset < length) {
        seq_event ev = *template;
        ev.type = EVENT_NONE;
        if (data[offset] == 0xF0) {
            size_t end = offset;
            while (end < length && data[end] != 0xF7) end++;
            if (end == length) return kTKPStatusInvalid;
            end++;
            uint32_t count = (uint32_t)(end - offset);
            const uint8_t *start = data + offset;
            ev.type = EVENT_SYSEX;
            ev.flags = (unsigned char)((ev.flags & ~FLAG_LENGTH_MASK) | FLAG_LENGTH_VARIABLE);
            memcpy(ev.data, &count, sizeof count);
            memcpy(ev.data + 4, &start, sizeof start);
            int result = deliver(&ev, timestamp);
            if (result < 0) return status_for(result);
            offset = end;
            continue;
        }
        /* Take bytes until the codec reports a whole message. */
        while (offset < length && ev.type == EVENT_NONE && data[offset] != 0xF0) {
            long used = alsa.codec_encode(encoder, data + offset, 1, &ev);
            if (used <= 0) return kTKPStatusInvalid;
            offset += (size_t)used;
        }
        if (ev.type == EVENT_NONE) return kTKPStatusInvalid;
        int result = deliver(&ev, timestamp);
        if (result < 0) return status_for(result);
    }
    return kTKPStatusSuccess;
}

static seq_event base_event(void) {
    seq_event ev;
    memset(&ev, 0, sizeof ev);
    ev.source_client = (unsigned char)own_client;
    ev.source_port = (unsigned char)own_port;
    return ev;
}

static TKPStatus midi_send(int32_t destination, double timestamp, const uint8_t *data, size_t length) {
    int client, port;
    if (!decode_id(destination, true, &client, &port)) return kTKPStatusInvalid;
    pthread_mutex_lock(&lock);
    TKPStatus status = kTKPStatusUnavailable;
    if (seq) {
        seq_event ev = base_event();
        ev.dest_client = (unsigned char)client;
        ev.dest_port = (unsigned char)port;
        status = send_stream(&ev, timestamp, data, length);
    }
    pthread_mutex_unlock(&lock);
    return status;
}

/* ---- Virtual endpoints ---- */

static TKPStatus midi_virtual_create(const char *name, TKPMIDIDirection direction, int32_t *endpoint) {
    if (!name || !endpoint || (direction != kTKPMIDISource && direction != kTKPMIDIDestination)) return kTKPStatusInvalid;
    pthread_mutex_lock(&lock);
    TKPStatus status = kTKPStatusUnavailable;
    if (seq) {
        unsigned int caps = direction == kTKPMIDISource ? (CAP_READ | CAP_SUBS_READ) : (CAP_WRITE | CAP_SUBS_WRITE);
        virtual_port *record = calloc(1, sizeof *record);
        if (!record) {
            status = kTKPStatusNoMemory;
        } else {
            int port = alsa.create_simple_port(seq, name, caps, PORT_TYPE_MIDI_GENERIC | PORT_TYPE_APPLICATION);
            if (port < 0) {
                free(record);
                status = status_for(port);
            } else {
                record->port = port;
                record->direction = direction;
                record->next = virtuals;
                virtuals = record;
                *endpoint = direction == kTKPMIDISource ? source_id(own_client, port) : destination_id(own_client, port);
                status = kTKPStatusSuccess;
            }
        }
    }
    pthread_mutex_unlock(&lock);
    return status;
}

static void midi_virtual_destroy(int32_t endpoint) {
    int client, port;
    if (!decode_id(endpoint, endpoint < 0, &client, &port)) return;
    pthread_mutex_lock(&lock);
    if (seq && client == own_client) {
        for (virtual_port **link = &virtuals; *link; link = &(*link)->next) {
            virtual_port *v = *link;
            if (v->port != port || (v->direction == kTKPMIDIDestination) != (endpoint < 0)) continue;
            *link = v->next;
            alsa.delete_simple_port(seq, port);
            free(v);
            break;
        }
    }
    pthread_mutex_unlock(&lock);
}

static TKPStatus midi_emit(int32_t source, double timestamp, const uint8_t *data, size_t length) {
    int client, port;
    if (!decode_id(source, false, &client, &port)) return kTKPStatusInvalid;
    pthread_mutex_lock(&lock);
    TKPStatus status = kTKPStatusInvalid;
    virtual_port *v = seq && client == own_client ? find_virtual(port) : NULL;
    if (v && v->direction == kTKPMIDISource) {
        seq_event ev = base_event();
        ev.source_port = (unsigned char)port;
        ev.dest_client = ADDRESS_SUBSCRIBERS;
        status = send_stream(&ev, timestamp, data, length);
    }
    pthread_mutex_unlock(&lock);
    return status;
}

static const TKPMIDIInterface midi_interface = {
    .size = sizeof(TKPMIDIInterface),
    .version = kTKPMIDIVersion,
    .setHandler = midi_set_handler,
    .enumerate = midi_enumerate,
    .connect = midi_connect,
    .disconnect = midi_disconnect,
    .send = midi_send,
    .virtualCreate = midi_virtual_create,
    .virtualDestroy = midi_virtual_destroy,
    .emit = midi_emit,
};

/** The MIDI table, or null when ALSA's library or sequencer is not there. */
const TKPMIDIInterface *tkp_posix_midi(const TKPInterface *host_platform) {
    pthread_mutex_lock(&lock);
    platform = host_platform;
    bool available = open_sequencer();
    pthread_mutex_unlock(&lock);
    return available ? &midi_interface : NULL;
}
