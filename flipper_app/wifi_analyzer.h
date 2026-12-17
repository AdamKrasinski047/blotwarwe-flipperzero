#pragma once

#include <furi.h>
#include <furi_hal.h>
#include <gui/gui.h>
#include <gui/view.h>
#include <gui/view_dispatcher.h>
#include <gui/modules/submenu.h>
#include <gui/modules/widget.h>
#include <notification/notification_messages.h>
#include <storage/storage.h>
#include <expansion/expansion.h>

#define WA_MAX_APS    64
#define WA_HISTORY    100 /* tracker graph samples (= graph width in px) */
#define WA_LIST_ROWS  5
#define WA_RSSI_FLOOR (-100)

typedef struct {
    char ssid[33];
    uint8_t bssid[6];
    int8_t rssi;
    uint8_t channel;
    uint8_t auth;
} WaAp;

typedef enum {
    WaModeIdle,
    WaModeFullScan,
    WaModeTrack,
} WaMode;

typedef enum {
    WaViewMenu,
    WaViewList,
    WaViewChannels,
    WaViewRadar,
    WaViewTracker,
    WaViewAbout,
} WaViewId;

typedef struct WaWorker WaWorker;

typedef struct {
    /* GUI */
    Gui* gui;
    ViewDispatcher* view_dispatcher;
    Submenu* menu;
    View* list_view;
    View* chan_view;
    View* radar_view;
    View* track_view;
    Widget* about;
    NotificationApp* notifications;
    FuriTimer* tick_timer;
    WaViewId current_view;

    /* Everything below is shared with the worker thread, guard with mutex */
    FuriMutex* mutex;
    WaAp aps[WA_MAX_APS];
    uint8_t ap_count;
    uint32_t scan_count;
    uint32_t last_scan_ms;
    bool uart_ok;
    bool esp_connected;
    char esp_version[12];

    /* list view */
    uint8_t list_pos;
    uint8_t list_offset;
    uint8_t sel_bssid[6];

    /* channel view */
    uint8_t chan_cursor;

    /* radar view */
    uint16_t radar_angle;

    /* tracker / hunter */
    WaAp target;
    bool target_seen;
    int8_t history[WA_HISTORY];
    uint8_t hist_len;
    bool geiger;
    uint8_t geiger_ticks;

    /* settings */
    bool logging;
    uint32_t log_rows;

    volatile WaMode mode;

    /* hardware */
    WaWorker* worker;
    Expansion* expansion;
    bool otg_enabled_by_us;
} WaApp;

/* views.c */
void wa_views_alloc(WaApp* app);
void wa_views_free(WaApp* app);
void wa_view_refresh(View* view);
void wa_views_refresh_all(WaApp* app);
void wa_tick(WaApp* app);
const char* wa_auth_str(uint8_t auth);

/* worker.c */
WaWorker* wa_worker_start(WaApp* app);
void wa_worker_stop(WaWorker* worker);
