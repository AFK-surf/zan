#include <jni.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

extern JavaVM *invar_android_vm(void);

typedef struct PlayAuthEvent {
  int32_t request_id;
  int32_t kind;
  char *fields[4];
  size_t lens[4];
  struct PlayAuthEvent *next;
} PlayAuthEvent;

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cond = PTHREAD_COND_INITIALIZER;
static jclass g_bridge_cls = NULL;
static jmethodID g_start_mid = NULL;
static jmethodID g_cancel_mid = NULL;
static PlayAuthEvent *g_head = NULL;
static PlayAuthEvent *g_tail = NULL;
static PlayAuthEvent *g_current = NULL;
static int g_shutdown = 0;

static void secure_zero(void *ptr, size_t len) {
  if (!ptr || len == 0) return;
  volatile unsigned char *p = (volatile unsigned char *)ptr;
  while (len--) *p++ = 0;
}

static void free_event(PlayAuthEvent *ev) {
  if (!ev) return;
  if (ev->fields[0]) secure_zero(ev->fields[0], ev->lens[0]);
  for (int i = 0; i < 4; i++) free(ev->fields[i]);
  free(ev);
}

static int32_t copy_str_out(const char *src, size_t len, char *buf, int32_t cap) {
  if (!buf || cap <= 0) return (int32_t)len;
  size_t max_copy = (size_t)(cap - 1);
  size_t n = len < max_copy ? len : max_copy;
  if (n > 0 && src) memcpy(buf, src, n);
  buf[n] = '\0';
  return (int32_t)n;
}

static int32_t write_err(char *buf, int32_t cap, const char *msg) {
  if (!msg) msg = "unknown_error";
  return copy_str_out(msg, strlen(msg), buf, cap);
}

static char *dup_jstring(JNIEnv *env, jstring js, size_t *out_len) {
  *out_len = 0;
  if (!js) return NULL;
  const char *utf = (*env)->GetStringUTFChars(env, js, NULL);
  if (!utf) {
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    return NULL;
  }
  size_t len = strlen(utf);
  char *copy = NULL;
  if (len > 0 && (copy = (char *)malloc(len + 1)) != NULL) {
    memcpy(copy, utf, len + 1);
    *out_len = len;
  }
  (*env)->ReleaseStringUTFChars(env, js, utf);
  return copy;
}

static JNIEnv *attach_jni_env(JavaVM *vm, int *did_attach) {
  *did_attach = 0;
  if (!vm) return NULL;
  JNIEnv *env = NULL;
  jint rc = (*vm)->GetEnv(vm, (void **)&env, JNI_VERSION_1_6);
  if (rc == JNI_OK) return env;
  if (rc == JNI_EDETACHED && (*vm)->AttachCurrentThread(vm, &env, NULL) == JNI_OK) {
    *did_attach = 1;
    return env;
  }
  return NULL;
}

JNIEXPORT jboolean JNICALL Java_surf_afk_zan_PlayAuthBridge_nativeRegister(JNIEnv *env, jclass cls) {
  if (!env || !cls) return JNI_FALSE;
  pthread_mutex_lock(&g_mu);
  int already = (g_bridge_cls != NULL);
  pthread_mutex_unlock(&g_mu);
  if (already) return JNI_TRUE;

  jmethodID start_mid = (*env)->GetStaticMethodID(env, cls, "start", "(ILjava/lang/String;)Ljava/lang/String;");
  if (!start_mid || (*env)->ExceptionCheck(env)) { (*env)->ExceptionClear(env); return JNI_FALSE; }
  jmethodID cancel_mid = (*env)->GetStaticMethodID(env, cls, "cancelActive", "()V");
  if (!cancel_mid || (*env)->ExceptionCheck(env)) { (*env)->ExceptionClear(env); return JNI_FALSE; }
  jclass global_cls = (jclass)(*env)->NewGlobalRef(env, cls);
  if (!global_cls || (*env)->ExceptionCheck(env)) {
    (*env)->ExceptionClear(env);
    if (global_cls) (*env)->DeleteGlobalRef(env, global_cls);
    return JNI_FALSE;
  }

  pthread_mutex_lock(&g_mu);
  if (g_bridge_cls != NULL) {
    pthread_mutex_unlock(&g_mu);
    (*env)->DeleteGlobalRef(env, global_cls);
    return JNI_TRUE;
  }
  g_bridge_cls = global_cls;
  g_start_mid = start_mid;
  g_cancel_mid = cancel_mid;
  g_shutdown = 0;
  pthread_mutex_unlock(&g_mu);
  return JNI_TRUE;
}

