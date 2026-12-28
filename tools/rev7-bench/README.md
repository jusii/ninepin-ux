# rev7 bench helpers

Flash and drive a rev7 board over USB-C, and host tests of the Wi-Fi page and firmware
updates. Not part of the firmware build. Run from the repo root.

## board (USB-C)

* `bash tools/rev7-bench/flash.sh`: flash a UF2 without the BOOT button. A running board is
  sent into BOOTSEL with the 1200 baud touch, the UF2 is copied, the console captured.
  `UF2=path WAIT=40 CAPTURE=14` (default UF2: `/tmp/ahp-ci-rev7-bt/src/ninepin-ux.uf2`).
* `bash tools/rev7-bench/newboard.sh`: a new board in one go. Waits for it on USB-C, installs the
  latest release if it sits in BOOTSEL (`--local`: the local build), runs its self-test and keeps
  the report in `_local/selftest/` by serial number. Fit the loop cables first (DE9 port 1 to
  port 2, KBD OUT to KBD IN) and press BOOT when the LED blinks blue.
* `bash tools/rev7-bench/con.sh "cmd" ...`: console commands, one reply each (`LISTEN=2`
  seconds). `help` lists them.

* `update-server.py`: a stand-in for GitHub's release downloads, to try an update from the
  internet (`ota check`, `ota install`, the page, the menu) against firmware built with
  `-DNET_UPDATE_HOST`. Usage in the file.

## host tests (gcc, ASan/UBSan)

`hosttest/` runs `http_server.c`, `web_page.c`, `web_auth.c` and `ota.c` against a fake lwIP
(with a TCP window), a fake 16 MB flash and a fake bootrom, the pad combos in `pads.c`, the lag
figures in `lag.c` and network control in `kvmd_api.c`.

```shell
R=$PWD; H=$R/tools/rev7-bench/hosttest; B=/tmp/ahp-ci-rev7-bt/src
F="-std=gnu11 -g -O1 -Wall -Wextra -DBOARD_HIDPICO_REV7 -DENABLE_BLUETOOTH_HID -DPICO_RP2040=0 \
   -fsanitize=address,undefined -I $H/inc2 -I $H/inc -I $R/firmware/src"
gcc $F -DCFG_TUSB_MCU=0 -I $H/inc3 -o /tmp/ahp_ota_t $H/ota_test.c $R/firmware/src/{ota,http_server,web_page,web_auth,profiles,profile_text,settings_names}.c
ASAN_OPTIONS=detect_leaks=0 /tmp/ahp_ota_t $B/ninepin-ux.uf2 $B/ninepin-ux.bin $B/partition-table.uf2
ASAN_OPTIONS=detect_leaks=0 /tmp/ahp_ota_t $B/ninepin-ux.uf2 $B/ninepin-ux.bin $B/partition-table.uf2 trial
gcc $F -DCFG_TUSB_MCU=0 -DPICO_BOARD=\"host\" -I $H/inc3 -o /tmp/ahp_web_t $H/test.c \
   $R/firmware/src/{http_server,web_page,web_auth,profiles,profile_text,settings_names,manage,settings_text}.c
ASAN_OPTIONS=detect_leaks=0 /tmp/ahp_web_t
gcc $F -o /tmp/ahp_settings_t $H/settings_test.c $R/firmware/src/settings.c
/tmp/ahp_settings_t
gcc $F -DCFG_TUSB_MCU=0 -I $H/inc3 -include $H/inc2/fake_sdk.h -o /tmp/ahp_pads_t $H/pads_test.c $R/firmware/src/pads.c
/tmp/ahp_pads_t
gcc $F -o /tmp/ahp_ptext_t $H/profile_text_test.c $R/firmware/src/profile_text.c
/tmp/ahp_ptext_t $R/profiles/*.txt
gcc -std=gnu11 -g -O1 -Wall -Wextra -DLAG_HOST_TEST -fsanitize=address,undefined -I $R/firmware/src \
   -o /tmp/ahp_lag_t $H/lag_test.c $R/firmware/src/lag.c
/tmp/ahp_lag_t
gcc $F -DCFG_TUSB_MCU=0 -I $H/inc3 -include $H/inc2/fake_sdk.h -o /tmp/ahp_kvmd_t $H/kvmd_test.c \
   $R/firmware/src/{kvmd_api,kvmd_keys}.c
/tmp/ahp_kvmd_t
```

`test.c` covers the page, the log-in form, sessions, the page password form, the pad combo and
device name fields, pad profiles (with `profiles.c` on the fake flash: machine tags, a mode's own
profile, the 16-slot record carried over), the per-group Save and its way back, the Pair button
and uploads; `pads_test.c` what a combo button does to the outputs, PS + d-pad and
network control's hold on a port; `kvmd_test.c` the joystick call, `info`, `lag` and letting go. `test.c`
writes the rendered page to `page.html` in the current directory: run it from `/tmp`.

`test.c` also runs the management API (`manage.c`, `settings_text.c`): the key and its lock-out,
every call, the settings file there and back, and the page's Network management, Settings file
and reset forms. `settings_test.c` covers the settings record in flash: the part older firmware
reads, the fields added beside it, and each firmware reading what the other wrote.

`profile_text_test.c` covers the pad profile file format and reads every file in `profiles/`.

`ota_test.c` uploads the real UF2 through the server into the update code and checks the slot
byte for byte, refusals, a dropped upload, the BOOT timeout, self-install, and (`trial`) accept,
retire and boot-previous. Flash operations with a flowing upload's TCP window open must be 0.
