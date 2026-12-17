/*
 * Custom views: network list, channel graph, radar, signal hunter.
 */
#include "wifi_analyzer.h"

/* sin(deg) * 1024 for deg = 0..90 (libm sinf/cosf are not exported to FAPs) */
static const int16_t sin_table[91] = {
    0,    18,   36,   54,   71,   89,   107,  125,  143,  160,  178,  195,  213,  230,
    248,  265,  282,  299,  316,  333,  350,  367,  384,  400,  416,  433,  449,  465,
    481,  496,  512,  527,  543,  558,  573,  587,  602,  616,  630,  644,  658,  672,
    685,  698,  711,  724,  737,  749,  761,  773,  784,  796,  807,  818,  828,  839,
    849,  859,  868,  878,  887,  896,  904,  912,  920,  928,  935,  943,  949,  956,
    962,  968,  974,  979,  984,  989,  994,  998,  1002, 1005, 1008, 1011, 1014, 1016,
    1018, 1020, 1022, 1023, 1023, 1024, 1024};

static int32_t isin(int32_t deg) {
    deg %= 360;
    if(deg < 0) deg += 360;
    if(deg <= 90) return sin_table[deg];
    if(deg <= 180) return sin_table[180 - deg];
    if(deg <= 270) return -sin_table[deg - 180];
    return -sin_table[360 - deg];
}

static int32_t icos(int32_t deg) {
    return isin(deg + 90);
}

/* Geiger click */
static const NotificationSequence sequence_geiger_click = {
    &message_note_c7,
    &message_delay_10,
    &message_sound_off,
    NULL,
};

const char* wa_auth_str(uint8_t auth) {
    switch(auth) {
    case 0:
        return "OPEN";
    case 1:
        return "WEP";
    case 2:
        return "WPA";
    case 3:
        return "WPA2";
    case 4:
        return "WPA/2";
    case 5:
        return "WPA2-E";
    case 6:
        return "WPA3";
    case 7:
        return "WPA2/3";
    case 8:
        return "WAPI";
    default:
        return "?";
    }
}

static WaApp* model_app(void* model) {
    return *(WaApp**)model;
}

void wa_view_refresh(View* view) {
    view_get_model(view);
    view_commit_model(view, true);
}

void wa_views_refresh_all(WaApp* app) {
    wa_view_refresh(app->list_view);
    wa_view_refresh(app->chan_view);
    wa_view_refresh(app->radar_view);
    wa_view_refresh(app->track_view);
}

static void ssid_or_hidden(const WaAp* ap, char* out, size_t out_size, size_t max_chars) {
    const char* src = ap->ssid[0] ? ap->ssid : "<hidden>";
    size_t n = MIN(max_chars, out_size - 1);
    strlcpy(out, src, n + 1);
}

static void draw_signal_bars(Canvas* canvas, int x, int y_bottom, int8_t rssi) {
    int bars = rssi >= -55 ? 4 : rssi >= -67 ? 3 : rssi >= -78 ? 2 : rssi >= -88 ? 1 : 0;
    for(int i = 0; i < 4; i++) {
        int h = 2 + i * 2;
        int bx = x + i * 3;
        if(i < bars) {
            canvas_draw_box(canvas, bx, y_bottom - h, 2, h);
        } else {
            canvas_draw_dot(canvas, bx, y_bottom - 1);
        }
    }
}

/* Returns true if a status message was drawn instead of data */
static bool draw_status(Canvas* canvas, WaApp* app, bool need_scan) {
    const char* l1 = NULL;
    const char* l2 = NULL;
    if(!app->uart_ok) {
        l1 = "USART busy!";
        l2 = "Close USB-UART bridge";
    } else if(!app->esp_connected) {
        l1 = "Waiting for ESP32...";
        l2 = "Plug in WiFi Dev Board";
    } else if(need_scan && app->scan_count == 0) {
        l1 = "Scanning...";
        l2 = "passive, ~2 s per sweep";
    }
    if(!l1) return false;
    canvas_set_font(canvas, FontPrimary);
    canvas_draw_str_aligned(canvas, 64, 30, AlignCenter, AlignBottom, l1);
    canvas_set_font(canvas, FontSecondary);
    canvas_draw_str_aligned(canvas, 64, 44, AlignCenter, AlignBottom, l2);
    return true;
}

static bool is_short_or_repeat(InputEvent* event) {
    return event->type == InputTypeShort || event->type == InputTypeRepeat;
}

/* ====================== LIST ====================== */