JNIEXPORT void JNICALL Java_surf_afk_zan_PlayAuthBridge_nativeOnEvent(
    JNIEnv *env, jclass cls, jint request_id, jint kind,
    jstring j_token, jstring j_scopes, jstring j_account, jstring j_error) {
  (void)cls;
  if (!env) return;
  PlayAuthEvent *ev = (PlayAuthEvent *)calloc(1, sizeof(PlayAuthEvent));
  if (!ev) return;
  ev->request_id = (int32_t)request_id;
  ev->kind = (int32_t)kind;
  jstring args[4] = {j_token, j_scopes, j_account, j_error};
  for (int i = 0; i < 4; i++) ev->fields[i] = dup_jstring(env, args[i], &ev->lens[i]);

  pthread_mutex_lock(&g_mu);
  if (g_shutdown) {
    pthread_mutex_unlock(&g_mu);
    free_event(ev);
    return;
  }
  if (g_tail) { g_tail->next = ev; g_tail = ev; } else { g_head = g_tail = ev; }
  pthread_cond_signal(&g_cond);
  pthread_mutex_unlock(&g_mu);
}

int32_t zan_play_auth_start(
    int32_t request_id, const char *scopes_ptr, int64_t scopes_len, char *err_buf, int32_t err_cap) {
  if (request_id <= 0) return write_err(err_buf, err_cap, "invalid_request_id");
  if (!scopes_ptr || scopes_len <= 0 || scopes_len > 65536) return write_err(err_buf, err_cap, "missing_scopes");

  pthread_mutex_lock(&g_mu);
  jclass cls = g_bridge_cls;
  jmethodID start_mid = g_start_mid;
  pthread_mutex_unlock(&g_mu);
  if (!cls || !start_mid) return write_err(err_buf, err_cap, "play_auth_bridge_not_registered");

  JavaVM *vm = invar_android_vm();
  if (!vm) return write_err(err_buf, err_cap, "android_vm_unavailable");
  int did_attach = 0;
  JNIEnv *env = attach_jni_env(vm, &did_attach);
  if (!env) return write_err(err_buf, err_cap, "jni_attach_failed");

  char *scopes_cstr = (char *)malloc((size_t)scopes_len + 1);
  if (!scopes_cstr) {
    if (did_attach) (*vm)->DetachCurrentThread(vm);
    return write_err(err_buf, err_cap, "oom");
  }
  memcpy(scopes_cstr, scopes_ptr, (size_t)scopes_len);
  scopes_cstr[scopes_len] = '\0';
  jstring j_scopes = (*env)->NewStringUTF(env, scopes_cstr);
  free(scopes_cstr);
  if (!j_scopes || (*env)->ExceptionCheck(env)) {
    (*env)->ExceptionClear(env);
    if (j_scopes) (*env)->DeleteLocalRef(env, j_scopes);
    if (did_attach) (*vm)->DetachCurrentThread(vm);
    return write_err(err_buf, err_cap, "jni_scopes_alloc_failed");
  }

  jstring j_ret = (jstring)(*env)->CallStaticObjectMethod(env, cls, start_mid, (jint)request_id, j_scopes);
  (*env)->DeleteLocalRef(env, j_scopes);
  int32_t err_len = 0;
  if ((*env)->ExceptionCheck(env)) {
    (*env)->ExceptionClear(env);
    if (j_ret) (*env)->DeleteLocalRef(env, j_ret);
    err_len = write_err(err_buf, err_cap, "play_auth_jni_exception");
  } else if (j_ret) {
    const char *ret_utf = (*env)->GetStringUTFChars(env, j_ret, NULL);
    if (ret_utf) {
      if (ret_utf[0] != '\0') err_len = write_err(err_buf, err_cap, ret_utf);
      (*env)->ReleaseStringUTFChars(env, j_ret, ret_utf);
    } else if ((*env)->ExceptionCheck(env)) {
      (*env)->ExceptionClear(env);
      err_len = write_err(err_buf, err_cap, "play_auth_jni_string_error");
    }
    (*env)->DeleteLocalRef(env, j_ret);
  }
  if (did_attach) (*vm)->DetachCurrentThread(vm);
  return err_len;
}

