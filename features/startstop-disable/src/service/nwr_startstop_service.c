/*
 * nwr_startstop_service — watches the car's Start-Stop state and disables it
 * when the core page's "Auto disable start-stop" switch is on.
 *
 * The daemon is deliberately small and closed-loop:
 *
 *   1. Wait out the startup grace period, then read the setting key
 *      "startstop" from the core state files. While the setting is off it does
 *      not touch SensorFramework at all.
 *   2. With the setting on, ask SensorFramework's system-bus service for a peer
 *      socket and connect to it.
 *   3. Register for / read SORTIE_PUSH_STT (0x209). Raw 0 means Start-Stop is
 *      currently enabled; raw 1, 2 and 3 are left alone.
 *   4. While raw 0 is seen, send one short press/release of the stock
 *      Start-Stop button (0x27 = 1, then 0 after 200 ms), and watch for the
 *      status to leave 0. Retries are bounded and slow so a rejecting car is
 *      never hammered and a late feedback is not confused with a failure.
 *   5. Keep the connection open while the setting is on, so a later
 *      re-enable (by the car or by the user through the stock control) is
 *      disabled again. A lost peer is reconnected with backoff.
 *
 * The decision and timing rules live in nwr_startstop_logic.*, which has no
 * D-Bus and is unit-tested on a development machine. The state-file format is
 * the core feature's nwr_state.* contract.
 *
 * Command line (development / diagnostics):
 *   nwr_startstop_service [--session-dir DIR] [--default-dir DIR]
 *                         [--grace-ms N] [--session-bus] [--print]
 * --print reports the setting it would read and exits; no D-Bus is touched.
 *
 * This has not been run on hardware. See docs/DESIGN_NOTES.md for the
 * car-side checks, including SensorFramework's getSockAddress client gate.
 */

#include <gio/gio.h>
#include <glib-unix.h>

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../../nacwavereborn-core/src/service/nwr_state.h"
#include "nwr_startstop_logic.h"

static const char kSensorBusName[] = "com.contiautomotive.sensor";
static const char kSensorBusPath[] = "/com/contiautomotive/sensor";
static const char kSensorBusInterface[] =
    "com.contiautomotive.sensor.ISensorConnection";

static const char kSensorPeerPath[] = "/com/contiautomotive/sensorserver";
static const char kSensorPeerInterface[] =
    "com.contiautomotive.sensor.ISensorServer";

#define NWR_STARTSTOP_CALL_TIMEOUT_MS 3000
#define NWR_STARTSTOP_RECONNECT_MIN_MS 5000u
#define NWR_STARTSTOP_RECONNECT_MAX_MS 60000u

typedef enum {
    SIGNAL_PURPOSE_PRESS = 0,
    SIGNAL_PURPOSE_RELEASE,
    SIGNAL_PURPOSE_RESET
} SignalPurpose;

typedef struct StartStopService StartStopService;

typedef struct {
    StartStopService *service;
    SignalPurpose purpose;
} SignalCall;

struct StartStopService {
    GMainLoop *loop;
    GBusType bus_type;
    bool shutting_down;

    NwrSttLogic logic;
    bool setting_enabled;
    int last_reported_status;

    GDBusConnection *peer;
    bool connecting;
    uint64_t next_connect_ms;
    uint64_t reconnect_delay_ms;

    bool pending_release;
    bool disconnect_when_released;

    guint state_timer_id;
    guint logic_timer_id;

    char *session_path;
    char *default_path;
};

static uint64_t monotonic_ms(void) {
    return (uint64_t)(g_get_monotonic_time() / 1000);
}

static void service_step(StartStopService *self);
static gboolean on_logic_timer(gpointer user_data);

static void schedule_logic_timer(StartStopService *self, uint64_t now_ms) {
    if (self->logic_timer_id != 0) {
        g_source_remove(self->logic_timer_id);
        self->logic_timer_id = 0;
    }
    uint64_t deadline = nwr_stt_logic_deadline_ms(&self->logic, now_ms);
    if (deadline == NWR_STT_NO_DEADLINE) {
        return;
    }
    uint64_t remaining = deadline > now_ms ? deadline - now_ms : 1;
    guint delay = remaining > G_MAXUINT ? G_MAXUINT : (guint)remaining;
    if (delay == 0) {
        delay = 1;
    }
    self->logic_timer_id = g_timeout_add(delay, on_logic_timer, self);
}

