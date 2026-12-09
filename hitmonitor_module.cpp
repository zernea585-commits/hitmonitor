// hitmonitor_module.cpp  (ПРОБНАЯ версия)
// Цель этого шага: проверить, что мы можем подцепиться к отправке RPC в клиенте
// Black Russia и увидеть, какие номера RPC он отправляет серверу.
// Если при попадании по тебе счётчик номера 115 растёт, значит, хук работает,
// и дальше можно добавлять счётчик попаданий.
//
// Как это работает (без внешних библиотек перехвата):
//  1) ждём, пока загрузится libblackrussia-client.so;
//  2) находим экспортируемую таблицу виртуальных функций RakClient (_ZTV9RakClient);
//  3) подменяем в ней указатель на RakClient::RPC на нашу функцию;
//  4) наша функция считает номер RPC и вызывает оригинал.
//
// Результат пишется в файлы в Android/data/com.br.top/files/:
//   hitmonitor_loaded.txt  - модуль загрузился
//   hitmonitor_status.txt  - шаги подключения (что нашли, что подменили)
//   hitmonitor_rpc.txt     - сколько раз какой RPC отправлен (обновляется раз в секунду)
//
// Сборка: см. build.yml (aarch64-linux-android21-clang++ ... -llog).

#include <dlfcn.h>
#include <pthread.h>
#include <sys/mman.h>
#include <unistd.h>

#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

#include "hitmonitor_core.h"

extern "C" int __android_log_print(int prio, const char* tag, const char* fmt, ...);
#define LOGI(...) __android_log_print(4 /*ANDROID_LOG_INFO*/, "HitMonitor", __VA_ARGS__)

// ---------------- файлы-отчёты ----------------
static const char* outDir() {
    const char* d = getenv("HITMONITOR_DIR");  // для тестов на ПК
    return d ? d : "/storage/emulated/0/Android/data/com.br.top/files/";
}

static void appendLine(const char* name, const char* text) {
    char path[512];
    snprintf(path, sizeof(path), "%s%s", outDir(), name);
    FILE* f = fopen(path, "a");
    if (!f) {
        LOGI("cannot write %s", path);
        return;
    }
    time_t t = time(nullptr);
    char ts[32] = "";
    strftime(ts, sizeof(ts), "%H:%M:%S", localtime(&t));
    fprintf(f, "%s | %s\n", ts, text);
    fclose(f);
}

