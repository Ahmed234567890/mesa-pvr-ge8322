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

#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <xf86drm.h>

#include "fw-api/pvr_rogue_fwif_shared.h"
#include "pvr_macros.h"
#include "pvr_srv.h"
#include "pvr_srv_bridge.h"
#include "pvr_types.h"
#include "util/log.h"
#include "util/macros.h"
#include "vk_log.h"

#define vk_bridge_err(vk_err, bridge_func, bridge_ret)  \
   vk_errorf(NULL,                                      \
             vk_err,                                    \
             "%s failed, PVR_SRV_ERROR: %d, Errno: %s", \
             bridge_func,                               \
             (bridge_ret).error,                        \
             strerror(errno))

/* DDK 1.18 bridge layouts, recovered from InitRGXTA3DBridge() in the
 * vendor pvrsrvkm.ko. These must stay byte-exact: the kernel bridge
 * rejects size mismatches and reads 64-bit handles even from 32-bit
 * clients.
 */
_Static_assert(sizeof(struct pvr_srv_rgx_create_hwrt_dataset_cmd) == 146,
               "RGXCreateHWRTDataSet input must be 146 bytes");
_Static_assert(offsetof(struct pvr_srv_rgx_create_hwrt_dataset_cmd,
                        hwrt_reservation) == 0x10,
               "RGXCreateHWRTDataSet2 reservation offset");
_Static_assert(offsetof(struct pvr_srv_rgx_create_hwrt_dataset_cmd,
                        pm_mlist_dev_addrs) == 0x18,
               "RGXCreateHWRTDataSet PM MList offset");
_Static_assert(offsetof(struct pvr_srv_rgx_create_hwrt_dataset_cmd,
                        rtc_dev_addrs) == 0x20,
               "RGXCreateHWRTDataSet RTC offset");
_Static_assert(offsetof(struct pvr_srv_rgx_create_hwrt_dataset_cmd,
                        rgn_header_dev_addrs) == 0x28,
               "RGXCreateHWRTDataSet region header offset");
_Static_assert(offsetof(struct pvr_srv_rgx_create_hwrt_dataset_cmd,
                        tail_ptrs_dev_addrs) == 0x30,
               "RGXCreateHWRTDataSet tail pointers offset");
_Static_assert(offsetof(struct pvr_srv_rgx_create_hwrt_dataset_cmd,
                        vheap_table_dev_adds) == 0x38,
               "RGXCreateHWRTDataSet vheap offset");
_Static_assert(offsetof(struct pvr_srv_rgx_create_hwrt_dataset_cmd,
                        hwrt_dataset) == 0x40,
               "RGXCreateHWRTDataSet output array offset");
_Static_assert(offsetof(struct pvr_srv_rgx_create_hwrt_dataset_cmd,
                        free_lists) == 0x48,
               "RGXCreateHWRTDataSet free-list array offset");
_Static_assert(offsetof(struct pvr_srv_rgx_create_hwrt_dataset_cmd,
                        max_rts) == 0x90,
               "RGXCreateHWRTDataSet max_rts offset");
_Static_assert(sizeof(struct pvr_srv_rgx_create_hwrt_dataset_ret) == 12,
               "RGXCreateHWRTDataSet output must be 12 bytes");
_Static_assert(sizeof(struct pvr_srv_rgx_destroy_hwrt_dataset_cmd) == 8,
               "RGXDestroyHWRTDataSet input must be 8 bytes");
_Static_assert(sizeof(struct pvr_srv_rgx_create_free_list2_cmd) == 41,
               "RGXCreateFreeList2 input must be 41 bytes");
_Static_assert(sizeof(struct pvr_srv_rgx_create_free_list2_ret) == 12,
               "RGXCreateFreeList2 output must be 12 bytes");
_Static_assert(sizeof(struct pvr_srv_rgx_destroy_free_list_cmd) == 8,
               "RGXDestroyFreeList input must be 8 bytes");
_Static_assert(sizeof(struct pvr_srv_rgx_create_render_context_cmd) == 72,
               "RGXCreateRenderContext input must be 72 bytes");
_Static_assert(sizeof(struct pvr_srv_rgx_create_compute_context_cmd) == 56,
               "RGXCreateComputeContext input must be 56 bytes");
_Static_assert(sizeof(struct pvr_srv_rgx_create_transfer_context_cmd) == 40,
               "RGXCreateTransferContext input must be 40 bytes");
_Static_assert(sizeof(struct pvr_srv_rgx_kick_ta3d2_cmd) == 256,
               "RGXKickTA3D2 input must be 256 bytes on DDK 1.18");

static int pvr_srv_bridge_call(int fd,
                               uint8_t bridge_id,
                               uint32_t function_id,
                               void *input,
                               uint32_t input_buffer_size,
                               void *output,
                               uint32_t output_buffer_size)
{
   struct drm_srvkm_cmd cmd = {
      .bridge_id = bridge_id,
      .bridge_func_id = function_id,
      .in_data_ptr = (uint64_t)(uintptr_t)input,
      .out_data_ptr = (uint64_t)(uintptr_t)output,
      .in_data_size = input_buffer_size,
      .out_data_size = output_buffer_size,
   };

   int ret = drmIoctl(fd, DRM_IOCTL_SRVKM_CMD, &cmd);
   if (unlikely(ret)) {
      fprintf(stderr, "PVRDBG[bridge]: id=%u func=%u in=%u out=%u ioctl=%d errno=%d (%s)\n",
              bridge_id, function_id, input_buffer_size, output_buffer_size,
              ret, errno, strerror(errno));
      return ret;
   }

   VG(VALGRIND_MAKE_MEM_DEFINED(output, output_buffer_size));

   return 0U;
}

VkResult pvr_srv_init_module(int fd, enum pvr_srvkm_module_type module)
{
   struct drm_srvkm_init_data init_data = { .init_module = module };

   int ret = drmIoctl(fd, DRM_IOCTL_SRVKM_INIT, &init_data);
   if (unlikely(ret)) {
      return vk_errorf(NULL,
                       VK_ERROR_INITIALIZATION_FAILED,
                       "DRM_IOCTL_SRVKM_INIT failed, Errno: %s",
                       strerror(errno));
   }

   return VK_SUCCESS;
}

VkResult pvr_srv_set_timeline_sw_only(int sw_timeline_fd)
{
   int ret;

   assert(sw_timeline_fd >= 0);

   ret = ioctl(sw_timeline_fd, PVR_SYNC_IOCTL_FORCE_SW_ONLY, NULL);

   if (unlikely(ret < 0)) {
      return vk_errorf(
         NULL,
         VK_ERROR_OUT_OF_HOST_MEMORY,
         "PVR_SYNC_IOCTL_FORCE_SW_ONLY failed, Errno: %s",
         strerror(errno));
   }

   return VK_SUCCESS;
}

VkResult pvr_srv_create_sw_fence(int sw_timeline_fd,
                                 int *new_fence_fd,
                                 uint64_t *sync_pt_idx)
{
   struct drm_srvkm_sw_sync_create_fence_data data = { .name[0] = '\0' };
   int ret;

   assert(sw_timeline_fd >= 0);
   assert(new_fence_fd != NULL);

   ret = ioctl(sw_timeline_fd, PVR_SYNC_IOCTL_SW_CREATE_FENCE, &data);

   if (unlikely(ret < 0)) {
      return vk_errorf(
         NULL,
         VK_ERROR_OUT_OF_HOST_MEMORY,
         "PVR_SYNC_IOCTL_SW_CREATE_FENCE failed, Errno: %s",
         strerror(errno));
   }

   *new_fence_fd = data.fence;
   if (sync_pt_idx)
      *sync_pt_idx = data.sync_pt_idx;

   return VK_SUCCESS;
}

VkResult pvr_srv_sw_sync_timeline_increment(int sw_timeline_fd,
                                            uint64_t *sync_pt_idx)
{
   struct drm_srvkm_sw_timeline_advance_data data = { 0 };
   int ret;

   assert(sw_timeline_fd >= 0);

   ret = ioctl(sw_timeline_fd, PVR_SYNC_IOCTL_SW_INC, &data);

   if (unlikely(ret < 0)) {
      return vk_errorf(NULL,
                       VK_ERROR_OUT_OF_HOST_MEMORY,
                       "PVR_SYNC_IOCTL_SW_INC failed, Errno: %s",
                       strerror(errno));
   }

   if (sync_pt_idx)
      *sync_pt_idx = data.sync_pt_idx;

   return VK_SUCCESS;
}

VkResult pvr_srv_connection_create(int fd, uint64_t *const bvnc_out)
{
   struct pvr_srv_bridge_connect_cmd cmd = {
      .flags = PVR_SRV_FLAGS_CLIENT_64BIT_COMPAT,
      .build_options = RGX_BUILD_OPTIONS,
      .DDK_version = PVR_SRV_VERSION,
      .DDK_build = PVR_SRV_VERSION_BUILD,
   };

   /* Initialize ret.error to a default error */
   struct pvr_srv_bridge_connect_ret ret = {
      .error = PVR_SRV_ERROR_BRIDGE_CALL_FAILED,
   };

   int result;

   result = pvr_srv_bridge_call(fd,
                                PVR_SRV_BRIDGE_SRVCORE,
                                PVR_SRV_BRIDGE_SRVCORE_CONNECT,
                                &cmd,
                                sizeof(cmd),
                                &ret,
                                sizeof(ret));
   if (result || ret.error != PVR_SRV_OK) {
      return vk_bridge_err(VK_ERROR_INITIALIZATION_FAILED,
                           "PVR_SRV_BRIDGE_SRVCORE_CONNECT",
                           ret);
   }

   *bvnc_out = ret.bvnc;

   return VK_SUCCESS;
}

