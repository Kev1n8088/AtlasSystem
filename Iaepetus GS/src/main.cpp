#include <E22P.h>
#include <WiFi.h>
#include <DNSServer.h>
#include <WebServer.h>
#include "WebUI.h"

#define NSS_PIN   A0
#define RST_PIN   38
#define BUSY_PIN  39
#define TXEN_PIN  A2
#define RXEN_PIN  A1
#define DIO1_PIN  13

E22P radio(NSS_PIN, RST_PIN, BUSY_PIN, TXEN_PIN, RXEN_PIN, DIO1_PIN);

// ---------------------------------------------------------------------------
// Packet definitions — must match AtlasTracker firmware exactly.
// ---------------------------------------------------------------------------
static constexpr uint8_t PKT_ACK = 0x02;

static constexpr float LAT_MIN   = 24.0f;
static constexpr float LAT_RANGE = 26.0f;
static constexpr float LON_MIN   = -125.0f;
static constexpr float LON_RANGE = 59.0f;
static constexpr float BATT_VMIN = 3.0f;
static constexpr float BATT_VMAX = 5.0f;

static float decodeBatteryVolts(uint8_t battByte)
{
    return BATT_VMIN + ((float)battByte / 255.0f) * (BATT_VMAX - BATT_VMIN);
}

struct __attribute__((packed)) TelemetryPacket {
    uint8_t  uid;
    uint8_t  latLon[5];
    uint16_t altEnc;
    uint8_t  battery;
    uint8_t  pdop;
    uint8_t  flags;
};
static_assert(sizeof(TelemetryPacket) == 11, "TelemetryPacket must be 11 bytes");

struct __attribute__((packed)) AckPacket {
    uint8_t type;
    uint8_t uid;
};

static const char* const STATE_NAMES[] = { "PAD", "LAUNCHED", "LANDED", "UNKNOWN" };

// ---------------------------------------------------------------------------
// Runtime state
// ---------------------------------------------------------------------------
static bool     acksEnabled  = true;
static bool     jsonMode     = false;
static uint32_t centerFreqHz = 433000000UL;

// Accumulates serial input until a newline arrives.
static String cmdBuf = "";

// ---------------------------------------------------------------------------
// WiFi soft-AP + web server
// ---------------------------------------------------------------------------
static constexpr char WIFI_SSID[] = "Iaepetus-GS";
static constexpr char WIFI_PASS[] = "88888888";

// Telemetry snapshot kept for the /data JSON endpoint.
struct WebTelemetry {
    uint8_t  uid;
    uint8_t  state;
    char     stateName[10];
    bool     fix;
    float    lat, lon, alt;
    float    pdop;       // -1 when unavailable
    uint8_t  sats;
    int8_t   rssi, snr;
    uint8_t  batteryRaw;
    float    batteryV;
    uint32_t rxMillis;   // millis() when last packet was decoded
};
static WebTelemetry webTelem   = {};
static bool         webTelemOk = false;
static WebServer    webServer(80);
static DNSServer    dnsServer;

// ---------------------------------------------------------------------------
// JSON output helpers
// ---------------------------------------------------------------------------
static void jsonStatus()
{
    Serial.print(F("{\"type\":\"status\",\"acks\":"));
    Serial.print(acksEnabled ? F("true") : F("false"));
    Serial.print(F(",\"freq\":"));  Serial.print(centerFreqHz);
    Serial.print(F(",\"jsonMode\":true}"));
    Serial.println();
}

// ---------------------------------------------------------------------------
// processCommand() — called when a full newline-terminated command arrives.
//
// GUI commands (sent by the Electron app):
//   j              — toggle JSON output mode
//   p              — ping (returns status JSON)
//   a              — enable ACKs
//   d              — disable ACKs
//   f<hz>          — set center frequency in Hz, e.g. f433500000
//   ?              — status
//   h              — help
// ---------------------------------------------------------------------------

