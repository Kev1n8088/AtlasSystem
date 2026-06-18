/**
 * E22P.cpp — Implementation for the E22P SX126x Arduino library.
 *
 * SPI protocol reference: SX126x datasheet §13 "SPI Interface".
 * Initialization sequence mirrors the Semtech reference demo (e22_demo.c)
 * shipped with the E22P-433MBH-SC evaluation kit.
 */

#include "E22P.h"

// ---------------------------------------------------------------------------
// SX126x SPI command opcodes
// ---------------------------------------------------------------------------
static constexpr uint8_t CMD_SET_SLEEP           = 0x84;
static constexpr uint8_t CMD_SET_STANDBY         = 0x80;
static constexpr uint8_t CMD_SET_TX              = 0x83;
static constexpr uint8_t CMD_SET_RX              = 0x82;
static constexpr uint8_t CMD_SET_REG_MODE        = 0x96;
static constexpr uint8_t CMD_CALIBRATE           = 0x89;
static constexpr uint8_t CMD_CALIBRATE_IMAGE     = 0x98;
static constexpr uint8_t CMD_SET_PA_CONFIG       = 0x95;
static constexpr uint8_t CMD_SET_RX_TX_FALLBACK  = 0x93;
static constexpr uint8_t CMD_WRITE_REG           = 0x0D;
static constexpr uint8_t CMD_READ_REG            = 0x1D;
static constexpr uint8_t CMD_WRITE_BUFFER        = 0x0E;
static constexpr uint8_t CMD_READ_BUFFER         = 0x1E;
static constexpr uint8_t CMD_SET_DIO_IRQ         = 0x08;
static constexpr uint8_t CMD_GET_IRQ_STATUS      = 0x12;
static constexpr uint8_t CMD_CLEAR_IRQ_STATUS    = 0x02;
static constexpr uint8_t CMD_SET_DIO2_AS_RFSWITCH = 0x9D;
static constexpr uint8_t CMD_SET_DIO3_AS_TCXO   = 0x97;
static constexpr uint8_t CMD_SET_RF_FREQ         = 0x86;
static constexpr uint8_t CMD_SET_PACKET_TYPE     = 0x8A;
static constexpr uint8_t CMD_SET_TX_PARAMS       = 0x8E;
static constexpr uint8_t CMD_SET_MOD_PARAMS      = 0x8B;
static constexpr uint8_t CMD_SET_PKT_PARAMS      = 0x8C;
static constexpr uint8_t CMD_SET_BUFFER_BASE     = 0x8F;
static constexpr uint8_t CMD_GET_RX_BUF_STATUS   = 0x13;
static constexpr uint8_t CMD_GET_PKT_STATUS      = 0x14;

// ---------------------------------------------------------------------------
// SX126x register addresses
// ---------------------------------------------------------------------------
static constexpr uint16_t REG_RX_GAIN        = 0x08AC; // RX gain (boosted/normal)
static constexpr uint16_t REG_LORA_SYNCWORD  = 0x0740; // LoRa sync word (2 bytes)

// ---------------------------------------------------------------------------
// Misc parameter constants
// ---------------------------------------------------------------------------
static constexpr uint8_t STANDBY_RC         = 0x00; // SetStandby: RC oscillator
static constexpr uint8_t PKT_TYPE_LORA      = 0x01; // SetPacketType: LoRa
static constexpr uint8_t REG_MODE_DCDC      = 0x01; // SetRegulatorMode: DC-DC
static constexpr uint8_t DIO2_AS_IRQ        = 0x00; // DIO2 = normal IRQ output
static constexpr uint8_t FALLBACK_STDBY_RC  = 0x20; // After TX/RX go to STDBY_RC
static constexpr uint8_t PA_RAMP_40US       = 0x02; // 40 µs PA ramp time
static constexpr uint8_t RX_GAIN_NORMAL     = 0x94; // Normal (power-save) RX gain
static constexpr uint8_t CALIBRATE_ALL      = 0x7F; // Calibrate all internal blocks

// SX126x frequency step: 32 MHz / 2^25 = 0.9536743164 Hz
// freq_raw = freqHz * 2^25 / 32e6 = freqHz * 33554432 / 32000000
static inline uint32_t freqToRaw(uint32_t freqHz) {
    return (uint32_t)((uint64_t)freqHz * 33554432ULL / 32000000ULL);
}

