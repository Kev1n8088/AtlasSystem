#include "GPSHandler.h"

// ---------------------------------------------------------------------------
// Little-endian IEEE 754 helpers (memcpy-based, correct for STM32 LE platform)
// ---------------------------------------------------------------------------
static inline double readF8(const uint8_t *data, uint16_t offset)
{
    double val;
    memcpy(&val, data + offset, sizeof(val));
    return val;
}
static inline float readF4(const uint8_t *data, uint16_t offset)
{
    float val;
    memcpy(&val, data + offset, sizeof(val));
    return val;
}
static inline uint32_t readU4(const uint8_t *data, uint16_t offset)
{
    uint32_t val;
    memcpy(&val, data + offset, sizeof(val));
    return val;
}
static inline uint16_t readU2(const uint8_t *data, uint16_t offset)
{
    uint16_t val;
    memcpy(&val, data + offset, sizeof(val));
    return val;
}

// ---------------------------------------------------------------------------
// SBF TOW do-not-use sentinel (0xFFFFFFFF per Septentrio SBF spec)
static constexpr uint32_t SBF_TOW_INVALID = 0xFFFFFFFFUL;

// PVTGeodetic SBF block offsets (byte positions within the full SBF frame,
// i.e. including the 8-byte header).  Ref: Septentrio SBF Reference Guide.
// ---------------------------------------------------------------------------
static constexpr uint16_t PVT_SBF_ID         = 4007;
static constexpr uint16_t DOP_SBF_ID         = 4001;

static constexpr uint8_t  OFF_TOW            = 8;   // u4 – time of week [ms]
static constexpr uint8_t  OFF_WNC            = 12;  // u2 – week number
static constexpr uint8_t  OFF_MODE           = 14;  // u1 – PVT mode byte
static constexpr uint8_t  OFF_ERROR          = 15;  // u1 – error code
static constexpr uint8_t  OFF_LAT            = 16;  // f8 – latitude [rad]
static constexpr uint8_t  OFF_LON            = 24;  // f8 – longitude [rad]
static constexpr uint8_t  OFF_HEIGHT         = 32;  // f8 – height [m]
static constexpr uint8_t  OFF_UNDULATION     = 40;  // f4 – geoid undulation [m]
static constexpr uint8_t  OFF_VN             = 44;  // f4 – north velocity [m/s]
static constexpr uint8_t  OFF_VE             = 48;  // f4 – east velocity  [m/s]
static constexpr uint8_t  OFF_VU             = 52;  // f4 – up velocity    [m/s]
static constexpr uint8_t  OFF_COG            = 56;  // f4 – course over ground [deg]
static constexpr uint8_t  OFF_NRSV           = 74;  // u1 – number of SVs used

// DOP block (ID 4001) offsets within the full SBF frame.
static constexpr uint8_t  OFF_DOP_PDOP       = 16;  // u2 – PDOP × 100
static constexpr uint8_t  OFF_DOP_HDOP       = 20;  // u2 – HDOP × 100
static constexpr uint16_t DOP_SBF_MIN_SIZE   = 22;  // bytes needed through HDOP
static constexpr uint16_t DOP_DNE            = 0xFFFF; // Septentrio do-not-use

// ---------------------------------------------------------------------------
// Constructor / destructor
// ---------------------------------------------------------------------------
GPSHandler::GPSHandler(HardwareSerial &serial, const char *portName)
    : _serial(serial),
      _newDataReady(false),
      _sbfState(SbfState::SYNC1),
      _sbfOffset(0),
      _sbfMsgSize(0),
      _sbfBlockId(0),
      _sbfFrameStartMs(0)
{
    _pvtData      = {};
    _pvtData.pdop = -1.0f;  // sentinel: DOP frame not yet received
    _pvtData.hdop = -1.0f;
    memset(_sbfBuf, 0, sizeof(_sbfBuf));
    strncpy(_portName, portName, sizeof(_portName) - 1);
    _portName[sizeof(_portName) - 1] = '\0';
}

