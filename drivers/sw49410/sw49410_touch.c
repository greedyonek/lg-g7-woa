/*
 * sw49410_touch.c
 *
 * Windows 11 ARM64 KMDF SPB-SPI + VHF 10-Finger Touchscreen Driver
 * for LG G7 ThinQ (judyln) SiliconWorks SW49410 (ACPI\LGSW1234 on \_SB.SPI6)
 */

#pragma warning(push)
#pragma warning(disable: 4201 4214 4324)
#include <ntddk.h>
#include <wdf.h>
#include <reshub.h>
#include <spb.h>
#include <gpio.h>
#include <vhf.h>
#pragma warning(pop)

/* =========================================================================
 * SW49410 Hardware & Protocol Definitions (from LGE judyln kernel driver)
 * ========================================================================= */

#define SW49410_POOL_TAG            '49WS'

#define SW49410_MAX_X               1439U
#define SW49410_MAX_Y               3119U
#define SW49410_MAX_FINGERS         10U

#define SW49410_GRIP_ID             14
#define SW49410_PALM_ID             15

/* Registers */
#define REG_INFO_CHIP_REV           0x0101U
#define REG_SPR_BOOT_ST             0x010BU
#define REG_SPR_SUBDISP_ST          0x0110U
#define REG_TC_IC_STATUS            0x0200U
#define REG_TC_VERSION              0x0312U
#define REG_TC_PRODUCT_ID1          0x0314U
#define REG_TC_DEVICE_CTL           0x0C00U
#define REG_TC_INTERRUPT_CTL        0x0C01U
#define REG_TC_INTERRUPT_CLR        0x0C02U
#define REG_TC_DRIVING_CTL          0x0C03U

/* Driving modes */
#define SW49410_DRIVING_U3          0x0181U

/* Interrupt types ((tc_status >> 16) & 0xF) */
#define INTR_TYPE_BOOT_UP_DONE      0x01U
#define INTR_TYPE_INIT_COMPLETE     0x02U
#define INTR_TYPE_ABNORMAL_ERROR    0x03U
#define INTR_TYPE_DEBUG_REPORT      0x04U
#define INTR_TYPE_REPORT_PACKET     0x05U

/* Touch events */
#define TOUCHSTS_IDLE               0x00U
#define TOUCHSTS_DOWN               0x01U
#define TOUCHSTS_MOVE               0x02U
#define TOUCHSTS_UP                 0x03U

/* SPI transfer buffer size */
#define SW49410_SPI_HDR_READ        6U
#define SW49410_SPI_HDR_WRITE       2U
#define SW49410_SPI_BUF_SIZE        256U
#define SW49410_SPB_TIMEOUT_MS      1000U
#define SW49410_WATCHDOG_PERIOD_MS  2000U
#define SW49410_WAKE_DELAY_MS       350U

/* GUID_CONSOLE_DISPLAY_STATE {6fe69556-704a-47a0-8f24-c28d936fda47} */
static const GUID g_GuidConsoleDisplayState = {
    0x6fe69556, 0x704a, 0x47a0, { 0x8f, 0x24, 0xc2, 0x8d, 0x93, 0x6f, 0xda, 0x47 }
};

#pragma pack(push, 1)
typedef struct _SW49410_TOUCH_DATA {
    UCHAR  ToolEvent;      /* bits 0..3: tool_type, bits 4..7: event */
    CHAR   TrackId;        /* 0..9, 14=grip, 15=palm */
    USHORT X;
    USHORT Y;
    UCHAR  Pressure;
    UCHAR  Angle;
    USHORT WidthMajor;
    USHORT WidthMinor;
} SW49410_TOUCH_DATA, *PSW49410_TOUCH_DATA;

typedef struct _SW49410_TOUCH_INFO {
    ULONG IcStatus;
    ULONG TcStatus;
    ULONG Flags;           /* bits 0..7: wakeup_type, bits 8..12: touch_cnt */
    SW49410_TOUCH_DATA Data[SW49410_MAX_FINGERS];
} SW49410_TOUCH_INFO, *PSW49410_TOUCH_INFO;
#pragma pack(pop)

C_ASSERT(sizeof(SW49410_TOUCH_DATA) == 12);
C_ASSERT(sizeof(SW49410_TOUCH_INFO) == 132);

/* =========================================================================
 * Windows 11 Multitouch HID Report Descriptor & Reports (VHF)
 * ========================================================================= */

#define REPORTID_MTOUCH             0x01U
#define REPORTID_MAX_COUNT          0x02U
#define REPORTID_PTPHQA             0x03U

#pragma pack(push, 1)
typedef struct _HID_TOUCH_CONTACT {
    UCHAR  Flags;          /* bit0: TipSwitch, bit1: InRange, bits2..7: pad */
    UCHAR  ContactId;
    USHORT X;
    USHORT Y;
} HID_TOUCH_CONTACT, *PHID_TOUCH_CONTACT;

typedef struct _HID_TOUCH_INPUT_REPORT {
    UCHAR             ReportId;
    HID_TOUCH_CONTACT Contacts[SW49410_MAX_FINGERS];
    USHORT            ScanTime;
    UCHAR             ContactCount;
} HID_TOUCH_INPUT_REPORT, *PHID_TOUCH_INPUT_REPORT;

typedef struct _HID_MAX_COUNT_REPORT {
    UCHAR ReportId;
    UCHAR MaxCount;
} HID_MAX_COUNT_REPORT;

typedef struct _HID_PTPHQA_REPORT {
    UCHAR ReportId;
    UCHAR Blob[256];
} HID_PTPHQA_REPORT;
#pragma pack(pop)

C_ASSERT(sizeof(HID_TOUCH_CONTACT) == 6);
C_ASSERT(sizeof(HID_TOUCH_INPUT_REPORT) == 64);

/* Reusable finger logical collection macro (6 bytes per contact) */
#define HID_FINGER_COLLECTION \
    0x05, 0x0D,             /* Usage Page (Digitizers) */ \
    0x09, 0x22,             /* Usage (Finger) */ \
    0xA1, 0x02,             /* Collection (Logical) */ \
    0x09, 0x42,             /*   Usage (Tip Switch) */ \
    0x15, 0x00,             /*   Logical Minimum (0) */ \
    0x25, 0x01,             /*   Logical Maximum (1) */ \
    0x75, 0x01,             /*   Report Size (1) */ \
    0x95, 0x01,             /*   Report Count (1) */ \
    0x81, 0x02,             /*   Input (Data,Var,Abs) */ \
    0x09, 0x32,             /*   Usage (In Range) */ \
    0x81, 0x02,             /*   Input (Data,Var,Abs) */ \
    0x95, 0x06,             /*   Report Count (6) padding */ \
    0x81, 0x03,             /*   Input (Const,Var,Abs) */ \
    0x75, 0x08,             /*   Report Size (8) */ \
    0x09, 0x51,             /*   Usage (Contact Identifier) */ \
    0x95, 0x01,             /*   Report Count (1) */ \
    0x25, 0x7F,             /*   Logical Maximum (127) */ \
    0x81, 0x02,             /*   Input (Data,Var,Abs) */ \
    0x05, 0x01,             /*   Usage Page (Generic Desktop) */ \
    0x26, 0x9F, 0x05,       /*   Logical Maximum (1439) */ \
    0x75, 0x10,             /*   Report Size (16) */ \
    0x55, 0x0E,             /*   Unit Exponent (-2) */ \
    0x65, 0x11,             /*   Unit (SI Lin: Distance, cm) */ \
    0x09, 0x30,             /*   Usage (X) */ \
    0x35, 0x00,             /*   Physical Minimum (0) */ \
    0x46, 0x85, 0x02,       /*   Physical Maximum (645 -> 64.5mm) */ \
    0x81, 0x02,             /*   Input (Data,Var,Abs) */ \
    0x26, 0x2F, 0x0C,       /*   Logical Maximum (3119) */ \
    0x46, 0x78, 0x05,       /*   Physical Maximum (1400 -> 140.0mm) */ \
    0x09, 0x31,             /*   Usage (Y) */ \
    0x81, 0x02,             /*   Input (Data,Var,Abs) */ \
    0xC0                    /* End Collection */

