/**
  Copyright (C) DuoWoA authors. All rights reserved.
  Copyright (C) Microsoft Corporation. All rights reserved.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Library/PcdLib.h>
#include <Library/DebugLib.h>
#include <Library/AcpiTableUpdateLib.h>
#include <Library/DeviceBootManagerLib.h>
#include <Library/PlatformBootManagerLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/SecureBootHandlerLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/MsBootOptionsLib.h>
#include <Library/BootGraphicsLib.h>
#include <Library/BootGraphics.h>
#include <Library/PrintLib.h>
#include <Library/BaseMemoryLib.h>
#include <Protocol/PciIo.h>
#include <Protocol/Usb2HostController.h>
#include <Protocol/UsbIo.h>
#include <Protocol/BlockIo.h>

#include <Configuration/BootDevices.h>

#include "BootManager.h"
VOID EFIAPI SapphireXnuBoot (VOID);    /* SapphireXnuBoot.c */

#define DP_NODE_LEN(Type)  { (UINT8)sizeof (Type), (UINT8)(sizeof (Type) >> 8) }

#pragma pack (1)
typedef struct {
  USB_CLASS_DEVICE_PATH       Keyboard;
  EFI_DEVICE_PATH_PROTOCOL    End;
} PLATFORM_USB_KEYBOARD;
#pragma pack ()

STATIC CONST PLATFORM_USB_KEYBOARD mUsbKeyboard = {
  //
  // USB_CLASS_DEVICE_PATH Keyboard
  //
  {
    {
      MESSAGING_DEVICE_PATH, MSG_USB_CLASS_DP,
      DP_NODE_LEN (USB_CLASS_DEVICE_PATH)
    },
    0xFFFF, // VendorId: any
    0xFFFF, // ProductId: any
    3,      // DeviceClass: HID
    1,      // DeviceSubClass: boot
    1       // DeviceProtocol: keyboard
  },

  //
  // EFI_DEVICE_PATH_PROTOCOL End
  //
  {
    END_DEVICE_PATH_TYPE, END_ENTIRE_DEVICE_PATH_SUBTYPE,
    DP_NODE_LEN (EFI_DEVICE_PATH_PROTOCOL)
  }
};

//
// Global Variables
//
STATIC UINTN XPos = 0;
STATIC UINTN YPos = 0;

//
// BDS Combo Message
//
STATIC CONST CHAR8 *ComboMessage = "[Volume Up] Boot Manager";

STATIC
BOOLEAN
IsUsbDevicePath (
  IN EFI_DEVICE_PATH_PROTOCOL *DevicePath
  )
{
  while ((DevicePath != NULL) && !IsDevicePathEndType (DevicePath)) {
    if ((DevicePathType (DevicePath) == MESSAGING_DEVICE_PATH) &&
        (DevicePathSubType (DevicePath) == MSG_USB_DP))
    {
      return TRUE;
    }
    DevicePath = NextDevicePathNode (DevicePath);
  }
  return FALSE;
}

STATIC CONST EFI_GUID mUfsLU0Guid = { 0x860845C1, 0xBE09, 0x4355, { 0x8B, 0xC1, 0x30, 0xD6, 0x4F, 0xF8, 0xE6, 0x3A } };
STATIC CONST EFI_GUID mUfsRPMBGuid = { 0x5397474E, 0xF75D, 0x44B3, { 0x8E, 0x57, 0xD9, 0x32, 0x4F, 0xCF, 0x6F, 0xE1 } };
STATIC CONST EFI_GUID mEspPartGuid = { 0x6FE7F2F4, 0xE67E, 0x4630, { 0xA1, 0x2C, 0x74, 0x05, 0xB1, 0x6F, 0x5C, 0xE9 } };

STATIC
BOOLEAN
IsUfsRpmbDevicePath (
  IN EFI_DEVICE_PATH_PROTOCOL *DevicePath
  )
{
  while ((DevicePath != NULL) && !IsDevicePathEndType (DevicePath)) {
    if ((DevicePathType (DevicePath) == HARDWARE_DEVICE_PATH) &&
        (DevicePathSubType (DevicePath) == HW_VENDOR_DP))
    {
      VENDOR_DEVICE_PATH *VenHw = (VENDOR_DEVICE_PATH *)DevicePath;
      if (CompareGuid (&VenHw->Guid, &mUfsRPMBGuid)) {
        return TRUE;
      }
    }

    DevicePath = NextDevicePathNode (DevicePath);
  }

  return FALSE;
}

