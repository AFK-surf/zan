#include <CoreFoundation/CoreFoundation.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <mach-o/dyld.h>
#include <spawn.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

// Independent parent-directory helper (never uses POSIX dirname()'s shared static buffer — P0-1).
static bool parent_dir(const char* src, char* dst, size_t dst_sz) {
  if (!src || !dst || dst_sz == 0) return false;
  size_t len = strlen(src);
  if (len == 0 || len >= dst_sz) return false;
  memcpy(dst, src, len + 1);
  while (len > 1 && dst[len - 1] == '/') {
    dst[--len] = '\0';
  }
  char* slash = strrchr(dst, '/');
  if (!slash) {
    if (dst_sz < 2) return false;
    dst[0] = '.';
    dst[1] = '\0';
    return true;
  }
  if (slash == dst) {
    dst[1] = '\0';
    return true;
  }
  *slash = '\0';
  return true;
}

static bool has_flag(int argc, char** argv, const char* prefix) {
  size_t plen = strlen(prefix);
  for (int i = 1; i < argc; i++) {
    if (strcmp(argv[i], "--") == 0) {
      return false;
    }
    if (strncmp(argv[i], prefix, plen) == 0 &&
        (argv[i][plen] == '=' || argv[i][plen] == '\0')) {
      return true;
    }
  }
  return false;
}

static const char* find_flag_value(int argc, char** argv, const char* prefix) {
  size_t plen = strlen(prefix);
  for (int i = 1; i < argc; i++) {
    if (strcmp(argv[i], "--") == 0) {
      return NULL;
    }
    if (strncmp(argv[i], prefix, plen) == 0 && argv[i][plen] == '=') {
      return argv[i] + plen + 1;
    }
    if (strcmp(argv[i], prefix) == 0 && i + 1 < argc) {
      return argv[i + 1];
    }
  }
  return NULL;
}

static bool file_exists(const char* path) {
  struct stat st;
  return stat(path, &st) == 0;
}

