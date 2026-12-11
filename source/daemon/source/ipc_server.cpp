/*
Copyright (C) 2026 ItsJokerZz

This program is free software; you can redistribute it and/or modify it
under the terms of the GNU General Public License as published by the
Free Software Foundation; either version 3, or (at your option) any
later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; see the file COPYING. If not, see
<http://www.gnu.org/licenses/>.
*/

#include "config.h"
#include "daemon.h"
#include "globals.h"
#include "ipc.h"
#include "log.h"
#include "process.h"
#include "sdk_defs.h"
#include "shellui.h"
#include "system.h"
#include "system_includes.h"

#include <climits>
#include <poll.h>

#define ETAHEN_JB_PACKET 2576

namespace {

constexpr size_t string_limit = 1023;
constexpr size_t text_limit = 16384;
constexpr size_t setting_key_limit = 128;
constexpr int optional_wait_ms = 250;

struct Reader {
  int fd;
  uint8_t buffer[4096];
  size_t have = 0;
  size_t used = 0;

  ssize_t receive(void *out, size_t size) {
    ssize_t count;

    do {
      count = recv(fd, out, size, 0);
    } while (count < 0 && errno == EINTR);

    return count;
  }

  bool fill() {
    ssize_t count = receive(buffer, sizeof(buffer));

    if (count <= 0)
      return false;

    have = (size_t)count;
    used = 0;

    return true;
  }

  bool read(void *out, size_t size) {
    auto *bytes = static_cast<uint8_t *>(out);

    while (size) {
      if (used < have) {
        size_t take = std::min(size, have - used);

        memcpy(bytes, buffer + used, take);
        used += take;
        bytes += take;
        size -= take;
        continue;
      }

      if (size < sizeof(buffer)) {
        if (!fill())
          return false;

        continue;
      }

      ssize_t count = receive(bytes, size);

      if (count <= 0)
        return false;

      bytes += count;
      size -= (size_t)count;
    }

    return true;
  }

  bool more(int wait_ms) {
    if (used < have)
      return true;

    pollfd item{fd, POLLIN, 0};
    int ready;

    do {
      ready = poll(&item, 1, wait_ms);
    } while (ready < 0 && errno == EINTR);

    return ready > 0 && (item.revents & POLLIN) && fill();
  }
};

struct Argument {
  ArgType type = ARG_INT;
  int32_t number = 0;
  std::string text;
};

struct Request {
  uint32_t command = 0;
  std::vector<Argument> args;

