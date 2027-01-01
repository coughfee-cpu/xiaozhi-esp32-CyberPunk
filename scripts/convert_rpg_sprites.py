#!/usr/bin/env python3
"""Deprecated (RPG v2, PR B): the Phase 4 TMA1 / index.txt converter.

The [ RPG ] firmware no longer reads /sdcard/rpg_assets/index.txt or TMA1
strips. It loads RPGS v1 sprites and 640 x 150 map backdrops under fixed names
(docs/RPG_V2_ASSET_SPEC.md, rpg_index.h). Write them with the reference codec
in scripts/rpg_v2_format.py (encode_sprite / encode_map) from your own local
slicer, and validate a card copy with:

    python3 scripts/rpg_v2_format.py check /path/to/rpg_assets

Converted files belong on the card, never in the repository.
"""

import sys

if __name__ == "__main__":
    sys.stderr.write(__doc__)
    sys.exit(2)
