/*
 * nwr_carplay_wireless_dipo.so - LD_PRELOAD into oip-pi-dipo.service (conn_DigitalIPodOut).
 *
 * The process builds one or more ICinemoOption objects through
 * CinemoCreateConfig() and configures them through the SetOption entry of the
 * ICinemoOption vtable.  We keep the original object and vtable, replace only
 * the vtable pointer with a copy whose SetOption slot applies the wireless
 * CarPlay policy (server enabled, hotspot interface allowed in Bonjour).
 */

#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cinemo_policy.h"

#define NWM_MAX_PROXIES 8
#define NWM_VTABLE_SLOTS 18
#define NWM_SET_OPTION_SLOT 5 /* 0x14 / 4 */

typedef int (*CreateConfigFn)(void *, void *, void *, void *);
typedef int (*SetOptionFn)(void *, const char *, const char *);

struct Proxy {
    void *original_vtable;
    SetOptionFn original_set_option;
    void *entries[NWM_VTABLE_SLOTS];
};

static struct Proxy g_proxies[NWM_MAX_PROXIES];
static int g_proxy_count;

static int debug_enabled(void)
{
    const char *v = getenv("NWR_CARPLAY_WIRELESS_DIPO_DEBUG");
    return v != NULL && *v != '\0' && strcmp(v, "0") != 0;
}

static int hooked_set_option(void *self, const char *key, const char *value)
{
    void **vptr = NULL;
    struct Proxy *proxy = NULL;
    const char *replacement = NULL;
    const char *filter = getenv("NWR_CARPLAY_WIRELESS_CARPLAY_NIC_FILTER");

    if (self != NULL) {
        vptr = *(void ***)self;
    }
    for (int i = 0; i < g_proxy_count; ++i) {
        if (vptr != NULL && vptr == &g_proxies[i].entries[0]) {
            proxy = &g_proxies[i];
            break;
        }
    }
    if (proxy == NULL || proxy->original_set_option == NULL) {
        return -1;
    }
    if (nwr_carplay_wireless_cinemo_option(key, value, filter, &replacement) &&
        replacement != value) {
        if (debug_enabled()) {
            fprintf(stderr, "nwr-carplay-wireless-dipo: %s: %s -> %s\n",
                    key ? key : "(null)", value ? value : "(null)",
                    replacement);
        }
        value = replacement;
    }
    return proxy->original_set_option(self, key, value);
}

static int install_proxy(void *object)
{
    void **vptr = NULL;
    struct Proxy *proxy = NULL;
    CreateConfigFn create_config = NULL;

    if (object == NULL) {
        return -1;
    }
    vptr = *(void ***)object;
    if (vptr == NULL) {
        return -1;
    }
    for (int i = 0; i < g_proxy_count; ++i) {
        if (*(void **)object == &g_proxies[i].entries[0]) {
            return 0; /* already wrapped */
        }
    }
    for (int i = 0; i < g_proxy_count; ++i) {
        if (g_proxies[i].original_vtable == (void *)vptr) {
            proxy = &g_proxies[i];
            break;
        }
    }
    if (proxy == NULL) {
        if (g_proxy_count >= NWM_MAX_PROXIES) {
            return -1;
        }
        proxy = &g_proxies[g_proxy_count++];
        memset(proxy, 0, sizeof(*proxy));
        proxy->original_vtable = (void *)vptr;
        for (int i = 0; i < NWM_VTABLE_SLOTS; ++i) {
            proxy->entries[i] = vptr[i];
        }
        proxy->original_set_option =
            (SetOptionFn)proxy->entries[NWM_SET_OPTION_SLOT];
        proxy->entries[NWM_SET_OPTION_SLOT] = (void *)hooked_set_option;
    }
    (void)create_config;
    *(void ***)object = &proxy->entries[0];
    return 0;
}

int CinemoCreateConfig(void *a0, void *a1, void *a2, void *a3)
{
    static CreateConfigFn real = NULL;
    int rc;

    if (real == NULL) {
        real = (CreateConfigFn)dlsym(RTLD_NEXT, "CinemoCreateConfig");
    }
    if (real == NULL) {
        return -1;
    }
    rc = real(a0, a1, a2, a3);
    if (rc == 0 && a0 != NULL) {
        void *object = *(void **)a0;
        if (install_proxy(object) != 0) {
            if (debug_enabled()) {
                fprintf(stderr, "nwr-carplay-wireless-dipo: could not wrap config object\n");
            }
        } else if (debug_enabled()) {
            fprintf(stderr, "nwr-carplay-wireless-dipo: config object wrapped\n");
        }
    }
    return rc;
}
