#include <Arduino.h>
#include <Adafruit_NeoPixel.h>
#include <SPI.h>
#include "Constants.h"
#include <E22P.h>
#include "STM32LowPower.h"
#include "GPSHandler.h"
#include "FlashLog.h"
#include <HardwareTimer.h>

// ---------------------------------------------------------------------------
// GPS soft-start configuration
//
// The GPS rail is switched by a P-channel high-side MOSFET whose gate is driven
// from PB5. A hard turn-on browns out the 3V3 rail (measured BOR-level dip), so
// PB5 is PWM-ramped to slew the gate and limit inrush di/dt.
//
// The PWM is produced by a PERSISTENT HardwareTimer on TIM3_CH2 (PB5, AF2),
// created once at startup and held at 100% duty (gate HIGH = FET OFF). Each
// turn-on only sweeps the compare register 100% -> 0%. The timer is never torn
// down or re-attached per cycle, which is what previously caused a brief gate
// glitch (and a ~1.2 V output spike) on the second and later power cycles.
// ---------------------------------------------------------------------------
#define GPS_SOFT_START_ENABLED   1       // 0 = hard turn-on (diagnostic), 1 = PWM ramp

#ifndef GPS_ENABLE_SOFT_RAMP_MS
#define GPS_ENABLE_SOFT_RAMP_MS  30      // total ramp time, ms
#endif
#ifndef GPS_ENABLE_PWM_HZ
#define GPS_ENABLE_PWM_HZ        50000   // PWM carrier; gate RC (470R * 100nF) averages it
#endif

// ---------------------------------------------------------------------------
// Packet protocol
//
// Downlink (tracker → ground): TelemetryPacket (11 bytes)
// Uplink   (ground → tracker): AckPacket        (2 bytes)
// ---------------------------------------------------------------------------

// ACK type byte — only the uplink packet carries an explicit type field.
static constexpr uint8_t PKT_ACK = 0x02;

// Lat/lon continental-US bounding box for 20-bit encoding.
// Lat  24°N – 50°N  (range 26°)  → 26 / 2²⁰ ≈ 2.5 µ° ≈ 2.8 m resolution
// Lon −125°W – −66°W (range 59°) → 59 / 2²⁰ ≈ 5.6 µ° ≈ 4.9 m at 40°N
static constexpr float LAT_MIN   = 24.0f;
static constexpr float LAT_RANGE = 26.0f;   // 24°N to 50°N
static constexpr float LON_MIN   = -125.0f;
static constexpr float LON_RANGE = 59.0f;   // −125°W to −66°W


struct __attribute__((packed)) TelemetryPacket {
    uint8_t  uid;        // [0]    message UID (0–255, wraps)
    uint8_t  latLon[5];  // [1–5]  20-bit lat + 20-bit lon, packed big-endian nibbles
                         //        Byte layout: [lat19:12][lat11:4][lat3:0|lon19:16][lon15:8][lon7:0]
                         //        lat=0 → 24°N, lat=2²⁰−1 → 50°N
                         //        lon=0 → −125°W, lon=2²⁰−1 → −66°W
    uint16_t altEnc;     // [6–7]  altitude / 3 m (little-endian); 0 – 196 605 m (≈ 196 km)
    uint8_t  battery;    // [8]    battery voltage 3.0-5.0 V mapped to 0-255 (see readBatteryByte())
    uint8_t  pdop;       // [9]    PDOP × 5, 0.2 resolution; 0xFF = no fix or PDOP > 51.0
    uint8_t  flags;      // [10]   bits [7:6] = state (0/1/2) | [5] = fix valid | [4:0] = nrSV (0–31)
};  // 11 bytes
static_assert(sizeof(TelemetryPacket) == 11, "TelemetryPacket must be 11 bytes");

struct __attribute__((packed)) AckPacket {
    uint8_t type;   // PKT_ACK  
    uint8_t uid;    // UID of the packet being acknowledged
};  // 2 bytes

// ---------------------------------------------------------------------------
// State machine constants
// ---------------------------------------------------------------------------
static constexpr uint8_t  STATE_PAD        = 0;
static constexpr uint8_t  STATE_LAUNCHED   = 1;
static constexpr uint8_t  STATE_LANDED     = 2;

static constexpr uint8_t  MISSED_ACK_LIMIT = 3;
static constexpr uint32_t LANDED_MIN_MS    = 15UL * 60UL * 1000UL;  // 15 min
static constexpr uint32_t LANDED_MAX_MS    = 30UL * 60UL * 1000UL;  // 30 min
static constexpr float    LANDED_SPEED_MPS = 2.0f;                   // m/s

