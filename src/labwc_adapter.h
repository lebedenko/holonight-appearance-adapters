#pragma once
#include "adapter.h"

namespace Adapter {
struct ManagedLabwc {
  QString xml;
  bool holoNight = false;
};

[[nodiscard]] QString labwcDirectory(const AdapterOptions& options);
[[nodiscard]] QString labwcThemeDirectory();
[[nodiscard]] bool labwcUsesPackagedConfig(const AdapterOptions& options);
[[nodiscard]] bool managedLabwc();
[[nodiscard]] QString effectiveLabwcPath();
[[nodiscard]] QMap<QString, QString> labwcExpected(const AdapterOptions& options,
                                                   const Holonight::ResolvedAppearance& resolved,
                                                   QMap<QString, QByteArray>* filesOut = nullptr);
[[nodiscard]] QMap<QString, QString> labwcExpected(const AdapterOptions& options, const QString& appearance,
                                                   QMap<QString, QByteArray>* filesOut = nullptr);
[[nodiscard]] int labwcTitlebar(const AdapterOptions& options, const QStringList& args);
[[nodiscard]] bool labwcSelected(const AdapterOptions& options, QList<Output>& outputs);
void labwcOverrides(const AdapterOptions& options, const QMap<QString, QByteArray>& files, QList<Output>& outputs);
[[nodiscard]] std::optional<ManagedLabwc> renderLabwc(const AdapterOptions& options,
                                                      const Holonight::ResolvedAppearance& appearance,
                                                      const QJsonObject& entries, QList<Output>& outputs);
[[nodiscard]] ReadResult labwcCurrent(const QJsonObject& entry);
[[nodiscard]] bool labwcSet(const QJsonObject& entry, const std::optional<QString>& value);
[[nodiscard]] std::optional<QString> fileValue(const QString& path);
[[nodiscard]] bool setFileValue(const QString& path, const std::optional<QString>& value);
[[nodiscard]] bool setOverrideValue(const QString& path, const std::optional<QString>& value);
[[nodiscard]] bool setLabwcFontValue(const QString& path, const QString& key, const std::optional<QString>& value);
[[nodiscard]] bool releaseChangedOverride(const QJsonObject& entry);
bool reloadLabwc(QList<Output>& outputs);
[[nodiscard]] bool applyLabwc(const AdapterOptions& options, const Holonight::ResolvedAppearance& appearance,
                              QJsonObject& entries, QList<Output>& outputs, QList<Undo>& undo);
[[nodiscard]] bool recoverLabwc();
[[nodiscard]] bool finishLabwcRecovery();

}  // namespace Adapter