STATIC
VOID
ProtectUfsRpmb (
  VOID
  )
{
  EFI_STATUS                 Status;
  UINTN                      HandleCount;
  EFI_HANDLE                 *Handles;
  UINTN                      Index;
  EFI_BLOCK_IO_PROTOCOL      *BlockIo;

  Status = gBS->LocateHandleBuffer (
                  ByProtocol,
                  &gEfiBlockIoProtocolGuid,
                  NULL,
                  &HandleCount,
                  &Handles
                  );
  if (!EFI_ERROR (Status) && (Handles != NULL)) {
    for (Index = 0; Index < HandleCount; Index++) {
      EFI_DEVICE_PATH_PROTOCOL *DevicePath = DevicePathFromHandle (Handles[Index]);
      if ((DevicePath != NULL) && IsUfsRpmbDevicePath (DevicePath)) {
        DEBUG ((EFI_D_WARN, "%a: Protecting UFS RPMB handle (LUN 4) from bus lock...\n", __FUNCTION__));
        gBS->DisconnectController (Handles[Index], NULL, NULL);
        Status = gBS->HandleProtocol (Handles[Index], &gEfiBlockIoProtocolGuid, (VOID **)&BlockIo);
        if (!EFI_ERROR (Status) && (BlockIo != NULL)) {
          gBS->UninstallProtocolInterface (Handles[Index], &gEfiBlockIoProtocolGuid, BlockIo);
        }
      }
    }
    FreePool (Handles);
  }
}

STATIC
BOOLEAN
IsUfsLun0DiskDevicePath (
  IN EFI_DEVICE_PATH_PROTOCOL *DevicePath
  )
{
  BOOLEAN IsLu0 = FALSE;

  while ((DevicePath != NULL) && !IsDevicePathEndType (DevicePath)) {
    if (DevicePathType (DevicePath) == MEDIA_DEVICE_PATH) {
      return FALSE;
    }

    if ((DevicePathType (DevicePath) == HARDWARE_DEVICE_PATH) &&
        (DevicePathSubType (DevicePath) == HW_VENDOR_DP))
    {
      VENDOR_DEVICE_PATH *VenHw = (VENDOR_DEVICE_PATH *)DevicePath;
      if (CompareGuid (&VenHw->Guid, &mUfsLU0Guid)) {
        IsLu0 = TRUE;
      }
    }

    if ((DevicePathType (DevicePath) == MESSAGING_DEVICE_PATH) &&
        (DevicePathSubType (DevicePath) == MSG_UFS_DP))
    {
      UFS_DEVICE_PATH *UfsDp = (UFS_DEVICE_PATH *)DevicePath;
      if (UfsDp->Lun == 0) {
        IsLu0 = TRUE;
      }
    }

    DevicePath = NextDevicePathNode (DevicePath);
  }

  return IsLu0;
}

STATIC
BOOLEAN
IsUfsEspDevicePath (
  IN EFI_DEVICE_PATH_PROTOCOL *DevicePath
  )
{
  BOOLEAN IsLu0 = FALSE;
  BOOLEAN IsEsp = FALSE;

  while ((DevicePath != NULL) && !IsDevicePathEndType (DevicePath)) {
    if ((DevicePathType (DevicePath) == HARDWARE_DEVICE_PATH) &&
        (DevicePathSubType (DevicePath) == HW_VENDOR_DP))
    {
      VENDOR_DEVICE_PATH *VenHw = (VENDOR_DEVICE_PATH *)DevicePath;
      if (CompareGuid (&VenHw->Guid, &mUfsLU0Guid)) {
        IsLu0 = TRUE;
      }
    }

    if ((DevicePathType (DevicePath) == MESSAGING_DEVICE_PATH) &&
        (DevicePathSubType (DevicePath) == MSG_UFS_DP))
    {
      UFS_DEVICE_PATH *UfsDp = (UFS_DEVICE_PATH *)DevicePath;
      if (UfsDp->Lun == 0) {
        IsLu0 = TRUE;
      }
    }

    if ((DevicePathType (DevicePath) == MEDIA_DEVICE_PATH) &&
        (DevicePathSubType (DevicePath) == MEDIA_HARDDRIVE_DP))
    {
      HARDDRIVE_DEVICE_PATH *Hd = (HARDDRIVE_DEVICE_PATH *)DevicePath;
      if ((Hd->PartitionNumber == 19) || CompareGuid ((EFI_GUID *)Hd->Signature, &mEspPartGuid)) {
        IsEsp = TRUE;
      }
    }

    DevicePath = NextDevicePathNode (DevicePath);
  }

  return (IsLu0 && IsEsp);
}

