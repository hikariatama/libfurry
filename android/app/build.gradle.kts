import java.io.File

plugins {
  id("com.android.application")
  id("org.jetbrains.kotlin.android")
  id("org.jetbrains.kotlin.plugin.compose")
  id("org.jetbrains.kotlin.plugin.serialization")
}

val repoVersion: String = rootProject.file("../VERSION").readText().trim()
val versionParts = repoVersion.split(".").map { it.toIntOrNull() ?: 0 }
val computedVersionCode = (versionParts.getOrElse(0) { 1 } * 10000) +
  (versionParts.getOrElse(1) { 0 } * 100) +
  versionParts.getOrElse(2) { 0 }

android {
  namespace = "so.avx.libfurry"
  compileSdk = 35

  defaultConfig {
    applicationId = "so.avx.libfurry"
    minSdk = 26
    targetSdk = 35
    versionCode = computedVersionCode.coerceAtLeast(1)
    versionName = repoVersion
    testInstrumentationRunner = "androidx.test.runner.AndroidJUnitRunner"
    buildConfigField("String", "APP_VERSION", "\"$repoVersion\"")
    vectorDrawables.useSupportLibrary = true
  }

  signingConfigs {
    val ksPath = System.getenv("ANDROID_KEYSTORE_PATH")
    if (!ksPath.isNullOrBlank() && File(ksPath).isFile) {
      create("release") {
        storeFile = File(ksPath)
        storePassword = System.getenv("ANDROID_KEYSTORE_PASSWORD") ?: ""
        keyAlias = System.getenv("ANDROID_KEY_ALIAS") ?: ""
        keyPassword = System.getenv("ANDROID_KEY_PASSWORD") ?: ""
      }
    }
  }

  buildTypes {
    release {
      isMinifyEnabled = true
      isShrinkResources = true
      proguardFiles(
        getDefaultProguardFile("proguard-android-optimize.txt"),
        "proguard-rules.pro"
      )
      signingConfig = signingConfigs.findByName("release") ?: signingConfigs.getByName("debug")
    }
    debug {
      applicationIdSuffix = ".debug"
      versionNameSuffix = "-debug"
    }
  }

  compileOptions {
    sourceCompatibility = JavaVersion.VERSION_17
    targetCompatibility = JavaVersion.VERSION_17
  }

  buildFeatures {
    compose = true
    buildConfig = true
  }

  packaging {
    resources {
      excludes += "/META-INF/{AL2.0,LGPL2.1}"
      excludes += "/META-INF/DEPENDENCIES"
    }
  }

  testOptions {
    unitTests.isReturnDefaultValues = true
  }
}

kotlin {
  compilerOptions {
    jvmTarget.set(org.jetbrains.kotlin.gradle.dsl.JvmTarget.JVM_17)
  }
}

dependencies {
  val composeBom = platform("androidx.compose:compose-bom:2024.12.01")
  implementation(composeBom)
  implementation("androidx.compose.ui:ui")
  implementation("androidx.compose.ui:ui-graphics")
  implementation("androidx.compose.foundation:foundation")
  implementation("androidx.compose.material3:material3")
  implementation("androidx.compose.material:material-icons-extended")

  implementation("androidx.core:core-ktx:1.15.0")
  implementation("androidx.activity:activity-compose:1.9.3")
  implementation("androidx.lifecycle:lifecycle-runtime-compose:2.8.7")
  implementation("androidx.lifecycle:lifecycle-viewmodel-compose:2.8.7")
  implementation("androidx.security:security-crypto:1.1.0-alpha06")

  implementation("com.squareup.okhttp3:okhttp:4.12.0")
  implementation("org.jetbrains.kotlinx:kotlinx-serialization-json:1.7.3")
  implementation("org.jetbrains.kotlinx:kotlinx-coroutines-android:1.9.0")

  implementation("io.coil-kt.coil3:coil-compose:3.0.4")
  implementation("io.coil-kt.coil3:coil-network-okhttp:3.0.4")
  implementation("io.coil-kt.coil3:coil-gif:3.0.4")

  implementation("androidx.media3:media3-exoplayer:1.5.1")
  implementation("androidx.media3:media3-ui:1.5.1")
  implementation("androidx.media3:media3-datasource-okhttp:1.5.1")

  testImplementation("junit:junit:4.13.2")
  testImplementation("org.jetbrains.kotlinx:kotlinx-coroutines-test:1.9.0")
  testImplementation("com.squareup.okhttp3:mockwebserver:4.12.0")
}