static void close_peer(StartStopService *self) {
    if (self->peer == NULL) {
        return;
    }
    GDBusConnection *peer = self->peer;
    self->peer = NULL;
    self->pending_release = false;
    self->disconnect_when_released = false;
    nwr_stt_logic_set_status_unknown(&self->logic, monotonic_ms());
    g_signal_handlers_disconnect_by_data(peer, self);
    if (!g_dbus_connection_is_closed(peer)) {
        GError *error = NULL;
        g_dbus_connection_close_sync(peer, NULL, &error);
        if (error != NULL) {
            g_error_free(error);
        }
    }
    g_object_unref(peer);
}

static GVariant *button_signal_params(gint32 signal_id, guint8 value) {
    GVariantBuilder array;
    g_variant_builder_init(&array, G_VARIANT_TYPE("a(iiay)"));
    GVariant *bytes = g_variant_new_fixed_array(G_VARIANT_TYPE_BYTE, &value, 1,
                                                sizeof(value));
    GVariant *children[3] = {g_variant_new_int32(signal_id),
                             g_variant_new_int32(0), bytes};
    GVariant *record = g_variant_new_tuple(children, 3);
    g_variant_builder_add_value(&array, record);
    GVariant *list = g_variant_builder_end(&array);
    return g_variant_new_tuple(&list, 1);
}

static GVariant *signal_ids_params(gint32 signal_id) {
    GVariant *ids = g_variant_new_fixed_array(G_VARIANT_TYPE_INT32, &signal_id,
                                              1, sizeof(signal_id));
    return g_variant_new_tuple(&ids, 1);
}

static void on_set_signal_done(GObject *source, GAsyncResult *result,
                               gpointer user_data) {
    SignalCall *call = user_data;
    StartStopService *self = call->service;
    GError *error = NULL;
    GVariant *reply = g_dbus_connection_call_finish(
        G_DBUS_CONNECTION(source), result, &error);
    if (reply != NULL) {
        g_variant_unref(reply);
    }
    if (error != NULL) {
        if (self->peer == G_DBUS_CONNECTION(source) &&
            !g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CLOSED) &&
            !g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
            g_warning("setSignals failed: %s", error->message);
        }
        g_error_free(error);
    }

    if (call->purpose == SIGNAL_PURPOSE_RELEASE &&
        self->peer == G_DBUS_CONNECTION(source)) {
        self->pending_release = false;
        if (self->disconnect_when_released) {
            self->disconnect_when_released = false;
            close_peer(self);
        }
    }
    g_free(call);
}

static void send_button_signal(StartStopService *self, guint8 value,
                               SignalPurpose purpose) {
    if (self->peer == NULL) {
        return;
    }
    if (purpose == SIGNAL_PURPOSE_RELEASE) {
        self->pending_release = true;
    }
    SignalCall *call = g_new0(SignalCall, 1);
    call->service = self;
    call->purpose = purpose;
    g_dbus_connection_call(
        self->peer, kSensorBusName, kSensorPeerPath, kSensorPeerInterface,
        "setSignals", button_signal_params(NWR_STT_SIGNAL_BUTTON, value), NULL,
        G_DBUS_CALL_FLAGS_NONE, NWR_STARTSTOP_CALL_TIMEOUT_MS, NULL,
        on_set_signal_done, call);
}

static void send_reset_release_sync(GDBusConnection *peer) {
    if (peer == NULL || g_dbus_connection_is_closed(peer)) {
        return;
    }
    GError *error = NULL;
    GVariant *reply = g_dbus_connection_call_sync(
        peer, kSensorBusName, kSensorPeerPath, kSensorPeerInterface,
        "setSignals", button_signal_params(NWR_STT_SIGNAL_BUTTON, 0), NULL,
        G_DBUS_CALL_FLAGS_NONE, 1000, NULL, &error);
    if (reply != NULL) {
        g_variant_unref(reply);
    }
    if (error != NULL) {
        g_error_free(error);
    }
}

