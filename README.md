# Atlas System


The Atlas tracking system is a simple 433mhz tracking solution for 80+km rocketry flights. It use a GNSSStore mosaic-G5 Mic RTK GNSS receiver, and a Ebyte 30dbm SX1262 module.

## Features
- Mosaic G5 for 80+km tracking, shutoff when not in use.
- Ebyte E22P-433N30S LoRa module.
- Flash logging at 2 Hz.
- Compatible with the Mega3080 as a piggyback.
- Power prioritization - JST Lipo Connector > Mega3080 > USB.
- 16-24 hr battery life on a 500mAh with sleep on landing.
- Supplied by 1S Lipo (up to 5v), Adafruit/Altus Polarity.

## State Machine
To maximize reliability while minizing power consumption, a simple launch detection scheme of Acknowledgements from the ground station is used. 3 states are in use: **PAD**, **LAUNCHED**, and **LANDED**.

### Pad:
- Held in pad mode when a serial port is opened, or when an Ack from the ground station is received. Can transition to this state if Acks are received in **Launched** or **Landed** mode.
- Transmits every **10** seconds at **16 dbm**.
- Serial port open, can offload/delete data, change frequency, etc..
- **GPS Off**.

### Launched:
- Transitions to pad mode when serial port closed and no acks from the GS in 3 transmissions.
- Transmits every **2.5** seconds at **24 dbm**.
- Serial port closed.
- **GPS On**.

### Landed:
- Transitions to this state after EITHER: 
    - 15 minutes in **Launched** AND Altitude < 3km MSL AND Velocity < 2 m/s for 30 consecutive samples AND GPS fixed
    - 30 minutes in **Launched** AND GPS fixed
- Transmits every **30 seconds** at **24 dbm**
- **GPS Off**. Transmits last acquired position.

## Ground Station
Ground station software is an electron-based executable. It can manage the ground station, receive data, configure to enable or disable Acks, download data from the tracker, and configure frequencies. 

## Hardware
The hardware is available as the RedundantMosaicTracker in my OshTelemega (Mega3080) Repository. It is currently in a weird state due to intermittent changes with power delivery, and also intentions to minaturize. 

## Future Improvements 
- Smaller, Lower Power Version using a 22dbm Transmitter - 30dbm was encouraged by New Zealand flights on a modified Telemega, but the Telemega's CC1200 sensitivity is much worse than SX1262s (up to 20dbm worse), and thus 30dbm is not necessary. In fact, current code only uses 24dbm. 
- Power delivery optimizations in general
- Some kind of mobile app rather than ESP32 hosted website
- Eventual Iridium SATCOM integration?