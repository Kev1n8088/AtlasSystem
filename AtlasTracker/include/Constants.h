#ifndef CONSTANTS_H
#define CONSTANTS_H
// Pin definitions

#define NEOPIXEL_PIN PB_4
#define VDIV PA_9   // battery sense, through a 2:1 resistive divider
#define VDIV_RADIO 2.0f // Multiply measurement by this to get actual voltage

#define GPS_BAUD_RATE 115200
#define GPS_RX PA_3
#define GPS_TX PA_2

// GPS_ENABLE is driven directly via STM32 HAL (see gpsEnableInit/gpsEnableSet
// in main.cpp), not through pinMode()/digitalWrite(), so it is expressed as
// a HAL port/pin pair rather than an Arduino PinName.
#define GPS_ENABLE_PORT GPIOB
#define GPS_ENABLE_PIN  GPIO_PIN_5
#define GPS_POWERUP_DELAY_MS 4000  // settle time after enabling GPS power before talking over UART

#define SPI_MOSI PB_15
#define SPI_MISO PB_14
#define SPI_SCK  PB_13

#define RADIO_CS PC14
#define RADIO_BSY PC13
#define RADIO_RST PC15
#define RADIO_TXEN PB2
#define RADIO_RXEN PA8
#define RADIO_DIO1 PA5
// RADIO_DIO2 removed: unused by the E22P driver and PA9 is now wired to VDIV (battery sense).

#define FLASH_CS PB_11
#define FLASH_SCK PB_10
#define FLASH_IO0 PB_1
#define FLASH_IO1 PB_0
#define FLASH_IO2 PA_7
#define FLASH_IO3 PA_6

#define PAD_DBM -2
#define LAUNCHED_DBM 6 //TODO: CHANGE THIS TO 6 WHEN NOT BENCH TESTING!
#define LANDED_DBM 6 //TODO: CHANGE THIS TO 6 WHEN NOT BENCH TESTING!

#define PAD_RATE_MS 10000
#define LAUNCHED_RATE_MS 2500
#define LANDED_RATE_MS 30000

#define RX_WINDOW_MS 500

#define LANDED_SLOW_COUNT 30 //require <2m/s for 30 seconds before declaring landed
#define LANDED_ALTITUDE_M 3000 //require altitude <3000m before declaring landed

//TODO: Define iridium connection, not super critical

#endif // CONSTANTS_H  