/*
 * nwr_core_service — the tool's core service.
 *
 * The one place the tool's features are switched from. It owns the state in
 * memory, writes it to the session state file, and answers on the system bus,
 * so the tool's own screens can change it through the platform's own service
 * client:
 *
 *     service name   NacWaveRebornService          (src/service/NacWaveRebornService.xml)
 *     bus name       com.nacwavereborn.Service
 *     interface      continental.services.INacWaveRebornService
 *     object path    /com/nacwavereborn/Service    (and / , for clients that use it)
 *
 *     getStatusBarEnabled() -> b
 *     sltSetStatusBarEnabled(i)          the platform's naming for an action
 *     signal SgnStatusBarEnabledChanged(b)
 *     property statusBarEnabled          read-only, the same value
 *
 * Every change is written to the session state file straight away, so the
 * screens that only read files (which is all of them, and which is what makes a
 * feature readable without this service) see the change too. The configured
 * default is what the service starts from.
 *
 * Built with GLib's GDBus, which the target already has (libgio-2.0), the same
 * way the CarPlay music feature's D-Bus call is built. The state's own rules
 * live in nwr_state.*, which needs neither D-Bus nor the target and is
 * unit-tested on the host.
 *
 * Command line (the paths and the bus are options so the service can be
 * exercised on a development machine):
 *     nwr_core_service [--session PATH] [--default PATH] [--bus-name NAME]
 *                      [--session-bus] [--print]
 * --print reports the state it starts with and exits (no bus needed).
 */

#include <gio/gio.h>
#include <glib-unix.h>

#include <stdio.h>
#include <string.h>

#include "nwr_state.h"

static const char kDefaultBusName[] = "com.nacwavereborn.Service";
static const char kObjectPath[] = "/com/nacwavereborn/Service";
static const char kSecondaryObjectPath[] = "/";
static const char kInterface[] = "continental.services.INacWaveRebornService";

static const char kIntrospectionXml[] =
    "<node>"
    "  <interface name='continental.services.INacWaveRebornService'>"
    "    <method name='getStatusBarEnabled'>"
    "      <arg type='b' direction='out'/>"
    "    </method>"
    "    <method name='sltSetStatusBarEnabled'>"
    "      <arg type='i' direction='in'/>"
    "    </method>"
    "    <signal name='SgnStatusBarEnabledChanged'>"
    "      <arg type='b'/>"
    "    </signal>"
    "    <property name='statusBarEnabled' type='b' access='read'/>"
    "  </interface>"
    "</node>";

/* The state, and where it is written. Set once at start-up. */
static bool g_status_bar_enabled = false;
static const char *g_session_path = NWR_STATE_SESSION_PATH;
static GDBusConnection *g_connection = NULL;

static void write_state_and_notify(void) {
    if (nwr_state_write_file(g_session_path, NWR_STATE_KEY,
                            g_status_bar_enabled) != 0) {
        g_warning("could not write the session state to %s", g_session_path);
    }
    if (g_connection == NULL) {
        return;
    }
    GError *error = NULL;
    g_dbus_connection_emit_signal(
        g_connection, NULL, kObjectPath, kInterface,
        "SgnStatusBarEnabledChanged",
        g_variant_new("(b)", g_status_bar_enabled), &error);
    if (error != NULL) {
        g_warning("could not emit the state signal: %s", error->message);
        g_error_free(error);
    }
}

static void handle_method_call(GDBusConnection *connection,
                               const gchar *sender, const gchar *object_path,
                               const gchar *interface_name,
                               const gchar *method_name,
                               GVariant *parameters,
                               GDBusMethodInvocation *invocation,
                               gpointer user_data) {
    (void)connection;
    (void)sender;
    (void)object_path;
    (void)interface_name;
    (void)user_data;

    if (g_strcmp0(method_name, "getStatusBarEnabled") == 0) {
        g_dbus_method_invocation_return_value(
            invocation, g_variant_new("(b)", g_status_bar_enabled));
        return;
    }

    if (g_strcmp0(method_name, "sltSetStatusBarEnabled") == 0) {
        gint32 value = 0;
        g_variant_get(parameters, "(i)", &value);
        bool enabled = (value != 0);
        if (enabled != g_status_bar_enabled) {
            g_status_bar_enabled = enabled;
            write_state_and_notify();
        }
        g_dbus_method_invocation_return_value(invocation, NULL);
        return;
    }

    g_dbus_method_invocation_return_error(
        invocation, G_DBUS_ERROR, G_DBUS_ERROR_UNKNOWN_METHOD,
        "unknown method %s", method_name);
}

