// SPDX-License-Identifier: BSD-2-Clause-Patent
// Fixed-size firmware placeholders; tools/inject_gpu_firmware.py fills them in
// local test images only. Proprietary bytes never enter Git or CI.
.section __DATA_CONST,__opd_fw
.globl _opd2515_gmu_fw_image
.p2align 3
_opd2515_gmu_fw_image:
.byte 0x47
.space 111685, 0
.globl _opd2515_sqe_fw_image
.p2align 3
_opd2515_sqe_fw_image:
.byte 0x53
.space 122451, 0
.globl _opd2515_zap_fw_image
.p2align 3
_opd2515_zap_fw_image:
.byte 0x5a
.space 12087, 0
