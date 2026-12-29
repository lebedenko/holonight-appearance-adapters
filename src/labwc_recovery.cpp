#include "labwc_recovery.h"

#include "adapter.h"
#include "labwc_adapter.h"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>

#include <algorithm>

namespace Adapter {
QString labwcRecoveryPath() { return statePath() + ".labwc-recovery.json"; }
[[nodiscard]] bool finishLabwcRecovery() {
  const auto journal = readJsonObject(labwcRecoveryPath());
  if (!journal) {
    return false;
  }
  if (journal->isEmpty()) {
    return !QFileInfo::exists(labwcRecoveryPath());
  }
  const auto directory = journal->value("directory").toString();
  const auto backup = journal->value("backup").toString();
  if (!backup.isEmpty() && QDir(backup).exists() && !QDir(directory).exists()) {
    return false;
  }
  for (const auto& key : {"stage", "backup"}) {
    const auto path = journal->value(key).toString();
    if (path.isEmpty()) {
      continue;
    }
    if (QFileInfo(path).isSymLink() ||
        (QFileInfo::exists(path) && (!QFileInfo(path).isDir() || !QDir(path).removeRecursively()))) {
      return false;
    }
  }
  return QFile::remove(labwcRecoveryPath());
}
bool recoverLabwc() {
  const auto journal = readJsonObject(labwcRecoveryPath());
  if (!journal) {
    return false;
  }
  if (journal->isEmpty()) {
    return true;
  }
  const auto state = readJsonObject(statePath());
  if (!state) {
    return false;
  }
  const auto intended = journal->value("entries").toObject();
  const auto committedEntries = state->value("entries").toObject();
  bool committed = true;
  for (auto it = intended.begin(); it != intended.end(); ++it) {
    if (committedEntries[it.key()] != it.value()) {
      committed = false;
    }
  }
  if (committed) {
    return finishLabwcRecovery();
  }
  const QString directory = journal->value("directory").toString();
  const QString backup = journal->value("backup").toString();
  if (!backup.isEmpty() && !directory.isEmpty() && !QDir(directory).exists() && QDir(backup).exists() &&
      !QDir().rename(backup, directory)) {
    return false;
  }
  const auto before = journal->value("before").toObject();
  for (auto it = before.begin(); it != before.end(); ++it) {
    const auto entry = it.value().toObject();
    const auto result = labwcCurrent(entry);
    if (!result) {
      return false;
    }
    const auto& current = *result;
    const auto original = originalValue(entry, std::nullopt);
    if (current == original) {
      continue;
    }
    if (managedLabwc() && entry["kind"] != "labwc-file") {
      return false;
    }
    if (current != entry["last"].toString() || !labwcSet(entry, original)) {
      return false;
    }
  }
  return finishLabwcRecovery();
}
bool stageLabwcFiles(const QString& directory, const QMap<QString, QByteArray>& files, const QString& stagePath) {
  const auto existing = QDir(directory).entryInfoList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden);
  for (const auto& file : existing) {
    if (!file.isFile() || file.isSymLink()) {
      return false;
    }
    if (files.contains(file.fileName())) {
      continue;
    }
    if (!QFile::copy(file.filePath(), stagePath + '/' + file.fileName())) {
      return false;
    }
  }
  for (auto it = files.begin(); it != files.end(); ++it) {
    if (!setFileValue(stagePath + '/' + it.key(), QString::fromUtf8(it.value()))) {
      return false;
    }
  }
  return true;
}
bool commitLabwcFields(const QJsonObject& intended, const QList<Undo>& planned, QList<Undo>& undo) {
  for (auto it = intended.begin(); it != intended.end(); ++it) {
    const auto entry = it.value().toObject();
    if (entry["kind"] == "labwc-file") {
      continue;
    }
    const auto found = std::ranges::find_if(planned, [&entry](const Undo& item) {
      return item.target == entry["target"].toString() && item.key == entry["key"].toString();
    });
    if (found == planned.end()) {
      continue;
    }
    if (!labwcSet(entry, entry["last"].toString())) {
      return false;
    }
    undo.append(*found);
  }
  return true;
}
bool commitLabwcFiles(const QString& directory, const QList<Undo>& planned, QList<Undo>& undo,
                      const QJsonObject& before, const QJsonObject& intended, const QMap<QString, QByteArray>& files) {
  std::optional<QTemporaryDir> stage;
  QString backup;
  if (std::ranges::any_of(planned, [](const Undo& item) { return item.kind == Undo::Kind::File; })) {
    const auto parent = QFileInfo(directory).absolutePath();
    if (!QDir().mkpath(parent)) {
      return false;
    }
    stage.emplace(parent + "/.holonight-stage-XXXXXX");
    if (!stage->isValid() || !stageLabwcFiles(directory, files, stage->path())) {
      return false;
    }
    backup = stage->path() + "-previous";
  }

  if (!writeJsonObject(labwcRecoveryPath(), {
                                                {"entries", intended},
                                                {"before", before},
                                                {"directory", directory},
                                                {"backup", backup},
                                                {"stage", stage ? stage->path() : QString{}},
                                            })) {
    return false;
  }
  if (stage) {
    stage->setAutoRemove(false);
    const bool exists = QDir(directory).exists();
    if (exists && !QDir().rename(directory, backup)) {
      return false;
    }
    if (!QDir().rename(stage->path(), directory)) {
      if (exists && !QDir().rename(backup, directory)) {
        return false;
      }
      return false;
    }
  }
  for (const auto& item : planned) {
    if (item.kind == Undo::Kind::File) {
      undo.append(item);
    }
  }
  return commitLabwcFields(intended, planned, undo);
}

}  // namespace Adapter
