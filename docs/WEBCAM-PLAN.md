# Front camera of the Mi Book S: plan

Photo Booth shows the front camera. Only that one is wanted. The rear one (Samsung S5K3L6, I2C 0x10, CSI PHY 0) stays without power and without a driver, as no
Mac has one.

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

The sensor gets 19.2 MHz from the crystal in place of 24 MHz and multiplies it by 91 in place of 73, so its link runs at 436.8 MHz and it gives up to 30
pictures a second; it reads about 2000 lines per picture also for 720. Decoder, link and writer run
at 400 MHz from PLL 0 and PLL 3 of the camera clock controller. The camera's 16 streams have a bank of their own in the system SMMU that holds only the
frame's memory, at its physical address. The black level is about 16 of 1023.

## Way into macOS

macOS 27 loads no camera plug-ins from /Library any more. `com.apple.cmio.videodriverkithostextension`, which always runs, hosts cameras whose drivers
offer the VideoDriverKit user client. The kext publishes a service with that interface ([camera_service.cpp](../malum-kext/mibooks/camera_service.cpp),
[cmio_camera.hpp](../malum-kext/cmio_camera.hpp)), so no signed camera extension is needed, and macOS keeps asking for permission and showing its camera
indicator. Only a program with that service's private entitlement may connect. Read from the program of 26C91 and confirmed by a run:

- The service has the property `IOUserVideoDriverUserClientProperties` with `IOClass` IOUserUserClient and `IOUserClass` IOUserVideoDriverUserClient.
- user client type 'CVid' (0x43566964); 0 open; asynchronous 2, 3, 4, 26: queue, properties, configuration changed, picture ready (device, time, stream)
- 5 perform and 6 abort a configuration change; 7 to 13: names of the time, status, queue, frame and control memory and their count, for
  IOConnectMapMemory64
- 14 start, 15 stop; 16 to 20: has, is settable, size, get and set of a property; 25 input notification
- Strings are binary-serialized; the names of device and stream have to be UUIDs. Pixel formats: 2vuy, BGRA, ARGB.
- A picture goes out as an entry of the output queue and its buffer comes back through the input queue.

## Order of work

1. Done: the sensor answers with its chip id 0x5035 and is switched off again. [camera_sc8180x.cpp](../malum-kext/mibooks/camera_sc8180x.cpp),
   the boot argument `malum_camera=0` turns it off.
2. Raw frames of 1280 x 720 reach memory through decoder 0 (0x0acb3000), raw path 0 and write client 0 of image writer 0 (0x0acaf000).
   `/dev/malum-camera` takes one, or one after the other through five buffers ([camera_device.h](../malum-kext/mibooks/camera_device.h)). The decoder's generator (bytes counting up, 0x55/0xaa)
   arrives complete, and the sensor's own colour pattern comes over the link with the right colours; the first pixel is blue (BGGR). A lit room is
   recognisable, with exposure and gain acting in proportion. The sensor's picture is upside down and has to be turned by 180 degrees, but not
   mirrored: macOS's programs mirror their own preview.
3. Done: black level, white balance and demosaicing on the GPU, and exposure control ([malum-camera](../malum-camera/README.md)). In room light at 16 times gain, signal to noise is 9.6 with
   32 ms of exposure, 11.4 with 51 ms and 15.1 with 102 ms; the mean of four pictures of 51 ms reaches 20.2, but what moves leaves shadows, so it has to be
   left out.
4. Service for macOS: Photo Booth shows the sensor's pictures. CoreImage asks its Metal textures whether they are drawables, so the Metal plug-in has to answer
   that. Still open: QuickTime, Safari and Teams, each of which needs the user's permission first.
5. Done: the sensor has power only while a program uses the camera.
