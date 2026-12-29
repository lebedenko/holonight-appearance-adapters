QString labwcDirectory(const AdapterOptions& options) {
  if (!options.labwc_config.isEmpty()) {
    return options.labwc_config;
  }
  auto managed = qEnvironmentVariable("HOLONIGHT_LABWC_CONFIG_DIR");
  if (!managed.isEmpty()) {
    return managed;
  }
  QStringList dirs{configHome()};
  dirs += qEnvironmentVariable("XDG_CONFIG_DIRS", "/etc/xdg").split(':', Qt::SkipEmptyParts);
  for (const auto& dir : dirs) {
    if (QFileInfo::exists(dir + "/labwc/rc.xml")) {
      return dir + "/labwc";
    }
  }
  return configHome() + "/labwc";
}
bool labwcUsesPackagedConfig(const AdapterOptions& options) {
  const auto packaged = qEnvironmentVariable("HOLONIGHT_LABWC_PACKAGED_CONFIG_DIR");
  if (packaged.isEmpty()) {
    return false;
  }
  const auto directory = QFileInfo(labwcDirectory(options)).canonicalFilePath();
  return !directory.isEmpty() && directory == QFileInfo(packaged).canonicalFilePath();
}
QString labwcThemeDirectory() {
  return qEnvironmentVariable("XDG_DATA_HOME", QDir::homePath() + "/.local/share") + "/themes/HoloNight/labwc";
}
std::optional<QString> fileValue(const QString& path) {
  QFile file(path);
  if (!file.open(QIODevice::ReadOnly)) {
    return std::nullopt;
  }
  return QString::fromUtf8(file.readAll());
}
bool setFileValue(const QString& path, const std::optional<QString>& value) {
  if (!value) {
    return !QFileInfo::exists(path) || QFile::remove(path);
  }
  if (!QDir().mkpath(QFileInfo(path).absolutePath())) {
    return false;
  }
  QSaveFile file(path);
  if (!file.open(QIODevice::WriteOnly)) {
    return false;
  }
  const auto bytes = value->toUtf8();
  return file.write(bytes) == bytes.size() && file.commit();
}
bool labwcDocument(const QString& path, QDomDocument& doc) {
  QFile file(path);
  if (!file.open(QIODevice::ReadOnly)) {
    return false;
  }
  return static_cast<bool>(doc.setContent(&file)) &&
         (doc.documentElement().tagName() == "labwc_config" || doc.documentElement().tagName() == "openbox_config");
}
QDomElement fontElement(QDomDocument& doc, const QString& place) {
  const auto theme = doc.documentElement().firstChildElement("theme");
  for (auto font = theme.firstChildElement("font"); !font.isNull(); font = font.nextSiblingElement("font")) {
    if (font.attribute("place") == place) {
      return font;
    }
  }
  return {};
}
// File path followed by the XML key, matching the other adapter accessors.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
std::optional<QString> labwcFontValue(const QString& path, const QString& key) {
  QDomDocument doc;
  if (!labwcDocument(path, doc)) {
    return std::nullopt;
  }
  const auto element = fontElement(doc, key.section('/', 0, 0)).firstChildElement(key.section('/', 1, 1));
  return element.isNull() ? std::nullopt : std::optional<QString>(element.text());
}
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
bool setLabwcFontValue(const QString& path, const QString& key, const std::optional<QString>& value) {
  QDomDocument doc;
  if (!labwcDocument(path, doc)) {
    return false;
  }
  auto theme = doc.documentElement().firstChildElement("theme");
  auto font = fontElement(doc, key.section('/', 0, 0));
  if (font.isNull()) {
    if (!value) {
      return true;
    }
    font = doc.createElement("font");
    font.setAttribute("place", key.section('/', 0, 0));
    theme.appendChild(font);
  }
  auto element = font.firstChildElement(key.section('/', 1, 1));
  if (!element.isNull()) {
    font.removeChild(element);
  }
  if (value) {
    element = doc.createElement(key.section('/', 1, 1));
    element.appendChild(doc.createTextNode(*value));
    font.appendChild(element);
  }
  if (!font.hasChildNodes()) {
    theme.removeChild(font);
  }
  return setFileValue(path, doc.toString(2));
}
const QString overrideBegin = "# BEGIN HoloNight appearance\n";
const QString overrideEnd = "# END HoloNight appearance\n";
std::optional<QString> overrideValue(const QString& path) {
  const auto file = fileValue(path);
  if (!file) {
    return std::nullopt;
  }
  const auto begin = file->indexOf(overrideBegin);
  const auto end = file->indexOf(overrideEnd, begin);
  if (begin < 0 || end < 0) {
    return std::nullopt;
  }
  return file->mid(begin, end + overrideEnd.size() - begin);
}
bool setOverrideValue(const QString& path, const std::optional<QString>& value) {
  QString file = fileValue(path).value_or(QString{});
  const auto old = overrideValue(path);
  if ((file.contains(overrideBegin) || file.contains(overrideEnd)) && !old) {
    return false;
  }
  if (old) {
    file.remove(file.indexOf(overrideBegin), old->size());
  }
  if (value) {
    if (!file.isEmpty() && !file.endsWith('\n')) {
      file += '\n';
    }
    file += *value;
  }
  return setFileValue(path, file);
}
// Restore individual unchanged assignments while retaining edits made inside the block.
bool releaseChangedOverride(const QJsonObject& entry) {
  const QString path = entry["target"].toString();
  const auto current = overrideValue(path);
  if (!current) {
    return true;
  }
  const QStringList managed = entry["last"].toString().split('\n');
  QStringList retained;
  for (const auto& line : current->split('\n')) {
    if (line.isEmpty() || line == overrideBegin.trimmed() || line == overrideEnd.trimmed()) {
      continue;
    }
    if (!managed.contains(line)) {
      retained.append(line);
    }
  }
  auto file = fileValue(path).value_or(QString{});
  file.remove(file.indexOf(*current), current->size());
  const auto original = originalValue(entry, std::nullopt);
  if (original) {
    file += *original;
  }
  if (retained.isEmpty()) {
    return setFileValue(path, file);
  }
  if (!file.isEmpty() && !file.endsWith('\n')) {
    file += '\n';
  }
  return setFileValue(path, file + retained.join('\n') + '\n');
}
ReadResult labwcCurrent(const QJsonObject& entry) {
  const auto path = entry["target"].toString();
  const auto text = readText(path);
  if (!text || !*text || entry["kind"] == "labwc-file") return text;
  if (entry["kind"] == "labwc-font") {
    QDomDocument doc;
    if (!labwcDocument(path, doc)) return std::unexpected(ReadError::InvalidFormat);
    const auto key = entry["key"].toString();
    const auto element = fontElement(doc, key.section('/', 0, 0)).firstChildElement(key.section('/', 1, 1));
    return element.isNull() ? SettingValue{} : SettingValue(element.text());
  }
  if (entry["kind"] != "labwc-override") return std::unexpected(ReadError::InvalidFormat);
  if (((*text)->contains(overrideBegin) || (*text)->contains(overrideEnd)) && !overrideValue(path))
    return std::unexpected(ReadError::InvalidFormat);
  return overrideValue(path);
}
bool labwcSet(const QJsonObject& entry, const std::optional<QString>& value) {
  if (entry["kind"] == "labwc-override") {
    return setOverrideValue(entry["target"].toString(), value);
  }
  return entry["kind"].toString() == "labwc-file"
             ? setFileValue(entry["target"].toString(), value)
             : setLabwcFontValue(entry["target"].toString(), entry["key"].toString(), value);
}
QString effectiveLabwcPath() { return qEnvironmentVariable("HOLONIGHT_LABWC_EFFECTIVE_CONFIG"); }