typedef struct _EFI_USB_PWR_CTRL_PROTOCOL EFI_USB_PWR_CTRL_PROTOCOL;

typedef EFI_STATUS (EFIAPI *EFI_USB_PWR_CTRL_SET_VBUS_EN) (
  IN UINT8   PortIndex,
  IN BOOLEAN Enable
  );

struct _EFI_USB_PWR_CTRL_PROTOCOL {
  UINT64                       Version;
  VOID                        *Reserved[9];
  EFI_USB_PWR_CTRL_SET_VBUS_EN SetVbusEn;
};

STATIC
VOID
EnsureUsbPower (
  VOID
  )
{
  EFI_STATUS                 Status;
  EFI_USB_PWR_CTRL_PROTOCOL *UsbPwrCtrl = NULL;
  STATIC EFI_GUID            UsbPwrCtrlProtocolGuid = {
    0xe07df17e, 0xe79e, 0x4150, { 0x93, 0x78, 0x50, 0x62, 0x3a, 0x14, 0x99, 0x4a }
  };

  // Enable 5V VBUS boost on Port 0
  Status = gBS->LocateProtocol (&UsbPwrCtrlProtocolGuid, NULL, (VOID **)&UsbPwrCtrl);
  if (!EFI_ERROR (Status) && (UsbPwrCtrl != NULL) && (UsbPwrCtrl->SetVbusEn != NULL)) {
    DEBUG ((EFI_D_WARN, "[USB] Ensuring 5V VBUS boost on Port 0...\n"));
    UsbPwrCtrl->SetVbusEn (0, TRUE);
    gBS->Stall (100000); // 100ms for power rail to stabilize
  }
}

VOID
PlatformConnectUsb (
  VOID
  )
{
  EFI_STATUS  Status;
  UINTN       HandleCount;
  EFI_HANDLE  *Handles;
  UINTN       Index;
  UINTN       Pass;

  DEBUG ((EFI_D_WARN, "[BDS] Connecting USB Controllers...\n"));

  // 0. Ensure 5V VBUS boost is powered for OTG drive
  EnsureUsbPower ();

  // 1. Connect PCI I/O controllers (attaches XhciDxe to XhciPciEmulation)
  Status = gBS->LocateHandleBuffer (
                  ByProtocol,
                  &gEfiPciIoProtocolGuid,
                  NULL,
                  &HandleCount,
                  &Handles
                  );
  if (!EFI_ERROR (Status) && (Handles != NULL)) {
    for (Index = 0; Index < HandleCount; Index++) {
      gBS->ConnectController (Handles[Index], NULL, NULL, TRUE);
    }
    FreePool (Handles);
  }

  // 2. Connect USB2 Host Controllers (attaches UsbBusDxe to XHCI)
  Status = gBS->LocateHandleBuffer (
                  ByProtocol,
                  &gEfiUsb2HcProtocolGuid,
                  NULL,
                  &HandleCount,
                  &Handles
                  );
  if (!EFI_ERROR (Status) && (Handles != NULL)) {
    for (Index = 0; Index < HandleCount; Index++) {
      gBS->ConnectController (Handles[Index], NULL, NULL, TRUE);
    }
    FreePool (Handles);
  }

  // 3. Multi-pass connect: UsbIo -> UsbKb/UsbMassStorage -> BlockIo -> PartitionDxe -> FatDxe
  for (Pass = 0; Pass < 3; Pass++) {
    gBS->Stall (150000);

    // Connect all UsbIo handles (attaches UsbMassStorageDxe and UsbKbDxe)
    Status = gBS->LocateHandleBuffer (
                    ByProtocol,
                    &gEfiUsbIoProtocolGuid,
                    NULL,
                    &HandleCount,
                    &Handles
                    );
    if (!EFI_ERROR (Status) && (Handles != NULL)) {
      for (Index = 0; Index < HandleCount; Index++) {
        gBS->ConnectController (Handles[Index], NULL, NULL, TRUE);
      }
      FreePool (Handles);
    }

    // Connect USB BlockIo handles (attaches PartitionDxe, DiskIoDxe, FatDxe)
    // Connect USB BlockIo handles (attaches PartitionDxe, DiskIoDxe, FatDxe for USB only)
    Status = gBS->LocateHandleBuffer (
                    ByProtocol,
                    &gEfiBlockIoProtocolGuid,
                    NULL,
                    &HandleCount,
                    &Handles
                    );
    if (!EFI_ERROR (Status) && (Handles != NULL)) {
      for (Index = 0; Index < HandleCount; Index++) {
        EFI_DEVICE_PATH_PROTOCOL *DevicePath = DevicePathFromHandle (Handles[Index]);
        if ((DevicePath != NULL) && IsUsbDevicePath (DevicePath)) {
          gBS->ConnectController (Handles[Index], NULL, NULL, TRUE);
        }
      }
      FreePool (Handles);
    }

    // Connect Console In (attaches ConPlatform / ConSplitter to all SimpleTextIn handles)
    Status = gBS->LocateHandleBuffer (
                    ByProtocol,
                    &gEfiSimpleTextInProtocolGuid,
                    NULL,
                    &HandleCount,
                    &Handles
                    );
    if (!EFI_ERROR (Status) && (Handles != NULL)) {
      for (Index = 0; Index < HandleCount; Index++) {
        gBS->ConnectController (Handles[Index], NULL, NULL, TRUE);
      }
      FreePool (Handles);
    }
  }
}

