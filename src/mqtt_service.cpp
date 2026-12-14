#include <PsychicMqttClient.h>
#include "mqtt_service.h"
#include "mqtt_link.h"
#include "mqtt_rx.h"
#include "subscriber.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "logger.h"
#include "system_events.h"
#include "event_service.h"
#include "system_task.h"
#include "system_watch.h"
#include "lwip/dns.h"  // DNS_MAX_SERVERS / retry timing for the watchdog budget

#define MODULE "MQTT-CLIENT"
#define MAX_URI_LENGTH 64

/* TX queue receive timeout of the task loop: how long a stop request can go
 * unnoticed while the queue is empty (stop() cannot wake a queue receive). */
#define MQTT_TX_RECEIVE_TIMEOUT_MS 1000u

/* esp-mqtt task read poll while CONNECTED (MQTT_POLL_READ_TIMEOUT_MS in the
 * esp-mqtt of IDF 4.4): after esp_mqtt_client_stop() it notices the stop
 * within this. */
#define MQTT_ESP_READ_POLL_MS 1000u

/* Pause before the second forceStop() in the task cleanup (see stop_client()):
 * longer than the esp-mqtt read poll so its task has seen the broken
 * connection and left the CONNECTED state. */
#define MQTT_FORCE_STOP_RETRY_DELAY_MS 1100u

static_assert(MQTT_FORCE_STOP_RETRY_DELAY_MS > MQTT_ESP_READ_POLL_MS,
              "the forceStop() retry must wait out one esp-mqtt read poll");

/* DNS lookup inside an esp-mqtt connect is not bounded by the network timeout.
 * Allowance for the stop timeout: a slow server that answers. Not measured;
 * the worst case is MQTT_DNS_WORST_MS. */
#define MQTT_DNS_ALLOWANCE_MS 5000u

/* Worst DNS lookup that still returns an address (used by the watchdog, which
 * must not trip on it). lwIP asks the configured servers in turn, each
 * DNS_MAX_RETRIES (4) times on its 1 s timer (DNS_TMR_INTERVAL): after 1, 1,
 * 2 and 3 s, so 7 s per server that does not answer; the last one may answer
 * just before its 7 s run out. Up to DNS_MAX_SERVERS servers (3 in this
 * sdkconfig; DHCP may hand out that many): 21 s. */
#define MQTT_DNS_PER_SERVER_MS 7000u
#define MQTT_DNS_WORST_MS ((uint32_t)DNS_MAX_SERVERS * MQTT_DNS_PER_SERVER_MS)

static_assert(DNS_MAX_RETRIES == 4 && DNS_TMR_INTERVAL == 1000,
              "lwIP DNS retry timing changed: recompute MQTT_DNS_PER_SERVER_MS");
static_assert(MQTT_DNS_WORST_MS >= MQTT_DNS_ALLOWANCE_MS,
              "the worst DNS lookup cannot be shorter than the stop allowance");

/* One log line on mqtt_task (logger_log: mutex wait + one blocked HWCDC write,
 * whose default tx timeout equals LOGGER_LOCK_TIMEOUT_MS). */
#define MQTT_LOG_LINE_MS (2u * LOGGER_LOCK_TIMEOUT_MS)

#define MQTT_STOP_MARGIN_MS 2000u

/* Bound for mqtt_stop(). The task notices the stop within one loop iteration
 * (<= MQTT_TX_RECEIVE_TIMEOUT_MS, plus one async publish, which only takes the
 * esp-mqtt lock) and then runs stop_client(). gClient.forceStop() =
 * esp_mqtt_client_stop(): it takes the esp-mqtt API lock, which the esp-mqtt task
 * holds during a connect attempt (DNS + network timeout), sends DISCONNECT if
 * connected, then waits until the esp-mqtt task has exited: <= 1 s read poll when
 * connected, <= MQTT_RECONNECT_TIMEOUT_MS / 2 in the reconnect wait.
 *   A, stop during a connect:  1 s + 5 s DNS + 10 s connect + 5 s reconnect wait = 21 s
 *   B, DISCONNECT write fails: 1 s + 10 s write + 1.1 s retry delay + 5 s         = 17.1 s
 * Bound = A + 2 s margin = 23 s (esp-mqtt code of IDF 4.4, not measured;
 * mqtt_stop() logs the real duration). Normal stops take ~1-3 s. Not covered: a
 * TLS connect where handshake and CONNACK each use most of the network timeout,
 * a DNS lookup longer than MQTT_DNS_ALLOWANCE_MS, or a connect that succeeds
 * during the stop and is followed by a slow DISCONNECT write (see
 * MQTT_LONGEST_CALL_MS); stop() then returns SYS_ERR_TIMEOUT and can be called
 * again. */