static const char* stateName(uint8_t state)
{
    switch (state) {
        case STATE_PAD: return "PAD";
        case STATE_LAUNCHED: return "LAUNCHED";
        case STATE_LANDED: return "LANDED";
        default: return "UNKNOWN";
    }
}

static const char* flightReasonName(FlightReason reason)
{
    switch (reason) {
        case FlightReason::MissedAck: return "missed ACK limit reached";
        case FlightReason::AckReceived: return "ACK received";
        case FlightReason::Timeout15Min: return "low-speed timeout after 15 minutes";
        case FlightReason::Timeout30Min: return "30 minute timeout";
        default: return "none";
    }
}

static void reportStateChange(uint8_t state, FlightReason reason)
{
    Serial.print("State: ");
    Serial.print(stateName(state));
    Serial.print(" (reason: ");
    Serial.print(flightReasonName(reason));
    Serial.println(')');
}

// ---------------------------------------------------------------------------
// Hardware objects
// ---------------------------------------------------------------------------
Adafruit_NeoPixel strip(1, NEOPIXEL_PIN, NEO_GRB + NEO_KHZ800);

SPIClass       SPI_1(SPI_MOSI, SPI_MISO, SPI_SCK);
E22P           radio(RADIO_CS, RADIO_RST, RADIO_BSY, RADIO_TXEN, RADIO_RXEN, RADIO_DIO1, SPI_1);
HardwareSerial GPS_SERIAL(GPS_RX, GPS_TX);
GPSHandler     gps(GPS_SERIAL, "COM1");
FlashLog       flightLog;

// Center frequency loaded from flash in setup(); used by reInitPeripherals().
static uint32_t gCenterFreqHz = 433000000UL;

// ---------------------------------------------------------------------------
// State variables  — all preserved across deepSleep (stop mode keeps SRAM)
// ---------------------------------------------------------------------------
static uint8_t  flightState    = STATE_PAD;
static uint8_t  messageUID     = 0;
static uint8_t  missedAcks     = 0;
static uint32_t launchTimeMs   = 0;    // millis() when STATE_LAUNCHED entered
static uint32_t lastLaunchedTx = 0;    // millis() of last TX in LAUNCHED state
static uint32_t lastPadTxMs    = 0;    // millis() of last TX in PAD state (tethered mode)
static PVTData  lastPvt        = {};   // most-recent GPS frame
static uint8_t countsSlow = 0;    // counts consecutive slow transmissions in LAUNCHED state

// Set true just before deepSleep; causes peripheral reinit on the next wake.
static bool justWoke = false;

// ---------------------------------------------------------------------------
// Reset-cause reporting — STM32G4 (RM0440 RCC_CSR)
//
// captureResetCause() latches and clears the flags as the FIRST action in
// setup(); reportResetCause() prints the decoded cause once Serial is up.
// Distinguishes power resets (BOR) from firmware resets (IWDG/WWDG/SOFT),
// NRST-pin noise, and low-power exit faults.
// ---------------------------------------------------------------------------
static uint32_t gLastResetCSR = 0;

static void captureResetCause()
{
    gLastResetCSR = RCC->CSR;          // latch before anything clears it
    __HAL_RCC_CLEAR_RESET_FLAGS();     // RMVF; flags now reflect the next reset
}

static void reportResetCause()
{
    const uint32_t csr = gLastResetCSR;
    Serial.print("Reset cause CSR=0x"); Serial.println(csr, HEX);

    if (csr & RCC_CSR_LPWRRSTF) Serial.println("  - Low-power reset (illegal Stop/Standby entry)");
    if (csr & RCC_CSR_WWDGRSTF) Serial.println("  - Window watchdog reset");
    if (csr & RCC_CSR_IWDGRSTF) Serial.println("  - Independent watchdog reset  <-- firmware hang/timeout");
    if (csr & RCC_CSR_SFTRSTF)  Serial.println("  - Software reset (NVIC_SystemReset)");
    if (csr & RCC_CSR_BORRSTF)  Serial.println("  - BOR / POR reset             <-- rail dipped below BOR level");
    if (csr & RCC_CSR_PINRSTF)  Serial.println("  - NRST pin reset              <-- noise on reset line / external");
    if (csr & RCC_CSR_OBLRSTF)  Serial.println("  - Option-byte loader reset");
    // PINRSTF is set on nearly every reset on some parts; treat BOR/IWDG/SOFT
    // as the discriminating flags and read PINRSTF as meaningful only when it
    // is the sole flag set.
}

