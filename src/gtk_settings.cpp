#include "adapter.h"
#include "desktop_settings.h"

#include <QDir>
#include <QSaveFile>

namespace Adapter {
GtkDocument::GtkDocument(const QString& path) : source(readText(path)), permissions(QFile::permissions(path)) {
  if (!source || !*source) {
    return;
  }
  lines = (*source)->split('\n');
  bool settings = false;
  for (qsizetype i = 0; i < lines.size(); ++i) {
    const auto line = lines.at(i).trimmed();
    if (line.isEmpty() || line.startsWith('#') || line.startsWith(';')) {
      continue;
    }
    if (line.startsWith('[') && line.endsWith(']')) {
      settings = line == "[Settings]";
      if (settings) {
        insertion = i + 1;
      }
      continue;
    }
    const auto equals = line.indexOf('=');
    if (line.startsWith('[') || equals < 1) {
      source = std::unexpected(ReadError::InvalidFormat);
      return;
    }
    if (settings) {
      positions.insert(line.left(equals).trimmed(), i);
      insertion = i + 1;
    }
  }
}

ReadResult GtkDocument::value(const QString& key) const {
  if (!source) {
    return std::unexpected(source.error());
  }
  const auto pos = positions.constFind(key);
  if (pos == positions.cend()) {
    return std::nullopt;
  }
  return lines.at(*pos).section('=', 1).trimmed();
}

QByteArray GtkDocument::serialize() const {
  auto result = lines;
  QStringList added;
  QList<qsizetype> removed;
  for (auto it = changes.begin(); it != changes.end(); ++it) {
    const auto index = positions.value(it.key(), -1);
    if (!it.value()) {
      if (index >= 0) {
        removed.append(index);
      }
      continue;
    }
    const auto line = it.key() + '=' + *it.value();
    if (index < 0) {
      added.append(line);
    } else {
      result[index] = line;
    }
  }
  if (!added.isEmpty()) {
    if (insertion < 0) {
      if (!result.isEmpty() && !result.last().isEmpty()) {
        result.append(QString{});
      }
      result.append("[Settings]");
      result.append(added);
    } else {
      result.insert(insertion, added.join('\n'));
    }
  }
  std::ranges::sort(removed, std::greater{});
  for (const auto index : removed) {
    result.removeAt(index);
  }
  auto bytes = result.join('\n').toUtf8();
  if (!bytes.endsWith('\n')) {
    bytes.append('\n');
  }
  return bytes;
}
bool GtkDocument::commit(const QString& path) const {
  if (changes.isEmpty()) {
    return true;
  }
  if (!source || !QDir().mkpath(QFileInfo(path).absolutePath())) {
    return false;
  }
  const auto bytes = serialize();
  QSaveFile output(path);
  if (!output.open(QIODevice::WriteOnly) || (*source && !output.setPermissions(permissions)) ||
      output.write(bytes) != bytes.size()) {
    return false;
  }
  return readText(path) == source && QFile::permissions(path) == permissions && output.commit();
}

bool applyGtkSettings(const AdapterOptions& options, const Tier1Projection& projection, QJsonObject& entries,
                      QList<Output>& outputs, QList<Undo>& undo) {
  struct Projection {
    QString major;
    QString path;
    const std::map<std::string, std::string>* values;
  };
  const QList<Projection> gtk{
      {
          .major = "gtk3",
          .path = configHome() + QStringLiteral("/gtk-3.0/settings.ini"),
          .values = &projection.gtk3_settings,
      },
      {
          .major = "gtk4",
          .path = configHome() + QStringLiteral("/gtk-4.0/settings.ini"),
          .values = &projection.gtk4_settings,
      },
  };
  for (const auto& [major, path, values] : gtk) {
    GtkDocument document(path);
    QList<Undo> planned;
    for (const auto& [key_value, projected] : *values) {
      const QString key = QString::fromStdString(key_value);
      const QString desired = QString::fromStdString(projected);
      const auto result = document.value(key);
      if (!result) {
        outputs.append(readFailure(major + '/' + key, result.error()));
        if (result.error() == ReadError::Unavailable) {
          continue;
        }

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
      if (current != desired) {
        document.changes[key] = desired;
        planned.append({
            .kind = Undo::Kind::Gtk,
            .target = path,
            .key = key,
            .value = current,
            .written = desired,
        });
      }
      const QString output_id = major + u'/' + key;
      const QJsonObject old = entries.value(output_id).toObject();
      entries[output_id] = stateEntry(baseline(options, old, current), desired, QStringLiteral("gtk"), path, key);
      outputs.append({
          .name = output_id,
          .status = current == desired ? QStringLiteral("unchanged") : QStringLiteral("applied"),
          .mode = QStringLiteral("relaunch"),
          .diagnostic = {},
      });
    }
    if (!document.commit(path)) {
      outputs.append({
          .name = major,
          .status = "error",
          .mode = "relaunch",
          .diagnostic = "GTK settings changed externally or could not be saved",
      });
      return false;
    }
    undo.append(planned);
  }

  return true;
}

}  // namespace Adapter
