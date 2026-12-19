#include "utils.h"
#include "prop_info.h"

#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <paths.h>
#include <errno.h>
#include <dlfcn.h>
#include <sys/system_properties.h>

#define LOG_TAG "[adbex][adbd]"

EXPORT int __android_log_is_debuggable() { return 1; }

typedef int (*selinux_android_setcon_t)(const char* con);
selinux_android_setcon_t orig_selinux_android_setcon;
EXPORT int selinux_android_setcon(const char* con) {
  if (likely(orig_selinux_android_setcon && orig_selinux_android_setcon != selinux_android_setcon)) {
    int ret = orig_selinux_android_setcon(con);
    if (ret == 0) {
      return 0;
    }
    klog(LOG_TAG, "selinux_android_setcon(%s) failed: %d (errno=%d)", con ? con : "(null)", ret, errno);
  }
  return 0;
}

// For Android 9+
typedef void (*callback_t)(void* cookie, const char* name, const char* value, uint32_t serial);
typedef void (*__system_property_read_callback_t)(const prop_info* pi, callback_t callback, void* cookie);
__system_property_read_callback_t orig___system_property_read_callback;
EXPORT void __system_property_read_callback(const prop_info* pi, callback_t callback, void* cookie) {
  if (unlikely(!strcmp(pi->name, "ro.debuggable"))) {
    klog(LOG_TAG, "__system_property_read_callback: replaced ro.debuggable");
    callback(cookie, pi->name, "1", pi->serial);
  } else if (unlikely(!strcmp(pi->name, "ro.boot.verifiedbootstate"))) {
    klog(LOG_TAG, "__system_property_read_callback: replaced ro.boot.verifiedbootstate");
    callback(cookie, pi->name, "orange", pi->serial);
  } else if (likely(orig___system_property_read_callback)) {
    orig___system_property_read_callback(pi, callback, cookie);
  }
}

// For Android 8+
typedef int (*__system_property_read_t)(const prop_info* pi, char* name, char* value);
__system_property_read_t orig___system_property_read;
EXPORT int __system_property_read(const prop_info* pi, char* name, char* value) {
  if (unlikely(!strcmp(pi->name, "ro.debuggable"))) {
    klog(LOG_TAG, "__system_property_read: replaced ro.debuggable");
    if (name) strlcpy(name, pi->name, PROP_NAME_MAX);
    strcpy(value, "1");
    return (int)strlen("1");
  } else if (unlikely(!strcmp(pi->name, "ro.boot.verifiedbootstate"))) {
    klog(LOG_TAG, "__system_property_read: replaced ro.boot.verifiedbootstate");
    if (name) strlcpy(name, pi->name, PROP_NAME_MAX);
    strcpy(value, "orange");
    return (int)strlen("orange");
  } else if (likely(orig___system_property_read)) {
    return orig___system_property_read(pi, name, value);
  }
  return 0;
}

// For Android 7+
typedef int (*__system_property_get_t)(const char* name, char* value);
__system_property_get_t orig___system_property_get;
EXPORT int __system_property_get(const char* name, char* value) {
  if (unlikely(!strcmp(name, "ro.debuggable"))) {
    klog(LOG_TAG, "__system_property_get: replaced ro.debuggable");
    strcpy(value, "1");
    return (int)strlen("1");
  } else if (unlikely(!strcmp(name, "ro.boot.verifiedbootstate"))) {
    klog(LOG_TAG, "__system_property_get: replaced ro.boot.verifiedbootstate");
    strcpy(value, "orange");
    return (int)strlen("orange");
  } else if (likely(orig___system_property_get)) {
    return orig___system_property_get(name, value);
  }
  return 0;
}

