#include <ntddk.h>
#include <wdmsec.h>

#include "net/DeckAbi.h"

DRIVER_INITIALIZE DriverEntry;
static DRIVER_UNLOAD DeckUnload;
static DRIVER_DISPATCH DeckOpen;
static DRIVER_DISPATCH DeckClose;
static DRIVER_DISPATCH DeckControl;
static DRIVER_DISPATCH DeckUnsupported;

static const UNICODE_STRING deviceName = RTL_CONSTANT_STRING(L"\\Device\\VinylDeck");
static const UNICODE_STRING deviceLink = RTL_CONSTANT_STRING(L"\\DosDevices\\VinylDeck");
static const GUID deviceClass = {
    0xce4cb745, 0x628e, 0x40b3, { 0xa2, 0x71, 0x21, 0x5b, 0xd3, 0xb2, 0x78, 0xf6 }
};

C_ASSERT(sizeof(VinylDeckInfo) == 8 && sizeof(VinylDeckCounters) == 32);

typedef struct DeckState {
    KSPIN_LOCK lock;
    VinylDeckCounters counters;
} DeckState;

static NTSTATUS FinishRequest(PIRP irp, NTSTATUS status, ULONG_PTR bytes) {
    irp->IoStatus.Status = status;
    irp->IoStatus.Information = bytes;
    IoCompleteRequest(irp, IO_NO_INCREMENT);
    return status;
}

static NTSTATUS DeckOpen(PDEVICE_OBJECT device, PIRP irp) {
    UNREFERENCED_PARAMETER(device);
    PIO_STACK_LOCATION request = IoGetCurrentIrpStackLocation(irp);
    if (request->FileObject->FileName.Length != 0) {
        return FinishRequest(irp, STATUS_OBJECT_NAME_NOT_FOUND, 0);
    }
    return FinishRequest(irp, STATUS_SUCCESS, 0);
}

static NTSTATUS DeckClose(PDEVICE_OBJECT device, PIRP irp) {
    UNREFERENCED_PARAMETER(device);
    return FinishRequest(irp, STATUS_SUCCESS, 0);
}

static NTSTATUS DeckUnsupported(PDEVICE_OBJECT device, PIRP irp) {
    UNREFERENCED_PARAMETER(device);
    return FinishRequest(irp, STATUS_INVALID_DEVICE_REQUEST, 0);
}

static NTSTATUS DeckControl(PDEVICE_OBJECT device, PIRP irp) {
    PIO_STACK_LOCATION request = IoGetCurrentIrpStackLocation(irp);
    const ULONG code = request->Parameters.DeviceIoControl.IoControlCode;
    const ULONG inBytes = request->Parameters.DeviceIoControl.InputBufferLength;
    const ULONG outBytes = request->Parameters.DeviceIoControl.OutputBufferLength;
    void* buffer = irp->AssociatedIrp.SystemBuffer;
    DeckState* state = device->DeviceExtension;
    KIRQL previousIrql;
    ULONG_PTR written = 0;

    switch (code) {
    case VINYL_DECK_QUERY: {
        if (inBytes != 0) return FinishRequest(irp, STATUS_INVALID_PARAMETER, 0);
        if (outBytes < sizeof(VinylDeckInfo)) return FinishRequest(irp, STATUS_BUFFER_TOO_SMALL, 0);

        VinylDeckInfo* info = buffer;
        info->size = (uint32_t)sizeof(*info);
        info->version = VINYL_DECK_ABI_VERSION;
        written = sizeof(*info);
        break;
    }
    case VINYL_DECK_REPORT: {
        if (inBytes != sizeof(uint32_t) || outBytes != 0) {
            return FinishRequest(irp, STATUS_INVALID_PARAMETER, 0);
        }

        uint64_t* counter;
        switch (*(const uint32_t*)buffer) {
        case VINYL_DECK_HTTPS_PASSED: counter = &state->counters.httpsPassed; break;
        case VINYL_DECK_HTTPS_FAILED: counter = &state->counters.httpsFailed; break;
        case VINYL_DECK_BACKUP_SELECTED: counter = &state->counters.backupSelected; break;
        case VINYL_DECK_PRIMARY_RESTORED: counter = &state->counters.primaryRestored; break;
        default: return FinishRequest(irp, STATUS_INVALID_PARAMETER, 0);
        }

        KeAcquireSpinLock(&state->lock, &previousIrql);
        ++*counter;
        KeReleaseSpinLock(&state->lock, previousIrql);
        break;
    }
    case VINYL_DECK_COUNTERS: {
        if (inBytes != 0) return FinishRequest(irp, STATUS_INVALID_PARAMETER, 0);
        if (outBytes < sizeof(VinylDeckCounters)) return FinishRequest(irp, STATUS_BUFFER_TOO_SMALL, 0);

        KeAcquireSpinLock(&state->lock, &previousIrql);
        *(VinylDeckCounters*)buffer = state->counters;
        KeReleaseSpinLock(&state->lock, previousIrql);
        written = sizeof(VinylDeckCounters);
        break;
    }
    default:
        return FinishRequest(irp, STATUS_INVALID_DEVICE_REQUEST, 0);
    }
    return FinishRequest(irp, STATUS_SUCCESS, written);
}

static void DeckUnload(PDRIVER_OBJECT driver) {
    UNICODE_STRING link = deviceLink;
    IoDeleteSymbolicLink(&link);
    IoDeleteDevice(driver->DeviceObject);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING registryPath) {
    UNREFERENCED_PARAMETER(registryPath);
    for (ULONG i = 0; i <= IRP_MJ_MAXIMUM_FUNCTION; ++i) {
        driver->MajorFunction[i] = DeckUnsupported;
    }
    driver->MajorFunction[IRP_MJ_CREATE] = DeckOpen;
    driver->MajorFunction[IRP_MJ_CLEANUP] = DeckClose;
    driver->MajorFunction[IRP_MJ_CLOSE] = DeckClose;
    driver->MajorFunction[IRP_MJ_DEVICE_CONTROL] = DeckControl;
    driver->DriverUnload = DeckUnload;

    PDEVICE_OBJECT device = NULL;
    UNICODE_STRING name = deviceName;
    NTSTATUS status = IoCreateDeviceSecure(driver, sizeof(DeckState), &name, VINYL_DECK_DEVICE_TYPE,
                                           FILE_DEVICE_SECURE_OPEN, FALSE,
                                           &SDDL_DEVOBJ_SYS_ALL_ADM_ALL, &deviceClass, &device);
    if (!NT_SUCCESS(status)) return status;

    DeckState* state = device->DeviceExtension;
    KeInitializeSpinLock(&state->lock);

    UNICODE_STRING link = deviceLink;
    status = IoCreateSymbolicLink(&link, &name);
    if (!NT_SUCCESS(status)) {
        IoDeleteDevice(device);
        return status;
    }

    device->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}
