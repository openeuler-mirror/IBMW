/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 IB-Robot Group & openEuler Embedded SIG & openharmony-robot sig_RoboFrame. */
/* See the QDMA component's COPYING file for license terms and warranty disclaimer. */

#ifndef QDMA_NPU_H
#define QDMA_NPU_H
struct xlnx_pci_dev;
struct pci_dev;
struct qdma_npu_device;
#ifdef QDMA_NPU_ENABLED
int qdma_npu_register(struct xlnx_pci_dev* xpdev);
void qdma_npu_remove(struct xlnx_pci_dev* xpdev);
void qdma_npu_offline(struct xlnx_pci_dev* xpdev);
void qdma_npu_finish_offline(struct xlnx_pci_dev* xpdev);
int qdma_npu_config_lock(struct xlnx_pci_dev* xpdev);
void qdma_npu_config_unlock(struct xlnx_pci_dev* xpdev);
int qdma_npu_faulted(struct xlnx_pci_dev* xpdev);
int qdma_npu_probe_check(struct pci_dev* pdev);
#else
static inline int qdma_npu_register(struct xlnx_pci_dev* xpdev)
{
    return 0;
}
static inline void qdma_npu_remove(struct xlnx_pci_dev* xpdev) {}
static inline void qdma_npu_offline(struct xlnx_pci_dev* xpdev) {}
static inline void qdma_npu_finish_offline(struct xlnx_pci_dev* xpdev) {}
static inline int qdma_npu_config_lock(struct xlnx_pci_dev* xpdev)
{
    return 0;
}
static inline void qdma_npu_config_unlock(struct xlnx_pci_dev* xpdev) {}
static inline int qdma_npu_faulted(struct xlnx_pci_dev* xpdev)
{
    return 0;
}
static inline int qdma_npu_probe_check(struct pci_dev* pdev)
{
    return 0;
}
#endif
#endif
