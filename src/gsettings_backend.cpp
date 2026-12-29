// GLib D-Bus structs contain a signals field; include them before Qt keywords.
// clang-format off
#include <gio/gio.h>
// clang-format on
#include "adapter.h"
#include "desktop_settings.h"

#include <memory>

namespace Adapter {
struct SettingsSchema {
  std::unique_ptr<GSettingsSchema, decltype(&g_settings_schema_unref)> schema{nullptr, g_settings_schema_unref};
  std::unique_ptr<GSettings, decltype(&g_object_unref)> settings{nullptr, g_object_unref};
};
struct SettingsKey {
  GSettings* settings;
  QByteArray member;
};

std::optional<SettingsKey> schemaKey(GSettingsBackend& backend, const QString& target) {
  const auto slash = target.indexOf('/');
  auto* source = g_settings_schema_source_get_default();
  if (slash < 1 || (source == nullptr)) {
    return std::nullopt;
  }
  const auto name = target.left(slash);
  auto& cached = backend.schemas[name];
  if (!cached) {
    cached = std::make_shared<SettingsSchema>();
    cached->schema.reset(g_settings_schema_source_lookup(source, name.toUtf8().constData(), TRUE));
    if (cached->schema && (g_settings_schema_get_path(cached->schema.get()) != nullptr)) {
      cached->settings.reset(g_settings_new_full(cached->schema.get(), nullptr, nullptr));
      g_settings_delay(cached->settings.get());
    }
  }
  const auto member = target.mid(slash + 1).toUtf8();
  if (!cached->settings || (g_settings_schema_has_key(cached->schema.get(), member.constData()) == 0)) {
    return std::nullopt;
  }
  const std::unique_ptr<GSettingsSchemaKey, decltype(&g_settings_schema_key_unref)> key(
      g_settings_schema_get_key(cached->schema.get(), member.constData()), g_settings_schema_key_unref);
  if (g_variant_type_equal(g_settings_schema_key_get_value_type(key.get()), G_VARIANT_TYPE_STRING) == 0) {
    return std::nullopt;
  }
  return SettingsKey{.settings = cached->settings.get(), .member = member};
}

// GLib can return schema defaults for an unreadable keyfile. Check that
// backend once before interpreting an absent user value as inheritance.
std::optional<ReadError> keyfileError() {
  if (qEnvironmentVariable("GSETTINGS_BACKEND") != "keyfile") {
    return std::nullopt;
  }
  const auto text = readText(configHome() + "/glib-2.0/settings/keyfile");
  if (!text) {
    return text.error();
  }
  if (!*text) {
    return std::nullopt;
  }
  const std::unique_ptr<GKeyFile, decltype(&g_key_file_unref)> file(g_key_file_new(), g_key_file_unref);
  const auto bytes = (*text)->toUtf8();
  if (g_key_file_load_from_data(file.get(), bytes.constData(), static_cast<gsize>(bytes.size()), G_KEY_FILE_NONE,
                                nullptr) == 0) {
    return ReadError::InvalidFormat;
  }
  return std::nullopt;
}

ReadResult GSettingsBackend::read(const QString& target, bool* userSet) {
  if (!checked) {
    error = keyfileError();
    checked = true;
  }
  if (error) {
    return std::unexpected(*error);
  }
  const auto key = schemaKey(*this, target);
  if (!key) {
    return std::unexpected(ReadError::Unavailable);
  }
  auto* settings = key->settings;
  const auto* member = key->member.constData();
  if (userSet != nullptr) {
    const std::unique_ptr<GVariant, decltype(&g_variant_unref)> user(g_settings_get_user_value(settings, member),
                                                                     g_variant_unref);
    *userSet = user != nullptr;
  }
  const std::unique_ptr<gchar, decltype(&g_free)> value(g_settings_get_string(settings, member), g_free);
  return QString::fromUtf8(value.get());
}

bool GSettingsBackend::stage(const QString& target, const std::optional<QString>& value) {
  const auto key = schemaKey(*this, target);
  if (!key || (g_settings_is_writable(key->settings, key->member.constData()) == 0)) {
    return false;
  }
  if (value) {
    if (g_settings_set_string(key->settings, key->member.constData(), value->toUtf8().constData()) == 0) {
      return false;
    }
  } else {
    g_settings_reset(key->settings, key->member.constData());
  }
  changes[target] = value;
  return true;
}

QStringList GSettingsBackend::commit() {
  if (changes.isEmpty()) {
    return {};
  }
  for (const auto& [name, schema] : schemas) {
    if (schema->settings && (g_settings_get_has_unapplied(schema->settings.get()) != 0)) {
      g_settings_apply(schema->settings.get());
    }
  }
  g_settings_sync();
  QStringList failures;
  for (auto it = changes.begin(); it != changes.end(); ++it) {
    bool present = false;
    const auto actual = read(it.key(), &present);
    if (!actual || present != it.value().has_value() || (present && *actual != it.value())) {
      failures.append(it.key());
    }
  }
  changes.clear();
  return failures;
}

bool commitGSettings(GSettingsBackend& backend, const QList<Undo>& planned, QList<Output>& outputs, QList<Undo>& undo) {
  const auto failures = backend.commit();
  for (const auto& item : planned) {
    if (failures.contains(item.target)) {
      outputs.append({
          .name = item.target,
          .status = "error",
          .mode = "live",
          .diagnostic = "GSettings write verification failed",
      });
      bool present = false;
      const auto actual = backend.read(item.target, &present);
      if (actual && (present ? *actual : SettingValue{}) == item.value) {
        continue;
      }
    }
    undo.append(item);
  }
  return failures.isEmpty();
}
bool applyGSettings(GSettingsBackend& backend, const AdapterOptions& options, const Tier1Projection& projection,
                    QJsonObject& entries, QList<Output>& outputs, QList<Undo>& undo) {
  QList<Undo> planned;
  for (const auto& [target_value, projected] : projection.gsettings) {
    const QString target = QString::fromStdString(target_value);
    const QString desired = QString::fromStdString(projected);
    bool present = false;
    const auto result = backend.read(target, &present);
    if (!result) {
      outputs.append(readFailure(target, result.error()));
      if (result.error() == ReadError::Unavailable) {
        continue;
      }
      return false;
    }
    const auto& current = *result;
    if (!options.replace() && manuallyChanged(entries.value(target).toObject(), current)) {
      outputs.append({.name = target, .status = "conflict", .mode = "live", .diagnostic = "custom setting preserved"});
      continue;
    }
    if (*current != desired && !backend.stage(target, desired)) {
      outputs.append({
          .name = target,
          .status = QStringLiteral("error"),
          .mode = QStringLiteral("live"),
          .diagnostic = QStringLiteral("writable GSettings output rejected the update"),
      });
      return false;
    }
    if (*current != desired) {
      planned.append({
          .kind = Undo::Kind::GSettings,
          .target = target,
          .key = {},
          .value = present ? current : std::nullopt,
          .written = desired,
      });
    }
    const QJsonObject old = entries.value(target).toObject();
    auto entry = stateEntry(baseline(options, old, current), desired, QStringLiteral("gsettings"), target);
    entry["original_user_set"] =
        old.isEmpty() || manuallyChanged(old, current) ? present : old["original_user_set"].toBool(true);
    entries[target] = entry;
    outputs.append({
        .name = target,
        .status = *current == desired ? QStringLiteral("unchanged") : QStringLiteral("applied"),
        .mode = QStringLiteral("live"),
        .diagnostic = {},
    });
  }
  return commitGSettings(backend, planned, outputs, undo);
}

}  // namespace Adapter
