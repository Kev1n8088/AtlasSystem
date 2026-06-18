#ifndef GPS_HANDLER_H
#define GPS_HANDLER_H

#include <Arduino.h>
#include "Constants.h"

// ---------------------------------------------------------------------------
// Constellation enable bitmask flags
// ---------------------------------------------------------------------------
enum : uint8_t {
    GNSS_GPS     = (1 << 0),
    GNSS_GLONASS = (1 << 1),
    GNSS_GALILEO = (1 << 2),
    GNSS_BEIDOU  = (1 << 3),
    GNSS_SBAS    = (1 << 4),
    GNSS_QZSS    = (1 << 5),
};

// ---------------------------------------------------------------------------
// Receiver dynamics model — maps to the mosaic-G5 setReceiverDynamics Motion
// argument (Level is chosen internally per entry; see GPSHandler.cpp).
// Note: the firmware has no "Airborne" or "Ship" Motion value — Unlimited is
// the documented choice for unconstrained dynamics such as rocket flight.
// ---------------------------------------------------------------------------
enum class GPSDynamics : uint8_t {
    Quasistatic,  // Completely static / survey
    Pedestrian,   // Slow walking
    Automotive,   // Ground vehicle
    UAV,          // Unmanned aerial vehicle / drone
    Unlimited,    // Unconstrained motion — rocket flight (boost, freefall, chute shock)
};

// ---------------------------------------------------------------------------
// Solution / fix type (Mode byte bits[0:3] of PVTGeodetic, SBF block 4007)
// ---------------------------------------------------------------------------
enum class FixType : uint8_t {
    None       = 0,   // No valid solution
    Standalone = 1,   // Standalone (no corrections)
    DGNSS      = 2,   // Differential GNSS
    FixedPos   = 3,   // Fixed / known survey position
    RTK_Fixed  = 4,   // RTK integer ambiguities fixed (highest accuracy)
    RTK_Float  = 5,   // RTK float ambiguities
    SBAS       = 6,   // SBAS (e.g. WAAS / EGNOS) aided
    MovingBase = 7,   // Moving baseline
    PPP        = 8,   // Precise Point Positioning
};

// ---------------------------------------------------------------------------
// Parsed PVTGeodetic data (SBF block 4007) + DOP data (SBF block 4001)
// ---------------------------------------------------------------------------
struct PVTData {
    double   tow;          // GPS time of week [s]
    uint16_t wnc;          // Continuous GPS week number
    uint8_t  pvtMode;      // Raw Mode byte (bits 0-3 = solution type, bit 7 = 2D)
    uint8_t  error;        // Error code  (0 = no error)
    double   latitude;     // Geodetic latitude  [deg]
    double   longitude;    // Geodetic longitude [deg]
    double   height;       // Height above ellipsoid [m]
    float    undulation;   // Geoid undulation [m]
    float    vn;           // North velocity [m/s]
    float    ve;           // East velocity  [m/s]
    float    vu;           // Up velocity    [m/s]
    float    cog;          // Course over ground [deg] (0–360)
    uint8_t  nrSV;         // Number of satellites contributing to solution
    // --- Decoded from Mode byte ---
    FixType  fixType;      // Solution type  (None / Standalone / DGNSS / RTK…)
    bool     is2D;         // True when the solution is height-constrained (2D)
    // --- From DOP block (SBF 4001), –1 until first DOP frame received ---
    float    pdop;         // Position dilution of precision
    float    hdop;         // Horizontal dilution of precision
    bool     valid;        // True when data is fresh and error-free
};

// ---------------------------------------------------------------------------
// GPSHandler
//
// Wraps SEPTENTRIO_GNSS to configure and poll a mosaic-G5 via UART.
// Typical usage:
//   HardwareSerial gpsSerial(GPS_RX, GPS_TX);
//   GPSHandler gps(gpsSerial, "COM1");
//   gps.begin();
//   gps.setConstellations(GNSS_GPS | GNSS_GALILEO | GNSS_BEIDOU);
//   gps.setDynamics(GPSDynamics::Unlimited);
//   gps.setNavigationRate(100); // 10 Hz
//
//   // in loop():
//   gps.update();
//   PVTData pvt;
//   if (gps.getPVT(pvt)) { /* use pvt */ }
// ---------------------------------------------------------------------------
class GPSHandler {
public:
    // portName: Septentrio receiver port label wired to this UART (e.g. "COM1")
    GPSHandler(HardwareSerial &serial, const char *portName = "COM1");