typedef int (*execle_t)(const char* path, const char* arg0, ...);
execle_t orig_execle;
EXPORT int execle(UNUSED const char* path, const char* arg0, ...) {
  va_list ap;
  va_start(ap, arg0);
  int argc = 1;
  const char *arg, *tmp;
  while ((tmp = va_arg(ap, char*))) {
    arg = tmp;
    argc++;
  }
  char** envp = va_arg(ap, char**);
  va_end(ap);

  const char* sh_path = _PATH_BSHELL;
  char shell[PROP_VALUE_MAX];
  shell[0] = 0;
  __system_property_get("persist.sys.adb.shell", shell);
  if (likely(shell[0] && access(shell, X_OK) == 0)) {
    sh_path = shell;
  }

  if (unlikely(!orig_execle)) {
    errno = EINVAL;
    return -1;
  }

  // KSU compatibility: inject ENV=/data/adb/ksu/.ksurc into envp when running as root
  char** new_envp = NULL;
  if (getuid() == 0 && access("/data/adb/ksu/.ksurc", F_OK) == 0) {
    int env_count = 0;
    while (envp[env_count]) env_count++;
    new_envp = malloc((env_count + 2) * sizeof(char*));
    if (new_envp) {
      int j = 0;
      for (int i = 0; i < env_count; i++) {
        if (strncmp(envp[i], "ENV=", 4) != 0) {
          new_envp[j++] = envp[i];
        }
      }
      new_envp[j++] = "ENV=/data/adb/ksu/.ksurc";
      new_envp[j] = NULL;
      envp = new_envp;
    }
  }

  int ret = -1;
  if (likely(argc == 1 || argc == 2)) {
    ret = orig_execle(sh_path, sh_path, "-", NULL, envp);
  } else if (argc == 3) {
    ret = orig_execle(sh_path, sh_path, "-c", arg, NULL, envp);
  } else {
    errno = EINVAL;
  }

  free(new_envp);
  return ret;
}

CONSTRUCTOR UNUSED void adbex_adbd_main() {
  klog(LOG_TAG, "injected into adbd");
  unsetenv("LD_PRELOAD");

  void* libc = dlopen("libc.so", RTLD_NOW);
  if (libc) {
    orig___system_property_read_callback =
        (__system_property_read_callback_t)dlsym(libc, "__system_property_read_callback");
    orig___system_property_read = (__system_property_read_t)dlsym(libc, "__system_property_read");
    orig___system_property_get = (__system_property_get_t)dlsym(libc, "__system_property_get");
    orig_execle = (execle_t)dlsym(libc, "execle");
  }
  void* libselinux = dlopen("libselinux.so", RTLD_NOW);
  if (libselinux) {
    orig_selinux_android_setcon = (selinux_android_setcon_t)dlsym(libselinux, "selinux_android_setcon");
  }
  klog(LOG_TAG, "__system_property_read_callback: %p", orig___system_property_read_callback);
  klog(LOG_TAG, "__system_property_read: %p", orig___system_property_read);
  klog(LOG_TAG, "__system_property_get: %p", orig___system_property_get);
  klog(LOG_TAG, "execle: %p", orig_execle);
  klog(LOG_TAG, "selinux_android_setcon: %p", orig_selinux_android_setcon);

  char ro_secure[PROP_VALUE_MAX] = {0};
  char adb_root[PROP_VALUE_MAX] = {0};
  int is_adb_root = 0;
  if (orig___system_property_get) {
    int secure_len = orig___system_property_get("ro.secure", ro_secure);
    int root_len = orig___system_property_get("service.adb.root", adb_root);
    if ((secure_len > 0 && strcmp(ro_secure, "0") == 0) ||
        (root_len > 0 && strcmp(adb_root, "1") == 0)) {
      is_adb_root = !(root_len > 0 && strcmp(adb_root, "0") == 0);
    }
  }

  // KSU compatibility: append /data/adb/ksu/bin to PATH when running as root
  if (is_adb_root && access("/data/adb/ksu/bin", F_OK) == 0) {
    const char* path = getenv("PATH");
    if (path && *path) {
      char new_path[PATH_MAX];
      strlcpy(new_path, path, sizeof(new_path));
      strlcat(new_path, ":/data/adb/ksu/bin", sizeof(new_path));
      setenv("PATH", new_path, 1);
    } else {
      setenv("PATH", "/data/adb/ksu/bin", 1);
    }
  }
}
