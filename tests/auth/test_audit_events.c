#include <stdio.h>
#include <string.h>

#include "kernel/log/klog.h"
#include "services/update_agent.h"

#define UPDATE_AGENT_REPOSITORY_PATH "/system/update/repository.ini"
#define UPDATE_AGENT_CACHE_PATH "/system/update/latest.ini"
#define UPDATE_AGENT_STAGE_PATH "/system/update/staged.ini"
#define UPDATE_AGENT_STATE_PATH "/system/update/state.ini"
#define UPDATE_AGENT_IMPORT_PATH "/tmp/update-import.ini"
#define UPDATE_AGENT_PAYLOAD_CACHE_PATH "/system/update/payload.bin"
#define UPDATE_AGENT_GOOD_SHA256 \
  "abcdef0123456789abcdef0123456789abcdef0123456789abcdef0123456789"
#define UPDATE_AGENT_GOOD_SIGNATURE \
  "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa" \
  "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
#define UPDATE_AGENT_PAYLOAD_URL_LINE \
  "payload_url=https://github.com/test/CapyOS/releases/download/v1.0.0/kernel.bin\n"
#define UPDATE_AGENT_SIGNATURE_LINE \
  "signature_ed25519=" UPDATE_AGENT_GOOD_SIGNATURE "\n"

static char g_klog_capture[4096];
static size_t g_klog_capture_len;

static int capture_klog(const char *path, const char *text) {
  size_t i = 0;
  (void)path;
  while (text[i] && g_klog_capture_len + 1u < sizeof(g_klog_capture)) {
    g_klog_capture[g_klog_capture_len++] = text[i++];
  }
  g_klog_capture[g_klog_capture_len] = '\0';
  return 0;
}

static void reset_capture(void) {
  klog_reset();
  g_klog_capture[0] = '\0';
  g_klog_capture_len = 0u;
}

static void flush_capture(void) {
  klog_flush(capture_klog);
}

static int expect_true(int cond, const char *msg) {
  if (!cond) {
    fprintf(stderr, "[audit_events] %s\n", msg);
    return 1;
  }
  return 0;
}

struct fake_file {
  const char *path;
  char text[512];
  int present;
};

/* The payload cache must be part of the fixture: `update_agent_clear_stage`
 * reports -13 when it cannot remove it, mirroring the production remover that
 * treats an absent file as removed but a failed unlink as an error. */
static struct fake_file g_files[] = {
    {UPDATE_AGENT_REPOSITORY_PATH, "", 0},
    {UPDATE_AGENT_CACHE_PATH, "", 0},
    {UPDATE_AGENT_STAGE_PATH, "", 0},
    {UPDATE_AGENT_STATE_PATH, "", 0},
    {UPDATE_AGENT_IMPORT_PATH, "", 0},
    {UPDATE_AGENT_PAYLOAD_CACHE_PATH, "", 0},
    {UPDATE_AGENT_PAYLOAD_CACHE_PATH ".part0", "", 0},
    {UPDATE_AGENT_PAYLOAD_CACHE_PATH ".part1", "", 0},
    {UPDATE_AGENT_PAYLOAD_CACHE_PATH ".part2", "", 0},
    {UPDATE_AGENT_PAYLOAD_CACHE_PATH ".part3", "", 0},
    {UPDATE_AGENT_PAYLOAD_CACHE_PATH ".part4", "", 0},
    {UPDATE_AGENT_PAYLOAD_CACHE_PATH ".part5", "", 0},
    {UPDATE_AGENT_PAYLOAD_CACHE_PATH ".part6", "", 0},
    {UPDATE_AGENT_PAYLOAD_CACHE_PATH ".part7", "", 0},
    {UPDATE_AGENT_PAYLOAD_CACHE_PATH ".part8", "", 0},
    {UPDATE_AGENT_PAYLOAD_CACHE_PATH ".part9", "", 0},
    {UPDATE_AGENT_PAYLOAD_CACHE_PATH ".part10", "", 0},
    {UPDATE_AGENT_PAYLOAD_CACHE_PATH ".part11", "", 0},
    {UPDATE_AGENT_PAYLOAD_CACHE_PATH ".part12", "", 0},
    {UPDATE_AGENT_PAYLOAD_CACHE_PATH ".part13", "", 0},
    {UPDATE_AGENT_PAYLOAD_CACHE_PATH ".part14", "", 0},
    {UPDATE_AGENT_PAYLOAD_CACHE_PATH ".part15", "", 0},
    {UPDATE_AGENT_PAYLOAD_CACHE_PATH ".part16", "", 0},
    {UPDATE_AGENT_PAYLOAD_CACHE_PATH ".part17", "", 0},
    {UPDATE_AGENT_PAYLOAD_CACHE_PATH ".part18", "", 0},
    {UPDATE_AGENT_PAYLOAD_CACHE_PATH ".part19", "", 0},
    {UPDATE_AGENT_PAYLOAD_CACHE_PATH ".part20", "", 0},
    {UPDATE_AGENT_PAYLOAD_CACHE_PATH ".part21", "", 0},
    {UPDATE_AGENT_PAYLOAD_CACHE_PATH ".part22", "", 0},
    {UPDATE_AGENT_PAYLOAD_CACHE_PATH ".part23", "", 0},
    {UPDATE_AGENT_PAYLOAD_CACHE_PATH ".part24", "", 0},
    {UPDATE_AGENT_PAYLOAD_CACHE_PATH ".part25", "", 0},
    {UPDATE_AGENT_PAYLOAD_CACHE_PATH ".part26", "", 0},
    {UPDATE_AGENT_PAYLOAD_CACHE_PATH ".part27", "", 0},
    {UPDATE_AGENT_PAYLOAD_CACHE_PATH ".part28", "", 0},
    {UPDATE_AGENT_PAYLOAD_CACHE_PATH ".part29", "", 0},
    {UPDATE_AGENT_PAYLOAD_CACHE_PATH ".part30", "", 0},
    {UPDATE_AGENT_PAYLOAD_CACHE_PATH ".part31", "", 0},
};