void pvr_srv_connection_destroy(int fd)
{
   /* Initialize ret.error to a default error */
   struct pvr_srv_bridge_disconnect_ret ret = {
      .error = PVR_SRV_ERROR_BRIDGE_CALL_FAILED,
   };

   int result;

   result = pvr_srv_bridge_call(fd,
                                PVR_SRV_BRIDGE_SRVCORE,
                                PVR_SRV_BRIDGE_SRVCORE_DISCONNECT,
                                NULL,
                                0,
                                &ret,
                                sizeof(ret));
   if (result || ret.error != PVR_SRV_OK) {
      vk_bridge_err(VK_ERROR_UNKNOWN, "PVR_SRV_BRIDGE_SRVCORE_DISCONNECT", ret);
   }
}

VkResult pvr_srv_get_multicore_info(int fd,
                                    uint32_t caps_size,
                                    uint64_t *caps,
                                    uint32_t *num_cores)
{
   struct pvr_srv_bridge_getmulticoreinfo_cmd cmd = {
      .caps = (uint64_t)(uintptr_t)caps,
      .caps_size = caps_size,
   };

   struct pvr_srv_bridge_getmulticoreinfo_ret ret = {
      .caps = (uint64_t)(uintptr_t)caps,
      .error = PVR_SRV_ERROR_BRIDGE_CALL_FAILED,
   };

   int result;

   result = pvr_srv_bridge_call(fd,
                                PVR_SRV_BRIDGE_SRVCORE,
                                PVR_SRV_BRIDGE_SRVCORE_GETMULTICOREINFO,
                                &cmd,
                                sizeof(cmd),
                                &ret,
                                sizeof(ret));
   if (result || ret.error != PVR_SRV_OK) {
      return vk_bridge_err(VK_ERROR_INITIALIZATION_FAILED,
                           "PVR_SRV_BRIDGE_SRVCORE_GETMULTICOREINFO",
                           ret);
   }

   if (num_cores)
      *num_cores = ret.num_cores;

   return VK_SUCCESS;
}

VkResult pvr_srv_alloc_sync_primitive_block(int fd,
                                            void **const handle_out,
                                            void **const pmr_out,
                                            uint32_t *const size_out,
                                            uint32_t *const addr_out)
{
   /* Initialize ret.error to a default error */
   struct pvr_srv_bridge_alloc_sync_primitive_block_ret ret = {
      .error = PVR_SRV_ERROR_BRIDGE_CALL_FAILED,
   };

   int result;

   result = pvr_srv_bridge_call(fd,
                                PVR_SRV_BRIDGE_SYNC,
                                PVR_SRV_BRIDGE_SYNC_ALLOCSYNCPRIMITIVEBLOCK,
                                NULL,
                                0,
                                &ret,
                                sizeof(ret));
   if (result || ret.error != PVR_SRV_OK) {
      return vk_bridge_err(VK_ERROR_INITIALIZATION_FAILED,
                           "PVR_SRV_BRIDGE_SYNC_ALLOCSYNCPRIMITIVEBLOCK",
                           ret);
   }

   *handle_out = (void *)(uintptr_t)ret.handle;
   *pmr_out = (void *)(uintptr_t)ret.pmr;
   *size_out = ret.size;
   *addr_out = ret.addr;

   return VK_SUCCESS;
}

void pvr_srv_free_sync_primitive_block(int fd, void *handle)
{
   struct pvr_srv_bridge_free_sync_primitive_block_cmd cmd = {
      .handle = (uint64_t)(uintptr_t)handle,
   };

   /* Initialize ret.error to a default error */
   struct pvr_srv_bridge_free_sync_primitive_block_ret ret = {
      .error = PVR_SRV_ERROR_BRIDGE_CALL_FAILED,
   };

   int result;

   result = pvr_srv_bridge_call(fd,
                                PVR_SRV_BRIDGE_SYNC,
                                PVR_SRV_BRIDGE_SYNC_FREESYNCPRIMITIVEBLOCK,
                                &cmd,
                                sizeof(cmd),
                                &ret,
                                sizeof(ret));
   if (result || ret.error != PVR_SRV_OK) {
      vk_bridge_err(VK_ERROR_UNKNOWN,
                    "PVR_SRV_BRIDGE_SYNC_FREESYNCPRIMITIVEBLOCK",
                    ret);
   }
}

VkResult
pvr_srv_set_sync_primitive(int fd, void *handle, uint32_t index, uint32_t value)
{
   struct pvr_srv_bridge_sync_prim_set_cmd cmd = {
      .handle = (uint64_t)(uintptr_t)handle,
      .index = index,
      .value = value,
   };

   struct pvr_srv_bridge_sync_prim_set_ret ret = {
      .error = PVR_SRV_ERROR_BRIDGE_CALL_FAILED,
   };

   int result;

   result = pvr_srv_bridge_call(fd,
                                PVR_SRV_BRIDGE_SYNC,
                                PVR_SRV_BRIDGE_SYNC_SYNCPRIMSET,
                                &cmd,
                                sizeof(cmd),
                                &ret,
                                sizeof(ret));
   if (result || ret.error != PVR_SRV_OK) {
      return vk_bridge_err(VK_ERROR_UNKNOWN,
                           "PVR_SRV_BRIDGE_SYNC_SYNCPRIMSET",
                           ret);
   }

   return VK_SUCCESS;
}

VkResult pvr_srv_get_heap_count(int fd, uint32_t *const heap_count_out)
{
   struct pvr_srv_heap_count_cmd cmd = {
      .heap_config_index = 0,
   };

   struct pvr_srv_heap_count_ret ret = {
      .error = PVR_SRV_ERROR_BRIDGE_CALL_FAILED,
   };

   int result;

   result = pvr_srv_bridge_call(fd,
                                PVR_SRV_BRIDGE_MM,
                                PVR_SRV_BRIDGE_MM_HEAPCFGHEAPCOUNT,
                                &cmd,
                                sizeof(cmd),
                                &ret,
                                sizeof(ret));
   if (result || ret.error != PVR_SRV_OK) {
      return vk_bridge_err(VK_ERROR_INITIALIZATION_FAILED,
                           "PVR_SRV_BRIDGE_MM_HEAPCFGHEAPCOUNT",
                           ret);
   }

   *heap_count_out = ret.heap_count;

   return VK_SUCCESS;
}

VkResult pvr_srv_int_heap_create(int fd,
                                 pvr_dev_addr_t base_address,
                                 uint64_t size,
                                 uint32_t log2_page_size,
                                 uint32_t heap_index,
                                 void *server_memctx,
                                 void **const server_heap_out)
{
   struct pvr_srv_devmem_int_heap_create_cmd cmd = {
      .server_memctx = (uint64_t)(uintptr_t)server_memctx,
      .base_addr = base_address,
      .size = size,
      .heap_config_index = 0,
      .heap_index = heap_index,
      .log2_page_size = log2_page_size,
   };

   struct pvr_srv_devmem_int_heap_create_ret ret = {
      .error = PVR_SRV_ERROR_BRIDGE_CALL_FAILED,
   };

   int result;

   result = pvr_srv_bridge_call(fd,
                                PVR_SRV_BRIDGE_MM,
                                PVR_SRV_BRIDGE_MM_DEVMEMINTHEAPCREATE,
                                &cmd,
                                sizeof(cmd),
                                &ret,
                                sizeof(ret));
   if (result || ret.error != PVR_SRV_OK) {
      return vk_bridge_err(VK_ERROR_INITIALIZATION_FAILED,
                           "PVR_SRV_BRIDGE_MM_DEVMEMINTHEAPCREATE",
                           ret);
   }

   *server_heap_out = (void *)(uintptr_t)ret.server_heap;

   return VK_SUCCESS;
}

void pvr_srv_int_heap_destroy(int fd, void *server_heap)
{
   struct pvr_srv_devmem_int_heap_destroy_cmd cmd = {
      .server_heap = (uint64_t)(uintptr_t)server_heap,
   };

   struct pvr_srv_devmem_int_heap_destroy_ret ret = {
      .error = PVR_SRV_ERROR_BRIDGE_CALL_FAILED,
   };

   int result;

   result = pvr_srv_bridge_call(fd,
                                PVR_SRV_BRIDGE_MM,
                                PVR_SRV_BRIDGE_MM_DEVMEMINTHEAPDESTROY,
                                &cmd,
                                sizeof(cmd),
                                &ret,
                                sizeof(ret));
   if (result || ret.error != PVR_SRV_OK) {
      vk_bridge_err(VK_ERROR_INITIALIZATION_FAILED,
                    "PVR_SRV_BRIDGE_MM_DEVMEMINTHEAPDESTROY",
                    ret);
   }
}