// ---------------------------------------------------------------------------
// begin()
// ---------------------------------------------------------------------------
bool GPSHandler::begin(uint32_t baudRate)
{
    _serial.begin(baudRate);
    delay(500);

    // Drain any data already in the UART buffer.
    while (_serial.available()) _serial.read();

    // Allow both ASCII command input and SBF binary output on this port.
    char cmd[80];
    snprintf(cmd, sizeof(cmd), "setDataInOut, %s, CMD, SBF", _portName);

    // Retry the escape sequence + first command a few times: some firmware
    // revisions take noticeably longer to reach a command-ready state after
    // power-on than others, and a single fixed delay tuned for one revision
    // can be too short for the next. Each attempt re-sends "SSSSSSSSSS" (see
    // below) so a receiver that wasn't listening yet on the first try gets
    // another clean shot once it has finished booting.
    bool ack = false;
    for (uint8_t attempt = 0; attempt < 3 && !ack; ++attempt) {
        // "SSSSSSSSSS" forces the receiver port into command-accepting mode
        // even if it was previously configured for binary-only output.
        _serial.print("SSSSSSSSSS\r\n");
        delay(200);
        while (_serial.available()) _serial.read();
        ack = _sendCommand(cmd);
    }
    if (!ack) return false;

    // Start streaming PVTGeodetic + DOP at 1 Hz.  Caller may adjust via
    // setNavigationRate() after begin() returns.
    snprintf(cmd, sizeof(cmd), "setSBFOutput, Stream1, %s, PVTGeodetic+DOP, sec1", _portName);
    if (!_sendCommand(cmd)) return false;

    return true;
}

// ---------------------------------------------------------------------------
// setConstellations()
//
// setSignalTracking takes a single argument: the complete desired "+"-joined
// signal/constellation list (it replaces the current set, it does not add to
// it) — e.g. "setSignalTracking, GPS+GALILEO+SBAS". Ref: mosaic-G5 Firmware
// Reference Guide, command "snt"/setSignalTracking.
// ---------------------------------------------------------------------------
bool GPSHandler::setConstellations(uint8_t mask)
{
    if (mask == 0) return false;

    // Build the "GPS+GLONASS+..." token list.
    char signals[72] = "";
    bool first = true;
    auto append = [&](const char *s) {
        if (!first) strncat(signals, "+", sizeof(signals) - strlen(signals) - 1);
        strncat(signals, s, sizeof(signals) - strlen(signals) - 1);
        first = false;
    };

    if (mask & GNSS_GPS)     append("GPS");
    if (mask & GNSS_GLONASS) append("GLONASS");
    if (mask & GNSS_GALILEO) append("GALILEO");
    if (mask & GNSS_BEIDOU)  append("BEIDOU");
    if (mask & GNSS_SBAS)    append("SBAS");
    if (mask & GNSS_QZSS)    append("QZSS");

    char cmd[96];
    snprintf(cmd, sizeof(cmd), "setSignalTracking, %s", signals);
    return _sendCommand(cmd) && saveConfig();
}

// ---------------------------------------------------------------------------
// setNavigationRate()
// ---------------------------------------------------------------------------
bool GPSHandler::setNavigationRate(uint16_t intervalMs)
{
    const char *interval = _rateToString(intervalMs);
    if (interval == nullptr) return false;

    char cmd[80];
    snprintf(cmd, sizeof(cmd), "setSBFOutput, Stream1, %s, PVTGeodetic+DOP, %s",
             _portName, interval);
    return _sendCommand(cmd) && saveConfig();
}

// ---------------------------------------------------------------------------
// setDynamics()
//
// setReceiverDynamics takes TWO arguments, Level and Motion (the firmware has
// no single-argument form). Level trades noise for responsiveness to abrupt
// motion; Motion has no "Airborne"/"Ship" value — Unlimited (unconstrained
// motion) is the documented choice for dynamics outside the named profiles,
// which is what a rocket boost/freefall/chute-shock flight produces.
// Ref: mosaic-G5 Firmware Reference Guide, command "srd"/setReceiverDynamics.
// ---------------------------------------------------------------------------
bool GPSHandler::setDynamics(GPSDynamics dynamics)
{
    const char *level  = nullptr;
    const char *motion = nullptr;
    switch (dynamics) {
        case GPSDynamics::Quasistatic: level = "Moderate"; motion = "Quasistatic"; break;
        case GPSDynamics::Pedestrian:  level = "Low";      motion = "Pedestrian";  break;
        case GPSDynamics::Automotive:  level = "Moderate"; motion = "Automotive";  break;
        case GPSDynamics::UAV:         level = "Moderate"; motion = "UAV";         break;
        case GPSDynamics::Unlimited:   level = "High";     motion = "Unlimited";   break;
        default:                       return false;
    }

    char cmd[64];
    snprintf(cmd, sizeof(cmd), "setReceiverDynamics, %s, %s", level, motion);
    return _sendCommand(cmd) && saveConfig();
}