  bool has(size_t index) const { return index < args.size(); }
  const std::string &text(size_t index) const { return args[index].text; }
  int32_t number(size_t index) const { return args[index].number; }
  bool flag(size_t index) const { return args[index].number != 0; }
};

enum After { AFTER_NOTHING, AFTER_RESTART_SHELLUI, AFTER_RESTART_DAEMON };

struct Reply {
  uint32_t status = IPC_OK;
  std::string text;
  After after = AFTER_NOTHING;
};

struct Command {
  uint32_t id;
  const char *name;
  const char *args;
  const char *usage;
  Reply (*run)(Request &);
  bool quiet = false;
};

Reply done(bool ok, const std::string &text) {
  return {ok ? (uint32_t)IPC_OK : (uint32_t)IPC_ERROR, text};
}

Reply ok(const std::string &text = {}) { return {IPC_OK, text}; }

Reply fail(const std::string &text) { return {IPC_ERROR, text}; }

bool read_text(Reader &reader, uint8_t type, size_t limit, std::string &text) {
  uint32_t length;

  if (type != ARG_STRING || !reader.read(&length, sizeof(length)))
    return false;

  length = ntohl(length);

  if (length > limit)
    return false;

  text.resize(length);

  return (!length || reader.read(text.data(), length)) &&
         text.find('\0') == std::string::npos;
}

bool read_number(Reader &reader, int32_t &number) {
  uint32_t value;

  if (!reader.read(&value, sizeof(value)))
    return false;

  number = (int32_t)ntohl(value);

  return true;
}

bool read_flag(Reader &reader, int32_t &number) {
  uint8_t value;

  if (!reader.read(&value, sizeof(value)) || value > 1)
    return false;

  number = value;

  return true;
}

bool read_argument(Reader &reader, char kind, Request &request) {
  uint8_t type;

  if (!reader.read(&type, sizeof(type)))
    return false;

  Argument argument;

  argument.type = (ArgType)type;

  switch (kind) {
  case 'i':
    if (type != ARG_INT || !read_number(reader, argument.number))
      return false;

    break;

  case 'b':
    if (type != ARG_BOOL || !read_flag(reader, argument.number))
      return false;

    break;

  case 'n':
    if (type == ARG_INT
            ? !read_number(reader, argument.number)
            : type != ARG_BOOL || !read_flag(reader, argument.number))
      return false;

    break;

  case 'v':
    if (type == ARG_STRING ? !read_text(reader, type, text_limit, argument.text)
        : type == ARG_INT
            ? !read_number(reader, argument.number)
            : type != ARG_BOOL || !read_flag(reader, argument.number))
      return false;

    break;

  case 's':
    if (!read_text(reader, type, string_limit, argument.text))
      return false;

    break;

  case 't':
    if (!read_text(reader, type, text_limit, argument.text))
      return false;

    break;

  default:
    return false;
  }

  request.args.push_back(std::move(argument));

  return true;
}

bool read_arguments(Reader &reader, const Command &command, Request &request) {
  bool optional = false;

  for (const char *kind = command.args; *kind; ++kind) {
    if (*kind == '|') {
      optional = true;
      continue;
    }

    if (optional && !reader.more(optional_wait_ms))
      return true;

    if (!read_argument(reader, *kind, request))
      return false;
  }

  return true;
}

struct Range {
  const char *key;
  int minimum;
  int maximum;
};

const Range ranges[] = {
    {"overlay.color.background.a", 0, 100},
    {"overlay.color.", 0, 255},
    {"fan.target", (int)FAN_TARGET_MIN, (int)FAN_TARGET_MAX},
};

Range range_for(const std::string &key) {
  for (const Range &range : ranges) {
    size_t length = strlen(range.key);
    bool prefix = range.key[length - 1] == '.';

    if (prefix ? key.compare(0, length, range.key) == 0 : key == range.key)
      return range;
  }

  for (const ShellUINumber &number : shellui_numbers)
    if (key == number.key)
      return {number.key, 0, (int)number.maximum};

  return {"", 0, INT_MAX};
}

bool boolean_default(const std::string &value) {
  return value == "true" || value == "false";
}

Reply setting(Request &request) {
  const std::string &key = request.text(0);
  std::string fallback;

  if (key.empty() || key.size() > setting_key_limit ||
      !config_default(key, fallback))
    return {IPC_NOT_IMPLEMENTED, "Setting is not available on " PLATFORM_NAME};

  if (key == "fan.stock")
    return fail("The original fan target is read-only");

  if (!boolean_default(fallback)) {
    Range range = range_for(key);

    if (!request.has(1) || request.args[1].type != ARG_INT)
      return fail("Expected an integer value");

    int wanted = request.number(1);

    if (wanted < range.minimum || wanted > range.maximum)
      return fail("Setting value is outside its range");

    if (key == "fan.target") {
      std::string error;

      return set_fan_target((unsigned)wanted, error)
                 ? ok(std::to_string(wanted))
                 : fail(error);
    }

    if (!set_config_int(key, wanted))
      return fail("Cannot save config.ini");

    return ok(std::to_string(wanted));
  }

  int wanted = -1;

  if (request.has(1)) {
    if (request.number(1) < 0 || request.number(1) > 1)
      return fail("Setting value is outside its range");

    wanted = request.number(1);
  }

  int id = service_for_setting(key);

  if (id >= 0) {
    bool enabled = wanted < 0 ? !config_enabled(key) : wanted != 0;
    std::string message;

    return set_service_enabled(id, enabled, message) ? ok(enabled ? "1" : "0")
                                                     : fail(message);
  }

  bool saved = false;

  if (!set_config_bool(key, wanted, saved))
    return fail("Cannot save config.ini");

  if (key == "mounts.external") {
    std::string message;

    mount_drives(saved, message);
  }

#ifdef __ORBIS__
  if (key == "updates.blocked")
    apply_update_block(saved);
#endif

  return ok(saved ? "1" : "0");
}

Reply payload_state(Request &request) {
  const std::string &name = request.text(0);
  bool enabled = request.flag(1);

  if (!request.has(2) || !request.flag(2)) {
    std::string message;

    return done(set_payload_running(name, enabled, message), message);
  }

  return set_payload_autoload(name, enabled)
             ? ok(enabled ? "1" : "0")
             : fail("Cannot update payload autoload setting");
}

Reply plugin(Request &request) {
  std::string message;
  bool changed = request.has(3)
                     ? set_plugin_rule(request.text(1), request.text(3),
                                       request.flag(2), message)
                     : set_plugin((pid_t)request.number(0), request.text(1),
                                  request.flag(2), message);

  return done(changed, message);
}

Reply app_exit(Request &) {
  const process_info app = front_app();
  const int result =
      app.process_id > 0 ? sceLncUtilKillApp((uint32_t)app.app_id) : -1;
  char text[96];

  snprintf(text, sizeof(text), "Close foreground app: result=0x%08x",
           (unsigned)result);

  return done(result >= 0, text);
}

Reply package_install_all(const std::string &folder) {
  if (folder.size() < 2 || folder[0] != '/')
    return fail("Expected an absolute folder");

  size_t found = 0;
  size_t queued = install_pkgs_in(folder, &found);

  if (!found)
    return fail("No packages in that folder");

  notify("Queued %u of %u packages", (unsigned)queued, (unsigned)found);

  return ok(std::to_string(queued) + " of " + std::to_string(found) +
            " queued");
}

Reply package_install(Request &request) {
  const std::string &target = request.text(0);

  if (target.empty())
    return fail("Expected a package path, folder or URL");

  struct stat info {};

  if (!stat(target.c_str(), &info) && S_ISDIR(info.st_mode))
    return package_install_all(target);

  bool already = false;
  std::string message;
  bool queued = install_pkg(target, &already, &message);

  std::string name = base_name(target);

  if (queued && !already)
    notify("Queued: %s", name.c_str());
  else if (already)
    notify("Already queued: %s", name.c_str());
  else
    notify("Could not queue: %s", name.c_str());

  return done(queued, message);
}

Reply catalogue(Request &request) {
  bool refresh = request.has(1) && request.flag(1);

  switch (request.number(0)) {
  case LIST_PAYLOADS:
    return ok(list_payloads());

  case LIST_PLUGINS:
    return ok(list_plugins());

  case LIST_PKGS:
    if (refresh)
      rescan_storage();

    return ok(describe_packages(find_packages()));

  case LIST_QUEUE:
    return ok(pkg_queue_status());

  case LIST_CHEATS:
    if (refresh)
      reload_cheats();

    return ok(cheat_list_status());

  case LIST_VERSIONS:
    return ok(title_versions());
  }

  return fail("Expected a list kind from 0 to 5");
}

bool number_arg(const Request &request, size_t index, int32_t &number) {
  if (!request.has(index) || request.args[index].type == ARG_STRING)
    return false;

  number = request.number(index);

  return true;
}

bool text_arg(const Request &request, size_t index, std::string &text) {
  if (!request.has(index) || request.args[index].type != ARG_STRING)
    return false;

  text = request.text(index);

  return true;
}

Reply restart(bool daemon) {
  std::string message;

  if (!restart_allowed(daemon, message))
    return fail(message);

  return {IPC_OK, message,
          daemon ? AFTER_RESTART_DAEMON : AFTER_RESTART_SHELLUI};
}

Reply clock_sync() {
  std::string message;
  bool queued = sync_clock(message);

  if (!queued)
    notify("%s", message.c_str());

  return done(queued, message);
}

size_t clear_directory(const std::string &path) {
  std::vector<std::string> names;

  if (!list_dir(path, names))
    return 0;

  size_t removed = 0;

  for (const std::string &name : names) {
    const std::string child = path + "/" + name;
    struct stat st {};

    if (lstat(child.c_str(), &st) != 0)
      continue;

    if (S_ISDIR(st.st_mode)) {
      removed += clear_directory(child);
      rmdir(child.c_str());
    } else if (unlink(child.c_str()) == 0) {
      ++removed;
    }
  }

  return removed;
}

Reply clean_cache() {
  // Best-effort maintenance targets. A path that does not exist is skipped,
  // so this is safe across firmwares. The WebKit cache locations are
  // candidates; confirm them for your firmware and adjust if needed.
  static const char *const targets[] = {
      "/data/crash",
#ifdef __PROSPERO__
      "/user/data/crash",
#endif
#ifdef __ORBIS__
      "/user/app/NPXS20001/webkit",
#endif
      "/user/cache/webkit",
  };

  size_t total = 0;
  int locations = 0;

  for (const char *target : targets) {
    if (!path_exists(target))
      continue;

    const size_t removed = clear_directory(target);

    total += removed;
    ++locations;

    hen_log(INFO, "[Maintenance] Cleared %zu item(s) from %s", removed, target);
  }

  notify("System maintenance: removed %u file(s) from %d location(s)",
         (unsigned)total, locations);

  return ok(std::to_string(total));
}

bool backup_copy_tree(const std::string &src, const std::string &dst) {
  struct stat st {};

  if (lstat(src.c_str(), &st))
    return false;

  if (S_ISDIR(st.st_mode)) {
    mkdir(dst.c_str(), 0777);

    std::vector<std::string> names;

    if (!list_dir(src, names))
      return false;

    bool ok = true;

    for (const std::string &name : names)
      ok &= backup_copy_tree(src + "/" + name, dst + "/" + name);

    return ok;
  }

  int in = open(src.c_str(), O_RDONLY);

  if (in < 0)
    return false;

  int out = open(dst.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);

  if (out < 0) {
    close(in);
    return false;
  }

  char buffer[65536];
  ssize_t got;
  bool ok = true;

  while ((got = read(in, buffer, sizeof(buffer))) > 0)
    if (write(out, buffer, (size_t)got) != got) {
      ok = false;
      break;
    }

  if (got < 0)
    ok = false;

  close(in);
  close(out);

  return ok;
}

Reply backup_saves() {
  const char *usb = nullptr;

  for (const char *candidate :
       {"/mnt/usb0", "/mnt/usb1", "/mnt/usb2", "/mnt/usb3"}) {
    struct stat st {};

    if (!stat(candidate, &st) && S_ISDIR(st.st_mode)) {
      usb = candidate;
      break;
    }
  }

  if (!usb) {
    notify("Save backup failed: no USB drive found at /mnt/usb0");
    return fail("No USB drive is connected");
  }

  const std::string root = std::string(usb) + "/RebornHen_SaveBackup";

  mkdir(root.c_str(), 0777);

  std::vector<std::string> users;
  int copied = 0, failed = 0;

  if (list_dir("/user/home", users)) {
    for (const std::string &user : users) {
      const std::string saves = "/user/home/" + user + "/savedata";
      struct stat st {};

      if (stat(saves.c_str(), &st) || !S_ISDIR(st.st_mode))
        continue;

      if (backup_copy_tree(saves, root + "/" + user + "_savedata"))
        ++copied;
      else
        ++failed;
    }
  }

  if (copied == 0 && failed == 0) {
    rmdir(root.c_str());
    notify("Save backup: no save data was found under /user/home");
    return ok("0");
  }

  notify("Save backup: %d folder(s) copied to USB%s", copied,
         failed ? " (some failed)" : "");

  return ok(std::to_string(copied));
}

static void chmod_tree(const std::string &path) {
  chmod(path.c_str(), 0777);

  std::vector<std::string> names;

  if (!list_dir(path, names))
    return;

  for (const std::string &name : names) {
    const std::string child = path + "/" + name;
    struct stat st {};

    if (lstat(child.c_str(), &st))
      continue;

    if (S_ISDIR(st.st_mode))
      chmod_tree(child);
    else
      chmod(child.c_str(), 0777);
  }
}

Reply restore_saves() {
  std::string backup;

  for (const char *candidate :
       {"/mnt/usb0", "/mnt/usb1", "/mnt/usb2", "/mnt/usb3"}) {
    const std::string dir = std::string(candidate) + "/RebornHen_SaveBackup";
    struct stat st {};

    if (!stat(dir.c_str(), &st) && S_ISDIR(st.st_mode)) {
      backup = dir;
      break;
    }
  }

  if (backup.empty()) {
    notify("Restore failed: no RebornHen_SaveBackup folder on USB");
    return fail("No save backup was found on USB");
  }

  std::vector<std::string> entries;

  if (!list_dir(backup, entries))
    return fail("Cannot read the backup folder");

  const std::string suffix = "_savedata";
  int restored = 0, failed = 0;

  for (const std::string &entry : entries) {
    if (entry.size() <= suffix.size() ||
        entry.compare(entry.size() - suffix.size(), suffix.size(), suffix))
      continue;

    const std::string user = entry.substr(0, entry.size() - suffix.size());
    const std::string home = "/user/home/" + user;
    struct stat st {};

    if (stat(home.c_str(), &st) || !S_ISDIR(st.st_mode))
      continue;

    const std::string dst = home + "/savedata";

    if (backup_copy_tree(backup + "/" + entry, dst)) {
      chmod_tree(dst);
      ++restored;
    } else {
      ++failed;
    }
  }

  if (restored == 0 && failed == 0) {
    notify("Restore: no matching save folders were found on USB");
    return ok("0");
  }

  notify("Restore: %d save folder(s) restored from USB%s", restored,
         failed ? " (some failed)" : "");

  return ok(std::to_string(restored));
}

Reply purge_updates() {
  size_t removed = 0;
  int folders = 0;

  for (const char *dir : {"/user/download", "/user/patch"}) {
    if (!path_exists(dir))
      continue;

    removed += clear_directory(dir);
    ++folders;
  }

  if (folders == 0) {
    notify("Purge updates: no pending-update folders are present");
    return ok("0");
  }

  notify("Purge updates: removed %u stalled update file(s)", (unsigned)removed);

  return ok(std::to_string(removed));
}

Reply storage_health() {
  std::string report;

  for (const char *mount : {"/user", "/mnt/usb0"}) {
    struct statfs sb {};

    if (statfs(mount, &sb))
      continue;

    const double unit = 1024.0 * 1024.0 * 1024.0;
    const uint64_t bs = sb.f_bsize ? (uint64_t)sb.f_bsize : 512;
    const double total = (double)((uint64_t)sb.f_blocks * bs) / unit;
    const double freeb = (double)((uint64_t)sb.f_bavail * bs) / unit;
    const double used = total > freeb ? total - freeb : 0.0;

    bool readable = false;

    if (DIR *d = opendir(mount)) {
      readable = true;
      closedir(d);
    }

    char line[160];

    snprintf(line, sizeof(line),
             "%s: %.1f GiB free / %.1f GiB (used %.1f), read %s", mount, freeb,
             total, used, readable ? "OK" : "FAIL");

    if (!report.empty())
      report += "  |  ";

    report += line;
  }

  if (report.empty()) {
    notify("Storage check: no internal or USB drive was found");
    return ok();
  }

  notify("%s", report.c_str());

  return ok(report);
}

static std::atomic<int64_t> sleep_deadline{0};
static std::atomic<bool> sleep_thread_up{false};

static int64_t monotonic_seconds() {
  struct timespec ts {};

  clock_gettime(CLOCK_MONOTONIC, &ts);

  return (int64_t)ts.tv_sec;
}

static void *sleep_timer_thread(void *) {
  for (;;) {
    const int64_t deadline = sleep_deadline.load();

    if (deadline > 0 && monotonic_seconds() >= deadline) {
      sleep_deadline.store(0);
      notify("Sleep timer elapsed: entering Rest Mode now");
#ifdef __ORBIS__
      sceSystemStateMgrSendSystemNotificationForRebootStandby();
#endif
    }

    sleep(2);
  }

  return nullptr;
}

Reply sleep_timer(int minutes) {
  if (minutes <= 0) {
    sleep_deadline.store(0);
    notify("Sleep timer cancelled");
    return ok("off");
  }

  sleep_deadline.store(monotonic_seconds() + (int64_t)minutes * 60);

  if (!sleep_thread_up.exchange(true))
    spawn_thread(sleep_timer_thread);

  notify("Sleep timer set: Rest Mode in %d minutes", minutes);

  return ok(std::to_string(minutes));
}

static const char *const kConfigItems[] = {"config.ini", "plugins.ini",
                                          "payloads.ini", "plugins",
                                          "payloads", "cheats"};

static const char *find_usb() {
  for (const char *candidate :
       {"/mnt/usb0", "/mnt/usb1", "/mnt/usb2", "/mnt/usb3"}) {
    struct stat st {};

    if (!stat(candidate, &st) && S_ISDIR(st.st_mode))
      return candidate;
  }

  return nullptr;
}

Reply backup_config() {
  const char *usb = find_usb();

  if (!usb) {
    notify("Config backup failed: no USB drive found");
    return fail("No USB drive is connected");
  }

  const std::string dst = std::string(usb) + "/RebornHen_ConfigBackup";

  mkdir(dst.c_str(), 0777);

  int saved = 0, failed = 0;

  for (const char *name : kConfigItems) {
    const std::string src = std::string(HEN_DIRECTORY) + name;
    struct stat st {};

    if (lstat(src.c_str(), &st))
      continue;

    if (backup_copy_tree(src, dst + "/" + name))
      ++saved;
    else
      ++failed;
  }

  if (saved == 0 && failed == 0) {
    notify("Config backup: nothing to copy");
    return ok("0");
  }

  notify("Config backup: %d item(s) saved to USB%s", saved,
         failed ? " (some failed)" : "");

  return ok(std::to_string(saved));
}

Reply restore_config() {
  std::string backup;

  for (const char *candidate :
       {"/mnt/usb0", "/mnt/usb1", "/mnt/usb2", "/mnt/usb3"}) {
    const std::string dir = std::string(candidate) + "/RebornHen_ConfigBackup";
    struct stat st {};

    if (!stat(dir.c_str(), &st) && S_ISDIR(st.st_mode)) {
      backup = dir;
      break;
    }
  }

  if (backup.empty()) {
    notify("Config restore failed: no RebornHen_ConfigBackup on USB");
    return fail("No config backup was found on USB");
  }

  mkdir(HEN_DIRECTORY, 0777);

  int restored = 0, failed = 0;

  for (const char *name : kConfigItems) {
    const std::string src = backup + "/" + name;
    struct stat st {};

    if (lstat(src.c_str(), &st))
      continue;

    const std::string dst = std::string(HEN_DIRECTORY) + name;

    if (backup_copy_tree(src, dst)) {
      chmod_tree(dst);
      ++restored;
    } else {
      ++failed;
    }
  }

  if (restored == 0 && failed == 0) {
    notify("Config restore: nothing found on USB");
    return ok("0");
  }

  notify("Config restored: %d item(s)%s. Restart RebornHen to apply.", restored,
         failed ? " (some failed)" : "");

  return ok(std::to_string(restored));
}

Reply show_crash() {
  std::vector<std::string> names;

  if (!list_dir("/data/crash", names) || names.empty()) {
    notify("Crash log: no crashes recorded");
    return ok("0");
  }

  std::string latest;
  long newest = -1;

  for (const std::string &name : names) {
    struct stat st {};

    if (stat(("/data/crash/" + name).c_str(), &st))
      continue;

    if ((long)st.st_mtime > newest) {
      newest = (long)st.st_mtime;
      latest = name;
    }
  }

  notify("Crash log: %u entr%s, latest: %s", (unsigned)names.size(),
         names.size() == 1 ? "y" : "ies",
         latest.empty() ? "(unknown)" : latest.c_str());

  return ok(std::to_string(names.size()));
}

Reply action(Request &request) {
  int32_t value = 0;
  std::string name, path, message;
  const int32_t kind = request.number(0);

  switch (kind) {
  case ACTION_RESTART_SHELLUI:
    return restart(false);

  case ACTION_RESTART_DAEMON:
    return restart(true);

  case ACTION_UPDATE:
    return done(start_update(std::string(), message), message);

  case ACTION_SYNC_CLOCK:
    return clock_sync();

  case ACTION_PREPARE_REST:
    prepare_for_rest("ShellUI reported that the console is going to rest");

    return ok("1");

  case ACTION_CHEAT_TOGGLE:
    if (!number_arg(request, 1, value) || value < 0)
      return fail("Expected a cheat index from LIST");

    return toggle_cheat((size_t)value)
               ? ok()
               : fail("That cheat could not be applied");

  case ACTION_CHEAT_DOWNLOAD:
  case ACTION_CHEAT_DOWNLOAD_ALL:
    if (!number_arg(request, 1, value))
      return fail("Expected a cheat source");

    return download_cheats(value, std::string(),
                           kind == ACTION_CHEAT_DOWNLOAD_ALL)
               ? ok("started")
               : fail("The cheat download could not start");

  case ACTION_LAUNCH_PAYLOAD:
    if (!text_arg(request, 1, name) || !text_arg(request, 2, path) ||
        name.empty() || path.empty())
      return fail("Expected a payload name and its path");

    return done(launch_payload(name, path, message), message);

  case ACTION_PAYLOAD_ORDER:
    if (!text_arg(request, 1, name))
      return fail("Expected the payload names");

    return set_payload_order(name)
               ? ok("saved")
               : fail("Invalid or duplicate payload filename");

  case ACTION_PKG_QUEUE_REMOVE:
    if (!request.has(1))
      return ok(std::to_string(pkg_queue_clear()));

    if (!text_arg(request, 1, name))
      return fail("Expected a package path or URL");

    return pkg_queue_remove(name) ? ok("removed")
                                  : fail("That target is not in the queue");

  case ACTION_CLEAN_CACHE:
    return clean_cache();

  case ACTION_BACKUP_SAVES:
    return backup_saves();

  case ACTION_RESTORE_SAVES:
    return restore_saves();

  case ACTION_PURGE_UPDATES:
    return purge_updates();

  case ACTION_STORAGE_HEALTH:
    return storage_health();

  case ACTION_SLEEP_OFF:
    return sleep_timer(0);

  case ACTION_SLEEP_30:
    return sleep_timer(30);

  case ACTION_SLEEP_60:
    return sleep_timer(60);

  case ACTION_SLEEP_120:
    return sleep_timer(120);

  case ACTION_BACKUP_CONFIG:
    return backup_config();

  case ACTION_RESTORE_CONFIG:
    return restore_config();

  case ACTION_SHOW_CRASH:
    return show_crash();
  }

  return fail("Unknown action");
}

Reply app_unjail(Request &) {
  unjail_app(held_game_pid());
  return ok();
}

Reply app_rejail(Request &) {
  rejail_app(held_game_pid());
  return ok();
}

const Command network_commands[] = {
    {UNJAIL_APP, "UNJAIL_APP", "", "", app_unjail},
    {REJAIL_APP, "REJAIL_APP", "", "", app_rejail},
    {EXIT_APP, "EXIT_APP", "", "", app_exit},
    {INSTALL_PKG, "INSTALL_PKG", "s", "<package, folder of packages, or url>",
     package_install},
};

const Command local_commands[] = {
    {ACTION, "ACTION", "i|vv", "<action> [arguments]", action},
    {SET_SETTING, "SET_SETTING", "s|n", "<key> [true|false|number to set]",
     setting},
    {LIST, "LIST", "i|b",
     "<0 payloads, 1 plugins, 2 packages, 3 queue, 4 cheats> [rescan or "
     "reload]",
     catalogue, true},
    {SET_PAYLOAD, "SET_PAYLOAD", "sb|b",
     "<name> <true|false> [true to set autoload instead of running]",
     payload_state},
    {SET_PLUGIN, "SET_PLUGIN", "isb|s",
     "<pid, -1 for the open game> <path or name> <true|false> [title id, "
     "DEFAULT, or \"\" for the open game to set autoload instead]",
     plugin},
};

const Command *find_command(uint32_t id, bool network) {
  for (const Command &command : network_commands)
    if (command.id == id)
      return &command;

  if (!network)
    for (const Command &command : local_commands)
      if (command.id == id)
        return &command;

  return nullptr;
}

bool send_reply(int fd, const Reply &reply) {
  uint32_t status = htonl(reply.status);

  return send_all(fd, &status, sizeof(status)) &&
         send_all(fd, reply.text.data(), reply.text.size());
}

std::string usage(const Command &command) {
  std::string text = std::string("Usage: ") + command.name;

  if (*command.usage)
    text += std::string(" ") + command.usage;

  return text;
}

void answer_jailbreak(int client) {
  uint32_t zero = 0;
  const pid_t held = held_game_pid();

  hen_log(INFO, "[IPC] Jailbreak request received; held game PID %d",
          (int)held);
  unjail_app(held, !app_is_unjailed(held));
  send_all(client, &zero, sizeof(zero));
}

void serve_client(int client, bool network) {
  timeval timeout{};

  timeout.tv_sec = IPC_SERVER_TIMEOUT;
  setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
  setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));

