// GLib D-Bus structs contain a signals field; include them before Qt keywords.
// clang-format off
#include <gio/gio.h>
// clang-format on
#include "adapter.h"
#include "desktop_settings.h"

#include <memory>

namespace Adapter {
struct SettingsKey {
  std::unique_ptr<GSettingsSchema, decltype(&g_settings_schema_unref)> schema{nullptr, g_settings_schema_unref};
  std::unique_ptr<GSettings, decltype(&g_object_unref)> settings{nullptr, g_object_unref};
  QByteArray member;
};

std::optional<SettingsKey> schemaKey(const QString& target) {
  const auto slash = target.indexOf('/');
  auto* source = g_settings_schema_source_get_default();
  if (slash < 1 || !source) return std::nullopt;
  SettingsKey key;
  key.schema.reset(g_settings_schema_source_lookup(source, target.left(slash).toUtf8().constData(), TRUE));
  key.member = target.mid(slash + 1).toUtf8();
  if (!key.schema || !g_settings_schema_has_key(key.schema.get(), key.member.constData())) return std::nullopt;
  key.settings.reset(g_settings_new_full(key.schema.get(), nullptr, nullptr));
  return key;
}

ReadResult getGSetting(const QString& target, bool* userSet) {
  const auto key = schemaKey(target);
  if (!key) return std::unexpected(ReadError::Unavailable);
  auto* settings = key->settings.get();
  const auto* member = key->member.constData();
  if (userSet) {
    const std::unique_ptr<GVariant, decltype(&g_variant_unref)> user(g_settings_get_user_value(settings, member),
                                                                     g_variant_unref);
    *userSet = user != nullptr;
  }
  const std::unique_ptr<gchar, decltype(&g_free)> value(g_settings_get_string(settings, member), g_free);
  return QString::fromUtf8(value.get());
}

bool setGSetting(const QString& target, const std::optional<QString>& value) {
  const auto key = schemaKey(target);
  if (!key || !g_settings_is_writable(key->settings.get(), key->member.constData())) return false;
  if (value) {
    if (!g_settings_set_string(key->settings.get(), key->member.constData(), value->toUtf8().constData())) return false;
  } else {
    g_settings_reset(key->settings.get(), key->member.constData());
  }
  g_settings_sync();
  bool present = false;
  const auto actual = getGSetting(target, &present);
  return actual && (value ? present && *actual == value : !present);
}

bool applyGSettings(const AdapterOptions& options, const Tier1Projection& projection, QJsonObject& entries,
                    QList<Output>& outputs, QList<Undo>& undo) {
  for (const auto& [target_value, projected] : projection.gsettings) {
    const QString target = QString::fromStdString(target_value);
    const QString desired = QString::fromStdString(projected);
    bool present = false;
    const auto result = getGSetting(target, &present);
    if (!result) {
      outputs.append(readFailure(target, result.error()));
      if (result.error() == ReadError::Unavailable) continue;
      return false;
    }
    const auto& current = *result;
    if (!options.replace() && manuallyChanged(entries.value(target).toObject(), current)) {
      outputs.append({.name = target, .status = "conflict", .mode = "live", .diagnostic = "custom setting preserved"});
      continue;
    }
    if (*current != desired && !setGSetting(target, desired)) {
      outputs.append({
          .name = target,
          .status = QStringLiteral("error"),
          .mode = QStringLiteral("live"),
          .diagnostic = QStringLiteral("writable GSettings output rejected the update"),
      });
      return false;
    }
    if (*current != desired) {
      undo.append(
          {.kind = Undo::Kind::GSettings, .target = target, .key = {}, .value = present ? current : std::nullopt});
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

  return true;
}

}  // namespace Adapter
