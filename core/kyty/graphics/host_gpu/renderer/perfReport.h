#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_PERFREPORT_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_PERFREPORT_H_

namespace Libs::Graphics {

class CommandScheduler;

namespace PerfReport {

void NoteFlip(CommandScheduler& scheduler);

}

}

#endif
