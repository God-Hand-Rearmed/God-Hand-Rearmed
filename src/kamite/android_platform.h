#pragma once

// Android (libGHR.so in the APK, started by SDLActivity at GHR_main). Built only there (src/CMakeLists.txt).

// main() of the desktop builds (src/main.cpp), under this name on Android.
int kamite_main(int argc, char *argv[]);

namespace kamite::android_platform
{
    // First thing in main(): the play folder made (KAMITE_HOME, which the activity set; else the app's external files
    // folder) with its game/ and cases/, and the APK's resources unpacked into it when they changed.
    void prepare();
}
