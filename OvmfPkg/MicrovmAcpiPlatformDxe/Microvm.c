/** @file
  Generate ACPI tables for microvm

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <IndustryStandard/Acpi50.h>
#include <Library/AmlLib/AmlLib.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/FdtLib.h>
#include <Library/LocalApicLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/AcpiTable.h>
#include <Protocol/FdtClient.h>
#include <Protocol/MpService.h>

#include "AcpiPlatform.h"

#define IOAPIC_NUM_PINS  24

STATIC
EFI_STATUS
GetIoApicCount (
  IN   FDT_CLIENT_PROTOCOL  *FdtClient,
  OUT  UINT8                *IoApicCount
  )
{
  EFI_STATUS  Status;
  UINT8       Count;
  INT32       Node;

  Count = 0;
  for (Status = FdtClient->FindCompatibleNode (
                             FdtClient,
                             "intel,ce4100-ioapic",
                             &Node
                             );
       !EFI_ERROR (Status);
       Status = FdtClient->FindNextCompatibleNode (
                             FdtClient,
                             "intel,ce4100-ioapic",
                             Node,
                             &Node
                             ))
  {
    if (Count == 0xff) {
      return EFI_UNSUPPORTED;
    }

    Count++;
  }

  if (Status != EFI_NOT_FOUND) {
    return Status;
  }

  *IoApicCount = Count;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
GetFdtNodeReg (
  IN   FDT_CLIENT_PROTOCOL  *FdtClient,
  IN   INT32                Node,
  OUT  UINT32               *Address,
  OUT  UINT32               *Size
  )
{
  EFI_STATUS    Status;
  CONST UINT64  *Reg;
  UINT32        PropertySize;
  UINT64        Address64;
  UINT64        Size64;

  Status = FdtClient->GetNodeProperty (
                        FdtClient,
                        Node,
                        "reg",
                        (CONST VOID **)&Reg,
                        &PropertySize
                        );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  if (PropertySize != 2 * sizeof (UINT64)) {
    return EFI_INVALID_PARAMETER;
  }

  Address64 = Fdt64ToCpu (ReadUnaligned64 (&Reg[0]));
  Size64    = Fdt64ToCpu (ReadUnaligned64 (&Reg[1]));
  if ((Address64 > MAX_UINT32) || (Size64 > MAX_UINT32)) {
    return EFI_UNSUPPORTED;
  }

  if (Address != NULL) {
    *Address = (UINT32)Address64;
  }

  if (Size != NULL) {
    *Size = (UINT32)Size64;
  }

  return Status;
}

STATIC
EFI_STATUS
GetFdtNodeDmaCoherency (
  IN   FDT_CLIENT_PROTOCOL  *FdtClient,
  IN   INT32                Node,
  OUT  BOOLEAN              *IsDmaCoherent
  )
{
  EFI_STATUS  Status;
  CONST VOID  *Property;
  UINT32      PropertySize;

  Status = FdtClient->GetNodeProperty (
                        FdtClient,
                        Node,
                        "dma-coherent",
                        &Property,
                        &PropertySize
                        );
  if (!EFI_ERROR (Status)) {
    *IsDmaCoherent = TRUE;
  } else if (Status == EFI_NOT_FOUND) {
    *IsDmaCoherent = FALSE;
    Status         = EFI_SUCCESS;
  }

  return Status;
}

STATIC
EFI_STATUS
GetFdtNodeGsi (
  IN   FDT_CLIENT_PROTOCOL  *FdtClient,
  IN   INT32                Node,
  OUT  UINT32               *Gsi
  )
{
  EFI_STATUS    Status;
  EFI_STATUS    FindStatus;
  CONST UINT32  *Property;
  UINT32        PropertySize;
  UINT32        Phandle;
  UINT32        GsiBase;
  INT32         IoApicNode;

  Status = FdtClient->GetNodeProperty (
                        FdtClient,
                        Node,
                        "interrupt-parent",
                        (CONST VOID **)&Property,
                        &PropertySize
                        );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  if (PropertySize != sizeof (UINT32)) {
    return EFI_INVALID_PARAMETER;
  }

  Phandle = Fdt32ToCpu (ReadUnaligned32 (Property));

  GsiBase = 0;
  for (FindStatus = FdtClient->FindCompatibleNode (
                                 FdtClient,
                                 "intel,ce4100-ioapic",
                                 &IoApicNode
                                 );
       !EFI_ERROR (FindStatus);
       FindStatus = FdtClient->FindNextCompatibleNode (
                                 FdtClient,
                                 "intel,ce4100-ioapic",
                                 IoApicNode,
                                 &IoApicNode
                                 ))
  {
    Status = FdtClient->GetNodeProperty (
                          FdtClient,
                          IoApicNode,
                          "phandle",
                          (CONST VOID **)&Property,
                          &PropertySize
                          );
    if (EFI_ERROR (Status)) {
      return Status;
    }

    if (PropertySize != sizeof (UINT32)) {
      return EFI_INVALID_PARAMETER;
    }

    if (Phandle == Fdt32ToCpu (ReadUnaligned32 (Property))) {
      break;
    }

    GsiBase += IOAPIC_NUM_PINS;
  }

  if (EFI_ERROR (FindStatus)) {
    return FindStatus;
  }

  // Only support single interrupt
  Status = FdtClient->GetNodeProperty (
                        FdtClient,
                        Node,
                        "interrupts",
                        (CONST VOID **)&Property,
                        &PropertySize
                        );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  if (PropertySize != 2 * sizeof (UINT32)) {
    return EFI_INVALID_PARAMETER;
  }

  *Gsi = GsiBase + Fdt32ToCpu (ReadUnaligned32 (&Property[0]));

  return Status;
}

STATIC
VOID
InitializeAcpiHeader (
  IN   EFI_ACPI_DESCRIPTION_HEADER  *Header
  )
{
  CopyMem (Header->OemId, "BOCHS ", sizeof (Header->OemId));
  Header->OemTableId      = SIGNATURE_64 ('B', 'X', 'P', 'C', ' ', ' ', ' ', ' ');
  Header->OemRevision     = 1;
  Header->CreatorId       = SIGNATURE_32 ('B', 'X', 'P', 'C');
  Header->CreatorRevision = 1;
}

STATIC
EFI_STATUS
InstallMicrovmFadt (
  IN   EFI_ACPI_TABLE_PROTOCOL  *AcpiProtocol,
  OUT  UINTN                    *FadtKey
  )
{
  EFI_STATUS                                 Status;
  EFI_ACPI_5_0_FIXED_ACPI_DESCRIPTION_TABLE  *Fadt;

  Fadt = (EFI_ACPI_5_0_FIXED_ACPI_DESCRIPTION_TABLE *)AllocateZeroPool (sizeof (*Fadt));
  if (Fadt == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  InitializeAcpiHeader (&Fadt->Header);
  Fadt->Header.Signature = EFI_ACPI_5_0_FIXED_ACPI_DESCRIPTION_TABLE_SIGNATURE;
  Fadt->Header.Length    = sizeof (*Fadt);
  Fadt->Header.Revision  = EFI_ACPI_5_0_FIXED_ACPI_DESCRIPTION_TABLE_REVISION;
  Fadt->Flags            = EFI_ACPI_5_0_HW_REDUCED_ACPI;
  Fadt->Header.Checksum  = CalculateCheckSum8 ((CONST UINT8 *)Fadt, Fadt->Header.Length);

  Status = AcpiProtocol->InstallAcpiTable (
                           AcpiProtocol,
                           Fadt,
                           Fadt->Header.Length,
                           FadtKey
                           );
  if (EFI_ERROR (Status)) {
    ASSERT_EFI_ERROR (Status);
    goto Cleanup;
  }

Cleanup:
  FreePool (Fadt);

  return Status;
}

STATIC
EFI_STATUS
InstallMicrovmMadt (
  IN   EFI_ACPI_TABLE_PROTOCOL   *AcpiProtocol,
  IN   EFI_MP_SERVICES_PROTOCOL  *MpServices,
  IN   FDT_CLIENT_PROTOCOL       *FdtClient,
  OUT  UINTN                     *MadtKey
  )
{
  EFI_STATUS                                           Status;
  UINTN                                                LocalApicAddress;
  UINTN                                                ProcessorCount;
  UINTN                                                EnabledProcessorCount;
  UINT8                                                IoApicCount;
  UINTN                                                Size;
  EFI_ACPI_5_0_MULTIPLE_APIC_DESCRIPTION_TABLE_HEADER  *Madt;
  UINT8                                                *Cursor;
  EFI_PROCESSOR_INFORMATION                            ProcessorInfo;
  EFI_ACPI_5_0_PROCESSOR_LOCAL_APIC_STRUCTURE          *LocalApicEntry;
  EFI_ACPI_5_0_IO_APIC_STRUCTURE                       *IoApicEntry;
  EFI_ACPI_5_0_LOCAL_APIC_NMI_STRUCTURE                *NmiEntry;
  UINTN                                                Index;
  INT32                                                Node;

  LocalApicAddress = GetLocalApicBaseAddress ();
  if (LocalApicAddress > MAX_UINT32) {
    return EFI_UNSUPPORTED;
  }

  // Get processor and I/O APIC count to calculate size of the MADT

  Status = MpServices->GetNumberOfProcessors (
                         MpServices,
                         &ProcessorCount,
                         &EnabledProcessorCount
                         );
  if (EFI_ERROR (Status)) {
    ASSERT_EFI_ERROR (Status);
    return Status;
  }

  // x2APIC not supported
  if (ProcessorCount >= 0xff) {
    DEBUG ((
      DEBUG_ERROR,
      "%a: too many processors: %u\n",
      __func__,
      (UINT32)ProcessorCount
      ));
    return EFI_UNSUPPORTED;
  }

  Status = GetIoApicCount (FdtClient, &IoApicCount);
  if (EFI_ERROR (Status)) {
    ASSERT_EFI_ERROR (Status);
    return Status;
  }

  Size = sizeof (*Madt) +
         ProcessorCount * sizeof (*LocalApicEntry) +
         IoApicCount * sizeof (*IoApicEntry) +
         sizeof (*NmiEntry);
  Madt = (EFI_ACPI_5_0_MULTIPLE_APIC_DESCRIPTION_TABLE_HEADER *)AllocateZeroPool (Size);
  if (Madt == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  InitializeAcpiHeader (&Madt->Header);
  Madt->Header.Signature = EFI_ACPI_5_0_MULTIPLE_APIC_DESCRIPTION_TABLE_SIGNATURE;
  Madt->Header.Length    = Size;
  Madt->Header.Revision  = EFI_ACPI_5_0_MULTIPLE_APIC_DESCRIPTION_TABLE_REVISION;
  Madt->LocalApicAddress = (UINT32)LocalApicAddress;

  Cursor = (UINT8 *)(Madt + 1);

  // Append local APIC entries
  for (Index = 0; Index < ProcessorCount; Index++) {
    Status = MpServices->GetProcessorInfo (MpServices, Index, &ProcessorInfo);
    if (EFI_ERROR (Status)) {
      ASSERT_EFI_ERROR (Status);
      goto Cleanup;
    }

    if (ProcessorInfo.ProcessorId >= 0xff) {
      Status = EFI_UNSUPPORTED;
      DEBUG ((
        DEBUG_ERROR,
        "%a: APIC ID too large: %u\n",
        __func__,
        (UINT32)ProcessorInfo.ProcessorId
        ));
      goto Cleanup;
    }

    LocalApicEntry                  = (EFI_ACPI_5_0_PROCESSOR_LOCAL_APIC_STRUCTURE *)Cursor;
    LocalApicEntry->Type            = EFI_ACPI_5_0_PROCESSOR_LOCAL_APIC;
    LocalApicEntry->Length          = sizeof (*LocalApicEntry);
    LocalApicEntry->AcpiProcessorId = (UINT8)Index;
    LocalApicEntry->ApicId          = (UINT8)ProcessorInfo.ProcessorId;

    if ((ProcessorInfo.StatusFlag & PROCESSOR_ENABLED_BIT) != 0) {
      LocalApicEntry->Flags = EFI_ACPI_5_0_LOCAL_APIC_ENABLED;
    }

    Cursor += LocalApicEntry->Length;
  }

  // Append I/O APIC entries
  for (Index = 0; Index < IoApicCount; Index++) {
    if (Index == 0) {
      Status = FdtClient->FindCompatibleNode (FdtClient, "intel,ce4100-ioapic", &Node);
    } else {
      Status = FdtClient->FindNextCompatibleNode (FdtClient, "intel,ce4100-ioapic", Node, &Node);
    }

    if (EFI_ERROR (Status)) {
      ASSERT_EFI_ERROR (Status);
      goto Cleanup;
    }

    IoApicEntry                            = (EFI_ACPI_5_0_IO_APIC_STRUCTURE *)Cursor;
    IoApicEntry->Type                      = EFI_ACPI_5_0_IO_APIC;
    IoApicEntry->Length                    = sizeof (*IoApicEntry);
    IoApicEntry->IoApicId                  = (UINT8)Index;
    IoApicEntry->GlobalSystemInterruptBase = Index * IOAPIC_NUM_PINS;

    Status = GetFdtNodeReg (FdtClient, Node, &IoApicEntry->IoApicAddress, NULL);
    if (EFI_ERROR (Status)) {
      ASSERT_EFI_ERROR (Status);
      goto Cleanup;
    }

    Cursor += IoApicEntry->Length;
  }

  // Append a conventional NMI entry for LINT1
  NmiEntry                  = (EFI_ACPI_5_0_LOCAL_APIC_NMI_STRUCTURE *)Cursor;
  NmiEntry->Type            = EFI_ACPI_5_0_LOCAL_APIC_NMI;
  NmiEntry->Length          = sizeof (*NmiEntry);
  NmiEntry->AcpiProcessorId = 0xff;
  NmiEntry->LocalApicLint   = 1;
  Cursor                   += NmiEntry->Length;

  Madt->Header.Checksum = CalculateCheckSum8 ((CONST UINT8 *)Madt, Madt->Header.Length);

  Status = AcpiProtocol->InstallAcpiTable (
                           AcpiProtocol,
                           Madt,
                           Madt->Header.Length,
                           MadtKey
                           );
  if (EFI_ERROR (Status)) {
    ASSERT_EFI_ERROR (Status);
    goto Cleanup;
  }

Cleanup:
  FreePool (Madt);

  return Status;
}

STATIC
EFI_STATUS
InstallMicrovmDsdt (
  IN   EFI_ACPI_TABLE_PROTOCOL  *AcpiProtocol,
  IN   FDT_CLIENT_PROTOCOL      *FdtClient,
  OUT  UINTN                    *DsdtKey
  )
{
  EFI_STATUS                   Status;
  EFI_STATUS                   FindStatus;
  AML_ROOT_NODE_HANDLE         AmlRootNode;
  AML_OBJECT_NODE_HANDLE       AmlScopeNode;
  AML_OBJECT_NODE_HANDLE       AmlDeviceNode;
  AML_OBJECT_NODE_HANDLE       AmlCrsNode;
  CHAR8                        DeviceName[AML_NAME_SEG_SIZE + 1];
  INT32                        FdtNode;
  UINTN                        Index;
  BOOLEAN                      IsDmaCoherent;
  UINT32                       MmioAddress;
  UINT32                       MmioSize;
  UINT32                       Gsi;
  EFI_ACPI_DESCRIPTION_HEADER  *Dsdt;

  AmlRootNode = NULL;
  Dsdt        = NULL;

  Status = AmlCodeGenDefinitionBlock ("DSDT", "BOCHS ", "BXPC    ", 1, &AmlRootNode);
  if (EFI_ERROR (Status)) {
    ASSERT_EFI_ERROR (Status);
    goto Cleanup;
  }

  Status = AmlCodeGenScope ("_SB", AmlRootNode, &AmlScopeNode);
  if (EFI_ERROR (Status)) {
    ASSERT_EFI_ERROR (Status);
    goto Cleanup;
  }

  // Add virtio mmio devices only
  Index = 0;
  for (FindStatus = FdtClient->FindCompatibleNode (
                                 FdtClient,
                                 "virtio,mmio",
                                 &FdtNode
                                 );
       !EFI_ERROR (FindStatus);
       FindStatus = FdtClient->FindNextCompatibleNode (
                                 FdtClient,
                                 "virtio,mmio",
                                 FdtNode,
                                 &FdtNode
                                 ))
  {
    if (Index > 99) {
      Status = EFI_OUT_OF_RESOURCES;
      ASSERT_EFI_ERROR (Status);
      goto Cleanup;
    }

    AsciiSPrint (DeviceName, sizeof (DeviceName), "VR%02u", (UINT32)Index);
    Index++;

    Status = AmlCodeGenDevice (DeviceName, AmlScopeNode, &AmlDeviceNode);
    if (EFI_ERROR (Status)) {
      ASSERT_EFI_ERROR (Status);
      goto Cleanup;
    }

    Status = AmlCodeGenNameString ("_HID", "LNRO0005", AmlDeviceNode, NULL);
    if (EFI_ERROR (Status)) {
      ASSERT_EFI_ERROR (Status);
      goto Cleanup;
    }

    Status = GetFdtNodeDmaCoherency (FdtClient, FdtNode, &IsDmaCoherent);
    if (EFI_ERROR (Status)) {
      ASSERT_EFI_ERROR (Status);
      goto Cleanup;
    }

    if (IsDmaCoherent) {
      Status = AmlCodeGenNameInteger ("_CCA", 1, AmlDeviceNode, NULL);
      if (EFI_ERROR (Status)) {
        ASSERT_EFI_ERROR (Status);
        goto Cleanup;
      }
    }

    Status = AmlCodeGenNameResourceTemplate ("_CRS", AmlDeviceNode, &AmlCrsNode);
    if (EFI_ERROR (Status)) {
      ASSERT_EFI_ERROR (Status);
      goto Cleanup;
    }

    Status = GetFdtNodeReg (FdtClient, FdtNode, &MmioAddress, &MmioSize);
    if (EFI_ERROR (Status)) {
      ASSERT_EFI_ERROR (Status);
      goto Cleanup;
    }

    Status = AmlCodeGenRdMemory32Fixed (TRUE, MmioAddress, MmioSize, AmlCrsNode, NULL);
    if (EFI_ERROR (Status)) {
      ASSERT_EFI_ERROR (Status);
      goto Cleanup;
    }

    Status = GetFdtNodeGsi (FdtClient, FdtNode, &Gsi);
    if (EFI_ERROR (Status)) {
      ASSERT_EFI_ERROR (Status);
      goto Cleanup;
    }

    Status = AmlCodeGenRdInterrupt (
               // Consumer
               TRUE,
               // Level-triggered
               FALSE,
               // Active-high
               FALSE,
               // Not shared
               FALSE,
               &Gsi,
               1,
               AmlCrsNode,
               NULL
               );
    if (EFI_ERROR (Status)) {
      ASSERT_EFI_ERROR (Status);
      goto Cleanup;
    }
  }

  if (FindStatus != EFI_NOT_FOUND) {
    Status = FindStatus;
    ASSERT_EFI_ERROR (Status);
    goto Cleanup;
  }

  Status = AmlSerializeDefinitionBlock (AmlRootNode, &Dsdt);
  if (EFI_ERROR (Status)) {
    ASSERT_EFI_ERROR (Status);
    goto Cleanup;
  }

  Status = AcpiProtocol->InstallAcpiTable (
                           AcpiProtocol,
                           Dsdt,
                           Dsdt->Length,
                           DsdtKey
                           );
  if (EFI_ERROR (Status)) {
    ASSERT_EFI_ERROR (Status);
    goto Cleanup;
  }

Cleanup:
  if (AmlRootNode != NULL) {
    AmlDeleteTree (AmlRootNode);
  }

  if (Dsdt != NULL) {
    FreePool (Dsdt);
  }

  return Status;
}

EFI_STATUS
EFIAPI
InstallMicrovmTables (
  IN   EFI_ACPI_TABLE_PROTOCOL  *AcpiProtocol
  )
{
  EFI_STATUS                Status;
  EFI_MP_SERVICES_PROTOCOL  *MpServices;
  FDT_CLIENT_PROTOCOL       *FdtClient;
  BOOLEAN                   FadtInstalled;
  UINTN                     FadtKey;
  BOOLEAN                   MadtInstalled;
  UINTN                     MadtKey;
  BOOLEAN                   DsdtInstalled;
  UINTN                     DsdtKey;
  EFI_HANDLE                AcpiNotifyHandle;

  FadtInstalled = FALSE;
  MadtInstalled = FALSE;
  DsdtInstalled = FALSE;

  Status = gBS->LocateProtocol (
                  &gEfiMpServiceProtocolGuid,
                  NULL,
                  (VOID **)&MpServices
                  );
  if (EFI_ERROR (Status)) {
    ASSERT_EFI_ERROR (Status);
    goto Error;
  }

  Status = gBS->LocateProtocol (
                  &gFdtClientProtocolGuid,
                  NULL,
                  (VOID **)&FdtClient
                  );
  if (EFI_ERROR (Status)) {
    ASSERT_EFI_ERROR (Status);
    goto Error;
  }

  // Install a mostly empty FADT with HW_REDUCED_ACPI set
  Status = InstallMicrovmFadt (AcpiProtocol, &FadtKey);
  if (EFI_ERROR (Status)) {
    goto Error;
  }

  FadtInstalled = TRUE;

  // Install a MADT with local APIC information from MP Services and I/O APIC information form etc/fdt
  Status = InstallMicrovmMadt (AcpiProtocol, MpServices, FdtClient, &MadtKey);
  if (EFI_ERROR (Status)) {
    goto Error;
  }

  MadtInstalled = TRUE;

  // Install a minimal DSDT with only virtio-mmio devices
  Status = InstallMicrovmDsdt (AcpiProtocol, FdtClient, &DsdtKey);
  if (EFI_ERROR (Status)) {
    goto Error;
  }

  DsdtInstalled = TRUE;

  AcpiNotifyHandle = NULL;
  Status           = gBS->InstallProtocolInterface (
                            &AcpiNotifyHandle,
                            &gQemuAcpiTableNotifyProtocolGuid,
                            EFI_NATIVE_INTERFACE,
                            NULL
                            );
  if (EFI_ERROR (Status)) {
    ASSERT_EFI_ERROR (Status);
    goto Error;
  }

  return Status;

Error:
  if (DsdtInstalled) {
    AcpiProtocol->UninstallAcpiTable (AcpiProtocol, DsdtKey);
  }

  if (MadtInstalled) {
    AcpiProtocol->UninstallAcpiTable (AcpiProtocol, MadtKey);
  }

  if (FadtInstalled) {
    AcpiProtocol->UninstallAcpiTable (AcpiProtocol, FadtKey);
  }

  return Status;
}