static void list_draw(Canvas* canvas, void* model) {
    WaApp* app = model_app(model);
    char buf[40];
    canvas_clear(canvas);
    furi_mutex_acquire(app->mutex, FuriWaitForever);

    canvas_set_font(canvas, FontSecondary);
    snprintf(buf, sizeof(buf), "APs: %u   sweep #%lu", app->ap_count, app->scan_count);
    canvas_draw_str(canvas, 0, 8, buf);
    if(app->logging) canvas_draw_str_aligned(canvas, 127, 8, AlignRight, AlignBottom, "REC");
    canvas_draw_line(canvas, 0, 10, 127, 10);

    if(!draw_status(canvas, app, true)) {
        if(app->ap_count == 0) {
            canvas_draw_str_aligned(canvas, 64, 36, AlignCenter, AlignBottom, "No networks found");
        }
        for(uint8_t i = 0; i < WA_LIST_ROWS; i++) {
            uint8_t idx = app->list_offset + i;
            if(idx >= app->ap_count) break;
            const WaAp* ap = &app->aps[idx];
            int top = 11 + i * 10;
            if(idx == app->list_pos) {
                canvas_set_color(canvas, ColorBlack);
                canvas_draw_box(canvas, 0, top, 128, 10);
                canvas_set_color(canvas, ColorWhite);
            }
            char name[16];
            ssid_or_hidden(ap, name, sizeof(name), 12);
            canvas_draw_str(canvas, 2, top + 8, name);
            snprintf(buf, sizeof(buf), "%u", ap->channel);
            canvas_draw_str_aligned(canvas, 87, top + 9, AlignRight, AlignBottom, buf);
            snprintf(buf, sizeof(buf), "%d", ap->rssi);
            canvas_draw_str_aligned(canvas, 111, top + 9, AlignRight, AlignBottom, buf);
            draw_signal_bars(canvas, 115, top + 9, ap->rssi);
            canvas_set_color(canvas, ColorBlack);
        }
    }
    furi_mutex_release(app->mutex);
}

static bool list_input(InputEvent* event, void* context) {
    WaApp* app = context;
    if(!is_short_or_repeat(event)) return false;

    bool consumed = false;
    bool open_tracker = false;
    furi_mutex_acquire(app->mutex, FuriWaitForever);
    if(event->key == InputKeyUp) {
        if(app->list_pos > 0) app->list_pos--;
        consumed = true;
    } else if(event->key == InputKeyDown) {
        if(app->list_pos + 1 < app->ap_count) app->list_pos++;
        consumed = true;
    } else if(event->key == InputKeyOk && event->type == InputTypeShort) {
        consumed = true;
        if(app->ap_count) {
            app->target = app->aps[app->list_pos];
            app->hist_len = 0;
            app->target_seen = true;
            open_tracker = true;
        }
    }
    if(app->list_pos < app->list_offset) app->list_offset = app->list_pos;
    if(app->list_pos >= app->list_offset + WA_LIST_ROWS)
        app->list_offset = app->list_pos - WA_LIST_ROWS + 1;
    if(app->ap_count) memcpy(app->sel_bssid, app->aps[app->list_pos].bssid, 6);
    furi_mutex_release(app->mutex);

    if(open_tracker) {
        view_dispatcher_switch_to_view(app->view_dispatcher, WaViewTracker);
    } else if(consumed) {
        wa_view_refresh(app->list_view);
    }
    return consumed;
}

/* ==================== CHANNELS ==================== */

static uint8_t recommend_channel(const WaApp* app) {
    /* Pick the least congested of the non-overlapping 2.4 GHz channels.
       Each AP contributes its signal strength, decaying with channel distance. */
    static const uint8_t candidates[3] = {1, 6, 11};
    uint32_t best_score = UINT32_MAX;
    uint8_t best = 1;
    for(int c = 0; c < 3; c++) {
        uint32_t score = 0;
        for(uint8_t i = 0; i < app->ap_count; i++) {
            int d = abs((int)app->aps[i].channel - (int)candidates[c]);
            if(d >= 5 || app->aps[i].channel == 0) continue;
            int weight = app->aps[i].rssi + 100;
            if(weight < 1) weight = 1;
            score += (uint32_t)(weight * (5 - d));
        }
        if(score < best_score) {
            best_score = score;
            best = candidates[c];
        }
    }
    return best;
}

