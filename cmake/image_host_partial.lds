/* SPDX-License-Identifier: CECILL-C
 * Copyright (c) 2026 Philippe Leduc
 *
 * The script of a sim image's own relocatable link (tools/image-link.py). Every input section keeps
 * its name for the final link to place, but the two an image reads by their bounds: its
 * thread_locals, and its unwind tables, which the word of zeros ends for the image's own unwinder.
 * Each at address 0: a symbol of a section placed elsewhere loses that address in the next link.
 */
SECTIONS
{
    .tdata 0 : { __kickos_image_tls_template = .; *(.tdata .tdata.* .gnu.linkonce.td.*) }
    .tbss 0 : { *(.tbss .tbss.* .gnu.linkonce.tb.*) *(.tcommon) }
    .eh_frame 0 : { __eh_frame_start = .; KEEP(*(.eh_frame)) LONG(0) }
}
