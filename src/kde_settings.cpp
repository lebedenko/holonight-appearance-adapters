#ifdef HOLONIGHT_HAVE_KCONFIG
#include <KConfig>
#include <KConfigGroup>
#include <kconfig_version.h>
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

KdeDocument::KdeDocument(const QString& path) {
#ifdef HOLONIGHT_HAVE_KCONFIG
  source = readText(path);
  if (!source) {
    return;
  }
  if (*source) {
    for (const auto& raw : (*source)->split('\n')) {
      const auto line = raw.trimmed();
      if (line.isEmpty() || line.startsWith('#') || line.startsWith(';')) {
        continue;
      }
      if (line.startsWith('[') ? !line.endsWith(']') : !line.contains('=')) {
        source = std::unexpected(ReadError::InvalidFormat);
        return;
      }
    }
  }
  config = std::make_unique<KConfig>(path, KConfig::SimpleConfig);
#else
  Q_UNUSED(path)
  source = std::unexpected(ReadError::Unavailable);
#endif
}

ReadResult KdeDocument::value(const QString& key) const {
#ifdef HOLONIGHT_HAVE_KCONFIG
  if (!source) {
    return source;
  }
  const KConfigGroup group(config.get(), kdeGroup(key));
  const auto member = kdeMember(key);
  if (!group.hasKey(member)) {
    return std::nullopt;
  }
  auto raw = group.readEntry(member, QString{});
  if (!kdeFontKey(member)) {
    return raw;
  }
  QFont font;
  if (!font.fromString(raw)) {
    return std::unexpected(ReadError::InvalidFormat);
  }
  return group.readEntry(member, QFont{}).toString();
#else
  Q_UNUSED(key)
  return source;
#endif
}

bool KdeDocument::stage(const QString& key, const SettingValue& value) {
#ifdef HOLONIGHT_HAVE_KCONFIG
  if (!config) {
    return false;
  }
  const KConfigGroup group(config.get(), kdeGroup(key));
  const auto member = kdeMember(key);
  if (group.isImmutable() || group.isEntryImmutable(member)) {
    return false;
  }
  if (value && kdeFontKey(member) && !QFont{}.fromString(*value)) {
    return false;
  }
  changes[key] = value;
  return true;
#else
  Q_UNUSED(key)
  Q_UNUSED(value)
  return false;
#endif
}

bool KdeDocument::commit(const QString& path) {
#ifdef HOLONIGHT_HAVE_KCONFIG
  if (changes.isEmpty()) {
    return true;
  }
  if (!QDir().mkpath(QFileInfo(path).absolutePath()) || readText(path) != source) {
    return false;
  }
  for (auto it = changes.begin(); it != changes.end(); ++it) {
    KConfigGroup group(config.get(), kdeGroup(it.key()));
    const auto member = kdeMember(it.key());
    if (!it.value()) {
      group.deleteEntry(member, KConfigBase::Notify);
    } else if (kdeFontKey(member)) {
      QFont font;
      font.fromString(*it.value());
      group.writeEntry(member, font, KConfigBase::Notify);
    } else {
      group.writeEntry(member, *it.value(), KConfigBase::Notify);
    }
  }
#if KCONFIG_VERSION >= QT_VERSION_CHECK(6, 33, 0)
  if (config->syncNow()) {
    return true;
  }
#else
  if (config->sync()) {
    return true;
  }
#endif
  config->markAsClean();
#else
  Q_UNUSED(path)
#endif
  return false;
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
  KdeDocument document(kde_path);
  QList<Undo> planned;
  for (const auto& [key, desired] : kdeProjection(snapshot)) {
    const QString output_id = QStringLiteral("kde/") + key;
    const auto result = document.value(key);
    if (!result) {
      outputs.append(readFailure(output_id, result.error()));
      if (result.error() == ReadError::Unavailable) {
        continue;
      }
      return false;
    }
    const auto& current = *result;

    if (!options.replace() && manuallyChanged(entries.value(output_id).toObject(), current)) {
      outputs.append(
          {.name = output_id, .status = "conflict", .mode = "live", .diagnostic = "custom setting preserved"});
      continue;
    }
    if (current != desired && !document.stage(key, desired)) {
      outputs.append({
          .name = output_id,
          .status = QStringLiteral("error"),
          .mode = QStringLiteral("relaunch"),
          .diagnostic = QStringLiteral("KDE configuration could not be updated"),
      });
      return false;
    }
    if (current != desired) {
      planned.append({
          .kind = Undo::Kind::Kde,
          .target = kde_path,
          .key = key,
          .value = current,
          .written = desired,
      });
    }
    const QJsonObject old = entries.value(output_id).toObject();
    entries[output_id] = stateEntry(baseline(options, old, current), desired, QStringLiteral("kde"), kde_path, key);
    outputs.append({
        .name = output_id,
        .status = current == desired ? QStringLiteral("unchanged") : QStringLiteral("applied"),
        .mode = QStringLiteral("relaunch"),
        .diagnostic = {},
    });
  }
  if (!document.commit(kde_path)) {
    outputs.append({
        .name = "kde",
        .status = "error",
        .mode = "relaunch",
        .diagnostic = "KDE settings changed externally or could not be synchronized",
    });
    return false;
  }
  undo.append(planned);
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
