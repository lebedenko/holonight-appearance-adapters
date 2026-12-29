#ifdef HOLONIGHT_HAVE_KCONFIG
#include <KConfig>
#include <KConfigGroup>
#include <KConfigGui>
#endif
#include "adapter.h"
#include "desktop_settings.h"

#include <QDir>
#include <QFont>

namespace Adapter {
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

ReadResult kdeValue(const QString& path, const QString& key) {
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

bool setKdeValue(const QString& path, const QString& key, const std::optional<QString>& value) {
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

bool applyKdeSettings(const AdapterOptions& options, const Snapshot& snapshot, QJsonObject& entries,
                      QList<Output>& outputs, QList<Undo>& undo) {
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

    if (!options.replace() && manuallyChanged(entries.value(output_id).toObject(), current)) {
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
    entries[output_id] = stateEntry(baseline(options, old, current), desired, QStringLiteral("kde"), kde_path, key);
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

}  // namespace Adapter
