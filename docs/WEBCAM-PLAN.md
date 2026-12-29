# Front camera of the Mi Book S: plan

Step 1 of the work below runs on the device; there are no pictures yet. Only the front camera is wanted. The rear one (Samsung S5K3L6, I2C 0x10, CSI PHY 0) stays without power and
without a driver, as no Mac has one.

## Hardware (live device tree, GooglebookOS modules of kernel 6.18)

| Part | Value |
| --- | --- |
| Sensor | GalaxyCore GC5035, I2C address 0x37, chip id 0x5035 expected |
| Control bus | CCI at 0x0ac4a000, bus 1, 100 kHz |
| Clock to the sensor | camera clock output 0x67 of the camera clock controller (0x0ad00000), 24 MHz, on pin 15 |
| Power | L14A 1.8 V (I/O), L1A 1.2 V (core), L10A 2.85 V (analog); power-down pin 131, reset pin 12 |
| Data | CSI PHY 2 (0x0ac67000), two lanes, link 438 MHz |
| Modes | 2592x1944, 1296x972, 1280x720, 10-bit Bayer; tables in `a51_gc5035.ko`, `.rodata` |
| Receiver | qcom-camss: decoder (CSID) and image front end (VFE), raw output through an RDI |

The power manager's name list lacks at least one of the three supplies; all three are switched at the power chip (SPMI, chip 1, 0x4d00, 0x4000, 0x4900), which
holds 1800, 1200 and 2856 mV from the start. L14A is shared with the rear camera; its reset and power pins (22, 125) must stay in the off state.

## Way into macOS

macOS 27 loads no camera plug-ins from /Library any more. `com.apple.cmio.videodriverkithostextension`, which already runs, hosts cameras whose drivers
offer the VideoDriverKit user client. The kext publishes a service with that interface, so no signed camera extension is needed, and macOS keeps asking
for permission and showing its camera indicator. Read from the program of 26C91, not yet confirmed by a run:

- user client type 'CVid' (0x43566964)
- 0 open; asynchronous 2, 3, 4, 26: notifications
- 5 perform and 6 abort a configuration change
- 7 to 13: ids of the time stamp, client status, queue, frame and control buffers and their count, for IOConnectMapMemory64
- 14 start, 15 stop; 16 to 20: has, is settable, size, get and set of a property; 25 input notification

## Order of work

1. Done: the sensor answers with its chip id 0x5035 and is switched off again. [camera_sc8180x.cpp](../malum-kext/mibooks/camera_sc8180x.cpp),
   boot argument `malum_camera=1`, off by default. The sensor and the control bus ran from the 19.2 MHz crystal, not yet from 24 MHz.
2. One raw frame in memory, from the sensor's or the decoder's test pattern first, then a real one.
3. Picture: black level, white balance, demosaicing and exposure control, on the GPU where possible.
4. Service for macOS; test with Photo Booth, FaceTime and Safari.
5. Sensor powered only while a program uses the camera.
