# btxbox: Xbox Series controller over Bluetooth on PS4

A GoldHEN payload that connects an Xbox Series X|S controller wirelessly, using a
USB Bluetooth adapter plugged into the console. No PC or phone needed while you play.

## Status

| Feature | State |
|---|---|
| Pairing, auto-reconnect, buttons, sticks, analog triggers | Tested |
| Turning the controller off and on again (game pauses) | Tested, fixed in v0.3.0 |
| Simulated motion: tilt and shake | Tested in inFAMOUS Second Son |
| Pointer speed slider, latest web page | New in v0.3.0, not tested on console |
| Touchpad touch and swipe | New in v0.3.0, not tested |
| Controller battery level | Tested |
| Rumble | Worked in early tests, not reliable |
| Rest mode | Not tested |

Tested only on **firmware 14.02** with a **CSR8510 A10** adapter (`0a12:0001`).
Other adapters may or may not work; many Realtek and Broadcom ones need a firmware
upload that is not implemented.

## Install

1. Plug the Bluetooth adapter into a PS4 USB port.
2. Upload `btxbox.elf` (from [Releases](../../releases)) over FTP to `/data/payloads/`.
3. Run it from GoldHEN's Payloader LaunchPad, or add it to auto-start in
   `/data/GoldHEN/payloads.ini`:

   ```ini
   [AutoRun]
   /user/data/payloads/btxbox.elf = 1
   ```
4. Open `http://YOUR-PS4-IP:4265`, hold the pairing button on the controller and
   click **Pair**.
5. On the PS4, choose your user on "Who is using this controller?".

After that, just turn the controller on.

## Buttons

| Xbox | PS4 |
|---|---|
| A, B, X, Y | Cross, Circle, Square, Triangle |
| LB, RB, LT, RT | L1, R1, L2, R2 |
| Xbox | PS |
| Menu | Options |
| View | Touchpad touch and click (hold and move right stick to swipe) |
| Share (tap) | Share |
| Share (hold) | Motion controls on / off |

## Motion controls

The Xbox controller has no gyro, so motion is simulated. Hold **Share** until the
notice appears, then:

| Control | Effect |
|---|---|
| Left stick | Tilt the controller |
| Right stick | Aim / move the pointer |
| RB | Shake |

Hold **Share** again to turn it off. The pointer speed, the rumble strength and
the language of the PS4 notices (English / Spanish) are set on the web page.

Only Xbox Series X|S has been tested. Controllers that use Bluetooth Classic
(DualShock, DualSense, Switch Pro) are not supported.

## Notes

- The web page has **no password**: anyone on your network can use it.
- The log is saved to `/data/btxbox/btxbox.log`.
- Experimental software; use at your own risk.
- Non-commercial use only, see [THIRD_PARTY.md](THIRD_PARTY.md) (in Spanish).
- Built with AI help (Claude).

## Build

You need LLVM 18 (`clang` and `ld.lld`), `curl` and `unzip`.

```sh
LLVM_BIN=/path/to/llvm/bin ./build.sh
```

`tools/btprueba.c` checks whether the PS4 can drive your adapter.
