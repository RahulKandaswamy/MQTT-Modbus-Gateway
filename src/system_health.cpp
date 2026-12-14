#include "system_health.h"

#include <Arduino.h>
#include <esp_attr.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <hal/wdt_hal.h>
#include <nvs.h>
#include <soc/rtc.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "logger.h"

#define MODULE "HEALTH"

/* Target glue for the boot record (ISS-005); decisions are in
 * system_health_record.cpp (host-tested). Rules and thread model:
 * include/system_health.h. */

#define HEALTH_NVS_NAMESPACE "health"
#define HEALTH_NVS_KEY "record"

/* Hardware fallback for system_restart(): if esp_restart() has not reset the
 * chip within this time (a shutdown handler such as esp_wifi_stop blocked by a
 * wedged task, or slowed down by the low-speed MSPI, see
 * restart_mspi_low_speed()), the RTC watchdog resets it. Normal shutdown takes
 * well under a second; esp_restart_noos() reprograms the RTC watchdog itself
 * (1 s). */
#define HEALTH_RESTART_FALLBACK_MS 5000u

static_assert(sizeof(system_health_snapshot_t) < 256, "snapshot size comments say < 256 B");

/* Survive software resets, panics and watchdog resets; garbage after power-on
 * (magic + CRC reject it). */
static RTC_NOINIT_ATTR system_health_note_t sNote;
static RTC_NOINIT_ATTR system_health_blob_t sMirror;

/* Guards gSnap, gRestarting and sNote. Critical sections only copy memory. */
static portMUX_TYPE gMux = portMUX_INITIALIZER_UNLOCKED;
static system_health_snapshot_t gSnap;
/* Set by the first system_restart() call: the tick must not overwrite its
 * note, and later calls only may replace the note (crash over planned) and park. */
static bool gRestarting = false;

/* What NVS holds, for the write policy (system_health_nvs_write_needed).
 * Written by system_health_boot() (setup()), afterwards only by
 * system_health_tick() (monitor task): single writer, no lock. */
static system_health_nvs_read_t gNvsRead = SYSTEM_HEALTH_NVS_READ_ERROR;
static bool gNvsValid = false;
static system_health_record_t gNvsRec;

/* ------------------------------------------------------------ helpers */

static system_reset_reason_t map_reset_reason(esp_reset_reason_t r){
  switch(r){
    case ESP_RST_UNKNOWN:   return SYSTEM_RESET_UNKNOWN;
    case ESP_RST_POWERON:   return SYSTEM_RESET_POWERON;
    case ESP_RST_EXT:       return SYSTEM_RESET_EXT;
    case ESP_RST_SW:        return SYSTEM_RESET_SW;
    case ESP_RST_PANIC:     return SYSTEM_RESET_PANIC;
    case ESP_RST_INT_WDT:   return SYSTEM_RESET_INT_WDT;
    case ESP_RST_TASK_WDT:  return SYSTEM_RESET_TASK_WDT;
    case ESP_RST_WDT:       return SYSTEM_RESET_WDT;
    case ESP_RST_DEEPSLEEP: return SYSTEM_RESET_DEEPSLEEP;
    case ESP_RST_BROWNOUT:  return SYSTEM_RESET_BROWNOUT;
    case ESP_RST_SDIO:      return SYSTEM_RESET_SDIO;
    default:                break; // values added by later IDF versions
  }
  return SYSTEM_RESET_UNKNOWN;
}

static uint32_t ms_to_sec(uint64_t ms){
  uint64_t s = ms / 1000ULL;
  return s > UINT32_MAX ? UINT32_MAX : (uint32_t)s;
}

static uint32_t uptime_sec_now(void){
  int64_t us = esp_timer_get_time();
  return us <= 0 ? 0u : ms_to_sec((uint64_t)us / 1000ULL);
}

/* ESP_OK with *len set, ESP_ERR_NVS_NOT_FOUND if nothing was ever stored,
 * other esp_err_t on failure. */