// ---------------------------------------------------------------------------
// reInitPeripherals()
//
// Called after every deepSleep (LowPower stop-mode) wake.  The system clock
// is already restored by the LowPower library before returning from
// deepSleep(), but UART and SPI peripherals need to be re-enabled and the
// SX1262 needs a full reinit (hardware reset + recalibration) because its
// SPI clock was gated during stop mode.
// ---------------------------------------------------------------------------
static void reInitPeripherals()
{
    // Re-initialise QSPI flash peripheral (clock was gated during stop mode).
    flightLog.reInit();

    // Full SX1262 reinit: GPIO, SPI, hardware reset, calibration, all config.
    // Power parameter is a placeholder; setTxPower() is called before each TX.
    radio.begin(gCenterFreqHz, 11, 500.0f, 5, 0x14, 1, 8);

    // GPS is intentionally left powered down here: deepSleep() is only ever
    // entered from STATE_LANDED, where GPS stays off and the last known fix
    // is reported instead of polling for a new one.

    // USB serial is intentionally NOT restarted here.  Serial is only active
    // in STATE_PAD; it is started when re-entering PAD and ended on launch.
}

// ---------------------------------------------------------------------------
// GPS_ENABLE control (active-low) — driven directly via STM32 HAL.
//
// GPS_ENABLE stays in output mode for the entire run, so it is configured
// once via raw HAL rather than Arduino's pinMode()/digitalWrite(). This also
// sidesteps a glitch in the Arduino wrapper: pinMode() only touches
// MODER/OTYPER and never writes ODR, so the instant a pin switches to
// OUTPUT it drives whatever was left in ODR — 0 (LOW) post-reset — until the
// next digitalWrite() call catches up. For an active-low enable line that
// means a brief, unintended enable pulse. Here, HAL_GPIO_WritePin() sets the
// level first (safe while the pin is still in its reset/analog state) and
// HAL_GPIO_Init() only then switches it to push-pull output, so the correct
// level is already latched with no glitch.
// ---------------------------------------------------------------------------
static void gpsEnableInit()
{
    __HAL_RCC_GPIOB_CLK_ENABLE();
    HAL_GPIO_WritePin(GPS_ENABLE_PORT, GPS_ENABLE_PIN, GPIO_PIN_SET);  // HIGH = GPS disabled

    GPIO_InitTypeDef cfg = {0};
    cfg.Pin   = GPS_ENABLE_PIN;
    cfg.Mode  = GPIO_MODE_OUTPUT_PP;
    cfg.Pull  = GPIO_NOPULL;
    cfg.Speed = GPIO_SPEED_FREQ_LOW;
    HAL_GPIO_Init(GPS_ENABLE_PORT, &cfg);
}

#if GPS_SOFT_START_ENABLED
// ---------------------------------------------------------------------------
// Persistent soft-start timer on TIM3_CH2 (PB5).
//
// Created ONCE by gpsSoftStartInit() and never freed. Held at 100% duty so the
// gate idles HIGH (P-FET OFF) between power cycles. gpsEnableSoftOn() only
// updates the compare register to sweep duty; gpsEnableHardLow() hands the pin
// back to a static GPIO LOW once the ramp completes (full-on, no timer load).
//
// Why persistent: re-creating the HardwareTimer each cycle re-runs the timer
// init + pin AF-attach sequence, during which the output can momentarily glitch
// LOW before the 100% compare takes effect. With the gate cap charged HIGH from
// the previous OFF state, that glitch briefly enhances the FET and dumps charge
// into the load — the ~1.2 V spike seen only on 2nd+ cycles. Keeping the timer
// alive and pre-loaded at 100% eliminates the re-attach entirely.
// ---------------------------------------------------------------------------
static HardwareTimer* gpsPwmTimer = nullptr;
static const uint32_t GPS_PWM_CHANNEL = 2;   // TIM3_CH2 -> PB5

static void gpsSoftStartInit()
{
    if (gpsPwmTimer) return;   // idempotent

    gpsPwmTimer = new HardwareTimer(TIM3);

    // Configure the channel for PWM on PB5 and PRE-LOAD 100% duty (gate HIGH =
    // FET OFF) BEFORE the output reaches the pin, so the first edge PB5 ever
    // sees from the timer is already the safe full-off level.
    gpsPwmTimer->setPWM(GPS_PWM_CHANNEL, PB5, GPS_ENABLE_PWM_HZ, 100);

    // Let at least one full PWM period elapse so any attach transient settles
    // while duty is still 100% (gate held HIGH), not mid-ramp.
    delayMicroseconds((1000000UL / GPS_ENABLE_PWM_HZ) + 2);

    // The FET is now held OFF by a steady 100%-high PWM. gpsEnableInit() has
    // already established the static GPIO HIGH; the timer now owns the pin and
    // continues to hold it effectively HIGH until the first ramp.
}

