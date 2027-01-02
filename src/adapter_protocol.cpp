#include "adapter.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>

namespace Adapter {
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

int respond(const AdapterOptions& options, QString operation, const QList<Output>& outputs, bool hard_error,
            const QJsonObject& titlebar) {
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
      {
          QStringLiteral("capabilities"),
          QJsonArray{"replace-policy", "labwc-titlebar", "labwc-managed-appearance", "labwc-shortcuts",
                     "labwc-pointer"},
      },
      {QStringLiteral("backup_location"), options.backup_location},
  };
  if (!titlebar.isEmpty()) {
    root.insert("titlebar", titlebar);
  }
  QFile standard_output;
  if (!standard_output.open(stdout, QIODevice::WriteOnly)) {
    return 1;
  }
  standard_output.write(QJsonDocument(root).toJson(QJsonDocument::Compact));
  standard_output.write("\n");
  return hard_error ? 1 : 0;
}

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
  return {
      .name = name,
      .status = error == ReadError::Unavailable ? "unavailable" : "error",
      .mode = "live",
      .diagnostic = reason,
  };
}

}  // namespace Adapter