static esp_err_t nvs_load(system_health_blob_t* blob, size_t* len){
  nvs_handle_t h;
  esp_err_t err = nvs_open(HEALTH_NVS_NAMESPACE, NVS_READONLY, &h);
  if(err != ESP_OK) return err; // NOT_FOUND: namespace never created
  *len = sizeof(*blob);
  err = nvs_get_blob(h, HEALTH_NVS_KEY, blob, len);
  nvs_close(h);
  return err;
}

static esp_err_t nvs_store(const system_health_blob_t* blob){
  nvs_handle_t h;
  esp_err_t err = nvs_open(HEALTH_NVS_NAMESPACE, NVS_READWRITE, &h);
  if(err != ESP_OK) return err;
  err = nvs_set_blob(h, HEALTH_NVS_KEY, blob, sizeof(*blob));
  if(err == ESP_OK) err = nvs_commit(h);
  nvs_close(h);
  return err;
}

typedef enum { STORE_MIRROR_ONLY = 0, STORE_NVS_OK, STORE_NVS_FAILED } store_result_t;

/* Always the RTC mirror; NVS only when the write policy asks for it. Single
 * writer: setup(), later the monitor task. *err gets the NVS error. */
static store_result_t store_record(const system_health_record_t* rec, esp_err_t* err){
  system_health_blob_t blob;
  system_health_blob_encode(rec, &blob);
  memcpy(&sMirror, &blob, sizeof(blob));
  *err = ESP_OK;
  if(!system_health_nvs_write_needed(gNvsRead, gNvsValid ? &gNvsRec : NULL, rec)) return STORE_MIRROR_ONLY;

  *err = nvs_store(&blob);
  if(*err != ESP_OK) return STORE_NVS_FAILED;
  gNvsRec = *rec;
  gNvsValid = true;
  return STORE_NVS_OK;
}

/* ------------------------------------------------------------ boot */

sys_status_t system_health_boot(void){
  // setup() is the only writer at this point: a plain read is fine.
  if(gSnap.initialized) return SYS_OK;

  static system_health_snapshot_t s; // < 256 B, off the loop task stack
  memset(&s, 0, sizeof(s));
  s.storageOk = true;
  s.resetReason = map_reset_reason(esp_reset_reason());

  // Note: read once, then cleared, so it can never be applied twice.
  system_health_note_t note;
  portENTER_CRITICAL(&gMux);
  memcpy(&note, &sNote, sizeof(note));
  memset(&sNote, 0, sizeof(sNote));
  portEXIT_CRITICAL(&gMux);
  system_health_note_read(&note, &s.note);

  // Previous record: NVS, RTC mirror, or fresh.
  system_health_blob_t blob;
  size_t len = 0;
  system_health_record_t rtcRec;
  esp_err_t err = nvs_load(&blob, &len);
  gNvsValid = false;
  if(err == ESP_OK){
    gNvsRead = SYSTEM_HEALTH_NVS_READ_OK;
    gNvsValid = system_health_blob_decode(&blob, len, &gNvsRec);
  } else if(err == ESP_ERR_NVS_NOT_FOUND || err == ESP_ERR_NVS_INVALID_LENGTH){
    // INVALID_LENGTH: a blob of another size (older layout): treated as no record.
    gNvsRead = SYSTEM_HEALTH_NVS_READ_NONE;
  } else {
    // Unknown state (maybe transient): NVS is not written this boot, so a
    // good record in it cannot be replaced by a fresh one.
    gNvsRead = SYSTEM_HEALTH_NVS_READ_ERROR;
    s.storageOk = false;
    s.storageErr = (int32_t)err;
  }
  memcpy(&blob, &sMirror, sizeof(blob));
  bool rtcValid = system_health_blob_decode(&blob, sizeof(blob), &rtcRec);

  system_health_record_t cur;
  s.recordSource = system_health_record_select(gNvsValid ? &gNvsRec : NULL,
                                               rtcValid ? &rtcRec : NULL, &cur);
  s.recordReset = (s.recordSource == SYSTEM_HEALTH_SRC_FRESH);

  system_health_decision_t dec;
  system_health_on_boot(&cur, s.resetReason, &s.note, &cur, &dec);
  s.record = cur;
  s.resetClass = dec.resetClass;
  s.restartRecovered = dec.restartRecovered;
  s.safeMode = dec.safeMode;
  s.configDefaults = dec.configDefaults;
  s.streakLowered = dec.streakLowered;
  memcpy(s.safeModeReason, dec.reason, sizeof(s.safeModeReason));

  if(store_record(&cur, &err) == STORE_NVS_FAILED){
    s.storageOk = false;
    s.storageErr = (int32_t)err;
  }

  s.initialized = true;
  portENTER_CRITICAL(&gMux);
  memcpy(&gSnap, &s, sizeof(gSnap));
  portEXIT_CRITICAL(&gMux);
  // ADR 0022: from here on config init can ask system_health_defaults_boot().
  system_health_mode_publish(s.configDefaults);
  return SYS_OK;
}

