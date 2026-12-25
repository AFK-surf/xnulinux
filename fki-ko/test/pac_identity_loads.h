/* SPDX-License-Identifier: GPL-2.0-only */
/* llvm-mc -mattr=+v8.3a */
{0xf8200420, 0xf9400020}, /* ldraa x0, [x1] -> ldr x0, [x1] */
{0xf8bff7e9, 0xf947ffe9}, /* ldrab x9, [sp, #4088] -> ldr x9, [sp, #4088] */
{0xf87ff462, 0xf85f8062}, /* ldraa x2, [x3, #-8] -> ldur x2, [x3, #-8] */
{0xf87e0462, 0xf8500062}, /* ldraa x2, [x3, #-256] -> ldur x2, [x3, #-256] */
{0xf821fe04, 0xf84f8e04}, /* ldraa x4, [x16, #248]! -> ldr x4, [x16, #248]! */
{0xf8fe0e25, 0xf8500e25}, /* ldrab x5, [x17, #-256]! -> ldr x5, [x17, #-256]! */
{0xf8200ce6, 0xf8400ce6}, /* ldraa x6, [x7, #0]! -> ldr x6, [x7, #0]! */
{0xf87df462, 0xf87df462}, /* ldraa x2, [x3, #-264] */
{0xf8220e04, 0xf8220e04}, /* ldraa x4, [x16, #256]! */
{0xf8fdfe04, 0xf8fdfe04}, /* ldrab x4, [x16, #-264]! */
{0xf8626820, 0xf8626820}, /* ldr x0, [x1, x2] */
{0xf8200041, 0xf8200041}, /* ldadd x0, x1, [x2] */
{0xf9400420, 0xf9400420}, /* ldr x0, [x1, #8] */