VOID
PlatformConnectStorage (
  VOID
  )
{
  EFI_STATUS  Status;
  UINTN       HandleCount;
  EFI_HANDLE  *Handles;
  UINTN       Index;

  DEBUG ((EFI_D_WARN, "[BDS] Connecting internal UFS LUN 0 storage...\n"));

  // Protect RPMB before connecting any controllers
  ProtectUfsRpmb ();

  // Pass 1: Connect raw LUN 0 disk (registers sda1..sda20 partition handles via PartitionDxe)
  Status = gBS->LocateHandleBuffer (
                  ByProtocol,
                  &gEfiBlockIoProtocolGuid,
                  NULL,
                  &HandleCount,
                  &Handles
                  );
  if (!EFI_ERROR (Status) && (Handles != NULL)) {
    for (Index = 0; Index < HandleCount; Index++) {
      EFI_DEVICE_PATH_PROTOCOL *DevicePath = DevicePathFromHandle (Handles[Index]);
      if ((DevicePath != NULL) && IsUfsLun0DiskDevicePath (DevicePath)) {
        DEBUG ((EFI_D_WARN, "[BDS] Connecting UFS LUN 0 raw disk (sda)...\n"));
        gBS->ConnectController (Handles[Index], NULL, NULL, TRUE);
      }
    }
    FreePool (Handles);
  }

  // Small delay for child partition registration to complete
  gBS->Stall (50000);

  // Protect RPMB again in case child drivers re-registered
  ProtectUfsRpmb ();

  // Pass 2: Connect sda19 ESP partition handle (attaches DiskIoDxe & FatDxe, mounting SimpleFileSystem)
  Status = gBS->LocateHandleBuffer (
                  ByProtocol,
                  &gEfiBlockIoProtocolGuid,
                  NULL,
                  &HandleCount,
                  &Handles
                  );
  if (!EFI_ERROR (Status) && (Handles != NULL)) {
    for (Index = 0; Index < HandleCount; Index++) {
      EFI_DEVICE_PATH_PROTOCOL *DevicePath = DevicePathFromHandle (Handles[Index]);
      if ((DevicePath != NULL) && IsUfsEspDevicePath (DevicePath)) {
        DEBUG ((EFI_D_WARN, "[BDS] Connecting UFS ESP partition (sda19)...\n"));
        gBS->ConnectController (Handles[Index], NULL, NULL, FALSE);
      }
    }
    FreePool (Handles);
  }
}