#define MQTT_STOP_TIMEOUT_MS (MQTT_TX_RECEIVE_TIMEOUT_MS + MQTT_DNS_ALLOWANCE_MS + \
                              MQTT_NETWORK_TIMEOUT_MS + MQTT_RECONNECT_TIMEOUT_MS / 2u + \
                              MQTT_STOP_MARGIN_MS)

static_assert(MQTT_STOP_TIMEOUT_MS > MQTT_TX_RECEIVE_TIMEOUT_MS + MQTT_NETWORK_TIMEOUT_MS +
                                     MQTT_FORCE_STOP_RETRY_DELAY_MS + MQTT_RECONNECT_TIMEOUT_MS / 2u,
              "mqtt stop timeout must cover the failed-DISCONNECT path (B)");
static_assert(MQTT_STOP_TIMEOUT_MS <= SYSTEM_TASK_MAX_STOP_TIMEOUT_MS,
              "system_task_stop clamps longer timeouts");

#define MQTT_MAX_MS(a, b) ((a) > (b) ? (a) : (b))

/* After a connect attempt, a forceStop() waiting for the esp-mqtt lock finds:
 *  - the connect failed: the esp-mqtt task exits from its reconnect wait,
 *    <= MQTT_RECONNECT_TIMEOUT_MS / 2 (5 s);
 *  - the connect succeeded: forceStop() writes DISCONNECT (<= network timeout)
 *    and the esp-mqtt task exits after its read poll: 10 + 1 = 11 s.
 * (A publish that waited for the lock instead writes once, <= network timeout.) */
#define MQTT_AFTER_CONNECT_MS MQTT_MAX_MS(MQTT_NETWORK_TIMEOUT_MS + MQTT_ESP_READ_POLL_MS, \
                                          MQTT_RECONNECT_TIMEOUT_MS / 2u)

/* Longest single esp-mqtt call of mqtt_task: a forceStop() (or a publish) that
 * waits on the esp-mqtt API lock while a TLS connect holds it (DNS + TCP
 * connect + TLS handshake + CONNACK, each but DNS bounded by the network
 * timeout), then MQTT_AFTER_CONNECT_MS:
 *   21 s DNS (MQTT_DNS_WORST_MS) + 30 s + 11 s = 62 s
 *   (with the 5 s DNS allowance: 46 s; normally well under 1 s).
 * The case MQTT_STOP_TIMEOUT_MS leaves to a stop retry. Estimate from the
 * esp-mqtt code of IDF 4.4, not measured. */
#define MQTT_LONGEST_CALL_MS (MQTT_DNS_WORST_MS + 3u * MQTT_NETWORK_TIMEOUT_MS + \
                              MQTT_AFTER_CONNECT_MS)

/* Longest gap between two watchdog beats of mqtt_task: one MQTT_LONGEST_CALL_MS
 * plus what runs between the previous beat and it, the longer of
 *  - publish path: the 1 s TX queue wait, then (after the publish) one log line;
 *  - second forceStop() in stop_client(): the 1.1 s retry delay (stop_client()
 *    beats after each stop, so only one forceStop() counts).
 * 62 + 1.2 = 63.2 s. */
#define MQTT_LONGEST_GAP_MS (MQTT_LONGEST_CALL_MS +                                         \
                             MQTT_MAX_MS(MQTT_TX_RECEIVE_TIMEOUT_MS + MQTT_LOG_LINE_MS, \
                                         MQTT_FORCE_STOP_RETRY_DELAY_MS))

