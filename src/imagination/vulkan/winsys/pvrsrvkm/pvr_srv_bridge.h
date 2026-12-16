/*
 * Copyright © 2022 Imagination Technologies Ltd.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice (including the next
 * paragraph) shall be included in all copies or substantial portions of the
 * Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */

#ifndef PVR_SRV_BRIDGE_H
#define PVR_SRV_BRIDGE_H

#include <stdbool.h>
#include <stdint.h>

#include "drm-uapi/drm.h"
#include "pvr_srv.h"
#include "pvr_types.h"
#include "util/macros.h"

/******************************************************************************
   Services bridges
 ******************************************************************************/

#define PVR_SRV_BRIDGE_SRVCORE 1UL

#define PVR_SRV_BRIDGE_SRVCORE_CONNECT 0UL
#define PVR_SRV_BRIDGE_SRVCORE_DISCONNECT 1UL
#define PVR_SRV_BRIDGE_SRVCORE_GETMULTICOREINFO 12U

#define PVR_SRV_BRIDGE_SYNC 2UL

#define PVR_SRV_BRIDGE_SYNC_ALLOCSYNCPRIMITIVEBLOCK 0UL
#define PVR_SRV_BRIDGE_SYNC_FREESYNCPRIMITIVEBLOCK 1UL
#define PVR_SRV_BRIDGE_SYNC_SYNCPRIMSET 2UL

#define PVR_SRV_BRIDGE_MM 6UL

#define PVR_SRV_BRIDGE_MM_PMRUNREFUNLOCKPMR 8UL
#define PVR_SRV_BRIDGE_MM_PHYSMEMNEWRAMBACKEDLOCKEDPMR 10UL
#define PVR_SRV_BRIDGE_MM_DEVMEMINTCTXCREATE 15UL
#define PVR_SRV_BRIDGE_MM_DEVMEMINTCTXDESTROY 16UL
#define PVR_SRV_BRIDGE_MM_DEVMEMINTHEAPCREATE 17UL
#define PVR_SRV_BRIDGE_MM_DEVMEMINTHEAPDESTROY 18UL
#define PVR_SRV_BRIDGE_MM_DEVMEMINTMAPPMR 19UL
#define PVR_SRV_BRIDGE_MM_DEVMEMINTUNMAPPMR 20UL
#define PVR_SRV_BRIDGE_MM_DEVMEMINTRESERVERANGE 21UL
#define PVR_SRV_BRIDGE_MM_DEVMEMINTUNRESERVERANGE 22UL
#define PVR_SRV_BRIDGE_MM_DEVMEMINTMAPPAGES 24UL
#define PVR_SRV_BRIDGE_MM_DEVMEMINTUNMAPPAGES 25UL
#define PVR_SRV_BRIDGE_MM_HEAPCFGHEAPCOUNT 30UL
#define PVR_SRV_BRIDGE_MM_HEAPCFGHEAPDETAILS 32UL
#define PVR_SRV_BRIDGE_MM_DEVMEMXINTRESERVERANGE 40UL
#define PVR_SRV_BRIDGE_MM_DEVMEMXINTUNRESERVERANGE 41UL
#define PVR_SRV_BRIDGE_MM_DEVMEMXINTMAPPAGES 42UL
#define PVR_SRV_BRIDGE_MM_DEVMEMXINTUNMAPPAGES 43UL
#define PVR_SRV_BRIDGE_MM_DEVMEMINTRESERVERANGE2 45UL
#define PVR_SRV_BRIDGE_MM_DEVMEMINTUNRESERVERANGE2 46UL
#define PVR_SRV_BRIDGE_MM_DEVMEMINTMAPPMR2 47UL
#define PVR_SRV_BRIDGE_MM_DEVMEMINTUNMAPPMR2 48UL

#define PVR_SRV_BRIDGE_DMABUF 11UL

#define PVR_SRV_BRIDGE_DMABUF_PHYSMEMIMPORTDMABUF 0UL
#define PVR_SRV_BRIDGE_DMABUF_PHYSMEMEXPORTDMABUF 2UL

#define PVR_SRV_BRIDGE_RGXTQ 128UL

#define PVR_SRV_BRIDGE_RGXTQ_RGXCREATETRANSFERCONTEXT 0UL
#define PVR_SRV_BRIDGE_RGXTQ_RGXDESTROYTRANSFERCONTEXT 1UL
#define PVR_SRV_BRIDGE_RGXTQ_RGXSUBMITTRANSFER2 3UL

#define PVR_SRV_BRIDGE_RGXCMP 129UL

#define PVR_SRV_BRIDGE_RGXCMP_RGXCREATECOMPUTECONTEXT 0UL
#define PVR_SRV_BRIDGE_RGXCMP_RGXDESTROYCOMPUTECONTEXT 1UL
#define PVR_SRV_BRIDGE_RGXCMP_RGXKICKCDM2 5UL

#define PVR_SRV_BRIDGE_RGXTA3D 130UL

#define PVR_SRV_BRIDGE_RGXTA3D_RGXCREATEHWRTDATASET 0UL
#define PVR_SRV_BRIDGE_RGXTA3D_RGXDESTROYHWRTDATASET 1UL
#define PVR_SRV_BRIDGE_RGXTA3D_RGXCREATEHWRTDATASET2 16UL
#define PVR_SRV_BRIDGE_RGXTA3D_RGXCREATEFREELIST 6UL
#define PVR_SRV_BRIDGE_RGXTA3D_RGXDESTROYFREELIST 7UL
#define PVR_SRV_BRIDGE_RGXTA3D_RGXCREATEFREELIST2 15UL
#define PVR_SRV_BRIDGE_RGXTA3D_RGXCREATERENDERCONTEXT 8UL
#define PVR_SRV_BRIDGE_RGXTA3D_RGXDESTROYRENDERCONTEXT 9UL
#define PVR_SRV_BRIDGE_RGXTA3D_RGXKICKTA3D2 12UL

/******************************************************************************
   DRM Services specific defines
 ******************************************************************************/
/* DRM command numbers, relative to DRM_COMMAND_BASE.
 * These defines must be prefixed with "DRM_".
 */
#define DRM_SRVKM_CMD 0U /* PVR Services command. */

/* PVR Sync commands */
#define DRM_SRVKM_SYNC_FORCE_SW_ONLY_CMD 2U

/* PVR Software Sync commands */
#define DRM_SRVKM_SW_SYNC_CREATE_FENCE_CMD 3U
#define DRM_SRVKM_SW_SYNC_INC_CMD 4U

/* PVR Services Render Device Init command */
#define DRM_SRVKM_INIT 5U /* PVR Services Render Device Init command. */