#ifdef SO_NOSIGPIPE
  int yes = 1;

  setsockopt(client, SOL_SOCKET, SO_NOSIGPIPE, &yes, sizeof(yes));
#endif

  Reader reader{client};

  if (!reader.fill()) {
    close(client);
    return;
  }

  size_t first = reader.have;

  std::string raw((const char *)reader.buffer, first);

  if (network && is_pkg_handoff(raw)) {
    handle_pkg_handoff(client, raw);
    close(client);
    return;
  }

  if (network && first == ETAHEN_JB_PACKET) {
    answer_jailbreak(client);
    close(client);

    return;
  }

  uint32_t word;

  if (!reader.read(&word, sizeof(word))) {
    close(client);
    return;
  }

  Request request;

  request.command = ntohl(word);

  const Command *command = find_command(request.command, network);

  if (!command) {
    size_t received = first;

    reader.used = reader.have;

    while (network && received < ETAHEN_JB_PACKET &&
           reader.more(optional_wait_ms)) {
      received += reader.have;
      reader.used = reader.have;
    }

    if (network && received == ETAHEN_JB_PACKET) {
      answer_jailbreak(client);
    } else {
      hen_log(INFO, "[IPC] Unknown command 0x%X", request.command);
      send_reply(client, fail("Unsupported IPC command"));
    }

    close(client);

    return;
  }

  Reply reply = read_arguments(reader, *command, request)
                    ? command->run(request)
                    : fail(usage(*command));

  bool sent = send_reply(client, reply);

  close(client);

  if (!command->quiet || reply.status != IPC_OK) {
    std::string line = reply.text.substr(0, reply.text.find('\n'));

    if (line.size() > 160)
      line.resize(160);

    hen_log(INFO, "[IPC] %s -> %u %s", command->name, reply.status,
            line.c_str());
  }

  if (!sent)
    hen_log(WARN, "[IPC] The %s reply could not be sent", command->name);

  if (!sent || reply.status != IPC_OK)
    return;

  if (reply.after == AFTER_RESTART_SHELLUI)
    restart_now(false);
  else if (reply.after == AFTER_RESTART_DAEMON)
    restart_now(true);
}

}

