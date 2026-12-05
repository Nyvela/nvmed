#include <nyvela/user/syslib.h>
#include <npcid/query.h>
#include <nyvd/query.h>

#include "../include/queue.h"
#include "../include/nvmed/query.h"

static nvme_queue_t admin_q;
static nvme_queue_t io_q;
static nvme_namespace_t ns;

void nvme_write32(volatile void* base, uint32_t offset, uint32_t value) {
  *(volatile uint32_t*)((uintptr_t)base + offset) = value; 
}

uint32_t nvme_read32(volatile void* base, uint32_t offset) {
  return *(volatile uint32_t*)((uintptr_t)base + offset);
}

// reg write
void nvme_write64(volatile void* base, uint32_t offset, uint64_t value) {
  *(volatile uint64_t*)((uintptr_t)base + offset) = value; 
}

// reg read
uint64_t nvme_read64(volatile void* base, uint32_t offset) {
  return *(volatile uint64_t*)((uintptr_t)base + offset);
}

bool nvme_submit(nvme_queue_t *queue, nvme_sqe_t* cmd, void* buffer_virt) { 
  int32_t cid = nvme_alloc_cid(queue);

  if (cid == -1) {
    uprintf("NVMED: Failed to allocate CID @ nvme_submit.\n");
    return false;
  }
  
  cmd->cdw0 = (cmd->cdw0 & 0xFFFF) | ((uint32_t)cid << 16);

  queue->pending[cid].buffer_virt = buffer_virt;
  queue->pending[cid].buffer_phys = cmd->prp1;
  queue->pending[cid].sq_index = queue->sq_tail;
  queue->pending[cid].active = true;
  
  umemcpy(&queue->sq[queue->sq_tail], cmd, sizeof(*cmd));

  queue->sq_tail = (queue->sq_tail + 1) % queue->size;
  
  nvme_write32((void*)USER_MMIO_MIN, queue->sq_doorbell, queue->sq_tail);
  return true;
}

bool nvme_poll(nvme_queue_t *queue, nvme_cqe_t* result, uint8_t** buffer) {
  volatile nvme_cqe_t *cqe = &queue->cq[queue->cq_head];
  
  while ((cqe->status & 1u) != queue->cq_phase) {
    __asm__ volatile ("pause");
  }

  *result = *cqe;

  uint16_t status = (result->status >> 1) & 0x7FF;

  if (status != 0) {
    uprintf("NVMED: Command Failed - SCT=%d, SC=%d\n", (result->status >> 1) & 0xFF, (result->status >> 9) & 0x7);
    // TODO: cleanup
    return false;
  }

  queue->sq_head = result->sq_head;
  queue->cq_head++;

  if (queue->cq_head == queue->size) {
    queue->cq_head = 0;
    queue->cq_phase ^= 1;
  }

  nvme_write32((void*)USER_MMIO_MIN, queue->cq_doorbell, queue->cq_head);
 
  *buffer = (uint8_t*)queue->pending[result->cmdid].buffer_virt;
  queue->pending[result->cmdid].active = false;
  return true;
}

int32_t nvme_alloc_cid(nvme_queue_t* queue) {
  for (uint32_t i = 0; i < NVME_ADMIN_QUEUE_SIZE; i++) {
    if (!queue->pending[i].active) {
      queue->pending[i].active = true;
      return i;
    }
  }

  return -1;
}

bool nvme_block_read(void* buffer, uint64_t lba) {
  if (lba >= ns.block_count)
    return false;

  nvme_sqe_t cmd = {0};

  uint64_t page = sys_dma_alloc_page(&cmd.prp1);

  if (!page) {
    uprintf("NVMED: Failed to allocate DMA-accessible buffer for Read command.\n");
    return false;
  }

  cmd.cdw0 = 0x02;
  cmd.nsid = 1;

  cmd.cdw10 = (uint32_t)lba; // LBA, lower 32 bits
  cmd.cdw11 = (uint32_t)(lba >> 32); // LBA, upper 32 bits
  cmd.cdw12 = 0; // one block
  
  if (!nvme_submit(&io_q, &cmd, (void*)page)) {
    uprintf("NVMED: Failed to submit Read command.\n");
    sys_dma_free_page((void*)page);
    return false;
  }

  nvme_cqe_t cqe;
  uint8_t *buf;

  if (!nvme_poll(&io_q, &cqe, &buf)) {
    uprintf("NVMED: Failed to execute Read command.\n");
    sys_dma_free_page((void*)page);
    return false;
  }

  umemcpy(buffer, buf, ns.block_size);
  sys_dma_free_page((void*)page);

  return true;
}

