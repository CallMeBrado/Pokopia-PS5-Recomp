/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "movie_adapter.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <vpx/vp8dx.h>
#include <vpx/vpx_decoder.h>

/* Export offsets in the SDK, which is the same file in game 2.0.1 and 3.0.0. */
enum {
    VIDEO_INITIALIZE = 0x2de970,
    VIDEO_FINALIZE = 0x2dea00,
    VIDEO_UNLIMITED_RESOLUTION = 0x2dea90,
    MAKE_PREFERENCE = 0x2daa50,
    POOL_SIZE = 0x2daad0,
    POOL_INITIALIZE = 0x2dac20,
    POOL_FINALIZE = 0x2daf60,
    POOL_NATIVE_IMAGE = 0x2daf70,
    POOL_READ_NV12 = 0x2daf80,
    VP9_WORK_SIZE = 0x2dfb50,
    VP9_INITIALIZE = 0x2dfb70,
    VP9_INITIALIZE_REMOTE = 0x2dfc10,
    VP9_FINALIZE = 0x2dfc90,
    VP9_REGISTER = 0x2dfca0,
    VP9_UNREGISTER = 0x2dfda0,
    VP9_START = 0x2dfe30,
    VP9_STOP = 0x2dfe80,
    VP9_FLUSH = 0x2dfee0,
    VP9_READY_EVENT = 0x2dff30,
    VP9_SUBMIT = 0x2dff40,
    VP9_ACQUIRE = 0x2e00e0,
    VP9_RELEASE = 0x2e0130,
    VP9_PROPERTIES = 0x2e0210,
    TRY_WAIT_SYNC = 0x3f85a0,
    SYNC_EVENT_CREATE = 0x553120,
    SYNC_EVENT_DESTROY = 0x553160,
    SYNC_EVENT_TRY_WAIT = 0x5531a0,
    SYNC_EVENT_REQUEST = 0x5531e0,
    SYNC_EVENT_CANCEL = 0x553240,
    SYNC_EVENT_HOLDER = 0x553280,
    NV_INIT_CHECK = 0x575fb0,

    /* nn::os, run as guest code */
    OS_ATTACH_READABLE = 0x144e00,
    OS_DESTROY_SYSTEM_EVENT = 0x144ea0,
    OS_INITIALIZE_HOLDER = 0x144fe0,

    RESULT_TRY_LATER = 0x1c266f, /* the library passes this on, and the packet is lost */
    RESULT_NO_BUFFER = 0x1c286f,

    DECODERS = 4,
    SLOTS = 16,
    PACKETS_READY = 8, /* room is announced below this */
    PACKETS = 32,      /* the library can submit once more after that, and drops a packet that is refused */
    SYNC_EVENTS = 16,
    DECODE_THREADS = 4,
    READY_EVENT_AT = 8, /* in the guest's decoder object, as in the SDK */
};

#define MOVIE_MAGIC UINT32_C(0x4d4f5649) /* "MOVI" */
#define READY_KEY UINT64_C(0x4d4f564900) /* + decoder */
#define SYNC_KEY UINT64_C(0x4d4f564980) /* + entry */

typedef struct {
    uint32_t magic, width, height, format;
} Preference;

/* At the start of the guest's image pool object; the movie library keeps its own fields from +0x20. */
typedef struct {
    uint32_t magic, width, height, unused;
    uint64_t buffer;
} Pool;

/* What the library passes around as a 16-byte native sync handle. */
typedef struct {
    uint32_t magic, where; /* decoder << 8 | slot */
    uint64_t sequence;
} Ticket;

typedef struct {
    bool registered, done;
    uint8_t *pixels;
    uint32_t width, height;
    uint64_t sequence; /* of the ticket the last acquire handed out */
    uint16_t shown_width, shown_height;
    int64_t time;
    bool end;
} Slot;

typedef struct {
    uint8_t *data;
    size_t size;
    int64_t time;
    bool end;
} Packet;

typedef struct {
    uint8_t items[SLOTS];
    unsigned first, count;
} SlotQueue;

