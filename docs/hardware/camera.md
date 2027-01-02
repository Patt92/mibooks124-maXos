# Camera

| Feature | Status |
|---|---|
| Front camera in macOS' programs, 1280 × 720, smooth picture | ✅ |
| Its light, on only while a program uses the camera | ✅ |
| Exposure, white balance and noise reduction | ✅ |
| Rear camera | Off on purpose, as no Mac has one |

## How it works

The sensor is a GalaxyCore GC5035 behind the chip's camera receiver. The kernel driver offers the interface macOS' own camera service expects, so permissions
and the camera indicator stay macOS' business. The [GPU](gpu.md) makes the pictures from the raw frames ([malum-camera](../../malum-camera/README.md)). The
[plan](../WEBCAM-PLAN.md) has the wiring and the interface.

The camera gives 30 pictures a second, and 20 in the dark, where it exposes longer. While Photo Booth showed it in a dim room, `malum-camerad` and macOS'
camera service took 2 and 2.5 percent of one core, and 2085 pictures in a row came without a loss. Unused, the sensor has no power and both take nothing.

The light next to the camera hangs on the sensor's power: it goes on when a program starts the camera and off when the last one is done.

The rear camera has no driver and stays without power.

System Information shows the model as "my model". That is fixed text in Apple's camera service, which does not ask the driver.
