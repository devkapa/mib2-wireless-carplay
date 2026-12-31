# Native wireless CarPlay for the VW MIB2 High (Harman MHI2)

Wireless CarPlay running **on the head unit itself**, with no dongle or adapter. A research project on one car:
VW Discover Pro, train `MHI2_ER_VWG13_K4525`, MU 1367 (QNX, Tegra 3). Other trains are untested; the Bluetooth part is
tied to exact binary hashes and refuses to load anywhere else.

## State

| Feature | State |
|---|---|
| Wireless CarPlay: Bluetooth hand-over, picture, sound, touch, Siri, steering wheel keys | works in the car (2.4 GHz) |
| Song title and artist on the instrument cluster | works in the car |
| Song text on one line | rolls smoothly inside one line again, narrower than the version that jumped between lines; host and emulator tests, not yet in the car |
| Alert sounds of map apps (Waze) | were cut or missing because the car opened its channel up to a second late; the receiver now waits for the channel and plays the sound to its end; emulator test, not yet in the car |
| Phone's name on the cluster's phone page | emulator test, not yet in the car |
| CarPlay directions on the cluster's navigation page | in the car they appeared, but with wrong turns and streets on longer routes (only 8 turns were kept); fixed, passes on the emulated unit with a 40-turn route, not yet in the car again |
| The same directions with CarPlay over the cable | host-tested and run inside the unit's own iAP2 driver under emulation, not yet run in the car |
| Recent calls, dial, answer and hang up from the cluster; call sound; network and bars | in the car dialling worked, calls had no sound and the network was unknown when no cable session came first; fixed, passes on the emulated unit, not yet in the car again |
| Two map apps open: the idle one no longer clears the directions of the guiding one; after a call the CarPlay sound source is kept 15 s so that the radio does not cut in | host-tested; not run in a car |
| Lanes, exit numbers, phone battery, missed calls, favourites on the cluster; radio arrow keys follow the radio setting | host-tested; unknown which of these this cluster draws |
| 2.4 GHz tuning (20 MHz, more transmit power, larger buffers, phone link statistics) | host-tested; its effect is not measured |
| Plugging the phone in to charge does not start CarPlay over the cable while wireless is up or on its way | works in the car, but the phone then moved its sound to "Dock Connector"; fix (`receiver/src/cablequiet.c`) tested on a fake USB stack only |
| Your voice in calls | garbled in the car: the microphone always delivers 16 kHz and was sent as 24/48 kHz; converted now (`receiver/src/micres.c`), works in the car |
| "For your own safety" message at the start: a tick box in Settings > Screen turns it off, and CarPlay is no longer black underneath it | the switch works in the car |
| Permanent install without an SD card | works in the car; the start was slow because Bluetooth was restarted. Its module now goes in place before Bluetooth starts (emulated unit only so far) |
| 5 GHz | the phone never joined the unit's 5 GHz network; not pursued |

Directions depend on the app: the phone has to send iAP2 route guidance. Whether Waze does is open:
others report that it sends no turns, while the press reported cluster support in some cars from version 5.4 on. In our logs Waze sent its name but no turn, and the cluster page stayed empty.

## How it works

| Directory | What |
|---|---|
| `btstack-inject/` | small module loaded into the unit's Bluetooth stack: adds the iAP2 service record and a data bridge |
| `iap2-engine/` | iAP2 over Bluetooth: identification, authentication through **the car's own** Apple chip, Wi-Fi hand-over, now playing, route guidance, calls |
| `wired-cluster-nav/` | library loaded into the stock `mm-ipod`: asks for route guidance when CarPlay runs over the cable |
| `receiver/` | the AirPlay/CarPlay receiver: pairing, encrypted control, H.264 to the unit's decoder, audio, touch, install scripts |
| `receiver/perm/` | the permanent install: start gate, supervisor, installer, uninstaller |
| `hmi/` | Java side in the unit's HMI: status popups, CarPlay screen, keys, cluster text, directions, calls |
| `pmlink/`, `sdcard/`, `tools/` | path-manager helper, SD card scripts, link-stub generator |

`receiver/ARCHITECTURE.md` has the details. Trial and decision numbers in comments (`D-0xx`) refer to the private lab log.

## What is not here

No VW firmware, no maps, no extracted keys, no ready-made binaries. Six HMI classes replace or change VW
classes and are left out, so `hmi/` does not build a complete jar by itself: `CurrentStationInfo`, `PopupHandler`, `AccessImpl`,
`DefaultCanvasController`, `TelephoneBindingFactoryCarPlay`, `PreferredList`. The ARM builds link against libraries from your own unit.
Some dry runs need files from your own unit in `unit-files/` (`etc/mm/iap2.cfg`, `mnt/app/eso/hmi/lsd/lsd.sh`).

## Tests (macOS)

```sh
cd receiver && ./build_host.sh        # C tests + loopback session; needs python3 with "cryptography"
cd iap2-engine && ./build_host.sh     # iAP2 tests + a simulated phone
wired-cluster-nav/build.sh            # host tests; the ARM build and the emulated driver need files from your unit
receiver/test/dryrun_parallel.sh      # installer on a fake unit, 4 shells (needs unit-files/)
receiver/test/check_perm.sh           # permanent install on a fake unit (needs unit-files/)
```

## Safety

This changes software in a car. It can leave you with a head unit that needs recovery. Have a full backup and a way
back first, and test only while parked. No warranty.

## Testing without a car

[devkapa/mhi2-emulator](https://github.com/devkapa/mhi2-emulator) runs the unit's own QNX, Java machine and HMI on a computer, in a window, from your own firmware.

## Related work

Independent projects on the same or sibling units, whose published findings were useful to compare with:
[tomasz-twardzicki/MHI2-Carplay-Maps](https://github.com/tomasz-twardzicki/MHI2-Carplay-Maps),
[chrzanowy/mhi2-wireless-carplay](https://github.com/chrzanowy/mhi2-wireless-carplay),
[elibosley/mib2-carplay-cluster](https://github.com/elibosley/mib2-carplay-cluster),
[luka-dev/mib2q-carplay-rgi](https://github.com/luka-dev/mib2q-carplay-rgi).

## Licence

The project's own code is under the GNU GPL, version 3 (`LICENSE`), with an additional permission for the Helix decoder and the unit's
own software (`LICENSE-EXCEPTION.md`). Third-party code keeps
its own terms: libopus (BSD, `receiver/third_party/opus-1.5.2/COPYING`) and the Helix AAC decoder (RPSL/RCSL, texts in
`receiver/third_party/helix-aac/`).

Not affiliated with Volkswagen, Harman or Apple. CarPlay, AirPlay and Siri are trademarks of Apple Inc.
