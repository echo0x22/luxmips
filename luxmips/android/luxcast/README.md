# LuxMIPS Cast for Android

LuxMIPS Cast shares the window or display selected in Android's screen-sharing dialog with a VF320 running luxcastd. It uses the same encrypted LXC2 protocol as the laptop sender. The Android app can be opened directly, or from the LuxMIPS screen-sharing action in Morphe YouTube's Cast picker when the companion patch is installed.

Connect the tablet and projector to the same Wi-Fi and open the action. The first connection asks for the six digits on the projector. Android asks which content to share for each new session. Allow playback audio to include media from applications that permit capture. Allow notifications to get the notification with the Stop button; sharing works without either permission. The sender uses Android's playback capture API. The projector renders the shared window at up to 1280×720 and 30 fps. Use Android's screen sharing controls, the notification's Stop button, or hold Back on the projector to end the session.

## Build the companion

Install JDK 17 or newer, Android SDK Platform 36, Build Tools 35.0.0, zip, OpenSSL and flock. Set ANDROID_HOME to the SDK.

```sh
luxmips/android/luxcast/build.sh /tmp/luxcast.apk
adb install -r /tmp/luxcast.apk
```

The build retains its local APK signing identity under `$XDG_DATA_HOME/luxmips/android` (defaults to `~/.local/share/luxmips/android`). Subsequent builds signed with that identity can update the app in place. The companion stores the tablet's pairing in its private app preferences. There are no additional runtime libraries to install.

The [Morphe patch](morphe/) adds the picker action to the supported YouTube build. The [wire test](test/wire.sh) exercises the actual C receiver simulator with the Java transport, including pairing, encrypted media, receiver feedback and reconnect.