static GVariant *handle_get_property(GDBusConnection *connection,
                                     const gchar *sender,
                                     const gchar *object_path,
                                     const gchar *interface_name,
                                     const gchar *property_name, GError **error,
                                     gpointer user_data) {
    (void)connection;
    (void)sender;
    (void)object_path;
    (void)interface_name;
    (void)user_data;

    if (g_strcmp0(property_name, "statusBarEnabled") == 0) {
        return g_variant_new_boolean(g_status_bar_enabled);
    }
    g_set_error(error, G_DBUS_ERROR, G_DBUS_ERROR_UNKNOWN_PROPERTY,
                "unknown property %s", property_name);
    return NULL;
}

static const GDBusInterfaceVTable kVtable = {
    handle_method_call,
    handle_get_property,
    NULL, /* no property writes: the state changes through the action above */
    {0},
};

static void register_object(GDBusConnection *connection, const char *path) {
    GDBusNodeInfo *node = g_dbus_node_info_new_for_xml(kIntrospectionXml, NULL);
    if (node == NULL) {
        return;
    }
    GError *error = NULL;
    g_dbus_connection_register_object(connection, path, node->interfaces[0],
                                      &kVtable, NULL, NULL, &error);
    if (error != NULL) {
        g_warning("could not register %s: %s", path, error->message);
        g_error_free(error);
    }
    g_dbus_node_info_unref(node);
}

static void on_bus_acquired(GDBusConnection *connection, const gchar *name,
                            gpointer user_data) {
    (void)name;
    (void)user_data;
    g_connection = connection;
    register_object(connection, kObjectPath);
    register_object(connection, kSecondaryObjectPath);
    g_message("nacwavereborn core service on the bus, status bar %s",
              g_status_bar_enabled ? "enabled" : "disabled");
}

static void on_name_lost(GDBusConnection *connection, const gchar *name,
                         gpointer user_data) {
    (void)connection;
    (void)user_data;
    g_warning("lost the bus name %s: another service is running?", name);
}

static gboolean on_terminate(gpointer user_data) {
    GMainLoop *loop = (GMainLoop *)user_data;
    g_main_loop_quit(loop);
    return G_SOURCE_REMOVE;
}

static void print_usage(const char *program) {
    fprintf(stderr,
            "usage: %s [--session PATH] [--default PATH] [--bus-name NAME]\n"
            "          [--session-bus] [--print]\n",
            program);
}

int main(int argc, char **argv) {
    const char *bus_name = kDefaultBusName;
    const char *default_path = NWR_STATE_DEFAULT_PATH;
    bool use_session_bus = false;
    bool print_only = false;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--session") == 0 && i + 1 < argc) {
            g_session_path = argv[++i];
        } else if (strcmp(argv[i], "--default") == 0 && i + 1 < argc) {
            default_path = argv[++i];
        } else if (strcmp(argv[i], "--bus-name") == 0 && i + 1 < argc) {
            bus_name = argv[++i];
        } else if (strcmp(argv[i], "--session-bus") == 0) {
            use_session_bus = true;
        } else if (strcmp(argv[i], "--print") == 0) {
            print_only = true;
        } else {
            print_usage(argv[0]);
            return 2;
        }
    }

    /* What the unit is configured to start with; the session file, if it is
     * there from an earlier run of this service, wins. */
    bool found = false;
    g_status_bar_enabled =
        nwr_state_read(g_session_path, default_path, NWR_STATE_KEY, &found);
    if (!found) {
        g_status_bar_enabled = false;
    }

    if (print_only) {
        printf("statusbar=%d\n", g_status_bar_enabled ? 1 : 0);
        return 0;
    }

    /* Publish the state we start from, so the screens that read files see it
     * even before anything is switched. */
    nwr_state_write_file(g_session_path, NWR_STATE_KEY, g_status_bar_enabled);

    GMainLoop *loop = g_main_loop_new(NULL, FALSE);
    g_bus_own_name(use_session_bus ? G_BUS_TYPE_SESSION : G_BUS_TYPE_SYSTEM,
                   bus_name, G_BUS_NAME_OWNER_FLAGS_NONE, on_bus_acquired, NULL,
                   on_name_lost, NULL, NULL);

    g_unix_signal_add(SIGINT, on_terminate, loop);
    g_unix_signal_add(SIGTERM, on_terminate, loop);

    g_main_loop_run(loop);
    g_main_loop_unref(loop);
    return 0;
}
