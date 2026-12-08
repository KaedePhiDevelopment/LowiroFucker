# LowiroFucker

一个基于 LSPosed / libxposed 的 Android 模块，用于调整 Arcaea 及兼容应用的音频缓冲参数。模块通过 Java 层方法 Hook 管理加载时机，并在需要时使用 Dobby Hook FMOD 的 native 方法。
> Why are you doing this Lowiro?!

## 功能

- **AudioManager 参数调整**：Hook `AudioManager.getProperty()`，可自定义应用读取到的 `OUTPUT_FRAMES_PER_BUFFER`。
- **FMOD DSP 缓冲调整**：在目标应用使用的 `libfmod.so` 中 Hook `System::setDSPBufferSize`，并在 `System::init` 前再次应用配置。
- **加载时机管理**：通过 libxposed Hook `Runtime.load0` / `Runtime.loadLibrary0` 识别 FMOD 加载时机，并使用原始调用方的 `Class` 在目标应用的加载器命名空间中预加载库。**不再 Hook `android_dlopen_ext`**。
- **配置界面**：Jetpack Compose + Material 3；通过 Xposed Service Remote Preferences 保存配置。

## 技术实现

当前方案主要由以下部分组成：

1. **Java 层 Hook（libxposed）**：`HookModule.kt` 使用 LSPosed 提供的现代 libxposed API。它负责拦截 `Runtime.load0` / `Runtime.loadLibrary0`、`AudioManager.getProperty()`，并在可用时 Hook `low.moe.AppActivity` 的音频初始化相关方法。
2. **FMOD 加载与时序**：在目标应用开始加载 FMOD 相关库时，借助 `Runtime.load0` 的原始调用方加载目标应用自己的 `libfmod.so`，避免把库加载到模块的错误 ClassLoader 命名空间。`AppActivity` 方法 Hook 用于在 FMOD 初始化前尝试安装 native Hook。
3. **Native FMOD Hook（JNI + Dobby）**：`native-hook.c` 通过 JNI 接收配置，并使用 Dobby Hook 目标应用实际使用的 FMOD 映射。`setDSPBufferSize` 会被替换为配置值；`System::init` 前会再次设置缓冲；`setSoftwareFormat` 和 `setOutput` 当前只记录调用并继续执行原函数。Dobby 的 inline hook 仅用于这一 native 方法拦截环节，并非模块的 Java Hook 机制。
4. **配置同步**：模块 App 使用 `XposedServiceHelper` 连接 Xposed Service，通过 Remote Preferences 将设置提供给目标进程。

## 兼容性与要求

- Android 11（API 30）及以上
- 仅支持 `arm64-v8a`
- 已安装支持 libxposed API 的 LSPosed；模块声明最低 API 101，目标 API 102
- 默认作用域：`moe.low.arc`、`com.xd.arcaea.tapcn`（见 `scope.list`）

FMOD Hook 依赖目标库包含相应 FMOD 符号；经过高度修改或符号不兼容的 FMOD 版本可能无法 Hook。AudioManager 参数仅影响应用读取到的属性值，不保证设备实际音频缓冲或延迟一定改变。

## 安装与使用

1. 安装构建好的 APK。
2. 在 LSPosed 管理器中启用模块，并为目标应用勾选作用域。
3. 打开模块 App，确认 Xposed Service 已连接后修改设置并保存。
4. 完全关闭并重新启动目标应用，使其重新读取配置并安装 Hook。

### 可配置项

| 配置项                   | 默认值 | 说明                                         |
|--------------------------|-------:|----------------------------------------------|
| AudioManager Hook        |   禁用 | 是否修改 `OUTPUT_FRAMES_PER_BUFFER` 的返回值 |
| AudioManager Buffer Size |  `192` | Hook 启用时返回的帧数                        |
| FMOD Hook                |   启用 | 是否安装 FMOD native 方法 Hook               |
| DSP Buffer Length        |   `16` | 传给 FMOD `setDSPBufferSize` 的长度          |
| DSP Num Buffers          |    `2` | 传给 FMOD `setDSPBufferSize` 的缓冲数量      |

较小的 DSP 缓冲可能降低缓冲延迟，但也可能造成爆音、卡顿或丢帧；具体效果取决于设备、音频驱动和游戏版本。建议逐步调整并实际测试稳定性。

## 构建

需要 JDK 17+、Android SDK（compileSdk 37）、Android NDK 和 CMake 3.22+。Dobby 作为 Git 子模块使用，首次构建前初始化子模块：

```powershell
git submodule update --init --recursive
.\gradlew.bat :app:assembleRelease
```

APK 产物位于 `app/build/outputs/apk/`。

## 目录结构

```text
app/src/main/
├── cpp/
│   ├── CMakeLists.txt            # Native 构建配置及 Dobby 集成
│   ├── native-hook.c             # JNI 与 FMOD native 方法 Hook
│   └── third_party/Dobby/        # Dobby 子模块
├── java/com/nsct/lowirofucker/
│   ├── ConfigManager.kt          # 配置键、默认值与 Remote Preferences
│   ├── HookModule.kt             # libxposed 模块入口及 Java Hook
│   ├── NativeHook.kt             # Native JNI 接口
│   ├── ServiceManager.kt         # Xposed Service 连接管理
│   └── MainActivity.kt           # Compose 配置界面
└── resources/META-INF/xposed/
    ├── module.prop               # libxposed API 版本声明
    ├── scope.list                # 默认作用域
    └── java_init.list            # 模块入口类
```

## 免责声明

本项目仅供学习与技术研究，使用造成的任何后果由使用者自行承担。

## 侵权联系

如有侵权或其他问题，请通过 GitHub Issues 或通过[邮箱](mailto:nrlt@nuanr-mxi.com)联系。
