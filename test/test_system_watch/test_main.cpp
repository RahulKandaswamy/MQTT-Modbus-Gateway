// Host-side tests for the software watchdog registry (system_watch, ISS-005).
// Run with:  pio test -e native -f test_system_watch

#include <string.h>
#include <unity.h>

#include "system_watch.h"

static system_watch_table_t t;
static int ownerA, ownerB;  // addresses used as owners

void setUp(void) { system_watch_init(&t); }
void tearDown(void) {}

static system_watch_id_t reg(const char* name, uint32_t budget, uint64_t now, const void* owner = NULL) {
  system_watch_id_t id = 123u;
  TEST_ASSERT_EQUAL(SYS_OK, system_watch_register(&t, name, budget, owner, now, &id));
  TEST_ASSERT_NOT_EQUAL(SYSTEM_WATCH_ID_NONE, id);
  return id;
}

// ------------------------------------------------------------ register

void test_zero_initialised_table_is_empty_and_usable(void) {
  static system_watch_table_t z;  // static: zero-initialised, no init call
  system_watch_id_t id;
  TEST_ASSERT_EQUAL(0, system_watch_count(&z));
  TEST_ASSERT_FALSE(system_watch_check(&z, 1000000u, NULL));
  TEST_ASSERT_EQUAL(SYS_OK, system_watch_register(&z, "a", 10u, NULL, 0u, &id));
  TEST_ASSERT_EQUAL(1, system_watch_count(&z));
}

void test_register_rejects_bad_params(void) {
  system_watch_id_t id = 77u;
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, system_watch_register(NULL, "a", 10u, NULL, 0u, &id));
  TEST_ASSERT_EQUAL(SYSTEM_WATCH_ID_NONE, id);
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, system_watch_register(&t, NULL, 10u, NULL, 0u, &id));
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, system_watch_register(&t, "", 10u, NULL, 0u, &id));
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, system_watch_register(&t, "a", 0u, NULL, 0u, &id));
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM,
                    system_watch_register(&t, "a", SYSTEM_WATCH_MAX_BUDGET_MS + 1u, NULL, 0u, &id));
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, system_watch_register(&t, "a", 10u, NULL, 0u, NULL));
  TEST_ASSERT_EQUAL(0, system_watch_count(&t));
  // Boundaries that are accepted.
  reg("a", 1u, 0u);
  reg("b", SYSTEM_WATCH_MAX_BUDGET_MS, 0u);
}

void test_register_truncates_long_name(void) {
  reg("a_name_that_is_much_longer_than_the_field", 10u, 0u);
  system_watch_report_t r;
  TEST_ASSERT_TRUE(system_watch_check(&t, 11u, &r));
  TEST_ASSERT_EQUAL(SYSTEM_WATCH_NAME_LEN - 1u, strlen(r.name));
  TEST_ASSERT_EQUAL_STRING_LEN("a_name_that_is_much_longer", r.name, SYSTEM_WATCH_NAME_LEN - 1u);
}

void test_full_table_returns_no_memory(void) {
  system_watch_id_t ids[SYSTEM_WATCH_MAX_ENTRIES];
  for (uint32_t i = 0; i < SYSTEM_WATCH_MAX_ENTRIES; i++) ids[i] = reg("x", 10u, 0u);
  system_watch_id_t id = 5u;
  TEST_ASSERT_EQUAL(SYS_ERR_NO_MEMORY, system_watch_register(&t, "y", 10u, NULL, 0u, &id));
  TEST_ASSERT_EQUAL(SYSTEM_WATCH_ID_NONE, id);
  // Freeing one slot makes room again.
  TEST_ASSERT_EQUAL(SYS_OK, system_watch_unregister(&t, ids[3]));
  reg("y", 10u, 0u);
  TEST_ASSERT_EQUAL(SYSTEM_WATCH_MAX_ENTRIES, system_watch_count(&t));
}

// ------------------------------------------------------------ overdue

