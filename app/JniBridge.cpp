#include "JniBridge.h"

#include "../core/Logger.h"

#include <Windows.h>
#include <string>

#ifndef JNICALL
#define JNICALL __stdcall
#endif

namespace rain
{
    using jint = int;
    using jsize = int;

    struct JavaVM_;

    struct JNIInvokeInterface_
    {
        void* reserved0;
        void* reserved1;
        void* reserved2;
        jint(JNICALL* DestroyJavaVM)(JavaVM_* vm);
        jint(JNICALL* AttachCurrentThread)(JavaVM_* vm, void** penv, void* args);
        jint(JNICALL* DetachCurrentThread)(JavaVM_* vm);
        jint(JNICALL* GetEnv)(JavaVM_* vm, void** penv, jint version);
        jint(JNICALL* AttachCurrentThreadAsDaemon)(JavaVM_* vm, void** penv, void* args);
    };

    struct JavaVM_
    {
        const JNIInvokeInterface_* functions;
    };

    using JavaVM = JavaVM_;
    using JNI_GetCreatedJavaVMs_t = jint(JNICALL*)(JavaVM** vmBuf, jsize bufLen, jsize* nVMs);

    namespace
    {
        JavaVM* g_JavaVm = nullptr;
        bool g_Attached = false;
    }

    bool JniBridge::Initialize()
    {
        const auto jvmHandle = GetModuleHandleW(L"jvm.dll");
        if (!jvmHandle)
        {
            Logger::Info("JVM nao detectada (jvm.dll nao carregada).");
            return false;
        }

        const auto getCreatedVms = reinterpret_cast<JNI_GetCreatedJavaVMs_t>(
            GetProcAddress(jvmHandle, "JNI_GetCreatedJavaVMs")
            );
        if (!getCreatedVms)
        {
            Logger::Error("Falha ao resolver JNI_GetCreatedJavaVMs.");
            return false;
        }

        JavaVM* vm = nullptr;
        jsize vmCount = 0;
        const jint result = getCreatedVms(&vm, 1, &vmCount);
        if (result != 0 || !vm || vmCount <= 0)
        {
            Logger::Error("Falha ao obter JavaVM criada no processo.");
            return false;
        }

        g_JavaVm = vm;
        Logger::Info("JavaVM detectada. Quantidade de VMs: " + std::to_string(vmCount));

        void* env = nullptr;
        const jint attachResult = g_JavaVm->functions->AttachCurrentThread(g_JavaVm, &env, nullptr);
        if (attachResult != 0 || !env)
        {
            Logger::Error("Falha ao anexar thread atual na JVM.");
            return false;
        }

        g_Attached = true;
        Logger::Info("Thread anexada com sucesso na JVM.");
        return true;
    }

    void JniBridge::Shutdown()
    {
        if (g_JavaVm && g_Attached)
        {
            const jint detachResult = g_JavaVm->functions->DetachCurrentThread(g_JavaVm);
            if (detachResult == 0)
            {
                Logger::Info("Thread desanexada da JVM.");
            }
            else
            {
                Logger::Error("Falha ao desanexar thread da JVM.");
            }
        }

        g_Attached = false;
        g_JavaVm = nullptr;
    }

    bool JniBridge::IsReady()
    {
        return g_JavaVm != nullptr && g_Attached;
    }
}