// ---------------------------------------------------------------------------
// SPI settings: 10 MHz, MSB first, SPI mode 0
// ---------------------------------------------------------------------------
const SPISettings E22P::_spiSettings(10000000UL, MSBFIRST, SPI_MODE0);

// ===========================================================================
// Constructor
// ===========================================================================
E22P::E22P(uint8_t nss, uint8_t rst, uint8_t busy,
           uint8_t txen, uint8_t rxen,
           uint8_t dio1, SPIClass& spi)
    : _nss(nss), _rst(rst), _busy(busy),
      _txen(txen), _rxen(rxen), _dio1(dio1),
      _spi(spi) {}

// ===========================================================================
// Initialisation
// ===========================================================================
bool E22P::begin(uint32_t freqHz, uint8_t sf, float bwKHz,
                 uint8_t cr, uint8_t syncWord, int8_t power,
                 uint16_t preamble,
                 uint8_t sck, uint8_t miso, uint8_t mosi)
{
    Serial.println("E22P::begin()");
    _preamble = preamble;

    // --- GPIO setup -------------------------------------------------------
    pinMode(_nss,  OUTPUT);  digitalWrite(_nss,  HIGH);
    pinMode(_rst,  OUTPUT);  digitalWrite(_rst,  HIGH);
    pinMode(_busy, INPUT);
    if (_txen != NC) { pinMode(_txen, OUTPUT); digitalWrite(_txen, LOW); }
    if (_rxen != NC) { pinMode(_rxen, OUTPUT); digitalWrite(_rxen, LOW); }
    if (_dio1 != NC) { pinMode(_dio1, INPUT); }

    // Pass custom SPI pins when provided (needed on STM32 and other targets
    // where the default bus pins differ from the physical wiring).
    // SPIClass::begin() does not accept pin arguments on STM32duino; pins
    // must be configured via setMOSI/setMISO/setSCLK before begin().
    if (sck != NC && miso != NC && mosi != NC) {
        _spi.setMOSI(mosi);
        _spi.setMISO(miso);
        _spi.setSCLK(sck);
    }
    _spi.begin();

    // 1. Hardware reset (RST low → 1 ms → high, then wait until BUSY goes low)
    _reset();

    // 2. CS-toggle wakeup — ensures chip is out of any sleep state
    _wakeup();

    // 3. SetStandby: RC oscillator (safest mode for configuration)
    { uint8_t p = STANDBY_RC; _writeCmd(CMD_SET_STANDBY, &p, 1); }

    // 4. SetRegulatorMode: DC-DC (reduces current vs LDO)
    { uint8_t p = REG_MODE_DCDC; _writeCmd(CMD_SET_REG_MODE, &p, 1); }

    // 5. SetDio2AsRfSwitchCtrl: disabled — E22P controls TX/RX switch
    //    externally via TXEN/RXEN GPIOs, not through DIO2.
    { uint8_t p = DIO2_AS_IRQ; _writeCmd(CMD_SET_DIO2_AS_RFSWITCH, &p, 1); }

    // 6. SetDio3AsTcxoCtrl: 3.3 V, 320 RTC ticks (≈ 5 ms) startup delay.
    //    E22P uses a TCXO powered from DIO3; this is the most common cause
    //    of chip-not-found errors when using the wrong voltage.
    {
        // Delay = 320 × 15.625 µs = 5 ms. Encoded as 24-bit value 0x000140.
        uint8_t p[4] = { 0x07, 0x00, 0x01, 0x40 };
        _writeCmd(CMD_SET_DIO3_AS_TCXO, p, 4);
    }

    // 7. Calibrate: all blocks (RC osc, PLL, ADC, image).
    //    Chip uses the TCXO startup delay set above before starting.
    //    BUSY stays high for the full calibration duration (up to ~3 s).
    { uint8_t p = CALIBRATE_ALL; _writeCmd(CMD_CALIBRATE, &p, 1); }
    _waitBusy(5000);

    // 8. SetPacketType: LoRa (must precede SetModulationParams)
    { uint8_t p = PKT_TYPE_LORA; _writeCmd(CMD_SET_PACKET_TYPE, &p, 1); }

    // 9. SetRfFrequency
    {
        uint32_t frf = freqToRaw(freqHz);
        uint8_t p[4] = {
            (uint8_t)(frf >> 24), (uint8_t)(frf >> 16),
            (uint8_t)(frf >>  8), (uint8_t)(frf)
        };
        _writeCmd(CMD_SET_RF_FREQ, p, 4);
    }

    // 10. CalibrateImage: 430 MHz band (covers the 429–440 MHz SAW filter
    //     window of the E22P-400M30S / E22P-433 series).
    {
        uint8_t p[2] = { 0x6B, 0x6F };
        _writeCmd(CMD_CALIBRATE_IMAGE, p, 2);
        _waitBusy(500);
    }

    // 11. SetPaConfig: paDutyCycle=4, hpMax=7, deviceSel=0 (SX1262/SX1268),
    //     paLut=1 (always 1 per datasheet).
    //     The E22P external PA is driven at chip-level power; the
    //     on-module PA boosts to 30 dBm.
    {
        uint8_t p[4] = { 0x04, 0x07, 0x00, 0x01 };
        _writeCmd(CMD_SET_PA_CONFIG, p, 4);
    }

    // 12. SetTxParams: power in dBm (signed), 40 µs ramp
    {
        uint8_t p[2] = { (uint8_t)power, PA_RAMP_40US };
        _writeCmd(CMD_SET_TX_PARAMS, p, 2);
    }

    // 13. SetRxTxFallbackMode: return to STANDBY_RC after TX or RX completes
    { uint8_t p = FALLBACK_STDBY_RC; _writeCmd(CMD_SET_RX_TX_FALLBACK, &p, 1); }

    // 14. RX gain: normal (power-saving) mode — write to register
    { uint8_t p = RX_GAIN_NORMAL; _writeReg(REG_RX_GAIN, &p, 1); }

    // 15. SetModulationParams (LoRa): SF, BW, CR, LDRO
    {
        uint8_t p[4] = {
            sf,
            _bwByte(bwKHz),
            (uint8_t)(cr - 4),                    // 4/5→0x01, 4/6→0x02 …
            _calcLdro(sf, bwKHz) ? 0x01 : 0x00
        };
        _writeCmd(CMD_SET_MOD_PARAMS, p, 4);
    }

    

    // 16. SetPacketParams (LoRa): preamble, explicit header, max payload,
    //     CRC on, standard IQ
    {
        uint8_t p[6] = {
            (uint8_t)(preamble >> 8), (uint8_t)(preamble & 0xFF),
            0x00,  // explicit header
            0xFF,  // max payload for RX (overridden in transmit())
            0x01,  // CRC on
            0x00   // standard IQ
        };
        _writeCmd(CMD_SET_PKT_PARAMS, p, 6);
    }

    // 17. SetBufferBaseAddress: TX and RX both start at offset 0
    { uint8_t p[2] = { 0x00, 0x00 }; _writeCmd(CMD_SET_BUFFER_BASE, p, 2); }

    // 18. Set LoRa sync word via register.
    //     Semtech mapping: upper nibble of user byte → bits[7:4] of reg[0]
    //                      lower nibble of user byte → bits[7:4] of reg[1]
    //     Lower nibbles of both bytes are preserved from their reset values.
    {
        uint8_t buf[2];
        _readReg(REG_LORA_SYNCWORD, buf, 2);
        buf[0] = (buf[0] & 0x0F) | (syncWord & 0xF0);
        buf[1] = (buf[1] & 0x0F) | ((syncWord & 0x0F) << 4);
        _writeReg(REG_LORA_SYNCWORD, buf, 2);
    }

    

    return true;
}