/* These defines must be prefixed with "DRM_IOCTL_". */
#define DRM_IOCTL_SRVKM_CMD \
   DRM_IOWR(DRM_COMMAND_BASE + DRM_SRVKM_CMD, struct drm_srvkm_cmd)
#define DRM_IOCTL_SRVKM_SYNC_FORCE_SW_ONLY_CMD \
   DRM_IO(DRM_COMMAND_BASE + DRM_SRVKM_SYNC_FORCE_SW_ONLY_CMD)
#define DRM_IOCTL_SRVKM_SW_SYNC_CREATE_FENCE_CMD                   \
   DRM_IOWR(DRM_COMMAND_BASE + DRM_SRVKM_SW_SYNC_CREATE_FENCE_CMD, \
            struct drm_srvkm_sw_sync_create_fence_data)
#define DRM_IOCTL_SRVKM_SW_SYNC_INC_CMD                  \
   DRM_IOR(DRM_COMMAND_BASE + DRM_SRVKM_SW_SYNC_INC_CMD, \
           struct drm_srvkm_sw_timeline_advance_data)
#define DRM_IOCTL_SRVKM_INIT \
   DRM_IOWR(DRM_COMMAND_BASE + DRM_SRVKM_INIT, struct drm_srvkm_init_data)

/* Vendor DDK 1.18 implements the sync API on /dev/pvr_sync, a misc device
 * rather than a DRM render node. Its ioctl numbers use misc major 0x64 and
 * do not carry DRM_COMMAND_BASE. The argument layouts are the same as the
 * upstream DRM structures above.
 */
#define PVR_SYNC_IOCTL_FORCE_SW_ONLY \
   _IO(0x64, 0x42)
#define PVR_SYNC_IOCTL_SW_CREATE_FENCE                            \
   _IOWR(0x64, 0x43, struct drm_srvkm_sw_sync_create_fence_data)
#define PVR_SYNC_IOCTL_SW_INC                                     \
   _IOR(0x64, 0x44, struct drm_srvkm_sw_timeline_advance_data)

/******************************************************************************
   Misc defines
 ******************************************************************************/

#define SUPPORT_RGX_SET_OFFSET BITFIELD_BIT(4U)
#define DEBUG_SET_OFFSET BITFIELD_BIT(10U)
#define SUPPORT_BUFFER_SYNC_SET_OFFSET BITFIELD_BIT(11U)
#define OPTIONS_BIT31 BITFIELD_BIT(31U)

/* The vendor DDK 1.18 kernel expects 0x80000010 (RGX_SET_OFFSET and bit 31).
 * DEBUG_SET_OFFSET and SUPPORT_BUFFER_SYNC_SET_OFFSET are not part of the
 * vendor build options and make SRVCORE_CONNECT fail with a build mismatch.
 */
#define RGX_BUILD_OPTIONS (SUPPORT_RGX_SET_OFFSET | OPTIONS_BIT31)

#define PVR_SRV_VERSION_MAJ 1U
#define PVR_SRV_VERSION_MIN 18U

#define PVR_SRV_VERSION                                              \
   (((uint32_t)((uint32_t)(PVR_SRV_VERSION_MAJ) & 0xFFFFU) << 16U) | \
    (((PVR_SRV_VERSION_MIN) & 0xFFFFU) << 0U))

#define PVR_SRV_VERSION_BUILD 6267915

/*! This flags gets set if the client is 64 Bit compatible. */
#define PVR_SRV_FLAGS_CLIENT_64BIT_COMPAT BITFIELD_BIT(5U)

#define DEVMEM_ANNOTATION_MAX_LEN 64U

#define PVR_SRV_SYNC_MAX 12U

#define PVR_BUFFER_FLAG_READ BITFIELD_BIT(0U)
#define PVR_BUFFER_FLAG_WRITE BITFIELD_BIT(1U)

/* clang-format off */
#define PVR_U8888_TO_U32(v1, v2, v3, v4)                                \
   (((v1) & 0xFFU) | (((v2) & 0xFFU) << 8U) | (((v3) & 0xFFU) << 16U) | \
    (((v4) & 0xFFU) << 24U))
/* clang-format on */

/******************************************************************************
   Services Boolean
 ******************************************************************************/

enum pvr_srv_bool {
   PVR_SRV_FALSE = 0,
   PVR_SRV_TRUE = 1,
   PVR_SRV_FORCE_ALIGN = 0x7fffffff
};

/******************************************************************************
   Service Error codes
 ******************************************************************************/

enum pvr_srv_error {
   PVR_SRV_OK,
   PVR_SRV_ERROR_RETRY = 25,
   PVR_SRV_ERROR_BRIDGE_CALL_FAILED = 37,
   PVR_SRV_ERROR_FORCE_I32 = 0x7fffffff
};

/******************************************************************************
   PVR_SRV_BRIDGE_SRVCORE_CONNECT structs
 ******************************************************************************/

struct pvr_srv_bridge_connect_cmd {
   uint32_t build_options;
   uint32_t DDK_build;
   uint32_t DDK_version;
   uint32_t flags;
} PACKED;

struct pvr_srv_bridge_connect_ret {
   uint64_t bvnc;
   enum pvr_srv_error error;
   uint32_t capability_flags;
   uint8_t kernel_arch;
} PACKED;

/******************************************************************************
   PVR_SRV_BRIDGE_SRVCORE_DISCONNECT struct
 ******************************************************************************/

struct pvr_srv_bridge_disconnect_ret {
   enum pvr_srv_error error;
} PACKED;

/******************************************************************************
   PVR_SRV_BRIDGE_SRVCORE_GETMULTICOREINFO structs
 ******************************************************************************/

struct pvr_srv_bridge_getmulticoreinfo_cmd {
   uint64_t caps;
   uint32_t caps_size;
} PACKED;

static_assert(sizeof(struct pvr_srv_bridge_getmulticoreinfo_cmd) == 12U,
              "GETMULTICOREINFO command ABI");

struct pvr_srv_bridge_getmulticoreinfo_ret {
   uint64_t caps;
   enum pvr_srv_error error;
   uint32_t num_cores;
} PACKED;

static_assert(sizeof(struct pvr_srv_bridge_getmulticoreinfo_ret) == 16U,
              "GETMULTICOREINFO return ABI");

/******************************************************************************
   PVR_SRV_BRIDGE_SYNC_ALLOCSYNCPRIMITIVEBLOCK struct
 ******************************************************************************/

struct pvr_srv_bridge_alloc_sync_primitive_block_ret {
   uint64_t handle;
   uint64_t pmr;
   enum pvr_srv_error error;
   uint32_t size;
   uint32_t addr;
} PACKED;

