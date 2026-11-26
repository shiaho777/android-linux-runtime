plugins {
    id("com.android.library")
}

group = "org.andmx"
version = "0.1.0-alpha.1"

android {
    namespace = "org.andmx.runtime"
    compileSdk = 36

    defaultConfig {
        minSdk = 26
        ndk.abiFilters.add("arm64-v8a")
    }

    sourceSets.named("main") {
        assets.srcDir(layout.buildDirectory.dir("engine/assets"))
        jniLibs.srcDir(layout.buildDirectory.dir("engine/jni"))
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
}

val verifyEngine = tasks.register("verifyEngine") {
    val files = listOf(
        "engine/assets/linux-runtime/vmlinuz",
        "engine/assets/linux-runtime/boot.version",
        "engine/assets/linux-runtime/initramfs",
        "engine/assets/linux-runtime/disk.template",
        "engine/assets/linux-runtime/keymaps/en-us",
        "engine/jni/arm64-v8a/liblinux_runtime.so",
        "engine/jni/arm64-v8a/libqemu-system-aarch64.so",
    )
    doLast {
        check(files.all { layout.buildDirectory.file(it).get().asFile.isFile }) {
            "Prepare the verified engine assets with python3 tools/prepare.py before building."
        }
    }
}

tasks.named("preBuild") { dependsOn(verifyEngine) }
