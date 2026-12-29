#include "adapter.h"
#include "desktop_settings.h"
#include "holonight/qt_bridge.h"
#include "labwc_adapter.h"
#include "semanticappearance.h"

#include <QDir>
#include <QFile>

#include <holonight/config/store.h>
#include <ranges>

namespace Adapter {
bool canonicalCurrent(const QString& path, const CanonicalInput& input) {
  const auto target = HoloNight::Config::resolveDocumentTarget(path.toStdString());
  if (!target || *target.value != input.target) {
    return false;
  }
  const auto current = HoloNight::Config::readDocument(input.target);
  return current && current.value->revision == input.document.revision;
}
std::expected<LoadedAppearance, Diagnostic> loadSnapshot(const QString& path) {
  const auto target = HoloNight::Config::resolveDocumentTarget(path.toStdString());
  if (!target) {
    return std::unexpected(QStringLiteral("canonical appearance path is unavailable"));
  }
  const auto loaded = HoloNight::Config::readAppearanceDocument(*target.value);
  if (!loaded || !loaded.value) {
    return std::unexpected(QStringLiteral("canonical appearance is invalid"));
  }
  const auto resolved = Holonight::resolveAppearance(loaded.value.value().appearance);
  if (!resolved || !resolved.value) {
    return std::unexpected(QStringLiteral("canonical appearance cannot be resolved"));
  }
  const QByteArray wire =
      Holonight::Adapters::serializeSemanticAppearance(Holonight::resolveSemanticAppearance(resolved.value.value()));
  const auto parsed = Holonight::Adapters::parseSemanticAppearance(wire.toStdString());
  if (!parsed) {
    return std::unexpected(QStringLiteral("semantic appearance v1 validation failed"));
  }
  CanonicalInput input{.document = loaded.value->snapshot, .target = *target.value, .appearance = *resolved.value};
  if (!canonicalCurrent(path, input)) {
    return std::unexpected(QStringLiteral("canonical appearance changed while loading"));
  }
  return LoadedAppearance{*parsed.value, std::move(input)};
}

[[nodiscard]] bool restoreOne(DesktopSettings& settings, const Undo& item) {
  switch (item.kind) {
    case Undo::Kind::File:
      return setFileValue(item.target, item.value);
    case Undo::Kind::LabwcOverride:
      return setOverrideValue(item.target, item.value);
    case Undo::Kind::LabwcFont:
      return setLabwcFontValue(item.target, item.key, item.value);
    case Undo::Kind::Gtk:
      settings.gtk(item.target).changes[item.key] = item.value;
      return true;
    case Undo::Kind::Kde:
      return settings.kde(item.target).stage(item.key, item.value);
    case Undo::Kind::GSettings:
      return settings.gsettings.stage(item.target, item.value);
  }
  return false;
}

[[nodiscard]] QList<Undo> flushSettings(DesktopSettings& settings, const QList<Undo>& undo) {
  QList<Undo> failed;
  for (auto& [path, doc] : settings.configs) {
    if (!doc.commit(path)) {
      for (const auto& item : undo)
        if (item.kind == Undo::Kind::Kde && item.target == path && doc.changes.contains(item.key)) failed.append(item);
    }
  }
  for (const auto& [path, doc] : settings.documents) {
    if (!doc.commit(path)) {
      for (const auto& item : undo)
        if (item.kind == Undo::Kind::Gtk && item.target == path) failed.append(item);
    }
  }
  const auto failures = settings.gsettings.commit();
  for (const auto& item : undo)
    if (item.kind == Undo::Kind::GSettings && failures.contains(item.target)) failed.append(item);
  return failed;
}

[[nodiscard]] QList<Undo> restoreUndo(const QList<Undo>& undo) {
  DesktopSettings settings;
  QList<Undo> failed;
  for (const auto& item : std::views::reverse(undo)) {
    if (!restoreOne(settings, item)) failed.append(item);
  }
  failed.append(flushSettings(settings, undo));
  return failed;
}

struct Transaction {
  const AdapterOptions& options;
  const QString& operation;
  const QJsonObject& previous;
  const QJsonObject& pending;
  QList<Output>& outputs;
  QList<Undo> undo{};
  bool existed = QFileInfo::exists(statePath());
  bool published = false;

