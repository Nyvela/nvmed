#ifndef NVMEDQUERY_H
#define NVMEDQUERY_H

#include <nyvela/user/syslib.h>
#include <nyvd/query.h>

#define READ_BLOCK 0
#define WRITE_BLOCK 1
#define GET_BLOCK_SIZE 2
#define GET_BLOCK_COUNT 3

typedef struct ipc_nvmed_query {
  uint8_t func;

  uint64_t buffer_phys, buffer_virt;
  uint64_t lba;
} ipc_nvmed_query_t;

static uint64_t nvmed_tid;

static inline void nvmed_ipc_init() {
  nvmed_tid = nyvd_get_tid("/bin/nvmed");
}

static inline bool nvmed_read_block(uint64_t buffer_phys, uint64_t buffer_virt, uint64_t lba) {
  ipc_nvmed_query_t query = (ipc_nvmed_query_t){
    .func = READ_BLOCK, .buffer_phys = buffer_phys, .buffer_virt = buffer_virt, .lba = lba
  };
  
  bool succ;

  uipc_request(nvmed_tid, &query, sizeof(ipc_nvmed_query_t), &succ, sizeof(bool), NULL);
  
  return succ;
}

static inline bool nvmed_write_block(uint64_t buffer_phys, uint64_t buffer_virt, uint64_t lba) {
  ipc_nvmed_query_t query = (ipc_nvmed_query_t){
    .func = WRITE_BLOCK, .buffer_phys = buffer_phys, .buffer_virt = buffer_virt, .lba = lba
  };
  
  bool succ;

  uipc_request(nvmed_tid, &query, sizeof(ipc_nvmed_query_t), &succ, sizeof(bool), NULL);
  
  return succ;
}

static inline uint64_t nvmed_get_block_size() {
  ipc_nvmed_query_t query = (ipc_nvmed_query_t){
    .func = GET_BLOCK_SIZE, .buffer_phys = 0, .buffer_virt = 0, .lba = 0
  };
  
  uint64_t block_size;

  uipc_request(nvmed_tid, &query, sizeof(ipc_nvmed_query_t), &block_size, sizeof(uint64_t), NULL);
  
  return block_size;
}

static inline uint64_t nvmed_get_block_count() {
  ipc_nvmed_query_t query = (ipc_nvmed_query_t){
    .func = GET_BLOCK_COUNT, .buffer_phys = 0, .buffer_virt = 0, .lba = 0
  };
  
  uint64_t block_count;

  uipc_request(nvmed_tid, &query, sizeof(ipc_nvmed_query_t), &block_count, sizeof(uint64_t), NULL);
  
  return block_count;
}

#endif // NVMEDQUERY_H
