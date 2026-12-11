# Škoda Octavia II diagnostics

Windows diagnostics app for the Octavia II (1Z), tested with a 1.9 TDI BXE and an STM32 NUCLEO-G474RE. Read live engine data, view and clear module fault codes, and record CSV logs.

## Hardware

Use the **SparkFun CAB-10087 OBD-II to DB9 cable**, a **3.3 V-compatible CAN transceiver**, and a **NUCLEO-G474RE** connected to the PC by ST-LINK USB. [Buy the CAB-10087 from RLX](https://rlx.sk/en/usb-ethernet-spi-i2c/2121-obd-ii-to-db9-cable-sparkfun-cab-10087.html) · [Wiring diagram](wiring.png)

| From | To |
|---|---|
| DB9 pin 3 (OBD-II pin 6) | Transceiver CANH |
| DB9 pin 5 (OBD-II pin 14) | Transceiver CANL |
| DB9 pin 1 (OBD-II pin 5) | Transceiver and Nucleo GND |
| Nucleo PA12 (CN10 pin 12) | Transceiver TXD |
| Nucleo PA11 (CN10 pin 14) | Transceiver RXD |

Leave DB9 pin 9 (vehicle battery voltage) open. Disable any 120 Ω termination on the transceiver for the in-car connection. The cable carries CAN signals through its DB9 connector. Keep it away from RS-232 ports.

## Get started

1. Build the firmware with `.\tools\Build.ps1` and STM32CubeG4 installed. Flash `build/OctaviaOBD.bin` at `0x08000000` with STM32CubeProgrammer.
2. Download `OctaviaDiagnostics-win-x64.zip` from [GitHub Releases](https://github.com/kurta999/STM32G4Can/releases), extract it, and run `OctaviaDiagnostics.exe`.
3. With the ignition on, select the Nucleo’s ST-LINK COM port, click **Connect**, and choose **Scan engine** or **Vehicle modules**.

## Screenshots

| Live engine | Module scan |
|---|---|
| ![Live engine readings and fault codes](docs/screenshots/engine-live.jpg) | ![Vehicle modules and engine fault details](docs/screenshots/vehicle-modules.jpg) |
| **Driver door** | **Follow-up after clearing engine faults** |
| ![Driver-door controller identification](docs/screenshots/driver-door.jpg) | ![Follow-up engine fault scan](docs/screenshots/engine-after-clear.jpg) |

## App build and releases

```powershell
dotnet publish Desktop/OctaviaDiagnostics.csproj -c Release -r win-x64 --self-contained -o build/app
```

GitHub Actions builds the portable Windows x64 ZIP on pull requests and pushes to `main`. Push a version tag such as `v1.5.0` to publish the ZIP to GitHub Releases automatically.