static void chan_draw(Canvas* canvas, void* model) {
    WaApp* app = model_app(model);
    char buf[40];
    canvas_clear(canvas);
    furi_mutex_acquire(app->mutex, FuriWaitForever);
    canvas_set_font(canvas, FontSecondary);

    if(!draw_status(canvas, app, true)) {
        uint8_t count[15] = {0};
        int8_t best[15];
        for(int i = 0; i < 15; i++)
            best[i] = -127;
        for(uint8_t i = 0; i < app->ap_count; i++) {
            uint8_t ch = app->aps[i].channel;
            if(ch < 1 || ch > 14) continue;
            count[ch]++;
            if(app->aps[i].rssi > best[ch]) best[ch] = app->aps[i].rssi;
        }
        uint8_t maxc = 1;
        for(int ch = 1; ch <= 13; ch++)
            if(count[ch] > maxc) maxc = count[ch];

        uint8_t cur = app->chan_cursor;
        if(count[cur]) {
            snprintf(buf, sizeof(buf), "ch%u: %u AP %ddBm", cur, count[cur], best[cur]);
        } else {
            snprintf(buf, sizeof(buf), "ch%u: free", cur);
        }
        canvas_draw_str(canvas, 0, 8, buf);
        snprintf(buf, sizeof(buf), "Rec:%u", recommend_channel(app));
        canvas_draw_str_aligned(canvas, 127, 8, AlignRight, AlignBottom, buf);

        const int bottom = 54, height = 40;
        for(int ch = 1; ch <= 13; ch++) {
            int x = 4 + (ch - 1) * 9;
            int h = count[ch] * height / maxc;
            if(h) {
                canvas_draw_box(canvas, x, bottom - h, 7, h);
            }
            canvas_draw_line(canvas, x, bottom + 1, x + 6, bottom + 1);
            if(ch == cur) canvas_draw_frame(canvas, x - 1, bottom - height - 2, 9, height + 5);
        }
        canvas_draw_str_aligned(canvas, 4 + 3, 64, AlignCenter, AlignBottom, "1");
        canvas_draw_str_aligned(canvas, 4 + 5 * 9 + 3, 64, AlignCenter, AlignBottom, "6");
        canvas_draw_str_aligned(canvas, 4 + 10 * 9 + 3, 64, AlignCenter, AlignBottom, "11");
        canvas_draw_str_aligned(canvas, 4 + 12 * 9 + 3, 64, AlignCenter, AlignBottom, "13");
    }
    furi_mutex_release(app->mutex);
}

static bool chan_input(InputEvent* event, void* context) {
    WaApp* app = context;
    if(!is_short_or_repeat(event)) return false;
    bool consumed = false;
    furi_mutex_acquire(app->mutex, FuriWaitForever);
    if(event->key == InputKeyLeft) {
        if(app->chan_cursor > 1) app->chan_cursor--;
        consumed = true;
    } else if(event->key == InputKeyRight) {
        if(app->chan_cursor < 13) app->chan_cursor++;
        consumed = true;
    }
    furi_mutex_release(app->mutex);
    if(consumed) wa_view_refresh(app->chan_view);
    return consumed;
}

/* ====================== RADAR ====================== */

static uint16_t bssid_angle(const uint8_t bssid[6]) {
    uint32_t h = 2166136261u; /* FNV-1a */
    for(int i = 0; i < 6; i++) {
        h ^= bssid[i];
        h *= 16777619u;
    }
    return h % 360;
}