// ===========================================================================
// Transmit
// ===========================================================================
bool E22P::transmit(const uint8_t* data, uint8_t len, uint32_t timeoutMs)
{
    // Always drive the RF switch to standby and issue an explicit SetStandby
    // before configuring TX.  Relying on the chip's automatic fallback from a
    // previous TX is not sufficient: the SX126x fallback leaves certain
    // internal PA/clock state unreset, causing SetTx to be silently ignored
    // on all calls after the first.  An explicit SetStandby command is
    // required by Semtech's recommended TX sequence to guarantee a clean
    // entry point regardless of the prior mode.
    _rfSwitchStandby();
    { uint8_t p = STANDBY_RC; _writeCmd(CMD_SET_STANDBY, &p, 1); }
    _inReceive = false;

    // Update packet params with the actual payload length for this transmission
    {
        uint8_t p[6] = {
            (uint8_t)(_preamble >> 8), (uint8_t)(_preamble & 0xFF),
            0x00,   // explicit header
            len,    // actual payload length
            0x01,   // CRC on
            0x00    // standard IQ
        };
        _writeCmd(CMD_SET_PKT_PARAMS, p, 6);
    }

    // Write payload into the chip's TX buffer at offset 0
    _writeBuf(0x00, data, len);

    // Configure DIO1 to signal TX_DONE; silence DIO2/DIO3
    {
        uint8_t p[8] = { 0x00, 0x01,   // irq_mask:  TX_DONE
                         0x00, 0x01,   // DIO1_mask: TX_DONE
                         0x00, 0x00,   // DIO2_mask: none
                         0x00, 0x00 }; // DIO3_mask: none
        _writeCmd(CMD_SET_DIO_IRQ, p, 8);
    }

    // Clear any pending IRQ flags
    { uint8_t p[2] = { 0xFF, 0xFF }; _writeCmd(CMD_CLEAR_IRQ_STATUS, p, 2); }

    // Switch RF path to TX, then start transmission (single-shot, no timeout)
    _rfSwitchTx();
    { uint8_t p[3] = { 0x00, 0x00, 0x00 }; _writeCmd(CMD_SET_TX, p, 3); }

    // Poll until TX_DONE IRQ fires or timeout expires
    uint32_t started = millis();
    while (millis() - started < timeoutMs) {
        if (_getIrq() & IRQ_TX_DONE) {
            _rfSwitchStandby();
            uint8_t p[2] = { 0xFF, 0xFF }; _writeCmd(CMD_CLEAR_IRQ_STATUS, p, 2);
            return true;
        }
        yield(); // allow RTOS tasks on ESP32
    }

    // Timed out — force standby
    { uint8_t p = STANDBY_RC; _writeCmd(CMD_SET_STANDBY, &p, 1); }
    _rfSwitchStandby();
    return false;
}