static void schedule_connect_retry(StartStopService *self, uint64_t now_ms) {
    self->next_connect_ms = now_ms + self->reconnect_delay_ms;
    if (self->reconnect_delay_ms < NWR_STARTSTOP_RECONNECT_MAX_MS) {
        self->reconnect_delay_ms *= 2;
        if (self->reconnect_delay_ms > NWR_STARTSTOP_RECONNECT_MAX_MS) {
            self->reconnect_delay_ms = NWR_STARTSTOP_RECONNECT_MAX_MS;
        }
    }
}

static void report_status(StartStopService *self, int raw) {
    if (self->last_reported_status == raw) {
        return;
    }
    self->last_reported_status = raw;
    const char *name = "unknown";
    switch (raw) {
    case NWR_STT_STATUS_ON:
        name = "on";
        break;
    case NWR_STT_STATUS_OFF:
        name = "off";
        break;
    case NWR_STT_STATUS_BLINKING:
        name = "blinking";
        break;
    case NWR_STT_STATUS_INVALID:
        name = "invalid";
        break;
    }
    g_message("Start-Stop status %d (%s)", raw, name);
}

static void handle_status(StartStopService *self, int raw) {
    if (raw < NWR_STT_STATUS_ON || raw > NWR_STT_STATUS_INVALID) {
        return;
    }
    report_status(self, raw);
    nwr_stt_logic_set_status(&self->logic, raw, monotonic_ms());
    service_step(self);
}

static void parse_signal_array(StartStopService *self, GVariant *array) {
    if (array == NULL || !g_variant_is_of_type(array, G_VARIANT_TYPE("a(iiay)"))) {
        return;
    }
    GVariantIter iter;
    g_variant_iter_init(&iter, array);
    GVariant *record = NULL;
    while ((record = g_variant_iter_next_value(&iter)) != NULL) {
        if (g_variant_is_of_type(record, G_VARIANT_TYPE("(iiay)"))) {
            gint32 id = 0;
            gint32 flags = 0;
            g_variant_get_child(record, 0, "i", &id);
            g_variant_get_child(record, 1, "i", &flags);
            (void)flags;
            if (id == NWR_STT_SIGNAL_STATUS) {
                GVariant *bytes = g_variant_get_child_value(record, 2);
                if (g_variant_is_of_type(bytes, G_VARIANT_TYPE("ay"))) {
                    gsize length = 0;
                    const guint8 *data =
                        g_variant_get_fixed_array(bytes, &length, 1);
                    if (data != NULL && length > 0) {
                        handle_status(self, data[0]);
                    }
                }
                g_variant_unref(bytes);
            }
        }
        g_variant_unref(record);
    }
}

static GDBusMessage *on_peer_message(GDBusConnection *connection,
                                     GDBusMessage *message, gboolean incoming,
                                     gpointer user_data) {
    (void)connection;
    if (!incoming ||
        g_dbus_message_get_message_type(message) !=
            G_DBUS_MESSAGE_TYPE_SIGNAL) {
        return message;
    }
    if (g_strcmp0(g_dbus_message_get_path(message), kSensorPeerPath) != 0 ||
        g_strcmp0(g_dbus_message_get_interface(message),
                  kSensorPeerInterface) != 0 ||
        g_strcmp0(g_dbus_message_get_member(message),
                  "newSignalNotification") != 0) {
        return message;
    }
    GVariant *body = g_dbus_message_get_body(message);
    if (body == NULL) {
        return message;
    }
    StartStopService *self = user_data;
    if (g_variant_is_of_type(body, G_VARIANT_TYPE("(a(iiay))"))) {
        GVariant *array = g_variant_get_child_value(body, 0);
        parse_signal_array(self, array);
        g_variant_unref(array);
    } else if (g_variant_is_of_type(body, G_VARIANT_TYPE("a(iiay)"))) {
        parse_signal_array(self, body);
    }
    return message;
}

static void on_register_done(GObject *source, GAsyncResult *result,
                             gpointer user_data) {
    StartStopService *self = user_data;
    GError *error = NULL;
    GVariant *reply = g_dbus_connection_call_finish(
        G_DBUS_CONNECTION(source), result, &error);
    if (reply != NULL) {
        g_variant_unref(reply);
    }
    if (error != NULL) {
        if (self->peer == G_DBUS_CONNECTION(source) &&
            !g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CLOSED)) {
            g_warning("registerFor(0x209) failed: %s", error->message);
        }
        g_error_free(error);
    }
}