bool managedLabwc() { return !effectiveLabwcPath().isEmpty(); }

// labwc reads all keyboard sections, matching element names case insensitively.
// Keep the sections (and their attributes), but replace their bindings as one set.
QDomElement managedKeyboard(QDomDocument& doc) {
  auto root = doc.documentElement();
  for (auto group = root.firstChildElement(); !group.isNull(); group = group.nextSiblingElement()) {
    if (group.tagName().compare("keyboard", Qt::CaseInsensitive) != 0) continue;
    for (auto child = group.firstChildElement(); !child.isNull();) {
      const auto next = child.nextSiblingElement();
      const auto tag = child.tagName().toLower();
      if (tag == "keybind" || tag == "default") group.removeChild(child);
      child = next;
    }
  }
  auto keyboard = root.firstChildElement("keyboard");
  if (keyboard.isNull()) keyboard = root.appendChild(doc.createElement("keyboard")).toElement();
  // Explicit defaults precede overrides. An actionless keybind removes a default
  // during labwc deduplication, after the implicit fallback has been evaluated.
  keyboard.appendChild(doc.createElement("default"));
  return keyboard;
}

QString labwcKey(const QString& combo) {
  static const QMap<QString, QString> modifiers{{"Super", "W"}, {"Ctrl", "C"}, {"Alt", "A"}, {"Shift", "S"}};
  auto parts = combo.split('+');
  for (qsizetype i = 0; i + 1 < parts.size(); ++i) parts[i] = modifiers.value(parts[i]);
  return parts.join('-');
}

