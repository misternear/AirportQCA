//
//  QCACopyEngine.hpp
//  AirportQCA - Qualcomm Atheros QCA9377 Native macOS Driver
//
//  Copy Engine (CE) DMA ring management for QCA9377.
//

#ifndef _QCA_COPY_ENGINE_HPP_
#define _QCA_COPY_ENGINE_HPP_

#include "../include/qca_compat.h"
#include "../include/qca_hw.h"
#include "../include/qca_regs.h"

#include <IOKit/IOBufferMemoryDescriptor.h>

class QCAPCIDevice;

struct CEPipeConfig {
    u32 pipeNum;
    u32 srcEntries;
    u32 destEntries;
    u32 maxBufSize;
};

class QCACopyEngine {
public:
    QCACopyEngine(QCAPCIDevice *pci);
    ~QCACopyEngine();

    bool initPipes();
    void startPipes();
    void quiescePipes();
    void stopPipes();

    /* Buffer Send / Receive over CE */
    int send(u32 pipeId, void *buf, u32 len, u16 flags = CE_DESC_META_DATA_BMI);
    int recv(u32 pipeId, void *buf, u32 *len);

    /* Diagnostic window (CE7): move data between the host and the
       target's address space before the operational firmware runs.
       ath10k_pci_diag_read_mem / ath10k_pci_diag_write_mem. */
    int diagReadMem(u32 targetAddr, void *buf, u32 len);
    int diagWriteMem(u32 targetAddr, const void *buf, u32 len);

private:
    struct CEPipe {
        u32 pipeId;
        u32 baseOffset;
        u32 srcEntries;
        u32 destEntries;
        u32 maxBufSize;

        IOBufferMemoryDescriptor *srcRingMem;
        IOBufferMemoryDescriptor *dstRingMem;
        IOBufferMemoryDescriptor *dstBufferMem;
        IODMACommand *srcRingCmd;
        IODMACommand *dstRingCmd;
        IODMACommand *dstBufferCmd;

        struct ce_desc *srcRing;
        struct ce_desc *dstRing;
        UInt8 *dstBuffer;

        dma_addr_t srcRingPhys;
        dma_addr_t dstRingPhys;
        dma_addr_t dstBufferPhys;

        /* Buffer of the transfer that is still in flight. ath10k keeps
           the request buffer mapped until the BMI response has arrived;
           the buffer is released when the next transfer is posted. */
        IOBufferMemoryDescriptor *pendingDma;
        IODMACommand *pendingDmaCmd;

        u32 srcWrIdx;
        u32 srcRdIdx;
        u32 dstWrIdx;
        u32 dstRdIdx;
    };

    QCAPCIDevice *fPci;
    CEPipe fPipes[CE_COUNT];

    void releasePending(CEPipe &pipe);

    /* Diagnostic window helpers (CE7). */
    int diagSendRaw(u32 addr, u32 len, u32 flags);
    int diagPostDest(u32 addr);
    int diagWaitRecv(u32 len);
};

#endif /* _QCA_COPY_ENGINE_HPP_ */