enum class Accepted { Client, Retry, Dead };

static Accepted take_client(int listener, int &client, int &failures) {
  client = accept(listener, nullptr, nullptr);

  if (client >= 0) {
    failures = 0;

    return Accepted::Client;
  }

  int error = errno;

  if (error == EINTR || error == ECONNABORTED)
    return Accepted::Retry;

  const bool brief = error == EAGAIN || error == EWOULDBLOCK;

  if (!failures && !brief)
    hen_log(WARN, "[IPC] Accept failed (errno %d), still listening", error);

  usleep(brief ? 20000 : 200000);

  if (++failures < (brief ? 64 : 32))
    return Accepted::Retry;

  hen_log(ERROR, "[IPC] Accept keeps failing (errno %d)", error);

  return Accepted::Dead;
}

bool ipc_listen(IpcListeners &listeners) {
  listeners.network = listen_on(INADDR_ANY, PORT, 4, true);

  if (listeners.network < 0)
    return false;

  listeners.local = listen_on(INADDR_LOOPBACK, LOCAL_PORT, 4, true);

  if (listeners.local < 0) {
    int saved = errno;

    ipc_close(listeners);
    errno = saved;

    return false;
  }

  return true;
}

void ipc_close(IpcListeners &listeners) {
  for (int *fd : {&listeners.network, &listeners.local}) {
    if (*fd >= 0)
      close(*fd);

    *fd = -1;
  }
}

void ipc_serve(const IpcListeners &listeners) {
  const int fds[] = {listeners.network, listeners.local};
  int failures = 0;

  while (!daemon_should_stop()) {
    daemon_idle();

    pollfd items[] = {{fds[0], POLLIN, 0}, {fds[1], POLLIN, 0}};
    int ready = poll(items, 2, 1000);

    if (ready < 0) {
      if (errno == EINTR)
        continue;

      hen_log(ERROR, "[IPC] Poll failed (errno %d)", errno);
      return;
    }

    if (!ready) {
      for (int fd : fds) {
        int error = 0;
        socklen_t length = sizeof(error);

        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &length) < 0 ||
            error) {
          hen_log(ERROR, "[IPC] The listener died (errno %d)", error);
          return;
        }
      }

      continue;
    }

    for (int i = 0; i < 2; ++i) {
      if (!items[i].revents)
        continue;

      if (!(items[i].revents & POLLIN)) {
        hen_log(INFO, "[IPC] The listener closed (events 0x%x)",
                items[i].revents);
        return;
      }

      int client;
      Accepted taken = take_client(fds[i], client, failures);

      if (taken == Accepted::Dead)
        return;

      if (taken == Accepted::Client)
        serve_client(client, i == 0);
    }
  }
}