  [[nodiscard]] int abort(bool reload = false) {
    const auto failed = restoreUndo(undo);
    auto retry = previous["entries"].toObject();
    for (const auto& item : failed) {
      outputs.append({"rollback/" + item.target + "/" + item.key, "error", "live", "failed to restore previous value"});
      for (auto it = pending.begin(); it != pending.end(); ++it) {
        auto entry = it.value().toObject();
        if (entry["target"].toString() == item.target && entry["key"].toString() == item.key) {
          entry.remove("transaction");
          retry[it.key()] = entry;
        }
      }
    }
    auto state = previous;
    if (retry != previous["entries"].toObject()) {
      state["entries"] = retry;
      state["protocol_version"] = kProtocolVersion;
      state["backup_location"] = options.backup_location;
    }
    const bool saved = state != previous ? writeJsonObject(statePath(), state)
                                         : !published || (existed ? writeJsonObject(statePath(), previous)
                                                                  : QFile::remove(statePath()));
    if (!saved) outputs.append({"state", "error", "live", "failed to persist rollback ownership"});
    bool complete = failed.isEmpty() && saved;
    if (complete && !finishLabwcRecovery()) {
      outputs.append({"labwc/recovery", "error", "live", "rollback cleanup incomplete; journal retained"});
      complete = false;
    }
    if (reload)
      outputs.append({"labwc/rollback", complete ? "restored" : "error", "live",
                      complete ? "Reload failed. Restored the previous projection."
                               : "Reload failed and rollback is incomplete."});
    return respond(options, operation, outputs, true);
  }
  [[nodiscard]] int sourceChanged() {
    outputs.append(
        {"canonical", "error", "live", "appearance changed during application; the external document was preserved"});
    return abort();
  }
};

int apply(const AdapterOptions& options, const QString& appearance, const QString& operation) {
  const bool render = operation == "labwc-render";
  if (render && (!managedLabwc() || effectiveLabwcPath() == "native"))
    return respond(options, operation, {{"labwc/config", "error", "live", "managed session path required"}}, true);
  const auto snapshot = loadSnapshot(appearance);
  if (!snapshot) {
    return respond(options, operation,
                   {
                       {
                           .name = QStringLiteral("canonical"),
                           .status = QStringLiteral("error"),
                           .mode = QStringLiteral("live"),
                           .diagnostic = snapshot.error(),
                       },
                   },
                   true);
  }
  const auto& input = snapshot->input;
  const Tier1Projection projection = Holonight::Adapters::projectTier1(snapshot->snapshot);
  const auto state_document = readJsonObject(statePath());
  if (!state_document) {
    return respond(options, operation,
                   {
                       {
                           .name = QStringLiteral("state"),
                           .status = QStringLiteral("error"),
                           .mode = QStringLiteral("live"),
                           .diagnostic = QStringLiteral("state is corrupt or unreadable"),
                       },
                   },
                   true);
  }

  QJsonObject state = *state_document;
  QJsonObject entries = state.value(QStringLiteral("entries")).toObject();
  QList<Output> outputs;
  GSettingsBackend backend;
  auto context = options;
  if (options.replace()) {
    const auto backup = prepareReplacementBackup(backend, options, projection, input);
    if (!backup) return backup.error();
    context.backup_location = *backup;
  }
  Transaction transaction{context, operation, *state_document, entries, outputs};
  auto& undo = transaction.undo;
  for (auto it = entries.begin(); it != entries.end();) {
    if (!it.value().isObject() || it.value().toObject().isEmpty()) {
      it = entries.erase(it);
    } else {
      ++it;
    }
  }
  if (!render && !applyGSettings(backend, options, projection, entries, outputs, undo)) {
    return transaction.abort();
  }

  if (!render && !applyGtkSettings(options, projection, entries, outputs, undo)) {
    return transaction.abort();
  }

  if (!render && !applyKdeSettings(options, snapshot->snapshot, entries, outputs, undo)) {
    return transaction.abort();
  }
  if (!applyLabwc(options, input.appearance, entries, outputs, undo)) {
    outputs.append({
        .name = "labwc/theme",
        .status = "error",
        .mode = "live",
        .diagnostic = "labwc update failed",
    });
    return transaction.abort();
  }
  if (!canonicalCurrent(appearance, input)) {
    return transaction.sourceChanged();
  }
  state[QStringLiteral("protocol_version")] = kProtocolVersion;
  state[QStringLiteral("entries")] = entries;
  if (options.replace()) {
    state["backup_location"] = context.backup_location;
  }
  if ((!render || state != *state_document) && !writeJsonObject(statePath(), state)) {
    outputs.append({
        .name = QStringLiteral("state"),
        .status = QStringLiteral("error"),
        .mode = QStringLiteral("live"),
        .diagnostic = QStringLiteral("adapter state could not be stored atomically"),
    });
    return transaction.abort();
  }
  transaction.published = !render || state != *state_document;
  if (!canonicalCurrent(appearance, input)) {
    return transaction.sourceChanged();
  }
  const bool requireReload = render && options.require_reload;
  bool reloaded = false;
  if (requireReload || (render && options.reload_native)) {
    outputs.append({"labwc/native", "applied", "live", {}});
    reloaded = reloadLabwc(outputs);
  } else if (std::ranges::any_of(undo, [](const Undo& item) {
               return item.kind == Undo::Kind::File || item.kind == Undo::Kind::LabwcFont ||
                      item.kind == Undo::Kind::LabwcOverride;
             })) {
    if (!render || qEnvironmentVariableIsSet("LABWC_PID")) reloadLabwc(outputs);
  }
  if (requireReload && !reloaded) return transaction.abort(true);
  if (!canonicalCurrent(appearance, input)) return transaction.sourceChanged();
  if (!finishLabwcRecovery()) {
    outputs.append({"labwc/recovery", "error", "live", "cleanup incomplete; journal retained"});
    return respond(context, operation, outputs, true);
  }
  if (render) return respond(context, operation, outputs);
  outputs.append({
      .name = QStringLiteral("portal"),
      .status = QStringLiteral("delegated"),
      .mode = QStringLiteral("delegated"),
      .diagnostic = QStringLiteral("published by the HoloNight Shell Settings portal"),
  });
  outputs.append({
      .name = QStringLiteral("xsettings"),
      .status = QStringLiteral("unavailable"),
      .mode = QStringLiteral("delegated"),
      .diagnostic = QStringLiteral("no competing XSettings manager is started"),
  });
  outputs.append({
      .name = QStringLiteral("application-styling"),
      .status = QStringLiteral("application-owned"),
      .mode = QStringLiteral("relaunch"),
      .diagnostic = QStringLiteral("native and libadwaita styling is preserved"),
  });
  outputs.append({
      .name = QStringLiteral("XCURSOR_THEME"),
      .status = QStringLiteral("delegated"),
      .mode = QStringLiteral("session-restart"),
      .diagnostic = QStringLiteral("exported by session startup integration"),
  });
  return respond(context, QStringLiteral("apply"), outputs);
}

ReadResult entryCurrent(DesktopSettings& settings, const QJsonObject& entry, bool* present = nullptr) {
  const QString kind = entry.value(QStringLiteral("kind")).toString();
  const QString target = entry.value(QStringLiteral("target")).toString();
  const QString key = entry.value(QStringLiteral("key")).toString();
  if (kind.startsWith("labwc-")) {
    return labwcCurrent(entry);
  }
  if (kind == QStringLiteral("gtk")) {
    return settings.gtk(target).value(key);
  }
  if (kind == QStringLiteral("kde")) {
    return settings.kde(target).value(key);
  }
  return settings.gsettings.read(target, present);
}

bool setEntryValue(DesktopSettings& settings, const QJsonObject& entry, const std::optional<QString>& value) {
  const QString kind = entry.value(QStringLiteral("kind")).toString();
  const QString target = entry.value(QStringLiteral("target")).toString();
  const QString key = entry.value(QStringLiteral("key")).toString();
  if (kind.startsWith("labwc-")) {
    return labwcSet(entry, value);
  }
  if (kind == QStringLiteral("gtk")) {
    settings.gtk(target).changes[key] = value;
    return true;
  }
  if (kind == QStringLiteral("kde")) {
    return settings.kde(target).stage(key, value);
  }
  return settings.gsettings.stage(target, entry["original_user_set"].toBool(true) ? value : std::nullopt);
}

QString statusDiagnostic(bool disabled, bool redirected, bool stale, bool available) {
  if (disabled) {
    return QStringLiteral("HoloNight is no longer selected");
  }
  if (redirected) {
    return QStringLiteral("configuration or data paths changed since last apply");
  }
  if (stale) {
    return QStringLiteral("canonical appearance changed since last apply");
  }
  if (available) {
    return {};
  }
  return QStringLiteral("output is absent or unavailable");
}

std::map<QString, QString> expectedProjection(const Snapshot& snapshot) {
  std::map<QString, QString> expected;
  const Tier1Projection projection = Holonight::Adapters::projectTier1(snapshot);
  for (const auto& [key, value] : projection.gsettings) {
    expected[QString::fromStdString(key)] = QString::fromStdString(value);
  }
  for (const auto& [key, value] : projection.gtk3_settings) {
    expected[QStringLiteral("gtk3/") + QString::fromStdString(key)] = QString::fromStdString(value);
  }
  for (const auto& [key, value] : projection.gtk4_settings) {
    expected[QStringLiteral("gtk4/") + QString::fromStdString(key)] = QString::fromStdString(value);
  }
  for (const auto& [key, value] : kdeProjection(snapshot)) {
    expected[QStringLiteral("kde/") + key] = value;
  }
  return expected;
}

QMap<QString, QByteArray> labwcStatusFiles(const AdapterOptions& options, const QJsonObject& state,
                                           const std::optional<QString>& appearance,
                                           std::map<QString, QString>& expected) {
  QMap<QString, QByteArray> labwcFiles;
  const auto labwcValues = appearance ? labwcExpected(options, *appearance, &labwcFiles) : QMap<QString, QString>{};
  for (auto it = labwcValues.begin(); it != labwcValues.end(); ++it) {
    expected[it.key()] = it.value();
  }
  if (labwcFiles.isEmpty()) {
    const auto themeEntry = state.value("entries").toObject().value("labwc/file/themerc").toObject();
    if (!themeEntry.isEmpty()) {
      labwcFiles["themerc"] = themeEntry["last"].toString().toUtf8();
    }
  }
  return labwcFiles;
}

Output statusEntry(DesktopSettings& settings, const AdapterOptions& options, const QString& name,
                   const QJsonObject& entry, bool selected, const std::optional<Snapshot>& snapshot,
                   const std::map<QString, QString>& expected) {
  const QString kind = entry.value(QStringLiteral("kind")).toString();
  const auto result = entryCurrent(settings, entry);
  if (!result) {
    return readFailure(name, result.error());
  }
  const auto& current = *result;

  const QString mode = kind == QStringLiteral("gtk") || kind == QStringLiteral("kde") ? QStringLiteral("relaunch")
                                                                                      : QStringLiteral("live");
  const bool disabled = kind.startsWith("labwc-") && !selected;
  const bool redirected =
      (kind == "labwc-file" && entry["target"].toString() != labwcThemeDirectory() + '/' + name.mid(11)) ||
      (kind == "labwc-font" && entry["target"].toString() != labwcDirectory(options) + "/rc.xml");
  const bool stale =
      disabled || redirected ||
      (snapshot && expected.contains(name) && expected.at(name) != entry.value(QStringLiteral("last")).toString());
  return {
      .name = name,
      .status = !stale && current == std::optional<QString>(entry.value(QStringLiteral("last")).toString())
                    ? QStringLiteral("applied")
                    : QStringLiteral("conflict"),
      .mode = mode,
      .diagnostic =
          kind.startsWith("labwc-") && current != std::optional<QString>(entry.value(QStringLiteral("last")).toString())
              ? QStringLiteral("Labwc ownership conflict: field %1 at %2; expected last-written value "
                               "[%3], actual [%4]. Whole labwc update will be skipped until reconciled.")
                    .arg(name.mid(11), entry["target"].toString(), entry["last"].toString(),
                         current.value_or(QStringLiteral("<missing>")))
              : statusDiagnostic(disabled, redirected, stale, current.has_value()),
  };
}

int status(const AdapterOptions& options, const std::optional<QString>& appearance) {
  CanonicalInput input;
  std::optional<Snapshot> snapshot;
  if (appearance) {
    auto loaded = loadSnapshot(*appearance);
    if (!loaded) {
      return respond(options, QStringLiteral("status"),
                     {
                         {
                             .name = QStringLiteral("canonical"),
                             .status = QStringLiteral("error"),
                             .mode = QStringLiteral("live"),
                             .diagnostic = loaded.error(),
                         },
                     },
                     true);
    }
    snapshot = std::move(loaded->snapshot);
    input = std::move(loaded->input);
  }
  auto expected = snapshot ? expectedProjection(*snapshot) : std::map<QString, QString>{};
  const auto state = readJsonObject(statePath());
  if (!state) {
    return respond(options, QStringLiteral("status"),
                   {
                       {
                           .name = QStringLiteral("state"),
                           .status = QStringLiteral("error"),
                           .mode = QStringLiteral("live"),
                           .diagnostic = QStringLiteral("state is corrupt or unreadable"),
                       },
                   },
                   true);
  }
  QList<Output> outputs;
  bool selected = false;
  if (!managedLabwc()) {
    selected = labwcSelected(options, outputs);
  } else if (effectiveLabwcPath() != "native" && appearance) {
    const auto rendered = renderLabwc(options, input.appearance, state->value("entries").toObject(), outputs);
    if (!rendered) return respond(options, "status", outputs, true);
    selected = rendered->holoNight;
    const bool current = fileValue(effectiveLabwcPath()) == rendered->xml;
    outputs.append({"labwc/config", current ? "unchanged" : "conflict", "live",
                    current ? "" : "effective configuration needs reconciliation"});
  }
  auto labwcFiles = labwcStatusFiles(options, *state, appearance, expected);
  if (!labwcFiles.isEmpty() && (!managedLabwc() || selected)) {
    labwcOverrides(options, labwcFiles, outputs);
  }
  if (selected && !state->value("entries").toObject().contains("labwc/file/themerc")) {
    outputs.append({
        .name = "labwc/theme",
        .status = "unavailable",
        .mode = "live",
        .diagnostic = "synchronized theme has not been applied; installed fallback may be in use",
    });
  }
  DesktopSettings settings;
  const QJsonObject entries = state->value(QStringLiteral("entries")).toObject();
  for (auto iterator = entries.begin(); iterator != entries.end(); ++iterator) {
    const QJsonObject entry = iterator.value().toObject();
    if (entry.isEmpty()) {
      continue;
    }
    if (managedLabwc() && iterator.key().startsWith("labwc/") && (!selected || entry["kind"] != "labwc-file")) continue;
    outputs.append(statusEntry(settings, options, iterator.key(), entry, selected, snapshot, expected));
  }
  if (outputs.isEmpty()) {
    outputs.append({
        .name = QStringLiteral("state"),
        .status = QStringLiteral("unavailable"),
        .mode = QStringLiteral("live"),
        .diagnostic = QStringLiteral("appearance has not been applied"),
    });
  }
#ifndef HOLONIGHT_HAVE_KCONFIG
  outputs.append({
      .name = QStringLiteral("kde"),
      .status = QStringLiteral("unavailable"),
      .mode = QStringLiteral("relaunch"),
      .diagnostic = QStringLiteral("KDE ConfigCore dependency was unavailable at build time"),
  });
#endif
  return respond(options, QStringLiteral("status"), outputs,
                 std::ranges::any_of(outputs, [](const Output& out) { return out.status == "error"; }));
}

void revertEntry(DesktopSettings& settings, const QString& name, const QJsonObject& entry, QJsonObject& remaining,
                 QList<Output>& outputs, QList<Undo>& undo) {
  const QString kind = entry.value(QStringLiteral("kind")).toString();
  const QString target = entry.value(QStringLiteral("target")).toString();
  const QString key = entry.value(QStringLiteral("key")).toString();
  const QString last = entry.value(QStringLiteral("last")).toString();
  bool present = true;
  const auto result = entryCurrent(settings, entry, &present);
  if (!result) {
    remaining[name] = entry;
    outputs.append(readFailure(name, result.error()));
    return;
  }
  const auto& current = *result;

  const QString mode = kind == QStringLiteral("gtk") || kind == QStringLiteral("kde") ? QStringLiteral("relaunch")
                                                                                      : QStringLiteral("live");
  if (current != std::optional<QString>(last)) {
    const auto before = kind == "labwc-override" && current ? fileValue(target) : std::nullopt;
    if (kind == "labwc-override" && !releaseChangedOverride(entry)) {
      remaining[name] = entry;
      outputs.append({.name = name, .status = "error", .mode = mode, .diagnostic = "override restore failed"});
      return;
    }

    if (before && fileValue(target) != before) undo.append({Undo::Kind::File, target, {}, before});
    outputs.append({
        .name = name,
        .status = kind == "labwc-override" && current ? QStringLiteral("restored") : QStringLiteral("unchanged"),
        .mode = mode,
        .diagnostic = QStringLiteral("customization preserved; ownership released"),
    });
    return;
  }
  const QJsonValue original_json = entry.value(QStringLiteral("original"));
  const std::optional<QString> original =
      original_json.isNull() ? std::nullopt : std::optional<QString>(original_json.toString());
  const bool written = setEntryValue(settings, entry, original);
  if (!written) {
    remaining[name] = entry;
    outputs.append({
        .name = name,
        .status = QStringLiteral("error"),
        .mode = mode,
        .diagnostic = QStringLiteral("owned output could not be restored"),
    });
    return;
  }
  undo.append({
      .kind = undoKind(kind).value(),
      .target = target,
      .key = key,
      .value = present ? current : std::nullopt,
  });
  outputs.append({.name = name, .status = QStringLiteral("restored"), .mode = mode, .diagnostic = {}});
}

int revert(const AdapterOptions& options) {
  const auto state = readJsonObject(statePath());
  if (!state) {
    return respond(options, QStringLiteral("revert"),
                   {
                       {
                           .name = QStringLiteral("state"),
                           .status = QStringLiteral("error"),
                           .mode = QStringLiteral("live"),
                           .diagnostic = QStringLiteral("state is corrupt or unreadable"),
                       },
                   },
                   true);
  }
  QJsonObject remaining;
  QList<Output> outputs;
  const QString operation = "revert";
  Transaction transaction{options, operation, *state, remaining, outputs};
  auto& undo = transaction.undo;
  DesktopSettings settings;
  const QJsonObject entries = state->value(QStringLiteral("entries")).toObject();
  for (auto iterator = entries.begin(); iterator != entries.end(); ++iterator) {
    const QJsonObject entry = iterator.value().toObject();
    if (entry.isEmpty()) {
      continue;
    }
    revertEntry(settings, iterator.key(), entry, remaining, outputs, undo);
  }
  for (const auto& failed : flushSettings(settings, undo)) {
    for (auto& output : outputs) {
      const auto entry = entries[output.name].toObject();
      if (entry["target"].toString() == failed.target && entry["key"].toString() == failed.key) {
        output.status = "error";
        output.diagnostic = "failed to commit restored settings";
        remaining[output.name] = entry;
      }
    }
    undo.removeIf([&failed](const Undo& item) { return item.target == failed.target && item.key == failed.key; });
  }
  QJsonObject updated{
      {QStringLiteral("protocol_version"), kProtocolVersion},
      {QStringLiteral("entries"), remaining},
      {QStringLiteral("backup_location"), state->value("backup_location")},
  };
  if (!writeJsonObject(statePath(), updated)) {
    outputs.append({"state", "error", "live", "failed to save remaining ownership"});
    return transaction.abort();
  }
  if (std::ranges::any_of(undo, [](const Undo& item) {
        return item.kind == Undo::Kind::File || item.kind == Undo::Kind::LabwcFont ||
               item.kind == Undo::Kind::LabwcOverride;
      })) {
    reloadLabwc(outputs);
  }
  const bool error =
      std::ranges::any_of(outputs, [](const Output& output) { return output.status == QStringLiteral("error"); });
  return respond(options, QStringLiteral("revert"), outputs, error);
}

int query(const QString& appearance, const QStringList& arguments) {
  const qsizetype field_index = arguments.indexOf(QStringLiteral("--field"));
  const auto snapshot = loadSnapshot(appearance);
  if (field_index < 0 || field_index + 1 >= arguments.size() ||
      arguments[field_index + 1] != QStringLiteral("cursor-theme") || !snapshot) {
    return 1;
  }
  QFile standard_output;
  if (!standard_output.open(stdout, QIODevice::WriteOnly)) {
    return 1;
  }
  standard_output.write(QByteArray::fromStdString(snapshot->snapshot.cursor_theme));
  standard_output.write("\n");
  return 0;
}

}  // namespace Adapter