void system_health_get(system_health_snapshot_t* out){
  if(out == NULL) return;
  portENTER_CRITICAL(&gMux);
  memcpy(out, &gSnap, sizeof(*out));
  portEXIT_CRITICAL(&gMux);
}

bool system_health_safe_mode(void){
  portENTER_CRITICAL(&gMux);
  bool safe = gSnap.safeMode;
  portEXIT_CRITICAL(&gMux);
  return safe;
}

/* ------------------------------------------------------------ runtime */

void system_health_tick(uint64_t uptimeMs){
  portENTER_CRITICAL(&gMux);
  bool initialized = gSnap.initialized;
  bool safeMode = gSnap.safeMode;
  bool stableReached = gSnap.stableReached;
  system_health_record_t rec = gSnap.record;
  // Breadcrumb only after the boot step has read the previous note (else it
  // would replace a HEALTH_WATCHDOG / BOOT_OOM note and hide a crash), and
  // never over a restart note.
  if(initialized && !gRestarting){
    system_health_note_make(&sNote, SYSTEM_RESTART_NONE, NULL, ms_to_sec(uptimeMs));
  }
  portEXIT_CRITICAL(&gMux);
  if(!initialized) return;

  switch(system_health_tick_action(safeMode, stableReached, uptimeMs)){
    case SYSTEM_HEALTH_TICK_NONE:
      return;

    case SYSTEM_HEALTH_TICK_MARK_STABLE: {
      uint8_t streak = rec.crashStreak;
      esp_err_t err = ESP_OK;
      store_result_t stored = STORE_MIRROR_ONLY;
      bool changed = system_health_mark_stable(&rec);
      if(changed) stored = store_record(&rec, &err);

      portENTER_CRITICAL(&gMux);
      gSnap.stableReached = true;
      gSnap.record.crashStreak = rec.crashStreak;
      if(stored == STORE_NVS_FAILED){
        gSnap.storageOk = false;
        gSnap.storageErr = (int32_t)err;
      }
      portEXIT_CRITICAL(&gMux);

      if(!changed){
        LOG_INFO(MODULE, "Stable after %lu s", (unsigned long)ms_to_sec(uptimeMs));
      } else if(stored == STORE_NVS_OK){
        LOG_INFO(MODULE, "Stable after %lu s, crash streak %u cleared",
                 (unsigned long)ms_to_sec(uptimeMs), (unsigned)streak);
      } else if(stored == STORE_NVS_FAILED){
        LOG_WARN(MODULE, "Stable, crash streak %u cleared in RTC memory only (NVS write failed: %s; "
                 "not retried this boot): lost at power-off", (unsigned)streak, esp_err_to_name(err));
      } else {
        LOG_WARN(MODULE, "Stable, crash streak %u cleared in RTC memory only (NVS unreadable at boot): "
                 "lost at power-off", (unsigned)streak);
      }
      return;
    }

    case SYSTEM_HEALTH_TICK_RETRY:
      LOG_WARN(MODULE, "Safe mode for %lu min: restarting for a normal boot attempt",
               (unsigned long)(uptimeMs / 60000ULL));
      system_restart(SYSTEM_RESTART_SAFE_MODE_RETRY, NULL);
  }
}

