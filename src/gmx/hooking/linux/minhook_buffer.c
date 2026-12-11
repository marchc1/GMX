// MinHook's buffer.h on Linux: the pages trampolines live in, each within a rel32 jump of the functions it serves.
// danielga's fork gives mmap two addresses to try and gives up when the kernel puts the page somewhere else, which
// happens as soon as both are taken. This one reads /proc/self/maps and maps the free page nearest the target
#define _GNU_SOURCE
#include "buffer.h"

#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>

#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif

#define BLOCK_SIZE 0x1000
// what a rel32 jump reaches, less a block so every slot in it is reachable too
#define REACH (0x7FFFFFFFll - BLOCK_SIZE)

typedef union Slot
{
	union Slot* next;
	uint8_t buffer[MEMORY_SLOT_SIZE];
} Slot;

typedef struct Block
{
	struct Block* next;
	Slot* free;
	uint32_t used;
} Block;

static Block* blocks;

static int64_t Distance(uintptr_t a, uintptr_t b)
{
	return a > b ? (int64_t)(a - b) : (int64_t)(b - a);
}

typedef struct Range
{
	uintptr_t start;
	uintptr_t end;
} Range;

// The process's mappings in address order, as /proc/self/maps lists them. Null on failure
static Range* Mappings(size_t* count)
{
	FILE* file = fopen("/proc/self/maps", "r");
	if (!file)
		return NULL;
	size_t capacity = 256;
	Range* ranges = malloc(capacity * sizeof(Range));
	*count = 0;
	char line[512];
	while (ranges && fgets(line, sizeof(line), file))
	{
		uint64_t start = 0, end = 0;
		if (sscanf(line, "%" SCNx64 "-%" SCNx64, &start, &end) != 2)
			continue;
		if (*count == capacity)
		{
			capacity *= 2;
			Range* grown = realloc(ranges, capacity * sizeof(Range));
			if (!grown)
			{
				free(ranges);
				ranges = NULL;
				break;
			}
			ranges = grown;
		}
		ranges[(*count)++] = (Range){(uintptr_t)start, (uintptr_t)end};
	}
	fclose(file);
	return ranges;
}

// The free page in [start, end) nearest origin, or 0
static uintptr_t NearestIn(uintptr_t start, uintptr_t end, uintptr_t origin)
{
	start = (start + BLOCK_SIZE - 1) & ~(uintptr_t)(BLOCK_SIZE - 1);
	end &= ~(uintptr_t)(BLOCK_SIZE - 1);
	if (end < start + BLOCK_SIZE)
		return 0;
	uintptr_t page = origin & ~(uintptr_t)(BLOCK_SIZE - 1);
	if (page < start)
		return start;
	if (page > end - BLOCK_SIZE)
		return end - BLOCK_SIZE;
	return page;
}

static Block* NewBlock(uintptr_t origin)
{
	// a few tries: another thread can take a gap between reading the maps and mapping it
	for (int attempt = 0; attempt < 4; ++attempt)
	{
		size_t count = 0;
		Range* ranges = Mappings(&count);
		if (!ranges)
			return NULL;
		uintptr_t best = 0;
		uintptr_t previous = BLOCK_SIZE * 16;
		for (size_t i = 0; i <= count; ++i)
		{
			uintptr_t gapEnd = i < count ? ranges[i].start : ((uintptr_t)1 << 47);
			if (gapEnd > previous)
			{
				uintptr_t page = NearestIn(previous, gapEnd, origin);
				if (page && Distance(page, origin) <= REACH && (!best || Distance(page, origin) < Distance(best, origin)))
					best = page;
			}
			if (i < count && ranges[i].end > previous)
				previous = ranges[i].end;
		}
		free(ranges);
		if (!best)
			return NULL;

		void* mapped = mmap((void*)best, BLOCK_SIZE, PROT_READ | PROT_WRITE | PROT_EXEC,
			MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
		if (mapped == (void*)best)
			return (Block*)mapped;
		// kernels before 4.17 take MAP_FIXED_NOREPLACE as a hint and may put it elsewhere
		if (mapped != MAP_FAILED)
			munmap(mapped, BLOCK_SIZE);
	}
	return NULL;
}

void InitializeBuffer(void)
{
}

void UninitializeBuffer(void)
{
	Block* block = blocks;
	blocks = NULL;
	while (block)
	{
		Block* next = block->next;
		munmap(block, BLOCK_SIZE);
		block = next;
	}
}

void* AllocateBuffer(void* origin)
{
	uintptr_t target = (uintptr_t)origin;
	Block* block = blocks;
	while (block && (!block->free || Distance((uintptr_t)block, target) > REACH))
		block = block->next;

	if (!block)
	{
		block = NewBlock(target);
		if (!block)
			return NULL;
		block->free = NULL;
		block->used = 0;
		for (Slot* slot = (Slot*)block + 1; (uintptr_t)slot - (uintptr_t)block <= BLOCK_SIZE - MEMORY_SLOT_SIZE; ++slot)
		{
			slot->next = block->free;
			block->free = slot;
		}
		block->next = blocks;
		blocks = block;
	}

	Slot* slot = block->free;
	block->free = slot->next;
	block->used++;
	return slot;
}

void FreeBuffer(void* buffer)
{
	uintptr_t page = (uintptr_t)buffer & ~(uintptr_t)(BLOCK_SIZE - 1);
	Block* previous = NULL;
	for (Block* block = blocks; block; previous = block, block = block->next)
	{
		if ((uintptr_t)block != page)
			continue;
		Slot* slot = (Slot*)buffer;
		slot->next = block->free;
		block->free = slot;
		if (--block->used == 0)
		{
			if (previous)
				previous->next = block->next;
			else
				blocks = block->next;
			munmap(block, BLOCK_SIZE);
		}
		return;
	}
}

bool IsExecutableAddress(void* address)
{
	FILE* file = fopen("/proc/self/maps", "r");
	if (!file)
		return false;
	char line[512];
	bool executable = false;
	while (fgets(line, sizeof(line), file))
	{
		uint64_t start = 0, end = 0;
		char protection[5] = {0};
		if (sscanf(line, "%" SCNx64 "-%" SCNx64 " %4s", &start, &end, protection) == 3 && start <= (uintptr_t)address &&
			(uintptr_t)address < end)
		{
			executable = protection[2] == 'x';
			break;
		}
	}
	fclose(file);
	return executable;
}