/* This bridge function allows to independently query heap name and heap
 * details, i-e buffer/base_address/size/reserved_size/log2_page_size pointers
 * are allowed to be NULL.
 */
VkResult pvr_srv_get_heap_details(int fd,
                                  uint32_t heap_index,
                                  uint32_t buffer_size,
                                  char *const buffer_out,
                                  pvr_dev_addr_t *const base_address_out,
                                  uint64_t *const size_out,
                                  uint64_t *const reserved_size_out,
                                  uint32_t *const log2_page_size_out)
{
   struct pvr_srv_heap_cfg_details_cmd cmd = {
      .heap_config_index = 0,
      .heap_index = heap_index,
      .buffer_size = buffer_size,
      .buffer = (uint64_t)(uintptr_t)buffer_out,
   };

   struct pvr_srv_heap_cfg_details_ret ret = {
      .error = PVR_SRV_ERROR_BRIDGE_CALL_FAILED,
      .buffer = (uint64_t)(uintptr_t)buffer_out,
   };

   int result;

   result = pvr_srv_bridge_call(fd,
                                PVR_SRV_BRIDGE_MM,
                                PVR_SRV_BRIDGE_MM_HEAPCFGHEAPDETAILS,
                                &cmd,
                                sizeof(cmd),
                                &ret,
                                sizeof(ret));
   if (result || ret.error != PVR_SRV_OK) {
      return vk_bridge_err(VK_ERROR_INITIALIZATION_FAILED,
                           "PVR_SRV_BRIDGE_MM_HEAPCFGHEAPDETAILS",
                           ret);
   }

   VG(VALGRIND_MAKE_MEM_DEFINED(buffer_out, buffer_size));

   if (base_address_out)
      *base_address_out = ret.base_addr;

   if (size_out)
      *size_out = ret.size;

   if (reserved_size_out)
      *reserved_size_out = ret.reserved_size;

   if (log2_page_size_out)
      *log2_page_size_out = ret.log2_page_size;

   return VK_SUCCESS;
}

void pvr_srv_int_ctx_destroy(int fd, void *server_memctx)
{
   struct pvr_srv_devmem_int_ctx_destroy_cmd cmd = {
      .server_memctx = (uint64_t)(uintptr_t)server_memctx,
   };

   struct pvr_srv_devmem_int_ctx_destroy_ret ret = {
      .error = PVR_SRV_ERROR_BRIDGE_CALL_FAILED,
   };

   int result;

   result = pvr_srv_bridge_call(fd,
                                PVR_SRV_BRIDGE_MM,
                                PVR_SRV_BRIDGE_MM_DEVMEMINTCTXDESTROY,
                                &cmd,
                                sizeof(cmd),
                                &ret,
                                sizeof(ret));
   if (result || ret.error != PVR_SRV_OK) {
      vk_bridge_err(VK_ERROR_INITIALIZATION_FAILED,
                    "PVR_SRV_BRIDGE_MM_DEVMEMINTCTXDESTROY",
                    ret);
   }
}

VkResult pvr_srv_int_ctx_create(int fd,
                                void **const server_memctx_out,
                                void **const server_memctx_data_out)
{
   struct pvr_srv_devmem_int_ctx_create_cmd cmd = {
      .kernel_memory_ctx = false,
   };

   struct pvr_srv_devmem_int_ctx_create_ret ret = {
      .error = PVR_SRV_ERROR_BRIDGE_CALL_FAILED,
   };

   int result;

   result = pvr_srv_bridge_call(fd,
                                PVR_SRV_BRIDGE_MM,
                                PVR_SRV_BRIDGE_MM_DEVMEMINTCTXCREATE,
                                &cmd,
                                sizeof(cmd),
                                &ret,
                                sizeof(ret));
   if (result || ret.error != PVR_SRV_OK) {
      return vk_bridge_err(VK_ERROR_INITIALIZATION_FAILED,
                           "PVR_SRV_BRIDGE_MM_DEVMEMINTCTXCREATE",
                           ret);
   }

   fprintf(stderr, "PVRDBG[bridge]: ctx create handles 0x%llx 0x%llx line=%u\n",
           (unsigned long long)ret.server_memctx,
           (unsigned long long)ret.server_memctx_data,
           ret.cpu_cache_line_size);
   *server_memctx_out = (void *)(uintptr_t)ret.server_memctx;
   *server_memctx_data_out = (void *)(uintptr_t)ret.server_memctx_data;

   return VK_SUCCESS;
}

VkResult pvr_srv_int_reserve_addr(int fd,
                                  void *server_heap,
                                  pvr_dev_addr_t addr,
                                  uint64_t size,
                                  void **const reservation_out)
{
   struct pvr_srv_devmem_x_int_reserve_range_cmd cmd = {
      .server_heap = (uint64_t)(uintptr_t)server_heap,
      .addr = addr,
      .size = size,
   };

   struct pvr_srv_devmem_x_int_reserve_range_ret ret = {
      .error = PVR_SRV_ERROR_BRIDGE_CALL_FAILED,
   };

   int result;

   result = pvr_srv_bridge_call(fd,
                                PVR_SRV_BRIDGE_MM,
                                PVR_SRV_BRIDGE_MM_DEVMEMXINTRESERVERANGE,
                                &cmd,
                                sizeof(cmd),
                                &ret,
                                sizeof(ret));
   if (result || ret.error != PVR_SRV_OK) {
      fprintf(stderr, "PVRDBG[bridge]: reserve range ioctl=%d err=%d "
              "in=%zu out=%zu addr=0x%llx size=0x%llx heap=0x%llx\n",
              result, ret.error, sizeof(cmd), sizeof(ret),
              (unsigned long long)addr.addr, (unsigned long long)size,
              (unsigned long long)(uintptr_t)server_heap);
      return vk_bridge_err(VK_ERROR_INITIALIZATION_FAILED,
                           "PVR_SRV_BRIDGE_MM_DEVMEMINTRESERVERANGE",
                           ret);
   }

   *reservation_out = (void *)(uintptr_t)ret.reservation;

   return VK_SUCCESS;
}

void pvr_srv_int_unreserve_addr(int fd, void *reservation)
{
   struct pvr_srv_bridge_in_devmem_x_int_unreserve_range_cmd cmd = {
      .reservation = (uint64_t)(uintptr_t)reservation,
   };

   struct pvr_srv_bridge_in_devmem_x_int_unreserve_range_ret ret = {
      .error = PVR_SRV_ERROR_BRIDGE_CALL_FAILED,
   };

   int result;

   result = pvr_srv_bridge_call(fd,
                                PVR_SRV_BRIDGE_MM,
                                PVR_SRV_BRIDGE_MM_DEVMEMXINTUNRESERVERANGE,
                                &cmd,
                                sizeof(cmd),
                                &ret,
                                sizeof(ret));
   if (result || ret.error != PVR_SRV_OK) {
      vk_bridge_err(VK_ERROR_INITIALIZATION_FAILED,
                    "PVR_SRV_BRIDGE_MM_DEVMEMINTUNRESERVERANGE",
                    ret);
   }
}


VkResult pvr_srv_int_reserve_addr2(int fd,
                                   void *server_heap,
                                   pvr_dev_addr_t addr,
                                   uint64_t size,
                                   uint64_t flags,
                                   void **const reservation_out)
{
   struct pvr_srv_devmem_int_reserve_range2_cmd cmd = {
      .addr = addr,
      .size = size,
      .server_heap = (uint64_t)(uintptr_t)server_heap,
      .flags = flags,
   };

   struct pvr_srv_devmem_int_reserve_range2_ret ret = {
      .error = PVR_SRV_ERROR_BRIDGE_CALL_FAILED,
   };

   int result;

   result = pvr_srv_bridge_call(fd,
                                PVR_SRV_BRIDGE_MM,
                                PVR_SRV_BRIDGE_MM_DEVMEMINTRESERVERANGE2,
                                &cmd,
                                sizeof(cmd),
                                &ret,
                                sizeof(ret));
   if (result || ret.error != PVR_SRV_OK) {
      fprintf(stderr,
              "PVRDBG[bridge]: DevmemIntReserveRange2 result=%d err=%d "
              "in=%zu out=%zu addr=0x%llx size=0x%llx flags=0x%llx "
              "heap=0x%llx\n",
              result, ret.error, sizeof(cmd), sizeof(ret),
              (unsigned long long)addr.addr, (unsigned long long)size,
              (unsigned long long)flags,
              (unsigned long long)(uintptr_t)server_heap);
      return vk_bridge_err(VK_ERROR_INITIALIZATION_FAILED,
                           "PVR_SRV_BRIDGE_MM_DEVMEMINTRESERVERANGE2",
                           ret);
   }

   *reservation_out = (void *)(uintptr_t)ret.reservation;

   fprintf(stderr,
           "PVRDBG[bridge]: DevmemIntReserveRange2 OK res=0x%llx "
           "addr=0x%llx size=0x%llx flags=0x%llx heap=0x%llx\n",
           (unsigned long long)(uintptr_t)ret.reservation,
           (unsigned long long)addr.addr, (unsigned long long)size,
           (unsigned long long)flags,
           (unsigned long long)(uintptr_t)server_heap);
   fflush(stderr);

   return VK_SUCCESS;
}

