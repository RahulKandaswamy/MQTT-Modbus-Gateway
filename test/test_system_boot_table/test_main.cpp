// Host-side tests for the gateway's real boot table (system_boot_table) and
// how the runner treats it.
// Run with:  pio test -e native -f test_system_boot_table

#include <string.h>
#include <unity.h>

#include "system_boot.h"
#include "system_boot_table.h"

static const boot_step_desc_t* gTable = NULL;
static size_t gCount = 0;

// Every module started by the old app_init()/app_start(), as step names.
static const char* const kExpectedSteps[] = {
    "logger init",      "health record",   "monitor start",
    "config init",      "event init",       "event handler register",
    "wifi init",        "web server init", "web server start", "wifi start",
    "tag runtime init", "modbus init",     "dispatcher init",  "acquisition init",
    "publisher init",   "subscriber init", "mqtt init",        "dispatcher start",
    "acquisition start", "supervisor start",
};
static const size_t kExpectedCount = sizeof(kExpectedSteps) / sizeof(kExpectedSteps[0]);

static const char* const kFieldInits[] = {
    "tag runtime init", "modbus init",     "dispatcher init", "acquisition init",
    "publisher init",   "subscriber init", "mqtt init",
};

static int index_of(const char* name) {
  for (size_t i = 0; i < gCount; i++) {
    if (gTable[i].name != NULL && strcmp(gTable[i].name, name) == 0) return (int)i;
  }
  return -1;
}

static int occurrences(const char* name) {
  int n = 0;
  for (size_t i = 0; i < gCount; i++) {
    if (gTable[i].name != NULL && strcmp(gTable[i].name, name) == 0) n++;
  }
  return n;
}

static bool depends_on(const char* step, const char* dep) {
  int i = index_of(step);
  if (i < 0) return false;
  for (size_t d = 0; d < BOOT_MAX_DEPS; d++) {
    if (gTable[i].dependsOn[d] != NULL && strcmp(gTable[i].dependsOn[d], dep) == 0) return true;
  }
  return false;
}

// True if step i, directly or through its dependencies, depends on a FIELD step.
static bool reaches_field(int i, int depth) {
  if (i < 0 || depth > (int)BOOT_STEP_COUNT) return false;
  for (size_t d = 0; d < BOOT_MAX_DEPS; d++) {
    const char* dep = gTable[i].dependsOn[d];
    if (dep == NULL) continue;
    int j = index_of(dep);
    if (j < 0) continue;  // unresolved: caught by test_every_dependency_is_an_earlier_step
    if (gTable[j].group == BOOT_GROUP_FIELD) return true;
    if (reaches_field(j, depth + 1)) return true;
  }
  return false;
}

#define ASSERT_BEFORE(a, b)                                          \
  do {                                                               \
    int ia_ = index_of(a), ib_ = index_of(b);                        \
    TEST_ASSERT_TRUE_MESSAGE(ia_ >= 0, a " missing");                \
    TEST_ASSERT_TRUE_MESSAGE(ib_ >= 0, b " missing");                \
    TEST_ASSERT_TRUE_MESSAGE(ia_ < ib_, a " must come before " b);   \
  } while (0)

void setUp(void) {
  gTable = system_boot_table(&gCount);
  system_boot_reset();
}
void tearDown(void) {}

// ------------------------------------------------------------ shape

void test_table_has_one_entry_per_id_in_id_order(void) {
  TEST_ASSERT_NOT_NULL(gTable);
  TEST_ASSERT_EQUAL(BOOT_STEP_COUNT, gCount);
  TEST_ASSERT_NOT_NULL(system_boot_table(NULL));
  for (size_t i = 0; i < gCount; i++) TEST_ASSERT_EQUAL((int)i, (int)gTable[i].id);
}

void test_every_old_module_step_present_exactly_once(void) {
  TEST_ASSERT_EQUAL(kExpectedCount, gCount);  // nothing extra
  for (size_t i = 0; i < kExpectedCount; i++) {
    TEST_ASSERT_EQUAL_MESSAGE(1, occurrences(kExpectedSteps[i]), kExpectedSteps[i]);
  }
}

void test_names_fit_the_fault_field(void) {
  for (size_t i = 0; i < gCount; i++) {
    TEST_ASSERT_NOT_NULL(gTable[i].name);
    TEST_ASSERT_TRUE_MESSAGE(strlen(gTable[i].name) > 0, "empty name");
    TEST_ASSERT_TRUE_MESSAGE(strlen(gTable[i].name) < SYSTEM_BOOT_STEP_NAME_LEN, gTable[i].name);
  }
}