bool nvme_block_write(void* buffer, uint64_t lba) {
  if (lba >= ns.block_count)
    return false;

  nvme_sqe_t cmd = {0};
  
  uint64_t page = sys_dma_alloc_page(&cmd.prp1);
  
  if (!page) {
    uprintf("NVMED: Failed to allocate DMA-accessible buffer for Write command.\n");
    return false;
  }

  umemcpy((void*)page, buffer, ns.block_size);

  cmd.cdw0 = 0x1; // Write
  cmd.nsid = 1; // Namespace ID
  cmd.prp2 = 0; // Single page-aligned DMA page
  cmd.cdw10 = (uint32_t)lba;
  cmd.cdw11 = (uint32_t)(lba >> 32);
  cmd.cdw12 = 0; // 1 block
  
  // Basic Write
  cmd.cdw13 = 0;
  cmd.cdw14 = 0;
  cmd.cdw15 = 0;

  if (!nvme_submit(&io_q, &cmd, (void*)page)) {
    uprintf("NVMED: Failed to submit Write command.\n");
    sys_dma_free_page((void*)page);
    return false;
  }

  nvme_cqe_t cqe;
  uint8_t* buf;

  if (!nvme_poll(&io_q, &cqe, &buf)) {
    uprintf("NVMED: Failed to execute Write command.\n");
    sys_dma_free_page((void*)page);
    return false;
  }

  sys_dma_free_page((void*)page);

  return true;
}


void ipc_read_block(void* buffer, uint64_t lba, uint64_t sender) {
  bool succ = nvme_block_read(buffer, lba);
  sys_ipc_send(sender, &succ, sizeof(bool));
}

void ipc_write_block(void* buffer, uint64_t lba, uint64_t sender) {
  bool succ = nvme_block_write(buffer, lba);
  sys_ipc_send(sender, &succ, sizeof(bool));
}

void ipc_get_block_size(uint64_t sender) {
  sys_ipc_send(sender, &ns.block_size, sizeof(uint64_t));
}