void pvr_srv_int_unreserve_addr2(int fd, void *reservation)
{
   struct pvr_srv_devmem_int_unreserve_range2_cmd cmd = {
      .reservation = (uint64_t)(uintptr_t)reservation,
   };

   struct pvr_srv_devmem_int_unreserve_range2_ret ret = {
      .error = PVR_SRV_ERROR_BRIDGE_CALL_FAILED,
   };

   int result;

   result = pvr_srv_bridge_call(fd,
                                PVR_SRV_BRIDGE_MM,
                                PVR_SRV_BRIDGE_MM_DEVMEMINTUNRESERVERANGE2,
                                &cmd,
                                sizeof(cmd),
                                &ret,
                                sizeof(ret));
   if (result || ret.error != PVR_SRV_OK) {
      fprintf(stderr,
              "PVRDBG[bridge]: DevmemIntUnreserveRange2 result=%d err=%d "
              "res=0x%llx\n",
              result, ret.error, (unsigned long long)(uintptr_t)reservation);
      vk_bridge_err(VK_ERROR_UNKNOWN,
                    "PVR_SRV_BRIDGE_MM_DEVMEMINTUNRESERVERANGE2",
                    ret);
   }
}

VkResult pvr_srv_int_map_pmr2(int fd,
                              void *server_heap,
                              void *pmr,
                              void *reservation)
{
   struct pvr_srv_devmem_int_map_pmr2_cmd cmd = {
      .server_heap = (uint64_t)(uintptr_t)server_heap,
      .pmr = (uint64_t)(uintptr_t)pmr,
      .reservation = (uint64_t)(uintptr_t)reservation,
   };

   struct pvr_srv_devmem_int_map_pmr2_ret ret = {
      .error = PVR_SRV_ERROR_BRIDGE_CALL_FAILED,
   };

   int result;

   result = pvr_srv_bridge_call(fd,
                                PVR_SRV_BRIDGE_MM,
                                PVR_SRV_BRIDGE_MM_DEVMEMINTMAPPMR2,
                                &cmd,
                                sizeof(cmd),
                                &ret,
                                sizeof(ret));
   if (result || ret.error != PVR_SRV_OK) {
      fprintf(stderr,
              "PVRDBG[bridge]: DevmemIntMapPMR2 result=%d err=%d "
              "in=%zu out=%zu heap=0x%llx pmr=0x%llx res=0x%llx\n",
              result, ret.error, sizeof(cmd), sizeof(ret),
              (unsigned long long)cmd.server_heap,
              (unsigned long long)cmd.pmr,
              (unsigned long long)cmd.reservation);
      return vk_bridge_err(VK_ERROR_MEMORY_MAP_FAILED,
                           "PVR_SRV_BRIDGE_MM_DEVMEMINTMAPPMR2",
                           ret);
   }

   fprintf(stderr,
            "PVRDBG[bridge]: DevmemIntMapPMR2 OK res=0x%llx "
            "pmr=0x%llx heap=0x%llx\n",
            (unsigned long long)(uintptr_t)reservation,
            (unsigned long long)(uintptr_t)pmr,
            (unsigned long long)(uintptr_t)server_heap);
    fflush(stderr);

    return VK_SUCCESS;
}

void pvr_srv_int_unmap_pmr2(int fd, void *reservation)
{
   struct pvr_srv_devmem_int_unmap_pmr2_cmd cmd = {
      .reservation = (uint64_t)(uintptr_t)reservation,
   };

   struct pvr_srv_devmem_int_unmap_pmr2_ret ret = {
      .error = PVR_SRV_ERROR_BRIDGE_CALL_FAILED,
   };

   int result;

   result = pvr_srv_bridge_call(fd,
                                PVR_SRV_BRIDGE_MM,
                                PVR_SRV_BRIDGE_MM_DEVMEMINTUNMAPPMR2,
                                &cmd,
                                sizeof(cmd),
                                &ret,
                                sizeof(ret));
   if (result || ret.error != PVR_SRV_OK) {
      fprintf(stderr,
              "PVRDBG[bridge]: DevmemIntUnmapPMR2 result=%d err=%d "
              "res=0x%llx\n",
              result, ret.error, (unsigned long long)(uintptr_t)reservation);
      vk_bridge_err(VK_ERROR_UNKNOWN,
                    "PVR_SRV_BRIDGE_MM_DEVMEMINTUNMAPPMR2",
                    ret);
   }
}

VkResult pvr_srv_alloc_pmr(int fd,
                           uint64_t size,
                           uint64_t block_size,
                           uint32_t phy_blocks,
                           uint32_t virt_blocks,
                           uint32_t log2_page_size,
                           uint64_t flags,
                           uint32_t pid,
                           void **const pmr_out)
{
   const char *annotation = "VK PHYSICAL ALLOCATION";
   const uint32_t annotation_size =
      strnlen(annotation, DEVMEM_ANNOTATION_MAX_LEN - 1) + 1;
   uint32_t mapping_table = 0;

   struct pvr_srv_physmem_new_ram_backed_locked_pmr_cmd cmd = {
      .block_size = block_size,
      .phy_blocks = phy_blocks,
      .virt_blocks = virt_blocks,
      .mapping_table = (uint64_t)(uintptr_t)&mapping_table,
      .log2_page_size = log2_page_size,
      .flags = flags,
      .annotation_size = annotation_size,
      .annotation = (uint64_t)(uintptr_t)annotation,
      .pid = pid,
      .pdump_flags = 0x00000000U,
   };

   struct pvr_srv_physmem_new_ram_backed_locked_pmr_ret ret = {
      .error = PVR_SRV_ERROR_BRIDGE_CALL_FAILED,
   };

   int result;

   result = pvr_srv_bridge_call(fd,
                                PVR_SRV_BRIDGE_MM,
                                PVR_SRV_BRIDGE_MM_PHYSMEMNEWRAMBACKEDLOCKEDPMR,
                                &cmd,
                                sizeof(cmd),
                                &ret,
                                sizeof(ret));
   if (result || ret.error != PVR_SRV_OK) {
      return vk_bridge_err(VK_ERROR_MEMORY_MAP_FAILED,
                           "PVR_SRV_BRIDGE_MM_PHYSMEMNEWRAMBACKEDLOCKEDPMR",
                           ret);
   }

   *pmr_out = (void *)(uintptr_t)ret.pmr;

   return VK_SUCCESS;
}

void pvr_srv_free_pmr(int fd, void *pmr)
{
   struct pvr_srv_pmr_unref_unlock_pmr_cmd cmd = {
      .pmr = (uint64_t)(uintptr_t)pmr,
   };

   struct pvr_srv_pmr_unref_unlock_pmr_ret ret = {
      .error = PVR_SRV_ERROR_BRIDGE_CALL_FAILED,
   };

   int result;

   result = pvr_srv_bridge_call(fd,
                                PVR_SRV_BRIDGE_MM,
                                PVR_SRV_BRIDGE_MM_PMRUNREFUNLOCKPMR,
                                &cmd,
                                sizeof(cmd),
                                &ret,
                                sizeof(ret));
   if (result || ret.error != PVR_SRV_OK) {
      vk_bridge_err(VK_ERROR_UNKNOWN,
                    "PVR_SRV_BRIDGE_MM_PMRUNREFUNLOCKPMR",
                    ret);
   }
}

VkResult pvr_srv_int_map_pages(int fd,
                               void *reservation,
                               void *pmr,
                               uint32_t page_count,
                               uint32_t phys_page_offset,
                               uint32_t virt_page_offset,
                               uint64_t flags)
{
   struct pvr_srv_devmem_x_int_map_pages_cmd cmd = {
      .reservation = (uint64_t)(uintptr_t)reservation,
      .pmr = (uint64_t)(uintptr_t)pmr,
      .page_count = page_count,
      .phys_page_offset = phys_page_offset,
      .virt_page_offset = virt_page_offset,
      .flags = flags,
   };

   struct pvr_srv_devmem_x_int_map_pages_ret ret = {
      .error = PVR_SRV_ERROR_BRIDGE_CALL_FAILED,
   };

   int result;

   result = pvr_srv_bridge_call(fd,
                                PVR_SRV_BRIDGE_MM,
                                PVR_SRV_BRIDGE_MM_DEVMEMXINTMAPPAGES,
                                &cmd,
                                sizeof(cmd),
                                &ret,
                                sizeof(ret));
   if (result || ret.error != PVR_SRV_OK) {
      fprintf(stderr,
              "PVRDBG[bridge]: DevmemXIntMapPages result=%d err=%d pages=%u phys=%u virt=%u flags=0x%llx pmr=0x%llx res=0x%llx\n",
              result, ret.error, page_count, phys_page_offset,
              virt_page_offset, (unsigned long long)flags,
              (unsigned long long)cmd.pmr,
              (unsigned long long)cmd.reservation);
      return vk_bridge_err(VK_ERROR_MEMORY_MAP_FAILED,
                           "PVR_SRV_BRIDGE_MM_DEVMEMINTMAPPAGES",
                           ret);
   }

   return VK_SUCCESS;
}