static struct fake_file *find_file(const char *path) {
  size_t i = 0;
  if (!path) return NULL;
  for (i = 0; i < sizeof(g_files) / sizeof(g_files[0]); ++i) {
    if (strcmp(g_files[i].path, path) == 0) return &g_files[i];
  }
  return NULL;
}

static void set_file_text(const char *path, const char *text) {
  struct fake_file *f = find_file(path);
  if (!f) return;
  f->present = text ? 1 : 0;
  f->text[0] = '\0';
  if (text) {
    strncpy(f->text, text, sizeof(f->text) - 1u);
    f->text[sizeof(f->text) - 1u] = '\0';
  }
}

static void reset_files(void) {
  size_t i = 0;
  for (i = 0; i < sizeof(g_files) / sizeof(g_files[0]); ++i) {
    g_files[i].present = 0;
    g_files[i].text[0] = '\0';
  }
}

static int stub_read(const char *path, char *buf, size_t size, size_t *out) {
  struct fake_file *f = find_file(path);
  size_t len = 0;
  size_t i = 0;
  if (!f || !f->present || !buf || size == 0u) return -1;
  len = strlen(f->text);
  if (len + 1u > size) len = size - 1u;
  for (i = 0; i < len; ++i) buf[i] = f->text[i];
  buf[len] = '\0';
  if (out) *out = len;
  return 0;
}

static int stub_write(const char *path, const char *text) {
  if (!path || !text) return -1;
  set_file_text(path, text);
  return 0;
}

static int stub_remove(const char *path) {
  struct fake_file *f = find_file(path);
  if (!f) return -1;
  f->present = 0;
  f->text[0] = '\0';
  return 0;
}

static int stub_manifest_verify(const char *signed_text, size_t signed_len,
                                const char *signature_hex) {
  return signed_text && signed_len > 0u && signature_hex &&
         strstr(signed_text, "signature_ed25519=") == NULL &&
         strcmp(signature_hex, UPDATE_AGENT_GOOD_SIGNATURE) == 0;
}

static void setup_agent(void) {
  reset_files();
  update_agent_reset();
  update_agent_set_reader(stub_read);
  update_agent_set_writer(stub_write);
  update_agent_set_remover(stub_remove);
  update_agent_set_manifest_verifier(stub_manifest_verify);
  update_agent_init("0.8.0-alpha.0+20260305");
}

