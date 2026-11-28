#include <stdint.h>
#include <stdlib.h>

#include "kod_wdata.h"

#define BLOCK_SIZE (4 * 1024 * 1024) /* 4 MB */

typedef struct Block {
    char *current;
    char *end;
    struct Block *next;
} Block;

KOD_WDATA static Block *current_block = NULL;

static Block *new_block(int64_t min_size) {
    int64_t size = BLOCK_SIZE > min_size ? BLOCK_SIZE : min_size;
    Block *b = (Block *)malloc(sizeof(Block) + size);
    b->current = (char *)(b + 1);
    b->end = b->current + size;
    b->next = NULL;
    return b;
}

void *arena_alloc(int64_t size) {
    /* Align to 8 bytes */
    size = (size + 7) & ~7;
    if (W(current_block) == NULL || W(current_block)->current + size > W(current_block)->end) {
        Block *b = new_block(size);
        b->next = W(current_block);
        W(current_block) = b;
    }
    void *ptr = W(current_block)->current;
    W(current_block)->current += size;
    return ptr;
}
