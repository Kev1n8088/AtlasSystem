#include "FlashLog.h"
#include "stm32g4xx_hal.h"

// ---------------------------------------------------------------------------
// W25Q128 command set (compatible with most QSPI NOR flash)
// ---------------------------------------------------------------------------
#define W25_RELEASE_PD      0xAB
#define W25_POWER_DOWN      0xB9
#define W25_READ_ID         0x9F
#define W25_WRITE_ENABLE    0x06
#define W25_READ_STATUS1    0x05
#define W25_PAGE_PROGRAM    0x02
#define W25_FAST_READ       0x0B
#define W25_SECTOR_ERASE    0x20   // 4 KB
#define W25_BLOCK_ERASE_64K 0xD8   // 64 KB
#define W25_STATUS_BUSY     0x01

// ---------------------------------------------------------------------------
// HAL QSPI handle (file-scope, used only by the driver methods)
// ---------------------------------------------------------------------------
static QSPI_HandleTypeDef _hqspi = {};

// ---------------------------------------------------------------------------
// HAL MSP override — configure QUADSPI GPIO and clock
// Called automatically by HAL_QSPI_Init().
//
// Pin mapping (STM32G474, all AF10):
//   PB10 → QUADSPI_CLK      PB11 → QUADSPI_NCS
//   PB1  → QUADSPI_BK1_IO0  PB0  → QUADSPI_BK1_IO1
//   PA7  → QUADSPI_BK1_IO2  PA6  → QUADSPI_BK1_IO3
// ---------------------------------------------------------------------------
extern "C" void HAL_QSPI_MspInit(QSPI_HandleTypeDef* /*hqspi*/)
{
    __HAL_RCC_QSPI_CLK_ENABLE();
    __HAL_RCC_GPIOA_CLK_ENABLE();
    __HAL_RCC_GPIOB_CLK_ENABLE();

    GPIO_InitTypeDef g = {};
    g.Mode      = GPIO_MODE_AF_PP;
    g.Pull      = GPIO_NOPULL;
    g.Speed     = GPIO_SPEED_FREQ_VERY_HIGH;
    g.Alternate = GPIO_AF10_QUADSPI;

    // PA6 = IO3, PA7 = IO2
    g.Pin = GPIO_PIN_6 | GPIO_PIN_7;
    HAL_GPIO_Init(GPIOA, &g);

    // PB0 = IO1, PB1 = IO0, PB10 = CLK, PB11 = NCS
    g.Pin = GPIO_PIN_0 | GPIO_PIN_1 | GPIO_PIN_10 | GPIO_PIN_11;
    HAL_GPIO_Init(GPIOB, &g);
}

extern "C" void HAL_QSPI_MspDeInit(QSPI_HandleTypeDef* /*hqspi*/)
{
    __HAL_RCC_QSPI_FORCE_RESET();
    __HAL_RCC_QSPI_RELEASE_RESET();
    HAL_GPIO_DeInit(GPIOA, GPIO_PIN_6 | GPIO_PIN_7);
    HAL_GPIO_DeInit(GPIOB, GPIO_PIN_0 | GPIO_PIN_1 | GPIO_PIN_10 | GPIO_PIN_11);
    __HAL_RCC_QSPI_CLK_DISABLE();
}

// ===========================================================================
// QSPI driver — private helpers
// ===========================================================================

void FlashLog::reInit()
{
    _qspiInit();
}

void FlashLog::powerDown()
{
    // Send the W25Q128 Deep Power-Down command (0xB9).
    // Current drops from ~1 mA standby to ~1 µA; the chip ignores all
    // further SPI commands until it receives the Release Power-Down (0xAB)
    // command, which reInit() issues automatically on the next wake cycle.
    QSPI_CommandTypeDef cmd = {};
    cmd.InstructionMode = QSPI_INSTRUCTION_1_LINE;
    cmd.Instruction     = W25_POWER_DOWN;
    cmd.DataMode        = QSPI_DATA_NONE;
    cmd.AddressMode     = QSPI_ADDRESS_NONE;
    HAL_QSPI_Command(&_hqspi, &cmd, 100);
}

