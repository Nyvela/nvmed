#include <nyvela/user/syslib.h>
#include <npcid/query.h>
#include <nyvd/query.h>

#include "../include/queue.h"

void nvme_write32(volatile void* base, uint32_t offset, uint32_t value) {
  *(volatile uint32_t*)((uintptr_t)base + offset) = value; 
}

uint32_t nvme_read32(volatile void* base, uint32_t offset) {
  return *(volatile uint32_t*)((uintptr_t)base + offset);
}


void nvme_write64(volatile void* base, uint32_t offset, uint64_t value) {
  *(volatile uint64_t*)((uintptr_t)base + offset) = value; 
}

uint64_t nvme_read64(volatile void* base, uint32_t offset) {
  return *(volatile uint64_t*)((uintptr_t)base + offset);
}

uint64_t nvme_submit(nvme_queue_t *queue, const nvme_sqe_t* cmd) {
  umemcpy(&queue->sq[queue->sq_tail], cmd, sizeof(*cmd));

  queue->sq_tail = (queue->sq_tail + 1) % NVME_ADMIN_QUEUE_SIZE;
  
  nvme_write32((void*)USER_MMIO_MIN, NVME_REG_DBS, queue->sq_tail);
}

uint8_t* nvme_poll(nvme_queue_t *queue) {
  volatile nvme_cqe_t *cqe = &queue->cq[queue->cq_head];
  
  while ((cqe->status & 1u) != queue->cq_phase) {
    __asm__ volatile ("pause");
  }

  uint16_t status = cqe->status >> 1;

  if (status != 0) {
    // TODO: cleanup
    return NULL;
  }

  queue->sq_head = cqe->sq_head;
  queue->cq_head++;

  if (queue->cq_head == NVME_ADMIN_QUEUE_SIZE) {
    queue->cq_head = 0;
    queue->cq_phase ^= 1;
  }

  uint64_t cap = nvme_read64((void*)USER_MMIO_MIN, NVME_REG_CAP);
  uint32_t dstrd = (cap >> 32) & 0xF;
  uint32_t db_stride = 4u << dstrd;

  nvme_write32((void*)USER_MMIO_MIN, NVME_REG_DBS + db_stride, queue->cq_head);
 
  return (uint8_t*)queue->pending[cqe->cmdid].buffer_virt;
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

void _start(void) {
  uint64_t npcid_tid = 0;

  ipc_nyvd_query_t npcid_tid_q = (ipc_nyvd_query_t){
    .func = GET_TID
  };
  
  npcid_tid_q.path[0] = '\0';
  umemcpy(npcid_tid_q.path, "/bin/npcid", sizeof("/bin/npcid"));

  sys_ipc_send(1, &npcid_tid_q, sizeof(ipc_nyvd_query_t));
  
  while (true) {
    int64_t read = sys_ipc_poll(&npcid_tid, sizeof(uint64_t), NULL);

    if (read < sizeof(uint64_t)) {
      continue;
    }

    break;
  }

  ipc_npcid_query_t nvme_query = (ipc_npcid_query_t){
    .func = NPCID_GET_DEVICE,
    .args = { 
      .dev_query = (npcid_dev_query_t){
        .base_class = 0x1, .sub_class = 0x8, .prog_if = 0x2
      }
    }
  };

  sys_ipc_send(npcid_tid, &nvme_query, sizeof(ipc_npcid_query_t));
  
  pci_device_t dev; 

  while (true) {
    int64_t read = sys_ipc_poll(&dev, sizeof(pci_device_t), NULL);

    if (read < sizeof(pci_device_t)) {
      continue;
    }

    break;
  }

  if (dev.base_class != 0x1 || dev.sub_class != 0x8 || dev.prog_if != 0x2) {
    char buf[] = "\nNVMED: Invalid device.\n";
    sys_write(1, buf, sizeof(buf));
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

  sys_ipc_send(npcid_tid, &bar_query, sizeof(ipc_npcid_query_t));

  uint64_t bar_addr;

  while (true) {
    int64_t read = sys_ipc_poll(&bar_addr, sizeof(uint64_t), NULL);

    if (read < sizeof(uint64_t)) {
      continue;
    }

    break;
  }

  if (!bar_addr) {
    char buf[] = "\nNVMED: Invalid BAR address.\n";
    sys_write(1, buf, sizeof(buf) - 1);
    sys_exit(1);
  }

  if (!sys_map_mmio(USER_MMIO_MIN, bar_addr, 0x4)) {
    char buf[] = "\nNVMED: Failed to map BAR.\n";
    sys_write(1, buf, sizeof(buf) - 1);
    sys_exit(1);
  }

  volatile uint32_t *vs_reg = (volatile uint32_t*)(USER_MMIO_MIN + NVME_REG_VS);

  char ver[32];

  uint64_t converted = uitoa(*vs_reg, ver, 32);
  
  char ver_msg[] = "NVMED: NVMe Controller Version: ";
  sys_write(1, ver_msg, sizeof(ver_msg) - 1);
  sys_write(1, ver, converted);
  sys_write(1, "\n", 1);

  volatile uint32_t *cc_reg = (volatile uint32_t*)(USER_MMIO_MIN + NVME_REG_CC);
  *cc_reg &= ~1u;

  volatile uint32_t *csts_reg = (volatile uint32_t*)(USER_MMIO_MIN + NVME_REG_CSTS);

  while (*csts_reg & 1u) {
    __asm__ volatile ("pause");
  }

  char disabled_msg[] = "NVMED: disabled controller.\n";
  sys_write(1, disabled_msg, sizeof(disabled_msg) - 1);
  
  nvme_queue_t admin_q = {0};
  umemset(admin_q.pending, 0, NVME_ADMIN_QUEUE_SIZE * sizeof(nvme_cmd_ctx_t));
  admin_q.cq_phase = 1;

  // TODO: 1 page / queue is overkill, but I am too lazy to add dma_alloc for now
  admin_q.sq = (nvme_sqe_t*)sys_dma_alloc_page(&admin_q.sq_phys);

  if (!admin_q.sq) {
    char msg[] = "NVMED: Failed to allocate submission queue.\n";
    sys_write(1, msg, sizeof(msg) - 1);
    // TODO: cleanup
    sys_exit(1);
  }

  umemset(admin_q.sq, 0, 0x1000);
  
  admin_q.cq = (nvme_cqe_t*)sys_dma_alloc_page(&admin_q.cq_phys);
  
  if (!admin_q.cq) {
    char msg[] = "NVMED: Failed to allocate completition queue.\n";
    sys_write(1, msg, sizeof(msg) - 1);
    // TODO: cleanup
    sys_exit(1);
  }

  umemset(admin_q.cq, 0, 0x1000);

  char alloc_msg[] = "NVMED: allocated CQ/SQ.\n";
  sys_write(1, alloc_msg, sizeof(alloc_msg) - 1);
  
  uint32_t aqa = (NVME_ADMIN_QUEUE_SIZE - 1) | ((NVME_ADMIN_QUEUE_SIZE - 1) << 16);
  nvme_write32((void*)USER_MMIO_MIN, NVME_REG_AQA, aqa);

  char aqa_set_msg[] = "NVMED: Configured AQA.\n";
  sys_write(1, aqa_set_msg, sizeof(aqa_set_msg) - 1);

  nvme_write64((void*)USER_MMIO_MIN, NVME_REG_ASQ, (uint64_t)admin_q.sq_phys);
  nvme_write64((void*)USER_MMIO_MIN, NVME_REG_ACQ, (uint64_t)admin_q.cq_phys);
  
  char asq_acq_msg[] = "NVMED: Configured ASQ/ACQ.\n";
  sys_write(1, asq_acq_msg, sizeof(asq_acq_msg) - 1);

  uint32_t cc = 0;

  cc |= 1u; // EN
  cc |= (6u << 16); // IOSQES
  cc |= (4u << 20); // IOCQES

  nvme_write32((void*)USER_MMIO_MIN, NVME_REG_CC, cc);

  while (!(*csts_reg & 1u)) {
    __asm__ volatile ("pause");
  }

  char cc_msg[] = "NVMED: Configured CC.\n";
  sys_write(1, cc_msg, sizeof(cc_msg) - 1);
  
  nvme_sqe_t cmd = {0};
  
  int32_t cid = nvme_alloc_cid(&admin_q);

  if (cid == -1) {
    char msg[] = "NVMED: Failed to allocate CID for Identify command.\n";
    sys_write(1, msg, sizeof(msg) - 1);
    // TODO: cleanup
    sys_exit(1);
  }

  cmd.cdw0 = 0x06 | ((uint32_t)cid << 16);
  cmd.nsid = 0;
 
  uint64_t cmd_prp1_phys;
  uint64_t cmd_prp1_virt = sys_dma_alloc_page(&cmd_prp1_phys);
  
  if (!cmd_prp1_virt) {
    char msg[] = "NVMED: Failed to allocate buffer for Identify command.\n";
    sys_write(1, msg, sizeof(msg) - 1);
    // TODO: cleanup
    sys_exit(1);
  }

  cmd.prp1 = cmd_prp1_phys;
  cmd.prp2 = 0;

  cmd.cdw10 = 1; // Identify Controller
  
  admin_q.pending[cid].buffer_virt = cmd_prp1_virt;
  admin_q.pending[cid].buffer_phys = cmd_prp1_phys;
  admin_q.pending[cid].sq_index = admin_q.sq_tail;
  admin_q.pending[cid].active = true;

  nvme_submit(&admin_q, &cmd);
   
  char db_msg[] = "NVMED: Rang doorbell...\n";
  sys_write(1, db_msg, sizeof(db_msg) - 1);

  uint8_t* identify = nvme_poll(&admin_q);

  if (!identify) {
    char msg[] = "NVMED: Failed to execute Identify command.\n";
    sys_write(1, msg, sizeof(msg) - 1);
    // TODO: cleanup
    sys_exit(1);
  }

  char serial[21] = {0};
  char model[41] = {0};
  char firmware[9] = {0};
  
  umemcpy(serial, identify + 4, 20);
  umemcpy(model, identify + 24, 40);
  umemcpy(firmware, identify + 64, 8);
  
  sys_write(1, "NVMED: Serial: ", 15);
  sys_write(1, serial, 20);
  sys_write(1, "\n", 1);

  sys_write(1, "NVMED: Model: ", 14);
  sys_write(1, model, 40);
  sys_write(1, "\n", 1);

  sys_write(1, "NVMED: Firmware: ", 17);
  sys_write(1, firmware, 8);
  sys_write(1, "\n", 1);

  nvme_sqe_t n_cmd = {0};
    
  int32_t n_cid = nvme_alloc_cid(&admin_q);

  if (n_cid == -1) {
    char msg[] = "NVMED: Failed to allocate CID for Identify Namespace command.\n";
    sys_write(1, msg, sizeof(msg) - 1);
    // TODO: cleanup
    sys_exit(1);
  }

  n_cmd.cdw0 = 0x06 | ((uint32_t)n_cid << 16);
  n_cmd.nsid = 1;
  
  uint64_t n_cmd_prp1_phys;
  uint64_t n_cmd_prp1_virt = sys_dma_alloc_page(&n_cmd_prp1_phys);
  
  if (!n_cmd_prp1_virt) {
    char msg[] = "NVMED: Failed to allocate buffer for Identify Namespace command.\n";
    sys_write(1, msg, sizeof(msg) - 1);
    // TODO: cleanup
    sys_exit(1);
  }

  n_cmd.prp1 = n_cmd_prp1_phys;
  n_cmd.cdw10 = 0; // Identify Namespace
  
  admin_q.pending[n_cid].buffer_virt = n_cmd_prp1_virt;
  admin_q.pending[n_cid].buffer_phys = n_cmd_prp1_phys;
  admin_q.pending[n_cid].sq_index = admin_q.sq_tail;
  admin_q.pending[n_cid].active = true;

  nvme_submit(&admin_q, &n_cmd);
  int8_t* namespace = nvme_poll(&admin_q);

  if (!namespace) {
    char msg[] = "NVMED: Failed to execute Identify Namespace command.\n";
    sys_write(1, msg, sizeof(msg) - 1);
    // TODO: cleanup
    sys_exit(1);
  }

  uint64_t nsze;
  uint64_t ncap;
  uint64_t nuse;

  umemcpy(&nsze, namespace + 0, 8);
  umemcpy(&ncap, namespace + 8, 8);
  umemcpy(&nuse, namespace + 16, 8);

  uint8_t nlbaf = namespace[25] + 1;
  uint8_t flbas = namespace[26] & 0xF;

  uint8_t lbads = namespace[128 + flbas * 4 + 2];

  uint64_t block_size = 1ULL << lbads;
  uint64_t capacity = ncap * block_size;

  char buf[32];
  uint64_t len;

  sys_write(1, "NVMED: Namespace size: ", 23);
  len = uitoa(nsze, buf, sizeof(buf));
  sys_write(1, buf, len);
  sys_write(1, " blocks\n", 8);

  sys_write(1, "NVMED: Namespace capacity: ", 27);
  len = uitoa(ncap, buf, sizeof(buf));
  sys_write(1, buf, len);
  sys_write(1, " blocks\n", 8);

  sys_write(1, "NVMED: Namespace utilization: ", 30);
  len = uitoa(nuse, buf, sizeof(buf));
  sys_write(1, buf, len);
  sys_write(1, " blocks\n", 8);

  sys_write(1, "NVMED: LBA formats: ", 20);
  len = uitoa(nlbaf, buf, sizeof(buf));
  sys_write(1, buf, len);
  sys_write(1, "\n", 1);

  sys_write(1, "NVMED: Active LBA format: ", 25);
  len = uitoa(flbas, buf, sizeof(buf));
  sys_write(1, buf, len);
  sys_write(1, "\n", 1);

  sys_write(1, "NVMED: Block size: ", 19);
  len = uitoa(block_size, buf, sizeof(buf));
  sys_write(1, buf, len);
  sys_write(1, " bytes\n", 7);

  sys_write(1, "NVMED: Total capacity: ", 23);
  len = uitoa(capacity, buf, sizeof(buf));
  sys_write(1, buf, len);
  sys_write(1, " bytes\n", 7);

  sys_exit(0);
}
