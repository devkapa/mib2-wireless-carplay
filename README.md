# Native wireless CarPlay for the VW MIB2 High (Harman MHI2)

Wireless CarPlay running **on the head unit itself**, with no dongle or adapter. A research project on one car:
VW Discover Pro, train `MHI2_ER_VWG13_K4525`, MU 1367 (QNX, Tegra 3). Other trains are untested; the Bluetooth part is
tied to exact binary hashes and refuses to load anywhere else.

## State

| Feature | State |
|---|---|
| Wireless CarPlay: Bluetooth hand-over, picture, sound, touch, Siri, steering wheel keys | works in the car (2.4 GHz) |
| Song title and artist on the instrument cluster | works in the car |
| Song text on one line | host-tested, not yet run in the car |
| CarPlay directions on the cluster's navigation page | host-tested, not yet run in the car |
| The same directions with CarPlay over the cable | host-tested and run inside the unit's own iAP2 driver under emulation, not yet run in the car |
| Recent calls, dial, answer and hang up from the cluster | host-tested, not yet run in the car |
| Two map apps open: the idle one no longer clears the directions of the guiding one; after a call the CarPlay sound source is kept 15 s so that the radio does not cut in | host-tested; not run in a car |
| Lanes, exit numbers, phone battery, missed calls, favourites on the cluster; radio arrow keys follow the radio setting | host-tested; unknown which of these this cluster draws |
| 2.4 GHz tuning (20 MHz, more transmit power, larger buffers, phone link statistics) | host-tested; its effect is not measured |
| "For your own safety" message at the start: a tick box in Settings > Screen turns it off, and CarPlay is no longer black underneath it | checked on the emulated unit, not yet run in the car |
| Permanent install without an SD card | host-tested, not yet run in the car |
| 5 GHz | the phone never joined the unit's 5 GHz network; not pursued |

Directions depend on the app: the phone has to send iAP2 route guidance. Others report that the public release of Waze
does not.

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