void FlashLog::_qspiInit()
{
    // Reset HAL state so HAL_QSPI_Init re-configures GPIO and enables the
    // peripheral clock (required after stop-mode sleep).
    _hqspi.State    = HAL_QSPI_STATE_RESET;
    _hqspi.Instance = QUADSPI;
    // SYSCLK = 24 MHz, prescaler 1 → QSPI clock = 24/(1+1) = 12 MHz
    _hqspi.Init.ClockPrescaler     = 1;
    _hqspi.Init.FifoThreshold      = 4;
    _hqspi.Init.SampleShifting     = QSPI_SAMPLE_SHIFTING_NONE;
    _hqspi.Init.FlashSize          = 23;   // 2^(23+1) = 16 MB
    _hqspi.Init.ChipSelectHighTime = QSPI_CS_HIGH_TIME_2_CYCLE;
    _hqspi.Init.ClockMode          = QSPI_CLOCK_MODE_0;
    _hqspi.Init.FlashID            = QSPI_FLASH_ID_1;
    _hqspi.Init.DualFlash          = QSPI_DUALFLASH_DISABLE;
    HAL_QSPI_Init(&_hqspi);

    // Release from power-down
    QSPI_CommandTypeDef cmd = {};
    cmd.InstructionMode = QSPI_INSTRUCTION_1_LINE;
    cmd.Instruction     = W25_RELEASE_PD;
    cmd.DataMode        = QSPI_DATA_NONE;
    cmd.AddressMode     = QSPI_ADDRESS_NONE;
    HAL_QSPI_Command(&_hqspi, &cmd, 100);
    HAL_Delay(1);  // tRES1 = 3 µs typ, 1 ms is safe
}

void FlashLog::_writeEnable()
{
    QSPI_CommandTypeDef cmd = {};
    cmd.InstructionMode = QSPI_INSTRUCTION_1_LINE;
    cmd.Instruction     = W25_WRITE_ENABLE;
    cmd.DataMode        = QSPI_DATA_NONE;
    cmd.AddressMode     = QSPI_ADDRESS_NONE;
    HAL_QSPI_Command(&_hqspi, &cmd, 100);
}

void FlashLog::_waitBusy(uint32_t timeoutMs)
{
    QSPI_CommandTypeDef cmd = {};
    cmd.InstructionMode = QSPI_INSTRUCTION_1_LINE;
    cmd.Instruction     = W25_READ_STATUS1;
    cmd.DataMode        = QSPI_DATA_1_LINE;
    cmd.AddressMode     = QSPI_ADDRESS_NONE;
    cmd.NbData          = 1;

    QSPI_AutoPollingTypeDef ap = {};
    ap.Match           = 0x00;                // WIP bit = 0 → done
    ap.Mask            = W25_STATUS_BUSY;
    ap.MatchMode       = QSPI_MATCH_MODE_AND;
    ap.StatusBytesSize = 1;
    ap.Interval        = 0x10;
    ap.AutomaticStop   = QSPI_AUTOMATIC_STOP_ENABLE;

    HAL_QSPI_AutoPolling(&_hqspi, &cmd, &ap, timeoutMs);
}

void FlashLog::_eraseSector(uint32_t addr)
{
    _writeEnable();
    QSPI_CommandTypeDef cmd = {};
    cmd.InstructionMode = QSPI_INSTRUCTION_1_LINE;
    cmd.Instruction     = W25_SECTOR_ERASE;
    cmd.AddressMode     = QSPI_ADDRESS_1_LINE;
    cmd.AddressSize     = QSPI_ADDRESS_24_BITS;
    cmd.Address         = addr;
    cmd.DataMode        = QSPI_DATA_NONE;
    HAL_QSPI_Command(&_hqspi, &cmd, 100);
    _waitBusy(500);  // W25Q128 sector erase typ 45 ms, max 400 ms
}

void FlashLog::_eraseBlock64(uint32_t addr)
{
    _writeEnable();
    QSPI_CommandTypeDef cmd = {};
    cmd.InstructionMode = QSPI_INSTRUCTION_1_LINE;
    cmd.Instruction     = W25_BLOCK_ERASE_64K;
    cmd.AddressMode     = QSPI_ADDRESS_1_LINE;
    cmd.AddressSize     = QSPI_ADDRESS_24_BITS;
    cmd.Address         = addr;
    cmd.DataMode        = QSPI_DATA_NONE;
    HAL_QSPI_Command(&_hqspi, &cmd, 100);
    _waitBusy(3000);  // W25Q128 64KB erase typ 150 ms, max 2000 ms
}

