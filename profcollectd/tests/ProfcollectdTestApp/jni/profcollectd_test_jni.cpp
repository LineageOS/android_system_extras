/*
 * Copyright (C) 2026 The Android Open Source Project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include <jni.h>
#include <unistd.h>

extern "C" JNIEXPORT void JNICALL
Java_com_android_profcollectd_testapp_MainActivity_nativeWorkload(JNIEnv*, jobject) {
  volatile int sum = 0;
  for (int i = 0; i < 100000; ++i) {
    sum += i;
  }
  usleep(1000);
}
