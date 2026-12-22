// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import java.net.URI
import java.security.MessageDigest
import java.util.Properties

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
        // The store identity; the code keeps its own package name (namespace).
        applicationId = "com.securecmd.laminapdf.reader"
        minSdk = 27
        targetSdk = 36
        versionCode = 1
        versionName = "0.1.0"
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

    // Release signing: the upload key and its passwords live outside the repository, in a properties file named by
    // LAMINA_SIGNING (storeFile, storePassword, keyAlias, keyPassword). Without it, release builds are unsigned.
    val signing = System.getenv("LAMINA_SIGNING")?.let { file(it) }?.takeIf { it.exists() }
    if (signing != null) {
        val props = Properties().apply { signing.inputStream().use { load(it) } }
        signingConfigs {
            create("release") {
                storeFile = file(props.getProperty("storeFile"))
                storePassword = props.getProperty("storePassword")
                keyAlias = props.getProperty("keyAlias")
                keyPassword = props.getProperty("keyPassword")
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
            if (signing != null) signingConfig = signingConfigs.getByName("release")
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
}

// Substitute fonts for text whose font a PDF does not carry: the Liberation families (SIL Open Font License
// 1.1), the same release the engine's build uses, fetched and checked here and shipped in the assets.
val fontsUrl = "https://github.com/liberationfonts/liberation-fonts/files/7261482/liberation-fonts-ttf-2.1.5.tar.gz"
val fontsSha256 = "7191c669bf38899f73a2094ed00f7b800553364f90e2637010a69c0e268f25d0"
val fontsArchive = layout.buildDirectory.file("fonts/liberation-fonts-ttf-2.1.5.tar.gz")

val downloadFonts by tasks.registering {
    outputs.file(fontsArchive)
    doLast {
        val out = fontsArchive.get().asFile
        if (!out.exists()) {
            out.parentFile.mkdirs()
            URI(fontsUrl).toURL().openStream().use { input -> out.outputStream().use { input.copyTo(it) } }
        }
        val digest = MessageDigest.getInstance("SHA-256").digest(out.readBytes())
        val hex = digest.joinToString("") { "%02x".format(it) }
        if (hex != fontsSha256) {
            out.delete()
            throw GradleException("liberation fonts: checksum $hex, expected $fontsSha256")
        }
    }
}

abstract class FontAssets : DefaultTask() {
    @get:InputFile abstract val archive: RegularFileProperty
    @get:OutputDirectory abstract val outputDir: DirectoryProperty
    @get:Inject abstract val archives: ArchiveOperations
    @get:Inject abstract val files: FileSystemOperations

    @TaskAction
    fun run() {
        files.sync {
            from(archives.tarTree(archives.gzip(archive.get().asFile))) {
                include("**/*.ttf", "**/LICENSE")
                eachFile { path = "fonts/" + name.replace("LICENSE", "LICENSE-Liberation.txt") }
                includeEmptyDirs = false
            }
            into(outputDir)
        }
    }
}

val fontAssets by tasks.registering(FontAssets::class) {
    dependsOn(downloadFonts)
    archive.set(fontsArchive)
}

androidComponents {
    onVariants { variant ->
        variant.sources.assets?.addGeneratedSourceDirectory(fontAssets, FontAssets::outputDir)
    }
}