// Resolve a macOS App Translocation mount path back to its real on-disk .app
// bundle via Security.framework + CoreFoundation (loaded dynamically with zero
// private headers). Only accepts an existing, writable .app outside /Volumes/
// and /AppTranslocation/.
static bool resolve_translocated_app_path(
    const char* app_dir, char* out_dir, size_t out_sz) {
  if (!app_dir || !out_dir || out_sz == 0) return false;
  if (strstr(app_dir, "/AppTranslocation/") == NULL) return false;

  typedef CFURLRef (*cf_url_create_from_fs_fn)(
      CFAllocatorRef, const UInt8*, CFIndex, Boolean);
  typedef Boolean (*cf_url_get_fs_fn)(CFURLRef, Boolean, UInt8*, CFIndex);
  typedef void (*cf_release_fn)(CFTypeRef);
  typedef Boolean (*sec_is_translocated_fn)(CFURLRef, bool*, CFErrorRef*);
  typedef CFURLRef (*sec_create_original_fn)(CFURLRef, CFErrorRef*);

  void* cf_handle = dlopen(
      "/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation",
      RTLD_LAZY | RTLD_LOCAL);
  if (!cf_handle) return false;

  void* sec_handle = dlopen(
      "/System/Library/Frameworks/Security.framework/Security",
      RTLD_LAZY | RTLD_LOCAL);
  if (!sec_handle) {
    dlclose(cf_handle);
    return false;
  }

  cf_url_create_from_fs_fn cf_create = (cf_url_create_from_fs_fn)dlsym(
      cf_handle, "CFURLCreateFromFileSystemRepresentation");
  cf_url_get_fs_fn cf_get_fs = (cf_url_get_fs_fn)dlsym(
      cf_handle, "CFURLGetFileSystemRepresentation");
  cf_release_fn cf_release = (cf_release_fn)dlsym(cf_handle, "CFRelease");
  sec_is_translocated_fn sec_is_trans = (sec_is_translocated_fn)dlsym(
      sec_handle, "SecTranslocateIsTranslocatedURL");
  sec_create_original_fn sec_create_orig = (sec_create_original_fn)dlsym(
      sec_handle, "SecTranslocateCreateOriginalPathForURL");

  bool resolved_ok = false;
  char raw_orig[PATH_MAX];
  raw_orig[0] = '\0';

  if (cf_create && cf_get_fs && cf_release && sec_is_trans && sec_create_orig) {
    CFURLRef trans_url = cf_create(
        NULL, (const UInt8*)app_dir, (CFIndex)strlen(app_dir), true);
    if (trans_url) {
      bool is_translocated = false;
      if (sec_is_trans(trans_url, &is_translocated, NULL) && is_translocated) {
        CFURLRef orig_url = sec_create_orig(trans_url, NULL);
        if (orig_url) {
          if (cf_get_fs(orig_url, true, (UInt8*)raw_orig,
                        (CFIndex)sizeof(raw_orig)) &&
              raw_orig[0] == '/') {
            resolved_ok = true;
          }
          cf_release(orig_url);
        }
      }
      cf_release(trans_url);
    }
  }

  dlclose(sec_handle);
  dlclose(cf_handle);
  if (!resolved_ok) return false;

  char canonical[PATH_MAX];
  if (!realpath(raw_orig, canonical)) return false;

  size_t clen = strlen(canonical);
  while (clen > 1 && canonical[clen - 1] == '/') {
    canonical[--clen] = '\0';
  }
  if (clen <= 5 || strcmp(canonical + clen - 4, ".app") != 0) return false;
  if (strcmp(canonical, "/Volumes") == 0 ||
      strncmp(canonical, "/Volumes/", 9) == 0) {
    return false;
  }
  if (strstr(canonical, "/AppTranslocation/") != NULL) return false;

  struct stat st;
  if (stat(canonical, &st) != 0 || !S_ISDIR(st.st_mode)) return false;

  char parent[PATH_MAX];
  if (!parent_dir(canonical, parent, sizeof(parent)) ||
      access(parent, W_OK | X_OK) != 0) {
    return false;
  }

  if (clen >= out_sz) return false;
  memcpy(out_dir, canonical, clen + 1);
  return true;
}

static void spawn_detached(const char* bin, char* const argv[]) {
  posix_spawnattr_t attr;
  posix_spawn_file_actions_t actions;
  if (posix_spawnattr_init(&attr) != 0) return;
  if (posix_spawn_file_actions_init(&actions) != 0) {
    posix_spawnattr_destroy(&attr);
    return;
  }
  posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
  posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, "/dev/null", O_WRONLY, 0);
  posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
  posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSID);

  pid_t child = 0;
  (void)posix_spawn(&child, bin, &actions, &attr, argv, environ);

  posix_spawn_file_actions_destroy(&actions);
  posix_spawnattr_destroy(&attr);
}

static int run_sync_status(const char* bin, char* const argv[]) {
  posix_spawn_file_actions_t actions;
  if (posix_spawn_file_actions_init(&actions) != 0) return -1;
  posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
  posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, "/dev/null", O_WRONLY, 0);

  pid_t child = 0;
  int rc = posix_spawn(&child, bin, &actions, NULL, argv, environ);
  posix_spawn_file_actions_destroy(&actions);
  if (rc != 0) return -1;

  int status = 0;
  while (waitpid(child, &status, 0) < 0) {
    if (errno != EINTR) return -1;
  }
  if (WIFEXITED(status)) return WEXITSTATUS(status);
  return -1;
}

