/*
 * Copyright 2006-2013, Haiku, Inc. All Rights Reserved.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Axel Dörfler, axeld@pinc-software.de
 */


/*!	This class manages a pool of memfd-backed areas for one client. Each chunk
	has a server-chosen id. The client maps that memfd (MAP_SHARED) instead of
	cloning the area. Chunks never change size: when no free block fits, the
	pool gets another chunk.
*/


#include "ClientMemoryAllocator.h"

#include <stdio.h>
#include <stdlib.h>

#include <Autolock.h>
#include <ServerProtocol.h>

#include "../../libs/libkanso/area/kanso_area.h"

#include "ServerApp.h"


typedef block_list::Iterator block_iterator;
typedef chunk_list::Iterator chunk_iterator;


ClientMemoryAllocator::ClientMemoryAllocator(ServerApp* application)
	:
	fApplication(application),
	fLock("client memory lock"),
	fNextChunkId(kFirstClientChunkId)
{
}


ClientMemoryAllocator::~ClientMemoryAllocator()
{
	// delete all areas and chunks/blocks that are still allocated

	while (true) {
		struct block* block = fFreeBlocks.RemoveHead();
		if (block == NULL)
			break;

		free(block);
	}

	while (true) {
		struct chunk* chunk = fChunks.RemoveHead();
		if (chunk == NULL)
			break;

		delete_area(chunk->area);
		free(chunk);
	}
}


void*
ClientMemoryAllocator::Allocate(size_t size, block** _address)
{
	// A detached allocator no longer allows any further allocations
	if (fApplication == NULL)
		return NULL;

	BAutolock locker(fLock);

	// Search best matching free block from the list

	block_iterator iterator = fFreeBlocks.GetIterator();
	struct block* block;
	struct block* best = NULL;

	while ((block = iterator.Next()) != NULL) {
		if (block->size >= size && (best == NULL || block->size < best->size))
			best = block;
	}

	if (best == NULL) {
		// We didn't find a free block - we need to allocate
		// another chunk, or resize an existing chunk
		best = _AllocateChunk(size);
		if (best == NULL)
			return NULL;
	}

	// We need to split the chunk into two parts: the one to keep
	// and the one to give away

	if (best->size == size) {
		// The simple case: the free block has exactly the size we wanted to have
		fFreeBlocks.Remove(best);
		*_address = best;
		return best->base;
	}

	// TODO: maybe we should have the user reserve memory in its object
	//	for us, so we don't have to do this here...

	struct block* usedBlock = (struct block*)malloc(sizeof(struct block));
	if (usedBlock == NULL)
		return NULL;

	usedBlock->base = best->base;
	usedBlock->size = size;
	usedBlock->chunk = best->chunk;

	best->base += size;
	best->size -= size;

	*_address = usedBlock;
	return usedBlock->base;
}


void
ClientMemoryAllocator::Free(block* freeBlock)
{
	if (freeBlock == NULL)
		return;

	BAutolock locker(fLock);

	// search for an adjacent free block

	block_iterator iterator = fFreeBlocks.GetIterator();
	struct block* before = NULL;
	struct block* after = NULL;
	bool inFreeList = true;

	if (freeBlock->size != freeBlock->chunk->size) {
		// TODO: this could be done better if free blocks are sorted,
		//	and if we had one free blocks list per chunk!
		//	IOW this is a bit slow...

		while (struct block* block = iterator.Next()) {
			if (block->chunk != freeBlock->chunk)
				continue;

			if (block->base + block->size == freeBlock->base)
				before = block;

			if (block->base == freeBlock->base + freeBlock->size)
				after = block;
		}

		if (before != NULL && after != NULL) {
			// merge with adjacent blocks
			before->size += after->size + freeBlock->size;
			fFreeBlocks.Remove(after);
			free(after);
			free(freeBlock);
			freeBlock = before;
		} else if (before != NULL) {
			before->size += freeBlock->size;
			free(freeBlock);
			freeBlock = before;
		} else if (after != NULL) {
			after->base -= freeBlock->size;
			after->size += freeBlock->size;
			free(freeBlock);
			freeBlock = after;
		} else
			fFreeBlocks.Add(freeBlock);
	} else
		inFreeList = false;

	if (freeBlock->size == freeBlock->chunk->size) {
		// We can delete the chunk now
		struct chunk* chunk = freeBlock->chunk;

		if (inFreeList)
			fFreeBlocks.Remove(freeBlock);
		free(freeBlock);

		fChunks.Remove(chunk);
		delete_area(chunk->area);

		free(chunk);
	}
}


void
ClientMemoryAllocator::Detach()
{
	BAutolock locker(fLock);
	fApplication = NULL;
}


