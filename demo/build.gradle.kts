plugins {
    id("com.android.application")
}

val nativeProbe = providers.gradleProperty("enableNativeProbe").orNull == "true"

android {
    namespace = "org.andmx.runtime.demo"
    compileSdk = 36

    defaultConfig {
        applicationId = "org.andmx.runtime.demo"
        minSdk = 26
        targetSdk = 36
        versionCode = 1
        versionName = "0.1.0-alpha.1"
        ndk.abiFilters.add("arm64-v8a")
        buildConfigField("boolean", "NATIVE_PROBE", "false")
    }

    if (nativeProbe) {
        buildTypes.named("debug") {
            applicationIdSuffix = ".probe"
            buildConfigField("boolean", "NATIVE_PROBE", "true")
        }
        sourceSets.named("debug") {
            assets.srcDir(layout.buildDirectory.dir("native-probe/assets"))
            jniLibs.srcDir(layout.buildDirectory.dir("native-probe/jni"))
        }
    }

    buildFeatures.buildConfig = true
    packaging.jniLibs.useLegacyPackaging = true

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
}

dependencies {
    implementation(project(":runtime"))
}