typedef struct {
    bool used, quit;
    uint64_t guest;
    Slot slots[SLOTS];
    SlotQueue free;    /* registered or released, not yet acquired */
    SlotQueue pending; /* acquired: filled in this order */
    Packet packets[PACKETS];
    unsigned first_packet, packet_count;
    uint64_t flushes;
    pthread_t thread;
    pthread_cond_t wake;
    uint64_t frames, errors, decode_ns, worst_ns;
} Decoder;

typedef struct {
    bool used, armed;
    uint64_t guest;
    Ticket ticket;
} SyncEvent;

static MovieAdapterConfig config;
static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
static Decoder decoders[DECODERS];
static SyncEvent sync_events[SYNC_EVENTS];
static uint64_t next_sequence;

bool movie_adapter_init(const MovieAdapterConfig *c)
{
    if (!c || !c->sdk_base || !c->log || !c->guest || !c->call || !c->event_handle || !c->event_set)
        return false;
    config = *c;
    for (unsigned i = 0; i < DECODERS; ++i)
        pthread_cond_init(&decoders[i].wake, NULL);
    return true;
}

static uint64_t now_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * UINT64_C(1000000000) + (uint64_t)t.tv_nsec;
}

static void push(SlotQueue *q, unsigned slot)
{
    if (q->count < SLOTS)
        q->items[(q->first + q->count++) % SLOTS] = (uint8_t)slot;
}

static unsigned pop(SlotQueue *q)
{
    const unsigned slot = q->items[q->first];
    q->first = (q->first + 1) % SLOTS;
    --q->count;
    return slot;
}

static void drop(SlotQueue *q, unsigned slot)
{
    for (unsigned n = q->count; n; --n) {
        const unsigned item = pop(q);
        if (item != slot)
            push(q, item);
    }
}

/* A ticket of a decoder or buffer that is gone counts as finished: nothing will ever fill it. */
static bool ticket_done(const Ticket *t)
{
    const unsigned d = t->where >> 8, s = t->where & 0xff;
    if (d >= DECODERS || s >= SLOTS)
        return true;
    const Slot *slot = &decoders[d].slots[s];
    return !decoders[d].used || !slot->registered || slot->sequence != t->sequence || slot->done;
}

static void signal_finished(void)
{
    for (unsigned i = 0; i < SYNC_EVENTS; ++i)
        if (sync_events[i].used && sync_events[i].armed && ticket_done(&sync_events[i].ticket)) {
            sync_events[i].armed = false;
            config.event_set(SYNC_KEY + i, true);
        }
}

/* --- the decoding thread --------------------------------------------------------------------- */

static void copy_picture(Slot *slot, const vpx_image_t *image)
{
    const uint32_t w = image->d_w < slot->width ? image->d_w : slot->width;
    const uint32_t h = image->d_h < slot->height ? image->d_h : slot->height;
    for (uint32_t y = 0; y < h; ++y)
        memcpy(slot->pixels + (size_t)y * slot->width, image->planes[VPX_PLANE_Y] + (ptrdiff_t)y * image->stride[VPX_PLANE_Y], w);
    uint8_t *const chroma = slot->pixels + (size_t)slot->width * slot->height;
    for (uint32_t y = 0; y < h / 2; ++y) {
        uint8_t *restrict to = chroma + (size_t)y * slot->width;
        const uint8_t *restrict u = image->planes[VPX_PLANE_U] + (ptrdiff_t)y * image->stride[VPX_PLANE_U];
        const uint8_t *restrict v = image->planes[VPX_PLANE_V] + (ptrdiff_t)y * image->stride[VPX_PLANE_V];
        for (uint32_t x = 0; x < w / 2; ++x) {
            to[2 * x] = u[x];
            to[2 * x + 1] = v[x];
        }
    }
    slot->shown_width = (uint16_t)w;
    slot->shown_height = (uint16_t)h;
}

static void black_picture(Slot *slot)
{
    const size_t luma = (size_t)slot->width * slot->height;
    memset(slot->pixels, 16, luma);
    memset(slot->pixels + luma, 128, luma / 2);
    slot->shown_width = (uint16_t)slot->width;
    slot->shown_height = (uint16_t)slot->height;
}

