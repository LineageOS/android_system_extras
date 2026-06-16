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

#ifndef SIMPLEPERF_EXPORT_H_
#define SIMPLEPERF_EXPORT_H_

#if defined(_WIN32)
// Building a Windows DLL: push symbols out
#define SIMPLEPERF_EXPORT __declspec(dllexport)
#else
// Building or consuming a Linux/macOS shared library.
// Note: This only has an effect on Darwin and Linux host builds where we compile
// with -fvisibility=hidden to hide symbols by default and only export selected ones.
// On Android device builds, we do not use hidden visibility by default.
#define SIMPLEPERF_EXPORT __attribute__((visibility("default")))
#endif

#endif  // SIMPLEPERF_EXPORT_H_
