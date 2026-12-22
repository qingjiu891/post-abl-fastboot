#include <Library/BaseLib.h>
#include <Library/PlatformMemoryMapLib.h>

/* Generated from stock xbl_config FDT. Values marked TODO must be
   reviewed against a verified SM8750 device before build. */
static ARM_MEMORY_REGION_DESCRIPTOR_EX gDeviceMemoryDescriptorEx[] = {
    { "NOMAP", 0x80000000, 0x01960000, AddMem, SYS_MEM, SYS_MEM_CAP, BsData, UNCACHED_UNBUFFERED_XN },
    { "RSRV0", 0x81960000, 0x000A0000, NoHob, SYS_MEM, SYS_MEM_CAP, BsData, WRITE_BACK_XN },
    { "XBL_DT", 0x81A00000, 0x00040000, NoHob, SYS_MEM, SYS_MEM_CAP, BsData, WRITE_BACK_XN },
    { "AOP", 0x81C00000, 0x000A0000, NoHob, SYS_MEM, SYS_MEM_CAP, BsData, UNCACHED_UNBUFFERED_XN },
    { "UEFI_Log", 0x81CE4000, 0x00010000, NoHob, SYS_MEM, SYS_MEM_CAP, BsData, UNCACHED_UNBUFFERED_XN },
    { "SMEM", 0x81D00000, 0x00200000, NoHob, SYS_MEM, SYS_MEM_CAP, BsData, UNCACHED_UNBUFFERED_XN },
    { "PDP_NS", 0x81F00000, 0x00100000, NoHob, SYS_MEM, SYS_MEM_CAP, BsData, NS_DEVICE },
    { "PvmFw", 0x824A0000, 0x00100000, NoHob, SYS_MEM, SYS_MEM_CAP, BsData, WRITE_BACK_XN },
    { "PIL_Reserved", 0x89E00000, 0x19700000, NoHob, SYS_MEM, SYS_MEM_CAP, BsData, UNCACHED_UNBUFFERED_XN },
    { "Global_SYNC", 0x82600000, 0x00100000, NoHob, SYS_MEM, SYS_MEM_CAP, BsData, UNCACHED_UNBUFFERED_XN },
    { "Display_Demura", 0xA3500000, 0x02C80000, NoHob, SYS_MEM, SYS_MEM_CAP, BsData, WRITE_BACK_XN },  /* TODO: cache-attributes=32 */
    { "UEFI_FD", 0xA7000000, 0x00400000, NoHob, SYS_MEM, SYS_MEM_CAP, BsData, WRITE_BACK_XN },  /* TODO: cache-attributes=2 */
    { "UEFI_FD_Reserved", 0xA7400000, 0x00200000, NoHob, SYS_MEM, SYS_MEM_CAP, BsData, WRITE_BACK_XN },  /* TODO: cache-attributes=2 */
    { "CPU_Vectors", 0xA7600000, 0x00001000, NoHob, SYS_MEM, SYS_MEM_CAP, BsData, WRITE_BACK_XN },  /* TODO: cache-attributes=2 */
    { "Info_Blk", 0xA7601000, 0x00001000, NoHob, SYS_MEM, SYS_MEM_CAP, BsData, WRITE_BACK_XN },
    { "MMU_PageTables", 0xA7602000, 0x00003000, NoHob, SYS_MEM, SYS_MEM_CAP, BsData, WRITE_BACK_XN },
    { "Log_Buffer", 0xA7605000, 0x00008000, NoHob, SYS_MEM, SYS_MEM_CAP, BsData, WRITE_BACK_XN },
    { "UEFI_Stack", 0xA760D000, 0x00040000, NoHob, SYS_MEM, SYS_MEM_CAP, BsData, WRITE_BACK_XN },
    { "SEC_Heap", 0xA764D000, 0x0008C000, NoHob, SYS_MEM, SYS_MEM_CAP, BsData, WRITE_BACK_XN },
    { "Sched_Heap", 0xA76D9000, 0x00400000, NoHob, SYS_MEM, SYS_MEM_CAP, BsData, WRITE_BACK_XN },
    { "FV_Region", 0xA7AD9000, 0x00400000, NoHob, SYS_MEM, SYS_MEM_CAP, BsData, WRITE_BACK_XN },
    { "UEFI_RESV", 0xA7ED9000, 0x00127000, NoHob, SYS_MEM, SYS_MEM_CAP, BsData, WRITE_BACK_XN },
    { "Kernel", 0xA8000000, 0x10000000, NoHob, SYS_MEM, SYS_MEM_CAP, BsData, WRITE_BACK_XN },
    { "XBL_Ramdump", 0xB8000000, 0x001C0000, NoHob, SYS_MEM, SYS_MEM_CAP, BsData, UNCACHED_UNBUFFERED_XN },
    { "DBI_Dump", 0xB81C0000, 0x05770000, AddMem, SYS_MEM, SYS_MEM_CAP, BsData, UNCACHED_UNBUFFERED_XN },
    { "DXE_Heap", 0xBE360000, 0x19CA0000, NoHob, SYS_MEM, SYS_MEM_CAP, BsData, WRITE_BACK_XN },
    { "Display_Reserved", 0xFC800000, 0x02B00000, NoHob, SYS_MEM, SYS_MEM_CAP, BsData, WRITE_BACK_XN },  /* TODO: cache-attributes=32 */
    { "Terminator", 0, 0, 0, 0, 0, 0, 0 }
};

ARM_MEMORY_REGION_DESCRIPTOR_EX *GetPlatformMemoryMap()
{
  return gDeviceMemoryDescriptorEx;
}