/******************************************************************************
   PVR_SRV_BRIDGE_SYNC_FREESYNCPRIMITIVEBLOCK structs
 ******************************************************************************/

struct pvr_srv_bridge_free_sync_primitive_block_cmd {
   uint64_t handle;
} PACKED;

struct pvr_srv_bridge_free_sync_primitive_block_ret {
   enum pvr_srv_error error;
} PACKED;

/******************************************************************************
   PVR_SRV_BRIDGE_SYNC_SYNCPRIMSET structs
 ******************************************************************************/

struct pvr_srv_bridge_sync_prim_set_cmd {
   uint64_t handle;
   uint32_t index;
   uint32_t value;
} PACKED;

struct pvr_srv_bridge_sync_prim_set_ret {
   enum pvr_srv_error error;
} PACKED;

/******************************************************************************
   PVR_SRV_BRIDGE_MM_DEVMEMINTCTXCREATE structs
 ******************************************************************************/

struct pvr_srv_devmem_int_ctx_create_cmd {
   uint8_t kernel_memory_ctx;
} PACKED;

struct pvr_srv_devmem_int_ctx_create_ret {
   uint64_t server_memctx;
   uint64_t server_memctx_data;
   enum pvr_srv_error error;
   uint32_t cpu_cache_line_size;
} PACKED;

/******************************************************************************
   PVR_SRV_BRIDGE_MM_DEVMEMINTCTXDESTROY structs
 ******************************************************************************/

struct pvr_srv_devmem_int_ctx_destroy_cmd {
   uint64_t server_memctx;
} PACKED;

struct pvr_srv_devmem_int_ctx_destroy_ret {
   enum pvr_srv_error error;
} PACKED;

/******************************************************************************
   PVR_SRV_BRIDGE_MM_HEAPCFGHEAPCOUNT structs
 ******************************************************************************/

struct pvr_srv_heap_count_cmd {
   uint32_t heap_config_index;
} PACKED;

struct pvr_srv_heap_count_ret {
   enum pvr_srv_error error;
   uint32_t heap_count;
} PACKED;

/******************************************************************************
   PVR_SRV_BRIDGE_MM_HEAPCFGHEAPDETAILS structs
 ******************************************************************************/

struct pvr_srv_heap_cfg_details_cmd {
   uint64_t buffer;
   uint32_t heap_config_index;
   uint32_t heap_index;
   uint32_t buffer_size;
} PACKED;

struct pvr_srv_heap_cfg_details_ret {
   pvr_dev_addr_t base_addr;
   uint64_t size;
   uint64_t reserved_size;
   uint64_t buffer;
   enum pvr_srv_error error;
   uint32_t log2_page_size;
   uint32_t log2_alignment;
} PACKED;

/******************************************************************************
   PVR_SRV_BRIDGE_MM_DEVMEMINTHEAPCREATE structs
 ******************************************************************************/

struct pvr_srv_devmem_int_heap_create_cmd {
   pvr_dev_addr_t base_addr;
   uint64_t size;
   uint64_t server_memctx;
   uint32_t heap_config_index;
   uint32_t heap_index;
   uint32_t log2_page_size;
} PACKED;

struct pvr_srv_devmem_int_heap_create_ret {
   uint64_t server_heap;
   enum pvr_srv_error error;
} PACKED;

/******************************************************************************
   PVR_SRV_BRIDGE_MM_DEVMEMINTHEAPDESTROY structs
 ******************************************************************************/

struct pvr_srv_devmem_int_heap_destroy_cmd {
   uint64_t server_heap;
} PACKED;

struct pvr_srv_devmem_int_heap_destroy_ret {
   enum pvr_srv_error error;
} PACKED;

/******************************************************************************
   PVR_SRV_BRIDGE_MM_DEVMEMINTRESERVERANGE structs
 ******************************************************************************/

struct pvr_srv_devmem_x_int_reserve_range_cmd {
   pvr_dev_addr_t addr;
   uint64_t size;
   uint64_t server_heap;
} PACKED;

struct pvr_srv_devmem_x_int_reserve_range_ret {
   uint64_t reservation;
   enum pvr_srv_error error;
} PACKED;

/******************************************************************************
   PVR_SRV_BRIDGE_MM_DEVMEMINTUNRESERVERANGE structs
 ******************************************************************************/

struct pvr_srv_bridge_in_devmem_x_int_unreserve_range_cmd {
   uint64_t reservation;
} PACKED;

struct pvr_srv_bridge_in_devmem_x_int_unreserve_range_ret {
   enum pvr_srv_error error;
} PACKED;

/******************************************************************************
   PVR_SRV_BRIDGE_MM_DEVMEMINTRESERVERANGE2 structs
 ******************************************************************************/

struct pvr_srv_devmem_int_reserve_range2_cmd {
   pvr_dev_addr_t addr;
   uint64_t size;
   uint64_t server_heap;
   uint64_t flags;
} PACKED;

struct pvr_srv_devmem_int_reserve_range2_ret {
   uint64_t reservation;
   enum pvr_srv_error error;
} PACKED;

/******************************************************************************
   PVR_SRV_BRIDGE_MM_DEVMEMINTUNRESERVERANGE2 structs
 ******************************************************************************/

struct pvr_srv_devmem_int_unreserve_range2_cmd {
   uint64_t reservation;
} PACKED;

struct pvr_srv_devmem_int_unreserve_range2_ret {
   enum pvr_srv_error error;
} PACKED;

/******************************************************************************
   PVR_SRV_BRIDGE_MM_DEVMEMINTMAPPMR2 structs
 ******************************************************************************/

struct pvr_srv_devmem_int_map_pmr2_cmd {
   uint64_t server_heap;
   uint64_t pmr;
   uint64_t reservation;
} PACKED;

struct pvr_srv_devmem_int_map_pmr2_ret {
   enum pvr_srv_error error;
} PACKED;

/******************************************************************************
   PVR_SRV_BRIDGE_MM_DEVMEMINTUNMAPPMR2 structs
 ******************************************************************************/

struct pvr_srv_devmem_int_unmap_pmr2_cmd {
   uint64_t reservation;
} PACKED;

struct pvr_srv_devmem_int_unmap_pmr2_ret {
   enum pvr_srv_error error;
} PACKED;

/******************************************************************************
   PVR_SRV_BRIDGE_MM_PHYSMEMNEWRAMBACKEDLOCKEDPMR structs
 ******************************************************************************/

struct pvr_srv_physmem_new_ram_backed_locked_pmr_cmd {
   uint64_t block_size;
   uint64_t mapping_table;
   uint64_t annotation;
   uint32_t annotation_size;
   uint32_t log2_page_size;
   uint32_t phy_blocks;
   uint32_t virt_blocks;
   uint32_t pdump_flags;
   uint32_t pid;
   uint64_t flags;
} PACKED;