void test_table_fits_dependency_resolution_limit(void) {
  TEST_ASSERT_TRUE(gCount <= BOOT_MAX_STEPS);
}

void test_every_dependency_is_an_earlier_step(void) {
  for (size_t i = 0; i < gCount; i++) {
    for (size_t d = 0; d < BOOT_MAX_DEPS; d++) {
      const char* dep = gTable[i].dependsOn[d];
      if (dep == NULL) continue;
      int j = index_of(dep);
      TEST_ASSERT_TRUE_MESSAGE(j >= 0, dep);
      TEST_ASSERT_TRUE_MESSAGE(j < (int)i, gTable[i].name);
    }
  }
}

// ------------------------------------------------------------ order

void test_logger_init_is_first(void) {
  TEST_ASSERT_EQUAL(0, index_of("logger init"));
}

void test_config_before_event_loop(void) {
  ASSERT_BEFORE("config init", "event init");
}

void test_event_loop_and_handler_before_wifi_init(void) {
  ASSERT_BEFORE("event init", "event handler register");
  ASSERT_BEFORE("event init", "wifi init");
  ASSERT_BEFORE("event handler register", "wifi init");
}

void test_wifi_init_before_web_server_start(void) {
  ASSERT_BEFORE("wifi init", "web server start");
  ASSERT_BEFORE("web server init", "web server start");
}

void test_every_field_init_before_wifi_start(void) {
  for (size_t i = 0; i < sizeof(kFieldInits) / sizeof(kFieldInits[0]); i++) {
    int f = index_of(kFieldInits[i]);
    TEST_ASSERT_TRUE_MESSAGE(f >= 0, kFieldInits[i]);
    TEST_ASSERT_TRUE_MESSAGE(f < index_of("wifi start"), kFieldInits[i]);
  }
  ASSERT_BEFORE("mqtt init", "wifi start");
}

void test_groups(void) {
  const char* recovery[] = {"logger init", "health record", "monitor start", "config init", "event init", "event handler register",
                            "wifi init", "web server init", "web server start", "wifi start"};
  for (size_t i = 0; i < sizeof(recovery) / sizeof(recovery[0]); i++) {
    TEST_ASSERT_EQUAL_MESSAGE(BOOT_GROUP_RECOVERY, gTable[index_of(recovery[i])].group, recovery[i]);
  }
  for (size_t i = 0; i < sizeof(kFieldInits) / sizeof(kFieldInits[0]); i++) {
    TEST_ASSERT_EQUAL_MESSAGE(BOOT_GROUP_FIELD, gTable[index_of(kFieldInits[i])].group, kFieldInits[i]);
  }
  TEST_ASSERT_EQUAL(BOOT_GROUP_FIELD, gTable[index_of("dispatcher start")].group);
  TEST_ASSERT_EQUAL(BOOT_GROUP_FIELD, gTable[index_of("acquisition start")].group);
  TEST_ASSERT_EQUAL(BOOT_GROUP_FIELD, gTable[index_of("supervisor start")].group);
}

// ------------------------------------------------------------ supervisor (ISS-006)

void test_supervisor_after_supervised_inits_and_before_wifi_start(void) {
  ASSERT_BEFORE("publisher init", "supervisor start");
  ASSERT_BEFORE("subscriber init", "supervisor start");
  ASSERT_BEFORE("mqtt init", "supervisor start");
  ASSERT_BEFORE("event handler register", "supervisor start");
  ASSERT_BEFORE("supervisor start", "wifi start");
}

void test_supervisor_depends_only_on_the_event_handler(void) {
  TEST_ASSERT_TRUE(depends_on("supervisor start", "event handler register"));
  int i = index_of("supervisor start");
  TEST_ASSERT_TRUE(i >= 0);
  TEST_ASSERT_FALSE(reaches_field(i, 0));  // no FIELD init can skip it
  // Nothing may depend on the supervisor: its failure must not skip other steps.
  for (size_t s = 0; s < gCount; s++) TEST_ASSERT_FALSE_MESSAGE(depends_on(gTable[s].name, "supervisor start"), gTable[s].name);
}

// ------------------------------------------------------------ dependencies

void test_start_steps_depend_on_their_inits(void) {
  TEST_ASSERT_TRUE(depends_on("dispatcher start", "dispatcher init"));
  TEST_ASSERT_TRUE(depends_on("acquisition start", "acquisition init"));
  TEST_ASSERT_TRUE(depends_on("acquisition start", "dispatcher start"));
  TEST_ASSERT_TRUE(depends_on("wifi start", "wifi init"));
  TEST_ASSERT_TRUE(depends_on("web server start", "web server init"));
  TEST_ASSERT_TRUE(depends_on("event handler register", "event init"));
}

