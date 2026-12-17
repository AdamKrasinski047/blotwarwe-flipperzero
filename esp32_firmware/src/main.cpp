/*
 * WiFi Analyzer - ESP32-S2 side
 *
 * Runs on the official Flipper Zero WiFi Dev Board and talks to the Flipper
 * over UART0 (115200 8N1). The ESP32 performs *passive* WiFi scans only
 * (it just listens for beacons, it never transmits probe requests or any
 * other frames) and reports the results as simple ASCII lines.
 *
 * Protocol (one command / record per line, '\n' terminated):
 *
 *   Flipper -> ESP32
 *     PING                     -> PONG,WIFIAN,<version>
 *     INFO                     -> INFO,<chip>,<mac>
 *     SCAN [channel] [ms]      -> passive scan; channel 0 = all channels,
 *                                 ms = dwell time per channel (default 120)
 *
 *   ESP32 -> Flipper
 *     READY,WIFIAN,<version>   sent once after boot
 *     BEGIN,<count>
 *     AP,<rssi>,<channel>,<auth>,<bssid>,<ssid>    (ssid is the rest of line)
 *     END,<duration_ms>
 *     ERR,<reason>
 */

#include <Arduino.h>
#include <WiFi.h>

#define FW_VERSION "1.0"
#define CMD_MAX_LEN 64

static char cmd_buf[CMD_MAX_LEN];
static size_t cmd_len = 0;

// SSIDs may contain any bytes. Keep only printable ASCII so the line based
// protocol on the Flipper side can never be confused.
static void sanitize_ssid(const String& in, char* out, size_t out_size) {
    size_t j = 0;
    for(size_t i = 0; i < in.length() && j + 1 < out_size; i++) {
        char c = in[i];
        out[j++] = (c >= 0x20 && c < 0x7F) ? c : '?';
    }
    out[j] = '\0';
}

static void do_scan(uint8_t channel, uint32_t ms_per_channel) {
    if(channel > 14) channel = 0;
    if(ms_per_channel < 50) ms_per_channel = 50;
    if(ms_per_channel > 1000) ms_per_channel = 1000;

    uint32_t started = millis();
    // async=false, show_hidden=true, passive=true
    int16_t n = WiFi.scanNetworks(false, true, true, ms_per_channel, channel);
    if(n < 0) {
        Serial.printf("ERR,scan_failed_%d\n", n);
        WiFi.scanDelete();
        return;
    }

    Serial.printf("BEGIN,%d\n", n);
    char ssid[33];
    for(int16_t i = 0; i < n; i++) {
        sanitize_ssid(WiFi.SSID(i), ssid, sizeof(ssid));
        const uint8_t* b = WiFi.BSSID(i);
        Serial.printf(
            "AP,%d,%d,%d,%02X:%02X:%02X:%02X:%02X:%02X,%s\n",
            (int)WiFi.RSSI(i),
            (int)WiFi.channel(i),
            (int)WiFi.encryptionType(i),
            b[0], b[1], b[2], b[3], b[4], b[5],
            ssid);
    }
    Serial.printf("END,%lu\n", (unsigned long)(millis() - started));
    WiFi.scanDelete();
}

static void handle_command(char* cmd) {
    if(strcmp(cmd, "PING") == 0) {
        Serial.println("PONG,WIFIAN," FW_VERSION);
    } else if(strcmp(cmd, "INFO") == 0) {
        Serial.printf("INFO,%s,%s\n", ESP.getChipModel(), WiFi.macAddress().c_str());
    } else if(strncmp(cmd, "SCAN", 4) == 0) {
        unsigned int channel = 0, ms = 120;
        sscanf(cmd + 4, "%u %u", &channel, &ms);
        do_scan((uint8_t)channel, ms);
    } else if(cmd[0] != '\0') {
        Serial.println("ERR,unknown_command");
    }
}

void setup() {
    Serial.setRxBufferSize(512);
    Serial.begin(115200);

    WiFi.mode(WIFI_STA);
    WiFi.disconnect();
    delay(100);

    Serial.println();
    Serial.println("READY,WIFIAN," FW_VERSION);
}

void loop() {
    while(Serial.available()) {
        char c = (char)Serial.read();
        if(c == '\r') continue;
        if(c == '\n') {
            cmd_buf[cmd_len] = '\0';
            handle_command(cmd_buf);
            cmd_len = 0;
        } else if(cmd_len + 1 < CMD_MAX_LEN) {
            cmd_buf[cmd_len++] = c;
        } else {
            cmd_len = 0; // overflow, drop the line
        }
    }
    delay(1);
}
