
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>

#include "fsl_lpspi.h"
#include "fsl_gpio.h"
#include "fsl_debug_console.h"

#include "FreeRTOS.h"
#include "task.h"

#include "tc6.h"
#include "tc6-regs.h"

static volatile bool serviceRequested = false;
static volatile bool readDone = false;
static volatile bool readSuccess = false;
static volatile uint32_t readValue = 0;
static volatile TC6_Error_t lastError = TC6Error_Succeeded;

/* Single TC6 instance (TC6_MAX_INSTANCES == 1), created by LAN8651_Probe()
 * and reused for Ethernet initialization. */
static TC6_t *s_tc6 = NULL;

/* Limit repeated error/event messages on the serial console. */
#define LAN8651_MAX_LOG_LINES   (10U)
static volatile uint32_t s_errorCount = 0U;
static volatile uint32_t s_eventCount = 0U;

/* NXP SPI6 -> Microchip TC6 */
bool TC6_CB_OnSpiTransaction(uint8_t instance,
                             uint8_t *tx,
                             uint8_t *rx,
                             uint16_t length,
                             void *tag)
{
    (void)tag;

    if (instance != 0U || tx == NULL ||
        rx == NULL || length == 0U)
    {
        return false;
    }

    lpspi_transfer_t transfer = {
        .txData = tx,
        .rxData = rx,
        .dataSize = length,
        .configFlags = kLPSPI_MasterPcs0|
                   kLPSPI_MasterPcsContinuous
    };

    status_t result =
        LPSPI_MasterTransferBlocking(LPSPI6, &transfer);

    TC6_SpiBufferDone(instance, result == kStatus_Success);
    return true;
}

void TC6_CB_OnNeedService(TC6_t *inst, void *tag)
{
    (void)inst;
    (void)tag;
    serviceRequested = true;
}

void TC6_CB_OnError(TC6_t *inst,
                    TC6_Error_t error,
                    void *tag)
{
    (void)inst;
    (void)tag;
    lastError = error;

    /* SPI is synchronous, so this runs in the LAN8651 task context. */
    if (s_errorCount++ < LAN8651_MAX_LOG_LINES)
    {
        PRINTF("TC6 error: %s\r\n", TC6_GetErrorStr(error));
    }
}

/* Receive callbacks are placeholders until Ethernet setup. */
void TC6_CB_OnRxEthernetSlice(TC6_t *inst,
                              const uint8_t *data,
                              uint16_t offset,
                              uint16_t length,
                              void *tag)
{
    (void)inst;
    (void)data;
    (void)offset;
    (void)length;
    (void)tag;
}

void TC6_CB_OnRxEthernetPacket(TC6_t *inst,
                               bool success,
                               uint16_t length,
                               uint64_t *timestamp,
                               void *tag)
{
    (void)inst;
    (void)success;
    (void)length;
    (void)timestamp;
    (void)tag;
}



/* Required by tc6-regs.c */
uint32_t TC6Regs_CB_GetTicksMs(void)
{
    return (uint32_t)(xTaskGetTickCount() *
                      portTICK_PERIOD_MS);
}

void TC6Regs_CB_OnEvent(TC6_t *inst,
                        TC6Regs_Event_t event,
                        void *tag)
{
    (void)inst;
    (void)tag;

    /* Status events decoded by tc6-regs.c from STATUS0/STATUS1. */
    if (s_eventCount++ < LAN8651_MAX_LOG_LINES)
    {
        PRINTF("LAN8651 event: %s\r\n", TC6Regs_GetEventStr(event));
    }
}

/* Register-read completion callback */
static void registerReadDone(TC6_t *inst,
                             bool success,
                             uint32_t address,
                             uint32_t value,
                             void *tag,
                             void *globalTag)
{
    (void)inst;
    (void)address;
    (void)tag;
    (void)globalTag;

    readValue = value;
    readSuccess = success;
    readDone = true;
}


