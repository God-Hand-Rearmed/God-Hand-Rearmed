#pragma once

// The IOP natives' shared shadow summary, <output>.iopnative.txt (native audio: CRI's natives, cri_native.cpp, and
// snddrv's, snd_native.cpp): one file, the .native.txt row format (tools/fps60/replay_verdict.py), each module a section.
// All IOP natives run on the IOP thread; their statistics and this file share one lock.

#include <cstdio>
#include <mutex>

namespace kamite::audio::iop_report
{
    // the lock over every IOP native's statistics and the summary (never taken twice: sections do not take it)
    std::mutex &lock();

    struct Section
    {
        void (*rows)(std::FILE *f);    // the summary rows (name 0xADDRESS calls checked matched declined skipped ...)
        void (*notes)(std::FILE *f);   // '#' lines after every section's rows
        void (*details)(std::FILE *f); // mismatch details after every section's notes
        bool (*shadowing)();           // whether the section has anything to report
    };
    void add(const Section &section);                       // at install, before the guest boots
    void setOutput(const char *output, const char *header); // at install; the first non-empty output wins
    void write();                                           // now (the caller holds lock())
    void writeIfDue();                                      // at most every 5 s (the caller holds lock())
}
