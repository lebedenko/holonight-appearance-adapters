#include "adapter.h"
#include "desktop_settings.h"
#include "labwc_adapter.h"

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QSaveFile>
#include <QTemporaryDir>

namespace Adapter {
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

QJsonObject stateEntry(const std::optional<QString>& original, const QString& last, const QString& kind,
                       const QString& target, const QString& key) {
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
std::optional<QString> baseline(const AdapterOptions& options, const QJsonObject& old,
                                const std::optional<QString>& current) {
  return options.replace() && manuallyChanged(old, current) ? current : originalValue(old, current);
}
std::expected<QString, int> prepareReplacementBackup(GSettingsBackend& backend, const AdapterOptions& options,
                                                     const Tier1Projection& projection, const CanonicalInput& input) {
  QTemporaryDir backup(QFileInfo(statePath()).absolutePath() + "/appearance-backup-XXXXXX");
  if (!backup.isValid()) {
    return std::unexpected(respond(options, "apply",
                                   {
                                       {
                                           .name = "backup",
                                           .status = "error",
                                           .mode = "live",
                                           .diagnostic = "Appearance backup failed; no replacement was performed",
                                       },
                                   },
                                   true));
  }
  backup.setAutoRemove(false);

  QJsonObject manifest;
  QJsonObject settings, presence;
  for (const auto& [target, value] : projection.gsettings) {
    bool present = false;
    const auto current = backend.read(QString::fromStdString(target), &present);
    presence[QString::fromStdString(target)] = present;
    settings[QString::fromStdString(target)] =
        current && *current ? QJsonValue(**current) : QJsonValue(QJsonValue::Null);
  }
  if (!writeJsonObject(backup.path() + "/gsettings.json", settings) ||
      !writeJsonObject(backup.path() + "/gsettings-presence.json", presence)) {
    return std::unexpected(respond(options, "apply",
                                   {
                                       {
                                           .name = "backup",
                                           .status = "error",
                                           .mode = "live",
                                           .diagnostic = "Appearance backup failed; no replacement was performed",
                                       },
                                   },
                                   true));
  }
  QStringList paths{
      statePath(),
      configHome() + "/gtk-3.0/settings.ini",
      configHome() + "/gtk-4.0/settings.ini",
      configHome() + "/kdeglobals",
  };
  if (!managedLabwc() && !labwcUsesPackagedConfig(options)) {
    paths.append(labwcDirectory(options) + "/rc.xml");
    paths.append(labwcDirectory(options) + "/themerc-override");
  }
  const auto generated = labwcExpected(options, input.appearance);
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
      return std::unexpected(respond(options, "apply",
                                     {
                                         {
                                             .name = "backup",
                                             .status = "error",
                                             .mode = "live",
                                             .diagnostic = "Appearance backup failed; no replacement was performed",
                                         },
                                     },
                                     true));
    }
    const bool exists = QFileInfo::exists(path);
    manifest[path] = exists ? QJsonValue(name) : QJsonValue(QJsonValue::Null);
    if (exists && !QFile::copy(path, backup.path() + '/' + name)) {
      return std::unexpected(respond(options, "apply",
                                     {
                                         {
                                             .name = "backup",
                                             .status = "error",
                                             .mode = "live",
                                             .diagnostic = "Appearance backup failed; no replacement was performed",
                                         },
                                     },
                                     true));
    }
  }
  if (!writeJsonObject(backup.path() + "/manifest.json", manifest)) {
    return std::unexpected(respond(options, "apply",
                                   {
                                       {
                                           .name = "backup",
                                           .status = "error",
                                           .mode = "live",
                                           .diagnostic = "Appearance backup failed; no replacement was performed",
                                       },
                                   },
                                   true));
  }
  return backup.path();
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

}  // namespace Adapter