// ===========================================================================
// Receive
// ===========================================================================
void E22P::startReceive()
{
    // Reset packet params to max payload for RX
    {
        uint8_t p[6] = {
            (uint8_t)(_preamble >> 8), (uint8_t)(_preamble & 0xFF),
            0x00,  // explicit header
            0xFF,  // max payload
            0x01,  // CRC on
            0x00   // standard IQ
        };
        _writeCmd(CMD_SET_PKT_PARAMS, p, 6);
    }

    // Configure DIO1 to signal RX_DONE
    {
        uint8_t p[8] = { 0x00, 0x02,   // irq_mask:  RX_DONE
                         0x00, 0x02,   // DIO1_mask: RX_DONE
                         0x00, 0x00,   // DIO2_mask: none
                         0x00, 0x00 }; // DIO3_mask: none
        _writeCmd(CMD_SET_DIO_IRQ, p, 8);
    }

    // Clear any stale IRQ flags
    { uint8_t p[2] = { 0xFF, 0xFF }; _writeCmd(CMD_CLEAR_IRQ_STATUS, p, 2); }

    // Enable RF receive path, then start continuous RX (timeout = 0xFFFFFF)
    _rfSwitchRx();
    { uint8_t p[3] = { 0xFF, 0xFF, 0xFF }; _writeCmd(CMD_SET_RX, p, 3); }

    _inReceive = true;
}

bool E22P::available()
{
    if (!_inReceive) return false;

    // Fast path: poll the DIO1 pin if it was provided
    if (_dio1 != NC) {
        return digitalRead(_dio1) == HIGH;
    }

    // Slow path: read IRQ status over SPI
    return (_getIrq() & IRQ_RX_DONE) != 0;
}