void test_overdue_only_after_the_exact_budget(void) {
  reg("sup", 1000u, 5000u);
  TEST_ASSERT_FALSE(system_watch_check(&t, 5000u, NULL));
  TEST_ASSERT_FALSE(system_watch_check(&t, 5999u, NULL));
  TEST_ASSERT_FALSE(system_watch_check(&t, 6000u, NULL));  // exactly the budget: in time
  system_watch_report_t r;
  TEST_ASSERT_TRUE(system_watch_check(&t, 6001u, &r));
  TEST_ASSERT_EQUAL_STRING("sup", r.name);
  TEST_ASSERT_EQUAL_UINT32(1000u, r.budgetMs);
  TEST_ASSERT_EQUAL_UINT64(1001u, r.elapsedMs);
  TEST_ASSERT_EQUAL_UINT64(1u, r.lateMs);
}

void test_beat_resets_the_deadline(void) {
  system_watch_id_t id = reg("a", 1000u, 0u);
  TEST_ASSERT_EQUAL(SYS_OK, system_watch_beat(&t, id, 900u));
  TEST_ASSERT_FALSE(system_watch_check(&t, 1900u, NULL));
  TEST_ASSERT_TRUE(system_watch_check(&t, 1901u, NULL));
}

void test_beat_newer_than_now_is_not_overdue(void) {
  system_watch_id_t id = reg("a", 10u, 0u);
  TEST_ASSERT_EQUAL(SYS_OK, system_watch_beat(&t, id, 5000u));
  system_watch_report_t r;
  TEST_ASSERT_FALSE(system_watch_check(&t, 4000u, &r));  // clock read before the beat
  TEST_ASSERT_FALSE(system_watch_take_slow(&t, 4000u, &r));
}

void test_unregister_stops_watching(void) {
  system_watch_id_t id = reg("a", 10u, 0u);
  TEST_ASSERT_EQUAL(SYS_OK, system_watch_unregister(&t, id));
  TEST_ASSERT_FALSE(system_watch_check(&t, 100000u, NULL));
  TEST_ASSERT_EQUAL(0, system_watch_count(&t));
  TEST_ASSERT_EQUAL(SYS_ERR_NOT_FOUND, system_watch_unregister(&t, id));  // twice
}

void test_multiple_overdue_picks_most_late_then_lowest_slot(void) {
  reg("a", 100u, 0u);   // late 900 at 1000
  reg("b", 50u, 0u);    // late 950 at 1000 -> most late
  reg("c", 50u, 0u);    // same lateness as b, higher slot
  system_watch_report_t r;
  TEST_ASSERT_TRUE(system_watch_check(&t, 1000u, &r));
  TEST_ASSERT_EQUAL_STRING("b", r.name);
  TEST_ASSERT_EQUAL_UINT64(950u, r.lateMs);
  // Same answer every time (check does not change the table).
  TEST_ASSERT_TRUE(system_watch_check(&t, 1000u, &r));
  TEST_ASSERT_EQUAL_STRING("b", r.name);
}

void test_check_null_table_and_null_out(void) {
  TEST_ASSERT_FALSE(system_watch_check(NULL, 1u, NULL));
  reg("a", 1u, 0u);
  TEST_ASSERT_TRUE(system_watch_check(&t, 2u, NULL));
}

// ------------------------------------------------------------ stale ids

void test_stale_id_after_reregister_does_not_beat_new_entry(void) {
  system_watch_id_t old = reg("old", 100u, 0u);
  TEST_ASSERT_EQUAL(SYS_OK, system_watch_unregister(&t, old));
  system_watch_id_t neu = reg("new", 100u, 0u);  // same slot, next generation
  TEST_ASSERT_NOT_EQUAL(old, neu);
  TEST_ASSERT_EQUAL(old & 0xFFu, neu & 0xFFu);

  TEST_ASSERT_EQUAL(SYS_ERR_NOT_FOUND, system_watch_beat(&t, old, 90u));
  TEST_ASSERT_EQUAL(SYS_ERR_NOT_FOUND, system_watch_unregister(&t, old));
  system_watch_report_t r;
  TEST_ASSERT_TRUE(system_watch_check(&t, 101u, &r));  // the stale beat changed nothing
  TEST_ASSERT_EQUAL_STRING("new", r.name);
  TEST_ASSERT_EQUAL(1, system_watch_count(&t));
}

