// Zan Mobile Android Gradle build (single source of truth for debug and release APKs).
// Signing credentials are strictly read from environment variables; when absent,
// release builds cleanly fall back to unsigned packaging without committing any keystore.
plugins {
    id("com.android.application")
}

val zanAppId = providers.environmentVariable("ZAN_ANDROID_APP_ID").orElse("surf.afk.zan").get()
val zanVersionName = providers.environmentVariable("ZAN_MOBILE_VERSION").orElse("0.1.0").get()
val zanVersionCode = providers.environmentVariable("ZAN_MOBILE_VERSION_CODE").orElse("1").get().toInt()

val invarAndroidDir = providers.gradleProperty("zanInvarAndroidDir")
    .orElse(providers.environmentVariable("ZAN_INVAR_ANDROID_DIR"))
    .orNull
val jniLibsDir = providers.gradleProperty("zanAndroidJniLibsDir")
    .orElse(providers.environmentVariable("ZAN_ANDROID_JNI_LIBS_DIR"))
    .orNull
val androidOutDir = providers.gradleProperty("zanAndroidBuildDir")
    .orElse(providers.environmentVariable("ZAN_ANDROID_BUILD_DIR"))
    .orNull

if (!androidOutDir.isNullOrBlank()) {
    layout.buildDirectory.set(file(androidOutDir))
}

val releaseKeystorePath = providers.environmentVariable("ZAN_ANDROID_KEYSTORE_PATH").orNull
val releaseKeystorePassword = providers.environmentVariable("ZAN_ANDROID_KEYSTORE_PASSWORD").orNull
val releaseKeyAlias = providers.environmentVariable("ZAN_ANDROID_KEY_ALIAS").orNull
val releaseKeyPassword = providers.environmentVariable("ZAN_ANDROID_KEY_PASSWORD").orNull
val hasReleaseSigning = !releaseKeystorePath.isNullOrBlank() &&
    !releaseKeystorePassword.isNullOrBlank() &&
    !releaseKeyAlias.isNullOrBlank() &&
    !releaseKeyPassword.isNullOrBlank()

android {
    namespace = "dev.invar"
    compileSdk = 35

    defaultConfig {
        applicationId = zanAppId
        // MainActivity unconditionally uses API 28 getLongVersionCode() and API 30 WindowInsets.getInsets().
        minSdk = 30
        targetSdk = 35
        versionCode = zanVersionCode
        versionName = zanVersionName

        ndk {
            abiFilters += listOf("arm64-v8a")
        }
    }

    sourceSets {
        getByName("main") {
            manifest.srcFile("AndroidManifest.xml")
            java.directories.add("src/main/java")
            if (!invarAndroidDir.isNullOrBlank()) {
                java.directories.add("$invarAndroidDir/app/src/main/java")
                java.directories.add("$invarAndroidDir/jzlib/src")
                res.directories.add("$invarAndroidDir/app/src/main/res")
            }
            if (!jniLibsDir.isNullOrBlank()) {
                jniLibs.directories.add(jniLibsDir)
            }
        }
    }

    signingConfigs {
        if (hasReleaseSigning) {
            create("release") {
                storeFile = file(releaseKeystorePath!!)
                storePassword = releaseKeystorePassword
                keyAlias = releaseKeyAlias
                keyPassword = releaseKeyPassword
            }
        }
    }

    buildTypes {
        getByName("debug") {
            isMinifyEnabled = false
        }
        getByName("release") {
            isMinifyEnabled = false
            if (hasReleaseSigning) {
                signingConfig = signingConfigs.getByName("release")
            }
        }
    }

    packaging {
        jniLibs {
            // Preserve 16 KB ELF page alignment required by Android 15+ devices.
            useLegacyPackaging = false
        }
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
}

dependencies {
    implementation("androidx.core:core:1.16.0")
    implementation("androidx.window:window:1.5.1")
    implementation("androidx.window:window-core:1.5.1")
    implementation("androidx.window:window-java:1.5.1")
    implementation("androidx.webkit:webkit:1.15.0")
    implementation("androidx.media3:media3-common:1.8.0")
    implementation("androidx.media3:media3-datasource:1.8.0")
    implementation("androidx.media3:media3-exoplayer:1.8.0")
    implementation("androidx.media3:media3-extractor:1.8.0")

    // Native Android Google OAuth transport (mobile_core::MobileAuthTransport::AndroidPlayAuth):
    // Identity.getAuthorizationClient(activity).authorize(AuthorizationRequest) binds to
    // applicationId + signing certificate SHA-1 and delivers access_token + grantedScopes
    // directly on-device with zero local /token POST exchanges or custom URL schemes.
    implementation("com.google.android.gms:play-services-auth:21.3.0")
}