/* Read one register and wait for its response */
static bool probeRegister(TC6_t *inst,
                          const char *name,
                          uint32_t address,
                          uint32_t *value)
{
    readDone = false;
    readSuccess = false;
    readValue = 0U;

    if (!TC6_ReadRegister(inst, address, false,
                          registerReadDone, NULL))
    {
        PRINTF("%s: Read could not be queued\r\n", name);
        return false;
    }

    /* No explicit kick needed: TC6_ReadRegister() calls TC6_CB_OnNeedService()
     * when the request is queued, which sets serviceRequested, so the loop
     * below services it even when IRQ_N is deasserted (high). */

    /* Service the TC6 driver until the read completes */
    for (uint32_t i = 0; i < 1000U && !readDone; i++)
    {
        bool irqHigh = GPIO_PinRead(GPIO5, 7U) != 0U;

        if (serviceRequested || !irqHigh)
        {
            serviceRequested = false;
            (void)TC6_Service(inst, irqHigh);
        }

        if (!readDone)
        {
            vTaskDelay(pdMS_TO_TICKS(1));
        }
    }

    if (!readDone || !readSuccess)
    {
        PRINTF("%s: Read failed or timed out\r\n", name);
        return false;
    }

    *value = readValue;
    return true;
}

/* DEVID (MMS10 0x94): MODEL in bits [19:4], REV in bits [3:0] */
#define LAN865X_REG_OA_ID       (0x00000000U)
#define LAN865X_REG_OA_PHYID    (0x00000001U)
#define LAN865X_REG_DEVID       (0x000A0094U)
#define LAN865X_DEVID_MODEL(v)  (((v) >> 4) & 0xFFFFU)
#define LAN865X_DEVID_REV(v)    ((v) & 0xFU)
#define LAN8651_MODEL           (0x8651U)

/* Unprotected ID reads. Must run before LAN8651_RunEthernetTest(): Ethernet
 * initialization enables control-transaction protection (CONFIG0.PROTE),
 * after which unprotected register accesses are no longer valid. */
bool LAN8651_Probe(void)
{
    TC6_t *inst = TC6_Init(NULL);

    if (inst == NULL)
    {
        PRINTF("LAN8651: TC6 initialization failed\r\n");
        return false;
    }

    s_tc6 = inst;

    uint32_t oaId = 0U;
    uint32_t phyId = 0U;
    uint32_t devId = 0U;

    bool okOaId  = probeRegister(inst, "OA_ID",    LAN865X_REG_OA_ID,    &oaId);
    bool okPhyId = probeRegister(inst, "OA_PHYID", LAN865X_REG_OA_PHYID, &phyId);
    bool okDevId = probeRegister(inst, "DEVID",    LAN865X_REG_DEVID,    &devId);

    bool identified = okOaId && okPhyId && okDevId &&
                      (LAN865X_DEVID_MODEL(devId) == LAN8651_MODEL);

    PRINTF("\r\nLAN8651 ID: OA_ID=0x%08X OA_PHYID=0x%08X DEVID=0x%08X\r\n",
           (unsigned int)oaId,
           (unsigned int)phyId,
           (unsigned int)devId);

    if (identified)
    {
        PRINTF("LAN8651 identified (model 0x%04X, rev %u)\r\n",
               (unsigned int)LAN865X_DEVID_MODEL(devId),
               (unsigned int)LAN865X_DEVID_REV(devId));
    }
    else
    {
        PRINTF("LAN8651 identification FAILED (last TC6 error: %d)\r\n",
               (int)lastError);
    }

    return identified;
}

/* ------------------------------------------------------------------------- */
/* Ethernet bring-up: raw frame transmit test (no lwIP)                      */
/* ------------------------------------------------------------------------- */

/* 10BASE-T1S mode for the first point-to-point test: CSMA/CD, PLCA off.
 * Node/burst parameters are ignored by TC6Regs_Init() while PLCA is off. */
#define LAN8651_PLCA_ENABLE         (false)
#define LAN8651_PLCA_NODE_ID        (0U)
#define LAN8651_PLCA_NODE_COUNT     (8U)
#define LAN8651_PLCA_BURST_COUNT    (0U)
#define LAN8651_PLCA_BURST_TIMER    (0x80U)

/* Store-and-forward: with SPI at 1 MHz (slower than the 10 Mbit/s line)
 * TX cut-through would underflow the MAC transmit buffer. */
#define LAN8651_PROMISCUOUS         (false)
#define LAN8651_TX_CUT_THROUGH      (false)
#define LAN8651_RX_CUT_THROUGH      (false)
#define LAN8651_ENABLE_TIMESTAMP    (false)

#define LAN8651_INIT_TIMEOUT_MS     (3000U)
#define LAN8651_TX_TIMEOUT_MS       (1000U)
#define LAN8651_TX_SETTLE_MS        (100U)