void test_unknown_and_malformed_ids_are_not_found(void) {
  reg("a", 100u, 0u);
  TEST_ASSERT_EQUAL(SYS_ERR_NOT_FOUND, system_watch_beat(&t, SYSTEM_WATCH_ID_NONE, 1u));
  TEST_ASSERT_EQUAL(SYS_ERR_NOT_FOUND, system_watch_beat(&t, (1u << 8) | 0u, 1u));  // slot 0 encoded as 0
  TEST_ASSERT_EQUAL(SYS_ERR_NOT_FOUND,
                    system_watch_beat(&t, (1u << 8) | (SYSTEM_WATCH_MAX_ENTRIES + 1u), 1u));
  TEST_ASSERT_EQUAL(SYS_ERR_NOT_FOUND, system_watch_beat(&t, (1u << 8) | 2u, 1u));  // inactive slot
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, system_watch_beat(NULL, 1u, 1u));
  TEST_ASSERT_EQUAL(SYS_ERR_INVALID_PARAM, system_watch_unregister(NULL, 1u));
}

void test_many_register_unregister_cycles_never_reuse_an_id(void) {
  system_watch_id_t keep = reg("keep", 1000u, 0u);  // slot 0 stays busy
  system_watch_id_t prev = SYSTEM_WATCH_ID_NONE;
  for (uint32_t i = 0; i < 5000u; i++) {
    system_watch_id_t id = reg("cyc", 1000u, i);
    TEST_ASSERT_NOT_EQUAL(prev, id);
    TEST_ASSERT_EQUAL(2u, id & 0xFFu);  // always the lowest free slot
    if (prev != SYSTEM_WATCH_ID_NONE) TEST_ASSERT_EQUAL(SYS_ERR_NOT_FOUND, system_watch_beat(&t, prev, i));
    TEST_ASSERT_EQUAL(SYS_OK, system_watch_unregister(&t, id));
    prev = id;
  }
  TEST_ASSERT_EQUAL(1, system_watch_count(&t));
  TEST_ASSERT_EQUAL(SYS_OK, system_watch_beat(&t, keep, 1u));
}

void test_generation_wraps_without_zero(void) {
  t.e[0].gen = SYSTEM_WATCH_GEN_MASK;  // last generation before the wrap
  system_watch_id_t id = reg("a", 10u, 0u);
  TEST_ASSERT_EQUAL_UINT32(1u, id >> 8);
  TEST_ASSERT_EQUAL_UINT32(1u, id & 0xFFu);
  TEST_ASSERT_EQUAL(SYS_OK, system_watch_beat(&t, id, 1u));
}

// ------------------------------------------------------------ owners

void test_beat_owner_beats_only_its_entries(void) {
  reg("a", 100u, 0u, &ownerA);
  reg("b", 100u, 0u, &ownerB);
  reg("anon", 1000u, 0u);
  TEST_ASSERT_EQUAL(1, system_watch_beat_owner(&t, &ownerA, 90u));
  system_watch_report_t r;
  TEST_ASSERT_TRUE(system_watch_check(&t, 150u, &r));
  TEST_ASSERT_EQUAL_STRING("b", r.name);  // a was beaten at 90, b not
  TEST_ASSERT_EQUAL(0, system_watch_beat_owner(&t, NULL, 150u));  // NULL never matches the anonymous entry
  TEST_ASSERT_EQUAL(0, system_watch_beat_owner(NULL, &ownerA, 150u));
}

void test_unregister_owner_removes_only_its_entries(void) {
  reg("a", 100u, 0u, &ownerA);
  reg("a2", 100u, 0u, &ownerA);
  reg("b", 100u, 0u, &ownerB);
  reg("anon", 100u, 0u);
  TEST_ASSERT_EQUAL(2, system_watch_unregister_owner(&t, &ownerA));
  TEST_ASSERT_EQUAL(2, system_watch_count(&t));
  TEST_ASSERT_EQUAL(0, system_watch_unregister_owner(&t, &ownerA));
  TEST_ASSERT_EQUAL(0, system_watch_unregister_owner(&t, NULL));
  TEST_ASSERT_EQUAL(0, system_watch_beat_owner(&t, &ownerA, 1u));
  TEST_ASSERT_EQUAL(2, system_watch_count(&t));
}