VOID
EFIAPI
PlatformBootManagerBeforeConsole ()
{
  DEBUG ((EFI_D_WARN, "[BDS] BeforeConsole...\n"));

  // Signal End Of DXE
  EfiEventGroupSignal (&gEfiEndOfDxeEventGroupGuid);

  // Dispatch Deferred Images
  EfiBootManagerDispatchDeferredImages ();

  // Register Boot Options
  MsBootOptionsLibRegisterDefaultBootOptions ();

  // Connect USB Controllers for OTG Keyboard & Mass Storage
  PlatformConnectUsb ();

  // Connect internal UFS LUN 0 storage (attaches PartitionDxe & FatDxe to sda & sda19 ESP)
  PlatformConnectStorage ();

  // Register Console Variables
  EfiBootManagerUpdateConsoleVariable (ConIn,  (EFI_DEVICE_PATH_PROTOCOL *)&KeypadDevicePath,  NULL);
  EfiBootManagerUpdateConsoleVariable (ConIn,  (EFI_DEVICE_PATH_PROTOCOL *)&mUsbKeyboard,      NULL);
  EfiBootManagerUpdateConsoleVariable (ConOut, (EFI_DEVICE_PATH_PROTOCOL *)&DisplayDevicePath, NULL);
  EfiBootManagerUpdateConsoleVariable (ErrOut, (EFI_DEVICE_PATH_PROTOCOL *)&DisplayDevicePath, NULL);

  // Execute Secondary Before Console
  DeviceBootManagerBeforeConsole (NULL, NULL);
}

VOID
PostGopSetup (OUT EFI_GRAPHICS_OUTPUT_PROTOCOL **GopProtocol)
{
  EFI_STATUS                    Status;
  EFI_GRAPHICS_OUTPUT_PROTOCOL *LocalGopProtocol;

  // Verify Parameters
  if (GopProtocol == NULL) {
    return;
  }

  // Locate GOP Protocol
  Status = gBS->HandleProtocol (gST->ConsoleOutHandle, &gEfiGraphicsOutputProtocolGuid, (VOID *)&LocalGopProtocol);
  if (EFI_ERROR (Status) && Status != EFI_UNSUPPORTED) {
    DEBUG ((EFI_D_ERROR, "%a: Failed to Locate GOP Protocol from Handle! Status = %r\n", __FUNCTION__, Status));
    return;
  }

  // Check Status
  if (Status == EFI_UNSUPPORTED) {
    // Locate GOP Protocol
    Status = gBS->LocateProtocol (&gEfiGraphicsOutputProtocolGuid, NULL, (VOID *)&LocalGopProtocol);
    if (EFI_ERROR (Status)) {
      DEBUG ((EFI_D_ERROR, "%a: Failed to Locate GOP Protocol! Status = %r\n", __FUNCTION__, Status));
      return;
    }

    // Install GOP Protocol
    Status = gBS->InstallProtocolInterface (&gST->ConsoleOutHandle, &gEfiGraphicsOutputProtocolGuid, EFI_NATIVE_INTERFACE, LocalGopProtocol);
    if (EFI_ERROR (Status)) {
      DEBUG ((EFI_D_ERROR, "%a: Failed to Install GOP Protocol onto \"ConsoleOutHandle\"! Status = %r\n", __FUNCTION__, Status));
    }
  }

  // Pass GOP Protocol
  *GopProtocol = LocalGopProtocol;
}

VOID
EFIAPI
PlatformBootManagerAfterConsole ()
{
  EFI_STATUS                    Status      = EFI_SUCCESS;
  EFI_GRAPHICS_OUTPUT_PROTOCOL *GopProtocol = NULL;

  DEBUG ((EFI_D_WARN, "[BDS] AfterConsole...\n"));

  // Post Setup GOP
  PostGopSetup (&GopProtocol);

  // Display Boot Logo
  Status = DisplayBootGraphic (BG_SYSTEM_LOGO);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "%a: Failed to Display Boot Logo! Status = %r\n", __FUNCTION__, Status));
  }

  // Register Key Callback
  Status = RegisterKeyCallback ((EFI_DEVICE_PATH_PROTOCOL *)&KeypadDevicePath);
  if (!EFI_ERROR (Status) && GopProtocol != NULL) {
    // Set Screen Resolution
    UINT32 ScreenWidth  = GopProtocol->Mode->Info->HorizontalResolution;
    UINT32 ScreenHeight = GopProtocol->Mode->Info->VerticalResolution;

    // Set Combo Message Position
    XPos = (ScreenWidth - AsciiStrLen (ComboMessage) * EFI_GLYPH_WIDTH) / 2;
    YPos = ScreenHeight * 48 / 50;
  }

  // Execute Secondary After Console
  DeviceBootManagerAfterConsole ();
}

