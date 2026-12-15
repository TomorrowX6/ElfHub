# ProGuard / R8 rules for ElfHub (Android)

# Preserve readable stack traces for ErrorReportKit crash logs.
-keepattributes SourceFile,LineNumberTable

# SDL2 Java bridge classes invoked from libSDL2.so via JNI FindClass/GetMethodID/RegisterNatives.
-keep class org.libsdl.app.** { *; }

# SDL.java probes optional ReLinker via reflection inside a try/catch block.
-dontwarn com.getkeepsafe.relinker.**

# Keep all app classes declaring native (Kotlin external) methods and their exact JNI signatures.
-keepclasseswithmembers,includedescriptorclasses class io.github.elfhub.** {
    native <methods>;
}

# ArchiveExtractor JNI callback interfaces and implementations invoked from libarchive_jni.so
# via GetObjectClass + GetMethodID on the callback instance.
-keep interface io.github.elfhub.ArchiveExtractor$NativeCallback {
    public java.lang.String onEntry(byte[], long);
    public void onProgress(long);
}
-keepclassmembers class * implements io.github.elfhub.ArchiveExtractor$NativeCallback {
    public java.lang.String onEntry(byte[], long);
    public void onProgress(long);
}

-keep interface io.github.elfhub.ArchiveExtractor$ZipFastCallback {
    public java.lang.String[] decodeNonUtf8Names(byte[][]);
    public boolean onZipProgress(long, long, int, int);
}
-keepclassmembers class * implements io.github.elfhub.ArchiveExtractor$ZipFastCallback {
    public java.lang.String[] decodeNonUtf8Names(byte[][]);
    public boolean onZipProgress(long, long, int, int);
}

# AiTranslateBridge JNI callbacks invoked from libai6_engine.so and libai5_engine.so via GetStaticMethodID.
-keep class io.github.elfhub.AiTranslateBridge {
    public static byte[] translateForInject(byte[], boolean);
    public static byte[] beginTranslateForInject(byte[], boolean);
    public static byte[] pollTranslateForInject(byte[]);
    public static void prefetchBatchForInject(byte[], boolean);
    native <methods>;
}