/* transmit 1000U to resend once per second
 * (only after the first frame was handed to the LAN8651 successfully). */
#ifndef LAN8651_TX_REPEAT_MS
#define LAN8651_TX_REPEAT_MS        (1000U)
#endif

/* Minimum Ethernet frame without FCS. The LAN8651 MAC appends the 4-byte
 * FCS, and the TC6 library does not pad frames, so pad to 60 here. */
#define ETH_MIN_FRAME_LEN           (60U)
#define ETH_HEADER_LEN              (14U)
#define ETH_TYPE_TEST               (0x88B5U) /* IEEE 802 local experimental */

static const uint8_t s_srcMac[6] = { 0x02U, 0xDAU, 0x0AU, 0x00U, 0x00U, 0x01U };
static const uint8_t s_dstMac[6] = { 0x9CU, 0x95U, 0x6EU, 0xB5U, 0x47U, 0x02U };
static const char    s_payload[] = "Testing Testing 123";

/* Must stay valid and unmodified until the TC6 TX callback has run. */
static uint8_t s_txFrame[ETH_MIN_FRAME_LEN];
static volatile bool s_txDone = false;

static uint32_t ticksMs(void)
{
    return (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
}

/* One TC6 service pass, following Microchip's noIP example: service while
 * IRQ_N is asserted or the stack requested it, and run tc6-regs timers. */
static void serviceTc6(TC6_t *inst)
{
    bool irqHigh = GPIO_PinRead(GPIO5, 7U) != 0U;

    if (serviceRequested || !irqHigh)
    {
        serviceRequested = false;
        if (!TC6_Service(inst, irqHigh))
        {
            /* Work still pending; service again on the next pass. */
            serviceRequested = true;
        }
    }

    TC6Regs_CheckTimers();
}

static void serviceForMs(TC6_t *inst, uint32_t durationMs)
{
    uint32_t start = ticksMs();

    while ((ticksMs() - start) < durationMs)
    {
        serviceTc6(inst);
        vTaskDelay(pdMS_TO_TICKS(1));
    }
}

static uint16_t buildTestFrame(uint8_t *frame)
{
    const size_t payloadLen = sizeof(s_payload) - 1U; /* without '\0' */

    (void)memset(frame, 0, ETH_MIN_FRAME_LEN);       /* zero padding */
    (void)memcpy(&frame[0], s_dstMac, sizeof(s_dstMac));
    (void)memcpy(&frame[6], s_srcMac, sizeof(s_srcMac));
    frame[12] = (uint8_t)(ETH_TYPE_TEST >> 8);
    frame[13] = (uint8_t)(ETH_TYPE_TEST & 0xFFU);
    (void)memcpy(&frame[ETH_HEADER_LEN], s_payload, payloadLen);

    return (uint16_t)ETH_MIN_FRAME_LEN;
}

/* Runs when the TC6 library has copied the whole frame into SPI chunks for
 * the LAN8651. It does not confirm transmission on the 10BASE-T1S line. */
static void onTxDone(TC6_t *inst,
                     const uint8_t *tx,
                     uint16_t length,
                     void *tag,
                     void *globalTag)
{
    (void)inst;
    (void)tx;
    (void)length;
    (void)tag;
    (void)globalTag;
    s_txDone = true;
}

static bool sendTestFrame(TC6_t *inst, uint16_t length, uint32_t seq)
{
    uint32_t errorsBefore = s_errorCount;
    uint32_t start;

    s_txDone = false;

    if (!TC6_SendRawEthernetPacket(inst, s_txFrame, length, 0U, onTxDone, NULL))
    {
        PRINTF("TX #%u: NOT queued (data path disabled or TX queue full)\r\n",
               (unsigned int)seq);
        return false;
    }

    PRINTF("TX #%u: queued (%u bytes + FCS)\r\n",
           (unsigned int)seq, (unsigned int)length);

    start = ticksMs();
    while (!s_txDone && ((ticksMs() - start) < LAN8651_TX_TIMEOUT_MS))
    {
        serviceTc6(inst);
        vTaskDelay(pdMS_TO_TICKS(1));
    }

    if (!s_txDone)
    {
        PRINTF("TX #%u: TIMEOUT, frame not handed to LAN8651 (last TC6 error: %s)\r\n",
               (unsigned int)seq, TC6_GetErrorStr(lastError));
        return false;
    }

    /* Keep servicing briefly so MAC TX status events (e.g. underflow) and
     * SPI errors are reported before declaring the attempt clean. */
    serviceForMs(inst, LAN8651_TX_SETTLE_MS);

    if (s_errorCount != errorsBefore)
    {
        PRINTF("TX #%u: handed to LAN8651, but TC6 reported errors (last: %s)\r\n",
               (unsigned int)seq, TC6_GetErrorStr(lastError));
        return false;
    }

    PRINTF("TX #%u: handed to LAN8651 over SPI, no TC6 errors\r\n",
           (unsigned int)seq);
    return true;
}

/* Initialize the LAN8651 for Ethernet and transmit the raw test frame.
 * Returns only on failure; after success it keeps servicing the LAN8651. */
void LAN8651_RunEthernetTest(void)
{
    TC6_t *inst = s_tc6;
    uint32_t start;
    uint16_t length;
    uint32_t seq = 1U;
    bool firstOk;

    if (inst == NULL)
    {
        PRINTF("ETH: no TC6 instance (probe not run)\r\n");
        return;
    }

    PRINTF("\r\nETH: initializing LAN8651 (CSMA/CD, PLCA %s)\r\n",
           LAN8651_PLCA_ENABLE ? "on" : "off");

    /* Synchronous register setup: soft reset, ID check, enables control
     * protection, MAC address, PLCA/collision detection, NETWORK_CONTROL. */
    if (!TC6Regs_Init(inst, NULL, s_srcMac,
                      LAN8651_PLCA_ENABLE,
                      LAN8651_PLCA_NODE_ID,
                      LAN8651_PLCA_NODE_COUNT,
                      LAN8651_PLCA_BURST_COUNT,
                      LAN8651_PLCA_BURST_TIMER,
                      LAN8651_PROMISCUOUS,
                      LAN8651_TX_CUT_THROUGH,
                      LAN8651_RX_CUT_THROUGH,
                      LAN8651_ENABLE_TIMESTAMP))
    {
        PRINTF("ETH: TC6Regs_Init FAILED (last TC6 error: %s)\r\n",
               TC6_GetErrorStr(lastError));
        return;
    }

    /* Init completes asynchronously when the final NETWORK_CONTROL write is
     * acknowledged (this also enables the TC6 data path). */
    start = ticksMs();
    while (!TC6Regs_GetInitDone(inst) &&
           ((ticksMs() - start) < LAN8651_INIT_TIMEOUT_MS))
    {
        serviceTc6(inst);
        vTaskDelay(pdMS_TO_TICKS(1));
    }

    if (!TC6Regs_GetInitDone(inst))
    {
        PRINTF("ETH: init TIMEOUT after %u ms (last TC6 error: %s)\r\n",
               (unsigned int)LAN8651_INIT_TIMEOUT_MS, TC6_GetErrorStr(lastError));
        return;
    }

    PRINTF("ETH: init done in %u ms (chip rev %u, MAC %02X:%02X:%02X:%02X:%02X:%02X)\r\n",
           (unsigned int)(ticksMs() - start),
           (unsigned int)TC6Regs_GetChipRevision(inst),
           s_srcMac[0], s_srcMac[1], s_srcMac[2],
           s_srcMac[3], s_srcMac[4], s_srcMac[5]);

    length = buildTestFrame(s_txFrame);
    PRINTF("ETH: test frame dst %02X:%02X:%02X:%02X:%02X:%02X type 0x%04X payload \"%s\"\r\n",
           s_dstMac[0], s_dstMac[1], s_dstMac[2],
           s_dstMac[3], s_dstMac[4], s_dstMac[5],
           (unsigned int)ETH_TYPE_TEST, s_payload);

    firstOk = sendTestFrame(inst, length, seq);

    if ((LAN8651_TX_REPEAT_MS > 0U) && firstOk)
    {
        PRINTF("ETH: repeating every %u ms\r\n", (unsigned int)LAN8651_TX_REPEAT_MS);
    }

    /* Keep servicing so status events and received frames are drained. */
    for (;;)
    {
        if ((LAN8651_TX_REPEAT_MS > 0U) && firstOk)
        {
            serviceForMs(inst, LAN8651_TX_REPEAT_MS);
            seq++;
            (void)sendTestFrame(inst, length, seq);
        }
        else
        {
            serviceForMs(inst, 1000U);
        }
    }
}
