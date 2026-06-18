#pragma once
#include <Arduino.h>
#include "GPSHandler.h"

// ---------------------------------------------------------------------------
// FlashLog — QSPI NOR flash flight recorder for AtlasTracker
//
// Flash layout (16 MB, W25Q128-compatible):
//
//   [ 0x000000 – 0x000FFF ]  Config sector (4 KB)
//   [ 0x001000 – 0x001FFF ]  TOC sector    (4 KB, up to 63 entries × 64 B)
//   [ 0x002000 – 0x003FFF ]  Reserved      (8 KB)
//   [ 0x010000 – 0x04FFFF ]  Flight slot 0 (256 KB = 4 × 64 KB blocks)
//   [ 0x050000 – 0x08FFFF ]  Flight slot 1
//   ...  (63 slots total, slots 0–62)
//
// Each slot holds up to 4096 × 64-byte records ≥ 3600 needed for 30 min @ 2 Hz.
//
// Config and TOC are in the first 64 KB block; their sector is erased when
// updated. Flight slots are erased with 4 × 64 KB Block-Erase commands when
// a new flight starts (~600 ms).
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
// On-flash structures (all little-endian, packed)
// ---------------------------------------------------------------------------

static constexpr uint32_t FLASH_MAGIC_CONFIG = 0x41544C53UL;  // "ATLS"
static constexpr uint32_t FLASH_MAGIC_FLIGHT = 0x464C5448UL;  // "FLTH"

// Transition-reason codes stored in state-change records
enum class FlightReason : uint8_t {
    None         = 0,
    MissedAck    = 1,   // PAD → LAUNCHED: 3 missed ACKs
    AckReceived  = 2,   // LAUNCHED → PAD: ACK received in flight
    Timeout15Min = 3,   // LAUNCHED → LANDED: 15 min elapsed + speed < 2 m/s
    Timeout30Min = 4,   // LAUNCHED → LANDED: 30 min hard timeout
};

// ECC check/correct result (stored as a number in the CSV 'ecc' column)
enum class EccStatus : uint8_t {
    Ok        = 0,  // ECC valid — no errors detected
    Corrected = 1,  // Single-bit error detected and corrected
    Failed    = 2,  // Uncorrectable error (double-bit or burst)
};

// Record type tag
enum class RecordType : uint8_t {
    GPS         = 0x01,   // one PVT frame
    StateChange = 0x02,   // flight state transition
};

// 64-byte log record (fixed size for simple indexed access)
struct __attribute__((packed)) FlightRecord {
    uint8_t  type;          // RecordType
    uint8_t  flightState;   // FlightState at time of record
    uint8_t  reason;        // FlightReason (for StateChange records)
    uint8_t  fixValid;      // GPS fix valid (0/1)
    uint32_t millisStamp;   // millis() since boot
    double   tow;           // GPS time of week [s]
    double   latitude;      // [deg]
    double   longitude;     // [deg]
    double   height;        // height above ellipsoid [m] (double for full precision)
    float    vn;            // north velocity [m/s]
    float    ve;            // east  velocity [m/s]
    float    vu;            // up    velocity [m/s]
    float     pdop;
    uint8_t  nrSV;
    uint8_t  fixType;       // raw FixType enum value
    uint8_t  battery;       // ADC reading (0 = not connected)
    // ECC — Hamming(481,472)-SECDED parity (2 bytes) + CRC-24 (3 bytes)
    // Covers bytes 0–58 of this record; computed by FlashLog before each write.
    uint8_t  _pad[5];
};
static_assert(sizeof(FlightRecord) == 64, "FlightRecord must be 64 bytes");

// TOC entry (64 bytes, up to 63 fit in the 4 KB TOC sector)
struct __attribute__((packed)) TOCEntry {
    uint32_t magic;         // FLASH_MAGIC_FLIGHT or 0xFFFFFFFF (empty) or 0 (deleted)
    uint32_t flightNum;     // monotonically increasing flight number
    uint32_t startAddr;     // byte address of first record in this slot
    uint32_t recordCount;   // records written so far (updated after each write)
    uint32_t startMillis;   // millis() when flight was created
    uint8_t  complete;      // 0xFF = in progress, 0x00 = cleanly closed
    uint8_t  _pad[43];
};
static_assert(sizeof(TOCEntry) == 64, "TOCEntry must be 64 bytes");

// Config block (stored at flash offset 0, 4 KB sector)
struct __attribute__((packed)) FlashConfig {
    uint32_t magic;             // FLASH_MAGIC_CONFIG
    uint32_t centerFreqHz;      // LoRa center frequency [Hz]
    uint32_t nextFlightNum;     // monotonically incrementing counter
    uint8_t  _pad[4096 - 12];
};
static_assert(sizeof(FlashConfig) == 4096, "FlashConfig must fill exactly one sector");