static void processCommand(const String& cmd)
{
    if (cmd.length() == 0) return;
    const char first = (char)tolower(cmd.charAt(0));

    switch (first) {

        case 'a':
            acksEnabled = true;
            if (jsonMode) {
                Serial.println(F("{\"type\":\"ack_status\",\"enabled\":true}"));
            } else {
                Serial.println(F("ACKs ENABLED — tracker held in PAD"));
            }
            break;

        case 'd':
            acksEnabled = false;
            if (jsonMode) {
                Serial.println(F("{\"type\":\"ack_status\",\"enabled\":false}"));
            } else {
                Serial.println(F("ACKs DISABLED — tracker will launch"));
            }
            break;

        case 'j':
            jsonMode = !jsonMode;
            if (jsonMode) {
                jsonStatus();
            } else {
                Serial.println(F("JSON mode OFF"));
            }
            break;

        case 'p':
            if (jsonMode) {
                jsonStatus();  // pong reuses the status envelope
            } else {
                Serial.print(F("PONG acks="));
                Serial.print(acksEnabled ? F("on") : F("off"));
                Serial.print(F(" freq="));
                Serial.println(centerFreqHz);
            }
            break;

        case 'f': {
            const uint32_t freq = (uint32_t)cmd.substring(1).toInt();
            if (freq >= 150000000UL && freq <= 960000000UL) {
                centerFreqHz = freq;
                radio.begin(centerFreqHz, 11, 500.0f, 5, 0x14, -2, 8);
                radio.startReceive();
                if (jsonMode) {
                    Serial.print(F("{\"type\":\"freq_set\",\"freq\":"));
                    Serial.print(centerFreqHz);
                    Serial.println(F("}"));
                } else {
                    Serial.print(F("Freq set: ")); Serial.println(centerFreqHz);
                }
            } else {
                if (jsonMode) {
                    Serial.println(F("{\"type\":\"error\",\"msg\":\"invalid freq\"}"));
                } else {
                    Serial.println(F("Invalid frequency (150–960 MHz)"));
                }
            }
            break;
        }

        case '?':
            if (jsonMode) {
                jsonStatus();
            } else {
                Serial.print(F("acks=")); Serial.print(acksEnabled ? F("on") : F("off"));
                Serial.print(F(" freq=")); Serial.print(centerFreqHz);
                Serial.print(F(" json=")); Serial.println(jsonMode ? F("on") : F("off"));
            }
            break;

        case 'h':
            if (jsonMode) {
                Serial.println(F("{\"type\":\"help\",\"cmds\":\"a=acks on|d=acks off|j=JSON mode|p=ping|f<hz>=set freq|?=status\"}"));
            } else {
                Serial.println(F("a=acks on  d=acks off  j=JSON mode  p=ping  f<hz>=set freq  ?=status"));
            }
            break;

        default:
            break;
    }
}