void test_no_recovery_step_depends_on_a_field_step(void) {
  for (size_t i = 0; i < gCount; i++) {
    if (gTable[i].group != BOOT_GROUP_RECOVERY) continue;
    TEST_ASSERT_FALSE_MESSAGE(reaches_field((int)i, 0), gTable[i].name);
  }
  // The ones the portal and hotspot need, named explicitly.
  TEST_ASSERT_FALSE(reaches_field(index_of("wifi start"), 0));
  TEST_ASSERT_FALSE(reaches_field(index_of("web server init"), 0));
  TEST_ASSERT_FALSE(reaches_field(index_of("web server start"), 0));
}

// ------------------------------------------------------------ run the real table

static int gHookCount = 0;
static const char* gHookName[BOOT_STEP_COUNT];
static sys_status_t gHookStatus[BOOT_STEP_COUNT];
static bool gHookSkipped[BOOT_STEP_COUNT];

static void hook(const boot_step_t* step, sys_status_t status, bool skipped) {
  if (gHookCount < (int)BOOT_STEP_COUNT) {
    gHookName[gHookCount] = step->name;
    gHookStatus[gHookCount] = status;
    gHookSkipped[gHookCount] = skipped;
  }
  gHookCount++;
}

static sys_status_t fake_ok(void) { return SYS_OK; }
static sys_status_t fake_fail(void) { return SYS_ERR_FAIL; }

static void bind(boot_step_t* steps, boot_step_fn_t recoveryFn, boot_step_fn_t fieldFn) {
  for (size_t i = 0; i < gCount; i++) {
    steps[i].name = gTable[i].name;
    steps[i].group = gTable[i].group;
    steps[i].fn = (gTable[i].group == BOOT_GROUP_RECOVERY) ? recoveryFn : fieldFn;
    for (size_t d = 0; d < BOOT_MAX_DEPS; d++) steps[i].dependsOn[d] = gTable[i].dependsOn[d];
  }
}

void test_real_table_all_ok_runs_every_step_in_order(void) {
  boot_step_t steps[BOOT_STEP_COUNT];
  bind(steps, fake_ok, fake_ok);
  gHookCount = 0;
  TEST_ASSERT_FALSE(system_boot_run(steps, gCount, hook));
  TEST_ASSERT_FALSE(system_get_boot_status()->degraded);
  TEST_ASSERT_EQUAL((int)gCount, gHookCount);
  for (size_t i = 0; i < gCount; i++) TEST_ASSERT_EQUAL_STRING(gTable[i].name, gHookName[i]);
}

void test_real_table_every_field_step_failing_still_brings_up_recovery(void) {
  boot_step_t steps[BOOT_STEP_COUNT];
  bind(steps, fake_ok, fake_fail);
  gHookCount = 0;
  bool recoveryFailed = system_boot_run(steps, gCount, hook);

  TEST_ASSERT_FALSE(recoveryFailed);
  const system_boot_status_t* s = system_get_boot_status();
  TEST_ASSERT_TRUE(s->degraded);
  TEST_ASSERT_FALSE(s->recoveryFailed);
  TEST_ASSERT_EQUAL((int)gCount, gHookCount);
  for (size_t i = 0; i < gCount; i++) {
    if (gTable[i].group != BOOT_GROUP_RECOVERY) continue;
    TEST_ASSERT_FALSE_MESSAGE(gHookSkipped[i], gTable[i].name);
    TEST_ASSERT_EQUAL_MESSAGE(SYS_OK, gHookStatus[i], gTable[i].name);
  }
  // Start steps whose init failed are skipped, not called.
  TEST_ASSERT_TRUE(gHookSkipped[index_of("dispatcher start")]);
  TEST_ASSERT_TRUE(gHookSkipped[index_of("acquisition start")]);
  // The supervisor depends on no FIELD step: it is run (and fails here), not skipped.
  TEST_ASSERT_FALSE(gHookSkipped[index_of("supervisor start")]);
}