/* Software watchdog (ISS-005): 90 s, about 1.4x the worst gap (63.2 s: three
 * DNS servers of which only the last answers, at the end of its retries, then
 * a TLS connect that uses the full network timeout three times, all during a
 * stop). Normal gaps are about 1 s. The earlier 60 s left only ~4 s over two
 * slow DNS servers and would trip with three; a hung mqtt_task is still
 * caught, 30 s later. */
#define MQTT_WATCH_BUDGET_MS 90000u

static_assert(MQTT_WATCH_BUDGET_MS >= MQTT_LONGEST_GAP_MS + MQTT_NETWORK_TIMEOUT_MS,
              "mqtt watchdog budget must cover the longest gap plus a network timeout of margin");
static_assert(MQTT_WATCH_BUDGET_MS > MQTT_STOP_TIMEOUT_MS + MQTT_STOP_MARGIN_MS,
              "a stop that mqtt_stop() still waits for must not trip the watchdog");
static_assert(MQTT_WATCH_BUDGET_MS >= SYSTEM_WATCH_MIN_BUDGET_MS &&
              MQTT_WATCH_BUDGET_MS <= SYSTEM_WATCH_MAX_BUDGET_MS,
              "system_task_set_watch rejects this budget");

static QueueHandle_t gTxQueue = NULL;
static system_task_t gTask;

/* Broker link as announced to the system (ISS-040): connected from onConnect
 * (accepted, not during a stop) until onDisconnect or the task cleanup, plus a
 * connect counter. Updated before the matching APP_EVENT_MQTT_* is posted, so
 * mqtt_get_link() corrects a lost event. Written from the esp-mqtt task and
 * from mqttTask, read from any task: only under gAnnounceMux. Statically
 * initialised: valid before mqtt_init(). */
static mqtt_link_t gLink = MQTT_LINK_INIT;
static portMUX_TYPE gAnnounceMux = portMUX_INITIALIZER_UNLOCKED;

static mqtt_config_t gConfig;
static mqtt_state_t gState = MQTT_STATE_DEINITIALIZED;
static mqtt_connection_state_t gConnState = MQTT_CONN_DISCONNECTED;

static portMUX_TYPE gStateMux = portMUX_INITIALIZER_UNLOCKED; 
static portMUX_TYPE gConnStateMux = portMUX_INITIALIZER_UNLOCKED;

static PsychicMqttClient gClient;
static char gURI[MAX_URI_LENGTH];
static char gStatusTopic[MQTT_MAX_TOPIC_LENGTH];

// Thread-safe state getter
mqtt_state_t mqtt_get_state(){
  mqtt_state_t stateCopy;
  portENTER_CRITICAL(&gStateMux);
  stateCopy = gState;
  portEXIT_CRITICAL(&gStateMux);
  return stateCopy;
}

// Thread-safe state setter
static void mqtt_set_state(mqtt_state_t newState){
  portENTER_CRITICAL(&gStateMux);
  gState = newState;
  portEXIT_CRITICAL(&gStateMux);
}

// Thread-safe connection state getter
mqtt_connection_state_t mqtt_get_connection_state(){
  mqtt_connection_state_t stateCopy;
  portENTER_CRITICAL(&gConnStateMux);
  stateCopy = gConnState;
  portEXIT_CRITICAL(&gConnStateMux);
  return stateCopy;
}

// Thread-safe connection state setter
static void mqtt_set_connection_state(mqtt_connection_state_t newState){
  portENTER_CRITICAL(&gConnStateMux);
  gConnState = newState;
  portEXIT_CRITICAL(&gConnStateMux);
}

// QueueHandle_t mqtt_get_tx_queue(){
//   if(mqtt_get_state() == MQTT_STATE_DEINITIALIZED) return NULL;
//   return gTxQueue;
// }

// True from system_task_start() until a stop is requested. Not the module state:
// that becomes RUNNING only after the task was created (callbacks can run in
// between) and stays RUNNING during a stop, when nobody drains the TX queue any
// more. False before init (gTask not initialised).
static bool mqtt_accepting(void){
  return system_task_should_run(&gTask);
}

