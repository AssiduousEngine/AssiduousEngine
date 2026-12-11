// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// CSharp.Foundation - the managed runtime's entry points by their C names, for a player the
// runtime and its application are compiled into ahead of time (a native export with C#).
//
// Every name has a stand-in here, defined weakly, which a program without the compiled runtime
// keeps: Present() answers 0 and the runtime starts .NET through hostfxr as in the editor. A
// program linked with the compiled runtime (its whole archive) takes the runtime's definitions
// instead, and Present() answers 1.
//
// Android links the runtime as a shared library (libEngine.Runtime.so), and a program's own
// definitions win over a library's when it is loaded, so there the names are weak references with
// no stand-ins: each is the library's when it is linked, else null, and the runtime is present when
// Present() is there and answers 1.

module;
#include "Core/Prelude.h"
#if defined(__EMSCRIPTEN__)
#include <unistd.h> // getentropy
#endif

module csharp.foundation;

import foundation.core;

using namespace foundation::core;

#if PLATFORM_ANDROID
#define DOTNET_ENTRY __attribute__((weak))
#else
#define DOTNET_ENTRY
#endif

// The entry points by the names the runtime defines, which the code below calls: each resolves to
// the runtime's definition when it is linked in, else to its stand-in (null on Android).
extern "C"
{
    DOTNET_ENTRY i32 DotNetRuntime_Present();
    DOTNET_ENTRY i32 DotNetRuntime_Initialize(const void*);
    DOTNET_ENTRY i32 DotNetRuntime_LoadAssembly(isize, const byte*, i32, const byte*, i32);
    DOTNET_ENTRY i32 DotNetRuntime_CreateInstance(isize, const utf8char*, i32, void*, i32, isize*);
    DOTNET_ENTRY i32 DotNetRuntime_Invoke(isize, const utf8char*, i32, void*, i32, void*);
    DOTNET_ENTRY i32 DotNetRuntime_Bind(isize, const utf8char*, i32, i32, i32*);
    DOTNET_ENTRY i32 DotNetRuntime_InvokeBound(i32, void*, i32, void*);
    DOTNET_ENTRY i32 DotNetRuntime_GetField(isize, const utf8char*, i32, void*);
    DOTNET_ENTRY void DotNetRuntime_Release(isize);
    DOTNET_ENTRY void DotNetRuntime_ReleaseOwner(isize);
    DOTNET_ENTRY i32 DotNetRuntime_LoadedAssemblyCount();
    DOTNET_ENTRY i32 DotNetRuntime_DescribeClass(isize, const utf8char*, i32, void*, i32, const utf8char**, i32*);
    DOTNET_ENTRY i32 DotNetRuntime_DescribeAssembly(const byte*, i32, const utf8char**, i32*);
    DOTNET_ENTRY const utf8char* DotNetRuntime_LastError(i32* length);
}

#if !PLATFORM_ANDROID
#if defined(_MSC_VER) && !defined(__clang__)
// MSVC has no weak definitions: each name falls back to its stand-in only when nothing defines it.
#define DOTNET_STAND_IN(name) __pragma(comment(linker, "/alternatename:" #name "=" #name "_standin"))
#define DOTNET_STAND_IN_NAME(name) name##_standin
#else
#define DOTNET_STAND_IN(name)
#define DOTNET_STAND_IN_NAME(name) __attribute__((weak)) name
#endif

