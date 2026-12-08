package com.nsct.lowirofucker

import android.content.SharedPreferences
import android.util.Log
import io.github.libxposed.api.XposedInterface
import io.github.libxposed.api.XposedModule
import io.github.libxposed.api.XposedModuleInterface.ModuleLoadedParam
import io.github.libxposed.api.XposedModuleInterface.PackageReadyParam

class HookModule : XposedModule() {

    companion object {
        private const val TAG = "LowiroFucker"
        private const val TARGET_PACKAGE = "moe.low.arc"
    }

    @Volatile private var bufferSize: Int = ConfigManager.DEFAULT_BUFFER_SIZE.toInt()
    @Volatile private var isEnabled: Boolean = ConfigManager.DEFAULT_ENABLED

    @Volatile private var fmodDspBufferLen: Int = ConfigManager.DEFAULT_FMOD_DSP_BUFFER_LEN.toInt()
    @Volatile private var fmodDspNumBuffers: Int = ConfigManager.DEFAULT_FMOD_DSP_NUM_BUFFERS.toInt()
    @Volatile private var fmodEnabled: Boolean = ConfigManager.DEFAULT_FMOD_ENABLED

    @Volatile private var appNativeLibDir: String? = null
    @Volatile private var fmodPreloaded = false
    @Volatile private var fmodPreloading = false
    private var load0Invoker: XposedInterface.Invoker<*, *>? = null

    private val remotePrefs: SharedPreferences by lazy {
        getRemotePreferences(ConfigManager.PREFS_GROUP)
    }

    override fun onModuleLoaded(param: ModuleLoadedParam) {
        log(Log.INFO, TAG, "onModuleLoaded in process: ${param.processName}")
        val moduleApk = runCatching { getModuleApplicationInfo().sourceDir }.getOrNull()
        if (moduleApk != null) {
            runCatching { NativeHook.load(moduleApk) }
                .onFailure { log(Log.ERROR, TAG, "NativeHook load failed: ${it.stackTraceToString()}") }
        }
        if (param.processName == TARGET_PACKAGE) {
            installEarlyLoadHooks()
        }
        loadConfig()
        runCatching {
            NativeHook.nativeUpdateConfig(fmodDspBufferLen, fmodDspNumBuffers)
            // Do not hook android_dlopen_ext: Dobby on the linker function is unreliable
            // and logging inside it can recurse.
        }.onFailure { log(Log.ERROR, TAG, "Native config failed: ${it.stackTraceToString()}") }
    }

    /**
     * The game loads libfmodProvider/libfmod via System.load/loadLibrary while its
     * native engine starts, before onPackageReady. Hook Runtime.load0/loadLibrary0
     * instead of System.*: they receive the original caller Class as arg 0, so the
     * library still loads into the game's classloader namespace (hooking System.*
     * breaks that and makes libfmod's JNI_OnLoad fail).
     */
    private fun installEarlyLoadHooks() {
        val rt = runCatching { Class.forName("java.lang.Runtime") }.getOrNull() ?: return
        for (name in arrayOf("loadLibrary0", "load0")) {
            val m = runCatching {
                rt.declaredMethods.firstOrNull {
                    it.name == name &&
                        it.parameterTypes.size == 2 &&
                        it.parameterTypes[0] == Class::class.java &&
                        it.parameterTypes[1] == String::class.java
                }
            }.getOrNull() ?: continue
            runCatching { m.isAccessible = true }
            if (name == "load0") {
                load0Invoker = runCatching { getInvoker(m) }.getOrNull()
            }
            safeHook("Runtime.$name") {
                hook(m).intercept { chain ->
                    val fromClass = chain.getArg(0) as? Class<*> ?: Any::class.java
                    val arg = chain.getArg(1) as? String ?: ""
                    if (!fmodPreloaded &&
                        (arg.contains("fmod", true) || arg.contains("cocos", true))
                    ) {
                        preloadFmod(fromClass)
                    }
                    chain.proceed()
                }
            }
            log(Log.INFO, TAG, "Hooked Runtime.$name")
        }
    }

    /**
     * Load libfmod into the game's classloader BEFORE its provider native init,
     * then install the Dobby hooks via the Invoker (bypasses our own hook).
     */
    private fun preloadFmod(fromClass: Class<*>) {
        if (fmodPreloaded || fmodPreloading) return
        val dir = appNativeLibDir
        val invoker = load0Invoker
        if (dir == null || invoker == null) {
            log(Log.WARN, TAG, "Cannot preload fmod: dir=$dir invoker=${invoker != null}")
            return
        }
        fmodPreloading = true
        try {
            val path = "$dir/libfmod.so"
            val loaded = runCatching {
                invoker.invoke(Runtime.getRuntime(), fromClass, path)
            }.onFailure {
                log(Log.WARN, TAG, "Preload of $path failed: ${it.stackTraceToString()}")
            }.isSuccess
            if (!loaded) return
            val ret = runCatching {
                NativeHook.nativeInstallHook("libfmod.so", fmodDspBufferLen, fmodDspNumBuffers)
            }.getOrElse { -99 }
            fmodPreloaded = true
            log(Log.INFO, TAG, "Preloaded libfmod via game caller, native hook ret=$ret")
        } finally {
            fmodPreloading = false
        }
    }