void mqtt_get_link(bool *connected, uint32_t *connectCount){
  portENTER_CRITICAL(&gAnnounceMux);
  mqtt_link_t copy = gLink;
  portEXIT_CRITICAL(&gAnnounceMux);
  if(connected != NULL) *connected = copy.connected;
  if(connectCount != NULL) *connectCount = copy.connectCount;
}

// Set the link level and counter, then post APP_EVENT_MQTT_CONNECTED once per
// connection (esp-mqtt task). The post only wakes the supervisor: if it fails,
// the supervisor still sees the link through mqtt_get_link() (ISS-040).
static void announce_connected(void){
  portENTER_CRITICAL(&gAnnounceMux);
  bool fresh = mqtt_link_on_connected(&gLink);
  portEXIT_CRITICAL(&gAnnounceMux);
  if(!fresh) return;
  sys_status_t st = event_post(APP_EVENTS, APP_EVENT_MQTT_CONNECTED, NULL, 0);
  if(st != SYS_OK){
    LOG_WARN(MODULE, "MQTT_CONNECTED post failed (%d), supervisor polls the link (ISS-040)", (int)st);
  }
}

// Clear the link level, then post APP_EVENT_MQTT_DISCONNECTED if a CONNECTED was
// announced and not yet matched, so the two always come in pairs (esp-mqtt task
// or mqttTask).
static void announce_disconnected(void){
  portENTER_CRITICAL(&gAnnounceMux);
  bool announced = mqtt_link_on_disconnected(&gLink);
  portEXIT_CRITICAL(&gAnnounceMux);
  if(!announced) return;
  sys_status_t st = event_post(APP_EVENTS, APP_EVENT_MQTT_DISCONNECTED, NULL, 0);
  if(st != SYS_OK){
    LOG_WARN(MODULE, "MQTT_DISCONNECTED post failed (%d), supervisor polls the link (ISS-040)", (int)st);
  }
}

static sys_status_t mqtt_enqueue(const mqtt_msg_t *msg, TickType_t wait){
  if(!mqtt_accepting()){
    LOG_ERROR(MODULE, "Invalid state");
    return SYS_ERR_INVALID_STATE;
  }

  if(msg == NULL){
    LOG_ERROR(MODULE, "Invalid params");
    return SYS_ERR_INVALID_PARAM;
  }

  if(xQueueSend(gTxQueue, msg, wait) != pdPASS){
    if(wait == 0) LOG_WARN(MODULE, "TX queue full, message dropped: %s", msg->topic);
    else LOG_ERROR(MODULE, "Failed to post message");
    return SYS_ERR_FAIL;
  }
  return SYS_OK;
}

sys_status_t mqtt_subscribe(const char *topic, uint8_t qos){
  if(!mqtt_accepting()){
    LOG_ERROR(MODULE, "Invalid state");
    return SYS_ERR_INVALID_STATE;
  }

  if(topic == NULL){
    LOG_ERROR(MODULE, "Invalid params");
    return SYS_ERR_INVALID_PARAM;
  }
      
  int msgId = gClient.subscribe(topic, qos);
  if(msgId == -1){
    LOG_ERROR(MODULE, "Subscribe failed, topic: %s", topic);
    return SYS_ERR_FAIL;
  }

  LOG_INFO(MODULE, "Subscribing at QoS: %d, packet id: %d, topic: %s", qos, msgId, topic);
  return SYS_OK;
}

sys_status_t mqtt_publish(const mqtt_msg_t *msg){
  return mqtt_enqueue(msg, pdMS_TO_TICKS(MQTT_PUBLISH_QUEUE_TIMEOUT_MS));
}