static bool run_prepare_shell(
    const char* updater_bin,
    const char* user_data_dir,
    const char* bundled_shell,
    const char* version_file,
    char* out_shell_dir,
    size_t out_shell_sz,
    char* out_verify_ver,
    size_t out_verify_sz) {
  int pipefd[2];
  if (pipe(pipefd) != 0) return false;

  posix_spawn_file_actions_t actions;
  if (posix_spawn_file_actions_init(&actions) != 0) {
    close(pipefd[0]);
    close(pipefd[1]);
    return false;
  }
  posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
  posix_spawn_file_actions_adddup2(&actions, pipefd[1], STDOUT_FILENO);
  posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
  posix_spawn_file_actions_addclose(&actions, pipefd[0]);
  posix_spawn_file_actions_addclose(&actions, pipefd[1]);

  char* argv[] = {
      (char*)updater_bin,
      (char*)"prepare-shell",
      (char*)"--user-data-dir",
      (char*)user_data_dir,
      (char*)"--bundled-shell-dir",
      (char*)bundled_shell,
      (char*)"--version-file",
      (char*)version_file,
      NULL,
  };

  pid_t child = 0;
  int rc = posix_spawn(&child, updater_bin, &actions, NULL, argv, environ);
  posix_spawn_file_actions_destroy(&actions);
  close(pipefd[1]);
  if (rc != 0) {
    close(pipefd[0]);
    return false;
  }

  char buf[PATH_MAX * 2];
  size_t total = 0;
  ssize_t n = 0;
  while (total + 1 < sizeof(buf) &&
         (n = read(pipefd[0], buf + total, sizeof(buf) - 1 - total)) > 0) {
    total += (size_t)n;
  }
  buf[total] = '\0';
  close(pipefd[0]);

  int status = 0;
  while (waitpid(child, &status, 0) < 0 && errno == EINTR) {}
  if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
    return false;
  }

  out_shell_dir[0] = '\0';
  out_verify_ver[0] = '\0';
  char* saveptr = NULL;
  for (char* line = strtok_r(buf, "\r\n", &saveptr); line != NULL;
       line = strtok_r(NULL, "\r\n", &saveptr)) {
    if (strncmp(line, "SHELL_DIR=", 10) == 0) {
      snprintf(out_shell_dir, out_shell_sz, "%s", line + 10);
    } else if (strncmp(line, "VERIFY_VER=", 11) == 0) {
      snprintf(out_verify_ver, out_verify_sz, "%s", line + 11);
    }
  }
  return out_shell_dir[0] != '\0';
}

// P1-5: Wait for any in-flight exit-time swap holding apply.lock to finish before exec'ing Chromium.
// Returns true if the bundle at app_dir changed inode while waiting (caller should re-exec new launcher).
static bool wait_for_inflight_swap(const char* user_data_dir, const char* app_dir) {
  if (!user_data_dir || user_data_dir[0] == '\0') return false;
  struct stat before_st;
  bool had_before = (stat(app_dir, &before_st) == 0);

  char lock_path[PATH_MAX];
  snprintf(lock_path, sizeof(lock_path), "%s/updates/apply.lock", user_data_dir);
  int fd = open(lock_path, O_RDONLY);
  if (fd < 0) return false;
  while (flock(fd, LOCK_SH) < 0 && errno == EINTR) {}
  flock(fd, LOCK_UN);
  close(fd);

  struct stat after_st;
  if (had_before && stat(app_dir, &after_st) == 0) {
    return (before_st.st_ino != after_st.st_ino || before_st.st_dev != after_st.st_dev);
  }
  return false;
}