static const UCHAR g_HidReportDescriptor[] = {
    0x05, 0x0D,             /* Usage Page (Digitizers) */
    0x09, 0x04,             /* Usage (Touch Screen) */
    0xA1, 0x01,             /* Collection (Application) */
    0x85, REPORTID_MTOUCH,  /*   Report ID (1) */

    HID_FINGER_COLLECTION,  /*   Contact 0 */
    HID_FINGER_COLLECTION,  /*   Contact 1 */
    HID_FINGER_COLLECTION,  /*   Contact 2 */
    HID_FINGER_COLLECTION,  /*   Contact 3 */
    HID_FINGER_COLLECTION,  /*   Contact 4 */
    HID_FINGER_COLLECTION,  /*   Contact 5 */
    HID_FINGER_COLLECTION,  /*   Contact 6 */
    HID_FINGER_COLLECTION,  /*   Contact 7 */
    HID_FINGER_COLLECTION,  /*   Contact 8 */
    HID_FINGER_COLLECTION,  /*   Contact 9 */

    0x05, 0x0D,             /*   Usage Page (Digitizers) */
    0x55, 0x0C,             /*   Unit Exponent (-4) -> 100us */
    0x66, 0x01, 0x10,       /*   Unit (SI Lin: Time, s) */
    0x47, 0xFF, 0xFF, 0x00, 0x00, /* Physical Maximum (65535) */
    0x27, 0xFF, 0xFF, 0x00, 0x00, /* Logical Maximum (65535) */
    0x75, 0x10,             /*   Report Size (16) */
    0x95, 0x01,             /*   Report Count (1) */
    0x09, 0x56,             /*   Usage (Scan Time) */
    0x81, 0x02,             /*   Input (Data,Var,Abs) */

    0x09, 0x54,             /*   Usage (Contact Count) */
    0x15, 0x00,             /*   Logical Minimum (0) */
    0x25, 0x0A,             /*   Logical Maximum (10) */
    0x75, 0x08,             /*   Report Size (8) */
    0x95, 0x01,             /*   Report Count (1) */
    0x81, 0x02,             /*   Input (Data,Var,Abs) */

    /* Feature Report 2: Contact Count Maximum */
    0x85, REPORTID_MAX_COUNT,
    0x09, 0x55,             /*   Usage (Contact Count Maximum) */
    0x15, 0x00,
    0x25, 0x0A,
    0x75, 0x08,
    0x95, 0x01,
    0xB1, 0x02,             /*   Feature (Data,Var,Abs) */

    /* Feature Report 3: Windows THQA Certification Blob */
    0x06, 0x00, 0xFF,       /*   Usage Page (Vendor Defined 0xFF00) */
    0x85, REPORTID_PTPHQA,
    0x09, 0xC5,             /*   Usage (0xC5) */
    0x15, 0x00,
    0x26, 0xFF, 0x00,
    0x75, 0x08,
    0x96, 0x00, 0x01,       /*   Report Count (256) */
    0xB1, 0x02,             /*   Feature (Data,Var,Abs) */

    0xC0                    /* End Collection */
};

/* Standard Win8/10/11 default THQA blob */
static const UCHAR g_ThqaBlob[256] = {
    0xFC, 0x28, 0xFE, 0x84, 0x40, 0xCB, 0x9A, 0x87,
    0x0D, 0xBE, 0x57, 0x3C, 0xB6, 0x70, 0x09, 0x88,
    0x07, 0x97, 0x2D, 0x2B, 0xE3, 0x38, 0x34, 0xB6,
    0x6C, 0xED, 0xB0, 0xF7, 0xE5, 0x9C, 0xF6, 0xC2,
    0x2E, 0x84, 0x1B, 0xE8, 0xB4, 0x51, 0x78, 0x43,
    0x1F, 0x28, 0x4B, 0x7C, 0x2D, 0x53, 0xAF, 0xFC,
    0x47, 0x70, 0x1B, 0x59, 0x6F, 0x74, 0x43, 0xC4,
    0xF3, 0x47, 0x18, 0x53, 0x1A, 0xA2, 0xA1, 0x71,
    0xC7, 0x95, 0x0E, 0x31, 0x55, 0x21, 0xD3, 0xB5,
    0x1E, 0xE9, 0x0C, 0xBA, 0xEC, 0xB8, 0x89, 0x19,
    0x3E, 0xB3, 0xAF, 0x75, 0x81, 0x9D, 0x53, 0xB9,
    0x41, 0x57, 0xF4, 0x6D, 0x39, 0x25, 0x29, 0x7C,
    0x87, 0xD9, 0xB4, 0x98, 0x45, 0x7D, 0xA7, 0x26,
    0x9C, 0x65, 0x3B, 0x85, 0x68, 0x89, 0xD7, 0x3B,
    0xBD, 0xFF, 0x14, 0x67, 0xF2, 0x2B, 0xF0, 0x2A,
    0x41, 0x54, 0xF0, 0xFD, 0x2C, 0x66, 0x7C, 0xF8,
    0xC0, 0x8F, 0x33, 0x13, 0x03, 0xF1, 0xD3, 0xC1,
    0x0B, 0x89, 0xD9, 0x1B, 0x62, 0xCD, 0x51, 0xB7,
    0x80, 0xB8, 0xAF, 0x3A, 0x10, 0xC1, 0x8A, 0x5B,
    0xE8, 0x8A, 0x56, 0xF0, 0x8C, 0xAA, 0xFA, 0x35,
    0xE9, 0x42, 0xC4, 0xD8, 0x55, 0xC3, 0x38, 0xCC,
    0x2B, 0x53, 0x5C, 0x69, 0x52, 0xD5, 0xC8, 0x73,
    0x02, 0x38, 0x7C, 0x73, 0xB6, 0x41, 0xE7, 0xFF,
    0x05, 0xD8, 0x2B, 0x79, 0x9A, 0xE2, 0x34, 0x60,
    0x8F, 0xA3, 0x32, 0x1F, 0x09, 0x78, 0x62, 0xBC,
    0x80, 0xE3, 0x0F, 0xBD, 0x65, 0x20, 0x08, 0x13,
    0xC1, 0xE2, 0xEE, 0x53, 0x2D, 0x86, 0x7E, 0xA7,
    0x5A, 0xC5, 0xD3, 0x7D, 0x98, 0xBE, 0x31, 0x48,
    0x1F, 0xFB, 0xDA, 0xAF, 0xA2, 0xA8, 0x6A, 0x89,
    0xD6, 0xBF, 0xF2, 0xD3, 0x32, 0x2A, 0x9A, 0xE4,
    0xCF, 0x17, 0xB7, 0xB8, 0xF4, 0xE1, 0x33, 0x08,
    0x24, 0x8B, 0xC4, 0x43, 0xA5, 0xE5, 0x24, 0xC2
};

/* =========================================================================
 * Device Context
 * ========================================================================= */

typedef struct _FINGER_SLOT {
    BOOLEAN Active;
    USHORT  X;
    USHORT  Y;
} FINGER_SLOT;

