/*
 * tests/unit/adapters/fake_special_registry.c -- small stand-in for the
 * special-function registry, used by both adapter harnesses.
 *
 * Owner: T06.  Mirrors T01/T02 semantics closely enough for the adapter
 * tests: register by name (fn_id 0) or by id, lookup by fn_id first then
 * name, handler return 0 = handled, negative = handler error.  The real
 * registry lives in proxy/runtime.c / server/library.c; those translation
 * units are not linked into the adapter harnesses.
 */

#include "adapter_test.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include "server/special.h"

typedef struct fake_special {
    char *name;
    uint32_t fn_id;
    be_special_handler handler;
    void *user;
} fake_special;

static fake_special g_specials[16];
static size_t g_special_n;
static pthread_mutex_t g_special_mu = PTHREAD_MUTEX_INITIALIZER;

int be_register_special_id(uint32_t fn_id, const char *fn_name,
                           be_special_handler handler, void *user) {
    size_t i;
    char *copy;
    if (!handler || (!fn_name && fn_id == 0u)) return BE_ERR_BAD_VALUE;
    pthread_mutex_lock(&g_special_mu);
    for (i = 0; i < g_special_n; i++) {
        fake_special *e = &g_specials[i];
        int name_hit = fn_name && e->name && !strcmp(e->name, fn_name);
        int id_hit = fn_id != 0u && e->fn_id == fn_id;
        if (name_hit || id_hit) {
            int same = e->handler == handler && e->user == user;
            pthread_mutex_unlock(&g_special_mu);
            return same ? 0 : BE_ERR_DUPLICATE;
        }
    }
    if (g_special_n >= sizeof(g_specials) / sizeof(g_specials[0])) {
        pthread_mutex_unlock(&g_special_mu);
        return BE_ERR_INTERNAL;
    }
    copy = NULL;
    if (fn_name) {
        size_t n = strlen(fn_name) + 1u;
        copy = (char *)malloc(n);
        if (!copy) {
            pthread_mutex_unlock(&g_special_mu);
            return BE_ERR_INTERNAL;
        }
        memcpy(copy, fn_name, n);
    }
    g_specials[g_special_n].name = copy;
    g_specials[g_special_n].fn_id = fn_id;
    g_specials[g_special_n].handler = handler;
    g_specials[g_special_n].user = user;
    g_special_n++;
    pthread_mutex_unlock(&g_special_mu);
    return 0;
}

int be_register_special(const char *fn_name, be_special_handler handler,
                        void *user) {
    return be_register_special_id(0u, fn_name, handler, user);
}

int be_unregister_special(const char *fn_name) {
    size_t i;
    if (!fn_name) return BE_ERR_BAD_VALUE;
    pthread_mutex_lock(&g_special_mu);
    for (i = 0; i < g_special_n; i++) {
        if (g_specials[i].name && !strcmp(g_specials[i].name, fn_name)) {
            free(g_specials[i].name);
            if (i + 1 < g_special_n)
                memmove(&g_specials[i], &g_specials[i + 1],
                        (g_special_n - i - 1) * sizeof(g_specials[0]));
            g_special_n--;
            pthread_mutex_unlock(&g_special_mu);
            return 0;
        }
    }
    pthread_mutex_unlock(&g_special_mu);
    return BE_ERR_NOT_FOUND;
}

int be_special_try_call(uint32_t fn_id, const char *fn_name, be_value *args,
                        uint32_t argc, be_value *ret) {
    be_special_handler handler = NULL;
    void *user = NULL;
    size_t i;
    int rc;

    pthread_mutex_lock(&g_special_mu);
    if (fn_id != 0u) {
        for (i = 0; i < g_special_n; i++) {
            if (g_specials[i].fn_id == fn_id) {
                handler = g_specials[i].handler;
                user = g_specials[i].user;
                break;
            }
        }
    }
    if (!handler && fn_name) {
        for (i = 0; i < g_special_n; i++) {
            if (g_specials[i].name && !strcmp(g_specials[i].name, fn_name)) {
                handler = g_specials[i].handler;
                user = g_specials[i].user;
                break;
            }
        }
    }
    pthread_mutex_unlock(&g_special_mu);

    if (!handler) return 0;
    rc = handler(args, argc, ret, user);
    if (rc == 0) return 1;
    return rc < 0 ? rc : BE_ERR_INTERNAL;
}

size_t be_special_count(void) {
    size_t n;
    pthread_mutex_lock(&g_special_mu);
    n = g_special_n;
    pthread_mutex_unlock(&g_special_mu);
    return n;
}
