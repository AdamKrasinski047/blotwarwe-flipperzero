/*
 * UART link to the ESP32-S2 + protocol parser + SD card logger.
 * Runs in its own thread so the GUI never blocks on serial I/O.
 */
#include "wifi_analyzer.h"

#include <datetime/datetime.h>

#define TAG "WaWorker"

#define WA_BAUDRATE         115200
#define WA_LINE_MAX         160
#define WA_SCAN_TIMEOUT_MS  10000
#define WA_PING_INTERVAL_MS 1000
#define WA_FULL_INTERVAL_MS 400
#define WA_TRACK_INTERVAL   60

typedef enum {
    WorkerEvtStop = (1 << 0),
    WorkerEvtRx = (1 << 1),
} WorkerEvt;

#define WORKER_ALL_EVENTS (WorkerEvtStop | WorkerEvtRx)

struct WaWorker {
    WaApp* app;
    FuriThread* thread;
    FuriHalSerialHandle* serial;
    FuriStreamBuffer* rx_stream;

    char line[WA_LINE_MAX];
    size_t line_len;

    WaAp scratch[WA_MAX_APS];
    uint8_t scratch_count;

    bool scan_in_flight;
    uint32_t scan_sent_at;
    uint32_t last_scan_done;
    uint32_t last_ping;
    WaMode scan_mode;

    Storage* storage;
    File* log_file;
};

/* ---------- serial ---------- */

static void wa_rx_callback(FuriHalSerialHandle* handle, FuriHalSerialRxEvent event, void* context) {
    WaWorker* worker = context;
    if(event == FuriHalSerialRxEventData) {
        uint8_t byte = furi_hal_serial_async_rx(handle);
        furi_stream_buffer_send(worker->rx_stream, &byte, 1, 0);
        furi_thread_flags_set(furi_thread_get_id(worker->thread), WorkerEvtRx);
    }
}

static void wa_send(WaWorker* worker, const char* str) {
    furi_hal_serial_tx(worker->serial, (const uint8_t*)str, strlen(str));
}

/* ---------- helpers ---------- */

