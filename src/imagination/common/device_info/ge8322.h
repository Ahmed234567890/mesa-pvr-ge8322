/*
 * Copyright © 2026 The mesa-pvr-ge8322 contributors
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef GE8322_H
#define GE8322_H

#include <stdbool.h>

#include "pvr_device_info.h"

/*
 * PowerVR GE8322, BVNC 22.86.104.218.
 *
 * Hardware feature values marked [DDK] come from the public PowerVR DDK 1.15
 * configuration for 22.V.104.218 (Unplugged kernel, dual MIT/GPLv2):
 *
 *   hwdefs/rogue/km/configs/rgxconfig_km_22.V.104.218.h
 *   hwdefs/rogue/km/rgx_bvnc_table_km.h
 *
 * Values marked [GE8300] are placeholders copied from Mesa's GE8300 entry.
 * The public DDK configuration does not publish the user-mode feature values
 * (USC/UVS/TPU limits), so these must be verified against the vendor DDK before
 * this entry is considered complete.
 *
 * The public core header lists BRN63553, BRN64502, BRN65101 and ERN42606,
 * ERN61389. Mesa's device-info schema has no fields for those exact IDs, so no
 * enhancements or quirks are applied here.
 */

#define PVR_DEVICE_IDENT_22_V_104_218 \
   .device_id = 0x22104218, .series_name = "Rogue", \
   .public_name = "GE8322", .arch = PVR_DEVICE_ARCH_ROGUE

static const struct pvr_device_features pvr_device_features_22_V_104_218 = {
   .has_astc = true, /* vendor Vulkan reports ASTC_LDR */
   .has_common_store_size_in_dwords = true, /* [GE8300] TODO */
   .has_compute = true, /* [DDK] */
   .has_compute_overlap = true, /* [DDK] */
   .has_fbcdc_algorithm = true, /* [DDK] FBCDC 3 / algorithm 3 */
   /* .has_gs_rta_support = true, */ /* [DDK] present; Mesa path not implemented */
   .has_ipf_creq_pf = true, /* [GE8300] TODO */
   .has_isp_max_tiles_in_flight = true, /* [GE8300] TODO */
   .has_isp_samples_per_pixel = true, /* [GE8300] TODO */
   .has_max_instances_per_pds_task = true, /* [GE8300] TODO */
   .has_max_multisample = true, /* [GE8300] TODO */
   .has_max_partitions = true, /* [GE8300] TODO */
   .has_max_usc_tasks = true, /* [GE8300] TODO */
   .has_num_clusters = true, /* [DDK] */
   .has_num_raster_pipes = true, /* [DDK] */
   .has_pbe2_in_xe = true, /* [DDK] */
   .has_pbe_filterable_f16 = true, /* [GE8300] TODO */
   .has_pbe_yuv = true, /* [GE8300] TODO */
   .has_roguexe = true, /* [DDK] */
   .has_simple_internal_parameter_format = true, /* [DDK] */
   .has_simple_internal_parameter_format_v1 = true, /* [DDK] */
   .has_simple_parameter_format_version = true, /* [DDK] */
   .has_slc_cache_line_size_bits = true, /* [DDK] */
   .has_tile_size_16x16 = true, /* [DDK] */
   .has_tile_size_x = true, /* [DDK] */
   .has_tile_size_y = true, /* [DDK] */
   .has_tpu_parallel_instances = true, /* [GE8300] TODO */
   .has_transform_feedback_query_bits = true, /* [GE8300] TODO */
   .has_unified_store_depth = true, /* [GE8300] TODO */
   .has_usc_f16sop_u8 = true, /* [GE8300] TODO */
   .has_usc_itrsmp = true, /* [GE8300] TODO */
   .has_usc_itrsmp_enhanced = true, /* [GE8300] TODO */
   .has_usc_itr_parallel_instances = true, /* [GE8300] TODO */
   .has_usc_min_output_registers_per_pix = true, /* [GE8300] TODO */
   .has_usc_slots = true, /* [GE8300] TODO */
   .has_uvs_banks = true, /* [GE8300] TODO */
   .has_uvs_pba_entries = true, /* [GE8300] TODO */
   .has_uvs_vtx_entries = true, /* [GE8300] TODO */
   .has_vdm_cam_size = true, /* [GE8300] TODO */

   .common_store_size_in_dwords = 1024U * 4U * 4U, /* [GE8300] TODO */
   .fbcdc_algorithm = 3U, /* [DDK] */
   .isp_max_tiles_in_flight = 7U, /* vendor reference enables 7 ISP pipes */
   .isp_samples_per_pixel = 1U, /* [GE8300] TODO */
   .max_instances_per_pds_task = 32U, /* [GE8300] TODO */
   .max_multisample = 4U, /* [GE8300] TODO */
   .max_partitions = 10U, /* [GE8300] TODO */
   .max_usc_tasks = 104U, /* [GE8300] TODO */
   .num_clusters = 1U, /* [DDK] */
   .num_raster_pipes = 1U, /* [DDK] */
   .simple_parameter_format_version = 1U, /* [DDK] */
   .slc_cache_line_size_bits = 512U, /* [DDK] */
   .tile_size_x = 16U, /* [DDK] */
   .tile_size_y = 16U, /* [DDK] */
   .tpu_parallel_instances = 4U, /* [GE8300] TODO */
   .transform_feedback_query_bits = 32U, /* [GE8300] TODO */
   .unified_store_depth = 208U, /* [GE8300] TODO */
   .usc_itr_parallel_instances = 16U, /* [GE8300] TODO */
   .usc_min_output_registers_per_pix = 2U, /* [GE8300] TODO */
   .usc_slots = 64U, /* [GE8300] TODO */
   .uvs_banks = 4U, /* [GE8300] TODO */
   .uvs_pba_entries = 320U, /* [GE8300] TODO */
   .uvs_vtx_entries = 288U, /* [GE8300] TODO */
   .vdm_cam_size = 64U, /* [GE8300] TODO */

   .has_s8xe = true,
};

static const struct pvr_device_enhancements
   pvr_device_enhancements_22_86_104_218 = {
      /* Public core header: ERN42606, ERN61389 (no Mesa fields). */
};

static const struct pvr_device_quirks pvr_device_quirks_22_86_104_218 = {
   /* Public core header: BRN63553, BRN64502, BRN65101 (no Mesa fields). */
};

static const struct pvr_device_info pvr_device_info_22_86_104_218 = {
   .ident = {
      PVR_DEVICE_IDENT_22_V_104_218,
      .b = 22,
      .v = 86,
      .n = 104,
      .c = 218,
   },
   .features = pvr_device_features_22_V_104_218,
   .enhancements = pvr_device_enhancements_22_86_104_218,
   .quirks = pvr_device_quirks_22_86_104_218,
};

#endif /* GE8322_H */
