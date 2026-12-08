plugins {
    id("com.android.application")
}

android {
    namespace = "org.luxmips.link"
    compileSdk = 37
    defaultConfig {
        applicationId = "org.luxmips.link"
        minSdk = 26
        targetSdk = 37
        versionCode = 4
        versionName = "0.4.0"
    }
    buildTypes {
        release {
            // Shrunk and optimised; signed outside Gradle by build-release.sh (no keys in the tree).
            isMinifyEnabled = true
            isShrinkResources = true
            proguardFiles(getDefaultProguardFile("proguard-android-optimize.txt"), "proguard-rules.pro")
        }
    }
    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
}

dependencies {
    implementation(project(":proto"))
    // The camera for the QR code: CameraX knows each phone's quirks (a Android phone on Android 17
    // refused a plain Camera2 preview request). Apache-2.0; the only AndroidX in the app.
    val camerax = "1.6.2"
    implementation("androidx.camera:camera-camera2:$camerax")
    implementation("androidx.camera:camera-lifecycle:$camerax")
    implementation("androidx.camera:camera-view:$camerax")
    // QR decoding: zxing-cpp (Apache-2.0, native, no Play services, no telemetry): inverted codes,
    // denoising for moire, high-resolution frames, and "found but not readable" results that drive
    // our auto-zoom. ML Kit's bundled model was the alternative; it is closed source and logs usage.
    implementation("io.github.zxing-cpp:android:3.2.0")
}