void FlashLog::_pageProgram(uint32_t addr, const uint8_t* data, uint16_t len)
{
    // Page program wraps at 256-byte page boundary — caller must not cross
    _writeEnable();
    QSPI_CommandTypeDef cmd = {};
    cmd.InstructionMode = QSPI_INSTRUCTION_1_LINE;
    cmd.Instruction     = W25_PAGE_PROGRAM;
    cmd.AddressMode     = QSPI_ADDRESS_1_LINE;
    cmd.AddressSize     = QSPI_ADDRESS_24_BITS;
    cmd.Address         = addr;
    cmd.DataMode        = QSPI_DATA_1_LINE;
    cmd.NbData          = len;
    HAL_QSPI_Command(&_hqspi, &cmd, 100);
    HAL_QSPI_Transmit(&_hqspi, const_cast<uint8_t*>(data), 500);
    _waitBusy(50);    // W25Q128 page program typ 0.7 ms, max 3 ms
}

void FlashLog::_read(uint32_t addr, uint8_t* buf, uint32_t len)
{
    // Split reads that cross a 256-byte boundary (QSPI FIFO limit = NbData ≤ 65535)
    while (len > 0) {
        const uint32_t chunk = (len > 65535) ? 65535 : len;
        QSPI_CommandTypeDef cmd = {};
        cmd.InstructionMode  = QSPI_INSTRUCTION_1_LINE;
        cmd.Instruction      = W25_FAST_READ;
        cmd.AddressMode      = QSPI_ADDRESS_1_LINE;
        cmd.AddressSize      = QSPI_ADDRESS_24_BITS;
        cmd.Address          = addr;
        cmd.DataMode         = QSPI_DATA_1_LINE;
        cmd.NbData           = chunk;
        cmd.DummyCycles      = 8;  // Fast Read requires 1 dummy byte = 8 cycles
        HAL_QSPI_Command(&_hqspi, &cmd, 100);
        HAL_QSPI_Receive(&_hqspi, buf, 500);
        addr += chunk;
        buf  += chunk;
        len  -= chunk;
    }
}

// ===========================================================================
// Filesystem helpers
// ===========================================================================

uint32_t FlashLog::_slotBase(uint8_t slotIdx) const
{
    return ADDR_FLIGHT_BASE + static_cast<uint32_t>(slotIdx) * SLOT_SIZE;
}

int8_t FlashLog::_findEmptySlot() const
{
    for (uint8_t i = 0; i < MAX_FLIGHTS; ++i) {
        const uint32_t m = _toc[i].magic;
        if (m == 0xFFFFFFFFUL || m == 0UL) return static_cast<int8_t>(i);
    }
    return -1;
}

int8_t FlashLog::_findOldestSlot() const
{
    int8_t    oldest    = -1;
    uint32_t  oldestNum = 0xFFFFFFFFUL;
    for (uint8_t i = 0; i < MAX_FLIGHTS; ++i) {
        if (_toc[i].magic == FLASH_MAGIC_FLIGHT && _toc[i].flightNum < oldestNum) {
            oldestNum = _toc[i].flightNum;
            oldest    = static_cast<int8_t>(i);
        }
    }
    return oldest;
}

void FlashLog::_readTOC()
{
    _read(ADDR_TOC, reinterpret_cast<uint8_t*>(_toc), sizeof(_toc));
}

void FlashLog::_writeTOCEntry(uint8_t idx)
{
    // We cannot update a TOC entry in place without an erase.
    // Strategy: erase the entire TOC sector, rewrite all entries.
    // The TOC sector is small (4 KB) and this is called infrequently.
    // Static to avoid placing 4 KB on the stack (stack-overflow risk on Cortex-M4).
    static uint8_t buf[4096];
    memset(buf, 0xFF, sizeof(buf));
    memcpy(buf, _toc, sizeof(_toc));
    _eraseSector(ADDR_TOC);
    // Write in 256-byte pages (16 pages × 256 bytes = 4096 bytes)
    for (uint16_t p = 0; p < 16; ++p) {
        _pageProgram(ADDR_TOC + p * 256, buf + p * 256, 256);
    }
    (void)idx;  // whole sector written regardless of which entry changed
}

void FlashLog::_readConfig()
{
    _read(ADDR_CONFIG, reinterpret_cast<uint8_t*>(&_cfg), sizeof(FlashConfig));
    if (_cfg.magic != FLASH_MAGIC_CONFIG) {
        // First boot — initialise defaults
        memset(&_cfg, 0xFF, sizeof(_cfg));
        _cfg.magic         = FLASH_MAGIC_CONFIG;
        _cfg.centerFreqHz  = 433000000UL;
        _cfg.nextFlightNum = 1;
        _writeConfig();
    }
}

