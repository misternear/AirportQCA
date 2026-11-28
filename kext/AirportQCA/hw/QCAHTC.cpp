//
// QCAHTC.cpp - HTC control and endpoint transport for QCA9377.
//
#include "QCAHTC.hpp"
#include "QCAPCIDevice.hpp"
#include "QCACopyEngine.hpp"

static const u16 HTC_MSG_READY = 1;
static const u16 HTC_MSG_CONNECT_SERVICE = 2;
static const u16 HTC_MSG_CONNECT_SERVICE_RESP = 3;
static const u16 HTC_MSG_SETUP_COMPLETE_EX = 5;
static const u16 HTC_CONN_DISABLE_CREDIT_FLOW = 1U << 3;
static const u16 HTC_CONN_RECV_ALLOC_1_4 = 0U << 8;

struct __attribute__((packed)) htc_control_header { __le16 messageId; };
struct __attribute__((packed)) htc_ready_message {
    __le16 credits;
    __le16 creditSize;
    u8 maxEndpoints;
    u8 pad;
};
struct __attribute__((packed)) htc_connect_request {
    __le16 serviceId;
    __le16 flags;
    u8 pad[2];
};
struct __attribute__((packed)) htc_connect_response {
    __le16 serviceId;
    u8 status;
    u8 endpoint;
    __le16 maxMessageSize;
};
struct __attribute__((packed)) htc_setup_complete_extended {
    u8 pad[2];
    __le32 flags;
    u8 maxMessagesPerBundle;
    u8 reserved[3];
};

QCAHTC::QCAHTC(QCAPCIDevice *pci)
    : fPci(pci), fCreditSize(0), fTotalCredits(0),
      fTxScratch(static_cast<u8 *>(IOMalloc(HTC_FRAME_MAX))),
      fRxScratch(static_cast<u8 *>(IOMalloc(HTC_FRAME_MAX)))
{
    memset(fCredits, 0, sizeof(fCredits));
    memset(fConnected, 0, sizeof(fConnected));
    memset(fService, 0, sizeof(fService));
    memset(fMaxMessage, 0, sizeof(fMaxMessage));
    memset(fPipeOut, 0, sizeof(fPipeOut));
    memset(fPipeIn, 0, sizeof(fPipeIn));
    memset(fSequence, 0, sizeof(fSequence));
    memset(fPendingCount, 0, sizeof(fPendingCount));
    for (u32 i = 0; i < ATH10K_HTC_EP_COUNT; ++i) {
        fPending[i] = static_cast<PendingFrame *>(IOMalloc(sizeof(PendingFrame) * HTC_PENDING_SLOTS));
        if (fPending[i]) memset(fPending[i], 0, sizeof(PendingFrame) * HTC_PENDING_SLOTS);
    }
}

QCAHTC::~QCAHTC()
{
    for (u32 i = 0; i < ATH10K_HTC_EP_COUNT; ++i) {
        if (fPending[i]) {
            IOFree(fPending[i], sizeof(PendingFrame) * HTC_PENDING_SLOTS);
            fPending[i] = nullptr;
        }
    }
    if (fTxScratch) {
        IOFree(fTxScratch, HTC_FRAME_MAX);
        fTxScratch = nullptr;
    }
    if (fRxScratch) {
        IOFree(fRxScratch, HTC_FRAME_MAX);
        fRxScratch = nullptr;
    }
}

void QCAHTC::reset()
{
    memset(fCredits, 0, sizeof(fCredits));
    memset(fConnected, 0, sizeof(fConnected));
    memset(fService, 0, sizeof(fService));
    memset(fMaxMessage, 0, sizeof(fMaxMessage));
    memset(fPipeOut, 0, sizeof(fPipeOut));
    memset(fPipeIn, 0, sizeof(fPipeIn));
    memset(fSequence, 0, sizeof(fSequence));
    memset(fPendingCount, 0, sizeof(fPendingCount));
    for (u32 i = 0; i < ATH10K_HTC_EP_COUNT; ++i) {
        if (fPending[i]) memset(fPending[i], 0, sizeof(PendingFrame) * HTC_PENDING_SLOTS);
    }
    fCreditSize = 0;
    fTotalCredits = 0;
}