/* Stop the esp-mqtt client; bounded (see MQTT_STOP_TIMEOUT_MS). Not
 * gClient.disconnect(): that waits without a bound for a disconnect event, and
 * after a stop during a connect its stale _connected flag makes it wait forever.
 * forceStop() = esp_mqtt_client_stop(); it raises no DISCONNECTED event, clears
 * _connected and esp-mqtt frees its outbox. Rare failure: while CONNECTED,
 * the DISCONNECT write fails -> ESP_FAIL and the client keeps running. forceStop()
 * returns no status, so if it was connected, wait until the esp-mqtt task has
 * seen the broken link (left CONNECTED) and stop again. When the first stop
 * worked, the second one only logs "Client asked to stop, but was not started"
 * plus an ESP_ERROR_CHECK line: harmless.
 * Runs on mqtt_task: beats its watchdog after each stop, so the budget has to
 * cover one forceStop(), not both (MQTT_WATCH_BUDGET_MS). */
static void stop_client(void){
  bool wasConnected = gClient.connected();
  gClient.forceStop();
  system_task_beat(&gTask);
  if(wasConnected){
    vTaskDelay(pdMS_TO_TICKS(MQTT_FORCE_STOP_RETRY_DELAY_MS));
    gClient.forceStop();
    system_task_beat(&gTask);
  }
}

// Runs under system_task (ISS-006): the loop tests the task's run flag, never
// the module state, which a quick stop->start sets back to RUNNING.
static void mqttTask(void *pv){
  mqtt_msg_t msg;
  LOG_INFO(MODULE, "Task started");

  mqtt_set_connection_state(MQTT_CONN_CONNECTING);
  gClient.connect();

  while (system_task_should_run(&gTask)){
    if(xQueueReceive(gTxQueue, &msg, pdMS_TO_TICKS(MQTT_TX_RECEIVE_TIMEOUT_MS)) != pdPASS) continue;
    
    if(mqtt_get_connection_state() != MQTT_CONN_CONNECTED){
      LOG_WARN(MODULE, "Not connected to the broker, dropping message");
      continue;
    }

    int msgId = gClient.publish(msg.topic, msg.qos, msg.retain, msg.payload, msg.len);
    if(msgId == -1){
      LOG_WARN(MODULE, "Publish failed, topic: %s", msg.topic);
      continue;
    }
    LOG_INFO(MODULE, "Publishing at QoS %d, packetId: %d, topic: %s, payload: %s", msg.qos, msgId, msg.topic, msg.payload);
  }

  // Cleanup owned by this task. start() refuses until this task has exited, so
  // this can no longer hit a session opened by a newer task.
  stop_client();
  mqtt_set_connection_state(MQTT_CONN_DISCONNECTED);
  // forceStop() raises no DISCONNECTED event: match an announced CONNECTED here so
  // publisher and subscriber are always stopped after an MQTT stop. The esp-mqtt
  // task is gone (or stopping), and onConnect announces nothing during a stop.
  announce_disconnected();

  LOG_INFO(MODULE, "Task stopped");
  // Returning ends the task (system_task_exit), which releases mqtt_stop().
}