void FlashLog::_writeConfig()
{
    _eraseSector(ADDR_CONFIG);
    // Config exactly fills one sector (4096 bytes) — write in 16 pages
    const uint8_t* p = reinterpret_cast<const uint8_t*>(&_cfg);
    for (uint16_t pg = 0; pg < 16; ++pg) {
        _pageProgram(ADDR_CONFIG + pg * 256, p + pg * 256, 256);
    }
}

// ===========================================================================
// ECC — Hamming(481,472)-SECDED over 59-byte payload + CRC-24 integrity check
//
// Layout of _pad[5] (bytes 59–63 of each FlightRecord):
//   _pad[0]      : Hamming parity bits 0–7
//   _pad[1] b1:0 : Hamming parity bits 8–9  (bit 8 = p8, bit 9 = overall parity)
//   _pad[1] b7:2 : ECC_MAGIC marker (0xA8 >> 2 pattern); used to detect legacy records
//   _pad[2]      : CRC-24 bits 23–16
//   _pad[3]      : CRC-24 bits 15–8
//   _pad[4]      : CRC-24 bits 7–0
//
// ECC covers bytes 0–58 of FlightRecord only (_pad excluded from coverage).
// ===========================================================================

static constexpr uint16_t ECC_DATA_LEN  = 59u;   // protected payload length
static constexpr uint8_t  ECC_PAD_MAGIC = 0xA8u;  // marker in _pad[1] bits 7..2

// Count of power-of-2 positions in [1..pos] (maps Hamming codeword position → data index)
static uint16_t _cpb(uint16_t pos)
{
    uint16_t c = 0;
    for (uint16_t p = 1u; p <= pos; p <<= 1u) ++c;
    return c;
}

// OpenPGP CRC-24 (polynomial 0x864CFB, init 0xB704CE)
static uint32_t _crc24(const uint8_t* d, uint16_t len)
{
    uint32_t crc = 0xB704CEUL;
    while (len--) {
        crc ^= (uint32_t)(*d++) << 16u;
        for (uint8_t i = 0; i < 8u; ++i) {
            crc <<= 1u;
            if (crc & 0x1000000UL) crc ^= 0x864CFBUL;
        }
    }
    return crc & 0xFFFFFFUL;
}

// Compute Hamming SECDED parity for data[0..ECC_DATA_LEN-1].
// Maps 472 data bits into a (481,472) Hamming codeword (parity positions = powers of 2).
// Returns 10-bit result: bits[0..8] = 9 Hamming parity bits, bit[9] = overall parity.
static uint16_t _hammingEncode(const uint8_t* data)
{
    uint16_t par = 0u;
    uint16_t di  = 0u;
    for (uint16_t pos = 1u; pos <= 481u; ++pos) {
        if ((pos & (pos - 1u)) == 0u) continue;  // skip power-of-2 (parity) positions
        const uint8_t bit = (data[di >> 3u] >> (di & 7u)) & 1u;
        ++di;
        if (bit) par ^= pos & 0x1FFu;  // accumulate XOR of covered parity groups
    }
    // Overall parity: XOR of all 472 data bits and all 9 Hamming parity bits
    uint8_t ov = 0u;
    for (uint16_t i = 0u; i < ECC_DATA_LEN; ++i) {
        uint8_t b = data[i]; b ^= b >> 4u; b ^= b >> 2u; b ^= b >> 1u; ov ^= b & 1u;
    }
    uint16_t tmp = par & 0x1FFu;
    while (tmp) { ov ^= 1u; tmp &= tmp - 1u; }
    if (ov) par |= 1u << 9u;
    return par;
}

// Fill rec._pad[0..4] with Hamming + CRC-24 ECC for the 59 data bytes.
static void _computeRecordECC(FlightRecord& rec)
{
    memset(rec._pad, 0, sizeof(rec._pad));
    const uint8_t* raw = reinterpret_cast<const uint8_t*>(&rec);
    const uint16_t par = _hammingEncode(raw);
    const uint32_t crc = _crc24(raw, ECC_DATA_LEN);
    rec._pad[0] =  par         & 0xFFu;
    rec._pad[1] = ((par >> 8u) & 0x03u) | ECC_PAD_MAGIC;
    rec._pad[2] = (crc >> 16u) & 0xFFu;
    rec._pad[3] = (crc >>  8u) & 0xFFu;
    rec._pad[4] =  crc         & 0xFFu;
}