void pvr_srv_int_unmap_pages(int fd,
                             void *reservation,
                             uint32_t virt_page_offset,
                             uint32_t page_count)
{
   struct pvr_srv_devmem_x_int_unmap_pages_cmd cmd = {
      .reservation = (uint64_t)(uintptr_t)reservation,
      .page_count = page_count,
      .virt_page_offset = virt_page_offset,
   };

   struct pvr_srv_devmem_x_int_unmap_pages_ret ret = {
      .error = PVR_SRV_ERROR_BRIDGE_CALL_FAILED,
   };

   int result;

   result = pvr_srv_bridge_call(fd,
                                PVR_SRV_BRIDGE_MM,
                                PVR_SRV_BRIDGE_MM_DEVMEMXINTUNMAPPAGES,
                                &cmd,
                                sizeof(cmd),
                                &ret,
                                sizeof(ret));
   if (result || ret.error != PVR_SRV_OK) {
      vk_bridge_err(VK_ERROR_UNKNOWN,
                    "PVR_SRV_BRIDGE_MM_DEVMEMINTUNMAPPAGES",
                    ret);
   }
}

VkResult pvr_srv_int_map_pmr(int fd,
                             void *server_heap,
                             void *reservation,
                             void *pmr,
                             uint64_t flags,
                             void **const mapping_out)
{
   struct pvr_srv_devmem_int_map_pmr_cmd cmd = {
      .server_heap = (uint64_t)(uintptr_t)server_heap,
      .reservation = (uint64_t)(uintptr_t)reservation,
      .pmr = (uint64_t)(uintptr_t)pmr,
      .flags = flags,
   };

   struct pvr_srv_devmem_int_map_pmr_ret ret = {
      .error = PVR_SRV_ERROR_BRIDGE_CALL_FAILED,
   };

   int result;

   result = pvr_srv_bridge_call(fd,
                                PVR_SRV_BRIDGE_MM,
                                PVR_SRV_BRIDGE_MM_DEVMEMINTMAPPMR,
                                &cmd,
                                sizeof(cmd),
                                &ret,
                                sizeof(ret));
   if (result || ret.error != PVR_SRV_OK) {
      return vk_bridge_err(VK_ERROR_MEMORY_MAP_FAILED,
                           "PVR_SRV_BRIDGE_MM_DEVMEMINTMAPPMR",
                           ret);
   }

   *mapping_out = (void *)(uintptr_t)ret.mapping;

   return VK_SUCCESS;
}

void pvr_srv_int_unmap_pmr(int fd, void *mapping)
{
   struct pvr_srv_devmem_int_unmap_pmr_cmd cmd = {
      .mapping = (uint64_t)(uintptr_t)mapping,
   };

   struct pvr_srv_devmem_int_unmap_pmr_ret ret = {
      .error = PVR_SRV_ERROR_BRIDGE_CALL_FAILED,
   };

   int result;

   result = pvr_srv_bridge_call(fd,
                                PVR_SRV_BRIDGE_MM,
                                PVR_SRV_BRIDGE_MM_DEVMEMINTUNMAPPMR,
                                &cmd,
                                sizeof(cmd),
                                &ret,
                                sizeof(ret));
   if (result || ret.error != PVR_SRV_OK) {
      vk_bridge_err(VK_ERROR_UNKNOWN,
                    "PVR_SRV_BRIDGE_MM_DEVMEMINTUNMAPPMR",
                    ret);
   }
}

VkResult pvr_srv_physmem_import_dmabuf(int fd,
                                       int buffer_fd,
                                       uint64_t flags,
                                       void **const pmr_out,
                                       uint64_t *const size_out,
                                       uint64_t *const align_out)
{
   struct pvr_srv_phys_mem_import_dmabuf_cmd cmd = {
      .buffer_fd = buffer_fd,
      .flags = flags,
      .name_size = 0,
      .name = 0,
   };

   struct pvr_srv_phys_mem_import_dmabuf_ret ret = {
      .error = PVR_SRV_ERROR_BRIDGE_CALL_FAILED,
   };

   int result;

   result = pvr_srv_bridge_call(fd,
                                PVR_SRV_BRIDGE_DMABUF,
                                PVR_SRV_BRIDGE_DMABUF_PHYSMEMIMPORTDMABUF,
                                &cmd,
                                sizeof(cmd),
                                &ret,
                                sizeof(ret));
   if (result || ret.error != PVR_SRV_OK) {
      return vk_bridge_err(VK_ERROR_INVALID_EXTERNAL_HANDLE,
                           "PVR_SRV_BRIDGE_DMABUF_PHYSMEMIMPORTDMABUF",
                           ret);
   }

   *pmr_out = (void *)(uintptr_t)ret.pmr;
   *size_out = ret.size;
   *align_out = ret.align;

   return VK_SUCCESS;
}

VkResult pvr_srv_physmem_export_dmabuf(int fd, void *pmr, int *const fd_out)
{
   struct pvr_srv_phys_mem_export_dmabuf_cmd cmd = {
      .pmr = (uint64_t)(uintptr_t)pmr,
   };

   struct pvr_srv_phys_mem_export_dmabuf_ret ret = {
      .error = PVR_SRV_ERROR_BRIDGE_CALL_FAILED,
   };

   int result;

   result = pvr_srv_bridge_call(fd,
                                PVR_SRV_BRIDGE_DMABUF,
                                PVR_SRV_BRIDGE_DMABUF_PHYSMEMEXPORTDMABUF,
                                &cmd,
                                sizeof(cmd),
                                &ret,
                                sizeof(ret));
   if (result || ret.error != PVR_SRV_OK) {
      return vk_bridge_err(VK_ERROR_OUT_OF_HOST_MEMORY,
                           "PVR_SRV_BRIDGE_DMABUF_PHYSMEMEXPORTDMABUF",
                           ret);
   }

   *fd_out = ret.fd;

   return VK_SUCCESS;
}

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
                                             uint64_t *const transfer_context_out)
{
   struct pvr_srv_rgx_create_transfer_context_cmd cmd = {
      .robustness_address = robustness_address,
      .priority = priority,
      .reset_framework_cmd_size = reset_framework_cmd_size,
      .reset_framework_cmd = (uint64_t)(uintptr_t)reset_framework_cmd,
      .priv_data = (uint64_t)(uintptr_t)priv_data,
      .packed_ccb_size_u8888 = packed_ccb_size_u8888,
      .context_flags = context_flags,
   };

   struct pvr_srv_rgx_create_transfer_context_ret ret = {
      .error = PVR_SRV_ERROR_BRIDGE_CALL_FAILED,
   };

   int result;

   result = pvr_srv_bridge_call(fd,
                                PVR_SRV_BRIDGE_RGXTQ,
                                PVR_SRV_BRIDGE_RGXTQ_RGXCREATETRANSFERCONTEXT,
                                &cmd,
                                sizeof(cmd),
                                &ret,
                                sizeof(ret));
   if (result || ret.error != PVR_SRV_OK) {
      return vk_bridge_err(VK_ERROR_INITIALIZATION_FAILED,
                           "PVR_SRV_BRIDGE_RGXTQ_RGXCREATETRANSFERCONTEXT",
                           ret);
   }

   if (cli_pmr_out)
      *cli_pmr_out = (void *)(uintptr_t)ret.cli_pmr_mem;

   if (usc_pmr_out)
      *usc_pmr_out = (void *)(uintptr_t)ret.usc_pmr_mem;

   *transfer_context_out = ret.transfer_context;

   return VK_SUCCESS;
}

