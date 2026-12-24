#!/bin/sh
# Host build + test run (macOS/Linux). ASan+UBSan, warnings are errors. Binaries go to ./out-host.
# Usage: ./build_host.sh            unit tests + Python phone-simulator scenarios + iap2btd e2e
# Linux without the clang sanitizer runtime: CC="gcc -Wno-unused-result -Wno-format-truncation" ./build_host.sh
set -e
CC="${CC:-clang}"
cd "$(dirname "$0")"
mkdir -p out-host
CF="-std=c99 -Wall -Wextra -Werror -pedantic -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined"
SRC="src/iap2_link.c src/iap2_csm.c src/iap2_acc.c"
V2SRC="../receiver/src"
for t in test_link test_acc; do $CC $CF test/$t.c $SRC -o out-host/$t; done
$CC -std=gnu99 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined \
  test/iap2_bt_host.c $SRC -o out-host/iap2_bt_host
# iap2btd (host build: mock chip backend) + end-to-end test over the real AF_LOCAL transport
$CC -std=gnu99 -DWCAR_HOST -DIAP2BTD_NO_MAIN -Wall -Wextra -Werror -O1 -g \
  -fsanitize=address,undefined -fno-sanitize-recover=undefined -I$V2SRC -Isrc \
  -c src/iap2btd.c -o out-host/iap2btd.o
$CC -std=gnu99 -DWCAR_HOST -Wall -Wextra -Werror -O1 -g \
  -fsanitize=address,undefined -fno-sanitize-recover=undefined -I$V2SRC -Isrc \
  -c $V2SRC/plat.c -o out-host/plat.o
$CC -std=gnu99 -DWCAR_HOST -Wall -Wextra -Werror -pedantic -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined -I$V2SRC -Isrc test/test_iap2btd.c out-host/iap2btd.o out-host/plat.o $SRC -o out-host/test_iap2btd
for t in test_link test_acc test_iap2btd; do ./out-host/$t; done
sh test/run_phone_sim.sh
