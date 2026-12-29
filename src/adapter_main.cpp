#ifdef HOLONIGHT_HAVE_KCONFIG
#include <KConfigGui>
#endif
#include "adapter.h"
#include "labwc_adapter.h"

#include <QCoreApplication>
#include <QDir>
#include <QLockFile>

namespace Adapter {
std::optional<int> parseReplacementPolicy(AdapterOptions& options, const QStringList& arguments,
                                          const QString& operation) {
  const auto policyIndex = arguments.indexOf("--policy");
  if (policyIndex >= 0) {
    if (operation != "apply" || policyIndex + 1 >= arguments.size() ||
        (arguments[policyIndex + 1] != "preserve" && arguments[policyIndex + 1] != "replace")) {
      return respond(options, operation,
                     {{.name = "cli", .status = "error", .mode = "live", .diagnostic = "invalid apply policy"}}, true);
    }
    options.policy = arguments[policyIndex + 1] == "replace" ? ApplyPolicy::Replace : ApplyPolicy::Preserve;
  }
  return std::nullopt;
}

int run(int argc, char* argv[]) {  // NOLINT(bugprone-exception-escape)
  AdapterOptions options;
  QCoreApplication application(argc, argv);
#ifdef HOLONIGHT_HAVE_KCONFIG
  // ConfigGui registers the QFont codecs used by KConfigGroup at library load time.
  Q_UNUSED(KConfigGui::hasSessionConfig())
#endif
  const QStringList arguments = QCoreApplication::arguments();
  if (arguments.size() < 2) {
    return respond(options, QStringLiteral("unknown"),
                   {
                       {
                           .name = QStringLiteral("cli"),
                           .status = QStringLiteral("error"),
                           .mode = QStringLiteral("live"),
                           .diagnostic = QStringLiteral("an operation is required"),
                       },
                   },
                   true);
  }
  const QString& operation = arguments[1];
  if (operation == "capabilities") {
    return respond(options, operation, {});
  }
  if (const auto error = parseReplacementPolicy(options, arguments, operation)) {
    return *error;
  }
  const auto labwc_index = arguments.indexOf("--labwc-config");
  if (labwc_index >= 0) {
    if (labwc_index + 1 >= arguments.size()) {
      return respond(
          options, operation,
          {{.name = "cli", .status = "error", .mode = "live", .diagnostic = "--labwc-config requires a directory"}},
          true);
    }
    options.labwc_config = QDir(arguments[labwc_index + 1]).absolutePath();
  }
  options.require_reload = arguments.contains("--require-reload");
  options.reload_native = arguments.contains("--reload-native");
  QDir().mkpath(QFileInfo(statePath()).absolutePath());
  QLockFile lock(statePath() + ".lock");
  if (operation != "query" && !lock.tryLock(10000)) {
    return respond(
        options, operation,
        {{.name = "state", .status = "error", .mode = "live", .diagnostic = "adapter state lock is unavailable"}},
        true);
  }
  if (operation != "query" && !recoverLabwc()) {
    return respond(
        options, operation,
        {
            {
                .name = "labwc/recovery",
                .status = "error",
                .mode = "live",
                .diagnostic = "interrupted labwc update could not be recovered; external changes were preserved",
            },
        },
        true);
  }
  if (operation == "labwc-titlebar-get" || operation == "labwc-titlebar-set") {
    return labwcTitlebar(options, arguments);
  }
  if (const auto state = readJsonObject(statePath()); state) {
    if (operation != "query") {
      const auto entries = state->value("entries");
      if (!entries.isUndefined() && !entries.isObject())
        return respond(options, operation, {{"state", "error", "live", "invalid ownership entries"}}, true);
      for (const auto& value : entries.toObject()) {
        if (value.isNull()) continue;
        const auto entry = value.toObject();
        if (!undoKind(entry["kind"].toString()) || !entry["last"].isString() || !entry["target"].isString())
          return respond(options, operation,
                         {{"state", "error", "live", "unknown backend kind or malformed ownership entry"}}, true);
      }
    }
    options.backup_location = state->value("backup_location").toString();
  }
  if (operation == QStringLiteral("status")) {
    const qsizetype index = arguments.indexOf(QStringLiteral("--appearance"));
    if (index >= 0 && index + 1 >= arguments.size()) {
      return respond(options, operation,
                     {
                         {
                             .name = QStringLiteral("cli"),
                             .status = QStringLiteral("error"),
                             .mode = QStringLiteral("live"),
                             .diagnostic = QStringLiteral("--appearance requires a path"),
                         },
                     },
                     true);
    }
    if (index < 0 && managedLabwc() && effectiveLabwcPath() != "native") {
      return status(options,
                    qEnvironmentVariable("HOLONIGHT_APPEARANCE_FILE", configHome() + "/holonight/appearance.toml"));
    }
    return status(options, index < 0 ? std::nullopt : std::optional<QString>(arguments[index + 1]));
  }
  if (operation == QStringLiteral("revert")) {
    return revert(options);
  }
  const qsizetype appearance_index = arguments.indexOf(QStringLiteral("--appearance"));
  if (appearance_index < 0 || appearance_index + 1 >= arguments.size()) {
    return respond(options, operation,
                   {
                       {
                           .name = QStringLiteral("cli"),
                           .status = QStringLiteral("error"),
                           .mode = QStringLiteral("live"),
                           .diagnostic = QStringLiteral("--appearance requires a path"),
                       },
                   },
                   true);
  }
  const QString& appearance = arguments[appearance_index + 1];
  if (operation == "apply" || operation == "labwc-render") {
    return apply(options, appearance, operation);
  }
  if (operation == QStringLiteral("query")) {
    return query(appearance, arguments);
  }
  return respond(options, operation,
                 {
                     {
                         .name = QStringLiteral("cli"),
                         .status = QStringLiteral("error"),
                         .mode = QStringLiteral("live"),
                         .diagnostic = QStringLiteral("unknown operation"),
                     },
                 },
                 true);
}

}  // namespace Adapter
int main(int argc, char* argv[]) { return Adapter::run(argc, argv); }