    override fun onPackageReady(param: PackageReadyParam) {
        if (param.packageName != TARGET_PACKAGE) return
        appNativeLibDir = param.applicationInfo.nativeLibraryDir
        loadConfig()

        if (!isEnabled && !fmodEnabled) {
            log(Log.INFO, TAG, "All hooks disabled, skipping $TARGET_PACKAGE")
            return
        }

        val cl = param.classLoader

        if (isEnabled) {
            installAudioManagerHooks(cl)
        }

        if (fmodEnabled) {
            // Install the native FMOD hooks at the AppActivity native-method boundary,
            // BEFORE libfmodProvider's AudioProviderFMODAndroid::init runs (that init
            // calls FMOD::System::setDSPBufferSize then System::init).
            installAppActivityHooks(cl)
            Thread {
                for (i in 0 until 60) {
                    val installed = runCatching { NativeHook.nativeIsHookInstalled() }.getOrElse { false }
                    if (installed) break
                    val ret = runCatching {
                        NativeHook.nativeInstallHook("libfmod.so", fmodDspBufferLen, fmodDspNumBuffers)
                    }.getOrElse { -99 }
                    log(Log.INFO, TAG, "FMOD native hook attempt $i: installed=$installed ret=$ret")
                    if (ret == 0) break
                    Thread.sleep(100)
                }
                val calls = runCatching { NativeHook.nativeGetHookCallCount() }.getOrElse { -1 }
                log(Log.INFO, TAG, "FMOD native hook final calls=$calls")
            }.start()
        }
    }

    private fun loadConfig() {
        runCatching {
            val prefs = remotePrefs
            bufferSize = ConfigManager.getBufferSize(prefs).toIntOrNull()
                         ?: ConfigManager.DEFAULT_BUFFER_SIZE.toInt()
            isEnabled  = ConfigManager.isHookEnabled(prefs)

            fmodDspBufferLen  = ConfigManager.getFmodDspBufferLen(prefs).toIntOrNull()
                                ?: ConfigManager.DEFAULT_FMOD_DSP_BUFFER_LEN.toInt()
            fmodDspNumBuffers = ConfigManager.getFmodDspNumBuffers(prefs).toIntOrNull()
                                ?: ConfigManager.DEFAULT_FMOD_DSP_NUM_BUFFERS.toInt()
            fmodEnabled       = ConfigManager.isFmodEnabled(prefs)

            log(Log.INFO, TAG, "Config: enabled=$isEnabled buffer=$bufferSize fmod=$fmodEnabled dspBufLen=$fmodDspBufferLen numBufs=$fmodDspNumBuffers")
        }.onFailure {
            log(Log.WARN, TAG, "Failed to load config: ${it.message}")
        }
    }

    private inline fun safeHook(name: String, block: () -> Unit) {
        runCatching(block).onFailure { log(Log.WARN, TAG, "Hook failed [$name]: ${it.message}") }
    }

    /**
     * Hook the AppActivity native methods. The native side configures FMOD inside
     * libfmodProvider at/after these calls; installing the Dobby hooks before the
     * original method runs guarantees they are in place before System::init.
     */
    private fun installAppActivityHooks(cl: ClassLoader) {
        val cls = runCatching { Class.forName("low.moe.AppActivity", false, cl) }
            .getOrElse {
                log(Log.WARN, TAG, "AppActivity not found: ${it.message}")
                return
            }
        for (name in arrayOf("setAndroidAudioProperties", "setStateStart", "setStateStop")) {
            val methods = runCatching { cls.declaredMethods.filter { it.name == name } }
                .getOrElse { continue }
            for (m in methods) {
                safeHook("AppActivity.$name") {
                    hook(m).intercept { chain ->
                        runCatching {
                            NativeHook.nativeInstallHook(
                                "libfmod.so", fmodDspBufferLen, fmodDspNumBuffers
                            )
                        }.onFailure {
                            log(Log.WARN, TAG, "Early native install failed: ${it.message}")
                        }
                        chain.proceed()
                    }
                }
                log(Log.INFO, TAG, "Hooked AppActivity.$name (${m.parameterTypes.size} args)")
            }
        }
    }

    private fun installAudioManagerHooks(cl: ClassLoader) {
        val cls = runCatching {
            Class.forName("android.media.AudioManager", true, cl)
        }.getOrElse { return }

        safeHook("AudioManager.getProperty") {
            val m = cls.getMethod("getProperty", String::class.java)
            hook(m).intercept { chain ->
                if (!isEnabled) return@intercept chain.proceed()
                val key = chain.getArg(0) as? String
                when (key) {
                    "android.media.property.OUTPUT_FRAMES_PER_BUFFER" -> {
                        val original = runCatching { chain.proceed() }.getOrNull() ?: "null"
                        log(Log.INFO, TAG, "[HOOK] AudioManager.getProperty(OUTPUT_FRAMES_PER_BUFFER) original=$original -> hooked=$bufferSize")
                        bufferSize.toString()
                    }
                    else -> chain.proceed()
                }
            }
        }
    }
}