// ---------------------------------------------------------------------------
// setSolutionSelectivity()
//
// Loose relaxes how strictly the PVT engine filters signals and transitions
// between PVT modes, improving fix availability in challenging RF
// environments at the cost of slightly noisier output (vs. Medium/Strict).
// Ref: mosaic-G5 Firmware Reference Guide, command "sss"/setSolutionSelectivity.
// ---------------------------------------------------------------------------
bool GPSHandler::setSolutionSelectivity()
{
    return _sendCommand("setSolutionSelectivity, Loose") && saveConfig();
}

// ---------------------------------------------------------------------------
// saveConfig() — eccf,Current,Boot persists the receiver's current config to
// the Boot file, which is what gets reloaded "after a power cycle or after a
// hard reset" (mosaic-G5 Firmware Reference Guide, exeCopyConfigFile/"eccf").
// Without this, setConstellations()/setDynamics()/setNavigationRate() only
// take effect until the next power-down.
// ---------------------------------------------------------------------------
bool GPSHandler::saveConfig()
{
    return _sendCommand("eccf, Current, Boot");
}

// ---------------------------------------------------------------------------
// queryConfig() — send an ASCII query (e.g. "getSignalTracking") and capture
// the receiver's reply text for diagnostic display.
//
// The receiver streams SBF binary frames on this port concurrently with the
// ASCII reply, so bytes are filtered to the printable range; this is a
// best-effort capture for a human to read on a bench, not a parser.
// ---------------------------------------------------------------------------
bool GPSHandler::queryConfig(const char *cmd, char *out, size_t outCap, uint16_t maxWaitMs)
{
    while (_serial.available()) _serial.read();

    _serial.print(cmd);
    _serial.print("\r\n");

    size_t   len      = 0;
    bool     gotAny   = false;
    uint32_t start    = millis();
    uint32_t lastByte = start;
    out[0] = '\0';

    while ((millis() - start) < maxWaitMs) {
        if (_serial.available()) {
            const uint8_t b = static_cast<uint8_t>(_serial.read());
            gotAny   = true;
            lastByte = millis();
            if ((b >= 0x20 && b < 0x7F) || b == '\r' || b == '\n') {
                if (len < outCap - 1) out[len++] = static_cast<char>(b);
            }
        } else if (gotAny && (millis() - lastByte) > 300) {
            break;  // 300 ms of silence after the reply started: prompt reached
        }
    }
    out[len] = '\0';

    _sbfState  = SbfState::SYNC1;
    _sbfOffset = 0;
    return gotAny;
}

// ---------------------------------------------------------------------------
// update() – call from main loop()
//
// Runs a three-state SBF frame synchroniser directly over the UART stream.
// Uses a fixed member buffer (_sbfBuf) – zero heap allocation, no memory leak.
//
// SBF frame layout:
//   [0]    0x24 '$'
//   [1]    0x40 '@'
//   [2-3]  CRC16 (u2)
//   [4-5]  BlockID + revision (u2, ID in bits 12:0, rev in bits 15:13)
//   [6-7]  Length (u2, total block size including header)
//   [8..]  Payload
// ---------------------------------------------------------------------------
void GPSHandler::update()
{
    // DATA-state watchdog: if we have been accumulating a frame for longer than
    // 2 s without completing it, bytes were almost certainly lost to a UART RX
    // overflow or a blocking operation in the caller.  Reset and re-sync.
    if (_sbfState == SbfState::DATA &&
        (millis() - _sbfFrameStartMs) > 2000UL) {
        _sbfState  = SbfState::SYNC1;
        _sbfOffset = 0;
    }

    while (_serial.available()) {
        uint8_t b = static_cast<uint8_t>(_serial.read());

        switch (_sbfState) {

        case SbfState::SYNC1:
            if (b == 0x24) {           // '$'
                _sbfBuf[0] = b;
                _sbfOffset = 1;
                _sbfState  = SbfState::SYNC2;
            }
            break;

        case SbfState::SYNC2:
            if (b == 0x40) {           // '@' – valid SBF sync confirmed
                _sbfBuf[1] = b;
                _sbfOffset = 2;
                _sbfState  = SbfState::HEADER;
            } else if (b == 0x24) {    // Another '$' – restart sync
                _sbfBuf[0] = b;
                _sbfOffset = 1;
            } else {
                _sbfState = SbfState::SYNC1;
            }
            break;

        case SbfState::HEADER:
            // Collect bytes 2–7 (CRC[2], ID[2], Length[2])
            _sbfBuf[_sbfOffset++] = b;
            if (_sbfOffset == 8) {
                // Extract 13-bit block ID (bits 12:0)
                uint16_t id  = static_cast<uint16_t>(_sbfBuf[4])
                             | static_cast<uint16_t>(_sbfBuf[5] & 0x1F) << 8;
                uint16_t len = readU2(_sbfBuf, 6);

                if ((id == PVT_SBF_ID || id == DOP_SBF_ID)
                    && len >= 8 && len <= SBF_BUF_CAP) {
                    _sbfBlockId        = id;
                    _sbfMsgSize        = len;
                    _sbfFrameStartMs   = millis();
                    _sbfState          = SbfState::DATA;
                } else {
                    // Wrong block or oversized – discard and re-sync
                    _sbfState = SbfState::SYNC1;
                }
            }
            break;

        case SbfState::DATA:
            if (_sbfOffset < SBF_BUF_CAP) {
                _sbfBuf[_sbfOffset] = b;
            }
            _sbfOffset++;
            if (_sbfOffset >= _sbfMsgSize) {
                if (_sbfBlockId == PVT_SBF_ID) _parsePVT();
                else if (_sbfBlockId == DOP_SBF_ID) _parseDOP();
                _sbfState = SbfState::SYNC1;
            }
            break;
        }
    }
}

