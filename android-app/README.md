# SW Pad · Android app

Finds SW Pad on the local network (UDP `SWPAD?` broadcast to port 8766), pairs with the 6-digit
code from the PC's tray menu, and shows the pad full screen with the screen kept on. If the PC's
address changes it finds it again by name. Press Back for the menu.

## Build

```powershell
flutter pub get
flutter build apk --release
```

The APK lands in `build/app/outputs/flutter-apk/app-release.apk`. On Windows, build from a short
path (for example `C:\swpad-app`) if Flutter fails to write files under `build\`.

### Signing

Release builds use `android/key.properties` if it exists, otherwise the debug key:

```properties
storeFile=your-release.jks
storePassword=...
keyAlias=...
keyPassword=...
```

Keep your keystore private and backed up: Android only installs updates signed with the same key.
