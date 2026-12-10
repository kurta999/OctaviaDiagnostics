# Škoda Octavia II OBD-II on STM32 Nucleo

The NUCLEO-G474RE reads standard emissions diagnostics over Classical CAN at 500 kbit/s with 11-bit or 29-bit ISO 15765-4 addressing. The Windows console uses the Nucleo's ST-LINK USB virtual COM port. The reader supports VIN, confirmed/pending/permanent emissions trouble codes, the MIL and monitor status bytes, and supported live engine PIDs. The `vag` command also reads identification and stored faults from an engine ECU that supports VW TP 2.0 with KWP2000. [Octavia 1Z CAN reference](https://www.ross-tech.com/vcds/canbus.html) · [SAE J1979 on CAN](https://docs.etas.com/inca/docs/V7.6.1/EN/Subsystems/ODX/Content/Topics/OBDonCAN.htm) · [VW TP 2.0 reference](https://icanhack.nl/knowledge-base/diagnostics/vw-tp20/)

## Cable and wiring

![DB9-to-Nucleo wiring](wiring.svg)

The table gives the pin numbers printed on the **female cable DB9** and the corresponding OBD-II plug. Looking into the female socket holes with five holes on top, the rows read **5 4 3 2 1** and **9 8 7 6** from left to right. A male plug viewed from its mating face is mirrored. Use the molded pin numbers on the breakout. [CAB-10087 pinout](https://rlx.sk/en/usb-ethernet-spi-i2c/2121-obd-ii-to-db9-cable-sparkfun-cab-10087.html) · [Female DB9 mating-face reference](https://portal.ct.gov/despp/-/media/despp/dset/cts/cisa-resources/nifog_final_03dec24.pdf#page=171)

| Cable signal | OBD-II | DB9 female | Connect to |
|---|---:|---:|---|
| Signal ground | 5 | 1 | Transceiver GND and Nucleo GND |
| Chassis ground | 4 | 2 | Leave open for this setup |
| CAN High | 6 | 3 | Transceiver CANH |
| K line | 7 | 4 | Leave open |
| CAN Low | 14 | 5 | Transceiver CANL |
| J1850 BUS− | 10 | 6 | Leave open |
| J1850 BUS+ | 2 | 7 | Leave open |
| L line | 15 | 8 | Leave open |
| Battery supply | 16 | 9 | Leave open |

| NUCLEO-G474RE | Connect to |
|---|---|
| CN10 pin **12**, PA12 (FDCAN1 TX) | Transceiver **TXD** input, also labeled D or CTX |
| CN10 pin **14**, PA11 (FDCAN1 RX) | Transceiver **RXD** output, also labeled R or CRX |
| CN10 pin **20**, GND | Transceiver GND |
| ST-LINK USB connector | PC USB |

Use a CAN transceiver with 3.3 V-compatible logic. Verify the module supply and mode-select pins against its markings or datasheet. As one example, a TCAN1042HV-Q1 uses 5 V VCC, 3.3 V VIO and STB low for normal mode. On this Nucleo, CN7 pin 18 provides 5 V and CN7 pin 16 provides 3.3 V from USB when configured for ST-LINK power. Disable any on-module 120 Ω termination for the in-car connection. The DB9 cable carries automotive signals. Keep it away from PC RS-232 ports and MCU GPIO. [Nucleo UM2505, §8.4](https://www.st.com/resource/en/user_manual/dm00556337-stm32g4-nucleo64-boards-mb1367-stmicroelectronics.pdf#page=32) · [TI TCAN1042HV-Q1](https://www.ti.com/product/TCAN1042HV-Q1)

## Build and flash

The project uses the locally installed STM32CubeG4 HAL, CMSIS, startup file, and board linker script. It builds with Arm GNU GCC, CMake and Ninja. On Windows, the build script locates the tools bundled with STM32CubeIDE or on PATH. It defaults to CubeG4 V1.6.3 and CubeIDE 2.2.0. Use the script's `-CubeG4` or `-CubeIde` parameters for other installation paths. [STM32CubeG4](https://github.com/STMicroelectronics/STM32CubeG4)

```powershell
.\tools\Build.ps1
$programmer = 'C:\Program Files\STMicroelectronics\STM32Cube\STM32CubeProgrammer\bin\STM32_Programmer_CLI.exe'
& $programmer -c port=SWD freq=1000 -w .\build\OctaviaOBD.bin 0x08000000 -v -rst
```

The build produces `build/OctaviaOBD.elf` (with debug symbols), `build/OctaviaOBD.bin`, and `build/OctaviaOBD.map`. CubeProgrammer can also flash the BIN from its GUI using start address `0x08000000`. If a previous firmware was saved under `local-backup`, the same command with that BIN restores the backed-up main flash.

## Read the car

With the car stationary, turn the ignition on. USB powers the Nucleo and supplies the serial link. Windows detected this board on **COM9**. Use **115200 baud, 8N1**, with either a serial terminal (CR or LF) or the PowerShell client.

```powershell
.\tools\Diagnose.ps1 -Port COM9 -Command info,selftest,listen
.\tools\Diagnose.ps1 -Port COM9 -Command scan
```

| Command | Result |
|---|---|
| `info` | Board, clock source and CAN configuration |
| `selftest` | Internal CAN loopback and multi-frame VIN reassembly using sample data |
| `listen` | Two-second passive frame count and CAN error status |
| `probe` | Verify an ECU answers a supported-PID request |
| `scan` | Supported PIDs, selected live data, MIL and monitor bytes, VIN, and emissions DTCs |
| `live` | A snapshot of supported engine PIDs |
| `vin` | Read VIN via service 09 PID 02 |
| `dtc` | Read confirmed, pending and permanent emissions codes |
| `vag` | Use VW TP 2.0 to read engine ECU software identification, VIN, measuring group 001 and fault memory |
| `vaglive` | Read BXE groups 001, 003, 011 and 013 using a single temporary session |
| `vagmodules` | Scan installed engine, gateway, safety and body modules |
| `vagengine`, `vaggateway`, `vagcluster`, `vagabs`, `vagairbag` | Read the selected module’s fault details and request available freeze frames |
| `vagdriverdoor`, `vagrearleftdoor` | Read door-controller identification and fault memory where the gateway can reach it |

The firmware stays idle until a command arrives. The PowerShell commands in the table send diagnostic reads and the ISO-TP flow control needed for multi-frame replies. An explicit zero-DTC ECU reply is printed as zero codes. A timeout is reported as no response. Acknowledgment by another CAN node confirms that a node received the frame. A reply with a supported-PID bitmap confirms that an OBD ECU answered. A gateway can keep its diagnostic bus quiet during `listen`. When the request is acknowledged but no ECU answers, `probe`, `scan`, and `live` can try the 11-bit functional address, the 11-bit engine ECU address, and the 29-bit functional address. Other reads use the last profile that answered, or the 11-bit functional address after boot.

If `selftest` passes but `probe` reports a CAN transmission error, check the transceiver supply and normal-mode pin, common ground, TXD/RXD, DB9 CANH/CANL, and ignition state, then repeat `probe`. If you get an acknowledged frame but no ECU response, check the same socket with a known-working OBD-II reader to verify that the gateway answers generic OBD requests. Close any other program using the COM port before starting the PowerShell client.

On the Octavia II, try the engine ECU's VW-specific diagnostic connection even if the generic request was acknowledged without a reply.

```powershell
.\tools\Diagnose.ps1 -Port COM9 -Command vag
```

The command opens a temporary diagnostic session and closes the transport channel after the reads. For the BXE layouts it decodes engine speed, injection quantity, specified duration, coolant temperature, requested and actual air mass and boost, EGR and boost-control duty cycles, and injector corrections. Boost is absolute pressure. Vehicles can return other measuring-block formulas, in which case the firmware prints raw bytes. Fault memory output shows the query variant, trouble code, and raw status byte for each returned entry.

## Windows desktop app

Open `build/OctaviaDesktop-1.5/OctaviaDiagnostics.exe` on a Windows PC with the .NET 10 Desktop Runtime. Select the ST-LINK virtual port (**COM9** on this PC), choose **Connect**, and then choose **Scan engine** with the ignition on. The dashboard shows the VIN, engine ECU software, stored faults and engine readings. **Hide VIN** masks the VIN on the engine dashboard for screenshots. Session logs and text reports may still include the VIN.

**Start live** samples the engine every five seconds and can plot any decoded signal. **Vehicle modules** runs VW TP 2.0 and UDS queries for the gateway, instrument cluster, engine, ABS, airbags and other modules. Select a module and choose **Read selected details** to request its freeze frames. The app shows present, pending or stored states when it can interpret the ECU’s status bits. It displays returned freeze-frame bytes with the associated fault code when the format supplies one. A module can respond while withholding fault memory or supplying no snapshot.

With firmware 1.5, **Clear selected faults…** becomes available after a successful fault read on the current connection. The app asks for confirmation, sends a single targeted erase request over the module’s reported protocol and re-reads fault memory. The session log retains the original response. On the tested BXE engine ECU, the engine acknowledged the KWP erase and initially reported zero fault records. A later scan found P1650 present again while P0117 stayed clear.

The driver-door controller at address **42** reported part **1T0 959 701 T**, software **2107**, and zero faults. Address **62** returned no standalone diagnostic reply on the tested car. Window movement is unavailable until an output test can be verified for the installed controller.

**Recordings** saves timestamped samples to CSV, replays at 1×, 5× or 20×, and overlays two sessions aligned by elapsed time. Each of the two chart tracks has its own signal and unit. **Auto reconnect** remembers the port and retries it after USB loss. An active recording can resume once the board returns. A manual disconnect finishes the open recording.

**Generic OBD-II** exposes the emissions commands. **CAN tools** shows firmware information, internal loopback, a two-second listen-only check and the wiring diagram. **Session log** lets you copy results or save a local text report.

Build the app from this directory with the .NET SDK.

```powershell
dotnet publish .\Desktop\OctaviaDiagnostics.csproj -c Release -o .\build\OctaviaDesktop-1.5 --no-self-contained
```

### Screenshots from the connected Octavia

![Engine dashboard showing live BXE readings and the two fault codes before clearing](docs/screenshots/engine-live.jpg)

![Vehicle module scan with the engine ECU fault memory selected](docs/screenshots/vehicle-modules.jpg)

![Live identification and fault memory of the driver-door controller](docs/screenshots/driver-door.jpg)

![Follow-up scan after clearing the engine ECU, showing P1650 present again](docs/screenshots/engine-after-clear.jpg)

WPF application source is in `Desktop/`. It uses Windows serial APIs to communicate directly with the Nucleo. Close other serial tools before opening the same COM port in the app.