void pvr_srv_rgx_destroy_transfer_context(int fd, uint64_t transfer_context)
{
   struct pvr_srv_rgx_destroy_transfer_context_cmd cmd = {
      .transfer_context = transfer_context,
   };

   struct pvr_srv_rgx_destroy_transfer_context_ret ret = {
      .error = PVR_SRV_ERROR_BRIDGE_CALL_FAILED,
   };

   int result;

   result = pvr_srv_bridge_call(fd,
                                PVR_SRV_BRIDGE_RGXTQ,
                                PVR_SRV_BRIDGE_RGXTQ_RGXDESTROYTRANSFERCONTEXT,
                                &cmd,
                                sizeof(cmd),
                                &ret,
                                sizeof(ret));
   if (result || ret.error != PVR_SRV_OK) {
      vk_bridge_err(VK_ERROR_UNKNOWN,
                    "PVR_SRV_BRIDGE_RGXTQ_RGXDESTROYTRANSFERCONTEXT",
                    ret);
   }
}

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
                                      int32_t *const update_fence_2d_out,
                                      int32_t *const update_fence_3d_out)
{
   struct pvr_srv_rgx_submit_transfer2_cmd cmd = {
      .transfer_context = (uint64_t)(uintptr_t)transfer_context,
      .client_update_count = (uint64_t)(uintptr_t)client_update_count,
      .cmd_size = (uint64_t)(uintptr_t)cmd_size,
      .sync_pmr_flags = (uint64_t)(uintptr_t)sync_pmr_flags,
      .tq_prepare_flags = (uint64_t)(uintptr_t)tq_prepare_flags,
      .update_sync_offset = (uint64_t)(uintptr_t)update_sync_offset,
      .update_value = (uint64_t)(uintptr_t)update_value,
      .fw_command = (uint64_t)(uintptr_t)fw_command,
      .update_fence_name = (uint64_t)(uintptr_t)update_fence_name,
      .sync_pmrs = (uint64_t)(uintptr_t)sync_pmrs,
      .update_ufo_sync_prim_block = (uint64_t)(uintptr_t)update_ufo_sync_prim_block,
      .update_timeline_2d = update_timeline_2d,
      .update_timeline_3d = update_timeline_3d,
      .check_fence = check_fence,
      .ext_job_ref = ext_job_ref,
      .prepare_count = prepare_count,
      .sync_pmr_count = sync_pmr_count,
   };

   struct pvr_srv_rgx_submit_transfer2_ret ret = {
      .error = PVR_SRV_ERROR_BRIDGE_CALL_FAILED,
   };

   int result;

   result = pvr_srv_bridge_call(fd,
                                PVR_SRV_BRIDGE_RGXTQ,
                                PVR_SRV_BRIDGE_RGXTQ_RGXSUBMITTRANSFER2,
                                &cmd,
                                sizeof(cmd),
                                &ret,
                                sizeof(ret));
   if (result || ret.error != PVR_SRV_OK) {
      /* There is no 'retry' VkResult, so treat it as VK_NOT_READY instead. */
      if (result == PVR_SRV_ERROR_RETRY || ret.error == PVR_SRV_ERROR_RETRY)
         return VK_NOT_READY;

      return vk_bridge_err(VK_ERROR_OUT_OF_DEVICE_MEMORY,
                           "PVR_SRV_BRIDGE_RGXTQ_RGXSUBMITTRANSFER2",
                           ret);
   }

   if (update_fence_2d_out)
      *update_fence_2d_out = ret.update_fence_2d;

   if (update_fence_3d_out)
      *update_fence_3d_out = ret.update_fence_3d;

   return VK_SUCCESS;
}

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
                                   uint64_t *const compute_context_out)
{
   struct pvr_srv_rgx_create_compute_context_cmd cmd = {
      .priority = priority,
      .reset_framework_cmd_size = reset_framework_cmd_size,
      .reset_framework_cmd = (uint64_t)(uintptr_t)reset_framework_cmd,
      .priv_data = (uint64_t)(uintptr_t)priv_data,
      .static_compute_context_state_size = static_compute_context_state_size,
      .static_compute_context_state =
         (uint64_t)(uintptr_t)static_compute_context_state,
      .packed_ccb_size = packed_ccb_size,
      .context_flags = context_flags,
      .robustness_address = robustness_address,
      .max_deadline_ms = max_deadline_ms,
   };

   struct pvr_srv_rgx_create_compute_context_ret ret = {
      .error = PVR_SRV_ERROR_BRIDGE_CALL_FAILED,
   };

   int result;

   result = pvr_srv_bridge_call(fd,
                                PVR_SRV_BRIDGE_RGXCMP,
                                PVR_SRV_BRIDGE_RGXCMP_RGXCREATECOMPUTECONTEXT,
                                &cmd,
                                sizeof(cmd),
                                &ret,
                                sizeof(ret));
   if (result || ret.error != PVR_SRV_OK) {
      return vk_bridge_err(VK_ERROR_INITIALIZATION_FAILED,
                           "PVR_SRV_BRIDGE_RGXCMP_RGXCREATECOMPUTECONTEXT",
                           ret);
   }

   *compute_context_out = ret.compute_context;

   return VK_SUCCESS;
}

void pvr_srv_rgx_destroy_compute_context(int fd, uint64_t compute_context)
{
   struct pvr_srv_rgx_destroy_compute_context_cmd cmd = {
      .compute_context = compute_context,
   };

   struct pvr_srv_rgx_destroy_compute_context_ret ret = {
      .error = PVR_SRV_ERROR_BRIDGE_CALL_FAILED,
   };

   int result;

   result = pvr_srv_bridge_call(fd,
                                PVR_SRV_BRIDGE_RGXCMP,
                                PVR_SRV_BRIDGE_RGXCMP_RGXDESTROYCOMPUTECONTEXT,
                                &cmd,
                                sizeof(cmd),
                                &ret,
                                sizeof(ret));
   if (result || ret.error != PVR_SRV_OK) {
      vk_bridge_err(VK_ERROR_UNKNOWN,
                    "PVR_SRV_BRIDGE_RGXCMP_RGXDESTROYCOMPUTECONTEXT",
                    ret);
   }
}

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
                                   int32_t *const update_fence_out)
{
   struct pvr_srv_rgx_kick_cdm2_cmd cmd = {
      .max_deadline_us = max_deadline_us,
      .compute_context = (uint64_t)(uintptr_t)compute_context,
      .client_update_offset = (uint64_t)(uintptr_t)client_update_offset,
      .client_update_value = (uint64_t)(uintptr_t)client_update_value,
      .sync_pmr_flags = (uint64_t)(uintptr_t)sync_pmr_flags,
      .cdm_cmd = (uint64_t)(uintptr_t)cdm_cmd,
      .update_fence_name = (uint64_t)(uintptr_t)update_fence_name,
      .client_update_ufo_sync_prim_block = (uint64_t)(uintptr_t)client_update_ufo_sync_prim_block,
      .sync_pmrs = (uint64_t)(uintptr_t)sync_pmrs,
      .check_fence = check_fence,
      .update_timeline = update_timeline,
      .client_update_count = client_update_count,
      .cmd_size = cmd_size,
      .ext_job_ref = ext_job_ref,
      .num_work_groups = num_work_groups,
      .num_work_items = num_work_items,
      .pdump_flags = pdump_flags,
      .sync_pmr_count = sync_pmr_count,
   };

   struct pvr_srv_rgx_kick_cdm2_ret ret = {
      .error = PVR_SRV_ERROR_BRIDGE_CALL_FAILED,
   };

   int result;

   result = pvr_srv_bridge_call(fd,
                                PVR_SRV_BRIDGE_RGXCMP,
                                PVR_SRV_BRIDGE_RGXCMP_RGXKICKCDM2,
                                &cmd,
                                sizeof(cmd),
                                &ret,
                                sizeof(ret));
   if (result || ret.error != PVR_SRV_OK) {
      /* There is no 'retry' VkResult, so treat it as VK_NOT_READY instead. */
      if (result == PVR_SRV_ERROR_RETRY || ret.error == PVR_SRV_ERROR_RETRY)
         return VK_NOT_READY;

      return vk_bridge_err(VK_ERROR_OUT_OF_DEVICE_MEMORY,
                           "PVR_SRV_BRIDGE_RGXCMP_RGXKICKCDM2",
                           ret);
   }

   *update_fence_out = ret.update_fence;

   return VK_SUCCESS;
}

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
                                uint64_t *hwrt_dataset_out)
{
   /* Note that hwrt_dataset_out is passed in the cmd struct which the kernel
    * writes to. There's also a hwrt_dataset in the ret struct but we're not
    * going to use it since it's the same.
    */
   struct pvr_srv_rgx_create_hwrt_dataset_cmd cmd = {
      .flipped_multi_sample_ctl = flipped_multi_sample_ctl,
      .multi_sample_ctl = multi_sample_ctl,
      .hwrt_reservation = (uint64_t)(uintptr_t)hwrt_reservation,
      .pm_mlist_dev_addrs = (uint64_t)(uintptr_t)pm_mlist_dev_addrs,
      .rtc_dev_addrs = (uint64_t)(uintptr_t)rtc_dev_addrs,
      .rgn_header_dev_addrs = (uint64_t)(uintptr_t)rgn_header_dev_addrs,
      .tail_ptrs_dev_addrs = (uint64_t)(uintptr_t)tail_ptrs_dev_addrs,
      .vheap_table_dev_adds = (uint64_t)(uintptr_t)vheap_table_dev_adds,
      .hwrt_dataset = (uint64_t)(uintptr_t)hwrt_dataset_out,
      .free_lists = (uint64_t)(uintptr_t)free_lists,
      .isp_merge_lower_x = isp_merge_lower_x,
      .isp_merge_lower_y = isp_merge_lower_y,
      .isp_merge_scale_x = isp_merge_scale_x,
      .isp_merge_scale_y = isp_merge_scale_y,
      .isp_merge_upper_x = isp_merge_upper_x,
      .isp_merge_upper_y = isp_merge_upper_y,
      .isp_mtile_size = isp_mtile_size,
      .mtile_stride = mtile_stride,
      .ppp_screen = ppp_screen,
      .rgn_header_size = rgn_header_size,
      .te_aa = te_aa,
      .te_mtile1 = te_mtile1,
      .te_mtile2 = te_mtile2,
      .te_screen = te_screen,
      .tpc_size = tpc_size,
      .tpc_stride = tpc_stride,
      .max_rts = max_rts,
   };

   struct pvr_srv_rgx_create_hwrt_dataset_ret ret = {
      .error = PVR_SRV_ERROR_BRIDGE_CALL_FAILED,
   };

   int result;

   fprintf(stderr,
           "PVRDBG[bridge]: create_hwrt2 in=%zu out=%zu "
           "res=0x%llx free_lists=%p[%llx,%llx] out_array=%p "
           "msc=0x%llx/0x%llx mlist=0x%llx rtc=0x%llx "
           "rgn=0x%llx tail=0x%llx vheap=0x%llx max_rts=%u "
           "mtile_sz=%u stride=%u ppp=0x%x rgn_sz=%u te_aa=0x%x "
           "te_mtile=0x%x/0x%x te_screen=0x%x tpc=%u/%u\n",
           sizeof(cmd), sizeof(ret),
           (unsigned long long)(uintptr_t)hwrt_reservation,
           (const void *)free_lists,
           (unsigned long long)free_lists[0],
           (unsigned long long)free_lists[1], (void *)hwrt_dataset_out,
           (unsigned long long)cmd.flipped_multi_sample_ctl,
           (unsigned long long)cmd.multi_sample_ctl,
           (unsigned long long)cmd.pm_mlist_dev_addrs,
           (unsigned long long)cmd.rtc_dev_addrs,
           (unsigned long long)cmd.rgn_header_dev_addrs,
           (unsigned long long)cmd.tail_ptrs_dev_addrs,
           (unsigned long long)cmd.vheap_table_dev_adds, cmd.max_rts,
           cmd.isp_mtile_size, cmd.mtile_stride, cmd.ppp_screen,
           cmd.rgn_header_size, cmd.te_aa, cmd.te_mtile1, cmd.te_mtile2,
           cmd.te_screen, cmd.tpc_size, cmd.tpc_stride);
   fflush(stderr);

   result = pvr_srv_bridge_call(fd,
                                PVR_SRV_BRIDGE_RGXTA3D,
                                PVR_SRV_BRIDGE_RGXTA3D_RGXCREATEHWRTDATASET2,
                                &cmd,
                                sizeof(cmd),
                                &ret,
                                sizeof(ret));
   if (result || ret.error != PVR_SRV_OK) {
      return vk_bridge_err(VK_ERROR_INITIALIZATION_FAILED,
                           "PVR_SRV_BRIDGE_RGXTA3D_RGXCREATEHWRTDATASET2",
                           ret);
   }

   VG(VALGRIND_MAKE_MEM_DEFINED((void *)(uintptr_t)cmd.hwrt_dataset,
                                sizeof(*hwrt_dataset_out) *
                                   ROGUE_FWIF_NUM_RTDATAS));

   return VK_SUCCESS;
}