uint8_t E22P::readData(uint8_t* buf, uint8_t maxLen, int8_t* rssi, int8_t* snr)
{
    // GetRxBufferStatus: [status, payloadLen, rxBufPtr]
    uint8_t bstat[3] = { 0 };
    _readCmd(CMD_GET_RX_BUF_STATUS, bstat, 3);
    uint8_t payloadLen = bstat[1];
    uint8_t startPtr   = bstat[2];

    if (payloadLen == 0) return 0;

    uint8_t readLen = (payloadLen < maxLen) ? payloadLen : maxLen;
    _readBuf(startPtr, buf, readLen);

    // GetPacketStatus (LoRa): [status, rssiPkt, snrPkt, signalRssiPkt]
    // rssiPkt: RSSI (dBm) = −rssiPkt / 2
    // snrPkt:  SNR  (dB)  = (signed)snrPkt / 4
    if (rssi != nullptr || snr != nullptr) {
        uint8_t pstat[4] = { 0 };
        _readCmd(CMD_GET_PKT_STATUS, pstat, 4);
        if (rssi) *rssi = -(int8_t)(pstat[1] >> 1);
        if (snr)  *snr  = (int8_t)pstat[2] / 4;
    }

    // Clear IRQ flags so available() returns false until the next packet
    { uint8_t p[2] = { 0xFF, 0xFF }; _writeCmd(CMD_CLEAR_IRQ_STATUS, p, 2); }

    // In continuous-RX mode the chip stays in RX without a new startReceive()
    return readLen;
}

uint16_t E22P::getIrqFlags()
{
    return _getIrq();
}

// ===========================================================================
// setTxPower()
// ===========================================================================
void E22P::setTxPower(int8_t dbm)
{
    // Ensure the chip is in STANDBY_RC before updating TX parameters.
    { uint8_t p = STANDBY_RC; _writeCmd(CMD_SET_STANDBY, &p, 1); }
    _inReceive = false;

    uint8_t p[2] = { static_cast<uint8_t>(dbm), PA_RAMP_40US };
    _writeCmd(CMD_SET_TX_PARAMS, p, 2);
}

// ===========================================================================
// Sleep
// ===========================================================================
void E22P::sleep()
{
    // Turn off the RF switch before commanding sleep.
    _rfSwitchStandby();

    // Settle to STANDBY_RC first — required before SetSleep.
    { uint8_t p = STANDBY_RC; _writeCmd(CMD_SET_STANDBY, &p, 1); }
    _inReceive = false;

    // SetSleep with warm-start bit (0x04): device config is retained in RAM.
    // begin() does a full hardware reset on the next wake, so warm vs cold
    // start is functionally equivalent here; warm start matches the Semtech SDK.
    // IMPORTANT: _waitBusy() must NOT be called after this command — the BUSY
    // line is not driven while the chip is in sleep mode.
    { uint8_t p = 0x04; _writeCmd(CMD_SET_SLEEP, &p, 1); }
}

// ===========================================================================
// SPI helpers
// ===========================================================================

void E22P::_spiBegin() {
    _spi.beginTransaction(_spiSettings);
    digitalWrite(_nss, LOW);
}

void E22P::_spiEnd() {
    digitalWrite(_nss, HIGH);
    _spi.endTransaction();
}

void E22P::_waitBusy(uint32_t timeoutMs) {
    uint32_t t0 = millis();
    while (digitalRead(_busy) == HIGH) {
        if ((millis() - t0) >= timeoutMs) break;
        yield();
    }
}

// Write: [CS_L] [cmd] [d0..dn] [CS_H]
void E22P::_writeCmd(uint8_t cmd, const uint8_t* d, uint8_t n) {
    _waitBusy();
    _spiBegin();

    _spi.transfer(cmd);
    for (uint8_t i = 0; i < n; i++) _spi.transfer(d[i]);
    _spiEnd();
}

// Read: [CS_L] [cmd] → [NOP × n → buf[0..n-1]] [CS_H]
// buf[0] = chip status byte; actual data starts at buf[1].
void E22P::_readCmd(uint8_t cmd, uint8_t* buf, uint8_t n) {
    _waitBusy();
    _spiBegin();
    _spi.transfer(cmd);
    for (uint8_t i = 0; i < n; i++) buf[i] = _spi.transfer(0x00);
    _spiEnd();
}

// WriteRegister: [CS_L] [0x0D] [addrH] [addrL] [d0..dn] [CS_H]
void E22P::_writeReg(uint16_t addr, const uint8_t* d, uint8_t n) {
    _waitBusy();
    _spiBegin();
    _spi.transfer(CMD_WRITE_REG);
    _spi.transfer((uint8_t)(addr >> 8));
    _spi.transfer((uint8_t)(addr & 0xFF));
    for (uint8_t i = 0; i < n; i++) _spi.transfer(d[i]);
    _spiEnd();
}

