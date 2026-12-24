plugins {
    id("com.android.application")
}

android {
    namespace = "io.github.pepe6500.optiremote"
    compileSdk {
        version = release(36) { minorApiLevel = 1 }
    }
    buildToolsVersion = "36.1.0"

    defaultConfig {
        applicationId = "io.github.pepe6500.optiremote"
        minSdk = 26
        // 37부터는 같은 와이파이의 PC에 접속할 때 새 권한(ACCESS_LOCAL_NETWORK)을 따로 물어야 한다.
        targetSdk = 36
        // 같은 앱 위에 새 버전을 설치하려면 versionCode가 커져야 한다. 0.5.0은 500, 1.2.3은 10203.
        versionCode = 500
        versionName = "0.5.0"
    }

    buildTypes {
        release {
            isMinifyEnabled = true
            isShrinkResources = true
            proguardFiles(getDefaultProguardFile("proguard-android-optimize.txt"))
            // 서명은 scripts/build-android.ps1이 따로 한다. 키가 Gradle과 CI를 거치지 않게 하기 위해서다.
        }
    }
    buildFeatures {
        buildConfig = true
    }
    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
    androidResources {
        localeFilters += listOf("en", "ko")
    }
    // 들어 있는 라이브러리 목록을 구글의 공개 키로 암호화해 APK에 넣는 기능. 스토어에 올리지 않으므로 뺀다.
    dependenciesInfo {
        includeInApk = false
        includeInBundle = false
    }
    testOptions {
        // 자바의 HttpURLConnection은 안드로이드와 달리 Origin 머리글을 막아 둔다.
        unitTests.all { it.jvmArgs("-Dsun.net.http.allowRestrictedHeaders=true") }
    }
    lint {
        warningsAsErrors = true
        abortOnError = true
        // 버전은 확인한 뒤 직접 올린다. 새 버전이 나올 때마다 빌드가 깨지면 안 된다.
        disable += listOf("GradleDependency", "AndroidGradlePluginVersion", "NewerVersionAvailable", "OldTargetApi")
    }
}

/** 라이선스 문서를 APK의 assets/licenses에 넣는다. */
abstract class CopyLicenses : DefaultTask() {
    @get:InputFiles abstract val documents: ConfigurableFileCollection
    @get:OutputDirectory abstract val assets: DirectoryProperty

    @TaskAction fun copy() {
        val folder = assets.get().asFile.resolve("licenses")
        folder.deleteRecursively()
        documents.forEach { it.copyTo(folder.resolve(it.name)) }
    }
}

androidComponents {
    onVariants { variant ->
        val copy = tasks.register<CopyLicenses>("copy${variant.name.replaceFirstChar(Char::uppercase)}Licenses") {
            val repository = rootDir.parentFile
            documents.from(
                listOf("LICENSE", "NOTICE.md", "THIRD_PARTY_LICENSES.md", "android/licenses/Apache-2.0.txt").map(repository::resolve))
        }
        variant.sources.assets?.addGeneratedSourceDirectory(copy, CopyLicenses::assets)
    }
}

dependencies {
    implementation("androidx.activity:activity:1.12.4")
    implementation("androidx.core:core:1.17.0")
    implementation("androidx.camera:camera-camera2:1.5.3")
    implementation("androidx.camera:camera-lifecycle:1.5.3")
    implementation("androidx.camera:camera-view:1.5.3")
    implementation("com.google.zxing:core:3.5.4")

    testImplementation("junit:junit:4.13.2")
    // 단위 시험에서는 안드로이드에 든 org.json이 빈 껍데기라서 진짜 구현을 쓴다.
    testImplementation("org.json:json:20250517")
}
