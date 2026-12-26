// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of satrecomp: https://github.com/tmcleroy/satrecomp
#include "content.h"

#ifdef __ANDROID__
#include <SDL3/SDL.h>
#include <jni.h>
#include <unistd.h>

#include <cstdlib>

#include <sstream>
#endif

namespace port::content {

#ifdef __ANDROID__

// The game's activity has (GameActivity.java):
//   String[] treeList(String tree, int depth)   "<level>\t<name>\t<1 for a folder>\t<document URI>" a line
//   int treeOpen(String document)               a descriptor to read it from, ours to close (-1: cannot)
// (called from any thread: SDL attaches it to the JVM)

std::vector<Entry> List(const std::string &tree, int depth) {
    std::vector<Entry> entries;
    JNIEnv *env = static_cast<JNIEnv *>(SDL_GetAndroidJNIEnv());
    jobject activity = static_cast<jobject>(SDL_GetAndroidActivity());
    if (!env || !activity) {
        return entries;
    }
    jclass activity_class = env->GetObjectClass(activity);
    jmethodID list = env->GetMethodID(activity_class, "treeList", "(Ljava/lang/String;I)[Ljava/lang/String;");
    if (list) {
        jstring tree_text = env->NewStringUTF(tree.c_str());
        jobjectArray lines = static_cast<jobjectArray>(env->CallObjectMethod(activity, list, tree_text, static_cast<jint>(depth)));
        if (!env->ExceptionCheck() && lines) {
            const jsize count = env->GetArrayLength(lines);
            for (jsize i = 0; i < count; i++) {
                jstring line = static_cast<jstring>(env->GetObjectArrayElement(lines, i));
                const char *chars = env->GetStringUTFChars(line, nullptr);
                std::string text = chars ? chars : "";
                env->ReleaseStringUTFChars(line, chars);
                env->DeleteLocalRef(line);
                // (level, name, folder, URI: the name has no tab)
                std::istringstream fields(text);
                std::string level, name, folder, uri;
                if (std::getline(fields, level, '\t') && std::getline(fields, name, '\t') && std::getline(fields, folder, '\t') && std::getline(fields, uri)) {
                    entries.push_back({std::atoi(level.c_str()), name, folder == "1", uri});
                }
            }
            env->DeleteLocalRef(lines);
        }
        env->DeleteLocalRef(tree_text);
    }
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
    }
    env->DeleteLocalRef(activity_class);
    env->DeleteLocalRef(activity);
    return entries;
}

std::vector<uint8_t> Read(const std::string &document) {
    std::vector<uint8_t> bytes;
    JNIEnv *env = static_cast<JNIEnv *>(SDL_GetAndroidJNIEnv());
    jobject activity = static_cast<jobject>(SDL_GetAndroidActivity());
    if (!env || !activity) {
        return bytes;
    }
    jclass activity_class = env->GetObjectClass(activity);
    jmethodID open = env->GetMethodID(activity_class, "treeOpen", "(Ljava/lang/String;)I");
    int fd = -1;
    if (open) {
        jstring text = env->NewStringUTF(document.c_str());
        fd = env->CallIntMethod(activity, open, text);
        env->DeleteLocalRef(text);
    }
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        fd = -1;
    }
    env->DeleteLocalRef(activity_class);
    env->DeleteLocalRef(activity);
    if (fd >= 0) {
        uint8_t buffer[1 << 16];
        for (ssize_t got; (got = read(fd, buffer, sizeof buffer)) > 0;) {
            bytes.insert(bytes.end(), buffer, buffer + got);
        }
        close(fd);
    }
    return bytes;
}

#else

std::vector<Entry> List(const std::string &, int) {
    return {};
}

std::vector<uint8_t> Read(const std::string &) {
    return {};
}

#endif

} // namespace port::content