static void radar_draw(Canvas* canvas, void* model) {
    WaApp* app = model_app(model);
    const int cx = 32, cy = 32, r = 30;
    char buf[32];
    canvas_clear(canvas);
    furi_mutex_acquire(app->mutex, FuriWaitForever);

    canvas_draw_circle(canvas, cx, cy, r);
    canvas_draw_circle(canvas, cx, cy, r * 2 / 3);
    canvas_draw_circle(canvas, cx, cy, r / 3);
    canvas_draw_dot(canvas, cx, cy);

    int32_t a = app->radar_angle;
    canvas_draw_line(canvas, cx, cy, cx + icos(a) * r / 1024, cy + isin(a) * r / 1024);
    canvas_draw_line(
        canvas, cx, cy, cx + icos(a - 6) * (r - 4) / 1024, cy + isin(a - 6) * (r - 4) / 1024);

    const WaAp* swept = NULL;
    int swept_delta = 360;
    if(app->uart_ok && app->esp_connected) {
        for(uint8_t i = 0; i < app->ap_count; i++) {
            const WaAp* ap = &app->aps[i];
            int ang = bssid_angle(ap->bssid);
            int rssi = ap->rssi;
            if(rssi > -30) rssi = -30;
            if(rssi < -95) rssi = -95;
            int dist = 4 + (-30 - rssi) * (r - 6) / 65; /* strong = close to center */
            int px = cx + icos(ang) * dist / 1024;
            int py = cy + isin(ang) * dist / 1024;
            int delta = (a - ang + 360) % 360; /* how long ago the beam passed it */
            if(delta < 45) {
                canvas_draw_box(canvas, px - 1, py - 1, 3, 3);
            } else if(delta < 240) {
                canvas_draw_dot(canvas, px, py);
            }
            if(delta < swept_delta) {
                swept_delta = delta;
                swept = ap;
            }
        }
    }

    /* side panel */
    canvas_set_font(canvas, FontPrimary);
    canvas_draw_str(canvas, 68, 9, "RADAR");
    canvas_set_font(canvas, FontSecondary);
    if(!app->uart_ok) {
        canvas_draw_str(canvas, 68, 22, "USART busy");
    } else if(!app->esp_connected) {
        canvas_draw_str(canvas, 68, 22, "No ESP32");
    } else {
        snprintf(buf, sizeof(buf), "APs: %u", app->ap_count);
        canvas_draw_str(canvas, 68, 21, buf);
        if(app->ap_count) {
            char name[12];
            canvas_draw_str(canvas, 68, 32, "Strongest:");
            ssid_or_hidden(&app->aps[0], name, sizeof(name), 10);
            canvas_draw_str(canvas, 68, 41, name);
        }
        if(swept && swept_delta < 45) {
            char name[12];
            ssid_or_hidden(swept, name, sizeof(name), 10);
            canvas_draw_line(canvas, 66, 44, 127, 44);
            canvas_draw_str(canvas, 68, 53, name);
            snprintf(buf, sizeof(buf), "%ddBm ch%u", swept->rssi, swept->channel);
            canvas_draw_str(canvas, 68, 62, buf);
        }
    }
    furi_mutex_release(app->mutex);
}

/* ===================== TRACKER ===================== */

static int rssi_to_y(int rssi, int top, int bottom) {
    if(rssi < -100) rssi = -100;
    if(rssi > -20) rssi = -20;
    return bottom - (rssi + 100) * (bottom - top) / 80;
}

static void track_draw(Canvas* canvas, void* model) {
    WaApp* app = model_app(model);
    char buf[40];
    canvas_clear(canvas);
    furi_mutex_acquire(app->mutex, FuriWaitForever);

    char name[20];
    ssid_or_hidden(&app->target, name, sizeof(name), 18);
    canvas_set_font(canvas, FontPrimary);
    canvas_draw_str(canvas, 0, 9, name);

    canvas_set_font(canvas, FontSecondary);
    if(!app->uart_ok || !app->esp_connected) {
        canvas_draw_str(canvas, 0, 19, app->uart_ok ? "ESP32 lost..." : "USART busy");
    } else if(app->target_seen) {
        snprintf(
            buf,
            sizeof(buf),
            "%ddBm ch%u %s",
            app->target.rssi,
            app->target.channel,
            wa_auth_str(app->target.auth));
        canvas_draw_str(canvas, 0, 19, buf);
    } else {
        snprintf(buf, sizeof(buf), "LOST  ch%u", app->target.channel);
        canvas_draw_str(canvas, 0, 19, buf);
    }
    canvas_draw_str_aligned(canvas, 127, 19, AlignRight, AlignBottom, app->geiger ? "SND" : "OK:snd");

    /* history graph */
    const int top = 22, bottom = 63;
    canvas_draw_frame(canvas, 0, top - 1, WA_HISTORY + 2, bottom - top + 2);
    for(int lvl = -80; lvl <= -40; lvl += 20) {
        int y = rssi_to_y(lvl, top, bottom);
        for(int x = 2; x < WA_HISTORY; x += 4)
            canvas_draw_dot(canvas, x, y);
    }
    for(uint8_t i = 1; i < app->hist_len; i++) {
        canvas_draw_line(
            canvas,
            i,
            rssi_to_y(app->history[i - 1], top, bottom),
            i + 1,
            rssi_to_y(app->history[i], top, bottom));
    }

    /* strength meter */
    const int mx = 108, mw = 16;
    canvas_draw_frame(canvas, mx, top - 1, mw, bottom - top + 2);
    if(app->target_seen && app->esp_connected) {
        int y = rssi_to_y(app->target.rssi, top, bottom);
        canvas_draw_box(canvas, mx + 2, y, mw - 4, bottom - y);
    }
    furi_mutex_release(app->mutex);
}

