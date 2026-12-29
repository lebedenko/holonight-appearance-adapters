#pragma once
#include "adapter.h"

#include <QTemporaryDir>

namespace Adapter {
[[nodiscard]] bool stageLabwcFiles(const QString& directory, const QMap<QString, QByteArray>& files,
                                   const QString& stagePath);
[[nodiscard]] bool commitLabwcFiles(const QString& directory, const QList<Undo>& planned, QList<Undo>& undo,
                                    const QJsonObject& before, const QJsonObject& intended, QTemporaryDir& stage);

}  // namespace Adapter
