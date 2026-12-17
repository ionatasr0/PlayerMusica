# Métodos chamados pelo código nativo via JNI
-keep class com.ionatas.playermusica.engine.NativeEngine {
    native <methods>;
    void onNativeEvent(int, long, java.lang.String);
}