static void on_get_signals_done(GObject *source, GAsyncResult *result,
                                gpointer user_data) {
    StartStopService *self = user_data;
    GError *error = NULL;
    GVariant *reply = g_dbus_connection_call_finish(
        G_DBUS_CONNECTION(source), result, &error);
    if (reply == NULL) {
        g_clear_error(&error);
        return;
    }
    if (self->peer == G_DBUS_CONNECTION(source) &&
        g_variant_is_of_type(reply, G_VARIANT_TYPE("(a(iiay))"))) {
        GVariant *array = g_variant_get_child_value(reply, 0);
        parse_signal_array(self, array);
        g_variant_unref(array);
    }
    g_variant_unref(reply);
}

static gboolean unref_connection_idle(gpointer user_data) {
    g_object_unref(G_DBUS_CONNECTION(user_data));
    return G_SOURCE_REMOVE;
}

static void on_peer_closed(GDBusConnection *connection,
                           gboolean remote_peer_vanished, GError *error,
                           gpointer user_data) {
    (void)error;
    StartStopService *self = user_data;
    if (self->peer != connection) {
        return;
    }
    uint64_t now_ms = monotonic_ms();
    g_message("SensorFramework connection closed%s%s",
              remote_peer_vanished ? " (remote peer vanished)" : "",
              self->shutting_down ? " during shutdown" : "");
    self->peer = NULL;
    self->pending_release = false;
    self->disconnect_when_released = false;
    self->last_reported_status = -1;
    nwr_stt_logic_set_status_unknown(&self->logic, now_ms);
    if (!self->shutting_down) {
        schedule_connect_retry(self, now_ms);
        schedule_logic_timer(self, now_ms);
    }
    g_idle_add(unref_connection_idle, connection);
}

static void on_peer_connected(GObject *source, GAsyncResult *result,
                              gpointer user_data) {
    (void)source;
    StartStopService *self = user_data;
    GError *error = NULL;
    GDBusConnection *peer =
        g_dbus_connection_new_for_address_finish(result, &error);
    self->connecting = false;
    if (peer == NULL) {
        g_warning("could not connect to SensorFramework: %s", error->message);
        g_error_free(error);
        schedule_connect_retry(self, monotonic_ms());
        return;
    }
    if (self->shutting_down ||
        !nwr_stt_logic_wants_connection(&self->logic, monotonic_ms()) ||
        self->peer != NULL) {
        GError *close_error = NULL;
        g_dbus_connection_close_sync(peer, NULL, &close_error);
        if (close_error != NULL) {
            g_error_free(close_error);
        }
        g_object_unref(peer);
        return;
    }

    self->peer = peer;
    self->reconnect_delay_ms = NWR_STARTSTOP_RECONNECT_MIN_MS;
    self->pending_release = false;
    self->disconnect_when_released = false;
    self->last_reported_status = -1;
    nwr_stt_logic_set_status_unknown(&self->logic, monotonic_ms());

    g_dbus_connection_add_filter(peer, on_peer_message, self, NULL);
    g_signal_connect(peer, "closed", G_CALLBACK(on_peer_closed), self);
    g_message("watching Start-Stop through SensorFramework");

    /* The stock application writes 0 when it starts; doing the same clears a
     * release that was left behind if an earlier service instance was killed
     * between a press and its release. */
    send_button_signal(self, 0, SIGNAL_PURPOSE_RESET);

    g_dbus_connection_call(
        peer, kSensorBusName, kSensorPeerPath, kSensorPeerInterface,
        "registerFor", signal_ids_params(NWR_STT_SIGNAL_STATUS), NULL,
        G_DBUS_CALL_FLAGS_NONE, NWR_STARTSTOP_CALL_TIMEOUT_MS, NULL,
        on_register_done, self);
    g_dbus_connection_call(
        peer, kSensorBusName, kSensorPeerPath, kSensorPeerInterface,
        "getSignals", signal_ids_params(NWR_STT_SIGNAL_STATUS),
        G_VARIANT_TYPE("(a(iiay))"), G_DBUS_CALL_FLAGS_NONE,
        NWR_STARTSTOP_CALL_TIMEOUT_MS, NULL, on_get_signals_done, self);
}

static void on_bus(GObject *source, GAsyncResult *result, gpointer user_data);

static void begin_connect(StartStopService *self) {
    if (self->connecting || self->peer != NULL || self->shutting_down) {
        return;
    }
    self->connecting = true;
    g_bus_get(self->bus_type, NULL, on_bus, self);
}