sys_status_t mqtt_init(const mqtt_config_t* cfg){
  if(mqtt_get_state() != MQTT_STATE_DEINITIALIZED){
    LOG_ERROR(MODULE, "invalid state");
    return SYS_ERR_INVALID_STATE;
  } 

  if(cfg == NULL){
    LOG_ERROR(MODULE, "invalid parmas");
    return SYS_ERR_INVALID_PARAM;
  }

  LOG_INFO(MODULE, "Initializing...");

  // INVALID_STATE = already initialised by an earlier init attempt that failed later on.
  sys_status_t st = system_task_init(&gTask);
  if(st != SYS_OK && st != SYS_ERR_INVALID_STATE){
    LOG_ERROR(MODULE, "Task init failed (%d)", (int)st);
    return st;
  }
  st = system_task_set_watch(&gTask, MQTT_WATCH_BUDGET_MS);
  if(st != SYS_OK){
    LOG_WARN(MODULE, "Watchdog not set (%d): runs unwatched", (int)st);
  }

  memcpy(&gConfig, cfg, sizeof(mqtt_config_t));
  snprintf(gURI, sizeof(gURI), "%s://%s:%u", gConfig.secure ? "mqtts" : "mqtt", gConfig.broker, gConfig.port);
  snprintf(gStatusTopic, sizeof(gStatusTopic), "%s/MQTT-YT-300", gConfig.clientId);

  if(gTxQueue == NULL) gTxQueue = xQueueCreate(30, sizeof(mqtt_msg_t));
  if(gTxQueue == NULL){
    LOG_ERROR(MODULE, "Failed to create queue");
    return SYS_ERR_NO_MEMORY;
  }

  // Explicit esp-mqtt timeouts (the library has no setters); MQTT_STOP_TIMEOUT_MS
  // is derived from them. Read by gClient.connect() at every start.
  esp_mqtt_client_config_t* espCfg = gClient.getMqttConfig();
#if ESP_IDF_VERSION_MAJOR >= 5
  espCfg->network.timeout_ms = MQTT_NETWORK_TIMEOUT_MS;
  espCfg->network.reconnect_timeout_ms = MQTT_RECONNECT_TIMEOUT_MS;
#else
  espCfg->network_timeout_ms = MQTT_NETWORK_TIMEOUT_MS;
  espCfg->reconnect_timeout_ms = MQTT_RECONNECT_TIMEOUT_MS;
#endif

  // Always a clean session (ISS-013, ADR 0019): with a persistent session and
  // QoS 1 subscriptions the broker queues commands sent while the gateway is
  // offline and delivers them on reconnect WITHOUT the retain flag, so the
  // subscriber could not tell them from fresh ones. The gateway gains nothing
  // from a persistent session: the subscriber re-subscribes on every new broker
  // connection (restarted by the supervisor, ADR 0011/0018) and the gateway
  // only publishes telemetry. A clean connect also discards a session the
  // broker still holds from an earlier persistent connection.
  // (Subscribing commands at QoS 0 instead is not enough: some brokers, e.g.
  // EMQX by default, queue QoS 0 messages for persistent sessions too.)
  if(!gConfig.cleanSession){
    LOG_WARN(MODULE, "mqtt.cleanSession false ignored: commands queued while offline are never applied (ADR 0019)");
  }

  gClient
  .setServer(gURI)
  .setCredentials(gConfig.username, gConfig.password)
  .setClientId(gConfig.clientId)
  .setKeepAlive(gConfig.keepAlive)
  .setCleanSession(true)
  .setAutoReconnect(gConfig.autoReconnect)
  .setCACert(gConfig.caCert)
  .setWill(gStatusTopic, 1, true, "{\"value\":0}")
  .onConnect([](bool sp){
    // Runs on the esp-mqtt task. A connect can complete while mqttTask is already
    // stopping: announce nothing then (the cleanup would not see a DISCONNECTED
    // event from forceStop(), and publisher/subscriber must not start).
    if(!mqtt_accepting()){
      LOG_INFO(MODULE, "Connected while stopping, ignored");
      return;
    }
    LOG_INFO(MODULE, "Connected to the broker");
    mqtt_set_connection_state(MQTT_CONN_CONNECTED);
    announce_connected();
    mqtt_msg_t statusMsg = {};

    strncpy(statusMsg.topic, gStatusTopic, sizeof(statusMsg.topic)-1);
    statusMsg.topic[sizeof(statusMsg.topic)-1] = '\0';

    strncpy(statusMsg.payload, "{\"value\":1}", sizeof(statusMsg.payload)-1);
    statusMsg.payload[sizeof(statusMsg.payload)-1] = '\0';

    statusMsg.len = strnlen(statusMsg.payload, sizeof(statusMsg.payload)-1);
    statusMsg.qos = 1;
    statusMsg.retain = true;
    mqtt_enqueue(&statusMsg, 0);  // callback must not block: drop with a WARN if full
  })
  .onDisconnect([](bool sp){
    LOG_INFO(MODULE, "Disconnected from broker");
    announce_disconnected();
    if(mqtt_accepting()){
        LOG_INFO(MODULE, "Auto-reconnecting...");
        mqtt_set_connection_state(MQTT_CONN_CONNECTING);
    } else {
        mqtt_set_connection_state(MQTT_CONN_DISCONNECTED);
    }
  })
  .onPublish([](uint16_t packetId){
    LOG_INFO(MODULE, "Publish acknowledged, packet id: %d", packetId);
  })
  .onSubscribe([](uint16_t packetId){
    LOG_INFO(MODULE, "Subscribe acknowledged, packet id: %d", packetId);
  })
  // Library order is (topic, payload, retain, qos, dup): retain BEFORE qos
  // (ISS-014; the old lambda had them swapped). Runs on the esp-mqtt task.
  // PsychicMqttClient reassembles messages that esp-mqtt delivers in chunks and
  // passes complete, NUL-terminated copies, but no length: binary payloads are
  // seen up to their first NUL (the decoder only accepts JSON text anyway).
  .onMessage([](char* topic, char* payload, int retain, int qos, bool dup){
    (void)dup;
    // ~650 B on the esp-mqtt task stack, as before this change.
    mqtt_msg_t msg;
    // An oversize payload is copied cut, with len marking it: the subscriber
    // rejects it with the tag name in the log (never parses a cut payload).
    mqtt_rx_result_t r = mqtt_rx_copy(topic, payload, retain, qos, &msg);
    if(r == MQTT_RX_TOPIC_TOO_LONG){
      // A cut topic could equal another tag's topic: drop it.
      LOG_WARN(MODULE, "Message dropped: topic longer than %u chars", (unsigned)(MQTT_MAX_TOPIC_LENGTH - 1));
      return;
    }
    if(r != MQTT_RX_OK) return;

    subscriber_post(&msg);
  });

  mqtt_set_state(MQTT_STATE_INITIALIZED);
  LOG_INFO(MODULE, "Initialize success");
  return SYS_OK;
}

