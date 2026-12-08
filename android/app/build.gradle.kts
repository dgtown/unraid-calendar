plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
}

android {
    namespace = "io.github.dgtown.calendarsender"
    compileSdk = 35

    defaultConfig {
        applicationId = "io.github.dgtown.calendarsender"
        minSdk = 31 // Android 12: the Bluetooth permissions this app asks for
        targetSdk = 35
        // CI passes the build number so each new APK installs over the last one.
        versionCode = (project.findProperty("versionCode") as String?)?.toInt() ?: 1
        versionName = "1.${versionCode}"
    }

    signingConfigs {
        // A fixed key kept in the repo, so every build (from any machine or CI run) can update the
        // installed app. Only for sideloading this personal app; it is not a Play Store key.
        create("sideload") {
            storeFile = file("sideload.keystore")
            storePassword = "calendar"
            keyAlias = "calendar-sender"
            keyPassword = "calendar"
        }
    }

    buildTypes {
        release {
            isMinifyEnabled = false
            signingConfig = signingConfigs.getByName("sideload")
        }
        debug {
            signingConfig = signingConfigs.getByName("sideload")
        }
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
    kotlinOptions {
        jvmTarget = "17"
    }

    packaging {
        resources.excludes += setOf("META-INF/LICENSE*", "META-INF/NOTICE*", "META-INF/DEPENDENCIES", "META-INF/versions/9/module-info.class")
    }

    testOptions {
        unitTests.all {
            it.environment("EXPECTED_LINES", System.getenv("EXPECTED_LINES") ?: "")
        }
    }
}

dependencies {
    implementation("net.sf.biweekly:biweekly:0.6.8") // reads .ics, including repeating events
    implementation("androidx.activity:activity-ktx:1.9.3")
    implementation("androidx.lifecycle:lifecycle-runtime-ktx:2.8.7")
    implementation("androidx.work:work-runtime-ktx:2.10.0")
    implementation("org.jetbrains.kotlinx:kotlinx-coroutines-android:1.9.0")
    testImplementation("junit:junit:4.13.2")
}