// Hand PB5 back to a static, glitch-free push-pull LOW (FET fully ON) after a
// ramp. The timer keeps running in the background at 100% but no longer drives
// the pin, so it is instantly ready to re-take the pin on the next ramp.
static void gpsEnableHardLow()
{
    HAL_GPIO_WritePin(GPS_ENABLE_PORT, GPS_ENABLE_PIN, GPIO_PIN_RESET);  // LOW = enabled
    GPIO_InitTypeDef cfg = {0};
    cfg.Pin   = GPS_ENABLE_PIN;
    cfg.Mode  = GPIO_MODE_OUTPUT_PP;
    cfg.Pull  = GPIO_NOPULL;
    cfg.Speed = GPIO_SPEED_FREQ_LOW;
    HAL_GPIO_Init(GPS_ENABLE_PORT, &cfg);
}

// ---------------------------------------------------------------------------
// gpsEnableSoftOn() — sweep duty 100% -> 0% over GPS_ENABLE_SOFT_RAMP_MS.
//
// Entry assumption: the gate is HIGH (FET OFF), either from the static GPIO
// HIGH set at init or held by the persistent timer's 100% duty. The sweep
// begins AT 100%, matching that level, so the first commanded step produces no
// step change — no glitch. The pin is re-attached to the (already-running)
// timer first, which is safe because the timer is sitting at 100% duty.
// ---------------------------------------------------------------------------
static void gpsEnableSoftOn()
{
    if (!gpsPwmTimer) gpsSoftStartInit();   // safety: ensure timer exists

    // Re-take the pin with the timer. Timer is already at 100% duty (gate HIGH),
    // so this AF re-attach cannot dip the gate.
    gpsPwmTimer->setCaptureCompare(GPS_PWM_CHANNEL, 100, PERCENT_COMPARE_FORMAT);
    gpsPwmTimer->setMode(GPS_PWM_CHANNEL, TIMER_OUTPUT_COMPARE_PWM1, PB5);
    delayMicroseconds((1000000UL / GPS_ENABLE_PWM_HZ) + 2);  // settle at 100%

    const uint32_t steps   = 200;
    const uint32_t perStep = (GPS_ENABLE_SOFT_RAMP_MS * 1000UL) / steps;  // us/step

    for (int i = 0; i <= (int)steps; ++i) {
        const uint32_t dutyPct = 100 - (uint32_t)(i * 100 / (int)steps);  // 100 -> 0
        gpsPwmTimer->setCaptureCompare(GPS_PWM_CHANNEL, dutyPct, PERCENT_COMPARE_FORMAT);
        delayMicroseconds(perStep ? perStep : 1);
    }

    // Ramp complete: gate fully LOW. Hand the pin to static GPIO LOW and restore
    // the timer's compare to 100% so it idles ready (gate HIGH) for next time.
    gpsEnableHardLow();
    gpsPwmTimer->setCaptureCompare(GPS_PWM_CHANNEL, 100, PERCENT_COMPARE_FORMAT);
}
#endif  // GPS_SOFT_START_ENABLED

// Static, glitch-free level set. OFF always uses this; ON uses the soft-start
// ramp when enabled, else a hard drive. No embedded delays — callers own timing.
static inline void gpsEnableSet(bool enabled)
{
#if GPS_SOFT_START_ENABLED
    if (enabled) {
        gpsEnableSoftOn();
        return;
    }
#endif
    HAL_GPIO_WritePin(GPS_ENABLE_PORT, GPS_ENABLE_PIN, enabled ? GPIO_PIN_RESET : GPIO_PIN_SET);
}

// ---------------------------------------------------------------------------
// gpsPowerOn() / gpsPowerOff()
//
// The receiver is only powered while STATE_LAUNCHED is active; PAD and
// LANDED transmit the last known fix instead of drawing GPS power, since the
// GNSS receiver is one of the largest current draws. Each power-on must
// reconfigure the receiver from scratch — settings are not retained across
// a power cycle.
// ---------------------------------------------------------------------------
static void gpsPowerOn()
{
    gpsEnableSet(true);           // soft-start ramp (if enabled) or hard drive
    delay(GPS_POWERUP_DELAY_MS);  // let the rail settle + module POR complete

    // Open UART only AFTER the rail is stable, to avoid backfeeding the module
    // through its IO ESD clamps while its VDD is still rising.
    if (!gps.begin()) {  // begin() opens GPS_SERIAL internally
        Serial.println("GPS init failed");
    }else{
        Serial.println("GPS init succeeded");
    }
    gps.setConstellations(GNSS_GPS | GNSS_GALILEO | GNSS_SBAS | GNSS_BEIDOU | GNSS_GLONASS);
    gps.setDynamics(GPSDynamics::Unlimited);
    gps.setSolutionSelectivity();  // Loose: maximize fix availability
    gps.setNavigationRate(500);  // 2 Hz
}