struct pvr_srv_physmem_new_ram_backed_locked_pmr_ret {
   uint64_t pmr;
   enum pvr_srv_error error;
   uint64_t out_flags;
} PACKED;

/******************************************************************************
   PVR_SRV_BRIDGE_MM_PMRUNREFUNLOCKPMR structs
 ******************************************************************************/

struct pvr_srv_pmr_unref_unlock_pmr_cmd {
   uint64_t pmr;
} PACKED;

struct pvr_srv_pmr_unref_unlock_pmr_ret {
   enum pvr_srv_error error;
} PACKED;

/******************************************************************************
   PVR_SRV_BRIDGE_MM_DEVMEMINTMAPPAGES structs
 ******************************************************************************/

struct pvr_srv_devmem_x_int_map_pages_cmd {
   uint64_t pmr;
   uint64_t reservation;
   uint32_t page_count;
   uint32_t phys_page_offset;
   uint32_t virt_page_offset;
   uint64_t flags;
} PACKED;

struct pvr_srv_devmem_x_int_map_pages_ret {
   enum pvr_srv_error error;
} PACKED;

/******************************************************************************
   PVR_SRV_BRIDGE_MM_DEVMEMINTUNMAPPAGES structs
 ******************************************************************************/

struct pvr_srv_devmem_x_int_unmap_pages_cmd {
   uint64_t reservation;
   uint32_t page_count;
   uint32_t virt_page_offset;
} PACKED;

struct pvr_srv_devmem_x_int_unmap_pages_ret {
   enum pvr_srv_error error;
} PACKED;

/******************************************************************************
   PVR_SRV_BRIDGE_MM_DEVMEMINTMAPPMR structs
 ******************************************************************************/

struct pvr_srv_devmem_int_map_pmr_cmd {
   uint64_t server_heap;
   uint64_t pmr;
   uint64_t reservation;
   uint64_t flags;
} PACKED;

struct pvr_srv_devmem_int_map_pmr_ret {
   uint64_t mapping;
   enum pvr_srv_error error;
} PACKED;

/******************************************************************************
   PVR_SRV_BRIDGE_MM_DEVMEMINTUNMAPPMR structs
 ******************************************************************************/

struct pvr_srv_devmem_int_unmap_pmr_cmd {
   uint64_t mapping;
} PACKED;

struct pvr_srv_devmem_int_unmap_pmr_ret {
   enum pvr_srv_error error;
} PACKED;

/******************************************************************************
   PVR_SRV_BRIDGE_DMABUF_PHYSMEMIMPORTDMABUF structs
 ******************************************************************************/

struct pvr_srv_phys_mem_import_dmabuf_cmd {
   uint64_t name;
   int buffer_fd;
   uint32_t name_size;
   uint64_t flags;
} PACKED;

static_assert(sizeof(struct pvr_srv_phys_mem_import_dmabuf_cmd) == 24U,
              "PHYSMEMIMPORTDMABUF command ABI");

struct pvr_srv_phys_mem_import_dmabuf_ret {
   uint64_t align;
   uint64_t size;
   uint64_t pmr;
   enum pvr_srv_error error;
} PACKED;

/******************************************************************************
   PVR_SRV_BRIDGE_DMABUF_PHYSMEMEXPORTDMABUF structs
 ******************************************************************************/

struct pvr_srv_phys_mem_export_dmabuf_cmd {
   uint64_t pmr;
} PACKED;

struct pvr_srv_phys_mem_export_dmabuf_ret {
   enum pvr_srv_error error;
   int fd;
} PACKED;

/******************************************************************************
   PVR_SRV_BRIDGE_RGXTQ_RGXCREATETRANSFERCONTEXT structs
 ******************************************************************************/

/* DDK 1.18 RGXTQ func 0 is 40 bytes in / 28 bytes out. All handle and
 * pointer fields are 64-bit in the kernel ABI, even for 32-bit clients.
 */
struct pvr_srv_rgx_create_transfer_context_cmd {
   uint64_t robustness_address;
   uint64_t priv_data;
   uint64_t reset_framework_cmd;
   uint32_t context_flags;
   uint32_t priority;
   uint32_t reset_framework_cmd_size;
   uint32_t packed_ccb_size_u8888;
} PACKED;

struct pvr_srv_rgx_create_transfer_context_ret {
   uint64_t cli_pmr_mem;
   uint64_t transfer_context;
   uint64_t usc_pmr_mem;
   enum pvr_srv_error error;
} PACKED;

/******************************************************************************
   PVR_SRV_BRIDGE_RGXTQ_RGXDESTROYTRANSFERCONTEXT structs
 ******************************************************************************/

struct pvr_srv_rgx_destroy_transfer_context_cmd {
   uint64_t transfer_context;
} PACKED;

struct pvr_srv_rgx_destroy_transfer_context_ret {
   enum pvr_srv_error error;
} PACKED;

/******************************************************************************
   PVR_SRV_BRIDGE_RGXTQ_RGXSUBMITTRANSFER2 structs
 ******************************************************************************/

struct pvr_srv_rgx_submit_transfer2_cmd {
   uint64_t transfer_context;
   uint64_t client_update_count;
   uint64_t cmd_size;
   uint64_t sync_pmr_flags;
   uint64_t tq_prepare_flags;
   uint64_t update_sync_offset;
   uint64_t update_value;
   uint64_t fw_command;
   uint64_t update_fence_name;
   uint64_t sync_pmrs;
   uint64_t update_ufo_sync_prim_block;
   int32_t update_timeline_2d;
   int32_t update_timeline_3d;
   int32_t check_fence;
   uint32_t ext_job_ref;
   uint32_t prepare_count;
   uint32_t sync_pmr_count;
} PACKED;

struct pvr_srv_rgx_submit_transfer2_ret {
   enum pvr_srv_error error;
   int32_t update_fence_2d;
   int32_t update_fence_3d;
} PACKED;

/******************************************************************************
   PVR_SRV_BRIDGE_RGXCMP_RGXCREATECOMPUTECONTEXT structs
 ******************************************************************************/

/* DDK 1.18 RGXCMP func 0 is 56 bytes in / 12 bytes out. The kernel
 * dispatches fields in a different order than DDK 1.17 and uses 64-bit
 * handles/pointers for 32-bit clients too.
 */
