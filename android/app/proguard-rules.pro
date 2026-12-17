# Zephyr beta release rules.
# NativeLogin: JNI entry points are resolved by symbol name
# (Java_com_zephyr_mobile_NativeLogin_*), so the class and its members
# must survive R8 intact.
-keep class com.zephyr.mobile.NativeLogin { *; }
# Referenced from native code by name/signature strings (GetMethodID):
# - AndroidTrustVerifier.verify is looked up with GetStaticMethodID
#   ("verify", "([[BLjava/lang/String;Ljava/lang/String;)Z") in
#   TlsSocket.cpp, and nativeRegister is bound by the JNI symbol
#   Java_com_zephyr_mobile_AndroidTrustVerifier_nativeRegister in the
#   same file. Keep the class name and only those two methods.
# - EngineSecretStore.load/store/erase are looked up with GetMethodID
#   ("load", "(Ljava/lang/String;)Ljava/lang/String;"),
#   ("store", "(Ljava/lang/String;Ljava/lang/String;)Z") and
#   ("erase", "(Ljava/lang/String;)Z") in AndroidSecureStorage.cpp.
#   Keep the class name and only those three methods.
# Renaming any of these breaks NativeLogin.initialize() -> license
# restore reports UNAVAILABLE. Everything else in these two classes
# may be obfuscated by R8.
-keep class com.zephyr.mobile.AndroidTrustVerifier {
    public static boolean verify(byte[][], java.lang.String, java.lang.String);
    public static native boolean nativeRegister();
}
-keep class com.zephyr.mobile.EngineSecretStore {
    public java.lang.String load(java.lang.String);
    public boolean store(java.lang.String, java.lang.String);
    public boolean erase(java.lang.String);
}
# Manifest components, instantiated by name from the manifest.
-keep class com.zephyr.mobile.MainActivity { *; }
-keep class com.zephyr.mobile.BotForegroundService { *; }
-keep class com.zephyr.mobile.OverlayService { *; }
# No keeps for BotSessions, LicenseCoordinator, LicenseRuntime or
# DiscordRpc: nothing looks them up by name from native (NativeLogin.cpp
# only FindClass()es android/provider/Settings$Secure and
# java/lang/String), so R8 may rename/obfuscate them freely. They are
# referenced only from Kotlin at compile time, which R8 rewrites.
-keepclassmembers enum * { *; }
-dontwarn android.os.ServiceManager
