/* SPDX-License-Identifier: GPL-2.0 */
/* mediatek dma-buf heap helpers: no secure or mtk heaps here, everything is a normal buffer */
#ifndef JVC_MTK_HEAP_H
#define JVC_MTK_HEAP_H
#include <linux/dma-buf.h>
static inline u32 dmabuf_to_secure_handle(const struct dma_buf *d) { return 0; }
static inline int is_system_heap_dmabuf(const struct dma_buf *d) { return 1; }
static inline int is_mtk_mm_heap_dmabuf(const struct dma_buf *d) { return 0; }
static inline int is_mtk_sec_heap_dmabuf(const struct dma_buf *d) { return 0; }
static inline long mtk_dma_buf_set_name(struct dma_buf *d, const char *b) { return 0; }
static inline int dmabuf_to_sec_id(const struct dma_buf *d, u32 *h) { return -1; }
#endif

/* android gki in-kernel dma-heap api: not in mainline, only used for secure buffers */
#ifndef JVC_DMA_HEAP_STUBS
#define JVC_DMA_HEAP_STUBS
struct dma_heap;
static inline struct dma_heap *dma_heap_find(const char *name) { return NULL; }
static inline void dma_heap_put(struct dma_heap *heap) { }
static inline struct dma_buf *dma_heap_buffer_alloc(struct dma_heap *heap, size_t len,
	u32 fd_flags, u64 heap_flags) { return ERR_PTR(-ENODEV); }
static inline void dma_heap_buffer_free(struct dma_buf *d) { if (!IS_ERR_OR_NULL(d)) dma_buf_put(d); }
#endif
