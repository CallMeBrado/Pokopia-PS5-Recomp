/* API 0.11: work handed to the game's thread, questions to the player, and what mods offer each other (SPEC section 25). A deferred call
   and a question's answer may come from any thread; both reach the mod at the start of a frame, on the game's thread, as the network's
   answers do. */
#include "mt_loader.h"

#include <stdlib.h>
#include <string.h>

#define DEFER_WAITING_MAX 256   /* deferred calls of one mod that wait at a time */
#define ASK_TEXT_MAX 1024       /* bytes of a text the player may be asked for */

typedef struct Later {
    struct Later *next;
    MtLoader *L;   /* NULL once its loader is gone: it is dropped */
    Mod *mod;
    void (*fn)(MtMod *mod, void *user);   /* a deferred call */
    MtAnswerFn answer;                    /* or a question's answer */
    void *user;
    int asked, done, ok;
    char *text;
} Later;

/* one list for every loader, in the order they came: an answer may come after its loader was freed */
static MtLock g_lock;
static int g_ready;
static Later *g_first, **g_tail = &g_first;

void mt_ask_init(void) {
    if (!g_ready) mt_lock_init(&g_lock), g_ready = 1;
}
static void unlink_later(Later *r) {
    for (Later **p = &g_first; *p; p = &(*p)->next)
        if (*p == r) { *p = r->next; break; }
    g_tail = &g_first;
    while (*g_tail) g_tail = &(*g_tail)->next;
}
static int waiting(MtLoader *L, Mod *m, int asked) {
    int n = 0;
    for (Later *q = g_first; q; q = q->next) n += q->L == L && q->mod == m && q->asked == asked;
    return n;
}

int mt_defer(MtMod *m, void (*fn)(MtMod *mod, void *user), void *user) {
    MtLoader *L = m->L;
    if (!fn) return MT_ERR;
    Later *r = calloc(1, sizeof *r);
    if (!r) return MT_ERR;
    r->L = L, r->mod = m, r->fn = fn, r->user = user, r->done = 1;
    mt_lock(&g_lock);
    int full = waiting(L, m, 0) >= DEFER_WAITING_MAX;
    if (!full) *g_tail = r, g_tail = &r->next;
    mt_unlock(&g_lock);
    if (full) free(r);
    return full ? MT_ERR_STATE : MT_OK;
}

/* the host's answer: from any thread, once */
static void ask_done(void *token, int ok, const char *text) {
    Later *r = token;
    char *copy = ok && text ? mt_strdup(text) : NULL;
    mt_lock(&g_lock);
    if (!r->L) {
        unlink_later(r);
        free(copy), free(r);
    } else r->ok = ok != 0, r->text = copy, r->done = 1;
    mt_unlock(&g_lock);
}
int mt_ask(MtMod *m, int kind, const char *title, const char *initial, int max_bytes, MtAnswerFn done, void *user) {
    MtLoader *L = m->L;
    if (!L->be.ask) return MT_ERR_VERSION;
    if (!title || !*title || !done) return MT_ERR;
    if (kind == MT_ASK_TEXT && (max_bytes < 1 || max_bytes > ASK_TEXT_MAX || (initial && (int)strlen(initial) > max_bytes))) return MT_ERR;
    Later *r = calloc(1, sizeof *r);
    if (!r) return MT_ERR;
    r->L = L, r->mod = m, r->answer = done, r->user = user, r->asked = 1;
    mt_lock(&g_lock);
    int busy = waiting(L, m, 1) > 0;   /* one question of a mod at a time */
    if (!busy) *g_tail = r, g_tail = &r->next;
    mt_unlock(&g_lock);
    if (busy) { free(r); return MT_ERR_STATE; }
    int rc = L->be.ask(L->be.user, m->m.id, kind, title, kind == MT_ASK_TEXT && initial ? initial : "", kind == MT_ASK_TEXT ? max_bytes : 0, ask_done, r);
    if (rc != MT_OK) {   /* not shown: the host does not answer it */
        mt_lock(&g_lock);
        unlink_later(r);
        mt_unlock(&g_lock);
        free(r);
    }
    return rc;
}

/* what is ready, to its mods in the order it came (the game's thread, before FrameStart) */
void mt_ask_frame(MtLoader *L) {
    if (!g_first) return;
    Later *ready = NULL, **tail = &ready;
    mt_lock(&g_lock);
    for (Later **p = &g_first; *p;) {
        Later *r = *p;
        if (r->L == L && r->done) *p = r->next, r->next = NULL, *tail = r, tail = &r->next;
        else p = &r->next;
    }
    g_tail = &g_first;
    while (*g_tail) g_tail = &(*g_tail)->next;
    mt_unlock(&g_lock);
    while (ready) {
        Later *r = ready;
        ready = r->next;
        if (r->mod->info.started) {
            if (r->fn) r->fn(r->mod, r->user);
            else r->answer(r->mod, r->ok, r->text ? r->text : "", r->user);
        }
        free(r->text), free(r);
    }
}

/* the loader is going: what waits for it is dropped, now or when its answer comes */
void mt_ask_forget(MtLoader *L) {
    if (!g_ready) return;
    mt_lock(&g_lock);
    for (Later **p = &g_first; *p;) {
        Later *r = *p;
        if (r->L != L) { p = &r->next; continue; }
        if (r->done) { *p = r->next; free(r->text), free(r); continue; }
        r->L = NULL, r->mod = NULL;
        p = &r->next;
    }
    g_tail = &g_first;
    while (*g_tail) g_tail = &(*g_tail)->next;
    mt_unlock(&g_lock);
}

/* ---------------------------------------------------------------- what mods offer each other: a pointer under "<mod id>:<name>" */
int mt_provide(MtMod *m, const char *name, const void *api) {
    MtLoader *L = m->L;
    if (!name || !*name || strchr(name, ':') || !api) return MT_ERR;
    char *full = mt_fmt("%s:%s", m->m.id, name);
    mt_lock(&L->lock);
    int k = mt_strs_find(&L->svc_names, full);
    if (k < 0) {
        /* the table only grows, and an old one is not freed: a find on another thread may be reading it */
        const void **nv = mt_alloc(sizeof *nv * (size_t)(L->svc_names.n + 1));
        if (L->svc_names.n) memcpy(nv, L->svc, sizeof *nv * (size_t)L->svc_names.n);
        nv[L->svc_names.n] = api;
        L->svc = nv;
        mt_strs_add(&L->svc_names, full);
    }
    mt_unlock(&L->lock);
    free(full);
    if (k >= 0) mt_log(L, MT_LOG_ERROR, "%s already provides '%s'", m->m.id, name);
    return k >= 0 ? MT_ERR_STATE : MT_OK;
}
const void *mt_find(MtMod *m, const char *name) {
    MtLoader *L = m->L;
    if (!name) return NULL;
    mt_lock(&L->lock);
    int k = mt_strs_find(&L->svc_names, name);
    const void *api = k >= 0 ? L->svc[k] : NULL;
    mt_unlock(&L->lock);
    return api;
}
