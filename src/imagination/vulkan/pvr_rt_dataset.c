/*
 * Copyright © 2023 Imagination Technologies Ltd.
 *
 * SPDX-License-Identifier: MIT
 */

#include "pvr_rt_dataset.h"

#include <stdio.h>
#include <stdlib.h>

#include "pvr_bo.h"
#include "pvr_device.h"
#include "pvr_free_list.h"

static void pvr_rt_dump_bo(const char *tag,
                           struct pvr_device *device,
                           struct pvr_bo *bo,
                           uint32_t max_words)
{
   const uint32_t *p;
   uint64_t size;
   VkResult result;

   if (!bo)
      return;

   if (!bo->bo->map) {
      result = pvr_bo_cpu_map(device, bo);
      if (result != VK_SUCCESS) {
         fprintf(stderr, "PVRDUMP[%s]: map failed (%d)\n", tag, result);
         return;
      }
   }

   p = (const uint32_t *)bo->bo->map;
   size = bo->bo->size;
   fprintf(stderr, "PVRDUMP[%s]: dev=0x%llx size=0x%llx\n", tag,
           (unsigned long long)bo->vma->dev_addr.addr,
           (unsigned long long)size);
   for (uint32_t i = 0; i < size / 4U && i < max_words; i += 8) {
      fprintf(stderr, "%04x:", i * 4U);
      for (uint32_t j = 0; j < 8U && i + j < size / 4U; j++)
         fprintf(stderr, " %08x", p[i + j]);
      fprintf(stderr, "\n");
   }
}

static void pvr_rt_rgn_headers_data_fini(struct pvr_rt_dataset *rt_dataset)
{
   if (getenv("PVR_DUMP_RGN"))
      pvr_rt_dump_bo("rgn", rt_dataset->device, rt_dataset->rgn_headers_bo, 512);

   for (uint32_t i = 0; i < ARRAY_SIZE(rt_dataset->rt_datas); i++)
      rt_dataset->rt_datas[i].rgn_headers_dev_addr = PVR_DEV_ADDR_INVALID;

   pvr_bo_free(rt_dataset->device, rt_dataset->rgn_headers_bo);
   rt_dataset->rgn_headers_bo = NULL;
}

void pvr_rt_mlist_data_fini(struct pvr_rt_dataset *rt_dataset)
{
   for (uint32_t i = 0; i < ARRAY_SIZE(rt_dataset->rt_datas); i++)
      rt_dataset->rt_datas[i].mlist_dev_addr = PVR_DEV_ADDR_INVALID;

   pvr_bo_free(rt_dataset->device, rt_dataset->mlist_bo);
   rt_dataset->mlist_bo = NULL;
}

void pvr_rt_mta_data_fini(struct pvr_rt_dataset *rt_dataset)
{
   if (rt_dataset->mta_bo == NULL)
      return;

   for (uint32_t i = 0; i < ARRAY_SIZE(rt_dataset->rt_datas); i++)
      rt_dataset->rt_datas[i].mta_dev_addr = PVR_DEV_ADDR_INVALID;

   pvr_bo_free(rt_dataset->device, rt_dataset->mta_bo);
   rt_dataset->mta_bo = NULL;
}

void pvr_rt_datas_fini(struct pvr_rt_dataset *rt_dataset)
{
   pvr_rt_rgn_headers_data_fini(rt_dataset);
   pvr_rt_mlist_data_fini(rt_dataset);
   pvr_rt_mta_data_fini(rt_dataset);
}

void pvr_rt_tpc_data_fini(struct pvr_rt_dataset *rt_dataset)
{
   pvr_bo_free(rt_dataset->device, rt_dataset->tpc_bo);
   rt_dataset->tpc_bo = NULL;
}

void pvr_rt_vheap_rtc_data_fini(struct pvr_rt_dataset *rt_dataset)
{
   rt_dataset->rtc_dev_addr = PVR_DEV_ADDR_INVALID;

   pvr_bo_free(rt_dataset->device, rt_dataset->vheap_rtc_bo);
   rt_dataset->vheap_rtc_bo = NULL;
}

void pvr_render_target_dataset_destroy(struct pvr_rt_dataset *rt_dataset)
{
   struct pvr_device *device = rt_dataset->device;

   device->ws->ops->render_target_dataset_destroy(rt_dataset->ws_rt_dataset);

   pvr_rt_datas_fini(rt_dataset);
   pvr_rt_tpc_data_fini(rt_dataset);
   pvr_rt_vheap_rtc_data_fini(rt_dataset);

   pvr_free_list_destroy(rt_dataset->local_free_list);

   vk_free(&device->vk.alloc, rt_dataset);
}