int run_audit_events_tests(void) {
  int fails = 0;

  /* Staging refuses an unverifiable payload cache and says so in the audit
   * log; arming without a staged catalog stays a plain refusal. */
  setup_agent();
  set_file_text(UPDATE_AGENT_REPOSITORY_PATH,
                "channel=stable\nbranch=main\nsource=github:test/CapyOS\n");
  set_file_text(UPDATE_AGENT_CACHE_PATH,
                "available_version=0.9.0-alpha.1\nchannel=stable\npublished_at=2026-04-08\n"
                "payload_sha256=" UPDATE_AGENT_GOOD_SHA256 "\n"
                UPDATE_AGENT_PAYLOAD_URL_LINE
                UPDATE_AGENT_SIGNATURE_LINE);
  set_file_text(UPDATE_AGENT_STATE_PATH,
                "pending_activation=0\nstaged_manifest=/system/update/staged.ini\n"
                "payload_cache=/system/update/payload.bin\npayload_cache_sha256="
                UPDATE_AGENT_GOOD_SHA256 "\n");
  reset_capture();
  fails += expect_true(
      update_agent_stage_latest() == -49,
      "stage should refuse an unverifiable payload cache");
  flush_capture();
  fails += expect_true(
      strstr(g_klog_capture,
             "[audit] [update] staging refused: payload cache unverified") !=
          NULL,
      "stage refusal should emit audit event");

  /* Arming requires a staged catalog, and a refused stage never leaves one. */
  reset_capture();
  fails += expect_true(update_agent_set_pending_activation(1) == -10,
                       "arm should refuse without a staged update");
  flush_capture();
  fails += expect_true(
      strstr(g_klog_capture, "[update] Update armed for activation.") == NULL,
      "refused arm must not claim an activation");

  /* With no persistent staged slot, disarm is idempotent and silent. */
  reset_capture();
  fails += expect_true(update_agent_set_pending_activation(0) == 0,
                       "disarm should succeed");
  flush_capture();
  fails += expect_true(
      strstr(g_klog_capture, "[update] Update activation disarmed.") == NULL,
      "disarm should not claim a nonexistent persistent state change");

  /* clear emits [update] Staged update cleared. */
  reset_capture();
  fails += expect_true(update_agent_clear_stage() == 0,
                       "clear should succeed");
  flush_capture();
  fails += expect_true(strstr(g_klog_capture, "[update] Staged update cleared.") != NULL,
                       "clear should emit audit event");

  /* import success emits [update] Manifest imported into local catalog. */
  setup_agent();
  set_file_text(UPDATE_AGENT_REPOSITORY_PATH,
                "channel=stable\nbranch=main\nsource=github:test/CapyOS\n");
  set_file_text(UPDATE_AGENT_IMPORT_PATH,
                "available_version=1.0.0-alpha.1\nchannel=stable\nbranch=main\n"
                "source=github:test/CapyOS\npublished_at=2026-04-09\n"
                "payload_sha256=" UPDATE_AGENT_GOOD_SHA256 "\n"
                UPDATE_AGENT_PAYLOAD_URL_LINE
                UPDATE_AGENT_SIGNATURE_LINE);
  reset_capture();
  fails += expect_true(update_agent_import_manifest_path(UPDATE_AGENT_IMPORT_PATH) == 0,
                       "import should succeed with matching manifest");
  flush_capture();
  fails += expect_true(strstr(g_klog_capture, "[update] Manifest imported into local catalog.") != NULL,
                       "import success should emit audit event");

  /* import mismatch emits [update] Manifest import rejected: repository mismatch. */
  setup_agent();
  set_file_text(UPDATE_AGENT_REPOSITORY_PATH,
                "channel=stable\nbranch=main\nsource=github:test/CapyOS\n");
  set_file_text(UPDATE_AGENT_IMPORT_PATH,
                "available_version=1.0.0-alpha.2\nchannel=develop\nbranch=develop\n"
                "source=github:test/CapyOS\npublished_at=2026-04-09\n");
  reset_capture();
  fails += expect_true(update_agent_import_manifest_path(UPDATE_AGENT_IMPORT_PATH) == -19,
                       "import with channel mismatch should fail");
  flush_capture();
  fails += expect_true(strstr(g_klog_capture, "[update] Manifest import rejected: repository mismatch.") != NULL,
                       "import mismatch should emit audit event");

  update_agent_reset();

  if (fails == 0) {
    printf("[tests] audit_events OK\n");
  }
  return fails;
}