extern "C"
{
    DOTNET_STAND_IN(DotNetRuntime_Present)
    i32 DOTNET_STAND_IN_NAME(DotNetRuntime_Present)() { return 0; }

    // The rest are never called unless Present() answers 1, when the runtime's own replace them.
    DOTNET_STAND_IN(DotNetRuntime_Initialize)
    i32 DOTNET_STAND_IN_NAME(DotNetRuntime_Initialize)(const void*) { return -1; }
    DOTNET_STAND_IN(DotNetRuntime_LoadAssembly)
    i32 DOTNET_STAND_IN_NAME(DotNetRuntime_LoadAssembly)(isize, const byte*, i32, const byte*, i32) { return -1; }
    DOTNET_STAND_IN(DotNetRuntime_CreateInstance)
    i32 DOTNET_STAND_IN_NAME(DotNetRuntime_CreateInstance)(isize, const utf8char*, i32, void*, i32, isize*) { return -1; }
    DOTNET_STAND_IN(DotNetRuntime_Invoke)
    i32 DOTNET_STAND_IN_NAME(DotNetRuntime_Invoke)(isize, const utf8char*, i32, void*, i32, void*) { return -1; }
    DOTNET_STAND_IN(DotNetRuntime_Bind)
    i32 DOTNET_STAND_IN_NAME(DotNetRuntime_Bind)(isize, const utf8char*, i32, i32, i32*) { return -1; }
    DOTNET_STAND_IN(DotNetRuntime_InvokeBound)
    i32 DOTNET_STAND_IN_NAME(DotNetRuntime_InvokeBound)(i32, void*, i32, void*) { return -1; }
    DOTNET_STAND_IN(DotNetRuntime_GetField)
    i32 DOTNET_STAND_IN_NAME(DotNetRuntime_GetField)(isize, const utf8char*, i32, void*) { return -1; }
    DOTNET_STAND_IN(DotNetRuntime_Release)
    void DOTNET_STAND_IN_NAME(DotNetRuntime_Release)(isize) {}
    DOTNET_STAND_IN(DotNetRuntime_ReleaseOwner)
    void DOTNET_STAND_IN_NAME(DotNetRuntime_ReleaseOwner)(isize) {}
    DOTNET_STAND_IN(DotNetRuntime_LoadedAssemblyCount)
    i32 DOTNET_STAND_IN_NAME(DotNetRuntime_LoadedAssemblyCount)() { return 0; }
    DOTNET_STAND_IN(DotNetRuntime_DescribeClass)
    i32 DOTNET_STAND_IN_NAME(DotNetRuntime_DescribeClass)(isize, const utf8char*, i32, void*, i32, const utf8char**, i32*) { return -1; }
    DOTNET_STAND_IN(DotNetRuntime_DescribeAssembly)
    i32 DOTNET_STAND_IN_NAME(DotNetRuntime_DescribeAssembly)(const byte*, i32, const utf8char**, i32*) { return -1; }
    DOTNET_STAND_IN(DotNetRuntime_LastError)
    const utf8char* DOTNET_STAND_IN_NAME(DotNetRuntime_LastError)(i32* length)
    {
        if (length != nullptr)
            *length = 0;
        return u8"";
    }
}
#endif

#if defined(__EMSCRIPTEN__)
// The runtime compiled for the web asks its JavaScript host for random bytes; the player gives them
// from Emscripten's getentropy (at most 256 bytes a call).
extern "C" i32 SystemJS_RandomBytes(u8* buffer, i32 length)
{
    for (i32 offset = 0; offset < length; offset += 256)
    {
        const i32 chunk = length - offset < 256 ? length - offset : 256;
        if (getentropy(buffer + offset, static_cast<usize>(chunk)) != 0)
            return -1;
    }
    return 0;
}
#endif

namespace csharp
{
    bool DotNetRuntime::StartCompiledIn(IAllocator& allocator)
    {
#if PLATFORM_ANDROID
        if (&DotNetRuntime_Present == nullptr) // the library is not linked
            return false;
#endif
        if (DotNetRuntime_Present() != 1)
            return false;
        m_loadAssembly = reinterpret_cast<decltype(m_loadAssembly)>(&DotNetRuntime_LoadAssembly);
        m_createInstance = reinterpret_cast<decltype(m_createInstance)>(&DotNetRuntime_CreateInstance);
        m_getField = reinterpret_cast<decltype(m_getField)>(&DotNetRuntime_GetField);
        m_bind = reinterpret_cast<decltype(m_bind)>(&DotNetRuntime_Bind);
        m_invokeBound = reinterpret_cast<decltype(m_invokeBound)>(&DotNetRuntime_InvokeBound);
        m_release = reinterpret_cast<decltype(m_release)>(&DotNetRuntime_Release);
        m_releaseOwner = reinterpret_cast<decltype(m_releaseOwner)>(&DotNetRuntime_ReleaseOwner);
        m_loadedAssemblyCount = reinterpret_cast<decltype(m_loadedAssemblyCount)>(&DotNetRuntime_LoadedAssemblyCount);
        m_describeClass = reinterpret_cast<decltype(m_describeClass)>(&DotNetRuntime_DescribeClass);
        m_describeAssembly = reinterpret_cast<decltype(m_describeAssembly)>(&DotNetRuntime_DescribeAssembly);
        m_lastError = reinterpret_cast<decltype(m_lastError)>(&DotNetRuntime_LastError);
        if (DotNetRuntime_Initialize(&EngineFunctions(allocator)) != 0)
        {
            (void)FailManaged(-1);
            return true; // compiled in, and it failed to start: Failure() says why
        }
        m_invoke = reinterpret_cast<decltype(m_invoke)>(&DotNetRuntime_Invoke);
        m_compiledIn = true;
        m_failure.Clear();
        return true;
    }
}