bool QCAHTC::init()
{
    reset();
    QCACopyEngine *ce = fPci->getCopyEngine();
    if (!ce) return false;
    u8 frame[256];
    u32 length = sizeof(frame);
    int retry = 3000;
    while (retry-- > 0 && ce->recv(1, frame, &length) != 0) {
        length = sizeof(frame);
        qca_mdelay(1);
    }
    if (retry <= 0 || length < sizeof(struct ath10k_htc_hdr) + sizeof(htc_control_header) + sizeof(htc_ready_message)) {
        qca_err("Timed out waiting for HTC_READY");
        return false;
    }
    struct ath10k_htc_hdr *transport = (struct ath10k_htc_hdr *)frame;
    struct htc_control_header *control = (struct htc_control_header *)(frame + sizeof(*transport));
    struct htc_ready_message *ready = (struct htc_ready_message *)(control + 1);
    if (transport->eid != ATH10K_HTC_EP_0 || le16_to_cpu(control->messageId) != HTC_MSG_READY) {
        qca_err("Invalid HTC_READY message");
        return false;
    }
    fCreditSize = le16_to_cpu(ready->creditSize);
    fTotalCredits = le16_to_cpu(ready->credits);
    fPci->setDiagProp("QCAHtcCreds", fTotalCredits);
    fPci->setDiagProp("QCAHtcCredSz", fCreditSize);
    if (!fCreditSize || !fTotalCredits || ready->maxEndpoints > ATH10K_HTC_EP_COUNT) {
        qca_err("Invalid HTC_READY resources");
        return false;
    }
    fConnected[ATH10K_HTC_EP_0] = true;
    fMaxMessage[ATH10K_HTC_EP_0] = 256;
    fPipeOut[ATH10K_HTC_EP_0] = 0;
    fPipeIn[ATH10K_HTC_EP_0] = 1;
    qca_info("HTC_READY: credits %u, credit size %u, endpoints %u",
             fTotalCredits, fCreditSize, ready->maxEndpoints);
    return true;
}

