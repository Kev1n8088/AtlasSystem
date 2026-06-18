/**
 * E22P.h — Arduino/PlatformIO driver for EBYTE E22P modules (SX1262 / SX1268)
 *
 * Mirrors the initialization sequence from the official Semtech SX126x driver
 * reference implementation included with the E22P-433MBH-SC demo project.
 *
 * Pin connections required:
 *   NSS  — SPI chip-select (output)
 *   RST  — Reset (output)
 *   BUSY — Busy indicator (input)
 *   TXEN — RF switch TX enable (output)
 *   RXEN — RF switch RX enable (output)
 *   DIO1 — IRQ / packet-done (input, optional but recommended)
 *
 * Usage (433 MHz, SF11, BW500, CR4/5, E22P defaults):
 *   E22P radio(NSS, RST, BUSY, TXEN, RXEN, DIO1);
 *   radio.begin();
 *   radio.startReceive();
 *   if (radio.available()) {
 *     uint8_t buf[255]; int8_t rssi, snr;
 *     uint8_t len = radio.readData(buf, sizeof(buf), &rssi, &snr);
 *   }
 */

#pragma once
#include <Arduino.h>
#include <SPI.h>

class E22P {
public:
    /** Sentinel value meaning "pin not connected / not used". */
    static constexpr uint8_t NC = 0xFF;

    /**
     * Constructor.
     * @param nss   SPI chip-select pin (active-low)
     * @param rst   Hardware reset pin (active-low pulse)
     * @param busy  Busy pin (HIGH = chip busy)
     * @param txen  RF switch TX-enable pin
     * @param rxen  RF switch RX-enable pin
     * @param dio1  DIO1 / IRQ pin (optional, improves available() efficiency)
     * @param spi   SPI bus to use (defaults to the global SPI object)
     */
    E22P(uint8_t nss, uint8_t rst, uint8_t busy,
         uint8_t txen, uint8_t rxen,
         uint8_t dio1 = NC,
         SPIClass& spi = SPI);

    /**
     * Initialise the module with E22P-specific defaults.
     *
     * Follows the exact sequence from the Semtech reference demo:
     *   reset → wakeup → standby RC → DCDC → DIO2 as IRQ →
     *   DIO3 as TCXO @ 3.3 V → calibrate all → packet type LoRa →
     *   set frequency → calibrate image → PA config → TX params →
     *   fallback mode → RX gain → LoRa mod params → LoRa pkt params →
     *   buffer base address → sync word.
     *
     * @param freqHz    Carrier frequency in Hz   (default 433 000 000)
     * @param sf        Spreading factor 5–12      (default 11)
     * @param bwKHz     Bandwidth in kHz            (default 500.0)
     * @param cr        Coding-rate denominator 5–8 (default 5 → 4/5)
     * @param syncWord  1-byte LoRa sync word       (default 0x14, E22P custom)
     * @param power     Chip-level TX power in dBm  (default 12, before external PA)
     * @param preamble  Preamble length in symbols  (default 8)
     * @param sck       SPI clock pin (NC = use bus default, e.g. STM32 custom pins)
     * @param miso      SPI MISO pin  (NC = use bus default)
     * @param mosi      SPI MOSI pin  (NC = use bus default)
     * @returns true on success
     */
    bool begin(uint32_t freqHz   = 433000000UL,
               uint8_t  sf       = 11,
               float    bwKHz    = 500.0f,
               uint8_t  cr       = 5,
               uint8_t  syncWord = 0x14,
               int8_t   power    = 8,
               uint16_t preamble = 8,
               uint8_t  sck      = NC,
               uint8_t  miso     = NC,
               uint8_t  mosi     = NC);

    /**
     * Transmit a packet (blocking).
     * Automatically handles RF switch and restores STANDBY_RC.
     * @param data      Pointer to payload bytes
     * @param len       Payload length (1–255)
     * @param timeoutMs Maximum wait for TX_DONE IRQ in ms
     * @returns true if packet was transmitted successfully
     */
    bool transmit(const uint8_t* data, uint8_t len,
                  uint32_t timeoutMs = 3000);

    /**
     * Put the chip into continuous-receive mode (non-blocking).
     * Sets RF switch RXEN=HIGH, TXEN=LOW and issues SetRx(continuous).
     * Call this once then poll available() / readData() in a loop.
     */
    void startReceive();

    /**
     * Returns true when a complete packet has been received.
     * Uses DIO1 pin if configured, otherwise reads IRQ status via SPI.
     * Does NOT consume the packet.
     */
    bool available();

