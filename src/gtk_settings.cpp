#include "adapter.h"
#include "desktop_settings.h"

#include <QDir>
#include <QSaveFile>

namespace Adapter {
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

bool setIniValue(const QString& path, const QString& key, const std::optional<QString>& value) {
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

bool applyGtkSettings(const AdapterOptions& options, const Tier1Projection& projection, QJsonObject& entries,
                      QList<Output>& outputs, QList<Undo>& undo) {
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

      if (!options.replace() && manuallyChanged(entries.value(major + u'/' + key).toObject(), current)) {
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
      entries[output_id] = stateEntry(baseline(options, old, current), desired, QStringLiteral("gtk"), path, key);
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

}  // namespace Adapter
