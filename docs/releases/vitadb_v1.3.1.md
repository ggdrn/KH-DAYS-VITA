# Name
khdays-vita

# Version
1.3.1

# Changelog (Only if update)
- New Game: in the single-screen modes, the difficulty selection has a full-screen page with the three difficulties, the selected one's description and the game's Yes/No confirmation. Before, only the title art was shown.
- The opening movie fills the screen with the DS top screen in the single-screen modes.
- Theater Mode follows the two-screen layout chosen in the `layout` setting.

# Validation note
- Version 1.3.1 was built as a native Vita package without warnings.
- The New Game page, the opening movie and Theater Mode in the single-screen modes are not yet confirmed on real hardware, and reports with `ux0:data/khdays/log.txt` are welcome. The default layout (single screen OFF) is unchanged.
- The game requires the user's own European Kingdom Hearts 358/2 Days cartridge dump (`YKGP`), unmodified or modified. The game is not included.

# Author
Gustavo Garcia (ggdrn)

# AI status
AI assisted

# Description
khdays-vita is a native port of Kingdom Hearts 358/2 Days (Nintendo DS) to the PS Vita, built from the khdays-decomp decompilation project. The game code is recompiled for Vita; the DS 2D/3D graphics, sound, cartridge access and touch input are reimplemented for the Vita runtime.

# Short Description
Native PS Vita port of Kingdom Hearts 358/2 Days, built from its decompilation.

# Download Link (Optional)
https://github.com/ggdrn/KH-DAYS-VITA/releases/download/1.3.1/khdays-vita-1.3.1.vpk

# Release Link
https://github.com/ggdrn/KH-DAYS-VITA/releases/tag/1.3.1

# Sourcecode Link (Optional)
https://github.com/ggdrn/KH-DAYS-VITA

# Data Files Link (Optional)
None: the game data comes from the user's own cartridge dump.

# Requirements (Optional)
- libshacccg.suprx
- Game Data Files: Kingdom Hearts 358/2 Days, European cartridge dump (`YKGP`, unmodified or modified, e.g. an undub), at `ux0:data/khdays/days.nds`
- kubridge.skprx (optional, for crash reports)
