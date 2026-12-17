#pragma once

#include <jni.h>

// Array elements may be copied by the VM. Use ordinary JNI accessors for
// borrows that span codec work or native allocation.
template <class Array, class Element>
class OpenZLArrayElements {
public:
    using Get = Element* (JNIEnv::*)(Array, jboolean*);
    using Release = void (JNIEnv::*)(Array, Element*, jint);

    OpenZLArrayElements(JNIEnv* env, Array array, Get get, Release release)
            : env_(env), array_(array), release_(release), elements_((env_->*get)(array_, &copied_))
    {}

    ~OpenZLArrayElements()
    {
        if (elements_ != nullptr) {
            // Writable callers copy back only the produced range if the VM made a copy.
            (env_->*release_)(array_, elements_, JNI_ABORT);
        }
    }

    OpenZLArrayElements(const OpenZLArrayElements&) = delete;
    OpenZLArrayElements& operator=(const OpenZLArrayElements&) = delete;

    Element* get() const { return elements_; }
    bool isCopy() const { return copied_ == JNI_TRUE; }

private:
    JNIEnv* env_;
    Array array_;
    Release release_;
    jboolean copied_ = JNI_FALSE;
    Element* elements_;
};

inline auto byteArrayElements(JNIEnv* env, jbyteArray array)
{
    return OpenZLArrayElements(env, array, &JNIEnv::GetByteArrayElements, &JNIEnv::ReleaseByteArrayElements);
}
