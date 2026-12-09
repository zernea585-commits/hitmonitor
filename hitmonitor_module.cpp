// hitmonitor_module.cpp
// Каркас .so-модуля для NEIZZIR на основе hitmonitor_core.h.
// Что умеет СЕЙЧАС: загружается (JNI_OnLoad), пишет в logcat, считает попадания,
// если кто-то вызовет hm_on_hit().
// Чего НЕТ: хука урона и вывода в чат. Они помечены TODO и требуют адресов
// клиента Black Russia (зависят от версии игры).
//
// Сборка (на ПК с Android NDK):
//   $NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android21-clang++
//       -shared -fPIC -O2 -std=c++17 -static-libstdc++ hitmonitor_module.cpp -llog
//       -o libhitmonitor.so   (одной строкой)

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>

#include "hitmonitor_core.h"

extern "C" int __android_log_print(int prio, const char* tag, const char* fmt, ...);
#define LOGI(...) __android_log_print(4 /*ANDROID_LOG_INFO*/, "HitMonitor", __VA_ARGS__)

static hm::Monitor g_monitor;

static int64_t nowMs() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
}

// Базовый адрес библиотеки игры в памяти (через /proc/self/maps),
// так же, как это делает модуль камеры. Вернёт 0, если библиотека не найдена.
static uintptr_t findLibBase(const char* libName) {
    FILE* f = fopen("/proc/self/maps", "r");
    if (!f) return 0;
    char line[512];
    uintptr_t base = 0;
    while (fgets(line, sizeof(line), f)) {
        if (strstr(line, libName)) {
            base = static_cast<uintptr_t>(strtoull(line, nullptr, 16));
            break;
        }
    }
    fclose(f);
    return base;
}

// ---------------- TODO: нужны данные клиента Black Russia ----------------
// 1) Смещение функции "по локальному игроку попали" в libsamp.so (зависит от версии).
// 2) Библиотека перехвата функций (inline hook), например та, которую использует
//    автор модулей NEIZZIR.
// 3) Функция клиента для вывода текста в чат.
// Пока смещение = 0, хук не ставится, модуль только загружается и ждёт вызовов
// hm_on_hit() извне.
static constexpr uintptr_t kDamageHookOffset = 0;  // <-- вписать

static void installHooks() {
    if (kDamageHookOffset == 0) {
        LOGI("hook offset not set: counter is loaded but nothing calls hm_on_hit()");
        return;
    }
    uintptr_t base = findLibBase("libsamp.so");
    if (!base) {
        LOGI("libsamp.so not found in /proc/self/maps");
        return;
    }
    // TODO: HookFunction(base + kDamageHookOffset, my_hook, &orig);
    // В my_hook вызвать hm_on_hit(playerId, weapon, damage, nowMs()).
    LOGI("libsamp.so base=%p", reinterpret_cast<void*>(base));
}

// ---------------- Входная точка модуля ----------------
extern "C" __attribute__((visibility("default"))) int JNI_OnLoad(void* /*vm*/, void* /*reserved*/) {
    g_monitor.setAlertCallback([](const hm::Alert& a) {
        LOGI("WEAPON? player=%d weapon=%d hits/sec=%d limit=%d", a.playerId, a.weapon, a.count, a.limit);
        // TODO: вывести в чат через функцию клиента
    });
    installHooks();
    LOGI("module loaded");
    return 0x00010006;  // JNI_VERSION_1_6
}

// ---------------- C-интерфейс ----------------
extern "C" {

__attribute__((visibility("default"))) void hm_on_hit(int playerId, int weapon, float damage) {
    g_monitor.onHit(playerId, weapon, damage, nowMs());
}

__attribute__((visibility("default"))) int hm_hits_per_second() {
    return g_monitor.hitsPerSecond(nowMs());
}

__attribute__((visibility("default"))) int hm_peak() { return g_monitor.peak(); }

__attribute__((visibility("default"))) void hm_on_player_quit(int playerId) {
    g_monitor.onPlayerQuit(playerId);
}

__attribute__((visibility("default"))) void hm_reset() { g_monitor.reset(); }

}  // extern "C"