bool projectShortcuts(QDomDocument& doc, QList<Output>& outputs) {
  const auto profile = HoloNight::Config::readShortcuts();
  if (!profile) {
    outputs.append({"labwc/shortcuts", "error", "live", "Invalid or unreadable shortcuts.toml"});
    return false;
  }
  if (!profile.value->enabled) return true;
  QList<KeyboardShortcuts::Binding> bindings;
  for (const auto& [id, combos] : profile.value->bindings) {
    const auto action = QString::fromStdString(id);
    if (combos.empty()) bindings.append({action, {}, false});
    for (const auto& combo : combos) {
      bindings.append({action, QString::fromStdString(combo), profile.value->approved.contains(combo)});
    }
  }
  const auto session = qEnvironmentVariable("HOLONIGHT_LABWC_VARIANT") == "desktop" ? "desktop" : "labwc";
  const auto projection = KeyboardShortcuts::render(session, bindings, {});
  for (const auto& [combo, conflict] : projection.conflicts.asKeyValueRange()) {
    outputs.append({"labwc/shortcuts/" + combo, "conflict", "live", conflict});
  }
  auto keyboard = managedKeyboard(doc);
  for (const auto& [combo, id] : projection.effective.asKeyValueRange()) {
    auto keybind = doc.createElement("keybind");
    keybind.setAttribute("key", labwcKey(combo));
    keyboard.appendChild(keybind);
    if (id.isEmpty()) continue;
    const auto attributes = KeyboardShortcuts::labwcAction(id);
    if (!attributes.contains("name")) {
      outputs.append({"labwc/shortcuts", "error", "live", "No labwc mapping for " + id});
      return false;
    }
    auto action = doc.createElement("action");
    for (const auto& [name, value] : attributes.asKeyValueRange()) action.setAttribute(name, value);
    keybind.appendChild(action);
  }
  return true;
}

std::optional<ManagedLabwc> renderLabwc(const AdapterOptions& options, const Holonight::ResolvedAppearance& appearance,
                                        const QJsonObject& entries, QList<Output>& outputs) {
  const auto source = labwcDirectory(options) + "/rc.xml";
  const QFileInfo target(effectiveLabwcPath());
  const QFileInfo parent(target.absolutePath());
  const auto runtime = QFileInfo(qEnvironmentVariable("XDG_RUNTIME_DIR")).canonicalFilePath();
  if ((target.exists() && (!target.isFile() || target.ownerId() != getuid() || !target.isReadable())) ||
      runtime.isEmpty() || !target.isAbsolute() || target.fileName() != "rc.xml" || target.isSymLink() ||
      !parent.fileName().startsWith("holonight-session-") || parent.isSymLink() ||
      parent.dir().canonicalPath() != runtime || parent.ownerId() != getuid() ||
      parent.permissions() & (QFile::ReadGroup | QFile::WriteGroup | QFile::ExeGroup | QFile::ReadOther |
                              QFile::WriteOther | QFile::ExeOther) ||
      parent.canonicalFilePath() == QFileInfo(labwcDirectory(options)).canonicalFilePath()) {
    outputs.append({"labwc/config", "error", "live", "invalid private session configuration path"});
    return std::nullopt;
  }

  QDomDocument doc;
  if (!labwcDocument(source, doc)) {
    outputs.append({"labwc/config", "error", "live", "invalid or unreadable " + source});
    return std::nullopt;
  }
  if (!projectShortcuts(doc, outputs)) return std::nullopt;
  // Only the first matching field was ever written by the standalone adapter.
  for (auto it = entries.begin(); it != entries.end(); ++it) {
    if (!it.key().startsWith("labwc/font/")) continue;
    const auto entry = it.value().toObject();
    if (entry["target"] != source || entry["kind"] != "labwc-font") continue;
    const auto key = it.key().mid(11);
    auto font = fontElement(doc, key.section('/', 0, 0));
    auto field = font.firstChildElement(key.section('/', 1, 1));
    if (!field.isNull() && field.text() == entry["last"].toString()) font.removeChild(field);
  }

  auto root = doc.documentElement();
  auto theme = root.firstChildElement("theme");
  if (theme.isNull()) theme = root.appendChild(doc.createElement("theme")).toElement();
  auto append = [&doc](QDomElement parent, const QString& key, const QString& value) {
    parent.appendChild(doc.createElement(key)).appendChild(doc.createTextNode(value));
  };
  // labwc applies an unqualified font to all five places, then processes
  // subsequent declarations field by field in document order.
  auto defaults = doc.createElement("font");
  append(defaults, "name", appearance.ui_font);
  append(defaults, "size", QString::number(appearance.ui_font_size));
  theme.insertBefore(defaults, theme.firstChild());
  auto inherit = [&](const QString& key, const QString& fallback) {
    QString value;
    for (auto group = theme; !group.isNull(); group = group.nextSiblingElement("theme")) {
      if (group.hasAttribute(key)) value = group.attribute(key);
      for (auto item = group.firstChildElement(key); !item.isNull(); item = item.nextSiblingElement(key))
        value = item.text().trimmed();
    }
    if (!value.isEmpty()) return value;
    append(theme, key, fallback);
    return fallback;
  };
  const bool selected = inherit("name", "HoloNight") == "HoloNight";
  inherit("icon", appearance.icon_theme);
  return ManagedLabwc{doc.toString(-1), selected};
}

