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
  auto parsed = Holonight::Adapters::parseSemanticAppearance(
      std::string_view(wire.constData(), static_cast<std::size_t>(wire.size())));
  if (!parsed) {
    return std::unexpected(QStringLiteral("semantic appearance v1 validation failed"));
  }
  CanonicalInput input{.document = loaded.value->snapshot, .target = *target.value, .appearance = *resolved.value};
  if (!canonicalCurrent(path, input)) {
    return std::unexpected(QStringLiteral("canonical appearance changed while loading"));
  }
  return LoadedAppearance{.snapshot = std::move(*parsed.value), .input = std::move(input)};
}

ReadResult currentForUndo(DesktopSettings& settings, const Undo& item) {
  switch (item.kind) {
    case Undo::Kind::Gtk:
      return settings.gtk(item.target).value(item.key);
    case Undo::Kind::Kde:
      return settings.kde(item.target).value(item.key);
    case Undo::Kind::GSettings:
      return settings.gsettings.read(item.target);
    case Undo::Kind::File:
      return readText(item.target);
    case Undo::Kind::LabwcOverride:
    case Undo::Kind::LabwcFont:
      return labwcCurrent({
          {"kind", item.kind == Undo::Kind::LabwcOverride ? "labwc-override" : "labwc-font"},
          {"target", item.target},
          {"key", item.key},
      });
  }
  return std::unexpected(ReadError::InvalidFormat);
}

[[nodiscard]] bool restoreOne(DesktopSettings& settings, const Undo& item) {
  if (item.written) {
    const auto current = currentForUndo(settings, item);
    if (!current || *current != item.written) {
      return false;
    }
  }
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
  auto flush = [&](auto& documents, Undo::Kind kind) {
    for (auto& [path, doc] : documents) {
      if (doc.commit(path)) {
        continue;
      }
      for (const auto& item : undo) {
        if (item.kind == kind && item.target == path && doc.changes.contains(item.key)) {
          failed.append(item);
        }
      }
    }
  };
  flush(settings.configs, Undo::Kind::Kde);
  flush(settings.documents, Undo::Kind::Gtk);
  const auto failures = settings.gsettings.commit();
  for (const auto& item : undo) {
    if (item.kind == Undo::Kind::GSettings && failures.contains(item.target)) {
      failed.append(item);
    }
  }
  return failed;
}

[[nodiscard]] QList<Undo> restoreUndo(const QList<Undo>& undo) {
  QList<Undo> failed;
  // Reverse the committed batches as well as the mutations within each batch.
  auto remaining = undo.size();
  while (remaining > 0) {
    DesktopSettings settings;
    const auto& last = undo.at(remaining - 1);
    const auto end = remaining;
    while (remaining > 0 && undo.at(remaining - 1).kind == last.kind &&
           (last.kind == Undo::Kind::GSettings || undo.at(remaining - 1).target == last.target)) {
      const auto& item = undo.at(--remaining);
      if (!restoreOne(settings, item)) {
        failed.append(item);
      }
    }
    failed.append(flushSettings(settings, undo.sliced(remaining, end - remaining)));
  }
  return failed;
}

struct Transaction {
  AdapterOptions options;
  QString operation;
  QJsonObject previous;
  QJsonObject pending;
  QList<Output> outputs;
  QList<Undo> undo;
  bool existed = QFileInfo::exists(statePath());
  bool published = false;

