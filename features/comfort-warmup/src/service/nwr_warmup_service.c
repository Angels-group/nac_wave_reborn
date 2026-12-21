/*
 * nwr_warmup_service — the Comfort warm-up watcher.
 *
 * Watches the core page's "Comfort warm-up" switch. While it is on it reads
 * the vehicle signals through SensorFramework (coolant, outside temperature,
 * engine speed) and, when the engine is cold and the cabin is asking for heat,
 * presses the climate panel's own OFF and switches the air inlet to
 * recirculation; when the coolant is warm it presses AUTO.
 *
 * The climate presses go out on the signal layer exactly as the unit's own
 * climate panel sends them (a short press/release of SIG_ID_DMD_PUSH_OFF,
 * SIG_ID_DMD_ENTREE_AIR and SIG_ID_DMD_AUTO). Reading the current climate state
 * is best effort through the climate service on the system bus.
 *
 * The decisions live in nwr_warmup_logic.*, which has no D-Bus and is
 * unit-tested on the host. The state-file format is the core feature's
 * nwr_state.* contract.
 *
 * Command line (development / diagnostics):
 *   nwr_warmup_service [--session-dir DIR] [--default-dir DIR]
 *                      [--climate-path PATH] [--coolant-offset N]
 *                      [--session-bus] [--print] [--probe]
 * --print reports the setting and exits. --probe reads and prints the raw
 * signals and the climate state and presses nothing.
 *
 * This has not been run on hardware. See docs/DESIGN_NOTES.md for the
 * car-side checks, including the coolant encoding and the climate commands.
 */

#include <gio/gio.h>
#include <glib-unix.h>

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../../nacwavereborn-core/src/service/nwr_state.h"
#include "nwr_warmup_logic.h"

static const char kSensorBusName[] = "com.contiautomotive.sensor";
static const char kSensorBusPath[] = "/com/contiautomotive/sensor";
static const char kSensorBusInterface[] =
    "com.contiautomotive.sensor.ISensorConnection";
static const char kSensorPeerPath[] = "/com/contiautomotive/sensorserver";
static const char kSensorPeerInterface[] =
    "com.contiautomotive.sensor.ISensorServer";

static const char kClimateBusName[] = "com.ovip.hmi.ClimateHMIService";
static const char kClimateInterface[] =
    "continental.services.IClimateHMIService";
static const char kClimateDefaultPath[] = "/com/ovip/hmi/ClimateHMIService";

#define NWR_WARMUP_CALL_TIMEOUT_MS 3000
#define NWR_WARMUP_RECONNECT_MIN_MS 5000u
#define NWR_WARMUP_RECONNECT_MAX_MS 60000u
#define NWR_WARMUP_PRESS_MS 200u
#define NWR_WARMUP_CLIMATE_READ_MS 5000u
#define NWR_WARMUP_STATE_POLL_MS 1000u

typedef struct WarmupService WarmupService;

struct WarmupService {
    GMainLoop *loop;
    GBusType bus_type;
    bool shutting_down;
    bool probe_only;

    NwrWarmupLogic logic;
    bool setting_enabled;

    /* raw sensor values, as last seen */
    bool coolant_known;
    uint32_t coolant_raw;
    bool outside_known;
    uint32_t outside_raw;
    bool rpm_known;
    uint32_t rpm_raw;
    int coolant_offset;

    /* best-effort climate state */
    bool blower_known;
    int blower_level;
    bool recirc_known;
    bool recirc_on;
    bool setpoint_known;
    int setpoint_c;
    uint64_t next_climate_read_ms;

    GDBusConnection *climate_bus;
    GDBusConnection *peer;
    bool connecting;
    uint64_t next_connect_ms;
    uint64_t reconnect_delay_ms;

    guint state_timer_id;
    guint logic_timer_id;

    /* the press currently being released */
    bool release_pending;
    guint signal_id_to_release;

    char *session_path;
    char *default_path;
    char *climate_path;
};

static uint64_t monotonic_ms(void) {
    return (uint64_t)(g_get_monotonic_time() / 1000);
}

static void service_step(WarmupService *self);
static gboolean on_logic_timer(gpointer user_data);
static void schedule_climate_read(WarmupService *self, uint64_t now_ms);

