/*
 * [ESP32] WiFi Analyzer for Flipper Zero (Momentum firmware)
 *
 * Passive WiFi analyzer using the official WiFi Dev Board (ESP32-S2):
 *   - Network list (sorted by signal, live refresh)
 *   - Channel congestion graph + best channel recommendation
 *   - Animated radar
 *   - Signal hunter: live RSSI graph + geiger counter sound to find an AP
 *   - CSV logging to SD card
 */
#include "wifi_analyzer.h"

typedef enum {
    MenuList,
    MenuChannels,
    MenuRadar,
    MenuLogging,
    MenuAbout,
} MenuIndex;

static const char* about_text =
    "\e#WiFi Analyzer v1.0\n"
    "Passive WiFi scanner for the ESP32-S2 WiFi Dev Board.\n\n"
    "\e#Setup\n"
    "1. Flash esp32_firmware to the board (see README).\n"
    "2. Plug the board into the GPIO header.\n"
    "3. Start the app - 5V is enabled automatically.\n\n"
    "\e#Screens\n"
    "Networks: Up/Down select, OK opens the hunter.\n"
    "Hunter: live signal graph, OK toggles geiger sound. Walk around - more clicks = closer.\n"
    "Channels: Left/Right pick channel. Rec = least congested of 1/6/11.\n"
    "Radar: just looks cool. Closer to center = stronger signal.\n\n"
    "\e#Logging\n"
    "CSV files go to SD:/apps_data/esp_wifi_analyzer/\n\n"
    "The ESP32 only listens (passive scan) and never transmits frames on its own.";

static void update_logging_label(WaApp* app) {
    submenu_change_item_label(
        app->menu, MenuLogging, app->logging ? "Log to SD: ON" : "Log to SD: OFF");
}

static void menu_callback(void* context, uint32_t index) {
    WaApp* app = context;
    switch(index) {
    case MenuList:
        view_dispatcher_switch_to_view(app->view_dispatcher, WaViewList);
        break;
    case MenuChannels:
        view_dispatcher_switch_to_view(app->view_dispatcher, WaViewChannels);
        break;
    case MenuRadar:
        view_dispatcher_switch_to_view(app->view_dispatcher, WaViewRadar);
        break;
    case MenuLogging:
        furi_mutex_acquire(app->mutex, FuriWaitForever);
        app->logging = !app->logging;
        app->log_rows = 0;
        furi_mutex_release(app->mutex);
        update_logging_label(app);
        break;
    case MenuAbout:
        view_dispatcher_switch_to_view(app->view_dispatcher, WaViewAbout);
        break;
    default:
        break;
    }
}

static bool navigation_callback(void* context) {
    UNUSED(context);
    return false; /* back on the main menu -> exit app */
}

static uint32_t about_previous(void* context) {
    UNUSED(context);
    return WaViewMenu;
}

static void tick_callback(void* context) {
    wa_tick(context);
}

static WaApp* wa_app_alloc(void) {
    WaApp* app = malloc(sizeof(WaApp));
    memset(app, 0, sizeof(WaApp));
    app->mutex = furi_mutex_alloc(FuriMutexTypeNormal);
    app->mode = WaModeIdle;
    app->current_view = WaViewMenu;

    app->notifications = furi_record_open(RECORD_NOTIFICATION);
    app->gui = furi_record_open(RECORD_GUI);

    app->view_dispatcher = view_dispatcher_alloc();
    view_dispatcher_set_event_callback_context(app->view_dispatcher, app);
    view_dispatcher_set_navigation_event_callback(app->view_dispatcher, navigation_callback);
    view_dispatcher_attach_to_gui(app->view_dispatcher, app->gui, ViewDispatcherTypeFullscreen);

    app->menu = submenu_alloc();
    submenu_set_header(app->menu, "ESP32 WiFi Analyzer");
    submenu_add_item(app->menu, "Networks", MenuList, menu_callback, app);
    submenu_add_item(app->menu, "Channel graph", MenuChannels, menu_callback, app);
    submenu_add_item(app->menu, "Radar", MenuRadar, menu_callback, app);
    submenu_add_item(app->menu, "Log to SD: OFF", MenuLogging, menu_callback, app);
    submenu_add_item(app->menu, "About / Help", MenuAbout, menu_callback, app);
    view_dispatcher_add_view(app->view_dispatcher, WaViewMenu, submenu_get_view(app->menu));

    app->about = widget_alloc();
    widget_add_text_scroll_element(app->about, 0, 0, 128, 64, about_text);
    view_set_previous_callback(widget_get_view(app->about), about_previous);
    view_dispatcher_add_view(app->view_dispatcher, WaViewAbout, widget_get_view(app->about));

    wa_views_alloc(app);

    /* Hardware: free the USART from the expansion module protocol,
       power the dev board from the 5V pin, start the UART worker. */
    app->expansion = furi_record_open(RECORD_EXPANSION);
    expansion_disable(app->expansion);

    if(!furi_hal_power_is_otg_enabled()) {
        uint8_t attempts = 0;
        while(!furi_hal_power_is_otg_enabled() && attempts++ < 5) {
            furi_hal_power_enable_otg();
            furi_delay_ms(10);
        }
        app->otg_enabled_by_us = furi_hal_power_is_otg_enabled();
    }

    app->worker = wa_worker_start(app);
    app->uart_ok = app->worker != NULL;

    app->tick_timer = furi_timer_alloc(tick_callback, FuriTimerTypePeriodic, app);
    furi_timer_start(app->tick_timer, furi_ms_to_ticks(20));

    return app;
}

static void wa_app_free(WaApp* app) {
    furi_timer_stop(app->tick_timer);
    furi_timer_free(app->tick_timer);

    wa_worker_stop(app->worker);

    if(app->otg_enabled_by_us) furi_hal_power_disable_otg();
    expansion_enable(app->expansion);
    furi_record_close(RECORD_EXPANSION);

    wa_views_free(app);
    view_dispatcher_remove_view(app->view_dispatcher, WaViewMenu);
    view_dispatcher_remove_view(app->view_dispatcher, WaViewAbout);
    submenu_free(app->menu);
    widget_free(app->about);
    view_dispatcher_free(app->view_dispatcher);

    furi_record_close(RECORD_GUI);
    furi_record_close(RECORD_NOTIFICATION);
    furi_mutex_free(app->mutex);
    free(app);
}

int32_t wifi_analyzer_app(void* p) {
    UNUSED(p);
    WaApp* app = wa_app_alloc();
    view_dispatcher_switch_to_view(app->view_dispatcher, WaViewMenu);
    view_dispatcher_run(app->view_dispatcher);
    wa_app_free(app);
    return 0;
}