typedef struct _SW49410_CTX {
    WDFDEVICE       Device;
    WDFINTERRUPT    Interrupt;
    WDFWAITLOCK     IoLock;
    WDFTIMER        WatchdogTimer;
    WDFWORKITEM     RecoveryWorkItem;
    PVOID           DisplayNotifyHandle;
    VHFHANDLE       VhfHandle;
    BOOLEAN         VhfStarted;

    BOOLEAN         HasSpb;
    LARGE_INTEGER   SpbConnId;
    WDFIOTARGET     SpbTarget;

    BOOLEAN         HasResetGpio;
    LARGE_INTEGER   ResetGpioConnId;
    WDFIOTARGET     ResetGpioTarget;

    volatile LONG   Ready;
    volatile LONG   DisplayOn;
    volatile LONG   NeedsReinit;
    volatile LONG   LastIrqTickMs;

    UCHAR           SpiTxBuf[SW49410_SPI_BUF_SIZE];
    UCHAR           SpiRxBuf[SW49410_SPI_BUF_SIZE];
    HID_TOUCH_INPUT_REPORT InputReport;
    FINGER_SLOT     Slots[SW49410_MAX_FINGERS];

    /* Diagnostics persisted to registry */
    ULONG           DiagStage;
    NTSTATUS        DiagLastStatus;
    ULONG           IcVersion;
    ULONG           ChipRev;
    ULONG           ProdId1;
    ULONG           ProdId2;
    ULONG           BootSt;
    ULONG           IrqCount;
    ULONG           ReportCount;
    ULONG           SpiErrCount;
    ULONG           ReinitCount;
    ULONG           DisplayEventCount;
    ULONG           LastTcStatus;
    ULONG           LastTouchCnt;
    ULONG           LastX;
    ULONG           LastY;
} SW49410_CTX, *PSW49410_CTX;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(SW49410_CTX, Sw49410GetContext)

/* =========================================================================
 * Helpers: Delay & Registry Diagnostics
 * ========================================================================= */

static VOID Sw49410SleepMs(_In_ ULONG Ms)
{
    LARGE_INTEGER interval;
    interval.QuadPart = -(LONGLONG)Ms * 10000LL;
    KeDelayExecutionThread(KernelMode, FALSE, &interval);
}

static VOID Sw49410WriteDiagUlong(_In_ WDFKEY Key, _In_ PCWSTR Name, _In_ ULONG Val)
{
    UNICODE_STRING uName;
    RtlInitUnicodeString(&uName, Name);
    (VOID)WdfRegistryAssignULong(Key, &uName, Val);
}

static VOID Sw49410FlushDiag(_In_ PSW49410_CTX Ctx)
{
    WDFKEY paramsKey = NULL;
    WDFKEY diagKey = NULL;
    UNICODE_STRING subName;
    NTSTATUS st;

    st = WdfDriverOpenParametersRegistryKey(WdfGetDriver(), KEY_ALL_ACCESS, WDF_NO_OBJECT_ATTRIBUTES, &paramsKey);
    if (!NT_SUCCESS(st)) {
        return;
    }

    RtlInitUnicodeString(&subName, L"Diag");
    st = WdfRegistryCreateKey(paramsKey, &subName, KEY_ALL_ACCESS, REG_OPTION_NON_VOLATILE, NULL, WDF_NO_OBJECT_ATTRIBUTES, &diagKey);
    if (NT_SUCCESS(st)) {
        Sw49410WriteDiagUlong(diagKey, L"Stage",        Ctx->DiagStage);
        Sw49410WriteDiagUlong(diagKey, L"LastStatus",   (ULONG)Ctx->DiagLastStatus);
        Sw49410WriteDiagUlong(diagKey, L"HasSpb",       Ctx->HasSpb ? 1U : 0U);
        Sw49410WriteDiagUlong(diagKey, L"HasResetGpio", Ctx->HasResetGpio ? 1U : 0U);
        Sw49410WriteDiagUlong(diagKey, L"IcVersion",    Ctx->IcVersion);
        Sw49410WriteDiagUlong(diagKey, L"ChipRev",      Ctx->ChipRev);
        Sw49410WriteDiagUlong(diagKey, L"ProdId1",      Ctx->ProdId1);
        Sw49410WriteDiagUlong(diagKey, L"ProdId2",      Ctx->ProdId2);
        Sw49410WriteDiagUlong(diagKey, L"BootSt",       Ctx->BootSt);
        Sw49410WriteDiagUlong(diagKey, L"IrqCount",     Ctx->IrqCount);
        Sw49410WriteDiagUlong(diagKey, L"ReportCount",  Ctx->ReportCount);
        Sw49410WriteDiagUlong(diagKey, L"SpiErrCount",  Ctx->SpiErrCount);
        Sw49410WriteDiagUlong(diagKey, L"ReinitCount",  Ctx->ReinitCount);
        Sw49410WriteDiagUlong(diagKey, L"DisplayEvents", Ctx->DisplayEventCount);
        Sw49410WriteDiagUlong(diagKey, L"LastTcStatus", Ctx->LastTcStatus);
        Sw49410WriteDiagUlong(diagKey, L"LastTouchCnt", Ctx->LastTouchCnt);
        Sw49410WriteDiagUlong(diagKey, L"LastX",        Ctx->LastX);
        Sw49410WriteDiagUlong(diagKey, L"LastY",        Ctx->LastY);
        WdfRegistryClose(diagKey);
    }
    WdfRegistryClose(paramsKey);
}

/* =========================================================================
 * SPB-SPI Transport (Full-Duplex Read & Sync Write)
 * ========================================================================= */

static VOID Sw49410BuildResHubPath(
    _Out_writes_(BufChars) PWCHAR Buf,
    _In_  ULONG BufChars,
    _In_  LARGE_INTEGER ConnId,
    _Out_ PUNICODE_STRING OutStr)
{
    static const WCHAR kPrefix[] = L"\\Device\\RESOURCE_HUB\\";
    static const WCHAR kHex[] = L"0123456789abcdef";
    ULONG prefixLen = (sizeof(kPrefix) / sizeof(WCHAR)) - 1U;
    ULONG i;
    ULONG hi = (ULONG)ConnId.HighPart;
    ULONG lo = ConnId.LowPart;

    UNREFERENCED_PARAMETER(BufChars);
    RtlCopyMemory(Buf, kPrefix, prefixLen * sizeof(WCHAR));
    for (i = 0; i < 8U; i++) {
        Buf[prefixLen + i] = kHex[(hi >> (28U - i * 4U)) & 0xFU];
        Buf[prefixLen + 8U + i] = kHex[(lo >> (28U - i * 4U)) & 0xFU];
    }
    Buf[prefixLen + 16U] = L'\0';
    OutStr->Buffer = Buf;
    OutStr->Length = (USHORT)((prefixLen + 16U) * sizeof(WCHAR));
    OutStr->MaximumLength = (USHORT)((prefixLen + 17U) * sizeof(WCHAR));
}

static NTSTATUS Sw49410OpenConnTarget(
    _In_  WDFDEVICE Device,
    _In_  LARGE_INTEGER ConnId,
    _In_  ACCESS_MASK DesiredAccess,
    _Out_ WDFIOTARGET *OutTarget)
{
    NTSTATUS status;
    WCHAR pathBuf[64];
    UNICODE_STRING pathStr;
    WDFIOTARGET target = NULL;
    WDF_IO_TARGET_OPEN_PARAMS openParams;

    *OutTarget = NULL;
    Sw49410BuildResHubPath(pathBuf, RTL_NUMBER_OF(pathBuf), ConnId, &pathStr);

    status = WdfIoTargetCreate(Device, WDF_NO_OBJECT_ATTRIBUTES, &target);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    WDF_IO_TARGET_OPEN_PARAMS_INIT_OPEN_BY_NAME(&openParams, &pathStr, DesiredAccess);
    openParams.ShareAccess = 0;
    openParams.CreateDisposition = FILE_OPEN;
    openParams.FileAttributes = FILE_ATTRIBUTE_NORMAL;

    status = WdfIoTargetOpen(target, &openParams);
    if (!NT_SUCCESS(status)) {
        WdfObjectDelete(target);
        return status;
    }

    *OutTarget = target;
    return STATUS_SUCCESS;
}

