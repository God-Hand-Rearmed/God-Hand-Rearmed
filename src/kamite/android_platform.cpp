// Android platform glue (android_platform.h). After the Android fork of Chizuui (github.com/Chizuui/God-Hand-Rearmed,
// GPL-3.0): the thread stacks, GHR_main and the unpacking of the APK's resources.
#include "kamite/android_platform.h"

#include <SDL3/SDL.h>
#include <android/log.h>
#include <dirent.h>
#include <pthread.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

// Every thread gets GHR.exe's 16 MB stack (/STACK:16777216; the Linux build's pthread_setattr_default_np, which bionic
// lacks): guest code runs deep call chains on the runtime's threads, and bionic's default is about 1 MB. The link wraps
// pthread_create (-Wl,--wrap, src/CMakeLists.txt), so every std::thread is covered. A thread given its own stack, or a
// larger size, keeps it.
extern "C" int __real_pthread_create(pthread_t *, const pthread_attr_t *, void *(*)(void *), void *);
extern "C" int __wrap_pthread_create(pthread_t *thread, const pthread_attr_t *attr, void *(*start)(void *), void *arg)
{
    constexpr size_t kStack = 16u << 20;
    size_t size = 0;
    void *base = nullptr;
    if (attr && ((pthread_attr_getstack(attr, &base, &size) == 0 && base) ||
                 (pthread_attr_getstacksize(attr, &size) == 0 && size >= kStack)))
        return __real_pthread_create(thread, attr, start, arg);
    pthread_attr_t own;
    if (attr)
        own = *attr; // bionic's pthread_attr_t is plain data
    else
        pthread_attr_init(&own);
    pthread_attr_setstacksize(&own, kStack);
    const int result = __real_pthread_create(thread, &own, start, arg);
    if (!attr)
        pthread_attr_destroy(&own);
    return result;
}

// SDLActivity's entry (GHRActivity.getMainFunction, tools/android/java), on SDL's SDLThread. Java made that thread, so
// its stack is out of the wrap's reach: main() runs on a thread of this library's instead. SDL takes the thread that
// starts its video as its main thread, so the window and its events belong to that one.
extern "C" __attribute__((visibility("default"))) int GHR_main(int argc, char *argv[])
{
    int result = 0;
    std::thread([&] { result = kamite_main(argc, argv); }).join();
    return result;
}

namespace kamite::android_platform
{
    namespace fs = std::filesystem;

    namespace
    {
        void log(const std::string &text) { __android_log_write(ANDROID_LOG_INFO, "GHR", text.c_str()); }

        // SDL reads a relative name from the app's internal folder or, missing there, the APK's assets.
        std::string readAsset(const std::string &name, bool &found)
        {
            size_t size = 0;
            void *data = SDL_LoadFile(name.c_str(), &size);
            found = data != nullptr;
            if (!data)
                return {};
            std::string out(static_cast<const char *>(data), size);
            SDL_free(data);
            return out;
        }

        bool writeFile(const fs::path &path, const std::string &bytes)
        {
            std::error_code error;
            fs::create_directories(path.parent_path(), error);
            std::ofstream out(path, std::ios::binary | std::ios::trunc);
            out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
            out.close();
            return !out.fail();
        }

        // The APK's assets/resources/ (listed in assets/resources.list: AAssetDir lists no subfolders) into
        // <home>/resources. The stamp (a hash over every packaged file: tools/android/build_apk.py) is written last, so
        // an unpack cut short is done again.
        void unpackResources(const fs::path &home)
        {
            bool found = false;
            const std::string packaged = readAsset("resources.stamp", found);
            if (!found)
            {
                log("the APK carries no resources.stamp: resources not unpacked");
                return;
            }
            const fs::path resources = home / "resources", stampFile = resources / ".stamp";
            std::string installed;
            if (std::ifstream in{stampFile, std::ios::binary}; in)
                installed.assign(std::istreambuf_iterator<char>(in), {});
            if (installed == packaged)
                return;
            std::error_code error;
            fs::remove(stampFile, error);
            std::istringstream lines(readAsset("resources.list", found));
            size_t count = 0;
            for (std::string line; std::getline(lines, line);)
            {
                if (line.empty())
                    continue;
                const std::string bytes = readAsset("resources/" + line, found);
                if (!found || !writeFile(resources / fs::path(line), bytes))
                {
                    log("could not unpack resources/" + line);
                    return; // no stamp: the next start tries again
                }
                ++count;
            }
            writeFile(stampFile, packaged);
            log("unpacked " + std::to_string(count) + " resource files into " + resources.string());
        }
    }

