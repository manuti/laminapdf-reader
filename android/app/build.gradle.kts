// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import java.security.MessageDigest

plugins {
    alias(libs.plugins.android.application)
    alias(libs.plugins.compose)
}

// Hash of the pinned engine sources (with local patches applied): part of the disk tile cache key, so a
// build with a different rasterizer never reads tiles left by an earlier one.
val engineRoot = rootProject.projectDir.parentFile.resolve("external/laminapdf")
val engineDigest = MessageDigest.getInstance("SHA-256").also { md ->
    val files = listOf("core", "capi", "include").flatMap { dir ->
        engineRoot.resolve(dir).walkTopDown()
            .filter { it.isFile && it.extension in setOf("c", "cc", "cpp", "h", "in") }
            .toList()
    }.plus(engineRoot.resolve("CMakeLists.txt")).sortedBy { it.relativeTo(engineRoot).path }
    for (file in files) {
        md.update(file.relativeTo(engineRoot).path.toByteArray())
        md.update(0)
        md.update(file.readBytes())
    }
}
val engineHash = engineDigest.digest().take(8).joinToString("") { "%02x".format(it) }

android {
    namespace = "com.laminapdf.reader"
    compileSdk {
        version = release(37) { minorApiLevel = 2 }
    }
    ndkVersion = "30.0.16248370"

    defaultConfig {
        applicationId = "com.laminapdf.reader"
        minSdk = 27
        targetSdk = 36
        versionCode = 1
        versionName = "0.0.1"
        buildConfigField("String", "ENGINE_HASH", "\"$engineHash\"")
        ndk { abiFilters += listOf("arm64-v8a", "armeabi-v7a") }
        externalNativeBuild {
            cmake {
                // armeabi-v7a (SHIELD's Tegra K1): compile with NEON (-mfpu=neon) so libjpeg-turbo and
                // OpenJPEG use their 32-bit NEON kernels too. arm64-v8a is unaffected (NEON is mandatory).
                arguments += "-DANDROID_ARM_NEON=ON"
            }
        }
    }

    buildTypes {
        debug {
            // Native code optimised in debug builds too, so that performance work measures real code.
            externalNativeBuild { cmake { arguments += "-DCMAKE_BUILD_TYPE=RelWithDebInfo" } }
        }
        release {
            isMinifyEnabled = true
            proguardFiles(getDefaultProguardFile("proguard-android-optimize.txt"), "proguard-rules.pro")
        }
    }

    externalNativeBuild {
        cmake {
            path = file("src/main/cpp/CMakeLists.txt")
            version = "4.1.2"
        }
    }

    buildFeatures {
        compose = true
        buildConfig = true
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
}

dependencies {
    implementation(platform(libs.compose.bom))
    implementation(libs.compose.ui)
    implementation(libs.compose.foundation)
    implementation(libs.compose.material3)
    implementation(libs.activity.compose)
    testImplementation("junit:junit:4.13.2")
}