static NTSTATUS Sw49410SpiRead(
    _In_  PSW49410_CTX Ctx,
    _In_  USHORT Addr,
    _Out_writes_bytes_(Size) PVOID Data,
    _In_  ULONG Size)
{
    NTSTATUS status;
    ULONG wireLen;
    SPB_TRANSFER_LIST_AND_ENTRIES(2) fdList;
    WDF_MEMORY_DESCRIPTOR ioctlDesc;
    WDF_REQUEST_SEND_OPTIONS opts;

    if (Ctx->SpbTarget == NULL || Data == NULL || Size == 0 ||
        (SW49410_SPI_HDR_READ + Size) > SW49410_SPI_BUF_SIZE) {
        return STATUS_INVALID_PARAMETER;
    }

    wireLen = SW49410_SPI_HDR_READ + Size;
    RtlZeroMemory(Ctx->SpiTxBuf, wireLen);
    RtlZeroMemory(Ctx->SpiRxBuf, wireLen);

    /* SW49410 SPI read framing:
     * tx[0] = (size > 4 ? 0x20 : 0x00) | ((addr >> 8) & 0x0F)
     * tx[1] = addr & 0xFF
     * tx[2..5] = 0 (4 dummy bytes)
     * Data returns in rx[6 .. 6+Size-1]
     */
    Ctx->SpiTxBuf[0] = (UCHAR)(((Size > 4U) ? 0x20U : 0x00U) | ((Addr >> 8) & 0x0FU));
    Ctx->SpiTxBuf[1] = (UCHAR)(Addr & 0xFFU);

    SPB_TRANSFER_LIST_INIT(&(fdList.List), 2);
    fdList.List.Transfers[0] = SPB_TRANSFER_LIST_ENTRY_INIT_SIMPLE(
        SpbTransferDirectionToDevice, 0, Ctx->SpiTxBuf, wireLen);
    fdList.List.Transfers[1] = SPB_TRANSFER_LIST_ENTRY_INIT_SIMPLE(
        SpbTransferDirectionFromDevice, 0, Ctx->SpiRxBuf, wireLen);

    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&ioctlDesc, &fdList, sizeof(fdList));
    WDF_REQUEST_SEND_OPTIONS_INIT(&opts, WDF_REQUEST_SEND_OPTION_TIMEOUT);
    WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT(&opts, WDF_REL_TIMEOUT_IN_MS(SW49410_SPB_TIMEOUT_MS));

    status = WdfIoTargetSendIoctlSynchronously(
        Ctx->SpbTarget, NULL, IOCTL_SPB_FULL_DUPLEX, &ioctlDesc, NULL, &opts, NULL);
    if (!NT_SUCCESS(status)) {
        Ctx->SpiErrCount++;
        return status;
    }

    RtlCopyMemory(Data, &Ctx->SpiRxBuf[SW49410_SPI_HDR_READ], Size);
    return STATUS_SUCCESS;
}

static NTSTATUS Sw49410SpiWrite(
    _In_ PSW49410_CTX Ctx,
    _In_ USHORT Addr,
    _In_reads_bytes_(Size) const VOID *Data,
    _In_ ULONG Size)
{
    NTSTATUS status;
    ULONG wireLen;
    WDF_MEMORY_DESCRIPTOR wrDesc;
    WDF_REQUEST_SEND_OPTIONS opts;

    if (Ctx->SpbTarget == NULL || Data == NULL || Size == 0 ||
        (SW49410_SPI_HDR_WRITE + Size) > SW49410_SPI_BUF_SIZE) {
        return STATUS_INVALID_PARAMETER;
    }

    wireLen = SW49410_SPI_HDR_WRITE + Size;
    Ctx->SpiTxBuf[0] = (UCHAR)(0x40U | ((Addr >> 8) & 0x0FU));
    Ctx->SpiTxBuf[1] = (UCHAR)(Addr & 0xFFU);
    RtlCopyMemory(&Ctx->SpiTxBuf[SW49410_SPI_HDR_WRITE], Data, Size);

    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&wrDesc, Ctx->SpiTxBuf, wireLen);
    WDF_REQUEST_SEND_OPTIONS_INIT(&opts, WDF_REQUEST_SEND_OPTION_TIMEOUT);
    WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT(&opts, WDF_REL_TIMEOUT_IN_MS(SW49410_SPB_TIMEOUT_MS));

    status = WdfIoTargetSendWriteSynchronously(
        Ctx->SpbTarget, NULL, &wrDesc, NULL, &opts, NULL);
    if (!NT_SUCCESS(status)) {
        Ctx->SpiErrCount++;
    }
    return status;
}

static NTSTATUS Sw49410WriteU32(_In_ PSW49410_CTX Ctx, _In_ USHORT Addr, _In_ ULONG Val)
{
    return Sw49410SpiWrite(Ctx, Addr, &Val, sizeof(Val));
}

static VOID Sw49410PulseResetGpio(_In_ PSW49410_CTX Ctx)
{
    UCHAR val;
    WDF_MEMORY_DESCRIPTOR inDesc;
    WDF_REQUEST_SEND_OPTIONS opts;

    if (Ctx->ResetGpioTarget == NULL) {
        return;
    }

    WDF_REQUEST_SEND_OPTIONS_INIT(&opts, WDF_REQUEST_SEND_OPTION_TIMEOUT);
    WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT(&opts, WDF_REL_TIMEOUT_IN_MS(500));

    val = 0;
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&inDesc, &val, sizeof(val));
    (VOID)WdfIoTargetSendIoctlSynchronously(
        Ctx->ResetGpioTarget, NULL, IOCTL_GPIO_WRITE_PINS, &inDesc, NULL, &opts, NULL);
    Sw49410SleepMs(2);

    val = 1;
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&inDesc, &val, sizeof(val));
    (VOID)WdfIoTargetSendIoctlSynchronously(
        Ctx->ResetGpioTarget, NULL, IOCTL_GPIO_WRITE_PINS, &inDesc, NULL, &opts, NULL);
    Sw49410SleepMs(95);
}

/* =========================================================================
 * SW49410 Initialization
 * ========================================================================= */

static NTSTATUS Sw49410HardwareInit(_In_ PSW49410_CTX Ctx)
{
    NTSTATUS status;
    ULONG prod[2] = { 0, 0 };
    SW49410_TOUCH_INFO dummyInfo;

    Ctx->DiagStage = 10;

    status = Sw49410SpiRead(Ctx, REG_TC_VERSION, &Ctx->IcVersion, sizeof(Ctx->IcVersion));
    if (!NT_SUCCESS(status) || Ctx->IcVersion == 0x00000000U || Ctx->IcVersion == 0xFFFFFFFFU) {
        /* Try hardware reset once and retry SPI probe */
        Ctx->DiagStage = 11;
        Sw49410PulseResetGpio(Ctx);
        status = Sw49410SpiRead(Ctx, REG_TC_VERSION, &Ctx->IcVersion, sizeof(Ctx->IcVersion));
    }

    Ctx->DiagLastStatus = status;
    if (!NT_SUCCESS(status)) {
        Ctx->DiagStage = 12;
        Sw49410FlushDiag(Ctx);
        return status;
    }

    Ctx->DiagStage = 20;
    (VOID)Sw49410SpiRead(Ctx, REG_INFO_CHIP_REV, &Ctx->ChipRev, sizeof(Ctx->ChipRev));
    (VOID)Sw49410SpiRead(Ctx, REG_TC_PRODUCT_ID1, prod, sizeof(prod));
    Ctx->ProdId1 = prod[0];
    Ctx->ProdId2 = prod[1];
    (VOID)Sw49410SpiRead(Ctx, REG_SPR_BOOT_ST, &Ctx->BootSt, sizeof(Ctx->BootSt));

    /* Enable touch controller and interrupts */
    Ctx->DiagStage = 30;
    status = Sw49410WriteU32(Ctx, REG_TC_DEVICE_CTL, 1U);
    if (!NT_SUCCESS(status)) {
        Ctx->DiagLastStatus = status;
        Sw49410FlushDiag(Ctx);
        return status;
    }

    status = Sw49410WriteU32(Ctx, REG_TC_INTERRUPT_CTL, 1U);
    if (!NT_SUCCESS(status)) {
        Ctx->DiagLastStatus = status;
        Sw49410FlushDiag(Ctx);
        return status;
    }

    /* Switch SW49410 to active LCD_MODE_U3 scanning (0x181) */
    Sw49410SleepMs(30);
    Ctx->DiagStage = 40;
    status = Sw49410WriteU32(Ctx, REG_TC_DRIVING_CTL, SW49410_DRIVING_U3);
    if (!NT_SUCCESS(status)) {
        Ctx->DiagLastStatus = status;
        Sw49410FlushDiag(Ctx);
        return status;
    }

    /* Drain any pending latched interrupt status so edge IRQ arms cleanly */
    RtlZeroMemory(&dummyInfo, sizeof(dummyInfo));
    (VOID)Sw49410SpiRead(Ctx, REG_TC_IC_STATUS, &dummyInfo, sizeof(dummyInfo));
    Ctx->LastTcStatus = dummyInfo.TcStatus;

    Ctx->DiagStage = 50;
    Ctx->DiagLastStatus = STATUS_SUCCESS;
    Sw49410FlushDiag(Ctx);
    return STATUS_SUCCESS;
}