void test_owner_entry_id_is_stale_after_unregister_owner(void) {
  system_watch_id_t id = reg("a", 100u, 0u, &ownerA);
  TEST_ASSERT_EQUAL(1, system_watch_unregister_owner(&t, &ownerA));
  TEST_ASSERT_EQUAL(SYS_ERR_NOT_FOUND, system_watch_beat(&t, id, 1u));
}

// ------------------------------------------------------------ half-budget warning

void test_take_slow_once_per_stall_after_half_budget(void) {
  system_watch_id_t id = reg("pub", 1000u, 0u);
  system_watch_report_t r;
  TEST_ASSERT_FALSE(system_watch_take_slow(&t, 500u, &r));  // exactly half: not yet
  TEST_ASSERT_TRUE(system_watch_take_slow(&t, 501u, &r));
  TEST_ASSERT_EQUAL_STRING("pub", r.name);
  TEST_ASSERT_EQUAL_UINT64(501u, r.elapsedMs);
  TEST_ASSERT_EQUAL_UINT64(0u, r.lateMs);
  TEST_ASSERT_FALSE(system_watch_take_slow(&t, 900u, &r));  // same stall: reported once
  // A beat ends the stall; the next one is reported again.
  TEST_ASSERT_EQUAL(SYS_OK, system_watch_beat(&t, id, 1000u));
  TEST_ASSERT_FALSE(system_watch_take_slow(&t, 1400u, &r));
  TEST_ASSERT_TRUE(system_watch_take_slow(&t, 1600u, &r));
}

void test_take_slow_reports_each_slow_entry_once(void) {
  reg("a", 100u, 0u);
  reg("fast", 100000u, 0u);
  reg("b", 100u, 0u, &ownerA);
  system_watch_report_t r;
  TEST_ASSERT_TRUE(system_watch_take_slow(&t, 60u, &r));
  TEST_ASSERT_EQUAL_STRING("a", r.name);
  TEST_ASSERT_TRUE(system_watch_take_slow(&t, 60u, &r));
  TEST_ASSERT_EQUAL_STRING("b", r.name);
  TEST_ASSERT_FALSE(system_watch_take_slow(&t, 60u, &r));
  // Owner beat clears the warning too.
  TEST_ASSERT_EQUAL(1, system_watch_beat_owner(&t, &ownerA, 60u));
  TEST_ASSERT_TRUE(system_watch_take_slow(&t, 200u, &r));
  TEST_ASSERT_EQUAL_STRING("b", r.name);
  TEST_ASSERT_EQUAL_UINT64(40u, r.lateMs);  // already overdue: lateness shown
}

void test_reregister_clears_warning(void) {
  system_watch_id_t id = reg("a", 100u, 0u);
  TEST_ASSERT_TRUE(system_watch_take_slow(&t, 60u, NULL));
  TEST_ASSERT_EQUAL(SYS_OK, system_watch_unregister(&t, id));
  reg("a", 100u, 100u);
  TEST_ASSERT_TRUE(system_watch_take_slow(&t, 160u, NULL));
}

// ------------------------------------------------------------ monitor budget range

void test_budget_ok_range(void) {
  TEST_ASSERT_FALSE(system_watch_budget_ok(0u));
  TEST_ASSERT_FALSE(system_watch_budget_ok(SYSTEM_WATCH_MIN_BUDGET_MS - 1u));
  TEST_ASSERT_TRUE(system_watch_budget_ok(SYSTEM_WATCH_MIN_BUDGET_MS));
  TEST_ASSERT_TRUE(system_watch_budget_ok(SYSTEM_WATCH_MAX_BUDGET_MS));
  TEST_ASSERT_FALSE(system_watch_budget_ok(SYSTEM_WATCH_MAX_BUDGET_MS + 1u));
  TEST_ASSERT_EQUAL_UINT32(3000u, SYSTEM_WATCH_MIN_BUDGET_MS);
}

// ------------------------------------------------------------ diagnostics lookups