void zan_play_auth_cancel(void) {
  pthread_mutex_lock(&g_mu);
  jclass cls = g_bridge_cls;
  jmethodID cancel_mid = g_cancel_mid;
  PlayAuthEvent *dropped = g_head;
  g_head = g_tail = NULL;
  pthread_mutex_unlock(&g_mu);

  while (dropped) { PlayAuthEvent *next = dropped->next; free_event(dropped); dropped = next; }

  if (!cls || !cancel_mid) return;
  JavaVM *vm = invar_android_vm();
  if (!vm) return;
  int did_attach = 0;
  JNIEnv *env = attach_jni_env(vm, &did_attach);
  if (!env) return;
  (*env)->CallStaticVoidMethod(env, cls, cancel_mid);
  if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
  if (did_attach) (*vm)->DetachCurrentThread(vm);
}

void zan_play_auth_shutdown(void) {
  pthread_mutex_lock(&g_mu);
  g_shutdown = 1;
  PlayAuthEvent *head = g_head;
  PlayAuthEvent *cur = g_current;
  g_head = g_tail = g_current = NULL;
  pthread_cond_broadcast(&g_cond);
  pthread_mutex_unlock(&g_mu);
  free_event(cur);
  while (head) { PlayAuthEvent *next = head->next; free_event(head); head = next; }
}

void zan_play_auth_reset(void) {
  pthread_mutex_lock(&g_mu);
  g_shutdown = 0;
  pthread_mutex_unlock(&g_mu);
}

int32_t zan_play_auth_wait_next(int32_t *out_request_id, int32_t *out_kind) {
  pthread_mutex_lock(&g_mu);
  PlayAuthEvent *old_cur = g_current;
  g_current = NULL;
  pthread_mutex_unlock(&g_mu);
  free_event(old_cur);

  pthread_mutex_lock(&g_mu);
  while (!g_head && !g_shutdown) pthread_cond_wait(&g_cond, &g_mu);
  if (!g_head) {
    pthread_mutex_unlock(&g_mu);
    if (out_request_id) *out_request_id = 0;
    if (out_kind) *out_kind = 0;
    return 0;
  }
  PlayAuthEvent *ev = g_head;
  g_head = ev->next;
  if (!g_head) g_tail = NULL;
  ev->next = NULL;
  g_current = ev;
  if (out_request_id) *out_request_id = ev->request_id;
  if (out_kind) *out_kind = ev->kind;
  pthread_mutex_unlock(&g_mu);
  return 1;
}

int32_t zan_play_auth_read_field(int32_t field_id, char *buf, int32_t cap) {
  pthread_mutex_lock(&g_mu);
  const char *src = (g_current && field_id >= 0 && field_id < 4) ? g_current->fields[field_id] : NULL;
  size_t len = (g_current && field_id >= 0 && field_id < 4) ? g_current->lens[field_id] : 0;
  int32_t out = copy_str_out(src, len, buf, cap);
  pthread_mutex_unlock(&g_mu);
  return out;
}

void zan_play_auth_release_current(void) {
  pthread_mutex_lock(&g_mu);
  PlayAuthEvent *cur = g_current;
  g_current = NULL;
  pthread_mutex_unlock(&g_mu);
  free_event(cur);
}
