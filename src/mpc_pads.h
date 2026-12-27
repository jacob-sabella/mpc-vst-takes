/* mpc_pads.h: the MPC Pads addin's in-process API (ABI 1).
 *
 * The addin (mpc_pads_addin.so) is preloaded into the MPC process. It watches the control surface's MIDI, turns pad
 * hits, releases and pressure into events, and lets a client (a VST plugin MPC has loaded, or another addin) take
 * over the colour of chosen pads. Pads nobody claims keep MPC's own colours, and a released pad gets MPC's latest
 * colour back.
 *
 * Finding it (copy this header into your project; it has no other dependency):
 *
 *     const struct mpc_pads_api *pads = mpc_pads_find();     // NULL when the addin isn't installed or too old
 *     mpc_pads_client *c = pads ? pads->open("My Plugin") : NULL;
 *
 * Everything must keep working when mpc_pads_find() returns NULL: the addin is optional.
 *
 * Pads are numbered 0..15 as MPC numbers them on screen, pad 1 = index 0 = bottom left, row by row upwards.
 * Colours are 0xRRGGBB (8 bits a channel; the surface may have fewer levels). MPC_PADS_MPC_COLOUR means "show what
 * MPC wants on this pad" while still holding it (useful as a base colour under flash()).
 *
 * Threads and real-time rules:
 *  - claim, release, set_colour, set_colours, set_all, flash and poll are wait-free: no locks, no allocation, no
 *    system calls. They may be called from an audio thread (processReplacing) or any other thread.
 *  - open, close, subscribe and status may lock and allocate; call them from a non-real-time thread
 *    (effOpen/effClose, the constructor of an addin).
 *  - A subscribe() callback runs on the addin's own worker thread (normal scheduling, nice'd, all signals blocked),
 *    never on MPC's MIDI or audio threads. Keep it short: it delays every other client's events and the LED updates.
 *    It may call set_colour/flash/claim/release; it must not call close on its own client.
 *  - close() waits for a callback in progress on that client to return, so after close() the callback and user
 *    pointer are no longer used. A plugin must call close() before its .so can be unloaded (effClose).
 *  - poll() is single-consumer: one thread per client drains it.
 */
#ifndef MPC_PADS_H
#define MPC_PADS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MPC_PADS_ABI_MAJOR 1      /* a struct or semantics change that breaks callers bumps this */
#define MPC_PADS_ABI_MINOR 1      /* new functions appended at the end of the struct bump this */
#define MPC_PADS_SYMBOL "mpc_pads_api"

#define MPC_PADS_COUNT 16
#define MPC_PADS_ALL 0xFFFFu
#define MPC_PADS_MPC_COLOUR 0xFF000000u

/* Error codes (negative); 0 is success. */
enum {
    MPC_PADS_OK = 0,
    MPC_PADS_E_ARG = -1,        /* bad pad index, NULL client, ... */
    MPC_PADS_E_NOT_OWNER = -2,  /* the client doesn't hold that pad */
    MPC_PADS_E_DISABLED = -3,   /* the addin is loaded but off (enabled=0, or not inside MPC) */
    MPC_PADS_E_FULL = -4,       /* no free client slot */
};

enum mpc_pads_event_type {
    MPC_PADS_HIT = 1,           /* value = velocity 1..127 */
    MPC_PADS_RELEASE = 2,       /* value = 0 */
    MPC_PADS_PRESSURE = 3,      /* value = pressure 0..127 (polyphonic aftertouch) */
};

struct mpc_pads_event {
    uint8_t type;               /* enum mpc_pads_event_type */
    uint8_t pad;                /* 0..15, or 0xFF when the note isn't in the pad map */
    uint8_t note;               /* the raw note the surface sent */
    uint8_t value;
    uint32_t seq;               /* counts every event the addin decoded; a gap means events were dropped */
    uint64_t time_us;           /* CLOCK_MONOTONIC, microseconds, when the addin read it from the surface */
};

/* Status flags */
#define MPC_PADS_ST_RUNNING      0x01u   /* inside MPC and enabled */
#define MPC_PADS_ST_LED_PORT     0x02u   /* the pad-light port has been found (MPC wrote a pad colour on it) */
#define MPC_PADS_ST_INPUT_PORT   0x04u   /* a pad event has come from the surface's input */
#define MPC_PADS_ST_MAP_UNVERIFIED 0x08u /* pad numbering or colour scale still the built-in placeholder */
#define MPC_PADS_ST_CAPTURE      0x10u   /* capture mode is on */

