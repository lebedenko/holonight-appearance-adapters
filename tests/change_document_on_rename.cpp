// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Andrii L <lebeden@gmail.com>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <filesystem>
#include <fstream>
#include <sys/stat.h>

namespace {
void changeDocument(const char* destination, int result) {
  static bool changed = false;
  if (const auto* log = std::getenv("CA_TEST_RENAMES"); (log != nullptr) && result == 0) {
    std::ofstream(log, std::ios::app) << destination << "\n";
  }
  const auto* state = std::getenv("CA_TEST_STATE_PATH");
  const auto* appearance = std::getenv("CA_TEST_APPEARANCE_PATH");
  if (result != 0 || changed || state == nullptr || appearance == nullptr || std::strcmp(destination, state) != 0) {
    return;
  }
  changed = true;
  if (const auto* path = std::getenv("CA_TEST_BLOCK_ROLLBACK")) {
    std::filesystem::rename(path, std::string(path) + ".saved");
    std::filesystem::create_directory(path);
  }
  if (const auto* target = std::getenv("CA_TEST_RETARGET")) {
    std::filesystem::remove(appearance);
    std::filesystem::create_symlink(target, appearance);
    return;
  }
  std::ofstream file{appearance};
  file << "version=2\n[theme]\nscheme='holonight-light' # external writer\n";
}
bool rejectRename(const char* destination) {
  const auto* target = std::getenv("CA_TEST_FAIL_RENAME");
  if ((target == nullptr) || std::strcmp(target, destination) != 0) {
    return false;
  }
  errno = EACCES;
  return true;
}
template <typename Function>
Function next(const char* name) {
  // POSIX defines dlsym's conversion to the interposed function type.
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
  return reinterpret_cast<Function>(dlsym(RTLD_NEXT, name));
}
}  // namespace
// Parameter names match the libc declarations for these interposed symbols.
extern "C" int rename(const char* __old, const char* __new) noexcept {
  if (rejectRename(__new)) {
    return -1;
  }
  const auto result = next<int (*)(const char*, const char*)>("rename")(__old, __new);
  changeDocument(__new, result);
  return result;
}
extern "C" int renameat(int __oldfd, const char* __old, int __newfd, const char* __new) noexcept {
  if (rejectRename(__new)) {
    return -1;
  }
  const auto result = next<int (*)(int, const char*, int, const char*)>("renameat")(__oldfd, __old, __newfd, __new);
  changeDocument(__new, result);
  return result;
}
extern "C" int renameat2(int __oldfd, const char* __old, int __newfd, const char* __new,
                         unsigned int __flags) noexcept {
  if (rejectRename(__new)) {
    return -1;
  }
  const auto result = next<int (*)(int, const char*, int, const char*, unsigned int)>("renameat2")(
      __oldfd, __old, __newfd, __new, __flags);
  changeDocument(__new, result);
  return result;
}

extern "C" int statx(int __dirfd, const char* __path, int __flags, unsigned int __mask, struct statx* __buf) noexcept {
  static int reads = 0;
  if (const auto* path = std::getenv("CA_TEST_EDIT_GTK");
      (path != nullptr) && std::strcmp(path, __path) == 0 && ++reads == 2) {
    std::ofstream(path, std::ios::app) << "# concurrent edit\n";
  }
  return next<int (*)(int, const char*, int, unsigned int, struct statx*)>("statx")(__dirfd, __path, __flags, __mask,
                                                                                    __buf);
}

extern "C" void g_settings_sync() {
  if (const auto* log = std::getenv("CA_TEST_SYNC")) {
    std::ofstream(log, std::ios::app) << "sync\n";
  }
  next<void (*)()>("g_settings_sync")();
}