/* Hands the picture to the game in its next free buffer. image may be NULL (nothing decoded yet). The mutex is
 * held, also during the copy, so that the buffer cannot be unregistered meanwhile. */
static void deliver(Decoder *d, const vpx_image_t *image, const Packet *packet, uint64_t flushes)
{
    while (!d->quit && d->flushes == flushes && !d->pending.count)
        pthread_cond_wait(&d->wake, &mutex);
    if (d->quit || d->flushes != flushes)
        return;
    Slot *slot = &d->slots[pop(&d->pending)];
    if (image)
        copy_picture(slot, image);
    else if (!slot->shown_width) /* otherwise the buffer's earlier picture stays */
        black_picture(slot);
    slot->time = packet->time;
    slot->end = packet->end;
    slot->done = true;
    if (packet->size && !d->frames++) /* the library goes on sending empty packets after the end */
        fprintf(config.log, "Movie: first picture %ux%u\n", slot->shown_width, slot->shown_height), fflush(config.log);
    signal_finished();
}

static void *decode_main(void *opaque)
{
    Decoder *const d = opaque;
    vpx_codec_ctx_t codec;
    const vpx_codec_dec_cfg_t setup = {.threads = DECODE_THREADS};
    const bool ready = vpx_codec_dec_init(&codec, vpx_codec_vp9_dx(), &setup, 0) == VPX_CODEC_OK;
    if (!ready)
        fprintf(config.log, "Movie: the VP9 decoder did not start; the video stays black\n"), fflush(config.log);
    const vpx_image_t *last = NULL; /* stays valid until the next decode */
    pthread_mutex_lock(&mutex);
    for (;;) {
        while (!d->quit && !d->packet_count)
            pthread_cond_wait(&d->wake, &mutex);
        if (d->quit)
            break;
        const Packet packet = d->packets[d->first_packet];
        d->first_packet = (d->first_packet + 1) % PACKETS;
        --d->packet_count;
        const uint64_t flushes = d->flushes;
        if (d->packet_count < PACKETS_READY)
            config.event_set(READY_KEY + (uint64_t)(d - decoders), true); /* room for one more */
        pthread_mutex_unlock(&mutex);

        bool failed = false;
        const vpx_image_t *image = NULL;
        const uint64_t start = now_ns();
        if (ready && packet.size) {
            last = NULL;
            failed = vpx_codec_decode(&codec, packet.data, (unsigned)packet.size, NULL, 0) != VPX_CODEC_OK;
            vpx_codec_iter_t at = NULL;
            for (const vpx_image_t *next; (next = vpx_codec_get_frame(&codec, &at));)
                image = next;
            if (image && image->fmt != VPX_IMG_FMT_I420) /* the game's videos are all 4:2:0, 8 bits */
                image = NULL, failed = true;
            last = image;
        }
        const uint64_t took = now_ns() - start;
        free(packet.data);

        pthread_mutex_lock(&mutex);
        if (packet.size) {
            d->decode_ns += took;
            if (took > d->worst_ns)
                d->worst_ns = took;
        }
        if (failed && !d->errors++)
            fprintf(config.log, "Movie: a picture could not be decoded: %s\n",
                    vpx_codec_error_detail(&codec) ? vpx_codec_error_detail(&codec) : vpx_codec_error(&codec)),
                fflush(config.log);
        /* A packet without a picture of its own shows nothing (VP9 reference frames); the end of the video always
         * answers with one buffer, which is how the library learns of it. */
        if (image || packet.end || failed || !ready)
            deliver(d, last, &packet, flushes);
    }
    pthread_mutex_unlock(&mutex);
    if (ready)
        vpx_codec_destroy(&codec);
    return NULL;
}

/* --- calls ------------------------------------------------------------------------------------ */

static bool put(uint64_t address, const void *value, size_t size)
{
    void *to = address ? config.guest(address, size, true) : NULL;
    if (to)
        memcpy(to, value, size);
    return to != NULL;
}

static bool get(uint64_t address, void *value, size_t size)
{
    const void *from = address ? config.guest(address, size, false) : NULL;
    if (from)
        memcpy(value, from, size);
    return from != NULL;
}