/* Arms the RTC watchdog as a fallback in case esp_restart() never resets the
 * chip. Stage 0 action RESET_SYSTEM, not RESET_RTC: it resets both CPUs and
 * all digital peripherals but keeps the RTC domain, so the restart note and
 * the record mirror in RTC_NOINIT memory survive and the next boot can count
 * it (reason ESP_RST_WDT: a crash, correct for a restart that hung).
 * RESET_RTC would also wipe RTC slow memory and lose both. Later stages are
 * off; the bootloader re-arms or the app startup disables the RTC watchdog
 * after any reset (CONFIG_BOOTLOADER_WDT_ENABLE, as with esp_restart_noos()).
 * Uses the HAL like esp_restart_noos(): the rtc_wdt_* API is not built for
 * the ESP32-S3 in this framework. */
static void arm_restart_fallback(void){
  wdt_hal_context_t ctx;
  wdt_hal_init(&ctx, WDT_RWDT, 0, false);
  uint32_t ticks = (uint32_t)((uint64_t)HEALTH_RESTART_FALLBACK_MS * rtc_clk_slow_freq_get_hz() / 1000ULL);
  wdt_hal_write_protect_disable(&ctx);
  wdt_hal_disable(&ctx);
  wdt_hal_config_stage(&ctx, WDT_STAGE0, ticks, WDT_STAGE_ACTION_RESET_SYSTEM);
  wdt_hal_config_stage(&ctx, WDT_STAGE1, 0, WDT_STAGE_ACTION_OFF);
  wdt_hal_config_stage(&ctx, WDT_STAGE2, 0, WDT_STAGE_ACTION_OFF);
  wdt_hal_config_stage(&ctx, WDT_STAGE3, 0, WDT_STAGE_ACTION_OFF);
  wdt_hal_feed(&ctx);
  wdt_hal_enable(&ctx);
  wdt_hal_write_protect_enable(&ctx);
}

/* Puts the MSPI (flash and PSRAM) into low-speed mode before esp_restart()
 * (ISS-047). For the 80 MHz octal DDR PSRAM the startup code tunes the MSPI
 * timing (core clock, RX delays, extra dummy cycles). esp_restart_noos()
 * in this framework (ESP-IDF 4.4.7) switches the CPU to XTAL and does a
 * CPU-only reset (RTC_SW_CPU_RST) without undoing that, so the ROM often reads
 * the bootloader with the tuned delays and fails ("Checksum failure",
 * ets_main.c 329); the flash-boot RTC watchdog then resets the chip and the
 * next boot sees ESP_RST_WDT, a crash. spi_flash_os.h asks for exactly this
 * call before the CPU clock goes from PLL to XTAL: it sets the MSPI to 20 MHz
 * without delays, which the ROM reads correctly. A digital system reset would
 * also reset the MSPI, but it resets the USB-Serial-JTAG too and broke the
 * host's USB console (hardware test); the CPU reset keeps it, which is why
 * IDF uses it.
 * The function freezes both caches while it rewrites the MSPI registers and
 * is in IRAM, as is everything it calls. Its IDF callers (light sleep, DFS,
 * rtc_init) hold interrupts off: an interrupt on this core whose handler
 * misses the frozen cache would stall this core for good. So it runs in a
 * critical section here (a few microseconds; the other core only stalls on a
 * cache miss meanwhile). Afterwards everything keeps working, only cache
 * refills are slower (flash and PSRAM at 20 MHz): esp_restart()'s shutdown
 * handlers (esp_wifi_stop) take longer, still bounded by the RTC watchdog
 * fallback. Flash writes through SPI1 while SPI0 is in low-speed mode are what
 * IDF's own DFS does (it switches the same way), so a late NVS or file write
 * from another task stays safe. Nothing switches the MSPI back up before the
 * reset (no DFS, no light sleep in this firmware). spi_flash_set_rom_required_regs()
 * is not needed: it is for octal flash and compiled empty in this build. */