// Check and, if possible, correct a single-bit error in rec's 59 data bytes.
// Records without ECC (legacy, _pad[1] magic absent) pass through as Ok.
static EccStatus _checkCorrectRecord(FlightRecord& rec)
{
    // Detect legacy records (no ECC written)
    if ((rec._pad[1] & 0xFCu) != ECC_PAD_MAGIC) return EccStatus::Ok;

    const uint16_t storedPar = (uint16_t)rec._pad[0]
                             | (((uint16_t)rec._pad[1] & 0x03u) << 8u);
    const uint32_t storedCRC = ((uint32_t)rec._pad[2] << 16u)
                             | ((uint32_t)rec._pad[3] <<  8u)
                             |  (uint32_t)rec._pad[4];

    const uint8_t* raw = reinterpret_cast<const uint8_t*>(&rec);

    // Fast path: CRC matches → no data corruption
    if (_crc24(raw, ECC_DATA_LEN) == storedCRC) return EccStatus::Ok;

    // CRC failed — compute Hamming syndrome to locate a single-bit error
    uint16_t syndrome = 0u;
    {
        uint16_t di = 0u;
        for (uint16_t pos = 1u; pos <= 481u; ++pos) {
            if ((pos & (pos - 1u)) == 0u) continue;
            const uint8_t bit = (raw[di >> 3u] >> (di & 7u)) & 1u;
            ++di;
            if (bit) syndrome ^= pos & 0x1FFu;
        }
        syndrome ^= storedPar & 0x1FFu;
    }

    // Overall parity check (XOR of all data bits and all 9 Hamming parity bits)
    uint8_t ov = 0u;
    for (uint16_t i = 0u; i < ECC_DATA_LEN; ++i) {
        uint8_t b = raw[i]; b ^= b >> 4u; b ^= b >> 2u; b ^= b >> 1u; ov ^= b & 1u;
    }
    { uint16_t tmp = storedPar & 0x1FFu; while (tmp) { ov ^= 1u; tmp &= tmp - 1u; } }
    ov ^= (storedPar >> 9u) & 1u;

    // Uncorrectable: no syndrome (burst/multi error) or double-bit (syndrome ≠ 0, overall ok)
    if (syndrome == 0u || !ov) return EccStatus::Failed;

    // Error in a parity position → data intact, but CRC bytes also damaged → cannot verify
    if ((syndrome & (syndrome - 1u)) == 0u) return EccStatus::Failed;

    // Single data-bit error: compute data index from codeword position and flip the bit
    const uint16_t dataIdx = syndrome - _cpb(syndrome) - 1u;
    if (dataIdx >= ECC_DATA_LEN * 8u) return EccStatus::Failed;

    uint8_t* rw = reinterpret_cast<uint8_t*>(&rec);
    rw[dataIdx >> 3u] ^= 1u << (dataIdx & 7u);

    // Confirm correction with CRC
    if (_crc24(rw, ECC_DATA_LEN) == storedCRC) return EccStatus::Corrected;

    // CRC still wrong after correction — undo and report failure
    rw[dataIdx >> 3u] ^= 1u << (dataIdx & 7u);
    return EccStatus::Failed;
}

// ===========================================================================
// Public API
// ===========================================================================

bool FlashLog::begin()
{
    _qspiInit();

    // Verify flash responds (read JEDEC ID — first byte should be 0xEF for Winbond,
    // 0xC2 for Macronix, etc.; 0xFF means no response)
    QSPI_CommandTypeDef cmd = {};
    cmd.InstructionMode = QSPI_INSTRUCTION_1_LINE;
    cmd.Instruction     = W25_READ_ID;
    cmd.DataMode        = QSPI_DATA_1_LINE;
    cmd.AddressMode     = QSPI_ADDRESS_NONE;
    cmd.NbData          = 3;
    uint8_t id[3] = {0xFF, 0xFF, 0xFF};
    HAL_QSPI_Command(&_hqspi, &cmd, 100);
    HAL_QSPI_Receive(&_hqspi, id, 100);
    if (id[0] == 0xFF || id[0] == 0x00) return false;  // no flash detected

    _readConfig();
    _readTOC();
    return true;
}