static void gpsPowerOff()
{
    GPS_SERIAL.end();
    gpsEnableSet(false);
}

// ---------------------------------------------------------------------------
// readBatteryByte()
//
// Reads VDIV (PA9), undoes the onboard 2:1 resistive divider, and maps the
// resulting battery voltage (3.0 V - 5.0 V) onto a single byte (0-255) for
// transmission/logging. Out-of-range voltages are clamped to the nearest end
// of the scale rather than wrapping, so a dead/disconnected battery reads 0
// and an overvoltage condition reads 255 instead of an arbitrary value.
// ---------------------------------------------------------------------------
static constexpr float ADC_VREF       = 3.3f;     // STM32G4 VDDA reference
static constexpr float ADC_MAX_COUNT  = 4095.0f;  // 12-bit resolution (see analogReadResolution() in setup())
static constexpr float BATT_VMIN      = 3.0f;
static constexpr float BATT_VMAX      = 5.0f;

static uint8_t readBatteryByte()
{
    const uint16_t raw        = analogRead(VDIV);
    const float    pinVoltage = (raw / ADC_MAX_COUNT) * ADC_VREF;
    const float    battVoltage = pinVoltage * VDIV_RADIO;  // undo the 2:1 divider

    const float clamped = battVoltage < BATT_VMIN ? BATT_VMIN :
                          battVoltage > BATT_VMAX ? BATT_VMAX :
                          battVoltage;
    const float scaled = (clamped - BATT_VMIN) / (BATT_VMAX - BATT_VMIN) * 255.0f;
    return static_cast<uint8_t>(scaled + 0.5f);
}

// ---------------------------------------------------------------------------
// transmitTelemetry()
//
// Sets TX power, builds a TelemetryPacket from lastPvt, and transmits it.
// Returns true on TX_DONE acknowledgement from the SX1262.
// ---------------------------------------------------------------------------
static bool transmitTelemetry(int8_t dbm)
{
    radio.setTxPower(dbm);

    Serial.printf("Transmitting telemetry (UID=%u, State=%u, MissedAcks=%u, PDOP=%.1f, SV=%u)... ",
                  messageUID, flightState, missedAcks,
                  lastPvt.valid ? lastPvt.pdop / 5.0f : -1.0f,
                  lastPvt.valid ? lastPvt.nrSV : 0);

    TelemetryPacket pkt = {};   // zero-init
    pkt.uid     = messageUID;
    pkt.battery = readBatteryByte();

    // --- Lat/lon/alt: always encode last known position regardless of fix status ---
    {
        const float lat = lastPvt.latitude  < LAT_MIN             ? LAT_MIN             :
                          lastPvt.latitude  > LAT_MIN + LAT_RANGE ? LAT_MIN + LAT_RANGE :
                          lastPvt.latitude;
        const float lon = lastPvt.longitude < LON_MIN             ? LON_MIN             :
                          lastPvt.longitude > LON_MIN + LON_RANGE ? LON_MIN + LON_RANGE :
                          lastPvt.longitude;

        const uint32_t latEnc = static_cast<uint32_t>((lat - LAT_MIN) / LAT_RANGE * 1048575.0f + 0.5f);
        const uint32_t lonEnc = static_cast<uint32_t>((lon - LON_MIN) / LON_RANGE * 1048575.0f + 0.5f);

        pkt.latLon[0] =  (latEnc >> 12) & 0xFF;
        pkt.latLon[1] =  (latEnc >>  4) & 0xFF;
        pkt.latLon[2] = ((latEnc & 0x0F) << 4) | ((lonEnc >> 16) & 0x0F);
        pkt.latLon[3] =  (lonEnc >>  8) & 0xFF;
        pkt.latLon[4] =   lonEnc        & 0xFF;

        const int32_t altDiv = static_cast<int32_t>(lastPvt.height) / 3;
        pkt.altEnc = static_cast<uint16_t>(altDiv < 0 ? 0 : (altDiv > 65535 ? 65535 : altDiv));
    }

    // --- Fix-status fields accurately reflect the current fix ---
    if (lastPvt.valid) {
        const float    pdopVal = lastPvt.pdop < 0.0f ? 0.0f : lastPvt.pdop;
        const uint32_t pdopEnc = static_cast<uint32_t>(pdopVal * 5.0f + 0.5f);
        pkt.pdop = static_cast<uint8_t>(pdopEnc > 254 ? 254 : pdopEnc);  // 0xFF reserved for no-fix

        const uint8_t sv = lastPvt.nrSV > 31 ? 31 : static_cast<uint8_t>(lastPvt.nrSV);
        pkt.flags = static_cast<uint8_t>(((flightState & 0x03) << 6) | (1u << 5) | sv);
    } else {
        pkt.pdop  = 0xFF;                                                  // sentinel: no fix
        pkt.flags = static_cast<uint8_t>((flightState & 0x03) << 6);      // fix bit clear, sv = 0
    }

    return radio.transmit(reinterpret_cast<const uint8_t*>(&pkt), sizeof(pkt));
}

