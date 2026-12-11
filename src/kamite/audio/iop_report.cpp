#include "kamite/audio/iop_report.h"

#include <chrono>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

namespace kamite::audio::iop_report
{
    namespace
    {
        std::vector<Section> g_sections;
        std::string g_output, g_header;
        std::chrono::steady_clock::time_point g_lastWrite = std::chrono::steady_clock::now();
    }

    std::mutex &lock()
    {
        static std::mutex mutex;
        return mutex;
    }

    void add(const Section &section)
    {
        g_sections.push_back(section);
    }

    void setOutput(const char *output, const char *header)
    {
        if (!g_output.empty() || output == nullptr || *output == '\0')
            return;
        g_output = output;
        g_header = header ? header : "";
    }

    void write()
    {
        g_lastWrite = std::chrono::steady_clock::now();
        bool any = false;
        for (const Section &section : g_sections)
            any = any || section.shadowing();
        if (g_output.empty() || !any)
            return;
        const std::string path = g_output + ".iopnative.txt", temp = path + ".tmp";
        std::FILE *f = std::fopen(temp.c_str(), "wb");
        if (!f)
            return;
        std::fprintf(f, "# GHR native shadow v1 %s\n", g_header.c_str());
        std::fprintf(f, "# function address calls checked matched declined skipped early_exits mismatches (context ram "
                        "cycles) saved worst_ulps\n");
        for (const Section &section : g_sections)
            if (section.shadowing())
                section.rows(f);
        for (const Section &section : g_sections)
            if (section.shadowing())
                section.notes(f);
        for (const Section &section : g_sections)
            if (section.shadowing())
                section.details(f);
        std::fclose(f);
        std::error_code ec;
        std::filesystem::rename(temp, path, ec);
        if (ec)
        {
            std::filesystem::remove(path, ec);
            std::filesystem::rename(temp, path, ec);
        }
    }

    void writeIfDue()
    {
        if (std::chrono::steady_clock::now() - g_lastWrite > std::chrono::seconds(5))
            write();
    }
}