/* =========================================================================
 * VHF Callbacks & Multitouch Report Submission
 * ========================================================================= */

static VOID Sw49410EvtVhfGetFeature(
    _In_ PVOID VhfClientContext,
    _In_ VHFOPERATIONHANDLE VhfOperationHandle,
    _In_ PVOID VhfOperationContext,
    _In_ PHID_XFER_PACKET HidTransferPacket)
{
    NTSTATUS status = STATUS_INVALID_PARAMETER;
    UNREFERENCED_PARAMETER(VhfClientContext);
    UNREFERENCED_PARAMETER(VhfOperationContext);

    if (HidTransferPacket != NULL && HidTransferPacket->reportBuffer != NULL) {
        if (HidTransferPacket->reportId == REPORTID_MAX_COUNT &&
            HidTransferPacket->reportBufferLen >= sizeof(HID_MAX_COUNT_REPORT)) {
            HID_MAX_COUNT_REPORT *rep = (HID_MAX_COUNT_REPORT *)HidTransferPacket->reportBuffer;
            rep->ReportId = REPORTID_MAX_COUNT;
            rep->MaxCount = (UCHAR)SW49410_MAX_FINGERS;
            status = STATUS_SUCCESS;
        } else if (HidTransferPacket->reportId == REPORTID_PTPHQA &&
                   HidTransferPacket->reportBufferLen >= sizeof(HID_PTPHQA_REPORT)) {
            HID_PTPHQA_REPORT *rep = (HID_PTPHQA_REPORT *)HidTransferPacket->reportBuffer;
            rep->ReportId = REPORTID_PTPHQA;
            RtlCopyMemory(rep->Blob, g_ThqaBlob, sizeof(g_ThqaBlob));
            status = STATUS_SUCCESS;
        }
    }

    VhfAsyncOperationComplete(VhfOperationHandle, status);
}

static VOID Sw49410EvtVhfNoOp(
    _In_ PVOID VhfClientContext,
    _In_ VHFOPERATIONHANDLE VhfOperationHandle,
    _In_ PVOID VhfOperationContext,
    _In_ PHID_XFER_PACKET HidTransferPacket)
{
    UNREFERENCED_PARAMETER(VhfClientContext);
    UNREFERENCED_PARAMETER(VhfOperationContext);
    UNREFERENCED_PARAMETER(HidTransferPacket);
    VhfAsyncOperationComplete(VhfOperationHandle, STATUS_SUCCESS);
}

static VOID Sw49410ProcessTouchPacket(_In_ PSW49410_CTX Ctx, _In_ const SW49410_TOUCH_INFO *Info)
{
    ULONG touchCnt;
    ULONG i;
    UCHAR outCnt = 0;
    BOOLEAN lifting[SW49410_MAX_FINGERS] = { FALSE };
    BOOLEAN palmCancel = FALSE;
    LARGE_INTEGER tickCount;
    ULONG timeInc;
    ULONGLONG scanTime100us;
    HID_XFER_PACKET pkt;

    touchCnt = (Info->Flags >> 8) & 0x1FU;
    if (touchCnt > SW49410_MAX_FINGERS) {
        touchCnt = SW49410_MAX_FINGERS;
    }
    Ctx->LastTouchCnt = touchCnt;

    if (touchCnt > 0 && Info->Data[0].TrackId == SW49410_PALM_ID) {
        UCHAR ev0 = (Info->Data[0].ToolEvent >> 4) & 0x0FU;
        if (ev0 == TOUCHSTS_DOWN) {
            palmCancel = TRUE;
        }
    }

    if (palmCancel) {
        for (i = 0; i < SW49410_MAX_FINGERS; i++) {
            if (Ctx->Slots[i].Active) {
                Ctx->Slots[i].Active = FALSE;
                lifting[i] = TRUE;
            }
        }
    } else {
        for (i = 0; i < touchCnt; i++) {
            const SW49410_TOUCH_DATA *td = &Info->Data[i];
            CHAR id = td->TrackId;
            UCHAR ev = (td->ToolEvent >> 4) & 0x0FU;

            if (id < 0 || id >= (CHAR)SW49410_MAX_FINGERS) {
                continue;
            }

            USHORT x = (td->X > SW49410_MAX_X) ? (USHORT)SW49410_MAX_X : td->X;
            USHORT y = (td->Y > SW49410_MAX_Y) ? (USHORT)SW49410_MAX_Y : td->Y;

            if (ev == TOUCHSTS_DOWN || ev == TOUCHSTS_MOVE) {
                Ctx->Slots[id].Active = TRUE;
                Ctx->Slots[id].X = x;
                Ctx->Slots[id].Y = y;
                Ctx->LastX = x;
                Ctx->LastY = y;
            } else if (ev == TOUCHSTS_UP) {
                Ctx->Slots[id].X = x;
                Ctx->Slots[id].Y = y;
                if (Ctx->Slots[id].Active) {
                    Ctx->Slots[id].Active = FALSE;
                    lifting[id] = TRUE;
                }
            }
        }
    }

    RtlZeroMemory(&Ctx->InputReport, sizeof(Ctx->InputReport));
    Ctx->InputReport.ReportId = REPORTID_MTOUCH;

    for (i = 0; i < SW49410_MAX_FINGERS; i++) {
        if (Ctx->Slots[i].Active || lifting[i]) {
            HID_TOUCH_CONTACT *c = &Ctx->InputReport.Contacts[outCnt];
            c->Flags = Ctx->Slots[i].Active ? 0x03U : 0x00U; /* TipSwitch | InRange */
            c->ContactId = (UCHAR)i;
            c->X = Ctx->Slots[i].X;
            c->Y = Ctx->Slots[i].Y;
            outCnt++;
        }
    }

    if (outCnt == 0) {
        return;
    }

    KeQueryTickCount(&tickCount);
    timeInc = KeQueryTimeIncrement();
    scanTime100us = ((ULONGLONG)tickCount.QuadPart * (ULONGLONG)timeInc) / 1000ULL;

    Ctx->InputReport.ScanTime = (USHORT)(scanTime100us & 0xFFFFU);
    Ctx->InputReport.ContactCount = outCnt;

    if (Ctx->VhfStarted && Ctx->VhfHandle != NULL) {
        pkt.reportBuffer = (PUCHAR)&Ctx->InputReport;
        pkt.reportBufferLen = sizeof(Ctx->InputReport);
        pkt.reportId = REPORTID_MTOUCH;
        if (NT_SUCCESS(VhfReadReportSubmit(Ctx->VhfHandle, &pkt))) {
            Ctx->ReportCount++;
        }
    }
}

static LONG Sw49410GetTimeMs(VOID)
{
    ULONGLONG t100ns = KeQueryInterruptTime();
    return (LONG)((t100ns / 10000ULL) & 0x7FFFFFFFULL);
}

