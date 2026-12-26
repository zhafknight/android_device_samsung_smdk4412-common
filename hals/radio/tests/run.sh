#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir "$work/rfs"
python3 - "$work" <<'PY'
import hashlib, pathlib, sys
root = pathlib.Path(sys.argv[1])
data = bytes(range(256)) * 8192
for name in ("nv_data.bin", ".nv_data.bak"):
    (root / name).write_bytes(data)
    (root / (name + ".md5")).write_text(hashlib.md5(data + b"Samsung_Android_RIL").hexdigest())
PY
cc -std=c11 -D_GNU_SOURCE -Iinclude -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter \
    -Wno-deprecated-declarations -DRIL_NV_PATH="\"$work/nv_data.bin\"" \
    -DRIL_NV_BACKUP="\"$work/.nv_data.bak\"" -DRIL_DATA_DIR="\"$work\"" \
    -fsanitize=address,undefined -fno-omit-frame-pointer -no-pie \
    tests/radio_test.c src/ril_handlers.c src/ril_request.c src/ril_registry.c src/ril_log.c \
    src/ril_nitz.c src/ril_pb.c src/ril_cb.c src/ril_sat.c src/ril_rfs.c src/ril_nv.c \
    src/ril_text.c src/sipc4.c src/xmm6262_hsic.c -lpthread -ldl -lcrypto -o "$work/radio_test"
timeout 15 "$work/radio_test"