void pvr_srv_rgx_destroy_hwrt_dataset(int fd, uint64_t hwrt_dataset)
{
   struct pvr_srv_rgx_destroy_hwrt_dataset_cmd cmd = {
      .hwrt_dataset = hwrt_dataset,
   };

   struct pvr_srv_rgx_destroy_hwrt_dataset_ret ret = {
      .error = PVR_SRV_ERROR_BRIDGE_CALL_FAILED,
   };

   int result;

   result = pvr_srv_bridge_call(fd,
                                PVR_SRV_BRIDGE_RGXTA3D,
                                PVR_SRV_BRIDGE_RGXTA3D_RGXDESTROYHWRTDATASET,
                                &cmd,
                                sizeof(cmd),
                                &ret,
                                sizeof(ret));
   if (result || ret.error != PVR_SRV_OK) {
      vk_bridge_err(VK_ERROR_INITIALIZATION_FAILED,
                    "PVR_SRV_BRIDGE_RGXTA3D_RGXDESTROYHWRTDATASET",
                    ret);
   }
}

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
                                      void **const cleanup_cookie_out)
{
   struct pvr_srv_rgx_create_free_list_cmd cmd = {
      .free_list_dev_addr = free_list_dev_addr,
      .pmr_offset = pmr_offset,
      .mem_ctx_priv_data = (uint64_t)(uintptr_t)mem_ctx_priv_data,
      .free_list_pmr = (uint64_t)(uintptr_t)free_list_pmr,
      .global_free_list = (uint64_t)(uintptr_t)global_free_list,
      .free_list_check = free_list_check,
      .grow_free_list_pages = grow_free_list_pages,
      .grow_param_threshold = grow_param_threshold,
      .init_free_list_pages = init_free_list_pages,
      .max_free_list_pages = max_free_list_pages,
   };

   struct pvr_srv_rgx_create_free_list_ret ret = {
      .error = PVR_SRV_ERROR_BRIDGE_CALL_FAILED,
   };

   int result;

   result = pvr_srv_bridge_call(fd,
                                PVR_SRV_BRIDGE_RGXTA3D,
                                PVR_SRV_BRIDGE_RGXTA3D_RGXCREATEFREELIST,
                                &cmd,
                                sizeof(cmd),
                                &ret,
                                sizeof(ret));
   if (result || ret.error != PVR_SRV_OK) {
      fprintf(stderr,
              "PVRDBG[bridge]: RGXCreateFreeList result=%d err=%d pages=%u/%u/%u/%u check=%d\n",
              result, ret.error, max_free_list_pages, init_free_list_pages,
              grow_free_list_pages, grow_param_threshold,
              (int)free_list_check);
      return vk_bridge_err(VK_ERROR_INITIALIZATION_FAILED,
                           "PVR_SRV_BRIDGE_RGXTA3D_RGXCREATEFREELIST",
                           ret);
   }

   *cleanup_cookie_out = (void *)(uintptr_t)ret.cleanup_cookie;

   return VK_SUCCESS;
}

VkResult pvr_srv_rgx_create_free_list2(int fd,
                                       void *mem_ctx_priv_data,
                                       uint32_t max_free_list_pages,
                                       uint32_t init_free_list_pages,
                                       uint32_t grow_free_list_pages,
                                       uint32_t grow_param_threshold,
                                       uint64_t global_free_list,
                                       enum pvr_srv_bool free_list_check,
                                       void *free_list_reservation,
                                       uint64_t *const cleanup_cookie_out)
{
   struct pvr_srv_rgx_create_free_list2_cmd cmd = {
      .free_list_reservation = (uint64_t)(uintptr_t)free_list_reservation,
      .mem_ctx_priv_data = (uint64_t)(uintptr_t)mem_ctx_priv_data,
      .global_free_list = global_free_list,
      .grow_free_list_pages = grow_free_list_pages,
      .grow_param_threshold = grow_param_threshold,
      .init_free_list_pages = init_free_list_pages,
      .max_free_list_pages = max_free_list_pages,
      .free_list_check = free_list_check,
   };

   struct pvr_srv_rgx_create_free_list2_ret ret = {
      .error = PVR_SRV_ERROR_BRIDGE_CALL_FAILED,
   };

   int result;

   result = pvr_srv_bridge_call(fd,
                                PVR_SRV_BRIDGE_RGXTA3D,
                                PVR_SRV_BRIDGE_RGXTA3D_RGXCREATEFREELIST2,
                                &cmd,
                                sizeof(cmd),
                                &ret,
                                sizeof(ret));
   if (result || ret.error != PVR_SRV_OK) {
      fprintf(stderr,
              "PVRDBG[bridge]: RGXCreateFreeList2 result=%d err=%d "
              "in=%zu out=%zu pages=%u/%u/%u/%u check=%d res=0x%llx\n",
              result, ret.error, sizeof(cmd), sizeof(ret),
              max_free_list_pages, init_free_list_pages,
              grow_free_list_pages, grow_param_threshold,
              (int)free_list_check,
              (unsigned long long)(uintptr_t)free_list_reservation);
      return vk_bridge_err(VK_ERROR_INITIALIZATION_FAILED,
                           "PVR_SRV_BRIDGE_RGXTA3D_RGXCREATEFREELIST2",
                           ret);
   }

   *cleanup_cookie_out = ret.cleanup_cookie;

   return VK_SUCCESS;
}