// ---------------------------------------------------------------------------
// waitForAck()
//
// Opens a continuous-RX window for RX_WINDOW_MS milliseconds and returns
// true if an AckPacket for the current messageUID is received.
// The radio is left in continuous-RX on exit (transitions to standby at the
// start of the next transmitTelemetry() via setTxPower()).
// ---------------------------------------------------------------------------
static bool waitForAck()
{
    radio.startReceive();
    const uint32_t t0 = millis();
    while (millis() - t0 < RX_WINDOW_MS) {
        if (radio.available()) {
            uint8_t buf[sizeof(AckPacket)];
            const uint8_t len = radio.readData(buf, sizeof(buf));
            if (len >= 2 && buf[0] == PKT_ACK && buf[1] == messageUID) {
                return true;
            }
            // Wrong type or wrong UID — keep listening (chip stays in RX)
        }
    }
    return false;
}

// ---------------------------------------------------------------------------
// txCycle()
//
// Executes one transmit + ACK-window cycle at the given power.
// Updates missedAcks, increments messageUID.
// Returns true if an ACK was received.
// ---------------------------------------------------------------------------
static bool txCycle(int8_t dbm)
{
    transmitTelemetry(dbm);
    const bool acked = waitForAck();
    missedAcks = acked ? 0 : (missedAcks < 255 ? missedAcks + 1 : 255);
    ++messageUID;   // uint8_t wraps naturally at 256 → 0
    return acked;
}
//#define GPS_SOFTSTART_BENCH 

// ===========================================================================
// setup()
// ===========================================================================
void setup()
{
    captureResetCause();   // MUST be first: latch+clear flags before anything else

    Serial.begin(115200);

    analogReadResolution(12);  // full ADC width for VDIV battery reading

    delay(1000);

    gpsEnableInit();        // GPS powered down (active low) until STATE_LAUNCHED
#if GPS_SOFT_START_ENABLED
    gpsSoftStartInit();     // create the persistent PWM timer, held at 100% (FET OFF)
#endif

    const uint32_t t = millis();
    while (!Serial && millis() - t < 30000);

    // Report what caused the previous reset (BOR => rail dip, IWDG => firmware
    // timeout, PIN-only => NRST noise, etc.).
    reportResetCause();

#ifdef GPS_SOFTSTART_BENCH
    // ===== OPTIONAL BENCH TEST — define GPS_SOFTSTART_BENCH to enable =====
    // Confirms that GPS configuration (constellations + dynamics) actually
    // survives a real power cycle: power on + configure (each GPSHandler
    // setter persists to the receiver's Boot config file via saveConfig(),
    // "eccf,Current,Boot" — see GPSHandler.cpp), power off, power back on
    // WITHOUT reapplying any config, then poll the receiver's live config and
    // print it so the saved values can be read back and compared against what
    // was requested below. Bounded (no infinite loop) so the firmware still
    // boots into normal operation afterward.
    {
        Serial.println("GPS config persistence bench: power on + configure");
        gpsPowerOn();   // begin() + setConstellations/setDynamics/setSolutionSelectivity/setNavigationRate
        Serial.println("  requested: constellations=GPS+GALILEO+SBAS, dynamics=Unlimited, selectivity=Loose");

        Serial.println("Power off");
        gpsPowerOff();
        delay(2000);   // let the rail fully discharge before re-applying power

        Serial.println("Power on again (config NOT reapplied this time)");
        gpsEnableSet(true);
        delay(GPS_POWERUP_DELAY_MS);
        if (!gps.begin()) {  // re-opens UART/command mode only; sends no config
            Serial.println("GPS init failed");
        }

        char reply[160];
        if (gps.queryConfig("getSignalTracking", reply, sizeof(reply))) {
            Serial.print("  readback constellations: "); Serial.println(reply);
        } else {
            Serial.println("  getSignalTracking: no reply");
        }
        if (gps.queryConfig("getReceiverDynamics", reply, sizeof(reply))) {
            Serial.print("  readback dynamics: "); Serial.println(reply);
        } else {
            Serial.println("  getReceiverDynamics: no reply");
        }
        if (gps.queryConfig("getSolutionSelectivity", reply, sizeof(reply))) {
            Serial.print("  readback selectivity: "); Serial.println(reply);
        } else {
            Serial.println("  getSolutionSelectivity: no reply");
        }

        gpsPowerOff();  // leave GPS powered down, matching normal pre-flight state
        Serial.println("GPS config persistence bench complete");
    }
    // ===== END BENCH TEST =====
#endif

    LowPower.begin();

    if (!flightLog.begin()) {
        Serial.println("WARNING: Flash init failed — logging disabled");
    }
    gCenterFreqHz = flightLog.getCenterFreq();
    Serial.print("Center freq: "); Serial.print(gCenterFreqHz); Serial.println(" Hz");
    Serial.println("Serial: L=list  D<n>=dump flight  F<hz>=set freq  X=delete all");

    if (!radio.begin(gCenterFreqHz, 11, 500.0f, 5, 0x14, 6, 8)) {
        Serial.println("Radio init failed");
        while (true);
    }

    Serial.println("AtlasTracker ready  state=PAD");
}