void test_find_owner_returns_first_entry_of_owner(void) {
  reg("anon", 5000u, 0u);
  reg("a", 10000u, 100u, &ownerA);
  reg("a2", 20000u, 0u, &ownerA);
  system_watch_report_t r;
  TEST_ASSERT_TRUE(system_watch_find_owner(&t, &ownerA, 400u, &r));
  TEST_ASSERT_EQUAL_STRING("a", r.name);
  TEST_ASSERT_EQUAL_UINT32(10000u, r.budgetMs);
  TEST_ASSERT_EQUAL_UINT64(300u, r.elapsedMs);
  TEST_ASSERT_EQUAL_UINT64(0u, r.lateMs);
  TEST_ASSERT_TRUE(system_watch_find_owner(&t, &ownerA, 400u, NULL));
}

void test_find_owner_misses_unknown_null_and_removed(void) {
  reg("anon", 5000u, 0u);
  system_watch_report_t r;
  TEST_ASSERT_FALSE(system_watch_find_owner(&t, NULL, 0u, &r));     // anonymous entries are not owned by NULL
  TEST_ASSERT_FALSE(system_watch_find_owner(&t, &ownerB, 0u, &r));
  reg("a", 100u, 0u, &ownerA);
  TEST_ASSERT_EQUAL(1, system_watch_unregister_owner(&t, &ownerA));
  TEST_ASSERT_FALSE(system_watch_find_owner(&t, &ownerA, 0u, &r));
  TEST_ASSERT_FALSE(system_watch_find_owner(NULL, &ownerA, 0u, &r));
}

void test_entry_at_reports_active_slots_only(void) {
  system_watch_id_t a = reg("a", 100u, 0u);
  reg("b", 200u, 50u, &ownerB);
  TEST_ASSERT_EQUAL(SYS_OK, system_watch_unregister(&t, a));
  system_watch_report_t r;
  TEST_ASSERT_FALSE(system_watch_entry_at(&t, 0u, 300u, &r));  // removed
  TEST_ASSERT_TRUE(system_watch_entry_at(&t, 1u, 300u, &r));
  TEST_ASSERT_EQUAL_STRING("b", r.name);
  TEST_ASSERT_EQUAL_UINT64(250u, r.elapsedMs);
  TEST_ASSERT_EQUAL_UINT64(50u, r.lateMs);
  TEST_ASSERT_FALSE(system_watch_entry_at(&t, 2u, 300u, &r));  // never used
  TEST_ASSERT_FALSE(system_watch_entry_at(&t, (uint8_t)SYSTEM_WATCH_MAX_ENTRIES, 300u, &r));
  TEST_ASSERT_FALSE(system_watch_entry_at(&t, 255u, 300u, &r));
  TEST_ASSERT_FALSE(system_watch_entry_at(NULL, 1u, 300u, &r));
  TEST_ASSERT_TRUE(system_watch_entry_at(&t, 1u, 300u, NULL));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_find_owner_returns_first_entry_of_owner);
  RUN_TEST(test_find_owner_misses_unknown_null_and_removed);
  RUN_TEST(test_entry_at_reports_active_slots_only);
  RUN_TEST(test_budget_ok_range);
  RUN_TEST(test_zero_initialised_table_is_empty_and_usable);
  RUN_TEST(test_register_rejects_bad_params);
  RUN_TEST(test_register_truncates_long_name);
  RUN_TEST(test_full_table_returns_no_memory);
  RUN_TEST(test_overdue_only_after_the_exact_budget);
  RUN_TEST(test_beat_resets_the_deadline);
  RUN_TEST(test_beat_newer_than_now_is_not_overdue);
  RUN_TEST(test_unregister_stops_watching);
  RUN_TEST(test_multiple_overdue_picks_most_late_then_lowest_slot);
  RUN_TEST(test_check_null_table_and_null_out);
  RUN_TEST(test_stale_id_after_reregister_does_not_beat_new_entry);
  RUN_TEST(test_unknown_and_malformed_ids_are_not_found);
  RUN_TEST(test_many_register_unregister_cycles_never_reuse_an_id);
  RUN_TEST(test_generation_wraps_without_zero);
  RUN_TEST(test_beat_owner_beats_only_its_entries);
  RUN_TEST(test_unregister_owner_removes_only_its_entries);
  RUN_TEST(test_owner_entry_id_is_stale_after_unregister_owner);
  RUN_TEST(test_take_slow_once_per_stall_after_half_budget);
  RUN_TEST(test_take_slow_reports_each_slow_entry_once);
  RUN_TEST(test_reregister_clears_warning);
  return UNITY_END();
}
