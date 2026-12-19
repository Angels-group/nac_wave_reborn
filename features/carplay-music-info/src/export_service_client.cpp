/*
 * export_service_client — the D-Bus call that puts the text on the cluster.
 *
 * The head unit's export service answers on the system bus as
 * com.contiautomotive.export, object /com/contiautomotive/export, interface
 * com.contiautomotive.export.IExportComponent, method
 *
 *     SendSignals(ESourceID, QList<Signal>)
 *
 * with the D-Bus signature "ia(iay)": a 32-bit source id and an array of
 * signals, each an int32 identifier plus a byte string. docs/DESIGN_NOTES.md
 * records how the signature was confirmed.
 *
 * Uses GLib's GDBus, which the target already has (libgio-2.0). The signal
 * list itself is built by cluster_media_export.*, which needs neither D-Bus
 * nor the target.
 */

#include "carplay_music_info.h"

#include <gio/gio.h>

#include "cluster_media_export.h"

namespace {

const char kBusName[] = "com.contiautomotive.export";
const char kObjectPath[] = "/com/contiautomotive/export";
const char kInterface[] = "com.contiautomotive.export.IExportComponent";
const char kMethod[] = "SendSignals";

}  // namespace

int carplay_music_info_send_basic_metadata(uint32_t source_id, const char* title,
                                           const char* album, const char* artist) {
  carplay_music_info::ExportSignal signals[3];
  const size_t count =
      carplay_music_info::BuildBasicMetadataSignals(title, album, artist, signals, 3);
  if (count == 0) return 1;

  // One signal: struct { int32 id; byte array value; } -> "(iay)".
  GVariantBuilder list;
  g_variant_builder_init(&list, G_VARIANT_TYPE("a(iay)"));
  for (size_t i = 0; i < count; ++i) {
    GVariantBuilder value;
    g_variant_builder_init(&value, G_VARIANT_TYPE("ay"));
    for (size_t b = 0; b < signals[i].size; ++b) {
      g_variant_builder_add(&value, "y", (guchar)signals[i].value[b]);
    }
    g_variant_builder_add(&list, "(i@ay)", (gint32)signals[i].id,
                          g_variant_builder_end(&value));
  }
  // Whole call: (source id, list of signals).
  GVariant* args = g_variant_new("(i@a(iay))", (gint32)source_id, g_variant_builder_end(&list));

  GError* error = nullptr;
  GDBusConnection* bus = g_bus_get_sync(G_BUS_TYPE_SYSTEM, nullptr, &error);
  if (bus == nullptr) {
    if (error != nullptr) g_error_free(error);
    return 2;
  }

  GVariant* reply = g_dbus_connection_call_sync(
      bus, kBusName, kObjectPath, kInterface, kMethod, args, nullptr,
      G_DBUS_CALL_FLAGS_NONE, -1, nullptr, &error);

  int rc = 0;
  if (reply == nullptr) {
    rc = 3;  // the call failed; `error` says why
  } else {
    g_variant_unref(reply);
  }
  if (error != nullptr) g_error_free(error);
  g_object_unref(bus);
  return rc;
}
