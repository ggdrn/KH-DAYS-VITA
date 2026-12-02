# Name
khdays-vita

# Version
1.3.0

# Changelog (Only if update)
- New single-screen menus (SIMPLE and DETAIL modes): the title, the Story and Mission Mode hubs, Panels, Save and Load each use a full-screen Vita layout instead of the two DS screens.
- The title menu fades in directly after the startup cards, without the DS title picture.
- Panels: Triangle moves the cursor into the ability list. The selected ability's description appears under the list, and the list can be scrolled or selected by touch.
- Save and Load show all three slots at once, and Triangle deletes a save on the Load page after the game's own confirmation.
- Button icons in the game's text and in the menu hints follow the `button_icons` setting: PlayStation symbols or the DS's letters.

# Validation note
- Version 1.3.0 was built as a native Vita package without warnings in the changed files.
- The new single-screen menus are not yet confirmed on real hardware, and reports with `ux0:data/khdays/log.txt` are welcome. The default layout (single screen OFF) is unchanged.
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
https://github.com/ggdrn/KH-DAYS-VITA/releases/download/1.3.0/khdays-vita-1.3.0.vpk

# Release Link
https://github.com/ggdrn/KH-DAYS-VITA/releases/tag/1.3.0

# Sourcecode Link (Optional)
https://github.com/ggdrn/KH-DAYS-VITA

# Data Files Link (Optional)
None: the game data comes from the user's own cartridge dump.

# Requirements (Optional)
- libshacccg.suprx
- Game Data Files: Kingdom Hearts 358/2 Days, European cartridge dump (`YKGP`, unmodified or modified, e.g. an undub), at `ux0:data/khdays/days.nds`
- kubridge.skprx (optional, for crash reports)