static void status(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
static void status(const char* fmt, ...) {
    char buf[300];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    LOGI("%s", buf);
    appendLine("hitmonitor_status.txt", buf);
}

// ---------------- счётчики RPC ----------------
static uint32_t g_rpcCount[256];
static uint32_t g_rpcTotal = 0;

static void onRpc(int id) {
    if (id >= 0 && id < 256) __atomic_fetch_add(&g_rpcCount[id], 1u, __ATOMIC_RELAXED);
    __atomic_fetch_add(&g_rpcTotal, 1u, __ATOMIC_RELAXED);
}

static void dumpRpcCounts() {
    char path[512];
    snprintf(path, sizeof(path), "%shitmonitor_rpc.txt", outDir());
    FILE* f = fopen(path, "w");
    if (!f) return;
    fprintf(f, "RPC id: сколько раз отправлено\n");
    for (int i = 0; i < 256; i++) {
        uint32_t c = __atomic_load_n(&g_rpcCount[i], __ATOMIC_RELAXED);
        if (c) fprintf(f, "%d: %u\n", i, c);
    }
    fclose(f);
}

// ---------------- наши подмены RakClient::RPC ----------------
// Сигнатура в клиенте: RPC(int id, BitStream* bs, PacketPriority, PacketReliability, char channel).
// Возвращаемое значение передаём дальше как есть (uintptr_t = регистр x0).
typedef uintptr_t (*RpcFn)(void*, int, void*, int, int, char);
static RpcFn g_origThunk = nullptr;
static RpcFn g_origDirect = nullptr;

static uintptr_t hkThunk(void* self, int id, void* bs, int prio, int rel, char ch) {
    onRpc(id);
    return g_origThunk(self, id, bs, prio, rel, ch);
}

static uintptr_t hkDirect(void* self, int id, void* bs, int prio, int rel, char ch) {
    onRpc(id);
    return g_origDirect(self, id, bs, prio, rel, ch);
}

// ---------------- подмена записи в таблице виртуальных функций ----------------
// Права страницы читаем из /proc/self/maps, чтобы вернуть их как были.
static int protOf(uintptr_t addr) {
    FILE* f = fopen("/proc/self/maps", "r");
    if (!f) return PROT_READ;
    char line[512];
    int prot = PROT_READ;
    while (fgets(line, sizeof(line), f)) {
        unsigned long long a = 0, b = 0;
        char perms[8] = "";
        if (sscanf(line, "%llx-%llx %7s", &a, &b, perms) == 3 && addr >= a && addr < b) {
            prot = 0;
            if (perms[0] == 'r') prot |= PROT_READ;
            if (perms[1] == 'w') prot |= PROT_WRITE;
            if (perms[2] == 'x') prot |= PROT_EXEC;
            break;
        }
    }
    fclose(f);
    return prot;
}

static bool patchSlot(uintptr_t* slot, void* hook) {
    const uintptr_t ps = static_cast<uintptr_t>(sysconf(_SC_PAGESIZE));
    const uintptr_t page = reinterpret_cast<uintptr_t>(slot) & ~(ps - 1);
    const int oldProt = protOf(reinterpret_cast<uintptr_t>(slot));
    if (mprotect(reinterpret_cast<void*>(page), ps, PROT_READ | PROT_WRITE) != 0) return false;
    *slot = reinterpret_cast<uintptr_t>(hook);
    mprotect(reinterpret_cast<void*>(page), ps, oldProt);
    return true;
}

static void* workerThread(void*) {
    // 1) ждём загрузки клиента игры (до 5 минут)
    void* lib = nullptr;
    for (int i = 0; i < 600 && !lib; i++) {
        lib = dlopen("libblackrussia-client.so", RTLD_NOW | RTLD_NOLOAD);
        if (!lib) usleep(500000);
    }
    if (!lib) {
        status("libblackrussia-client.so not found (not loaded within 5 min)");
        return nullptr;
    }
    status("client library found");

    // 2) ищем таблицу и функции по именам (без привязки к версии игры)
    auto* vt = static_cast<uintptr_t*>(dlsym(lib, "_ZTV9RakClient"));
    void* thunk = dlsym(lib,
        "_ZThn1680_N9RakClient3RPCEiPN6RakNet9BitStreamE14PacketPriority17PacketReliabilityc");
    void* direct = dlsym(lib,
        "_ZN9RakClient3RPCEiPN6RakNet9BitStreamE14PacketPriority17PacketReliabilityc");
    status("vtable=%p thunk=%p direct=%p", static_cast<void*>(vt), thunk, direct);

    if (!vt || (!thunk && !direct)) {
        status("symbols not found: cannot hook (client build differs)");
        return nullptr;
    }

    // 3) подменяем записи
    int patched = 0;
    const int slots = 1024 / 8;  // размер таблицы RakClient из экспорта
    for (int i = 0; i < slots; i++) {
        if (thunk && vt[i] == reinterpret_cast<uintptr_t>(thunk)) {
            g_origThunk = reinterpret_cast<RpcFn>(thunk);
            if (patchSlot(&vt[i], reinterpret_cast<void*>(hkThunk))) {
                patched++;
                status("patched thunk slot %d", i);
            } else {
                status("mprotect failed for slot %d", i);
            }
        } else if (direct && vt[i] == reinterpret_cast<uintptr_t>(direct)) {
            g_origDirect = reinterpret_cast<RpcFn>(direct);
            if (patchSlot(&vt[i], reinterpret_cast<void*>(hkDirect))) {
                patched++;
                status("patched direct slot %d", i);
            } else {
                status("mprotect failed for slot %d", i);
            }
        }
    }
    status("patched slots: %d%s", patched, patched ? "" : " (RPC is not called through the vtable)");

    // 4) раз в секунду сбрасываем счётчики в файл, если они менялись
    uint32_t last = 0xFFFFFFFFu;
    for (;;) {
        sleep(1);
        uint32_t now = __atomic_load_n(&g_rpcTotal, __ATOMIC_RELAXED);
        if (now != last) {
            last = now;
            dumpRpcCounts();
        }
    }
    return nullptr;
}

// ---------------- Входная точка модуля ----------------
static hm::Monitor g_monitor;

extern "C" __attribute__((visibility("default"))) int JNI_OnLoad(void* /*vm*/, void* /*reserved*/) {
    appendLine("hitmonitor_loaded.txt", "module loaded");
    LOGI("module loaded");
    pthread_t th;
    if (pthread_create(&th, nullptr, workerThread, nullptr) == 0) pthread_detach(th);
    return 0x00010006;  // JNI_VERSION_1_6
}

// ---------------- C-интерфейс счётчика (на следующий шаг) ----------------
static int64_t nowMs() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
}

extern "C" {
__attribute__((visibility("default"))) void hm_on_hit(int playerId, int weapon, float damage) {
    g_monitor.onHit(playerId, weapon, damage, nowMs());
}
__attribute__((visibility("default"))) int hm_hits_per_second() { return g_monitor.hitsPerSecond(nowMs()); }
__attribute__((visibility("default"))) int hm_peak() { return g_monitor.peak(); }
__attribute__((visibility("default"))) void hm_reset() { g_monitor.reset(); }
}
