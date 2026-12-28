# DAN for phones

A small phone app for DAN. It has two modes:

- **Desktop** chats with DAN running on your computer through its existing [remote access](../README.md#remote-access). Messages, replies and action confirmations are the same ones the remote web page shows.
- **Phone** chats with a small model that runs on the phone itself, with no computer needed. The default model is LFM2 350M (about 230 MB) and downloads the first time you use this mode. You can paste an `https://` link to another `.gguf` model instead. Phone mode is plain chat only.

## Connecting to your desktop

1. Install Tailscale on the computer and on the phone, signed in to the same account.
2. In the desktop app, type `/remote tailscale`.
3. In the phone app, open **Desktop** and enter the address DAN shows, such as `100.x.y.z:8765`, and your access key.

The app remembers the address and the sign-in session, which is kept in the phone's secure storage. It does not save your access key. When DAN restarts or the key changes, enter the key again. Plain `http://` connections are allowed only to Tailscale addresses and to the phone itself.

## Android

You need an Android 8 or newer phone with a 64-bit ARM processor. Build the app on your Linux computer:

```sh
sudo apt install cmake git curl default-jdk zip unzip
mobile/android/build.sh
```

The first build downloads the Android SDK and NDK (a few GB) into `~/.local/share/dan-mobile` unless you already have an SDK, and asks you to accept Google's licenses. It writes `mobile/build/DAN.apk`.

Install it in either way:

- Copy `DAN.apk` to the phone, open it, and allow installs from that source when Android asks.
- Turn on USB debugging on the phone, plug it in, and run `mobile/android/build.sh --install`.

The build signs the app with a personal key in `~/.local/share/dan-mobile/android.keystore`. Keep that file so later builds install over the old one.

## iOS

You need an iPhone or iPad on iOS 16.4 or newer and a Mac with Xcode. On the Mac:

```sh
brew install cmake
mobile/ios/build.sh
```

This builds the on-device engine and opens the project in Xcode. Then:

1. Plug in the iPhone and choose it as the run destination at the top of Xcode.
2. Select the **DAN** target, open **Signing & Capabilities**, and choose your Apple ID team. A free Apple ID works.
3. Press Run. If the iPhone asks, turn on Developer Mode in Settings > Privacy & Security and trust your developer profile in Settings > General > VPN & Device Management.

With a free Apple ID the app stops opening after 7 days until you run it from Xcode again. To keep your signing team out of the repository, pass it instead: `TEAM=XXXXXXXXXX mobile/ios/build.sh`. `mobile/ios/build.sh --simulator` builds the engine for the iOS Simulator.

Without a Mac, open the address from `/remote tailscale` in Safari on the iPhone and use Share > Add to Home Screen. That gives you the desktop chat without the on-device Phone mode.

## Tests

```sh
cmake -S mobile/engine -B mobile/build/host
cmake --build mobile/build/host --target dan_engine_test -j
mobile/build/host/dan_engine_test path/to/model.gguf

# With the desktop app running `/remote local`:
javac -d mobile/build/nettest mobile/android/src/app/dan/mobile/Net.java mobile/tests/NetTest.java
java -cp mobile/build/nettest app.dan.mobile.NetTest http://127.0.0.1:8765 YOUR_KEY

# The iOS networking and engine code, with a Swift toolchain on Linux:
H=mobile/build/host
swiftc -swift-version 5 -parse-as-library -import-objc-header mobile/engine/dan_engine.h \
  mobile/ios/Net.swift mobile/ios/Engine.swift mobile/tests/IOSTest.swift \
  $H/libdan.a $H/llama/src/libllama.a $H/llama/ggml/src/libggml.a \
  $H/llama/ggml/src/libggml-cpu.a $H/llama/ggml/src/libggml-base.a "$(g++ -print-file-name=libstdc++.so)" \
  -o mobile/build/ios_test
mobile/build/ios_test http://127.0.0.1:8765 YOUR_KEY path/to/model.gguf
```