// ---------------------------------------------------------------------------
// decodeTelemetry()
//
// ACKs BEFORE Serial output to stay within the tracker's 500 ms RX window.
// Outputs JSON when jsonMode is true, otherwise human-readable text.
// ---------------------------------------------------------------------------
static void decodeTelemetry(const uint8_t* buf, uint8_t len, int8_t rssi, int8_t snr)
{
    if (len < sizeof(TelemetryPacket)) {
        if (jsonMode) {
            Serial.print(F("{\"type\":\"error\",\"msg\":\"short packet len="));
            Serial.print(len); Serial.println(F("\"}"));
        } else {
            Serial.print(F("[WARN] Short packet ")); Serial.print(len); Serial.println(F("b"));
        }
        return;
    }

    const TelemetryPacket& pkt = *reinterpret_cast<const TelemetryPacket*>(buf);

    // Send ACK immediately — before any Serial output.
    if (acksEnabled) {
        AckPacket ack = { PKT_ACK, pkt.uid };
        radio.transmit(reinterpret_cast<const uint8_t*>(&ack), sizeof(ack));
        radio.startReceive();
    }

    // Decode
    const uint32_t latEnc  = ((uint32_t)pkt.latLon[0] << 12)
                           | ((uint32_t)pkt.latLon[1] <<  4)
                           | ((pkt.latLon[2] >> 4) & 0x0F);
    const uint32_t lonEnc  = ((uint32_t)(pkt.latLon[2] & 0x0F) << 16)
                           | ((uint32_t)pkt.latLon[3] <<  8)
                           |  pkt.latLon[4];

    const float    lat      = LAT_MIN + (latEnc / 1048575.0f) * LAT_RANGE;
    const float    lon      = LON_MIN + (lonEnc / 1048575.0f) * LON_RANGE;
    const float    altM     = pkt.altEnc * 3.0f;
    const float    batteryV = decodeBatteryVolts(pkt.battery);
    const bool     fixOK    = (pkt.flags >> 5) & 0x01;
    const float    pdop     = (pkt.pdop == 0xFF) ? -1.0f : pkt.pdop / 5.0f;
    const uint8_t  nrSV     =  pkt.flags & 0x1F;
    const uint8_t  stateIdx = (pkt.flags >> 6) & 0x03;

    if (jsonMode) {
        Serial.print(F("{\"type\":\"telemetry\""));
        Serial.print(F(",\"uid\":")); Serial.print(pkt.uid);
        Serial.print(F(",\"state\":")); Serial.print(stateIdx);
        Serial.print(F(",\"stateName\":\"")); Serial.print(STATE_NAMES[stateIdx]); Serial.print('"');
        Serial.print(F(",\"fix\":")); Serial.print(fixOK ? F("true") : F("false"));
        Serial.print(F(",\"lat\":")); Serial.print(lat, 6);
        Serial.print(F(",\"lon\":")); Serial.print(lon, 6);
        Serial.print(F(",\"alt\":")); Serial.print(altM, 0);
        Serial.print(F(",\"pdop\":")); if (pdop < 0) Serial.print(F("null")); else Serial.print(pdop, 1);
        Serial.print(F(",\"sats\":")); Serial.print(nrSV);
        Serial.print(F(",\"rssi\":")); Serial.print(rssi);
        Serial.print(F(",\"snr\":")); Serial.print(snr);
        Serial.print(F(",\"battery\":")); Serial.print(batteryV, 2);
        Serial.print(F(",\"batteryRaw\":")); Serial.print(pkt.battery);
        Serial.print(F(",\"ackSent\":")); Serial.print(acksEnabled ? F("true") : F("false"));
        Serial.println('}');
    } else {
        Serial.print(F("UID="));    Serial.print(pkt.uid);
        Serial.print(F("  State=")); Serial.print(STATE_NAMES[stateIdx]);
        Serial.print(F("  Fix="));   Serial.print(fixOK ? F("YES") : F("NO"));
        Serial.print(F("  SVs="));   Serial.print(nrSV);
        if (pdop >= 0.0f) { Serial.print(F("  PDOP=")); Serial.print(pdop, 1); }
        Serial.print(F("  Lat=")); Serial.print(lat, 6);
        Serial.print(F("  Lon=")); Serial.print(lon, 6);
        Serial.print(F("  Alt=")); Serial.print(altM, 0); Serial.print('m');
        Serial.print(F("  Batt=")); Serial.print(batteryV, 2); Serial.print(F("V"));
        Serial.print(F("  RSSI=")); Serial.print(rssi); Serial.print(F("dBm"));
        Serial.print(F("  SNR="));  Serial.print(snr);  Serial.print(F("dB"));
        if (acksEnabled) Serial.print(F("  [ACK sent]"));
        Serial.println();
    }

    // Update web telemetry snapshot for /data endpoint
    webTelem.uid      = pkt.uid;
    webTelem.state    = stateIdx;
    strncpy(webTelem.stateName, STATE_NAMES[stateIdx], sizeof(webTelem.stateName) - 1);
    webTelem.stateName[sizeof(webTelem.stateName) - 1] = '\0';
    webTelem.fix      = fixOK;
    webTelem.lat      = lat;
    webTelem.lon      = lon;
    webTelem.alt      = altM;
    webTelem.pdop     = pdop;
    webTelem.sats     = nrSV;
    webTelem.rssi     = rssi;
    webTelem.snr      = snr;
    webTelem.batteryRaw = pkt.battery;
    webTelem.batteryV = batteryV;
    webTelem.rxMillis = millis();
    webTelemOk        = true;
}

// ===========================================================================
// Web server handlers
// ===========================================================================

static void handleRoot()
{
    webServer.send_P(200, "text/html", INDEX_HTML);
}

static void handleData()
{
    webServer.sendHeader("Cache-Control", "no-store");
    if (!webTelemOk) {
        webServer.send(200, "application/json", "{\"valid\":false}");
        return;
    }
    // Build pdop field: null when unavailable
    char pdopBuf[10];
    if (webTelem.pdop < 0.0f) {
        strcpy(pdopBuf, "null");
    } else {
        snprintf(pdopBuf, sizeof(pdopBuf), "%.1f", webTelem.pdop);
    }
    char buf[384];
    snprintf(buf, sizeof(buf),
        "{\"valid\":true,\"uid\":%u,\"state\":%u,\"stateName\":\"%s\","
        "\"fix\":%s,\"lat\":%.6f,\"lon\":%.6f,\"alt\":%.1f,"
        "\"pdop\":%s,\"sats\":%u,\"rssi\":%d,\"snr\":%d,"
        "\"battery\":%.2f,\"batteryRaw\":%u,\"freq\":%lu,\"acks\":%s,\"age_ms\":%lu}",
        (unsigned)webTelem.uid,
        (unsigned)webTelem.state,
        webTelem.stateName,
        webTelem.fix ? "true" : "false",
        (double)webTelem.lat,
        (double)webTelem.lon,
        (double)webTelem.alt,
        pdopBuf,
        (unsigned)webTelem.sats,
        (int)webTelem.rssi,
        (int)webTelem.snr,
        (double)webTelem.batteryV,
        (unsigned)webTelem.batteryRaw,
        (unsigned long)centerFreqHz,
        acksEnabled ? "true" : "false",
        (unsigned long)(millis() - webTelem.rxMillis));
    webServer.send(200, "application/json", buf);
}

