// Ounce2NX: deko3d's dkCmdBufBindVtxBuffers with room for what it writes, and
// a check that no call wrote past its command memory.
//
// The library asks for 5 command words a vertex buffer and writes 6: the
// start and the end of its range, a header and two words each. The test for
// room leaves one word spare, so one buffer a call always fits. A call with
// more of them at the end of the command memory writes past it, over the
// commands behind, or has its own last words written over by what is
// recorded next: the GPU then stops at a word that is no command. Linked with
// -Wl,--wrap on the function's symbol (app/Makefile). Built with
// -fno-access-control.
#include "cmdbuf_writer.h"

using namespace dk::detail;
using namespace maxwell;

extern "C" void __wrap_dkCmdBufBindVtxBuffers(DkCmdBuf obj, uint32_t firstId,
                                              DkBufExtents const buffers[], uint32_t numBuffers)
{
	CmdBufWriter w{obj};
	w.reserve(6*numBuffers);
	for (uint32_t i = 0; i < numBuffers; i++)
	{
		// A buffer of size 0 is an empty range, as in the library.
		DkBufExtents const& buf = buffers[i];
		DkGpuAddr start = buf.size ? buf.addr : 0x1000;
		DkGpuAddr limit = buf.size ? buf.addr + buf.size - 1 : 0xfff;
		// Methods: VertexArray[id].Start, VertexArrayLimit[id].
		w << MakeIncreasingCmd(Subchannel3D, 0x701 + 4*(firstId+i), uint32_t(start >> 32), uint32_t(start));
		w << MakeIncreasingCmd(Subchannel3D, 0x7C0 + 2*(firstId+i), uint32_t(limit >> 32), uint32_t(limit));
	}
}

// The command words the last call wrote past the end of the command memory it
// was given (0: none).
extern "C" uint32_t o2nCmdBufPastEnd(DkCmdBuf obj)
{
	return obj->m_cmdPos > obj->m_cmdEnd ? uint32_t(obj->m_cmdPos - obj->m_cmdEnd) : 0;
}
