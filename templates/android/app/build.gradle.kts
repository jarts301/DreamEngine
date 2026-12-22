// Packages a game that CMake has already compiled. Run it through the <game>_apk CMake target,
// which supplies these properties.

import java.util.Properties

plugins {
    id("com.android.application")
}

fun dreamProperty(name: String): String = providers.gradleProperty(name).getOrElse("")
fun dreamList(name: String): List<String> = dreamProperty(name).split(",").filter { it.isNotEmpty() }

// What signs release builds (ADR 0136): the upload key a file outside every repository names, or
// "debug" for the debug key, which Google Play refuses. Only the file's path is passed here, so the
// passwords are in no command line and no log.
val signingName = dreamProperty("dreamSigning")
val uploadKey: Properties? =
    if (signingName.isEmpty() || signingName == "debug") {
        null
    } else {
        val settings = file(signingName)
        if (!settings.isFile) {
            throw GradleException("DREAM_ANDROID_SIGNING names '$settings', which isn't a file")
        }
        Properties().apply { settings.inputStream().use { load(it) } }.also { key ->
            val missing = listOf("storeFile", "storePassword", "keyAlias")
                .filter { key.getProperty(it).isNullOrBlank() }
            if (missing.isNotEmpty()) {
                throw GradleException("'$settings' doesn't give " + missing.joinToString(", "))
            }
            // Beside the settings file, unless it is a whole path.
            val store = settings.absoluteFile.parentFile.resolve(key.getProperty("storeFile"))
            if (!store.isFile) {
                throw GradleException("'$settings' names the keystore '$store', which isn't a " +
                    "file. Write its path with forward slashes")
            }
            key.setProperty("storeFile", store.path)
        }
    }
if (signingName.isEmpty() && dreamProperty("dreamNeedsSigning") == "true") {
    throw GradleException("A release needs the game's upload key: set DREAM_ANDROID_SIGNING to " +
        "the signing.properties file that `dream upload-key` makes, or to \"debug\" for a build " +
        "to test, which Google Play refuses (ADR 0136)")
}

android {
    namespace = "org.dreamengine.template"
    compileSdk = 36
    buildToolsVersion = "35.0.0"

    defaultConfig {
        applicationId = dreamProperty("dreamApplicationId")
        minSdk = 29
        // What Google Play requires of new apps and updates, raised each August:
        // https://developer.android.com/google/play/requirements/target-sdk
        targetSdk = 36
        // The game's version, from dream_add_game (ADR 0048).
        versionCode = dreamProperty("dreamVersionCode").toIntOrNull() ?: 1
        versionName = dreamProperty("dreamVersionName").ifEmpty { "1.0" }
        manifestPlaceholders["dreamDisplayName"] = dreamProperty("dreamDisplayName")
        // The game's icon, which CMake makes into a resource (ADR 0138), or the system's plain one
        // for a build without the tool that makes it.
        manifestPlaceholders["dreamIcon"] =
            dreamProperty("dreamIcon").ifEmpty { "@android:drawable/sym_def_app_icon" }
        ndk {
            abiFilters += "arm64-v8a"
        }
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }

    // Gradle strips the release libraries' symbols from what ships with the NDK's tools.
    dreamProperty("dreamNdkDir").takeIf { it.isNotEmpty() }?.let { ndkPath = it }
    dreamProperty("dreamNdkVersion").takeIf { it.isNotEmpty() }?.let { ndkVersion = it }

    if (uploadKey != null) {
        signingConfigs.create("upload") {
            storeFile = file(uploadKey.getProperty("storeFile"))
            storePassword = uploadKey.getProperty("storePassword")
            keyAlias = uploadKey.getProperty("keyAlias")
            // A PKCS12 keystore, keytool's kind, has one password for both.
            keyPassword = uploadKey.getProperty("keyPassword") ?: storePassword
        }
    }

    buildTypes {
        release {
            // Without an upload key, the debug key lets a release APK be installed for testing.
            signingConfig = signingConfigs.getByName(if (uploadKey != null) "upload" else "debug")
            // The symbols go into the bundle, for Google Play's crash reports (ADR 0048).
            ndk {
                debugSymbolLevel = "FULL"
            }
        }
    }

    sourceSets.getByName("main") {
        // The permissions the game's modules ask for, such as INTERNET for one that uploads crash
        // reports, and the elements they add to <manifest> and <application>, such as a store
        // SDK's <meta-data>, put into a copy of the manifest (ADR 0043, 0093). A game whose modules
        // add nothing gets it as it is.
        val permissions = dreamList("dreamPermissions")
        val manifestParts = dreamList("dreamManifestParts").map { file(it).readText().trimEnd() }
        val applicationParts =
            dreamList("dreamApplicationParts").map { file(it).readText().trimEnd() }
        if (permissions.isNotEmpty() || manifestParts.isNotEmpty() || applicationParts.isNotEmpty()) {
            val lines = permissions.joinToString("") {
                "    <uses-permission android:name=\"android.permission.$it\" />\n"
            } + manifestParts.joinToString("") { it + "\n" }
            val applicationLines = applicationParts.joinToString("") { it + "\n" }
            val manifest = file("src/main/AndroidManifest.xml").readText()
                .replaceFirst("\n    <application", "\n" + lines + "\n    <application")
                .replaceFirst("\n    </application>", "\n" + applicationLines + "    </application>")
            val copy = file(dreamProperty("dreamBuildDir") + "/manifest/AndroidManifest.xml")
            copy.parentFile.mkdirs()
            copy.writeText(manifest)
            this.manifest.srcFile(copy)
        }
        java.srcDirs(dreamList("dreamJavaDirs"))
        res.srcDirs(dreamList("dreamResDirs"))
        jniLibs.srcDir(dreamProperty("dreamNativeDir"))
        assets.srcDirs(dreamList("dreamAssetDirs"))
    }

    packaging {
        jniLibs {
            // SDL opens the game's library by its path on disk, which exists only if libraries are
            // unpacked at install time.
            useLegacyPackaging = true
            // Debug builds keep the libraries' symbols; release builds ship them stripped.
            if (dreamProperty("dreamKeepSymbols") == "true") {
                keepDebugSymbols += "**/*.so"
            }
        }
    }

    lint {
        checkReleaseBuilds = false
    }
}

// The Android libraries the game's modules call from their Java code, such as a store's SDK
// (ADR 0093).
dependencies {
    dreamList("dreamDependencies").forEach { add("implementation", it) }
}
