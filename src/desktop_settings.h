#pragma once
#include "adapter.h"

namespace Adapter {
[[nodiscard]] ReadResult getGSetting(const QString& target, bool* userSet = nullptr);
[[nodiscard]] bool setGSetting(const QString& target, const std::optional<QString>& value);
[[nodiscard]] bool applyGSettings(const AdapterOptions& options, const Tier1Projection& projection,
                                  QJsonObject& entries, QList<Output>& outputs, QList<Undo>& undo);
[[nodiscard]] ReadResult iniValue(const QString& path, const QString& key);
[[nodiscard]] bool setIniValue(const QString& path, const QString& key, const std::optional<QString>& value);
[[nodiscard]] bool applyGtkSettings(const AdapterOptions& options, const Tier1Projection& projection,
                                    QJsonObject& entries, QList<Output>& outputs, QList<Undo>& undo);
[[nodiscard]] std::map<QString, QString> kdeProjection(const Snapshot& snapshot);
[[nodiscard]] ReadResult kdeValue(const QString& path, const QString& key);
[[nodiscard]] bool setKdeValue(const QString& path, const QString& key, const std::optional<QString>& value);
[[nodiscard]] bool applyKdeSettings(const AdapterOptions& options, const Snapshot& snapshot, QJsonObject& entries,
                                    QList<Output>& outputs, QList<Undo>& undo);

}  // namespace Adapter