struct pvr_srv_rgx_create_compute_context_cmd {
   uint64_t robustness_address;
   uint64_t priv_data;
   uint64_t reset_framework_cmd;
   uint64_t static_compute_context_state;
   uint32_t context_flags;
   /* RGX_CONTEXT_PRIORITY_... flags. */
   uint32_t priority;
   uint32_t reset_framework_cmd_size;
   uint32_t max_deadline_ms;
   uint32_t packed_ccb_size;
   uint32_t static_compute_context_state_size;
} PACKED;

struct pvr_srv_rgx_create_compute_context_ret {
   uint64_t compute_context;
   enum pvr_srv_error error;
} PACKED;

/******************************************************************************
   PVR_SRV_BRIDGE_RGXCMP_RGXDESTROYCOMPUTECONTEXT structs
 ******************************************************************************/

struct pvr_srv_rgx_destroy_compute_context_cmd {
   uint64_t compute_context;
} PACKED;

struct pvr_srv_rgx_destroy_compute_context_ret {
   enum pvr_srv_error error;
} PACKED;

/******************************************************************************
   PVR_SRV_BRIDGE_RGXCMP_RGXKICKCDM2 structs
 ******************************************************************************/

struct pvr_srv_rgx_kick_cdm2_cmd {
   uint64_t max_deadline_us;
   uint64_t compute_context;
   uint64_t client_update_offset;
   uint64_t client_update_value;
   uint64_t sync_pmr_flags;
   uint64_t cdm_cmd;
   uint64_t update_fence_name;
   uint64_t client_update_ufo_sync_prim_block;
   uint64_t sync_pmrs;
   int32_t check_fence;
   int32_t update_timeline;
   uint32_t client_update_count;
   uint32_t cmd_size;
   uint32_t ext_job_ref;
   uint32_t num_work_groups;
   uint32_t num_work_items;
   uint32_t pdump_flags;
   uint32_t sync_pmr_count;
} PACKED;

struct pvr_srv_rgx_kick_cdm2_ret {
   enum pvr_srv_error error;
   int32_t update_fence;
} PACKED;

/******************************************************************************
   PVR_SRV_BRIDGE_RGXTA3D_RGXCREATEHWRTDATASET structs
 ******************************************************************************/

struct pvr_srv_rgx_create_hwrt_dataset_cmd {
   uint64_t flipped_multi_sample_ctl;
   uint64_t multi_sample_ctl;
   /* DDK 1.18 stores all user-space pointers as 64-bit values, even for
    * 32-bit clients. The kernel bridge reads eight bytes for each pointer.
    */
   /* DDK 1.18 RGXCreateHWRTDataSet2() takes a type-42
    * DEVMEMINT_RESERVATION2 handle here instead of the macrotile array
    * pointer used by the stubbed RGXCreateHWRTDataSet().
    */
   uint64_t hwrt_reservation;
   /* ROGUE_FWIF_NUM_RTDATAS sized array. */
   uint64_t pm_mlist_dev_addrs;
   /* ROGUE_FWIF_NUM_GEOMDATAS sized array. */
   uint64_t rtc_dev_addrs;
   /* ROGUE_FWIF_NUM_RTDATAS sized array. */
   uint64_t rgn_header_dev_addrs;
   /* ROGUE_FWIF_NUM_GEOMDATAS sized array. */
   uint64_t tail_ptrs_dev_addrs;
   /* ROGUE_FWIF_NUM_GEOMDATAS sized array. */
   uint64_t vheap_table_dev_adds;
   /* ROGUE_FWIF_NUM_RTDATAS sized array of handles. */
   uint64_t hwrt_dataset;
   /* ROGUE_FW_MAX_FREELISTS size array of handles. */
   uint64_t free_lists;
   uint32_t isp_merge_lower_x;
   uint32_t isp_merge_lower_y;
   uint32_t isp_merge_scale_x;
   uint32_t isp_merge_scale_y;
   uint32_t isp_merge_upper_x;
   uint32_t isp_merge_upper_y;
   uint32_t isp_mtile_size;
   uint32_t mtile_stride;
   uint32_t ppp_screen;
   uint32_t rgn_header_size;
   uint32_t te_aa;
   uint32_t te_mtile1;
   uint32_t te_mtile2;
   uint32_t te_screen;
   uint32_t tpc_size;
   uint32_t tpc_stride;
   uint16_t max_rts;
} PACKED;

struct pvr_srv_rgx_create_hwrt_dataset_ret {
   /* ROGUE_FWIF_NUM_RTDATAS sized array of handles. */
   uint64_t hwrt_dataset;
   enum pvr_srv_error error;
} PACKED;

/******************************************************************************
   PVR_SRV_BRIDGE_RGXTA3D_RGXDESTROYHWRTDATASET structs
 ******************************************************************************/

struct pvr_srv_rgx_destroy_hwrt_dataset_cmd {
   uint64_t hwrt_dataset;
} PACKED;

struct pvr_srv_rgx_destroy_hwrt_dataset_ret {
   enum pvr_srv_error error;
} PACKED;

/******************************************************************************
   PVR_SRV_BRIDGE_RGXTA3D_RGXCREATEFREELIST structs
 ******************************************************************************/

struct pvr_srv_rgx_create_free_list_cmd {
   pvr_dev_addr_t free_list_dev_addr;
   uint64_t pmr_offset;
   uint64_t mem_ctx_priv_data;
   uint64_t free_list_pmr;
   uint64_t global_free_list;
   uint32_t grow_free_list_pages;
   uint32_t grow_param_threshold;
   uint32_t init_free_list_pages;
   uint32_t max_free_list_pages;
   uint8_t free_list_check;
} PACKED;

struct pvr_srv_rgx_create_free_list_ret {
   uint64_t cleanup_cookie;
   enum pvr_srv_error error;
} PACKED;

/******************************************************************************
   PVR_SRV_BRIDGE_RGXTA3D_RGXCREATEFREELIST2 structs
 ******************************************************************************/

/* DDK 1.18 bridge generator packs fields by descending size: the three
 * handles first, then the four u32s, then the bool. Total 41 bytes.
 */
struct pvr_srv_rgx_create_free_list2_cmd {
   uint64_t free_list_reservation;
   uint64_t mem_ctx_priv_data;
   uint64_t global_free_list;
   uint32_t grow_free_list_pages;
   uint32_t grow_param_threshold;
   uint32_t init_free_list_pages;
   uint32_t max_free_list_pages;
   uint8_t free_list_check;
} PACKED;

struct pvr_srv_rgx_create_free_list2_ret {
   uint64_t cleanup_cookie;
   enum pvr_srv_error error;
} PACKED;

/******************************************************************************
   PVR_SRV_BRIDGE_RGXTA3D_RGXDESTROYFREELIST structs
 ******************************************************************************/

struct pvr_srv_rgx_destroy_free_list_cmd {
   uint64_t cleanup_cookie;
} PACKED;

