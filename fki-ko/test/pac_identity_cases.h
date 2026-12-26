/* SPDX-License-Identifier: GPL-2.0-only */
/* llvm-mc -mattr=+v8.3a */
{0xd65f0bff, 0xd65f03c0}, /* retaa -> ret */
{0xd65f0fff, 0xd65f03c0}, /* retab -> ret */
{0xd71f0a11, 0xd61f0200}, /* braa x16, x17 -> br x16 */
{0xd71f0c7f, 0xd61f0060}, /* brab x3, sp -> br x3 */
{0xd73f0909, 0xd63f0100}, /* blraa x8, x9 -> blr x8 */
{0xd73f0fc1, 0xd63f03c0}, /* blrab x30, x1 -> blr x30 */
{0xd61f08bf, 0xd61f00a0}, /* braaz x5 -> br x5 */
{0xd61f0cdf, 0xd61f00c0}, /* brabz x6 -> br x6 */
{0xd63f08ff, 0xd63f00e0}, /* blraaz x7 -> blr x7 */
{0xd63f0f9f, 0xd63f0380}, /* blrabz x28 -> blr x28 */
{0xdac10230, 0xd503201f}, /* pacia x16, x17 -> nop */
{0xdac103f0, 0xd503201f}, /* pacia x16, sp -> nop */
{0xdac10630, 0xd503201f}, /* pacib x16, x17 -> nop */
{0xdac107f0, 0xd503201f}, /* pacib x16, sp -> nop */
{0xdac10a30, 0xd503201f}, /* pacda x16, x17 -> nop */
{0xdac10bf0, 0xd503201f}, /* pacda x16, sp -> nop */
{0xdac10e30, 0xd503201f}, /* pacdb x16, x17 -> nop */
{0xdac10ff0, 0xd503201f}, /* pacdb x16, sp -> nop */
{0xdac11230, 0xd503201f}, /* autia x16, x17 -> nop */
{0xdac113f0, 0xd503201f}, /* autia x16, sp -> nop */
{0xdac11630, 0xd503201f}, /* autib x16, x17 -> nop */
{0xdac117f0, 0xd503201f}, /* autib x16, sp -> nop */
{0xdac11a30, 0xd503201f}, /* autda x16, x17 -> nop */
{0xdac11bf0, 0xd503201f}, /* autda x16, sp -> nop */
{0xdac11e30, 0xd503201f}, /* autdb x16, x17 -> nop */
{0xdac11ff0, 0xd503201f}, /* autdb x16, sp -> nop */
{0xdac123e9, 0xd503201f}, /* paciza x9 -> nop */
{0xdac127e9, 0xd503201f}, /* pacizb x9 -> nop */
{0xdac12be9, 0xd503201f}, /* pacdza x9 -> nop */
{0xdac12fe9, 0xd503201f}, /* pacdzb x9 -> nop */
{0xdac133e9, 0xd503201f}, /* autiza x9 -> nop */
{0xdac137e9, 0xd503201f}, /* autizb x9 -> nop */
{0xdac13be9, 0xd503201f}, /* autdza x9 -> nop */
{0xdac13fe9, 0xd503201f}, /* autdzb x9 -> nop */
{0xdac143fe, 0xd503201f}, /* xpaci x30 -> nop */
{0xdac147e0, 0xd503201f}, /* xpacd x0 -> nop */
{0xd503237f, 0xd503237f}, /* pacibsp */
{0xd50323ff, 0xd50323ff}, /* autibsp */
{0xd503233f, 0xd503233f}, /* paciasp */
{0xd50323bf, 0xd50323bf}, /* autiasp */
{0xd503211f, 0xd503211f}, /* pacia1716 */
{0xd50320ff, 0xd50320ff}, /* xpaclri */
{0xd503201f, 0xd503201f}, /* nop */
{0xd503245f, 0xd503245f}, /* bti c */
{0xd65f03c0, 0xd65f03c0}, /* ret */
{0xd65f00a0, 0xd65f00a0}, /* ret x5 */
{0xd61f0200, 0xd61f0200}, /* br x16 */
{0xd63f0100, 0xd63f0100}, /* blr x8 */
{0xd69f0bff, 0xd69f0bff}, /* eretaa */
{0xf9400020, 0xf9400020}, /* ldr x0, [x1] */
{0xdac00020, 0xdac00020}, /* rbit x0, x1 */
{0xdac01020, 0xdac01020}, /* clz x0, x1 */
{0xaa0103e0, 0xaa0103e0}, /* mov x0, x1 */
{0xd5380620, 0xd5380620}, /* mrs x0, ID_AA64ISAR1_EL1 */
{0xd4001001, 0xd4001001}, /* svc #0x80 */
{0xd4388e20, 0xd4388e20}, /* brk #0xc471 */