static VOID Sw49410ReleaseAllSlots(_In_ PSW49410_CTX Ctx)
{
    ULONG i;
    UCHAR outCnt = 0;
    LARGE_INTEGER tickCount;
    ULONG timeInc;
    ULONGLONG scanTime100us;
    HID_XFER_PACKET pkt;

    RtlZeroMemory(&Ctx->InputReport, sizeof(Ctx->InputReport));
    Ctx->InputReport.ReportId = REPORTID_MTOUCH;

    for (i = 0; i < SW49410_MAX_FINGERS; i++) {
        if (Ctx->Slots[i].Active) {
            HID_TOUCH_CONTACT *c = &Ctx->InputReport.Contacts[outCnt];
            Ctx->Slots[i].Active = FALSE;
            c->Flags = 0x00U;
            c->ContactId = (UCHAR)i;
            c->X = Ctx->Slots[i].X;
            c->Y = Ctx->Slots[i].Y;
            outCnt++;
        }
    }

    if (outCnt == 0 || !Ctx->VhfStarted || Ctx->VhfHandle == NULL) {
        return;
    }

    KeQueryTickCount(&tickCount);
    timeInc = KeQueryTimeIncrement();
    scanTime100us = ((ULONGLONG)tickCount.QuadPart * (ULONGLONG)timeInc) / 1000ULL;
    Ctx->InputReport.ScanTime = (USHORT)(scanTime100us & 0xFFFFU);
    Ctx->InputReport.ContactCount = outCnt;

    pkt.reportBuffer = (PUCHAR)&Ctx->InputReport;
    pkt.reportBufferLen = sizeof(Ctx->InputReport);
    pkt.reportId = REPORTID_MTOUCH;
    if (NT_SUCCESS(VhfReadReportSubmit(Ctx->VhfHandle, &pkt))) {
        Ctx->ReportCount++;
    }
}

static NTSTATUS Sw49410EnableScanning(_In_ PSW49410_CTX Ctx)
{
    NTSTATUS status;
    SW49410_TOUCH_INFO dummyInfo;
    ULONG i;

    status = Sw49410WriteU32(Ctx, REG_TC_DEVICE_CTL, 1U);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    status = Sw49410WriteU32(Ctx, REG_TC_INTERRUPT_CTL, 1U);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    Sw49410SleepMs(30);
    status = Sw49410WriteU32(Ctx, REG_TC_DRIVING_CTL, SW49410_DRIVING_U3);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    /* Drain any pending latched interrupt status so edge IRQ re-arms cleanly */
    for (i = 0; i < 2U; i++) {
        RtlZeroMemory(&dummyInfo, sizeof(dummyInfo));
        if (NT_SUCCESS(Sw49410SpiRead(Ctx, REG_TC_IC_STATUS, &dummyInfo, sizeof(dummyInfo)))) {
            Ctx->LastTcStatus = dummyInfo.TcStatus;
        }
    }

    return STATUS_SUCCESS;
}

static NTSTATUS Sw49410WakeReinit(_In_ PSW49410_CTX Ctx)
{
    NTSTATUS status = STATUS_UNSUCCESSFUL;
    ULONG attempt;
    ULONG ver = 0;
    ULONG drvCtl = 0;

    Sw49410ReleaseAllSlots(Ctx);

    for (attempt = 0; attempt < 6U; attempt++) {
        if (InterlockedCompareExchange(&Ctx->DisplayOn, 0, 0) == 0 ||
            InterlockedCompareExchange(&Ctx->Ready, 0, 0) == 0) {
            return STATUS_CANCELLED;
        }

        ver = 0;
        status = Sw49410SpiRead(Ctx, REG_TC_VERSION, &ver, sizeof(ver));
        if (!NT_SUCCESS(status) || ver == 0x00000000U || ver == 0xFFFFFFFFU) {
            /* Wait for MIPI DSI panel power-up; only pulse reset on later retries */
            if (attempt == 3U) {
                Sw49410PulseResetGpio(Ctx);
            } else {
                Sw49410SleepMs(200);
            }
            continue;
        }

        Ctx->IcVersion = ver;
        status = Sw49410EnableScanning(Ctx);
        if (!NT_SUCCESS(status)) {
            Sw49410SleepMs(150);
            continue;
        }

        drvCtl = 0;
        if (NT_SUCCESS(Sw49410SpiRead(Ctx, REG_TC_DRIVING_CTL, &drvCtl, sizeof(drvCtl))) &&
            (drvCtl & 0x01FFU) == SW49410_DRIVING_U3) {
            Ctx->ReinitCount++;
            Ctx->DiagLastStatus = STATUS_SUCCESS;
            Sw49410FlushDiag(Ctx);
            return STATUS_SUCCESS;
        }

        Sw49410SleepMs(200);
    }

    Ctx->DiagLastStatus = status;
    Sw49410FlushDiag(Ctx);
    return status;
}

static VOID Sw49410EvtWatchdogTimer(_In_ WDFTIMER Timer)
{
    WDFDEVICE device = (WDFDEVICE)WdfTimerGetParentObject(Timer);
    PSW49410_CTX ctx = Sw49410GetContext(device);

    if (InterlockedCompareExchange(&ctx->Ready, 0, 0) != 0 &&
        InterlockedCompareExchange(&ctx->DisplayOn, 0, 0) != 0 &&
        ctx->RecoveryWorkItem != NULL) {
        WdfWorkItemEnqueue(ctx->RecoveryWorkItem);
    }
}

static VOID Sw49410EvtRecoveryWorkItem(_In_ WDFWORKITEM WorkItem)
{
    WDFDEVICE device = (WDFDEVICE)WdfWorkItemGetParentObject(WorkItem);
    PSW49410_CTX ctx = Sw49410GetContext(device);
    LONG needReinit;
    LONG nowMs;
    LONG lastIrqMs;
    ULONG drvCtl = 0;
    ULONG devCtl = 0;
    NTSTATUS st1;
    NTSTATUS st2;

    if (InterlockedCompareExchange(&ctx->Ready, 0, 0) == 0 ||
        InterlockedCompareExchange(&ctx->DisplayOn, 0, 0) == 0) {
        return;
    }

    WdfWaitLockAcquire(ctx->IoLock, NULL);

    if (ctx->SpbTarget == NULL ||
        InterlockedCompareExchange(&ctx->Ready, 0, 0) == 0 ||
        InterlockedCompareExchange(&ctx->DisplayOn, 0, 0) == 0) {
        WdfWaitLockRelease(ctx->IoLock);
        return;
    }

    needReinit = InterlockedExchange(&ctx->NeedsReinit, 0);
    if (needReinit != 0) {
        (VOID)Sw49410WakeReinit(ctx);
        WdfWaitLockRelease(ctx->IoLock);
        return;
    }

    /* Idle health check: skip if touch IRQ fired within the last 1.5s */
    nowMs = Sw49410GetTimeMs();
    lastIrqMs = InterlockedCompareExchange(&ctx->LastIrqTickMs, 0, 0);
    if ((ULONG)(nowMs - lastIrqMs) < 1500U) {
        WdfWaitLockRelease(ctx->IoLock);
        return;
    }

    st1 = Sw49410SpiRead(ctx, REG_TC_DRIVING_CTL, &drvCtl, sizeof(drvCtl));
    st2 = Sw49410SpiRead(ctx, REG_TC_DEVICE_CTL, &devCtl, sizeof(devCtl));
    if (!NT_SUCCESS(st1) || !NT_SUCCESS(st2) ||
        (drvCtl & 0x01FFU) != SW49410_DRIVING_U3 ||
        (devCtl & 0x01U) == 0U) {
        (VOID)Sw49410WakeReinit(ctx);
    }

    WdfWaitLockRelease(ctx->IoLock);
}