static portMUX_TYPE gMspiMux = portMUX_INITIALIZER_UNLOCKED;

/* Declared in esp_private/spi_flash_os.h (ESP-IDF 4.4.7, libspi_flash.a,
 * IRAM). That header cannot be included from C++: the HAL LL headers it pulls
 * in (gpspi_flash_ll.h) do not compile as C++. Keep this in step with it when
 * the framework is bumped. */
extern "C" void spi_timing_change_speed_mode_cache_safe(bool switch_down);

static void restart_mspi_low_speed(void){
  portENTER_CRITICAL(&gMspiMux);
  spi_timing_change_speed_mode_cache_safe(true);
  portEXIT_CRITICAL(&gMspiMux);
}

/* Writes one line straight to Serial, formatted on the stack. */
static void restart_line(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
static void restart_line(const char* fmt, ...){
  char line[128];
  va_list args;
  va_start(args, fmt);
  int n = vsnprintf(line, sizeof(line), fmt, args);
  va_end(args);
  if(n <= 0) return;
  size_t len = (size_t)n < sizeof(line) ? (size_t)n : sizeof(line) - 1;
  Serial.write((const uint8_t*)line, len);
}

/* A later caller while a restart is in progress: its note may replace the
 * first one (crash over planned, system_health_restart_note_replace), but it
 * does nothing else. It must not arm the RTC watchdog again (that would push
 * the first caller's deadline out, and two cores would program it at once) nor
 * run esp_restart()'s shutdown handlers a second time. It waits for the first
 * caller's reset; if that hangs, the RTC watchdog the first caller arms resets
 * the chip (if the first caller is stuck before arming it: the hardware TWDT,
 * since the monitor stops feeding it once it parks here, or the monitor's own
 * restart of a watched first caller, which also parks here). */
static void restart_park(void) __attribute__((noreturn));
static void restart_park(void){
  for(;;) vTaskDelay(portMAX_DELAY);
}

void system_restart(system_restart_cause_t cause, const char* detail){
  uint32_t up = uptime_sec_now();
  char shown[SYSTEM_HEALTH_DETAIL_LEN];

  portENTER_CRITICAL(&gMux);
  bool first = !gRestarting;
  bool replace = system_health_restart_note_replace(!first, (system_restart_cause_t)sNote.cause, cause);
  gRestarting = true;
  if(replace) system_health_note_make(&sNote, cause, detail, up);
  memcpy(shown, sNote.detail, sizeof(shown)); // truncated, printable
  uint8_t stored = sNote.cause;
  portEXIT_CRITICAL(&gMux);

  if(!first){
    restart_line("[WARN] [%s] Restart already in progress: %s %s, note %s%s%s%s\n", MODULE,
                 system_restart_cause_name(cause), replace ? "replaces the note" : "ignored",
                 system_restart_cause_name((system_restart_cause_t)stored),
                 shown[0] ? " (" : "", shown, shown[0] ? ")" : "");
    restart_park();
  }

  arm_restart_fallback(); // everything below is bounded by it

  // One line straight to Serial (not the logger: a hung task may hold its
  // mutex). Formatted on the stack: Print::printf would allocate on the heap
  // for a line over 64 bytes.
  bool crash = system_health_cause_is_crash((system_restart_cause_t)stored);
  restart_line("[%s] [%s] Restarting: %s%s%s%s (uptime %lu s)\n",
               crash ? "ERROR" : "WARN", MODULE,
               system_restart_cause_name((system_restart_cause_t)stored),
               shown[0] ? " (" : "", shown, shown[0] ? ")" : "", (unsigned long)up);
  Serial.flush(); // bounded by the USB-CDC TX timeout
  restart_mspi_low_speed(); // so the ROM can read the bootloader after the CPU reset
  esp_restart();
}
