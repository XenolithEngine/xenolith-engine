/**
 Copyright (c) 2026 Xenolith Team <admin@xenolith.studio>
 SPDX-License-Identifier: MIT
**/
#include <stddef.h>
#include <sprt/c/__sprt_stdlib.h>
#include <sprt/c/__sprt_assert.h>
#include <sprt/c/__sprt_stdio.h>

namespace {
struct alignas(16) Block {
	size_t size;
	bool free;
	Block *next;
};
alignas(16) unsigned char s_heap[1024 * 1024];
Block *s_head;

void *allocate(size_t n) {
	if (n > sizeof(s_heap) - sizeof(Block)) { __builtin_trap(); }
	n = (n + 15) & ~size_t(15);
	if (!n) { n = 16; }
	if (!s_head) {
		s_head = reinterpret_cast<Block *>(s_heap);
		*s_head = {sizeof(s_heap) - sizeof(Block), true, nullptr};
	}
	for (auto block = s_head; block; block = block->next) {
		if (!block->free || block->size < n) { continue; }
		if (block->size - n >= sizeof(Block) + 16) {
			auto next = reinterpret_cast<Block *>(reinterpret_cast<unsigned char *>(block + 1) + n);
			*next = {block->size - n - sizeof(Block), true, block->next};
			block->next = next;
			block->size = n;
		}
		block->free = false;
		return block + 1;
	}
	__builtin_trap();
}
void release(void *ptr) {
	if (!ptr) { return; }
	for (auto block = s_head; block; block = block->next) {
		if (block + 1 == ptr && !block->free) {
			block->free = true;
			for (auto current = s_head; current && current->next;) {
				if (current->free && current->next->free) {
					current->size += sizeof(Block) + current->next->size;
					current->next = current->next->next;
				} else { current = current->next; }
			}
			return;
		}
	}
	__builtin_trap();
}
}

extern "C" void *__sprt_malloc_impl(size_t n) noexcept { return allocate(n); }
extern "C" void __sprt_free_impl(void *ptr) noexcept { release(ptr); }
extern "C" void __sprt_free_sized(void *ptr, size_t) noexcept { release(ptr); }
extern "C" void __sprt_perror_impl(const char *) { __builtin_trap(); }
extern "C" void __sprt_assert_fail(const char *, const char *, unsigned int, const char *, const char *) noexcept {
	__builtin_trap();
}
extern "C" void __sprt_abort_impl() { __builtin_trap(); }
