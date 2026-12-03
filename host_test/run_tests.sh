#!/usr/bin/env bash
# Host test suite: builds the adb component natively and checks it against
# BoringSSL (the TLS/crypto library Android's adbd uses).
#
#   MBEDTLS_SRC  path to mbedTLS 3.6 sources (default: $IDF_PATH/components/mbedtls/mbedtls)
#   BORINGSSL    path to a BoringSSL checkout built in $BORINGSSL/build
set -euo pipefail
cd "$(dirname "$0")"
MBEDTLS_SRC=${MBEDTLS_SRC:-${IDF_PATH:-/opt/esp/esp-idf}/components/mbedtls/mbedtls}
BORINGSSL=${BORINGSSL:-$HOME/ref/boringssl}
OUT=${OUT:-/tmp/shizukey-host}
mkdir -p "$OUT"

if [ ! -f "$OUT/mbedtls/library/libmbedtls.a" ]; then
  cmake -S "$MBEDTLS_SRC" -B "$OUT/mbedtls" -GNinja -DENABLE_TESTING=OFF -DENABLE_PROGRAMS=OFF \
        -DGEN_FILES=OFF -DCMAKE_BUILD_TYPE=Release >/dev/null
  ninja -C "$OUT/mbedtls" >/dev/null
fi
MB_LIBS="$OUT/mbedtls/library/libmbedtls.a $OUT/mbedtls/library/libmbedx509.a $OUT/mbedtls/library/libmbedcrypto.a"
ADB=../components/adb
CFLAGS="-O2 -g -Wall -Wextra -Werror -Wno-unused-parameter -I$ADB -I$ADB/include -I$MBEDTLS_SRC/include"
SRCS="$ADB/adb_key.c $ADB/adb_net.c $ADB/adb_conn.c $ADB/adb_pair.c $ADB/spake2.c $ADB/ed25519_min.c"

echo "== build"
gcc $CFLAGS -I"$BORINGSSL/include" -o "$OUT/test_spake2" test_spake2.c $ADB/spake2.c $ADB/ed25519_min.c \
    $MB_LIBS "$BORINGSSL/build/libcrypto.a" -lstdc++ -lpthread
gcc $CFLAGS -o "$OUT/test_client" test_client.c $SRCS $MB_LIBS
g++ -O2 -g -std=c++17 -I"$BORINGSSL/include" -o "$OUT/fake_adbd" fake_adbd.cc \
    "$BORINGSSL/build/libssl.a" "$BORINGSSL/build/libcrypto.a" -lpthread

echo "== spake2 vs BoringSSL"
"$OUT/test_spake2"

echo "== adb client vs fake adbd"
PORT=$((37000 + RANDOM % 2000))
exec 3> >("$OUT/fake_adbd" $PORT 2>"$OUT/fake_adbd.log")
sleep 1
set +e
"$OUT/test_client" $PORT
CLIENT_RC=$?
exec 3>&-
sleep 1
set -e
cat "$OUT/fake_adbd.log"
grep -q "internal failures: 0" "$OUT/fake_adbd.log" || { echo "fake_adbd reported failures"; exit 1; }
[ $CLIENT_RC -eq 0 ] || exit 1

echo "== public key format vs python adb-shell"
python3 - <<'EOF'
import base64, struct
from cryptography.hazmat.primitives import serialization
from adb_shell.auth import keygen
der = open('/tmp/sk_key.der','rb').read()
priv = serialization.load_der_private_key(der, password=None)
pem = priv.private_bytes(serialization.Encoding.PEM, serialization.PrivateFormat.TraditionalOpenSSL,
                         serialization.NoEncryption())
open('/tmp/sk_key.pem','wb').write(pem)
keygen.write_public_keyfile('/tmp/sk_key.pem', '/tmp/sk_key.pub')
ref = open('/tmp/sk_key.pub').read().split(' ')[0]
ours = open('/tmp/sk_pub.txt').read().split(' ')[0]
assert ref == ours, "public key encoding differs from adb-shell"
print("  ok   identical to adb-shell's encoding")
EOF
echo "== ALL HOST TESTS PASSED"