static void schedule_logic_timer(WarmupService *self, uint64_t now_ms) {
    if (self->logic_timer_id != 0) {
        g_source_remove(self->logic_timer_id);
        self->logic_timer_id = 0;
    }
    uint64_t deadline = nwr_warmup_logic_deadline_ms(&self->logic, now_ms);
    if (deadline == NWR_WARMUP_NO_DEADLINE) {
        return;
    }
    uint64_t remaining = deadline > now_ms ? deadline - now_ms : 1;
    guint delay = remaining > G_MAXUINT ? G_MAXUINT : (guint)remaining;
    if (delay == 0) {
        delay = 1;
    }
    self->logic_timer_id = g_timeout_add(delay, on_logic_timer, self);
}

static void close_peer(WarmupService *self) {
    if (self->peer == NULL) {
        return;
    }
    GDBusConnection *peer = self->peer;
    self->peer = NULL;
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

static GVariant *press_params(gint32 signal_id, guint8 value) {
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

static void send_signal(WarmupService *self, gint32 signal_id, guint8 value) {
    if (self->peer == NULL) {
        return;
    }
    g_dbus_connection_call(self->peer, kSensorBusName, kSensorPeerPath,
                           kSensorPeerInterface, "setSignals",
                           press_params(signal_id, value), NULL,
                           G_DBUS_CALL_FLAGS_NONE, NWR_WARMUP_CALL_TIMEOUT_MS,
                           NULL, NULL, NULL);
}

static gboolean on_release_timer(gpointer user_data) {
    WarmupService *self = user_data;
    self->release_pending = false;
    send_signal(self, self->signal_id_to_release, 0);
    return G_SOURCE_REMOVE;
}

/* A climate press: value 1 now, value 0 a moment later, like the panel. */
static void press(WarmupService *self, gint32 signal_id) {
    if (self->peer == NULL) {
        return;
    }
    send_signal(self, signal_id, 1);
    self->signal_id_to_release = signal_id;
    self->release_pending = true;
    g_timeout_add(NWR_WARMUP_PRESS_MS, on_release_timer, self);
}

static uint32_t signal_value(const guint8 *data, gsize length) {
    uint32_t value = 0;
    gsize bytes = length > 4 ? 4 : length;
    for (gsize i = 0; i < bytes; ++i) {
        value |= ((uint32_t)data[i]) << (8 * i);
    }
    return value;
}

static void report_raw(WarmupService *self, gint32 id, uint32_t value) {
    switch (id) {
    case NWR_WARMUP_SIGNAL_COOLANT:
        g_message("raw coolant %u -> %d C", value,
                  (int)value - self->coolant_offset);
        break;
    case NWR_WARMUP_SIGNAL_OUTSIDE:
        g_message("raw outside %u -> %d C", value,
                  (int)(value >> NWR_WARMUP_OUTSIDE_SHIFT) -
                      NWR_WARMUP_OUTSIDE_OFFSET_C);
        break;
    case NWR_WARMUP_SIGNAL_RPM:
        g_message("raw engine speed %u", value);
        break;
    default:
        break;
    }
}

static void handle_signal(WarmupService *self, gint32 id, uint32_t value) {
    if (self->probe_only) {
        report_raw(self, id, value);
    }
    switch (id) {
    case NWR_WARMUP_SIGNAL_COOLANT:
        self->coolant_known = true;
        self->coolant_raw = value;
        break;
    case NWR_WARMUP_SIGNAL_OUTSIDE:
        self->outside_known = true;
        self->outside_raw = value;
        break;
    case NWR_WARMUP_SIGNAL_RPM:
        self->rpm_known = true;
        self->rpm_raw = value;
        break;
    default:
        break;
    }
}

static void parse_signal_array(WarmupService *self, GVariant *array) {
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
            GVariant *bytes = g_variant_get_child_value(record, 2);
            if (g_variant_is_of_type(bytes, G_VARIANT_TYPE("ay"))) {
                gsize length = 0;
                const guint8 *data = g_variant_get_fixed_array(bytes, &length, 1);
                if (data != NULL && length > 0) {
                    handle_signal(self, id, signal_value(data, length));
                }
            }
            g_variant_unref(bytes);
        }
        g_variant_unref(record);
    }
}