void
ClientMemoryAllocator::Dump()
{
	if (fApplication != NULL) {
		debug_printf("Application %" B_PRId32 ", %s: chunks:\n",
			fApplication->ClientTeam(), fApplication->Signature());
	}

	chunk_list::Iterator iterator = fChunks.GetIterator();
	int32 i = 0;
	while (struct chunk* chunk = iterator.Next()) {
		debug_printf("  [%4" B_PRId32 "] %p, area %" B_PRId32 ", id %" B_PRIu32
			", base %p, size %lu\n", i++, chunk, chunk->area, chunk->id,
			chunk->base, chunk->size);
	}

	debug_printf("free blocks:\n");

	block_list::Iterator blockIterator = fFreeBlocks.GetIterator();
	i = 0;
	while (struct block* block = blockIterator.Next()) {
		debug_printf("  [%6" B_PRId32 "] %p, chunk %p, base %p, size %lu\n",
			i++, block, block->chunk, block->base, block->size);
	}
}


struct block*
ClientMemoryAllocator::_AllocateChunk(size_t size)
{
	// round up to multiple of page size
	size = (size + B_PAGE_SIZE - 1) & ~(B_PAGE_SIZE - 1);

	// Always start a new chunk. An existing one cannot be grown: the client
	// has it mapped already, and that mapping often has no room to grow in
	// place, which would leave the client with a bitmap without memory.

	if (size < B_PAGE_SIZE * 32)
		size = B_PAGE_SIZE * 32;

	struct chunk* chunk = (struct chunk*)malloc(sizeof(struct chunk));
	if (chunk == NULL)
		return NULL;

	struct block* block = (struct block*)malloc(sizeof(struct block));
	if (block == NULL) {
		free(chunk);
		return NULL;
	}

	char name[B_OS_NAME_LENGTH];
#ifdef KANSO_TARGET_PLATFORM_LIBBE_TEST
	strcpy(name, "client heap");
#else
	snprintf(name, sizeof(name), "heap:%" B_PRId32 ":%s",
		fApplication->ClientTeam(), fApplication->SignatureLeaf());
#endif
	uint8* address;
	area_id area = create_area(name, (void**)&address, B_ANY_ADDRESS, size,
		B_NO_LOCK, B_READ_AREA | B_WRITE_AREA | B_CLONEABLE_AREA);
	if (area < B_OK) {
		free(block);
		free(chunk);
		return NULL;
	}

	// add chunk to list

	chunk->area = area;
	chunk->base = address;
	chunk->size = size;
	chunk->id = fNextChunkId++;
	if (fNextChunkId < kFirstClientChunkId)
		fNextChunkId = kFirstClientChunkId;

	fChunks.Add(chunk);

	// add block to free list

	block->chunk = chunk;
	block->base = address;
	block->size = size;

	fFreeBlocks.Add(block);

	return block;
}


// #pragma mark -


ClientMemory::ClientMemory()
	:
	fAllocator(NULL),
	fBlock(NULL)
{
}


ClientMemory::~ClientMemory()
{
	if (fAllocator != NULL) {
		if (fBlock != NULL)
			fAllocator->Free(fBlock);
		fAllocator.Unset();
	}
}


void*
ClientMemory::Allocate(ClientMemoryAllocator* allocator, size_t size)
{
	fAllocator.SetTo(allocator, false);

	return fAllocator->Allocate(size, &fBlock);
}


area_id
ClientMemory::Area()
{
	if (fBlock != NULL)
		return fBlock->chunk->area;
	return B_ERROR;
}


uint8*
ClientMemory::Address()
{
	if (fBlock != NULL)
		return fBlock->base;
	return 0;
}


size_t
ClientMemory::AreaOffset()
{
	if (fBlock != NULL)
		return fBlock->base - fBlock->chunk->base;
	return 0;
}


uint32
ClientMemory::ChunkId() const
{
	if (fBlock != NULL)
		return fBlock->chunk->id;
	return 0;
}


size_t
ClientMemory::ChunkSize() const
{
	if (fBlock != NULL)
		return fBlock->chunk->size;
	return 0;
}


// #pragma mark -


ClonedAreaMemory::ClonedAreaMemory()
	:
	fClonedArea(-1),
	fOffset(0),
	fBase(NULL)
{
}


ClonedAreaMemory::~ClonedAreaMemory()
{
	if (fClonedArea >= B_OK)
		delete_area(fClonedArea);
}


void*
ClonedAreaMemory::Clone(int fd, size_t offset, size_t size)
{
	if (fd < 0)
		return NULL;

	void* address = NULL;
	area_id local = kanso_area_import(fd, "client bitmap", &address,
		B_ANY_ADDRESS, B_READ_AREA | B_WRITE_AREA);
	if (local < B_OK)
		return NULL;

	area_info info;
	if (get_area_info(local, &info) != B_OK || info.size < (offset + size)) {
		delete_area(local);
		return NULL;
	}

	fClonedArea = local;
	fBase = static_cast<uint8*>(address);
	fOffset = offset;
	return Address();
}


area_id
ClonedAreaMemory::Area()
{
	return fClonedArea;
}


uint8*
ClonedAreaMemory::Address()
{
	return fBase + fOffset;
}


size_t
ClonedAreaMemory::AreaOffset()
{
	return fOffset;
}
