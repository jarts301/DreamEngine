// Packages a game that CMake has already compiled. Run it through the <game>_apk CMake target,
// which supplies these properties.

plugins {
    id("com.android.application")
}

fun dreamProperty(name: String): String = providers.gradleProperty(name).getOrElse("")
fun dreamList(name: String): List<String> = dreamProperty(name).split(",").filter { it.isNotEmpty() }

android {
    namespace = "org.dreamengine.template"
    compileSdk = 35
    buildToolsVersion = "35.0.0"

    defaultConfig {
        applicationId = dreamProperty("dreamApplicationId")
        minSdk = 29
        targetSdk = 35
        // The game's version, from dream_add_game (ADR 0048).
        versionCode = dreamProperty("dreamVersionCode").toIntOrNull() ?: 1
        versionName = dreamProperty("dreamVersionName").ifEmpty { "1.0" }
        manifestPlaceholders["dreamDisplayName"] = dreamProperty("dreamDisplayName")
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

    buildTypes {
        release {
            // Lets a release build be installed for testing. Publishing needs a real signing key.
            signingConfig = signingConfigs.getByName("debug")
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
