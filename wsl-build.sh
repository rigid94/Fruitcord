#!/bin/sh
# Build in WSL (Ubuntu with clang, nasm, the PS5 payload SDK in /opt/ps5-payload-sdk, python3-pil and python3-numpy):
#   wsl -d Ubuntu-24.04 -- sh wsl-build.sh [test|release|dist|check ...]
# FRUITBASKET: FruitBasket's source (v0.3.0), by default the FruitBasket-0.3.0 folder next to this one.
cd "$(dirname "$0")" || exit 1
export PS5_PAYLOAD_SDK="${PS5_PAYLOAD_SDK:-/opt/ps5-payload-sdk}"
export FRUITBASKET="${FRUITBASKET:-$(cd .. && pwd)/FruitBasket-0.3.0}"
for t in "${@:-all}"; do make -j6 "$t" || exit 1; done