// ---------------------------------------------------------------------------
void FlashLog::beginFlight()
{
    // Find a slot — evict oldest if full
    int8_t slot = _findEmptySlot();
    if (slot < 0) {
        slot = _findOldestSlot();
        if (slot < 0) return;  // should be impossible with MAX_FLIGHTS > 0
        // Invalidate the old TOC entry (write zeros without erase — valid for NOR)
        memset(&_toc[slot], 0x00, sizeof(TOCEntry));
        _writeTOCEntry(static_cast<uint8_t>(slot));
    }

    // Erase the flight slot (4 × 64 KB blocks = ~600 ms)
    const uint32_t base = _slotBase(static_cast<uint8_t>(slot));
    for (uint8_t b = 0; b < 4; ++b) {
        _eraseBlock64(base + static_cast<uint32_t>(b) * 0x10000UL);
    }

    // Write TOC entry
    TOCEntry& e    = _toc[static_cast<uint8_t>(slot)];
    e.magic        = FLASH_MAGIC_FLIGHT;
    e.flightNum    = _cfg.nextFlightNum++;
    e.startAddr    = base;
    e.recordCount  = 0;
    e.startMillis  = millis();
    e.complete     = 0xFF;  // in progress
    _writeTOCEntry(static_cast<uint8_t>(slot));

    // Persist incremented flight counter
    _writeConfig();

    _activeTOCIdx = static_cast<uint8_t>(slot);
    _writeAddr    = base;
}

// ---------------------------------------------------------------------------
void FlashLog::logGPS(const PVTData& pvt, uint8_t flightState, uint8_t battery)
{
    if (_activeTOCIdx == 0xFF) return;
    TOCEntry& e = _toc[_activeTOCIdx];
    if (e.recordCount >= MAX_RECORDS) return;

    FlightRecord rec = {};
    rec.type        = static_cast<uint8_t>(RecordType::GPS);
    rec.flightState = flightState;
    rec.reason      = 0;
    rec.fixValid    = pvt.valid ? 1 : 0;
    rec.millisStamp = millis();
    rec.battery     = battery;

    // No fix this epoch: pvt's position/velocity fields are stale (carried
    // over from the last good fix, kept only so PAD/LANDED telemetry has a
    // last-known position to report) — don't persist them as if they were
    // current. The record is just a heartbeat: millisStamp + battery.
    if (pvt.valid) {
        rec.tow      = pvt.tow;
        rec.latitude = pvt.latitude;
        rec.longitude= pvt.longitude;
        rec.height   = pvt.height;
        rec.vn       = pvt.vn;
        rec.ve       = pvt.ve;
        rec.vu       = pvt.vu;
        rec.pdop     = pvt.pdop;
        rec.nrSV     = pvt.nrSV;
        rec.fixType  = static_cast<uint8_t>(pvt.fixType);
    }

    _computeRecordECC(rec);

    // Serial is closed for the whole LAUNCHED state (see main.cpp); guard so
    // these prints can't block on a full USB CDC buffer with no host attached.
    if (Serial) {
        Serial.print("Logging GPS: State="); Serial.print(flightState);
        Serial.print(", Fix=");   Serial.print(pvt.valid ? "yes" : "no");
        Serial.print(", PDOP=");  Serial.print(pvt.pdop,  2);
        Serial.print(", SV=");    Serial.print(pvt.nrSV);
        Serial.print(", Lat=");   Serial.print(pvt.latitude,  7);
        Serial.print(", Lon=");   Serial.print(pvt.longitude, 7);
        Serial.print(", Alt=");   Serial.println(pvt.height,  2);
    }

    _pageProgram(_writeAddr, reinterpret_cast<const uint8_t*>(&rec), sizeof(rec));
    _writeAddr += sizeof(rec);
    ++e.recordCount;

    // Update record count in TOC every 10 records to limit wear
    if ((e.recordCount % 10) == 0) _writeTOCEntry(_activeTOCIdx);
}

// ---------------------------------------------------------------------------
void FlashLog::logStateChange(uint8_t newState, uint8_t oldState,
                              FlightReason reason, const PVTData& pvt,
                              uint8_t battery)
{
    if (_activeTOCIdx == 0xFF) return;
    TOCEntry& e = _toc[_activeTOCIdx];
    if (e.recordCount >= MAX_RECORDS) return;

    FlightRecord rec = {};
    rec.type        = static_cast<uint8_t>(RecordType::StateChange);
    rec.flightState = newState;
    rec.reason      = static_cast<uint8_t>(reason);
    rec.fixValid    = pvt.valid ? 1 : 0;
    rec.millisStamp = millis();
    rec.tow         = pvt.tow;
    rec.latitude    = pvt.latitude;
    rec.longitude   = pvt.longitude;
    rec.height      = pvt.height;
    rec.vn          = pvt.vn;
    rec.ve          = pvt.ve;
    rec.vu          = pvt.vu;
    rec.pdop        = pvt.pdop;
    rec.nrSV        = pvt.nrSV;
    rec.fixType     = static_cast<uint8_t>(pvt.fixType);
    rec.battery     = battery;
    (void)oldState;

    _computeRecordECC(rec);

    _pageProgram(_writeAddr, reinterpret_cast<const uint8_t*>(&rec), sizeof(rec));
    _writeAddr += sizeof(rec);
    ++e.recordCount;
    _writeTOCEntry(_activeTOCIdx);
}