struct mpc_pads_status {
    uint32_t flags;
    uint32_t owned;             /* pads some client holds (bit n = pad n) */
    uint32_t clients;
    uint32_t dropped;           /* events lost because a queue was full */
    uint32_t led_colour[MPC_PADS_COUNT];   /* what the addin last saw or sent for each pad's light, 0xRRGGBB */
};

typedef struct mpc_pads_client mpc_pads_client;
typedef void (*mpc_pads_event_fn)(void *user, const struct mpc_pads_event *ev);

struct mpc_pads_api {
    uint32_t abi_major;         /* MPC_PADS_ABI_MAJOR of the addin */
    uint32_t abi_minor;
    uint32_t size;              /* sizeof(struct mpc_pads_api) in the addin: check before using a newer field */
    const char *version;        /* the addin's release, e.g. "0.1.0" */

    int (*status)(struct mpc_pads_status *out);

    /* A client: a name for logs and status (copied), up to 16 at once. NULL when full or disabled. */
    mpc_pads_client *(*open)(const char *name);
    /* Releases every pad, ends the subscription, waits for a running callback, frees the slot. */
    void (*close)(mpc_pads_client *c);

    /* Claim pads (bit n = pad n). Returns the pads the client holds afterwards; pads another client holds are not
     * taken. A newly claimed pad shows MPC_PADS_MPC_COLOUR until set_colour. */
    uint32_t (*claim)(mpc_pads_client *c, uint32_t mask);
    /* Give pads back: MPC's latest colour for each is put back on its light. */
    void (*release)(mpc_pads_client *c, uint32_t mask);

    int (*set_colour)(mpc_pads_client *c, int pad, uint32_t rgb);
    int (*set_colours)(mpc_pads_client *c, uint32_t mask, uint32_t rgb);            /* the same colour on many */
    int (*set_all)(mpc_pads_client *c, const uint32_t rgb[MPC_PADS_COUNT]);         /* only the pads it holds */
    /* Show rgb for ms milliseconds, then the pad's colour again (a new flash replaces a running one). */
    int (*flash)(mpc_pads_client *c, int pad, uint32_t rgb, uint32_t ms);

    /* Events by callback, on the addin's worker thread (fn NULL ends it). One callback per client. */
    int (*subscribe)(mpc_pads_client *c, mpc_pads_event_fn fn, void *user);
    /* Events by polling: copies up to max queued events (256 kept per client) and returns the count. Every client
     * gets every event both ways; while a client's queue is full its new events are dropped (status.dropped counts
     * them, and the seq gap shows where). */
    int (*poll)(mpc_pads_client *c, struct mpc_pads_event *out, int max);

    /* ABI 1.1 (check with mpc_pads_has_mute). Mute held pads for MPC (on = 1): clients still get their events, but
     * MPC sees no hit and no pressure, so the pads play nothing. Releases still reach MPC, so a pad held down when it
     * is muted doesn't hang. Wait-free. Ends with on = 0, release or close. MPC_PADS_E_NOT_OWNER if the client doesn't
     * hold every pad in mask (the ones it holds are still set). */
    int (*mute)(mpc_pads_client *c, uint32_t mask, int on);
};

static inline int mpc_pads_has_mute(const struct mpc_pads_api *a)
{
    return a && a->size >= offsetof(struct mpc_pads_api, mute) + sizeof a->mute;
}

/* The lookup, with the version checks. Needs dlsym (glibc older than 2.34: link with -ldl). */
#ifndef MPC_PADS_NO_FIND
#ifndef _GNU_SOURCE
#error "define _GNU_SOURCE before the first #include to use mpc_pads_find() (it needs RTLD_DEFAULT)"
#endif
#include <dlfcn.h>
static inline const struct mpc_pads_api *mpc_pads_find(void)
{
    const struct mpc_pads_api *a = (const struct mpc_pads_api *)dlsym(RTLD_DEFAULT, MPC_PADS_SYMBOL);
    if (!a || a->abi_major != MPC_PADS_ABI_MAJOR || a->size < offsetof(struct mpc_pads_api, poll) + sizeof a->poll)
        return NULL;
    return a;
}
#endif

#ifdef __cplusplus
}
#endif
#endif