bool QCAHTC::connectService(u8 requestedEndpoint, u16 serviceId)
{
    if (requestedEndpoint == ATH10K_HTC_EP_0 || requestedEndpoint >= ATH10K_HTC_EP_COUNT ||
        fConnected[requestedEndpoint]) return false;
    QCACopyEngine *ce = fPci->getCopyEngine();
    if (!ce) return false;

    u8 request[sizeof(struct ath10k_htc_hdr) + sizeof(htc_control_header) + sizeof(htc_connect_request)] = {};
    struct ath10k_htc_hdr *transport = (struct ath10k_htc_hdr *)request;
    struct htc_control_header *control = (struct htc_control_header *)(request + sizeof(*transport));
    struct htc_connect_request *body = (struct htc_connect_request *)(control + 1);
    transport->eid = ATH10K_HTC_EP_0;
    transport->len = cpu_to_le16(sizeof(*control) + sizeof(*body));
    transport->control1 = fSequence[ATH10K_HTC_EP_0]++;
    control->messageId = cpu_to_le16(HTC_MSG_CONNECT_SERVICE);
    body->serviceId = cpu_to_le16(serviceId);
    const u16 wmiRecvAlloc = (u16)(((fTotalCredits && fTotalCredits <= 255) ? fTotalCredits : 32) << 8);
    body->flags = cpu_to_le16(serviceId == ATH10K_SERVICE_WMI_CONTROL
        ? wmiRecvAlloc
        : HTC_CONN_DISABLE_CREDIT_FLOW);
    if (ce->send(0, request, sizeof(request), 0) != 0) return false;

    u8 response[256];
    u32 responseLength = sizeof(response);
    int retry = 3000;
    while (retry-- > 0 && ce->recv(1, response, &responseLength) != 0) {
        responseLength = sizeof(response);
        qca_mdelay(1);
    }
    if (retry <= 0 || responseLength < sizeof(struct ath10k_htc_hdr) + sizeof(htc_control_header) + sizeof(htc_connect_response))
        return false;
    struct ath10k_htc_hdr *rh = (struct ath10k_htc_hdr *)response;
    struct htc_control_header *rc = (struct htc_control_header *)(response + sizeof(*rh));
    struct htc_connect_response *rb = (struct htc_connect_response *)(rc + 1);
    if (rh->eid != ATH10K_HTC_EP_0 || le16_to_cpu(rc->messageId) != HTC_MSG_CONNECT_SERVICE_RESP ||
        le16_to_cpu(rb->serviceId) != serviceId || rb->status != 0 || rb->endpoint != requestedEndpoint ||
        !le16_to_cpu(rb->maxMessageSize)) {
        qca_err("HTC service 0x%04x connect failed (eid %u status %u)", serviceId, rb->endpoint, rb->status);
        return false;
    }
    fConnected[requestedEndpoint] = true;
    fService[requestedEndpoint] = serviceId;
    fMaxMessage[requestedEndpoint] = le16_to_cpu(rb->maxMessageSize);
    if (serviceId == ATH10K_SERVICE_WMI_CONTROL)
        fPci->setDiagProp("QCAHtcWmiMax", fMaxMessage[requestedEndpoint]);
    else if (serviceId == ATH10K_SERVICE_HTT_DATA)
        fPci->setDiagProp("QCAHtcHttMax", fMaxMessage[requestedEndpoint]);

    /* The Copy Engine pipes of a service are not a host-side constant:
       they come from the same service-to-pipe table that the host
       downloads to the target in the early configuration, so the two
       sides always agree (ath10k_hif_map_service_to_pipe). */
    u8 ulPipe = 0, dlPipe = 0;
    if (!fPci->mapServiceToPipe(serviceId, &ulPipe, &dlPipe)) {
        qca_err("Unsupported HTC service 0x%04x", serviceId);
        fConnected[requestedEndpoint] = false;
        return false;
    }
    fPipeOut[requestedEndpoint] = ulPipe;
    fPipeIn[requestedEndpoint] = dlPipe;
    fCredits[requestedEndpoint] = fTotalCredits ? fTotalCredits : 32;
    qca_info("HTC service 0x%04x connected at endpoint %u (ul ce%u dl ce%u)",
             serviceId, requestedEndpoint, ulPipe, dlPipe);
    return true;
}

bool QCAHTC::start()
{
    u8 request[sizeof(struct ath10k_htc_hdr) + sizeof(htc_control_header) + sizeof(htc_setup_complete_extended)] = {};
    struct ath10k_htc_hdr *transport = (struct ath10k_htc_hdr *)request;
    struct htc_control_header *control = (struct htc_control_header *)(request + sizeof(*transport));
    transport->eid = ATH10K_HTC_EP_0;
    transport->control1 = fSequence[ATH10K_HTC_EP_0]++;
    control->messageId = cpu_to_le16(HTC_MSG_SETUP_COMPLETE_EX);
    transport->len = cpu_to_le16(sizeof(*control) + sizeof(struct htc_setup_complete_extended));
    struct htc_setup_complete_extended *extended = (struct htc_setup_complete_extended *)(control + 1);
    extended->flags = 0;
    extended->maxMessagesPerBundle = 0;
    QCACopyEngine *ce = fPci->getCopyEngine();
    return ce && ce->send(0, request, sizeof(request), 0) == 0;
}

int QCAHTC::send(u8 epId, void *buf, u32 len)
{
    if (epId >= ATH10K_HTC_EP_COUNT || !fConnected[epId] || !buf ||
        len > fMaxMessage[epId] || !fTxScratch) return -1;
    if (len + sizeof(struct ath10k_htc_hdr) > HTC_FRAME_MAX) return -1;
    struct ath10k_htc_hdr *header = (struct ath10k_htc_hdr *)fTxScratch;
    memset(header, 0, sizeof(*header));
    header->eid = epId;
    header->flags = (epId == ATH10K_HTC_EP_1) ? ATH10K_HTC_FLAG_NEED_CREDIT_UPDATE : 0;
    header->len = cpu_to_le16(len);
    header->control1 = fSequence[epId]++;
    memcpy(fTxScratch + sizeof(*header), buf, len);
    QCACopyEngine *ce = fPci->getCopyEngine();
    return ce ? ce->send(fPipeOut[epId], fTxScratch, len + sizeof(*header), (u16)(epId << 2)) : -1;
}