static void handleAcks()
{
    if (webServer.hasArg("on")) {
        acksEnabled = (webServer.arg("on") == "1");
        // Always emit — GS software needs this regardless of jsonMode.
        Serial.print(F("{\"type\":\"gs_status\",\"acks\":"));
        Serial.print(acksEnabled ? F("true") : F("false"));
        Serial.print(F(",\"freq\":"));
        Serial.print(centerFreqHz);
        Serial.println(F("}"));
    }
    webServer.send(200, "application/json", "{\"ok\":true}");
}


static void handleFreq()
{
    if (webServer.hasArg("hz")) {
        const uint32_t freq = (uint32_t)webServer.arg("hz").toInt();
        if (freq >= 150000000UL && freq <= 960000000UL) {
            centerFreqHz = freq;
            radio.begin(centerFreqHz, 11, 500.0f, 5, 0x14, -2, 8);
            radio.startReceive();
            // Always emit — GS software needs this regardless of jsonMode.
            Serial.print(F("{\"type\":\"gs_status\",\"acks\":"));
            Serial.print(acksEnabled ? F("true") : F("false"));
            Serial.print(F(",\"freq\":"));
            Serial.print(centerFreqHz);
            Serial.println(F("}"));
        }
    }
    webServer.send(200, "application/json", "{\"ok\":true}");
}

// Catch-all: redirect any unknown path back to root (required for captive portal).
static void handleNotFound()
{
    webServer.sendHeader("Location", "/", true);
    webServer.send(302, "text/plain", "");
}

// ===========================================================================
// setup()
// ===========================================================================
void setup()
{
    Serial.begin(115200);
    // while (!Serial);
    // delay(500);

    if (!radio.begin(centerFreqHz, 11, 500.0f, 5, 0x14, -2, 8)) {
        Serial.println(F("Radio init failed"));
        while (true);
    }

    Serial.println(F("Iaepetus GS ready"));
    Serial.println(F("a=acks on  d=acks off  j=JSON mode  p=ping  f<hz>=set freq  ?=status"));

    // WiFi soft-AP and web UI
    WiFi.mode(WIFI_AP);
    WiFi.softAP(WIFI_SSID, WIFI_PASS);
    delay(100);  // allow AP to fully initialise before binding the server
    dnsServer.start(53, "*", WiFi.softAPIP());  // captive portal — all DNS → us
    webServer.on("/",     HTTP_GET, handleRoot);
    webServer.on("/data", HTTP_GET, handleData);
    webServer.on("/acks", HTTP_GET, handleAcks);
    webServer.on("/freq", HTTP_GET, handleFreq);
    webServer.onNotFound(handleNotFound);
    webServer.begin();
    Serial.print(F("Web UI: http://"));
    Serial.print(WiFi.softAPIP());
    Serial.print(F("  (SSID: "));
    Serial.print(WIFI_SSID);
    Serial.println(F(")"));

    radio.startReceive();
}

// ===========================================================================
// loop()
// ===========================================================================
void loop()
{
    // --- Buffered serial command processing (supports multi-char commands) ---
    while (Serial.available()) {
        const char c = (char)Serial.read();
        if (c == '\n' || c == '\r') {
            if (cmdBuf.length() > 0) {
                processCommand(cmdBuf);
                cmdBuf = "";
            }
        } else if (cmdBuf.length() < 32) {
            cmdBuf += c;
        }
    }

    // --- Radio RX ---
    if (radio.available()) {
        uint8_t buf[255];
        int8_t  rssi, snr;
        const uint8_t len = radio.readData(buf, sizeof(buf), &rssi, &snr);
        if (len > 0) {
            decodeTelemetry(buf, len, rssi, snr);
        }
    }

    webServer.handleClient();
    dnsServer.processNextRequest();

    // Periodic status — always JSON so the GS software stays in sync
    // even when settings are changed via the web UI.
    static uint32_t lastStatusMs = 0;
    if (millis() - lastStatusMs >= 5000UL) {
        lastStatusMs = millis();
        Serial.print(F("{\"type\":\"gs_status\",\"acks\":"));
        Serial.print(acksEnabled ? F("true") : F("false"));
        Serial.print(F(",\"freq\":"));
        Serial.print(centerFreqHz);
        Serial.println(F("}"));
    }

    delay(10);
}
