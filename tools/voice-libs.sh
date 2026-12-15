#!/bin/sh
# voice-libs.sh <ps5|pc> [stage ...] - build what voice chat needs, as static libraries, into build/voice/<target>:
#   libcrypto (OpenSSL), mlspp (MLS, Cisco), libdave (Discord's end-to-end encryption for calls), libopus.
# Sources are fetched from their own repositories at fixed versions into build/voice/src. Run from apps/discord in the
# build image (build.ps1 voice-libs). Stages: fetch openssl json mlspp dave opus (default: all of them).
set -e
T=$1; [ "$T" = ps5 ] || [ "$T" = pc ] || { echo "usage: $0 ps5|pc [stage ...]"; exit 2; }
shift; STAGES=${*:-fetch openssl json mlspp dave opus}
HERE=$(pwd); SRC=$HERE/build/voice/src; OUT=$HERE/build/voice/$T; W=${VOICE_WORK:-/tmp/voice-$T}
MLSPP_REV=1cc50a124a3bc4e143a787ec934280dc70c1034d   # the commit libdave v1.3.0 pins (cpp/vcpkg-alts/overlay-ports/mlspp)
# a few at a time: two dozen C++ compilers at once take more memory than Docker Desktop has
J=$(nproc); [ "$J" -gt 6 ] && J=6; export CMAKE_BUILD_PARALLEL_LEVEL=$J
mkdir -p "$SRC" "$OUT" "$W"
git config --global --add safe.directory '*' 2>/dev/null || true

if [ "$T" = ps5 ]; then
    SDK=${PS5_PAYLOAD_SDK:?}
    CMK="-DCMAKE_TOOLCHAIN_FILE=$SDK/toolchain/prospero.cmake -DCMAKE_FIND_ROOT_PATH=$OUT;$SDK/target"
    OCC=$SDK/bin/prospero-clang
else
    CMK="-DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_POSITION_INDEPENDENT_CODE=ON"
    OCC=clang
fi
CMK="$CMK -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=$OUT -DCMAKE_PREFIX_PATH=$OUT -DBUILD_SHARED_LIBS=OFF"

