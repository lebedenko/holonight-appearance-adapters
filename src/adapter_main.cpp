// GLib D-Bus structs contain a signals field; include them before Qt keywords.
// clang-format off
#include <gio/gio.h>
// clang-format on

#include "holonight/appearance.h"
#include "holonight/appearance_contract.h"
#include "holonight/qt_bridge.h"
#include "holonight/tier1_projection.h"
#include "labwc_theme.h"
#include "semanticappearance.h"

#include <QCoreApplication>
#include <QDir>
#include <QDomDocument>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QProcess>
#include <QRegularExpression>
#include <QSaveFile>
#include <QTemporaryDir>

#include <csignal>
#include <holonight/config/appearance.h>
#include <holonight/config/appearance_document.h>
#include <holonight/config/shortcuts.h>
#include <holonight/config/store.h>
#include <holonight_system/compositor/KeyboardShortcuts.h>
#include <ranges>
#include <unistd.h>

#ifdef HOLONIGHT_HAVE_KCONFIG
#include <KConfig>
#include <KConfigGroup>
#include <KConfigGui>
#endif

#include <cstdint>
#include <expected>
#include <filesystem>
#include <limits>
#include <optional>

namespace {

using Holonight::Adapters::Snapshot;
using Holonight::Adapters::Tier1Projection;

constexpr int kProtocolVersion = 1;

struct Output {
  QString name;
  QString status;
  QString mode;
  QString diagnostic;
};

struct Undo {
  enum class Kind : std::uint8_t { Gtk, GSettings, Kde, File, LabwcFont, LabwcOverride } kind;
  QString target;
  QString key;
  std::optional<QString> value;
};

QString configHome() {
  const QString value = qEnvironmentVariable("XDG_CONFIG_HOME");
  return value.isEmpty() ? QDir::homePath() + QStringLiteral("/.config") : value;
}

QString statePath() {
  QString value = qEnvironmentVariable("XDG_STATE_HOME");
  if (value.isEmpty()) {
    value = QDir::homePath() + QStringLiteral("/.local/state");
  }
  return value + QStringLiteral("/holonight/appearance-adapters.json");
}

QJsonObject outputJson(const Output& output) {
  QJsonObject value{
      {QStringLiteral("name"), output.name},
      {QStringLiteral("status"), output.status},
      {QStringLiteral("apply_mode"), output.mode},
  };
  if (!output.diagnostic.isEmpty()) {
    value[QStringLiteral("diagnostic")] = output.diagnostic;
  }
  return value;
}

struct ReplacementPolicy {
  bool replace = false;
  QString backup_location;
};
ReplacementPolicy& replacementPolicy() {
  static ReplacementPolicy policy;
  return policy;
}

int respond(QString operation, const QList<Output>& outputs, bool hard_error = false,
            const QJsonObject& titlebar = {}) {
  bool degraded = false;
  QJsonArray encoded;
  for (const Output& output : outputs) {
    encoded.append(outputJson(output));
    degraded = degraded || output.status == QStringLiteral("unavailable") ||
               output.status == QStringLiteral("delegated") || output.status == QStringLiteral("application-owned") ||
               output.status == QStringLiteral("conflict");
  }
  QString result = QStringLiteral("success");
  if (hard_error) {
    degraded = false;
    result = QStringLiteral("error");
  } else if (degraded) {
    result = QStringLiteral("degraded");
  }
  QJsonObject root{
      {QStringLiteral("protocol_version"), kProtocolVersion},
      {QStringLiteral("operation"), operation},
      {QStringLiteral("result"), result},
      {QStringLiteral("success"), !hard_error},
      {QStringLiteral("degraded"), degraded},
      {QStringLiteral("outputs"), encoded},
      {QStringLiteral("capabilities"),
       QJsonArray{"replace-policy", "labwc-titlebar", "labwc-managed-appearance", "labwc-shortcuts"}},
      {QStringLiteral("backup_location"), replacementPolicy().backup_location},
  };
  if (!titlebar.isEmpty()) root.insert("titlebar", titlebar);
  QFile standard_output;
  if (!standard_output.open(stdout, QIODevice::WriteOnly)) {
    return 1;
  }
  standard_output.write(QJsonDocument(root).toJson(QJsonDocument::Compact));
  standard_output.write("\n");
  return hard_error ? 1 : 0;
}

enum class ReadError : std::uint8_t { Unavailable, PermissionDenied, InvalidFormat, IoFailure };
using SettingValue = std::optional<QString>;
using ReadResult = std::expected<SettingValue, ReadError>;

Output readFailure(const QString& name, ReadError error) {
  QString reason;
  switch (error) {
    case ReadError::Unavailable:
      reason = "backend, schema or key unavailable";
      break;
    case ReadError::PermissionDenied:
      reason = "permission denied";
      break;
    case ReadError::InvalidFormat:
      reason = "invalid configuration format";
      break;
    case ReadError::IoFailure:
      reason = "configuration I/O failure";
      break;
  }
  return {name, error == ReadError::Unavailable ? "unavailable" : "error", "live", reason};
}

[[nodiscard]] ReadResult readText(const QString& path) {
  std::error_code error;
  const auto status = std::filesystem::status(path.toStdString(), error);
  if (error == std::errc::no_such_file_or_directory && !QFileInfo(path).isSymLink()) return std::nullopt;
  if (error == std::errc::permission_denied) return std::unexpected(ReadError::PermissionDenied);
  if (error || !std::filesystem::is_regular_file(status)) return std::unexpected(ReadError::IoFailure);
  QFile file(path);
  if (!file.open(QIODevice::ReadOnly))
    return std::unexpected(file.error() == QFileDevice::PermissionsError ? ReadError::PermissionDenied
                                                                         : ReadError::IoFailure);
  const auto bytes = file.readAll();
  if (file.error() != QFileDevice::NoError) return std::unexpected(ReadError::IoFailure);
  if (!bytes.isValidUtf8() || bytes.contains(char{})) return std::unexpected(ReadError::InvalidFormat);
  return QString::fromUtf8(bytes);
}

std::optional<QJsonObject> readJsonObject(const QString& path) {
  const auto text = readText(path);
  if (!text) return std::nullopt;
  if (!*text) return QJsonObject{};
  QJsonParseError error;
  const QJsonDocument document = QJsonDocument::fromJson((*text)->toUtf8(), &error);
  if (error.error != QJsonParseError::NoError || !document.isObject()) {
    return std::nullopt;
  }
  return document.object();
}

bool writeJsonObject(const QString& path, const QJsonObject& object) {
  if (!QDir().mkpath(QFileInfo(path).absolutePath())) {
    return false;
  }
  QSaveFile file(path);
  if (!file.open(QIODevice::WriteOnly)) {
    return false;
  }
  if (file.write(QJsonDocument(object).toJson(QJsonDocument::Compact)) < 0) {
    return false;
  }
  return file.commit();
}

ReadResult iniValue(const QString& path, const QString& key) {
  const auto text = readText(path);
  if (!text || !*text) return text;
  bool settings = false;
  for (const auto& line : (*text)->split('\n')) {
    if (line.trimmed().startsWith('[') && !line.trimmed().endsWith(']'))
      return std::unexpected(ReadError::InvalidFormat);
    const QString trimmed = line.trimmed();
    if (trimmed.startsWith(u'[') && trimmed.endsWith(u']')) {
      settings = trimmed == QStringLiteral("[Settings]");
    } else if (settings) {
      const qsizetype equals = line.indexOf(u'=');
      if (equals >= 0 && line.left(equals).trimmed() == key) {
        return line.mid(equals + 1).trimmed();
      }
    }
  }
  return std::nullopt;
}

bool setIniValue(const QString& path, const QString& key, const std::optional<QString>& value) {  // NOLINT
  QFile input(path);
  QByteArray contents;
  QFileDevice::Permissions permissions{};
  if (input.exists()) {
    permissions = input.permissions();
    if (!input.open(QIODevice::ReadOnly)) {
      return false;
    }
    contents = input.readAll();
  }
  QList<QByteArray> lines = contents.split('\n');
  bool settings = false;
  bool section_found = false;
  bool changed = false;
  bool key_found = false;
  qsizetype insert_at = lines.size();
  for (qsizetype index = 0; index < lines.size(); ++index) {
    const QString line = QString::fromUtf8(lines[index]);
    const QString trimmed = line.trimmed();
    if (trimmed.startsWith(u'[') && trimmed.endsWith(u']')) {
      if (settings && insert_at == lines.size()) {
        insert_at = index;
      }
      settings = trimmed == QStringLiteral("[Settings]");
      section_found = section_found || settings;
      continue;
    }
    if (!settings) {
      continue;
    }
    const qsizetype equals = line.indexOf(u'=');
    if (equals < 0 || line.left(equals).trimmed() != key) {
      continue;
    }
    key_found = true;
    if (value) {
      const QByteArray replacement = (key + u'=' + *value).toUtf8();
      changed = lines[index] != replacement;
      lines[index] = replacement;
    } else {
      lines.removeAt(index);
      changed = true;
    }
    break;
  }
  if (!key_found && value) {
    if (!section_found) {
      if (!lines.isEmpty() && !lines.last().isEmpty()) {
        lines.append(QByteArray{});
      }
      lines.append("[Settings]");
      insert_at = lines.size();
    }
    lines.insert(insert_at, (key + u'=' + *value).toUtf8());
    changed = true;
  }
  if (!changed) {
    return true;
  }
  if (!QDir().mkpath(QFileInfo(path).absolutePath())) {
    return false;
  }
  QSaveFile output(path);
  if (!output.open(QIODevice::WriteOnly)) {
    return false;
  }
  if (permissions != QFileDevice::Permissions{}) {
    output.setPermissions(permissions);
  }
  QByteArray updated = lines.join('\n');
  if (!updated.endsWith('\n')) {
    updated.append('\n');
  }
  if (output.write(updated) != updated.size()) {
    return false;
  }
  return output.commit();
}

bool kdeFontKey(const QString& key) { return key == QStringLiteral("font") || key == QStringLiteral("fixed"); }

QString kdeGroup(const QString& key) {
  const qsizetype slash = key.indexOf(u'/');
  return key.left(slash);
}

QString kdeMember(const QString& key) { return key.mid(key.indexOf(u'/') + 1); }

QFont projectedFont(const Snapshot& snapshot, bool fixed) {
  QFont font(QString::fromStdString(fixed ? snapshot.monospace_font_family : snapshot.ui_font_family));
  font.setPointSize(fixed ? snapshot.monospace_font_point_size : snapshot.ui_font_point_size);
  return font;
}

ReadResult kdeValue(const QString& path, const QString& key) {  // NOLINT
#ifdef HOLONIGHT_HAVE_KCONFIG
  const auto text = readText(path);
  if (!text || !*text) return text;
  for (const auto& line : (*text)->split('\n')) {
    if (line.trimmed().startsWith('[') && !line.trimmed().endsWith(']'))
      return std::unexpected(ReadError::InvalidFormat);
  }
  KConfig config(path, KConfig::SimpleConfig);
  KConfigGroup group(&config, kdeGroup(key));
  const QString member = kdeMember(key);
  if (!group.hasKey(member)) {
    return std::nullopt;
  }
  if (kdeFontKey(member)) {
    return group.readEntry(member, QFont()).toString();
  }
  return group.readEntry(member, QString());
#else
  Q_UNUSED(path)
  Q_UNUSED(key)
  return std::unexpected(ReadError::Unavailable);
#endif
}

bool setKdeValue(const QString& path, const QString& key, const std::optional<QString>& value) {  // NOLINT
#ifdef HOLONIGHT_HAVE_KCONFIG
  if (!QDir().mkpath(QFileInfo(path).absolutePath())) {
    return false;
  }
  KConfig config(path, KConfig::SimpleConfig);
  KConfigGroup group(&config, kdeGroup(key));
  const QString member = kdeMember(key);
  if (group.isEntryImmutable(member)) {
    return false;
  }
  if (!value) {
    group.deleteEntry(member, KConfigBase::Notify);
  } else if (kdeFontKey(member)) {
    QFont font;
    if (!font.fromString(*value)) {
      return false;
    }
    group.writeEntry(member, font, KConfigBase::Notify);
  } else {
    group.writeEntry(member, *value, KConfigBase::Notify);
  }
  return config.sync();
#else
  Q_UNUSED(path)
  Q_UNUSED(key)
  Q_UNUSED(value)
  return false;
#endif
}

std::map<QString, QString> kdeProjection(const Snapshot& snapshot) {
  return {
      {QStringLiteral("General/ColorScheme"), QString::fromStdString(snapshot.scheme_id)},
      {QStringLiteral("General/font"), projectedFont(snapshot, false).toString()},
      {QStringLiteral("General/fixed"), projectedFont(snapshot, true).toString()},
      {QStringLiteral("Icons/Theme"), QString::fromStdString(snapshot.icon_theme)},
      {QStringLiteral("Mouse/cursorTheme"), QString::fromStdString(snapshot.cursor_theme)},
  };
}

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

ReadResult getGSetting(const QString& target, bool* userSet = nullptr) {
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

struct CanonicalInput {
  HoloNight::Config::DocumentSnapshot document;
  std::filesystem::path target;
  Holonight::ResolvedAppearance appearance;
};
bool canonicalCurrent(const QString& path, const CanonicalInput& input) {
  const auto target = HoloNight::Config::resolveDocumentTarget(path.toStdString());
  if (!target || *target.value != input.target) {
    return false;
  }
  const auto current = HoloNight::Config::readDocument(input.target);
  return current && current.value->revision == input.document.revision;
}
std::optional<Snapshot> loadSnapshot(const QString& path, QString* diagnostic, CanonicalInput* input = nullptr) {
  const auto target = HoloNight::Config::resolveDocumentTarget(path.toStdString());
  if (!target) {
    *diagnostic = QStringLiteral("canonical appearance path is unavailable");
    return std::nullopt;
  }
  const auto loaded = HoloNight::Config::readAppearanceDocument(*target.value);
  if (!loaded) {
    *diagnostic = QStringLiteral("canonical appearance is invalid");
    return std::nullopt;
  }
  const auto resolved = Holonight::resolveAppearance(loaded.value.value().appearance);  // NOLINT
  if (!resolved) {
    *diagnostic = QStringLiteral("canonical appearance cannot be resolved");
    return std::nullopt;
  }
  // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
  const QByteArray wire = Holonight::Adapters::serializeSemanticAppearance(
      Holonight::resolveSemanticAppearance(resolved.value.value()));  // NOLINT
  const auto parsed = Holonight::Adapters::parseSemanticAppearance(wire.toStdString());
  if (!parsed) {
    *diagnostic = QStringLiteral("semantic appearance v1 validation failed");
    return std::nullopt;
  }
  if (input != nullptr) {
    *input = {.document = loaded.value->snapshot, .target = *target.value, .appearance = *resolved.value};
    if (!canonicalCurrent(path, *input)) {
      *diagnostic = QStringLiteral("canonical appearance changed while loading");
      return std::nullopt;
    }
  }
  return parsed.value;
}

QJsonObject stateEntry(const std::optional<QString>& original, const QString& last, const QString& kind,
                       const QString& target, const QString& key = {}) {  // NOLINT
  QJsonObject entry{{QStringLiteral("last"), last}, {QStringLiteral("kind"), kind}, {QStringLiteral("target"), target}};
  entry[QStringLiteral("original")] = original ? QJsonValue(*original) : QJsonValue(QJsonValue::Null);
  if (!key.isEmpty()) {
    entry[QStringLiteral("key")] = key;
  }
  return entry;
}

std::optional<QString> originalValue(const QJsonObject& old, const std::optional<QString>& current) {
  if (!old.isEmpty() && old.contains(QStringLiteral("original"))) {
    const QJsonValue value = old.value(QStringLiteral("original"));
    return value.isNull() ? std::nullopt : std::optional<QString>(value.toString());
  }
  return current;
}

bool manuallyChanged(const QJsonObject& old, const std::optional<QString>& current) {
  return !old.isEmpty() && current != std::optional<QString>(old["last"].toString());
}
std::optional<QString> baseline(const QJsonObject& old, const std::optional<QString>& current) {
  return replacementPolicy().replace && manuallyChanged(old, current) ? current : originalValue(old, current);
}

#include "labwc_adapter.inc"

[[nodiscard]] bool restoreOne(const Undo& item) {
  switch (item.kind) {
    case Undo::Kind::File:
      return setFileValue(item.target, item.value);
    case Undo::Kind::LabwcOverride:
      return setOverrideValue(item.target, item.value);
    case Undo::Kind::LabwcFont:
      return setLabwcFontValue(item.target, item.key, item.value);
    case Undo::Kind::Gtk:
      return setIniValue(item.target, item.key, item.value);
    case Undo::Kind::Kde:
      return setKdeValue(item.target, item.key, item.value);
    case Undo::Kind::GSettings:
      return setGSetting(item.target, item.value);
  }
  return false;
}

[[nodiscard]] QList<Undo> restoreUndo(const QList<Undo>& undo) {
  QList<Undo> failed;
  for (const auto& item : std::views::reverse(undo)) {
    if (!restoreOne(item)) failed.append(item);
  }
  return failed;
}

struct Transaction {
  const QString& operation;
  const QJsonObject& previous;
  const QJsonObject& pending;
  QList<Output>& outputs;
  QList<Undo> undo{};
  bool existed = QFileInfo::exists(statePath());
  bool published = false;

  [[nodiscard]] int abort(bool reload = false) {
    const auto failed = restoreUndo(undo);
    auto retry = previous["entries"].toObject();
    for (const auto& item : failed) {
      outputs.append({"rollback/" + item.target + "/" + item.key, "error", "live", "failed to restore previous value"});
      for (auto it = pending.begin(); it != pending.end(); ++it) {
        auto entry = it.value().toObject();
        if (entry["target"].toString() == item.target && entry["key"].toString() == item.key) {
          entry.remove("transaction");
          retry[it.key()] = entry;
        }
      }
    }
    auto state = previous;
    if (retry != previous["entries"].toObject()) {
      state["entries"] = retry;
      state["protocol_version"] = kProtocolVersion;
      state["backup_location"] = replacementPolicy().backup_location;
    }
    const bool saved = state != previous ? writeJsonObject(statePath(), state)
                                         : !published || (existed ? writeJsonObject(statePath(), previous)
                                                                  : QFile::remove(statePath()));
    if (!saved) outputs.append({"state", "error", "live", "failed to persist rollback ownership"});
    bool complete = failed.isEmpty() && saved;
    if (complete && !finishLabwcRecovery()) {
      outputs.append({"labwc/recovery", "error", "live", "rollback cleanup incomplete; journal retained"});
      complete = false;
    }
    if (reload)
      outputs.append({"labwc/rollback", complete ? "restored" : "error", "live",
                      complete ? "Reload failed. Restored the previous projection."
                               : "Reload failed and rollback is incomplete."});
    return respond(operation, outputs, true);
  }
  [[nodiscard]] int sourceChanged() {
    outputs.append(
        {"canonical", "error", "live", "appearance changed during application; the external document was preserved"});
    return abort();
  }
};

bool applyGSettings(const Tier1Projection& projection, QJsonObject& entries, QList<Output>& outputs,
                    QList<Undo>& undo) {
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
    if (!replacementPolicy().replace && manuallyChanged(entries.value(target).toObject(), current)) {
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
    auto entry = stateEntry(baseline(old, current), desired, QStringLiteral("gsettings"), target);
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

bool applyGtkSettings(const Tier1Projection& projection, QJsonObject& entries, QList<Output>& outputs,
                      QList<Undo>& undo) {
  const QList<std::pair<QString, const std::map<std::string, std::string>*>> gtk{
      {configHome() + QStringLiteral("/gtk-3.0/settings.ini"), &projection.gtk3_settings},
      {configHome() + QStringLiteral("/gtk-4.0/settings.ini"), &projection.gtk4_settings},
  };
  for (const auto& [path, values] : gtk) {
    const QString major = path.contains(QStringLiteral("gtk-3.0")) ? QStringLiteral("gtk3") : QStringLiteral("gtk4");
    for (const auto& [key_value, projected] : *values) {
      const QString key = QString::fromStdString(key_value);
      const QString desired = QString::fromStdString(projected);
      const auto result = iniValue(path, key);
      if (!result) {
        outputs.append(readFailure(major + '/' + key, result.error()));
        if (result.error() == ReadError::Unavailable) continue;

        return false;
      }
      const auto& current = *result;

      if (!replacementPolicy().replace && manuallyChanged(entries.value(major + u'/' + key).toObject(), current)) {
        outputs.append({
            .name = major + u'/' + key,
            .status = "conflict",
            .mode = "live",
            .diagnostic = "custom setting preserved",
        });
        continue;
      }
      if (!setIniValue(path, key, desired)) {
        outputs.append({
            .name = major + u'/' + key,
            .status = QStringLiteral("error"),
            .mode = QStringLiteral("relaunch"),
            .diagnostic = QStringLiteral("GTK settings file could not be updated atomically"),
        });
        return false;
      }
      if (current != std::optional<QString>(desired)) {
        undo.append({.kind = Undo::Kind::Gtk, .target = path, .key = key, .value = current});
      }
      const QString output_id = major + u'/' + key;
      const QJsonObject old = entries.value(output_id).toObject();
      entries[output_id] = stateEntry(baseline(old, current), desired, QStringLiteral("gtk"), path, key);
      outputs.append({
          .name = output_id,
          .status =
              current == std::optional<QString>(desired) ? QStringLiteral("unchanged") : QStringLiteral("applied"),
          .mode = QStringLiteral("relaunch"),
          .diagnostic = {},
      });
    }
  }

  return true;
}

bool applyKdeSettings(const Snapshot& snapshot, QJsonObject& entries, QList<Output>& outputs, QList<Undo>& undo) {
#ifdef HOLONIGHT_HAVE_KCONFIG
  const QString kde_path = configHome() + QStringLiteral("/kdeglobals");
  for (const auto& [key, desired] : kdeProjection(snapshot)) {
    const QString output_id = QStringLiteral("kde/") + key;
    const auto result = kdeValue(kde_path, key);
    if (!result) {
      outputs.append(readFailure(output_id, result.error()));
      if (result.error() == ReadError::Unavailable) continue;
      return false;
    }
    const auto& current = *result;

    if (!replacementPolicy().replace && manuallyChanged(entries.value(output_id).toObject(), current)) {
      outputs.append(
          {.name = output_id, .status = "conflict", .mode = "live", .diagnostic = "custom setting preserved"});
      continue;
    }
    if (current != std::optional<QString>(desired) && !setKdeValue(kde_path, key, desired)) {
      outputs.append({
          .name = output_id,
          .status = QStringLiteral("error"),
          .mode = QStringLiteral("relaunch"),
          .diagnostic = QStringLiteral("KDE configuration could not be updated"),
      });
      return false;
    }
    if (current != std::optional<QString>(desired)) {
      undo.append({.kind = Undo::Kind::Kde, .target = kde_path, .key = key, .value = current});
    }
    const QJsonObject old = entries.value(output_id).toObject();
    entries[output_id] = stateEntry(baseline(old, current), desired, QStringLiteral("kde"), kde_path, key);
    outputs.append({
        .name = output_id,
        .status = current == std::optional<QString>(desired) ? QStringLiteral("unchanged") : QStringLiteral("applied"),
        .mode = QStringLiteral("relaunch"),
        .diagnostic = {},
    });
  }
#else
  outputs.append({
      .name = QStringLiteral("kde"),
      .status = QStringLiteral("unavailable"),
      .mode = QStringLiteral("relaunch"),
      .diagnostic = QStringLiteral("KDE ConfigCore dependency was unavailable at build time"),
  });
#endif
  return true;
}

std::optional<int> prepareReplacementBackup(const Tier1Projection& projection, const CanonicalInput& input) {
  QTemporaryDir backup(QFileInfo(statePath()).absolutePath() + "/appearance-backup-XXXXXX");
  if (!backup.isValid()) {
    return respond("apply",
                   {
                       {
                           .name = "backup",
                           .status = "error",
                           .mode = "live",
                           .diagnostic = "Appearance backup failed; no replacement was performed",
                       },
                   },
                   true);
  }
  backup.setAutoRemove(false);
  replacementPolicy().backup_location = backup.path();
  QJsonObject manifest;
  QJsonObject settings, presence;
  for (const auto& [target, value] : projection.gsettings) {
    bool present = false;
    const auto current = getGSetting(QString::fromStdString(target), &present);
    presence[QString::fromStdString(target)] = present;
    settings[QString::fromStdString(target)] =
        current && *current ? QJsonValue(**current) : QJsonValue(QJsonValue::Null);
  }
  if (!writeJsonObject(backup.path() + "/gsettings.json", settings) ||
      !writeJsonObject(backup.path() + "/gsettings-presence.json", presence)) {
    return respond("apply",
                   {
                       {
                           .name = "backup",
                           .status = "error",
                           .mode = "live",
                           .diagnostic = "Appearance backup failed; no replacement was performed",
                       },
                   },
                   true);
  }
  QStringList paths{
      statePath(),
      configHome() + "/gtk-3.0/settings.ini",
      configHome() + "/gtk-4.0/settings.ini",
      configHome() + "/kdeglobals",
  };
  if (!managedLabwc() && !labwcUsesPackagedConfig()) {
    paths.append(labwcDirectory() + "/rc.xml");
    paths.append(labwcDirectory() + "/themerc-override");
  }
  const auto generated = labwcExpected(input.appearance);
  for (auto it = generated.begin(); it != generated.end(); ++it) {
    if (it.key().startsWith("labwc/file/")) {
      paths.append(labwcThemeDirectory() + '/' + it.key().mid(11));
    }
  }
  const auto assets = QDir(labwcThemeDirectory()).entryInfoList(QDir::Files | QDir::Hidden);
  for (const auto& asset : assets) {
    paths.append(asset.filePath());
  }
  paths.removeDuplicates();
  int index = 0;
  for (const auto& path : paths) {
    const QString name = QString::number(index++);
    if (QFileInfo(path).isSymLink()) {
      return respond("apply",
                     {
                         {
                             .name = "backup",
                             .status = "error",
                             .mode = "live",
                             .diagnostic = "Appearance backup failed; no replacement was performed",
                         },
                     },
                     true);
    }
    const bool exists = QFileInfo::exists(path);
    manifest[path] = exists ? QJsonValue(name) : QJsonValue(QJsonValue::Null);
    if (exists && !QFile::copy(path, backup.path() + '/' + name)) {
      return respond("apply",
                     {
                         {
                             .name = "backup",
                             .status = "error",
                             .mode = "live",
                             .diagnostic = "Appearance backup failed; no replacement was performed",
                         },
                     },
                     true);
    }
  }
  if (!writeJsonObject(backup.path() + "/manifest.json", manifest)) {
    return respond("apply",
                   {
                       {
                           .name = "backup",
                           .status = "error",
                           .mode = "live",
                           .diagnostic = "Appearance backup failed; no replacement was performed",
                       },
                   },
                   true);
  }
  return std::nullopt;
}

int apply(const QString& appearance, const QString& operation) {
  const bool render = operation == "labwc-render";
  if (render && (!managedLabwc() || effectiveLabwcPath() == "native"))
    return respond(operation, {{"labwc/config", "error", "live", "managed session path required"}}, true);
  QString diagnostic;
  CanonicalInput input;
  const auto snapshot = loadSnapshot(appearance, &diagnostic, &input);
  if (!snapshot) {
    return respond(operation,
                   {
                       {
                           .name = QStringLiteral("canonical"),
                           .status = QStringLiteral("error"),
                           .mode = QStringLiteral("live"),
                           .diagnostic = diagnostic,
                       },
                   },
                   true);
  }
  const Tier1Projection projection = Holonight::Adapters::projectTier1(*snapshot);
  const auto state_document = readJsonObject(statePath());
  if (!state_document) {
    return respond(operation,
                   {
                       {
                           .name = QStringLiteral("state"),
                           .status = QStringLiteral("error"),
                           .mode = QStringLiteral("live"),
                           .diagnostic = QStringLiteral("state is corrupt or unreadable"),
                       },
                   },
                   true);
  }

  QJsonObject state = *state_document;
  QJsonObject entries = state.value(QStringLiteral("entries")).toObject();
  QList<Output> outputs;
  Transaction transaction{operation, *state_document, entries, outputs};
  auto& undo = transaction.undo;
  for (auto it = entries.begin(); it != entries.end();) {
    if (!it.value().isObject() || it.value().toObject().isEmpty()) {
      it = entries.erase(it);
    } else {
      ++it;
    }
  }
  if (replacementPolicy().replace) {
    if (const auto error = prepareReplacementBackup(projection, input)) {
      return *error;
    }
  }

  if (!render && !applyGSettings(projection, entries, outputs, undo)) {
    return transaction.abort();
  }

  if (!render && !applyGtkSettings(projection, entries, outputs, undo)) {
    return transaction.abort();
  }

  if (!render && !applyKdeSettings(*snapshot, entries, outputs, undo)) {
    return transaction.abort();
  }
  if (!applyLabwc(input.appearance, entries, outputs, undo)) {
    outputs.append({
        .name = "labwc/theme",
        .status = "error",
        .mode = "live",
        .diagnostic = "labwc update failed",
    });
    return transaction.abort();
  }
  if (!canonicalCurrent(appearance, input)) {
    return transaction.sourceChanged();
  }
  state[QStringLiteral("protocol_version")] = kProtocolVersion;
  state[QStringLiteral("entries")] = entries;
  if (replacementPolicy().replace) {
    state["backup_location"] = replacementPolicy().backup_location;
  }
  if ((!render || state != *state_document) && !writeJsonObject(statePath(), state)) {
    outputs.append({
        .name = QStringLiteral("state"),
        .status = QStringLiteral("error"),
        .mode = QStringLiteral("live"),
        .diagnostic = QStringLiteral("adapter state could not be stored atomically"),
    });
    return transaction.abort();
  }
  transaction.published = !render || state != *state_document;
  if (!canonicalCurrent(appearance, input)) {
    return transaction.sourceChanged();
  }
  const bool requireReload = render && QCoreApplication::arguments().contains("--require-reload");
  bool reloaded = false;
  if (requireReload || (render && QCoreApplication::arguments().contains("--reload-native"))) {
    outputs.append({"labwc/native", "applied", "live", {}});
    reloaded = reloadLabwc(outputs);
  } else if (std::ranges::any_of(undo, [](const Undo& item) {
               return item.kind == Undo::Kind::File || item.kind == Undo::Kind::LabwcFont ||
                      item.kind == Undo::Kind::LabwcOverride;
             })) {
    if (!render || qEnvironmentVariableIsSet("LABWC_PID")) reloadLabwc(outputs);
  }
  if (requireReload && !reloaded) return transaction.abort(true);
  if (!canonicalCurrent(appearance, input)) return transaction.sourceChanged();
  if (!finishLabwcRecovery()) {
    outputs.append({"labwc/recovery", "error", "live", "cleanup incomplete; journal retained"});
    return respond(operation, outputs, true);
  }
  if (render) return respond(operation, outputs);
  outputs.append({
      .name = QStringLiteral("portal"),
      .status = QStringLiteral("delegated"),
      .mode = QStringLiteral("delegated"),
      .diagnostic = QStringLiteral("published by the HoloNight Shell Settings portal"),
  });
  outputs.append({
      .name = QStringLiteral("xsettings"),
      .status = QStringLiteral("unavailable"),
      .mode = QStringLiteral("delegated"),
      .diagnostic = QStringLiteral("no competing XSettings manager is started"),
  });
  outputs.append({
      .name = QStringLiteral("application-styling"),
      .status = QStringLiteral("application-owned"),
      .mode = QStringLiteral("relaunch"),
      .diagnostic = QStringLiteral("native and libadwaita styling is preserved"),
  });
  outputs.append({
      .name = QStringLiteral("XCURSOR_THEME"),
      .status = QStringLiteral("delegated"),
      .mode = QStringLiteral("session-restart"),
      .diagnostic = QStringLiteral("exported by session startup integration"),
  });
  return respond(QStringLiteral("apply"), outputs);
}

ReadResult entryCurrent(const QJsonObject& entry, bool* present = nullptr) {
  const QString kind = entry.value(QStringLiteral("kind")).toString();
  const QString target = entry.value(QStringLiteral("target")).toString();
  const QString key = entry.value(QStringLiteral("key")).toString();
  if (kind.startsWith("labwc-")) {
    return labwcCurrent(entry);
  }
  if (kind == QStringLiteral("gtk")) {
    return iniValue(target, key);
  }
  if (kind == QStringLiteral("kde")) {
    return kdeValue(target, key);
  }
  return getGSetting(target, present);
}

bool setEntryValue(const QJsonObject& entry, const std::optional<QString>& value) {
  const QString kind = entry.value(QStringLiteral("kind")).toString();
  const QString target = entry.value(QStringLiteral("target")).toString();
  const QString key = entry.value(QStringLiteral("key")).toString();
  if (kind.startsWith("labwc-")) {
    return labwcSet(entry, value);
  }
  if (kind == QStringLiteral("gtk")) {
    return setIniValue(target, key, value);
  }
  if (kind == QStringLiteral("kde")) {
    return setKdeValue(target, key, value);
  }
  return setGSetting(target, entry["original_user_set"].toBool(true) ? value : std::nullopt);
}

std::optional<Undo::Kind> undoKind(const QString& kind) {
  if (kind == "labwc-override") {
    return Undo::Kind::LabwcOverride;
  }
  if (kind == "labwc-file") {
    return Undo::Kind::File;
  }
  if (kind == "labwc-font") {
    return Undo::Kind::LabwcFont;
  }
  if (kind == "gtk") {
    return Undo::Kind::Gtk;
  }
  if (kind == "kde") {
    return Undo::Kind::Kde;
  }
  if (kind == "gsettings") return Undo::Kind::GSettings;
  return std::nullopt;
}

QString statusDiagnostic(bool disabled, bool redirected, bool stale, bool available) {
  if (disabled) {
    return QStringLiteral("HoloNight is no longer selected");
  }
  if (redirected) {
    return QStringLiteral("configuration or data paths changed since last apply");
  }
  if (stale) {
    return QStringLiteral("canonical appearance changed since last apply");
  }
  if (available) {
    return {};
  }
  return QStringLiteral("output is absent or unavailable");
}

std::map<QString, QString> expectedProjection(const Snapshot& snapshot) {
  std::map<QString, QString> expected;
  const Tier1Projection projection = Holonight::Adapters::projectTier1(snapshot);
  for (const auto& [key, value] : projection.gsettings) {
    expected[QString::fromStdString(key)] = QString::fromStdString(value);
  }
  for (const auto& [key, value] : projection.gtk3_settings) {
    expected[QStringLiteral("gtk3/") + QString::fromStdString(key)] = QString::fromStdString(value);
  }
  for (const auto& [key, value] : projection.gtk4_settings) {
    expected[QStringLiteral("gtk4/") + QString::fromStdString(key)] = QString::fromStdString(value);
  }
  for (const auto& [key, value] : kdeProjection(snapshot)) {
    expected[QStringLiteral("kde/") + key] = value;
  }
  return expected;
}

QMap<QString, QByteArray> labwcStatusFiles(const QJsonObject& state, const std::optional<QString>& appearance,
                                           std::map<QString, QString>& expected) {
  QMap<QString, QByteArray> labwcFiles;
  const auto labwcValues = appearance ? labwcExpected(*appearance, &labwcFiles) : QMap<QString, QString>{};
  for (auto it = labwcValues.begin(); it != labwcValues.end(); ++it) {
    expected[it.key()] = it.value();
  }
  if (labwcFiles.isEmpty()) {
    const auto themeEntry = state.value("entries").toObject().value("labwc/file/themerc").toObject();
    if (!themeEntry.isEmpty()) {
      labwcFiles["themerc"] = themeEntry["last"].toString().toUtf8();
    }
  }
  return labwcFiles;
}

Output statusEntry(const QString& name, const QJsonObject& entry, bool selected,
                   const std::optional<Snapshot>& snapshot, const std::map<QString, QString>& expected) {
  const QString kind = entry.value(QStringLiteral("kind")).toString();
  const auto result = entryCurrent(entry);
  if (!result) {
    return readFailure(name, result.error());
  }
  const auto& current = *result;

  const QString mode = kind == QStringLiteral("gtk") || kind == QStringLiteral("kde") ? QStringLiteral("relaunch")
                                                                                      : QStringLiteral("live");
  const bool disabled = kind.startsWith("labwc-") && !selected;
  const bool redirected =
      (kind == "labwc-file" && entry["target"].toString() != labwcThemeDirectory() + '/' + name.mid(11)) ||
      (kind == "labwc-font" && entry["target"].toString() != labwcDirectory() + "/rc.xml");
  const bool stale =
      disabled || redirected ||
      (snapshot && expected.contains(name) && expected.at(name) != entry.value(QStringLiteral("last")).toString());
  return {
      .name = name,
      .status = !stale && current == std::optional<QString>(entry.value(QStringLiteral("last")).toString())
                    ? QStringLiteral("applied")
                    : QStringLiteral("conflict"),
      .mode = mode,
      .diagnostic =
          kind.startsWith("labwc-") && current != std::optional<QString>(entry.value(QStringLiteral("last")).toString())
              ? QStringLiteral("Labwc ownership conflict: field %1 at %2; expected last-written value "
                               "[%3], actual [%4]. Whole labwc update will be skipped until reconciled.")
                    .arg(name.mid(11), entry["target"].toString(), entry["last"].toString(),
                         current.value_or(QStringLiteral("<missing>")))
              : statusDiagnostic(disabled, redirected, stale, current.has_value()),
  };
}

int status(const std::optional<QString>& appearance) {
  CanonicalInput input;
  std::optional<Snapshot> snapshot;
  if (appearance) {
    QString diagnostic;
    snapshot = loadSnapshot(*appearance, &diagnostic, &input);
    if (!snapshot) {
      return respond(QStringLiteral("status"),
                     {
                         {
                             .name = QStringLiteral("canonical"),
                             .status = QStringLiteral("error"),
                             .mode = QStringLiteral("live"),
                             .diagnostic = diagnostic,
                         },
                     },
                     true);
    }
  }
  auto expected = snapshot ? expectedProjection(*snapshot) : std::map<QString, QString>{};
  const auto state = readJsonObject(statePath());
  if (!state) {
    return respond(QStringLiteral("status"),
                   {
                       {
                           .name = QStringLiteral("state"),
                           .status = QStringLiteral("error"),
                           .mode = QStringLiteral("live"),
                           .diagnostic = QStringLiteral("state is corrupt or unreadable"),
                       },
                   },
                   true);
  }
  QList<Output> outputs;
  bool selected = false;
  if (!managedLabwc()) {
    selected = labwcSelected(outputs);
  } else if (effectiveLabwcPath() != "native" && appearance) {
    const auto rendered = renderLabwc(input.appearance, state->value("entries").toObject(), outputs);
    if (!rendered) return respond("status", outputs, true);
    selected = rendered->holoNight;
    const bool current = fileValue(effectiveLabwcPath()) == rendered->xml;
    outputs.append({"labwc/config", current ? "unchanged" : "conflict", "live",
                    current ? "" : "effective configuration needs reconciliation"});
  }
  auto labwcFiles = labwcStatusFiles(*state, appearance, expected);
  if (!labwcFiles.isEmpty() && (!managedLabwc() || selected)) {
    labwcOverrides(labwcFiles, outputs);
  }
  if (selected && !state->value("entries").toObject().contains("labwc/file/themerc")) {
    outputs.append({
        .name = "labwc/theme",
        .status = "unavailable",
        .mode = "live",
        .diagnostic = "synchronized theme has not been applied; installed fallback may be in use",
    });
  }
  const QJsonObject entries = state->value(QStringLiteral("entries")).toObject();
  for (auto iterator = entries.begin(); iterator != entries.end(); ++iterator) {
    const QJsonObject entry = iterator.value().toObject();
    if (entry.isEmpty()) {
      continue;
    }
    if (managedLabwc() && iterator.key().startsWith("labwc/") && (!selected || entry["kind"] != "labwc-file")) continue;
    outputs.append(statusEntry(iterator.key(), entry, selected, snapshot, expected));
  }
  if (outputs.isEmpty()) {
    outputs.append({
        .name = QStringLiteral("state"),
        .status = QStringLiteral("unavailable"),
        .mode = QStringLiteral("live"),
        .diagnostic = QStringLiteral("appearance has not been applied"),
    });
  }
#ifndef HOLONIGHT_HAVE_KCONFIG
  outputs.append({
      .name = QStringLiteral("kde"),
      .status = QStringLiteral("unavailable"),
      .mode = QStringLiteral("relaunch"),
      .diagnostic = QStringLiteral("KDE ConfigCore dependency was unavailable at build time"),
  });
#endif
  return respond(QStringLiteral("status"), outputs,
                 std::ranges::any_of(outputs, [](const Output& out) { return out.status == "error"; }));
}

void revertEntry(const QString& name, const QJsonObject& entry, QJsonObject& remaining, QList<Output>& outputs,
                 QList<Undo>& undo) {
  const QString kind = entry.value(QStringLiteral("kind")).toString();
  const QString target = entry.value(QStringLiteral("target")).toString();
  const QString key = entry.value(QStringLiteral("key")).toString();
  const QString last = entry.value(QStringLiteral("last")).toString();
  bool present = true;
  const auto result = entryCurrent(entry, &present);
  if (!result) {
    remaining[name] = entry;
    outputs.append(readFailure(name, result.error()));
    return;
  }
  const auto& current = *result;

  const QString mode = kind == QStringLiteral("gtk") || kind == QStringLiteral("kde") ? QStringLiteral("relaunch")
                                                                                      : QStringLiteral("live");
  if (current != std::optional<QString>(last)) {
    const auto before = kind == "labwc-override" && current ? fileValue(target) : std::nullopt;
    if (kind == "labwc-override" && !releaseChangedOverride(entry)) {
      remaining[name] = entry;
      outputs.append({.name = name, .status = "error", .mode = mode, .diagnostic = "override restore failed"});
      return;
    }

    if (before && fileValue(target) != before) undo.append({Undo::Kind::File, target, {}, before});
    outputs.append({
        .name = name,
        .status = kind == "labwc-override" && current ? QStringLiteral("restored") : QStringLiteral("unchanged"),
        .mode = mode,
        .diagnostic = QStringLiteral("customization preserved; ownership released"),
    });
    return;
  }
  const QJsonValue original_json = entry.value(QStringLiteral("original"));
  const std::optional<QString> original =
      original_json.isNull() ? std::nullopt : std::optional<QString>(original_json.toString());
  const bool written = setEntryValue(entry, original);
  if (!written) {
    remaining[name] = entry;
    outputs.append({
        .name = name,
        .status = QStringLiteral("error"),
        .mode = mode,
        .diagnostic = QStringLiteral("owned output could not be restored"),
    });
    return;
  }
  undo.append({
      .kind = undoKind(kind).value(),
      .target = target,
      .key = key,
      .value = present ? current : std::nullopt,
  });
  outputs.append({.name = name, .status = QStringLiteral("restored"), .mode = mode, .diagnostic = {}});
}

int revert() {
  const auto state = readJsonObject(statePath());
  if (!state) {
    return respond(QStringLiteral("revert"),
                   {
                       {
                           .name = QStringLiteral("state"),
                           .status = QStringLiteral("error"),
                           .mode = QStringLiteral("live"),
                           .diagnostic = QStringLiteral("state is corrupt or unreadable"),
                       },
                   },
                   true);
  }
  QJsonObject remaining;
  QList<Output> outputs;
  const QString operation = "revert";
  Transaction transaction{operation, *state, remaining, outputs};
  auto& undo = transaction.undo;
  const QJsonObject entries = state->value(QStringLiteral("entries")).toObject();
  for (auto iterator = entries.begin(); iterator != entries.end(); ++iterator) {
    const QJsonObject entry = iterator.value().toObject();
    if (entry.isEmpty()) {
      continue;
    }
    revertEntry(iterator.key(), entry, remaining, outputs, undo);
  }
  QJsonObject updated{
      {QStringLiteral("protocol_version"), kProtocolVersion},
      {QStringLiteral("entries"), remaining},
      {QStringLiteral("backup_location"), state->value("backup_location")},
  };
  if (!writeJsonObject(statePath(), updated)) {
    outputs.append({"state", "error", "live", "failed to save remaining ownership"});
    return transaction.abort();
  }
  if (std::ranges::any_of(undo, [](const Undo& item) {
        return item.kind == Undo::Kind::File || item.kind == Undo::Kind::LabwcFont ||
               item.kind == Undo::Kind::LabwcOverride;
      })) {
    reloadLabwc(outputs);
  }
  const bool error =
      std::ranges::any_of(outputs, [](const Output& output) { return output.status == QStringLiteral("error"); });
  return respond(QStringLiteral("revert"), outputs, error);
}

int query(const QString& appearance, const QStringList& arguments) {
  const qsizetype field_index = arguments.indexOf(QStringLiteral("--field"));
  QString diagnostic;
  const auto snapshot = loadSnapshot(appearance, &diagnostic);
  if (field_index < 0 || field_index + 1 >= arguments.size() ||
      arguments[field_index + 1] != QStringLiteral("cursor-theme") || !snapshot) {
    return 1;
  }
  QFile standard_output;
  if (!standard_output.open(stdout, QIODevice::WriteOnly)) {
    return 1;
  }
  standard_output.write(QByteArray::fromStdString(snapshot->cursor_theme));
  standard_output.write("\n");
  return 0;
}

std::optional<int> parseReplacementPolicy(const QStringList& arguments, const QString& operation) {
  const auto policyIndex = arguments.indexOf("--policy");
  if (policyIndex >= 0) {
    if (operation != "apply" || policyIndex + 1 >= arguments.size() ||
        (arguments[policyIndex + 1] != "preserve" && arguments[policyIndex + 1] != "replace")) {
      return respond(operation,
                     {{.name = "cli", .status = "error", .mode = "live", .diagnostic = "invalid apply policy"}}, true);
    }
    replacementPolicy().replace = arguments[policyIndex + 1] == "replace";
  }
  return std::nullopt;
}

}  // namespace

int main(int argc, char* argv[]) {  // NOLINT(bugprone-exception-escape)
  QCoreApplication application(argc, argv);
#ifdef HOLONIGHT_HAVE_KCONFIG
  // ConfigGui registers the QFont codecs used by KConfigGroup at library load time.
  Q_UNUSED(KConfigGui::hasSessionConfig())
#endif
  const QStringList arguments = QCoreApplication::arguments();
  if (arguments.size() < 2) {
    return respond(QStringLiteral("unknown"),
                   {
                       {
                           .name = QStringLiteral("cli"),
                           .status = QStringLiteral("error"),
                           .mode = QStringLiteral("live"),
                           .diagnostic = QStringLiteral("an operation is required"),
                       },
                   },
                   true);
  }
  const QString& operation = arguments[1];
  if (operation == "capabilities") {
    return respond(operation, {});
  }
  if (const auto error = parseReplacementPolicy(arguments, operation)) {
    return *error;
  }
  const auto labwc_index = arguments.indexOf("--labwc-config");
  if (labwc_index >= 0) {
    if (labwc_index + 1 >= arguments.size()) {
      return respond(
          operation,
          {{.name = "cli", .status = "error", .mode = "live", .diagnostic = "--labwc-config requires a directory"}},
          true);
    }
    labwcConfig() = QDir(arguments[labwc_index + 1]).absolutePath();
  }
  QDir().mkpath(QFileInfo(statePath()).absolutePath());
  QLockFile lock(statePath() + ".lock");
  if (operation != "query" && !lock.tryLock(10000)) {
    return respond(
        operation,
        {{.name = "state", .status = "error", .mode = "live", .diagnostic = "adapter state lock is unavailable"}},
        true);
  }
  if (operation != "query" && !recoverLabwc()) {
    return respond(
        operation,
        {
            {
                .name = "labwc/recovery",
                .status = "error",
                .mode = "live",
                .diagnostic = "interrupted labwc update could not be recovered; external changes were preserved",
            },
        },
        true);
  }
  if (operation == "labwc-titlebar-get" || operation == "labwc-titlebar-set") {
    return labwcTitlebar(arguments);
  }
  if (const auto state = readJsonObject(statePath()); state) {
    if (operation != "query") {
      const auto entries = state->value("entries");
      if (!entries.isUndefined() && !entries.isObject())
        return respond(operation, {{"state", "error", "live", "invalid ownership entries"}}, true);
      for (const auto& value : entries.toObject()) {
        if (value.isNull()) continue;
        const auto entry = value.toObject();
        if (!undoKind(entry["kind"].toString()) || !entry["last"].isString() || !entry["target"].isString())
          return respond(operation, {{"state", "error", "live", "unknown backend kind or malformed ownership entry"}},
                         true);
      }
    }
    replacementPolicy().backup_location = state->value("backup_location").toString();
  }
  if (operation == QStringLiteral("status")) {
    const qsizetype index = arguments.indexOf(QStringLiteral("--appearance"));
    if (index >= 0 && index + 1 >= arguments.size()) {
      return respond(operation,
                     {
                         {
                             .name = QStringLiteral("cli"),
                             .status = QStringLiteral("error"),
                             .mode = QStringLiteral("live"),
                             .diagnostic = QStringLiteral("--appearance requires a path"),
                         },
                     },
                     true);
    }
    if (index < 0 && managedLabwc() && effectiveLabwcPath() != "native") {
      return status(qEnvironmentVariable("HOLONIGHT_APPEARANCE_FILE", configHome() + "/holonight/appearance.toml"));
    }
    return status(index < 0 ? std::nullopt : std::optional<QString>(arguments[index + 1]));
  }
  if (operation == QStringLiteral("revert")) {
    return revert();
  }
  const qsizetype appearance_index = arguments.indexOf(QStringLiteral("--appearance"));
  if (appearance_index < 0 || appearance_index + 1 >= arguments.size()) {
    return respond(operation,
                   {
                       {
                           .name = QStringLiteral("cli"),
                           .status = QStringLiteral("error"),
                           .mode = QStringLiteral("live"),
                           .diagnostic = QStringLiteral("--appearance requires a path"),
                       },
                   },
                   true);
  }
  const QString& appearance = arguments[appearance_index + 1];
  if (operation == "apply" || operation == "labwc-render") {
    return apply(appearance, operation);
  }
  if (operation == QStringLiteral("query")) {
    return query(appearance, arguments);
  }
  return respond(operation,
                 {
                     {
                         .name = QStringLiteral("cli"),
                         .status = QStringLiteral("error"),
                         .mode = QStringLiteral("live"),
                         .diagnostic = QStringLiteral("unknown operation"),
                     },
                 },
                 true);
}