/* Queue a frame that arrived on an endpoint's Copy Engine but carries
   the endpoint id of a different endpoint. */
bool QCAHTC::queuePending(u8 eid, const u8 *frame, u32 frameLength)
{
    if (eid >= ATH10K_HTC_EP_COUNT || !fPending[eid]) return false;
    if (fPendingCount[eid] >= HTC_PENDING_SLOTS) return false;

    const struct ath10k_htc_hdr *header = (const struct ath10k_htc_hdr *)frame;
    if (frameLength < sizeof(*header)) return false;
    u32 payloadLength = le16_to_cpu(header->len);
    if (payloadLength > frameLength - sizeof(*header)) return false;
    u32 trailer = (header->flags & 0x02U) ? header->control0 : 0;
    if (trailer > payloadLength) return false;
    payloadLength -= trailer;
    if (payloadLength > HTC_FRAME_MAX - sizeof(*header)) return false;

    PendingFrame &slot = fPending[eid][fPendingCount[eid]];
    memcpy(slot.data, frame + sizeof(*header), payloadLength);
    slot.len = (u16)payloadLength;
    fPendingCount[eid]++;
    return true;
}

/* Hand a queued frame to its endpoint. */
bool QCAHTC::takePending(u8 eid, void *buf, u32 *len)
{
    if (eid >= ATH10K_HTC_EP_COUNT || !fPending[eid] || fPendingCount[eid] == 0) return false;

    PendingFrame &slot = fPending[eid][0];
    if (slot.len > *len) return false;

    memcpy(buf, slot.data, slot.len);
    *len = slot.len;

    for (u8 i = 1; i < fPendingCount[eid]; i++)
        fPending[eid][i - 1] = fPending[eid][i];
    fPendingCount[eid]--;
    return true;
}

int QCAHTC::recv(u8 epId, void *buf, u32 *len)
{
    if (epId >= ATH10K_HTC_EP_COUNT || !fConnected[epId] || !buf || !len || !fRxScratch) return -1;

    /* A frame that was already received for this endpoint. */
    if (takePending(epId, buf, len)) return 0;

    QCACopyEngine *ce = fPci->getCopyEngine();
    if (!ce) return -1;

    /* Several endpoints can share one Copy Engine (on the QCA6174
       family the HTT data and the HTC control endpoint share CE1), so
       a frame for another endpoint is queued for its owner instead of
       being dropped. */
    for (int attempt = 0; attempt < 32; ++attempt) {
        u32 frameLength = HTC_FRAME_MAX;
        if (ce->recv(fPipeIn[epId], fRxScratch, &frameLength) != 0) return -1;
        if (frameLength < sizeof(struct ath10k_htc_hdr)) return -1;

        struct ath10k_htc_hdr *header = (struct ath10k_htc_hdr *)fRxScratch;
        if (header->eid == epId) {
            u32 payloadLength = le16_to_cpu(header->len);
            if (payloadLength > frameLength - sizeof(*header)) return -1;
            u32 trailer = (header->flags & 0x02U) ? header->control0 : 0;
            if (trailer > payloadLength) return -1;
            payloadLength -= trailer;
            if (payloadLength > *len) return -1;
            memcpy(buf, fRxScratch + sizeof(*header), payloadLength);
            *len = payloadLength;
            return 0;
        }
        if (header->eid == ATH10K_HTC_EP_0) {
            continue; /* unsolicited HTC control/credit update after startup */
        }

        if (!queuePending(header->eid, fRxScratch, frameLength)) return -1;
    }
    return -1;
}