VOID
EFIAPI
PlatformBootManagerOnDemandConInConnect ()
{
  // Re-connect USB controllers to discover newly plugged OTG keyboards
  PlatformConnectUsb ();

  // Execute Secondary On Demand
  DeviceBootManagerOnDemandConInConnect ();
}

VOID
EFIAPI
PlatformBootManagerProcessBootCompletion (OUT EFI_BOOT_MANAGER_LOAD_OPTION *BootOption)
{
  return;
}

VOID
EFIAPI
PlatformBootManagerPriorityBoot (IN OUT UINT16 **BootNext)
{
  EFI_STATUS                   Status;
  EFI_BOOT_MANAGER_LOAD_OPTION LoadOption;
  BOOLEAN                      BootManagerFlag;

  // Unregister Key Callback
  UnregisterKeyCallback ();

  // If XNU payload container was supplied by BootShim, boot XNU directly!
  XNU_PAYLOAD_HEADER *XnuHeader = (XNU_PAYLOAD_HEADER *)XNU_PAYLOAD_BASE;
  if (XnuHeader->Magic == XNU_PAYLOAD_MAGIC && XnuHeader->Size <= XNU_PAYLOAD_MAX_SIZE) {
    DEBUG ((EFI_D_WARN, "[BDS] Found XNU payload at 0x%llx, launching SapphireXnuBoot()...\n", (UINT64)XNU_PAYLOAD_BASE));
    SapphireXnuBoot ();
  }

  // Get Boot Manager Flag
  BootManagerFlag = EnterBootManager ();
  if (BootManagerFlag == FALSE) {
    return;
  }

  // Get Boot Manager Load Option
  Status = MsBootOptionsLibGetBootManagerMenu (&LoadOption, NULL);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "%a: Failed to get Boot Manager Load Option! Status = %r", __FUNCTION__, Status));
    return;
  }

  // Execute Boot Manager Load Option
  EfiBootManagerBoot           (&LoadOption);
  DEBUG ((EFI_D_WARN, "[BDS] PriorityBoot: BootManager returned! Status = %r\n", LoadOption.Status));
  EfiBootManagerFreeLoadOption (&LoadOption);
}

VOID
EFIAPI
PlatformBootManagerWaitCallback (IN UINT16 TimeoutRemain)
{
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL Color;

  // Verify Combo Message Position
  if (XPos == 0 && YPos == 0) {
    return;
  }

  // Get Timeout Time
  UINT16 Timeout = PcdGet16 (PcdPlatformBootTimeOut);

  // Check Remaining Timeout
  if (TimeoutRemain == Timeout || TimeoutRemain == 0) {
    // Set Draw Color
    UINT8 DrawColor = (TimeoutRemain == Timeout) ? 0xFF : 0x00;

    // Set GOP Draw Color
    Color.Red = Color.Green = Color.Blue = DrawColor;

    // Print Combo Message
    AsciiPrintXY (XPos, YPos, &Color, NULL, ComboMessage);
  }
}

VOID
EFIAPI
PlatformBootManagerUnableToBoot ()
{
  EFI_STATUS Status;

  // Execute Secondary Unable To Boot
  DeviceBootManagerUnableToBoot ();

  // If no other OS booted, attempt XNU loader
  SapphireXnuBoot ();

  // Display No Boot OS Logo
  Status = DisplayBootGraphic (BG_NO_BOOT_OS);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "%a: Failed to Display No Boot OS Logo! Status = %r\n", __FUNCTION__, Status));
    Print (L"No Operating System Found! Please make sure that an OS is Installed.\n");
  }

  // Wait 10s
  gBS->Stall (10000000);

  // Shutdown
  gRT->ResetSystem (EfiResetShutdown, EFI_SUCCESS, 0, NULL);

  // Do Cpu Dead Loop
  CpuDeadLoop ();
}

VOID
EFIAPI
PlatformBootManagerBdsEntry ()
{
  EFI_STATUS Status;

  // Setup Secure Boot
  Status = SetupSecureBoot ();
  ASSERT_EFI_ERROR (Status);

  // Update ACPI Tables
  UpdateAcpiTables ();

  // Execute Secondary BDS Entry
  DeviceBootManagerBdsEntry ();

  // sapphire: boot XNU now
  SapphireXnuBoot ();
}