void test_real_table_supervisor_failing_skips_nothing(void) {
  boot_step_t steps[BOOT_STEP_COUNT];
  bind(steps, fake_ok, fake_ok);
  int sup = index_of("supervisor start");
  TEST_ASSERT_TRUE(sup >= 0);
  steps[sup].fn = fake_fail;

  TEST_ASSERT_FALSE(system_boot_run(steps, gCount, NULL));
  const system_boot_status_t* s = system_get_boot_status();
  TEST_ASSERT_TRUE(s->degraded);
  TEST_ASSERT_FALSE(s->recoveryFailed);
  TEST_ASSERT_EQUAL(1, s->faultTotal);  // only the supervisor itself, nothing skipped
  TEST_ASSERT_EQUAL_STRING("supervisor start", s->faults[0].step);
  TEST_ASSERT_FALSE(s->faults[0].skipped);
}

// ------------------------------------------------------------ health record / safe mode (ISS-005)

void test_health_record_right_after_logger(void) {
  TEST_ASSERT_EQUAL(1, index_of("health record"));
  TEST_ASSERT_EQUAL(BOOT_STEP_HEALTH_RECORD, gTable[index_of("health record")].id);
  TEST_ASSERT_EQUAL(BOOT_GROUP_RECOVERY, gTable[index_of("health record")].group);
}

void test_health_record_before_every_field_step(void) {
  int h = index_of("health record");
  for (size_t i = 0; i < gCount; i++) {
    if (gTable[i].group != BOOT_GROUP_FIELD) continue;
    TEST_ASSERT_TRUE_MESSAGE(h < (int)i, gTable[i].name);
  }
}

// ADR 0022: config init reads system_health_defaults_boot(), published by
// the health record step.
void test_health_record_before_config_init(void) {
  ASSERT_BEFORE("health record", "config init");
  TEST_ASSERT_EQUAL(BOOT_STEP_CONFIG_INIT, gTable[index_of("config init")].id);
}

void test_health_record_depends_on_nothing_and_nothing_on_it(void) {
  int h = index_of("health record");
  for (size_t d = 0; d < BOOT_MAX_DEPS; d++) TEST_ASSERT_NULL(gTable[h].dependsOn[d]);
  for (size_t s = 0; s < gCount; s++) {
    TEST_ASSERT_FALSE_MESSAGE(depends_on(gTable[s].name, "health record"), gTable[s].name);
  }
}

// ------------------------------------------------------------ health monitor (ISS-005 step 2)

void test_monitor_start_right_after_health_record(void) {
  TEST_ASSERT_EQUAL(index_of("health record") + 1, index_of("monitor start"));
  TEST_ASSERT_EQUAL(BOOT_STEP_MONITOR_START, gTable[index_of("monitor start")].id);
  TEST_ASSERT_EQUAL(BOOT_GROUP_RECOVERY, gTable[index_of("monitor start")].group);
}

void test_monitor_start_before_config_and_every_field_step(void) {
  ASSERT_BEFORE("monitor start", "config init");  // boot watchdog covers config load / format
  int m = index_of("monitor start");
  for (size_t i = 0; i < gCount; i++) {
    if (gTable[i].group != BOOT_GROUP_FIELD) continue;
    TEST_ASSERT_TRUE_MESSAGE(m < (int)i, gTable[i].name);
  }
}

void test_monitor_start_depends_on_nothing_and_nothing_on_it(void) {
  int m = index_of("monitor start");
  for (size_t d = 0; d < BOOT_MAX_DEPS; d++) TEST_ASSERT_NULL(gTable[m].dependsOn[d]);
  TEST_ASSERT_FALSE(reaches_field(m, 0));
  for (size_t s = 0; s < gCount; s++) {
    TEST_ASSERT_FALSE_MESSAGE(depends_on(gTable[s].name, "monitor start"), gTable[s].name);
  }
}

void test_real_table_monitor_failing_skips_nothing(void) {
  boot_step_t steps[BOOT_STEP_COUNT];
  bind(steps, fake_ok, fake_ok);
  steps[index_of("monitor start")].fn = fake_fail;
  gHookCount = 0;

  TEST_ASSERT_TRUE(system_boot_run(steps, gCount, hook));  // recorded as a recovery failure
  const system_boot_status_t* s = system_get_boot_status();
  TEST_ASSERT_TRUE(s->recoveryFailed);
  TEST_ASSERT_EQUAL(1, s->faultTotal);  // only the monitor itself, nothing skipped
  TEST_ASSERT_EQUAL_STRING("monitor start", s->faults[0].step);
  TEST_ASSERT_FALSE(s->faults[0].skipped);
  TEST_ASSERT_EQUAL((int)gCount, gHookCount);  // every step still ran, hook called for each
}

static bool gate_closed(void) { return false; }