bool labwcSelected(const AdapterOptions& options, QList<Output>& outputs) {
  const QString path = labwcDirectory(options) + "/rc.xml";
  QDomDocument doc;
  if (!QFileInfo::exists(path)) {
    outputs.append({
        .name = "labwc/selection",
        .status = "delegated",
        .mode = "delegated",
        .diagnostic = "select HoloNight in rc.xml to enable synchronization",
    });
    return false;
  }
  if (!labwcDocument(path, doc)) {
    outputs.append({
        .name = "labwc/selection",
        .status = "conflict",
        .mode = "live",
        .diagnostic = "rc.xml is malformed or unreadable; preserved",
    });
    return false;
  }
  const auto name = doc.documentElement().firstChildElement("theme").firstChildElement("name").text().trimmed();
  outputs.append({
      .name = "labwc/selection",
      .status = name == "HoloNight" ? "applied" : "delegated",
      .mode = "delegated",
      .diagnostic = name == "HoloNight" ? QString{} : "HoloNight is not selected; synchronization is disabled",
  });
  return name == "HoloNight";
}
void labwcOverrides(const AdapterOptions& options, const QMap<QString, QByteArray>& files, QList<Output>& outputs) {
  auto contents = fileValue(labwcDirectory(options) + "/themerc-override");
  if (!contents) {
    return;
  }
  const auto block = overrideValue(labwcDirectory(options) + "/themerc-override");
  if (block) {
    *contents = contents->mid(contents->indexOf(*block) + block->size());
  }
  QStringList overlap;
  const auto theme = QString::fromUtf8(files["themerc"]);
  for (const auto& raw : contents->split('\n')) {
    const auto key = raw.section(':', 0, 0).trimmed();
    if (!raw.contains(':') || key.startsWith('#') || key.startsWith('!')) {
      continue;
    }
    const auto pattern = QRegularExpression(QRegularExpression::wildcardToRegularExpression(key));
    for (const auto& line : theme.split('\n')) {
      if (pattern.match(line.section(':', 0, 0)).hasMatch()) {
        overlap.append(key);
        break;
      }
    }
    if (key == "border.color") {
      overlap.append(key);
    }
  }
  if (!overlap.isEmpty()) {
    outputs.append({
        .name = "labwc/overrides",
        .status = "conflict",
        .mode = "live",
        .diagnostic = "preserved themerc-override overlaps: " + overlap.join(", "),
    });
  }
}
QMap<QString, QString> labwcExpected(const AdapterOptions& options, const Holonight::ResolvedAppearance& resolved,
                                     QMap<QString, QByteArray>* filesOut) {
  auto files = Holonight::Adapters::labwcTheme(Holonight::resolveSemanticAppearance(resolved));
  QMap<QString, QString> expected;
  for (auto it = files.begin(); it != files.end(); ++it) {
    expected["labwc/file/" + it.key()] = QString::fromUtf8(it.value());
  }
  if (filesOut != nullptr) {
    *filesOut = std::move(files);
  }
  if (managedLabwc() || labwcUsesPackagedConfig(options)) {
    return expected;
  }
  for (const QString& place : {
           QStringLiteral("ActiveWindow"),
           QStringLiteral("InactiveWindow"),
           QStringLiteral("MenuItem"),
           QStringLiteral("MenuHeader"),
       }) {
    expected["labwc/font/" + place + "/name"] = resolved.ui_font;
    expected["labwc/font/" + place + "/size"] = QString::number(qRound(resolved.ui_font_size * 96.0 / 72.0));
  }
  return expected;
}
QMap<QString, QString> labwcExpected(const AdapterOptions& options, const QString& appearance,
                                     QMap<QString, QByteArray>* filesOut) {
  const auto loaded = HoloNight::Config::load(appearance.toStdString());
  if (!loaded || !loaded.value.has_value()) {
    return {};
  }
  const auto resolved = Holonight::resolveAppearance(loaded.value->appearance);
  if (!resolved || !resolved.value.has_value()) {
    return {};
  }
  return labwcExpected(options, *resolved.value, filesOut);
}