static void on_sock_address(GObject *source, GAsyncResult *result,
                            gpointer user_data) {
    StartStopService *self = user_data;
    GDBusConnection *bus = G_DBUS_CONNECTION(source);
    GError *error = NULL;
    GVariant *reply = g_dbus_connection_call_finish(bus, result, &error);
    if (reply == NULL) {
        g_warning("SensorFramework getSockAddress failed: %s", error->message);
        g_error_free(error);
        self->connecting = false;
        schedule_connect_retry(self, monotonic_ms());
        return;
    }
    gchar *address = NULL;
    g_variant_get(reply, "(s)", &address);
    g_variant_unref(reply);
    if (address == NULL || address[0] == '\0') {
        g_free(address);
        self->connecting = false;
        schedule_connect_retry(self, monotonic_ms());
        return;
    }
    if (!nwr_stt_logic_wants_connection(&self->logic, monotonic_ms())) {
        g_free(address);
        self->connecting = false;
        return;
    }
    g_dbus_connection_new_for_address(
        address,
        G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT,
        NULL, NULL, on_peer_connected, self);
    g_free(address);
}

static void on_bus(GObject *source, GAsyncResult *result, gpointer user_data) {
    (void)source;
    StartStopService *self = user_data;
    GError *error = NULL;
    GDBusConnection *bus = g_bus_get_finish(result, &error);
    if (bus == NULL) {
        g_warning("could not reach the bus for SensorFramework: %s",
                  error->message);
        g_error_free(error);
        self->connecting = false;
        schedule_connect_retry(self, monotonic_ms());
        return;
    }
    if (!nwr_stt_logic_wants_connection(&self->logic, monotonic_ms())) {
        g_object_unref(bus);
        self->connecting = false;
        return;
    }
    g_dbus_connection_call(
        bus, kSensorBusName, kSensorBusPath, kSensorBusInterface,
        "getSockAddress", NULL, G_VARIANT_TYPE("(s)"),
        G_DBUS_CALL_FLAGS_NONE, NWR_STARTSTOP_CALL_TIMEOUT_MS, NULL,
        on_sock_address, self);
    g_object_unref(bus);
}

static void service_step(StartStopService *self) {
    uint64_t now_ms = monotonic_ms();

    for (int i = 0; i < 4; ++i) {
        NwrSttAction action = nwr_stt_logic_step(&self->logic, now_ms);
        if (action == NWR_STT_ACTION_NONE) {
            break;
        }
        if (self->peer == NULL) {
            continue;
        }
        if (action == NWR_STT_ACTION_PRESS) {
            send_button_signal(self, 1, SIGNAL_PURPOSE_PRESS);
        } else if (action == NWR_STT_ACTION_RELEASE) {
            send_button_signal(self, 0, SIGNAL_PURPOSE_RELEASE);
        }
    }

    bool wants = nwr_stt_logic_wants_connection(&self->logic, now_ms);
    if (!wants) {
        self->reconnect_delay_ms = NWR_STARTSTOP_RECONNECT_MIN_MS;
        self->next_connect_ms = now_ms;
        if (self->peer != NULL) {
            if (self->pending_release) {
                self->disconnect_when_released = true;
            } else {
                close_peer(self);
            }
        }
    } else if (self->peer == NULL && !self->connecting &&
               now_ms >= self->next_connect_ms) {
        begin_connect(self);
    }

    schedule_logic_timer(self, now_ms);
}

static gboolean on_logic_timer(gpointer user_data) {
    StartStopService *self = user_data;
    self->logic_timer_id = 0;
    service_step(self);
    return G_SOURCE_REMOVE;
}

static void poll_setting(StartStopService *self) {
    bool found = false;
    bool enabled = nwr_state_read(self->session_path, self->default_path,
                                  NWR_STATE_KEY_STARTSTOP, &found);
    if (!found) {
        enabled = false;
    }
    if (enabled == self->setting_enabled) {
        return;
    }
    uint64_t now_ms = monotonic_ms();
    self->setting_enabled = enabled;
    g_message("auto disable Start-Stop setting is %s",
              enabled ? "on" : "off");
    nwr_stt_logic_set_enabled(&self->logic, enabled, now_ms);
    if (enabled) {
        /* A fresh switch-on starts from a clean status; the next connection
         * will read the car's current state again. */
        nwr_stt_logic_set_status_unknown(&self->logic, now_ms);
        self->next_connect_ms = now_ms;
        self->reconnect_delay_ms = NWR_STARTSTOP_RECONNECT_MIN_MS;
    }
}