void test_real_table_safe_mode_runs_monitor_start(void) {
  boot_step_t steps[BOOT_STEP_COUNT];
  bind(steps, fake_ok, fake_fail);
  gHookCount = 0;
  system_boot_run_gated(steps, gCount, hook, gate_closed);
  bool sawMonitor = false;
  for (int i = 0; i < gHookCount && i < (int)BOOT_STEP_COUNT; i++) {
    if (strcmp(gHookName[i], "monitor start") == 0) {
      sawMonitor = true;
      TEST_ASSERT_EQUAL(SYS_OK, gHookStatus[i]);
      TEST_ASSERT_FALSE(gHookSkipped[i]);
    }
  }
  TEST_ASSERT_TRUE(sawMonitor);
}

void test_real_table_safe_mode_runs_every_recovery_step_and_no_field_step(void) {
  boot_step_t steps[BOOT_STEP_COUNT];
  bind(steps, fake_ok, fake_fail);  // a FIELD step that ran would show up as a fault
  gHookCount = 0;
  TEST_ASSERT_FALSE(system_boot_run_gated(steps, gCount, hook, gate_closed));

  const system_boot_status_t* s = system_get_boot_status();
  TEST_ASSERT_TRUE(s->safeMode);
  TEST_ASSERT_FALSE(s->degraded);
  TEST_ASSERT_FALSE(s->recoveryFailed);
  TEST_ASSERT_EQUAL(0, s->faultTotal);

  int recovery = 0;
  for (size_t i = 0; i < gCount; i++) {
    if (gTable[i].group == BOOT_GROUP_RECOVERY) recovery++;
  }
  TEST_ASSERT_EQUAL(recovery, gHookCount);  // only RECOVERY steps ran
  TEST_ASSERT_EQUAL((int)gCount - recovery, s->notRunTotal);
  for (int i = 0; i < gHookCount && i < (int)BOOT_STEP_COUNT; i++) {
    TEST_ASSERT_EQUAL(BOOT_GROUP_RECOVERY, gTable[index_of(gHookName[i])].group);
    TEST_ASSERT_EQUAL(SYS_OK, gHookStatus[i]);
  }
  // The portal and the STA are among them.
  bool sawWeb = false, sawSta = false;
  for (int i = 0; i < gHookCount; i++) {
    if (strcmp(gHookName[i], "web server start") == 0) sawWeb = true;
    if (strcmp(gHookName[i], "wifi start") == 0) sawSta = true;
  }
  TEST_ASSERT_TRUE(sawWeb);
  TEST_ASSERT_TRUE(sawSta);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_health_record_right_after_logger);
  RUN_TEST(test_health_record_before_every_field_step);
  RUN_TEST(test_health_record_before_config_init);
  RUN_TEST(test_health_record_depends_on_nothing_and_nothing_on_it);
  RUN_TEST(test_real_table_safe_mode_runs_every_recovery_step_and_no_field_step);
  RUN_TEST(test_monitor_start_right_after_health_record);
  RUN_TEST(test_monitor_start_before_config_and_every_field_step);
  RUN_TEST(test_monitor_start_depends_on_nothing_and_nothing_on_it);
  RUN_TEST(test_real_table_monitor_failing_skips_nothing);
  RUN_TEST(test_real_table_safe_mode_runs_monitor_start);
  RUN_TEST(test_table_has_one_entry_per_id_in_id_order);
  RUN_TEST(test_every_old_module_step_present_exactly_once);
  RUN_TEST(test_names_fit_the_fault_field);
  RUN_TEST(test_table_fits_dependency_resolution_limit);
  RUN_TEST(test_every_dependency_is_an_earlier_step);
  RUN_TEST(test_logger_init_is_first);
  RUN_TEST(test_config_before_event_loop);
  RUN_TEST(test_event_loop_and_handler_before_wifi_init);
  RUN_TEST(test_wifi_init_before_web_server_start);
  RUN_TEST(test_every_field_init_before_wifi_start);
  RUN_TEST(test_groups);
  RUN_TEST(test_supervisor_after_supervised_inits_and_before_wifi_start);
  RUN_TEST(test_supervisor_depends_only_on_the_event_handler);
  RUN_TEST(test_start_steps_depend_on_their_inits);
  RUN_TEST(test_no_recovery_step_depends_on_a_field_step);
  RUN_TEST(test_real_table_all_ok_runs_every_step_in_order);
  RUN_TEST(test_real_table_every_field_step_failing_still_brings_up_recovery);
  RUN_TEST(test_real_table_supervisor_failing_skips_nothing);
  return UNITY_END();
}
