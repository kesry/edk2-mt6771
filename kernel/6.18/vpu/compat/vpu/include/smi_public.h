/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Forwarder only: the real content is compat/common/include/smi_public_union.h.
 * Both stacks put their include/ directories on the same -I path in the in-tree
 * build, so a per-stack <smi_public.h> would shadow the other stack's copy
 * depending on order. Both files therefore resolve to the same union.
 */
#include <smi_public_union.h>