static NTSTATUS Sw49410DisplayPowerCallback(
    _In_ LPCGUID SettingGuid,
    _In_reads_bytes_(ValueLength) PVOID Value,
    _In_ ULONG ValueLength,
    _Inout_opt_ PVOID Context)
{
    PSW49410_CTX ctx = (PSW49410_CTX)Context;
    ULONG state;

    if (ctx == NULL || Value == NULL || ValueLength < sizeof(ULONG) || SettingGuid == NULL) {
        return STATUS_SUCCESS;
    }

    if (!IsEqualGUID(SettingGuid, &g_GuidConsoleDisplayState)) {
        return STATUS_SUCCESS;
    }

    state = *(const ULONG *)Value;
    ctx->DisplayEventCount++;

    if (state == 0U) {
        /* Display turned OFF */
        InterlockedExchange(&ctx->DisplayOn, 0);
        if (ctx->WatchdogTimer != NULL) {
            (VOID)WdfTimerStop(ctx->WatchdogTimer, FALSE);
        }
        WdfWaitLockAcquire(ctx->IoLock, NULL);
        Sw49410ReleaseAllSlots(ctx);
        WdfWaitLockRelease(ctx->IoLock);
    } else {
        /* Display turned ON / dimmed -> schedule post-DSI-init touch recovery */
        InterlockedExchange(&ctx->DisplayOn, 1);
        InterlockedExchange(&ctx->NeedsReinit, 1);
        if (ctx->WatchdogTimer != NULL && InterlockedCompareExchange(&ctx->Ready, 0, 0) != 0) {
            (VOID)WdfTimerStart(ctx->WatchdogTimer, WDF_REL_TIMEOUT_IN_MS(SW49410_WAKE_DELAY_MS));
        }
    }

    return STATUS_SUCCESS;
}

/* =========================================================================
 * Passive-Level GPIO 31 Interrupt Handler
 * ========================================================================= */

static BOOLEAN Sw49410EvtInterruptIsr(
    _In_ WDFINTERRUPT Interrupt,
    _In_ ULONG MessageID)
{
    WDFDEVICE device = WdfInterruptGetDevice(Interrupt);
    PSW49410_CTX ctx = Sw49410GetContext(device);
    SW49410_TOUCH_INFO info;
    NTSTATUS status;
    ULONG intrType;
    ULONG wakeupType;

    UNREFERENCED_PARAMETER(MessageID);

    if (InterlockedCompareExchange(&ctx->Ready, 0, 0) == 0) {
        return TRUE;
    }

    WdfWaitLockAcquire(ctx->IoLock, NULL);

    ctx->IrqCount++;
    InterlockedExchange(&ctx->LastIrqTickMs, Sw49410GetTimeMs());
    RtlZeroMemory(&info, sizeof(info));
    status = Sw49410SpiRead(ctx, REG_TC_IC_STATUS, &info, sizeof(info));
    if (NT_SUCCESS(status)) {
        ctx->LastTcStatus = info.TcStatus;
        intrType = (info.TcStatus >> 16) & 0x0FU;
        wakeupType = info.Flags & 0xFFU;

        if (intrType == INTR_TYPE_REPORT_PACKET && wakeupType == 0U) {
            Sw49410ProcessTouchPacket(ctx, &info);
        } else if (intrType == INTR_TYPE_BOOT_UP_DONE ||
                   intrType == INTR_TYPE_INIT_COMPLETE ||
                   intrType == INTR_TYPE_ABNORMAL_ERROR) {
            /* Panel/IC reset occurred -> re-enable U3 scanning immediately */
            if (InterlockedCompareExchange(&ctx->DisplayOn, 0, 0) != 0) {
                (VOID)Sw49410EnableScanning(ctx);
                ctx->ReinitCount++;
            }
        }
    }

    if (ctx->IrqCount <= 5U || (ctx->IrqCount % 100U) == 0U) {
        Sw49410FlushDiag(ctx);
    }

    WdfWaitLockRelease(ctx->IoLock);
    return TRUE;
}

/* =========================================================================
 * KMDF PnP & Power Callbacks
 * ========================================================================= */

static NTSTATUS Sw49410EvtPrepareHardware(
    _In_ WDFDEVICE Device,
    _In_ WDFCMRESLIST ResourcesRaw,
    _In_ WDFCMRESLIST ResourcesTranslated)
{
    PSW49410_CTX ctx = Sw49410GetContext(Device);
    ULONG count;
    ULONG i;

    UNREFERENCED_PARAMETER(ResourcesRaw);

    ctx->HasSpb = FALSE;
    ctx->HasResetGpio = FALSE;
    ctx->DiagStage = 1;

    count = WdfCmResourceListGetCount(ResourcesTranslated);
    for (i = 0; i < count; i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR desc = WdfCmResourceListGetDescriptor(ResourcesTranslated, i);
        if (desc == NULL) {
            continue;
        }
        if (desc->Type == CmResourceTypeConnection) {
            if (desc->u.Connection.Class == CM_RESOURCE_CONNECTION_CLASS_SERIAL &&
                desc->u.Connection.Type == CM_RESOURCE_CONNECTION_TYPE_SERIAL_SPI) {
                if (!ctx->HasSpb) {
                    ctx->SpbConnId.LowPart = desc->u.Connection.IdLowPart;
                    ctx->SpbConnId.HighPart = desc->u.Connection.IdHighPart;
                    ctx->HasSpb = TRUE;
                }
            } else if (desc->u.Connection.Class == CM_RESOURCE_CONNECTION_CLASS_GPIO &&
                       desc->u.Connection.Type == CM_RESOURCE_CONNECTION_TYPE_GPIO_IO) {
                if (!ctx->HasResetGpio) {
                    ctx->ResetGpioConnId.LowPart = desc->u.Connection.IdLowPart;
                    ctx->ResetGpioConnId.HighPart = desc->u.Connection.IdHighPart;
                    ctx->HasResetGpio = TRUE;
                }
            }
        }
    }

    if (!ctx->HasSpb) {
        ctx->DiagStage = 2;
        ctx->DiagLastStatus = STATUS_RESOURCE_TYPE_NOT_FOUND;
        Sw49410FlushDiag(ctx);
        return STATUS_RESOURCE_TYPE_NOT_FOUND;
    }

    InterlockedExchange(&ctx->DisplayOn, 1);
    if (ctx->DisplayNotifyHandle == NULL) {
        (VOID)PoRegisterPowerSettingCallback(
            WdfDeviceWdmGetDeviceObject(Device),
            &g_GuidConsoleDisplayState,
            Sw49410DisplayPowerCallback,
            ctx,
            &ctx->DisplayNotifyHandle);
    }

    Sw49410FlushDiag(ctx);
    return STATUS_SUCCESS;
}

static NTSTATUS Sw49410EvtReleaseHardware(
    _In_ WDFDEVICE Device,
    _In_ WDFCMRESLIST ResourcesTranslated)
{
    PSW49410_CTX ctx = Sw49410GetContext(Device);
    UNREFERENCED_PARAMETER(ResourcesTranslated);

    InterlockedExchange(&ctx->Ready, 0);
    InterlockedExchange(&ctx->DisplayOn, 0);

    if (ctx->DisplayNotifyHandle != NULL) {
        (VOID)PoUnregisterPowerSettingCallback(ctx->DisplayNotifyHandle);
        ctx->DisplayNotifyHandle = NULL;
    }

    if (ctx->WatchdogTimer != NULL) {
        (VOID)WdfTimerStop(ctx->WatchdogTimer, TRUE);
    }

    if (ctx->RecoveryWorkItem != NULL) {
        WdfWorkItemFlush(ctx->RecoveryWorkItem);
    }

    if (ctx->VhfHandle != NULL) {
        VhfDelete(ctx->VhfHandle, TRUE);
        ctx->VhfHandle = NULL;
        ctx->VhfStarted = FALSE;
    }

    if (ctx->SpbTarget != NULL) {
        WdfIoTargetClose(ctx->SpbTarget);
        WdfObjectDelete(ctx->SpbTarget);
        ctx->SpbTarget = NULL;
    }

    if (ctx->ResetGpioTarget != NULL) {
        WdfIoTargetClose(ctx->ResetGpioTarget);
        WdfObjectDelete(ctx->ResetGpioTarget);
        ctx->ResetGpioTarget = NULL;
    }

    return STATUS_SUCCESS;
}

