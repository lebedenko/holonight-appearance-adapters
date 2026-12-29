#pragma once
#include "adapter.h"

namespace Adapter {
[[nodiscard]] bool commitLabwcFiles(const QString& directory, const QList<Undo>& planned, QList<Undo>& undo,
                                    const QJsonObject& before, const QJsonObject& intended,
                                    const QMap<QString, QByteArray>& files);

}  // namespace Adapter
