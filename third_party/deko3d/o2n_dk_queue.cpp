// Ounce2NX: a queue's own command memory grows instead of blocking for good.
//
// A queue copies fences and compute jobs (about 900 bytes for each dispatch)
// into a ring of its own (DkQueueMaker::commandMemorySize). With the ring
// full, deko3d waits for the GPU to pass its oldest part, without a limit.
// The GPU may itself wait for something the CPU does later: a game can hand
// a whole frame to a queue behind an event it signals once that submit has
// returned. The thread that submits then waits for good.
//
// Queue::waitFenceRing and Queue::addCmdMemory below replace deko3d's: when
// the GPU passes no part of the ring in time, the queue goes on in a ring of
// twice the size. The ring before is freed once the GPU is through with it.
//
// app/Makefile makes the two functions weak in the library's dk_queue.o, so
// that its calls come here. Built with -fno-access-control. Needs
// source/dk_queue.h, ringbuf.h and queue_workbuf.h (upstream's, unmodified).
#include "dk_queue.h"
#include "dk_device.h"

#include <new>

using namespace dk::detail;

extern "C"
{
	// include/o2n/arena.h
	void* o2n_gpu_arena_alloc(size_t align, size_t size);
	void o2n_gpu_arena_free(void* p);
	// src/runtime/nvn_dk.c: a line in the log. to 0: no larger ring was made.
	void o2n_dk_queue_grown(DkQueue queue, uint32_t from, uint32_t to);

	void __real_dkQueueDestroy(DkQueue obj);
}

namespace
{
	constexpr int32_t s_firstWaitUs = 250000; // for a part of the ring to be passed
	constexpr int32_t s_nextWaitUs = 20000;   // the same, with the ring before still in use
	constexpr uint32_t s_maxRing = 32u << 20;
	constexpr unsigned s_maxOld = 16;

	// Rings that queues have outgrown, until the GPU has passed them.
	struct OldRing
	{
		Queue* queue; // nullptr: free
		uint32_t value; // passed once the queue's semaphore has this value
		alignas(MemBlock) unsigned char block[sizeof(MemBlock)];

		MemBlock* get() { return reinterpret_cast<MemBlock*>(block); }
	};

	OldRing s_old[s_maxOld];
	uint32_t s_numOld; // entries in use
	Mutex s_oldLock;

	// Frees the queue's old rings: those the GPU has passed, or all of them.
	// Returns whether one is left.
	bool freeOldRings(Queue* q, bool all)
	{
		if (!__atomic_load_n(&s_numOld, __ATOMIC_ACQUIRE))
			return false;

		bool left = false;
		mutexLock(&s_oldLock);
		for (OldRing& o : s_old)
		{
			if (o.queue != q)
				continue;
			if (!all && (int32_t)(q->getDevice()->getSemaphoreCpuAddr(q->m_id)->sequence - o.value) < 0)
			{
				left = true;
				continue;
			}
			o.get()->~MemBlock();
			o.queue = nullptr;
			__atomic_sub_fetch(&s_numOld, 1, __ATOMIC_RELEASE);
		}
		mutexUnlock(&s_oldLock);
		return left;
	}

	// Gives the queue a ring of twice the size and makes it the memory the
	// queue writes to next. Commands written so far stay where they are.
	bool growRing(Queue* q)
	{
		uint32_t from = q->m_cmdBufRing.getSize();
		uint32_t to = from * 2;
		if (to > s_maxRing)
			return false;

		void* mem = o2n_gpu_arena_alloc(DK_MEMBLOCK_ALIGNMENT, to);
		if (!mem)
			return false;

		alignas(MemBlock) unsigned char fresh[sizeof(MemBlock)];
		MemBlock* block = ::new(fresh) MemBlock{q->getDevice()};
		if (block->initialize(DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuUncached, mem, to) != DkResult_Success)
		{
			block->~MemBlock();
			o2n_gpu_arena_free(mem);
			return false;
		}

		OldRing* old = nullptr;
		mutexLock(&s_oldLock);
		for (OldRing& o : s_old)
		{
			if (!o.queue)
			{
				old = &o;
				old->queue = q;
				__atomic_add_fetch(&s_numOld, 1, __ATOMIC_RELEASE);
				break;
			}
		}
		if (old)
		{
			// The next fence of the queue comes after every command in the old ring.
			old->value = q->getDevice()->getSemaphoreValue(q->m_id) + 1;
			memcpy(old->block, &q->m_cmdBufMemBlock, sizeof(MemBlock));
			block->m_ownedMem = mem; // freed with the block (the device's cbFree)
			memcpy(static_cast<void*>(&q->m_cmdBufMemBlock), fresh, sizeof(MemBlock));
		}
		mutexUnlock(&s_oldLock);
		if (!old)
		{
			block->~MemBlock();
			o2n_gpu_arena_free(mem);
			return false;
		}

		q->m_cmdBufRing = RingBuf<uint32_t>{to};
		q->m_cmdBufFlushThreshold *= 2;
		q->m_cmdBufPerFenceSliceSize = to / Queue::s_numFences;
		q->m_fenceRing = RingBuf<uint32_t>{Queue::s_numFences};
		q->m_fenceLastFlushOffset = 0;
		q->m_cmdBuf.addMemory(&q->m_cmdBufMemBlock, 0, to);
		o2n_dk_queue_grown(q, from, to);
		return true;
	}
}

// Frees the parts of the ring that the GPU has passed. With peek false the
// caller cannot go on without one: waits, and lets the ring grow when none
// is passed in time.
bool Queue::waitFenceRing(bool peek)
{
	int32_t timeout = peek ? 0 : freeOldRings(this, false) ? s_nextWaitUs : s_firstWaitUs;
	bool waited = false;
	bool refused = false;
	for (;;)
	{
		uint32_t id;
		while (m_fenceRing.getFirstInFlight(id))
		{
			DkResult res = m_fences[id].wait(timeout);
			if (res == DkResult_Timeout)
				break;
			m_cmdBufRing.updateConsumer(m_fenceCmdOffsets[id]);
			m_fenceRing.consumeOne();
			timeout = 0;
			waited = true;
		}
		if (peek || waited)
			return waited;
		if (growRing(this))
			return true;
		if (!refused)
		{
			refused = true;
			o2n_dk_queue_grown(this, m_cmdBufRing.getSize(), 0);
		}
	}
}

void Queue::addCmdMemory(size_t minReqSize)
{
	freeOldRings(this, false);

	uint32_t inFlightSize = getInFlightCmdSize();
	uint32_t idealSize = minReqSize;
	if (inFlightSize + minReqSize < m_cmdBufFlushThreshold)
		idealSize = m_cmdBufFlushThreshold - inFlightSize;

	uint32_t offset;
	uint32_t availableSize = m_cmdBufRing.reserve(offset, minReqSize);
	bool peek = true;
	while (!availableSize)
	{
		uint32_t ringSize = m_cmdBufRing.getSize();
		waitFenceRing(peek);
		if (m_cmdBufRing.getSize() != ringSize)
			return; // the new ring is the queue's memory already
		peek = false;
		availableSize = m_cmdBufRing.reserve(offset, minReqSize);
	}

	m_cmdBuf.addMemory(&m_cmdBufMemBlock, offset, availableSize < idealSize ? availableSize : idealSize);
}

extern "C" void __wrap_dkQueueDestroy(DkQueue obj)
{
	__real_dkQueueDestroy(obj); // waits for the GPU and closes the channel
	freeOldRings(obj, true);
}