    /**
     * Read the last received packet into buf.
     * Clears the IRQ so the chip can receive the next packet.
     * In continuous-RX mode the chip keeps listening; call startReceive()
     * again only if you want to re-enter RX from standby.
     *
     * @param buf     Output buffer (must be at least maxLen bytes)
     * @param maxLen  Maximum bytes to copy
     * @param rssi    If non-null, receives RSSI in dBm (typically negative)
     * @param snr     If non-null, receives SNR in dB (signed)
     * @returns Number of bytes written to buf (0 on error)
     */
    uint8_t readData(uint8_t* buf, uint8_t maxLen,
                     int8_t* rssi = nullptr,
                     int8_t* snr  = nullptr);

    /**
     * Read the current IRQ flags register (16-bit bitmask).
     * Useful for debugging; does not clear the flags.
     */
    uint16_t getIrqFlags();

    /**
     * Update the TX output power without a full re-initialisation.
     * Issues SetStandby (STDBY_RC) then SetTxParams.  Call before transmit()
     * to change power on the fly (e.g. switching between flight states).
     * Valid range: −9 to +22 dBm for SX1262/SX1268.
     */
    void setTxPower(int8_t dbm);

    /**
     * Put the SX1262 into its lowest-power sleep state (~0.9 µA).
     * Turns off the RF switch, issues SetStandby then SetSleep (warm start).
     * Do NOT call any other methods until begin() is called to reinitialise.
     */
    void sleep();

    // ------------------------------------------------------------------
    // IRQ flag bit positions (subset of SX126x IRQ mask)
    // ------------------------------------------------------------------
    static constexpr uint16_t IRQ_TX_DONE  = 0x0001;
    static constexpr uint16_t IRQ_RX_DONE  = 0x0002;
    static constexpr uint16_t IRQ_CRC_ERR  = 0x0040;
    static constexpr uint16_t IRQ_TIMEOUT  = 0x0200;

private:
    // Pin numbers
    uint8_t   _nss, _rst, _busy, _txen, _rxen, _dio1;
    SPIClass& _spi;

    // Cached configuration (stored for re-use in transmit / startReceive)
    uint16_t _preamble = 8;

    // State
    bool _inReceive = false;

    // ---- Low-level SPI helpers -------------------------------------------

    static const SPISettings _spiSettings;

    /** Assert CS and begin SPI transaction. */
    void _spiBegin();
    /** Deassert CS and end SPI transaction. */
    void _spiEnd();

    /**
     * Wait until the BUSY pin goes LOW (chip is ready).
     * @param timeoutMs Maximum wait in ms before giving up.
     */
    void _waitBusy(uint32_t timeoutMs = 3000);

    /**
     * Write a command + optional parameter bytes.
     * Protocol: [CS_L] wait_busy [cmd][d0..dn] [CS_H]
     */
    void _writeCmd(uint8_t cmd, const uint8_t* d = nullptr, uint8_t n = 0);

    /**
     * Send a command and read n response bytes (status + data).
     * Protocol: [CS_L] wait_busy [cmd] [NOP x n → buf[0..n-1]] [CS_H]
     * buf[0] is always the chip-status byte; actual data starts at buf[1].
     */
    void _readCmd(uint8_t cmd, uint8_t* buf, uint8_t n);

    /** Write n bytes to a 16-bit register address. */
    void _writeReg(uint16_t addr, const uint8_t* d, uint8_t n);

    /** Read n bytes from a 16-bit register address. */
    void _readReg(uint16_t addr, uint8_t* buf, uint8_t n);

    /** Write n bytes into the TX/RX data buffer at a given offset. */
    void _writeBuf(uint8_t offset, const uint8_t* d, uint8_t n);

    /** Read n bytes from the TX/RX data buffer at a given offset. */
    void _readBuf(uint8_t offset, uint8_t* buf, uint8_t n);

    /** Read the 16-bit IRQ status register without clearing it. */
    uint16_t _getIrq();

    // ---- Module control --------------------------------------------------

    /** Pulse RST low for 1 ms, then wait for BUSY to go low. */
    void _reset();

    /**
     * CS-toggle wakeup (needed if chip was put to sleep).
     * Safe to call from STDBY_RC as well.
     */
    void _wakeup();

    /** Drive TXEN=HIGH, RXEN=LOW for the RF switch. */
    void _rfSwitchTx();

    /** Drive RXEN=HIGH, TXEN=LOW for the RF switch. */
    void _rfSwitchRx();

    /** Drive both TXEN=LOW and RXEN=LOW (idle / standby). */
    void _rfSwitchStandby();

    // ---- Parameter helpers -----------------------------------------------

    /**
     * Convert a bandwidth in kHz to the SX126x SetModulationParams byte.
     * Rounds down to the nearest supported BW.
     */
    uint8_t _bwByte(float bwKHz);

    /**
     * Return true when Low Data Rate Optimisation must be enabled.
     * Required when symbol duration > 16.384 ms  (2^SF / BW_Hz > 16.384e-3).
     */
    bool _calcLdro(uint8_t sf, float bwKHz);
};