// ---------------------------------------------------------------------------
// flush() – discard stale UART data and reset the SBF frame parser.
//
// Call after waking from sleep (or any period where update() was not called)
// to prevent old bytes buffered in the UART FIFO from being parsed as a
// fresh PVT or DOP frame.
// ---------------------------------------------------------------------------
void GPSHandler::flush()
{
    while (_serial.available()) _serial.read();
    _sbfState    = SbfState::SYNC1;
    _sbfOffset   = 0;
    _newDataReady = false;
}

// ---------------------------------------------------------------------------
// getPVT()
// ---------------------------------------------------------------------------
bool GPSHandler::getPVT(PVTData &pvt)
{
    if (!_newDataReady) return false;
    pvt = _pvtData;
    _newDataReady = false;
    return true;
}

// ---------------------------------------------------------------------------
// hasFix()
// ---------------------------------------------------------------------------
bool GPSHandler::hasFix() const
{
    // fixType == None (0) means no valid solution.
    return _pvtData.valid && (_pvtData.fixType != FixType::None);
}

// ---------------------------------------------------------------------------
// _parsePVT() – extract fields directly from _sbfBuf
// ---------------------------------------------------------------------------
void GPSHandler::_parsePVT()
{
    // Guard: buffer must be large enough to contain all fields we access
    if (_sbfMsgSize < (OFF_NRSV + 1)) return;

    uint32_t towRaw = readU4(_sbfBuf, OFF_TOW);
    uint8_t  error  = _sbfBuf[OFF_ERROR];

    if (towRaw == SBF_TOW_INVALID || error != 0) {
        // No valid solution this epoch, but still surface the frame via
        // getPVT() so the caller logs a heartbeat (millis + battery) instead
        // of silently skipping the epoch. Position/velocity fields are left
        // as-is (stale last fix) so PAD/LANDED telemetry can keep reporting
        // the last known position; FlashLog only persists them when valid.
        _pvtData.valid = false;
        _pvtData.error = error;
        _newDataReady  = true;
        return;
    }

    _pvtData.tow        = towRaw / 1000.0;                      // ms → seconds
    _pvtData.wnc        = readU2(_sbfBuf, OFF_WNC);
    _pvtData.pvtMode    = _sbfBuf[OFF_MODE];
    _pvtData.fixType    = static_cast<FixType>(_sbfBuf[OFF_MODE] & 0x0F);
    _pvtData.is2D       = (_sbfBuf[OFF_MODE] & 0x80) != 0;
    _pvtData.error      = error;
    _pvtData.latitude   = readF8(_sbfBuf, OFF_LAT)  * RAD_TO_DEG;
    _pvtData.longitude  = readF8(_sbfBuf, OFF_LON)  * RAD_TO_DEG;
    _pvtData.height     = readF8(_sbfBuf, OFF_HEIGHT);
    _pvtData.undulation = readF4(_sbfBuf, OFF_UNDULATION);
    _pvtData.vn         = readF4(_sbfBuf, OFF_VN);
    _pvtData.ve         = readF4(_sbfBuf, OFF_VE);
    _pvtData.vu         = readF4(_sbfBuf, OFF_VU);
    _pvtData.cog        = readF4(_sbfBuf, OFF_COG);
    _pvtData.nrSV       = _sbfBuf[OFF_NRSV];
    _pvtData.valid      = true;
    _newDataReady       = true;
}