void pvr_srv_rgx_destroy_free_list(int fd, uint64_t cleanup_cookie)
{
   struct pvr_srv_rgx_destroy_free_list_cmd cmd = {
      .cleanup_cookie = cleanup_cookie,
   };

   struct pvr_srv_rgx_destroy_free_list_ret ret = {
      .error = PVR_SRV_ERROR_BRIDGE_CALL_FAILED,
   };

   int result;

   /* FIXME: Do we want to propagate the retry error up the call chain so that
    * we can do something better than busy wait or is the expectation that we
    * should never get into this situation because the driver doesn't attempt
    * to free any resources while they're in use?
    */
   do {
      result = pvr_srv_bridge_call(fd,
                                   PVR_SRV_BRIDGE_RGXTA3D,
                                   PVR_SRV_BRIDGE_RGXTA3D_RGXDESTROYFREELIST,
                                   &cmd,
                                   sizeof(cmd),
                                   &ret,
                                   sizeof(ret));
   } while (result == PVR_SRV_ERROR_RETRY);

   if (result || ret.error != PVR_SRV_OK) {
      vk_bridge_err(VK_ERROR_UNKNOWN,
                    "PVR_SRV_BRIDGE_RGXTA3D_RGXDESTROYFREELIST",
                    ret);
   }
}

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
                                  uint64_t *const render_context_out)
{
   struct pvr_srv_rgx_create_render_context_cmd cmd = {
      .priority = priority,
      .vdm_callstack_addr = vdm_callstack_addr.addr,
      .call_stack_depth = call_stack_depth,
      .reset_framework_cmd_size = reset_framework_cmd_size,
      .reset_framework_cmd = (uint64_t)(uintptr_t)reset_framework_cmd,
      .priv_data = (uint64_t)(uintptr_t)priv_data,
      .static_render_context_state_size = static_render_context_state_size,
      .static_render_context_state =
         (uint64_t)(uintptr_t)static_render_context_state,
      .packed_ccb_size = packed_ccb_size,
      .context_flags = context_flags,
      .robustness_address = robustness_address,
      .max_ta_deadline_ms = max_geom_deadline_ms,
      .max_3d_deadline_ms = max_frag_deadline_ms,
   };

   struct pvr_srv_rgx_create_render_context_ret ret = {
      .error = PVR_SRV_ERROR_BRIDGE_CALL_FAILED,
   };

   int result;

   result = pvr_srv_bridge_call(fd,
                                PVR_SRV_BRIDGE_RGXTA3D,
                                PVR_SRV_BRIDGE_RGXTA3D_RGXCREATERENDERCONTEXT,
                                &cmd,
                                sizeof(cmd),
                                &ret,
                                sizeof(ret));
   fprintf(stderr, "PVRDBG[bridge]: create_render_context result=%d err=%d "
           "in=%zu out=%zu ctx_flags=0x%x prio=%u ccb=0x%x "
           "reset_size=%u static_size=%u stack_depth=%u "
           "robust=0x%llx vdm=0x%llx\n",
           result, ret.error, sizeof(cmd), sizeof(ret), cmd.context_flags,
           cmd.priority, cmd.packed_ccb_size, cmd.reset_framework_cmd_size,
           cmd.static_render_context_state_size, cmd.call_stack_depth,
           (unsigned long long)cmd.robustness_address,
           (unsigned long long)cmd.vdm_callstack_addr);
   if (result || ret.error != PVR_SRV_OK) {
      return vk_bridge_err(VK_ERROR_INITIALIZATION_FAILED,
                           "PVR_SRV_BRIDGE_RGXTA3D_RGXCREATERENDERCONTEXT",
                           ret);
   }

   *render_context_out = ret.render_context;

   return VK_SUCCESS;
}

void pvr_srv_rgx_destroy_render_context(int fd, uint64_t render_context)
{
   struct pvr_srv_rgx_destroy_render_context_cmd cmd = {
      .render_context = render_context,
   };

   struct pvr_srv_rgx_destroy_render_context_ret ret = {
      .error = PVR_SRV_ERROR_BRIDGE_CALL_FAILED,
   };

   int result;

   result = pvr_srv_bridge_call(fd,
                                PVR_SRV_BRIDGE_RGXTA3D,
                                PVR_SRV_BRIDGE_RGXTA3D_RGXDESTROYRENDERCONTEXT,
                                &cmd,
                                sizeof(cmd),
                                &ret,
                                sizeof(ret));
   if (result || ret.error != PVR_SRV_OK) {
      vk_bridge_err(VK_ERROR_UNKNOWN,
                    "PVR_SRV_BRIDGE_RGXTA3D_RGXDESTORYRENDERCONTEXT",
                    ret);
   }
}

/* Hexdump of a firmware command stream, gated by PVR_DUMP_STREAM. */
static void pvr_dump_stream(const char *tag, const uint8_t *p, uint32_t n)
{
   if (!getenv("PVR_DUMP_STREAM") || !p || !n)
      return;

   fprintf(stderr, "PVRSTREAM[%s] %u bytes:\n", tag, n);
   for (uint32_t i = 0; i < n; i += 16) {
      fprintf(stderr, "%04x:", i);
      for (uint32_t j = i; j < i + 16 && j < n; j++)
         fprintf(stderr, " %02x", p[j]);
      fprintf(stderr, "\n");
   }
}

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
                                  void *pr_fence_ufo_sync_prim_block,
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
                                  uint64_t deadline)
{
   /* DDK 1.18's bridge gathers the sync arrays and command streams into the
    * 0x1F00 bytes immediately following the 256-byte input struct (the
    * kernel only uses a separate allocation when the total exceeds 0x1F00,
    * which our small submits never do). Reserve that tail here so the
    * kernel's OSCopyFromUser() calls have somewhere to land.
    */
   union {
      struct pvr_srv_rgx_kick_ta3d2_cmd cmd;
      uint8_t reserved[256 + 0x1f00];
   } kick = {
      .cmd = {
      .deadline = deadline,
      .hw_rt_dataset = (uint64_t)(uintptr_t)hw_rt_dataset,
      .msaa_scratch_buffer = (uint64_t)(uintptr_t)msaa_scratch_buffer,
      .pr_fence_ufo_sync_prim_block = (uint64_t)(uintptr_t)pr_fence_ufo_sync_prim_block,
      .render_ctx = (uint64_t)(uintptr_t)render_ctx,
      .zs_buffer = (uint64_t)(uintptr_t)zs_buffer,
      .client_3d_update_sync_offset = (uint64_t)(uintptr_t)client_frag_update_sync_offset,
      .client_3d_update_value = (uint64_t)(uintptr_t)client_frag_update_value,
      .client_ta_fence_sync_offset = (uint64_t)(uintptr_t)client_geom_fence_sync_offset,
      .client_ta_fence_value = (uint64_t)(uintptr_t)client_geom_fence_value,
      .client_ta_update_sync_offset = (uint64_t)(uintptr_t)client_geom_update_sync_offset,
      .client_ta_update_value = (uint64_t)(uintptr_t)client_geom_update_value,
      .sync_pmr_flags = (uint64_t)(uintptr_t)sync_pmr_flags,
      .cmd_3d = (uint64_t)(uintptr_t)cmd_frag,
      .cmd_3d_pr = (uint64_t)(uintptr_t)cmd_frag_pr,
      .cmd_ta = (uint64_t)(uintptr_t)cmd_geom,
      .update_fence_name = (uint64_t)(uintptr_t)update_fence_name,
      .update_fence_name_3d = (uint64_t)(uintptr_t)update_fence_name_frag,
      .client_3d_update_sync_prim_block = (uint64_t)(uintptr_t)client_frag_update_sync_prim_block,
      .client_ta_fence_sync_prim_block = (uint64_t)(uintptr_t)client_geom_fence_sync_prim_block,
      .client_ta_update_sync_prim_block = (uint64_t)(uintptr_t)client_geom_update_sync_prim_block,
      .sync_pmrs = (uint64_t)(uintptr_t)sync_pmrs,
      .abort = abort,
      .kick_3d = kick_frag,
      .kick_pr = kick_pr,
      .kick_ta = kick_geom,
      .check_fence = check_fence,
      .check_fence_3d = check_fence_frag,
      .update_timeline = update_timeline,
      .update_timeline_3d = update_timeline_frag,
      .cmd_3d_size = cmd_frag_size,
      .cmd_3d_pr_size = cmd_frag_pr_size,
      .client_3d_update_count = client_frag_update_count,
      .client_ta_fence_count = client_geom_fence_count,
      .client_ta_update_count = client_geom_update_count,
      .ext_job_ref = ext_job_ref,
      .client_pr_fence_ufo_sync_offset = client_pr_fence_ufo_sync_offset,
      .client_pr_fence_value = client_pr_fence_value,
      .num_draw_calls = num_draw_calls,
      .num_indices = num_indices,
      .num_mrts = num_mrts,
      .pdump_flags = pdump_flags,
      .render_target_size = render_target_size,
      .sync_pmr_count = sync_pmr_count,
      .cmd_ta_size = cmd_geom_size,
      },
   };

   struct pvr_srv_rgx_kick_ta3d2_ret ret = {
      .error = PVR_SRV_ERROR_BRIDGE_CALL_FAILED,
      .update_fence = -1,
      .update_fence_3d = -1,
   };

   int result;

   pvr_dump_stream("TA", cmd_geom, cmd_geom_size);
   pvr_dump_stream("3D", cmd_frag, cmd_frag_size);

   result = pvr_srv_bridge_call(fd,
                                PVR_SRV_BRIDGE_RGXTA3D,
                                PVR_SRV_BRIDGE_RGXTA3D_RGXKICKTA3D2,
                                &kick.cmd,
                                sizeof(kick.cmd),
                                &ret,
                                sizeof(ret));
   if (result || ret.error != PVR_SRV_OK) {
      /* There is no 'retry' VkResult, so treat it as VK_NOT_READY instead. */
      if (result == PVR_SRV_ERROR_RETRY || ret.error == PVR_SRV_ERROR_RETRY)
         return VK_NOT_READY;

      return vk_bridge_err(VK_ERROR_OUT_OF_DEVICE_MEMORY,
                           "PVR_SRV_BRIDGE_RGXTA3D_RGXKICKTA3D2",
                           ret);
   }

   *update_fence_out = ret.update_fence;
   *update_fence_frag_out = ret.update_fence_3d;

   return VK_SUCCESS;
}