static Decoder *decoder_at(uint64_t guest)
{
    for (unsigned i = 0; i < DECODERS; ++i)
        if (decoders[i].used && decoders[i].guest == guest)
            return &decoders[i];
    return NULL;
}

static SyncEvent *sync_event_at(uint64_t guest)
{
    for (unsigned i = 0; i < SYNC_EVENTS; ++i)
        if (sync_events[i].used && sync_events[i].guest == guest)
            return &sync_events[i];
    return NULL;
}

/* Makes the guest's SystemEventType at `event` stand for our host event. */
static bool attach_event(void *thread, uint64_t event, uint64_t key)
{
    const uint32_t handle = config.event_handle(key);
    if (!handle)
        return false;
    const uint64_t args[] = {event, handle, 1 /* closes it */, 0 /* stays signaled until cleared */};
    config.call(thread, config.sdk_base + OS_ATTACH_READABLE, args, 4);
    return true;
}

static void clear_packets(Decoder *d)
{
    while (d->packet_count) {
        free(d->packets[d->first_packet].data);
        d->first_packet = (d->first_packet + 1) % PACKETS;
        --d->packet_count;
    }
}

static uint64_t decoder_open(void *thread, uint64_t guest)
{
    pthread_mutex_lock(&mutex);
    Decoder *d = NULL;
    for (unsigned i = 0; i < DECODERS && !d; ++i)
        if (!decoders[i].used)
            d = &decoders[i];
    if (!d || decoder_at(guest)) {
        pthread_mutex_unlock(&mutex);
        return RESULT_NO_BUFFER;
    }
    memset(d->slots, 0, sizeof d->slots);
    d->free = d->pending = (SlotQueue){0};
    d->first_packet = d->packet_count = 0;
    d->frames = d->errors = d->decode_ns = d->worst_ns = 0;
    d->quit = false;
    d->guest = guest;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 1u << 20);
    d->used = pthread_create(&d->thread, &attr, decode_main, d) == 0;
    pthread_attr_destroy(&attr);
    const bool ok = d->used;
    pthread_mutex_unlock(&mutex);
    const uint64_t key = READY_KEY + (uint64_t)(d - decoders);
    if (ok) {
        config.event_set(key, false); /* until it is started: the library drops an earlier signal */
        attach_event(thread, guest + READY_EVENT_AT, key);
    }
    fprintf(config.log, "Movie: VP9 decoder %s\n", ok ? "opened" : "could not start its thread");
    fflush(config.log);
    return ok ? 0 : RESULT_NO_BUFFER;
}

static void decoder_close(void *thread, uint64_t guest)
{
    pthread_mutex_lock(&mutex);
    Decoder *const d = decoder_at(guest);
    if (!d || d->quit) {
        pthread_mutex_unlock(&mutex);
        return;
    }
    d->quit = true;
    pthread_cond_broadcast(&d->wake);
    pthread_mutex_unlock(&mutex);
    pthread_join(d->thread, NULL);
    const uint64_t event = guest + READY_EVENT_AT;
    config.call(thread, config.sdk_base + OS_DESTROY_SYSTEM_EVENT, &event, 1);
    pthread_mutex_lock(&mutex);
    clear_packets(d);
    d->used = false;
    signal_finished();
    fprintf(config.log, "Movie: decoder closed after %llu pictures, %.1f ms each (longest %.1f), %llu errors\n",
            (unsigned long long)d->frames, d->frames ? (double)d->decode_ns / (double)d->frames * 1e-6 : 0.0,
            (double)d->worst_ns * 1e-6, (unsigned long long)d->errors);
    fflush(config.log);
    pthread_mutex_unlock(&mutex);
}

static uint64_t submit(const uint64_t x[32])
{
    Packet packet = {.size = x[3], .time = (int64_t)x[4], .end = x[5] & 1};
    if (packet.size) {
        packet.data = malloc(packet.size);
        if (!packet.data || !get(x[2], packet.data, packet.size)) {
            free(packet.data);
            packet.data = NULL;
            packet.size = 0;
        }
    }
    pthread_mutex_lock(&mutex);
    Decoder *const d = decoder_at(x[1]);
    if (!d || d->packet_count == PACKETS) {
        /* The library cleared the ready event before this call; the thread sets it as it takes a packet. */
        pthread_mutex_unlock(&mutex);
        free(packet.data);
        return RESULT_TRY_LATER;
    }
    d->packets[(d->first_packet + d->packet_count++) % PACKETS] = packet;
    if (d->packet_count < PACKETS_READY)
        config.event_set(READY_KEY + (uint64_t)(d - decoders), true);
    pthread_cond_broadcast(&d->wake);
    pthread_mutex_unlock(&mutex);
    const uint64_t zero = 0;
    put(x[0], &zero, sizeof zero);
    return 0;
}