static int hex_nibble(char c) {
    if(c >= '0' && c <= '9') return c - '0';
    if(c >= 'A' && c <= 'F') return c - 'A' + 10;
    if(c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

static bool parse_bssid(const char* s, uint8_t out[6]) {
    for(int i = 0; i < 6; i++) {
        int hi = hex_nibble(s[i * 3]);
        int lo = hex_nibble(s[i * 3 + 1]);
        if(hi < 0 || lo < 0) return false;
        if(i < 5 && s[i * 3 + 2] != ':') return false;
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    return true;
}

/* Split "AP,<rssi>,<ch>,<auth>,<bssid>,<ssid...>" */
static bool parse_ap_line(char* line, WaAp* ap) {
    char* fields[4];
    char* p = line + 3; /* skip "AP," */
    for(int i = 0; i < 4; i++) {
        fields[i] = p;
        char* comma = strchr(p, ',');
        if(!comma) return false;
        *comma = '\0';
        p = comma + 1;
    }
    int rssi = atoi(fields[0]);
    if(rssi < -127) rssi = -127;
    if(rssi > 0) rssi = 0;
    ap->rssi = (int8_t)rssi;
    ap->channel = (uint8_t)atoi(fields[1]);
    ap->auth = (uint8_t)atoi(fields[2]);
    if(!parse_bssid(fields[3], ap->bssid)) return false;
    strlcpy(ap->ssid, p, sizeof(ap->ssid));
    return true;
}

static void sort_by_rssi(WaAp* aps, uint8_t count) {
    for(uint8_t i = 1; i < count; i++) {
        WaAp tmp = aps[i];
        int j = i - 1;
        while(j >= 0 && aps[j].rssi < tmp.rssi) {
            aps[j + 1] = aps[j];
            j--;
        }
        aps[j + 1] = tmp;
    }
}

/* ---------- SD logging ---------- */

static void wa_log_close(WaWorker* worker) {
    if(worker->log_file) {
        storage_file_close(worker->log_file);
        storage_file_free(worker->log_file);
        worker->log_file = NULL;
    }
}

static bool wa_log_open(WaWorker* worker) {
    DateTime dt;
    furi_hal_rtc_get_datetime(&dt);
    char path[64];
    snprintf(
        path,
        sizeof(path),
        APP_DATA_PATH("scan_%04u%02u%02u_%02u%02u%02u.csv"),
        dt.year,
        dt.month,
        dt.day,
        dt.hour,
        dt.minute,
        dt.second);

    worker->log_file = storage_file_alloc(worker->storage);
    if(!storage_file_open(worker->log_file, path, FSAM_WRITE, FSOM_CREATE_ALWAYS)) {
        FURI_LOG_E(TAG, "Cannot open %s", path);
        storage_file_free(worker->log_file);
        worker->log_file = NULL;
        return false;
    }
    const char* header = "time,mode,bssid,ssid,rssi,channel,auth\n";
    storage_file_write(worker->log_file, header, strlen(header));
    return true;
}

static void wa_log_scan(WaWorker* worker) {
    if(!worker->log_file && !wa_log_open(worker)) return;

    DateTime dt;
    furi_hal_rtc_get_datetime(&dt);
    char row[128];
    char ssid[33];
    for(uint8_t i = 0; i < worker->scratch_count; i++) {
        const WaAp* ap = &worker->scratch[i];
        /* keep CSV valid: replace quotes */
        strlcpy(ssid, ap->ssid, sizeof(ssid));
        for(char* c = ssid; *c; c++)
            if(*c == '"') *c = '\'';
        int len = snprintf(
            row,
            sizeof(row),
            "%02u:%02u:%02u,%s,%02X:%02X:%02X:%02X:%02X:%02X,\"%s\",%d,%u,%s\n",
            dt.hour,
            dt.minute,
            dt.second,
            worker->scan_mode == WaModeTrack ? "track" : "full",
            ap->bssid[0],
            ap->bssid[1],
            ap->bssid[2],
            ap->bssid[3],
            ap->bssid[4],
            ap->bssid[5],
            ssid,
            ap->rssi,
            ap->channel,
            wa_auth_str(ap->auth));
        if(len > 0) storage_file_write(worker->log_file, row, MIN((size_t)len, sizeof(row) - 1));
    }
    storage_file_sync(worker->log_file);
}

/* ---------- protocol ---------- */

static void wa_publish_scan(WaWorker* worker) {
    WaApp* app = worker->app;
    sort_by_rssi(worker->scratch, worker->scratch_count);

    furi_mutex_acquire(app->mutex, FuriWaitForever);
    if(worker->scan_mode == WaModeFullScan) {
        memcpy(app->aps, worker->scratch, sizeof(WaAp) * worker->scratch_count);
        app->ap_count = worker->scratch_count;

        /* keep the cursor on the same network even though order changes */
        app->list_pos = 0;
        for(uint8_t i = 0; i < app->ap_count; i++) {
            if(memcmp(app->aps[i].bssid, app->sel_bssid, 6) == 0) {
                app->list_pos = i;
                break;
            }
        }
        if(app->list_pos < app->list_offset) app->list_offset = app->list_pos;
        if(app->list_pos >= app->list_offset + WA_LIST_ROWS)
            app->list_offset = app->list_pos - WA_LIST_ROWS + 1;
        if(app->ap_count) memcpy(app->sel_bssid, app->aps[app->list_pos].bssid, 6);
    } else if(worker->scan_mode == WaModeTrack) {
        bool seen = false;
        int8_t rssi = WA_RSSI_FLOOR;
        for(uint8_t i = 0; i < worker->scratch_count; i++) {
            if(memcmp(worker->scratch[i].bssid, app->target.bssid, 6) == 0) {
                seen = true;
                rssi = worker->scratch[i].rssi;
                app->target.rssi = rssi;
                app->target.channel = worker->scratch[i].channel;
                break;
            }
        }
        app->target_seen = seen;
        if(app->hist_len < WA_HISTORY) {
            app->history[app->hist_len++] = rssi;
        } else {
            memmove(app->history, app->history + 1, WA_HISTORY - 1);
            app->history[WA_HISTORY - 1] = rssi;
        }
    }
    app->scan_count++;
    app->last_scan_ms = furi_get_tick();
    bool logging = app->logging;
    if(logging) app->log_rows += worker->scratch_count;
    furi_mutex_release(app->mutex);

    if(logging) wa_log_scan(worker);
    if(worker->scan_mode == WaModeFullScan)
        notification_message(app->notifications, &sequence_blink_cyan_10);
    wa_views_refresh_all(app);
}

static void wa_set_connected(WaWorker* worker, bool connected, const char* version) {
    WaApp* app = worker->app;
    furi_mutex_acquire(app->mutex, FuriWaitForever);
    bool changed = app->esp_connected != connected;
    app->esp_connected = connected;
    if(version) strlcpy(app->esp_version, version, sizeof(app->esp_version));
    furi_mutex_release(app->mutex);
    if(changed) wa_views_refresh_all(app);
}

static void wa_handle_line(WaWorker* worker, char* line) {
    if(strncmp(line, "PONG,WIFIAN,", 12) == 0) {
        wa_set_connected(worker, true, line + 12);
    } else if(strncmp(line, "READY,WIFIAN,", 13) == 0) {
        /* ESP32 (re)booted: any scan in flight is lost */
        worker->scan_in_flight = false;
        wa_set_connected(worker, true, line + 13);
    } else if(strncmp(line, "BEGIN,", 6) == 0) {
        worker->scratch_count = 0;
    } else if(strncmp(line, "AP,", 3) == 0) {
        if(worker->scratch_count < WA_MAX_APS &&
           parse_ap_line(line, &worker->scratch[worker->scratch_count])) {
            worker->scratch_count++;
        }
    } else if(strncmp(line, "END,", 4) == 0) {
        worker->scan_in_flight = false;
        worker->last_scan_done = furi_get_tick();
        wa_publish_scan(worker);
    } else if(strncmp(line, "ERR,", 4) == 0) {
        FURI_LOG_W(TAG, "ESP32: %s", line);
        worker->scan_in_flight = false;
        worker->last_scan_done = furi_get_tick();
    }
    /* anything else (boot ROM noise etc.) is ignored */
}

static void wa_process_rx(WaWorker* worker) {
    uint8_t buf[64];
    size_t n;
    while((n = furi_stream_buffer_receive(worker->rx_stream, buf, sizeof(buf), 0)) > 0) {
        for(size_t i = 0; i < n; i++) {
            char c = (char)buf[i];
            if(c == '\r') continue;
            if(c == '\n') {
                worker->line[worker->line_len] = '\0';
                if(worker->line_len) wa_handle_line(worker, worker->line);
                worker->line_len = 0;
            } else if(worker->line_len + 1 < WA_LINE_MAX) {
                worker->line[worker->line_len++] = c;
            } else {
                worker->line_len = 0; /* overflow: drop */
            }
        }
    }
}

static void wa_maybe_send(WaWorker* worker) {
    WaApp* app = worker->app;
    uint32_t now = furi_get_tick();

    furi_mutex_acquire(app->mutex, FuriWaitForever);
    bool connected = app->esp_connected;
    WaMode mode = app->mode;
    uint8_t target_channel = app->target.channel;
    bool logging = app->logging;
    furi_mutex_release(app->mutex);

    if(!logging && worker->log_file) wa_log_close(worker);

    if(!connected) {
        if(now - worker->last_ping > furi_ms_to_ticks(WA_PING_INTERVAL_MS)) {
            worker->last_ping = now;
            wa_send(worker, "PING\n");
        }
        return;
    }

    if(worker->scan_in_flight) {
        if(now - worker->scan_sent_at > furi_ms_to_ticks(WA_SCAN_TIMEOUT_MS)) {
            FURI_LOG_W(TAG, "Scan timeout, ESP32 lost");
            worker->scan_in_flight = false;
            wa_set_connected(worker, false, NULL);
        }
        return;
    }

    if(mode == WaModeIdle) return;

    uint32_t interval = (mode == WaModeTrack) ? WA_TRACK_INTERVAL : WA_FULL_INTERVAL_MS;
    if(now - worker->last_scan_done < furi_ms_to_ticks(interval)) return;

    char cmd[24];
    if(mode == WaModeTrack) {
        /* single channel, short dwell: fast refresh for hunting */
        snprintf(cmd, sizeof(cmd), "SCAN %u 150\n", target_channel);
    } else {
        snprintf(cmd, sizeof(cmd), "SCAN 0 120\n");
    }
    worker->scan_mode = mode;
    worker->scan_in_flight = true;
    worker->scan_sent_at = now;
    wa_send(worker, cmd);
}

static int32_t wa_worker_thread(void* context) {
    WaWorker* worker = context;
    while(true) {
        uint32_t flags = furi_thread_flags_wait(WORKER_ALL_EVENTS, FuriFlagWaitAny, 50);
        if(!(flags & FuriFlagError) && (flags & WorkerEvtStop)) break;
        wa_process_rx(worker);
        wa_maybe_send(worker);
    }
    wa_log_close(worker);
    return 0;
}

/* ---------- lifecycle ---------- */

WaWorker* wa_worker_start(WaApp* app) {
    FuriHalSerialHandle* serial = furi_hal_serial_control_acquire(FuriHalSerialIdUsart);
    if(!serial) {
        FURI_LOG_E(TAG, "USART busy");
        return NULL;
    }

    WaWorker* worker = malloc(sizeof(WaWorker));
    memset(worker, 0, sizeof(WaWorker));
    worker->app = app;
    worker->serial = serial;
    worker->rx_stream = furi_stream_buffer_alloc(2048, 1);
    worker->storage = furi_record_open(RECORD_STORAGE);

    worker->thread = furi_thread_alloc_ex("WaWorker", 2048, wa_worker_thread, worker);
    furi_thread_start(worker->thread);

    furi_hal_serial_init(serial, WA_BAUDRATE);
    furi_hal_serial_async_rx_start(serial, wa_rx_callback, worker, false);
    return worker;
}

void wa_worker_stop(WaWorker* worker) {
    if(!worker) return;
    furi_hal_serial_async_rx_stop(worker->serial);

    furi_thread_flags_set(furi_thread_get_id(worker->thread), WorkerEvtStop);
    furi_thread_join(worker->thread);
    furi_thread_free(worker->thread);

    furi_hal_serial_deinit(worker->serial);
    furi_hal_serial_control_release(worker->serial);

    furi_stream_buffer_free(worker->rx_stream);
    furi_record_close(RECORD_STORAGE);
    free(worker);
}