struct pvr_srv_rgx_destroy_free_list_ret {
   enum pvr_srv_error error;
} PACKED;

/******************************************************************************
   PVR_SRV_BRIDGE_RGXTA3D_RGXCREATERENDERCONTEXT structs
 ******************************************************************************/

/* DDK 1.18 RGXTA3D func 8 is 72 bytes in / 12 bytes out. */
struct pvr_srv_rgx_create_render_context_cmd {
   uint64_t vdm_callstack_addr;
   uint64_t robustness_address;
   uint64_t priv_data;
   uint64_t reset_framework_cmd;
   uint64_t static_render_context_state;
#define RGX_CONTEXT_FLAG_DISABLESLR BITFIELD_BIT(0U)
   uint32_t context_flags;
#define RGX_CONTEXT_PRIORITY_REALTIME UINT32_MAX
#define RGX_CONTEXT_PRIORITY_HIGH 2U
#define RGX_CONTEXT_PRIORITY_MEDIUM 1U
#define RGX_CONTEXT_PRIORITY_LOW 0U
   uint32_t priority;
   uint32_t reset_framework_cmd_size;
   uint32_t max_3d_deadline_ms;
   uint32_t max_ta_deadline_ms;
   uint32_t packed_ccb_size;
   uint32_t static_render_context_state_size;
   uint32_t call_stack_depth;
} PACKED;

struct pvr_srv_rgx_create_render_context_ret {
   uint64_t render_context;
   enum pvr_srv_error error;
} PACKED;

/******************************************************************************
   PVR_SRV_BRIDGE_RGXTA3D_RGXDESTROYRENDERCONTEXT structs
 ******************************************************************************/

struct pvr_srv_rgx_destroy_render_context_cmd {
   uint64_t render_context;
} PACKED;

struct pvr_srv_rgx_destroy_render_context_ret {
   enum pvr_srv_error error;
} PACKED;

/******************************************************************************
   PVR_SRV_BRIDGE_RGXTA3D_RGXKICKTA3D2 structs
 ******************************************************************************/

/* DDK 1.18 RGXKickTA3D2 is exactly 0x100 bytes in; the kernel rejects any
 * other in_size. The first 0xB0 bytes match newer DDKs, but the tail was
 * reorganised: fence/timeline FDs at 0xB0-0xBC, command sizes at
 * 0xC0/0xC4/0xF8, the three client sync counts at 0xC8/0xCC/0xD0, and the
 * four kick flags are single bytes at 0xFC-0xFF. The 12 bytes after the
 * struct are the start of the kernel's auxiliary data area (see bridge.c).
 */
struct pvr_srv_rgx_kick_ta3d2_cmd {
   uint64_t deadline;                          /* 0x000 */
   uint64_t hw_rt_dataset;                        /* 0x008 */
   uint64_t msaa_scratch_buffer;                  /* 0x010 */
   uint64_t pr_fence_ufo_sync_prim_block;         /* 0x018 */
   uint64_t render_ctx;                           /* 0x020 */
   uint64_t zs_buffer;                            /* 0x028 */
   uint64_t client_3d_update_sync_offset;     /* 0x030 */
   uint64_t client_3d_update_value;           /* 0x038 */
   uint64_t client_ta_fence_sync_offset;      /* 0x040 */
   uint64_t client_ta_fence_value;            /* 0x048 */
   uint64_t client_ta_update_sync_offset;     /* 0x050 */
   uint64_t client_ta_update_value;           /* 0x058 */
   uint64_t sync_pmr_flags;                   /* 0x060 */
   uint64_t cmd_3d;                            /* 0x068 */
   uint64_t cmd_3d_pr;                         /* 0x070 */
   uint64_t cmd_ta;                            /* 0x078 */
   uint64_t update_fence_name;                    /* 0x080 */
   uint64_t update_fence_name_3d;                 /* 0x088 */
   uint64_t client_3d_update_sync_prim_block;    /* 0x090 */
   uint64_t client_ta_fence_sync_prim_block;     /* 0x098 */
   uint64_t client_ta_update_sync_prim_block;    /* 0x0A0 */
   uint64_t sync_pmrs;                           /* 0x0A8 */
   int32_t check_fence;                        /* 0x0B0 */
   int32_t check_fence_3d;                     /* 0x0B4 */
   int32_t update_timeline;                    /* 0x0B8 */
   int32_t update_timeline_3d;                 /* 0x0BC */
   uint32_t cmd_3d_size;                       /* 0x0C0 */
   uint32_t cmd_3d_pr_size;                    /* 0x0C4 */
   uint32_t client_3d_update_count;            /* 0x0C8 */
   uint32_t client_ta_fence_count;             /* 0x0CC */
   uint32_t client_ta_update_count;            /* 0x0D0 */
   uint32_t ext_job_ref;                       /* 0x0D4 */
   uint32_t num_draw_calls;                    /* 0x0D8 */
   uint32_t num_indices;                       /* 0x0DC */
   uint32_t num_mrts;                          /* 0x0E0 */
   uint32_t pdump_flags;                       /* 0x0E4 */
   uint32_t client_pr_fence_ufo_sync_offset;   /* 0x0E8 */
   uint32_t client_pr_fence_value;             /* 0x0EC */
   uint32_t render_target_size;                /* 0x0F0 */
   uint32_t sync_pmr_count;                    /* 0x0F4 */
   uint32_t cmd_ta_size;                       /* 0x0F8 */
   uint8_t abort;                              /* 0x0FC */
   uint8_t kick_3d;                            /* 0x0FD */
   uint8_t kick_pr;                            /* 0x0FE */
   uint8_t kick_ta;                            /* 0x0FF */
} PACKED;

struct pvr_srv_rgx_kick_ta3d2_ret {
   enum pvr_srv_error error;
   int32_t update_fence;
   int32_t update_fence_3d;
} PACKED;

/******************************************************************************
   Ioctl structures
 ******************************************************************************/

/* Ioctl to pass cmd and ret structures. */
struct drm_srvkm_cmd {
   uint32_t bridge_id;
   uint32_t bridge_func_id;
   uint64_t in_data_ptr;
   uint64_t out_data_ptr;
   uint32_t in_data_size;
   uint32_t out_data_size;
};

/* Ioctl to initialize a module. */
struct drm_srvkm_init_data {
#define PVR_SRVKM_SERVICES_INIT 1U
#define PVR_SRVKM_SYNC_INIT 2U
   uint32_t init_module;
};

struct drm_srvkm_sw_sync_create_fence_data {
   char name[32];
   __s32 fence;
   __u32 pad;
   __u64 sync_pt_idx;
};

