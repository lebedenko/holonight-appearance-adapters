#pragma once
#include "holonight/appearance.h"
#include "holonight/tier1_projection.h"

#include <QJsonObject>
#include <QMap>

#include <cstdint>
#include <expected>
#include <holonight/config/appearance_document.h>
#include <optional>

namespace Adapter {
using Holonight::Adapters::Snapshot;
using Holonight::Adapters::Tier1Projection;

constexpr int kProtocolVersion = 1;

struct Output {
  QString name;
  QString status;
  QString mode;
  QString diagnostic;
};

struct Undo {
  enum class Kind : std::uint8_t { Gtk, GSettings, Kde, File, LabwcFont, LabwcOverride } kind;
  QString target;
  QString key;
  std::optional<QString> value;
  // During apply, rollback must not overwrite edits made after publication.
  std::optional<QString> written;
};

enum class ReadError : std::uint8_t { Unavailable, PermissionDenied, InvalidFormat, IoFailure };
using SettingValue = std::optional<QString>;
using ReadResult = std::expected<SettingValue, ReadError>;

struct GSettingsBackend;
struct CanonicalInput {
  HoloNight::Config::DocumentSnapshot document;
  std::filesystem::path target;
  Holonight::ResolvedAppearance appearance;
};

enum class ApplyPolicy : std::uint8_t { Preserve, Replace };
struct AdapterOptions {
  ApplyPolicy policy = ApplyPolicy::Preserve;
  QString labwc_config;
  QString backup_location;
  std::optional<QJsonObject> ownership;
  bool require_reload = false;
  bool reload_native = false;
  [[nodiscard]] bool replace() const { return policy == ApplyPolicy::Replace; }
};
using Diagnostic = QString;
struct LoadedAppearance {
  Snapshot snapshot;
  CanonicalInput input;
};
[[nodiscard]] int respond(const AdapterOptions& options, QString operation, const QList<Output>& outputs,
                          bool hard_error = false, const QJsonObject& titlebar = {});
[[nodiscard]] Output readFailure(const QString& name, ReadError error);
[[nodiscard]] QString configHome();
[[nodiscard]] QString statePath();
[[nodiscard]] ReadResult readText(const QString& path);
[[nodiscard]] std::optional<QJsonObject> readJsonObject(const QString& path);
[[nodiscard]] bool writeJsonObject(const QString& path, const QJsonObject& object);
[[nodiscard]] QJsonObject stateEntry(const std::optional<QString>& original, const QString& last, const QString& kind,
                                     const QString& target, const QString& key = {});
[[nodiscard]] std::optional<QString> originalValue(const QJsonObject& old, const std::optional<QString>& current);
[[nodiscard]] bool manuallyChanged(const QJsonObject& old, const std::optional<QString>& current);
[[nodiscard]] std::optional<QString> baseline(const AdapterOptions& options, const QJsonObject& old,
                                              const std::optional<QString>& current);
[[nodiscard]] std::expected<QString, Output> prepareReplacementBackup(GSettingsBackend& backend,
                                                                      const AdapterOptions& options,
                                                                      const Tier1Projection& projection,
                                                                      const CanonicalInput& input);
[[nodiscard]] std::optional<Undo::Kind> undoKind(const QString& kind);
[[nodiscard]] std::optional<int> validateState(const AdapterOptions& options, const QString& operation,
                                               const QJsonObject& state);
[[nodiscard]] int apply(const AdapterOptions& options, const QString& appearance, const QString& operation);
[[nodiscard]] int status(const AdapterOptions& options, const std::optional<QString>& appearance);
[[nodiscard]] int revert(const AdapterOptions& options);
[[nodiscard]] int query(const QString& appearance, const QStringList& arguments);

}  // namespace Adapter