void _start(void) {
  malloc_init();

  uint64_t npcid_tid = nyvd_get_tid("/bin/npcid");

  ipc_npcid_query_t nvme_query = (ipc_npcid_query_t){
    .func = NPCID_GET_DEVICE,
    .args = { 
      .dev_query = (npcid_dev_query_t){
        .base_class = 0x1, .sub_class = 0x8, .prog_if = 0x2
      }
    }
  };
 
  pci_device_t dev; 

  uipc_request(npcid_tid, &nvme_query, sizeof(ipc_npcid_query_t), &dev, sizeof(pci_device_t), NULL);
 
  if (dev.base_class != 0x1 || dev.sub_class != 0x8 || dev.prog_if != 0x2) {
    uprintf("\nNVMED: Invalid device.\n");
    sys_exit(1);
  }

  ipc_npcid_query_t bar_query = (ipc_npcid_query_t){
    .func = NPCID_GET_BAR,
    .args = {
      .bar_query = (npcid_bar_query_t){
        .bus = dev.bus, .dev = dev.device, .func = dev.function, .bar = 0
      }
    }
  };

  uint64_t bar_addr;

  uipc_request(npcid_tid, &bar_query, sizeof(ipc_npcid_query_t), &bar_addr, sizeof(uint64_t), NULL);

  if (!bar_addr) {
    uprintf("\nNVMED: Invalid BAR address.\n");
    sys_exit(1);
  }

  if (!sys_map_mmio(USER_MMIO_MIN, bar_addr, 0x4)) {
    uprintf("\nNVMED: Failed to map BAR.\n");
    sys_exit(1);
  }

  volatile uint32_t *vs_reg = (volatile uint32_t*)(USER_MMIO_MIN + NVME_REG_VS);
  uint32_t ver = *vs_reg;

  uint64_t cap = nvme_read64((void*)USER_MMIO_MIN, NVME_REG_CAP);
  uint32_t dstrd = (cap >> 32) & 0xF;
  uint32_t db_stride = 4u << dstrd;

  uprintf(
    "NVMED: NVMe Controller Version: %d.%d.%d\n", 
    ((ver >> 16) & 0xFFFF),
    ((ver >> 8) & 0xFF),
    ver & 0xFF
  );

  volatile uint32_t *cc_reg = (volatile uint32_t*)(USER_MMIO_MIN + NVME_REG_CC);
  *cc_reg &= ~1u;

  volatile uint32_t *csts_reg = (volatile uint32_t*)(USER_MMIO_MIN + NVME_REG_CSTS);

  while (*csts_reg & 1u) {
    __asm__ volatile ("pause");
  }

  uprintf("NVMED: disabled controller.\n");
  
  umemset(&admin_q, 0, sizeof(nvme_queue_t));
  umemset(admin_q.pending, 0, NVME_ADMIN_QUEUE_SIZE * sizeof(nvme_cmd_ctx_t));
  admin_q.size = NVME_ADMIN_QUEUE_SIZE;
  admin_q.cq_phase = 1;
  admin_q.sq_doorbell = NVME_REG_DBS;
  admin_q.cq_doorbell = NVME_REG_DBS + db_stride;

  // TODO: 1 page / queue is overkill, but I am too lazy to add dma_alloc for now
  admin_q.sq = (nvme_sqe_t*)sys_dma_alloc_page(&admin_q.sq_phys);

  if (!admin_q.sq) {
    uprintf("NVMED: Failed to allocate submission queue.\n");
    // TODO: cleanup
    sys_exit(1);
  }

  umemset(admin_q.sq, 0, 0x1000);
  
  admin_q.cq = (nvme_cqe_t*)sys_dma_alloc_page(&admin_q.cq_phys);
  
  if (!admin_q.cq) {
    uprintf("NVMED: Failed to allocate completition queue.\n");
    // TODO: cleanup
    sys_exit(1);
  }

  umemset(admin_q.cq, 0, 0x1000);

  uprintf("NVMED: allocated CQ/SQ.\n");
  
  uint32_t aqa = (NVME_ADMIN_QUEUE_SIZE - 1) | ((NVME_ADMIN_QUEUE_SIZE - 1) << 16);
  nvme_write32((void*)USER_MMIO_MIN, NVME_REG_AQA, aqa);

  uprintf("NVMED: Configured AQA.\n");

  nvme_write64((void*)USER_MMIO_MIN, NVME_REG_ASQ, (uint64_t)admin_q.sq_phys);
  nvme_write64((void*)USER_MMIO_MIN, NVME_REG_ACQ, (uint64_t)admin_q.cq_phys);
  
  uprintf("NVMED: Configured ASQ/ACQ.\n");

  uint32_t cc = 0;

  cc |= 1u; // EN
  cc |= (6u << 16); // IOSQES
  cc |= (4u << 20); // IOCQES

  nvme_write32((void*)USER_MMIO_MIN, NVME_REG_CC, cc);

  while (!(*csts_reg & 1u)) {
    __asm__ volatile ("pause");
  }

  uprintf("NVMED: Configured CC.\n");
  
  nvme_sqe_t cmd = {0};
  
  cmd.cdw0 = 0x06;
  cmd.nsid = 0;
 
  uint64_t cmd_prp1_phys;
  uint64_t cmd_prp1_virt = sys_dma_alloc_page(&cmd_prp1_phys);
  
  if (!cmd_prp1_virt) {
    uprintf("NVMED: Failed to allocate buffer for Identify command.\n");
    // TODO: cleanup
    sys_exit(1);
  }

  cmd.prp1 = cmd_prp1_phys;
  cmd.prp2 = 0;

  cmd.cdw10 = 1; // Identify Controller
  
  if (!nvme_submit(&admin_q, &cmd, (void*)cmd_prp1_virt)) {
    uprintf("NVMED: Failed to submit Identify Controller command.\n");
    // TODO: cleanup
    sys_exit(1);
  }
   
  uprintf("NVMED: Rang doorbell...\n");
  
  nvme_cqe_t i_cqe;
  uint8_t* identify;

  if (!nvme_poll(&admin_q, &i_cqe, &identify)) {
    uprintf("NVMED: Failed to execute Identify Controller command.\n");
    // TODO: cleanup
    sys_exit(1);
  }

  char serial[21] = {0};
  char model[41] = {0};
  char firmware[9] = {0};
  
  umemcpy(serial, identify + 4, 20);
  umemcpy(model, identify + 24, 40);
  umemcpy(firmware, identify + 64, 8);
  
  uprintf("NVMED: Serial: %s\n", serial);  
  uprintf("NVMED: Model: %s\n", model);
  uprintf("NVMED: Firmware: %s\n", firmware);
  
  nvme_sqe_t n_cmd = {0};
    
  n_cmd.cdw0 = 0x06;
  n_cmd.nsid = 1;
  
  uint64_t n_cmd_prp1_phys;
  uint64_t n_cmd_prp1_virt = sys_dma_alloc_page(&n_cmd_prp1_phys);
  
  if (!n_cmd_prp1_virt) {
    uprintf("NVMED: Failed to allocate buffer for Identify Namespace command.\n");
    // TODO: cleanup
    sys_exit(1);
  }

  n_cmd.prp1 = n_cmd_prp1_phys;
  n_cmd.cdw10 = 0; // Identify Namespace
  
  if (!nvme_submit(&admin_q, &n_cmd, (void*)n_cmd_prp1_virt)) {
    uprintf("NVMED: Failed to submit Identify Namespace command.\n");
    // TODO: cleanup
    sys_exit(1);
  }
  
  nvme_cqe_t n_cqe;
  uint8_t* namespace;

  if (!nvme_poll(&admin_q, &n_cqe, &namespace)) {
    uprintf("NVMED: Failed to execute Identify Namespace command.\n");
    // TODO: cleanup
    sys_exit(1);
  }

  uint64_t nsze;
  uint64_t ncap;
  uint64_t nuse;

  umemcpy(&nsze, namespace + 0, 8);
  umemcpy(&ncap, namespace + 8, 8);
  umemcpy(&nuse, namespace + 16, 8);

  ns.nsid = 1;

  uint8_t nlbaf = namespace[25] + 1;
  uint8_t flbas = namespace[26] & 0xF;

  uint8_t lbads = namespace[128 + flbas * 4 + 2];

  uint64_t block_size = 1ULL << lbads;
  uint64_t capacity = ncap * block_size;
  
  ns.block_count = nsze;
  ns.block_size = block_size;

  uprintf("NVMED: Namespace size: %d blocks\n", nsze);
  uprintf("NVMED: Namespace capacity: %d blocks\n", ncap);
  uprintf("NVMED: Namespace utilization: %d blocks\n", nuse);
  uprintf("NVMED: LBA formats: %d\n", nlbaf);
  uprintf("NVMED: Active LBA format: %d\n", flbas);
  uprintf("NVMED: Block size: %d bytes\n", block_size);
  uprintf("NVMED: Total capacity: %d bytes\n", capacity);
  
  nvme_sqe_t sf_cmd = {0};
  
  sf_cmd.cdw0 = 0x09;
  sf_cmd.cdw10 = 0x07;
  sf_cmd.cdw11 = 0;

  if (!nvme_submit(&admin_q, &sf_cmd, NULL)) {
    uprintf("NVMED: Failed to submit Set Features command.\n");
    // TODO: cleanup
    sys_exit(1);
  }

  nvme_cqe_t sf_cqe;
  uint8_t* sf_buf; // NULL

  if (!nvme_poll(&admin_q, &sf_cqe, &sf_buf)) {
    uprintf("NVMED: Failed to execute Set Features command.\n");
    // TODO: cleanup
    sys_exit(1);
  }

  uprintf("NVMED: Allocated SQs: %d\n", (sf_cqe.command_specific & 0xFFFF) + 1);
  uprintf("NVMED: Allocated CQs: %d\n", (sf_cqe.command_specific >> 16) + 1);

  umemset(&io_q, 0, sizeof(nvme_queue_t));
  
  io_q.qid = 1;
  io_q.size = 64;
  io_q.cq_phase = 1;

  io_q.sq = (nvme_sqe_t*)sys_dma_alloc_page(&io_q.sq_phys);

  if (!io_q.sq) {
    uprintf("NVMED: Failed to allocate I/O Submission Queue.\n");
    // TODO: cleanup
    sys_exit(1);
  }

  io_q.cq = (nvme_cqe_t*)sys_dma_alloc_page(&io_q.cq_phys);

  if (!io_q.cq) {
    uprintf("NVMED: Failed to allocate I/O Completition Queue.\n");
    // TODO: cleanup
    sys_exit(1);
  }

  umemset(io_q.sq, 0, 0x1000);
  umemset(io_q.cq, 0, 0x1000);

  nvme_sqe_t icq_cmd = {0};
  
  icq_cmd.cdw0 = 0x05;
  icq_cmd.prp1 = io_q.cq_phys;
  icq_cmd.cdw10 = io_q.qid | ((uint32_t)(io_q.size - 1) << 16);
  icq_cmd.cdw11 = 1;
  
  if (!nvme_submit(&admin_q, &icq_cmd, io_q.cq)) {
    uprintf("Failed to submit Create I/O Completition Queue command.\n");
    // TODO: cleanup
    sys_exit(1);
  }
  
  nvme_cqe_t icq_cqe;
  uint8_t *icq_buffer;

  if (!nvme_poll(&admin_q, &icq_cqe, &icq_buffer)) {
    uprintf("NVMED: Failed to execute Create I/O Completition Queue command.\n");
    // TODO: cleanup
    sys_exit(1);
  }

  uprintf("NVMED: Created I/O Completition Queue.\n");
   
  nvme_sqe_t isq_cmd = {0};
  
  isq_cmd.cdw0 = 0x01;
  isq_cmd.prp1 = io_q.sq_phys;
  isq_cmd.cdw10 = io_q.qid | ((uint32_t)(io_q.size - 1) << 16);
  isq_cmd.cdw11 = 1 | ((uint32_t)io_q.qid << 16);
  
  if (!nvme_submit(&admin_q, &isq_cmd, io_q.sq)) {
    uprintf("Failed to submit Create I/O Submission Queue command.\n");
    // TODO: cleanup
    sys_exit(1);
  }
  
  nvme_cqe_t isq_cqe;
  uint8_t *isq_buffer;

  if (!nvme_poll(&admin_q, &isq_cqe, &isq_buffer)) {
    uprintf("NVMED: Failed to execute Create I/O Submission Queue command.\n");
    // TODO: cleanup
    sys_exit(1);
  }

  uprintf("NVMED: Created I/O Submission Queue.\n");
 
  io_q.sq_doorbell = NVME_REG_DBS + (2 * io_q.qid) * db_stride;
  io_q.cq_doorbell = NVME_REG_DBS + (2 * io_q.qid + 1) * db_stride;
  
  void* buf = malloc(ns.block_size);

  if (!buf) {
    uprintf("NVMED: Failed to allocate buffer for block read.\n");
    // TODO: cleanup
    sys_exit(1);
  }

  if (!nvme_block_read(buf, 0)) {
    uprintf("NVMED: Failed to read first block.\n");
    // TODO: cleanup
    sys_exit(1);
  }

  uprintf("NVMED: First 8 bytes of first block: %d\n", *(uint64_t*)buf);
  
  umemcpy(buf, "Hello", 6);

  if (!nvme_block_write(buf, 1)) {
    uprintf("NVMED: Failed to write at LBA:1.\n");
    // TODO: cleanup
    sys_exit(1);
  }

  if (!nvme_block_read(buf, 1)) {
    uprintf("NVMED: Failed to read at LBA:1.\n");
    // TODO: cleanup
    sys_exit(1);
  }

  uprintf("NVMED: Data of block at LBA:1: %s\n", (char*)buf);
  uprintf("NVMED: Started accepting IPC requests.\n");
  
  ipc_nvmed_query_t query = {0};
  uint64_t sender = 0;

  while (true) {
    int64_t read = sys_ipc_poll(&query, sizeof(ipc_nvmed_query_t), &sender);

    if (read != sizeof(ipc_nvmed_query_t)) {
      continue;
    }

    switch (query.func) {
      case READ_BLOCK:
        ipc_read_block(query.buffer, query.lba, sender);
        break;

      case WRITE_BLOCK:
        ipc_write_block(query.buffer, query.lba, sender);
        break;
      
      case GET_BLOCK_SIZE:
        ipc_get_block_size(sender);
        break;

      default:
        break; 
    }
  }

  sys_exit(0);
}
