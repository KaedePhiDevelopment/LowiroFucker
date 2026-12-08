package com.nsct.lowirofucker

object NativeHook {
    @Volatile private var loaded = false

    /**
     * LSPosed loads module dex from an InMemoryDexClassLoader whose native search
     * path is only /system/lib64, so System.loadLibrary("native-hook") can never
     * find the lib inside the module APK. Load it from the APK zip entry directly.
     */
    fun load(apkPath: String) {
        if (loaded) return
        System.load("$apkPath!/lib/arm64-v8a/libnative-hook.so")
        loaded = true
    }

    @JvmStatic
    external fun nativeInit()

    @JvmStatic
    external fun nativeInstallHook(libName: String, bufLen: Int, numBufs: Int): Int

    @JvmStatic
    external fun nativeUpdateConfig(bufLen: Int, numBufs: Int)

    @JvmStatic
    external fun nativeIsHookInstalled(): Boolean

    @JvmStatic
    external fun nativeGetHookCallCount(): Int
}