// ---------------------------------------------------------------------------
void FlashLog::endFlight()
{
    if (_activeTOCIdx == 0xFF) return;
    TOCEntry& e = _toc[_activeTOCIdx];
    e.complete   = 0x00;
    _writeTOCEntry(_activeTOCIdx);
    _activeTOCIdx = 0xFF;
}

// ---------------------------------------------------------------------------
void FlashLog::setCenterFreq(uint32_t hz)
{
    _cfg.centerFreqHz = hz;
    _writeConfig();
}

// ---------------------------------------------------------------------------
void FlashLog::deleteAllFlights()
{
    bool changed = false;
    for (uint8_t i = 0; i < MAX_FLIGHTS; ++i) {
        if (_toc[i].magic != 0xFFFFFFFFUL) {
            memset(&_toc[i], 0x00, sizeof(TOCEntry));
            changed = true;
        }
    }
    if (changed) {
        _writeTOCEntry(0);  // erases + rewrites entire TOC sector
    }
}

// ---------------------------------------------------------------------------
// Serial interface
//
// Commands (terminated with Enter/newline):
//   L        — list all stored flights
//   D<n>     — dump flight at TOC index n as CSV  (e.g. "D0", "D5")
//   F<hz>    — set LoRa center frequency in Hz    (e.g. "F433000000")
// ---------------------------------------------------------------------------
void FlashLog::handleSerial(Stream& s)
{
    while (s.available()) {
        const char c = static_cast<char>(s.read());

        if (_cmdState == CmdState::IDLE) {
            if (c == 'L' || c == 'l') {
                // List all valid flights
                s.println("=== Stored flights ===");
                uint8_t count = 0;
                for (uint8_t i = 0; i < MAX_FLIGHTS; ++i) {
                    if (_toc[i].magic == FLASH_MAGIC_FLIGHT) {
                        s.print("  ["); s.print(i); s.print("]  Flight #");
                        s.print(_toc[i].flightNum);
                        s.print("  records="); s.print(_toc[i].recordCount);
                        s.print("  startMs="); s.print(_toc[i].startMillis);
                        s.print("  "); s.println(_toc[i].complete == 0x00 ? "complete" : "in-progress");
                        ++count;
                    }
                }
                if (!count) s.println("  (none)");
            } else if (c == 'D' || c == 'd') {
                _cmdState = CmdState::READ_DUMP_IDX;
                _cmdAccum = 0;
            } else if (c == 'F' || c == 'f') {
                _cmdState = CmdState::READ_FREQ;
                _cmdAccum = 0;
            } else if (c == 'R' || c == 'r') {
                _cmdState = CmdState::READ_HEX_IDX;
                _cmdAccum = 0;
            } else if (c == 'X' || c == 'x') {
                // Delete all stored flights
                deleteAllFlights();
                s.println("All flights deleted.");
            }
        } else if (_cmdState == CmdState::READ_DUMP_IDX) {
            if (c >= '0' && c <= '9') {
                _cmdAccum = _cmdAccum * 10 + static_cast<uint32_t>(c - '0');
            } else {
                // End of index — dump the flight
                const uint8_t idx = static_cast<uint8_t>(_cmdAccum);
                _cmdState = CmdState::IDLE;
                _cmdAccum = 0;

                if (idx >= MAX_FLIGHTS || _toc[idx].magic != FLASH_MAGIC_FLIGHT) {
                    s.print("No flight at index "); s.println(idx);
                } else {
                    const TOCEntry& e = _toc[idx];
                    s.print("# Flight #"); s.print(e.flightNum);
                    s.print("  records="); s.print(e.recordCount);
                    s.print("  startAddr=0x");
                    // Print startAddr as 8-digit zero-padded hex
                    for (int8_t sh = 28; sh >= 0; sh -= 4) {
                        s.print((e.startAddr >> sh) & 0xF, HEX);
                    }
                    s.println();
                    s.println("type,state,reason,fixValid,millisStamp,tow,"
                              "lat,lon,height_m,vn,ve,vu,pdop,nrSV,fixType,battery,ecc");

                    uint32_t addr = e.startAddr;
                    for (uint32_t r = 0; r < e.recordCount; ++r) {
                        FlightRecord rec;
                        _read(addr, reinterpret_cast<uint8_t*>(&rec), sizeof(rec));
                        addr += sizeof(rec);

                        const uint8_t eccVal =
                            static_cast<uint8_t>(_checkCorrectRecord(rec));

                        s.print(rec.type);        s.print(',');
                        s.print(rec.flightState); s.print(',');
                        s.print(rec.reason);      s.print(',');
                        s.print(rec.fixValid);    s.print(',');
                        s.print(rec.millisStamp); s.print(',');
                        s.print(rec.tow, 3);      s.print(',');
                        s.print(rec.latitude,  8); s.print(',');
                        s.print(rec.longitude, 8); s.print(',');
                        s.print(rec.height,    3); s.print(',');
                        s.print(rec.vn,        4); s.print(',');
                        s.print(rec.ve,        4); s.print(',');
                        s.print(rec.vu,        4); s.print(',');
                        s.print(rec.pdop,      2); s.print(',');
                        s.print(rec.nrSV);         s.print(',');
                        s.print(rec.fixType);      s.print(',');
                        s.print(rec.battery);      s.print(',');
                        s.println(eccVal);
                    }
                    s.println("# end");
                }
            }
        } else if (_cmdState == CmdState::READ_FREQ) {
            if (c >= '0' && c <= '9') {
                _cmdAccum = _cmdAccum * 10 + static_cast<uint32_t>(c - '0');
            } else {
                const uint32_t hz = _cmdAccum;
                _cmdState = CmdState::IDLE;
                _cmdAccum = 0;
                if (hz >= 150000000UL && hz <= 960000000UL) {
                    setCenterFreq(hz);
                    _pendingFreqHz = hz;
                    _freqDirty     = true;
                    s.print("Center frequency set to "); s.print(hz); s.println(" Hz");
                } else {
                    s.println("Invalid frequency (must be 150-960 MHz)");
                }
            }
        } else if (_cmdState == CmdState::READ_HEX_IDX) {
            if (c >= '0' && c <= '9') {
                _cmdAccum = _cmdAccum * 10 + static_cast<uint32_t>(c - '0');
            } else {
                const uint8_t idx = static_cast<uint8_t>(_cmdAccum);
                _cmdState = CmdState::IDLE;
                _cmdAccum = 0;

                if (idx >= MAX_FLIGHTS || _toc[idx].magic != FLASH_MAGIC_FLIGHT) {
                    s.print("No flight at index "); s.println(idx);
                } else {
                    const TOCEntry& e = _toc[idx];
                    s.print("# Flight #"); s.print(e.flightNum);
                    s.print("  records="); s.print(e.recordCount);
                    s.print("  startAddr=0x");
                    for (int8_t sh = 28; sh >= 0; sh -= 4) {
                        s.print((e.startAddr >> sh) & 0xF, HEX);
                    }
                    s.println();

                    uint32_t addr = e.startAddr;
                    for (uint32_t r = 0; r < e.recordCount; ++r) {
                        uint8_t raw[sizeof(FlightRecord)];
                        _read(addr, raw, sizeof(raw));

                        s.print("# rec["); s.print(r); s.print("] @0x");
                        for (int8_t sh = 28; sh >= 0; sh -= 4) {
                            s.print((addr >> sh) & 0xF, HEX);
                        }
                        s.println(':');

                        // Print 64 bytes as 4 rows of 16, space-separated.
                        for (uint8_t row = 0; row < 4; ++row) {
                            for (uint8_t col = 0; col < 16; ++col) {
                                const uint8_t b = raw[row * 16 + col];
                                if (b < 0x10) s.print('0');
                                s.print(b, HEX);
                                if (col < 15) s.print(' ');
                            }
                            s.println();
                        }
                        addr += sizeof(FlightRecord);
                    }
                    s.println("# end");
                }
            }
        }
    }
}

// ---------------------------------------------------------------------------
bool FlashLog::consumeFreqChange(uint32_t& hz)
{
    if (!_freqDirty) return false;
    hz         = _pendingFreqHz;
    _freqDirty = false;
    return true;
}