static NTSTATUS Sw49410EvtD0Entry(
    _In_ WDFDEVICE Device,
    _In_ WDF_POWER_DEVICE_STATE PreviousState)
{
    PSW49410_CTX ctx = Sw49410GetContext(Device);
    NTSTATUS status;

    WdfWaitLockAcquire(ctx->IoLock, NULL);

    if (ctx->SpbTarget == NULL) {
        ctx->DiagStage = 5;
        status = Sw49410OpenConnTarget(Device, ctx->SpbConnId, GENERIC_READ | GENERIC_WRITE, &ctx->SpbTarget);
        if (!NT_SUCCESS(status)) {
            ctx->DiagLastStatus = status;
            Sw49410FlushDiag(ctx);
            WdfWaitLockRelease(ctx->IoLock);
            return status;
        }
        ctx->DiagStage = 6;
    }

    if (ctx->HasResetGpio && ctx->ResetGpioTarget == NULL) {
        ctx->DiagStage = 7;
        (VOID)Sw49410OpenConnTarget(Device, ctx->ResetGpioConnId, GENERIC_WRITE, &ctx->ResetGpioTarget);
    }

    RtlZeroMemory(ctx->Slots, sizeof(ctx->Slots));

    /* On resume from sleep/Dx, give the MIPI DSI panel time to finish power-up */
    if (PreviousState != WdfPowerDeviceD3Final) {
        Sw49410SleepMs(250);
    }

    status = Sw49410HardwareInit(ctx);
    if (!NT_SUCCESS(status)) {
        if (PreviousState == WdfPowerDeviceD3Final) {
            WdfWaitLockRelease(ctx->IoLock);
            return status;
        }
        /* Don't fail D0 resume permanently; let display-wake recovery retry */
        InterlockedExchange(&ctx->NeedsReinit, 1);
    }

    if (ctx->VhfHandle != NULL && !ctx->VhfStarted) {
        status = VhfStart(ctx->VhfHandle);
        if (!NT_SUCCESS(status)) {
            ctx->DiagStage = 60;
            ctx->DiagLastStatus = status;
            Sw49410FlushDiag(ctx);
            WdfWaitLockRelease(ctx->IoLock);
            return status;
        }
        ctx->VhfStarted = TRUE;
    }

    InterlockedExchange(&ctx->DisplayOn, 1);
    InterlockedExchange(&ctx->Ready, 1);
    ctx->DiagStage = 100;
    ctx->DiagLastStatus = STATUS_SUCCESS;
    Sw49410FlushDiag(ctx);

    if (ctx->WatchdogTimer != NULL) {
        (VOID)WdfTimerStart(ctx->WatchdogTimer, WDF_REL_TIMEOUT_IN_MS(SW49410_WATCHDOG_PERIOD_MS));
    }

    WdfWaitLockRelease(ctx->IoLock);
    return STATUS_SUCCESS;
}

static NTSTATUS Sw49410EvtD0Exit(
    _In_ WDFDEVICE Device,
    _In_ WDF_POWER_DEVICE_STATE TargetState)
{
    PSW49410_CTX ctx = Sw49410GetContext(Device);
    UNREFERENCED_PARAMETER(TargetState);

    InterlockedExchange(&ctx->Ready, 0);
    if (ctx->WatchdogTimer != NULL) {
        (VOID)WdfTimerStop(ctx->WatchdogTimer, FALSE);
    }
    WdfWaitLockAcquire(ctx->IoLock, NULL);
    Sw49410ReleaseAllSlots(ctx);
    WdfWaitLockRelease(ctx->IoLock);
    return STATUS_SUCCESS;
}

static NTSTATUS Sw49410EvtDeviceAdd(
    _In_ WDFDRIVER Driver,
    _Inout_ PWDFDEVICE_INIT DeviceInit)
{
    NTSTATUS status;
    WDF_PNPPOWER_EVENT_CALLBACKS pnpCallbacks;
    WDF_OBJECT_ATTRIBUTES devAttrs;
    WDF_INTERRUPT_CONFIG irqCfg;
    WDFDEVICE device;
    PSW49410_CTX ctx;
    VHF_CONFIG vhfCfg;

    UNREFERENCED_PARAMETER(Driver);

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnpCallbacks);
    pnpCallbacks.EvtDevicePrepareHardware = Sw49410EvtPrepareHardware;
    pnpCallbacks.EvtDeviceReleaseHardware = Sw49410EvtReleaseHardware;
    pnpCallbacks.EvtDeviceD0Entry         = Sw49410EvtD0Entry;
    pnpCallbacks.EvtDeviceD0Exit          = Sw49410EvtD0Exit;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnpCallbacks);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&devAttrs, SW49410_CTX);
    status = WdfDeviceCreate(&DeviceInit, &devAttrs, &device);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    ctx = Sw49410GetContext(device);
    RtlZeroMemory(ctx, sizeof(*ctx));
    ctx->Device = device;

    status = WdfWaitLockCreate(WDF_NO_OBJECT_ATTRIBUTES, &ctx->IoLock);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    {
        WDF_WORKITEM_CONFIG wiCfg;
        WDF_OBJECT_ATTRIBUTES wiAttrs;
        WDF_TIMER_CONFIG tmrCfg;
        WDF_OBJECT_ATTRIBUTES tmrAttrs;

        WDF_WORKITEM_CONFIG_INIT(&wiCfg, Sw49410EvtRecoveryWorkItem);
        WDF_OBJECT_ATTRIBUTES_INIT(&wiAttrs);
        wiAttrs.ParentObject = device;
        status = WdfWorkItemCreate(&wiCfg, &wiAttrs, &ctx->RecoveryWorkItem);
        if (!NT_SUCCESS(status)) {
            return status;
        }

        WDF_TIMER_CONFIG_INIT_PERIODIC(&tmrCfg, Sw49410EvtWatchdogTimer, SW49410_WATCHDOG_PERIOD_MS);
        WDF_OBJECT_ATTRIBUTES_INIT(&tmrAttrs);
        tmrAttrs.ParentObject = device;
        status = WdfTimerCreate(&tmrCfg, &tmrAttrs, &ctx->WatchdogTimer);
        if (!NT_SUCCESS(status)) {
            return status;
        }
    }

    /* Passive-level GPIO interrupt so we can perform synchronous SPB-SPI I/O directly */
    WDF_INTERRUPT_CONFIG_INIT(&irqCfg, Sw49410EvtInterruptIsr, NULL);
    irqCfg.PassiveHandling = TRUE;
    status = WdfInterruptCreate(device, &irqCfg, WDF_NO_OBJECT_ATTRIBUTES, &ctx->Interrupt);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    /* Create Virtual HID Framework (VHF) multitouch device */
    VHF_CONFIG_INIT(&vhfCfg, WdfDeviceWdmGetDeviceObject(device),
                    sizeof(g_HidReportDescriptor), (PUCHAR)g_HidReportDescriptor);
    vhfCfg.VhfClientContext = ctx;
    vhfCfg.VendorID = 0x1004U;   /* LG Electronics */
    vhfCfg.ProductID = 0x4941U;  /* SW49410 */
    vhfCfg.VersionNumber = 0x0100U;
    vhfCfg.EvtVhfAsyncOperationGetFeature  = Sw49410EvtVhfGetFeature;
    vhfCfg.EvtVhfAsyncOperationSetFeature  = Sw49410EvtVhfNoOp;
    vhfCfg.EvtVhfAsyncOperationWriteReport = Sw49410EvtVhfNoOp;

    status = VhfCreate(&vhfCfg, &ctx->VhfHandle);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    return STATUS_SUCCESS;
}

NTSTATUS DriverEntry(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG config;
    WDF_DRIVER_CONFIG_INIT(&config, Sw49410EvtDeviceAdd);
    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
}
