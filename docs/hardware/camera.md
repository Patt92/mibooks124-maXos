# Camera

| Feature | Status |
|---|---|
| Front camera | ❌ |

## What is intended

- **Front camera:** a GalaxyCore GC5035 behind the chip's camera receiver. The kernel driver is to offer the interface macOS' own camera service expects,
  so that permissions and the camera indicator stay macOS' business. The [plan](../WEBCAM-PLAN.md) has the wiring, the interface and the steps.
- **Rear camera:** it stays without power and without a driver on purpose, as no Mac has one.