static uint64_t acquire(const uint64_t x[32])
{
    Ticket ticket = {.magic = MOVIE_MAGIC};
    uint32_t index = 0;
    pthread_mutex_lock(&mutex);
    Decoder *const d = decoder_at(x[2]);
    const bool ok = d && d->free.count;
    if (ok) {
        index = pop(&d->free);
        d->slots[index].done = false;
        d->slots[index].sequence = ticket.sequence = ++next_sequence;
        ticket.where = (uint32_t)(d - decoders) << 8 | index;
        push(&d->pending, index);
        pthread_cond_broadcast(&d->wake);
    }
    pthread_mutex_unlock(&mutex);
    if (!ok)
        return RESULT_NO_BUFFER;
    put(x[0], &index, sizeof index);
    put(x[1], &ticket, sizeof ticket);
    return 0;
}

static uint64_t register_buffer(const uint64_t x[32], bool on)
{
    const unsigned index = (uint32_t)x[1];
    Pool pool = {0};
    uint8_t *pixels = NULL;
    if (on && get(x[2], &pool, sizeof pool) && pool.magic == MOVIE_MAGIC)
        pixels = config.guest(pool.buffer, (size_t)pool.width * pool.height * 3 / 2, true);
    pthread_mutex_lock(&mutex);
    Decoder *const d = decoder_at(x[0]);
    const bool ok = d && index < SLOTS && (!on || pixels);
    if (ok) {
        drop(&d->free, index);
        drop(&d->pending, index);
        d->slots[index] = (Slot){.registered = on, .pixels = pixels, .width = pool.width, .height = pool.height};
        if (on)
            push(&d->free, index);
        else
            signal_finished();
    }
    pthread_mutex_unlock(&mutex);
    return ok ? 0 : RESULT_NO_BUFFER;
}

static void release_buffer(const uint64_t x[32])
{
    const unsigned index = (uint32_t)x[1];
    pthread_mutex_lock(&mutex);
    Decoder *const d = decoder_at(x[0]);
    if (d && index < SLOTS && d->slots[index].registered) {
        drop(&d->free, index);
        drop(&d->pending, index);
        push(&d->free, index);
    }
    pthread_mutex_unlock(&mutex);
}

static uint64_t properties(const uint64_t x[32])
{
    const unsigned index = (uint32_t)x[7];
    pthread_mutex_lock(&mutex);
    const Decoder *const d = decoder_at(x[6]);
    const Slot slot = d && index < SLOTS ? d->slots[index] : (Slot){0};
    pthread_mutex_unlock(&mutex);
    if (!slot.registered)
        return RESULT_NO_BUFFER;
    const uint16_t zero = 0;
    const uint8_t end = slot.end;
    put(x[0], &zero, 2);
    put(x[1], &zero, 2);
    put(x[2], &slot.shown_width, 2);
    put(x[3], &slot.shown_height, 2);
    put(x[4], &slot.time, 8);
    put(x[5], &end, 1);
    return 0;
}

static void start_decoder(uint64_t guest)
{
    pthread_mutex_lock(&mutex);
    const Decoder *const d = decoder_at(guest);
    if (d && d->packet_count < PACKETS_READY)
        config.event_set(READY_KEY + (uint64_t)(d - decoders), true);
    pthread_mutex_unlock(&mutex);
}

static void flush_decoder(uint64_t guest)
{
    pthread_mutex_lock(&mutex);
    Decoder *const d = decoder_at(guest);
    if (d) {
        clear_packets(d);
        ++d->flushes; /* the picture being decoded now is dropped too */
        config.event_set(READY_KEY + (uint64_t)(d - decoders), true);
        pthread_cond_broadcast(&d->wake);
    }
    pthread_mutex_unlock(&mutex);
}