// ===========================================================================
// loop()
// ===========================================================================
void loop()
{
    // -----------------------------------------------------------------------
    // Post-deepSleep peripheral re-initialisation.
    // justWoke is set to true in RAM just before deepSleep(); because stop
    // mode preserves SRAM the flag survives and is seen on the first loop()
    // iteration after waking.  Only reached in field mode (no USB tether),
    // since the tether path never calls deepSleep().
    // -----------------------------------------------------------------------
    if (justWoke) {
        justWoke = false;
        reInitPeripherals();
    }

    // -----------------------------------------------------------------------
    // STATE 0 — Pad idle
    //
    // Transmit every PAD_RATE_MS at PAD_DBM.  After each TX wait RX_WINDOW_MS
    // for an ACK.  Three consecutive missed ACKs → LAUNCHED.
    // Uses millis-based pacing (no deep sleep) so the USB serial link remains
    // accessible at all times for configuration and data download.
    // -----------------------------------------------------------------------
    if (flightState == STATE_PAD) {
        // Process any pending serial commands (flight list / data dump / freq change).
        flightLog.handleSerial(Serial);
        {
            uint32_t newHz;
            if (flightLog.consumeFreqChange(newHz)) {
                gCenterFreqHz = newHz;
                radio.begin(gCenterFreqHz, 11, 500.0f, 5, 0x14, PAD_DBM, 8);
                radio.startReceive();
                Serial.print("Radio restarted on "); Serial.print(gCenterFreqHz); Serial.println(" Hz");
            }
        }

        if (millis() - lastPadTxMs < PAD_RATE_MS) {
            return;
        }
        lastPadTxMs = millis();

        // GPS is powered down in this state; transmit the last known fix.
        const bool acked = txCycle(PAD_DBM);

        if (!acked && missedAcks >= MISSED_ACK_LIMIT) {
            // Block launch while a USB serial connection is open.  The check
            // reflects the live connection state (not latched), so disconnecting
            // the host allows the next PAD cycle to proceed normally.
            if (Serial) {
                Serial.println("Launch inhibited: disconnect USB serial to arm");
                missedAcks = 0;
                return;
            }
            flightState    = STATE_LAUNCHED;
            launchTimeMs   = millis();
            lastLaunchedTx = millis() - LAUNCHED_RATE_MS;  // TX immediately on entry
            missedAcks     = 0;
            reportStateChange(STATE_LAUNCHED, FlightReason::MissedAck);
            Serial.end();  // USB not needed outside PAD; must be closed before deepSleep

            gpsPowerOn();  // power up now so satellite acquisition starts as early as possible

            // Erase a flash slot (~600 ms) and open the new flight record.
            flightLog.beginFlight();
            flightLog.logStateChange(STATE_LAUNCHED, STATE_PAD,
                                     FlightReason::MissedAck, lastPvt, readBatteryByte());

            gps.flush();  // discard any stale GPS frames accumulated during the long flash erase
        }
        return;
    }

    // -----------------------------------------------------------------------
    // STATE 1 — Launched
    //
    // Continuous GPS polling.  Transmit every LAUNCHED_RATE_MS at LAUNCHED_DBM.
    // ACK received           → STATE_PAD  (ground station has contact again)
    // Landed condition met   → STATE_LANDED
    // No deepSleep in this state.
    // -----------------------------------------------------------------------
    if (flightState == STATE_LAUNCHED) {
        // Drain UART and parse any complete SBF frames.
        gps.update();

        // Evaluate landing conditions whenever a new PVT frame arrives.
        PVTData pvt;
        if (gps.getPVT(pvt)) {
            lastPvt = pvt;
            // Log every PVT frame to flash regardless of fix validity.
            flightLog.logGPS(pvt, flightState, readBatteryByte());

            if (pvt.valid) {
                const uint32_t elapsed = millis() - launchTimeMs;
                const float speed2 = pvt.vn * pvt.vn
                                   + pvt.ve * pvt.ve
                                   + pvt.vu * pvt.vu;
                const bool slow = speed2 < (LANDED_SPEED_MPS * LANDED_SPEED_MPS);
                if (slow) {
                    ++countsSlow;
                } else {
                    countsSlow = 0;
                }
                
                // Either: Vehicle is stopped and low, GPS fixed, and > min landed time has elapsed
                // Or: Maximum landed time has elapsed and GPS is fixed
                if ((elapsed >= LANDED_MIN_MS && countsSlow >= LANDED_SLOW_COUNT && pvt.height < LANDED_ALTITUDE_M && static_cast<uint8_t>(pvt.fixType) != 0) || (elapsed >= LANDED_MAX_MS && static_cast<uint8_t>(pvt.fixType) != 0)) {
                    const FlightReason r = (elapsed >= LANDED_MAX_MS)
                                           ? FlightReason::Timeout30Min
                                           : FlightReason::Timeout15Min;
                    flightLog.logStateChange(STATE_LANDED, STATE_LAUNCHED, r, pvt, readBatteryByte());
                    flightLog.endFlight();
                    gpsPowerOff();  // landed: stop polling GPS, report the last known fix
                    flightState = STATE_LANDED;
                    missedAcks  = 0;
                    reportStateChange(STATE_LANDED, r);
                    return;
                }
            }
        }

        // Periodic transmit.
        if (millis() - lastLaunchedTx >= LAUNCHED_RATE_MS) {
            lastLaunchedTx = millis();
            const bool acked = txCycle(LAUNCHED_DBM);
            if (acked) {
                flightLog.logStateChange(STATE_PAD, STATE_LAUNCHED,
                                         FlightReason::AckReceived, lastPvt, readBatteryByte());
                flightLog.endFlight();
                gpsPowerOff();  // back in contact with ground; GPS only runs while LAUNCHED
                flightState = STATE_PAD;
                missedAcks  = 0;
                Serial.begin(115200);
                reportStateChange(STATE_PAD, FlightReason::AckReceived);
                // Peripherals are still live — no reinit needed for first pad cycle.
            }
        }
        return;
    }

    // -----------------------------------------------------------------------
    // STATE 2 — Landed
    //
    // Transmit every LANDED_RATE_MS at LANDED_DBM; listen for ACKs 
    // Uses deepSleep between transmissions to conserve power.
    // -----------------------------------------------------------------------
    if (flightState == STATE_LANDED) {
        // Process any pending serial commands (flight list / data dump / freq change).
        flightLog.handleSerial(Serial);
        {
            uint32_t newHz;
            if (flightLog.consumeFreqChange(newHz)) {
                gCenterFreqHz = newHz;
                radio.begin(gCenterFreqHz, 11, 500.0f, 5, 0x14, LANDED_DBM, 8);
                radio.startReceive();
                Serial.print("Radio restarted on "); Serial.print(gCenterFreqHz); Serial.println(" Hz");
            }
        }

        // GPS is powered down in this state; transmit the last known fix.
        const bool acked  = txCycle(LANDED_DBM);
        if (acked) {
            flightState = STATE_PAD;
            missedAcks  = 0;
            Serial.begin(115200);
            reportStateChange(STATE_PAD, FlightReason::AckReceived);
            return;  // re-enter loop in PAD state (no sleep)
        }

        // Shut down peripherals before entering MCU stop mode (GPS already off).

        radio.sleep();

        flightLog.powerDown();

        // LowPower_stop() does not call HAL_SuspendTick(), so an active SysTick
        // (or DBGMCU_CR.DBG_STOP=1 set by an SWD programmer) wakes WFI in ~1 ms
        // instead of 30 s. Suspend here; SystemClock_ConfigFromStop() (overridden
        // in clock_config.c) calls HAL_ResumeTick() before control returns so
        // HAL_Delay(10) inside LowPower_stop() still works.
        HAL_SuspendTick();

        justWoke = true;
        LowPower.deepSleep(LANDED_RATE_MS);
        // Execution resumes here after the RTC alarm fires.
        return;
    }
}