// ReadRegister: [CS_L] [0x1D] [addrH] [addrL] [NOP] [NOP × n → buf] [CS_H]
// The extra NOP after the address produces the status byte (discarded).
void E22P::_readReg(uint16_t addr, uint8_t* buf, uint8_t n) {
    _waitBusy();
    _spiBegin();
    _spi.transfer(CMD_READ_REG);
    _spi.transfer((uint8_t)(addr >> 8));
    _spi.transfer((uint8_t)(addr & 0xFF));
    _spi.transfer(0x00); // NOP → status byte (discarded)
    for (uint8_t i = 0; i < n; i++) buf[i] = _spi.transfer(0x00);
    _spiEnd();
}

// WriteBuffer: [CS_L] [0x0E] [offset] [d0..dn] [CS_H]
void E22P::_writeBuf(uint8_t offset, const uint8_t* d, uint8_t n) {
    _waitBusy();
    _spiBegin();
    _spi.transfer(CMD_WRITE_BUFFER);
    _spi.transfer(offset);
    for (uint8_t i = 0; i < n; i++) _spi.transfer(d[i]);
    _spiEnd();
}

// ReadBuffer: [CS_L] [0x1E] [offset] [NOP] [NOP × n → buf] [CS_H]
void E22P::_readBuf(uint8_t offset, uint8_t* buf, uint8_t n) {
    _waitBusy();
    _spiBegin();
    _spi.transfer(CMD_READ_BUFFER);
    _spi.transfer(offset);
    _spi.transfer(0x00); // NOP → status byte (discarded)
    for (uint8_t i = 0; i < n; i++) buf[i] = _spi.transfer(0x00);
    _spiEnd();
}

// GetIrqStatus: [CS_L] [0x12] → [status, IRQ_MSB, IRQ_LSB] [CS_H]
uint16_t E22P::_getIrq() {
    uint8_t buf[3] = { 0 };
    _readCmd(CMD_GET_IRQ_STATUS, buf, 3);
    // buf[0] = chip status, buf[1] = IRQ[15:8], buf[2] = IRQ[7:0]
    return (uint16_t)(buf[1] << 8) | buf[2];
}

// ===========================================================================
// Module control
// ===========================================================================

void E22P::_reset() {
    digitalWrite(_rst, LOW);
    delay(1);
    digitalWrite(_rst, HIGH);
    delay(10); // allow startup before checking BUSY
    _waitBusy(3000);
}

void E22P::_wakeup() {
    // A CS toggle wakes the chip from SLEEP; harmless in STDBY_RC.
    digitalWrite(_nss, LOW);
    delayMicroseconds(500);
    digitalWrite(_nss, HIGH);
    delay(2);
}

void E22P::_rfSwitchTx() {
    if (_rxen != NC) digitalWrite(_rxen, LOW);
    if (_txen != NC) digitalWrite(_txen, HIGH);
}

void E22P::_rfSwitchRx() {
    if (_txen != NC) digitalWrite(_txen, LOW);
    if (_rxen != NC) digitalWrite(_rxen, HIGH);
}

void E22P::_rfSwitchStandby() {
    if (_txen != NC) digitalWrite(_txen, LOW);
    if (_rxen != NC) digitalWrite(_rxen, LOW);
}

// ===========================================================================
// Parameter helpers
// ===========================================================================

uint8_t E22P::_bwByte(float bwKHz) {
    if (bwKHz <=   7.8f) return 0x00;
    if (bwKHz <=  10.4f) return 0x08;
    if (bwKHz <=  15.6f) return 0x01;
    if (bwKHz <=  20.8f) return 0x09;
    if (bwKHz <=  31.25f) return 0x02;
    if (bwKHz <=  41.7f) return 0x0A;
    if (bwKHz <=  62.5f) return 0x03;
    if (bwKHz <= 125.0f) return 0x04;
    if (bwKHz <= 250.0f) return 0x05;
    return 0x06; // 500 kHz
}

// LDRO must be enabled when the symbol duration exceeds 16.384 ms.
// T_sym = 2^SF / (BW_Hz) = 2^SF / (bwKHz * 1000)
bool E22P::_calcLdro(uint8_t sf, float bwKHz) {
    float symTimeMs = (float)(1UL << sf) / (bwKHz * 1000.0f) * 1000.0f;
    return symTimeMs > 16.384f;
}