/* ReadDecoderOutputImageNv12(pool, 0, x, y, width, height, luma, luma stride, luma size, chroma, chroma stride,
 * chroma size); the library reads the whole picture at (0, 0). */
static uint64_t read_nv12(const uint64_t x[32])
{
    Pool pool;
    uint64_t stack[4];
    if (!get(x[0], &pool, sizeof pool) || pool.magic != MOVIE_MAGIC || !get(x[31], stack, sizeof stack))
        return RESULT_NO_BUFFER;
    const uint32_t left = (uint16_t)x[2] & ~1u, top = (uint16_t)x[3] & ~1u, w = (uint16_t)x[4], h = (uint16_t)x[5];
    const uint64_t luma_stride = x[7], chroma_stride = stack[2];
    if (!w || !h || left + w > pool.width || top + h > pool.height || luma_stride < w || chroma_stride < w)
        return RESULT_NO_BUFFER;
    const uint8_t *from = config.guest(pool.buffer, (size_t)pool.width * pool.height * 3 / 2, false);
    uint8_t *luma = config.guest(x[6], luma_stride * h, true);
    uint8_t *chroma = config.guest(stack[1], chroma_stride * (h / 2), true);
    if (!from || !luma || !chroma)
        return RESULT_NO_BUFFER;
    for (uint32_t y = 0; y < h; ++y)
        memcpy(luma + y * luma_stride, from + (size_t)(top + y) * pool.width + left, w);
    from += (size_t)pool.width * pool.height;
    for (uint32_t y = 0; y < h / 2; ++y)
        memcpy(chroma + y * chroma_stride, from + (size_t)(top / 2 + y) * pool.width + left, w);
    return 0;
}

static uint64_t sync_event_create(void *thread, uint64_t guest)
{
    unsigned i = 0;
    pthread_mutex_lock(&mutex);
    while (i < SYNC_EVENTS && sync_events[i].used)
        ++i;
    if (i < SYNC_EVENTS)
        sync_events[i] = (SyncEvent){.used = true, .guest = guest};
    pthread_mutex_unlock(&mutex);
    if (i == SYNC_EVENTS)
        return RESULT_NO_BUFFER;
    config.event_set(SYNC_KEY + i, false);
    return attach_event(thread, guest, SYNC_KEY + i) ? 0 : RESULT_NO_BUFFER;
}

/* Request, cancel and try-wait. */
static bool sync_event_change(uint64_t guest, const Ticket *ticket)
{
    pthread_mutex_lock(&mutex);
    SyncEvent *const e = sync_event_at(guest);
    const bool was_done = e && ticket_done(&e->ticket);
    if (e) {
        const uint64_t key = SYNC_KEY + (uint64_t)(e - sync_events);
        config.event_set(key, false);
        e->armed = ticket != NULL;
        if (ticket) {
            e->ticket = *ticket;
            signal_finished();
        }
    }
    pthread_mutex_unlock(&mutex);
    return was_done;
}