struct drm_srvkm_sw_timeline_advance_data {
   __u64 sync_pt_idx;
};

/******************************************************************************
   DRM helper enum
 ******************************************************************************/

enum pvr_srvkm_module_type {
   PVR_SRVKM_MODULE_TYPE_SERVICES = PVR_SRVKM_SERVICES_INIT,
   PVR_SRVKM_MODULE_TYPE_SYNC = PVR_SRVKM_SYNC_INIT,
};

/******************************************************************************
   Ioctl function prototypes
 ******************************************************************************/

VkResult pvr_srv_init_module(int fd, enum pvr_srvkm_module_type module);

VkResult pvr_srv_set_timeline_sw_only(int sw_timeline_fd);

VkResult pvr_srv_create_sw_fence(int sw_timeline_fd,
                                 int *new_fence_fd,
                                 uint64_t *sync_pt_idx);

VkResult pvr_srv_sw_sync_timeline_increment(int sw_timeline_fd,
                                            uint64_t *sync_pt_idx);

/******************************************************************************
   Bridge function prototypes
 ******************************************************************************/

VkResult pvr_srv_connection_create(int fd, uint64_t *const bvnc_out);
void pvr_srv_connection_destroy(int fd);

VkResult pvr_srv_get_multicore_info(int fd,
                                    uint32_t caps_size,
                                    uint64_t *caps,
                                    uint32_t *num_cores);

VkResult pvr_srv_alloc_sync_primitive_block(int fd,
                                            void **const handle_out,
                                            void **const pmr_out,
                                            uint32_t *const size_out,
                                            uint32_t *const addr_out);
void pvr_srv_free_sync_primitive_block(int fd, void *handle);
VkResult pvr_srv_set_sync_primitive(int fd,
                                    void *handle,
                                    uint32_t index,
                                    uint32_t value);

VkResult pvr_srv_get_heap_count(int fd, uint32_t *const heap_count_out);
VkResult pvr_srv_get_heap_details(int fd,
                                  uint32_t heap_index,
                                  uint32_t buffer_size,
                                  char *const buffer_out,
                                  pvr_dev_addr_t *const base_address_out,
                                  uint64_t *const size_out,
                                  uint64_t *const reserved_size_out,
                                  uint32_t *const log2_page_size_out);

VkResult pvr_srv_int_heap_create(int fd,
                                 pvr_dev_addr_t base_address,
                                 uint64_t size,
                                 uint32_t log2_page_size,
                                 uint32_t heap_index,
                                 void *server_memctx,
                                 void **const server_heap_out);
void pvr_srv_int_heap_destroy(int fd, void *server_heap);

VkResult pvr_srv_int_ctx_create(int fd,
                                void **const server_memctx_out,
                                void **const server_memctx_data_out);
void pvr_srv_int_ctx_destroy(int fd, void *server_memctx);

VkResult pvr_srv_int_reserve_addr(int fd,
                                  void *server_heap,
                                  pvr_dev_addr_t addr,
                                  uint64_t size,
                                  void **const reservation_out);
void pvr_srv_int_unreserve_addr(int fd, void *reservation);

VkResult pvr_srv_int_reserve_addr2(int fd,
                                   void *server_heap,
                                   pvr_dev_addr_t addr,
                                   uint64_t size,
                                   uint64_t flags,
                                   void **const reservation_out);
void pvr_srv_int_unreserve_addr2(int fd, void *reservation);
VkResult pvr_srv_int_map_pmr2(int fd,
                              void *server_heap,
                              void *pmr,
                              void *reservation);
void pvr_srv_int_unmap_pmr2(int fd, void *reservation);

VkResult pvr_srv_alloc_pmr(int fd,
                           uint64_t size,
                           uint64_t block_size,
                           uint32_t phy_blocks,
                           uint32_t virt_blocks,
                           uint32_t log2_page_size,
                           uint64_t flags,
                           uint32_t pid,
                           void **const pmr_out);
void pvr_srv_free_pmr(int fd, void *pmr);

VkResult pvr_srv_int_map_pages(int fd,
                               void *reservation,
                               void *pmr,
                               uint32_t page_count,
                               uint32_t phys_page_offset,
                               uint32_t virt_page_offset,
                               uint64_t flags);
void pvr_srv_int_unmap_pages(int fd,
                             void *reservation,
                             uint32_t virt_page_offset,
                             uint32_t page_count);

VkResult pvr_srv_int_map_pmr(int fd,
                             void *server_heap,
                             void *reservation,
                             void *pmr,
                             uint64_t flags,
                             void **const mapping_out);
void pvr_srv_int_unmap_pmr(int fd, void *mapping);

VkResult pvr_srv_physmem_import_dmabuf(int fd,
                                       int buffer_fd,
                                       uint64_t flags,
                                       void **const pmr_out,
                                       uint64_t *const size_out,
                                       uint64_t *const align_out);
VkResult pvr_srv_physmem_export_dmabuf(int fd, void *pmr, int *const fd_out);

VkResult
pvr_srv_rgx_create_compute_context(int fd,
                                   uint32_t priority,
                                   uint32_t reset_framework_cmd_size,
                                   uint8_t *reset_framework_cmd,
                                   void *priv_data,
                                   uint32_t static_compute_context_state_size,
                                   uint8_t *static_compute_context_state,
                                   uint32_t packed_ccb_size,
                                   uint32_t context_flags,
                                   uint64_t robustness_address,
                                   uint32_t max_deadline_ms,
                                   uint64_t *const compute_context_out);
void pvr_srv_rgx_destroy_compute_context(int fd, uint64_t compute_context);

VkResult pvr_srv_rgx_kick_compute2(int fd,
                                   void *compute_context,
                                   uint32_t client_update_count,
                                   void **client_update_ufo_sync_prim_block,
                                   uint32_t *client_update_offset,
                                   uint32_t *client_update_value,
                                   int32_t check_fence,
                                   int32_t update_timeline,
                                   uint32_t cmd_size,
                                   uint8_t *cdm_cmd,
                                   uint32_t ext_job_ref,
                                   uint32_t sync_pmr_count,
                                   uint32_t *sync_pmr_flags,
                                   void **sync_pmrs,
                                   uint32_t num_work_groups,
                                   uint32_t num_work_items,
                                   uint32_t pdump_flags,
                                   uint64_t max_deadline_us,
                                   char *update_fence_name,
                                   int32_t *const update_fence_out);

VkResult pvr_srv_rgx_create_transfer_context(int fd,
                                             uint32_t priority,
                                             uint32_t reset_framework_cmd_size,
                                             uint8_t *reset_framework_cmd,
                                             void *priv_data,
                                             uint32_t packed_ccb_size_u8888,
                                             uint32_t context_flags,
                                             uint64_t robustness_address,
                                             void **const cli_pmr_out,
                                             void **const usc_pmr_out,
                                             uint64_t *const transfer_context_out);