static bool track_input(InputEvent* event, void* context) {
    WaApp* app = context;
    if(event->type == InputTypeShort && event->key == InputKeyOk) {
        furi_mutex_acquire(app->mutex, FuriWaitForever);
        app->geiger = !app->geiger;
        furi_mutex_release(app->mutex);
        wa_view_refresh(app->track_view);
        return true;
    }
    return false;
}

/* ============== enter / exit / navigation ============== */

static void enter_full_scan(void* context) {
    WaApp* app = context;
    app->mode = WaModeFullScan;
}

static void list_enter(void* context) {
    WaApp* app = context;
    app->current_view = WaViewList;
    enter_full_scan(app);
}

static void chan_enter(void* context) {
    WaApp* app = context;
    app->current_view = WaViewChannels;
    enter_full_scan(app);
}

static void radar_enter(void* context) {
    WaApp* app = context;
    app->current_view = WaViewRadar;
    enter_full_scan(app);
}

static void track_enter(void* context) {
    WaApp* app = context;
    app->current_view = WaViewTracker;
    app->mode = WaModeTrack;
}

static void any_exit(void* context) {
    WaApp* app = context;
    app->mode = WaModeIdle;
    app->current_view = WaViewMenu;
}

static uint32_t nav_to_menu(void* context) {
    UNUSED(context);
    return WaViewMenu;
}

static uint32_t nav_to_list(void* context) {
    UNUSED(context);
    return WaViewList;
}

static View* wa_view_create(
    WaApp* app,
    WaViewId id,
    ViewDrawCallback draw,
    ViewInputCallback input,
    ViewCallback enter,
    ViewNavigationCallback previous) {
    View* view = view_alloc();
    view_allocate_model(view, ViewModelTypeLockFree, sizeof(WaApp*));
    WaApp** model = view_get_model(view);
    *model = app;
    view_commit_model(view, false);
    view_set_context(view, app);
    view_set_draw_callback(view, draw);
    if(input) view_set_input_callback(view, input);
    view_set_enter_callback(view, enter);
    view_set_exit_callback(view, any_exit);
    view_set_previous_callback(view, previous);
    view_dispatcher_add_view(app->view_dispatcher, id, view);
    return view;
}

void wa_views_alloc(WaApp* app) {
    app->chan_cursor = 6;
    app->list_view =
        wa_view_create(app, WaViewList, list_draw, list_input, list_enter, nav_to_menu);
    app->chan_view =
        wa_view_create(app, WaViewChannels, chan_draw, chan_input, chan_enter, nav_to_menu);
    app->radar_view = wa_view_create(app, WaViewRadar, radar_draw, NULL, radar_enter, nav_to_menu);
    app->track_view =
        wa_view_create(app, WaViewTracker, track_draw, track_input, track_enter, nav_to_list);
}

void wa_views_free(WaApp* app) {
    view_dispatcher_remove_view(app->view_dispatcher, WaViewList);
    view_dispatcher_remove_view(app->view_dispatcher, WaViewChannels);
    view_dispatcher_remove_view(app->view_dispatcher, WaViewRadar);
    view_dispatcher_remove_view(app->view_dispatcher, WaViewTracker);
    view_free(app->list_view);
    view_free(app->chan_view);
    view_free(app->radar_view);
    view_free(app->track_view);
}

/* Called every 20 ms from a timer: radar animation + geiger clicks */
void wa_tick(WaApp* app) {
    WaViewId view = app->current_view;
    if(view == WaViewRadar) {
        app->radar_angle = (app->radar_angle + 6) % 360;
        wa_view_refresh(app->radar_view);
    } else if(view == WaViewTracker) {
        bool click = false;
        furi_mutex_acquire(app->mutex, FuriWaitForever);
        if(app->geiger && app->target_seen && app->esp_connected) {
            /* -30 dBm -> click every 40 ms, -95 dBm -> every ~460 ms */
            int rssi = app->target.rssi;
            int interval = (-rssi - 25) / 3;
            if(interval < 2) interval = 2;
            if(interval > 25) interval = 25;
            if(++app->geiger_ticks >= interval) {
                app->geiger_ticks = 0;
                click = true;
            }
        }
        furi_mutex_release(app->mutex);
        if(click) notification_message(app->notifications, &sequence_geiger_click);
    }
}
