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
        consumerProguardFiles("consumer-rules.pro")
        ndk.abiFilters.add("arm64-v8a")
    }

    packaging.jniLibs.keepDebugSymbols += "**/libalr_*so"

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
        "engine/assets/linux-runtime/arm64.tsv",
        "engine/assets/linux-runtime/vmlinuz",
        "engine/assets/linux-runtime/boot.version",
        "engine/assets/linux-runtime/initramfs",
        "engine/assets/linux-runtime/graphics.cpio",
        "engine/assets/linux-runtime/disk.template",
        "engine/assets/linux-runtime/keymaps/en-us",
        "engine/jni/arm64-v8a/liblinux_runtime.so",
        "engine/jni/arm64-v8a/libalr_frame.so",
        "engine/jni/arm64-v8a/libalr_wasi.so",
        "engine/jni/arm64-v8a/libalr_musl.so",
        "engine/jni/arm64-v8a/libalr_fixed.so",
        "engine/jni/arm64-v8a/libalr_ldconfig.so",
        "engine/jni/arm64-v8a/libalr_entry.so",
        "engine/jni/arm64-v8a/libalr_filter.so",
        "engine/jni/arm64-v8a/libalr_image.so",
        "engine/jni/arm64-v8a/libalr_xsession.so",
        "engine/jni/arm64-v8a/libalr_parallel.so",
        "engine/jni/arm64-v8a/libalr_integrity.so",
        "engine/assets/linux-runtime/mbedtls-LICENSE",
        "engine/jni/arm64-v8a/libalr_iconv.so",
        "engine/jni/arm64-v8a/libalr_onig.so",
        "engine/jni/arm64-v8a/libalr_jq.so",
        "engine/jni/arm64-v8a/libalr_jq_cli.so",
        "engine/jni/arm64-v8a/libqemu-system-aarch64.so",
    )
    doLast {
        check(files.all { layout.buildDirectory.file(it).get().asFile.isFile }) {
            "Prepare the verified engine assets with python3 tools/prepare.py before building."
        }
    }
}

tasks.named("preBuild") { dependsOn(verifyEngine) }
