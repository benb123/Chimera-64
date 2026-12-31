// SPDX-License-Identifier: GPL-3.0-or-later
// The SID drums' maps, as tools/sidmapc.py packs them (CMakeLists.txt runs it). Placed by ld/section_extra_post_end.incl
// where the board looks for them; sidMaps.h reads them there.
.section .sidmaps, "a", %progbits
.incbin "sid_maps.bin"