// ---------------------------------------------------------------------------
// _parseDOP() – update PDOP/HDOP from DOP block (SBF ID 4001)
//
// DOP block offsets (within the full SBF frame):
//   [14] NrSV (u1)        [15] Reserved
//   [16] PDOP (u2×0.01)   [18] TDOP   [20] HDOP   [22] VDOP
//   [24] HPL (f4)         [28] VPL (f4)
// 0xFFFF is Septentrio's do-not-use sentinel for DOP fields.
// ---------------------------------------------------------------------------
void GPSHandler::_parseDOP()
{
    if (_sbfMsgSize < DOP_SBF_MIN_SIZE) return;

    uint16_t rawPDOP = readU2(_sbfBuf, OFF_DOP_PDOP);
    uint16_t rawHDOP = readU2(_sbfBuf, OFF_DOP_HDOP);

    _pvtData.pdop = (rawPDOP == DOP_DNE) ? -1.0f : rawPDOP / 100.0f;
    _pvtData.hdop = (rawHDOP == DOP_DNE) ? -1.0f : rawHDOP / 100.0f;
}

// ---------------------------------------------------------------------------
// _sendCommand() – write ASCII command and wait for "$R:" acknowledgement.
//
// The receiver emits SBF binary data concurrently, so the state machine scans
// every incoming byte for the "$R:" sequence rather than a clean line read.
//
// IMPORTANT: bytes consumed here bypass the SBF state machine.  The parser is
// reset to SYNC1 before returning so the next update() call re-syncs cleanly.
// ---------------------------------------------------------------------------
bool GPSHandler::_sendCommand(const char *cmd, uint16_t maxWaitMs)
{
    // Flush stale input before sending.
    while (_serial.available()) _serial.read();

    _serial.print(cmd);
    _serial.print("\r\n");

    // State machine: look for '$' → 'R' → ':'.
    uint8_t  state = 0;
    uint32_t start = millis();
    bool     ok    = false;

    // Best-effort capture of whatever comes back, printable bytes only, so a
    // timeout can be diagnosed (boot banner / garbage from a baud mismatch /
    // true silence) instead of just failing with no information.
    char   diag[64];
    size_t diagLen = 0;

    while ((millis() - start) < maxWaitMs && !ok) {
        if (!_serial.available()) continue;

        const uint8_t b = static_cast<uint8_t>(_serial.read());
        if (diagLen < sizeof(diag) - 1 && ((b >= 0x20 && b < 0x7F) || b == '\r' || b == '\n')) {
            diag[diagLen++] = static_cast<char>(b);
        }
        switch (state) {
            case 0:
                if (b == '$') state = 1;
                break;
            case 1:
                if      (b == 'R') state = 2;
                else if (b == '$') state = 1;
                else               state = 0;
                break;
            case 2:
                if      (b == ':') ok = true;
                else if (b == '$') state = 1;
                else               state = 0;
                break;
        }
    }

    if (!ok) {
        diag[diagLen] = '\0';
        Serial.print("GPS command \""); Serial.print(cmd);
        Serial.print("\" not acknowledged in "); Serial.print(maxWaitMs); Serial.print("ms. Received: \"");
        Serial.print(diag);
        Serial.println("\"");
    } else {
        // The "$R:" prefix is only the start of this reply — the echoed
        // command, the structured data line, and the trailing prompt are
        // still in flight. Drain them here (rather than returning
        // immediately) so they can't arrive after the next call's initial
        // flush and get mistaken for that call's response.
        uint32_t lastByte = millis();
        while ((millis() - lastByte) < 50) {
            if (_serial.available()) {
                _serial.read();
                lastByte = millis();
            }
        }
    }

    // Bytes consumed above are not part of the SBF parse stream.
    // Reset the frame parser so update() starts from a clean SYNC1 state.
    _sbfState  = SbfState::SYNC1;
    _sbfOffset = 0;

    return ok;
}

// ---------------------------------------------------------------------------
// _rateToString() – map an interval in ms to a Septentrio interval token.
// The smallest supported value >= intervalMs is chosen.
// ---------------------------------------------------------------------------
const char *GPSHandler::_rateToString(uint16_t ms) const
{
    if (ms <= 10)   return "msec10";
    if (ms <= 20)   return "msec20";
    if (ms <= 40)   return "msec40";
    if (ms <= 50)   return "msec50";
    if (ms <= 100)  return "msec100";
    if (ms <= 200)  return "msec200";
    if (ms <= 400)  return "msec400";
    if (ms <= 500)  return "msec500";
    if (ms <= 1000) return "sec1";
    if (ms <= 2000) return "sec2";
    if (ms <= 5000) return "sec5";
    if (ms <= 10000) return "sec10";
    return nullptr;  // out of range
}