    // Initialises UART, forces command mode, configures SBF output.
    // Returns false if the receiver does not acknowledge.
    bool begin(uint32_t baudRate = GPS_BAUD_RATE);

    // Enable/disable constellations using GNSS_* bitmask flags.
    // Persists to the Boot config file (see saveConfig()) on success.
    bool setConstellations(uint8_t constellationMask);

    // Set PVT output interval in milliseconds.
    // Supported: 10, 20, 40, 50, 100, 200, 400, 500, 1000, 2000, 5000, 10000.
    // Nearest supported value >= intervalMs is selected.
    // Persists to the Boot config file (see saveConfig()) on success.
    bool setNavigationRate(uint16_t intervalMs);

    // Set receiver dynamics model for the navigation filter.
    // Persists to the Boot config file (see saveConfig()) on success.
    bool setDynamics(GPSDynamics dynamics);

    // Relax the PVT engine's solution selectivity to Loose, improving fix
    // availability in challenging RF environments at the cost of slightly
    // noisier output (vs. the Medium/Strict defaults).
    // Persists to the Boot config file (see saveConfig()) on success.
    bool setSolutionSelectivity();

    // Copies the receiver's Current config file to Boot (mosaic-G5
    // exeCopyConfigFile, "eccf, Current, Boot") so it survives a power cycle.
    // Called automatically by setConstellations()/setDynamics()/
    // setNavigationRate()/setSolutionSelectivity(); exposed for diagnostics.
    bool saveConfig();

    // Sends an ASCII query command (e.g. "getSignalTracking",
    // "getReceiverDynamics") and captures the printable text of the
    // receiver's reply into 'out'. Concurrent SBF binary frames may be
    // interleaved on this port; non-printable bytes are dropped on a
    // best-effort basis. Diagnostics/bench use only — not used in flight.
    bool queryConfig(const char *cmd, char *out, size_t outCap, uint16_t maxWaitMs = 2000);

    // Process incoming bytes from the GPS UART.  Call from main loop().
    void update();

    // Fills pvt with the latest parsed frame and returns true.
    // Returns false if no new frame has arrived since the last call.
    // Returns true even for a no-fix epoch (check pvt.valid) so callers can
    // still log a heartbeat; position/velocity fields are stale in that case.
    bool getPVT(PVTData &pvt);

    // True when the last valid PVT solution has a non-zero solution type.
    bool hasFix() const;

    // Discard all buffered UART bytes and reset the SBF frame parser.
    // Call after a sleep period before resuming update() so stale frames
    // accumulated during sleep are not parsed as fresh data.
    void flush();

private:
    HardwareSerial  &_serial;
    char             _portName[8];
    PVTData          _pvtData;
    bool             _newDataReady;

    // -----------------------------------------------------------------------
    // SBF frame parser – fixed member buffer, zero heap allocation.
    // Completely replaces the library's checkNewByte / SBFBuffer which leaks
    // one heap allocation (≈88 bytes) per frame and causes heap exhaustion.
    // -----------------------------------------------------------------------
    enum class SbfState : uint8_t { SYNC1, SYNC2, HEADER, DATA };
    static constexpr uint16_t SBF_BUF_CAP = 256;  // ≥ largest PVTGeodetic rev
    SbfState _sbfState;
    uint8_t  _sbfBuf[SBF_BUF_CAP];
    uint16_t _sbfOffset;
    uint16_t _sbfMsgSize;
    uint16_t _sbfBlockId;       // block ID of the frame currently being collected
    uint32_t _sbfFrameStartMs;  // millis() when DATA state was entered

    void        _parsePVT();
    void        _parseDOP();
    bool        _sendCommand(const char *cmd, uint16_t maxWaitMs = 3000);
    const char *_rateToString(uint16_t intervalMs) const;
};

#endif // GPS_HANDLER_H