static gboolean on_state_timer(gpointer user_data) {
    StartStopService *self = user_data;
    poll_setting(self);
    service_step(self);
    return G_SOURCE_CONTINUE;
}

static gboolean on_terminate(gpointer user_data) {
    StartStopService *self = user_data;
    self->shutting_down = true;
    if (self->state_timer_id != 0) {
        g_source_remove(self->state_timer_id);
        self->state_timer_id = 0;
    }
    if (self->logic_timer_id != 0) {
        g_source_remove(self->logic_timer_id);
        self->logic_timer_id = 0;
    }
    if (self->peer != NULL) {
        send_reset_release_sync(self->peer);
        close_peer(self);
    }
    g_main_loop_quit(self->loop);
    return G_SOURCE_REMOVE;
}

static void print_usage(const char *program) {
    fprintf(stderr,
            "usage: %s [--session-dir DIR] [--default-dir DIR]\n"
            "          [--grace-ms N] [--session-bus] [--print]\n",
            program);
}

int main(int argc, char **argv) {
    const char *session_dir = NWR_STATE_SESSION_DIR;
    const char *default_dir = NWR_STATE_DEFAULT_DIR;
    uint64_t grace_ms = NWR_STT_GRACE_MS;
    bool use_session_bus = false;
    bool print_only = false;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--session-dir") == 0 && i + 1 < argc) {
            session_dir = argv[++i];
        } else if (strcmp(argv[i], "--default-dir") == 0 && i + 1 < argc) {
            default_dir = argv[++i];
        } else if (strcmp(argv[i], "--grace-ms") == 0 && i + 1 < argc) {
            char *end = NULL;
            unsigned long long value = strtoull(argv[++i], &end, 10);
            if (end == argv[i] || *end != '\0') {
                print_usage(argv[0]);
                return 2;
            }
            grace_ms = (uint64_t)value;
        } else if (strcmp(argv[i], "--session-bus") == 0) {
            use_session_bus = true;
        } else if (strcmp(argv[i], "--print") == 0) {
            print_only = true;
        } else {
            print_usage(argv[0]);
            return 2;
        }
    }

    StartStopService service;
    memset(&service, 0, sizeof(service));
    service.bus_type = use_session_bus ? G_BUS_TYPE_SESSION : G_BUS_TYPE_SYSTEM;
    service.session_path =
        g_build_filename(session_dir, NWR_STATE_KEY_STARTSTOP, NULL);
    service.default_path =
        g_build_filename(default_dir, NWR_STATE_KEY_STARTSTOP, NULL);
    service.reconnect_delay_ms = NWR_STARTSTOP_RECONNECT_MIN_MS;
    service.last_reported_status = -1;

    if (print_only) {
        bool found = false;
        bool enabled = nwr_state_read(service.session_path,
                                      service.default_path,
                                      NWR_STATE_KEY_STARTSTOP, &found);
        if (!found) {
            enabled = false;
        }
        printf("startstop=%d\n", enabled ? 1 : 0);
        g_free(service.session_path);
        g_free(service.default_path);
        return 0;
    }

    uint64_t started_ms = monotonic_ms();
    nwr_stt_logic_init(&service.logic, started_ms, grace_ms);
    service.next_connect_ms = started_ms;

    service.loop = g_main_loop_new(NULL, FALSE);
    g_unix_signal_add(SIGINT, on_terminate, &service);
    g_unix_signal_add(SIGTERM, on_terminate, &service);

    poll_setting(&service);
    service_step(&service);
    service.state_timer_id =
        g_timeout_add(1000, on_state_timer, &service);

    g_main_loop_run(service.loop);

    if (service.logic_timer_id != 0) {
        g_source_remove(service.logic_timer_id);
    }
    if (service.state_timer_id != 0) {
        g_source_remove(service.state_timer_id);
    }
    close_peer(&service);
    g_main_loop_unref(service.loop);
    g_free(service.session_path);
    g_free(service.default_path);
    return 0;
}