static GDBusMessage *on_peer_message(GDBusConnection *connection,
                                     GDBusMessage *message, gboolean incoming,
                                     gpointer user_data) {
    (void)connection;
    if (!incoming ||
        g_dbus_message_get_message_type(message) != G_DBUS_MESSAGE_TYPE_SIGNAL) {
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
    WarmupService *self = user_data;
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
    WarmupService *self = user_data;
    GError *error = NULL;
    GVariant *reply =
        g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), result, &error);
    if (reply != NULL) {
        g_variant_unref(reply);
    }
    if (error != NULL) {
        if (self->peer == G_DBUS_CONNECTION(source) &&
            !g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CLOSED)) {
            g_warning("registerFor failed: %s", error->message);
        }
        g_error_free(error);
    }
}

static void on_get_signals_done(GObject *source, GAsyncResult *result,
                                gpointer user_data) {
    WarmupService *self = user_data;
    GError *error = NULL;
    GVariant *reply =
        g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), result, &error);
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

static void schedule_connect_retry(WarmupService *self, uint64_t now_ms) {
    self->next_connect_ms = now_ms + self->reconnect_delay_ms;
    if (self->reconnect_delay_ms < NWR_WARMUP_RECONNECT_MAX_MS) {
        self->reconnect_delay_ms *= 2;
        if (self->reconnect_delay_ms > NWR_WARMUP_RECONNECT_MAX_MS) {
            self->reconnect_delay_ms = NWR_WARMUP_RECONNECT_MAX_MS;
        }
    }
}

static void on_peer_closed(GDBusConnection *connection,
                           gboolean remote_peer_vanished, GError *error,
                           gpointer user_data) {
    (void)error;
    WarmupService *self = user_data;
    if (self->peer != connection) {
        return;
    }
    uint64_t now_ms = monotonic_ms();
    g_message("SensorFramework connection closed%s",
              remote_peer_vanished ? " (remote peer vanished)" : "");
    self->peer = NULL;
    self->coolant_known = false;
    self->outside_known = false;
    self->rpm_known = false;
    if (!self->shutting_down) {
        schedule_connect_retry(self, now_ms);
        schedule_logic_timer(self, now_ms);
    }
    g_idle_add(unref_connection_idle, connection);
}

static void register_signals(WarmupService *self) {
    static const gint32 ids[] = {
        NWR_WARMUP_SIGNAL_COOLANT,
        NWR_WARMUP_SIGNAL_OUTSIDE,
        NWR_WARMUP_SIGNAL_RPM,
    };
    for (size_t i = 0; i < sizeof(ids) / sizeof(ids[0]); ++i) {
        g_dbus_connection_call(
            self->peer, kSensorBusName, kSensorPeerPath, kSensorPeerInterface,
            "registerFor", signal_ids_params(ids[i]), NULL,
            G_DBUS_CALL_FLAGS_NONE, NWR_WARMUP_CALL_TIMEOUT_MS, NULL,
            on_register_done, self);
        g_dbus_connection_call(
            self->peer, kSensorBusName, kSensorPeerPath, kSensorPeerInterface,
            "getSignals", signal_ids_params(ids[i]),
            G_VARIANT_TYPE("(a(iiay))"), G_DBUS_CALL_FLAGS_NONE,
            NWR_WARMUP_CALL_TIMEOUT_MS, NULL, on_get_signals_done, self);
    }
}