void pvr_srv_rgx_destroy_transfer_context(int fd, uint64_t transfer_context);
VkResult pvr_srv_rgx_submit_transfer2(int fd,
                                      void *transfer_context,
                                      uint32_t prepare_count,
                                      uint32_t *client_update_count,
                                      void ***update_ufo_sync_prim_block,
                                      uint32_t **update_sync_offset,
                                      uint32_t **update_value,
                                      int32_t check_fence,
                                      int32_t update_timeline_2d,
                                      int32_t update_timeline_3d,
                                      char *update_fence_name,
                                      uint32_t *cmd_size,
                                      uint8_t **fw_command,
                                      uint32_t *tq_prepare_flags,
                                      uint32_t ext_job_ref,
                                      uint32_t sync_pmr_count,
                                      uint32_t *sync_pmr_flags,
                                      void **sync_pmrs,
                                      int32_t *update_fence_2d_out,
                                      int32_t *update_fence_3d_out);

VkResult
pvr_srv_rgx_create_hwrt_dataset(int fd,
                                uint64_t flipped_multi_sample_ctl,
                                uint64_t multi_sample_ctl,
                                void *hwrt_reservation,
                                const pvr_dev_addr_t *pm_mlist_dev_addrs,
                                const pvr_dev_addr_t *rtc_dev_addrs,
                                const pvr_dev_addr_t *rgn_header_dev_addrs,
                                const pvr_dev_addr_t *tail_ptrs_dev_addrs,
                                const pvr_dev_addr_t *vheap_table_dev_adds,
                                const uint64_t *free_lists,
                                uint32_t isp_merge_lower_x,
                                uint32_t isp_merge_lower_y,
                                uint32_t isp_merge_scale_x,
                                uint32_t isp_merge_scale_y,
                                uint32_t isp_merge_upper_x,
                                uint32_t isp_merge_upper_y,
                                uint32_t isp_mtile_size,
                                uint32_t mtile_stride,
                                uint32_t ppp_screen,
                                uint32_t rgn_header_size,
                                uint32_t te_aa,
                                uint32_t te_mtile1,
                                uint32_t te_mtile2,
                                uint32_t te_screen,
                                uint32_t tpc_size,
                                uint32_t tpc_stride,
                                uint16_t max_rts,
                                uint64_t *hwrt_dataset_out);

void pvr_srv_rgx_destroy_hwrt_dataset(int fd, uint64_t hwrt_dataset);

VkResult pvr_srv_rgx_create_free_list(int fd,
                                      void *mem_ctx_priv_data,
                                      uint32_t max_free_list_pages,
                                      uint32_t init_free_list_pages,
                                      uint32_t grow_free_list_pages,
                                      uint32_t grow_param_threshold,
                                      void *global_free_list,
                                      enum pvr_srv_bool free_list_check,
                                      pvr_dev_addr_t free_list_dev_addr,
                                      void *free_list_pmr,
                                      uint64_t pmr_offset,
                                      void **const cleanup_cookie_out);

VkResult pvr_srv_rgx_create_free_list2(int fd,
                                       void *mem_ctx_priv_data,
                                       uint32_t max_free_list_pages,
                                       uint32_t init_free_list_pages,
                                       uint32_t grow_free_list_pages,
                                       uint32_t grow_param_threshold,
                                       uint64_t global_free_list,
                                       enum pvr_srv_bool free_list_check,
                                       void *free_list_reservation,
                                       uint64_t *const cleanup_cookie_out);

void pvr_srv_rgx_destroy_free_list(int fd, uint64_t cleanup_cookie);

VkResult
pvr_srv_rgx_create_render_context(int fd,
                                  uint32_t priority,
                                  pvr_dev_addr_t vdm_callstack_addr,
                                  uint32_t call_stack_depth,
                                  uint32_t reset_framework_cmd_size,
                                  uint8_t *reset_framework_cmd,
                                  void *priv_data,
                                  uint32_t static_render_context_state_size,
                                  uint8_t *static_render_context_state,
                                  uint32_t packed_ccb_size,
                                  uint32_t context_flags,
                                  uint64_t robustness_address,
                                  uint32_t max_geom_deadline_ms,
                                  uint32_t max_frag_deadline_ms,
                                  uint64_t *const render_context_out);

void pvr_srv_rgx_destroy_render_context(int fd, uint64_t render_context);

VkResult pvr_srv_rgx_kick_render2(int fd,
                                  void *render_ctx,
                                  uint32_t client_geom_fence_count,
                                  void **client_geom_fence_sync_prim_block,
                                  uint32_t *client_geom_fence_sync_offset,
                                  uint32_t *client_geom_fence_value,
                                  uint32_t client_geom_update_count,
                                  void **client_geom_update_sync_prim_block,
                                  uint32_t *client_geom_update_sync_offset,
                                  uint32_t *client_geom_update_value,
                                  uint32_t client_frag_update_count,
                                  void **client_frag_update_sync_prim_block,
                                  uint32_t *client_frag_update_sync_offset,
                                  uint32_t *client_frag_update_value,
                                  void *client_pr_fence_ufo_sync_prim_block,
                                  uint32_t client_pr_fence_ufo_sync_offset,
                                  uint32_t client_pr_fence_value,
                                  int32_t check_fence,
                                  int32_t update_timeline,
                                  int32_t *const update_fence_out,
                                  char *update_fence_name,
                                  int32_t check_fence_frag,
                                  int32_t update_timeline_frag,
                                  int32_t *const update_fence_frag_out,
                                  char *update_fence_name_frag,
                                  uint32_t cmd_geom_size,
                                  uint8_t *cmd_geom,
                                  uint32_t cmd_frag_pr_size,
                                  uint8_t *cmd_frag_pr,
                                  uint32_t cmd_frag_size,
                                  uint8_t *cmd_frag,
                                  uint32_t ext_job_ref,
                                  bool kick_geom,
                                  bool kick_pr,
                                  bool kick_frag,
                                  bool abort,
                                  uint32_t pdump_flags,
                                  void *hw_rt_dataset,
                                  void *zs_buffer,
                                  void *msaa_scratch_buffer,
                                  uint32_t sync_pmr_count,
                                  uint32_t *sync_pmr_flags,
                                  void **sync_pmrs,
                                  uint32_t render_target_size,
                                  uint32_t num_draw_calls,
                                  uint32_t num_indices,
                                  uint32_t num_mrts,
                                  uint64_t deadline);

#endif /* PVR_SRV_BRIDGE_H */
