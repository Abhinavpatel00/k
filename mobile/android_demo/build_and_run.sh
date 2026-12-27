#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
REPO="$(cd "$ROOT/.." && pwd)"
DEMO="$ROOT/android_demo"
OUT="$DEMO/build"
SDK="${ANDROID_HOME:-/opt/android-sdk}"
NDK_DIR="$SDK/ndk/27.0.12077973"
BIN="$NDK_DIR/toolchains/llvm/prebuilt/linux-x86_64/bin"
BT="$SDK/build-tools/35.0.0"
PLATFORM_JAR="$SDK/platforms/android-35/android.jar"
GLUE="$NDK_DIR/sources/android/native_app_glue"
VOLK_INC="$ROOT/build/volk_inc"

rm -rf "$OUT"
mkdir -p "$OUT/apk/lib/arm64-v8a" "$OUT/apk/assets/shaders" "$VOLK_INC"
ln -sf /usr/include/volk.h "$VOLK_INC/volk.h"

echo "[1/5] Compiling Vulkan 1.1 shaders..."
glslc --target-env=vulkan1.1 -I"$ROOT/shaders" "$DEMO/shaders/sprite2d.vert" -o "$OUT/apk/assets/shaders/sprite2d.vert.spv"
glslc --target-env=vulkan1.1 -I"$ROOT/shaders" "$DEMO/shaders/sprite2d.frag" -o "$OUT/apk/assets/shaders/sprite2d.frag.spv"
glslc --target-env=vulkan1.1 -I"$ROOT/shaders" "$DEMO/shaders/hud.frag"      -o "$OUT/apk/assets/shaders/hud.frag.spv"
glslc --target-env=vulkan1.1 -I"$ROOT/shaders" "$DEMO/shaders/tonemap.vert"  -o "$OUT/apk/assets/shaders/tonemap.vert.spv"
glslc --target-env=vulkan1.1 -I"$ROOT/shaders" "$DEMO/shaders/tonemap.frag"  -o "$OUT/apk/assets/shaders/tonemap.frag.spv"

echo "[2/5] Compiling native arm64-v8a library..."
CC="$BIN/aarch64-linux-android30-clang"
CXX="$BIN/aarch64-linux-android30-clang++"
INCS=(-I"$REPO/external/mu_lib" -I"$ROOT" -I"$REPO/external" -I"$GLUE" -I"$VOLK_INC")

"$CC"  -std=c11 -O2 -fPIC -w -I"$VOLK_INC" -c /usr/include/volk.c -o "$OUT/volk.o"
"$CC"  -std=c11 -O2 -fPIC -w -I"$GLUE" -c "$GLUE/android_native_app_glue.c" -o "$OUT/glue.o"
"$CC"  -std=c11 -O2 -fPIC -w -I"$REPO/external/mu_lib" -c "$REPO/external/mu_lib/mu/mu_profile.c" -o "$OUT/mu_profile.o"
"$CXX" -std=c++17 -O2 -fPIC -Wall -Wextra -Werror "${INCS[@]}" -c "$ROOT/mu_vk_mobile_impl.cpp" -o "$OUT/mu_vk_mobile_impl.o"
"$CC"  -std=c11 -O2 -fPIC -Wall -Wextra -Werror "${INCS[@]}" -c "$ROOT/mu_platform_android_native.c" -o "$OUT/mu_platform_android_native.o"
"$CC"  -std=c11 -O2 -fPIC -Wall -Wextra -Werror "${INCS[@]}" -c "$DEMO/android_demo.c" -o "$OUT/android_demo.o"

"$CXX" -shared -fPIC -u ANativeActivity_onCreate \
    "$OUT/volk.o" "$OUT/glue.o" "$OUT/mu_profile.o" "$OUT/mu_vk_mobile_impl.o" \
    "$OUT/mu_platform_android_native.o" "$OUT/android_demo.o" \
    -o "$OUT/apk/lib/arm64-v8a/libvkm_demo.so" \
    -landroid -llog -ldl -lm -static-libstdc++

echo "[3/5] Packaging & signing APK..."
"$BT/aapt2" link \
    -o "$OUT/unaligned.apk" \
    -I "$PLATFORM_JAR" \
    --manifest "$DEMO/AndroidManifest.xml" \
    -A "$OUT/apk/assets"

(cd "$OUT/apk" && zip -q -u "$OUT/unaligned.apk" lib/arm64-v8a/libvkm_demo.so)
"$BT/zipalign" -f -p 4 "$OUT/unaligned.apk" "$OUT/aligned.apk"
"$BT/apksigner" sign \
    --ks "$HOME/.android/debug.keystore" \
    --ks-pass pass:android \
    --key-pass pass:android \
    --out "$OUT/vkm_demo.apk" \
    "$OUT/aligned.apk"

echo "[4/5] Installing & launching on device..."
adb logcat -c
adb install -r "$OUT/vkm_demo.apk"
adb shell am start -S -n com.muvk.mobiledemo/android.app.NativeActivity
sleep 4

echo "[5/5] Logcat + screenshot:"
adb logcat -d -s mu_vk_mobile:I AndroidRuntime:E DEBUG:F libc:F
adb exec-out screencap -p > "$OUT/device_screenshot.png"
ls -lh "$OUT/device_screenshot.png"
