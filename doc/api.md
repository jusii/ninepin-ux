# network management API

Read and change the board over Wi-Fi from a script: settings, pad profiles, the log, restart,
resets, self-test, Bluetooth pairing and firmware updates. Separate from
[network control](./user-guide.md#network-control), which types and moves the mouse.

## switching it on

* Wi-Fi = join network. Not available in access point mode.
* **Network management = on**: on the page (Network management), in the menu (Wi-Fi › Net
  management) or `api on` on the USB console. Off by default.
* The board makes the **api key** the first time: 16 characters, shown on the page, in the menu
  (Show api key) and by `api` on the console. Switching management off keeps the key.
  **New key** (page, menu, `api new`) ends the old one.
* Factory defaults switch it off and delete the key.

## calling it

Base URL `http://ninepin-xxxx.local/api/ninepin/`. Every call needs the key, as
`X-Ninepin-Key: KEY` or `Authorization: Bearer KEY`. The page password is not used here.

```shell
N=http://ninepin-xxxx.local/api/ninepin; K='X-Ninepin-Key: abcdefgh23456789'
curl -H "$K" $N/status
curl -H "$K" -d mode=amiga -d amiga_port1=mouse $N/settings
curl -H "$K" $N/config -o board.txt
```

* Send `name=value` (form encoded) or a text file; answers are JSON:
  `{"ok": true, "result": {...}}`, or `{"ok": false, "result": {"error": "...", "error_msg": "..."}}`
  with a 4xx or 5xx status.
* 401 no key, 403 wrong key, 503 management off or access point mode, 409 busy or not possible now.
* 5 wrong keys lock that address out for 30 s.
* One request at a time; a second gets 503 with `Retry-After`.

## calls

| call | what |
|---|---|
| `GET status` | name, firmware, slot, uptime, what started the board, last fault, mode, Wi-Fi, update state, `amiga_unacked` (key codes the Amiga did not acknowledge), `amiga_acked_unwatched` (acknowledged while the board was busy: taken), `display` (found, transfers, failed), the result of the last Wi-Fi trial |
| `GET log` | the last 2K of console output, as text |
| `GET settings` | every setting by name, the combos and remaps |
| `POST settings` | set what is named; the rest stays. `?keep=1`: see Wi-Fi below |
| `GET config` | the whole board as one text file: settings, combos, remaps, pad profiles |
| `POST config` | restore such a file (`Content-Type: text/plain`). `?identity=1` takes the device name and Wi-Fi network from it too; `?keep=1` as below |
| `GET profiles` | the pad profiles and free slots |
| `GET profiles/NAME` | one profile as a [profile file](../profiles/README.md) |
| `POST profiles` | add or replace a profile: the body is a profile file |
| `POST profiles/NAME/load` | load it into the settings |
| `DELETE profiles/NAME` | delete it |
| `GET selftest` | whether a self-test runs, and the last report |
| `POST selftest?sure=1` | run the self-test. It drives the DE9 and keyboard ports: only its cables may be on them |
| `POST bt/pair` | search for new Bluetooth devices for 2 minutes |
| `POST bt/forget?sure=1` | forget every Bluetooth bond |
| `GET update` | this firmware, the latest release, the update state |
| `POST update/check` | look for a release |
| `POST update/install` | download and install the release found |
| `POST update/upload` | install the UF2 in the body (`--data-binary @ninepin-ux.uf2`) |
| `POST restart` | restart the board |
| `POST reset-settings?sure=1` | settings and pad profiles as new; the device name, Wi-Fi, passwords, key and this API stay |
| `POST factory-defaults?sure=1` | everything goes, Bluetooth bonds and the key too; Wi-Fi goes off |

## settings

Names and values are the page's: `GET settings` lists them, for example `mode=amiga`,
`pad_autofire=20 a second`. A value can also be its number.

* `device_name`, `wifi_ssid`, `wifi_password`, `page_password` (8 to 16 characters),
  `page_password_asked=yes|no`. Passwords can be set, never read.
* `combo=<button> <outputs> [auto] [key=<name>]`, up to 6, as in a profile file. Sending any
  `combo` replaces them all; `combo=none` clears them.
* `kb_remap=<pc key> <0xNN>` (PC key to an Amiga key code) and `ak_remap=<0xNN> <pc key>` (Amiga
  key to a USB key); `none` clears.
* Not settable here: `net_manage`, the key, and `ota_needs_boot=no` (the page or the menu
  switch that off).

### Wi-Fi changes

A new network or password is tried for 30 s. If the board cannot join, it goes back to the
network it was on and says why in `status` (`wifi_trial`) and the log. With `?keep=1` (page: "Keep
these even if the board cannot join now") the new details are stored at once, for a network that
is not in range yet. The answer to the request leaves before the board changes network.

## the settings file

`GET config`, or Download the settings on the page. Text, `name=value` a line, first line
`ninepin-ux settings`, then the pad profiles. No passwords and no key.

Restoring (`POST config`, or Restore from the file on the page):

* sets what the file names; a file of three lines sets three things;
* adds the file's profiles, replacing those of the same name;
* leaves the device name and Wi-Fi network alone unless asked (`?identity=1`, or the tick box);
* never changes Network management, Network control or a BOOT press for updates.

## firmware updates

The page's rules apply. With **Updates need a BOOT press = yes** (the default) an upload or a
download waits 30 s for BOOT on the board and is dropped without it. A firmware that does not
start goes back to the previous one by itself.
