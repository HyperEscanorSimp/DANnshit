# DAN for phones

A small phone app for DAN. It works on its own and is separate from the desktop app: desktop installs and updates never download it. It has these modes:

- **Phone** is where the app opens. It chats with a small model that runs on the phone itself, with no computer needed. The default model is LFM2 350M (about 230 MB). After that one-time download, chat works offline. You can paste an `https://` link to another `.gguf` model instead. On Android, Phone mode also has chat commands and roleplay.
- **Desktop** optionally chats with DAN running on your computer through its existing [remote access](../README.md#remote-access). Messages, replies and action confirmations are the same ones the remote web page shows.
- **Images** (Android only) draws pictures on the phone from a text description.

## Pause menu

The pause button at the top right opens the settings menu. **Resume** or the Android back button closes it. The menu holds the chat, image and sign-out options, plus settings for reply length, remembering chat history, text size and color. On Android it can also copy the chat, keep the screen on and check for updates.

## Commands on Android

Type `/help` in Phone mode for the list. It includes `/clear`, `/chat new`, `/copy`, `/retry`, `/draw`, `/update`, `/theme`, `/font`, `/status` and `/template`.

`/hf owner/repo` (or a Hugging Face link) picks the GGUF chat model in that repository that best fits the phone's memory and free storage. `/hf list` shows every file and `/hf <n>` downloads one. `/models` lists installed models, `/model <n>` switches and `/model delete <n>` removes one. `/hf` only gets chat models and never changes the image models.

## Roleplay on Android

Open the pause menu and tap **Start roleplay**, or type `/rp` or `/chat only new`. Pick a preset or set your own character with `/persona name` and `/persona desc`. `/rp off` or **Leave roleplay** returns to the normal chat. Roleplay that mixes sexual content with minors is blocked.

`/persona picture` attaches a picture from the gallery and `/persona generate` draws one. `/persona look` sets an appearance that is reused, with a fixed seed, for every picture of the character, including `/draw character <scene>`. Pictures are generated from text only under the usual image limits. A gallery picture is only displayed.

## Images on Android

Open **Images**, tap **Download image model**, type a description and tap **Draw**. **Stop** cancels, and **Save to gallery** keeps a copy in `Pictures/DAN`. The default model is SDXS 512 (about 680 MB), the same one-step model the desktop app offers, run by [stable-diffusion.cpp](https://github.com/leejet/stable-diffusion.cpp). Image generation needs Android 9 or newer and a phone processor from about 2018 or later.

Adult mode is off by default. To turn it on, open the pause menu, choose **Adult mode...**, confirm that you are 21 or older and tap **Turn on adult mode**. DAN then downloads DreamShaper 8 LCM (about 1.6 GB). **Turn off adult mode** in the same menu returns to SDXS. Both models are text-to-image only. In adult mode DAN accepts only a fixed list of words, shown under **Allowed words**, so prompts cannot name real people or describe minors. **Remove image models** deletes the downloads and turns adult mode off.

## Connecting to your desktop

1. Install Tailscale on the computer and on the phone, signed in to the same account.
2. In the desktop app, type `/remote tailscale`.
3. In the phone app, open **Desktop** and enter the address DAN shows, such as `100.x.y.z:8765`, and your access key.

The app remembers the address and the sign-in session, which is kept in the phone's secure storage. It does not save your access key. When DAN restarts or the key changes, enter the key again. Plain `http://` connections are allowed only to Tailscale addresses and to the phone itself.

## Android

You need an Android 8 or newer phone with a 64-bit ARM processor.

### Install the ready-made app

1. On the phone, download [DAN.apk](https://github.com/HyperEscanorSimp/DANnshit/releases/download/android-1.1/DAN.apk).
2. Open it and allow installs from your browser when Android asks.
3. Open DAN, tap **Download model (230 MB)**, and start chatting when it finishes.

The APK is published as its own release, tagged `android-1.1`, so the cleanup of desktop releases leaves it alone.

To update from version 1.3 on, open the pause menu and tap **Check for updates**. DAN downloads the new APK and checks its checksum, package name, version and signing key. It then saves the file to Downloads for you to open. Updates install over the existing app and keep its data and models.

To publish an update, raise `versionCode` and `versionName` in `android/AndroidManifest.xml`, build with the same key, and upload `DAN.apk` and then `update.txt` from `mobile/build` to that release.

### Build it yourself

Build the app on your Linux computer:

```sh
sudo apt install cmake git curl default-jdk zip unzip
mobile/android/build.sh
```

The first build downloads the Android SDK and NDK (a few GB) into `~/.local/share/dan-mobile` unless you already have an SDK, and asks you to accept Google's licenses. It writes `mobile/build/DAN.apk`.

Install it in either way:

- Copy `DAN.apk` to the phone, open it, and allow installs from that source when Android asks.
- Turn on USB debugging on the phone, plug it in, and run `mobile/android/build.sh --install`.

The build signs the app with a personal key in `~/.local/share/dan-mobile/android.keystore`. Keep that file so later builds install over the old one. Set `DAN_KEYSTORE` and `DAN_KEYSTORE_PASS` to use another key. Android installs an update only when it is signed with the same key, so uninstall a copy signed with a different key first.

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

# Image prompt checks. Add two model paths and an output folder to draw test images.
A=mobile/android/src/app/dan/mobile
javac -d mobile/build/nettest $A/Net.java $A/Images.java $A/ImageEngine.java mobile/tests/ImageTest.java
java -cp mobile/build/nettest app.dan.mobile.ImageTest

# Update checks.
javac -d mobile/build/nettest $A/Net.java $A/Update.java mobile/tests/UpdateTest.java
java -cp mobile/build/nettest app.dan.mobile.UpdateTest

# Hugging Face lookup checks.
javac -d mobile/build/nettest $A/Net.java $A/Hub.java $A/Images.java mobile/tests/HubTest.java
java -cp mobile/build/nettest app.dan.mobile.HubTest

# The iOS networking and engine code, with a Swift toolchain on Linux:
H=mobile/build/host
swiftc -swift-version 5 -parse-as-library -import-objc-header mobile/engine/dan_engine.h \
  mobile/ios/Net.swift mobile/ios/Engine.swift mobile/tests/IOSTest.swift \
  $H/libdan.a $H/llama/src/libllama.a $H/llama/ggml/src/libggml.a \
  $H/llama/ggml/src/libggml-cpu.a $H/llama/ggml/src/libggml-base.a "$(g++ -print-file-name=libstdc++.so)" \
  -o mobile/build/ios_test
mobile/build/ios_test http://127.0.0.1:8765 YOUR_KEY path/to/model.gguf
```
