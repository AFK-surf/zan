#include <libgen.h>
#include <limits.h>
#include <mach-o/dyld.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static bool has_flag(int argc, char** argv, const char* prefix) {
  size_t plen = strlen(prefix);
  for (int i = 1; i < argc; i++) {
    if (strncmp(argv[i], prefix, plen) == 0 &&
        (argv[i][plen] == '=' || argv[i][plen] == '\0')) {
      return true;
    }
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

  char dir_buf[PATH_MAX];
  strncpy(dir_buf, resolved, sizeof(dir_buf) - 1);
  dir_buf[sizeof(dir_buf) - 1] = '\0';
  char* macos_dir = dirname(dir_buf);

  char chromium_bin[PATH_MAX];
  snprintf(chromium_bin, sizeof(chromium_bin), "%s/Chromium", macos_dir);

  char contents_buf[PATH_MAX];
  strncpy(contents_buf, macos_dir, sizeof(contents_buf) - 1);
  contents_buf[sizeof(contents_buf) - 1] = '\0';
  char* contents_dir = dirname(contents_buf);

  char shell_flag[PATH_MAX + 32];
  snprintf(shell_flag, sizeof(shell_flag), "--zan-shell-dir=%s/Resources/zan-shell", contents_dir);

  const char* home = getenv("HOME");
  char user_data_flag[PATH_MAX + 64];
  bool inject_user_data = false;
  if (home && home[0] != '\0' && !has_flag(argc, argv, "--user-data-dir")) {
    snprintf(user_data_flag, sizeof(user_data_flag), "--user-data-dir=%s/Library/Application Support/Zan", home);
    inject_user_data = true;
  }

  bool inject_shell = !has_flag(argc, argv, "--zan-shell-dir");
  int new_argc = argc + (inject_shell ? 1 : 0) + (inject_user_data ? 1 : 0);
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
  for (int i = 1; i < argc; i++) {
    new_argv[idx++] = argv[i];
  }
  new_argv[idx] = NULL;

  execv(chromium_bin, new_argv);
  perror("ZanLauncher: execv Chromium failed");
  return 127;
}