static void on_peer_connected(GObject *source, GAsyncResult *result,
                              gpointer user_data) {
    (void)source;
    WarmupService *self = user_data;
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
    if (self->shutting_down || !nwr_warmup_logic_wants_connection(&self->logic) ||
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
    self->reconnect_delay_ms = NWR_WARMUP_RECONNECT_MIN_MS;
    g_dbus_connection_add_filter(peer, on_peer_message, self, NULL);
    g_signal_connect(peer, "closed", G_CALLBACK(on_peer_closed), self);
    g_message("watching the engine and the climate");
    register_signals(self);
}

static void on_bus(GObject *source, GAsyncResult *result, gpointer user_data);

static void begin_connect(WarmupService *self) {
    if (self->connecting || self->peer != NULL || self->shutting_down) {
        return;
    }
    self->connecting = true;
    g_bus_get(self->bus_type, NULL, on_bus, self);
}

static void on_sock_address(GObject *source, GAsyncResult *result,
                            gpointer user_data) {
    WarmupService *self = user_data;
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
    if (!nwr_warmup_logic_wants_connection(&self->logic)) {
        g_free(address);
        self->connecting = false;
        return;
    }
    g_dbus_connection_new_for_address(
        address, G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT, NULL, NULL,
        on_peer_connected, self);
    g_free(address);
}

static void on_bus(GObject *source, GAsyncResult *result, gpointer user_data) {
    (void)source;
    WarmupService *self = user_data;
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
    if (!nwr_warmup_logic_wants_connection(&self->logic)) {
        g_object_unref(bus);
        self->connecting = false;
        return;
    }
    g_dbus_connection_call(
        bus, kSensorBusName, kSensorBusPath, kSensorBusInterface,
        "getSockAddress", NULL, G_VARIANT_TYPE("(s)"), G_DBUS_CALL_FLAGS_NONE,
        NWR_WARMUP_CALL_TIMEOUT_MS, NULL, on_sock_address, self);
    g_object_unref(bus);
}

/* --- climate reads (best effort) ---------------------------------------- */

static int climate_int(WarmupService *self, const char *method, bool *ok) {
    *ok = false;
    if (self->climate_bus == NULL) {
        return 0;
    }
    GError *error = NULL;
    GVariant *reply = g_dbus_connection_call_sync(
        self->climate_bus, kClimateBusName, self->climate_path,
        kClimateInterface, method, NULL, G_VARIANT_TYPE("(i)"),
        G_DBUS_CALL_FLAGS_NONE, 500, NULL, &error);
    if (reply != NULL) {
        gint32 value = 0;
        g_variant_get(reply, "(i)", &value);
        g_variant_unref(reply);
        *ok = true;
        return value;
    }
    g_clear_error(&error);
    /* Some getters answer with a string; take the leading integer. */
    reply = g_dbus_connection_call_sync(
        self->climate_bus, kClimateBusName, self->climate_path,
        kClimateInterface, method, NULL, G_VARIANT_TYPE("(s)"),
        G_DBUS_CALL_FLAGS_NONE, 500, NULL, &error);
    if (reply != NULL) {
        const char *text = NULL;
        g_variant_get(reply, "(&s)", &text);
        *ok = text != NULL && text[0] != '\0';
        int value = text != NULL ? atoi(text) : 0;
        g_variant_unref(reply);
        return value;
    }
    g_clear_error(&error);
    return 0;
}

static void read_climate(WarmupService *self) {
    if (self->climate_bus == NULL || self->climate_path == NULL) {
        return;
    }
    bool ok = false;
    int level = climate_int(self, "getClimAirFlowlevel", &ok);
    self->blower_known = ok;
    self->blower_level = ok ? level : 0;

    int recirc = climate_int(self, "getstClimairRecycling", &ok);
    self->recirc_known = ok;
    self->recirc_on = ok && recirc != 0;

    int setpoint = climate_int(self, "getClimTempvalueFrontleft", &ok);
    self->setpoint_known = ok && nwr_warmup_setpoint_plausible(setpoint);
    self->setpoint_c = setpoint;

    if (self->probe_only) {
        g_message("climate: blower %s%d, recirc %s, setpoint %s%d",
                  self->blower_known ? "" : "?", self->blower_level,
                  self->recirc_known ? (self->recirc_on ? "on" : "off") : "?",
                  self->setpoint_known ? "" : "?", self->setpoint_c);
    }
}

static void schedule_climate_read(WarmupService *self, uint64_t now_ms) {
    self->next_climate_read_ms = now_ms + NWR_WARMUP_CLIMATE_READ_MS;
}

/* --- the loop ----------------------------------------------------------- */

static void feed_logic(WarmupService *self) {
    bool running = self->rpm_known && self->rpm_raw > 0;
    nwr_warmup_logic_set_engine(&self->logic, running);

    int coolant = (int)self->coolant_raw - self->coolant_offset;
    bool coolant_ok = self->coolant_known &&
                      nwr_warmup_coolant_plausible(coolant);
    nwr_warmup_logic_set_coolant(&self->logic, coolant_ok, coolant);

    int outside = (int)(self->outside_raw >> NWR_WARMUP_OUTSIDE_SHIFT) -
                  NWR_WARMUP_OUTSIDE_OFFSET_C;
    bool outside_ok = self->outside_known &&
                      nwr_warmup_outside_plausible(outside);
    nwr_warmup_logic_set_outside(&self->logic, outside_ok, outside);

    nwr_warmup_logic_set_setpoint(&self->logic, self->setpoint_known,
                                  self->setpoint_c);
    nwr_warmup_logic_set_climate(&self->logic, self->blower_known,
                                 self->blower_level, self->recirc_known,
                                 self->recirc_on);
}

static void run_actions(WarmupService *self) {
    for (int i = 0; i < 4; ++i) {
        NwrWarmupAction action = nwr_warmup_logic_step(&self->logic,
                                                       monotonic_ms());
        if (action == NWR_WARMUP_ACTION_NONE) {
            break;
        }
        if (self->probe_only || self->peer == NULL) {
            continue;
        }
        switch (action) {
        case NWR_WARMUP_ACTION_OFF:
            g_message("pressing the climate OFF");
            press(self, NWR_WARMUP_SIGNAL_OFF);
            break;
        case NWR_WARMUP_ACTION_RECIRC:
            g_message("switching the air inlet to recirculation");
            press(self, NWR_WARMUP_SIGNAL_RECIRC);
            break;
        case NWR_WARMUP_ACTION_AUTO:
            g_message("switching the climate back to AUTO");
            press(self, NWR_WARMUP_SIGNAL_AUTO);
            break;
        default:
            break;
        }
    }
}

static void service_step(WarmupService *self) {
    uint64_t now_ms = monotonic_ms();

    if (now_ms >= self->next_climate_read_ms) {
        read_climate(self);
        schedule_climate_read(self, now_ms);
    }

    feed_logic(self);
    run_actions(self);

    bool wants = nwr_warmup_logic_wants_connection(&self->logic);
    if (!wants) {
        self->reconnect_delay_ms = NWR_WARMUP_RECONNECT_MIN_MS;
        self->next_connect_ms = now_ms;
        if (self->peer != NULL) {
            close_peer(self);
        }
    } else if (self->peer == NULL && !self->connecting &&
               now_ms >= self->next_connect_ms) {
        begin_connect(self);
    }

    schedule_logic_timer(self, now_ms);
}

static gboolean on_logic_timer(gpointer user_data) {
    WarmupService *self = user_data;
    self->logic_timer_id = 0;
    service_step(self);
    return G_SOURCE_REMOVE;
}

static void poll_setting(WarmupService *self) {
    bool found = false;
    bool enabled = nwr_state_read(self->session_path, self->default_path,
                                  NWR_STATE_KEY_WARMUP, &found);
    if (!found) {
        enabled = false;
    }
    if (enabled == self->setting_enabled) {
        return;
    }
    self->setting_enabled = enabled;
    g_message("Comfort warm-up setting is %s", enabled ? "on" : "off");
    nwr_warmup_logic_set_enabled(&self->logic, enabled);
    service_step(self);
}

static gboolean on_state_timer(gpointer user_data) {
    WarmupService *self = user_data;
    poll_setting(self);
    service_step(self);
    return G_SOURCE_CONTINUE;
}

static gboolean on_terminate(gpointer user_data) {
    WarmupService *self = user_data;
    self->shutting_down = true;
    if (self->state_timer_id != 0) {
        g_source_remove(self->state_timer_id);
        self->state_timer_id = 0;
    }
    if (self->logic_timer_id != 0) {
        g_source_remove(self->logic_timer_id);
        self->logic_timer_id = 0;
    }
    g_main_loop_quit(self->loop);
    return G_SOURCE_REMOVE;
}

static void print_usage(const char *program) {
    fprintf(stderr,
            "usage: %s [--session-dir DIR] [--default-dir DIR]\n"
            "          [--climate-path PATH] [--coolant-offset N]\n"
            "          [--session-bus] [--print] [--probe]\n",
            program);
}

int main(int argc, char **argv) {
    const char *session_dir = NWR_STATE_SESSION_DIR;
    const char *default_dir = NWR_STATE_DEFAULT_DIR;
    const char *climate_path = kClimateDefaultPath;
    int coolant_offset = NWR_WARMUP_COOLANT_OFFSET_C;
    bool use_session_bus = false;
    bool print_only = false;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--session-dir") == 0 && i + 1 < argc) {
            session_dir = argv[++i];
        } else if (strcmp(argv[i], "--default-dir") == 0 && i + 1 < argc) {
            default_dir = argv[++i];
        } else if (strcmp(argv[i], "--climate-path") == 0 && i + 1 < argc) {
            climate_path = argv[++i];
        } else if (strcmp(argv[i], "--coolant-offset") == 0 && i + 1 < argc) {
            char *end = NULL;
            long value = strtol(argv[++i], &end, 10);
            if (end == argv[i] || *end != '\0') {
                print_usage(argv[0]);
                return 2;
            }
            coolant_offset = (int)value;
        } else if (strcmp(argv[i], "--session-bus") == 0) {
            use_session_bus = true;
        } else if (strcmp(argv[i], "--print") == 0) {
            print_only = true;
        } else if (strcmp(argv[i], "--probe") == 0) {
            print_only = false;
        } else {
            print_usage(argv[0]);
            return 2;
        }
    }

    WarmupService service;
    memset(&service, 0, sizeof(service));
    service.bus_type = use_session_bus ? G_BUS_TYPE_SESSION : G_BUS_TYPE_SYSTEM;
    service.session_path =
        g_build_filename(session_dir, NWR_STATE_KEY_WARMUP, NULL);
    service.default_path =
        g_build_filename(default_dir, NWR_STATE_KEY_WARMUP, NULL);
    service.climate_path = g_strdup(climate_path);
    service.coolant_offset = coolant_offset;
    service.reconnect_delay_ms = NWR_WARMUP_RECONNECT_MIN_MS;
    service.probe_only = false;
    /* --probe is a development aid: it reads and prints and presses nothing. */
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--probe") == 0) {
            service.probe_only = true;
        }
    }

    if (print_only) {
        bool found = false;
        bool enabled = nwr_state_read(service.session_path,
                                      service.default_path,
                                      NWR_STATE_KEY_WARMUP, &found);
        if (!found) {
            enabled = false;
        }
        printf("warmup=%d\n", enabled ? 1 : 0);
        g_free(service.session_path);
        g_free(service.default_path);
        g_free(service.climate_path);
        return 0;
    }

    nwr_warmup_logic_init(&service.logic);
    service.next_connect_ms = monotonic_ms();
    service.next_climate_read_ms = 0;

    /* The climate reads are best effort; a bus that is not there is not
     * fatal. On the system bus the service is reachable; on a session bus it
     * usually is not. */
    GError *error = NULL;
    service.climate_bus = g_bus_get_sync(service.bus_type, NULL, &error);
    if (service.climate_bus == NULL) {
        g_message("no %s bus for the climate reads: %s",
                  use_session_bus ? "session" : "system",
                  error != NULL ? error->message : "unknown");
        g_clear_error(&error);
    }

    service.loop = g_main_loop_new(NULL, FALSE);
    g_unix_signal_add(SIGINT, on_terminate, &service);
    g_unix_signal_add(SIGTERM, on_terminate, &service);

    poll_setting(&service);
    service_step(&service);
    service.state_timer_id =
        g_timeout_add(NWR_WARMUP_STATE_POLL_MS, on_state_timer, &service);

    g_main_loop_run(service.loop);

    if (service.logic_timer_id != 0) {
        g_source_remove(service.logic_timer_id);
    }
    if (service.state_timer_id != 0) {
        g_source_remove(service.state_timer_id);
    }
    close_peer(&service);
    if (service.climate_bus != NULL) {
        g_object_unref(service.climate_bus);
    }
    g_main_loop_unref(service.loop);
    g_free(service.session_path);
    g_free(service.default_path);
    g_free(service.climate_path);
    return 0;
}