// ---------------------------------------------------------------------------
// FlashLog class
// ---------------------------------------------------------------------------
class FlashLog {
public:
    // Maximum number of flight slots in flash
    static constexpr uint8_t MAX_FLIGHTS = 63;
    // Maximum records per flight slot (256 KB / 64 B)
    static constexpr uint32_t MAX_RECORDS = 4096;

    FlashLog() = default;

    // Initialise QSPI peripheral and load config from flash.
    // Returns true on success.
    bool begin();

    // Re-initialise the QSPI peripheral after stop-mode sleep.
    // Call from reInitPeripherals() on every deepSleep wake.
    void reInit();

    // Send the W25Q128 Deep Power-Down command before MCU stop mode.
    // reInit() automatically issues Release Power-Down on the next wake.
    void powerDown();

    void _readJedecId(uint8_t id[3]);

    // --- Flight lifecycle ---

    // Erase a slot and open a new flight for recording.
    // Call when entering STATE_LAUNCHED. Blocks ~600 ms for erase.
    void beginFlight();

    // Append one GPS+telemetry record (call on every getPVT() success in flight).
    void logGPS(const PVTData& pvt, uint8_t flightState, uint8_t battery);

    // Append a state-change record (no GPS data needed, uses last known PVT).
    void logStateChange(uint8_t newState, uint8_t oldState,
                        FlightReason reason, const PVTData& pvt, uint8_t battery);

    // Mark the current flight as cleanly closed.
    void endFlight();

    // --- Config ---

    uint32_t getCenterFreq() const { return _cfg.centerFreqHz; }

    // Persist a new center frequency. Erases + rewrites the config sector.
    void setCenterFreq(uint32_t hz);

    // Erase all TOC entries (marks all stored flights as deleted).
    // Flight slot data is left in flash and will be overwritten on next use.
    // Blocks ~10 ms for the TOC sector erase + rewrite.
    void deleteAllFlights();

    // --- Serial interface ---
    // Call from loop(); processes one-character commands from the provided stream.
    // Commands:  L = list flights  |  D<n> = dump flight n as CSV  |
    //            R<n> = raw hex dump of flight n (64 B per record, 4 rows of 16) |
    //            F<hz> = set freq (takes effect immediately via consumeFreqChange) |
    //            X = delete all flights
    void handleSerial(Stream& s);

    // Returns true (and sets hz) if a new frequency was committed via the F command
    // since the last call.  Clears the pending flag — call once per loop() iteration
    // and act on the result (reinit radio, update gCenterFreqHz, etc.).
    bool consumeFreqChange(uint32_t& hz);

private:
    // ---- Layout constants (byte addresses) ----
    static constexpr uint32_t ADDR_CONFIG      = 0x000000UL;
    static constexpr uint32_t ADDR_TOC         = 0x001000UL;
    static constexpr uint32_t ADDR_FLIGHT_BASE = 0x010000UL;  // first slot starts here
    static constexpr uint32_t SLOT_SIZE        = 0x040000UL;  // 256 KB per slot

    // ---- QSPI / W25Q128 driver ----
    void     _qspiInit();
    void     _writeEnable();
    void     _waitBusy(uint32_t timeoutMs = 5000);
    void     _eraseSector(uint32_t addr);          // 4 KB
    void     _eraseBlock64(uint32_t addr);         // 64 KB
    void     _pageProgram(uint32_t addr, const uint8_t* data, uint16_t len);
    void     _read(uint32_t addr, uint8_t* buf, uint32_t len);

    // ---- Filesystem helpers ----
    uint32_t _slotBase(uint8_t slotIdx) const;
    int8_t   _findEmptySlot() const;
    int8_t   _findOldestSlot() const;
    void     _readTOC();
    void     _writeTOCEntry(uint8_t idx);
    void     _readConfig();
    void     _writeConfig();

    // ---- State ----
    FlashConfig _cfg            = {};
    TOCEntry    _toc[MAX_FLIGHTS] = {};
    uint8_t     _activeTOCIdx   = 0xFF;   // 0xFF = no active flight
    uint32_t    _writeAddr      = 0;      // next write address within active slot

    // Command parser state for handleSerial()
    enum class CmdState { IDLE, READ_DUMP_IDX, READ_HEX_IDX, READ_FREQ };
    CmdState _cmdState      = CmdState::IDLE;
    uint32_t _cmdAccum      = 0;
    bool     _freqDirty     = false;
    uint32_t _pendingFreqHz = 0;
};