  [[nodiscard]] int abort(bool reload = false) {
    const auto failed = restoreUndo(undo);
    auto retry = previous["entries"].toObject();
    for (const auto& item : failed) {
      outputs.append({
          .name = "rollback/" + item.target + "/" + item.key,
          .status = "error",
          .mode = "live",
          .diagnostic = "failed to restore previous value",
      });
      // The labwc journal already holds both sides of this change. Keeping
      // the old ownership lets recovery restore the correct baseline.
      if (item.kind == Undo::Kind::File || item.kind == Undo::Kind::LabwcFont ||
          item.kind == Undo::Kind::LabwcOverride) {
        continue;
      }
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
    if (!saved) {
      outputs.append(
          {.name = "state", .status = "error", .mode = "live", .diagnostic = "failed to persist rollback ownership"});
    }
    bool complete = failed.isEmpty() && saved;
    if (complete && !finishLabwcRecovery()) {
      outputs.append({
          .name = "labwc/recovery",
          .status = "error",
          .mode = "live",
          .diagnostic = "rollback cleanup incomplete; journal retained",
      });
      complete = false;
    }
    if (reload) {
      outputs.append({
          .name = "labwc/rollback",
          .status = complete ? "restored" : "error",
          .mode = "live",
          .diagnostic = complete ? "Reload failed. Restored the previous projection."
                                 : "Reload failed and rollback is incomplete.",
      });
    }
    return respond(options, operation, outputs, true);
  }
  [[nodiscard]] int sourceChanged() {
    outputs.append({
        .name = "canonical",
        .status = "error",
        .mode = "live",
        .diagnostic = "appearance changed during application; the external document was preserved",
    });
    return abort();
  }
};

bool reloadProjection(const AdapterOptions& options, bool render, const QList<Undo>& undo, QList<Output>& outputs) {
  if (render && (options.require_reload || options.reload_native)) {
    outputs.append({
        .name = "labwc/native",
        .status = "applied",
        .mode = "live",
        .diagnostic = {},
    });
    return reloadLabwc(outputs) || !options.require_reload;
  }
  if ((!render || qEnvironmentVariableIsSet("LABWC_PID")) && std::ranges::any_of(undo, [](const Undo& item) {
        return item.kind == Undo::Kind::File || item.kind == Undo::Kind::LabwcFont ||
               item.kind == Undo::Kind::LabwcOverride;
      })) {
    reloadLabwc(outputs);
  }
  return true;
}

int apply(const AdapterOptions& options, const QString& appearance, const QString& operation) {
  const bool render = operation == "labwc-render";
  if (render && (!managedLabwc() || effectiveLabwcPath() == "native")) {
    return respond(
        options, operation,
        {{.name = "labwc/config", .status = "error", .mode = "live", .diagnostic = "managed session path required"}},
        true);
  }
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
  const auto& state_document = options.ownership;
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

  GSettingsBackend backend;
  auto context = options;
  if (options.replace()) {
    const auto backup = prepareReplacementBackup(backend, options, projection, input);
    if (!backup) {
      return respond(options, operation, {backup.error()}, true);
    }
    context.backup_location = *backup;
  }
  Transaction transaction{
      .options = context,
      .operation = operation,
      .previous = *state_document,
      .pending = state["entries"].toObject(),
  };
  auto& outputs = transaction.outputs;
  auto& undo = transaction.undo;
  auto& entries = transaction.pending;
  for (const auto& name : entries.keys()) {
    if (entries.value(name).isNull()) {
      entries.remove(name);
    }
  }
  if (!render && (!applyGSettings(backend, options, projection, entries, outputs, undo) ||
                  !applyGtkSettings(options, projection, entries, outputs, undo) ||
                  !applyKdeSettings(options, snapshot->snapshot, entries, outputs, undo))) {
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
  if (state != *state_document && !writeJsonObject(statePath(), state)) {
    outputs.append({
        .name = QStringLiteral("state"),
        .status = QStringLiteral("error"),
        .mode = QStringLiteral("live"),
        .diagnostic = QStringLiteral("adapter state could not be stored atomically"),
    });
    return transaction.abort();
  }
  transaction.published = state != *state_document;
  if (!canonicalCurrent(appearance, input)) {
    return transaction.sourceChanged();
  }
  if (!reloadProjection(options, render, undo, outputs)) {
    return transaction.abort(true);
  }
  if (!canonicalCurrent(appearance, input)) {
    return transaction.sourceChanged();
  }
  if (!finishLabwcRecovery()) {
    outputs.append({
        .name = "labwc/recovery",
        .status = "error",
        .mode = "live",
        .diagnostic = "cleanup incomplete; journal retained",
    });
    return respond(context, operation, outputs, true);
  }
  if (render) {
    return respond(context, operation, outputs);
  }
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
  const auto kind = undoKind(entry["kind"].toString());
  const QString target = entry.value(QStringLiteral("target")).toString();
  const QString key = entry.value(QStringLiteral("key")).toString();
  if (kind == Undo::Kind::File || kind == Undo::Kind::LabwcFont || kind == Undo::Kind::LabwcOverride) {
    return labwcCurrent(entry);
  }
  if (kind == Undo::Kind::Gtk) {
    return settings.gtk(target).value(key);
  }
  if (kind == Undo::Kind::Kde) {
    return settings.kde(target).value(key);
  }
  if (kind != Undo::Kind::GSettings) {
    return std::unexpected(ReadError::InvalidFormat);
  }
  return settings.gsettings.read(target, present);
}

bool setEntryValue(DesktopSettings& settings, const QJsonObject& entry, const std::optional<QString>& value) {
  const auto kind = undoKind(entry["kind"].toString());
  const QString target = entry.value(QStringLiteral("target")).toString();
  const QString key = entry.value(QStringLiteral("key")).toString();
  if (kind == Undo::Kind::File || kind == Undo::Kind::LabwcFont || kind == Undo::Kind::LabwcOverride) {
    return labwcSet(entry, value);
  }
  if (kind == Undo::Kind::Gtk) {
    settings.gtk(target).changes[key] = value;
    return true;
  }
  if (kind == Undo::Kind::Kde) {
    return settings.kde(target).stage(key, value);
  }
  return kind == Undo::Kind::GSettings &&
         settings.gsettings.stage(target, entry["original_user_set"].toBool(true) ? value : std::nullopt);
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
                                           const Holonight::ResolvedAppearance* appearance,
                                           std::map<QString, QString>& expected) {
  QMap<QString, QByteArray> labwcFiles;
  const auto labwcValues =
      appearance != nullptr ? labwcExpected(options, *appearance, &labwcFiles) : QMap<QString, QString>{};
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
      .status = !stale && current == entry.value(QStringLiteral("last")).toString() ? QStringLiteral("applied")
                                                                                    : QStringLiteral("conflict"),
      .mode = mode,
      .diagnostic = kind.startsWith("labwc-") && current != entry.value(QStringLiteral("last")).toString()
                        ? QStringLiteral("Labwc ownership conflict: field %1 at %2; expected last-written value "
                                         "[%3], actual [%4]. Whole labwc update will be skipped until reconciled.")
                              .arg(name.mid(11), entry["target"].toString(), entry["last"].toString(),
                                   current.value_or(QStringLiteral("<missing>")))
                        : statusDiagnostic(disabled, redirected, stale, current.has_value()),
  };
}

void appendStatus(const AdapterOptions& options, const QJsonObject& entries, bool selected,
                  const std::optional<Snapshot>& snapshot, const std::map<QString, QString>& expected,
                  QList<Output>& outputs) {
  DesktopSettings settings;

  for (auto iterator = entries.begin(); iterator != entries.end(); ++iterator) {
    const QJsonObject entry = iterator.value().toObject();
    if (entry.isEmpty() ||
        (managedLabwc() && iterator.key().startsWith("labwc/") && (!selected || entry["kind"] != "labwc-file"))) {
      continue;
    }
    outputs.append(statusEntry(settings, options, iterator.key(), entry, selected, snapshot, expected));
  }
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
  const auto& state = options.ownership;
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
    if (!rendered) {
      return respond(options, "status", outputs, true);
    }
    selected = rendered->holo_night;
    const bool current = fileValue(effectiveLabwcPath()) == rendered->xml;
    outputs.append({
        .name = "labwc/config",
        .status = current ? "unchanged" : "conflict",
        .mode = "live",
        .diagnostic = current ? "" : "effective configuration needs reconciliation",
    });
  }
  auto labwcFiles = labwcStatusFiles(options, *state, appearance ? &input.appearance : nullptr, expected);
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
  appendStatus(options, state->value("entries").toObject(), selected, snapshot, expected, outputs);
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
  if (current != last) {
    const auto before = kind == "labwc-override" && current ? fileValue(target) : std::nullopt;
    if (kind == "labwc-override" && !releaseChangedOverride(entry)) {
      remaining[name] = entry;
      outputs.append({.name = name, .status = "error", .mode = mode, .diagnostic = "override restore failed"});
      return;
    }

    if (before && fileValue(target) != before) {
      undo.append({.kind = Undo::Kind::File, .target = target, .key = {}, .value = before});
    }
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
  const auto& state = options.ownership;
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

  const QString operation = "revert";
  Transaction transaction{
      .options = options,
      .operation = operation,
      .previous = *state,
  };
  auto& outputs = transaction.outputs;
  auto& undo = transaction.undo;
  auto& remaining = transaction.pending;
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
  // Labwc writes immediately. The other backends commit in flushSettings order.
  std::ranges::stable_sort(undo, {}, [](const Undo& item) {
    switch (item.kind) {
      case Undo::Kind::GSettings:
        return 3;
      case Undo::Kind::Gtk:
        return 2;
      case Undo::Kind::Kde:
        return 1;
      default:
        return 0;
    }
  });
  QJsonObject updated{
      {QStringLiteral("protocol_version"), kProtocolVersion},
      {QStringLiteral("entries"), remaining},
      {QStringLiteral("backup_location"), state->value("backup_location")},
  };
  if (updated != *state && !writeJsonObject(statePath(), updated)) {
    outputs.append(
        {.name = "state", .status = "error", .mode = "live", .diagnostic = "failed to save remaining ownership"});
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
