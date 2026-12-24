#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
MOBILE="$ROOT/mu_vk_mobile"
BUILD="$MOBILE/build/android/triangle_mobile"
APK="$MOBILE/build/android/triangle_mobile.apk"

ANDROID_SDK="${ANDROID_HOME:-${ANDROID_SDK_ROOT:-/opt/android-sdk}}"
NDK="${ANDROID_NDK_HOME:-$ANDROID_SDK/ndk/27.0.12077973}"
if [[ ! -d "$NDK" ]]; then
    NDK="$(ls -d "$ANDROID_SDK"/ndk/* 2>/dev/null | sort -V | tail -n1)"
fi
BUILD_TOOLS="${ANDROID_BUILD_TOOLS:-$ANDROID_SDK/build-tools/35.0.0}"
PLATFORM_JAR="${ANDROID_PLATFORM_JAR:-$ANDROID_SDK/platforms/android-35/android.jar}"
API="${ANDROID_API:-30}"
GLUE="$NDK/sources/android/native_app_glue"
TOOLCHAIN="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin"
CC="$TOOLCHAIN/aarch64-linux-android${API}-clang"
CXX="$TOOLCHAIN/aarch64-linux-android${API}-clang++"

PKG="com.mugfx.muvk_triangle"
NAME="triangle_mobile"
OBJ="$BUILD/obj"
STAGE="$BUILD/apk"
ASSETS="$BUILD/assets"
VOLK="$BUILD/volk"

rm -rf "$STAGE" "$ASSETS" "$VOLK"
mkdir -p "$OBJ" "$STAGE/lib/arm64-v8a" "$ASSETS/shaders" "$VOLK"
cp /usr/include/volk.h /usr/include/volk.c "$VOLK/"

INC=(-I"$MOBILE" -I"$ROOT/external/mu_lib" -I"$ROOT/external" -I"$GLUE")
CFLAGS=(-O2 -g -std=c11 -fPIC -DVK_USE_PLATFORM_ANDROID_KHR "${INC[@]}")
CXXFLAGS=(-O2 -g -std=c++17 -fPIC -DVK_USE_PLATFORM_ANDROID_KHR "${INC[@]}"
          -Wno-unused-parameter -Wno-missing-field-initializers)

# Shaders -> APK assets.
glslc --target-env=vulkan1.1 "$MOBILE/examples/triangle.vert" \
    -o "$ASSETS/shaders/triangle.vert.spv"
glslc --target-env=vulkan1.1 "$MOBILE/examples/triangle.frag" \
    -o "$ASSETS/shaders/triangle.frag.spv"

# Native objects (arm64-v8a).
"$CC" -std=c11 -O2 -w -DVK_USE_PLATFORM_ANDROID_KHR -I"$VOLK" \
    -c "$VOLK/volk.c" -o "$OBJ/volk.o"
"$CXX" "${CXXFLAGS[@]}" -I"$VOLK" -Wall -Wextra -Werror \
    -c "$MOBILE/mu_vk_mobile_impl.cpp" -o "$OBJ/mu_vk_mobile_impl.o"
"$CC" "${CFLAGS[@]}" -Wall -Wextra -Werror \
    -c "$MOBILE/mu_platform_android_native.c" -o "$OBJ/mu_platform_android_native.o"
"$CC" "${CFLAGS[@]}" -Wall -Wextra -Werror \
    -c "$MOBILE/examples/triangle.c" -o "$OBJ/triangle.o"
"$CC" -O2 -fPIC -I"$GLUE" \
    -c "$GLUE/android_native_app_glue.c" -o "$OBJ/android_native_app_glue.o"

"$CXX" -shared "$OBJ/volk.o" "$OBJ/mu_vk_mobile_impl.o" "$OBJ/mu_platform_android_native.o" \
    "$OBJ/triangle.o" "$OBJ/android_native_app_glue.o" \
    -o "$STAGE/lib/arm64-v8a/lib${NAME}.so" \
    -Wl,-u,ANativeActivity_onCreate -lvulkan -landroid -llog -lm -static-libstdc++

# Package APK.
"$BUILD_TOOLS/aapt2" link \
    --manifest "$MOBILE/examples/AndroidManifest.xml" \
    -A "$ASSETS" \
    -I "$PLATFORM_JAR" \
    -o "$BUILD/unaligned.apk"
(cd "$STAGE" && zip -q -r "$BUILD/unaligned.apk" lib)
"$BUILD_TOOLS/zipalign" -f 4 "$BUILD/unaligned.apk" "$BUILD/aligned.apk"

KEYSTORE="$MOBILE/build/android/debug.keystore"
if [[ ! -f "$KEYSTORE" ]]; then
    keytool -genkeypair -v -keystore "$KEYSTORE" -storepass android -keypass android \
        -alias androiddebugkey -keyalg RSA -keysize 2048 -validity 10000 \
        -dname "CN=Android Debug,O=Android,C=US" >/dev/null 2>&1
fi
"$BUILD_TOOLS/apksigner" sign --ks "$KEYSTORE" --ks-pass pass:android \
    --key-pass pass:android --out "$APK" "$BUILD/aligned.apk"
echo "Built APK: $APK"

if [[ "${1:-}" == "--run" || "${1:-}" == "--install-run" ]]; then
    adb shell "input keyevent KEYCODE_WAKEUP; wm dismiss-keyguard" >/dev/null 2>&1 || true
    adb logcat -c
    adb install -r "$APK"
    adb shell am start -W -n "${PKG}/android.app.NativeActivity"
    sleep 2
    adb logcat -d -s mu_vk_triangle 2>/dev/null | tail -n 20 || true
    adb logcat -d | grep -iE "mu_vk_triangle|mu_vk|VUID-|Validation Error|AndroidRuntime" | tail -n 30 || true
fi
