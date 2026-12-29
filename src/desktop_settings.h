#pragma once
#include "adapter.h"

#include <QFile>
#ifdef HOLONIGHT_HAVE_KCONFIG
#include <KConfig>
#endif

namespace Adapter {
[[nodiscard]] ReadResult getGSetting(const QString& target, bool* userSet = nullptr);
[[nodiscard]] bool setGSetting(const QString& target, const std::optional<QString>& value);
[[nodiscard]] bool applyGSettings(const AdapterOptions& options, const Tier1Projection& projection,
                                  QJsonObject& entries, QList<Output>& outputs, QList<Undo>& undo);
struct GtkDocument {
  explicit GtkDocument(const QString& path);
  ReadResult source;
  QFile::Permissions permissions{};
  QStringList lines;
  QMap<QString, qsizetype> positions;
  qsizetype insertion = -1;
  QMap<QString, SettingValue> changes;
  [[nodiscard]] ReadResult value(const QString& key) const;
  [[nodiscard]] bool commit(const QString& path) const;
};

struct KdeDocument {
  explicit KdeDocument(const QString& path);
#ifdef HOLONIGHT_HAVE_KCONFIG
  std::unique_ptr<KConfig> config;
#endif
  ReadResult source;
  QMap<QString, SettingValue> changes;
  [[nodiscard]] ReadResult value(const QString& key) const;
  [[nodiscard]] bool stage(const QString& key, const SettingValue& value);
  [[nodiscard]] bool commit(const QString& path);
};
struct DesktopSettings {
  std::map<QString, KdeDocument> configs;
  KdeDocument& kde(const QString& path) { return configs.try_emplace(path, path).first->second; }

  std::map<QString, GtkDocument> documents;
  GtkDocument& gtk(const QString& path) { return documents.try_emplace(path, path).first->second; }
};
[[nodiscard]] bool applyGtkSettings(const AdapterOptions& options, const Tier1Projection& projection,
                                    QJsonObject& entries, QList<Output>& outputs, QList<Undo>& undo);
[[nodiscard]] std::map<QString, QString> kdeProjection(const Snapshot& snapshot);
[[nodiscard]] bool applyKdeSettings(const AdapterOptions& options, const Snapshot& snapshot, QJsonObject& entries,
                                    QList<Output>& outputs, QList<Undo>& undo);

}  // namespace Adapter
