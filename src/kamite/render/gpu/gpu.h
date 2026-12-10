// The new renderer (the SDL_GPU swap, step 3: the tech deck's claude/swap-plan.md "Step 3 grilled", "Step 3 part 2"): it draws
// the frame list (runtime/gs/gs_frame_list.h) itself on SDL_GPU, beside the GS, on a thread of its own, and hashes every shown
// picture as the GS's own digest does (pcsx2gs's pic.bin), so the two can be held against each other frame by frame. Dev
// replays only (KAMITE_GPU_CHECK=1); play is unchanged until the swap goes live (step 5).
#pragma once

#include <cstdio>
#include <string>

namespace kamite::gpu
{
	// A dev replay starts (src/kamite/render/native_render.cpp begin): when KAMITE_GPU_CHECK is set, the renderer opens its device
	// and takes the frame list's bytes from now on. reportBase: <case>.<rate> (its <base>.gpupic.bin and PNGs).
	bool Begin(const std::string& reportBase);
	// The replay ends (native_render.cpp report): everything drawn, the digest written, render.txt's "gpu" lines.
	void End(std::FILE* report);
} // namespace kamite::gpu
