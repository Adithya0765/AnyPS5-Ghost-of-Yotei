#include "graphics/host_gpu/renderer/perfReport.h"

#include "common/debugCounters.h"
#include "common/logging/log.h"
#include "graphics/host_gpu/graphicContext.h"
#include "graphics/host_gpu/renderer/commandScheduler.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <string>
#include <string_view>

#include <fmt/format.h>

namespace Libs::Graphics::PerfReport {

namespace {

struct State {
	std::mutex mutex;
	bool       initialized = false;
	bool       enabled     = true;
	uint64_t   window_flips = 0;
	uint64_t   total_flips  = 0;
	uint64_t   last_tex_evictions = 0;
	uint64_t   last_buf_evictions = 0;
	uint64_t   last_draws = 0;
	uint64_t   last_dispatches = 0;
	uint64_t   last_gpu_waits = 0;
	uint64_t   last_gpu_wait_ns = 0;
	uint64_t   last_pipelines = 0;
	uint64_t   last_shaders = 0;
	std::chrono::steady_clock::time_point window_start {};
	std::chrono::steady_clock::time_point session_start {};
	std::ofstream file;
};

State& GetState() {
	static auto* state = new State;
	return *state;
}

bool ReadSwitch() {
	const char*            value = std::getenv("KYTY_PERF_LOG");
	const std::string_view text {value == nullptr ? "" : value};
	if (text.empty() || text == "1") {
		return true;
	}
	if (text == "0") {
		return false;
	}
	return true;
}

void AppendFile(State& state, const std::string& line) {
	if (!state.file.is_open()) {
		return;
	}
	state.file << line;
	if (!line.empty() && line.back() != '\n') {
		state.file << '\n';
	}
	state.file.flush();
}

void Emit(State& state, const std::string& line) {
	::Log::WriteToConsoleAndLog(line);
	AppendFile(state, line);
}

std::string FormatHeapUsage(GraphicContext& graphics) {
	std::array<GraphicContext::HeapUsage, VK_MAX_MEMORY_HEAPS> heaps {};
	const auto count = graphics.GetHeapUsage(heaps);
	std::string summary;
	for (uint32_t i = 0; i < count; ++i) {
		if (!summary.empty()) {
			summary += ',';
		}
		const auto& heap = heaps[i];
		summary += fmt::format("{}{}:{}/{}MiB:alloc={}/{}MiB:{}n", i,
		                       heap.device_local ? 'L' : 'S',
		                       heap.usage / (1024ull * 1024ull),
		                       heap.budget / (1024ull * 1024ull),
		                       heap.allocationBytes / (1024ull * 1024ull),
		                       heap.blockBytes / (1024ull * 1024ull), heap.allocations);
	}
	return summary;
}

}

void NoteFlip(CommandScheduler& scheduler) {
	auto& state = GetState();
	std::scoped_lock lock(state.mutex);
	if (!state.initialized) {
		state.initialized   = true;
		state.enabled       = ReadSwitch();
		state.session_start = std::chrono::steady_clock::now();
		state.window_start  = state.session_start;
		if (!state.enabled) {
			return;
		}
		Common::DebugCounters::SetEnabled(true);
		state.file.open("kyty_perf.log", std::ios::out | std::ios::app);
		auto& graphics = scheduler.Graphics();
		const auto budget = graphics.GetTotalMemoryBudget();
		const auto used   = graphics.GetDeviceMemoryUsage();
		Emit(state, fmt::format("[kyty-perf] on: reporting every 10 s to console and kyty_perf.log (KYTY_PERF_LOG=0 to disable)\n"));
		Emit(state, fmt::format(
		    "[kyty-perf] session: device='{}' vram_used={} MiB vram_budget={} MiB async_pipelines={} "
		    "gpu_spin_us={} vram_budget_mb={} heaps={}\n",
		    graphics.physical_device_properties.deviceName.data(), used / (1024ull * 1024ull),
		    budget / (1024ull * 1024ull),
		    std::getenv("KYTY_ASYNC_PIPELINES") != nullptr ? std::getenv("KYTY_ASYNC_PIPELINES") : "(default)",
		    std::getenv("KYTY_GPU_SPIN_US") != nullptr ? std::getenv("KYTY_GPU_SPIN_US") : "(default)",
		    std::getenv("KYTY_VRAM_BUDGET_MB") != nullptr ? std::getenv("KYTY_VRAM_BUDGET_MB") : "(auto)",
		    FormatHeapUsage(graphics)));
		if (budget > 0 && budget <= 6ull * 1024ull * 1024ull * 1024ull) {
			Emit(state, fmt::format(
			    "[kyty-perf] hint: low VRAM detected. Use 1080p output with a lower-LOD patch when available, "
			    "set KYTY_ASYNC_PIPELINES=1 KYTY_GPU_SPIN_US=0, keep RT off, close background apps.\n"));
		}
		Emit(state, fmt::format(
		    "[kyty-perf] heap fields: index L/S:used/budget MiB:alloc=allocation/block MiB:count; "
		    "L=device-local, S=other.\n"));
		Emit(state, fmt::format(
		    "[kyty-perf] hint: paste the [kyty-perf] lines back for tuning. For deeper GPU breakdown also set "
		    "KYTY_GPU_TIME=1.\n"));
	}
	if (!state.enabled) {
		return;
	}

	state.window_flips++;
	state.total_flips++;

	const auto now = std::chrono::steady_clock::now();
	const auto seconds = std::chrono::duration<double>(now - state.window_start).count();
	if (seconds < 10.0) {
		return;
	}

	auto&      graphics = scheduler.Graphics();
	const auto budget   = graphics.GetTotalMemoryBudget();
	const auto used     = graphics.GetDeviceMemoryUsage();
	const auto tex_ev   = Common::DebugCounters::Get(Common::DebugCounters::Counter::TextureEvictions);
	const auto buf_ev   = Common::DebugCounters::Get(Common::DebugCounters::Counter::BufferEvictions);
	const auto draws    = Common::DebugCounters::Get(Common::DebugCounters::Counter::Draws);
	const auto dispatch = Common::DebugCounters::Get(Common::DebugCounters::Counter::Dispatches);
	const auto gpu_wait = Common::DebugCounters::Get(Common::DebugCounters::Counter::GpuWaits);
	const auto gpu_wait_ns = Common::DebugCounters::Get(Common::DebugCounters::Counter::GpuWaitNs);
	const auto pipelines   = Common::DebugCounters::Get(Common::DebugCounters::Counter::PipelinesCreated);
	const auto shaders     = Common::DebugCounters::Get(Common::DebugCounters::Counter::ShadersCompiled);

	const double fps = state.window_flips / seconds;
	const double ms  = seconds * 1000.0 / static_cast<double>(state.window_flips == 0 ? 1 : state.window_flips);
	const auto   session_seconds = std::chrono::duration<double>(now - state.session_start).count();

	Emit(state, fmt::format(
	    "[kyty-perf] t={:.0f}s {:.1f}s: fps={:.2f} ({:.1f} ms/frame) | flips={} total={} | "
	    "vram={}/{} MiB | heaps={} | draws=+{} dispatches=+{} | tex_ev=+{} buf_ev=+{} | "
	    "gpu_waits=+{} gpu_wait_ms=+{:.0f} | pipelines=+{} shaders=+{}\n",
	    session_seconds, seconds, fps, ms, state.window_flips, state.total_flips,
	    used / (1024ull * 1024ull), budget / (1024ull * 1024ull), FormatHeapUsage(graphics),
	    draws - state.last_draws, dispatch - state.last_dispatches,
	    tex_ev - state.last_tex_evictions, buf_ev - state.last_buf_evictions,
	    gpu_wait - state.last_gpu_waits,
	    static_cast<double>(gpu_wait_ns - state.last_gpu_wait_ns) / 1000000.0,
	    pipelines - state.last_pipelines, shaders - state.last_shaders));

	state.window_start        = now;
	state.window_flips        = 0;
	state.last_tex_evictions  = tex_ev;
	state.last_buf_evictions  = buf_ev;
	state.last_draws          = draws;
	state.last_dispatches     = dispatch;
	state.last_gpu_waits      = gpu_wait;
	state.last_gpu_wait_ns    = gpu_wait_ns;
	state.last_pipelines      = pipelines;
	state.last_shaders        = shaders;
}

}
