#include <jni.h>
#include "Protocol/Serialization.hpp"

extern "C" JNIEXPORT jboolean JNICALL
Java_com_zephyr_mobile_MainActivity_protocolReady(JNIEnv*, jclass) {
    zephyr::protocol::ByteWriter writer;
    writer.writeU32(0x12345678);
    zephyr::protocol::ByteReader reader(writer.buffer());
    return reader.readU32() == 0x12345678 && !reader.overflowed() ? JNI_TRUE : JNI_FALSE;
}
