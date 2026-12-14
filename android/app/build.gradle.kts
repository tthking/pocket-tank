plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
}

val repoRoot = rootProject.projectDir.parentFile
val generatedAssetsDir = layout.buildDirectory.dir("generated/pocketTankAssets")

val syncPocketTankAssets by tasks.registering(Copy::class) {
    from(File(repoRoot, "model/out/model_q4.bin"))
    from(File(repoRoot, "model/out/tokenizer.bin"))
    from(File(repoRoot, "assets/sounds/sounds.bin"))
    into(generatedAssetsDir)
}

android {
    namespace = "com.pockettank.app"
    compileSdk = 34
    ndkVersion = "26.3.11579264"

    defaultConfig {
        applicationId = "com.pockettank.app"
        minSdk = 26
        targetSdk = 34
        versionCode = 1
        versionName = "0.4.4-android"

        ndk {
            abiFilters += listOf("arm64-v8a", "armeabi-v7a")
        }

        externalNativeBuild {
            cmake {
                cFlags += listOf("-std=c11", "-O2")
            }
        }
    }

    buildTypes {
        release {
            isMinifyEnabled = false
            proguardFiles(
                getDefaultProguardFile("proguard-android-optimize.txt"),
                "proguard-rules.pro"
            )
            signingConfig = signingConfigs.getByName("debug")
        }
        debug {
            isDebuggable = true
        }
    }

    sourceSets {
        getByName("main") {
            assets.srcDir(generatedAssetsDir)
        }
    }

    androidResources {
        noCompress += listOf("bin")
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }

    kotlinOptions {
        jvmTarget = "17"
    }

    externalNativeBuild {
        cmake {
            path = file("src/main/cpp/CMakeLists.txt")
            version = "3.22.1"
        }
    }
}

tasks.named("preBuild") {
    dependsOn(syncPocketTankAssets)
}

dependencies {
    implementation("androidx.core:core-ktx:1.13.1")
    implementation("androidx.appcompat:appcompat:1.7.0")
}