    namespace
    {
        std::string readLine(const std::string &path)
        {
            std::string line;
            if (std::ifstream in{path}; in)
                std::getline(in, line);
            return line;
        }

        // KAMITE_THREAD_TIMES=<csv> (the test build's Measure buttons; strip-list.md), five times a second: each thread's CPU
        // time so far as the kernel counts it (utime + stime, in ticks of 10 ms) and the core it last ran on; and each group
        // of cores' clock (tid "clock", name = the group's cores, cpu_ms = MHz). tools/android/measure.py reads it beside
        // PS2X_FRAME_TIMES. From inside, because Android freezes an app's other process while the game is on screen.
        void writeThreadTimes(const std::string &path)
        {
            std::FILE *out = std::fopen(path.c_str(), "w");
            if (!out)
            {
                log("cannot write " + path);
                return;
            }
            std::fputs("seconds,tid,name,cpu_ms,core\n", out);
            std::vector<std::pair<std::string, std::string>> clocks; // the group's cores, its clock's file
            for (int core = 0; core < 16; ++core)
            {
                const std::string policy = "/sys/devices/system/cpu/cpufreq/policy" + std::to_string(core) + "/";
                if (const std::string cores = readLine(policy + "related_cpus"); !cores.empty())
                    clocks.emplace_back(cores, policy + "scaling_cur_freq");
            }
            log(std::to_string(clocks.size()) + " groups of cores with a readable clock");
            const double tickMs = 1000.0 / static_cast<double>(sysconf(_SC_CLK_TCK));
            const auto start = std::chrono::steady_clock::now();
            for (;;)
            {
                if (DIR *tasks = opendir("/proc/self/task"))
                {
                    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
                    while (const dirent *entry = readdir(tasks))
                    {
                        if (entry->d_name[0] == '.')
                            continue;
                        char text[512] = {};
                        std::FILE *stat = std::fopen((std::string("/proc/self/task/") + entry->d_name + "/stat").c_str(), "r");
                        if (!stat)
                            continue; // the thread ended meanwhile
                        const size_t size = std::fread(text, 1, sizeof(text) - 1, stat);
                        std::fclose(stat);
                        text[size] = 0;
                        // "tid (name) state ppid ...": the name may hold anything, so from the last ')'; utime and stime are
                        // fields 14 and 15 (proc(5))
                        char *open = std::strchr(text, '('), *close = std::strrchr(text, ')');
                        unsigned long utime = 0, stime = 0;
                        int core = -1; // field 39
                        if (!open || !close ||
                            std::sscanf(close + 1,
                                        " %*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %lu %lu %*d %*d %*d %*d %*d %*d %*u %*u %*d %*u"
                                        " %*u %*u %*u %*u %*u %*u %*u %*u %*u %*u %*u %*u %*d %d",
                                        &utime, &stime, &core) != 3)
                            continue;
                        *close = 0;
                        for (char *c = open + 1; *c; ++c)
                            if (*c == ',' || *c == '\n')
                                *c = ' ';
                        std::fprintf(out, "%.3f,%s,%s,%.0f,%d\n", seconds, entry->d_name, open + 1,
                                     static_cast<double>(utime + stime) * tickMs, core);
                    }
                    closedir(tasks);
                    for (const auto &[cores, file] : clocks)
                        if (const std::string khz = readLine(file); !khz.empty())
                            std::fprintf(out, "%.3f,clock,%s,%.0f,-1\n", seconds, cores.c_str(), std::atof(khz.c_str()) / 1000.0);
                    std::fflush(out); // the game ends its process without closing anything
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(200));
            }
        }
    }

    void prepare()
    {
        const char *named = std::getenv("KAMITE_HOME");
        const char *external = SDL_GetAndroidExternalStoragePath();
        const fs::path home = named && *named ? fs::path(named) : fs::path(external && *external ? external : ".");
        std::error_code error;
        fs::create_directories(home / "game", error);
        fs::create_directories(home / "cases", error);
        setenv("KAMITE_HOME", home.c_str(), 1);
        log("play folder: " + home.string());
        unpackResources(home);
        if (const char *path = std::getenv("KAMITE_THREAD_TIMES"); path && *path)
            std::thread(writeThreadTimes, std::string(path)).detach();
    }
}