bool movie_adapter_dispatch(void *thread, uint64_t pc, uint64_t x[32])
{
    if (!config.sdk_base || !movie_adapter_may_own(config.sdk_base, pc))
        return false;
    const uint32_t call = (uint32_t)(pc - config.sdk_base);
    Ticket ticket;
    switch (call) {
    case NV_INIT_CHECK:
    case VIDEO_INITIALIZE:
    case VIDEO_FINALIZE:
    case VIDEO_UNLIMITED_RESOLUTION:
    case VP9_STOP:
        x[0] = 0;
        return true;
    case MAKE_PREFERENCE: {
        const Preference p = {MOVIE_MAGIC, (uint16_t)x[0], (uint16_t)x[1], (uint32_t)x[2]};
        put(x[8], &p, sizeof p);
        return true;
    }
    case POOL_SIZE: {
        Preference p = {0};
        const uint64_t align = 0x1000;
        get(x[2], &p, sizeof p);
        const uint64_t size = ((uint64_t)p.width * p.height * 3 / 2 + align - 1) & ~(align - 1);
        put(x[0], &size, 8);
        put(x[1], &align, 8);
        x[0] = 0;
        return true;
    }
    case POOL_INITIALIZE: {
        Preference p = {0};
        get(x[3], &p, sizeof p);
        const Pool pool = {MOVIE_MAGIC, p.width, p.height, 0, x[1]};
        const bool ok = p.magic == MOVIE_MAGIC && x[2] >= (uint64_t)p.width * p.height * 3 / 2 &&
                        put(x[0], &pool, sizeof pool);
        x[0] = ok ? 0 : RESULT_NO_BUFFER;
        return true;
    }
    case POOL_FINALIZE: {
        const uint32_t none = 0;
        put(x[0], &none, sizeof none);
        x[0] = 0;
        return true;
    }
    case POOL_NATIVE_IMAGE:
        x[0] = 0; /* only used when the GPU reads decoder memory, which this game does not ask for */
        return true;
    case POOL_READ_NV12:
        x[0] = read_nv12(x);
        return true;
    case VP9_WORK_SIZE: {
        const uint64_t size = 0x1000; /* the decoder's memory is ours */
        put(x[0], &size, 8);
        put(x[1], &size, 8);
        x[0] = 0;
        return true;
    }
    case VP9_INITIALIZE:
    case VP9_INITIALIZE_REMOTE:
        x[0] = decoder_open(thread, x[0]);
        return true;
    case VP9_FINALIZE:
        decoder_close(thread, x[0]);
        x[0] = 0;
        return true;
    case VP9_REGISTER:
    case VP9_UNREGISTER:
        x[0] = register_buffer(x, call == VP9_REGISTER);
        return true;
    case VP9_START:
        start_decoder(x[0]);
        x[0] = 0;
        return true;
    case VP9_FLUSH:
        flush_decoder(x[0]);
        x[0] = 0;
        return true;
    case VP9_READY_EVENT: {
        const uint64_t event = x[1] + READY_EVENT_AT;
        put(x[0], &event, 8);
        x[0] = 0;
        return true;
    }
    case VP9_SUBMIT:
        x[0] = submit(x);
        return true;
    case VP9_ACQUIRE:
        x[0] = acquire(x);
        return true;
    case VP9_RELEASE:
        release_buffer(x);
        x[0] = 0;
        return true;
    case VP9_PROPERTIES:
        x[0] = properties(x);
        return true;
    case TRY_WAIT_SYNC:
        if (!get(x[0], &ticket, sizeof ticket) || ticket.magic != MOVIE_MAGIC)
            return false; /* a real one: the SDK's */
        pthread_mutex_lock(&mutex);
        x[0] = ticket_done(&ticket);
        pthread_mutex_unlock(&mutex);
        return true;
    case SYNC_EVENT_CREATE:
        x[0] = sync_event_create(thread, x[0]);
        return true;
    case SYNC_EVENT_DESTROY: {
        const uint64_t event = x[0];
        pthread_mutex_lock(&mutex);
        SyncEvent *const e = sync_event_at(event);
        if (e)
            e->used = false;
        pthread_mutex_unlock(&mutex);
        if (e)
            config.call(thread, config.sdk_base + OS_DESTROY_SYSTEM_EVENT, &event, 1);
        x[0] = 0;
        return true;
    }
    case SYNC_EVENT_TRY_WAIT:
        x[0] = sync_event_change(x[0], NULL);
        return true;
    case SYNC_EVENT_REQUEST:
        if (!get(x[1], &ticket, sizeof ticket) || ticket.magic != MOVIE_MAGIC)
            ticket = (Ticket){.where = UINT32_MAX}; /* not ours: counts as finished */
        sync_event_change(x[0], &ticket);
        x[0] = 0;
        return true;
    case SYNC_EVENT_CANCEL:
        sync_event_change(x[0], NULL);
        x[0] = 0;
        return true;
    case SYNC_EVENT_HOLDER: {
        const uint64_t args[] = {x[0], x[1]};
        config.call(thread, config.sdk_base + OS_INITIALIZE_HOLDER, args, 2);
        x[0] = 0;
        return true;
    }
    default:
        return false;
    }
}
