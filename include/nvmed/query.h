#ifndef NVMEDQUERY_H
#define NVMEDQUERY_H

#include <nyvela/user/syslib.h>
#include <nyvd/query.h>

#define READ_BLOCK 0
#define WRITE_BLOCK 1
#define GET_BLOCK_SIZE 2

typedef struct ipc_nvmed_query {
  uint8_t func;

  void* buffer;
  uint64_t lba;
} ipc_nvmed_query_t;

static uint64_t nvmed_tid;

static inline void nvmed_ipc_init() {
  nvmed_tid = nyvd_get_tid("/bin/nvmed");
}

static inline bool nvmed_read_block(void* buffer, uint64_t lba) {
  ipc_nvmed_query_t query = (ipc_nvmed_query_t){
    .func = READ_BLOCK, .buffer = buffer, .lba = lba
  };
  
  bool succ;

  uipc_request(nvmed_tid, &query, sizeof(ipc_nvmed_query_t), &succ, sizeof(bool), NULL);
  
  return succ;
}

static inline bool nvmed_write_block(void* buffer, uint64_t lba) {
  ipc_nvmed_query_t query = (ipc_nvmed_query_t){
    .func = WRITE_BLOCK, .buffer = buffer, .lba = lba
  };
  
  bool succ;

  uipc_request(nvmed_tid, &query, sizeof(ipc_nvmed_query_t), &succ, sizeof(bool), NULL);
  
  return succ;
}

static inline uint64_t nvmed_get_block_size() {
  ipc_nvmed_query_t query = (ipc_nvmed_query_t){
    .func = GET_BLOCK_SIZE, .buffer = NULL, .lba = 0
  };
  
  uint64_t block_size;

  uipc_request(nvmed_tid, &query, sizeof(ipc_nvmed_query_t), &block_size, sizeof(uint64_t), NULL);
  
  return block_size;
}

#endif // NVMEDQUERY_H