get() { [ -d "$SRC/$1" ] || git -c advice.detachedHead=false clone -q --depth 1 -b "$3" "$2" "$SRC/$1"; }
for s in $STAGES; do
  echo "==== $T: $s"
  case $s in
  fetch)
    get openssl https://github.com/openssl/openssl openssl-3.5.10
    get libdave https://github.com/discord/libdave v1.3.0/cpp
    get opus https://github.com/xiph/opus v1.5.2
    get json https://github.com/nlohmann/json v3.11.3
    if [ ! -d "$SRC/mlspp" ]; then
        git init -q "$SRC/mlspp"; git -C "$SRC/mlspp" remote add origin https://github.com/cisco/mlspp
        git -C "$SRC/mlspp" fetch -q --depth 1 origin $MLSPP_REV; git -C "$SRC/mlspp" -c advice.detachedHead=false checkout -q FETCH_HEAD
    fi ;;
  openssl)
    # libcrypto only. No sockets, no TLS, no engines, no config file, no seeding of its own: Fruitcord hands it random
    # bytes (net/rng.c) through RAND_set_rand_method, so nothing here depends on what the console's kernel offers.
    rm -rf "$W/openssl"; mkdir -p "$W/openssl"; cd "$W/openssl"
    OPTS="no-shared no-tests no-apps no-docs no-dso no-engine no-module no-legacy no-ssl3 no-dtls no-quic no-sock
          no-async no-comp no-ui-console no-autoload-config no-secure-memory no-afalgeng no-srp no-cms no-ct no-ts
          no-ocsp no-http no-cmp no-uplink no-stdio"
    if [ "$T" = ps5 ]; then
        CC=$OCC AR=llvm-ar RANLIB=llvm-ranlib "$SRC/openssl/Configure" BSD-x86_64 --prefix="$OUT" \
            --openssldir=/data/fruitbasket/ssl --with-rand-seed=none $OPTS >configure.log
    else
        CC=$OCC "$SRC/openssl/Configure" linux-x86_64 --prefix="$OUT" --openssldir=/nonexistent $OPTS >configure.log
    fi
    make -j$J build_generated >build.log 2>&1 && make -j$J libcrypto.a >>build.log 2>&1 || { tail -30 build.log; exit 1; }
    mkdir -p "$OUT/lib" "$OUT/include/openssl"
    cp libcrypto.a "$OUT/lib/"
    cp "$SRC"/openssl/include/openssl/*.h "$OUT/include/openssl/"; cp include/openssl/*.h "$OUT/include/openssl/" ;;
  json)
    cmake -S "$SRC/json" -B "$W/json" $CMK -DJSON_BuildTests=OFF -DJSON_Install=ON >"$W/json.log" 2>&1 \
      && cmake --build "$W/json" --target install >>"$W/json.log" 2>&1 || { tail -30 "$W/json.log"; exit 1; } ;;
  mlspp)
    # as libdave's own port does: leave out the two parts it does not use
    rm -rf "$W/mlspp-src" "$W/mlspp"; cp -r "$SRC/mlspp" "$W/mlspp-src"
    sed -i '/add_subdirectory(mls_ds)/d; /add_subdirectory(mls_vectors)/d' "$W/mlspp-src/lib/CMakeLists.txt"
    cmake -S "$W/mlspp-src" -B "$W/mlspp" $CMK -DOPENSSL_ROOT_DIR="$OUT" -DOPENSSL_USE_STATIC_LIBS=ON -DDISABLE_GREASE=ON \
        -DMLS_CXX_NAMESPACE=mlspp -DTESTING=OFF -DCMAKE_CXX_FLAGS="-Wno-error" >"$W/mlspp.log" 2>&1 \
      && cmake --build "$W/mlspp" --target install >>"$W/mlspp.log" 2>&1 || { tail -40 "$W/mlspp.log"; exit 1; } ;;
  dave)
    rm -rf "$W/dave"
    cmake -S "$SRC/libdave/cpp" -B "$W/dave" $CMK -DOPENSSL_ROOT_DIR="$OUT" -DOPENSSL_USE_STATIC_LIBS=ON \
        -DTESTING=OFF -DCMAKE_CXX_FLAGS="-Wno-error" >"$W/dave.log" 2>&1 \
      && cmake --build "$W/dave" --target libdave >>"$W/dave.log" 2>&1 || { tail -40 "$W/dave.log"; exit 1; }
    cp "$(find "$W/dave" -name 'libdave.a' | head -1)" "$OUT/lib/libdave.a"
    mkdir -p "$OUT/include/dave"; cp "$SRC"/libdave/cpp/includes/dave/*.h "$OUT/include/dave/" ;;
  opus)
    rm -rf "$W/opus"
    cmake -S "$SRC/opus" -B "$W/opus" $CMK -DOPUS_BUILD_SHARED_LIBRARY=OFF -DOPUS_BUILD_PROGRAMS=OFF \
        -DOPUS_BUILD_TESTING=OFF -DOPUS_STACK_PROTECTOR=OFF -DOPUS_FORTIFY_SOURCE=OFF -DOPUS_INSTALL_PKG_CONFIG_MODULE=OFF \
        -DOPUS_INSTALL_CMAKE_CONFIG_MODULE=OFF >"$W/opus.log" 2>&1 \
      && cmake --build "$W/opus" --target install >>"$W/opus.log" 2>&1 || { tail -40 "$W/opus.log"; exit 1; } ;;
  *) echo "unknown stage $s"; exit 2 ;;
  esac
  cd "$HERE"
done
echo "==== $T: done"; ls -la "$OUT/lib" | grep '\.a$'