QString labwcRecoveryPath() { return statePath() + ".labwc-recovery.json"; }
[[nodiscard]] bool finishLabwcRecovery() {
  const auto journal = readJsonObject(labwcRecoveryPath());
  if (!journal) return false;
  if (journal->isEmpty()) return !QFileInfo::exists(labwcRecoveryPath());
  const auto directory = journal->value("directory").toString();
  const auto backup = journal->value("backup").toString();
  if (!backup.isEmpty() && QDir(backup).exists() && !QDir(directory).exists()) return false;
  for (const auto& key : {"stage", "backup"}) {
    const auto path = journal->value(key).toString();
    if (path.isEmpty()) continue;
    if (QFileInfo(path).isSymLink() ||
        (QFileInfo::exists(path) && (!QFileInfo(path).isDir() || !QDir(path).removeRecursively())))
      return false;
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
  if (!committed) {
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
      if (!result) return false;
      const auto& current = *result;
      const auto original = originalValue(entry, std::nullopt);
      if (current == original) {
        continue;
      }
      if (managedLabwc() && entry["kind"] != "labwc-file") return false;
      if (current != std::optional<QString>(entry["last"].toString()) || !labwcSet(entry, original)) {
        return false;
      }
    }
  }
  return finishLabwcRecovery();
}
bool isInstalledLabwcFallback(const QString& directory) {
  // A user-prefix installation can occupy the synchronized path. Recognize only
  // the complete, unchanged default fallback and retain its bytes for revert.
  bool installedFallback = false;
  const auto defaultAppearance = Holonight::resolveAppearance(HoloNight::Config::Appearance{});
  if (defaultAppearance.value.has_value()) {
    const auto fallback =
        Holonight::Adapters::labwcTheme(Holonight::resolveSemanticAppearance(*defaultAppearance.value));
    installedFallback =
        QDir(directory).entryList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden).size() ==
        fallback.size();
    for (auto iterator = fallback.begin(); iterator != fallback.end(); ++iterator) {
      if (fileValue(directory + '/' + iterator.key()) != std::optional<QString>(QString::fromUtf8(iterator.value()))) {
        installedFallback = false;
      }
    }
  }
  return installedFallback;
}
bool ownsLabwcOutputs(const QMap<QString, QString>& expected, const QJsonObject& entries, const QString& directory,
                      const QString& configPath, bool installedFallback, QList<Output>& outputs) {
  // Refuse the whole labwc transaction on any ownership conflict.
  for (auto it = expected.begin(); it != expected.end(); ++it) {
    const bool isFile = it.key().startsWith("labwc/file/");
    const auto old = entries.value(it.key()).toObject();
    const auto current =
        isFile ? fileValue(directory + '/' + it.key().mid(11)) : labwcFontValue(configPath, it.key().mid(11));
    if ((!old.isEmpty() && (old["target"].toString() != (isFile ? directory + '/' + it.key().mid(11) : configPath) ||
                            current != std::optional<QString>(old["last"].toString()))) ||
        (isFile && old.isEmpty() && !installedFallback && QFileInfo::exists(directory + '/' + it.key().mid(11)))) {
      outputs.append({
          .name = it.key(),
          .status = "conflict",
          .mode = "live",
          .diagnostic =
              QStringLiteral("Generated labwc assets preserved: field %1 at %2; expected last-written value [%3], "
                             "actual [%4]. Use Settings Reapply to replace this customization with a backup.")
                  .arg(it.key().mid(11), isFile ? directory + '/' + it.key().mid(11) : configPath,
                       old.isEmpty() ? QStringLiteral("<unowned>") : old["last"].toString(),
                       current.value_or(QStringLiteral("<missing>"))),
      });
      return false;
    }
  }
  return true;
}
bool stageLabwcFiles(const QString& directory, const QMap<QString, QByteArray>& files, const QString& stagePath) {
  const auto existing = QDir(directory).entryInfoList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden);
  for (const auto& file : existing) {
    if (!file.isFile() || file.isSymLink() || !QFile::copy(file.filePath(), stagePath + '/' + file.fileName())) {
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
bool commitLabwcFiles(const QString& directory, const QList<Undo>& planned, QList<Undo>& undo,
                      const QJsonObject& before, const QJsonObject& intended, QTemporaryDir& stage) {
  const QString backup = stage.path() + "-previous";
  if (!writeJsonObject(labwcRecoveryPath(), {
                                                {"entries", intended},
                                                {"before", before},
                                                {"directory", directory},
                                                {"backup", backup},
                                                {"stage", stage.path()},
                                            })) {
    return false;
  }
  stage.setAutoRemove(false);
  const bool exists = QDir(directory).exists();
  if (exists && !QDir().rename(directory, backup)) {
    return false;
  }
  if (!QDir().rename(stage.path(), directory)) {
    if (exists && !QDir().rename(backup, directory)) return false;
    return false;
  }
  for (const auto& item : planned) {
    if (item.kind == Undo::Kind::File) undo.append(item);
  }
  for (auto it = intended.begin(); it != intended.end(); ++it) {
    const auto entry = it.value().toObject();
    if (entry["kind"] == "labwc-file") continue;
    const auto found = std::ranges::find_if(planned, [&entry](const Undo& item) {
      return item.target == entry["target"].toString() && item.key == entry["key"].toString();
    });
    if (found == planned.end()) continue;
    if (!labwcSet(entry, entry["last"].toString())) return false;
    undo.append(*found);
  }
  return true;
}
bool recordLabwcChanges(const AdapterOptions& options, const QMap<QString, QString>& expected, const QString& directory,
                        const QString& configPath, QJsonObject& entries, QList<Undo>& undo, QJsonObject& before,
                        QJsonObject& intended) {
  bool changed = false;
  for (auto it = expected.begin(); it != expected.end(); ++it) {
    bool isFile = it.key().startsWith("labwc/file/");
    QString key = it.key().mid(11);
    QString target = isFile ? directory + '/' + key : configPath;
    const auto current = isFile ? fileValue(target) : labwcFontValue(target, key);
    const auto old = entries.value(it.key()).toObject();
    entries[it.key()] = stateEntry(baseline(options, old, current), it.value(), isFile ? "labwc-file" : "labwc-font",
                                   target, isFile ? QString{} : key);
    intended[it.key()] = entries[it.key()];
    before[it.key()] =
        stateEntry(current, it.value(), isFile ? "labwc-file" : "labwc-font", target, isFile ? QString{} : key);
    if (current != std::optional<QString>(it.value())) {
      undo.append({
          .kind = isFile ? Undo::Kind::File : Undo::Kind::LabwcFont,
          .target = target,
          .key = isFile ? QString{} : key,
          .value = current,
      });
      changed = true;
    }
  }
  return changed;
}
bool recordLabwcOverride(const AdapterOptions& options, bool assetsOwned, const QMap<QString, QByteArray>& files,
                         QJsonObject& entries, const QList<Output>& outputs, QList<Undo>& undo, QJsonObject& before,
                         QJsonObject& intended, bool& changed) {
  const QString overridePath = labwcDirectory(options) + "/themerc-override";
  const QString overrideId = "labwc/overrides/appearance";
  const auto oldOverride = entries.value(overrideId).toObject();
  const bool overrideConflict = std::ranges::any_of(
      outputs, [](const Output& output) { return output.name == "labwc/overrides" && output.status == "conflict"; });
  if (assetsOwned && (options.replace() || (!oldOverride.isEmpty() && !overrideConflict))) {
    QString desired = overrideBegin + QString::fromUtf8(files["themerc"]) + overrideEnd;
    const auto current = overrideValue(overridePath);
    if (options.replace() || !manuallyChanged(oldOverride, current)) {
      if (QFileInfo(overridePath).isSymLink()) {
        return false;
      }
      const auto entry = stateEntry(baseline(options, oldOverride, current), desired, "labwc-override", overridePath);
      before[overrideId] = stateEntry(current, desired, "labwc-override", overridePath);
      intended[overrideId] = entry;
      entries[overrideId] = entry;
      const bool misplaced =
          options.replace() && current && !fileValue(overridePath).value_or(QString{}).endsWith(*current);
      if (current != std::optional<QString>(desired) || misplaced) {
        undo.append({.kind = Undo::Kind::LabwcOverride, .target = overridePath, .key = {}, .value = current});
        changed = true;
      }
    }
  }
  return true;
}

bool prepareLabwcExpected(const AdapterOptions& options, QMap<QString, QString>& expected, const QJsonObject& entries,
                          QList<Output>& outputs, const QString& directory, const QString& configPath) {
  if (!managedLabwc() && QFileInfo(configPath).isSymLink()) {
    return false;
  }
  for (auto it = expected.begin(); it != expected.end(); ++it) {
    const auto old = entries.value(it.key()).toObject();
    const QString target = it.key().startsWith("labwc/file/") ? directory + '/' + it.key().mid(11) : configPath;
    if (!readText(target)) return false;
    if ((!old.isEmpty() && old["target"].toString() != target) || QFileInfo(target).isSymLink()) {
      return false;
    }
  }
  if (!options.replace()) {
    for (auto it = expected.begin(); it != expected.end();) {
      if (it.key().startsWith("labwc/font/") &&
          manuallyChanged(entries.value(it.key()).toObject(), labwcFontValue(configPath, it.key().mid(11)))) {
        outputs.append({.name = it.key(), .status = "conflict", .mode = "live", .diagnostic = "custom font preserved"});
        it = expected.erase(it);
      } else {
        ++it;
      }
    }
  }
  return true;
}

bool applyLabwc(const AdapterOptions& options, const Holonight::ResolvedAppearance& appearance, QJsonObject& entries,
                QList<Output>& outputs, QList<Undo>& undo) {
  if (effectiveLabwcPath() == "native") return true;
  if (managedLabwc()) {
    const auto rendered = renderLabwc(options, appearance, entries, outputs);
    if (!rendered) return false;
    const auto path = effectiveLabwcPath();
    const auto result = readText(path);
    if (!result) return false;
    const auto& previous = *result;
    const bool changed = previous != rendered->xml;
    if (changed) {
      if (!setFileValue(path, rendered->xml)) return false;
      undo.append({Undo::Kind::File, path, {}, previous});
    }
    outputs.append({"labwc/config", changed ? "applied" : "unchanged", "live", {}});
    if (!rendered->holoNight) return true;
  } else if (!labwcSelected(options, outputs)) {
    return !std::ranges::any_of(
        outputs, [](const Output& output) { return output.name == "labwc/selection" && output.status == "conflict"; });
  }
  QMap<QString, QByteArray> files;
  auto expected = labwcExpected(options, appearance, &files);
  const bool assetsOnly = managedLabwc() || labwcUsesPackagedConfig(options);
  if (!labwcCurrent({{"kind", "labwc-override"}, {"target", labwcDirectory(options) + "/themerc-override"}}))
    return false;
  if (assetsOnly || !options.replace()) {
    labwcOverrides(options, files, outputs);
  }
  const QString directory = labwcThemeDirectory();
  const QString configPath = labwcDirectory(options) + "/rc.xml";
  if (!prepareLabwcExpected(options, expected, entries, outputs, directory, configPath)) {
    return false;
  }
  const bool installedFallback = isInstalledLabwcFallback(directory);

  const bool assetsOwned =
      options.replace() || ownsLabwcOutputs(expected, entries, directory, configPath, installedFallback, outputs);
  if (!assetsOwned) {
    files.clear();
    for (auto it = expected.begin(); it != expected.end();) {
      if (it.key().startsWith("labwc/file/")) {
        it = expected.erase(it);
      } else {
        ++it;
      }
    }
  }
  // Stage every asset, then replace the directory using same-filesystem renames.
  if (!QDir().mkpath(QFileInfo(directory).absolutePath())) {
    return false;
  }
  QTemporaryDir stage(QFileInfo(directory).absolutePath() + "/.holonight-stage-XXXXXX");
  if (!stage.isValid()) {
    return false;
  }
  if (QFileInfo(directory).isSymLink()) {
    return false;
  }
  if (!stageLabwcFiles(directory, files, stage.path())) {
    return false;
  }
  QJsonObject before;
  QJsonObject intended;
  QList<Undo> planned;
  bool changed = recordLabwcChanges(options, expected, directory, configPath, entries, planned, before, intended);
  if (!assetsOnly &&
      !recordLabwcOverride(options, assetsOwned, files, entries, outputs, planned, before, intended, changed)) {
    return false;
  }
  if (changed) {
    // Distinguish recovery from an older identical ownership snapshot.
    for (auto it = intended.begin(); it != intended.end(); ++it) {
      auto entry = it.value().toObject();
      entry["transaction"] = stage.path();
      it.value() = entry;
      entries[it.key()] = entry;
    }
  }
  if (changed && !commitLabwcFiles(directory, planned, undo, before, intended, stage)) {
    return false;
  }
  outputs.append(
      {.name = "labwc/theme", .status = changed ? "applied" : "unchanged", .mode = "live", .diagnostic = {}});
  return true;
}
bool reloadLabwc(QList<Output>& outputs) {
  if (!std::ranges::any_of(outputs, [](const Output& output) {
        return ((output.name == "labwc/native" || output.name == "labwc/config" || output.name == "labwc/theme" ||
                 output.name == "labwc/titlebar") &&
                output.status == "applied") ||
               (output.name.startsWith("labwc/") && output.status == "restored");
      })) {
    return true;
  }
  auto unavailable = [&outputs](const QString& reason) {
    outputs.append({
        .name = "labwc/reload",
        .status = "unavailable",
        .mode = "live",
        .diagnostic = (outputs.first().name == "labwc/titlebar"
                           ? "titlebar saved; live compositor reload unavailable: "
                           : "generated assets remain valid; live compositor reload unavailable: ") +
                      reason,
    });
    return false;
  };
  bool valid = false;
  const auto pid = qEnvironmentVariable("LABWC_PID").toLongLong(&valid);
  if (!valid || pid <= 1 || pid > std::numeric_limits<pid_t>::max()) {
    return unavailable("LABWC_PID missing or invalid");
  }

  constexpr auto unit = "wayland-wm@labwc.service";
  auto systemctl = [](const QStringList& arguments) -> std::optional<QByteArray> {
    QProcess process;
    process.start("systemctl", arguments);
    if (!process.waitForStarted(1000)) {
      return std::nullopt;
    }
    if (!process.waitForFinished(5000)) {
      process.kill();
      process.waitForFinished();
      return std::nullopt;
    }
    if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) {
      return std::nullopt;
    }
    return process.readAllStandardOutput();
  };
  const auto properties = systemctl({"--user", "show", "-p", "ActiveState", "-p", "MainPID", unit});
  const auto lines = properties.value_or(QByteArray{}).split('\n');
  const bool active = lines.contains("ActiveState=active");
  const bool ownsPid = lines.contains("MainPID=" + QByteArray::number(pid));
  const bool managed = managedLabwc() || qEnvironmentVariable("HOLONIGHT_SESSION_READY") == "1" ||
                       qEnvironmentVariable("HOLONIGHT_SESSION_MODE") == "uwsm" ||
                       qEnvironmentVariableIsSet("HOLONIGHT_SESSION_RUN_DIR");
  if (active && ownsPid) {
    if (!systemctl({"--user", "reload", unit})) {
      return unavailable("wayland-wm@labwc.service reload failed");
    }
    return true;
  }
  if (managed) {
    return unavailable(active ? "wayland-wm@labwc.service MainPID does not match LABWC_PID"
                              : "wayland-wm@labwc.service is missing or inactive");
  }

  // Standalone labwc supplies LABWC_PID to its session children.
  const QString proc = "/proc/" + QString::number(pid);
  if (QFileInfo(proc).ownerId() != static_cast<uint>(getuid()) ||
      QFileInfo(QFile::symLinkTarget(proc + "/exe")).fileName() != "labwc") {
    return unavailable("LABWC_PID is not an owned labwc process");
  }
  if (::kill(static_cast<pid_t>(pid), SIGHUP) != 0) {
    return unavailable("standalone labwc reload failed");
  }
  return true;
}

bool validTitlebarLayout(const QString& layout) {
  const QStringList supported{"icon", "menu", "shade", "iconify", "max", "close", "desk"};
  QStringList used;
  if (layout.count(':') != 1) return false;
  for (const auto& side : layout.split(':')) {
    if (side.isEmpty()) continue;
    for (const auto& id : side.split(',')) {
      if (!supported.contains(id) || used.contains(id)) return false;
      used.append(id);
    }
  }
  return true;
}

bool personalLabwcFile(const AdapterOptions& options, const QFileInfo& file) {
  if (labwcUsesPackagedConfig(options) || file.isSymLink()) return false;
  const auto directory = file.absoluteDir().canonicalPath();
  for (const auto& base : qEnvironmentVariable("XDG_CONFIG_DIRS", "/etc/xdg").split(':', Qt::SkipEmptyParts)) {
    if (!directory.isEmpty() && directory == QDir(base + "/labwc").canonicalPath()) return false;
  }
  auto parent = file.absoluteDir();
  while (!parent.exists()) {
    const auto above = QFileInfo(parent.absolutePath()).absoluteDir();
    if (above == parent) return false;
    parent = above;
  }
  return QFileInfo(parent.absolutePath()).isWritable() &&
         (!file.exists() || (file.isFile() && file.isWritable() && file.ownerId() == getuid()));
}

int labwcTitlebar(const AdapterOptions& options, const QStringList& args) {
  const auto operation = args.at(1);
  const QFileInfo file(labwcDirectory(options) + "/rc.xml");
  const auto path = file.exists() ? file.canonicalFilePath() : file.absoluteFilePath();
  const bool editable = personalLabwcFile(options, file);
  QJsonObject state{{"path", path}, {"editable", editable}};
  auto finish = [&](const QString& status, const QString& message = {}) {
    QList<Output> outputs{{.name = "labwc/titlebar", .status = status, .mode = "live", .diagnostic = message}};
    if (!managedLabwc() || effectiveLabwcPath() == "native") reloadLabwc(outputs);
    return respond(options, operation, outputs, status == "error", state);
  };
  QDomDocument doc;
  if (file.exists()) {
    if (!labwcDocument(path, doc)) return finish("error", "Cannot read a valid labwc configuration.");
  } else {
    doc.appendChild(doc.createElement("labwc_config"));
  }
  // Build missing nodes only in memory. Reject alternate or repeated definitions.
  auto node = doc.documentElement();
  for (const QString& tag : QStringList{"theme", "titlebar", "layout"}) {
    QDomElement found;
    const auto attributes = node.attributes();
    for (int i = 0; i < attributes.count(); ++i) {
      if (attributes.item(i).nodeName().compare(tag, Qt::CaseInsensitive) == 0)
        return finish("error", "Unsupported titlebar attribute.");
    }
    for (auto child = node.firstChildElement(); !child.isNull(); child = child.nextSiblingElement()) {
      if (child.tagName().compare(tag, Qt::CaseInsensitive) != 0) continue;
      if (!found.isNull()) return finish("error", "Ambiguous titlebar configuration.");
      found = child;
    }
    if (found.isNull()) {
      found = doc.createElement(tag);
      node.appendChild(found);
      if (tag == "layout") found.appendChild(doc.createTextNode("icon:iconify,max,close"));
    }
    node = found;
  }
  const auto current = node.text().trimmed();
  if (!node.firstChildElement().isNull() || !validTitlebarLayout(current))
    return finish("error", "Unsupported titlebar layout.");
  state.insert("layout", current);
  if (operation == "labwc-titlebar-get") return finish("unchanged");
  auto option = [&](const QString& name) {
    const auto index = args.indexOf(name);
    return index > 0 && args.count(name) == 1 ? args.value(index + 1) : QString{};
  };
  const auto expected = option("--expected-layout");
  const auto desired = option("--layout");
  const auto target = option("--expected-path");
  if (!validTitlebarLayout(expected) || !validTitlebarLayout(desired) || target.isEmpty())
    return finish("error", "Invalid titlebar request.");
  if (path != target || (current != expected && current != desired))
    return finish("conflict", "The titlebar configuration changed externally.");
  if (current == desired) return finish("unchanged");
  if (!editable) return finish("error", "The labwc configuration is read-only.");
  for (auto child = node.firstChild(); !child.isNull();) {
    const auto next = child.nextSibling();
    if (child.isText() || child.isCDATASection()) node.removeChild(child);
    child = next;
  }
  node.appendChild(doc.createTextNode(desired));
  if (!setFileValue(path, doc.toString())) return finish("error", "Could not save the labwc configuration.");
  state.insert("layout", desired);
  return finish("applied");
}