int main(int argc, char** argv) {
  uint32_t size = 0;
  _NSGetExecutablePath(NULL, &size);
  char* raw_path = (char*)malloc(size + 1);
  if (!raw_path || _NSGetExecutablePath(raw_path, &size) != 0) {
    fprintf(stderr, "ZanLauncher: failed to resolve executable path\n");
    return 1;
  }

  char resolved[PATH_MAX];
  if (!realpath(raw_path, resolved)) {
    fprintf(stderr, "ZanLauncher: failed to canonicalize executable path\n");
    free(raw_path);
    return 1;
  }
  free(raw_path);

  char macos_dir[PATH_MAX];
  char contents_dir[PATH_MAX];
  char app_dir[PATH_MAX];
  if (!parent_dir(resolved, macos_dir, sizeof(macos_dir)) ||
      !parent_dir(macos_dir, contents_dir, sizeof(contents_dir)) ||
      !parent_dir(contents_dir, app_dir, sizeof(app_dir))) {
    fprintf(stderr, "ZanLauncher: failed to resolve bundle hierarchy\n");
    return 1;
  }

  char install_root[PATH_MAX];
  if (!resolve_translocated_app_path(app_dir, install_root,
                                     sizeof(install_root))) {
    snprintf(install_root, sizeof(install_root), "%s", app_dir);
  }

  char chromium_bin[PATH_MAX];
  snprintf(chromium_bin, sizeof(chromium_bin), "%s/Chromium", macos_dir);

  char updater_bin[PATH_MAX];
  snprintf(updater_bin, sizeof(updater_bin), "%s/zan-updater", macos_dir);

  char bundled_shell[PATH_MAX];
  snprintf(bundled_shell, sizeof(bundled_shell), "%s/Resources/zan-shell", contents_dir);

  char version_file[PATH_MAX];
  snprintf(version_file, sizeof(version_file), "%s/Resources/zan-version.json", contents_dir);

  const char* home = getenv("HOME");
  const char* custom_ud = find_flag_value(argc, argv, "--user-data-dir");
  char user_data_dir[PATH_MAX];
  char user_data_flag[PATH_MAX + 32];
  bool inject_user_data = false;

  if (custom_ud && custom_ud[0] != '\0') {
    snprintf(user_data_dir, sizeof(user_data_dir), "%s", custom_ud);
  } else if (home && home[0] != '\0') {
    snprintf(user_data_dir, sizeof(user_data_dir), "%s/Library/Application Support/Zan", home);
    snprintf(user_data_flag, sizeof(user_data_flag), "--user-data-dir=%s", user_data_dir);
    inject_user_data = true;
  } else {
    user_data_dir[0] = '\0';
  }

  const char* already_applied = getenv("ZAN_UPDATE_APPLIED");
  bool can_reexec = (!already_applied || strcmp(already_applied, "1") != 0);

  // 0. P1-5: If an exit-time swap is currently running, wait for apply.lock and re-exec new launcher.
  if (can_reexec && wait_for_inflight_swap(user_data_dir, install_root)) {
    char new_launcher[PATH_MAX];
    int n = snprintf(new_launcher, sizeof(new_launcher),
                     "%s/Contents/MacOS/ZanLauncher", install_root);
    if (n > 0 && (size_t)n < sizeof(new_launcher)) {
      setenv("ZAN_UPDATE_APPLIED", "1", 1);
      execv(new_launcher, argv);
    } else {
      fprintf(stderr, "ZanLauncher: install root path too long for re-exec\n");
    }
  }

  bool has_updater = (user_data_dir[0] != '\0') && file_exists(updater_bin);
  char self_pid_str[32];
  snprintf(self_pid_str, sizeof(self_pid_str), "%d", (int)getpid());

  // 1. Cold-start fallback apply: pass --caller-pid so apply excludes waiting ZanLauncher (P1-4),
  //    plus --install-root and --running-bundle-dir to bind apply to this installation and detect
  //    processes running under a current App Translocation mount.
  if (has_updater && can_reexec) {
    char pending_file[PATH_MAX];
    snprintf(pending_file, sizeof(pending_file), "%s/updates/pending.json", user_data_dir);
    if (file_exists(pending_file)) {
      char* apply_argv[] = {
          updater_bin,
          (char*)"apply",
          (char*)"--user-data-dir",
          user_data_dir,
          (char*)"--caller-pid",
          self_pid_str,
          (char*)"--install-root",
          install_root,
          (char*)"--running-bundle-dir",
          app_dir,
          NULL,
      };
      if (run_sync_status(updater_bin, apply_argv) == 0) {
        char new_launcher[PATH_MAX];
        int n = snprintf(new_launcher, sizeof(new_launcher),
                         "%s/Contents/MacOS/ZanLauncher", install_root);
        if (n > 0 && (size_t)n < sizeof(new_launcher)) {
          setenv("ZAN_UPDATE_APPLIED", "1", 1);
          execv(new_launcher, argv);
        } else {
          fprintf(stderr, "ZanLauncher: install root path too long for re-exec\n");
        }
      }
    }
  }

  // 2. Resolve active shell (Layer A vs bundled) and materialize <UserData>/shell-runtime/.
  char resolved_shell_dir[PATH_MAX];
  snprintf(resolved_shell_dir, sizeof(resolved_shell_dir), "%s", bundled_shell);
  char verify_ver[128];
  verify_ver[0] = '\0';

  bool inject_shell =
      !has_flag(argc, argv, "--zan-shell-dir") && file_exists(bundled_shell);
  if (inject_shell && has_updater) {
    char prepared[PATH_MAX];
    if (run_prepare_shell(updater_bin, user_data_dir, bundled_shell, version_file,
                          prepared, sizeof(prepared), verify_ver, sizeof(verify_ver))) {
      snprintf(resolved_shell_dir, sizeof(resolved_shell_dir), "%s", prepared);
    }
  }

  char shell_flag[PATH_MAX + 32];
  snprintf(shell_flag, sizeof(shell_flag), "--zan-shell-dir=%s", resolved_shell_dir);

  // 3. Spawn detached boot verifier (P0-4 + P1-B) and background update checker (P1-8).
  if (has_updater) {
    if (verify_ver[0] != '\0') {
      char* verify_argv[] = {
          updater_bin,
          (char*)"verify-boot",
          (char*)"--user-data-dir",
          user_data_dir,
          (char*)"--shell-version",
          verify_ver,
          (char*)"--pid",
          self_pid_str,
          NULL,
      };
      spawn_detached(updater_bin, verify_argv);
    }

    char* check_argv[] = {
        updater_bin,
        (char*)"check",
        (char*)"--user-data-dir",
        user_data_dir,
        (char*)"--bundle-dir",
        install_root,
        (char*)"--install-root",
        install_root,
        (char*)"--running-bundle-dir",
        app_dir,
        (char*)"--version-file",
        version_file,
        (char*)"--watch-pid",
        self_pid_str,
        (char*)"--startup-delay",
        (char*)"15s",
        (char*)"--min-interval",
        (char*)"4h",
        NULL,
    };
    spawn_detached(updater_bin, check_argv);
  }

  bool inject_no_first_run =
      !has_flag(argc, argv, "--no-first-run") &&
      !has_flag(argc, argv, "--force-first-run");

  int new_argc = argc + (inject_shell ? 1 : 0) + (inject_user_data ? 1 : 0) +
                 (inject_no_first_run ? 1 : 0);
  char** new_argv = (char**)calloc((size_t)new_argc + 1, sizeof(char*));
  if (!new_argv) {
    fprintf(stderr, "ZanLauncher: out of memory\n");
    return 1;
  }

  int idx = 0;
  new_argv[idx++] = chromium_bin;
  if (inject_shell) {
    new_argv[idx++] = shell_flag;
  }
  if (inject_user_data) {
    new_argv[idx++] = user_data_flag;
  }
  if (inject_no_first_run) {
    new_argv[idx++] = (char*)"--no-first-run";
  }
  for (int i = 1; i < argc; i++) {
    new_argv[idx++] = argv[i];
  }
  new_argv[idx] = NULL;

  // Signal Chromium's ZAN_LAUNCHER_TRAMPOLINE_V1 entry point not to trampoline back.
  setenv("ZAN_LAUNCHER_DONE", "1", 1);
  execv(chromium_bin, new_argv);
  perror("ZanLauncher: execv Chromium failed");
  return 127;
}
