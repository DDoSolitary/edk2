/** @file
  OVMF ACPI Platform Driver for Microvm

  Copyright (C) 2015, Red Hat, Inc.
  Copyright (c) 2008 - 2014, Intel Corporation. All rights reserved.<BR>

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <IndustryStandard/IgvmData.h>
#include <IndustryStandard/Microvm.h>
#include <Library/AcpiPlatformLib.h>

#include "AcpiPlatform.h"

/**
  Effective entrypoint of Acpi Platform driver.

  @param  ImageHandle
  @param  SystemTable

  @return EFI_SUCCESS
  @return EFI_LOAD_ERROR
  @return EFI_OUT_OF_RESOURCES

**/
EFI_STATUS
EFIAPI
InstallAcpiTables (
  IN   EFI_ACPI_TABLE_PROTOCOL  *AcpiTable
  )
{
  EFI_STATUS  Status;
  UINT16      HostBridgeDevId;
  UINT32      IgvmAcpiPolicy;

  HostBridgeDevId = PcdGet16 (PcdOvmfHostBridgePciDevId);

  IgvmAcpiPolicy = IgvmGetAcpiPolicy ();
  if (IgvmAcpiPolicy == EFI_IGVM_ACPI_POLICY_OVERRIDE) {
    // Load pre-generated ACPI tables from the IGVM file
    return InstallIgvmTables (AcpiTable);
  } else if (IgvmAcpiPolicy == EFI_IGVM_ACPI_POLICY_RESTRICTED) {
    // Only load tables from trusted sources
    if (HostBridgeDevId == MICROVM_PSEUDO_DEVICE_ID) {
      // Generate minimal tables for microvm
      return InstallMicrovmTables (AcpiTable);
    } else {
      return EFI_UNSUPPORTED;
    }
  } else if (IgvmAcpiPolicy != EFI_IGVM_ACPI_POLICY_NONE) {
    // Do not try fallbacks in case of unknown policies as it is security sensitive
    return EFI_UNSUPPORTED;
  }

  Status = InstallQemuFwCfgTables (AcpiTable);

  return Status;
}