sys_status_t mqtt_start(void){
  mqtt_state_t current = mqtt_get_state();
  if(current != MQTT_STATE_INITIALIZED && current != MQTT_STATE_STOPPED){
    LOG_ERROR(MODULE, "invalid state");
    return SYS_ERR_INVALID_STATE;
  }
  
  // Only reset the TX queue when no task of ours is alive (phase IDLE): the old
  // task may otherwise still be receiving from it. start/stop have one caller at a
  // time, so the phase cannot change between this check and system_task_start().
  if(system_task_phase(&gTask) != SYSTEM_TASK_PHASE_IDLE){
    LOG_WARN(MODULE, "Previous task still stopping, start refused");
    return SYS_ERR_INVALID_STATE;
  }

  LOG_INFO(MODULE, "Starting...");
  xQueueReset(gTxQueue);

  sys_status_t st = system_task_start(&gTask, mqttTask, "mqtt_task", 4096, 5, 1, NULL);
  if(st != SYS_OK){
    LOG_ERROR(MODULE, "Failed to start task (%d)", (int)st);
    return st;
  }

  mqtt_set_state(MQTT_STATE_RUNNING);
  return SYS_OK;
}

sys_status_t mqtt_stop(void){
  mqtt_state_t current = mqtt_get_state();
  if(current == MQTT_STATE_INITIALIZED || current == MQTT_STATE_STOPPED){
    return SYS_OK;  // nothing running: stop is idempotent
  }
  if(current != MQTT_STATE_RUNNING){
    LOG_ERROR(MODULE, "invalid state");
    return SYS_ERR_INVALID_STATE;
  }

  LOG_INFO(MODULE, "Stopping...");
  TickType_t t0 = xTaskGetTickCount();
  sys_status_t st = system_task_stop(&gTask, MQTT_STOP_TIMEOUT_MS);
  uint32_t elapsedMs = (uint32_t)((xTaskGetTickCount() - t0) * portTICK_PERIOD_MS);
  if(st != SYS_OK){
    // State stays RUNNING (task still stopping, start refused): call stop() again.
    LOG_ERROR(MODULE, "Stop failed after %lu ms (%d), retry stop", (unsigned long)elapsedMs, (int)st);
    return st;
  }

  mqtt_set_state(MQTT_STATE_STOPPED);
  LOG_INFO(MODULE, "Stopped in %lu ms", (unsigned long)elapsedMs);
  return SYS_OK;
}