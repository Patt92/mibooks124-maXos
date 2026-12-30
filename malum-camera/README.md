# Pictures from the front camera

`malum-camerad` turns the sensor's raw frames into the pictures macOS's programs show. It sleeps until a program wants the camera.

| Part | Does |
|---|---|
| [camera_sc8180x.cpp](../malum-kext/mibooks/camera_sc8180x.cpp) | Power, clocks, sensor and receiver; raw frames through `/dev/malum-camera`. |
| [camera_service.cpp](../malum-kext/mibooks/camera_service.cpp) | The camera macOS sees. It lends its picture memory to `malum-camerad`, so nothing is copied. |
| `malum-camerad.m` | Takes frame after frame from the first wish for pictures to the last. |
| `develop.m` | Two GPU programs: one turns the frame upright and averages out noise where nothing moves, one makes colours and writes 2vuy (BT.709). |
| `light.h` | Exposure, gain and white balance from a coarse look at every fourth picture. |

Exposures are whole waves of 50 Hz lamps, so that they do not flicker. In the dark one takes 50 ms, which leaves 20 pictures a second in place of 30.
Pictures are not mirrored; programs mirror their own preview.

The image build installs it. The boot argument `malum_camera=0` turns the camera off. The log is `/private/var/log/malum-camerad.log`. With a kernel that has no
such device the program ends and stays off.

## Test

`tests/camera_light_test.c` checks exposure and white balance on the host. `develop-test OUT.2vuy RAW...` develops recorded frames on the tablet and prints
the time each took.
